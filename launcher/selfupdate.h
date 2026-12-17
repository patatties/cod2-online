// CoD2 Online launcher: in-place self-update of the single exe (included by launcher.cpp after update.h; single TU).
// See docs\LAUNCHER.md "Launcher self-update".
//
// The private CoD2Online.exe is [launcher stub][payload: mod blob][vanilla index][Trailer] (cod2pack.h). Each release
// carries the bare stub as CoD2Online-Launcher.exe, named in manifest.json under "launcher" (file, version, size, sha256),
// plus the mod package (manifest.json "package", file list). When the stub is newer than this launcher and/or the release's
// mod is newer than the mod blob inside this exe (or a valid newer mod dir is installed in the cache), the exe is rebuilt
// next to itself:
//   - stub-only: new stub + the same overlay bytes (index and .bin parts untouched, payload id unchanged);
//   - mod update: new stub (or the current stub) + a new mod blob built from the verified package/cache dir + the vanilla
//     index re-serialised with the new modVersion + a new Trailer (new mod blob hash, index hash, repackVersion, modVersion;
//     buildId and every .bin size/hash stay exactly the same, the .bin parts are never opened for writing).
// Then: CoD2Online.exe -> CoD2Online.exe.old (a running exe may be renamed), CoD2Online.exe.new -> CoD2Online.exe,
//   cache\<old payload id> -> cache\<new payload id> (best effort), the new exe is started with the same command line
//   (env COD2O_LAUNCHER_UPDATED / COD2O_SELFUPDATE_CHAIN: limits a stub update + mod fold to one chain), this process
//   waits for it and returns its exit code. CoD2Online.exe.old is deleted at the next start. Any failure: logged, the old
//   launcher carries on as if nothing happened (the mod cache stays the fallback).
// Only with UI (a normal start; tests force it with COD2O_TEST_SELFUPDATE=1), never with --no-update/--verify-only.
#pragma once

static const char* kLauncherAsset = "CoD2Online-Launcher.exe";

