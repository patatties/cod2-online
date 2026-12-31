// CoD2 Online prelauncher: game sessions and debug logs.
// Every start through the prelauncher is a session with its own folder Documents\My Games\CoD2-Online\logs\<date_time>\:
//   session.ini      what was started (kind, args, versions), start/end, exit code, sent-to-Discord flag
//   system.txt       Windows/CPU/RAM/GPU/monitors, Steam state, versions, settings
//   launcher.log     CoD2Online.exe's own log (env COD2O_LAUNCHER_LOG, supported by every launcher version)
//   cod2online.log   the patch DLL's log (copied from the home folder after the game ended)
//   console_mp.log   the engine console (debug mode starts the game with +set logfile 2: unbuffered, survives a crash)
//   config_mp.cfg    the newest player profile config (passwords blanked on upload)
// Only on request (button, or "yes" after a crash) are they sent to the Discord webhook. Newest 30 sessions are kept.
#pragma once
#include "cdkey.h"
#include "common.h"
#include "feed.h"
#include <tlhelp32.h>

struct SessionInfo {
    ws dir, id;                    // folder, folder name (yyyy-mm-dd_hh-mm-ss[-n])
    std::string kind, start, end, mod, mode, args, launcherVer;
    long long exitCode = 0; bool ended = false, sent = false, debug = false;
};
static SessionInfo ReadSession(const ws& dir, const ws& id) {
    SessionInfo s; s.dir = dir; s.id = id; ws f = dir + L"\\session.ini";
    auto g = [&](const wchar_t* k) { return A(IniGet(k, L"", f, L"session")); };
    s.kind = g(L"kind"); s.start = g(L"start"); s.end = g(L"end"); s.mod = g(L"mod"); s.mode = g(L"mode"); s.args = g(L"args"); s.launcherVer = g(L"launcher");
    s.ended = !s.end.empty(); s.exitCode = _atoi64(g(L"exit").c_str()); s.sent = g(L"sent") == "1"; s.debug = g(L"debug") == "1";
    return s;
}
static std::vector<SessionInfo> ListSessions() {
    std::vector<SessionInfo> r;
    for (auto& d : ListDirs(g_logsDir)) if (FileExists(g_logsDir + L"\\" + d + L"\\session.ini")) r.push_back(ReadSession(g_logsDir + L"\\" + d, d));
    std::sort(r.begin(), r.end(), [](const SessionInfo& a, const SessionInfo& b) { return a.id > b.id; });
    return r;
}
static void PruneSessions(size_t keep) {
    auto all = ListSessions();
    for (size_t i = keep; i < all.size(); i++) RemoveTree(all[i].dir);
}
static std::string ExitText(long long code, bool ended) {
    if (!ended) return "running / interrupted";
    unsigned long c = (unsigned long)code;
    if (c == 0) return "ok";
    if (c == 3) return "not started (no Steam / CD key)";
    if (c == 1) return "exit code 1 (closed or killed)";
    if (c >= 0xC0000000ul) return Fmt("crashed (0x%08lX)", c);
    return Fmt("exit code %lu", c);
}

