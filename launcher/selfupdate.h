// CoD2 Online launcher: in-place self-update of the single exe (included by launcher.cpp after update.h; single TU).
// See docs\LAUNCHER.md "Launcher self-update".
//
// The private CoD2Online.exe is [launcher stub][payload chunks][index][footer] (pak_format.h). Each release carries the bare
// stub as CoD2Online-Launcher.exe, named in manifest.json under "launcher" (file, version, size, sha256). When that version is
// newer than this launcher, the exe is rebuilt next to itself: new stub + the same chunk bytes + the index with every chunk
// offset moved by the stub size difference (file contents and hashes unchanged). Then:
//   CoD2Online.exe -> CoD2Online.exe.old (a running exe may be renamed), CoD2Online.exe.new -> CoD2Online.exe,
//   cache\<old payload id> -> cache\<new payload id> (same files, so nothing is extracted again),
//   the new exe is started with the same arguments (env COD2O_LAUNCHER_UPDATED=<old version>: no second update in that run),
//   this process waits for it and returns its exit code (the prelauncher's session follows the whole run).
// CoD2Online.exe.old is deleted at the next start. Any failure: logged, the old launcher carries on as if nothing happened.
// Only with UI (a normal start; tests force it with COD2O_TEST_SELFUPDATE=1), never with --no-update/--verify-only.
#pragma once

static const char* kLauncherAsset = "CoD2Online-Launcher.exe";

// Deletes <exe>.old/.new left by an earlier update (best effort: the old image may still be running).
static void CleanSelfUpdateLeftovers(const ws& exe) {
    for (const wchar_t* suf : {L".old", L".new"}) {
        ws f = exe + suf; if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(f.c_str())) Log("launcher: removed %s", A(f).c_str());
    }
}

static bool ReadAt(HANDLE h, uint64_t off, void* d, DWORD n) {
    LARGE_INTEGER o; o.QuadPart = (LONGLONG)off; DWORD g = 0;
    return SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, d, n, &g, nullptr) && g == n;
}