// Deletes <exe>.old*.old/.new left by an earlier update (best effort: the old image may still be running).
static void CleanSelfUpdateLeftovers(const ws& exe) {
    for (const wchar_t* suf : {L".new"}) {
        ws f = exe + suf; if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(f.c_str())) Log("launcher: removed %s", A(f).c_str());
    }
    // A chained update (old stub -> new stub -> embedded mod) keeps the previous exe as .old, .old2, ...
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((exe + L".old*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    ws dir = exe.substr(0, exe.find_last_of(L'\\') + 1);
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ws f = dir + fd.cFileName;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(f.c_str())) Log("launcher: removed %s", A(f).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool ReadAt(HANDLE h, uint64_t off, void* d, DWORD n) {
    LARGE_INTEGER o; o.QuadPart = (LONGLONG)off; DWORD g = 0;
    return SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, d, n, &g, nullptr) && g == n;
}

static uint64_t SelfUpdateChain() {
    ws v = EnvVar(L"COD2O_SELFUPDATE_CHAIN"); if (v.empty()) return 0;
    return (uint64_t)_wtoi64(v.c_str());
}

// Writes `out` = new stub + the unchanged overlay (mod blob + index + trailer). All overlay offsets are relative
// to the overlay start, so the index and the .bin parts need no changes. Returns the payload id in newId.
static bool RebuildExe(const Payload& p, const std::string& stub, const ws& out, std::string& newId, std::string& err) {
    HANDLE src = CreateFileW(p.exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (src == INVALID_HANDLE_VALUE) { err = "cannot read this exe"; return false; }
    uint64_t overlaySize = p.tr.overlaySize;
    if (p.stubSize + overlaySize != p.exeSize || overlaySize < sizeof(cod2p::Trailer) || p.stubSize < 64) {
        CloseHandle(src); err = "payload layout unreadable"; return false;
    }
    Log("launcher: rebuilding exe: stub %llu -> %zu bytes, overlay %llu bytes, exe %llu -> %llu bytes",
        (unsigned long long)p.stubSize, stub.size(), (unsigned long long)overlaySize, (unsigned long long)p.exeSize,
        (unsigned long long)((uint64_t)stub.size() + overlaySize));
    HANDLE dst = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (dst == INVALID_HANDLE_VALUE) { CloseHandle(src); err = "cannot create " + A(out) + " (error " + std::to_string(GetLastError()) + ")"; return false; }
    DWORD w = 0;
    bool ok = WriteFile(dst, stub.data(), (DWORD)stub.size(), &w, nullptr) && w == stub.size();
    std::vector<uint8_t> buf(4u << 20); uint64_t left = overlaySize, pos = p.stubSize;
    g_prog.done = 0; g_prog.total = (long long)left;
    while (ok && left) {
        if (g_prog.cancel) { err = "cancelled"; ok = false; break; }
        DWORD k = left > buf.size() ? (DWORD)buf.size() : (DWORD)left;
        if (!ReadAt(src, pos, buf.data(), k) || !WriteFile(dst, buf.data(), k, &w, nullptr) || w != k) { err = "copy failed (error " + std::to_string(GetLastError()) + ")"; ok = false; break; }
        pos += k; left -= k; g_prog.done += k;
    }
    if (ok) ok = FlushFileBuffers(dst);
    CloseHandle(dst); CloseHandle(src);
    if (!ok) { if (err.empty()) err = "write failed"; DeleteFileW(out.c_str()); return false; }
    // check the result like a start would: size, trailer, overlay hash and vanilla index hash
    bool good = false;
    HANDLE h = CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz; cod2p::Trailer t2{};
        std::vector<uint8_t> i2((size_t)p.tr.vanIdxSize);
        if (GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart == (uint64_t)stub.size() + overlaySize &&
            ReadAt(h, (uint64_t)sz.QuadPart - sizeof t2, &t2, sizeof t2) && cod2p::TrailerValid(t2) &&
            t2.overlaySize == overlaySize && !memcmp(t2.sha, p.tr.sha, 32) &&
            ReadAt(h, (uint64_t)stub.size() + t2.vanIdxOff, i2.data(), (DWORD)i2.size())) {
            uint8_t d[32]; Sha256 s; s.update(i2.data(), i2.size()); s.final(d);
            good = !memcmp(d, t2.vanIdxSha, 32);
            if (good) { std::vector<uint8_t> f((size_t)std::min<size_t>(stub.size(), 1 << 20)); good = ReadAt(h, 0, f.data(), (DWORD)f.size()) && !memcmp(f.data(), stub.data(), f.size()); }
        }
        CloseHandle(h);
    }
    if (!good) { err = "the rebuilt exe failed verification"; DeleteFileW(out.c_str()); return false; }
    newId = Hex(p.tr.sha, 8); return true;
}

// ------------------------------------------------------------------ mod blob from cache dir / package
static bool BuildModBlobFromFiles(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files, const std::string& ver,
                                  std::vector<uint8_t>& blob, std::string& err) {
    if (files.empty() || files.size() > 16) { err = "no mod files"; return false; }
    std::vector<cod2p::Entry> ents; std::vector<std::vector<uint8_t>> conts;
    for (auto& f : files) {
        cod2p::Entry e; e.path = f.first; e.size = f.second.size();
        Sha256Buf(f.second.data(), f.second.size(), e.sha);
        ents.push_back(e); conts.push_back(f.second);
    }
    blob = cod2p::SerializeModBlob(ents, conts, ver);
    return !blob.empty();
}
static bool BuildModBlobFromModDir(const ModDir& m, const std::string& ver, std::vector<uint8_t>& blob, std::string& err) {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    for (auto& f : m.files) {
        std::string d = ReadWholeFile(m.dir + L"\\" + W(f.path));
        if (d.size() != f.size) { err = "cannot read " + f.path; return false; }
        std::string hx = ShaHex(d.data(), d.size());
        if (hx != f.sha) { err = "hash changed for " + f.path; return false; }
        files.emplace_back(f.path, std::vector<uint8_t>(d.begin(), d.end()));
    }
    return BuildModBlobFromFiles(files, ver, blob, err);
}
static bool BuildModBlobFromPackage(const ModDir& m, const std::string& pkg, const std::string& ver, std::vector<uint8_t>& blob, std::string& err) {
    std::vector<std::pair<std::string, std::string>> ents;
    if (!ParsePackage(pkg, ents) || ents.size() != m.files.size()) { err = "package content does not match the manifest"; return false; }
    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    for (auto& f : m.files) {
        const std::string* data = nullptr;
        for (auto& e : ents) { std::string p = e.first; for (auto& c : p) if (c == '/') c = '\\'; if (Lower(W(p)) == Lower(W(f.path))) data = &e.second; }
        if (!data || data->size() != f.size || ShaHex(data->data(), data->size()) != f.sha) { err = "package file " + f.path + " does not match the manifest"; return false; }
        files.emplace_back(f.path, std::vector<uint8_t>(data->begin(), data->end()));
    }
    return BuildModBlobFromFiles(files, ver, blob, err);
}

// Writes `out` = stub + new mod blob + vanilla index (same files, new modVersion) + new Trailer (same buildId and .bin
// sizes/hashes, new modVersion/repackVersion/overlay hashes). Returns the new payload id in newId.
static bool RebuildExeOverlay(const Payload& p, const std::string& stub, const std::vector<uint8_t>& modBlob, const std::string& newVer,
                              const ws& out, std::string& newId, std::string& err) {
    cod2p::ModBlobHdr mh{}; std::vector<cod2p::Entry> me; size_t mds = 0;
    if (modBlob.size() > (64u << 20) || !cod2p::ParseModBlob(modBlob.data(), modBlob.size(), mh, me, mds) || mh.modVersion != newVer) {
        err = "new mod blob invalid"; return false;
    }
    cod2p::Index nix = p.ix; nix.modVersion = newVer;
    std::vector<uint8_t> idx = cod2p::SerializeIndex(nix);
    uint8_t idxSha[32]; Sha256Buf(idx.data(), idx.size(), idxSha);
    cod2p::Trailer t2 = p.tr;
    t2.modOff = 0; t2.modSize = modBlob.size(); Sha256Buf(modBlob.data(), modBlob.size(), t2.modSha);
    t2.vanIdxOff = modBlob.size(); t2.vanIdxSize = idx.size(); memcpy(t2.vanIdxSha, idxSha, 32);
    t2.overlaySize = (uint64_t)modBlob.size() + idx.size() + sizeof(cod2p::Trailer);
    strncpy_s(t2.repackVersion, newVer.c_str(), _TRUNCATE);
    strncpy_s(t2.modVersion, newVer.c_str(), _TRUNCATE);
    cod2p::SealTrailer(t2);
    uint64_t total = (uint64_t)stub.size() + t2.overlaySize;
    Log("launcher: rebuilding exe with embedded mod %s: stub %llu -> %zu bytes, mod blob %zu bytes, overlay %llu -> %llu bytes, exe %llu -> %llu bytes",
        newVer.c_str(), (unsigned long long)p.stubSize, stub.size(), modBlob.size(), (unsigned long long)p.tr.overlaySize,
        (unsigned long long)t2.overlaySize, (unsigned long long)p.exeSize, (unsigned long long)total);

    HANDLE dst = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (dst == INVALID_HANDLE_VALUE) { err = "cannot create " + A(out) + " (error " + std::to_string(GetLastError()) + ")"; return false; }
    DWORD w = 0;
    bool ok = WriteFile(dst, stub.data(), (DWORD)stub.size(), &w, nullptr) && w == stub.size();
    g_prog.done = 0; g_prog.total = (long long)t2.overlaySize;
    if (ok) { ok = WriteFile(dst, modBlob.data(), (DWORD)modBlob.size(), &w, nullptr) && w == modBlob.size(); g_prog.done += modBlob.size(); }
    if (ok) { ok = WriteFile(dst, idx.data(), (DWORD)idx.size(), &w, nullptr) && w == idx.size(); g_prog.done += idx.size(); }
    if (ok) { ok = WriteFile(dst, &t2, sizeof t2, &w, nullptr) && w == sizeof t2; g_prog.done += sizeof t2; }
    if (ok) ok = FlushFileBuffers(dst);
    CloseHandle(dst);
    if (!ok) { if (err.empty()) err = "write failed (error " + std::to_string(GetLastError()) + ")"; DeleteFileW(out.c_str()); return false; }

    // Verify the new exe exactly as a start would: layout, trailer, mod blob, index, version fields, stub and the
    // vanilla part's build id + every .bin size/hash (must be unchanged).
    bool good = false;
    HANDLE h = CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz; cod2p::Trailer v{};
        if (GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart == total &&
            ReadAt(h, total - sizeof v, &v, sizeof v) && cod2p::TrailerValid(v) && !memcmp(v.sha, t2.sha, 32) &&
            v.overlaySize == t2.overlaySize && v.modSize == modBlob.size() && v.vanIdxOff == modBlob.size() &&
            v.vanIdxOff + v.vanIdxSize + sizeof v == v.overlaySize && v.buildId[0] == p.tr.buildId[0] && !memcmp(v.buildId, p.tr.buildId, 16) &&
            v.binCount == p.tr.binCount && v.vanRawBytes == p.tr.vanRawBytes && !memcmp(v.binBase, p.tr.binBase, sizeof v.binBase) &&
            !strcmp(v.modVersion, newVer.c_str()) && !strcmp(v.repackVersion, newVer.c_str())) {
            bool binsSame = true;
            for (uint32_t i = 0; i < v.binCount && binsSame; i++)
                binsSame = v.binSize[i] == p.tr.binSize[i] && !memcmp(v.binSha[i], p.tr.binSha[i], 32);
            std::vector<uint8_t> mb((size_t)v.modSize), ib((size_t)v.vanIdxSize);
            good = binsSame && ReadAt(h, stub.size() + v.modOff, mb.data(), (DWORD)mb.size()) &&
                   ShaHex(mb.data(), mb.size()) == Hex(v.modSha, 32) &&
                   ReadAt(h, stub.size() + v.vanIdxOff, ib.data(), (DWORD)ib.size()) &&
                   ShaHex(ib.data(), ib.size()) == Hex(v.vanIdxSha, 32);
            if (good) {
                cod2p::ModBlobHdr vh{}; std::vector<cod2p::Entry> ve; size_t vds = 0;
                cod2p::Index vix;
                good = cod2p::ParseModBlob(mb.data(), mb.size(), vh, ve, vds) && !strcmp(vh.modVersion, newVer.c_str()) && ve.size() == mh.count &&
                       cod2p::ParseIndex(ib.data(), ib.size(), vix) && vix.modVersion == newVer && vix.files.size() == p.ix.files.size();
            }
            if (good) { std::vector<uint8_t> head((size_t)std::min<size_t>(stub.size(), 1 << 20)); good = ReadAt(h, 0, head.data(), (DWORD)head.size()) && !memcmp(head.data(), stub.data(), head.size()); }
        }
        CloseHandle(h);
    }
    if (!good) { err = "the rebuilt exe failed verification"; DeleteFileW(out.c_str()); return false; }
    newId = Hex(t2.sha, 8); return true;
}