// ------------------------------------------------------------------ system information
static std::string RegStrA(HKEY root, const wchar_t* key, const wchar_t* val) {
    HKEY k; wchar_t b[512]; DWORD sz = sizeof b - 2, ty = 0; std::string r;
    if (RegOpenKeyExW(root, key, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, val, nullptr, &ty, (LPBYTE)b, &sz) == ERROR_SUCCESS && ty == REG_SZ) { b[sz / 2] = 0; r = A(b); }
        RegCloseKey(k);
    }
    return r;
}
static bool RegDwordV(HKEY root, const wchar_t* key, const wchar_t* val, DWORD& out) {
    HKEY k; DWORD ty = 0, sz = sizeof out; bool ok = false;
    if (RegOpenKeyExW(root, key, 0, KEY_READ, &k) == ERROR_SUCCESS) { ok = RegQueryValueExW(k, val, nullptr, &ty, (LPBYTE)&out, &sz) == ERROR_SUCCESS && ty == REG_DWORD; RegCloseKey(k); }
    return ok;
}
// Same heuristic as the launcher (launcher\mode.h): Steam running + logged in, CoD2 (AppID 2630) known to this Steam account.
static ws SteamReg() { ws t = EnvVar(L"COD2O_TEST_STEAM_REG"); return t.empty() ? ws(L"Software\\Valve\\Steam") : t; }   // tests: a fake key, as in the launcher
static bool SteamRunningLoggedIn() {
    DWORD pid = 0, user = 0; ws ap = SteamReg() + L"\\ActiveProcess";
    if (!RegDwordV(HKEY_CURRENT_USER, ap.c_str(), L"pid", pid) || !pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (!h) return false;
    DWORD code = 0; bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE; CloseHandle(h);
    return alive && RegDwordV(HKEY_CURRENT_USER, ap.c_str(), L"ActiveUser", user) && user != 0;
}
static bool SteamKnowsCod2() {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, (SteamReg() + L"\\Apps\\2630").c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k); return true;
}
static BOOL CALLBACK MonEnum(HMONITOR m, HDC, LPRECT, LPARAM lp) {
    std::string& o = *(std::string*)lp; MONITORINFOEXW mi = {}; mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(m, &mi)) return TRUE;
    DEVMODEW dm = {}; dm.dmSize = sizeof dm; EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    UINT dx = 96, dy = 96;
    typedef HRESULT(WINAPI * GetDpiForMonitor_t)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitor_t gdm = (GetDpiForMonitor_t)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    if (gdm) gdm(m, 0, &dx, &dy);
    o += Fmt("  monitor %s: %lux%lu @ %lu Hz, %u%% scaling%s\r\n", A(mi.szDevice).c_str(), dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency, dx * 100 / 96,
             (mi.dwFlags & MONITORINFOF_PRIMARY) ? " (primary)" : "");
    return TRUE;
}
static std::string SystemInfo() {
    std::string o;
    typedef LONG(WINAPI * RtlGetVersion_t)(OSVERSIONINFOW*);
    OSVERSIONINFOW ov = {}; ov.dwOSVersionInfoSize = sizeof ov;
    if (auto f = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) f(&ov);
    DWORD ubr = 0; RegDwordV(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", ubr);
    o += Fmt("Windows: %s %s (build %lu.%lu)\r\n", RegStrA(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName").c_str(),
             RegStrA(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion").c_str(), ov.dwBuildNumber, ubr);
    SYSTEM_INFO si; GetNativeSystemInfo(&si);
    o += Fmt("CPU: %s (%lu threads)\r\n", RegStrA(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString").c_str(), si.dwNumberOfProcessors);
    MEMORYSTATUSEX ms = {}; ms.dwLength = sizeof ms; GlobalMemoryStatusEx(&ms);
    o += Fmt("RAM: %.1f GB (%.1f GB free)\r\n", ms.ullTotalPhys / 1073741824.0, ms.ullAvailPhys / 1073741824.0);
    DISPLAY_DEVICEW dd = {}; dd.cb = sizeof dd; std::vector<std::string> gpus;
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); i++, dd.cb = sizeof dd) {
        std::string n = A(dd.DeviceString); if (std::find(gpus.begin(), gpus.end(), n) == gpus.end()) gpus.push_back(n);
    }
    for (auto& g : gpus) o += "GPU: " + g + "\r\n";
    o += "Displays:\r\n"; EnumDisplayMonitors(nullptr, nullptr, MonEnum, (LPARAM)&o);
    o += Fmt("Steam: %s, CoD2 (2630) in library: %s\r\n", SteamRunningLoggedIn() ? "running and logged in" : "not active", SteamKnowsCod2() ? "yes" : "no");
    BOOL wow = FALSE; IsWow64Process(GetCurrentProcess(), &wow);
    o += Fmt("64-bit Windows: %s\r\n", wow ? "yes" : "no");
    return o;
}

// ------------------------------------------------------------------ collecting logs after a session
// Copies `src` into the session folder if it was written during the session.
static void CollectIfFresh(const ws& src, const ws& dst, uint64_t since) {
    if (!FileExists(src)) return;
    if (FileTime64(src) + 20000000ull < since) return;   // 2 s slack; older = from an earlier run
    CopyFileW(src.c_str(), dst.c_str(), FALSE);
}
// config_mp.cfg of every player profile, last used first.
struct ProfileConfig { ws name, path; uint64_t time; };
static std::vector<ProfileConfig> ProfileConfigs() {
    std::vector<ProfileConfig> r;
    for (const wchar_t* sub : {L"\\main\\players", L"\\players"})
        for (auto& d : ListDirs(g_home + sub)) {
            ws f = g_home + sub + L"\\" + d + L"\\config_mp.cfg"; if (FileExists(f)) r.push_back({d, f, FileTime64(f)});
        }
    std::stable_sort(r.begin(), r.end(), [](const ProfileConfig& a, const ProfileConfig& b) { return a.time > b.time; });
    return r;
}
static ws NewestProfileConfig() { auto p = ProfileConfigs(); return p.empty() ? ws() : p[0].path; }
static void CollectSessionLogs(const ws& dir, uint64_t since) {
    CollectIfFresh(g_home + L"\\cod2online.log", dir + L"\\cod2online.log", since);
    CollectIfFresh(g_home + L"\\main\\console_mp.log", dir + L"\\console_mp.log", since);
    ws cfg = NewestProfileConfig(); if (!cfg.empty()) CopyFileW(cfg.c_str(), (dir + L"\\config_mp.cfg").c_str(), FALSE);
}

// ------------------------------------------------------------------ privacy filter (applied to everything that is uploaded)
// The user's profile path becomes %USERPROFILE%; lines with a CD key, or a password value, are blanked.
static std::string Redact(const std::string& text) {
    std::string prof = A(EnvVar(L"USERPROFILE")), lprof = LowerA(prof), out; out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        size_t e = text.find('\n', i); if (e == std::string::npos) e = text.size(); else e++;
        std::string line = text.substr(i, e - i), l = LowerA(line); i = e;
        bool secret = l.find("cdkey") != std::string::npos || l.find("cd key") != std::string::npos || l.find("codkey") != std::string::npos ||
                      l.find("key_") != std::string::npos ||
                      (l.find("password") != std::string::npos && (l.find("set ") != std::string::npos || l.find("seta ") != std::string::npos || l.find("sets ") != std::string::npos));
        if (secret) { out += "[line removed: password/CD key]\r\n"; continue; }
        if (!lprof.empty()) for (size_t p; (p = l.find(lprof)) != std::string::npos;) { line.replace(p, prof.size(), "%USERPROFILE%"); l.replace(p, prof.size(), "%userprofile%"); }
        out += line;
    }
    cdkey::Scrub(out);   // the player's own key itself, wherever it appears (plain or dashed)
    return out;
}

// ------------------------------------------------------------------ Discord
// The webhook URL is baked in at build time (build\gen\webhook_gen.h from secrets\discord_webhook.txt, XOR-obfuscated so it is not a
// plain string in the exe; the owner accepted that it can be extracted). `discord_webhook` in prelauncher.ini overrides it.
#if __has_include("webhook_gen.h")
#include "webhook_gen.h"
#else
static const unsigned char kWebhookObf[] = {0}; static const unsigned kWebhookLen = 0;
#endif
static std::string WebhookUrl() {
    std::string t = A(EnvVar(L"COD2O_TEST_WEBHOOK"));   // tests only: a local fake endpoint
    if (t.compare(0, 17, "http://127.0.0.1:") == 0) return t;
    std::string u = A(IniGet(L"discord_webhook", L""));
    if (u.empty()) for (unsigned i = 0; i < kWebhookLen; i++) u += (char)(kWebhookObf[i] ^ (unsigned char)(0xA5 + i * 37));
    bool ok = false;
    for (const char* pre : {"https://discord.com/api/webhooks/", "https://discordapp.com/api/webhooks/", "https://canary.discord.com/api/webhooks/", "https://ptb.discord.com/api/webhooks/"})
        if (u.compare(0, strlen(pre), pre) == 0 && u.size() > strlen(pre) + 10) ok = true;
    return ok ? u : std::string();
}

struct SendResult { bool ok = false; std::string msg; };
// Uploads one session: a short summary message + the log files (tails if they are too large; Discord allows 10 MB per message).
// Files of a session as they would go to Discord: redacted, the end of each kept within the 8 MB budget.
struct OutFile { std::string name, data; };
static std::vector<OutFile> SessionFiles(const SessionInfo& s) {
    static const wchar_t* files[] = {L"system.txt", L"launcher.log", L"cod2online.log", L"console_mp.log", L"config_mp.cfg", L"prelauncher.log"};
    std::vector<OutFile> fs;
    for (auto f : files) {
        std::string d = f == ws(L"prelauncher.log") ? std::string() : ReadWholeFile(s.dir + L"\\" + f, 64u << 20);
        if (f == ws(L"prelauncher.log")) {   // tail of the global prelauncher log for context
            std::string all = ReadWholeFile(g_logsDir + L"\\prelauncher.log"); d = all.size() > 200000 ? all.substr(all.size() - 200000) : all;
        }
        if (!d.empty()) fs.push_back({A(f), Redact(d)});
    }
    // Budget 8 MB in total: find a cap so that sum(min(size, cap)) fits, keep the END of each file (the error is usually there).
    const size_t budget = 8u << 20; size_t total = 0; for (auto& f : fs) total += f.data.size();
    if (total > budget) {
        size_t lo = 0, hi = budget;
        while (lo < hi) { size_t mid = (lo + hi + 1) / 2, sum = 0; for (auto& f : fs) sum += std::min(f.data.size(), mid); if (sum <= budget) lo = mid; else hi = mid - 1; }
        for (auto& f : fs) if (f.data.size() > lo) {
            size_t cut = f.data.size() - lo; f.data = Fmt("[... first %zu bytes cut (Discord size limit), only the end ...]\r\n", cut) + f.data.substr(cut);
        }
    }
    return fs;
}
static const size_t kFeedbackMax = 1800;
// The Discord message text. s == nullptr: feedback without logs.
static std::string FeedbackText(const SessionInfo* s, const std::string& name, const std::string& comment, const std::string& launcherVer, const std::string& modVer) {
    std::string who = name.empty() ? "unknown" : name, text;
    if (s) text = Fmt("**CoD2 Online feedback + debug logs** from **%s**\n", who.c_str()) +
        Fmt("Session `%s` (%s) - %s\n", A(s->id).c_str(), s->kind.c_str(), ExitText(s->exitCode, s->ended).c_str()) +
        Fmt("prelauncher %s | launcher %s | mod %s | mode %s%s\n", PRELAUNCHER_VERSION, s->launcherVer.empty() ? "?" : s->launcherVer.c_str(),
            s->mod.empty() ? "?" : s->mod.c_str(), s->mode.empty() ? "auto" : s->mode.c_str(), s->debug ? " | debug" : "");
    else text = Fmt("**CoD2 Online feedback** from **%s**\nprelauncher %s | launcher %s | mod %s\n", who.c_str(), PRELAUNCHER_VERSION,
                    launcherVer.empty() ? "?" : launcherVer.c_str(), modVer.empty() ? "?" : modVer.c_str());
    std::string c = comment.empty() ? std::string("(no description)") : comment;
    if (c.size() > kFeedbackMax) c = c.substr(0, kFeedbackMax) + "...";
    text += "> " + c;
    for (size_t p; (p = text.find("@")) != std::string::npos;) text.replace(p, 1, "(at)");   // no pings, even with allowed_mentions
    return text;
}
// Exactly what leaves the computer, for the confirmation before sending.
static std::string FeedbackPreview(const SessionInfo* s, const std::string& name, const std::string& comment, const std::string& launcherVer, const std::string& modVer) {
    std::string t = "This goes to the CoD2 Online Discord channel:\r\n\r\n" + FeedbackText(s, name, comment, launcherVer, modVer) + "\r\n\r\n";
    if (s) {
        auto fs = SessionFiles(*s); size_t tot = 0;
        t += "Log files of this session:\r\n";
        for (auto& f : fs) { t += Fmt("   %s  (%.1f KB)\r\n", f.name.c_str(), f.data.size() / 1024.0); tot += f.data.size(); }
        if (fs.empty()) t += "   (none)\r\n";
        t += Fmt("   total %.1f MB\r\n\r\n", tot / 1048576.0);
        t += "Logs can contain your Windows user name, your Steam name and server IP addresses. Your profile folder is replaced by "
             "%USERPROFILE% and passwords are blanked. Your CD key is never sent.\r\n";
    } else t += "No log files are sent.\r\n";
    return t;
}
// Sends feedback to the webhook; s == nullptr: only the message.
static SendResult SendFeedback(const SessionInfo* s, const std::string& name, const std::string& comment, const std::string& launcherVer = std::string(), const std::string& modVer = std::string()) {
    SendResult res; std::string url = WebhookUrl();
    if (url.empty()) { res.msg = "No Discord webhook built in or configured."; return res; }
    std::vector<OutFile> fs; if (s) { fs = SessionFiles(*s); if (fs.empty()) { res.msg = "This session has no log files."; return res; } }
    std::string text = FeedbackText(s, name, comment, launcherVer, modVer);
    std::string pj = "{\"username\":\"CoD2 Online\",\"content\":\"" + JsonEsc(text) + "\",\"allowed_mentions\":{\"parse\":[]},\"attachments\":[";
    for (size_t i = 0; i < fs.size(); i++) pj += Fmt("%s{\"id\":%zu,\"filename\":\"%s\"}", i ? "," : "", i, fs[i].name.c_str());
    pj += "]}";
    uint8_t rnd[32]; std::string seed = text + Fmt("%lu", GetTickCount()); pak::Sha256Buf(seed.data(), seed.size(), rnd);
    std::string boundary = "----cod2o" + pak::Hex(rnd, 12) + Fmt("%lu", GetTickCount());
    std::string body = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" + pj + "\r\n";
    for (size_t i = 0; i < fs.size(); i++)
        body += "--" + boundary + Fmt("\r\nContent-Disposition: form-data; name=\"files[%zu]\"; filename=\"%s\"\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n", i, fs[i].name.c_str()) + fs[i].data + "\r\n";
    body += "--" + boundary + "--\r\n";
    ws hdr = W("Content-Type: multipart/form-data; boundary=" + boundary);
    std::string full = url + (url.find('?') == std::string::npos ? "?wait=true" : "&wait=true");
    HttpResult r = Http(L"POST", W(full), hdr, body, 60000, 1 << 20);
    if (r.ok && (r.status == 200 || r.status == 204)) {
        res.ok = true; res.msg = s ? Fmt("Sent to Discord (%zu files, %.1f MB).", fs.size(), body.size() / 1048576.0) : std::string("Feedback sent to Discord.");
        if (s) IniSet(L"sent", L"1", s->dir + L"\\session.ini", L"session");
    } else if (r.ok && r.status == 429) res.msg = "Discord: too many messages in a row. Try again in " + (r.retryAfter.empty() ? std::string("a minute") : r.retryAfter + " s") + ".";
    else if (r.ok && r.status == 413) res.msg = "Discord: the logs are too large.";
    else if (r.ok && (r.status == 401 || r.status == 404)) res.msg = Fmt("Discord: the webhook no longer exists (http %lu).", r.status);
    else if (r.ok) res.msg = Fmt("Discord answered http %lu.", r.status);
    else res.msg = "Could not reach Discord.";
    Log("discord: %s -> %s", s ? A(s->id).c_str() : "feedback", res.msg.c_str());
    return res;
}
static SendResult SendSession(const SessionInfo& s, const std::string& name, const std::string& comment) { return SendFeedback(&s, name, comment); }

// ------------------------------------------------------------------ starting a session (no UI; used by the window and --selftest)
struct SessionStart {
    std::string kind, mode, pin, expectedMod; std::vector<ws> args; bool debug = true;
    ws gameExe; GameExeInfo exe;
};
struct SessionProc { ws dir; HANDLE proc = nullptr; uint64_t since = 0, tick = 0; int retries = 0; };

// Start-up crash: a client that dies with an access violation within seconds. Under Wine on Apple Silicon that happens on about a third
// of the starts (Wine bug 60494, docs\FIXES.md row 26) and a new start usually works, so the prelauncher starts the game again. A crash
// later in the game is a real one and is never retried.
static const int kMaxStartRetries = 5;   // 6 starts; the Mac/Wine start-up crash (WineHQ 60494) is random
static uint64_t StartCrashWindowMs() { ws t = EnvVar(L"COD2O_TEST_CRASH_WINDOW_MS"); return t.empty() ? 20000 : (uint64_t)_wtoi(t.c_str()); }   // env: tests
static ws WineKey() { ws t = EnvVar(L"COD2O_TEST_WINE_REG"); return t.empty() ? ws(L"Software\\Wine") : t; }   // env: tests, never the real key
static bool UnderWine() {
    if (EnvVar(L"COD2O_TEST_WINE") == L"1") return true;
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, WineKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k); return true;
}
static bool IsStartCrash(bool client, DWORD code, uint64_t ms) {
    if (!client || ms >= StartCrashWindowMs()) return false;
    if (code == 0xC0000005ul) return true;
    // under Wine a crashed start can end with another exception code too (e.g. 0xC0000029). Exception codes only: 0/3 are
    // normal ends, 1 is a kill and 0xFFFFFFFF is exit(-1) after an error dialog (a player closed it)
    return UnderWine() && (code & 0xF0000000ul) == 0xC0000000ul;
}

// ------------------------------------------------------------------ Wine (Mac): crash dialog off, start-up hang watchdog
// On the Mac the process that crashed in Wine bug 60494 usually does not end: Wine's crash dialog / winedbg holds it, the window stays
// black and the session never finishes, so the restart above never gets its turn. Both parts below do nothing on Windows.
// winedbg reads ShowCrashDialog at every crash; 0 = end the crashed program without a dialog. Not put back afterwards: the dialog
// only ever blocks an unattended start.
static void DisableWineCrashDialog() {
    if (!UnderWine()) return;
    ws key = WineKey() + L"\\WineDbg"; DWORD v = 1;
    if (RegDwordV(HKEY_CURRENT_USER, key.c_str(), L"ShowCrashDialog", v) && v == 0) return;
    v = 0; LSTATUS e = RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"ShowCrashDialog", REG_DWORD, &v, sizeof v);
    if (e == ERROR_SUCCESS) Log("wine: crash dialog disabled (ShowCrashDialog=0)");
    else Log("wine: could not disable the crash dialog (error %ld)", e);
}

// A local start under Wine that has not presented its first frame after this time is a hung start (a black window, e.g. a
// crashed process held by winedbg). 60 s: a healthy Mac start can take 35 s to its first frame (measured; DXVK/MoltenVK
// compile pipelines on the first frames), so 35 s cut slow healthy starts short.
static uint64_t StartupLimitMs() { ws t = EnvVar(L"COD2O_TEST_STARTUP_MS"); return t.empty() ? 60000 : (uint64_t)_wtoi(t.c_str()); }   // env: tests
enum class StartLog { None, Unknown, Waiting, Presented };   // no log of this run yet | cannot tell | Wine, no frame yet | first frame shown
// The literal texts come from src\main.cpp (logWine), src\mod\framepacing.cpp and d3dguard.cpp. When the mod could not hook Present (or
// skipped a step after an exception) a healthy game never logs its first frame either: Unknown, hands off.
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
static StartLog ReadStartLog(uint64_t since) {
    ws p = EnvVar(L"COD2O_TEST_GAMELOG"); if (p.empty()) p = g_home + L"\\cod2online.log";
    if (!FileExists(p) || FileTime64(p) < since) return StartLog::None;   // still the log of an earlier run
    return ClassifyStartLog(ReadWholeFile(p, 4 << 20));
}
// Ends CoD2Online.exe and the game / winedbg processes below it. Only descendants: a server hosted from this prelauncher runs the same
// exe name and must survive.
static void KillSession(const SessionProc& sp) {
    std::vector<PROCESSENTRY32W> all; std::vector<DWORD> tree{GetProcessId(sp.proc)}; std::vector<HANDLE> hs; std::string names = "CoD2Online.exe";
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe = {}; pe.dwSize = sizeof pe;
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) all.push_back(pe);
        CloseHandle(snap);
    }
    for (size_t i = 0; i < tree.size(); i++) for (auto& e : all) {
        if (e.th32ParentProcessID != tree[i] || std::find(tree.begin(), tree.end(), e.th32ProcessID) != tree.end()) continue;
        tree.push_back(e.th32ProcessID); ws n = Lower(e.szExeFile);
        if (n != L"cod2mp_s_retail.exe" && n != L"cod2mp_s.exe" && n != L"winedbg.exe") continue;
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, e.th32ProcessID)) { hs.push_back(h); names += ", " + A(e.szExeFile); }
    }
    TerminateProcess(sp.proc, 1);   // first, so it does not react to the game ending
    for (HANDLE h : hs) TerminateProcess(h, 1);
    for (HANDLE h : hs) { WaitForSingleObject(h, 3000); CloseHandle(h); }   // gone before the next start
    Log("session %s: stopped %s", A(sp.dir).c_str(), names.c_str());
}
// The last (6th) start gets three times the limit before it is given up: a slow Mac must not be killed six times in a row
// when there is no further restart to gain.
static uint64_t WatchLimitMs(int retries) { return StartupLimitMs() * (retries >= kMaxStartRetries ? 3 : 1); }
// Runs on the session's own thread. Returns true when the start hung (nothing on screen WatchLimitMs after the start) and was ended.
// The game itself must also have been running for half that time: a start that first downloads an update gets its full chance.
static bool WatchStart(const SessionProc& sp) {
    if (!UnderWine()) return false;
    const uint64_t limit = WatchLimitMs(sp.retries); uint64_t logTick = 0;
    while (WaitForSingleObject(sp.proc, (DWORD)std::min<uint64_t>(1000, limit / 4 + 1)) == WAIT_TIMEOUT) {
        StartLog s = ReadStartLog(sp.since); uint64_t now = GetTickCount64();
        if (s == StartLog::Presented) return false;   // from here on the session is never touched
        if (s == StartLog::None) continue;
        if (!logTick) logTick = now;
        if (now - sp.tick < limit || now - logTick < limit / 2) continue;
        if (s != StartLog::Waiting) return false;
        KillSession(sp); return true;
    }
    return false;
}

