// CoD2 Online launcher: mod auto-update (included by launcher.cpp; single translation unit). See docs\LAUNCHER.md, docs\RELEASING.md.
//
// At every start (payload mode, unless --no-update): ask the GitHub release feed of the public repo for the latest release;
// if its version is newer than the mod version in use (payload mod version or the newest valid update already installed),
// download the small "mod package" (our files only), verify SHA-256 of the package and of every file against the manifest,
// stage it in Documents\My Games\CoD2-Online\cache\mod\.stage-*, rename it atomically to mod\<version>\ and prune old versions.
// The newest valid mod\<version>\ is overlaid onto the run dir (cache\<payload id>) after the payload is extracted.
// Every failure (offline, timeout, bad hash, ...) is logged and ignored: the game always starts with what is there.
#pragma once
#include <winhttp.h>
#include <map>
#pragma comment(lib, "winhttp.lib")

static const char* kApiUrl = "https://api.github.com/repos/patatties/cod2-online/releases/latest";
static const DWORD kHttpTimeoutMs = 3000;      // resolve / connect / send / receive
static const DWORD kCheckBudgetMs = 9000;      // whole "ask the API + fetch manifest" phase
static const DWORD kDownloadBudgetMs = 120000; // package download

#include "json_ver.h"   // Json, JParse, ParseVer/VerCmp/VerStr/VerNewer

