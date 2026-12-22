// Steam integration: wires the Steam layer (src/steam, cod2steam.lib) into the game.
// See docs/STEAM.md for the design and docs/ARCHITECTURE.md for the engine addresses.
//
//  * Init after Com_Init (long after the Steam DRM start-up check of AppID 2630 passed).
//    cod2steam_init sets SteamAppId/SteamGameId=480 in THIS process only, right before
//    SteamAPI_InitFlat. Nothing is written to the game folder.
//  * Every frame: run callbacks, handle events (CONNECT -> "connect <addr>", password
//    prompt), keep the hosted lobby in sync with the local server, track the client
//    connection for rich presence.
//  * Server browser "Steam" tab (assets/patches/joinserver.menu.patch, applied to the stock menu by the launcher): a stock
//    listbox with `feeder 64`. The three UI feeder functions are detoured; feeder 64 is
//    served from the Steam lobby list, every other feeder goes to the original code.
//  * "quit" is wrapped so the lobby is left and Steam shut down before the process ends.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"
#include "../steam/cod2steam.h"

#pragma comment(lib, "ws2_32.lib")

namespace mod_steam {

// Feeder id of the Steam list: `feeder 64` in the menu = 64.0f = 0x42800000 (used in the asm below).
static const char* const PASSWORD_MENU = "cod2o_steam_password";
// Steam tab text in LAN mode (owner's wording; the game font has no em dash).
static const char* const LAN_NOTE = "Steam not available - LAN/IP only";

// ------------------------------------------------------------------ dvar helpers
static cod2::dvar_t* find(const char* name) { return cod2::Dvar_FindVar(name); }

static int dvarInt(const char* name, int def = 0) {
    cod2::dvar_t* d = find(name);
    if (!d) return def;
    switch (d->type) {
    case 0: return d->current.boolean ? 1 : 0;
    case 1: return (int)d->current.value;
    case 7: return d->current.string ? atoi(d->current.string) : def;
    default: return d->current.integer;
    }
}

static const char* dvarStr(const char* name) {
    cod2::dvar_t* d = find(name);
    return d && d->type == 7 && d->current.string ? d->current.string : "";
}

static void setStr(const char* name, const char* value) {
    cod2::dvar_t* d = find(name);
    if (!d || d->type != 7) return;
    if (d->current.string && strcmp(d->current.string, value) == 0) return;
    cod2::Dvar_SetString(d, value);
}

static void cpy(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    strncpy_s(dst, cap, src ? src : "", _TRUNCATE);
}

// ------------------------------------------------------------------ state
static bool g_initDone = false;
static std::vector<cod2steam_lobby_entry> g_list;  // what the Steam tab shows
static int g_listSerial = -1;                       // browse count/state seen last
static int g_sel = -1;                              // selected row
static int g_pendingIndex = -1;                     // join after the password prompt
static std::string g_pendingAddr;                   // connect after the password prompt
static cod2steam_id g_pwConfirmedLobby = 0;         // password already asked for this lobby
static unsigned long long g_cmdlineLobby = 0;       // lobby from +connect_lobby (joined once)

static void status(const char* text) {
    setStr("cod2o_steam_status", mod_mode::lan() ? LAN_NOTE : text);
}

static void steamLog(const char* line) { log_info("steam: %s", line); }

// ------------------------------------------------------------------ menus
static bool openMenu(const char* name) {
    char* dc = menu::displayContext();
    if (!dc) return false;
    void* m = ((void*(__cdecl*)(char*, const char*))cod2::FN_MENUS_FINDBYNAME)(dc, name);
    if (!m) {
        log_error("menu '%s' not found", name);
        return false;
    }
    ((void(__cdecl*)(char*, void*))cod2::FN_MENUS_OPEN)(dc, m);
    return true;
}

// ------------------------------------------------------------------ browser list
static void reloadList() {
    g_list.clear();
    int n = cod2steam_browse_count();
    for (int i = 0; i < n; i++) {
        cod2steam_lobby_entry e;
        if (cod2steam_browse_get(i, &e)) g_list.push_back(e);
    }
    if (g_sel >= (int)g_list.size()) g_sel = -1;
}

static void updateBrowseStatus() {
    char b[192];
    int state = cod2steam_browse_state();
    if (!cod2steam_active()) {
        status(cod2steam_status());
        return;
    }
    int friends = 0;
    for (auto& e : g_list) friends += e.friend_lobby ? 1 : 0;
    switch (state) {
    case COD2STEAM_BROWSE_PENDING:
        _snprintf_s(b, sizeof(b), _TRUNCATE, "Searching Steam lobbies... (%d found)", (int)g_list.size());
        break;
    case COD2STEAM_BROWSE_READY:
        _snprintf_s(b, sizeof(b), _TRUNCATE, "%d lobb%s (%d from friends) - %s", (int)g_list.size(),
                    g_list.size() == 1 ? "y" : "ies", friends, cod2steam_status());
        break;
    case COD2STEAM_BROWSE_FAILED: cpy(b, sizeof(b), "Lobby search failed - press Refresh List"); break;
    default: _snprintf_s(b, sizeof(b), _TRUNCATE, "%s", cod2steam_status()); break;
    }
    status(b);
}

static void refresh() {
    g_sel = -1;
    g_list.clear();
    cod2steam_browse_refresh();
    g_listSerial = -1;
    updateBrowseStatus();
}

static const char* rowText(int column, int index) {
    static char bufs[8][96];
    static int next = 0;
    char* b = bufs[next++ & 7];
    b[0] = 0;
    if (index < 0 || index >= (int)g_list.size()) return b;
    const cod2steam_lobby_entry& e = g_list[index];
    switch (column) {
    case 0: cpy(b, 96, e.friend_lobby ? "^3*" : ""); break;
    case 1: cpy(b, 96, e.password ? "^1pw" : ""); break;
    case 2: cpy(b, 96, e.hostname[0] ? e.hostname : e.host_persona); break;
    case 3: cpy(b, 96, e.map); break;
    case 4: _snprintf_s(b, 96, _TRUNCATE, "%d/%d", e.players, e.max_players); break;
    case 5: cpy(b, 96, e.gametype); break;
    case 6: _snprintf_s(b, 96, _TRUNCATE, "%s%s", e.version_match ? "" : "^1", e.version[0] ? e.version : "?"); break;
    case 7:
        if (e.ping_ms < 0) cpy(b, 96, "?");
        else _snprintf_s(b, 96, _TRUNCATE, "%d", e.ping_ms);
        break;
    }
    return b;
}

static void selectRow(int index) {
    g_sel = (index >= 0 && index < (int)g_list.size()) ? index : -1;
    cod2::dvar_t* d = find("cod2o_steam_selpw");
    if (d) cod2::Dvar_SetInt(d, g_sel >= 0 && g_list[g_sel].password ? 1 : 0);
    if (g_sel >= 0) {
        const cod2steam_lobby_entry& e = g_list[g_sel];
        char b[192];
        _snprintf_s(b, sizeof(b), _TRUNCATE, "%s - %s %s %d/%d, host %s%s", e.hostname, e.map, e.gametype, e.players,
                    e.max_players, e.host_persona, e.version_match ? "" : " (other mod version)");
        setStr("cod2o_steam_selected", b);
    } else {
        setStr("cod2o_steam_selected", "");
    }
}

// ---- feeder detours. Naked: compare the feeder id, else jump to the original with every
// register intact. Trampolines replay the stolen `fld dword ptr ds:[005C3D8Ch]`.
extern "C" {
static uintptr_t g_countBack = cod2::FN_UI_FEEDERCOUNT + 6;
static uintptr_t g_textBack = cod2::FN_UI_FEEDERITEMTEXT + 6;
static uintptr_t g_selBack = cod2::FN_UI_FEEDERSELECTION + 6;
}

static int __cdecl steamFeederCount() { return (int)g_list.size(); }

static const char* __cdecl steamFeederText(int column, int index, int* handle) {
    if (handle) *handle = 0;
    return rowText(column, index);
}

static void __cdecl steamFeederSelect(int index) { selectRow(index); }

#define FLD_5C3D8C __asm _emit 0xD9 __asm _emit 0x05 __asm _emit 0x8C __asm _emit 0x3D __asm _emit 0x5C __asm _emit 0x00

__declspec(naked) static void hook_FeederCount() {
    __asm {
        cmp dword ptr [esp+4], 0x42800000
        jne original
        jmp steamFeederCount
    original:
        FLD_5C3D8C
        jmp dword ptr [g_countBack]
    }
}

__declspec(naked) static void hook_FeederItemText() {
    __asm {
        cmp dword ptr [esp+4], 0x42800000
        jne original
        push dword ptr [esp+8]   // int* handle
        push ecx                 // index
        push eax                 // column
        call steamFeederText
        add esp, 12
        ret
    original:
        FLD_5C3D8C
        jmp dword ptr [g_textBack]
    }
}

__declspec(naked) static void hook_FeederSelection() {
    __asm {
        cmp dword ptr [esp+4], 0x42800000
        jne original
        push eax                 // index
        call steamFeederSelect
        add esp, 4
        ret
    original:
        FLD_5C3D8C
        jmp dword ptr [g_selBack]
    }
}

static void installFeeder() {
    static const uint8_t prologue[6] = {0xD9, 0x05, 0x8C, 0x3D, 0x5C, 0x00};
    struct { const char* name; uintptr_t fn; void* hook; } d[] = {
        {"UI_FeederCount", cod2::FN_UI_FEEDERCOUNT, (void*)hook_FeederCount},
        {"UI_FeederItemText", cod2::FN_UI_FEEDERITEMTEXT, (void*)hook_FeederItemText},
        {"UI_FeederSelection", cod2::FN_UI_FEEDERSELECTION, (void*)hook_FeederSelection},
    };
    for (auto& x : d) {
        if (!patch::matches(x.fn + 5, prologue + 5, 1)) {
            patch::bytes(x.name, x.fn, "\xFF", "\xFF", 1);  // counts and logs the mismatch
            continue;
        }
        patch::jmp(x.name, x.fn, prologue, x.hook);
    }
    // Engine functions called directly: check their first bytes too.
    patch::bytes("Menus_FindByName", cod2::FN_MENUS_FINDBYNAME, "\x53\x55\x8B\x6C\x24\x0C", "\x53\x55\x8B\x6C\x24\x0C", 6);
    patch::bytes("Menus_Open", cod2::FN_MENUS_OPEN, "\x81\xEC\xFC\x02\x00\x00", "\x81\xEC\xFC\x02\x00\x00", 6);
}

// ------------------------------------------------------------------ joining
static void connectTo(const char* addr) {
    char cmd[128];
    _snprintf_s(cmd, sizeof(cmd), _TRUNCATE, "connect %s\n", addr);
    log_info("steam: %s", cmd);
    cod2::Cbuf_AddText(cmd);
}

static bool askPassword() {
    // Only while the menus are up (main menu / browser); in game the current password dvar is used.
    if (*(int*)cod2::VAR_CLIENT_STATE == cod2::CLIENT_STATE_ACTIVE) return false;
    return openMenu(PASSWORD_MENU);
}

static void joinSelected() {
    if (g_sel < 0 || g_sel >= (int)g_list.size()) {
        status("Select a lobby first");
        return;
    }
    const cod2steam_lobby_entry& e = g_list[g_sel];
    if (e.password && g_pwConfirmedLobby != e.lobby) {
        g_pendingIndex = g_sel;
        g_pendingAddr.clear();
        if (askPassword()) return;
    }
    status("Joining lobby...");
    if (!cod2steam_join_index(g_sel)) status("Join failed: Steam is not available");
}

static void passwordOk() {
    if (!g_pendingAddr.empty()) {
        connectTo(g_pendingAddr.c_str());
        g_pendingAddr.clear();
    } else if (g_pendingIndex >= 0 && g_pendingIndex < (int)g_list.size()) {
        g_pwConfirmedLobby = g_list[g_pendingIndex].lobby;
        status("Joining lobby...");
        cod2steam_join_index(g_pendingIndex);
    }
    g_pendingIndex = -1;
}

static void handleEvents() {
    cod2steam_event ev;
    while (cod2steam_poll_event(&ev)) {
        switch (ev.type) {
        case COD2STEAM_EV_CONNECT:
            log_info("steam: %s", ev.text);
            status(ev.text);
            if (ev.password && ev.lobby != g_pwConfirmedLobby) {
                g_pendingAddr = ev.addr;
                g_pendingIndex = -1;
                if (askPassword()) break;
                g_pendingAddr.clear();
            }
            connectTo(ev.addr);
            break;
        case COD2STEAM_EV_JOIN_FAILED: {
            char b[220];
            _snprintf_s(b, sizeof(b), _TRUNCATE, "Join failed: %s", ev.text);
            log_error("steam: %s", b);
            status(b);
            break;
        }
        case COD2STEAM_EV_LOBBY_CREATED: log_info("steam: hosting lobby %llu", ev.lobby); break;
        case COD2STEAM_EV_BROWSE_DONE:
            reloadList();
            updateBrowseStatus();
            break;
        case COD2STEAM_EV_INFO: log_info("steam: %s", ev.text); break;
        }
    }
    // Entries can trickle in (friends' lobbies); keep the list in step with the layer.
    int serial = cod2steam_browse_count() * 8 + cod2steam_browse_state();
    if (serial != g_listSerial) {
        g_listSerial = serial;
        reloadList();
        updateBrowseStatus();
    }
}

// ------------------------------------------------------------------ hosting
// The local server (listen or dedicated) is described with its own "getinfo" answer:
// player count, hostname, map, gametype and password flag, exactly what server browsers see.
static SOCKET g_sock = INVALID_SOCKET;
static DWORD g_nextQuery = 0;
static bool g_hosting = false;
static cod2steam_server_info g_last;
static int g_infoPlayers = -1;
static char g_infoHost[64], g_infoMap[64], g_infoGt[32];
static int g_infoMax = 0, g_infoPw = -1;

static void infoValue(const char* info, const char* key, char* out, size_t cap) {
    // info: \key\value\key\value
    out[0] = 0;
    size_t kl = strlen(key);
    const char* p = info;
    while (*p == '\\') {
        const char* k = p + 1;
        const char* ke = strchr(k, '\\');
        if (!ke) return;
        const char* v = ke + 1;
        const char* ve = strchr(v, '\\');
        size_t vl = ve ? (size_t)(ve - v) : strlen(v);
        if ((size_t)(ke - k) == kl && _strnicmp(k, key, kl) == 0) {
            size_t n = vl < cap - 1 ? vl : cap - 1;
            memcpy(out, v, n);
            out[n] = 0;
            return;
        }
        if (!ve) return;
        p = ve;
    }
}

static void pollInfo(int port) {
    if (g_sock == INVALID_SOCKET) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (g_sock == INVALID_SOCKET) return;
        u_long nb = 1;
        ioctlsocket(g_sock, FIONBIO, &nb);
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(g_sock, (sockaddr*)&a, sizeof(a));
    }
    char buf[2048];
    for (;;) {
        int n = recv(g_sock, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        buf[n] = 0;
        const char* resp = "\xFF\xFF\xFF\xFFinfoResponse";
        if (n < 17 || memcmp(buf, resp, 16) != 0) continue;
        const char* info = strchr(buf + 4, '\\');
        if (!info) continue;
        char v[64];
        infoValue(info, "clients", v, sizeof(v));
        if (v[0]) g_infoPlayers = atoi(v);
        infoValue(info, "sv_maxclients", v, sizeof(v));
        if (v[0]) g_infoMax = atoi(v);
        infoValue(info, "pswrd", v, sizeof(v));
        if (v[0]) g_infoPw = atoi(v);
        infoValue(info, "hostname", g_infoHost, sizeof(g_infoHost));
        infoValue(info, "mapname", g_infoMap, sizeof(g_infoMap));
        infoValue(info, "gametype", g_infoGt, sizeof(g_infoGt));
    }
    DWORD now = GetTickCount();
    if ((int)(now - g_nextQuery) >= 0 && port > 0) {
        g_nextQuery = now + 2000;
        sockaddr_in to = {};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to.sin_port = htons((u_short)port);
        static const char q[] = "\xFF\xFF\xFF\xFFgetinfo cod2online";
        sendto(g_sock, q, (int)sizeof(q) - 1, 0, (sockaddr*)&to, sizeof(to));
    }
}

// Who may join the hosted lobby: 0 public, 1 friends only, 2 invite only (private Steam lobby).
// steam_lobbytype (public|friends|private, not saved: a launcher such as TwoFly sets it per start) wins over the
// saved steam_friendsonly toggle of the menu; empty = follow steam_friendsonly.
static int lobbyType() {
    const char* t = dvarStr("steam_lobbytype");
    if (t && *t) {
        if (!_stricmp(t, "public") || !_stricmp(t, "everyone")) return 0;
        if (!_stricmp(t, "friends") || !_stricmp(t, "friendsonly")) return 1;
        if (!_stricmp(t, "private") || !_stricmp(t, "invite") || !_stricmp(t, "inviteonly")) return 2;
        static char warned[32];
        if (_stricmp(warned, t) != 0) {
            log_info("steam: steam_lobbytype \"%s\" unknown (public, friends or private), using steam_friendsonly", t);
            strncpy(warned, t, sizeof(warned) - 1);
        }
    }
    return dvarInt("steam_friendsonly", 1) ? 1 : 0;
}
static const char* lobbyTypeName(int t) { return t == 2 ? "invite only" : t == 1 ? "friends only" : "public"; }

static void hostTick() {
    bool running = dvarInt("sv_running") != 0;
    // recordstart's private record server (devmap, cheats on) is never offered to Steam friends as a lobby
    static bool s_privateLogged = false;
    bool privateServer = running && mod_bench::privateRecordServer();
    if (privateServer && !s_privateLogged) {
        log_info("steam: not advertising the private record server (recordstart)");
        s_privateLogged = true;
    } else if (!privateServer) {
        s_privateLogged = false;
    }
    bool want = running && !privateServer && dvarInt("steam_host", 1) != 0 && cod2steam_active();
    if (!want) {
        if (g_hosting) {
            log_info("steam: local server stopped, leaving the lobby");
            cod2steam_host_end();
            g_hosting = false;
        }
        g_infoPlayers = -1;
        g_infoPw = -1;
        g_infoHost[0] = g_infoMap[0] = g_infoGt[0] = 0;
        return;
    }
    int port = dvarInt("net_port", 28960);
    pollInfo(port);

    cod2steam_server_info info;
    memset(&info, 0, sizeof(info));
    cpy(info.hostname, sizeof(info.hostname), g_infoHost[0] ? g_infoHost : dvarStr("sv_hostname"));
    cpy(info.map, sizeof(info.map), g_infoMap[0] ? g_infoMap : dvarStr("mapname"));
    cpy(info.gametype, sizeof(info.gametype), g_infoGt[0] ? g_infoGt : dvarStr("g_gametype"));
    info.dedicated = cod2::isDedicated() ? 1 : 0;
    info.players = g_infoPlayers >= 0 ? g_infoPlayers : (info.dedicated ? 0 : 1);
    info.max_players = g_infoMax > 0 ? g_infoMax : dvarInt("sv_maxclients", 16);
    info.password = g_infoPw >= 0 ? g_infoPw : (dvarStr("g_password")[0] ? 1 : 0);
    info.friends_only = lobbyType();
    info.port = (unsigned short)port;
    cpy(info.public_addr, sizeof(info.public_addr), dvarStr("steam_publicaddr"));

    if (!g_hosting) {
        log_info("steam: advertising local %s server %s:%d (%s, %s)", info.dedicated ? "dedicated" : "listen",
                 info.map, port, info.gametype, lobbyTypeName(info.friends_only));
        cod2steam_host_begin(&info);
        g_hosting = true;
        g_last = info;
    } else if (memcmp(&info, &g_last, sizeof(info)) != 0) {
        cod2steam_host_update(&info);
        g_last = info;
    }
}

// ------------------------------------------------------------------ client state
static bool g_clientActive = false;

static void clientTick() {
    if (cod2::isDedicated()) return;
    int st = *(volatile int*)cod2::VAR_CLIENT_STATE;
    if (st == cod2::CLIENT_STATE_ACTIVE && !g_clientActive) {
        g_clientActive = true;
        const char* addr = (const char*)cod2::VAR_CLS_SERVERNAME;
        if (!dvarInt("sv_running")) cod2steam_client_connected(addr, addr, dvarStr("mapname"));
    } else if (st < 3 && g_clientActive) {  // < CA_CONNECTING: really gone, not a map change
        g_clientActive = false;
        cod2steam_client_disconnected();
    }
}

// Logs once when our joinserver.menu (Steam tab) is among the loaded menus: proves that
// zz_cod2online.iwd is loaded and overrides the stock menu (checked by the background test).
static void checkMenusLoaded() {
    static bool found = false;
    static int lastCount = -1;
    if (found || cod2::isDedicated()) return;
    char* dc = menu::displayContext();
    int count = menu::menuCount(dc);
    if (!dc || count == lastCount) return;
    lastCount = count;
    menu::forEachItem(dc, [&](char* menuDef, char* item) {
        const char* n = menu::itemName(item);
        if (!found && n && strcmp(n, "steamlist") == 0) {
            const char* m = menu::menuName(menuDef);
            log_info("menu: Steam browser tab loaded (item steamlist in menu %s)", m ? m : "?");
            found = true;
        }
    });
}

// ------------------------------------------------------------------ init / frame / quit
static void initSteam() {
    if (g_initDone) return;
    g_initDone = true;
    char api[MAX_PATH + 32], cache[MAX_PATH + 32];
    _snprintf_s(api, sizeof(api), _TRUNCATE, "%s\\steam_api.dll", paths::exeDir());
    _snprintf_s(cache, sizeof(cache), _TRUNCATE, "%s\\steam", paths::home());
    char probe[MAX_PATH + 32];
    _snprintf_s(probe, sizeof(probe), _TRUNCATE, "%s\\steam_appid.txt", paths::exeDir());
    if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES)
        log_error("steam: %s exists in the game folder; it should not (DRM of AppID 2630)", probe);

