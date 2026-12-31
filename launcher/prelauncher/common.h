// CoD2 Online prelauncher: shared helpers (strings, files, paths, log, ini, HTTP). Single translation unit:
// included by prelauncher.cpp only. See docs\PRELAUNCHER.md.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <ctime>
#include <thread>
#include <algorithm>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include "../pak_format.h"   // Sha256, Hex, payload footer/index (read the mod version of CoD2Online.exe)
#include "../cod2pack.h"     // VFS repack trailer (mod version in the trailer)
#include "../updatelist.h"   // the signed update list: asked first, GitHub second
#include "../json_ver.h"     // Json, JParse, ParseVer, VerNewer
#include "../twoflysettings.h"   // TWOFLY_COD2_SETTINGS (settings TwoFly supplies for this start)
#include "version.h"
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "uuid.lib")

typedef std::wstring ws;

// ------------------------------------------------------------------ strings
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
static ws Lower(ws s) { for (auto& c : s) c = towlower(c); return s; }
static std::string LowerA(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static std::string Fmt(const char* fmt, ...) {
    char b[4096]; va_list ap; va_start(ap, fmt); _vsnprintf_s(b, sizeof b, _TRUNCATE, fmt, ap); va_end(ap); return b;
}
static ws EnvVar(const wchar_t* n) { wchar_t b[4096]; DWORD k = GetEnvironmentVariableW(n, b, 4096); return (k && k < 4096) ? ws(b, k) : ws(); }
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
// Removes CoD colour codes (^0..^9) for display.
static std::string StripColors(const std::string& s) {
    std::string r; for (size_t i = 0; i < s.size(); i++) { if (s[i] == '^' && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '9') { i++; continue; } r += s[i]; }
    return r;
}
// Text the engine passes on its command line: no quotes, no '+' (command separator), no ';', no control chars.
static ws EngineSafe(const ws& s) {
    ws r; for (wchar_t c : s) if (c >= 32 && c != L'"' && c != L'+' && c != L';' && c != L'\\') r += c;
    while (!r.empty() && r.back() == L' ') r.pop_back();
    return r;
}
static std::string JsonEsc(const std::string& s) {
    std::string r;
    for (unsigned char c : s) {
        if (c == '"') r += "\\\""; else if (c == '\\') r += "\\\\"; else if (c == '\n') r += "\\n"; else if (c == '\r') {}
        else if (c == '\t') r += "\\t"; else if (c < 32) r += Fmt("\\u%04x", c); else r += (char)c;
    }
    return r;
}

// ------------------------------------------------------------------ files
static bool FileExists(const ws& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static bool DirExists(const ws& p) { DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static void MkDirs(const ws& p) { for (size_t i = 3; i <= p.size(); i++) if (i == p.size() || p[i] == L'\\') CreateDirectoryW(p.substr(0, i).c_str(), nullptr); }
static std::string ReadWholeFile(const ws& p, size_t maxBytes = (size_t)256 << 20) {
    std::string s; HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return s;
    char b[65536]; DWORD g; while (s.size() < maxBytes && ReadFile(h, b, sizeof b, &g, nullptr) && g) s.append(b, g);
    CloseHandle(h); return s;
}
static bool WriteWhole(const ws& p, const void* d, size_t n) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; bool ok = n == 0 || (WriteFile(h, d, (DWORD)n, &w, nullptr) && w == n);
    CloseHandle(h); return ok;
}
static bool AppendText(const ws& p, const std::string& s) {
    HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w; bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr) != 0; CloseHandle(h); return ok;
}
static uint64_t FileSize64(const ws& p) { WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0; return ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow; }
static uint64_t FileTime64(const ws& p) { WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0; return ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime; }
static uint64_t NowFileTime() { FILETIME f; GetSystemTimeAsFileTime(&f); return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }
static void RemoveTree(const ws& dir) {
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            ws p = dir + L"\\" + fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) RemoveTree(p);
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p.c_str());
            else DeleteFileW(p.c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}
static std::vector<ws> ListDirs(const ws& dir) {
    std::vector<ws> r; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do { if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) r.push_back(fd.cFileName); } while (FindNextFileW(h, &fd));
    FindClose(h); return r;
}
static bool HashFileHex(const ws& p, uint64_t& size, std::string& hex) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    pak::Sha256 s; std::vector<uint8_t> b(1 << 16); DWORD g; size = 0;
    while (ReadFile(h, b.data(), (DWORD)b.size(), &g, nullptr) && g) { s.update(b.data(), g); size += g; }
    CloseHandle(h); uint8_t d[32]; s.final(d); hex = pak::Hex(d, 32); return true;
}
static std::string Sha256Hex(const std::string& data) { uint8_t d[32]; pak::Sha256Buf(data.data(), data.size(), d); return pak::Hex(d, 32); }

