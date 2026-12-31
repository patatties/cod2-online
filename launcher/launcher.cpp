// CoD2 Online launcher. See docs\LAUNCHER.md.
//
// The exe is this launcher and nothing else, so its code signature stays valid. The payload is next to it: CoD2Online.dat (our mod
// files, the index and the trailer, cod2pack.h; up to launcher 0.3.8 behind the launcher in the exe) and the game in the .bin parts.
// On start: extract/verify the payload into %LOCALAPPDATA%\CoD2-Online\cache\<payload-id>\, start the
// game from there, wait, exit. Writes only under %LOCALAPPDATA%\CoD2-Online\ (cache\, mod\ for updates).
#include "pak_format.h"
#include "cod2pack.h"
#include "version.h"
#include "menupatch.h"
#include "mode.h"
#include "twoflysettings.h"
#include "../src/core/regfolder.h"
#include "../src/core/cdkeystore.h"
#include <compressapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <algorithm>
#include <stdio.h>
#pragma comment(lib, "cabinet.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
using namespace pak;
typedef std::wstring ws;

// ------------------------------------------------------------------ utils
static HANDLE g_out = nullptr;
static void Log(const char* fmt, ...) {
    char b[1024]; va_list ap; va_start(ap, fmt); int n = _vsnprintf_s(b, sizeof b - 2, _TRUNCATE, fmt, ap); va_end(ap);
    if (n < 0) n = (int)strlen(b);
    b[n++] = '\r'; b[n++] = '\n';
    if (g_out) { DWORD w; WriteFile(g_out, b, n, &w, nullptr); }
    static HANDLE file = [] {   // test aid: COD2O_LAUNCHER_LOG=<file> appends every line there too
        wchar_t p[MAX_PATH]; DWORD k = GetEnvironmentVariableW(L"COD2O_LAUNCHER_LOG", p, MAX_PATH);
        return (k && k < MAX_PATH) ? CreateFileW(p, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr) : INVALID_HANDLE_VALUE;
    }();
    if (file != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(file, b, n, &w, nullptr); }
}
static ws W(const std::string& s) {
    if (s.empty()) return ws();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0); ws w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n); return w;
}
static std::string A(const ws& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr); std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr); return s;
}
static bool FileSize(const ws& p, uint64_t& sz) {
    WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    sz = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow; return true;
}
static bool DirExists(const ws& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static void MkDirs(const ws& p) {
    for (size_t i = 3; i <= p.size(); i++) if (i == p.size() || p[i] == L'\\') CreateDirectoryW(p.substr(0, i).c_str(), nullptr);
}
static void RemoveTree(const ws& dir) {
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            ws p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) RemoveTree(p); else RemoveDirectoryW(p.c_str()); }
            else {
                // Only clear read-only when needed: cache iwds can be hard links to the Steam files, and
                // attributes are shared by all links (the Steam folder must stay untouched).
                if (!DeleteFileW(p.c_str()) && (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesW(p.c_str(), fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY); DeleteFileW(p.c_str());
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}
// Old exes extracted the whole 3.5 GB payload into %LOCALAPPDATA%\CoD2-Online\cache\<id>\. The VFS repack never
// creates that cache: remove leftovers best effort.
static void CleanLegacyCache(const ws& cacheRoot) {
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((cacheRoot + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    int n = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
            ws p = cacheRoot + L"\\" + fd.cFileName;
            RemoveTree(p);
            Log("removed old persistent cache %s", A(p).c_str());
            n++;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(cacheRoot.c_str());
    if (n) Log("legacy cache cleanup: %d folder(s) removed", n);
}
static ws EnvVar(const wchar_t* n) { wchar_t b[2048]; DWORD k = GetEnvironmentVariableW(n, b, 2048); return (k && k < 2048) ? ws(b, k) : ws(); }
// Old launchers kept installed mod updates and the prelauncher in %LOCALAPPDATA%\CoD2-Online\mod|prelauncher.
// Since launcher 0.3.1 they live in Documents\My Games\CoD2-Online\cache\ (AGENTS 5.4: all state in My Games);
// remove the old folders best effort so nothing stays behind in %LOCALAPPDATA%.
static void CleanLegacyLocalRoots() {
    ws la = EnvVar(L"LOCALAPPDATA"); if (la.empty()) return;
    ws root = la + L"\\CoD2-Online";
    for (const wchar_t* sub : { L"mod", L"prelauncher" }) {
        ws p = root + L"\\" + sub;
        if (DirExists(p)) { RemoveTree(p); Log("removed old LOCALAPPDATA\\CoD2-Online\\%s", A(sub).c_str()); }
    }
    if (DirExists(root) && RemoveDirectoryW(root.c_str())) Log("removed old LOCALAPPDATA\\CoD2-Online");
}
static ws Quote(const ws& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == ws::npos) return a;
    ws r = L"\""; size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { bs++; r += c; }
        else if (c == L'"') { r.append(bs, L'\\'); r += L"\\\""; bs = 0; }
        else { bs = 0; r += c; }
    }
    r.append(bs, L'\\'); r += L'"'; return r;
}
static bool HexEq(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 32) == 0; }

// ------------------------------------------------------------------ progress + UI
struct Progress {
    std::atomic<long long> done{0}, total{0};
    std::atomic<bool> cancel{false};
    std::mutex mu; ws status = L"Starting...";
    void SetStatus(const ws& s) { std::lock_guard<std::mutex> l(mu); status = s; }
    ws GetStatus() { std::lock_guard<std::mutex> l(mu); return status; }
};
static Progress g_prog;
static ws g_footerText;   // fsmall version line

static LRESULT CALLBACK UiProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TIMER: InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: g_prog.cancel = true; g_prog.SetStatus(L"Cancelling..."); return 0;
    case WM_APP: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc); HBITMAP bm = CreateCompatibleBitmap(dc, rc.right, rc.bottom); HGDIOBJ old = SelectObject(mem, bm);
        HBRUSH bg = CreateSolidBrush(RGB(26, 27, 22)); FillRect(mem, &rc, bg); DeleteObject(bg);
        SetBkMode(mem, TRANSPARENT);
        HFONT big = CreateFontW(26, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HFONT fsmall = CreateFontW(15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        SelectObject(mem, big); SetTextColor(mem, RGB(196, 190, 150)); TextOutW(mem, 20, 14, L"CoD2 ONLINE", 11);
        SelectObject(mem, fsmall); SetTextColor(mem, RGB(170, 168, 150));
        ws st = g_prog.GetStatus(); TextOutW(mem, 20, 56, st.c_str(), (int)st.size());
        long long d = g_prog.done, t = g_prog.total;
        RECT bar = {20, 82, rc.right - 20, 100}; HBRUSH b1 = CreateSolidBrush(RGB(48, 50, 40)); FillRect(mem, &bar, b1); DeleteObject(b1);
        if (t > 0) { RECT f = bar; f.right = bar.left + (LONG)((bar.right - bar.left) * (double)std::min(d, t) / (double)t); HBRUSH b2 = CreateSolidBrush(RGB(124, 134, 62)); FillRect(mem, &f, b2); DeleteObject(b2); }
        SetTextColor(mem, RGB(110, 110, 96)); SIZE sz; GetTextExtentPoint32W(mem, g_footerText.c_str(), (int)g_footerText.size(), &sz);
        TextOutW(mem, rc.right - 20 - sz.cx, rc.bottom - 26, g_footerText.c_str(), (int)g_footerText.size());
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bm); DeleteDC(mem); DeleteObject(big); DeleteObject(fsmall);
        EndPaint(h, &ps); return 0; }
    }
    return DefWindowProcW(h, m, w, l);
}
struct Ui {
    std::thread th; HWND hwnd = nullptr; HANDLE ready = nullptr;
    void Start() {
        ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        th = std::thread([this] {
            WNDCLASSW wc = {}; wc.lpfnWndProc = UiProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"CoD2OnlineLauncher";
            wc.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&wc);
            ws title = ws(L"CoD2 Online ") + LAUNCHER_VERSION_W;
            RECT r = {0, 0, 460, 140}; DWORD style = WS_CAPTION | WS_SYSMENU; AdjustWindowRect(&r, style, FALSE);
            int x = (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2, y = (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2;
            bool off = GetEnvironmentVariableW(L"COD2O_UI_OFFSCREEN", nullptr, 0) > 0;   // test aid: keep the window out of sight
            if (off) x = -32000;
            hwnd = CreateWindowExW(off ? WS_EX_TOOLWINDOW : 0, wc.lpszClassName, title.c_str(), style, x, y, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
            ShowWindow(hwnd, SW_SHOWNOACTIVATE); SetTimer(hwnd, 1, 100, nullptr); SetEvent(ready);
            MSG m; while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
        });
        WaitForSingleObject(ready, 5000);
    }
    void Stop() { if (th.joinable()) { if (hwnd) PostMessageW(hwnd, WM_APP, 0, 0); th.join(); } if (ready) CloseHandle(ready); ready = nullptr; }
};

static bool IsOverlayPath(const std::string& rel);   // update.h
// ------------------------------------------------------------------ payload (cod2pack v2: raw bins + mod blob + trailer)
struct Payload {
    ws exe;                     // this exe
    ws dat;                     // the .dat next to it: [mod blob][vanilla index][Trailer]
    bool inExe = false;         // that data is still behind the launcher in the exe (see MoveDataOut in selfupdate.h)
    uint64_t dataStart = 0;     // where it starts in the file that has it (.dat: 0)
    const ws& Data() const { return inExe ? exe : dat; }
    cod2p::Trailer tr{};
    cod2p::Index ix;
    std::vector<uint8_t> idx;   // the index as it is stored
    std::vector<uint8_t> modBlob;
    cod2p::ModBlobHdr modHdr{};
    std::vector<cod2p::Entry> modEntries;
    size_t modDataStart = 0;
    bool needsSteamBase = false;
    std::string id;
};

static bool ReadAtHandle(HANDLE h, uint64_t off, void* buf, size_t n) {
    LARGE_INTEGER o; o.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h, o, nullptr, FILE_BEGIN)) return false;
    uint8_t* p = (uint8_t*)buf; size_t done = 0;
    while (done < n) { DWORD g = 0; if (!ReadFile(h, p + done, (DWORD)(n - done), &g, nullptr) || !g) return false; done += g; }
    return true;
}
// Reads and checks the data at the end of `file` (the .dat, or the exe itself).
static bool ReadPayload(Payload& p, const ws& file) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = false; LARGE_INTEGER sz; cod2p::Trailer& t = p.tr;
    if (GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart > sizeof t && ReadAtHandle(h, (uint64_t)sz.QuadPart - sizeof t, &t, sizeof t) && cod2p::TrailerValid(t) &&
        t.overlaySize <= (uint64_t)sz.QuadPart && t.binCount <= cod2p::kMaxBins &&
        t.modSize < (64u << 20) && t.vanIdxSize < (64u << 20) &&
        t.modOff + t.modSize <= t.overlaySize && t.vanIdxOff + t.vanIdxSize <= t.overlaySize &&
        t.vanIdxOff + t.vanIdxSize + sizeof t <= t.overlaySize) {
        p.dataStart = (uint64_t)sz.QuadPart - t.overlaySize;
        p.modBlob.resize((size_t)t.modSize); p.idx.resize((size_t)t.vanIdxSize);
        uint8_t sha[32];
        ok = ReadAtHandle(h, p.dataStart + t.modOff, p.modBlob.data(), p.modBlob.size()) && ReadAtHandle(h, p.dataStart + t.vanIdxOff, p.idx.data(), p.idx.size());
        if (ok) { Sha256Buf(p.modBlob.data(), p.modBlob.size(), sha); ok = HexEq(sha, t.modSha) && cod2p::ParseModBlob(p.modBlob.data(), p.modBlob.size(), p.modHdr, p.modEntries, p.modDataStart); }
        if (ok) { Sha256Buf(p.idx.data(), p.idx.size(), sha); ok = HexEq(sha, t.vanIdxSha) && cod2p::ParseIndex(p.idx.data(), p.idx.size(), p.ix); }
        if (ok) for (auto& f : p.ix.files) if (f.off + f.size > t.vanRawBytes) ok = false;
        ok = ok && (t.binCount || p.ix.files.empty());
        if (ok) { p.id = Hex(t.sha, 8); p.needsSteamBase = (p.ix.flags & cod2p::kFlagNeedsSteamBase) != 0; }
    }
    CloseHandle(h); return ok;
}
static const wchar_t* const kDataBase = L"CoD2Online";   // name of the .dat and .bin files, also when the exe was renamed
static bool OpenPayload(Payload& p) {
    wchar_t me[MAX_PATH * 2]; DWORD n = GetModuleFileNameW(nullptr, me, MAX_PATH * 2); if (!n || n >= MAX_PATH * 2) return false;
    p.exe = me;
    ws dir = p.exe.substr(0, p.exe.find_last_of(L'\\') + 1), stem = p.exe.substr(0, p.exe.find_last_of(L'.')); uint64_t sz;
    // The exe comes first: only a launcher up to 0.3.8 (or a fresh copy of such a repack) puts the data there, and then it is
    // newer than a .dat that is still next to it.
    p.inExe = ReadPayload(p, p.exe);
    if (p.inExe) { p.dat = (!_wcsicmp(p.tr.binBase, kDataBase) ? dir + kDataBase : stem) + L".dat"; return true; }
    p.dat = stem + L".dat"; if (!FileSize(p.dat, sz)) p.dat = dir + kDataBase + L".dat";
    return ReadPayload(p, p.dat);
}
// No payload, but the game data is there: a player's copy without its .dat (a development launcher has none of these files).
static bool DataFileMissing(const Payload& p) {
    ws stem = p.dat.substr(0, p.dat.find_last_of(L'.')); uint64_t sz;
    return !p.dat.empty() && (FileSize(p.dat, sz) || FileSize(stem + L".bin", sz));
}