    cod2steam_init_params p = {};
    p.mod_version = COD2O_VERSION;
    p.app_id = 480;
    p.steam_api_path = api;
    p.cache_dir = paths::home()[0] ? cache : NULL;
    p.log = steamLog;
    int ok = cod2steam_init(&p);
    log_info("steam: init %s: %s", ok ? "online" : "offline", cod2steam_status());
    status(cod2steam_status());
}

static void frame() {
    checkMenusLoaded();
    if (!g_initDone) return;
    cod2steam_set_join_mode(dvarInt("steam_joinmode") ? COD2STEAM_JOIN_DIRECT : COD2STEAM_JOIN_AUTO);
    cod2steam_run_frame();
    handleEvents();
    hostTick();
    clientTick();
}

static void __cdecl quitHook() {
    if (g_initDone) {
        log_info("steam: shutting down");
        if (g_hosting) cod2steam_host_end();
        cod2steam_shutdown();
        g_hosting = false;
    }
    ((void(__cdecl*)())cod2::FN_COM_QUIT_F)();
}

// ------------------------------------------------------------------ console commands
static void cmdStatus() {
    cod2::Com_Printf("Steam: %s\n", cod2steam_status());
    if (cod2steam_active()) {
        cod2::Com_Printf("  persona %s, hosting %s (lobby %llu), %d lobbies listed\n", cod2steam_persona_name(),
                         g_hosting ? "yes" : "no", cod2steam_host_lobby(), (int)g_list.size());
    }
}