// ------------------------------------------------------------------ paths (state lives in Documents\My Games\CoD2-Online)
static ws g_home;        // Documents\My Games\CoD2-Online (COD2ONLINE_HOME overrides, like the patch DLL)
static ws g_logsDir;     // g_home\logs
static ws g_ini;         // g_home\prelauncher.ini
static ws g_localRoot;   // Documents\My Games\CoD2-Online\cache (mod updates, prelauncher updates; COD2O_LOCAL_ROOT overrides, tests)
static ws g_selfPath, g_selfDir, g_originDir;

static ws SelfPath() { wchar_t b[MAX_PATH * 2]; DWORD n = GetModuleFileNameW(nullptr, b, MAX_PATH * 2); return (n && n < MAX_PATH * 2) ? ws(b, n) : ws(); }
static ws DirOf(const ws& p) { size_t s = p.find_last_of(L"\\/"); return s == ws::npos ? ws() : p.substr(0, s); }
static void InitPaths() {
    ws h = EnvVar(L"COD2ONLINE_HOME");
    if (h.empty()) {
        PWSTR docs = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &docs)) && docs) h = ws(docs) + L"\\My Games\\CoD2-Online";
        CoTaskMemFree(docs);
        if (h.empty()) h = EnvVar(L"USERPROFILE") + L"\\Documents\\My Games\\CoD2-Online";
    }
    while (!h.empty() && (h.back() == L'\\' || h.back() == L'/')) h.pop_back();
    g_home = h; g_logsDir = h + L"\\logs"; g_ini = h + L"\\prelauncher.ini";
    MkDirs(g_logsDir);
    ws la = EnvVar(L"COD2O_LOCAL_ROOT"); if (la.empty()) la = g_home + L"\\cache";   // all state in My Games; old %LOCALAPPDATA%\CoD2-Online is cleaned by the launcher
    g_localRoot = la;
    g_selfPath = SelfPath(); g_selfDir = DirOf(g_selfPath);
}

