// CoD2 Online prelauncher (CoD2Online-Prelauncher.exe). See docs\PRELAUNCHER.md.
//
// A window in front of CoD2Online.exe, in the dark olive look of the CoD menus (same set-up as the cod4-online prelauncher):
//   PLAY      one calm line with the version / update state + a small WHAT'S NEW link (notes in an overlay), play mode,
//             CD key (cdkey.h) and PLAY; everything else (mod version pin, debug logs, skip this window, extra options,
//             other exe, logs / feedback tools) sits in a small OPTIONS overlay so the default view stays quiet
//   SERVERS   favorites, internet (master server), LAN, Steam lobbies (friends first) and recent servers; search, filters,
//             sort, join, right-click menu, direct address
//   HOST      start a listen or dedicated server (optionally advertised as a Steam lobby)
//   SETTINGS  every setting the game saves in config_mp.cfg of a profile: search, change, save (gamesettings.h)
//   FEEDBACK  a message to the Discord channel, optionally with the debug logs of a session; shows first what is sent
// State: Documents\My Games\CoD2-Online\ (prelauncher.ini, favorites.txt, recent-servers.txt, logs\). Self-update: feed.h.
#include "common.h"
#include "feed.h"
#include "sessions.h"
#include "gamesettings.h"
#include "servers.h"
#include "selftest.h"
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include "theme.h"
#include "../../src/steam/cod2steam.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>

// ------------------------------------------------------------------ ids
enum {
    IDC_TAB0 = 100, IDC_TAB1, IDC_TAB2, IDC_TAB3, IDC_TAB4, IDC_STATUS,   // TAB3 = FEEDBACK, TAB4 = SETTINGS (drawn between HOST and FEEDBACK)
    IDC_VER = 200, IDC_VERREFRESH, IDC_NOTES, IDC_MODE, IDC_DEBUG, IDC_EXTRA, IDC_INFO, IDC_BROWSE, IDC_PLAY, IDC_UPD,
    IDC_NOTESBTN, IDC_OPTIONS,
    IDC_SKIP, IDC_OPENLOGS, IDC_ZIPLOGS, IDC_GOFEEDBACK, IDC_KEYLBL, IDC_KEY0, IDC_KEY1, IDC_KEY2, IDC_KEY3, IDC_KEY4, IDC_KEYINFO,
    IDC_OV_SHADE = 250, IDC_OV_FRAME, IDC_OV_PANEL, IDC_NOTES_TITLE, IDC_NOTESCLOSE, IDC_OPT_TITLE, IDC_OPT_LBLVER, IDC_OPT_LBLEXTRA, IDC_OPTCLOSE,
    IDC_SRC = 300, IDC_REFRESH, IDC_FILTER, IDC_HIDEEMPTY, IDC_HIDEFULL, IDC_HIDEPW, IDC_HIDEMOD, IDC_F_GT, IDC_F_MAP, IDC_F_PING, IDC_LIST, IDC_PASS, IDC_JOIN, IDC_FAV, IDC_IP, IDC_IPJOIN, IDC_IPFAV,
    IDC_H_NAME = 400, IDC_H_MAP, IDC_H_GT, IDC_H_MAX, IDC_H_PW, IDC_H_PORT, IDC_H_DEDI, IDC_H_SELFJOIN, IDC_H_STEAM, IDC_H_FRIENDS, IDC_H_START,
    IDC_SESS = 500, IDC_COMMENT, IDC_NAME, IDC_ASKCRASH, IDC_SEND, IDC_OPENDIR, IDC_INCLOGS, IDC_FBZIP,
    IDC_S_PROFILE = 600, IDC_S_PATH, IDC_S_RELOAD, IDC_S_SEARCH, IDC_S_SHOW, IDC_S_LIST, IDC_S_NAME, IDC_S_HINT, IDC_S_EDIT, IDC_S_COMBO, IDC_S_CHECK, IDC_S_APPLY, IDC_S_COUNT, IDC_S_SAVE,
    IDM_JOIN = 900, IDM_FAV, IDM_COPY,
};
enum { WM_APP_RELEASES = WM_APP + 1, WM_APP_SELFUPDATED, WM_APP_SESSION_DONE, WM_APP_SERVER, WM_APP_SERVERS_DONE, WM_APP_SENT, WM_APP_ZIPPED };
enum { TIMER_STEAM = 1, TIMER_SELFJOIN = 2, TIMER_SHOT = 3 };
static const wchar_t* const kStockMaps[] = {L"mp_breakout", L"mp_brecourt", L"mp_burgundy", L"mp_carentan", L"mp_dawnville", L"mp_decoy", L"mp_downtown",
                                            L"mp_farmhouse", L"mp_harbor", L"mp_leningrad", L"mp_matmata", L"mp_railyard", L"mp_rhine", L"mp_toujane", L"mp_trainstation"};
static const int kBaseW = 720, kBaseH = 552;   // client size at 96 dpi (minimum)

// ------------------------------------------------------------------ state (UI thread unless noted)
static HWND g_hwnd, g_status;
static HFONT g_font, g_fontBig, g_fontTitle, g_fontSmall, g_fontBtn, g_fontSub;
static int g_dpi = 96;
static int S(int v) { return MulDiv(v, g_dpi, 96); }
static const int kTabs = 5;
static std::vector<HWND> g_page[kTabs];
static int g_tabSel = 0;
static HWND H(int id) { return GetDlgItem(g_hwnd, id); }
static std::vector<ws> g_myArgs;
static bool g_noUpdate = false, g_quitting = false, g_autoplay = false;
static bool g_testHost = false;   // tests: COD2O_TEST_START=host, the skip-window start presses HOST instead of PLAY
static ws g_shotFile;   // tests: COD2O_SCREENSHOT

static ws g_gameExe; static GameExeInfo g_exe;
static std::vector<Release> g_rels; static bool g_relsLoaded = false, g_feedFailed = false;
static std::vector<std::string> g_verItems;   // combo index -> "latest" or a version
static int g_clientRunning = 0, g_serverRunning = 0; static bool g_sending = false, g_zipping = false;
static std::string g_pendingSelfUpdate;

static std::vector<ServerInfo> g_servers; static std::vector<int> g_view; static int g_gen = 0;
static int g_sortCol = 5; static bool g_sortDesc = true; static bool g_refreshing = false;
static std::atomic<bool> g_cancelQuery{false};
static std::vector<SessionInfo> g_sessions;
static bool g_steamOn = false, g_steamBrowsing = false;
static std::string g_selfJoinAddr;

static void Status(const ws& s) { SetWindowTextW(g_status, s.c_str()); }
static void Status(const std::string& s) { Status(W(s)); }
static ws GetText(int id) { HWND h = H(id); int n = GetWindowTextLengthW(h); ws s(n + 1, 0); GetWindowTextW(h, &s[0], n + 1); s.resize(n); return s; }
static bool Checked(int id) { auto i = theme::g_checks.find(id); return i != theme::g_checks.end() && i->second; }
static void SetChecked(int id, bool on) { theme::g_checks[id] = on; if (HWND c = H(id)) InvalidateRect(c, nullptr, FALSE); }

// ------------------------------------------------------------------ versions + update status
static std::string PinnedChoice() { int i = ComboBox_GetCurSel(H(IDC_VER)); return i >= 0 && i < (int)g_verItems.size() ? g_verItems[i] : std::string("latest"); }
static std::string InstalledBest() { std::string best = g_exe.payloadMod; auto inst = InstalledMods(); if (!inst.empty() && VerNewer(inst[0], best)) best = inst[0]; return best; }
// The mod version a start will most likely use.
static std::string ExpectedMod() {
    std::string pin = PinnedChoice();
    if (pin != "latest" && g_exe.canPin) return pin;
    std::string best = InstalledBest();
    for (auto& r : g_rels) if (!r.pre) { if (VerNewer(r.ver, best)) best = r.ver; break; }   // the launcher will fetch it at start
    return best;
}
static std::string CurVersion() { std::string c = InstalledBest(); return c.empty() ? std::string("?") : c; }
// One calm line for the PLAY tab: the version and what will happen on PLAY. The notes live behind the WHAT'S NEW link.
static void UpdateStatusLine() {
    std::string t;
    if (!g_relsLoaded) t = "Checking for updates...";
    else if (g_feedFailed) t = "Offline - version " + CurVersion();
    else {
        std::string pin = PinnedChoice(), cur = InstalledBest(); const Release* r = nullptr; for (auto& x : g_rels) if (!x.pre) { r = &x; break; }
        if (pin != "latest" && g_exe.canPin) t = "Version " + pin + " (pinned)";
        else if (r && VerNewer(r->ver, cur)) t = "Update " + r->ver + " - press PLAY to install";
        else t = "Version " + CurVersion() + " - up to date";
    }
    if (!g_pendingSelfUpdate.empty()) t += "  ·  prelauncher " + g_pendingSelfUpdate + " ready";
    SetWindowTextW(H(IDC_UPD), W(t).c_str());
}
// The path, shortened with "..." so "CoD2Online.exe: <path>" fits on the first line of the info label (it does not wrap).
static ws FitPath(HWND label, const ws& prefix, const ws& path) {
    if (!label || path.size() >= MAX_PATH) return path;
    RECT rc; GetClientRect(label, &rc); HDC dc = GetDC(label);
    HGDIOBJ old = SelectObject(dc, (HFONT)SendMessageW(label, WM_GETFONT, 0, 0));
    SIZE sz = {}; GetTextExtentPoint32W(dc, prefix.c_str(), (int)prefix.size(), &sz);
    wchar_t b[MAX_PATH]; wcscpy_s(b, path.c_str());
    if (rc.right - sz.cx > 40) PathCompactPathW(dc, b, (UINT)(rc.right - sz.cx - 4));
    SelectObject(dc, old); ReleaseDC(label, dc);
    return b;
}
static void SettingsButtons();
static void UpdateInfo() {
    std::string inst; for (auto& v : InstalledMods()) inst += (inst.empty() ? "" : ", ") + v;
    ws t = g_exe.exists
        ? W(Fmt("CoD2Online.exe: %s\nlauncher %s, mod inside the exe %s, downloaded mods: %s", A(FitPath(H(IDC_INFO), L"CoD2Online.exe: ", g_gameExe)).c_str(), g_exe.launcherVer.empty() ? "?" : g_exe.launcherVer.c_str(),
                g_exe.payloadMod.empty() ? "?" : g_exe.payloadMod.c_str(), inst.empty() ? "none" : inst.c_str()))
        : W("CoD2Online.exe not found: " + A(g_gameExe) + "\nPick it with 'OTHER EXE...'.");
    SetWindowTextW(H(IDC_INFO), t.c_str());
    EnableWindow(H(IDC_PLAY), g_exe.exists && !g_clientRunning);
    EnableWindow(H(IDC_JOIN), g_exe.exists && !g_clientRunning); EnableWindow(H(IDC_IPJOIN), g_exe.exists && !g_clientRunning);
    EnableWindow(H(IDC_H_START), g_exe.exists);
    UpdateStatusLine(); SettingsButtons();
    InvalidateRect(g_hwnd, nullptr, FALSE);
}
static void ShowNotes() {
    std::string pin = PinnedChoice(), t;
    const Release* r = nullptr;
    if (pin == "latest") {
        for (auto& x : g_rels) if (!x.pre) { r = &x; break; }
        t = "You always play the newest version: CoD2Online.exe updates the mod (and itself) at every start.\r\n";
        if (r) t += "Newest release: " + r->ver + " (" + r->date + ")\r\n\r\n";
    } else {
        for (auto& x : g_rels) if (x.ver == pin) r = &x;
        t = "Pinned to " + pin + ": no automatic mod updates while this is selected.\r\n";
        if (!g_exe.canPin) t += "NOTE: this CoD2Online.exe (launcher " + (g_exe.launcherVer.empty() ? std::string("?") : g_exe.launcherVer) + ") cannot pin a version yet; "
                                "that needs launcher 0.2.0. Until then you play the newest.\r\n";
        t += "\r\n";
    }
    if (!g_relsLoaded) t += "Fetching release notes...";
    else if (g_feedFailed) t += "Could not fetch the release notes (offline). You can still play.";
    else if (r) {
        std::string n = r->notes, o;
        for (char c : n) { if (c == '\n') o += "\r\n"; else if (c != '\r') o += c; }
        t += o;
    }
    SetWindowTextW(H(IDC_NOTES), W(t).c_str());
    ws title = r ? ws(L"What's new in ") + W(r->ver) : ws(L"What's new");
    if (HWND h = H(IDC_NOTES_TITLE)) SetWindowTextW(h, title.c_str());
    UpdateStatusLine();
}
static void FillVersions() {
    HWND c = H(IDC_VER); ComboBox_ResetContent(c); g_verItems.clear();
    ComboBox_AddString(c, L"Newest version (auto-update)"); g_verItems.push_back("latest");
    auto inst = InstalledMods();
    for (auto& r : g_rels) {
        if (!g_exe.payloadMod.empty() && VerNewer(g_exe.payloadMod, r.ver)) continue;   // older than the exe's own mod: cannot be used
        std::string t = r.ver + "   (" + r.date + ")";
        if (r.ver == g_exe.payloadMod) t += "   inside the exe";
        else if (std::find(inst.begin(), inst.end(), r.ver) != inst.end()) t += "   downloaded";
        if (r.pre) t += "   pre-release";
        ComboBox_AddString(c, W(t).c_str()); g_verItems.push_back(r.ver);
    }
    std::string want = A(IniGet(L"mod_version", L"latest")); int sel = 0;
    for (size_t i = 0; i < g_verItems.size(); i++) if (g_verItems[i] == want) sel = (int)i;
    if (want != "latest" && sel == 0 && !g_relsLoaded) {   // feed not loaded (offline): keep the pinned choice visible
        ComboBox_AddString(c, W(want + "   (pinned)").c_str()); g_verItems.push_back(want); sel = (int)g_verItems.size() - 1;
    }
    ComboBox_SetCurSel(c, sel); ShowNotes();
}
static void FeedThread() {
    auto* rels = new std::vector<Release>(); std::string err;
    bool ok = FetchReleases(*rels, err);
    if (!ok) Log("feed: %s", err.c_str());
    PostMessageW(g_hwnd, WM_APP_RELEASES, ok, (LPARAM)(ok ? (void*)rels : (void*)new std::string(err)));
    if (ok && !g_noUpdate) {
        std::vector<Release> copy = *rels;   // rels is owned by the UI thread from here on
        std::string nv; if (SelfUpdate(copy, nv)) PostMessageW(g_hwnd, WM_APP_SELFUPDATED, 0, (LPARAM)new std::string(nv));
    }
    if (!ok) delete rels;
}