static void cmdList() {
    for (int i = 0; i < (int)g_list.size(); i++) {
        const cod2steam_lobby_entry& e = g_list[i];
        cod2::Com_Printf("%2d %s%s^7 %s %s %d/%d ping %d ver %s%s\n", i, e.friend_lobby ? "[friend] " : "", e.hostname,
                         e.map, e.gametype, e.players, e.max_players, e.ping_ms, e.version, e.password ? " [pw]" : "");
    }
    cod2::Com_Printf("%d lobb%s\n", (int)g_list.size(), g_list.size() == 1 ? "y" : "ies");
}

static void cmdJoin() {
    if (cod2::Cmd_Argc() < 2) {
        cod2::Com_Printf("usage: steam_join <row from steam_list>\n");
        return;
    }
    selectRow(atoi(cod2::Cmd_Argv(1)));
    joinSelected();
}

static void cmdConnectLobby() {
    if (cod2::Cmd_Argc() < 2) return;
    unsigned long long id = _strtoui64(cod2::Cmd_Argv(1), NULL, 10);
    if (!id) return;
    if (id == g_cmdlineLobby) {  // already queued from the command line at start-up
        g_cmdlineLobby = 0;
        return;
    }
    cod2steam_join_lobby(id);
}

static void cmdInvite() {
    if (!cod2steam_active()) {
        status(cod2steam_status());
        return;
    }
    if (!cod2steam_host_lobby()) {
        status("Start a server first (Host via Steam), then invite friends");
        return;
    }
    cod2steam_invite_overlay();
    status("Steam overlay invite opened (needs the Steam overlay; else use the friends list: Invite to game)");
}