// Writes `out` = stub + p's chunk bytes + moved index + footer. Returns the new payload id in newId.
static bool RebuildExe(const Payload& p, const std::string& stub, const ws& out, std::string& newId, std::string& err) {
    HANDLE src = CreateFileW(p.exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (src == INVALID_HANDLE_VALUE) { err = "cannot read this exe"; return false; }
    Footer ft; bool ok = ReadAt(src, p.exeSize - sizeof ft, &ft, sizeof ft);
    uint64_t dataStart = ft.indexOffset; for (auto& c : p.ix.chunks) dataStart = std::min(dataStart, c.offset);
    if (!ok || dataStart < 64 || dataStart > ft.indexOffset) { CloseHandle(src); err = "payload layout unreadable"; return false; }
    int64_t delta = (int64_t)stub.size() - (int64_t)dataStart;
    HANDLE dst = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (dst == INVALID_HANDLE_VALUE) { CloseHandle(src); err = "cannot create " + A(out) + " (error " + std::to_string(GetLastError()) + ")"; return false; }
    DWORD w = 0;
    ok = WriteFile(dst, stub.data(), (DWORD)stub.size(), &w, nullptr) && w == stub.size();
    std::vector<uint8_t> buf(4 << 20); uint64_t left = ft.indexOffset - dataStart, pos = dataStart;
    g_prog.done = 0; g_prog.total = (long long)left;
    while (ok && left) {
        if (g_prog.cancel) { err = "cancelled"; ok = false; break; }
        DWORD k = left > buf.size() ? (DWORD)buf.size() : (DWORD)left;
        if (!ReadAt(src, pos, buf.data(), k) || !WriteFile(dst, buf.data(), k, &w, nullptr) || w != k) { err = "copy failed (error " + std::to_string(GetLastError()) + ")"; ok = false; break; }
        pos += k; left -= k; g_prog.done += k;
    }
    Index ix = p.ix; for (auto& c : ix.chunks) c.offset = (uint64_t)((int64_t)c.offset + delta);
    std::vector<uint8_t> idx = Serialize(ix);
    Footer nf = {}; nf.indexOffset = (uint64_t)((int64_t)ft.indexOffset + delta); nf.indexSize = idx.size(); Sha256Buf(idx.data(), idx.size(), nf.indexSha);
    nf.formatVersion = kFormatVersion; memcpy(nf.magic, kMagic, 8);
    if (ok) ok = WriteFile(dst, idx.data(), (DWORD)idx.size(), &w, nullptr) && w == idx.size() && WriteFile(dst, &nf, sizeof nf, &w, nullptr) && w == sizeof nf && FlushFileBuffers(dst);
    CloseHandle(dst); CloseHandle(src);
    if (!ok) { if (err.empty()) err = "write failed"; DeleteFileW(out.c_str()); return false; }
    // check the result like a start would: footer, index hash, same files and the first and last chunk bytes
    Payload q; q.exe = out; HANDLE h = CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    bool good = false;
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz; Footer f2; std::vector<uint8_t> i2((size_t)nf.indexSize);
        if (GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart == nf.indexOffset + nf.indexSize + sizeof nf && ReadAt(h, sz.QuadPart - sizeof f2, &f2, sizeof f2) &&
            !memcmp(&f2, &nf, sizeof nf) && ReadAt(h, nf.indexOffset, i2.data(), (DWORD)i2.size()) && i2 == idx && Parse(i2.data(), i2.size(), q.ix) &&
            q.ix.files.size() == p.ix.files.size()) {
            good = true;
            HANDLE o = CreateFileW(p.exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            for (size_t ci : {(size_t)0, p.ix.chunks.size() ? p.ix.chunks.size() - 1 : (size_t)0}) {
                if (!good || p.ix.chunks.empty() || o == INVALID_HANDLE_VALUE) break;
                DWORD n = std::min<DWORD>(p.ix.chunks[ci].csize, 1 << 20); std::vector<uint8_t> a(n), b(n);
                good = ReadAt(o, p.ix.chunks[ci].offset, a.data(), n) && ReadAt(h, q.ix.chunks[ci].offset, b.data(), n) && a == b;
            }
            if (o != INVALID_HANDLE_VALUE) CloseHandle(o);
        }
        CloseHandle(h);
    }
    if (!good) { err = "the rebuilt exe failed verification"; DeleteFileW(out.c_str()); return false; }
    newId = Hex(nf.indexSha, 8); return true;
}

// Returns true when a new exe ran (exitCode = its exit code): the caller returns that at once.
// failed (optional, for --update-only): set when an update was due or could not be checked and did not get done.
static bool LauncherSelfUpdate(const Payload& p, const ws& cacheRoot, bool wantUi, DWORD& exitCode, bool* failed = nullptr) {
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

    // room for a second copy of the exe on its volume
    ws dir = p.exe.substr(0, p.exe.find_last_of(L'\\') + 1); ULARGE_INTEGER freeB;
    if (GetDiskFreeSpaceExW(dir.c_str(), &freeB, nullptr, nullptr) && freeB.QuadPart < (ULONGLONG)p.exeSize + (256ull << 20)) {
        Log("launcher: update %s skipped: not enough free space next to the exe (%llu MB free, %llu MB needed)", ver.c_str(),
            (unsigned long long)(freeB.QuadPart >> 20), (unsigned long long)((p.exeSize >> 20) + 256)); *failed = true; return false;
    }
    Ui ui; if (wantUi) { g_prog.done = 0; g_prog.total = (long long)sz->n; g_prog.SetStatus(ws(L"Updating CoD2 Online launcher ") + LAUNCHER_VERSION_W + L" -> " + W(ver) + L" ..."); ui.Start(); }
    std::string stub; bool okDl = HttpGet(eu, (size_t)sz->n + 1, 60000, true, stub, st);
    uint8_t d[32]; if (okDl) Sha256Buf(stub.data(), stub.size(), d);
    if (!okDl || stub.size() != (size_t)sz->n || Hex(d, 32) != sha || stub.compare(0, 2, "MZ") != 0) {
        ui.Stop(); g_prog.cancel = false; Log("launcher: download failed or hash mismatch (http %lu, %zu bytes)", st, stub.size()); *failed = true; return false;
    }
    if (stub.size() >= sizeof(Footer) && !memcmp(stub.data() + stub.size() - 8, kMagic, 8)) { ui.Stop(); Log("launcher: downloaded stub carries a payload, rejected"); *failed = true; return false; }
    g_prog.SetStatus(ws(L"Updating CoD2 Online launcher to ") + W(ver) + L" (rewriting the exe) ...");
    ws exe = p.exe, neu = exe + L".new", old = exe + L".old"; std::string newId, err;
    DeleteFileW(neu.c_str());
    bool built = RebuildExe(p, stub, neu, newId, err);
    ui.Stop(); g_prog.cancel = false; g_prog.done = 0; g_prog.total = 0;
    if (!built) { Log("launcher: update to %s failed: %s", ver.c_str(), err.c_str()); *failed = true; return false; }
    SetFileAttributesW(old.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(old.c_str());
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) { Log("launcher: cannot rename the running exe (error %lu)", GetLastError()); DeleteFileW(neu.c_str()); *failed = true; return false; }
    if (!MoveFileExW(neu.c_str(), exe.c_str(), 0)) {
        Log("launcher: cannot put the new exe in place (error %lu), restoring", GetLastError());
        MoveFileExW(old.c_str(), exe.c_str(), 0); DeleteFileW(neu.c_str()); *failed = true; return false;
    }
    Log("launcher: updated %s -> %s in place (payload id %s -> %s)", LAUNCHER_VERSION, ver.c_str(), p.id.c_str(), newId.c_str());
    // the extracted game files stay valid: only the chunk offsets changed
    ws oc = cacheRoot + L"\\" + W(p.id), nc = cacheRoot + L"\\" + W(newId);
    if (DirExists(oc) && !DirExists(nc)) {
        HANDLE mtx = CreateMutexW(nullptr, FALSE, (L"Local\\CoD2OnlineExtract-" + W(p.id)).c_str());
        if (mtx && WaitForSingleObject(mtx, 10000) != WAIT_TIMEOUT) {
            if (MoveFileExW(oc.c_str(), nc.c_str(), 0)) Log("launcher: cache %s kept as %s", A(oc).c_str(), A(nc).c_str());
            else Log("launcher: cache rename failed (error %lu): the game files are extracted again", GetLastError());
            ReleaseMutex(mtx);
        }
        if (mtx) CloseHandle(mtx);
    }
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
