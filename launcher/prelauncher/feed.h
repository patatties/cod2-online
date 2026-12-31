// CoD2 Online prelauncher: versions. Release list from the signed update list or the public GitHub feed, info about CoD2Online.exe
// (launcher version, the mod version inside it, installed mod updates) and the prelauncher's own self-update.
#pragma once
#include "common.h"
#include "../busyfile.h"   // busyfile::Retry: the install rename is tried again while a sync or scan client holds a new file

static const wchar_t* kReleasesUrl = L"https://api.github.com/repos/patatties/cod2-online/releases?per_page=40";
static const wchar_t* kPrelauncherExe = L"CoD2Online-Prelauncher.exe";

struct Asset { std::string name; ws url; uint64_t size = 0; };
struct Release { std::string ver, tag, date, notes; bool pre = false; std::vector<Asset> assets; };

static ws FeedUrl() { ws t = EnvVar(L"COD2O_PRELAUNCHER_FEED"); return t.empty() ? ws(kReleasesUrl) : t; }

static updatelist::GetFn Getter(DWORD timeoutMs, HttpResult& last) {
    return [timeoutMs, &last](const ws& url, size_t maxBytes, std::string& body) { last = HttpGet(url, maxBytes, timeoutMs); body = last.body; return last.ok && last.status == 200; };
}
static bool GetAsset(const ws& url, size_t maxBytes, HttpResult& r, DWORD timeoutMs = 5000) {
    std::string body; bool ok = updatelist::Get(url, maxBytes, Getter(timeoutMs, r), Log, body); r.body = body; return ok;
}
// Newest first. Drafts never show up in the public API; pre-releases are listed but never used for auto-update.
static bool FetchReleases(std::vector<Release>& out, std::string& err) {
    HttpResult r; std::string body; updatelist::S() = updatelist::State();   // asked again at every refresh
    bool got = updatelist::Feed(g_localRoot, true, "", Getter(6000, r), Log, [&](std::string& b) { return Getter(6000, r)(FeedUrl(), 4 << 20, b); }, body);
    if (!got) { err = r.ok ? Fmt("GitHub answered %lu", r.status) : "could not reach GitHub"; return false; }
    Json j; if (!JParse(body, j) || j.t != 4) { err = "unreadable answer from GitHub"; return false; }
    for (auto& e : j.a) {
        Release rel; std::vector<int> v;
        rel.tag = e.Str("tag_name"); if (!ParseVer(rel.tag, v)) continue;
        rel.ver = VerStr(v); rel.date = e.Str("published_at").substr(0, 10); rel.notes = e.Str("body");
        const Json* pre = e.Get("prerelease"); rel.pre = pre && pre->t == 1 && pre->n != 0;
        const Json* d = e.Get("draft"); if (d && d->t == 1 && d->n != 0) continue;
        if (const Json* as = e.Get("assets")) if (as->t == 4) for (auto& a : as->a) {
            Asset x; x.name = a.Str("name"); x.url = W(a.Str("browser_download_url")); const Json* s = a.Get("size"); x.size = s && s->t == 2 ? (uint64_t)s->n : 0;
            rel.assets.push_back(x);
        }
        out.push_back(rel);
    }
    std::sort(out.begin(), out.end(), [](const Release& a, const Release& b) { std::vector<int> x, y; ParseVer(a.ver, x); ParseVer(b.ver, y); return VerCmp(x, y) > 0; });
    return true;
}
static const Asset* FindAsset(const Release& r, const std::string& name) { for (auto& a : r.assets) if (a.name == name) return &a; return nullptr; }