static void registerAll() {
    using namespace cod2;
    Dvar_RegisterBool("steam_host", true, DVAR_ARCHIVE);
    Dvar_RegisterBool("steam_friendsonly", true, DVAR_ARCHIVE);
    Dvar_RegisterString("steam_lobbytype", "", 0);   // public|friends|private; per start, not saved (lobbyType())
    Dvar_RegisterInt("steam_joinmode", 0, 0, 1, DVAR_ARCHIVE);
    Dvar_RegisterString("steam_publicaddr", "", DVAR_ARCHIVE);
    // LAN mode (retail exe / COD2ONLINE_MODE=lan, mode.cpp): the Steam tab hides its lobby controls
    // (joinserver.menu.patch: dvarTest "cod2o_steam_lan" hideDvar { "1" }) and only shows this note.
    Dvar_RegisterInt("cod2o_steam_lan", mod_mode::lan() ? 1 : 0, 0, 1, 0);
    Dvar_RegisterString("cod2o_steam_status", mod_mode::lan() ? LAN_NOTE : "Steam not started", 0);
    Dvar_RegisterString("cod2o_steam_selected", "", 0);
    Dvar_RegisterInt("cod2o_steam_selpw", 0, 0, 1, 0);

    Cmd_AddCommand("steam_status", cmdStatus);
    Cmd_AddCommand("steam_refresh", refresh);
    Cmd_AddCommand("steam_list", cmdList);
    Cmd_AddCommand("steam_join", cmdJoin);
    Cmd_AddCommand("steam_invite", cmdInvite);
    Cmd_AddCommand("connect_lobby", cmdConnectLobby);
}

