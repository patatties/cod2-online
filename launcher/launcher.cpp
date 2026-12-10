// CoD2 Online launcher. See docs\LAUNCHER.md.
//
// Single native exe. The payload (game + mod) is appended to this exe as an overlay (see pak_format.h).
// On start: extract/verify the payload into %LOCALAPPDATA%\CoD2-Online\cache\<payload-id>\, start the
// game from there, wait, exit. Writes only under %LOCALAPPDATA%\CoD2-Online\ (cache\, mod\ for updates).
#include "pak_format.h"
#include "version.h"
#include "menupatch.h"
#include <compressapi.h>
#include <shellapi.h>
#include <shlobj.h>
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
static ws EnvVar(const wchar_t* n) { wchar_t b[2048]; DWORD k = GetEnvironmentVariableW(n, b, 2048); return (k && k < 2048) ? ws(b, k) : ws(); }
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
// ------------------------------------------------------------------ payload
struct Payload { ws exe; uint64_t exeSize = 0; Index ix; std::string id; };

static bool OpenPayload(Payload& p) {
    wchar_t me[MAX_PATH * 2]; DWORD n = GetModuleFileNameW(nullptr, me, MAX_PATH * 2); if (!n || n >= MAX_PATH * 2) return false;
    p.exe = me;
    HANDLE h = CreateFileW(me, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = false; LARGE_INTEGER sz;
    if (GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart > sizeof(Footer)) {
        p.exeSize = sz.QuadPart; Footer ft; DWORD g; LARGE_INTEGER o; o.QuadPart = sz.QuadPart - sizeof ft;
        if (SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, &ft, sizeof ft, &g, nullptr) && g == sizeof ft &&
            !memcmp(ft.magic, kMagic, 8) && ft.formatVersion == kFormatVersion && ft.indexSize < (256u << 20) &&
            ft.indexOffset + ft.indexSize + sizeof ft == p.exeSize) {
            std::vector<uint8_t> idx((size_t)ft.indexSize); o.QuadPart = ft.indexOffset;
            if (SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, idx.data(), (DWORD)idx.size(), &g, nullptr) && g == idx.size()) {
                uint8_t sha[32]; Sha256Buf(idx.data(), idx.size(), sha);
                if (HexEq(sha, ft.indexSha) && Parse(idx.data(), idx.size(), p.ix)) { p.id = Hex(sha, 8); ok = true; }
            }
        }
    }
    CloseHandle(h); return ok;
}

// Extract (or verify) a single file. fullVerify: hash existing file instead of trusting its size.
static bool DoFile(const Payload& p, size_t fi, const ws& root, bool fullVerify, DECOMPRESSOR_HANDLE dec, HANDLE src, std::vector<uint8_t>& cbuf, std::vector<uint8_t>& ubuf, std::string& err) {
    const FileEnt& f = p.ix.files[fi];
    if (IsOverlayPath(f.path)) { g_prog.done += f.size; return true; }   // replaced by the installed mod update
    ws dst = root + L"\\" + W(f.path);
    uint64_t have;
    if (FileSize(dst, have) && have == f.size) {
        if (!fullVerify) { g_prog.done += f.size; return true; }
        HANDLE h = CreateFileW(dst.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            Sha256 s; uint64_t left = f.size; bool rd = true;
            while (left && !g_prog.cancel) { DWORD k = left > ubuf.size() ? (DWORD)ubuf.size() : (DWORD)left, g = 0; if (!ReadFile(h, ubuf.data(), k, &g, nullptr) || !g) { rd = false; break; } s.update(ubuf.data(), g); left -= g; }
            CloseHandle(h);
            uint8_t sha[32]; s.final(sha);
            if (g_prog.cancel) { err = "cancelled"; return false; }
            if (rd && HexEq(sha, f.sha)) { g_prog.done += f.size; return true; }
            Log("repairing %s (hash mismatch)", f.path.c_str());
        }
    }
    // (re)extract via .part
    size_t sl = dst.find_last_of(L'\\'); MkDirs(dst.substr(0, sl));
    ws part = dst + L".part";
    SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
    HANDLE o = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (o == INVALID_HANDLE_VALUE) { err = "cannot create " + f.path + " (error " + std::to_string(GetLastError()) + ")"; return false; }
    Sha256 s; uint64_t nch = (f.size + p.ix.chunkSize - 1) / p.ix.chunkSize; bool ok = true;
    for (uint64_t c = 0; c < nch && ok; c++) {
        if (g_prog.cancel) { err = "cancelled"; ok = false; break; }
        const Chunk& ck = p.ix.chunks[(size_t)(f.firstChunk + c)];
        uint32_t ulen = (uint32_t)std::min<uint64_t>(p.ix.chunkSize, f.size - c * p.ix.chunkSize);
        if (ck.csize > cbuf.size() || ulen > ubuf.size() || ck.offset + ck.csize > p.exeSize) { err = "corrupt index"; ok = false; break; }
        LARGE_INTEGER lo; lo.QuadPart = (LONGLONG)ck.offset; DWORD g = 0;
        if (!SetFilePointerEx(src, lo, nullptr, FILE_BEGIN) || !ReadFile(src, cbuf.data(), ck.csize, &g, nullptr) || g != ck.csize) { err = "payload read error"; ok = false; break; }
        const uint8_t* data = cbuf.data();
        if (ck.method == kMethodLzms) {
            SIZE_T outn = 0;
            if (!Decompress(dec, cbuf.data(), ck.csize, ubuf.data(), ulen, &outn) || outn != ulen) { err = "decompress failed in " + f.path; ok = false; break; }
            data = ubuf.data();
        } else if (ck.method != kMethodRaw || ck.csize != ulen) { err = "bad chunk"; ok = false; break; }
        s.update(data, ulen);
        DWORD w; if (!WriteFile(o, data, ulen, &w, nullptr) || w != ulen) { err = "write error (disk full?) for " + f.path; ok = false; break; }
        g_prog.done += ulen;
    }
    CloseHandle(o);
    if (ok) {
        uint8_t sha[32]; s.final(sha);
        if (!HexEq(sha, f.sha)) { err = "hash mismatch after extract: " + f.path; ok = false; }
    }
    if (ok && !MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) { err = "rename failed for " + f.path; ok = false; }
    if (!ok) DeleteFileW(part.c_str());
    return ok;
}