// ------------------------------------------------------------------ log (logs\prelauncher.log, rotated at 1 MB)
static std::mutex g_logMu;
static void Log(const char* fmt, ...) {
    char b[3000]; va_list ap; va_start(ap, fmt); _vsnprintf_s(b, sizeof b, _TRUNCATE, fmt, ap); va_end(ap);
    SYSTEMTIME t; GetLocalTime(&t);
    std::string line = Fmt("%04d-%02d-%02d %02d:%02d:%02d.%03d %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, b);
    std::lock_guard<std::mutex> l(g_logMu);
    if (!g_logsDir.empty()) AppendText(g_logsDir + L"\\prelauncher.log", line);
    OutputDebugStringA(line.c_str());
}
static void RotateLog() {
    ws p = g_logsDir + L"\\prelauncher.log";
    if (FileSize64(p) > (1u << 20)) MoveFileExW(p.c_str(), (p + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
}

// ------------------------------------------------------------------ settings (prelauncher.ini, UTF-16 so names may hold any character)
static void EnsureUnicodeIni(const ws& p) {
    if (FileExists(p)) return;
    static const unsigned char bom[2] = {0xFF, 0xFE}; WriteWhole(p, bom, 2);
}
static ws IniGet(const wchar_t* key, const ws& def, const ws& file = ws(), const wchar_t* sect = L"prelauncher") {
    wchar_t b[4096]; GetPrivateProfileStringW(sect, key, def.c_str(), b, 4096, (file.empty() ? g_ini : file).c_str()); return b;
}
static void IniSet(const wchar_t* key, const ws& val, const ws& file = ws(), const wchar_t* sect = L"prelauncher") {
    ws f = file.empty() ? g_ini : file; EnsureUnicodeIni(f); WritePrivateProfileStringW(sect, key, val.c_str(), f.c_str());
}
static void IniDel(const wchar_t* key, const ws& file = ws(), const wchar_t* sect = L"prelauncher") {
    ws f = file.empty() ? g_ini : file; if (FileExists(f)) WritePrivateProfileStringW(sect, key, nullptr, f.c_str());
}
// TwoFly's settings for this start (env TWOFLY_COD2_SETTINGS, parsed in prelauncher.cpp): empty without the variable,
// so Windows behaviour is unchanged. The SETTINGS tab shows them read-only (gamesettings.h) and client starts no longer
// force r_fullscreen 1 when TwoFly sets it.
static twofly::Parsed g_twofly;
static const twofly::Setting* TwoFlySetting(const char* name) { return twofly::Find(g_twofly.active, name); }
// The game always starts in exclusive fullscreen (Peter, 2026-12-17). r_fullscreen is an ARCHIVE dvar in the mod, so a
// config may have saved it as 0: every client start passes '+set r_fullscreen 1' (after the user's extra options).
// Exception: when TwoFly supplies r_fullscreen itself (macOS: 0 = borderless fullscreen), it is not forced here; the
// launcher appends TwoFly's settings after every other game argument.
static void AppendFullscreenArgs(std::vector<ws>& a) {
    if (TwoFlySetting("r_fullscreen")) return;
    a.push_back(L"+set"); a.push_back(L"r_fullscreen"); a.push_back(L"1");
}
// TwoFly's settings for a client start, after all other prelauncher arguments (StartSession). The launcher appends
// them too (at the very end of the game command line) unless the arguments already end with them, so they also win
// over an older launcher's own '+set' or the user's extra options, and appear exactly once. Never called for a
// dedicated server.
static void AppendTwoFlyArgs(std::vector<ws>& a) {
    if (g_twofly.active.empty()) return;
    ws joined;   // the launcher quotes the same way (Quote): any arg with a space gets quotes
    for (const ws& x : a) { if (!joined.empty()) joined += L' '; joined += Quote(x); }
    if (twofly::ArgsEndWithSettings(joined, g_twofly.active)) return;   // never a second copy
    for (auto& s : g_twofly.active) { a.push_back(L"+set"); a.push_back(W(s.name)); a.push_back(W(s.value)); }
}
// The old 'Borderless fullscreen' option is gone (it forced a monitor-covering borderless window, where Windows' direct-flip
// path ignores vsync and 'Sync Every Frame' still tears, docs\FIXES.md row 24). Remove its stored keys from an existing ini.
static void CleanupLegacyIni() { IniDel(L"borderless"); IniDel(L"borderless_applied"); }

// ------------------------------------------------------------------ HTTP (WinHTTP). https only (http for 127.0.0.1 = tests).
static bool UrlParts(const ws& url, bool& https, ws& host, INTERNET_PORT& port, ws& pathq) {
    URL_COMPONENTSW uc = {}; uc.dwStructSize = sizeof uc;
    wchar_t h[256], p[4096], x[4096];
    uc.lpszHostName = h; uc.dwHostNameLength = 256; uc.lpszUrlPath = p; uc.dwUrlPathLength = 4096; uc.lpszExtraInfo = x; uc.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) return false;
    https = uc.nScheme == INTERNET_SCHEME_HTTPS; host = ws(h, uc.dwHostNameLength); port = uc.nPort;
    pathq = ws(p, uc.dwUrlPathLength) + ws(x, uc.dwExtraInfoLength); if (pathq.empty()) pathq = L"/";
    return !host.empty();
}
struct HttpResult { bool ok = false; DWORD status = 0; std::string body; std::string retryAfter; };
static HttpResult Http(const wchar_t* method, const ws& url, const ws& headers, const std::string& body, DWORD timeoutMs, size_t maxBytes) {
    HttpResult r; bool https; ws host, pathq; INTERNET_PORT port;
    if (!UrlParts(url, https, host, port, pathq)) return r;
    if (!https && host != L"127.0.0.1") { Log("http: refusing non-https url"); return r; }
    if (updatelist::Blocked(host)) return r;
    HINTERNET ses = WinHttpOpen(L"CoD2Online-Prelauncher", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET con = nullptr, req = nullptr;
    if (ses) { WinHttpSetTimeouts(ses, 5000, 5000, timeoutMs, timeoutMs); con = WinHttpConnect(ses, host.c_str(), port, 0); }
    if (con) req = WinHttpOpenRequest(con, method, pathq.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
    DWORD t0 = GetTickCount();
    if (req) {
        if (!headers.empty()) WinHttpAddRequestHeaders(req, headers.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0) &&
            WinHttpReceiveResponse(req, nullptr)) {
            DWORD sz = sizeof r.status;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &r.status, &sz, WINHTTP_NO_HEADER_INDEX);
            wchar_t ra[64]; DWORD rasz = sizeof ra;
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CUSTOM, L"Retry-After", ra, &rasz, WINHTTP_NO_HEADER_INDEX)) r.retryAfter = A(ra);
            r.ok = true; char buf[16384];
            for (;;) {
                if (GetTickCount() - t0 > timeoutMs * 4) { r.ok = false; break; }
                DWORD got = 0; if (!WinHttpReadData(req, buf, sizeof buf, &got)) { r.ok = false; break; }
                if (!got) break;
                if (r.body.size() + got > maxBytes) { r.ok = false; break; }
                r.body.append(buf, got);
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    return r;
}
static HttpResult HttpGet(const ws& url, size_t maxBytes, DWORD timeoutMs = 5000) {
    return Http(L"GET", url, L"Accept: application/vnd.github+json, application/octet-stream, */*", std::string(), timeoutMs, maxBytes);
}
// Release asset URLs must point at GitHub (or the local test feed).
static bool GithubUrlOk(const ws& url) {
    if (updatelist::Knows(url)) return true;
    bool https; ws host, pq; INTERNET_PORT port; if (!UrlParts(url, https, host, port, pq)) return false;
    host = Lower(host);
    if (host == L"127.0.0.1" && !EnvVar(L"COD2O_PRELAUNCHER_FEED").empty()) return true;
    auto ends = [&](const wchar_t* suf) { size_t n = wcslen(suf); return host.size() > n && host.compare(host.size() - n, n, suf) == 0; };
    return https && (host == L"github.com" || ends(L".github.com") || ends(L".githubusercontent.com"));
}