static void MigrateCacheDir(const ws& cacheRoot, const std::string& oldId, const std::string& newId) {
    if (oldId == newId || oldId.empty() || newId.empty()) return;
    ws o = cacheRoot + L"\\" + W(oldId), n = cacheRoot + L"\\" + W(newId);
    if (DirExists(o) && !DirExists(n)) {
        if (MoveFileExW(o.c_str(), n.c_str(), 0)) Log("launcher: cache %s -> %s", oldId.c_str(), newId.c_str());
        else Log("launcher: cache rename failed (error %lu), the new id will be prepared fresh", GetLastError());
    }
}

// Returns true when a new exe ran (exitCode = its exit code): the caller returns that at once.
// failed (optional, for --update-only): set when an update was due or could not be checked and did not get done.
static bool LauncherSelfUpdate(const Payload& p, const ws& cacheRoot, bool wantUi, DWORD& exitCode, bool* failed = nullptr, const ws& preferredModRoot = ws()) {
    bool dummy = false; if (!failed) failed = &dummy;
    if (SelfUpdateChain() >= 3) { Log("launcher: update chain limit reached, not updating again in this run"); *failed = true; return false; }
    std::string embedded = p.tr.modVersion[0] ? std::string(p.tr.modVersion) : p.ix.modVersion;
    if (embedded.empty()) embedded = "0";

    // Installed mod dirs in the cache (Documents\My Games\CoD2-Online\cache\mod, or <--cache-dir>\..\mod): a newer valid
    // one is folded into the exe even without a release (cache fallback / migration).
    ws modRoots[3]; int nRoots = 0;
    auto addRoot = [&](ws r) { if (r.empty() || nRoots >= 3) return; for (int i = 0; i < nRoots; i++) if (modRoots[i] == r) return; modRoots[nRoots++] = r; };
    addRoot(preferredModRoot);   // the mod root this run's UpdateCheck uses (--cache-dir aware)
    ws henv = EnvVar(L"COD2ONLINE_HOME");   // tests: HOME can differ from COD2O_LOCAL_ROOT
    if (!henv.empty()) { while (!henv.empty() && (henv.back() == L'\\' || henv.back() == L'/')) henv.pop_back(); addRoot(henv + L"\\cache\\mod"); }
    ws hr = LocalRoot(); if (!hr.empty()) addRoot(hr + L"\\mod");
    size_t sl = cacheRoot.find_last_of(L'\\');
    if (sl != ws::npos) addRoot(cacheRoot.substr(0, sl) + L"\\mod");
    ModDir bestLocal;
    for (int i = 0; i < nRoots; i++) {
        ModDir cand; if (FindInstalled(modRoots[i], embedded, cand, false) && (bestLocal.dir.empty() || VerNewer(cand.ver, bestLocal.ver))) bestLocal = cand;
    }

    ws api = W(kApiUrl), testHost; ws t = EnvVar(L"COD2O_TEST_UPDATE_URL");
    if (!t.empty()) { api = t; bool hs; ws pq; INTERNET_PORT po; UrlParts(t, hs, testHost, po, pq); testHost = Lower(testHost); }
    std::string body; DWORD st = 0; Json j;
    bool feedOk = HttpGet(api, 1 << 20, kCheckBudgetMs, false, body, st) && JParse(body, j) && j.t == 5;
    if (!feedOk) Log("launcher: release feed unavailable (http %lu)", st);
    const Json* assets = feedOk ? j.Get("assets") : nullptr;
    if (feedOk && (!assets || assets->t != 4)) { Log("launcher: release has no assets"); feedOk = false; }
    auto assetUrl = [&](const std::string& name) -> ws {
        if (!assets) return ws();
        for (auto& a : assets->a) if (a.Str("name") == name) { ws u = W(a.Str("browser_download_url")); if (AssetUrlOk(u, testHost)) return u; }
        return ws();
    };

    bool stubNewer = false, usePkg = false;
    std::string ver, stubSha, stubUrlStr, mtext;
    uint64_t stubSize = 0;
    ModDir rm; Checksums cs;

    if (feedOk) {
        ws mu = assetUrl("manifest.json");
        if (mu.empty() || !(feedOk = HttpGet(mu, 256 << 10, kCheckBudgetMs, false, mtext, st))) Log("launcher: manifest unavailable (http %lu)", st);
        else {
            Json m; if (!JParse(mtext, m) || m.t != 5) { Log("launcher: manifest unreadable"); feedOk = false; }
            else if (!FetchChecksums(j, testHost, cs)) feedOk = false;
            else if (!ValidateReleaseChecksums(m, cs, mtext)) feedOk = false;
            else {
                const Json* l = m.Get("launcher");
                if (l && l->t == 5) {
                    std::vector<int> v; std::string file = l->Str("file"), sha = l->Str("sha256"); const Json* sz = l->Get("size");
                    bool stubAlready = !EnvVar(L"COD2O_LAUNCHER_UPDATED").empty();   // this chain already swapped the stub (e.g. old stub -> new stub); only fold a newer mod now
                    if (!ParseVer(l->Str("version"), v) || file != kLauncherAsset || !IsHex64(sha) || !sz || sz->t != 2 || sz->n < 4096 || sz->n > (32 << 20)) { Log("launcher: manifest entry invalid"); feedOk = false; }
                    else if (!stubAlready && VerNewer(VerStr(v), LAUNCHER_VERSION)) {
                        if (!ChecksumMatch(cs, file, sha, "launcher")) feedOk = false;
                        else {
                            ws eu = assetUrl(file);
                            if (eu.empty()) { Log("launcher: asset %s missing", file.c_str()); feedOk = false; }
                            else { stubNewer = true; ver = VerStr(v); stubSha = sha; stubSize = (uint64_t)sz->n; stubUrlStr = A(eu); }
                        }
                    }
                }
                if (feedOk && ParseManifest(mtext, rm)) {
                    std::vector<int> tagv; ParseVer(j.Str("tag_name"), tagv);
                    if (VerStr(tagv) != rm.ver) { Log("launcher: manifest version %s != tag %s", rm.ver.c_str(), j.Str("tag_name").c_str()); feedOk = false; }
                    else if (VerNewer(rm.ver, embedded) && (bestLocal.dir.empty() || VerNewer(rm.ver, bestLocal.ver) || rm.ver == bestLocal.ver)) {
                        if (!ChecksumMatch(cs, rm.pkg, rm.pkgSha, "package")) feedOk = false;
                        else usePkg = true;
                    }
                }
            }
        }
    }
    // A bad/absent feed never invalidates a newer valid mod dir already in the cache (offline fold), but the local dir
    // is only used when the release itself did not offer a newer mod.
    bool modUpdate = false; std::string targetVer;
    if (usePkg) { modUpdate = true; targetVer = rm.ver; }
    else if (!bestLocal.dir.empty() && VerNewer(bestLocal.ver, embedded)) { modUpdate = true; targetVer = bestLocal.ver; }
    if (!stubNewer && !modUpdate) {
        if (feedOk) Log("launcher: %s is current (release has %s); embedded mod %s is current (release has %s)", LAUNCHER_VERSION, ver.empty() ? LAUNCHER_VERSION : ver.c_str(), embedded.c_str(), rm.ver.empty() ? embedded.c_str() : rm.ver.c_str());
        return false;
    }

    // room for a second copy of the exe on its volume
    ws dir = p.exe.substr(0, p.exe.find_last_of(L'\\') + 1); ULARGE_INTEGER freeB;
    if (GetDiskFreeSpaceExW(dir.c_str(), &freeB, nullptr, nullptr) && freeB.QuadPart < (ULONGLONG)p.exeSize + (256ull << 20)) {
        Log("launcher: update skipped: not enough free space next to the exe (%llu MB free, %llu MB needed)",
            (unsigned long long)(freeB.QuadPart >> 20), (unsigned long long)((p.exeSize >> 20) + 256)); *failed = true; return false;
    }

    Ui ui; bool uiOn = false;
    auto uiStart = [&](long long total, const ws& status) {
        if (!wantUi) return;
        if (!uiOn) { g_prog.done = 0; g_prog.total = total; g_prog.SetStatus(status); ui.Start(); uiOn = true; }
        else { g_prog.done = 0; g_prog.total = total; g_prog.SetStatus(status); }
    };
    auto uiStop = [&]() { if (uiOn) { ui.Stop(); uiOn = false; } g_prog.cancel = false; g_prog.done = 0; g_prog.total = 0; };

    std::string stub;
    if (stubNewer) {
        uiStart((long long)stubSize, ws(L"Updating CoD2 Online launcher ") + LAUNCHER_VERSION_W + L" -> " + W(ver) + L" ...");
        bool okDl = HttpGet(W(stubUrlStr), (size_t)stubSize + 1, 60000, true, stub, st);
        uint8_t d[32]; if (okDl) Sha256Buf(stub.data(), stub.size(), d);
        if (!okDl || stub.size() != (size_t)stubSize || Hex(d, 32) != stubSha || stub.compare(0, 2, "MZ") != 0) {
            uiStop(); Log("launcher: stub download failed or hash mismatch (http %lu, %zu bytes)", st, stub.size()); *failed = true; return false;
        }
        if (stub.size() >= sizeof(Footer) && !memcmp(stub.data() + stub.size() - 8, kMagic, 8)) { uiStop(); Log("launcher: downloaded stub carries a payload, rejected"); *failed = true; return false; }
    } else {
        HANDLE src = CreateFileW(p.exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (src == INVALID_HANDLE_VALUE) { Log("launcher: cannot read this exe"); *failed = true; return false; }
        stub.resize((size_t)p.stubSize);
        bool ok = p.stubSize <= (64u << 20) && ReadAt(src, 0, &stub[0], (DWORD)p.stubSize);
        CloseHandle(src);
        if (!ok) { Log("launcher: cannot read the stub from this exe"); *failed = true; return false; }
    }

    std::vector<uint8_t> modBlob;
    if (modUpdate) {
        if (usePkg) {
            ws pu = assetUrl(rm.pkg); if (pu.empty()) { uiStop(); Log("launcher: package asset %s missing", rm.pkg.c_str()); *failed = true; return false; }
            uiStart((long long)rm.pkgSize, ws(L"Updating mod ") + W(embedded) + L" -> " + W(rm.ver) + L" (embedding it in the exe) ...");
            Log("launcher: downloading %s (%llu bytes) to embed mod %s", rm.pkg.c_str(), (unsigned long long)rm.pkgSize, rm.ver.c_str());
            std::string pkg;
            if (!HttpGet(pu, (size_t)rm.pkgSize + 1, kDownloadBudgetMs, true, pkg, st) || pkg.size() != (size_t)rm.pkgSize) { uiStop(); Log("launcher: package download failed (http %lu, %zu bytes)", st, pkg.size()); *failed = true; return false; }
            if (!ChecksumMatch(cs, rm.pkg, ShaHex(pkg.data(), pkg.size()), "package")) { uiStop(); *failed = true; return false; }
            std::string err;
            if (!BuildModBlobFromPackage(rm, pkg, rm.ver, modBlob, err)) { uiStop(); Log("launcher: cannot build the mod blob: %s", err.c_str()); *failed = true; return false; }
            // keep the cache fallback current too (best effort; the embedded blob is the primary copy)
            if (nRoots) { ModDir nd; if (InstallModPackage(modRoots[0], rm, mtext, pkg, nd)) Log("launcher: mod %s also installed in the cache", rm.ver.c_str()); }
        } else {
            uiStart(0, ws(L"Embedding cached mod ") + W(bestLocal.ver) + L" into the exe ...");
            std::string err;
            if (!BuildModBlobFromModDir(bestLocal, bestLocal.ver, modBlob, err)) { uiStop(); Log("launcher: cannot build the mod blob from the cache: %s", err.c_str()); *failed = true; return false; }
            Log("launcher: embedding cached mod %s from %s", bestLocal.ver.c_str(), A(bestLocal.dir).c_str());
        }
    }

    g_prog.SetStatus(ws(L"Updating CoD2 Online launcher to ") + (ver.empty() ? LAUNCHER_VERSION_W : W(ver)) + L" (rewriting the exe) ...");
    ws exe = p.exe, neu = exe + L".new"; std::string newId, err;
    // A running chain keeps earlier images as .old, .old2, ...: pick the first name that is free / can be replaced.
    ws old;
    for (int i = 1; i <= 9 && old.empty(); i++) {
        ws cand = exe + (i == 1 ? ws(L".old") : ws(L".old") + std::to_wstring(i));
        SetFileAttributesW(cand.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES || DeleteFileW(cand.c_str())) old = cand;
    }
    if (old.empty()) { Log("launcher: no free .old name next to the exe"); *failed = true; return false; }
    DeleteFileW(neu.c_str());
    bool built = modUpdate ? RebuildExeOverlay(p, stub, modBlob, targetVer, neu, newId, err) : RebuildExe(p, stub, neu, newId, err);
    uiStop();
    if (!built) { Log("launcher: update failed: %s", err.c_str()); *failed = true; return false; }
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) { Log("launcher: cannot rename the running exe (error %lu)", GetLastError()); DeleteFileW(neu.c_str()); *failed = true; return false; }
    if (!MoveFileExW(neu.c_str(), exe.c_str(), 0)) {
        Log("launcher: cannot put the new exe in place (error %lu), restoring", GetLastError());
        MoveFileExW(old.c_str(), exe.c_str(), 0); DeleteFileW(neu.c_str()); *failed = true; return false;
    }
    MigrateCacheDir(cacheRoot, p.id, newId);
    std::string lv = stubNewer ? ver : std::string(LAUNCHER_VERSION);
    if (modUpdate)
        Log("launcher: updated %s -> %s in place, mod %s -> %s embedded (payload id %s -> %s; overlay rebuilt, .bin parts untouched)",
            LAUNCHER_VERSION, lv.c_str(), embedded.c_str(), targetVer.c_str(), p.id.c_str(), newId.c_str());
    else
        Log("launcher: updated %s -> %s in place (payload id %s -> %s; overlay and .bin parts untouched)", LAUNCHER_VERSION, lv.c_str(), p.id.c_str(), newId.c_str());
    // run the new exe with the same command line; this process only waits and passes its exit code on
    SetEnvironmentVariableW(L"COD2O_LAUNCHER_UPDATED", W(std::string(LAUNCHER_VERSION)).c_str());
    ws chainW = std::to_wstring(SelfUpdateChain() + 1);
    SetEnvironmentVariableW(L"COD2O_SELFUPDATE_CHAIN", chainW.c_str());
    ws cmd = GetCommandLineW(); std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    wchar_t cwd[MAX_PATH * 2]; DWORD cn = GetCurrentDirectoryW(MAX_PATH * 2, cwd);
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, TRUE, 0, nullptr, cn ? cwd : nullptr, &si, &pi)) {
        Log("launcher: cannot start the updated exe (error %lu)", GetLastError());
        SetEnvironmentVariableW(L"COD2O_LAUNCHER_UPDATED", nullptr);
        SetEnvironmentVariableW(L"COD2O_SELFUPDATE_CHAIN", nullptr);
        return false;   // carry on with this (old) launcher
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
