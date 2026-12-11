// CoD2 Online prelauncher (CoD2Online-Prelauncher.exe). See docs\PRELAUNCHER.md.
//
// A small window in front of CoD2Online.exe:
//   Spelen     choose/pin the mod version (release list + notes), play mode, debug logs, start the game
//   Servers    favorites, internet (master server), LAN and Steam lobbies; join with one click; manage favorites
//   Hosten     start a listen or dedicated server (optionally advertised as a Steam lobby)
//   Debuglogs  every start is a session with its own log folder; send one to Discord on request (or after a crash)
// State: Documents\My Games\CoD2-Online\ (prelauncher.ini, favorites.txt, logs\). Self-update: feed.h.
#include "common.h"
#include "feed.h"
#include "sessions.h"
#include "servers.h"
#include "selftest.h"
#include "../../src/steam/cod2steam.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>

// ------------------------------------------------------------------ ids
enum {
    IDC_TAB = 100, IDC_STATUS,
    IDC_VER = 200, IDC_VERREFRESH, IDC_NOTES, IDC_MODE, IDC_DEBUG, IDC_EXTRA, IDC_INFO, IDC_BROWSE, IDC_PLAY,
    IDC_SRC = 300, IDC_REFRESH, IDC_FILTER, IDC_HIDEEMPTY, IDC_LIST, IDC_PASS, IDC_JOIN, IDC_FAV, IDC_IP, IDC_IPJOIN, IDC_IPFAV,
    IDC_H_NAME = 400, IDC_H_MAP, IDC_H_GT, IDC_H_MAX, IDC_H_PW, IDC_H_PORT, IDC_H_DEDI, IDC_H_SELFJOIN, IDC_H_STEAM, IDC_H_FRIENDS, IDC_H_START,
    IDC_SESS = 500, IDC_COMMENT, IDC_NAME, IDC_ASKCRASH, IDC_SEND, IDC_OPENDIR,
};
enum { WM_APP_RELEASES = WM_APP + 1, WM_APP_SELFUPDATED, WM_APP_SESSION_DONE, WM_APP_SERVER, WM_APP_SERVERS_DONE, WM_APP_SENT };
enum { TIMER_STEAM = 1, TIMER_SELFJOIN = 2 };

// ------------------------------------------------------------------ state (UI thread unless noted)
static HWND g_hwnd, g_tab, g_status;
static HFONT g_font, g_fontBig, g_fontTitle, g_fontSmall;
static int g_dpi = 96;
static int S(int v) { return MulDiv(v, g_dpi, 96); }
static std::vector<HWND> g_page[4];
static HWND H(int id) { return GetDlgItem(g_hwnd, id); }
static std::vector<ws> g_myArgs;
static bool g_noUpdate = false, g_quitting = false;

static ws g_gameExe; static GameExeInfo g_exe;
static std::vector<Release> g_rels; static bool g_relsLoaded = false;
static std::vector<std::string> g_verItems;   // combo index -> "latest" or a version
static int g_clientRunning = 0, g_serverRunning = 0; static bool g_sending = false;
static std::string g_pendingSelfUpdate;

static std::vector<ServerInfo> g_servers; static std::vector<int> g_view; static int g_gen = 0;
static int g_sortCol = 4; static bool g_sortDesc = true; static bool g_refreshing = false;
static std::atomic<bool> g_cancelQuery{false};
static std::vector<SessionInfo> g_sessions;
static bool g_steamOn = false, g_steamBrowsing = false;
static std::string g_selfJoinAddr;

static void Status(const ws& s) { SetWindowTextW(g_status, s.c_str()); }
static void Status(const std::string& s) { Status(W(s)); }
static ws GetText(int id) { HWND h = H(id); int n = GetWindowTextLengthW(h); ws s(n + 1, 0); GetWindowTextW(h, &s[0], n + 1); s.resize(n); return s; }
static bool Checked(int id) { return Button_GetCheck(H(id)) == BST_CHECKED; }

// ------------------------------------------------------------------ versions
static std::string PinnedChoice() { int i = ComboBox_GetCurSel(H(IDC_VER)); return i >= 0 && i < (int)g_verItems.size() ? g_verItems[i] : std::string("latest"); }
// The mod version a start will most likely use.
static std::string ExpectedMod() {
    std::string pin = PinnedChoice();
    if (pin != "latest" && g_exe.canPin) return pin;
    std::string best = g_exe.payloadMod; auto inst = InstalledMods();
    if (!inst.empty() && VerNewer(inst[0], best)) best = inst[0];
    for (auto& r : g_rels) if (!r.pre) { if (VerNewer(r.ver, best)) best = r.ver; break; }   // the launcher will fetch it at start
    return best;
}
static void UpdateInfo() {
    std::string inst; for (auto& v : InstalledMods()) inst += (inst.empty() ? "" : ", ") + v;
    ws t = g_exe.exists
        ? W(Fmt("CoD2Online.exe: %s\nlauncher %s, mod in de exe %s, gedownloade mods: %s", A(g_gameExe).c_str(), g_exe.launcherVer.empty() ? "?" : g_exe.launcherVer.c_str(),
                g_exe.payloadMod.empty() ? "?" : g_exe.payloadMod.c_str(), inst.empty() ? "geen" : inst.c_str()))
        : W("CoD2Online.exe niet gevonden: " + A(g_gameExe) + "\nKies hem met 'Andere exe...'.");
    SetWindowTextW(H(IDC_INFO), t.c_str());
    EnableWindow(H(IDC_PLAY), g_exe.exists && !g_clientRunning);
    EnableWindow(H(IDC_JOIN), g_exe.exists && !g_clientRunning); EnableWindow(H(IDC_IPJOIN), g_exe.exists && !g_clientRunning);
    EnableWindow(H(IDC_H_START), g_exe.exists);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}