// ------------------------------------------------------------------ sessions (starting CoD2Online.exe)
struct Launch { std::string kind; std::vector<ws> args; bool client = true; int retries = 0; };   // retries: automatic restarts so far (start-up crash or hang)
struct SessionDone { ws dir; DWORD code; bool client; bool started; std::string kind; Launch launch; uint64_t ranMs; bool hung; };

static std::vector<ws> SplitArgs(const ws& s) {
    std::vector<ws> r; if (s.empty()) return r; int n = 0;
    LPWSTR* v = CommandLineToArgvW((L"x " + s).c_str(), &n); for (int i = 1; v && i < n; i++) r.push_back(v[i]);
    if (v) LocalFree(v); return r;
}
// Launcher flags + game arguments that every start shares.
// Client starts always force exclusive fullscreen ('+set r_fullscreen 1' after the extra options, so even a saved
// r_fullscreen 0 in a config cannot turn it into a window). The old 'Borderless fullscreen' option is gone on purpose:
// a monitor-covering borderless window is presented through DWM's direct-flip path, which ignores vsync, so 'Sync Every
// Frame' still tears there; exclusive fullscreen does not (docs\FIXES.md row 24, Peter 2026-12-17).
static std::vector<ws> BaseArgs(bool debug, bool client = true) {
    std::vector<ws> a; std::string pin = PinnedChoice();
    if (pin != "latest" && g_exe.canPin) { a.push_back(L"--mod-version"); a.push_back(W(pin)); }
    int m = ComboBox_GetCurSel(H(IDC_MODE)); if (m == 1) a.push_back(L"--steam"); else if (m == 2) a.push_back(L"--lan");
    if (debug) { a.push_back(L"+set"); a.push_back(L"logfile"); a.push_back(L"2"); }
    for (auto& x : SplitArgs(GetText(IDC_EXTRA))) a.push_back(x);
    if (client) AppendFullscreenArgs(a);
    return a;
}
static void SteamOff();
static void RefreshSessions();

// ------------------------------------------------------------------ CD key boxes (PLAY tab)
static bool g_keyBusy = false, g_keyRefused = false;
static std::string KeyFromBoxes() {
    std::string k; for (int i = 0; i < cdkey::kGroups; i++) { ws t = GetText(IDC_KEY0 + i); std::string a = A(t); k += cdkey::Clean(a); cdkey::Wipe(a); SecureZeroMemory(&t[0], t.size() * sizeof(wchar_t)); }
    return k;
}
static void KeyInfo(const std::string& k) {
    g_keyRefused = cdkey::Valid(k) && cdkey::Refused();   // the game said so at the last LAN start; another key clears it
    SetWindowTextW(H(IDC_KEYINFO), k.empty() ? L"Only for LAN / IP play (retail game)."
                                 : g_keyRefused ? L"The game did not accept this key."
                                 : cdkey::Valid(k) ? L"Saved encrypted. Never logged or sent."
                                                   : L"Enter all 20 characters (5 x 4).");
}
// After a game: the mod may have saved another key (typed in the game's own prompt, or the one the game already had). Show that
// one, or a later edit of one box would save a mix of two keys. Not while the player is typing one.
static void RefreshKey() {
    std::string shown = KeyFromBoxes(), k = cdkey::Load();
    if ((shown.empty() || cdkey::Valid(shown)) && !k.empty() && k != shown) {
        g_keyBusy = true;
        for (int i = 0; i < cdkey::kGroups; i++) SetWindowTextA(H(IDC_KEY0 + i), k.substr(i * cdkey::kGroupLen, cdkey::kGroupLen).c_str());
        g_keyBusy = false; KeyInfo(k);
    } else KeyInfo(shown);
    cdkey::Wipe(shown); cdkey::Wipe(k);
}
static void OnKeyChange(int idx) {
    if (g_keyBusy) return;
    g_keyBusy = true;
    HWND box = H(IDC_KEY0 + idx); ws raw = GetText(IDC_KEY0 + idx); std::string a = A(raw), t = cdkey::Clean(a);
    if (t.size() > (size_t)cdkey::kGroupLen) {   // a pasted key (with or without dashes): spread it over this and the next boxes
        int i = idx; size_t p = 0;
        for (; i < cdkey::kGroups && p < t.size(); i++, p += cdkey::kGroupLen) SetWindowTextW(H(IDC_KEY0 + i), W(t.substr(p, cdkey::kGroupLen)).c_str());
        HWND next = H(IDC_KEY0 + std::min(i, cdkey::kGroups - 1)); SetFocus(next); SendMessageW(next, EM_SETSEL, 0, -1);
    } else {
        if (W(t) != raw) { SetWindowTextW(box, W(t).c_str()); SendMessageW(box, EM_SETSEL, t.size(), t.size()); }   // dashes, spaces, lower case
        if (t.size() == (size_t)cdkey::kGroupLen && GetFocus() == box && idx + 1 < cdkey::kGroups) { HWND n = H(IDC_KEY0 + idx + 1); SetFocus(n); SendMessageW(n, EM_SETSEL, 0, -1); }
    }
    std::string k = KeyFromBoxes();
    if (k.empty() || (cdkey::Valid(k) && k != cdkey::Load())) { if (!cdkey::Save(k)) Status(L"Could not save the CD key."); }
    KeyInfo(k);
    cdkey::Wipe(k); cdkey::Wipe(t); cdkey::Wipe(a); if (!raw.empty()) SecureZeroMemory(&raw[0], raw.size() * sizeof(wchar_t));
    g_keyBusy = false;
}

static bool StartSession(const Launch& L) {
    if (!FileExists(g_gameExe)) { Status(L"CoD2Online.exe not found."); return false; }
    if (L.client && g_clientRunning) { Status(L"The game is already running."); return false; }
    SteamOff();   // the game itself runs the Steam layer; the prelauncher lets go of Spacewar first
    // The mod gives the player's CD key to the game (src\mod\cdkey.cpp); an older mod needs it in the registry. In Steam mode it is left alone.
    if (L.client && !cdkey::SteamStart(L.args, SteamRunningLoggedIn() && SteamKnowsCod2())) cdkey::PutInRegistry();
    const char* modes[] = {"auto", "steam", "lan"}; int m = ComboBox_GetCurSel(H(IDC_MODE));
    SessionStart st; st.kind = L.kind; st.args = L.args; st.debug = Checked(IDC_DEBUG); st.mode = modes[m < 0 || m > 2 ? 0 : m];
    if (L.client) AppendTwoFlyArgs(st.args);   // TwoFly's settings last, also for an older launcher (common.h)
    st.pin = PinnedChoice(); st.expectedMod = ExpectedMod(); st.gameExe = g_gameExe; st.exe = g_exe;
    SessionProc sp; DWORD err = 0;
    if (!BeginSession(st, sp, err)) { Status(Fmt("Could not start CoD2Online.exe (error %lu).", err)); RefreshSessions(); return false; }
    sp.retries = L.retries;   // the last (6th) start gets a longer hang watchdog (WatchLimitMs)
    if (L.client) g_clientRunning++; else g_serverRunning++;
    std::thread([sp, L] {
        uint64_t ms = 0; bool hung = false; DWORD code = FinishSession(sp, &ms, L.client ? &hung : nullptr);
        PostMessageW(g_hwnd, WM_APP_SESSION_DONE, 0, (LPARAM)new SessionDone{sp.dir, code, L.client, true, L.kind, L, ms, hung});
    }).detach();
    PruneSessions(30); RefreshSessions(); UpdateInfo();
    if (L.client) { Status(W("Game started (" + L.kind + "). Logs go to this session's folder.")); if (IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_MINIMIZE); }
    else Status(W("Server started (" + L.kind + ")."));
    return true;
}

// ------------------------------------------------------------------ Steam lobbies (src\steam\cod2steam.c, Spacewar 480)
static std::string FindSteamApiDll() {
    for (auto& d : ListDirs(g_localRoot + L"\\cache")) { ws p = g_localRoot + L"\\cache\\" + d + L"\\steam_api.dll"; if (FileExists(p)) return A(p); }
    return std::string();
}
static void SteamLog(const char* line) { Log("steam: %s", line); }
static bool SteamOn(std::string& why) {
    if (g_steamOn) return true;
    if (!SteamRunningLoggedIn()) { why = "Steam is not running or you are not logged in."; return false; }
    if (!SteamKnowsCod2()) { why = "Steam lobbies are only for players who own CoD2 on Steam. Use LAN or Internet."; return false; }
    std::string dll = FindSteamApiDll(); if (dll.empty()) { why = "steam_api.dll not found yet: start CoD2 Online once with PLAY first."; return false; }
    static std::string ver, cache; ver = ExpectedMod(); cache = A(g_home + L"\\steam"); MkDirs(g_home + L"\\steam");
    cod2steam_init_params p = {}; p.mod_version = ver.c_str(); p.app_id = 480; p.steam_api_path = dll.c_str(); p.cache_dir = cache.c_str(); p.log = SteamLog;
    if (!cod2steam_init(&p)) { why = std::string("Steam: ") + cod2steam_status(); return false; }
    g_steamOn = true; SetTimer(g_hwnd, TIMER_STEAM, 50, nullptr); return true;
}
static void SteamOff() {
    if (!g_steamOn) return;
    KillTimer(g_hwnd, TIMER_STEAM); cod2steam_shutdown(); g_steamOn = false; g_steamBrowsing = false;
    SetEnvironmentVariableW(L"SteamAppId", nullptr); SetEnvironmentVariableW(L"SteamGameId", nullptr);
}

