// CoD2 Online launcher: open the prelauncher (included by launcher.cpp after update.h; single translation unit).
// See docs\LAUNCHER.md "Prelauncher" and docs\PRELAUNCHER.md.
//
// A plain start of CoD2Online.exe (no arguments, UI allowed) opens CoD2Online-Prelauncher.exe instead of the game; the
// prelauncher then starts this exe again for the real game start (with env COD2O_FROM_PRELAUNCHER=1 and COD2O_LAUNCHER_LOG, which every prelauncher
// session sets, so there is no loop). Skipped with --no-prelauncher, env COD2O_NO_PRELAUNCHER=1, --no-ui/--verify-only, or
// any game argument (+connect from a shortcut etc. starts the game directly, as before).
//
// Where the prelauncher comes from, first hit wins:
//   1. the newest valid copy in Documents\My Games\CoD2-Online\cache\prelauncher\<version>\ (exe + .sha256, same layout the
//      prelauncher's own self-update uses; COD2O_LOCAL_ROOT overrides the cache root, for tests),
//   2. CoD2Online-Prelauncher.exe next to this exe,
//   3. download: the "prelauncher" entry of manifest.json in the latest release (size + SHA-256 checked), installed as in 1.
// Every failure is logged and the game starts directly, exactly as without a prelauncher.
#pragma once

static const wchar_t* kPrelauncherExeName = L"CoD2Online-Prelauncher.exe";

