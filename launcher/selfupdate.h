// CoD2 Online launcher: in-place self-update of the exe (included by launcher.cpp after update.h; single TU).
// See docs\LAUNCHER.md "Launcher self-update".
//
// CoD2Online.exe is the release asset CoD2Online-Launcher.exe byte for byte, so its code signature stays valid; the mod blob,
// the index and the trailer are in CoD2Online.dat (cod2pack.h). manifest.json names the asset under "launcher" (file, version,
// size, sha256). When that version is newer than this launcher:
//   CoD2Online.exe -> CoD2Online.exe.old (a running exe may be renamed), CoD2Online.exe.new -> CoD2Online.exe,
//   the new exe is started with the same arguments (env COD2O_LAUNCHER_UPDATED=<old version>: no second update in that run),
//   this process waits for it and returns its exit code (the prelauncher's session follows the whole run).
// The .dat and the .bin parts are not touched. The .old files are deleted at the next start. Any failure: logged, the old
// launcher carries on as if nothing happened.
// Launchers up to 0.3.8 write [new launcher][mod blob][index][trailer] into the exe; the first start moves that data out (MoveDataOut).
// Only with UI (a normal start; tests force it with COD2O_TEST_SELFUPDATE=1), never with --no-update/--verify-only.
#pragma once

static const char* kLauncherAsset = "CoD2Online-Launcher.exe";