// ------------------------------------------------------------------ HTTP (WinHTTP)
// Plain https GET into memory. http is accepted for 127.0.0.1 only (tests). Never throws, returns false on any failure.
static bool UrlParts(const ws& url, bool& https, ws& host, INTERNET_PORT& port, ws& pathq) {
    URL_COMPONENTSW uc = {}; uc.dwStructSize = sizeof uc;
    wchar_t h[256], p[2048], x[2048];
    uc.lpszHostName = h; uc.dwHostNameLength = 256; uc.lpszUrlPath = p; uc.dwUrlPathLength = 2048; uc.lpszExtraInfo = x; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) return false;
    https = uc.nScheme == INTERNET_SCHEME_HTTPS; host = ws(h, uc.dwHostNameLength); port = uc.nPort;
    pathq = ws(p, uc.dwUrlPathLength) + ws(x, uc.dwExtraInfoLength); if (pathq.empty()) pathq = L"/";
    return !host.empty();
}
static bool HttpGet(const ws& url, size_t maxBytes, DWORD budgetMs, bool progress, std::string& body, DWORD& status) {
    bool https; ws host, pathq; INTERNET_PORT port;
    if (!UrlParts(url, https, host, port, pathq)) return false;
    if (!https && host != L"127.0.0.1") { Log("update: refusing non-https url"); return false; }
    DWORD t0 = GetTickCount(); bool ok = false;
    HINTERNET ses = WinHttpOpen(L"CoD2Online-Launcher", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET con = nullptr, req = nullptr;
    if (ses) {
        WinHttpSetTimeouts(ses, kHttpTimeoutMs, kHttpTimeoutMs, kHttpTimeoutMs, kHttpTimeoutMs);
        con = WinHttpConnect(ses, host.c_str(), port, 0);
    }
    if (con) req = WinHttpOpenRequest(con, L"GET", pathq.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
    if (req) {
        WinHttpAddRequestHeaders(req, L"Accept: application/vnd.github+json, application/octet-stream, */*", (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr)) {
            DWORD sz = sizeof status; status = 0;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            if (status == 200) {
                ok = true; char buf[16384];
                for (;;) {
                    if (g_prog.cancel || GetTickCount() - t0 > budgetMs) { ok = false; break; }
                    DWORD got = 0; if (!WinHttpReadData(req, buf, sizeof buf, &got)) { ok = false; break; }
                    if (!got) break;
                    if (body.size() + got > maxBytes) { ok = false; break; }
                    body.append(buf, got); if (progress) g_prog.done = (long long)body.size();
                }
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    return ok;
}

// ------------------------------------------------------------------ manifest / package
struct ModFile { std::string path; uint64_t size = 0; std::string sha; };   // path with '\\'
struct ModDir { ws dir; std::string ver; std::vector<ModFile> files; std::string pkg, pkgSha; uint64_t pkgSize = 0; };

static bool IsHex64(const std::string& s) { if (s.size() != 64) return false; for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false; return true; }
// Only our own files may be shipped by an update: the proxy DLL and our menu patches (patches\<name>.patch, applied to the
// user's own stock menus by menupatch.h). Never steam_api.dll, never an iwd or any other (Activision-derived) file.
static bool ModPathOk(const std::string& p) {
    std::string l; for (char c : p) l += (char)tolower((unsigned char)c);
    for (char c : l) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '/')) return false;
    if (l == "mss32.dll") return true;
    return l.size() > 14 && l.compare(0, 8, "patches/") == 0 && l.compare(l.size() - 6, 6, ".patch") == 0 && l.find('/', 8) == std::string::npos && l.find("..") == std::string::npos;
}
static bool ParseManifest(const std::string& text, ModDir& m) {
    Json j; if (!JParse(text, j) || j.t != 5) return false;
    const Json* fmt = j.Get("format"); if (!fmt || fmt->t != 2 || fmt->n != 1) return false;
    std::vector<int> v; if (!ParseVer(j.Str("version"), v)) return false;
    m.ver = VerStr(v); m.pkg = j.Str("package"); m.pkgSha = j.Str("package_sha256");
    const Json* ps = j.Get("package_size"); m.pkgSize = ps && ps->t == 2 && ps->n > 0 ? (uint64_t)ps->n : 0;
    if (m.pkg.empty() || m.pkg.size() > 100 || m.pkg.find_first_of("/\\?#:") != std::string::npos || !IsHex64(m.pkgSha) || !m.pkgSize || m.pkgSize > (64u << 20)) return false;
    const Json* fl = j.Get("files"); if (!fl || fl->t != 4 || fl->a.empty() || fl->a.size() > 16) return false;
    m.files.clear();
    for (auto& e : fl->a) {
        ModFile f; f.path = e.Str("path"); f.sha = e.Str("sha256"); const Json* sz = e.Get("size");
        if (!ModPathOk(f.path) || !IsHex64(f.sha) || !sz || sz->t != 2 || sz->n < 0 || sz->n > (64u << 20)) return false;
        f.size = (uint64_t)sz->n; for (auto& c : f.path) if (c == '/') c = '\\';
        for (auto& o : m.files) if (Lower(W(o.path)) == Lower(W(f.path))) return false;   // duplicate
        m.files.push_back(f);
    }
    return true;
}
static bool HashFile(const ws& p, uint64_t& size, std::string& hex) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    Sha256 s; std::vector<uint8_t> b(1 << 16); DWORD g; size = 0;
    while (ReadFile(h, b.data(), (DWORD)b.size(), &g, nullptr) && g) { s.update(b.data(), g); size += g; }
    CloseHandle(h); uint8_t d[32]; s.final(d); hex = Hex(d, 32); return true;
}
static bool WriteWhole(const ws& p, const void* d, size_t n) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; bool ok = n == 0 || (WriteFile(h, d, (DWORD)n, &w, nullptr) && w == n);
    CloseHandle(h); return ok;
}
// An installed update dir is valid if its .manifest.json parses and every file matches size + SHA-256.
static bool LoadModDir(const ws& dir, ModDir& m) {
    m = ModDir(); m.dir = dir;
    if (!ParseManifest(ReadWholeFile(dir + L"\\.manifest.json"), m)) return false;
    for (auto& f : m.files) { uint64_t sz; std::string hx; if (!HashFile(dir + L"\\" + W(f.path), sz, hx) || sz != f.size || hx != f.sha) return false; }
    return true;
}
// Package: "C2MODPK1" u32 count { u16 pathLen, path, u64 size, data }... (little endian, no compression: it is a few hundred KB).
static bool ParsePackage(const std::string& d, std::vector<std::pair<std::string, std::string>>& out) {
    if (d.size() < 12 || d.compare(0, 8, "C2MODPK1") != 0) return false;
    size_t i = 8; uint32_t n; memcpy(&n, d.data() + i, 4); i += 4; if (n == 0 || n > 16) return false;
    for (uint32_t k = 0; k < n; k++) {
        if (i + 2 > d.size()) return false; uint16_t pl; memcpy(&pl, d.data() + i, 2); i += 2;
        if (!pl || pl > 200 || i + pl + 8 > d.size()) return false;
        std::string path = d.substr(i, pl); i += pl; uint64_t sz; memcpy(&sz, d.data() + i, 8); i += 8;
        if (sz > d.size() - i) return false;
        out.emplace_back(path, d.substr(i, (size_t)sz)); i += (size_t)sz;
    }
    return i == d.size();
}

// ------------------------------------------------------------------ installed versions
static bool DirVer(const wchar_t* name, std::vector<int>& v) { return name[0] != L'.' && ParseVer(A(name), v); }
// Newest valid update (> base) in modRoot, or none. Also removes stale stage dirs, invalid/obsolete versions and all but the
// 2 newest valid ones (current + previous version for rollback; the payload's own mod version is the final fallback).
// pin (optional): a version chosen in the prelauncher (--mod-version). Its dir is preferred and never pruned.
static bool FindInstalled(const ws& modRoot, const std::string& baseVer, ModDir& best, bool prune, const std::string& pin = std::string()) {
    struct Ent { std::vector<int> v; ModDir m; }; std::vector<Ent> good; std::vector<ws> trash;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((modRoot + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            ws dir = modRoot + L"\\" + fd.cFileName; std::vector<int> v; Ent e;
            if (!wcsncmp(fd.cFileName, L".stage-", 7)) { trash.push_back(dir); continue; }
            if (!DirVer(fd.cFileName, v)) continue;   // not ours: leave alone
            std::vector<int> base; ParseVer(baseVer, base);
            // Older than the payload's own mod: obsolete. Equal to it: a cache fallback copy the self-update installed
            // next to the embedded mod blob, kept (it is never newer than the payload, so it only mirrors it).
            if (VerCmp(v, base) < 0 || !LoadModDir(dir, e.m) || VerStr(v) != e.m.ver || A(fd.cFileName) != e.m.ver) { trash.push_back(dir); continue; }
            e.v = v; good.push_back(std::move(e));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(good.begin(), good.end(), [](const Ent& a, const Ent& b) { return VerCmp(a.v, b.v) > 0; });
    int pinned = -1;
    if (!pin.empty()) for (size_t i = 0; i < good.size(); i++) if (good[i].m.ver == pin) pinned = (int)i;
    for (size_t i = 2; i < good.size(); i++) if ((int)i != pinned) trash.push_back(good[i].m.dir);
    if (prune) for (auto& t : trash) { Log("update: removing %s", A(t).c_str()); RemoveTree(t); }
    if (!pin.empty()) { if (pinned < 0) return false; best = good[pinned].m; return true; }
    if (good.empty()) return false;
    best = good[0].m; return true;
}

// Files of the active update that are laid over the payload (lower case, '\\'): the extractor leaves those alone.
static std::vector<ws> g_overlay;
static bool IsOverlayPath(const std::string& rel) { ws l = Lower(W(rel)); for (auto& o : g_overlay) if (o == l) return true; return false; }

// The run dir remembers which files an update replaced (.overlay-files). Before extraction, files that were overlaid earlier
// but no longer are (update dirs gone/damaged, rolled back to the payload) are deleted so the extractor restores the payload's
// version even when the sizes happen to be equal.
static void PrepareOverlay(const ws& root) {
    std::string prev = ReadWholeFile(root + L"\\.overlay-files"); size_t i = 0;
    while (i < prev.size()) {
        size_t e = prev.find('\n', i); if (e == std::string::npos) e = prev.size();
        std::string rel = prev.substr(i, e - i); i = e + 1;
        while (!rel.empty() && (rel.back() == '\r' || rel.back() == ' ')) rel.pop_back();
        if (rel.empty() || !ModPathOk(rel)) continue;
        for (auto& c : rel) if (c == '/') c = '\\';
        if (IsOverlayPath(rel)) continue;
        SetFileAttributesW((root + L"\\" + W(rel)).c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW((root + L"\\" + W(rel)).c_str());
    }
    if (g_overlay.empty()) DeleteFileW((root + L"\\.overlay-files").c_str());
}
static void ApplyOverlay(const ModDir& m, const ws& root) {
    for (auto& f : m.files) {
        ws src = m.dir + L"\\" + W(f.path), dst = root + L"\\" + W(f.path);
        uint64_t sz; std::string hx;
        if (HashFile(dst, sz, hx) && hx == f.sha) continue;
        MkDirs(dst.substr(0, dst.find_last_of(L'\\')));
        SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
        ws part = dst + L".part";
        if (!CopyFileW(src.c_str(), part.c_str(), FALSE) || !MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            Log("update: could not place %s (error %lu), keeping the payload's file", f.path.c_str(), GetLastError()); DeleteFileW(part.c_str());
        }
    }
    std::string list; for (auto& f : m.files) { std::string r = f.path; for (auto& c : r) if (c == '\\') c = '/'; list += r + "\n"; }
    WriteWhole(root + L"\\.overlay-files", list.data(), list.size());
    Log("update: mod %s overlaid onto %s", m.ver.c_str(), A(root).c_str());
}

// ------------------------------------------------------------------ the check
static bool AssetUrlOk(const ws& url, const ws& testHost) {
    bool https; ws host, pq; INTERNET_PORT port; if (!UrlParts(url, https, host, port, pq)) return false;
    host = Lower(host);
    if (!testHost.empty()) return host == testHost;
    auto ends = [&](const wchar_t* suf) { size_t n = wcslen(suf); return host.size() > n && host.compare(host.size() - n, n, suf) == 0; };
    return https && (host == L"github.com" || ends(L".github.com") || ends(L".githubusercontent.com"));
}

// ------------------------------------------------------------------ checksums.txt (AGENTS.md 6, step 3)
// Every release carries checksums.txt (sha256sum format: "<hex> *<name>" or "<hex>  <name>"). It is fetched from the same
// release and every asset the updater uses (manifest.json, package, launcher, prelauncher) is checked against it before use.
struct Checksums { std::map<std::string, std::string> sha; };
static bool ParseChecksums(const std::string& t, Checksums& c) {
    c.sha.clear(); size_t i = 0;
    while (i < t.size()) {
        size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size();
        std::string line = t.substr(i, e - i); i = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty()) continue;
        if (line.size() < 66) return false;
        std::string hx = line.substr(0, 64); for (auto& ch : hx) ch = (char)tolower((unsigned char)ch);
        if (!IsHex64(hx)) return false;
        size_t j = 64; if (line[j] != ' ' && line[j] != '\t') return false;
        while (j < line.size() && (line[j] == ' ' || line[j] == '\t')) j++;
        if (j < line.size() && line[j] == '*') j++;
        std::string name = line.substr(j);
        if (name.empty() || name.size() > 200 || name.find_first_of("/\\\r\n") != std::string::npos) return false;
        c.sha[name] = hx;
    }
    return !c.sha.empty();
}
static bool FetchChecksums(const Json& api, const ws& testHost, Checksums& c, DWORD budgetMs = kCheckBudgetMs) {
    const Json* assets = api.Get("assets"); if (!assets || assets->t != 4) { Log("update: release has no assets"); return false; }
    ws u;
    for (auto& a : assets->a) if (a.Str("name") == "checksums.txt") { ws x = W(a.Str("browser_download_url")); if (AssetUrlOk(x, testHost)) u = x; }
    if (u.empty()) { Log("update: checksums.txt asset missing, rejected"); return false; }
    std::string body; DWORD st = 0;
    if (!HttpGet(u, 128 << 10, budgetMs, false, body, st) || !ParseChecksums(body, c)) { Log("update: checksums.txt unreadable (http %lu), rejected", st); return false; }
    return true;
}
static bool ChecksumMatch(const Checksums& c, const std::string& name, const std::string& sha, const char* what) {
    auto it = c.sha.find(name);
    if (it == c.sha.end()) { Log("update: %s not listed in checksums.txt, rejected", what ? what : name.c_str()); return false; }
    std::string s = sha; for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    if (it->second != s) { Log("update: %s SHA-256 does not match checksums.txt, rejected", what ? what : name.c_str()); return false; }
    return true;
}
static std::string ShaHex(const void* p, size_t n) { uint8_t d[32]; Sha256Buf(p, n, d); return Hex(d, 32); }

// Every asset the manifest points at (manifest.json itself, the mod package, the launcher stub, the prelauncher) must match
// checksums.txt. One mismatch rejects the whole release: nothing from it is installed or embedded.
static bool ValidateReleaseChecksums(const Json& m, const Checksums& cs, const std::string& mtext) {
    if (!ChecksumMatch(cs, "manifest.json", ShaHex(mtext.data(), mtext.size()), "manifest.json")) return false;
    std::string pkg = m.Str("package"), pkgSha = m.Str("package_sha256");
    if (!pkg.empty() && !ChecksumMatch(cs, pkg, pkgSha, "package")) return false;
    const Json* l = m.Get("launcher");
    if (l && l->t == 5 && !l->Str("file").empty() && !ChecksumMatch(cs, l->Str("file"), l->Str("sha256"), "launcher")) return false;
    const Json* p = m.Get("prelauncher");
    if (p && p->t == 5 && !p->Str("file").empty() && !ChecksumMatch(cs, p->Str("file"), p->Str("sha256"), "prelauncher")) return false;
    return true;
}

// Verifies a downloaded package against the manifest and installs it into modRoot\<version>\ (stage + atomic rename).
static bool InstallModPackage(const ws& modRoot, const ModDir& m, const std::string& mtext, const std::string& pkg, ModDir& out) {
    uint8_t d[32]; Sha256Buf(pkg.data(), pkg.size(), d);
    if (Hex(d, 32) != m.pkgSha) { Log("update: package SHA-256 mismatch, rejected"); return false; }
    std::vector<std::pair<std::string, std::string>> ents;
    if (!ParsePackage(pkg, ents) || ents.size() != m.files.size()) { Log("update: package content does not match the manifest"); return false; }
    MkDirs(modRoot);
    ws stage = modRoot + L"\\.stage-" + W(m.ver) + L"-" + std::to_wstring(GetCurrentProcessId());
    RemoveTree(stage); MkDirs(stage);
    bool good = true;
    for (auto& f : m.files) {
        const std::string* data = nullptr;
        for (auto& e : ents) { std::string p = e.first; for (auto& c : p) if (c == '/') c = '\\'; if (Lower(W(p)) == Lower(W(f.path))) data = &e.second; }
        if (!data || data->size() != f.size) { Log("update: %s missing or wrong size in package", f.path.c_str()); good = false; break; }
        Sha256Buf(data->data(), data->size(), d);
        if (Hex(d, 32) != f.sha) { Log("update: SHA-256 mismatch for %s, rejected", f.path.c_str()); good = false; break; }
        ws dst = stage + L"\\" + W(f.path); MkDirs(dst.substr(0, dst.find_last_of(L'\\')));
        if (!WriteWhole(dst, data->data(), data->size())) { Log("update: cannot write %s", f.path.c_str()); good = false; break; }
    }
    if (good && !WriteWhole(stage + L"\\.manifest.json", mtext.data(), mtext.size())) good = false;
    ModDir chk; if (good && !LoadModDir(stage, chk)) { Log("update: staged files failed verification"); good = false; }
    if (!good) { RemoveTree(stage); return false; }
    ws target = modRoot + L"\\" + W(m.ver);
    if (DirExists(target)) RemoveTree(target);   // invalid leftover (a valid one would have been found already)
    if (!MoveFileExW(stage.c_str(), target.c_str(), 0)) { Log("update: rename failed (error %lu)", GetLastError()); RemoveTree(stage); return false; }
    if (!LoadModDir(target, out)) { Log("update: installed dir failed verification"); RemoveTree(target); return false; }
    return true;
}

// Downloads + verifies + installs the release described by `api`. Returns true and fills `out` on success.
static bool InstallRelease(const Json& api, const ws& modRoot, const std::string& baseVer, const ws& testHost, bool wantUi, DWORD t0, ModDir& out) {
    const Json* assets = api.Get("assets"); if (!assets || assets->t != 4) { Log("update: release has no assets"); return false; }
    auto assetUrl = [&](const std::string& name) -> ws {
        for (auto& a : assets->a) if (a.Str("name") == name) { ws u = W(a.Str("browser_download_url")); if (AssetUrlOk(u, testHost)) return u; Log("update: asset url for %s rejected", name.c_str()); }
        return ws();
    };
    ws mu = assetUrl("manifest.json"); if (mu.empty()) { Log("update: manifest.json asset missing"); return false; }
    std::string mtext; DWORD st = 0;
    DWORD left = kCheckBudgetMs > GetTickCount() - t0 ? kCheckBudgetMs - (GetTickCount() - t0) : 1;
    if (!HttpGet(mu, 256 << 10, left, false, mtext, st)) { Log("update: manifest download failed (http %lu)", st); return false; }
    ModDir m; if (!ParseManifest(mtext, m)) { Log("update: manifest invalid"); return false; }
    std::vector<int> tagv; ParseVer(api.Str("tag_name"), tagv);
    if (VerStr(tagv) != m.ver) { Log("update: manifest version %s != tag %s", m.ver.c_str(), api.Str("tag_name").c_str()); return false; }
    if (!VerNewer(m.ver, baseVer)) return false;
    Checksums cs; if (!FetchChecksums(api, testHost, cs, left)) return false;
    Json mj; if (!JParse(mtext, mj) || mj.t != 5 || !ValidateReleaseChecksums(mj, cs, mtext)) return false;
    ws pu = assetUrl(m.pkg); if (pu.empty()) { Log("update: package asset %s missing", m.pkg.c_str()); return false; }

    g_footerText = ws(L"launcher ") + LAUNCHER_VERSION_W + L"  |  mod " + W(baseVer);
    Ui ui; if (wantUi) {
        g_prog.done = 0; g_prog.total = (long long)m.pkgSize;
        g_prog.SetStatus(ws(L"Updating mod ") + W(baseVer) + L" -> " + W(m.ver) + L" ...");
        ui.Start();
    }
    bool ok = false; std::string pkg;
    do {
        Log("update: downloading %s (%llu bytes)", m.pkg.c_str(), (unsigned long long)m.pkgSize);
        if (!HttpGet(pu, (size_t)m.pkgSize + 1, kDownloadBudgetMs, true, pkg, st) || pkg.size() != m.pkgSize) { Log("update: package download failed (http %lu, %zu bytes)", st, pkg.size()); break; }
        if (!ChecksumMatch(cs, m.pkg, ShaHex(pkg.data(), pkg.size()), "package")) break;
        if (!InstallModPackage(modRoot, m, mtext, pkg, out)) break;
        ok = true;
    } while (false);
    ui.Stop(); g_prog.cancel = false; g_prog.done = 0; g_prog.total = 0;
    return ok;
}

// Returns true if `active` names the mod version to overlay (an installed update newer than the payload's mod).
// modRoot: Documents\My Games\CoD2-Online\cache\mod (or <--cache-dir>\..\mod). baseVer: mod version inside the payload.
// Pinned version (--mod-version X, chosen in the prelauncher): use exactly X. X == the payload's mod (or older) -> the payload's
// own files (no overlay). Else the installed mod\X\, else download release vX (releases/tags/vX) and install it.
// No newer version is installed while pinned. Failure -> logged, falls back to the payload's mod.
static bool PinnedVersion(const ws& modRoot, const std::string& baseVer, const std::string& pin0, bool wantUi, bool noNet, ModDir& active, bool* failed = nullptr) {
    std::vector<int> pv; if (!ParseVer(pin0, pv)) { Log("update: pinned version '%s' unreadable, ignored", pin0.c_str()); return false; }
    std::string pin = VerStr(pv);
    if (!VerNewer(pin, baseVer)) { Log("update: pinned to %s = the payload's own mod (%s)", pin.c_str(), baseVer.c_str()); return false; }
    if (FindInstalled(modRoot, baseVer, active, false, pin)) { Log("update: pinned to installed mod %s", pin.c_str()); return true; }
    if (noNet) { Log("update: pinned mod %s is not installed and the network is off: using the payload's mod %s", pin.c_str(), baseVer.c_str()); return false; }
    ws api = W(std::string(kApiUrl).substr(0, strlen(kApiUrl) - 6) + "tags/v" + pin), testHost; ws t = EnvVar(L"COD2O_TEST_UPDATE_URL");
    if (!t.empty()) { api = t; bool h; ws pq; INTERNET_PORT po; UrlParts(t, h, testHost, po, pq); testHost = Lower(testHost); }
    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\CoD2OnlineUpdate");
    if (mtx && WaitForSingleObject(mtx, 15000) == WAIT_TIMEOUT) { CloseHandle(mtx); mtx = nullptr; }
    bool ok = false; std::string body; DWORD st = 0; Json j;
    if (FindInstalled(modRoot, baseVer, active, false, pin)) ok = true;
    else if (!HttpGet(api, 1 << 20, kCheckBudgetMs, false, body, st) || !JParse(body, j) || j.t != 5) Log("update: release v%s not available (http %lu)", pin.c_str(), st);
    else {
        ModDir nd;
        if (InstallRelease(j, modRoot, baseVer, testHost, wantUi, GetTickCount(), nd)) Log("update: installed pinned mod %s", nd.ver.c_str());
        ok = FindInstalled(modRoot, baseVer, active, false, pin);
    }
    if (mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
    if (!ok) { Log("update: pinned mod %s unavailable, using the payload's mod %s", pin.c_str(), baseVer.c_str()); if (failed) *failed = true; }
    return ok;
}

// failed (optional, for --update-only): set when the check, download or install went wrong (offline, bad download, busy).
static bool UpdateCheck(const ws& modRoot, const std::string& baseVer, bool wantUi, bool noUpdate, ModDir& active, const std::string& pin = std::string(),
                        bool* failed = nullptr) {
    if (!pin.empty()) return PinnedVersion(modRoot, baseVer, pin, wantUi, noUpdate, active, failed);
    bool have = FindInstalled(modRoot, baseVer, active, false);
    if (noUpdate) { Log("update: disabled, using mod %s", have ? active.ver.c_str() : baseVer.c_str()); return have; }
    ws api = W(kApiUrl), testHost; ws t = EnvVar(L"COD2O_TEST_UPDATE_URL");   // test aid: fake release feed on 127.0.0.1
    if (!t.empty()) { api = t; bool h; ws pq; INTERNET_PORT po; UrlParts(t, h, testHost, po, pq); testHost = Lower(testHost); Log("update: test feed %s", A(t).c_str()); }
    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\CoD2OnlineUpdate");
    if (mtx && WaitForSingleObject(mtx, 15000) == WAIT_TIMEOUT) { CloseHandle(mtx); mtx = nullptr; Log("update: another launcher is updating"); if (failed) *failed = true; return have; }
    bool installed = FindInstalled(modRoot, baseVer, active, true);   // re-read under the lock (another launcher may have finished), and prune
    DWORD t0 = GetTickCount(); std::string body; DWORD st = 0;
    std::string cur = installed ? active.ver : baseVer;
    if (!HttpGet(api, 1 << 20, kCheckBudgetMs, false, body, st)) { Log("update: feed unavailable (http %lu), using mod %s", st, cur.c_str()); if (failed) *failed = true; }
    else {
        Json j; std::vector<int> v;
        if (!JParse(body, j) || j.t != 5 || !ParseVer(j.Str("tag_name"), v)) { Log("update: feed unreadable"); if (failed) *failed = true; }
        else if (!VerNewer(VerStr(v), cur)) Log("update: mod %s is current (latest %s)", cur.c_str(), VerStr(v).c_str());
        else {
            Log("update: %s -> %s available", cur.c_str(), VerStr(v).c_str());
            ModDir nd;
            if (InstallRelease(j, modRoot, cur, testHost, wantUi, t0, nd)) { Log("update: installed mod %s", nd.ver.c_str()); installed = FindInstalled(modRoot, baseVer, active, true); }
            else if (failed) *failed = true;
        }
    }
    if (mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
    return installed;
}