// ------------------------------------------------------------------ CoD2Online.exe
struct GameExeInfo {
    bool exists = false;
    std::string launcherVer;   // from the exe's version resource ("0.1.0"), "" if unknown
    std::string payloadMod;    // mod version inside the exe's payload ("0.1.6"), "" if unreadable
    bool canPin = false;       // launcher >= 0.2.0 understands --mod-version
};
static std::string FileVersionOf(const ws& exe) {
    DWORD dummy = 0, n = GetFileVersionInfoSizeW(exe.c_str(), &dummy); if (!n) return std::string();
    std::vector<uint8_t> b(n); if (!GetFileVersionInfoW(exe.c_str(), 0, n, b.data())) return std::string();
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0; if (!VerQueryValueW(b.data(), L"\\", (void**)&fi, &len) || !fi) return std::string();
    return Fmt("%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS));
}
// Reads only the payload trailer/index at the end of a file (CoD2Online.dat, or the exe up to launcher 0.3.8). Supports the VFS repack format
// ("COD2RPK", mod version in the trailer) and the old packed format ("COD2ONLP") for existing exes.
static std::string PayloadModVersion(const ws& exe) {
    HANDLE h = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::string();
    std::string ver; LARGE_INTEGER sz;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart >= (LONGLONG)sizeof(cod2p::Trailer)) {
        cod2p::Trailer tr{}; DWORD g = 0; LARGE_INTEGER o; o.QuadPart = sz.QuadPart - sizeof tr;
        if (SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, &tr, sizeof tr, &g, nullptr) && g == sizeof tr &&
            cod2p::TrailerValid(tr)) {
            ver.assign(tr.modVersion, strnlen(tr.modVersion, sizeof tr.modVersion));
            CloseHandle(h); return ver;
        }
    }
    if (GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart > sizeof(pak::Footer)) {
        pak::Footer ft; DWORD g; LARGE_INTEGER o; o.QuadPart = sz.QuadPart - sizeof ft;
        if (SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, &ft, sizeof ft, &g, nullptr) && g == sizeof ft &&
            !memcmp(ft.magic, pak::kMagic, 8) && ft.indexSize < (64u << 20) && ft.indexOffset + ft.indexSize + sizeof ft == (uint64_t)sz.QuadPart) {
            std::vector<uint8_t> idx((size_t)ft.indexSize); o.QuadPart = (LONGLONG)ft.indexOffset; pak::Index ix;
            if (SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, idx.data(), (DWORD)idx.size(), &g, nullptr) && g == idx.size() && pak::Parse(idx.data(), idx.size(), ix))
                ver = ix.modVersion;
        }
    }
    CloseHandle(h); return ver;
}
static GameExeInfo ReadGameExe(const ws& exe) {
    GameExeInfo i; i.exists = FileExists(exe); if (!i.exists) return i;
    i.launcherVer = FileVersionOf(exe); i.payloadMod = PayloadModVersion(exe);
    for (const ws& dat : {exe.substr(0, exe.find_last_of(L'.')) + L".dat", exe.substr(0, exe.find_last_of(L'\\') + 1) + L"CoD2Online.dat"})
        if (i.payloadMod.empty()) i.payloadMod = PayloadModVersion(dat);
    i.canPin = !i.launcherVer.empty() && !VerNewer("0.2.0", i.launcherVer);
    return i;
}
// Mod updates the launcher installed (Documents\My Games\CoD2-Online\cache\mod\<version>\ with a .manifest.json), newest first.
static std::vector<std::string> InstalledMods() {
    std::vector<std::string> r;
    for (auto& d : ListDirs(g_localRoot + L"\\mod")) {
        std::vector<int> v; if (!ParseVer(A(d), v) || !FileExists(g_localRoot + L"\\mod\\" + d + L"\\.manifest.json")) continue;
        r.push_back(VerStr(v));
    }
    std::sort(r.begin(), r.end(), [](const std::string& a, const std::string& b) { return VerNewer(a, b); });
    return r;
}