static void ShowNotes() {
    std::string pin = PinnedChoice(), t;
    const Release* r = nullptr;
    if (pin == "latest") {
        for (auto& x : g_rels) if (!x.pre) { r = &x; break; }
        t = "Je speelt altijd de nieuwste versie: CoD2Online.exe werkt de mod bij elke start bij.\r\n";
        if (r) t += "Nieuwste release: " + r->ver + " (" + r->date + ")\r\n\r\n";
    } else {
        for (auto& x : g_rels) if (x.ver == pin) r = &x;
        t = "Vastgezet op " + pin + ": er wordt niet automatisch bijgewerkt zolang deze keuze staat.\r\n";
        if (!g_exe.canPin) t += "LET OP: deze CoD2Online.exe (launcher " + (g_exe.launcherVer.empty() ? std::string("?") : g_exe.launcherVer) + ") kan nog geen versie vastzetten; "
                                "daarvoor is launcher 0.2.0 nodig. Tot dan speel je de nieuwste.\r\n";
        t += "\r\n";
    }
    if (!g_relsLoaded) t += "Releases worden opgehaald...";
    else if (r) { std::string n = r->notes; std::string o; for (char c : n) { if (c == '\n') o += "\r\n"; else if (c != '\r') o += c; } t += "Wat is er nieuw in " + r->ver + ":\r\n" + o; }
    SetWindowTextW(H(IDC_NOTES), W(t).c_str());
}
static void FillVersions() {
    HWND c = H(IDC_VER); ComboBox_ResetContent(c); g_verItems.clear();
    ComboBox_AddString(c, L"Nieuwste versie (automatisch bijwerken)"); g_verItems.push_back("latest");
    auto inst = InstalledMods();
    for (auto& r : g_rels) {
        if (!g_exe.payloadMod.empty() && VerNewer(g_exe.payloadMod, r.ver)) continue;   // older than the exe's own mod: cannot be used
        std::string t = r.ver + "   (" + r.date + ")";
        if (r.ver == g_exe.payloadMod) t += "   zit in de exe";
        else if (std::find(inst.begin(), inst.end(), r.ver) != inst.end()) t += "   gedownload";
        if (r.pre) t += "   test-release";
        ComboBox_AddString(c, W(t).c_str()); g_verItems.push_back(r.ver);
    }
    std::string want = A(IniGet(L"mod_version", L"latest")); int sel = 0;
    for (size_t i = 0; i < g_verItems.size(); i++) if (g_verItems[i] == want) sel = (int)i;
    if (want != "latest" && sel == 0 && !g_relsLoaded) {   // feed not loaded (offline): keep the pinned choice visible
        ComboBox_AddString(c, W(want + "   (vastgezet)").c_str()); g_verItems.push_back(want); sel = (int)g_verItems.size() - 1;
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
struct Launch { std::string kind; std::vector<ws> args; bool client = true; };
struct SessionDone { ws dir; DWORD code; bool client; bool started; std::string kind; };

static std::vector<ws> SplitArgs(const ws& s) {
    std::vector<ws> r; if (s.empty()) return r; int n = 0;
    LPWSTR* v = CommandLineToArgvW((L"x " + s).c_str(), &n); for (int i = 1; v && i < n; i++) r.push_back(v[i]);
    if (v) LocalFree(v); return r;
}
// Launcher flags + game arguments that every start shares.
static std::vector<ws> BaseArgs(bool debug) {
    std::vector<ws> a; std::string pin = PinnedChoice();
    if (pin != "latest" && g_exe.canPin) { a.push_back(L"--mod-version"); a.push_back(W(pin)); }
    int m = ComboBox_GetCurSel(H(IDC_MODE)); if (m == 1) a.push_back(L"--steam"); else if (m == 2) a.push_back(L"--lan");
    if (debug) { a.push_back(L"+set"); a.push_back(L"logfile"); a.push_back(L"2"); }
    for (auto& x : SplitArgs(GetText(IDC_EXTRA))) a.push_back(x);
    return a;
}
static void SteamOff();
static void RefreshSessions();

static bool StartSession(const Launch& L) {
    if (!FileExists(g_gameExe)) { Status(L"CoD2Online.exe niet gevonden."); return false; }
    if (L.client && g_clientRunning) { Status(L"Het spel draait al."); return false; }
    SteamOff();   // the game itself runs the Steam layer; the prelauncher lets go of Spacewar first
    const char* modes[] = {"auto", "steam", "lan"}; int m = ComboBox_GetCurSel(H(IDC_MODE));
    SessionStart st; st.kind = L.kind; st.args = L.args; st.debug = Checked(IDC_DEBUG); st.mode = modes[m < 0 || m > 2 ? 0 : m];
    st.pin = PinnedChoice(); st.expectedMod = ExpectedMod(); st.gameExe = g_gameExe; st.exe = g_exe;
    SessionProc sp; DWORD err = 0;
    if (!BeginSession(st, sp, err)) { Status(Fmt("Kon CoD2Online.exe niet starten (fout %lu).", err)); RefreshSessions(); return false; }
    if (L.client) g_clientRunning++; else g_serverRunning++;
    std::thread([sp, L] {
        DWORD code = FinishSession(sp);
        PostMessageW(g_hwnd, WM_APP_SESSION_DONE, 0, (LPARAM)new SessionDone{sp.dir, code, L.client, true, L.kind});
    }).detach();
    PruneSessions(30); RefreshSessions(); UpdateInfo();
    if (L.client) { Status(W("Spel gestart (" + L.kind + "). De logs komen in de map van deze sessie.")); ShowWindow(g_hwnd, SW_MINIMIZE); }
    else Status(W("Server gestart (" + L.kind + ")."));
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
    if (!SteamRunningLoggedIn()) { why = "Steam draait niet of je bent niet ingelogd."; return false; }
    if (!SteamKnowsCod2()) { why = "Steam-lobby's zijn alleen voor wie CoD2 op Steam heeft. Gebruik LAN of Internet."; return false; }
    std::string dll = FindSteamApiDll(); if (dll.empty()) { why = "steam_api.dll nog niet gevonden: start CoD2 Online eerst een keer via 'Spelen'."; return false; }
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
static bool PassesFilter(const ServerInfo& s) {
    ws f = Lower(GetText(IDC_FILTER));
    if (Checked(IDC_HIDEEMPTY) && s.responded && s.players <= 0) return false;
    if (f.empty()) return true;
    ws hay = Lower(W(StripColors(s.name) + " " + s.map + " " + s.gametype + " " + s.addr + " " + s.persona));
    return hay.find(f) != ws::npos;
}
static int CmpServers(const ServerInfo& a, const ServerInfo& b, int col) {
    switch (col) {
    case 0: return (int)IsFav(a.addr) - (int)IsFav(b.addr);
    case 1: return _stricmp(StripColors(a.name).c_str(), StripColors(b.name).c_str());
    case 2: return _stricmp(a.map.c_str(), b.map.c_str());
    case 3: return _stricmp(a.gametype.c_str(), b.gametype.c_str());
    case 4: return a.players - b.players;
    case 5: { int x = a.ping < 0 ? 99999 : a.ping, y = b.ping < 0 ? 99999 : b.ping; return x - y; }
    default: return a.addr.compare(b.addr);
    }
}
static void AddRow(int idx) {
    const ServerInfo& s = g_servers[idx]; HWND lv = H(IDC_LIST);
    LVITEMW it = {}; it.mask = LVIF_TEXT | LVIF_PARAM; it.iItem = ListView_GetItemCount(lv); it.lParam = idx;
    ws c0 = ws(IsFav(s.addr) ? L"★" : L"") + (s.password ? L" PW" : L"") + (s.isFriend ? L" vriend" : L"");
    it.pszText = (LPWSTR)c0.c_str(); int row = ListView_InsertItem(lv, &it);
    ws name = W(StripColors(s.name.empty() ? s.addr : s.name)); if (!s.responded && s.source == kSrcFav) name += L"  (geen antwoord)";
    if (s.source == kSrcSteam && !s.persona.empty()) name += L"  [" + W(s.persona) + L"]";
    ws cols[] = {name, W(s.map), W(s.gametype + (s.source == kSrcSteam && !s.version.empty() ? " v" + s.version : "")),
                 s.players >= 0 ? W(Fmt("%d/%d", s.players, s.maxPlayers)) : ws(L"-"), s.ping >= 0 ? std::to_wstring(s.ping) : ws(L"-"),
                 W(s.addr.empty() ? std::string("Steam-relay") : s.addr)};
    for (int c = 0; c < 6; c++) ListView_SetItemText(lv, row, c + 1, (LPWSTR)cols[c].c_str());
}
static void RebuildList() {
    HWND lv = H(IDC_LIST); SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv);
    g_view.clear(); for (int i = 0; i < (int)g_servers.size(); i++) if (PassesFilter(g_servers[i])) g_view.push_back(i);
    std::stable_sort(g_view.begin(), g_view.end(), [](int a, int b) { int c = CmpServers(g_servers[a], g_servers[b], g_sortCol); return g_sortDesc ? c > 0 : c < 0; });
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
    int src = ComboBox_GetCurSel(H(IDC_SRC)); if (src < 0) src = 0;
    g_cancelQuery = true; g_gen++; g_servers.clear(); g_favs = LoadFavorites(); g_cancelQuery = false;
    if (src == kSrcSteam) {
        std::string why; RebuildList();
        if (!SteamOn(why)) { Status(why); return; }
        cod2steam_browse_refresh(); g_steamBrowsing = true; g_refreshing = true; Status(L"Steam-lobby's zoeken..."); return;
    }
    std::vector<sockaddr_in> fav;
    if (src == kSrcFav) for (auto& f : g_favs) { ServerInfo s; s.addr = f.addr; s.name = f.name; s.source = kSrcFav; g_servers.push_back(s); }
    RebuildList(); g_refreshing = true;
    std::vector<std::string> favAddrs; for (auto& f : g_favs) favAddrs.push_back(f.addr);
    std::string masters = A(IniGet(L"master_servers", W(kDefaultMasters)));
    int gen = g_gen;
    Status(src == kSrcFav ? L"Favorieten bevragen..." : src == kSrcLan ? L"LAN doorzoeken..." : L"Serverlijst ophalen bij de masterserver...");
    std::thread([src, gen, favAddrs, masters] {
        QueryCtx ctx{gen}; std::string err;
        if (src == kSrcFav) { std::vector<sockaddr_in> t; for (auto& a : favAddrs) { sockaddr_in x; if (ParseAddr(a, x)) t.push_back(x); } QueryInfo(t, false, kSrcFav, 1500, g_cancelQuery, SinkServer, &ctx); }
        else if (src == kSrcLan) QueryInfo({}, true, kSrcLan, 1500, g_cancelQuery, SinkServer, &ctx);
        else { auto t = MasterList(masters, g_cancelQuery, err); if (!t.empty()) QueryInfo(t, false, kSrcInternet, 2000, g_cancelQuery, SinkServer, &ctx); }
        PostMessageW(g_hwnd, WM_APP_SERVERS_DONE, gen, (LPARAM)new std::string(err));
    }).detach();
}
static void SteamListReady() {
    g_steamBrowsing = false; g_refreshing = false;
    if (cod2steam_browse_state() == COD2STEAM_BROWSE_FAILED) { Status(std::string("Steam: zoeken mislukt (") + cod2steam_status() + ")"); return; }
    int n = cod2steam_browse_count();
    for (int i = 0; i < n; i++) {
        cod2steam_lobby_entry e; if (!cod2steam_browse_get(i, &e)) continue;
        ServerInfo s; s.source = kSrcSteam; s.lobby = e.lobby; s.name = e.hostname; s.map = e.map; s.gametype = e.gametype; s.version = e.version;
        s.persona = e.host_persona; s.addr = e.direct_addr; s.players = e.players; s.maxPlayers = e.max_players; s.password = e.password != 0;
        s.ping = e.ping_ms; s.responded = true; s.isFriend = e.friend_lobby != 0; g_servers.push_back(s);
    }
    RebuildList(); Status(Fmt("%d Steam-lobby's gevonden.", n));
}

// ------------------------------------------------------------------ actions
static void Play() { Launch l; l.kind = "spelen"; l.args = BaseArgs(Checked(IDC_DEBUG)); StartSession(l); }
static void JoinAddr(const std::string& addr, const ws& pw, const std::string& kind) {
    Launch l; l.kind = kind; l.args = BaseArgs(Checked(IDC_DEBUG));
    ws p = EngineSafe(pw); if (!p.empty()) { l.args.push_back(L"+set"); l.args.push_back(L"password"); l.args.push_back(p); }
    l.args.push_back(L"+connect"); l.args.push_back(W(addr)); StartSession(l);
}
static void JoinSelected() {
    int i = SelectedServer(); if (i < 0) { Status(L"Kies eerst een server in de lijst."); return; }
    const ServerInfo s = g_servers[i];
    if (s.source == kSrcSteam) {
        Launch l; l.kind = "joinen steam-lobby"; l.args = BaseArgs(Checked(IDC_DEBUG));
        ws pw = EngineSafe(GetText(IDC_PASS)); if (!pw.empty()) { l.args.push_back(L"+set"); l.args.push_back(L"password"); l.args.push_back(pw); }
        l.args.push_back(L"+connect_lobby"); l.args.push_back(std::to_wstring(s.lobby)); StartSession(l); return;
    }
    if (s.password && GetText(IDC_PASS).empty()) { Status(L"Deze server heeft een wachtwoord: vul het in en klik opnieuw op Joinen."); SetFocus(H(IDC_PASS)); return; }
    JoinAddr(s.addr, GetText(IDC_PASS), "joinen " + s.addr);
}
static void ToggleFav(const std::string& addr, const std::string& name) {
    if (addr.empty()) { Status(L"Steam-lobby's via de relay hebben geen vast adres; die kun je niet als favoriet bewaren."); return; }
    g_favs = LoadFavorites(); bool had = false;
    for (size_t i = 0; i < g_favs.size(); i++) if (g_favs[i].addr == addr) { g_favs.erase(g_favs.begin() + i); had = true; break; }
    if (!had) g_favs.push_back({addr, StripColors(name.empty() ? addr : name)});
    SaveFavorites(g_favs);
    Status(W((had ? "Verwijderd uit favorieten: " : "Toegevoegd aan favorieten: ") + addr));
    if (ComboBox_GetCurSel(H(IDC_SRC)) == kSrcFav) RefreshServers(); else RebuildList();
}
static void StartHost() {
    ws name = EngineSafe(GetText(IDC_H_NAME)), map = EngineSafe(GetText(IDC_H_MAP)), pw = EngineSafe(GetText(IDC_H_PW));
    int gti = ComboBox_GetCurSel(H(IDC_H_GT)); static const wchar_t* gts[] = {L"tdm", L"dm", L"sd", L"ctf", L"hq"};
    int maxp = _wtoi(GetText(IDC_H_MAX).c_str()), port = _wtoi(GetText(IDC_H_PORT).c_str());
    if (map.empty() || map.find(L' ') != ws::npos) { Status(L"Kies een map."); return; }
    if (maxp < 2 || maxp > 64) { Status(L"Max spelers: 2 tot 64."); return; }
    if (port < 1024 || port > 65535) { Status(L"Poort: 1024 tot 65535 (standaard 28960)."); return; }
    bool dedi = Checked(IDC_H_DEDI), steam = Checked(IDC_H_STEAM), friends = Checked(IDC_H_FRIENDS);
    IniSet(L"host_name", name); IniSet(L"host_map", map); IniSet(L"host_gt", std::to_wstring(gti)); IniSet(L"host_max", std::to_wstring(maxp));
    IniSet(L"host_port", std::to_wstring(port)); IniSet(L"host_dedicated", dedi ? L"1" : L"0"); IniSet(L"host_steam", steam ? L"1" : L"0"); IniSet(L"host_friends", friends ? L"1" : L"0");
    IniSet(L"host_selfjoin", Checked(IDC_H_SELFJOIN) ? L"1" : L"0");
    Launch l; l.kind = dedi ? "dedicated server" : "hosten"; l.client = !dedi; l.args = BaseArgs(Checked(IDC_DEBUG));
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
    if (dedi && Checked(IDC_H_SELFJOIN)) { g_selfJoinAddr = Fmt("127.0.0.1:%d", port); SetTimer(g_hwnd, TIMER_SELFJOIN, 6000, nullptr); Status(L"Dedicated server start; over een paar seconden join je zelf."); }
}
static void RefreshSessions() {
    g_sessions = ListSessions(); HWND lv = H(IDC_SESS); if (!lv) return;
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < g_sessions.size(); i++) {
        auto& s = g_sessions[i]; LVITEMW it = {}; it.mask = LVIF_TEXT | LVIF_PARAM; it.iItem = (int)i; it.lParam = (LPARAM)i;
        ws c0 = W(s.start.empty() ? A(s.id) : s.start); it.pszText = (LPWSTR)c0.c_str(); int row = ListView_InsertItem(lv, &it);
        ws cols[] = {W(s.kind), W(s.mod), W(ExitText(s.exitCode, s.ended)), s.sent ? ws(L"verstuurd") : ws()};
        for (int c = 0; c < 4; c++) ListView_SetItemText(lv, row, c + 1, (LPWSTR)cols[c].c_str());
    }
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
}
static int SelectedSession() {
    HWND lv = H(IDC_SESS); int r = ListView_GetNextItem(lv, -1, LVNI_SELECTED); if (r < 0) return g_sessions.empty() ? -1 : 0;
    LVITEMW it = {}; it.mask = LVIF_PARAM; it.iItem = r; ListView_GetItem(lv, &it); return (int)it.lParam;
}
static void SendSelected() {
    if (g_sending) return;
    int i = SelectedSession(); if (i < 0 || i >= (int)g_sessions.size()) { Status(L"Er zijn nog geen sessies met logs."); return; }
    if (!g_sessions[i].ended) { Status(L"Deze sessie loopt nog; stuur de logs als het spel is afgesloten."); return; }
    if (WebhookUrl().empty()) { Status(L"Er is geen Discord-webhook ingebouwd in deze prelauncher."); return; }
    std::string name = A(GetText(IDC_NAME)), comment = A(GetText(IDC_COMMENT)); IniSet(L"name", W(name));
    g_sending = true; EnableWindow(H(IDC_SEND), FALSE); Status(L"Logs worden naar Discord gestuurd...");
    SessionInfo s = g_sessions[i];
    std::thread([s, name, comment] { PostMessageW(g_hwnd, WM_APP_SENT, 0, (LPARAM)new SendResult(SendSession(s, name, comment))); }).detach();
}
static void SelectTab(int t) {
    TabCtrl_SetCurSel(g_tab, t);
    for (int p = 0; p < 4; p++) for (HWND h : g_page[p]) ShowWindow(h, p == t ? SW_SHOW : SW_HIDE);
    if (t == 3) RefreshSessions();
    if (t == 1 && g_servers.empty() && !g_refreshing) RefreshServers();
}
static void SetGameExe(const ws& p) {
    g_gameExe = p; g_exe = ReadGameExe(p); IniSet(L"game_exe", p);
    if (HICON big = nullptr, small = nullptr; ExtractIconExW(p.c_str(), 0, &big, &small, 1) > 0) {
        if (big) SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
        if (small) SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small);
    }
    FillVersions(); UpdateInfo();
}