// A running exe can be renamed but not deleted. During an update two can run: the one before the update waits for the new one,
// which moves its data out. So there is more than one name.
static ws OldName(const ws& exe, int i) { return exe + L".old" + (i ? std::to_wstring(i) : ws()); }
static const int kOldNames = 4;
// Deletes what an earlier update left (best effort: the old image may still be running).
static void CleanSelfUpdateLeftovers(const Payload& p) {
    std::vector<ws> left{p.exe + L".new", p.dat + L".new"};
    for (int i = 0; i < kOldNames; i++) left.push_back(OldName(p.exe, i));
    for (auto& f : left) {
        if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(f.c_str())) Log("launcher: removed %s", A(f).c_str());
    }
}
// Writes a new file and reads it back.
static bool WriteNew(const ws& file, const std::vector<std::pair<const void*, size_t>>& parts) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { Log("launcher: cannot write %s (error %lu)", A(file).c_str(), GetLastError()); return false; }
    Sha256 s; bool ok = true; uint64_t total = 0, size = 0;
    for (auto& part : parts) {
        DWORD w = 0; s.update(part.first, part.second); total += part.second;
        ok = ok && WriteFile(h, part.first, (DWORD)part.second, &w, nullptr) && w == part.second;
    }
    ok = ok && FlushFileBuffers(h);
    DWORD e = GetLastError(); CloseHandle(h);
    uint8_t d[32]; s.final(d); std::string hex;
    if (ok && HashFile(file, size, hex) && size == total && hex == Hex(d, 32)) return true;
    Log("launcher: writing %s failed (error %lu)", A(file).c_str(), e); DeleteFileW(file.c_str()); return false;
}
static bool Rename(const char* what, const ws& from, const ws& to) {
    if (busyfile::Retry(Log, std::string("launcher: ") + what, [&] { return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0; })) return true;
    Log("launcher: %s failed (error %lu)", what, GetLastError()); return false;
}
// <exe>.new becomes the exe; the running one is kept as .old.
static bool SwapExe(const ws& exe) {
    ws old;
    for (int i = 0; i < kOldNames; i++) {
        old = OldName(exe, i); SetFileAttributesW(old.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(old.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) break;
    }
    if (!Rename("rename the running exe to .old", exe, old)) return false;
    if (Rename("put the new exe in place", exe + L".new", exe)) return true;
    Rename("restore the old exe", old, exe);
    return false;
}
// The data behind the launcher in the exe goes to the .dat, and the exe becomes the released launcher again: bytes behind a code
// signature make it worthless. Not possible (read-only folder, disk full): the game starts from the exe as it is.
static void MoveDataOut(Payload& p) {
    if (!p.inExe) return;
    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\CoD2OnlineMoveData");   // a server and a game can start at the same moment
    if (mtx) WaitForSingleObject(mtx, 15000);
    Payload now; bool same = OpenPayload(now);
    if (same && !now.inExe) p = now;   // the other one has done it
    else if (same) {
        std::string exe = ReadWholeFile(p.exe); size_t n = (size_t)now.dataStart;
        // the .dat first: when this is cut off, the exe still has everything and the next start does it again
        bool ok = exe.size() == n + now.tr.overlaySize &&
                  WriteNew(p.dat + L".new", {{exe.data() + n, exe.size() - n}}) && WriteNew(p.exe + L".new", {{exe.data(), n}}) &&
                  Rename("put the .dat in place", p.dat + L".new", p.dat) && SwapExe(p.exe);
        if (ok) { p.inExe = false; p.dataStart = 0; Log("launcher: mod files and index moved from the exe to %s; the exe is the released launcher again (%zu bytes)", A(p.dat).c_str(), n); }
        else { DeleteFileW((p.dat + L".new").c_str()); DeleteFileW((p.exe + L".new").c_str()); Log("launcher: mod files and index stay in the exe for now"); }
    }
    if (mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
}

// Returns true when a new exe ran (exitCode = its exit code): the caller returns that at once.
// failed (optional, for --update-only): set when an update was due or could not be checked and did not get done.
static bool LauncherSelfUpdate(const Payload& p, bool wantUi, DWORD& exitCode, bool* failed = nullptr) {
    bool dummy = false; if (!failed) failed = &dummy;
    ws api = W(kApiUrl), testHost; ws t = EnvVar(L"COD2O_TEST_UPDATE_URL");
    if (!t.empty()) { api = t; bool hs; ws pq; INTERNET_PORT po; UrlParts(t, hs, testHost, po, pq); testHost = Lower(testHost); }
    std::string body; DWORD st = 0; Json j;
    if (!HttpGet(api, 1 << 20, kCheckBudgetMs, false, body, st) || !JParse(body, j) || j.t != 5) { Log("launcher: release feed unavailable (http %lu)", st); *failed = true; return false; }
    const Json* assets = j.Get("assets"); if (!assets || assets->t != 4) { *failed = true; return false; }
    auto assetUrl = [&](const std::string& name) -> ws {
        for (auto& a : assets->a) if (a.Str("name") == name) { ws u = W(a.Str("browser_download_url")); if (AssetUrlOk(u, testHost)) return u; }
        return ws();
    };
    ws mu = assetUrl("manifest.json"); std::string mtext;
    if (mu.empty() || !HttpGet(mu, 256 << 10, kCheckBudgetMs, false, mtext, st)) { Log("launcher: manifest unavailable (http %lu)", st); *failed = true; return false; }
    Json m; if (!JParse(mtext, m) || m.t != 5) { *failed = true; return false; }
    const Json* l = m.Get("launcher"); if (!l || l->t != 5) { Log("launcher: release has no launcher entry"); return false; }
    std::vector<int> v; std::string file = l->Str("file"), sha = l->Str("sha256"); const Json* sz = l->Get("size");
    if (!ParseVer(l->Str("version"), v) || file != kLauncherAsset || !IsHex64(sha) || !sz || sz->t != 2 || sz->n < 4096 || sz->n > (32 << 20)) { Log("launcher: manifest entry invalid"); *failed = true; return false; }
    std::string ver = VerStr(v);
    if (!VerNewer(ver, LAUNCHER_VERSION)) { Log("launcher: %s is current (release has %s)", LAUNCHER_VERSION, ver.c_str()); return false; }
    ws eu = assetUrl(file); if (eu.empty()) { Log("launcher: asset %s missing", file.c_str()); *failed = true; return false; }

    if (p.inExe) { Log("launcher: update %s skipped: the files next to the exe cannot be written", ver.c_str()); *failed = true; return false; }
    Ui ui; if (wantUi) { g_prog.done = 0; g_prog.total = (long long)sz->n; g_prog.SetStatus(ws(L"Updating CoD2 Online launcher ") + LAUNCHER_VERSION_W + L" -> " + W(ver) + L" ..."); ui.Start(); }
    std::string stub; bool okDl = HttpGet(eu, (size_t)sz->n + 1, 60000, true, stub, st);
    uint8_t d[32]; if (okDl) Sha256Buf(stub.data(), stub.size(), d);
    if (!okDl || stub.size() != (size_t)sz->n || Hex(d, 32) != sha || stub.compare(0, 2, "MZ") != 0) {
        ui.Stop(); g_prog.cancel = false; Log("launcher: download failed or hash mismatch (http %lu, %zu bytes)", st, stub.size()); *failed = true; return false;
    }
    if (stub.size() >= sizeof(Footer) && !memcmp(stub.data() + stub.size() - 8, kMagic, 8)) { ui.Stop(); Log("launcher: downloaded stub carries a payload, rejected"); *failed = true; return false; }
    ui.Stop(); g_prog.cancel = false; g_prog.done = 0; g_prog.total = 0;
    ws exe = p.exe, neu = exe + L".new";
    bool written = WriteNew(neu, {{stub.data(), stub.size()}});
    if (written) TestHoldFile(neu);
    if (!written || !SwapExe(exe)) { DeleteFileW(neu.c_str()); Log("launcher: update to %s not installed, this version carries on", ver.c_str()); *failed = true; return false; }
    Log("launcher: updated %s -> %s in place (.dat and .bin parts untouched)", LAUNCHER_VERSION, ver.c_str());
    // run the new exe with the same command line; this process only waits and passes its exit code on
    SetEnvironmentVariableW(L"COD2O_LAUNCHER_UPDATED", W(std::string(LAUNCHER_VERSION)).c_str());
    ws cmd = GetCommandLineW(); std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    wchar_t cwd[MAX_PATH * 2]; DWORD cn = GetCurrentDirectoryW(MAX_PATH * 2, cwd);
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, TRUE, 0, nullptr, cn ? cwd : nullptr, &si, &pi)) {
        Log("launcher: cannot start the updated exe (error %lu)", GetLastError());
        SetEnvironmentVariableW(L"COD2O_LAUNCHER_UPDATED", nullptr); return false;   // carry on with this (old) launcher
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