// ------------------------------------------------------------------ self-update
// A newer prelauncher is published as release asset CoD2Online-Prelauncher.exe and described in the release's
// manifest.json: "prelauncher": { "file", "version", "size", "sha256" }. It is installed to
// Documents\My Games\CoD2-Online\cache\prelauncher\<version>\ (+ .sha256) and from then on every start of the original exe
// hands over to the newest valid installed copy (a running exe cannot replace itself). Newest 2 are kept.
static ws PrelauncherRoot() { return g_localRoot + L"\\prelauncher"; }
static bool InstalledPrelauncherOk(const ws& dir, const std::string& ver) {
    std::string want = ReadWholeFile(dir + L"\\.sha256"); while (!want.empty() && (want.back() == '\n' || want.back() == '\r' || want.back() == ' ')) want.pop_back();
    uint64_t sz; std::string hx;
    return want.size() == 64 && HashFileHex(dir + L"\\" + kPrelauncherExe, sz, hx) && hx == want && FileVersionOf(dir + L"\\" + kPrelauncherExe) == ver;
}
// Newest valid installed version newer than this exe; prunes all but the newest two.
static bool NewestInstalledPrelauncher(ws& exe, std::string& ver) {
    std::vector<std::pair<std::string, ws>> good;
    for (auto& d : ListDirs(PrelauncherRoot())) {
        ws dir = PrelauncherRoot() + L"\\" + d; std::vector<int> v;
        if (!ParseVer(A(d), v)) { if (d.compare(0, 6, L".stage") == 0) RemoveTree(dir); continue; }
        if (!InstalledPrelauncherOk(dir, VerStr(v))) continue;
        good.push_back({VerStr(v), dir});
    }
    std::sort(good.begin(), good.end(), [](const std::pair<std::string, ws>& a, const std::pair<std::string, ws>& b) { return VerNewer(a.first, b.first); });
    ws self = Lower(g_selfDir);
    for (size_t i = 2; i < good.size(); i++) if (Lower(good[i].second) != self) RemoveTree(good[i].second);
    if (good.empty() || !VerNewer(good[0].first, PRELAUNCHER_VERSION)) return false;
    exe = good[0].second + L"\\" + kPrelauncherExe; ver = good[0].first; return true;
}
// Downloads the prelauncher described in the newest release's manifest if it is newer. Returns true when installed.
static bool SelfUpdate(const std::vector<Release>& rels, std::string& newVer) {
    const Release* latest = nullptr; for (auto& r : rels) if (!r.pre) { latest = &r; break; }
    if (!latest) return false;
    const Asset* ma = FindAsset(*latest, "manifest.json"); if (!ma || !GithubUrlOk(ma->url)) return false;
    HttpResult m; if (!GetAsset(ma->url, 256 << 10, m)) { Log("self-update: manifest download failed (%lu)", m.status); return false; }
    Json j; if (!JParse(m.body, j) || j.t != 5) return false;
    const Json* p = j.Get("prelauncher"); if (!p || p->t != 5) return false;
    std::vector<int> v; if (!ParseVer(p->Str("version"), v)) return false;
    std::string ver = VerStr(v), file = p->Str("file"), sha = p->Str("sha256");
    const Json* sz = p->Get("size");
    if (!VerNewer(ver, PRELAUNCHER_VERSION)) { Log("self-update: prelauncher %s is current (feed %s)", PRELAUNCHER_VERSION, ver.c_str()); return false; }
    if (file != A(kPrelauncherExe) || sha.size() != 64 || !sz || sz->t != 2 || sz->n <= 0 || sz->n > (32 << 20)) { Log("self-update: manifest entry invalid"); return false; }
    ws dir = PrelauncherRoot() + L"\\" + W(ver);
    if (InstalledPrelauncherOk(dir, ver)) { newVer = ver; return true; }
    const Asset* ea = FindAsset(*latest, file); if (!ea || !GithubUrlOk(ea->url)) { Log("self-update: asset %s missing", file.c_str()); return false; }
    Log("self-update: downloading prelauncher %s", ver.c_str());
    HttpResult d; bool got = GetAsset(ea->url, (size_t)sz->n + 1, d, 30000);
    if (!got || d.body.size() != (uint64_t)sz->n || Sha256Hex(d.body) != sha) { Log("self-update: download failed or hash mismatch (http %lu, %zu bytes)", d.status, d.body.size()); return false; }
    ws stage = PrelauncherRoot() + L"\\.stage-" + std::to_wstring(GetCurrentProcessId());
    RemoveTree(stage); MkDirs(stage);
    bool ok = WriteWhole(stage + L"\\" + kPrelauncherExe, d.body.data(), d.body.size()) && WriteWhole(stage + L"\\.sha256", sha.data(), sha.size());
    if (ok) {
        if (DirExists(dir)) RemoveTree(dir);
        ok = busyfile::Retry(Log, "self-update: rename " + A(stage.substr(PrelauncherRoot().size() + 1)) + " -> " + ver, [&] { return MoveFileExW(stage.c_str(), dir.c_str(), 0) != 0; });
    }
    if (!ok || !InstalledPrelauncherOk(dir, ver)) { Log("self-update: install failed (error %lu)", GetLastError()); RemoveTree(stage); return false; }
    Log("self-update: prelauncher %s installed", ver.c_str()); newVer = ver; return true;
}
// Starts `exe` with --origin <dir> (where CoD2Online.exe lives) plus our own arguments. True if it started.
static bool HandOver(const ws& exe, const std::vector<ws>& args) {
    ws cmd = Quote(exe) + L" --origin " + Quote(g_originDir);
    for (auto& a : args) cmd += L" " + Quote(a);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, FALSE, 0, nullptr, DirOf(exe).c_str(), &si, &pi)) { Log("hand-over to %s failed (%lu)", A(exe).c_str(), GetLastError()); return false; }
    WaitForInputIdle(pi.hProcess, 5000);   // let the new copy get its window up before we vanish (no gap without a window)
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); Log("handed over to %s", A(exe).c_str()); return true;
}