static std::string NowText() { SYSTEMTIME t; GetLocalTime(&t); return Fmt("%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond); }
static ws NewSessionDir() {
    SYSTEMTIME t; GetLocalTime(&t);
    ws base = g_logsDir + L"\\" + W(Fmt("%04d-%02d-%02d_%02d-%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond)), d = base;
    for (int i = 2; DirExists(d); i++) d = base + L"-" + std::to_wstring(i);
    MkDirs(d); return d;
}
// Child environment: COD2O_LAUNCHER_LOG -> this session's launcher.log (every launcher version writes it), COD2ONLINE_DEBUG=1 in
// debug mode (the patch DLL may log more), never a Spacewar AppID left over from the prelauncher's own Steam browsing.
static std::vector<wchar_t> SessionEnv(const ws& sessionDir, bool debug) {
    std::vector<wchar_t> env; LPWCH block = GetEnvironmentStringsW();
    for (LPWCH p = block; p && *p; p += wcslen(p) + 1) {
        ws var = p; size_t eq = var.find(L'=', 1); ws key = Lower(var.substr(0, eq));
        if (key == L"cod2o_launcher_log" || key == L"cod2online_debug" || key == L"cod2o_from_prelauncher" || key == L"steamappid" || key == L"steamgameid" || key == L"steamoverlaygameid") continue;
        env.insert(env.end(), var.begin(), var.end()); env.push_back(0);
    }
    if (block) FreeEnvironmentStringsW(block);
    // COD2O_FROM_PRELAUNCHER: CoD2Online.exe 0.2.1+ opens the prelauncher on a plain start; this makes it start the game.
    ws add[] = {L"COD2O_FROM_PRELAUNCHER=1", L"COD2O_LAUNCHER_LOG=" + sessionDir + L"\\launcher.log", debug ? ws(L"COD2ONLINE_DEBUG=1") : ws()};
    for (auto& v : add) if (!v.empty()) { env.insert(env.end(), v.begin(), v.end()); env.push_back(0); }
    env.push_back(0); return env;
}
static bool BeginSession(const SessionStart& st, SessionProc& out, DWORD& err) {
    ws dir = NewSessionDir(), ini = dir + L"\\session.ini";
    ws cmd = Quote(st.gameExe); std::string args;
    for (auto& a : st.args) { cmd += L" " + Quote(a); args += (args.empty() ? "" : " ") + A(Quote(a)); }
    IniSet(L"kind", W(st.kind), ini, L"session"); IniSet(L"start", W(NowText()), ini, L"session"); IniSet(L"mod", W(st.expectedMod), ini, L"session");
    IniSet(L"mode", W(st.mode), ini, L"session"); IniSet(L"args", W(args), ini, L"session");
    IniSet(L"launcher", W(st.exe.launcherVer), ini, L"session"); IniSet(L"debug", st.debug ? L"1" : L"0", ini, L"session");
    std::string sys = "CoD2 Online debug logs\r\n======================\r\n" + Fmt("Session: %s (%s)\r\n", A(dir.substr(g_logsDir.size() + 1)).c_str(), st.kind.c_str()) +
        Fmt("Start: %s\r\nPrelauncher %s (%s)\r\nCoD2Online.exe: %s, launcher %s, mod inside the exe %s\r\n", NowText().c_str(), PRELAUNCHER_VERSION, A(g_selfPath).c_str(),
            A(st.gameExe).c_str(), st.exe.launcherVer.c_str(), st.exe.payloadMod.c_str()) +
        Fmt("Version choice: %s, expected mod %s, mode %s, debug %s\r\nArguments: %s\r\n\r\n", st.pin.c_str(), st.expectedMod.c_str(), st.mode.c_str(),
            st.debug ? "on" : "off", args.c_str()) + SystemInfo();
    std::string inst; for (auto& v : InstalledMods()) inst += " " + v; sys += "Downloaded mods:" + (inst.empty() ? std::string(" none") : inst) + "\r\n";
    WriteWhole(dir + L"\\system.txt", sys.data(), sys.size());
    Log("session %s: %s %s", A(dir).c_str(), st.kind.c_str(), args.c_str());
    std::vector<wchar_t> env = SessionEnv(dir, st.debug);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    out.dir = dir; out.since = NowFileTime(); out.tick = GetTickCount64();
    // CREATE_NO_WINDOW: CoD2Online.exe is a GUI exe (no effect); a console stand-in (tests) must never get a console window, which
    // Windows Terminal would open on the user's desktop even from a hidden test desktop.
    if (!CreateProcessW(st.gameExe.c_str(), cl.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, env.data(), DirOf(st.gameExe).c_str(), &si, &pi)) {
        err = GetLastError(); Log("session: cannot start %s (error %lu)", A(st.gameExe).c_str(), err);
        IniSet(L"end", W(NowText()), ini, L"session"); IniSet(L"exit", L"4294967295", ini, L"session"); return false;
    }
    CloseHandle(pi.hThread); out.proc = pi.hProcess; return true;
}
// Waits for CoD2Online.exe (which waits for the game), collects the logs and records the result. Returns the exit code;
// ranMs = how long the process ran. hung (client sessions): watch the start-up and report whether it hung and was ended.
static DWORD FinishSession(const SessionProc& sp, uint64_t* ranMs = nullptr, bool* hung = nullptr) {
    if (hung) *hung = WatchStart(sp);
    WaitForSingleObject(sp.proc, INFINITE); DWORD code = 0; GetExitCodeProcess(sp.proc, &code); CloseHandle(sp.proc);
    if (ranMs) *ranMs = GetTickCount64() - sp.tick;
    CollectSessionLogs(sp.dir, sp.since);
    std::string end = NowText(); ws ini = sp.dir + L"\\session.ini";
    AppendText(sp.dir + L"\\system.txt", Fmt("\r\nEnd: %s, exitcode %lu (0x%08lX)\r\n", end.c_str(), code, code));
    IniSet(L"end", W(end), ini, L"session"); IniSet(L"exit", std::to_wstring((unsigned long)code), ini, L"session");
    Log("session %s ended: exit %lu", A(sp.dir).c_str(), code);
    return code;
}

// ZIP LOGS: zips a folder with the tar.exe that ships with Windows 10/11 (no window). Returns "" or an error text.
static std::string ZipFolder(const ws& dir, const ws& zip) {
    ws tar = EnvVar(L"SystemRoot") + L"\\System32\\tar.exe";
    if (!FileExists(tar)) return "tar.exe not found (needs Windows 10 1803 or newer)";
    DeleteFileW(zip.c_str());
    ws cmd = Quote(tar) + L" -a -c -f " + Quote(zip) + L" -C " + Quote(dir) + L" .";
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {}; std::vector<wchar_t> cl(cmd.begin(), cmd.end()); cl.push_back(0);
    if (!CreateProcessW(tar.c_str(), cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) return Fmt("cannot start tar.exe (error %lu)", GetLastError());
    DWORD code = 1; if (WaitForSingleObject(pi.hProcess, 120000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code); else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    if (code != 0 || FileSize64(zip) == 0) return Fmt("tar.exe failed (exit %lu)", code);
    return std::string();
}
static ws LogsZipName() { SYSTEMTIME t; GetLocalTime(&t); return W(Fmt("cod2-logs-%04d%02d%02d-%02d%02d.zip", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute)); }