// Launcher/prelauncher cache root: Documents\My Games\CoD2-Online\cache (all state in My Games; AGENTS 5.4).
// COD2O_LOCAL_ROOT overrides it for tests.
static ws LocalRoot() {
    ws r = EnvVar(L"COD2O_LOCAL_ROOT"); if (!r.empty()) return r;   // tests
    ws h = EnvVar(L"COD2ONLINE_HOME");
    if (h.empty()) {
        PWSTR docs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &docs)) && docs) h = ws(docs) + L"\\My Games\\CoD2-Online";
        CoTaskMemFree(docs);
        if (h.empty()) { ws up = EnvVar(L"USERPROFILE"); if (!up.empty()) h = up + L"\\Documents\\My Games\\CoD2-Online"; }
    }
    while (!h.empty() && (h.back() == L'\\' || h.back() == L'/')) h.pop_back();
    return h.empty() ? ws() : h + L"\\cache";
}
static std::string TrimRight(std::string s) { while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back(); return s; }
static bool PrelauncherDirOk(const ws& dir) {
    std::string want = TrimRight(ReadWholeFile(dir + L"\\.sha256")); uint64_t sz; std::string hx;
    return IsHex64(want) && HashFile(dir + L"\\" + kPrelauncherExeName, sz, hx) && hx == want;
}
static ws NewestInstalledPrelauncherExe(const ws& root) {
    std::vector<int> best; ws bestDir;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return ws();
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::vector<int> v; if (!DirVer(fd.cFileName, v)) continue;
        if (!bestDir.empty() && VerCmp(v, best) <= 0) continue;
        ws dir = root + L"\\" + fd.cFileName; if (!PrelauncherDirOk(dir)) continue;
        best = v; bestDir = dir;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return bestDir.empty() ? ws() : bestDir + L"\\" + kPrelauncherExeName;
}
// Downloads the prelauncher named in the latest release's manifest into root\<version>\. Returns its exe or "".
// haveVer (--update-only): skip when the release's prelauncher is not newer. failed: set when it was due (or unknown) and not installed.
static ws DownloadPrelauncher(const ws& root, bool wantUi, const std::string& haveVer = std::string(), bool* failed = nullptr) {
    bool dummy = false; if (!failed) failed = &dummy;
    ws api = W(kApiUrl), testHost; ws t = EnvVar(L"COD2O_TEST_UPDATE_URL");
    if (!t.empty()) { api = t; bool h; ws pq; INTERNET_PORT po; UrlParts(t, h, testHost, po, pq); testHost = Lower(testHost); }
    std::string body; DWORD st = 0; Json j;
    if (!HttpGet(api, 1 << 20, kCheckBudgetMs, false, body, st) || !JParse(body, j) || j.t != 5) { Log("prelauncher: release feed unavailable (http %lu)", st); *failed = true; return ws(); }
    const Json* assets = j.Get("assets"); if (!assets || assets->t != 4) { *failed = true; return ws(); }
    auto assetUrl = [&](const std::string& name) -> ws {
        for (auto& a : assets->a) if (a.Str("name") == name) { ws u = W(a.Str("browser_download_url")); if (AssetUrlOk(u, testHost)) return u; }
        return ws();
    };
    ws mu = assetUrl("manifest.json"); std::string mtext;
    if (mu.empty() || !HttpGet(mu, 256 << 10, kCheckBudgetMs, false, mtext, st)) { Log("prelauncher: manifest unavailable (http %lu)", st); *failed = true; return ws(); }
    Json m; if (!JParse(mtext, m) || m.t != 5) { *failed = true; return ws(); }
    Checksums cs; if (!FetchChecksums(j, testHost, cs)) { *failed = true; return ws(); }
    if (!ValidateReleaseChecksums(m, cs, mtext)) { *failed = true; return ws(); }
    const Json* p = m.Get("prelauncher"); if (!p || p->t != 5) { Log("prelauncher: the latest release has no prelauncher"); return ws(); }
    std::vector<int> v; std::string file = p->Str("file"), sha = p->Str("sha256"); const Json* sz = p->Get("size");
    if (!ParseVer(p->Str("version"), v) || file != A(kPrelauncherExeName) || !IsHex64(sha) || !sz || sz->t != 2 || sz->n <= 0 || sz->n > (32 << 20)) { Log("prelauncher: manifest entry invalid"); *failed = true; return ws(); }
    if (!ChecksumMatch(cs, file, sha, "prelauncher")) { *failed = true; return ws(); }
    std::string ver = VerStr(v), data;
    if (!haveVer.empty() && !VerNewer(ver, haveVer)) { Log("prelauncher: %s is current (release has %s)", haveVer.c_str(), ver.c_str()); return ws(); }
    ws eu = assetUrl(file); if (eu.empty()) { Log("prelauncher: asset %s missing", file.c_str()); *failed = true; return ws(); }
    Ui ui; if (wantUi) { g_prog.done = 0; g_prog.total = (long long)sz->n; g_prog.SetStatus(L"Getting the CoD2 Online prelauncher " + W(ver) + L" ..."); ui.Start(); }
    Log("prelauncher: downloading %s (%lld bytes)", ver.c_str(), (long long)sz->n);
    bool got = HttpGet(eu, (size_t)sz->n + 1, 60000, true, data, st);
    ui.Stop(); bool cancelled = g_prog.cancel; g_prog.cancel = false; g_prog.done = 0; g_prog.total = 0;
    uint8_t d[32]; if (got) Sha256Buf(data.data(), data.size(), d);
    if (!got || data.size() != (size_t)sz->n || Hex(d, 32) != sha) { Log("prelauncher: download failed or hash mismatch (http %lu, %zu bytes%s)", st, data.size(), cancelled ? ", cancelled" : ""); *failed = true; return ws(); }
    ws dir = root + L"\\" + W(ver), stage = root + L"\\.stage-" + std::to_wstring(GetCurrentProcessId());
    RemoveTree(stage); MkDirs(stage);
    bool ok = WriteWhole(stage + L"\\" + kPrelauncherExeName, data.data(), data.size()) && WriteWhole(stage + L"\\.sha256", sha.data(), sha.size());
    if (ok) { if (DirExists(dir)) RemoveTree(dir); ok = MoveFileExW(stage.c_str(), dir.c_str(), 0) != 0; }
    if (!ok || !PrelauncherDirOk(dir)) { Log("prelauncher: install failed (error %lu)", GetLastError()); RemoveTree(stage); *failed = true; return ws(); }
    Log("prelauncher: %s installed", ver.c_str());
    return dir + L"\\" + kPrelauncherExeName;
}
// --update-only: bring the installed prelauncher (root\<version>\, where a plain start and its own self-update look) up to the
// latest release, exactly what a plain start followed by the prelauncher's self-update would do. False on a failure.
static bool UpdatePrelauncher(bool wantUi, std::string& verOut) {
    ws root = LocalRoot(); if (root.empty()) { Log("prelauncher: no cache folder (Documents not available)"); return false; }
    root += L"\\prelauncher";
    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\CoD2OnlinePrelauncherGet");
    if (mtx && WaitForSingleObject(mtx, 60000) == WAIT_TIMEOUT) { CloseHandle(mtx); mtx = nullptr; }
    ws have = NewestInstalledPrelauncherExe(root); std::string haveVer;
    if (!have.empty()) { ws d = have.substr(0, have.find_last_of(L'\\')); haveVer = A(d.substr(d.find_last_of(L'\\') + 1)); }
    MkDirs(root); bool failed = false;
    ws got = DownloadPrelauncher(root, wantUi, haveVer, &failed);
    if (mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
    ws now = got.empty() ? have : got;
    if (!now.empty()) { ws d = now.substr(0, now.find_last_of(L'\\')); verOut = A(d.substr(d.find_last_of(L'\\') + 1)); }
    return !failed;
}

// True if the prelauncher was started (the launcher then exits).
static bool OpenPrelauncher(bool wantUi, bool noNet) {
    wchar_t self[MAX_PATH * 2]; DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH * 2); if (!n || n >= MAX_PATH * 2) return false;
    ws selfPath(self, n), selfDir = selfPath.substr(0, selfPath.find_last_of(L'\\'));
    ws root = LocalRoot(); if (root.empty()) return false;
    root += L"\\prelauncher";
    ws exe = NewestInstalledPrelauncherExe(root);
    if (exe.empty()) { ws side = selfDir + L"\\" + kPrelauncherExeName; uint64_t s; if (FileSize(side, s) && s > 0) exe = side; }
    if (exe.empty() && !noNet) {
        HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\CoD2OnlinePrelauncherGet");
        if (mtx && WaitForSingleObject(mtx, 60000) == WAIT_TIMEOUT) { CloseHandle(mtx); mtx = nullptr; }
        exe = NewestInstalledPrelauncherExe(root);   // another launcher may have fetched it meanwhile
        if (exe.empty()) { MkDirs(root); exe = DownloadPrelauncher(root, wantUi); }
        if (mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
    }
    if (exe.empty()) { Log("prelauncher: none available, starting the game directly"); return false; }
    ws cmd = Quote(exe) + L" --game-exe " + Quote(selfPath);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    ws dir = exe.substr(0, exe.find_last_of(L'\\'));
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        Log("prelauncher: cannot start %s (error %lu), starting the game directly", A(exe).c_str(), GetLastError()); return false;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    WaitForInputIdle(pi.hProcess, 3000);   // let its window come up before this exe vanishes
    // tests: the hidden test runner's job ends every process in it once this exe exits, so let the stand-in finish first
    if (!EnvVar(L"COD2O_TEST_PRELAUNCH_ONLY").empty()) WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    Log("prelauncher: opened %s", A(exe).c_str());
    return true;
}