// ------------------------------------------------------------------ server list
static std::vector<Favorite> g_favs;
static bool IsFav(const std::string& addr) { for (auto& f : g_favs) if (f.addr == addr) return true; return false; }
static int CurSource() { int s = ComboBox_GetCurSel(H(IDC_SRC)); return s < 0 || s > 4 ? 0 : s; }
static bool PassesFilter(const ServerInfo& s) {
    ws f = Lower(GetText(IDC_FILTER));
    if (Checked(IDC_HIDEEMPTY) && s.responded && s.players <= 0) return false;
    if (Checked(IDC_HIDEFULL) && s.responded && s.maxPlayers > 0 && s.players >= s.maxPlayers) return false;
    if (Checked(IDC_HIDEPW) && s.password) return false;
    if (Checked(IDC_HIDEMOD) && !s.mod.empty()) return false;
    int gt = ComboBox_GetCurSel(H(IDC_F_GT));
    if (gt > 0) { static const char* g[] = {"", "dm", "tdm", "sd", "ctf", "hq"}; if (_stricmp(s.gametype.c_str(), g[gt]) != 0) return false; }
    if (ComboBox_GetCurSel(H(IDC_F_MAP)) > 0 && Lower(W(s.map)) != Lower(GetText(IDC_F_MAP))) return false;
    int pi = ComboBox_GetCurSel(H(IDC_F_PING)); static const int pmax[] = {0, 50, 100, 150, 250};
    if (pi > 0 && s.responded && (s.ping < 0 || s.ping > pmax[pi])) return false;
    if (f.empty()) return true;
    ws hay = Lower(DisplayName(s.name) + L" " + W(s.map + " " + s.gametype + " " + s.addr + " " + s.persona));
    return hay.find(f) != ws::npos;
}
static int CmpServers(const ServerInfo& a, const ServerInfo& b, int col) {
    switch (col) {
    case 0: return (int)IsFav(a.addr) - (int)IsFav(b.addr);
    case 1: return _wcsicmp(DisplayName(a.name).c_str(), DisplayName(b.name).c_str());
    case 2: return _stricmp(a.map.c_str(), b.map.c_str());
    case 3: return _stricmp(a.gametype.c_str(), b.gametype.c_str());
    case 4: return _stricmp(a.mod.c_str(), b.mod.c_str());
    case 5: return a.players - b.players;
    case 6: { int x = a.ping < 0 ? 99999 : a.ping, y = b.ping < 0 ? 99999 : b.ping; return x - y; }
    case 7: return a.source - b.source;
    default: return a.addr.compare(b.addr);
    }
}
static void AddRow(int idx) {
    const ServerInfo& s = g_servers[idx]; HWND lv = H(IDC_LIST);
    LVITEMW it = {}; it.mask = LVIF_TEXT | LVIF_PARAM; it.iItem = ListView_GetItemCount(lv); it.lParam = idx;
    ws c0 = ws(IsFav(s.addr) ? L"★" : L"") + (s.password ? L" PW" : L"");
    it.pszText = (LPWSTR)c0.c_str(); int row = ListView_InsertItem(lv, &it);
    ws name = DisplayName(s.name.empty() ? s.addr : s.name);
    if (!s.responded && (s.source == kSrcFav || s.source == kSrcRecent)) name += L"  (no answer)";
    if (s.source == kSrcSteam && !s.persona.empty()) name += L"  [" + W(s.persona) + L"]";
    ws src = W(s.source == kSrcSteam && s.isFriend ? std::string("Steam friend") : std::string(SourceName(s.source)));
    ws cols[] = {name, W(s.map), W(s.gametype), W(s.source == kSrcSteam && !s.version.empty() ? "v" + s.version : s.mod),
                 s.players >= 0 ? W(Fmt("%d/%d", s.players, s.maxPlayers)) : ws(L"-"), s.ping >= 0 ? std::to_wstring(s.ping) : ws(L"-"), src,
                 W(s.addr.empty() ? std::string("Steam relay") : s.addr)};
    for (int c = 0; c < 8; c++) ListView_SetItemText(lv, row, c + 1, (LPWSTR)cols[c].c_str());
}
static void RebuildList() {
    HWND lv = H(IDC_LIST); SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv);
    g_view.clear(); for (int i = 0; i < (int)g_servers.size(); i++) if (PassesFilter(g_servers[i])) g_view.push_back(i);
    std::stable_sort(g_view.begin(), g_view.end(), [](int a, int b) { int c = CmpServers(g_servers[a], g_servers[b], g_sortCol); return g_sortDesc ? c > 0 : c < 0; });
    std::stable_partition(g_view.begin(), g_view.end(), [](int i) { return g_servers[i].isFriend; });   // Steam friends on top
    for (int i : g_view) AddRow(i);
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0); InvalidateRect(lv, nullptr, TRUE);
}
static int SelectedServer() {
    HWND lv = H(IDC_LIST); int r = ListView_GetNextItem(lv, -1, LVNI_SELECTED); if (r < 0) return -1;
    LVITEMW it = {}; it.mask = LVIF_PARAM; it.iItem = r; ListView_GetItem(lv, &it); return (int)it.lParam;
}
struct QueryCtx { int gen; };
static void SinkServer(void* ctx, const ServerInfo& si) { PostMessageW(g_hwnd, WM_APP_SERVER, ((QueryCtx*)ctx)->gen, (LPARAM)new ServerInfo(si)); }
static void RefreshServers() {
    int src = CurSource();
    g_cancelQuery = true; g_gen++; g_servers.clear(); g_favs = LoadFavorites(); g_cancelQuery = false;
    if (src == kSrcSteam) {
        std::string why; RebuildList();
        if (!SteamOn(why)) { Status(why); return; }
        cod2steam_browse_refresh(); g_steamBrowsing = true; g_refreshing = true; Status(L"Searching Steam lobbies (friends' games first)..."); return;
    }
    std::vector<Favorite> fixed = src == kSrcFav ? g_favs : src == kSrcRecent ? LoadRecent() : std::vector<Favorite>();
    for (auto& f : fixed) { ServerInfo s; s.addr = f.addr; s.name = f.name; s.source = src; g_servers.push_back(s); }
    RebuildList(); g_refreshing = true;
    std::vector<std::string> addrs; for (auto& f : fixed) addrs.push_back(f.addr);
    std::string masters = A(IniGet(L"master_servers", W(kDefaultMasters)));
    int gen = g_gen;
    Status(src == kSrcFav ? L"Querying favorites..." : src == kSrcRecent ? L"Querying recent servers..." : src == kSrcLan ? L"Scanning LAN..." : L"Getting the server list from the master server...");
    std::thread([src, gen, addrs, masters] {
        QueryCtx ctx{gen}; std::string err;
        if (src == kSrcFav || src == kSrcRecent) { std::vector<sockaddr_in> t; for (auto& a : addrs) { sockaddr_in x; if (ParseAddr(a, x)) t.push_back(x); } QueryInfo(t, false, src, 1500, g_cancelQuery, SinkServer, &ctx); }
        else if (src == kSrcLan) QueryInfo({}, true, kSrcLan, 1500, g_cancelQuery, SinkServer, &ctx);
        else { auto t = MasterList(masters, g_cancelQuery, err); if (!t.empty()) QueryInfo(t, false, kSrcInternet, 2000, g_cancelQuery, SinkServer, &ctx); }
        PostMessageW(g_hwnd, WM_APP_SERVERS_DONE, gen, (LPARAM)new std::string(err));
    }).detach();
}
static void SteamListReady() {
    g_steamBrowsing = false; g_refreshing = false;
    if (cod2steam_browse_state() == COD2STEAM_BROWSE_FAILED) { Status(std::string("Steam: search failed (") + cod2steam_status() + ")"); return; }
    int n = cod2steam_browse_count(), friends = 0;
    for (int i = 0; i < n; i++) {
        cod2steam_lobby_entry e; if (!cod2steam_browse_get(i, &e)) continue;
        ServerInfo s; s.source = kSrcSteam; s.lobby = e.lobby; s.name = e.hostname; s.map = e.map; s.gametype = e.gametype; s.version = e.version;
        s.persona = e.host_persona; s.addr = e.direct_addr; s.players = e.players; s.maxPlayers = e.max_players; s.password = e.password != 0;
        s.ping = e.ping_ms; s.responded = true; s.isFriend = e.friend_lobby != 0; if (s.isFriend) friends++; g_servers.push_back(s);
    }
    RebuildList(); Status(Fmt("%d Steam lobbies found (%d of friends).", n, friends));
}