// Reads the raw .bin parts of the repack (each part starts with a BinHeader; a file never crosses a part).
struct BinReader {
    std::vector<HANDLE> hs;
    std::vector<uint64_t> starts, sizes;
    ~BinReader() { Close(); }
    void Close() { for (auto h : hs) if (h != INVALID_HANDLE_VALUE) CloseHandle(h); hs.clear(); starts.clear(); sizes.clear(); }
    bool Open(const Payload& p, std::string& err, bool hashAll) {
        Close();
        ws dir = p.exe.substr(0, p.exe.find_last_of(L'\\') + 1);
        uint64_t expectOff = 0;
        for (uint32_t i = 0; i < p.tr.binCount; i++) {
            ws path = dir + ws(p.tr.binBase) + W(cod2p::BinName(i));
            HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
            if (h == INVALID_HANDLE_VALUE) { err = "missing repack data file " + A(path) + " (error " + std::to_string(GetLastError()) + ")"; Close(); return false; }
            LARGE_INTEGER sz; cod2p::BinHeader bh{};
            bool ok = GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart == p.tr.binSize[i] && (uint64_t)sz.QuadPart > sizeof(bh) &&
                      ReadAtHandle(h, 0, &bh, sizeof bh) && !memcmp(bh.magic, cod2p::kMagicBin, 8) && bh.format == cod2p::kFormat &&
                      bh.headerSize == sizeof(bh) && bh.index == i && bh.count == p.tr.binCount &&
                      !memcmp(bh.buildId, p.tr.buildId, 16) && bh.dataSize == (uint64_t)sz.QuadPart - sizeof(bh) &&
                      bh.streamOffset == expectOff;
            if (!ok) { CloseHandle(h); err = "repack data file does not match this exe: " + A(path); Close(); return false; }
            if (hashAll) {
                HANDLE r = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                Sha256 s; std::vector<uint8_t> buf(4u << 20); bool hok = r != INVALID_HANDLE_VALUE;
                while (hok) { DWORD g = 0; if (!ReadFile(r, buf.data(), (DWORD)buf.size(), &g, nullptr)) { hok = false; break; } if (!g) break; s.update(buf.data(), g); }
                if (r != INVALID_HANDLE_VALUE) CloseHandle(r);
                uint8_t d[32]; if (hok) s.final(d);
                if (!hok || !HexEq(d, p.tr.binSha[i])) { CloseHandle(h); err = "SHA-256 mismatch: " + A(path); Close(); return false; }
            }
            hs.push_back(h); starts.push_back(bh.streamOffset); sizes.push_back(bh.dataSize);
            expectOff += bh.dataSize;
        }
        if (expectOff != p.tr.vanRawBytes) { err = "repack data size does not match the trailer"; Close(); return false; }
        return true;
    }
    bool ReadAt(uint64_t off, void* buf, size_t n) {
        if (!n) return true;
        uint8_t* d = (uint8_t*)buf; size_t done = 0;
        while (done < n) {
            int bi = -1;
            for (size_t i = 0; i < starts.size(); i++) if (off >= starts[i] && off < starts[i] + sizes[i]) { bi = (int)i; break; }
            if (bi < 0) return false;
            uint64_t inBin = off - starts[bi];
            size_t k = (size_t)std::min<uint64_t>(sizes[bi] - inBin, n - done);
            if (!ReadAtHandle(hs[bi], sizeof(cod2p::BinHeader) + inBin, d + done, k)) return false;
            done += k; off += k;
        }
        return true;
    }
};

static bool IsLoaderFile(const std::string& path) {
    std::string l = path; for (auto& c : l) c = (char)tolower((unsigned char)c);
    if (l.find('\\') == std::string::npos) return true;            // exe, DLLs, localization.txt, bitmaps, ...
    if (l.rfind("miles\\", 0) == 0) return true;                   // Miles providers (small, needed by the engine)
    if (l.rfind("docs\\", 0) == 0) return true;                    // docs (small)
    return false;                                                  // main\*.iwd (the 3.5 GB) stays in the .bins via VFS
}

// Extracts only the small loader subset Windows/the engine needs on disk before the mod DLL is active.
static bool ExtractLoaderFiles(const Payload& p, BinReader& br, const ws& dstRoot, std::string& err) {
    uint64_t total = 0; size_t count = 0;
    for (auto& e : p.ix.files) {
        if (!IsLoaderFile(e.path)) continue;
        ws out = dstRoot + L"\\" + W(e.path);
        size_t sl = out.find_last_of(L'\\'); MkDirs(out.substr(0, sl));
        SetFileAttributesW(out.c_str(), FILE_ATTRIBUTE_NORMAL);
        HANDLE o = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (o == INVALID_HANDLE_VALUE) { err = "cannot create " + A(out) + " (error " + std::to_string(GetLastError()) + ")"; return false; }
        uint64_t off = e.off, left = e.size; std::vector<uint8_t> buf(4u << 20); bool ok = true;
        while (left) {
            DWORD k = (DWORD)std::min<uint64_t>(left, buf.size()), w = 0;
            if (!br.ReadAt(off, buf.data(), k) || !WriteFile(o, buf.data(), k, &w, nullptr) || w != k) { ok = false; break; }
            off += k; left -= k;
        }
        CloseHandle(o);
        if (!ok) { err = "failed to extract " + e.path; return false; }
        total += e.size; count++;
    }
    Log("loader files extracted to %s: %zu files, %llu bytes (the game data stays in the .bins via VFS)", A(dstRoot).c_str(), count, (unsigned long long)total);
    return true;
}