// ------------------------------------------------------------------ building the window
static int g_curPage = 0;
static HWND Ctl(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | style, S(x), S(y), S(w), S(h), g_hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE); g_page[g_curPage].push_back(c); return c;
}
static HWND Label(const wchar_t* t, int x, int y, int w, int h = 20) { return Ctl(L"STATIC", t, SS_LEFT, x, y, w, h, -1); }
static HWND Check(const wchar_t* t, int x, int y, int w, int id, bool on) { HWND c = Ctl(L"BUTTON", t, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 22, id); Button_SetCheck(c, on ? BST_CHECKED : BST_UNCHECKED); return c; }
static void Columns(HWND lv, const std::vector<std::pair<const wchar_t*, int>>& cols) {
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (size_t i = 0; i < cols.size(); i++) { LVCOLUMNW c = {}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.pszText = (LPWSTR)cols[i].first; c.cx = S(cols[i].second); ListView_InsertColumn(lv, (int)i, &c); }
}
static void BuildUi() {
    g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, S(12), S(72), S(696), S(446), g_hwnd, (HMENU)IDC_TAB, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_tab, WM_SETFONT, (WPARAM)g_font, TRUE);
    const wchar_t* names[] = {L"Spelen", L"Servers", L"Hosten", L"Debuglogs"};
    for (int i = 0; i < 4; i++) { TCITEMW t = {}; t.mask = TCIF_TEXT; t.pszText = (LPWSTR)names[i]; TabCtrl_InsertItem(g_tab, i, &t); }
    g_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS, S(14), S(526), S(520), S(20), g_hwnd, (HMENU)IDC_STATUS, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font, TRUE);

    // --- Spelen
    g_curPage = 0;
    Label(L"Modversie:", 26, 114, 100);
    Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 130, 110, 400, 300, IDC_VER);
    Ctl(L"BUTTON", L"Opnieuw ophalen", BS_PUSHBUTTON | WS_TABSTOP, 540, 109, 150, 26, IDC_VERREFRESH);
    Ctl(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER, 26, 144, 664, 140, IDC_NOTES);
    Label(L"Speelmodus:", 26, 298, 100);
    HWND mode = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 130, 294, 260, 200, IDC_MODE);
    ComboBox_AddString(mode, L"Automatisch (Steam als het kan)"); ComboBox_AddString(mode, L"Steam"); ComboBox_AddString(mode, L"LAN / IP (eigen CD-key)");
    ComboBox_SetCurSel(mode, std::min(2, std::max(0, _wtoi(IniGet(L"mode", L"0").c_str()))));
    Check(L"Debuglogs aanmaken (aanbevolen; nodig om logs naar Discord te sturen)", 26, 326, 600, IDC_DEBUG, IniGet(L"debug", L"1") == L"1");
    Label(L"Extra opties:", 26, 360, 100);
    Ctl(L"EDIT", IniGet(L"extra_args", L"").c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 130, 356, 400, 24, IDC_EXTRA);
    Ctl(L"STATIC", L"", SS_LEFT, 26, 392, 504, 54, IDC_INFO);
    Ctl(L"BUTTON", L"Andere exe...", BS_PUSHBUTTON | WS_TABSTOP, 540, 355, 150, 26, IDC_BROWSE);
    HWND play = Ctl(L"BUTTON", L"SPELEN", BS_DEFPUSHBUTTON | WS_TABSTOP, 540, 452, 150, 54, IDC_PLAY);
    SendMessageW(play, WM_SETFONT, (WPARAM)g_fontBig, TRUE);

    // --- Servers
    g_curPage = 1;
    HWND src = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 26, 110, 170, 200, IDC_SRC);
    ComboBox_AddString(src, L"Favorieten"); ComboBox_AddString(src, L"Internet"); ComboBox_AddString(src, L"LAN"); ComboBox_AddString(src, L"Steam-lobby's");
    ComboBox_SetCurSel(src, std::min(3, std::max(0, _wtoi(IniGet(L"server_source", L"0").c_str()))));
    Ctl(L"BUTTON", L"Vernieuwen", BS_PUSHBUTTON | WS_TABSTOP, 204, 109, 100, 26, IDC_REFRESH);
    Label(L"Zoeken:", 318, 114, 56);
    Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 376, 110, 170, 24, IDC_FILTER);
    Check(L"Lege verbergen", 556, 111, 134, IDC_HIDEEMPTY, IniGet(L"hide_empty", L"0") == L"1");
    HWND lv = Ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, 26, 142, 664, 290, IDC_LIST);
    Columns(lv, {{L"", 64}, {L"Naam", 230}, {L"Map", 100}, {L"Type", 70}, {L"Spelers", 56}, {L"Ping", 44}, {L"Adres", 120}});
    Label(L"Wachtwoord:", 26, 446, 84);
    Ctl(L"EDIT", L"", ES_AUTOHSCROLL | ES_PASSWORD | WS_BORDER | WS_TABSTOP, 112, 442, 150, 24, IDC_PASS);
    Ctl(L"BUTTON", L"Joinen", BS_PUSHBUTTON | WS_TABSTOP, 272, 441, 100, 26, IDC_JOIN);
    Ctl(L"BUTTON", L"★ Favoriet aan/uit", BS_PUSHBUTTON | WS_TABSTOP, 380, 441, 150, 26, IDC_FAV);
    Label(L"Direct IP:", 26, 480, 84);
    Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 112, 476, 150, 24, IDC_IP);
    Ctl(L"BUTTON", L"Verbinden", BS_PUSHBUTTON | WS_TABSTOP, 272, 475, 100, 26, IDC_IPJOIN);
    Ctl(L"BUTTON", L"Als favoriet", BS_PUSHBUTTON | WS_TABSTOP, 380, 475, 150, 26, IDC_IPFAV);

    // --- Hosten
    g_curPage = 2;
    int y = 112;
    Label(L"Servernaam:", 26, y + 4, 110); Ctl(L"EDIT", IniGet(L"host_name", L"CoD2 Online server").c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 150, y, 300, 24, IDC_H_NAME); y += 34;
    Label(L"Map:", 26, y + 4, 110);
    HWND map = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, 150, y, 220, 300, IDC_H_MAP);
    for (auto m : {L"mp_breakout", L"mp_brecourt", L"mp_burgundy", L"mp_carentan", L"mp_dawnville", L"mp_decoy", L"mp_downtown", L"mp_farmhouse", L"mp_harbor",
                   L"mp_leningrad", L"mp_matmata", L"mp_railyard", L"mp_rhine", L"mp_toujane", L"mp_trainstation"}) ComboBox_AddString(map, m);
    SetWindowTextW(map, IniGet(L"host_map", L"mp_toujane").c_str()); y += 34;
    Label(L"Speltype:", 26, y + 4, 110);
    HWND gt = Ctl(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, 150, y, 220, 200, IDC_H_GT);
    for (auto g : {L"tdm - Team Deathmatch", L"dm - Deathmatch", L"sd - Search & Destroy", L"ctf - Capture the Flag", L"hq - Headquarters"}) ComboBox_AddString(gt, g);
    ComboBox_SetCurSel(gt, std::min(4, std::max(0, _wtoi(IniGet(L"host_gt", L"0").c_str())))); y += 34;
    Label(L"Max spelers:", 26, y + 4, 110); Ctl(L"EDIT", IniGet(L"host_max", L"16").c_str(), ES_NUMBER | WS_BORDER | WS_TABSTOP, 150, y, 60, 24, IDC_H_MAX);
    Label(L"Poort:", 236, y + 4, 50); Ctl(L"EDIT", IniGet(L"host_port", L"28960").c_str(), ES_NUMBER | WS_BORDER | WS_TABSTOP, 290, y, 80, 24, IDC_H_PORT); y += 34;
    Label(L"Wachtwoord:", 26, y + 4, 110); Ctl(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 150, y, 220, 24, IDC_H_PW);
    Label(L"(leeg = open server)", 380, y + 4, 200); y += 40;
    Check(L"Adverteren als Steam-lobby (vrienden joinen via Steam, ook zonder port forwarding)", 26, y, 660, IDC_H_STEAM, IniGet(L"host_steam", L"1") == L"1"); y += 26;
    Check(L"Alleen Steam-vrienden (anders ziet iedereen de lobby)", 46, y, 640, IDC_H_FRIENDS, IniGet(L"host_friends", L"1") == L"1"); y += 30;
    Check(L"Dedicated server (apart serverproces, zonder spel)", 26, y, 660, IDC_H_DEDI, IniGet(L"host_dedicated", L"0") == L"1"); y += 26;
    Check(L"Daarna zelf joinen", 46, y, 640, IDC_H_SELFJOIN, IniGet(L"host_selfjoin", L"1") == L"1"); y += 30;
    Ctl(L"STATIC", L"Zonder dedicated start het spel met jou als host. Steam-lobby's zijn alleen voor wie CoD2 op Steam heeft; in LAN-modus "
                   L"is je server alleen via LAN of je IP-adres te vinden (poort UDP open zetten).", SS_LEFT, 26, y, 500, 60, -1);
    HWND hs = Ctl(L"BUTTON", L"SERVER STARTEN", BS_PUSHBUTTON | WS_TABSTOP, 540, 452, 150, 54, IDC_H_START);
    SendMessageW(hs, WM_SETFONT, (WPARAM)g_fontBig, TRUE);

    // --- Debuglogs
    g_curPage = 3;
    HWND sl = Ctl(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, 26, 110, 664, 210, IDC_SESS);
    Columns(sl, {{L"Start", 130}, {L"Soort", 140}, {L"Mod", 56}, {L"Resultaat", 240}, {L"Discord", 74}});
    Label(L"Wat ging er mis? (komt bij de logs in Discord)", 26, 330, 500);
    Ctl(L"EDIT", L"", ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 26, 350, 664, 64, IDC_COMMENT);
    Label(L"Je naam:", 26, 428, 70);
    Ctl(L"EDIT", IniGet(L"name", EnvVar(L"USERNAME")).c_str(), ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 100, 424, 180, 24, IDC_NAME);
    Check(L"Na een crash vragen of de logs naar Discord mogen", 296, 425, 394, IDC_ASKCRASH, IniGet(L"ask_after_crash", L"1") == L"1");
    Ctl(L"BUTTON", L"Logmap openen", BS_PUSHBUTTON | WS_TABSTOP, 26, 470, 150, 30, IDC_OPENDIR);
    HWND send = Ctl(L"BUTTON", L"Naar Discord sturen", BS_PUSHBUTTON | WS_TABSTOP, 490, 462, 200, 44, IDC_SEND);
    SendMessageW(send, WM_SETFONT, (WPARAM)g_fontBig, TRUE);

    SetWindowPos(g_tab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
}
static void SaveSettings() {
    IniSet(L"mode", std::to_wstring(ComboBox_GetCurSel(H(IDC_MODE)))); IniSet(L"debug", Checked(IDC_DEBUG) ? L"1" : L"0");
    IniSet(L"extra_args", GetText(IDC_EXTRA)); IniSet(L"mod_version", W(PinnedChoice()));
    IniSet(L"server_source", std::to_wstring(ComboBox_GetCurSel(H(IDC_SRC)))); IniSet(L"hide_empty", Checked(IDC_HIDEEMPTY) ? L"1" : L"0");
    IniSet(L"name", GetText(IDC_NAME)); IniSet(L"ask_after_crash", Checked(IDC_ASKCRASH) ? L"1" : L"0");
}