// ------------------------------------------------------------------ actions
static void Play() { Launch l; l.kind = "play"; l.args = BaseArgs(Checked(IDC_DEBUG)); StartSession(l); }
static void JoinAddr(const std::string& addr, const ws& pw, const std::string& kind, const std::string& name = std::string()) {
    Launch l; l.kind = kind; l.args = BaseArgs(Checked(IDC_DEBUG));
    ws p = EngineSafe(pw); if (!p.empty()) { l.args.push_back(L"+set"); l.args.push_back(L"password"); l.args.push_back(p); }
    l.args.push_back(L"+connect"); l.args.push_back(W(addr));
    if (StartSession(l)) AddRecent(addr, name);
}
static void JoinServer(int i) {
    if (i < 0) { Status(L"Select a server in the list first."); return; }
    const ServerInfo s = g_servers[i];
    if (s.source == kSrcSteam) {
        Launch l; l.kind = "join Steam lobby"; l.args = BaseArgs(Checked(IDC_DEBUG));
        ws pw = EngineSafe(GetText(IDC_PASS)); if (!pw.empty()) { l.args.push_back(L"+set"); l.args.push_back(L"password"); l.args.push_back(pw); }
        l.args.push_back(L"+connect_lobby"); l.args.push_back(std::to_wstring(s.lobby)); StartSession(l); return;
    }
    if (s.password && GetText(IDC_PASS).empty()) { Status(L"This server has a password: enter it and click JOIN again."); SetFocus(H(IDC_PASS)); return; }
    JoinAddr(s.addr, GetText(IDC_PASS), "join " + s.addr, s.name);
}
static void ToggleFav(const std::string& addr, const std::string& name) {
    if (addr.empty()) { Status(L"Relayed Steam lobbies have no fixed address, so they cannot be saved as a favorite."); return; }
    g_favs = LoadFavorites(); bool had = false;
    for (size_t i = 0; i < g_favs.size(); i++) if (g_favs[i].addr == addr) { g_favs.erase(g_favs.begin() + i); had = true; break; }
    if (!had) g_favs.push_back({addr, StripColors(name.empty() ? addr : name)});
    SaveFavorites(g_favs);
    Status(W((had ? "Removed from favorites: " : "Added to favorites: ") + addr));
    if (CurSource() == kSrcFav) RefreshServers(); else RebuildList();
}
static void CopyText(const ws& t) {
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard(); HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (t.size() + 1) * sizeof(wchar_t));
    if (g) { memcpy(GlobalLock(g), t.c_str(), (t.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
    CloseClipboard();
}
static void ServerMenu(POINT pt) {
    int i = SelectedServer(); if (i < 0) return;
    const ServerInfo& s = g_servers[i]; bool fav = IsFav(s.addr);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_exe.exists && !g_clientRunning ? 0 : MF_GRAYED), IDM_JOIN, L"Join");
    AppendMenuW(m, MF_STRING | (s.addr.empty() ? MF_GRAYED : 0), IDM_FAV, fav ? L"Remove from favorites" : L"Save as favorite");
    AppendMenuW(m, MF_STRING | (s.addr.empty() ? MF_GRAYED : 0), IDM_COPY, L"Copy address (connect ip:port)");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr); DestroyMenu(m);
    if (cmd == IDM_JOIN) JoinServer(i);
    else if (cmd == IDM_FAV) ToggleFav(s.addr, s.name);
    else if (cmd == IDM_COPY) { CopyText(W("connect " + s.addr)); Status(W("Copied: connect " + s.addr)); }
}
static void StartHost() {
    ws name = EngineSafe(GetText(IDC_H_NAME)), map = EngineSafe(GetText(IDC_H_MAP)), pw = EngineSafe(GetText(IDC_H_PW));
    int gti = ComboBox_GetCurSel(H(IDC_H_GT)); static const wchar_t* gts[] = {L"tdm", L"dm", L"sd", L"ctf", L"hq"};
    int maxp = _wtoi(GetText(IDC_H_MAX).c_str()), port = _wtoi(GetText(IDC_H_PORT).c_str());
    if (map.empty() || map.find(L' ') != ws::npos) { Status(L"Choose a map."); return; }
    if (maxp < 2 || maxp > 64) { Status(L"Max players: 2 to 64."); return; }
    if (port < 1024 || port > 65535) { Status(L"Port: 1024 to 65535 (default 28960)."); return; }
    bool dedi = Checked(IDC_H_DEDI), steam = Checked(IDC_H_STEAM), friends = Checked(IDC_H_FRIENDS);
    IniSet(L"host_name", name); IniSet(L"host_map", map); IniSet(L"host_gt", std::to_wstring(gti)); IniSet(L"host_max", std::to_wstring(maxp));
    IniSet(L"host_port", std::to_wstring(port)); IniSet(L"host_dedicated", dedi ? L"1" : L"0"); IniSet(L"host_steam", steam ? L"1" : L"0"); IniSet(L"host_friends", friends ? L"1" : L"0");
    IniSet(L"host_selfjoin", Checked(IDC_H_SELFJOIN) ? L"1" : L"0");
    Launch l; l.kind = dedi ? "dedicated server" : "host"; l.client = !dedi; l.args = BaseArgs(Checked(IDC_DEBUG), !dedi);
    auto set = [&](const wchar_t* k, const ws& v) { l.args.push_back(L"+set"); l.args.push_back(k); l.args.push_back(v); };
    bool lan = ComboBox_GetCurSel(H(IDC_MODE)) == 2;
    if (dedi) set(L"dedicated", lan ? L"1" : L"2");
    set(L"net_port", std::to_wstring(port));
    if (!name.empty()) set(L"sv_hostname", name);
    set(L"g_gametype", gts[gti < 0 || gti > 4 ? 0 : gti]); set(L"sv_maxclients", std::to_wstring(maxp));
    if (!pw.empty()) set(L"g_password", pw);
    set(L"steam_host", steam ? L"1" : L"0"); set(L"steam_friendsonly", friends ? L"1" : L"0");
    l.args.push_back(L"+map"); l.args.push_back(map);
    if (!StartSession(l)) return;
    if (dedi && Checked(IDC_H_SELFJOIN)) { g_selfJoinAddr = Fmt("127.0.0.1:%d", port); SetTimer(g_hwnd, TIMER_SELFJOIN, 6000, nullptr); Status(L"Dedicated server starting; you will join it in a few seconds."); }
}
static void RefreshSessions() {
    g_sessions = ListSessions(); HWND lv = H(IDC_SESS); if (!lv) return;
    int keep = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < g_sessions.size(); i++) {
        auto& s = g_sessions[i]; LVITEMW it = {}; it.mask = LVIF_TEXT | LVIF_PARAM; it.iItem = (int)i; it.lParam = (LPARAM)i;
        ws c0 = W(s.start.empty() ? A(s.id) : s.start); it.pszText = (LPWSTR)c0.c_str(); int row = ListView_InsertItem(lv, &it);
        ws cols[] = {W(s.kind), W(s.mod), W(ExitText(s.exitCode, s.ended)), s.sent ? ws(L"sent") : ws()};
        for (int c = 0; c < 4; c++) ListView_SetItemText(lv, row, c + 1, (LPWSTR)cols[c].c_str());
    }
    int sel = keep >= 0 && keep < (int)g_sessions.size() ? keep : 0;
    if (!g_sessions.empty()) ListView_SetItemState(lv, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
}
static int SelectedSession() {
    HWND lv = H(IDC_SESS); int r = ListView_GetNextItem(lv, -1, LVNI_SELECTED); if (r < 0) return g_sessions.empty() ? -1 : 0;
    LVITEMW it = {}; it.mask = LVIF_PARAM; it.iItem = r; ListView_GetItem(lv, &it); return (int)it.lParam;
}
// FEEDBACK -> SEND: show exactly what leaves the computer, then send on a worker thread.
static void SendFeedbackNow() {
    if (g_sending) return;
    if (WebhookUrl().empty()) { Status(L"No Discord webhook is built into this prelauncher."); return; }
    std::string name = A(GetText(IDC_NAME)), comment = A(GetText(IDC_COMMENT)); IniSet(L"name", W(name));
    bool logs = Checked(IDC_INCLOGS); SessionInfo s; bool haveS = false;
    if (logs) {
        int i = SelectedSession(); if (i < 0 || i >= (int)g_sessions.size()) { Status(L"There are no sessions with logs yet: untick 'Include the debug logs'."); return; }
        if (!g_sessions[i].ended) { Status(L"This session is still running; send the logs after the game has closed."); return; }
        s = g_sessions[i]; haveS = true;
    } else if (comment.empty()) { Status(L"Write a message first."); SetFocus(H(IDC_COMMENT)); return; }
    std::string lv = g_exe.launcherVer, mv = ExpectedMod();
    std::string preview = FeedbackPreview(haveS ? &s : nullptr, name, comment, lv, mv) + "\r\nSend this now?";
    if (MessageBoxW(g_hwnd, W(preview).c_str(), L"CoD2 Online - send feedback", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) { Status(L"Not sent."); return; }
    g_sending = true; EnableWindow(H(IDC_SEND), FALSE); SetWindowTextW(H(IDC_SEND), L"SENDING..."); Status(L"Sending to Discord...");
    std::thread([s, haveS, name, comment, lv, mv] { PostMessageW(g_hwnd, WM_APP_SENT, 0, (LPARAM)new SendResult(SendFeedback(haveS ? &s : nullptr, name, comment, lv, mv))); }).detach();
}
static void ZipLogs() {
    if (g_zipping) return;
    PWSTR d = nullptr; ws desk; if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &d)) && d) desk = d; CoTaskMemFree(d);
    if (desk.empty()) desk = g_home;
    ws zip = desk + L"\\" + LogsZipName(); g_zipping = true; Status(L"Zipping the logs...");
    std::thread([zip] { std::string e = ZipFolder(g_logsDir, zip); PostMessageW(g_hwnd, WM_APP_ZIPPED, 0, (LPARAM)new std::pair<ws, std::string>(zip, e)); }).detach();
}
static void OpenLogs() { ShellExecuteW(g_hwnd, L"open", g_logsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
static void SetGameExe(const ws& p) {
    g_gameExe = p; g_exe = ReadGameExe(p); IniSet(L"game_exe", p);
    Log("game exe: %s (exists %d)", A(p).c_str(), g_exe.exists ? 1 : 0);
    if (HICON big = nullptr, sml = nullptr; ExtractIconExW(p.c_str(), 0, &big, &sml, 1) > 0) {
        if (big) SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
        if (sml) SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sml);
    }
    FillVersions(); UpdateInfo();
}

// ------------------------------------------------------------------ game settings (SETTINGS tab, gamesettings.h)
static gamesettings::Config g_cfg; static std::vector<ProfileConfig> g_profiles;
static std::vector<int> g_setView; static std::string g_setSel;   // rows -> g_cfg.entries; the setting in the editor
static std::vector<std::string> g_setChoices;                     // the values behind the combo box in the editor
static bool g_setBusy = false;
static const wchar_t* const kNoConfig = L"Start the game once (PLAY) so it writes its settings.";

static ws SettingHint(const std::string& name) { return W(gamesettings::Hint(name)); }
static bool SettingsLocked() { return g_clientRunning || g_serverRunning; }
static void SettingsButtons() {   // "N changed" and what can be pressed now
    if (!H(IDC_S_SAVE)) return;
    int n = g_cfg.Changed(); bool lock = SettingsLocked();
    ws t = g_cfg.Loaded() ? W(Fmt("%d changed", n)) : ws(); if (n && lock) t += L". Close the game first.";
    SetWindowTextW(H(IDC_S_COUNT), t.c_str()); InvalidateRect(H(IDC_S_COUNT), nullptr, TRUE);
    EnableWindow(H(IDC_S_SAVE), n > 0 && !lock); EnableWindow(H(IDC_S_RELOAD), !g_profiles.empty());
}
// The editor under the list: a text box, a check box or a list of choices, whatever fits the selected setting.
static void SettingsEditor() {
    using gamesettings::Type;
    gamesettings::Entry* e = g_cfg.Find(g_setSel); Type t = e ? gamesettings::TypeOf(e->name, e->value) : Type::ReadOnly;
    bool combo = e && (t == Type::Choice || t == Type::Mode || t == Type::Refresh), check = e && t == Type::Bool, edit = e && !combo && !check, vis = g_tabSel == 4;
    g_setBusy = true;
    ws name = e ? W(e->name) : g_cfg.Loaded() && g_setView.empty() ? ws(L"No setting matches. Try 'All settings'.") : ws();
    SetWindowTextW(H(IDC_S_NAME), name.c_str());
    ws hint = e ? SettingHint(e->name) : ws(); const gamesettings::Known* k = e ? gamesettings::FindKnown(e->name) : nullptr;
    if (k && (t == Type::Int || t == Type::Float)) hint += W(Fmt(" (%g to %g)", k->lo, k->hi));
    SetWindowTextW(H(IDC_S_HINT), hint.c_str());
    if (edit) { SetWindowTextW(H(IDC_S_EDIT), gamesettings::ToWide(e->value).c_str()); SendMessageW(H(IDC_S_EDIT), EM_SETREADONLY, t == Type::ReadOnly, 0); }
    if (check) SetChecked(IDC_S_CHECK, e->value == "1");
    if (combo) {
        HWND c = H(IDC_S_COMBO); ComboBox_ResetContent(c); g_setChoices.clear(); int sel = -1;
        auto add = [&](const std::string& v, const std::string& what) {
            if (_stricmp(v.c_str(), e->value.c_str()) == 0) sel = (int)g_setChoices.size();
            g_setChoices.push_back(v); ComboBox_AddString(c, W(what.empty() ? v : v + "  (" + what + ")").c_str());
        };
        if (t == Type::Choice) for (auto& x : gamesettings::Choices(*k)) add(x.first, x.second);
        else { std::vector<std::string> modes, rates; gamesettings::DisplayModes(modes, rates); for (auto& x : t == Type::Mode ? modes : rates) add(x, ""); }
        if (sel < 0) { g_setChoices.insert(g_setChoices.begin(), e->value); ComboBox_InsertString(c, 0, gamesettings::ToWide(e->value).c_str()); sel = 0; }
        ComboBox_SetCurSel(c, sel);
    }
    ShowWindow(H(IDC_S_EDIT), vis && edit ? SW_SHOW : SW_HIDE); ShowWindow(H(IDC_S_CHECK), vis && check ? SW_SHOW : SW_HIDE); ShowWindow(H(IDC_S_COMBO), vis && combo ? SW_SHOW : SW_HIDE);
    EnableWindow(H(IDC_S_APPLY), e && t != Type::ReadOnly);
    g_setBusy = false;
}
static void SettingsList() {
    HWND lv = H(IDC_S_LIST); ws f = Lower(GetText(IDC_S_SEARCH)); int show = ComboBox_GetCurSel(H(IDC_S_SHOW));   // 0 common, 1 all, 2.. groups
    g_setView.clear();
    auto pass = [&](const std::string& n) { return f.empty() || Lower(W(n)).find(f) != ws::npos || Lower(SettingHint(n)).find(f) != ws::npos; };
    auto group = [&](const std::string& n) { return show < 2 || gamesettings::GroupOf(n) == show - 2; };
    if (show != 1) for (auto& k : gamesettings::kKnown)   // the known ones first, in the order of the table
        if (gamesettings::Entry* e = g_cfg.Find(k.name)) if (group(e->name) && pass(e->name)) g_setView.push_back((int)(e - &g_cfg.entries[0]));
    if (show >= 1) for (size_t i = 0; i < g_cfg.entries.size(); i++) {
        const std::string& n = g_cfg.entries[i].name;
        if ((show == 1 || !gamesettings::FindKnown(n)) && group(n) && pass(n)) g_setView.push_back((int)i);
    }
    g_setBusy = true; SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv); int sel = -1;
    for (size_t i = 0; i < g_setView.size(); i++) {
        const gamesettings::Entry& e = g_cfg.entries[g_setView[i]]; ws n = W(e.name), v = gamesettings::ToWide(e.value), h = SettingHint(e.name);
        LVITEMW it = {}; it.mask = LVIF_TEXT | LVIF_PARAM; it.iItem = (int)i; it.lParam = g_setView[i]; it.pszText = (LPWSTR)n.c_str(); int row = ListView_InsertItem(lv, &it);
        ListView_SetItemText(lv, row, 1, (LPWSTR)v.c_str()); ListView_SetItemText(lv, row, 2, (LPWSTR)h.c_str());
        if (e.name == g_setSel) sel = row;
    }
    if (sel < 0 && !g_setView.empty()) sel = 0;
    g_setSel = sel < 0 ? std::string() : g_cfg.entries[g_setView[sel]].name;
    if (sel >= 0) { ListView_SetItemState(lv, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(lv, sel, FALSE); }
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0); InvalidateRect(lv, nullptr, TRUE);
    g_setBusy = false; SettingsEditor(); SettingsButtons();
}
static void SettingsLoad(const ws& want) {   // want = the config to open; empty = the newest profile
    g_profiles = ProfileConfigs(); HWND c = H(IDC_S_PROFILE); ComboBox_ResetContent(c); int sel = g_profiles.empty() ? -1 : 0;
    for (size_t i = 0; i < g_profiles.size(); i++) { ComboBox_AddString(c, g_profiles[i].name.c_str()); if (g_profiles[i].path == want) sel = (int)i; }
    ComboBox_SetCurSel(c, sel); EnableWindow(c, sel >= 0);
    std::string why; g_cfg.Clear();
    if (sel >= 0 && !g_cfg.Load(g_profiles[sel].path, why)) { Log("settings: %s: %s", A(g_profiles[sel].path).c_str(), why.c_str()); Status("Settings: " + why + "."); }
    SetWindowTextW(H(IDC_S_PATH), sel >= 0 ? g_profiles[sel].path.c_str() : kNoConfig);
    SettingsList();
}
// Opening the tab, or the game just ended: show what is on disk now, unsaved changes stay on top of it.
static void SettingsRefresh() {
    if (!g_cfg.Loaded() || !FileExists(g_cfg.path)) { SettingsLoad(ws()); return; }
    if (!g_cfg.Changed()) { auto p = ProfileConfigs(); if (p.size() != g_profiles.size()) { SettingsLoad(g_cfg.path); return; } }
    std::string why, lost = g_cfg.Refresh(why);
    if (!why.empty()) Status("Settings: " + why + "."); else if (!lost.empty()) Status("Settings: no longer in this config: " + lost + ".");
    SettingsList();
}
static bool DropSettingChanges() {   // true = go on (nothing changed, or the player gives the changes up)
    int n = g_cfg.Changed();
    return !n || MessageBoxW(g_hwnd, W(Fmt("%d changed setting(s) are not saved yet. Drop them?", n)).c_str(), L"CoD2 Online - settings", MB_YESNO | MB_ICONQUESTION) == IDYES;
}
static bool ApplySetting(const std::string& name, const std::string& value) {
    std::string why; if (g_cfg.SetValue(name, value, why)) return true;
    Log("settings: %s: %s", name.c_str(), why.c_str()); Status(name + " " + why + "."); return false;
}
static void SettingsApply() {
    gamesettings::Entry* e = g_cfg.Find(g_setSel); if (!e) { Status(L"Select a setting in the list first."); return; }
    using gamesettings::Type; Type t = gamesettings::TypeOf(e->name, e->value); std::string v; if (t == Type::ReadOnly) return;
    if (t == Type::Bool) v = Checked(IDC_S_CHECK) ? "1" : "0";
    else if (t == Type::Choice || t == Type::Mode || t == Type::Refresh) { int i = ComboBox_GetCurSel(H(IDC_S_COMBO)); if (i < 0 || i >= (int)g_setChoices.size()) return; v = g_setChoices[i]; }
    else {
        ws typed = GetText(IDC_S_EDIT);
        if (typed == gamesettings::ToWide(e->value)) v = e->value;   // untouched: keep the bytes of the file
        else if (!gamesettings::FromWide(typed, v)) { Status(W(e->name) + L": the game cannot show one of these characters."); return; }
    }
    if (!ApplySetting(e->name, v)) return;
    int row = ListView_GetNextItem(H(IDC_S_LIST), -1, LVNI_SELECTED);
    if (row >= 0) { ListView_SetItemText(H(IDC_S_LIST), row, 1, (LPWSTR)gamesettings::ToWide(e->value).c_str()); ListView_RedrawItems(H(IDC_S_LIST), row, row); }
    Status(W(e->name + (e->Changed() ? " changed. Press SAVE to keep it." : " is as it was."))); SettingsEditor(); SettingsButtons();
}
static void FocusSettingEditor() {
    for (int id : {IDC_S_EDIT, IDC_S_COMBO, IDC_S_CHECK}) if (IsWindowVisible(H(id))) { SetFocus(H(id)); if (id == IDC_S_EDIT) SendMessageW(H(id), EM_SETSEL, 0, -1); return; }
}
static bool SettingsSave() {
    if (SettingsLocked() || gamesettings::GameProcessRunning()) { Status(L"Close the game first."); return false; }   // it rewrites the file when it exits
    int n = 0; std::string why; bool ok = g_cfg.Save(n, why);
    if (ok) { Log("settings: saved %d changed setting(s) to %s", n, A(g_cfg.path).c_str()); Status(L"Settings saved. They apply the next time the game starts."); }
    else { Log("settings: not saved: %s", why.c_str()); Status("Not saved: " + why + "."); }
    SettingsList(); return ok;
}
// Tests: COD2O_TEST_SETTINGS_APPLY="name=value;name=value" = the same checks and save as the buttons. One refused value: nothing is saved.
static void SettingsTestApply(const ws& list) {
    std::string s; if (!gamesettings::FromWide(list, s)) return;
    if (!g_cfg.Loaded()) SettingsLoad(ws());
    bool ok = true;
    for (size_t p = 0; p < s.size();) {
        size_t e = s.find(';', p); if (e == std::string::npos) e = s.size();
        std::string one = s.substr(p, e - p); size_t q = one.find('='); p = e + 1;
        if (q != std::string::npos && !ApplySetting(one.substr(0, q), one.substr(q + 1))) ok = false;
    }
    if (ok) SettingsSave(); else SettingsList();
}