// Writes the small mod blob (our proxy mss32.dll, steam_api.dll, patches\*.patch) into the game folder.
// skipSameSize (mod-only cache): leave an existing file with the same size alone (the cache is reused).
static bool ExtractModBlob(const Payload& p, const ws& dstRoot, std::string& err, bool skipSameSize = false) {
    const uint8_t* base = p.modBlob.data() + p.modDataStart;
    size_t written = 0;
    for (auto& e : p.modEntries) {
        ws out = dstRoot + L"\\" + W(e.path);
        if (skipSameSize) { uint64_t have; if (FileSize(out, have) && have == e.size) { written++; continue; } }
        size_t sl = out.find_last_of(L'\\'); MkDirs(out.substr(0, sl));
        SetFileAttributesW(out.c_str(), FILE_ATTRIBUTE_NORMAL);
        HANDLE o = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (o == INVALID_HANDLE_VALUE) { err = "cannot create " + A(out) + " (error " + std::to_string(GetLastError()) + ")"; return false; }
        DWORD w = 0; bool ok = e.size == 0 || (WriteFile(o, base + e.off, (DWORD)e.size, &w, nullptr) && w == e.size);
        CloseHandle(o);
        if (!ok) { err = "cannot write " + e.path; return false; }
        written++;
    }
    Log("mod files unpacked to %s: %zu files", A(dstRoot).c_str(), written);
    return true;
}

static bool VerifyBinsFull(const Payload& p, std::string& err) {
    BinReader br; return br.Open(p, err, true);
}
static ws TempGameDir() {
    wchar_t b[MAX_PATH]; DWORD n = GetTempPathW(MAX_PATH, b);
    ws s(b, n); if (!s.empty() && s.back() != L'\\') s += L'\\';
    return s + L"CoD2Online";
}

// ------------------------------------------------------------------ Steam install discovery (mode b)
static bool HasGameExe(const ws& d) { uint64_t s; return FileSize(d + L"\\CoD2MP_s.exe", s); }
static ws RegStr(HKEY root, const wchar_t* key, const wchar_t* val, REGSAM extra) {
    HKEY k; wchar_t b[1024]; DWORD sz = sizeof b - 2, ty = 0; ws r;
    if (RegOpenKeyExW(root, key, 0, KEY_READ | extra, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, val, nullptr, &ty, (LPBYTE)b, &sz) == ERROR_SUCCESS && ty == REG_SZ) r = b;
        RegCloseKey(k);
    }
    return r;
}
static std::string ReadWholeFile(const ws& p) {
    std::string s; HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return s;
    char b[8192]; DWORD g; while (ReadFile(h, b, sizeof b, &g, nullptr) && g) s.append(b, g);
    CloseHandle(h); return s;
}
// HKCU key of the Steam client. Tests point it at a fake key (COD2O_TEST_STEAM_REG, a path under HKCU) to fake
// "Steam running / logged in / owns 2630" (play mode detection, docs\LAUNCHER.md "Play modes").
static ws SteamReg() { ws t = EnvVar(L"COD2O_TEST_STEAM_REG"); return t.empty() ? ws(L"Software\\Valve\\Steam") : t; }
static bool RegDword(HKEY root, const ws& key, const wchar_t* val, DWORD& out) {
    HKEY k; DWORD ty = 0, sz = sizeof out; bool ok = false;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
        ok = RegQueryValueExW(k, val, nullptr, &ty, (LPBYTE)&out, &sz) == ERROR_SUCCESS && ty == REG_DWORD;
        RegCloseKey(k);
    }
    return ok;
}
static bool RegKeyExists(HKEY root, const ws& key, REGSAM extra) {
    HKEY k; if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ | extra, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k); return true;
}