// Quick check: every file present with the right size.
static bool QuickComplete(const Payload& p, const ws& root) {
    for (auto& f : p.ix.files) { if (IsOverlayPath(f.path)) continue; uint64_t s; if (!FileSize(root + L"\\" + W(f.path), s) || s != f.size) return false; }
    return true;
}

static bool ExtractAll(const Payload& p, const ws& root, bool fullVerify, std::string& err) {
    unsigned nt = std::min(8u, std::max(2u, std::thread::hardware_concurrency()));
    std::vector<size_t> order(p.ix.files.size()); for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return p.ix.files[a].size > p.ix.files[b].size; });
    std::atomic<size_t> next{0}; std::mutex em; bool failed = false;
    std::vector<std::thread> th;
    for (unsigned t = 0; t < nt; t++) th.emplace_back([&] {
        DECOMPRESSOR_HANDLE dec = nullptr; CreateDecompressor(COMPRESS_ALGORITHM_LZMS | COMPRESS_RAW, nullptr, &dec);
        HANDLE src = CreateFileW(p.exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        std::vector<uint8_t> cbuf(p.ix.chunkSize + 65536), ubuf(p.ix.chunkSize);
        for (;;) {
            size_t k = next++; if (k >= order.size()) break;
            { std::lock_guard<std::mutex> l(em); if (failed) break; }
            std::string e;
            if (src == INVALID_HANDLE_VALUE || !dec) e = "cannot open payload";
            else if (DoFile(p, order[k], root, fullVerify, dec, src, cbuf, ubuf, e)) continue;
            std::lock_guard<std::mutex> l(em); if (!failed) { failed = true; err = e; }
            break;
        }
        if (src != INVALID_HANDLE_VALUE) CloseHandle(src);
        if (dec) CloseDecompressor(dec);
    });
    for (auto& t : th) t.join();
    return !failed;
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
// Finds "Call of Duty 2" (Steam AppID 2630). Order: override, registry Steam path + libraryfolders.vdf.
static ws FindSteamGame(const ws& override) {
    if (!override.empty()) return HasGameExe(override) ? override : ws();
    ws e = EnvVar(L"COD2_GAMEDIR"); if (!e.empty() && HasGameExe(e)) return e;
    std::vector<ws> libs;
    ws steam = RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0);
    if (steam.empty()) steam = RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", KEY_WOW64_32KEY);
    if (steam.empty()) steam = RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", 0);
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
    for (auto& l : libs) {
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
    std::vector<ws> own; for (auto& f : p.ix.files) own.push_back(Lower(W(f.path)));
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
static std::vector<wchar_t> ChildEnvironment() {
    std::vector<wchar_t> env;
    ws steamDir = SteamClientDir(); bool pathSeen = false;
    LPWCH block = GetEnvironmentStringsW();
    for (LPWCH p = block; p && *p; p += wcslen(p) + 1) {
        ws var = p; size_t eq = var.find(L'=', 1);
        ws key = Lower(var.substr(0, eq)), val = eq == ws::npos ? ws() : var.substr(eq + 1);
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
    if (steamDir.empty()) Log("Steam client folder not found (registry); the game's Steam DRM will likely fail");
    if (env.empty()) env.push_back(0);
    env.push_back(0);
    return env;
}

// ------------------------------------------------------------------ mod auto-update
// UpdateCheck() (update.h): checks the public release feed, installs a newer mod package into
// %LOCALAPPDATA%\CoD2-Online\mod\<version>\; the active version is overlaid on the run dir below.
// Updating the launcher exe itself is out of scope (docs\LAUNCHER.md, "Auto-update").
#include "update.h"

// ------------------------------------------------------------------ menus (Steam tab)
// Our menu edits ship as patches (run dir patches\*.patch, from the payload or a mod update), never as Activision-derived
// files. They are applied to the stock menus in the user's own iwds -> main\zz_cod2online.iwd (menupatch.h).
// A failure only costs the Steam tab: logged, the game starts anyway.
static void GenerateMenus(const Payload& p, const ws& root, const ws& iwdDir) {
    ws rel = ws(L"main\\") + menupatch::kOutName;
    for (auto& f : p.ix.files) if (Lower(W(f.path)) == Lower(rel)) { Log("menus: prebuilt %s in the payload, not generated", A(rel).c_str()); return; }
    MkDirs(root + L"\\main");
    DWORD t0 = GetTickCount();
    if (menupatch::Generate({iwdDir}, root + L"\\patches", root + L"\\" + rel, Log)) Log("menus: ready in %lu ms", GetTickCount() - t0);
}

// ------------------------------------------------------------------ main
static void Die(bool ui, const std::string& msg) {
    Log("ERROR: %s", msg.c_str());
    if (ui) MessageBoxW(nullptr, W(msg).c_str(), (ws(L"CoD2 Online ") + LAUNCHER_VERSION_W).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    g_out = GetStdHandle(STD_ERROR_HANDLE);
    if (!g_out || g_out == INVALID_HANDLE_VALUE) {
        g_out = nullptr;
        if (AttachConsole(ATTACH_PARENT_PROCESS)) g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool verifyOnly = false, noUi = false, repair = false, sp = false, wantUi = true, noUpdate = false;
    ws cacheOverride, gameDirOverride, pass;
    for (int i = 1; i < argc; i++) {
        ws a = argv[i];
        if (a == L"--verify-only") verifyOnly = true;
        else if (a == L"--no-ui") noUi = true;
        else if (a == L"--no-update") noUpdate = true;
        else if (a == L"--repair") repair = true;
        else if (a == L"--sp") sp = true;
        else if (a == L"--mp") sp = false;
        else if (a == L"--cache-dir" && i + 1 < argc) cacheOverride = argv[++i];
        else if (a == L"--game-dir" && i + 1 < argc) gameDirOverride = argv[++i];
        else if (a == L"--version") { Log("CoD2 Online launcher %s", LAUNCHER_VERSION); return 0; }
        else { if (!pass.empty()) pass += L' '; pass += Quote(a); }
    }
    if (verifyOnly || noUi) wantUi = false;
    Payload p; bool hasPayload = OpenPayload(p);
    ws cacheRoot = cacheOverride;
    if (cacheRoot.empty()) { ws la = EnvVar(L"LOCALAPPDATA"); if (la.empty()) { Die(wantUi, "LOCALAPPDATA is not set"); return 1; } cacheRoot = la + L"\\CoD2-Online\\cache"; }
    while (cacheRoot.size() > 3 && cacheRoot.back() == L'\\') cacheRoot.pop_back();

    // Mod auto-update (payload mode only). The mod dir sits next to the cache dir. --verify-only does not go online
    // (unless a test feed is set) but still applies an already installed update.
    ModDir activeMod; bool haveMod = false;
    if (hasPayload) {
        size_t sl = cacheRoot.find_last_of(L'\\'); ws modRoot = (sl == ws::npos ? cacheRoot : cacheRoot.substr(0, sl)) + L"\\mod";
        bool skipNet = noUpdate || (verifyOnly && EnvVar(L"COD2O_TEST_UPDATE_URL").empty());
        haveMod = UpdateCheck(modRoot, p.ix.modVersion.empty() ? std::string("0") : p.ix.modVersion, wantUi, skipNet, activeMod);
        if (haveMod) for (auto& f : activeMod.files) g_overlay.push_back(Lower(W(f.path)));
    }

    ws gameDir, extra; bool steamMode = false;
    if (hasPayload) {
        g_footerText = ws(L"launcher ") + LAUNCHER_VERSION_W + L"  |  payload " + W(p.ix.modVersion.empty() ? "?" : p.ix.modVersion) + L" (" + W(p.id) + L")";
        ws root = cacheRoot + L"\\" + W(p.id);
        MkDirs(root);
        HANDLE mtx = CreateMutexW(nullptr, FALSE, (L"Local\\CoD2OnlineExtract-" + W(p.id)).c_str());
        WaitForSingleObject(mtx, INFINITE);
        PrepareOverlay(root);
        bool complete = !repair && QuickComplete(p, root);
        if (!complete || repair || verifyOnly) {
            // verifyOnly/repair hash every file; otherwise only missing/short files are (re)extracted.
            Ui ui; if (wantUi && !complete) ui.Start();
            uint64_t tot = 0; for (auto& f : p.ix.files) tot += f.size; g_prog.total = (long long)tot;
            g_prog.SetStatus(complete ? L"Verifying game files..." : L"Preparing game files (first start only)...");
            DWORD t0 = GetTickCount(); std::string err;
            bool ok = ExtractAll(p, root, repair || verifyOnly, err);
            ui.Stop();
            if (!ok) { Die(wantUi, "Could not prepare the game files: " + err); ReleaseMutex(mtx); return 1; }
            Log("payload %s ready (%llu bytes) in %.1fs", p.id.c_str(), (unsigned long long)tot, (GetTickCount() - t0) / 1000.0);
        } else Log("payload %s already extracted", p.id.c_str());
        if (haveMod) ApplyOverlay(activeMod, root);
        gameDir = root; ws iwdDir = root + L"\\main";   // stock iwds: extracted/linked here, or read from the Steam install (fs_cdpath)
        if (p.ix.flags & kFlagNeedsSteamBase) {
            ws steam = FindSteamGame(gameDirOverride);
            if (steam.empty()) { Die(wantUi, "Call of Duty 2 was not found. Install it from Steam (AppID 2630), or pass --game-dir <folder>."); ReleaseMutex(mtx); return 1; }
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
    } else {
        ws steam = FindSteamGame(gameDirOverride);
        if (steam.empty()) { Die(wantUi, "No payload in this launcher and Call of Duty 2 (Steam AppID 2630) was not found. Use --game-dir <folder>."); return 1; }
        Log("no payload: running the Steam install directly (%s)", A(steam).c_str());
        gameDir = steam; steamMode = true;
    }
    if (verifyOnly) { Log("verify OK"); return 0; }

    ws exe = gameDir + (sp ? L"\\CoD2SP_s.exe" : L"\\CoD2MP_s.exe");
    ws cmd = Quote(exe);
    if (hasPayload && !p.ix.args.empty()) cmd += L" " + W(p.ix.args);
    if (!extra.empty() && hasPayload) cmd += L" " + extra;
    if (!pass.empty()) cmd += L" " + pass;
    {   // the manifest says asInvoker; an elevated launcher (Run as administrator) would start an elevated game, which
        // may not reach the user's non-elevated Steam client
        HANDLE tok; TOKEN_ELEVATION el = {}; DWORD n = 0;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            if (GetTokenInformation(tok, TokenElevation, &el, sizeof el, &n) && el.TokenIsElevated)
                Log("warning: running elevated (as administrator); start CoD2Online.exe normally if Steam is not found");
            CloseHandle(tok);
        }
    }
    Log("start: %s", A(cmd).c_str());
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    std::vector<wchar_t> env = ChildEnvironment();
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, env.data(), gameDir.c_str(), &si, &pi)) {
        Die(wantUi, "Could not start " + A(exe) + " (error " + std::to_string(GetLastError()) + ")"); return 1;
    }
    (void)steamMode;
    CloseHandle(pi.hThread); WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess);
    return (int)code;
}