// ------------------------------------------------------------------ window procedure
static HBRUSH g_pageBrush;
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w; HWND c = (HWND)l;
        if (c == g_status) { SetBkMode(dc, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_BTNFACE); }
        if (GetDlgCtrlID(c) == IDC_NOTES) { SetBkColor(dc, GetSysColor(COLOR_WINDOW)); return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
        SetBkMode(dc, TRANSPARENT); return (LRESULT)g_pageBrush; }
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT rc; GetClientRect(h, &rc);
        RECT band = {0, 0, rc.right, S(64)}; HBRUSH b = CreateSolidBrush(RGB(26, 27, 22)); FillRect(dc, &band, b); DeleteObject(b);
        SetBkMode(dc, TRANSPARENT);
        SelectObject(dc, g_fontTitle); SetTextColor(dc, RGB(196, 190, 150)); TextOutW(dc, S(20), S(10), L"CoD2 ONLINE", 11);
        SelectObject(dc, g_font); SetTextColor(dc, RGB(150, 148, 128)); TextOutW(dc, S(22), S(42), L"prelauncher", 11);
        ws v = ws(L"prelauncher ") + PRELAUNCHER_VERSION_W + L"  |  launcher " + W(g_exe.launcherVer.empty() ? "?" : g_exe.launcherVer) + L"  |  mod " + W(ExpectedMod().empty() ? "?" : ExpectedMod());
        SelectObject(dc, g_fontSmall); SetTextColor(dc, RGB(120, 120, 120)); SIZE sz; GetTextExtentPoint32W(dc, v.c_str(), (int)v.size(), &sz);
        RECT foot = {S(540), S(524), rc.right, rc.bottom}; FillRect(dc, &foot, GetSysColorBrush(COLOR_BTNFACE));
        TextOutW(dc, rc.right - S(14) - sz.cx, S(529), v.c_str(), (int)v.size());
        EndPaint(h, &ps); return 0; }
    case WM_NOTIFY: {
        NMHDR* n = (NMHDR*)l;
        if (n->idFrom == IDC_TAB && n->code == TCN_SELCHANGE) SelectTab(TabCtrl_GetCurSel(g_tab));
        else if (n->idFrom == IDC_LIST && n->code == NM_DBLCLK) JoinSelected();
        else if (n->idFrom == IDC_LIST && n->code == LVN_COLUMNCLICK) { int c = ((NMLISTVIEW*)l)->iSubItem; if (c == g_sortCol) g_sortDesc = !g_sortDesc; else { g_sortCol = c; g_sortDesc = c == 0 || c == 4; } RebuildList(); }
        else if (n->idFrom == IDC_SESS && n->code == NM_DBLCLK) { int i = SelectedSession(); if (i >= 0) ShellExecuteW(h, L"open", g_sessions[i].dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
        return 0; }
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        switch (id) {
        case IDC_PLAY: SaveSettings(); Play(); break;
        case IDC_VER: if (code == CBN_SELCHANGE) { ShowNotes(); IniSet(L"mod_version", W(PinnedChoice())); InvalidateRect(h, nullptr, FALSE); } break;
        case IDC_VERREFRESH: g_relsLoaded = false; ShowNotes(); std::thread(FeedThread).detach(); break;
        case IDC_BROWSE: {
            wchar_t f[MAX_PATH * 2] = {}; wcsncpy_s(f, g_gameExe.c_str(), _TRUNCATE);
            OPENFILENAMEW of = {sizeof of}; of.hwndOwner = h; of.lpstrFilter = L"CoD2Online.exe\0CoD2Online*.exe\0Programma's\0*.exe\0"; of.lpstrFile = f; of.nMaxFile = MAX_PATH * 2;
            of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&of)) SetGameExe(f);
            break; }
        case IDC_SRC: if (code == CBN_SELCHANGE) { IniSet(L"server_source", std::to_wstring(ComboBox_GetCurSel(H(IDC_SRC)))); RefreshServers(); } break;
        case IDC_REFRESH: RefreshServers(); break;
        case IDC_FILTER: if (code == EN_CHANGE) RebuildList(); break;
        case IDC_HIDEEMPTY: RebuildList(); break;
        case IDC_JOIN: SaveSettings(); JoinSelected(); break;
        case IDC_FAV: { int i = SelectedServer(); if (i < 0) Status(L"Kies eerst een server in de lijst."); else ToggleFav(g_servers[i].addr, g_servers[i].name); break; }
        case IDC_IPJOIN: case IDC_IPFAV: {
            std::string a = NormalizeAddr(A(GetText(IDC_IP)));
            if (a.empty()) { Status(L"Onbekend adres. Voorbeeld: 1.2.3.4:28960 of server.nl:28960"); break; }
            if (id == IDC_IPFAV) ToggleFav(a, a); else { SaveSettings(); JoinAddr(a, GetText(IDC_PASS), "joinen " + a); }
            break; }
        case IDC_H_START: SaveSettings(); StartHost(); break;
        case IDC_SEND: SaveSettings(); SendSelected(); break;
        case IDC_OPENDIR: { int i = SelectedSession(); ShellExecuteW(h, L"open", (i >= 0 && GetFocus() == H(IDC_SESS)) ? g_sessions[i].dir.c_str() : g_logsDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break; }
        }
        return 0; }
    case WM_TIMER:
        if (w == TIMER_STEAM && g_steamOn) {
            cod2steam_run_frame(); cod2steam_event ev; while (cod2steam_poll_event(&ev)) {}
            if (g_steamBrowsing) { int st = cod2steam_browse_state(); if (st == COD2STEAM_BROWSE_READY || st == COD2STEAM_BROWSE_FAILED) SteamListReady(); }
        } else if (w == TIMER_SELFJOIN) { KillTimer(h, TIMER_SELFJOIN); if (!g_selfJoinAddr.empty()) JoinAddr(g_selfJoinAddr, GetText(IDC_H_PW), "joinen eigen server"); g_selfJoinAddr.clear(); }
        return 0;
    case WM_APP_RELEASES:
        if (w) { g_rels = std::move(*(std::vector<Release>*)l); delete (std::vector<Release>*)l; g_relsLoaded = true; FillVersions(); UpdateInfo(); Status(Fmt("%zu releases gevonden.", g_rels.size())); }
        else { std::string* e = (std::string*)l; g_relsLoaded = true; Status("Versies ophalen mislukt: " + *e + ". Spelen kan gewoon."); delete e; ShowNotes(); }
        return 0;
    case WM_APP_SELFUPDATED: {
        std::string* v = (std::string*)l; g_pendingSelfUpdate = *v; delete v;
        if (!g_clientRunning && !g_serverRunning && !g_sending) {
            ws exe; std::string ver;
            if (NewestInstalledPrelauncher(exe, ver) && Lower(exe) != Lower(g_selfPath)) { Status(W("Prelauncher " + ver + " gedownload, herstarten...")); SaveSettings(); if (HandOver(exe, g_myArgs)) { g_quitting = true; DestroyWindow(h); } }
        } else Status(W("Prelauncher " + g_pendingSelfUpdate + " staat klaar voor de volgende start."));
        return 0; }
    case WM_APP_SESSION_DONE: {
        SessionDone* d = (SessionDone*)l;
        if (d->client) g_clientRunning = std::max(0, g_clientRunning - 1); else g_serverRunning = std::max(0, g_serverRunning - 1);
        RefreshSessions(); UpdateInfo();
        if (d->client) { ShowWindow(h, SW_RESTORE); FlashWindow(h, TRUE); }
        std::string res = ExitText(d->code, true);
        Status(W("Sessie afgelopen (" + d->kind + "): " + res + "."));
        bool problem = d->code != 0 && d->code != 3;
        if (problem && Checked(IDC_ASKCRASH)) {
            SelectTab(3);
            for (size_t i = 0; i < g_sessions.size(); i++) if (Lower(g_sessions[i].dir) == Lower(d->dir)) {
                ListView_SetItemState(H(IDC_SESS), (int)i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(H(IDC_SESS), (int)i, FALSE);
            }
            ws q = W("Het spel is gestopt: " + res + ".\n\nDe debuglogs van deze sessie naar Discord sturen?\n"
                     "(Kies Nee als je eerst wilt beschrijven wat er gebeurde; daarna klik je op 'Naar Discord sturen'.)");
            if (MessageBoxW(h, q.c_str(), L"CoD2 Online", MB_YESNO | MB_ICONQUESTION) == IDYES) SendSelected();
            else SetFocus(H(IDC_COMMENT));
        }
        delete d; return 0; }
    case WM_APP_SERVER: {
        ServerInfo* s = (ServerInfo*)l;
        if ((int)w == g_gen) {
            if (s->source == kSrcFav) {
                for (auto& x : g_servers) if (x.addr == s->addr) { std::string keep = x.name; x = *s; if (x.name.empty()) x.name = keep; }
            } else g_servers.push_back(*s);
            if (g_servers.size() % 50 == 0 || s->source != kSrcInternet) RebuildList();
        }
        delete s; return 0; }
    case WM_APP_SERVERS_DONE: {
        std::string* e = (std::string*)l;
        if ((int)w == g_gen) {
            g_refreshing = false; RebuildList(); int resp = 0; for (auto& x : g_servers) if (x.responded) resp++;
            Status(e->empty() ? Fmt("%d server(s) gevonden.", resp) : "Serverlijst: " + *e + ".");
        }
        delete e; return 0; }
    case WM_APP_SENT: {
        SendResult* r = (SendResult*)l; g_sending = false; EnableWindow(H(IDC_SEND), TRUE); Status(r->msg);
        if (r->ok) SetWindowTextW(H(IDC_COMMENT), L"");
        RefreshSessions(); delete r; return 0; }
    case WM_CLOSE:
        if (g_clientRunning || g_serverRunning) {
            if (MessageBoxW(h, L"Het spel of een server draait nog. De prelauncher sluiten? (Het spel blijft draaien, maar de logs van deze sessie worden dan niet verzameld.)",
                            L"CoD2 Online", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
        }
        SaveSettings(); DestroyWindow(h); return 0;
    case WM_DESTROY: g_cancelQuery = true; SteamOff(); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ------------------------------------------------------------------ entry
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int show) {
    InitPaths(); RotateLog();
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

    HWND other = FindWindowW(L"CoD2OnlinePrelauncher", nullptr);
    if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); return 0; }
    // Hand over to a newer installed copy. A copy that was itself handed over (--origin) never hands over again (no loops).
    if (!g_noUpdate && !handedOver) { ws exe; std::string ver; if (NewestInstalledPrelauncher(exe, ver) && HandOver(exe, g_myArgs)) return 0; }

    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES}; InitCommonControlsEx(&icc);
    HDC sdc = GetDC(nullptr); g_dpi = GetDeviceCaps(sdc, LOGPIXELSY); ReleaseDC(nullptr, sdc);
    NONCLIENTMETRICSW ncm = {sizeof ncm}; SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW lf = ncm.lfMessageFont; lf.lfHeight = -S(15); lf.lfWeight = FW_BOLD; g_fontBig = CreateFontIndirectW(&lf);
    lf.lfHeight = -S(26); g_fontTitle = CreateFontIndirectW(&lf);
    lf = ncm.lfMessageFont; lf.lfHeight = -S(11); g_fontSmall = CreateFontIndirectW(&lf);
    g_pageBrush = GetSysColorBrush(COLOR_WINDOW);

    WNDCLASSW wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"CoD2OnlinePrelauncher";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE); RegisterClassW(&wc);
    RECT r = {0, 0, S(720), S(552)}; DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN; AdjustWindowRect(&r, style, FALSE);
    ws title = ws(L"CoD2 Online ") + PRELAUNCHER_VERSION_W;
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, hi, nullptr);
    BuildUi();
    ws exe = gameExeArg.empty() ? IniGet(L"game_exe", L"") : gameExeArg;
    if (exe.empty() || !FileExists(exe)) exe = g_originDir + L"\\CoD2Online.exe";
    if (!FileExists(exe) && FileExists(g_selfDir + L"\\CoD2Online.exe")) exe = g_selfDir + L"\\CoD2Online.exe";
    SetGameExe(exe);
    SelectTab(0);
    ShowWindow(g_hwnd, show == SW_HIDE ? SW_SHOWNORMAL : show); UpdateWindow(g_hwnd);
    if (!g_exe.exists) Status(L"CoD2Online.exe niet gevonden. Zet de prelauncher naast CoD2Online.exe of kies hem met 'Andere exe...'.");
    else Status(L"Klaar.");
    std::thread(FeedThread).detach();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { if (!IsDialogMessageW(g_hwnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); } }
    WSACleanup();
    return 0;
}