// ------------------------------------------------------------------ building the window
static std::vector<HWND> g_overlay[2]; static int g_overlaySel = -1;   // -1 = none, 0 = What's new, 1 = Options
static int g_curPage = 0;   // group the next Ctl() belongs to: 0..4 page, -1 always visible, -2/-3 overlay 0/1
// Resizable window: every control keeps its rect at the base size (scaled) and an anchor per axis:
// 0 = stays left/top, 1 = stretches with the window, 2 = moves with the right/bottom edge.
struct Anchor { HWND h; RECT r; int ax, ay; };
static std::vector<Anchor> g_anchors;
static HWND Anchored(HWND c, int x, int y, int w, int h) { g_anchors.push_back({c, {S(x), S(y), S(x + w), S(y + h)}, 0, 0}); return c; }
static HWND Anch(HWND c, int ax, int ay) { for (auto& a : g_anchors) if (a.h == c) { a.ax = ax; a.ay = ay; } return c; }
static HWND Ctl(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | style, S(x), S(y), S(w), S(h), g_hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    if (g_curPage >= 0) g_page[g_curPage].push_back(c);
    else if (g_curPage <= -2) { g_overlay[-g_curPage - 2].push_back(c); ShowWindow(c, SW_HIDE); }
    else ShowWindow(c, SW_SHOW);
    if (cls == ws(WC_COMBOBOXW)) theme::DarkCombo(c);
    if (cls == ws(L"EDIT") && (style & ES_MULTILINE)) theme::DarkEdit(c);
    return Anchored(c, x, y, w, h);
}
static void LayoutUi() {
    RECT rc; GetClientRect(g_hwnd, &rc);
    int dx = std::max(0, (int)rc.right - S(kBaseW)), dy = std::max(0, (int)rc.bottom - S(kBaseH));
    HDWP dw = BeginDeferWindowPos((int)g_anchors.size());
    for (auto& a : g_anchors) {
        int x = a.r.left + (a.ax == 2 ? dx : 0), y = a.r.top + (a.ay == 2 ? dy : 0);
        int w = a.r.right - a.r.left + (a.ax == 1 ? dx : 0), h = a.r.bottom - a.r.top + (a.ay == 1 ? dy : 0);
        if (dw) dw = DeferWindowPos(dw, a.h, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (dw) EndDeferWindowPos(dw);
    // the name / result columns take the extra width
    static int lastDx = 0;
    if (dx != lastDx) {
        HWND lv = H(IDC_LIST), sl = H(IDC_SESS), st = H(IDC_S_LIST);
        if (lv) ListView_SetColumnWidth(lv, 1, ListView_GetColumnWidth(lv, 1) + dx - lastDx);
        if (sl) ListView_SetColumnWidth(sl, 3, ListView_GetColumnWidth(sl, 3) + dx - lastDx);
        if (st) ListView_SetColumnWidth(st, 2, ListView_GetColumnWidth(st, 2) + dx - lastDx);
        lastDx = dx;
    }
    InvalidateRect(g_hwnd, nullptr, TRUE);
}
static HWND Label(const wchar_t* t, int x, int y, int w, int h = 20, int id = -1) { return Ctl(L"STATIC", t, SS_LEFT, x, y, w, h, id); }
static HWND Btn(const wchar_t* t, int x, int y, int w, int h, int id, bool big = false) {
    if (big) theme::g_bigButtons.insert(id);
    return Ctl(L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id);
}
static HWND Check(const wchar_t* t, int x, int y, int w, int id, bool on) { theme::g_checks[id] = on; return Ctl(L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, y, w, 22, id); }
static HWND LinkBtn(const wchar_t* t, int x, int y, int w, int h, int id) { theme::g_linkButtons.insert(id); return Ctl(L"BUTTON", t, BS_OWNERDRAW | WS_TABSTOP, x, y, w, h, id); }
// A sheet over the page (dim back, framed kPanel): the background of the What's new and Options overlays.
static void OverlaySheet() {
    Anch(Ctl(L"STATIC", L"", SS_LEFT, 0, 65, kBaseW, kBaseH - 65, IDC_OV_SHADE), 1, 1);
    Anch(Ctl(L"STATIC", L"", SS_LEFT, 18, 82, 684, 448, IDC_OV_FRAME), 1, 1);
    Anch(Ctl(L"STATIC", L"", SS_LEFT, 19, 83, 682, 446, IDC_OV_PANEL), 1, 1);
}
static HWND PanelLabel(const wchar_t* t, int x, int y, int w, int h, int id, HFONT font = nullptr) {
    HWND l = Ctl(L"STATIC", t, SS_LEFT, x, y, w, h, id); theme::g_onPanel.insert(id);
    if (font) SendMessageW(l, WM_SETFONT, (WPARAM)font, TRUE);
    return l;
}
static void Columns(HWND lv, const std::vector<std::pair<const wchar_t*, int>>& cols) {
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (size_t i = 0; i < cols.size(); i++) { LVCOLUMNW c = {}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)cols[i].first; c.cx = S(cols[i].second); ListView_InsertColumn(lv, (int)i, &c); }
    theme::DarkList(lv);
}
static void BuildUi() {
    // header tabs (right side of the title band)
    g_curPage = -1;
    struct { const wchar_t* name; int page, w; } tabs[kTabs] = {{L"PLAY", 0, 72}, {L"SERVERS", 1, 94}, {L"HOST", 2, 72}, {L"SETTINGS", 4, 98}, {L"FEEDBACK", 3, 100}};
    int x = kBaseW - 12;
    for (int i = kTabs - 1; i >= 0; i--) {
        int id = IDC_TAB0 + tabs[i].page; x -= tabs[i].w; theme::g_tabButtons.insert(id);
        HWND b = Ctl(L"BUTTON", tabs[i].name, BS_OWNERDRAW, x, 18, tabs[i].w, 46, id); Anch(b, 2, 0);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_fontBtn, TRUE);
    }
    g_status = Ctl(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 14, 526, 440, 20, IDC_STATUS); Anch(g_status, 1, 2);

    // --- PLAY: calm by default. One line with the version / update state and a small WHAT'S NEW link, play mode, CD key
    // and the one obvious action (PLAY). Everything else lives in the OPTIONS overlay (below) so nothing crowds the view.
    g_curPage = 0;
    SendMessageW(Anch(Ctl(L"STATIC", L"Checking for updates...", SS_LEFT | SS_ENDELLIPSIS, 26, 96, 538, 28, IDC_UPD), 0, 0), WM_SETFONT, (WPARAM)g_fontSub, TRUE);
    Anch(LinkBtn(L"WHAT'S NEW", 572, 96, 122, 28, IDC_NOTESBTN), 2, 0);
    // CD key: five boxes of four, kept encrypted (cdkey.h); the mod gives it to the game
    Anch(Label(L"CD key", 26, 170, 100, 22, IDC_KEYLBL), 0, 0);
    {
        std::string k = cdkey::Load();
        for (int i = 0; i < cdkey::kGroups; i++) {
            ws part = k.size() == (size_t)cdkey::kLen ? W(k.substr(i * cdkey::kGroupLen, cdkey::kGroupLen)) : ws();
            HWND e = Anch(Ctl(L"EDIT", part.c_str(), ES_UPPERCASE | ES_CENTER | WS_BORDER | WS_TABSTOP, 130 + i * 60, 166, 54, 26, IDC_KEY0 + i), 0, 0);
            SendMessageW(e, EM_LIMITTEXT, 29, 0);   // room for a whole pasted key; spread over the boxes on EN_CHANGE
            if (!part.empty()) SecureZeroMemory(&part[0], part.size() * sizeof(wchar_t));
        }
        cdkey::Wipe(k);
    }
    Anch(Ctl(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, 436, 170, 258, 22, IDC_KEYINFO), 0, 0);
    { std::string k = cdkey::Load(); KeyInfo(k); cdkey::Wipe(k); }
    Anch(Label(L"Play mode", 26, 214, 100, 22), 0, 0);
    HWND mode = Anch(Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 130, 210, 260, 200, IDC_MODE), 0, 0);
    ComboBox_AddString(mode, L"Automatic (Steam when possible)"); ComboBox_AddString(mode, L"Steam"); ComboBox_AddString(mode, L"LAN / IP (own CD key)");
    ComboBox_SetCurSel(mode, std::min(2, std::max(0, _wtoi(IniGet(L"mode", L"0").c_str()))));
    Anch(LinkBtn(L"OPTIONS", 26, 466, 110, 28, IDC_OPTIONS), 0, 2);
    Anch(Btn(L"PLAY", 540, 452, 150, 54, IDC_PLAY, true), 2, 2);

    // --- SERVERS
    g_curPage = 1;
    HWND src = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 26, 84, 170, 200, IDC_SRC);
    for (auto n : {L"Favorites", L"Internet", L"LAN", L"Steam (friends first)", L"Recent"}) ComboBox_AddString(src, n);
    ComboBox_SetCurSel(src, std::min(4, std::max(0, _wtoi(IniGet(L"server_source", L"0").c_str()))));
    Btn(L"REFRESH", 204, 83, 100, 26, IDC_REFRESH);
    Label(L"Search:", 318, 88, 56);
    Anch(Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 376, 84, 314, 24, IDC_FILTER), 1, 0);
    // filters, as in the game's own server browser
    Label(L"Type:", 26, 122, 40);
    HWND fgt = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 68, 118, 92, 200, IDC_F_GT);
    for (auto g : {L"All", L"dm", L"tdm", L"sd", L"ctf", L"hq"}) ComboBox_AddString(fgt, g);
    ComboBox_SetCurSel(fgt, std::min(5, std::max(0, _wtoi(IniGet(L"f_gt", L"0").c_str()))));
    Label(L"Map:", 172, 122, 34);
    HWND fmap = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | CBS_SORT | WS_VSCROLL | WS_TABSTOP, 208, 118, 150, 300, IDC_F_MAP);
    for (auto m : kStockMaps) ComboBox_AddString(fmap, m);
    ComboBox_InsertString(fmap, 0, L"All maps");
    { ws want = IniGet(L"f_map", L""); int i = want.empty() ? -1 : ComboBox_FindStringExact(fmap, -1, want.c_str()); if (i < 0 && !want.empty()) i = ComboBox_AddString(fmap, want.c_str()); ComboBox_SetCurSel(fmap, i < 0 ? 0 : i); }
    Label(L"Max ping:", 370, 122, 64);
    HWND fping = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 436, 118, 90, 200, IDC_F_PING);
    for (auto p : {L"Any", L"50", L"100", L"150", L"250"}) ComboBox_AddString(fping, p);
    ComboBox_SetCurSel(fping, std::min(4, std::max(0, _wtoi(IniGet(L"f_ping", L"0").c_str()))));
    Check(L"Hide empty", 26, 150, 120, IDC_HIDEEMPTY, IniGet(L"hide_empty", L"0") == L"1");
    Check(L"Hide full", 150, 150, 110, IDC_HIDEFULL, IniGet(L"hide_full", L"0") == L"1");
    Check(L"Hide password-protected", 264, 150, 190, IDC_HIDEPW, IniGet(L"hide_pw", L"0") == L"1");
    Check(L"Hide modded", 458, 150, 130, IDC_HIDEMOD, IniGet(L"hide_mod", L"0") == L"1");
    HWND lv = Anch(Ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, 26, 180, 664, 252, IDC_LIST), 1, 1);
    Columns(lv, {{L"★", 30}, {L"Server", 176}, {L"Map", 92}, {L"Type", 42}, {L"Mod", 48}, {L"Players", 56}, {L"Ping", 40}, {L"Source", 64}, {L"Address", 112}});   // fits the default width without a scrollbar
    Anch(Label(L"Password:", 26, 446, 84), 0, 2);
    Anch(Ctl(L"EDIT", L"", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, 112, 442, 150, 24, IDC_PASS), 0, 2);
    Anch(Btn(L"JOIN", 272, 441, 100, 26, IDC_JOIN, true), 0, 2);
    Anch(Btn(L"★ FAVORITE", 380, 441, 150, 26, IDC_FAV), 0, 2);
    Anch(Label(L"Address:", 26, 480, 84), 0, 2);
    Anch(Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 112, 476, 150, 24, IDC_IP), 0, 2);
    Anch(Btn(L"CONNECT", 272, 475, 100, 26, IDC_IPJOIN), 0, 2);
    Anch(Btn(L"ADD FAVORITE", 380, 475, 150, 26, IDC_IPFAV), 0, 2);

    // --- HOST
    g_curPage = 2;
    int y = 86;
    Label(L"Server name:", 26, y + 4, 110); Ctl(L"EDIT", IniGet(L"host_name", L"CoD2 Online server").c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 150, y, 300, 24, IDC_H_NAME); y += 34;
    Label(L"Map:", 26, y + 4, 110);
    HWND map = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 150, y, 220, 300, IDC_H_MAP);
    for (auto m : kStockMaps) ComboBox_AddString(map, m);
    SetWindowTextW(map, IniGet(L"host_map", L"mp_toujane").c_str()); y += 34;
    Label(L"Game type:", 26, y + 4, 110);
    HWND gt = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 150, y, 220, 200, IDC_H_GT);
    for (auto g : {L"tdm - Team Deathmatch", L"dm - Deathmatch", L"sd - Search & Destroy", L"ctf - Capture the Flag", L"hq - Headquarters"}) ComboBox_AddString(gt, g);
    ComboBox_SetCurSel(gt, std::min(4, std::max(0, _wtoi(IniGet(L"host_gt", L"0").c_str())))); y += 34;
    Label(L"Max players:", 26, y + 4, 110); Ctl(L"EDIT", IniGet(L"host_max", L"16").c_str(), ES_NUMBER | WS_BORDER | WS_TABSTOP, 150, y, 60, 24, IDC_H_MAX);
    Label(L"Port:", 236, y + 4, 50); Ctl(L"EDIT", IniGet(L"host_port", L"28960").c_str(), ES_NUMBER | WS_BORDER | WS_TABSTOP, 290, y, 80, 24, IDC_H_PORT); y += 34;
    Label(L"Password:", 26, y + 4, 110); Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 150, y, 220, 24, IDC_H_PW);
    Label(L"(empty = open server)", 380, y + 4, 200); y += 40;
    Check(L"Advertise as Steam lobby (friends join through Steam, no port forwarding needed)", 26, y, 664, IDC_H_STEAM, IniGet(L"host_steam", L"1") == L"1"); y += 26;
    Check(L"Steam friends only (otherwise everyone sees the lobby)", 46, y, 644, IDC_H_FRIENDS, IniGet(L"host_friends", L"1") == L"1"); y += 30;
    Check(L"Dedicated server (separate server process, no game)", 26, y, 664, IDC_H_DEDI, IniGet(L"host_dedicated", L"0") == L"1"); y += 26;
    Check(L"Join it myself afterwards", 46, y, 644, IDC_H_SELFJOIN, IniGet(L"host_selfjoin", L"1") == L"1"); y += 30;
    Ctl(L"STATIC", L"Without dedicated, the game starts with you as the host. Steam lobbies are only for players who own CoD2 on Steam; in LAN mode "
                   L"your server is only reachable via LAN or your IP address (open the UDP port).", SS_LEFT, 26, y, 500, 60, -1);
    Anch(Btn(L"START SERVER", 540, 452, 150, 54, IDC_H_START, true), 2, 2);

    // --- FEEDBACK
    g_curPage = 3;
    Label(L"Your message to the CoD2 Online Discord: what happened, or what you would like (max 1800 characters).", 26, 84, 664);
    HWND cm = Anch(Ctl(L"EDIT", L"", ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 26, 106, 664, 92, IDC_COMMENT), 1, 0);
    SendMessageW(cm, EM_LIMITTEXT, kFeedbackMax, 0);
    Label(L"Your name:", 26, 214, 70);
    Ctl(L"EDIT", IniGet(L"name", EnvVar(L"USERNAME")).c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 100, 210, 180, 24, IDC_NAME);
    Check(L"Include the debug logs of this game session:", 300, 211, 390, IDC_INCLOGS, true);
    HWND sl = Anch(Ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, 26, 242, 664, 186, IDC_SESS), 1, 1);
    Columns(sl, {{L"Start", 130}, {L"Kind", 140}, {L"Mod", 56}, {L"Result", 240}, {L"Discord", 74}});
    Anch(Check(L"After a crash, open FEEDBACK with that session's logs", 26, 436, 664, IDC_ASKCRASH, IniGet(L"ask_after_crash", L"1") == L"1"), 0, 2);
    Anch(Btn(L"OPEN LOG FOLDER", 26, 466, 150, 40, IDC_OPENDIR), 0, 2);
    Anch(Btn(L"ZIP LOGS", 184, 466, 116, 40, IDC_FBZIP), 0, 2);
    Anch(Btn(L"SEND", 540, 452, 150, 54, IDC_SEND, true), 2, 2);

    // --- SETTINGS: pick a row, change its value under the list, APPLY, then SAVE
    g_curPage = 4;
    Label(L"Profile:", 26, 80, 56);
    Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 84, 76, 150, 200, IDC_S_PROFILE);
    Anch(Ctl(L"STATIC", L"", SS_LEFT | SS_PATHELLIPSIS | SS_NOPREFIX, 246, 80, 330, 20, IDC_S_PATH), 1, 0);
    Anch(Btn(L"RELOAD", 586, 75, 104, 26, IDC_S_RELOAD), 2, 0);
    Label(L"Search:", 26, 114, 56);
    Anch(Ctl(L"EDIT", EnvVar(L"COD2O_TEST_SETTINGS_FILTER").c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 84, 110, 372, 24, IDC_S_SEARCH), 1, 0);
    Anch(Label(L"Show:", 472, 114, 44), 2, 0);
    HWND show = Anch(Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 520, 110, 170, 300, IDC_S_SHOW), 2, 0);
    ComboBox_AddString(show, L"Common"); ComboBox_AddString(show, L"All settings"); for (auto n : gamesettings::kGroupNames) ComboBox_AddString(show, n);
    ComboBox_SetCurSel(show, 0);
    HWND gs = Anch(Ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP, 26, 144, 664, 246, IDC_S_LIST), 1, 1);
    Columns(gs, {{L"Setting", 176}, {L"Value", 128}, {L"What it does", 340}});
    SendMessageW(Anch(Ctl(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, 26, 400, 250, 22, IDC_S_NAME), 0, 2), WM_SETFONT, (WPARAM)g_fontSub, TRUE);
    Anch(Ctl(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS | SS_NOPREFIX, 280, 402, 410, 20, IDC_S_HINT), 1, 2);
    SendMessageW(Anch(Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 26, 428, 250, 24, IDC_S_EDIT), 0, 2), EM_LIMITTEXT, 1000, 0);
    Anch(Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 26, 428, 250, 300, IDC_S_COMBO), 0, 2);
    Anch(Check(L"On", 26, 429, 250, IDC_S_CHECK, false), 0, 2);
    Anch(Btn(L"APPLY", 286, 427, 100, 26, IDC_S_APPLY), 0, 2);
    Anch(Label(L"", 26, 482, 400, 20, IDC_S_COUNT), 0, 2);
    Anch(Btn(L"SAVE", 540, 452, 150, 54, IDC_S_SAVE, true), 2, 2);

    // --- overlays on the PLAY tab (shown over the page, so the default view stays calm): What's new and Options
    g_curPage = -2;
    OverlaySheet();
    PanelLabel(L"What's new", 36, 98, 500, 26, IDC_NOTES_TITLE, g_fontSub);
    theme::g_onPanel.insert(IDC_NOTES);
    Anch(Ctl(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 36, 134, 648, 352, IDC_NOTES), 1, 1);
    Anch(Btn(L"CLOSE", 564, 492, 120, 28, IDC_NOTESCLOSE), 2, 2);

    g_curPage = -3;
    OverlaySheet();
    PanelLabel(L"Options", 36, 98, 300, 26, IDC_OPT_TITLE, g_fontSub);
    PanelLabel(L"Mod version", 36, 142, 100, 22, IDC_OPT_LBLVER);
    Anch(Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 140, 138, 360, 300, IDC_VER), 0, 0);
    Anch(Btn(L"CHECK NOW", 512, 137, 110, 26, IDC_VERREFRESH), 0, 0);
    theme::g_onPanel.insert(IDC_DEBUG);
    Anch(Check(L"Create debug logs (needed to send logs with FEEDBACK)", 36, 180, 600, IDC_DEBUG, IniGet(L"debug", L"1") == L"1"), 0, 0);
    theme::g_onPanel.insert(IDC_SKIP);
    Anch(Check(L"Skip this window from now on (hold Shift while starting to see it again)", 36, 208, 640, IDC_SKIP, IniGet(L"skip_window", L"0") == L"1"), 0, 0);
    PanelLabel(L"Extra options", 36, 248, 100, 22, IDC_OPT_LBLEXTRA);
    Anch(Ctl(L"EDIT", IniGet(L"extra_args", L"").c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 140, 244, 300, 24, IDC_EXTRA), 0, 0);
    Anch(Btn(L"OTHER EXE...", 450, 243, 120, 26, IDC_BROWSE), 0, 0);
    theme::g_onPanel.insert(IDC_INFO);
    Anch(Ctl(L"STATIC", L"", SS_LEFT, 36, 282, 648, 42, IDC_INFO), 1, 0);
    Anch(Btn(L"OPEN LOGS", 36, 340, 116, 34, IDC_OPENLOGS), 0, 0);
    Anch(Btn(L"ZIP LOGS", 160, 340, 116, 34, IDC_ZIPLOGS), 0, 0);
    Anch(Btn(L"FEEDBACK", 284, 340, 116, 34, IDC_GOFEEDBACK), 0, 0);
    Anch(Btn(L"CLOSE", 564, 492, 120, 28, IDC_OPTCLOSE), 2, 2);
}
static void HideOverlay() {
    if (g_overlaySel < 0) return;
    for (HWND h : g_overlay[g_overlaySel]) ShowWindow(h, SW_HIDE);
    g_overlaySel = -1;
    for (HWND h : g_page[g_tabSel]) ShowWindow(h, SW_SHOW);
    InvalidateRect(g_hwnd, nullptr, TRUE);
}
static void ShowOverlay(int i) {
    if (g_overlaySel == i) return;
    for (HWND h : g_page[g_tabSel]) ShowWindow(h, SW_HIDE);
    if (g_overlaySel >= 0) for (HWND h : g_overlay[g_overlaySel]) ShowWindow(h, SW_HIDE);
    g_overlaySel = i;
    for (HWND h : g_overlay[i]) ShowWindow(h, SW_SHOW);
    InvalidateRect(g_hwnd, nullptr, TRUE);
}
static void SelectTab(int t) {
    g_tabSel = t; theme::g_activeTab = IDC_TAB0 + t;
    if (g_overlaySel >= 0) for (HWND h : g_overlay[g_overlaySel]) ShowWindow(h, SW_HIDE);
    g_overlaySel = -1;
    for (int p = 0; p < kTabs; p++) for (HWND h : g_page[p]) ShowWindow(h, p == t ? SW_SHOW : SW_HIDE);
    for (int i = 0; i < kTabs; i++) InvalidateRect(H(IDC_TAB0 + i), nullptr, FALSE);
    InvalidateRect(g_hwnd, nullptr, FALSE);
    if (t == 3) RefreshSessions();
    if (t == 4) SettingsRefresh();
    if (t == 1 && g_servers.empty() && !g_refreshing) RefreshServers();
}
static void SaveSettings() {
    IniSet(L"mode", std::to_wstring(ComboBox_GetCurSel(H(IDC_MODE)))); IniSet(L"debug", Checked(IDC_DEBUG) ? L"1" : L"0");
    IniSet(L"skip_window", Checked(IDC_SKIP) ? L"1" : L"0");
    IniSet(L"extra_args", GetText(IDC_EXTRA)); IniSet(L"mod_version", W(PinnedChoice()));
    IniSet(L"server_source", std::to_wstring(ComboBox_GetCurSel(H(IDC_SRC)))); IniSet(L"hide_empty", Checked(IDC_HIDEEMPTY) ? L"1" : L"0");
    IniSet(L"hide_full", Checked(IDC_HIDEFULL) ? L"1" : L"0"); IniSet(L"hide_pw", Checked(IDC_HIDEPW) ? L"1" : L"0"); IniSet(L"hide_mod", Checked(IDC_HIDEMOD) ? L"1" : L"0");
    IniSet(L"f_gt", std::to_wstring(ComboBox_GetCurSel(H(IDC_F_GT)))); IniSet(L"f_ping", std::to_wstring(ComboBox_GetCurSel(H(IDC_F_PING))));
    IniSet(L"f_map", ComboBox_GetCurSel(H(IDC_F_MAP)) > 0 ? GetText(IDC_F_MAP) : ws());
    IniSet(L"name", GetText(IDC_NAME)); IniSet(L"ask_after_crash", Checked(IDC_ASKCRASH) ? L"1" : L"0");
    WINDOWPLACEMENT wp = {sizeof wp};
    if (IsWindowVisible(g_hwnd) && GetWindowPlacement(g_hwnd, &wp)) {
        IniSet(L"win_max", wp.showCmd == SW_SHOWMAXIMIZED || (wp.flags & WPF_RESTORETOMAXIMIZED) ? L"1" : L"0");
        IniSet(L"win_w", std::to_wstring(wp.rcNormalPosition.right - wp.rcNormalPosition.left)); IniSet(L"win_h", std::to_wstring(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top));
    }
}
static void ShowMain() {
    if (IsWindowVisible(g_hwnd)) return;
    g_autoplay = false;
    bool test = !EnvVar(L"COD2ONLINE_TESTMODE").empty() || !g_shotFile.empty();
    ShowWindow(g_hwnd, test ? SW_SHOWNOACTIVATE : (IniGet(L"win_max", L"0") == L"1" ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL)); UpdateWindow(g_hwnd);
}