void install() {
    installFeeder();
    patch::u32("quit -> Steam shutdown", cod2::PUSH_QUIT_HANDLER, (uint32_t)cod2::FN_COM_QUIT_F,
               (uint32_t)(uintptr_t)quitHook);

    hooks::onSvInit(registerAll);
    hooks::onComInitDone([] {
        if (mod_mode::lan()) {   // no SteamAPI, no Spacewar 480, no steam_api.dll load at all
            log_info("steam: LAN mode, Steam layer not started (LAN browser and direct IP only)");
            status(LAN_NOTE);
            return;
        }
        // +connect_lobby <id> (Steam "Join game" / invite launch form). The engine also runs
        // it as a console command later; cmdConnectLobby ignores that duplicate.
        cod2steam_id id = 0;
        const char* cl = GetCommandLineA();
        const char* p = cl ? strstr(cl, "+connect_lobby") : NULL;
        if (p) id = _strtoui64(p + 14, NULL, 10);
        if (cod2steam_handle_cmdline(cl)) g_cmdlineLobby = id;
        initSteam();
    });
    hooks::onFrame(frame);

    hooks::addMenuScript("steamRefresh", [](char**) { refresh(); return true; });
    hooks::addMenuScript("steamOpen", [](char**) {
        if (cod2steam_browse_state() == COD2STEAM_BROWSE_IDLE) refresh();
        else updateBrowseStatus();
        return true;
    });
    hooks::addMenuScript("steamJoin", [](char**) { joinSelected(); return true; });
    hooks::addMenuScript("steamPasswordOk", [](char**) { passwordOk(); return true; });
    hooks::addMenuScript("steamPasswordCancel", [](char**) {
        g_pendingIndex = -1;
        g_pendingAddr.clear();
        status("Join cancelled");
        return true;
    });
    hooks::addMenuScript("steamInvite", [](char**) { cmdInvite(); return true; });
}

}  // namespace mod_steam