// Steam libraries: the Steam folder (registry) + every "path" in steamapps\libraryfolders.vdf.
static std::vector<ws> SteamLibraries() {
    std::vector<ws> libs;
    ws steam = RegStr(HKEY_CURRENT_USER, SteamReg().c_str(), L"SteamPath", 0);
    bool faked = !EnvVar(L"COD2O_TEST_STEAM_REG").empty();   // tests: only the fake key
    if (steam.empty() && !faked) steam = RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", KEY_WOW64_32KEY);
    if (steam.empty() && !faked) steam = RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", 0);
    for (auto& c : steam) if (c == L'/') c = L'\\';
    if (!steam.empty()) {
        libs.push_back(steam);
        std::string vdf = ReadWholeFile(steam + L"\\steamapps\\libraryfolders.vdf");
        size_t pos = 0;   // naive VDF scan: every  "path"  "<dir>"
        while ((pos = vdf.find("\"path\"", pos)) != std::string::npos) {
            pos += 6; size_t a = vdf.find('"', pos); if (a == std::string::npos) break;
            size_t b = a + 1; std::string v;
            while (b < vdf.size() && vdf[b] != '"') { if (vdf[b] == '\\' && b + 1 < vdf.size()) b++; v += vdf[b++]; }
            ws lp = W(v); for (auto& c : lp) if (c == L'/') c = L'\\'; libs.push_back(lp); pos = b;
        }
    }
    return libs;
}
// Finds "Call of Duty 2" (Steam AppID 2630). Order: override, registry Steam path + libraryfolders.vdf.
static ws FindSteamGame(const ws& override) {
    if (!override.empty()) return HasGameExe(override) ? override : ws();
    ws e = EnvVar(L"COD2_GAMEDIR"); if (!e.empty() && HasGameExe(e)) return e;
    for (auto& l : SteamLibraries()) {
        // appmanifest tells the install dir name; fall back to the stock folder name
        std::string acf = ReadWholeFile(l + L"\\steamapps\\appmanifest_2630.acf");
        std::string inst = "Call of Duty 2"; size_t k = acf.find("\"installdir\"");
        if (k != std::string::npos) { size_t a = acf.find('"', k + 12), b = a == std::string::npos ? a : acf.find('"', a + 1); if (b != std::string::npos) inst = acf.substr(a + 1, b - a - 1); }
        ws d = l + L"\\steamapps\\common\\" + W(inst); if (HasGameExe(d)) return d;
    }
    return ws();
}
static ws Lower(ws s) { for (auto& c : s) c = towlower(c); return s; }
static void CopyIfDiffers(const ws& s, const ws& d) {
    uint64_t a, b; if (FileSize(d, b) && FileSize(s, a) && a == b) return;
    CopyFileW(s.c_str(), d.c_str(), FALSE);
}
// True if both paths name the same file (hard links share volume serial + file index).
static bool SameFile(const ws& a, const ws& b) {
    BY_HANDLE_FILE_INFORMATION ia, ib; bool same = false;
    HANDLE ha = CreateFileW(a.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE hb = CreateFileW(b.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (ha != INVALID_HANDLE_VALUE && hb != INVALID_HANDLE_VALUE && GetFileInformationByHandle(ha, &ia) && GetFileInformationByHandle(hb, &ib))
        same = ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
    if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
    if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
    return same;
}
// Mod-only payload (public variant): build a game folder in the cache dir around the Steam install, without
// ever writing into the Steam folder:
//  * top-level engine files (exe, dll, localization.txt, ...) and miles\ are COPIED; the game's mss32.dll becomes
//    mss32_orig.dll (our proxy mss32.dll comes from the payload and is never overwritten);
//  * main\*.iwd are HARD-LINKED (no copy, no admin rights; the game only reads iwds). The cache dir is then the
//    game's fs_basepath and the engine writes only to fs_homepath (Documents\My Games\CoD2-Online, set by the DLL).
//  * Hard links need the cache on the same NTFS volume as the Steam library. Otherwise the iwds are left where they
//    are and the game gets +set fs_cdpath "<steam install>": the engine reads paks from fs_cdpath but never writes
//    there (it writes to fs_homepath). Returns true if that fallback is needed.
static bool SeedEngineFiles(const ws& steam, const ws& root, const Payload& p) {
    std::vector<ws> own; for (auto& f : p.modEntries) own.push_back(Lower(W(f.path)));
    own.push_back(Lower(ws(L"main\\") + menupatch::kOutName));   // generated at start from the stock iwds (GenerateMenus)
    auto isOwn = [&](const ws& rel) { return std::find(own.begin(), own.end(), Lower(rel)) != own.end(); };
    static const wchar_t* skip[] = {L"servercache.dat", L"hunkusage.dat", L"instscript.vdf", L"steam_appid.txt", L"games_mp.log", L"console_mp.log"};
    for (const wchar_t* sub : {L"", L"\\miles"}) {
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((steam + sub + L"\\*").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) continue;
        MkDirs(root + sub);
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ws n = fd.cFileName, ln = Lower(n);
            bool skipIt = false; for (auto s : skip) if (ln == s) skipIt = true;
            if (ln.size() > 4 && ln.compare(ln.size() - 4, 4, L".log") == 0) skipIt = true;
            if (skipIt) continue;
            ws rel = (*sub ? ws(sub + 1) + L"\\" : ws()) + (ln == L"mss32.dll" && !*sub ? ws(L"mss32_orig.dll") : n);
            if (isOwn(rel)) continue;   // never overwrite a mod file
            CopyIfDiffers(steam + sub + L"\\" + n, root + L"\\" + rel);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    DeleteFileW((root + L"\\steam_appid.txt").c_str());   // must never sit next to the game exe (Steam DRM, docs\STEAM.md)

    bool fallback = false; int linked = 0;
    MkDirs(root + L"\\main");
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((steam + L"\\main\\*.iwd").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ws rel = ws(L"main\\") + fd.cFileName; if (isOwn(rel)) continue;
            ws src = steam + L"\\" + rel, dst = root + L"\\" + rel;
            if (SameFile(src, dst)) { linked++; continue; }
            DeleteFileW(dst.c_str());   // stale link/copy (Steam updated the file)
            if (fallback) continue;
            if (CreateHardLinkW(dst.c_str(), src.c_str(), nullptr)) { linked++; continue; }
            Log("hard link %s failed (error %lu): using +set fs_cdpath instead", A(rel).c_str(), GetLastError());
            fallback = true;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (fallback) {   // no half-linked state: remove the links made so far, the engine reads all iwds via fs_cdpath
        HANDLE h2 = FindFirstFileW((root + L"\\main\\*.iwd").c_str(), &fd);
        if (h2 != INVALID_HANDLE_VALUE) {
            do { ws rel = ws(L"main\\") + fd.cFileName; if (!isOwn(rel)) DeleteFileW((root + L"\\" + rel).c_str()); } while (FindNextFileW(h2, &fd));
            FindClose(h2);
        }
    } else Log("steam mode: %d iwd(s) hard-linked from %s", linked, A(steam).c_str());
    return fallback;
}

// Folder of the Steam client (steamclient.dll, tier0_s.dll, vstdlib_s.dll): the running client's SteamClientDll,
// else the registry install path. Empty if Steam is not installed.
static ws SteamClientDir() {
    ws d = RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"SteamClientDll", 0);
    for (auto& c : d) if (c == L'/') c = L'\\';
    size_t sl = d.find_last_of(L'\\');
    d = sl == ws::npos ? ws() : d.substr(0, sl);
    if (d.empty() || GetFileAttributesW((d + L"\\steamclient.dll").c_str()) == INVALID_FILE_ATTRIBUTES) {
        d = RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0);
        for (auto& c : d) if (c == L'/') c = L'\\';
    }
    while (!d.empty() && d.back() == L'\\') d.pop_back();
    if (d.empty() || GetFileAttributesW((d + L"\\steamclient.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return ws();
    return d;
}
static bool PathListHas(const ws& list, const ws& dir) {
    ws l = Lower(list), d = Lower(dir); size_t p = 0;
    while (p <= l.size()) {
        size_t e = l.find(L';', p); if (e == ws::npos) e = l.size();
        ws item = l.substr(p, e - p); while (!item.empty() && item.back() == L'\\') item.pop_back();
        if (item == d) return true;
        p = e + 1;
    }
    return false;
}

// The child gets the Steam client folder appended to PATH. The SteamStub DRM of CoD2MP_s.exe loads steamclient.dll
// before WinMain; it fails unless the Steam folder is on the DLL search path (most likely steamclient.dll's own
// imports tier0_s.dll/vstdlib_s.dll are not found otherwise). Without it the stub shows "Failed to find Steam"
// even with Steam running (observed 2026-12-10; any desktop, not elevated).
// The child must not inherit a foreign Steam AppID: the Steam DRM of CoD2MP_s.exe checks AppID 2630 before
// WinMain, and Spacewar (480) is only set in-process by the patch DLL right before SteamAPI init (docs\STEAM.md).
// When the launcher itself was started by Steam (e.g. as a non-Steam shortcut) these variables name another app.
// COD2ONLINE_MODE (steam|lan) tells the patch DLL whether to start its Steam layer (src\mod\mode.cpp);
// COD2ONLINE_STARTED_EVENT names the event the DLL sets when the game reaches WinMain (Steam DRM passed).
static std::vector<wchar_t> ChildEnvironment(bool lan, const ws& startedEvent, const ws& vfsExe, const ws& vfsRoot) {
    std::vector<wchar_t> env;
    ws steamDir = lan ? ws() : SteamClientDir(); bool pathSeen = false;   // the retail exe has no Steam DRM
    std::vector<ws> extra = {ws(L"COD2ONLINE_MODE=") + (lan ? L"lan" : L"steam"), L"COD2ONLINE_STARTED_EVENT=" + startedEvent};
    if (!vfsExe.empty()) { extra.push_back(L"COD2ONLINE_VFS_EXE=" + vfsExe); extra.push_back(L"COD2ONLINE_VFS_ROOT=" + vfsRoot); }
    for (const ws& var : extra) {
        env.insert(env.end(), var.begin(), var.end()); env.push_back(0);
    }
    LPWCH block = GetEnvironmentStringsW();
    for (LPWCH p = block; p && *p; p += wcslen(p) + 1) {
        ws var = p; size_t eq = var.find(L'=', 1);
        ws key = Lower(var.substr(0, eq)), val = eq == ws::npos ? ws() : var.substr(eq + 1);
        if (key == L"cod2online_mode" || key == L"cod2online_started_event" || key == L"cod2online_vfs_exe" || key == L"cod2online_vfs_root") continue;   // ours, set above
        if ((key == L"steamappid" || key == L"steamgameid" || key == L"steamoverlaygameid") && val != L"2630") {
            Log("not passing %s=%s to the game", A(var.substr(0, eq)).c_str(), A(val).c_str());
            continue;
        }
        if (key == L"path" && !steamDir.empty()) {
            pathSeen = true;
            if (!PathListHas(val, steamDir)) { var += (val.empty() || val.back() == L';' ? L"" : L";") + steamDir; Log("PATH for the game: + %s (Steam DRM)", A(steamDir).c_str()); }
        }
        env.insert(env.end(), var.begin(), var.end()); env.push_back(0);
    }
    if (block) FreeEnvironmentStringsW(block);
    if (!pathSeen && !steamDir.empty()) { ws var = L"Path=" + steamDir; env.insert(env.end(), var.begin(), var.end()); env.push_back(0); Log("PATH for the game: %s (Steam DRM)", A(steamDir).c_str()); }
    if (steamDir.empty() && !lan) Log("Steam client folder not found (registry); the game's Steam DRM will likely fail");
    if (env.empty()) env.push_back(0);
    env.push_back(0);
    return env;
}

// ------------------------------------------------------------------ play mode (mode.h, docs\LAUNCHER.md "Play modes")
// The official, unmodified Activision CoD2 1.3 retail multiplayer exe (1,974,272 bytes; PE time stamp 2006-05-02,
// build pc_1.3_1_1). Its code and data sections are byte-identical to the Steam exe's unpacked image (verified
// 2026-12-10). Only this exact file is ever started in LAN mode: never a modified/no-CD exe.
static const char* const kRetailSha256 = "8f482e647b250babe098c6e3deb10129f9a935d013e852c99689cf8dff0d12cc";
static const wchar_t* const kRetailExeName = L"CoD2MP_s_retail.exe";   // next to the Steam CoD2MP_s.exe in the payload

// PE header only: the retail exe has 4 sections and entry RVA 0x17DB54; the Steam exe is SteamStub-wrapped.
static bool IsRetailPe(const ws& exe) {
    HANDLE f = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char b[4096]; DWORD g = 0; ReadFile(f, b, sizeof b, &g, nullptr); CloseHandle(f);
    if (g < 0x400 || b[0] != 'M' || b[1] != 'Z') return false;
    LONG lf = ((IMAGE_DOS_HEADER*)b)->e_lfanew;
    if (lf <= 0 || lf + sizeof(IMAGE_NT_HEADERS32) > g) return false;
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(b + lf);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.NumberOfSections == 4 && nt->OptionalHeader.AddressOfEntryPoint == 0x17DB54;
}
static bool IsOfficialRetailExe(const ws& exe) {
    uint64_t sz; if (!FileSize(exe, sz) || sz != 1974272 || !IsRetailPe(exe)) return false;
    std::string data = ReadWholeFile(exe); if (data.size() != sz) return false;
    uint8_t sha[32]; Sha256Buf(data.data(), data.size(), sha);
    bool ok = Hex(sha, 32) == kRetailSha256;
    if (!ok) Log("mode: %s looks like a retail exe but is NOT the official 1.3 file (SHA-256 differs): not used", A(exe).c_str());
    return ok;
}
// Presence of the game's own CD key value (the stock retail game keeps the player's key there after its prompt).
// The value is never read: RegQueryValueEx with no data buffer only reports that it exists.
static bool CdKeyStored() {
    auto has = [](HKEY root, const ws& key, REGSAM extra) {
        HKEY k; bool r = false;
        if (RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE | extra, &k) == ERROR_SUCCESS) {
            DWORD ty = 0, sz = 0; r = RegQueryValueExW(k, L"codkey", nullptr, &ty, nullptr, &sz) == ERROR_SUCCESS && sz > 0;
            RegCloseKey(k);
        }
        return r;
    };
    ws t = EnvVar(L"COD2O_TEST_ACTIVISION_REG");   // tests: a fake key under HKCU
    if (!t.empty()) return has(HKEY_CURRENT_USER, t, 0);
    return has(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Activision\\Call of Duty 2", KEY_WOW64_32KEY) ||
           has(HKEY_CURRENT_USER, L"Software\\Classes\\VirtualStore\\MACHINE\\SOFTWARE\\WOW6432Node\\Activision\\Call of Duty 2", 0) ||
           has(HKEY_CURRENT_USER, L"Software\\Classes\\VirtualStore\\MACHINE\\SOFTWARE\\Activision\\Call of Duty 2", 0);
}
// Steam running = ActiveProcess\pid is a live process whose image is steam.exe (the value stays after a crash).
static bool SteamRunning(bool& loggedIn) {
    DWORD pid = 0, user = 0; ws ap = SteamReg() + L"\\ActiveProcess";
    loggedIn = RegDword(HKEY_CURRENT_USER, ap, L"ActiveUser", user) && user != 0;
    if (!RegDword(HKEY_CURRENT_USER, ap, L"pid", pid) || !pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (!h) return false;
    wchar_t img[MAX_PATH * 2]; DWORD n = MAX_PATH * 2, code = 0; bool alive = false;
    if (QueryFullProcessImageNameW(h, 0, img, &n) && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE) {
        ws base = Lower(img); size_t sl = base.find_last_of(L'\\'); if (sl != ws::npos) base = base.substr(sl + 1);
        alive = base == L"steam.exe";
    }
    CloseHandle(h); return alive;
}
// CoD2 in the user's Steam library: Steam keeps HKCU\...\Steam\Apps\2630 for library apps, and an installed copy has
// appmanifest_2630.acf. A heuristic only: the Steam exe's own DRM is the real ownership check (fallback in main).
static bool SteamOwnsCod2() {
    if (RegKeyExists(HKEY_CURRENT_USER, SteamReg() + L"\\Apps\\2630", 0)) return true;
    for (auto& l : SteamLibraries()) if (GetFileAttributesW((l + L"\\steamapps\\appmanifest_2630.acf").c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    return false;
}
// Test aid: COD2O_TEST_MODE_INPUTS="steamRunning=1;loggedIn=0;..." overrides gathered inputs (decision tests).
static void ApplyFakeInputs(mode::Inputs& in) {
    std::string s = A(EnvVar(L"COD2O_TEST_MODE_INPUTS")); if (s.empty()) return;
    struct { const char* k; bool* v; } f[] = {{"steamExe", &in.haveSteamExe}, {"retailExe", &in.haveRetailExe}, {"steamRunning", &in.steamRunning},
                                             {"loggedIn", &in.steamLoggedIn}, {"owns", &in.ownsApp}, {"cdKey", &in.cdKeyStored}};
    for (auto& x : f) { std::string k = std::string(x.k) + "="; size_t p = s.find(k); if (p != std::string::npos && (p == 0 || s[p - 1] == ';')) *x.v = s[p + k.size()] == '1'; }
}

static const char* kNeedOwnership =
    "To play CoD2 Online you need ONE of these:\n\n"
    "  - Call of Duty 2 in your Steam library, with Steam running and logged in\n"
    "    (online play with Steam lobbies), or\n"
    "  - your own retail CD key for Call of Duty 2 (LAN and direct IP play only, no Steam).\n\n";

// ------------------------------------------------------------------ mod auto-update
// UpdateCheck() (update.h): checks the public release feed, installs a newer mod package into
// %LOCALAPPDATA%\CoD2-Online\mod\<version>\; the active version is overlaid on the run dir below.
// The launcher exe itself updates in place: selfupdate.h (docs\LAUNCHER.md, "Launcher self-update").
#include "update.h"
#include "prelaunch.h"
#include "selfupdate.h"

// ------------------------------------------------------------------ menus (Steam tab)
// Our menu edits ship as patches (run dir patches\*.patch, from the payload or a mod update), never as Activision-derived
// files. They are applied to the stock menus in the user's own iwds -> main\zz_cod2online.iwd (menupatch.h).
// A failure only costs the Steam tab: logged, the game starts anyway.
static void GenerateMenus(const Payload& p, const ws& root, const ws& iwdDir) {
    ws rel = ws(L"main\\") + menupatch::kOutName;
    for (auto& f : p.ix.files) if (Lower(W(f.path)) == Lower(rel)) { Log("menus: prebuilt %s in the payload, not generated", A(rel).c_str()); return; }
    for (auto& f : p.modEntries) if (Lower(W(f.path)) == Lower(rel)) { Log("menus: prebuilt %s in the payload, not generated", A(rel).c_str()); return; }
    MkDirs(root + L"\\main");
    DWORD t0 = GetTickCount();
    if (menupatch::Generate({iwdDir}, root + L"\\patches", root + L"\\" + rel, Log)) Log("menus: ready in %lu ms", GetTickCount() - t0);
}

// A stock iwd inside the repack archive (raw file in a .bin): byte-range reader for menupatch (never unpacked).
struct ArchiveIwdReader : menupatch::IZipReader {
    BinReader* br; uint64_t off, sz;
    ArchiveIwdReader(BinReader* b, uint64_t o, uint64_t s) : br(b), off(o), sz(s) {}
    bool ReadAt(uint64_t o, void* buf, DWORD n) override {
        if (o > sz || n > sz - o) return false;
        return br->ReadAt(off + o, buf, n);
    }
    uint64_t Size() override { return sz; }
};
// Full payload: stock iwds come straight from the .bin parts; the generated iwd is written to the loader folder.
static void GenerateMenusVfs(const Payload& p, BinReader& br, const ws& root) {
    ws rel = ws(L"main\\") + menupatch::kOutName;
    for (auto& f : p.ix.files) if (Lower(W(f.path)) == Lower(rel)) { Log("menus: prebuilt %s in the payload, not generated", A(rel).c_str()); return; }
    MkDirs(root + L"\\main");
    std::vector<ArchiveIwdReader> readers; readers.reserve(p.ix.files.size());
    std::vector<menupatch::StockIwd> stock;
    for (auto& f : p.ix.files) {
        std::string l = f.path; for (auto& c : l) c = (char)tolower((unsigned char)c);
        if (l.rfind("main\\", 0) != 0 || l.size() < 4 || l.compare(l.size() - 4, 4, ".iwd") != 0) continue;
        if (l.find('\\', 5) != std::string::npos) continue;
        ws name = Lower(W(f.path.substr(5)));
        if (name == Lower(menupatch::kOutName)) continue;
        readers.emplace_back(&br, f.off, f.size);
        stock.push_back(menupatch::StockIwd{name, &readers.back()});
    }
    DWORD t0 = GetTickCount();
    if (menupatch::GenerateFrom(stock, root + L"\\patches", root + L"\\" + rel, Log)) Log("menus: ready in %lu ms", GetTickCount() - t0);
}

// ------------------------------------------------------------------ state in Documents\My Games\CoD2-Online
// Same folder as the patch DLL's fs_homepath and the prelauncher (COD2ONLINE_HOME overrides, for tests).
static ws HomeDir() {
    ws h = EnvVar(L"COD2ONLINE_HOME");
    if (h.empty()) {
        PWSTR docs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &docs)) && docs) h = ws(docs) + L"\\My Games\\CoD2-Online";
        CoTaskMemFree(docs);
        if (h.empty()) { ws up = EnvVar(L"USERPROFILE"); if (!up.empty()) h = up + L"\\Documents\\My Games\\CoD2-Online"; }
    }
    while (!h.empty() && (h.back() == L'\\' || h.back() == L'/')) h.pop_back();
    return h;
}
// mod-version.txt: the mod version this exe starts (the newest installed update, or the payload's own mod). Read by TwoFly.
static void WriteModVersionFile(const std::string& ver) {
    ws h = HomeDir(); if (h.empty() || ver.empty()) return;
    MkDirs(h); std::string t = ver + "\r\n";
    HANDLE f = CreateFileW((h + L"\\mod-version.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("mod-version.txt: cannot write (error %lu)", GetLastError()); return; }
    DWORD w; WriteFile(f, t.data(), (DWORD)t.size(), &w, nullptr); CloseHandle(f);
}
// One line per --update-only run in logs\update.log (the game's own log folder).
static void UpdateLogLine(const std::string& line) {
    ws h = HomeDir(); if (h.empty()) return;
    MkDirs(h + L"\\logs");
    SYSTEMTIME t; GetLocalTime(&t); char b[64];
    sprintf_s(b, "%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::string s = b + line + "\r\n";
    HANDLE f = CreateFileW((h + L"\\logs\\update.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, s.data(), (DWORD)s.size(), &w, nullptr); CloseHandle(f);
}

// ------------------------------------------------------------------ --update-only
// Runs the normal self-update (launcher in place, mod package, prelauncher) and exits; never starts the game or the
// prelauncher, never shows a message box (a progress window only while downloading, none with --no-ui).
// Exit code: 0 up to date or updated, 1 an update failed (offline, bad download), 2 updates are off (--no-update, or an
// exe without a game payload, which has nothing to update). docs\LAUNCHER.md "Update only".
static int UpdateOnly(const Payload& p, bool hasPayload, const ws& cacheRoot, bool cacheOverridden, bool ui, bool noUpdate, const std::string& pinVer) {
    auto finish = [](int code, const std::string& what) {
        Log("update-only: exit %d: %s", code, what.c_str());
        UpdateLogLine(std::string("update-only (launcher ") + LAUNCHER_VERSION + "): exit " + std::to_string(code) + ": " + what);
        return code;
    };
    if (noUpdate) return finish(2, "updates are off (--no-update)");
    if (!hasPayload) return finish(2, "updates are off: this exe has no game payload (development launcher)");
    bool launcherFailed = false;
    if (EnvVar(L"COD2O_LAUNCHER_UPDATED").empty()) {
        DWORD code = 0;
        // a newer launcher was put in place and has run this same --update-only (mod + prelauncher): its exit code is ours
        if (LauncherSelfUpdate(p, ui, code, &launcherFailed)) return (int)code;
    }
    // mod updates live in Documents\\My Games\\CoD2-Online\\cache\\mod (tests with --cache-dir: next to it)
    size_t sl = cacheRoot.find_last_of(L'\\');
    ws modRoot = cacheOverridden ? (sl == ws::npos ? cacheRoot : cacheRoot.substr(0, sl)) + L"\\mod" : HomeDir() + L"\\cache\\mod";
    std::string base = p.ix.modVersion.empty() ? std::string("0") : p.ix.modVersion;
    ModDir active; bool modFailed = false;
    bool have = UpdateCheck(modRoot, base, ui, false, active, pinVer, &modFailed);
    std::string modVer = have ? active.ver : base;
    WriteModVersionFile(modVer);
    std::string plVer; bool plOk = UpdatePrelauncher(ui, plVer);
    std::string state = "launcher " + std::string(LAUNCHER_VERSION) + ", mod " + modVer + ", prelauncher " + (plVer.empty() ? std::string("none") : plVer);
    std::string why;
    if (launcherFailed) why += "launcher update failed; ";
    if (modFailed) why += "mod update failed; ";
    if (!plOk) why += "prelauncher update failed; ";
    if (!why.empty()) return finish(1, why + "now " + state);
    return finish(0, "up to date: " + state);
}

// ------------------------------------------------------------------ main
struct TempDirGuard {
    ws dir;
    ~TempDirGuard() {
        if (dir.empty()) return;
        RemoveTree(dir);
        Log("temporary loader folder removed: %s", A(dir).c_str());
    }
};
static void Die(bool ui, const std::string& msg) {
    Log("ERROR: %s", msg.c_str());
    if (ui) MessageBoxW(nullptr, W(msg).c_str(), (ws(L"CoD2 Online ") + LAUNCHER_VERSION_W).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

// ------------------------------------------------------------------ start-up guard (Wine only)
// On a Mac (Wine on Apple Silicon, Rosetta 2) about a third of the starts crash with 0xC0000005 during Direct3D9 start-up
// (WineHQ bug 60494, a duplicate of 60034: a 32->64-bit transition in wow64cpu runs in 32-bit mode under Rosetta) and some
// starts show no first frame for a long time (slow DXVK/MoltenVK pipeline compilation, or a stuck thread from the same bug).
// A direct start (TwoFly host/join, the command line) gets the same protection the prelauncher gives its sessions: the Wine
// crash dialog off, a start-up crash starts the game again, and a start without a first frame after 60 s is ended and started
// again; at most 5 restarts. Never for a prelauncher session (COD2O_FROM_PRELAUNCHER: the prelauncher has its own retry and
// watchdog), a dedicated server (no frame ever) or Windows (no Wine). Tests: COD2O_TEST_WINE, COD2O_TEST_WINE_REG,
// COD2O_TEST_CRASH_WINDOW_MS, COD2O_TEST_STARTUP_MS, COD2O_TEST_GAMELOG.
static const int kMaxStartRetries = 5;   // 6 starts; the start-up crash is random
static uint64_t StartCrashWindowMs() { ws t = EnvVar(L"COD2O_TEST_CRASH_WINDOW_MS"); return t.empty() ? 20000 : (uint64_t)_wtoi(t.c_str()); }
static uint64_t StartupLimitMs() { ws t = EnvVar(L"COD2O_TEST_STARTUP_MS"); return t.empty() ? 60000 : (uint64_t)_wtoi(t.c_str()); }
static ws WineKey() { ws t = EnvVar(L"COD2O_TEST_WINE_REG"); return t.empty() ? ws(L"Software\\Wine") : t; }
static bool UnderWine() {
    if (EnvVar(L"COD2O_TEST_WINE") == L"1") return true;
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, WineKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k); return true;
}
static bool IsStartCrash(bool reachedWinMain, DWORD code, uint64_t ms) {
    if (!reachedWinMain || ms >= StartCrashWindowMs()) return false;
    if (code == 0xC0000005ul) return true;
    // under Wine a crashed start can end with another exception code too (e.g. 0xC0000029). Exception codes only: 0/3 are
    // normal ends, 1 is a kill and 0xFFFFFFFF is exit(-1) after an error dialog (a player closed it)
    return UnderWine() && (code & 0xF0000000ul) == 0xC0000000ul;
}
static void DisableWineCrashDialog() {
    if (!UnderWine()) return;
    ws key = WineKey() + L"\\WineDbg"; DWORD v = 1;
    if (RegDword(HKEY_CURRENT_USER, key, L"ShowCrashDialog", v) && v == 0) return;
    v = 0; LSTATUS e = RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"ShowCrashDialog", REG_DWORD, &v, sizeof v);
    if (e == ERROR_SUCCESS) Log("wine: crash dialog disabled (ShowCrashDialog=0)");
    else Log("wine: could not disable the crash dialog (error %ld)", e);
}
// Wine on a Mac: in a map the mod takes away the Wine server's right to make files in the registry folder, for a moment every
// 30 s, so that it does not save in play (src\mod\regsave.cpp, FIXES #50). A game that is killed in such a moment cannot give
// the right back; the launcher does, after every game and at its own start. Without it Wine runs, but saves no registry.
static void RepairRegistryFolder(const char* when) {
    regfolder::Folder f; bool writable = true;
    if (!regfolder::onMac() || !f.open() || !f.read(&writable) || writable) return;
    bool ok = f.setWritable(true) && f.read(&writable) && writable;
    Log("wine: the registry folder was read-only %s: %s", when, ok ? "writable again" : "could not make it writable");
}
// +set dedicated 1|2 anywhere in the game command line: a dedicated server never presents a frame and is not guarded.
static bool IsDedicatedCmd(const ws& cmdline) {
    int n = 0; LPWSTR* v = CommandLineToArgvW((L"x " + cmdline).c_str(), &n);
    bool dedi = false;
    for (int i = 1; v && i + 2 < n && !dedi; i++)
        if (!_wcsicmp(v[i], L"+set") && !_wcsicmp(v[i + 1], L"dedicated") && (!wcscmp(v[i + 2], L"1") || !wcscmp(v[i + 2], L"2"))) dedi = true;
    if (v) LocalFree(v);
    return dedi;
}
enum class StartLog { None, Unknown, Waiting, Presented };   // no log of this run yet | cannot tell | Wine, no frame yet | first frame shown
// Same texts and rule as the prelauncher's ClassifyStartLog (src\main.cpp logWine, src\mod\framepacing.cpp, d3dguard.cpp).
static StartLog ClassifyStartLog(const std::string& t) {
    auto has = [&](const char* s) { return t.find(s) != std::string::npos; };
    if (has("framepacing: first frame presented")) return StartLog::Presented;
    // "engine error:" / "message box '" = the game showed an error dialog (Com_Error or a Windows message box, e.g. a fatal
    // start-up error); a player may be reading it: hands off
    if (!has("wine: running under Wine") || has(" not hooked") || has("Present=failed") || has("d3d: exception") ||
        has("engine error:") || has("message box '")) return StartLog::Unknown;
    // another process (a dedicated server) can hold the same cod2online.log; its log never shows a frame
    std::string l = t;
    for (auto& c : l) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    if (l.find("+set dedicated 1") != std::string::npos || l.find("+set dedicated 2") != std::string::npos) return StartLog::Unknown;
    return StartLog::Waiting;
}
static bool FileTime64(const ws& p, uint64_t& ft) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    ft = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime; return true;
}
static uint64_t NowFileTime64() { FILETIME f; GetSystemTimeAsFileTime(&f); return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }
static StartLog ReadStartLog(uint64_t since) {
    ws p = EnvVar(L"COD2O_TEST_GAMELOG"); if (p.empty()) p = HomeDir() + L"\\cod2online.log";
    uint64_t ft = 0;
    if (!FileTime64(p, ft) || ft < since) return StartLog::None;   // still the log of an earlier run
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return StartLog::None;
    std::string t; char b[8192]; DWORD g = 0; const size_t cap = 4u << 20;
    while (t.size() < cap && ReadFile(f, b, sizeof b, &g, nullptr) && g) t.append(b, g);
    CloseHandle(f);
    return ClassifyStartLog(t);
}
#include "shadercache.h"
// Ends the game process and the game/winedbg processes below it (the winedbg.exe Wine starts on a crash). Only
// descendants of the game we started with one of those names are touched: other games, servers and winedbg of other
// sessions keep running. Returns the exe names, for the log.
static ws ExeBase(const ws& p) { size_t sl = p.find_last_of(L"\\/"); return sl == ws::npos ? p : p.substr(sl + 1); }
static std::string KillGameTree(const ws& exe, DWORD gamePid, HANDLE gameProc) {
    struct P { DWORD pid, ppid; ws name; };
    std::vector<P> all; std::vector<DWORD> tree{gamePid}; std::vector<HANDLE> hs; std::string names = A(ExeBase(exe));
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe = {}; pe.dwSize = sizeof pe;
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) all.push_back({pe.th32ProcessID, pe.th32ParentProcessID, pe.szExeFile});
        CloseHandle(snap);
    }
    for (size_t i = 0; i < tree.size(); i++) for (auto& e : all) {
        if (e.ppid != tree[i] || e.pid == gamePid || std::find(tree.begin(), tree.end(), e.pid) != tree.end()) continue;
        tree.push_back(e.pid);
        ws n = Lower(e.name);
        if (n != L"cod2mp_s_retail.exe" && n != L"cod2mp_s.exe" && n != L"winedbg.exe") continue;
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, e.pid)) { hs.push_back(h); names += ", " + A(e.name); }
    }
    TerminateProcess(gameProc, 1);   // first, so it does not react to its children ending
    for (HANDLE h : hs) TerminateProcess(h, 1);
    for (HANDLE h : hs) { WaitForSingleObject(h, 3000); CloseHandle(h); }
    WaitForSingleObject(gameProc, 3000);
    return names;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    g_out = GetStdHandle(STD_ERROR_HANDLE);
    if (!g_out || g_out == INVALID_HANDLE_VALUE) {
        g_out = nullptr;
        if (AttachConsole(ATTACH_PARENT_PROCESS)) g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool verifyOnly = false, noUi = false, repair = false, sp = false, wantUi = true, noUpdate = false, detectOnly = false, noPrelauncher = false, updateOnly = false;
    mode::Forced forced = mode::kAuto;
    ws cacheOverride, gameDirOverride, pass; std::string pinVer;
    for (int i = 1; i < argc; i++) {
        ws a = argv[i];
        if (a == L"--verify-only") verifyOnly = true;
        else if (a == L"--lan") forced = mode::kForceLan;
        else if (a == L"--steam") forced = mode::kForceSteam;
        else if (a == L"--detect-only") { detectOnly = true; noUi = true; }
        else if (a == L"--no-ui") noUi = true;
        else if (a == L"--no-update") noUpdate = true;
        else if (a == L"--no-prelauncher") noPrelauncher = true;
        else if (a == L"--update-only") updateOnly = true;          // update launcher/mod/prelauncher and exit (UpdateOnly)   // start the game directly (prelaunch.h)
        else if (a == L"--repair") repair = true;
        else if (a == L"--sp") sp = true;
        else if (a == L"--mp") sp = false;
        else if (a == L"--cache-dir" && i + 1 < argc) cacheOverride = argv[++i];
        else if (a == L"--game-dir" && i + 1 < argc) gameDirOverride = argv[++i];
        else if (a == L"--mod-version" && i + 1 < argc) pinVer = A(argv[++i]);   // prelauncher: use exactly this mod version
        else if (a == L"--version") { Log("CoD2 Online launcher %s", LAUNCHER_VERSION); return 0; }
        else { if (!pass.empty()) pass += L' '; pass += Quote(a); }
    }
    RepairRegistryFolder("at the start");
    // TwoFly's game settings (env TWOFLY_COD2_SETTINGS, twoflysettings.h): parsed strictly, allow-listed names only.
    // Without the variable nothing is logged. Applied in run() below, after every other game argument.
    twofly::Parsed twoflySettings = twofly::Parse(A(EnvVar(L"TWOFLY_COD2_SETTINGS")));
    for (auto& ig : twoflySettings.ignored) Log("twofly settings: ignored %s", ig.c_str());
    if (verifyOnly || noUi) wantUi = false;
    Payload p; bool hasPayload = OpenPayload(p);
    ws cacheRoot = cacheOverride;
    if (cacheRoot.empty()) { ws la = EnvVar(L"LOCALAPPDATA"); if (la.empty()) { Die(wantUi, "LOCALAPPDATA is not set"); return 1; } cacheRoot = la + L"\\CoD2-Online\\cache"; }
    while (cacheRoot.size() > 3 && cacheRoot.back() == L'\\') cacheRoot.pop_back();
    if (cacheOverride.empty()) CleanLegacyLocalRoots();   // old %LOCALAPPDATA%\CoD2-Online\mod|prelauncher|cache
    if (!hasPayload && DataFileMissing(p)) {
        Die(wantUi && !updateOnly, "This file is missing or damaged:\n" + A(p.dat) + "\n\nIt belongs next to CoD2Online.exe and the .bin files. Copy or download the game again.");
        return 1;
    }
    if (hasPayload) {
        CleanSelfUpdateLeftovers(p);
        if (!verifyOnly && !detectOnly) MoveDataOut(p);
    }
    if (updateOnly) return UpdateOnly(p, hasPayload, cacheRoot, !cacheOverride.empty(), !noUi, noUpdate, pinVer);
    // Launcher self-update (with a payload only): the release's launcher becomes this exe, run it, pass its exit code on.
    if (hasPayload) {
        bool force = !EnvVar(L"COD2O_TEST_SELFUPDATE").empty();   // tests: also with --no-ui
        DWORD code = 0;
        if ((wantUi || force) && !noUpdate && !verifyOnly && !detectOnly && EnvVar(L"COD2O_LAUNCHER_UPDATED").empty() && EnvVar(L"COD2O_TEST_PRELAUNCH_ONLY").empty()
            && LauncherSelfUpdate(p, wantUi, code)) return (int)code;
    }
    // A plain start (no arguments) opens the prelauncher; it starts this exe again with COD2O_FROM_PRELAUNCHER=1 (prelaunch.h).
    // COD2O_LAUNCHER_LOG is set by every prelauncher session too (also by prelauncher 0.1/0.2, which predate the flag).
    {
        bool test = !EnvVar(L"COD2O_TEST_PRELAUNCH_ONLY").empty();   // tests: decide, open, exit (0 opened, 5 not wanted, 6 none found)
        bool want = argc <= 1 && wantUi && !noPrelauncher && EnvVar(L"COD2O_FROM_PRELAUNCHER").empty() && EnvVar(L"COD2O_LAUNCHER_LOG").empty()
            && EnvVar(L"COD2O_NO_PRELAUNCHER").empty();
        if (want && OpenPrelauncher(wantUi, false)) return 0;
        if (test) return want ? 6 : 5;
    }

    // Mod auto-update (payload mode only). The mod dir is Documents\\My Games\\CoD2-Online\\cache\\mod (with --cache-dir: next to it). --verify-only does not go online
    // (unless a test feed is set) but still applies an already installed update.
    ModDir activeMod; bool haveMod = false;
    if (hasPayload) {
        size_t sl = cacheRoot.find_last_of(L'\\');
        ws modRoot = !cacheOverride.empty() ? (sl == ws::npos ? cacheRoot : cacheRoot.substr(0, sl)) + L"\\mod" : HomeDir() + L"\\cache\\mod";
        bool skipNet = noUpdate || (verifyOnly && EnvVar(L"COD2O_TEST_UPDATE_URL").empty());
        haveMod = UpdateCheck(modRoot, p.ix.modVersion.empty() ? std::string("0") : p.ix.modVersion, wantUi, skipNet, activeMod, pinVer);
        if (haveMod) for (auto& f : activeMod.files) g_overlay.push_back(Lower(W(f.path)));
        if (!verifyOnly && !detectOnly) WriteModVersionFile(haveMod ? activeMod.ver : (p.ix.modVersion.empty() ? std::string("0") : p.ix.modVersion));
    }

    ws gameDir, extra, vfsExe, vfsRoot; bool steamMode = false;
    TempDirGuard guard;
    bool fullPayload = hasPayload && !p.needsSteamBase;
    if (hasPayload) {
        g_footerText = ws(L"launcher ") + LAUNCHER_VERSION_W + L"  |  payload " + W(p.ix.modVersion.empty() ? "?" : p.ix.modVersion) + L" (" + W(p.id) + L")";
        if (fullPayload) {
            std::string err;
            if (verifyOnly || repair) {
                if (!VerifyBinsFull(p, err)) { Die(wantUi, "Repack data check failed: " + err); return 1; }
                Log("verify OK: trailer, index, mod blob and %u data part(s) match their SHA-256", p.tr.binCount);
                return 0;
            }
            ws loader = TempGameDir();
            if (DirExists(loader)) {
                if (UnderWine()) shadercache::TakeOut(loader, 0);
                RemoveTree(loader); Log("removed old loader folder %s", A(loader).c_str());
            }
            MkDirs(loader);
            guard.dir = loader;
            BinReader br;
            if (!br.Open(p, err, false)) { Die(wantUi, "Repack data is missing or corrupt: " + err + " (keep CoD2Online.exe, its .dat and its .bin files together)"); return 1; }
            DWORD t0 = GetTickCount();
            if (!ExtractLoaderFiles(p, br, loader, err) || !ExtractModBlob(p, loader, err)) {
                Die(wantUi, "Could not prepare the game files: " + err); return 1;
            }
            if (haveMod) ApplyOverlay(activeMod, loader);
            GenerateMenusVfs(p, br, loader);
            br.Close();
            gameDir = loader; vfsExe = p.Data(); vfsRoot = loader;
            Log("vfs repack ready in %lu ms: %s (game data stays in %u .bin part(s), VFS active in the game DLL)", GetTickCount() - t0, A(loader).c_str(), p.tr.binCount);
            CleanLegacyCache(cacheRoot);
        } else {
            // Public mod-only variant (NeedsSteamBase): the game files come from the Steam install. The mod files are
            // extracted into the cache dir and the Steam engine files are seeded/hard-linked around them (as before).
            ws root = cacheRoot + L"\\" + W(p.id);
            MkDirs(root);
            HANDLE mtx = CreateMutexW(nullptr, FALSE, (L"Local\\CoD2OnlineExtract-" + W(p.id)).c_str());
            WaitForSingleObject(mtx, INFINITE);
            PrepareOverlay(root);
            std::string err;
            if (!ExtractModBlob(p, root, err, true)) { Die(wantUi, "Could not prepare the game files: " + err); ReleaseMutex(mtx); CloseHandle(mtx); return 1; }
            if (haveMod) ApplyOverlay(activeMod, root);
            gameDir = root; ws iwdDir = root + L"\\main";   // stock iwds: extracted/linked here, or read from the Steam install (fs_cdpath)
            if (p.needsSteamBase) {
                ws steam = FindSteamGame(gameDirOverride);
                if (steam.empty()) { Die(wantUi, "Call of Duty 2 was not found. Install it from Steam (AppID 2630), or pass --game-dir <folder>."); ReleaseMutex(mtx); CloseHandle(mtx); return 1; }
                steamMode = true;
                if (SeedEngineFiles(steam, root, p)) { extra = L"+set fs_cdpath " + Quote(steam); iwdDir = steam + L"\\main"; }
            }
            GenerateMenus(p, root, iwdDir);
            ReleaseMutex(mtx); CloseHandle(mtx);
            // remove caches of other payload versions (best effort; skips anything still in use)
            WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((cacheRoot + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do { if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..") && W(p.id) != fd.cFileName) RemoveTree(cacheRoot + L"\\" + fd.cFileName); } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    } else {
        ws steam = FindSteamGame(gameDirOverride);
        if (steam.empty()) { Die(wantUi, "No payload in this launcher and Call of Duty 2 (Steam AppID 2630) was not found. Use --game-dir <folder>."); return 1; }
        Log("no payload: running the Steam install directly (%s)", A(steam).c_str());
        gameDir = steam; steamMode = true;
    }
    // ---- play mode (multiplayer only; --sp keeps the Steam singleplayer exe as before)
    // Exes in the game dir: the Steam CoD2MP_s.exe and/or the official retail exe (CoD2MP_s_retail.exe in the private
    // payload, or a retail CoD2MP_s.exe when --game-dir points at the user's own retail install).
    ws steamExe = gameDir + L"\\CoD2MP_s.exe", retailExe;
    mode::Inputs in; in.forced = forced;
    if (HasGameExe(gameDir)) { if (IsRetailPe(steamExe)) { if (IsOfficialRetailExe(steamExe)) retailExe = steamExe; } else in.haveSteamExe = true; }
    if (retailExe.empty() && IsOfficialRetailExe(gameDir + L"\\" + kRetailExeName)) retailExe = gameDir + L"\\" + kRetailExeName;
    in.haveRetailExe = !retailExe.empty();
    in.steamRunning = SteamRunning(in.steamLoggedIn);
    in.ownsApp = SteamOwnsCod2();
    in.cdKeyStored = CdKeyStored();
    ApplyFakeInputs(in);
    mode::Decision dec = mode::ChooseMode(in);
    // About to ask whether the player owns the game with a CD key of his own: not when he already typed one in the prelauncher.
    // Only looked at here, so never in Steam mode; the mod gives that key to the game (src\mod\cdkey.cpp).
    if (dec.outcome == mode::kAskLan && !cdkeystore::load(HomeDir()).key.empty()) { in.cdKeyStored = true; dec = mode::ChooseMode(in); }
    Log("mode: %s (%s) [steamExe=%d retailExe=%d steamRunning=%d loggedIn=%d owns2630=%d cdKeyStored=%d forced=%d]", mode::Name(dec.outcome),
        dec.reason.c_str(), in.haveSteamExe, in.haveRetailExe, in.steamRunning, in.steamLoggedIn, in.ownsApp, in.cdKeyStored, (int)forced);
    if (verifyOnly) { Log("verify OK"); return 0; }
    if (detectOnly) return 0;
    (void)steamMode;

    const char* title = "CoD2 Online";
    auto askLan = [&](const std::string& why) {
        if (!wantUi) { Log("LAN mode needs the player's confirmation (own CD key); not asked with --no-ui. Use --lan."); return false; }
        std::string m = why + "\n\nDo you own Call of Duty 2 with your own retail CD key? Then CoD2 Online can start in LAN mode: "
                        "LAN servers and direct IP only, no Steam. The game asks for your CD key if it does not know it yet.\n\nStart in LAN mode?";
        return MessageBoxW(nullptr, W(m).c_str(), W(title).c_str(), MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) == IDYES;
    };
    bool lan = false;
    if (sp) lan = false;
    else if (dec.outcome == mode::kNone) {
        Die(wantUi, std::string("CoD2 Online cannot start Call of Duty 2.\n\n") + kNeedOwnership + "(" + dec.reason + ")");
        return 3;
    } else if (dec.outcome == mode::kAskLan) {
        if (!askLan(std::string("Steam is not available (") + dec.reason + ").")) { Log("not started: LAN mode declined / not confirmed"); return 3; }
        lan = true;
    } else lan = dec.outcome == mode::kLan;

    {   // the manifest says asInvoker; an elevated launcher (Run as administrator) would start an elevated game, which
        // may not reach the user's non-elevated Steam client
        HANDLE tok; TOKEN_ELEVATION el = {}; DWORD n = 0;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            if (GetTokenInformation(tok, TokenElevation, &el, sizeof el, &n) && el.TokenIsElevated)
                Log("warning: running elevated (as administrator); start CoD2Online.exe normally if Steam is not found");
            CloseHandle(tok);
        }
    }
    // Starts the game and waits. started = the patch DLL reached WinMain (for the Steam exe: its DRM check passed).
    // spawnFailed = the game process could not be created at all (any other return value is the game's real exit code,
    // 0xFFFFFFFF included: that one must not be confused with a failure). Under Wine a direct start goes through the
    // start-up guard above; nothing changes on Windows.
    auto run = [&](bool lanMode, bool& started, bool& spawnFailed) -> int {
        spawnFailed = false;
        ws exe = sp ? gameDir + L"\\CoD2SP_s.exe" : lanMode ? retailExe : steamExe;
        ws cmd = Quote(exe);
        if (hasPayload && !p.ix.args.empty()) cmd += L" " + W(p.ix.args);
        if (!extra.empty() && hasPayload) cmd += L" " + extra;
        if (!pass.empty()) cmd += L" " + pass;
        // TwoFly's settings go after every other argument (also after the prelauncher's), so they win over the config
        // and over any earlier '+set' (CoD2 runs +set commands left to right, last wins). Never for singleplayer or a
        // dedicated server. Only validated name/value tokens are appended, never text from the environment as commands.
        // A prelauncher session already ends with them (AppendTwoFlyArgs): append each setting once, not twice.
        bool dedicated = !sp && IsDedicatedCmd(cmd);
        if (!sp && !dedicated && !twoflySettings.active.empty()) {
            if (twofly::ArgsEndWithSettings(cmd, twoflySettings.active)) {
                Log("twofly settings: %s already at the end of the game arguments (prelauncher); not appended again",
                    twofly::Describe(twoflySettings.active).c_str());
            } else {
                for (auto& s : twoflySettings.active) cmd += L" +set " + W(s.name) + L" " + W(s.value);
                Log("twofly settings: %s appended to the game command line (after all other arguments)", twofly::Describe(twoflySettings.active).c_str());
            }
        }
        Log("start (%s mode): %s", lanMode ? "lan" : "steam", A(cmd).c_str());
        bool guard = UnderWine() && !sp && EnvVar(L"COD2O_FROM_PRELAUNCHER").empty() && !dedicated;
        if (guard) {
            DisableWineCrashDialog();
            Log("start-up guard: on (Wine): crash retry within %llu s and first-frame watchdog %llu s, up to %d restarts",
                (unsigned long long)(StartCrashWindowMs() / 1000), (unsigned long long)(StartupLimitMs() / 1000), kMaxStartRetries);
        }
        const bool shaders = UnderWine() && !sp && !dedicated && !vfsRoot.empty();   // the game runs from the loader folder
        if (shaders) shadercache::PutIn(vfsRoot);
        int retries = 0;
        for (;;) {
            wchar_t evName[96]; swprintf_s(evName, L"Local\\CoD2OnlineStarted-%lu-%lu-%d", GetCurrentProcessId(), GetTickCount(), retries);
            HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, evName);
            STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
            std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
            std::vector<wchar_t> env = ChildEnvironment(lanMode, ev ? ws(evName) : ws(), vfsExe, vfsRoot);
            uint64_t since = NowFileTime64(), t0 = GetTickCount64();
            started = false;
            if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, env.data(), gameDir.c_str(), &si, &pi)) {
                Die(wantUi, "Could not start " + A(exe) + " (error " + std::to_string(GetLastError()) + ")"); if (ev) CloseHandle(ev); spawnFailed = true; return 0;
            }
            CloseHandle(pi.hThread);
            DWORD code = 0; bool killed = false, shown = false;
            if (!guard) {
                WaitForSingleObject(pi.hProcess, INFINITE);
                GetExitCodeProcess(pi.hProcess, &code);
            } else {
                // The last (6th) start gets three times the limit before it is given up: a slow Mac must not be killed six
                // times in a row when there is no further restart to gain.
                const uint64_t limit = StartupLimitMs() * (retries >= kMaxStartRetries ? 3 : 1); uint64_t logTick = 0;
                for (;;) {
                    if (WaitForSingleObject(pi.hProcess, (DWORD)std::min<uint64_t>(500, limit / 4 + 1)) != WAIT_TIMEOUT) { GetExitCodeProcess(pi.hProcess, &code); break; }
                    if (shown) continue;
                    StartLog s = ReadStartLog(since);
                    if (s == StartLog::Presented) { shown = true; continue; }   // from here on this start is never touched
                    if (s == StartLog::None) continue;
                    uint64_t now = GetTickCount64();
                    if (!logTick) logTick = now;
                    if (now - t0 < limit || now - logTick < limit / 2) continue;
                    // past the limit the log can only say "not a hang" (Unknown: dialog, old mod, dedicated, ...): stop reading
                    if (s != StartLog::Waiting) { shown = true; continue; }
                    std::string gone = KillGameTree(exe, pi.dwProcessId, pi.hProcess);
                    killed = true;
                    Log("start-up guard: no first frame %llu s after the start; stopped %s", (unsigned long long)(limit / 1000), gone.c_str());
                    break;
                }
            }
            uint64_t ranMs = GetTickCount64() - t0;
            RepairRegistryFolder("after the game");
            started = ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0;
            if (ev) CloseHandle(ev);
            CloseHandle(pi.hProcess);
            if (killed) {
                if (shaders) shadercache::Drop(vfsRoot);
                if (retries < kMaxStartRetries) { retries++; Log("start-up guard: starting the game again (%d/%d)", retries, kMaxStartRetries); continue; }
                Log("start-up guard: %d starts failed, not restarting", retries + 1);
                return 1;
            }
            Log("game ended: exit code %lu (0x%08lX) after %.1f s%s", (unsigned long)code, (unsigned long)code, ranMs / 1000.0,
                started ? "" : " (before WinMain)");
            if (guard && IsStartCrash(started, code, ranMs)) {
                if (shaders) shadercache::Drop(vfsRoot);
                if (retries < kMaxStartRetries) {
                    retries++;
                    Log("start-up guard: the game crashed at start-up (0x%08lX after %.1f s); starting it again (%d/%d)", (unsigned long)code,
                        ranMs / 1000.0, retries, kMaxStartRetries);
                    continue;
                }
                Log("start-up guard: %d starts crashed, not retrying", retries + 1);
            }
            if (shaders) shadercache::TakeOut(vfsRoot, since);
            return (int)code;
        }
    };
    bool started = false, spawnFailed = false;
    int code = run(lan, started, spawnFailed);
    if (spawnFailed) return 1;
    if (!lan && !sp && !started) {
        // The Steam exe ended before WinMain: its SteamStub DRM refused to start (Steam not running / not logged in /
        // CoD2 not in this Steam account's library) after showing its own message. Offer LAN mode if possible.
        Log("the game ended before WinMain (exit %d): Steam start-up check failed", code);
        if (!retailExe.empty() && askLan("The Steam start-up check of Call of Duty 2 failed (Steam not running or not logged in, "
                                         "or Call of Duty 2 is not in this Steam account's library).")) {
            code = run(true, started, spawnFailed);
            if (spawnFailed) return 1;
        } else if (retailExe.empty() && wantUi) {
            Die(true, std::string("The Steam start-up check of Call of Duty 2 failed.\n\n") + kNeedOwnership +
                      "Start Steam, log in and try again.");
        }
    }
    return code;
}