// ------------------------------------------------------------------ window procedure
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    using namespace theme;
    switch (m) {
    case WM_CREATE: DarkTitle(h); return 0;
    case WM_SIZE: if (w != SIZE_MINIMIZED && g_status) { LayoutUi(); UpdateInfo(); } return 0;
    case WM_GETMINMAXINFO: {
        RECT r = {0, 0, S(kBaseW), S(kBaseH)}; AdjustWindowRect(&r, GetWindowLongW(h, GWL_STYLE), FALSE);
        ((MINMAXINFO*)l)->ptMinTrackSize = {r.right - r.left, r.bottom - r.top}; return 0; }
    case WM_ERASEBKGND: return 1;   // WM_PAINT fills everything
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w; int id = GetDlgCtrlID((HWND)l);
        if (id == IDC_OV_SHADE) { SetBkColor(dc, kShade); return (LRESULT)g_shade; }
        if (id == IDC_OV_FRAME) { SetBkColor(dc, kBorder); return (LRESULT)g_border; }
        if (id == IDC_OV_PANEL || g_onPanel.count(id)) {   // labels / edits on a kPanel sheet (What's new, Options)
            SetBkMode(dc, TRANSPARENT); SetBkColor(dc, kPanel);
            SetTextColor(dc, (id == IDC_OPT_LBLVER || id == IDC_OPT_LBLEXTRA || id == IDC_INFO) ? kDim : kText);
            return (LRESULT)g_panel;
        }
        SetBkMode(dc, TRANSPARENT); SetBkColor(dc, kBg);
        SetTextColor(dc, id == IDC_KEYINFO && g_keyRefused ? kFriend : (id == IDC_STATUS || id == IDC_INFO || id == IDC_KEYINFO || id == IDC_S_PATH || id == IDC_S_HINT) ? kDim : id == IDC_S_COUNT && g_cfg.Changed() ? kFriend : kText);
        return (LRESULT)g_bg; }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)w; SetTextColor(dc, kText); SetBkColor(dc, kPanel); return (LRESULT)g_panel; }
    case WM_CTLCOLORBTN: return (LRESULT)g_bg;
    case WM_DRAWITEM: if (DrawItem((const DRAWITEMSTRUCT*)l, g_fontBtn, g_fontBig, g_font, S)) return TRUE; break;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc);
        RECT bg = rc; bg.top = S(64); FillRect(dc, &bg, g_bg);
        RECT band = {0, 0, rc.right, S(64)}; FillRect(dc, &band, g_band);
        RECT line = {0, S(64), rc.right, S(65)}; Fill(dc, line, kBorder);
        if (g_tabSel == 0) { RECT ln = {S(26), S(142), rc.right - S(26), S(143)}; Fill(dc, ln, kBorder); }   // under the version line
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, g_fontTitle); SetTextColor(dc, kText); TextOutW(dc, S(20), S(6), L"CALL OF DUTY 2", 14);
        SelectObject(dc, g_fontSub); SetTextColor(dc, kAccent); TextOutW(dc, S(22), S(40), L"ONLINE", 6);
        ws v = ws(L"prelauncher ") + PRELAUNCHER_VERSION_W + L"  ·  launcher " + W(g_exe.launcherVer.empty() ? "?" : g_exe.launcherVer) + L"  ·  mod " + W(ExpectedMod().empty() ? "?" : ExpectedMod());
        SelectObject(dc, g_fontSmall); SetTextColor(dc, kFaint); SIZE sz; GetTextExtentPoint32W(dc, v.c_str(), (int)v.size(), &sz);
        TextOutW(dc, rc.right - S(14) - sz.cx, rc.bottom - S(22), v.c_str(), (int)v.size());
        EndPaint(h, &ps); return 0; }
    case WM_NOTIFY: {
        NMHDR* n = (NMHDR*)l;
        if (n->idFrom == IDC_LIST && n->code == NM_DBLCLK) JoinServer(SelectedServer());
        else if (n->idFrom == IDC_LIST && n->code == NM_RCLICK) { POINT pt; GetCursorPos(&pt); ServerMenu(pt); }
        else if (n->idFrom == IDC_LIST && n->code == LVN_COLUMNCLICK) { int c = ((NMLISTVIEW*)l)->iSubItem; if (c == g_sortCol) g_sortDesc = !g_sortDesc; else { g_sortCol = c; g_sortDesc = c == 0 || c == 5; } RebuildList(); }
        else if (n->idFrom == IDC_LIST && n->code == NM_CUSTOMDRAW) {
            NMLVCUSTOMDRAW* cd = (NMLVCUSTOMDRAW*)l;
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                int i = (int)cd->nmcd.lItemlParam;
                if (i >= 0 && i < (int)g_servers.size()) {
                    const ServerInfo& s = g_servers[i];
                    cd->clrText = s.isFriend ? kFriend : (!s.responded && (s.source == kSrcFav || s.source == kSrcRecent)) ? kFaint : kText;
                }
                return CDRF_NEWFONT;
            }
            return CDRF_DODEFAULT;
        }
        else if (n->idFrom == IDC_S_LIST && n->code == LVN_ITEMCHANGED) {
            NMLISTVIEW* c = (NMLISTVIEW*)l;
            if (!g_setBusy && (c->uNewState & LVIS_SELECTED) && !(c->uOldState & LVIS_SELECTED) && c->lParam >= 0 && c->lParam < (LPARAM)g_cfg.entries.size()) { g_setSel = g_cfg.entries[c->lParam].name; SettingsEditor(); }
        }
        else if (n->idFrom == IDC_S_LIST && n->code == NM_DBLCLK) FocusSettingEditor();
        else if (n->idFrom == IDC_S_LIST && n->code == NM_CUSTOMDRAW) {   // changed values in gold until they are saved
            NMLVCUSTOMDRAW* cd = (NMLVCUSTOMDRAW*)l; DWORD st = cd->nmcd.dwDrawStage;
            if (st == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (st == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
            if (st == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                int i = (int)cd->nmcd.lItemlParam; bool in = i >= 0 && i < (int)g_cfg.entries.size();
                cd->clrText = in && cd->iSubItem == 1 && g_cfg.entries[i].Changed() ? kFriend : cd->iSubItem == 2 ? kDim : kText;
                return CDRF_NEWFONT;
            }
            return CDRF_DODEFAULT;
        }
        else if (n->idFrom == IDC_SESS && n->code == NM_DBLCLK) { int i = SelectedSession(); if (i >= 0) ShellExecuteW(h, L"open", g_sessions[i].dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
        return 0; }
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (IsCheck(id) && (code == BN_CLICKED || code == BN_DOUBLECLICKED)) { g_checks[id] = !g_checks[id]; InvalidateRect((HWND)l, nullptr, FALSE); }
        switch (id) {
        case IDC_TAB0: case IDC_TAB1: case IDC_TAB2: case IDC_TAB3: case IDC_TAB4: SelectTab(id - IDC_TAB0); break;
        case IDC_PLAY: SaveSettings(); Play(); break;
        case IDC_VER: if (code == CBN_SELCHANGE) { ShowNotes(); IniSet(L"mod_version", W(PinnedChoice())); InvalidateRect(h, nullptr, FALSE); } break;
        case IDC_VERREFRESH: g_relsLoaded = false; g_feedFailed = false; ShowNotes(); std::thread(FeedThread).detach(); break;
        case IDC_BROWSE: {
            wchar_t f[MAX_PATH * 2] = {}; wcsncpy_s(f, g_gameExe.c_str(), _TRUNCATE);
            OPENFILENAMEW of = {sizeof of}; of.hwndOwner = h; of.lpstrFilter = L"CoD2Online.exe\0CoD2Online*.exe\0Programs\0*.exe\0"; of.lpstrFile = f; of.nMaxFile = MAX_PATH * 2;
            of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&of)) SetGameExe(f);
            break; }
        case IDC_SKIP: case IDC_DEBUG: SaveSettings(); break;
        case IDC_NOTESBTN: ShowNotes(); ShowOverlay(0); SetFocus(H(IDC_NOTESCLOSE)); break;
        case IDC_OPTIONS: ShowOverlay(1); SetFocus(H(IDC_OPTCLOSE)); break;
        case IDC_NOTESCLOSE: case IDC_OPTCLOSE: HideOverlay(); break;
        case IDC_OPENLOGS: case IDC_OPENDIR: OpenLogs(); break;
        case IDC_ZIPLOGS: case IDC_FBZIP: ZipLogs(); break;
        case IDC_GOFEEDBACK: SelectTab(3); SetFocus(H(IDC_COMMENT)); break;
        case IDC_SRC: if (code == CBN_SELCHANGE) { IniSet(L"server_source", std::to_wstring(ComboBox_GetCurSel(H(IDC_SRC)))); RefreshServers(); } break;
        case IDC_REFRESH: RefreshServers(); break;
        case IDC_FILTER: if (code == EN_CHANGE) RebuildList(); break;
        case IDC_KEY0: case IDC_KEY1: case IDC_KEY2: case IDC_KEY3: case IDC_KEY4: if (code == EN_CHANGE) OnKeyChange(id - IDC_KEY0); break;
        case IDC_HIDEEMPTY: case IDC_HIDEFULL: case IDC_HIDEPW: case IDC_HIDEMOD: RebuildList(); break;
        case IDC_F_GT: case IDC_F_MAP: case IDC_F_PING: if (code == CBN_SELCHANGE) RebuildList(); break;
        case IDC_JOIN: SaveSettings(); JoinServer(SelectedServer()); break;
        case IDC_FAV: { int i = SelectedServer(); if (i < 0) Status(L"Select a server in the list first."); else ToggleFav(g_servers[i].addr, g_servers[i].name); break; }
        case IDC_IPJOIN: case IDC_IPFAV: {
            std::string raw = A(GetText(IDC_IP)); while (!raw.empty() && raw[0] == ' ') raw.erase(0, 1);
            if (_strnicmp(raw.c_str(), "connect ", 8) == 0) raw = raw.substr(8);   // "connect 1.2.3.4:28960" pasted from the console
            std::string a = NormalizeAddr(raw);
            if (a.empty()) { Status(L"Unknown address. Example: 1.2.3.4:28960 or server.example.com:28960"); break; }
            if (id == IDC_IPFAV) ToggleFav(a, a); else { SaveSettings(); JoinAddr(a, GetText(IDC_PASS), "join " + a); }
            break; }
        case IDC_H_START: SaveSettings(); StartHost(); break;
        case IDC_SEND: SaveSettings(); SendFeedbackNow(); break;
        case IDC_S_PROFILE:
            if (code == CBN_SELCHANGE) {
                int i = ComboBox_GetCurSel(H(id)); if (i < 0 || i >= (int)g_profiles.size() || g_profiles[i].path == g_cfg.path) break;
                ws want = DropSettingChanges() ? g_profiles[i].path : g_cfg.path; if (want != g_cfg.path) SettingsLoad(want);
                else for (size_t k = 0; k < g_profiles.size(); k++) if (g_profiles[k].path == want) ComboBox_SetCurSel(H(id), (int)k);
            }
            break;
        case IDC_S_RELOAD: if (DropSettingChanges()) { Status(L"Loaded again from disk."); SettingsLoad(g_cfg.path); } break;
        case IDC_S_SEARCH: if (code == EN_CHANGE && H(IDC_S_LIST)) SettingsList(); break;
        case IDC_S_SHOW: if (code == CBN_SELCHANGE) SettingsList(); break;
        case IDC_S_APPLY: SettingsApply(); break;
        case IDC_S_SAVE: SettingsSave(); break;
        case IDOK: {   // Enter: in the list = edit the row, in the editor = APPLY
            int f = GetDlgCtrlID(GetFocus()); if (g_tabSel != 4) break;
            if (f == IDC_S_LIST) FocusSettingEditor(); else if (f == IDC_S_EDIT || f == IDC_S_COMBO) SettingsApply();
            break; }
        }
        return 0; }
    case WM_TIMER:
        if (w == TIMER_STEAM && g_steamOn) {
            cod2steam_run_frame(); cod2steam_event ev; while (cod2steam_poll_event(&ev)) {}
            if (g_steamBrowsing) { int st = cod2steam_browse_state(); if (st == COD2STEAM_BROWSE_READY || st == COD2STEAM_BROWSE_FAILED) SteamListReady(); }
        } else if (w == TIMER_SELFJOIN) { KillTimer(h, TIMER_SELFJOIN); if (!g_selfJoinAddr.empty()) JoinAddr(g_selfJoinAddr, GetText(IDC_H_PW), "join own server"); g_selfJoinAddr.clear(); }
        else if (w == TIMER_SHOT) {   // tests: COD2O_SCREENSHOT
            KillTimer(h, TIMER_SHOT); bool ok = SaveWindowBmp(h, g_shotFile); Log("screenshot %s: %s", A(g_shotFile).c_str(), ok ? "ok" : "failed");
            g_quitting = true; DestroyWindow(h);
        }
        return 0;
    case WM_APP_RELEASES:
        if (w) { g_rels = std::move(*(std::vector<Release>*)l); delete (std::vector<Release>*)l; g_relsLoaded = true; g_feedFailed = false; FillVersions(); UpdateInfo(); Status(Fmt("%zu releases found.", g_rels.size())); }
        else { std::string* e = (std::string*)l; g_relsLoaded = true; g_feedFailed = true; Status("Could not fetch versions: " + *e + ". You can still play."); delete e; ShowNotes(); }
        return 0;
    case WM_APP_SELFUPDATED: {
        std::string* v = (std::string*)l; g_pendingSelfUpdate = *v; delete v;
        if (!g_clientRunning && !g_serverRunning && !g_sending && !g_autoplay && g_shotFile.empty() && !g_cfg.Changed()) {
            ws exe; std::string ver;
            if (NewestInstalledPrelauncher(exe, ver) && Lower(exe) != Lower(g_selfPath)) { Status(W("Prelauncher " + ver + " downloaded, restarting...")); SaveSettings(); if (HandOver(exe, g_myArgs)) { g_quitting = true; DestroyWindow(h); } }
        } else Status(W("Prelauncher " + g_pendingSelfUpdate + " is ready for the next start."));
        UpdateStatusLine();
        return 0; }
    case WM_APP_SESSION_DONE: {
        SessionDone* d = (SessionDone*)l;
        if (d->client) g_clientRunning = std::max(0, g_clientRunning - 1); else g_serverRunning = std::max(0, g_serverRunning - 1);
        RefreshSessions(); UpdateInfo();
        if (d->client) RefreshKey();
        if (g_tabSel == 4 && !SettingsLocked()) SettingsRefresh();   // the game wrote its settings when it exited
        bool startFail = d->hung || IsStartCrash(d->client, d->code, d->ranMs);
        std::string what = d->hung ? Fmt("session %s did not reach the main menu in %llu s", A(d->dir).c_str(), WatchLimitMs(d->launch.retries) / 1000)
                                   : Fmt("session %s ended in a crash after %llu s", A(d->dir).c_str(), d->ranMs / 1000);
        if (startFail && d->launch.retries < kMaxStartRetries) {   // same start again, as a new session; the window stays as it is
            Launch again = d->launch; again.retries++;
            std::string msg = Fmt("%s; starting it again (%d/%d) ...", d->hung ? "The game did not start (black screen)" : "The game crashed at start-up", again.retries, kMaxStartRetries);
            Log("%s; %s (%d/%d)", what.c_str(), d->hung ? "restarting" : "retrying", again.retries, kMaxStartRetries);
            AppendText(d->dir + L"\\system.txt", msg + "\r\n");
            if (StartSession(again)) { Status(msg); delete d; return 0; }
        }
        std::string res = d->hung ? std::string("black screen at start-up") : ExitText(d->code, true);
        bool problem = d->code != 0 && d->code != 3;
        if (startFail && d->launch.retries >= kMaxStartRetries) Log("%s; %d starts %s", what.c_str(), d->launch.retries + 1, d->hung ? "failed, not restarting" : "crashed, not retrying");
        if (g_autoplay && (d->client || g_testHost) && !(problem && Checked(IDC_ASKCRASH))) { delete d; g_quitting = true; DestroyWindow(h); return 0; }   // skip-window start: done
        if (d->client) { if (!IsWindowVisible(h)) ShowMain(); else { ShowWindow(h, SW_RESTORE); FlashWindow(h, TRUE); } }
        if (startFail && d->launch.retries) Status(Fmt("The game failed to start %d times in a row (%s): %s. Press PLAY to try again.", d->launch.retries + 1, d->kind.c_str(), res.c_str()));
        else Status(W("Session ended (" + d->kind + "): " + res + "."));
        if (problem && Checked(IDC_ASKCRASH)) {
            ws q = W("The game stopped: " + res + ".\n\nOpen FEEDBACK to send this session's debug logs to the CoD2 Online Discord?\n"
                     "(You see exactly what is sent before it goes.)");
            if (MessageBoxW(h, q.c_str(), L"CoD2 Online", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                SelectTab(3); SetChecked(IDC_INCLOGS, true);
                for (size_t i = 0; i < g_sessions.size(); i++) if (Lower(g_sessions[i].dir) == Lower(d->dir)) {
                    ListView_SetItemState(H(IDC_SESS), (int)i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(H(IDC_SESS), (int)i, FALSE);
                }
                SetFocus(H(IDC_COMMENT)); Status(L"Describe what happened, then press SEND.");
            }
        }
        delete d; return 0; }
    case WM_APP_SERVER: {
        ServerInfo* s = (ServerInfo*)l;
        if ((int)w == g_gen) {
            if (s->source == kSrcFav || s->source == kSrcRecent) {
                for (auto& x : g_servers) if (x.addr == s->addr) { std::string keep = x.name; x = *s; if (x.name.empty()) x.name = keep; }
            } else g_servers.push_back(*s);
            if (g_servers.size() % 50 == 0 || s->source != kSrcInternet) RebuildList();
        }
        delete s; return 0; }
    case WM_APP_SERVERS_DONE: {
        std::string* e = (std::string*)l;
        if ((int)w == g_gen) {
            g_refreshing = false; RebuildList(); int resp = 0; for (auto& x : g_servers) if (x.responded) resp++;
            Status(e->empty() ? Fmt("%d server(s) found.", resp) : "Server list: " + *e + ".");
        }
        delete e; return 0; }
    case WM_APP_SENT: {
        SendResult* r = (SendResult*)l; g_sending = false; EnableWindow(H(IDC_SEND), TRUE); SetWindowTextW(H(IDC_SEND), L"SEND"); Status(r->msg);
        if (r->ok) SetWindowTextW(H(IDC_COMMENT), L"");
        RefreshSessions(); delete r; return 0; }
    case WM_APP_ZIPPED: {
        auto* r = (std::pair<ws, std::string>*)l; g_zipping = false;
        if (r->second.empty()) { Status(L"Logs zipped: " + r->first); ShellExecuteW(h, L"open", L"explorer.exe", (L"/select," + Quote(r->first)).c_str(), nullptr, SW_SHOWNORMAL); }
        else Status("Could not zip the logs: " + r->second);
        delete r; return 0; }
    case WM_CLOSE:
        if (g_sending) return 0;   // finish sending first
        if (g_clientRunning || g_serverRunning) {
            if (MessageBoxW(h, L"The game or a server is still running. Close the prelauncher? (The game keeps running, but this session's logs will not be collected.)",
                            L"CoD2 Online", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
        }
        if (!DropSettingChanges()) return 0;
        SaveSettings(); DestroyWindow(h); return 0;
    case WM_DESTROY: g_cancelQuery = true; SteamOff(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ------------------------------------------------------------------ entry
static HFONT MakeFont(const wchar_t* face, int px, int weight) {
    LOGFONTW lf = {}; lf.lfHeight = -S(px); lf.lfWeight = weight; lf.lfCharSet = DEFAULT_CHARSET; lf.lfQuality = CLEARTYPE_QUALITY; wcsncpy_s(lf.lfFaceName, face, _TRUNCATE);
    return CreateFontIndirectW(&lf);
}
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int show) {
    InitPaths(); RotateLog(); CleanupLegacyIni();
    // TwoFly's settings for this start (env TWOFLY_COD2_SETTINGS, twoflysettings.h): parsed strictly, allow-listed
    // names only. Without the variable nothing is parsed or logged (Windows behaviour is unchanged).
    {
        ws raw = EnvVar(L"TWOFLY_COD2_SETTINGS");
        g_twofly = twofly::Parse(A(raw));
        if (!raw.empty()) {
            for (auto& ig : g_twofly.ignored) Log("twofly settings: ignored %s", ig.c_str());
            if (!g_twofly.active.empty()) Log("twofly settings: %s (set by TwoFly for this start)", twofly::Describe(g_twofly.active).c_str());
        }
    }
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool selftest = false, handedOver = false; ws selftestOut, gameExeArg;
    for (int i = 1; i < argc; i++) {
        ws a = argv[i];
        if (a == L"--origin" && i + 1 < argc) { g_originDir = argv[++i]; handedOver = true; continue; }
        if (a == L"--selftest") { selftest = true; continue; }
        if (a == L"--out" && i + 1 < argc) { selftestOut = argv[++i]; continue; }
        if (a == L"--game-exe" && i + 1 < argc) { gameExeArg = argv[++i]; g_myArgs.push_back(a); g_myArgs.push_back(gameExeArg); continue; }
        if (a == L"--no-update") g_noUpdate = true;
        g_myArgs.push_back(a);
    }
    if (g_originDir.empty()) g_originDir = g_selfDir;
    if (selftest) {
        WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
        int rc = SelfTest(selftestOut.empty() ? g_logsDir + L"\\selftest.txt" : selftestOut, gameExeArg);
        WSACleanup(); return rc;
    }
    Log("prelauncher %s start: %s (origin %s)", PRELAUNCHER_VERSION, A(g_selfPath).c_str(), A(g_originDir).c_str());
    g_shotFile = EnvVar(L"COD2O_SCREENSHOT");
    bool testMode = !EnvVar(L"COD2ONLINE_TESTMODE").empty() || !g_shotFile.empty();

    // One prelauncher at a time: a second start shows the open window and ends. A copy that was handed over (--origin) counts
    // only a window of its own version: after a self-update the older copy that started it still has its window open, waits
    // for ours and then closes (feed.h HandOver). Giving way to that window left none at all.
    ws title = ws(L"CoD2 Online ") + PRELAUNCHER_VERSION_W;
    HWND other = FindWindowW(L"CoD2OnlinePrelauncher", handedOver ? title.c_str() : nullptr);
    if (other && g_shotFile.empty()) { ShowWindow(other, SW_RESTORE); if (!testMode) SetForegroundWindow(other); return 0; }
    // Hand over to a newer installed copy. A copy that was itself handed over (--origin) never hands over again (no loops).
    if (!g_noUpdate && !handedOver && g_shotFile.empty()) { ws exe; std::string ver; if (NewestInstalledPrelauncher(exe, ver) && HandOver(exe, g_myArgs)) return 0; }
    DisableWineCrashDialog();

    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES}; InitCommonControlsEx(&icc);
    HDC sdc = GetDC(nullptr); g_dpi = GetDeviceCaps(sdc, LOGPIXELSY); ReleaseDC(nullptr, sdc);
    theme::Init();
    g_font = MakeFont(L"Segoe UI", 13, FW_NORMAL); g_fontSmall = MakeFont(L"Segoe UI", 11, FW_NORMAL);
    g_fontTitle = MakeFont(L"Bahnschrift", 30, FW_BOLD); g_fontSub = MakeFont(L"Bahnschrift", 15, FW_SEMIBOLD);
    g_fontBtn = MakeFont(L"Bahnschrift", 14, FW_SEMIBOLD); g_fontBig = MakeFont(L"Bahnschrift", 19, FW_BOLD);

    WNDCLASSW wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"CoD2OnlinePrelauncher";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = theme::g_bg; RegisterClassW(&wc);
    RECT r = {0, 0, S(kBaseW), S(kBaseH)}; DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN; AdjustWindowRect(&r, style, FALSE);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, hi, nullptr);
    BuildUi();
    ws exe = gameExeArg.empty() ? IniGet(L"game_exe", L"") : gameExeArg;
    if (exe.empty() || !FileExists(exe)) exe = g_originDir + L"\\CoD2Online.exe";
    if (!FileExists(exe) && FileExists(g_selfDir + L"\\CoD2Online.exe")) exe = g_selfDir + L"\\CoD2Online.exe";
    SetGameExe(exe);
    int tab = _wtoi(EnvVar(L"COD2O_TAB").c_str()); SelectTab(tab >= 0 && tab < kTabs ? tab : 0);
    if (tab == 0 && !g_shotFile.empty()) {   // tests: a screenshot of an overlay (COD2O_OVERLAY=notes|options)
        ws ov = Lower(EnvVar(L"COD2O_OVERLAY"));
        if (ov == L"notes") { ShowNotes(); ShowOverlay(0); } else if (ov == L"options") ShowOverlay(1);
    }
    {   // window size and maximized state from the last session
        int ww = _wtoi(IniGet(L"win_w", L"0").c_str()), wh = _wtoi(IniGet(L"win_h", L"0").c_str());
        if (ww > 0 && wh > 0 && g_shotFile.empty()) SetWindowPos(g_hwnd, nullptr, 0, 0, ww, wh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (IniGet(L"win_max", L"0") == L"1" && show != SW_SHOWMINIMIZED && show != SW_MINIMIZE) show = SW_SHOWMAXIMIZED;
    }
    LayoutUi();
    ws testApply = EnvVar(L"COD2O_TEST_SETTINGS_APPLY"); if (!testApply.empty()) SettingsTestApply(testApply);
    // "Skip this window": start the game straight away with the saved settings (window stays hidden; Shift shows it).
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    g_autoplay = Checked(IDC_SKIP) && !shift && g_exe.exists && g_shotFile.empty();
    g_testHost = EnvVar(L"COD2O_TEST_START") == L"host";
    if (g_autoplay) { Log("skip window: starting the game directly (hold Shift to see the prelauncher)"); if (g_testHost) StartHost(); else Play(); if (!g_clientRunning && !g_serverRunning) ShowMain(); }
    else if (testMode) { ShowWindow(g_hwnd, SW_SHOWNOACTIVATE); UpdateWindow(g_hwnd); }
    else { ShowWindow(g_hwnd, show == SW_HIDE ? SW_SHOWNORMAL : show); UpdateWindow(g_hwnd); }
    if (!g_exe.exists) Status(L"CoD2Online.exe not found. Put the prelauncher next to CoD2Online.exe or pick it with OTHER EXE....");
    else if (!g_autoplay) Status(L"Ready.");
    if (!g_shotFile.empty()) SetTimer(g_hwnd, TIMER_SHOT, std::max(500, _wtoi(EnvVar(L"COD2O_SCREENSHOT_MS").c_str())), nullptr);
    std::thread(FeedThread).detach();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && g_overlaySel >= 0) { HideOverlay(); continue; }   // Esc closes What's new / Options
        if (!IsDialogMessageW(g_hwnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    WSACleanup();
    return 0;
}
