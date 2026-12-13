/* cod2steam.c - Steam layer for CoD2 Online. See cod2steam.h, docs/STEAM.md. */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>

#include "steam_flat.h"
#include "cod2steam.h"
#include "tunnel.h"

#pragma comment(lib, "ws2_32.lib")

/* ---- layout pins (Windows x86, pack(8)); see docs/STEAM.md --------------- */
_Static_assert(sizeof(void *) == 4, "x86 only");
_Static_assert(sizeof(CallbackMsg_t) == 16, "CallbackMsg_t");
_Static_assert(sizeof(SteamAPICallCompleted_t) == 16, "SteamAPICallCompleted_t");
_Static_assert(offsetof(LobbyCreated_t, m_ulSteamIDLobby) == 8, "LobbyCreated_t");
_Static_assert(sizeof(LobbyCreated_t) == 16, "LobbyCreated_t size");
_Static_assert(offsetof(LobbyEnter_t, m_EChatRoomEnterResponse) == 16, "LobbyEnter_t");
_Static_assert(sizeof(LobbyEnter_t) == 24, "LobbyEnter_t size");
_Static_assert(sizeof(LobbyDataUpdate_t) == 24, "LobbyDataUpdate_t");
_Static_assert(sizeof(GameLobbyJoinRequested_t) == 16, "GameLobbyJoinRequested_t");
_Static_assert(sizeof(GameRichPresenceJoinRequested_t) == 264, "GameRichPresenceJoinRequested_t");
_Static_assert(offsetof(FriendGameInfo_t, m_steamIDLobby) == 16, "FriendGameInfo_t");
_Static_assert(sizeof(SteamNetworkingIdentity) == 136, "SteamNetworkingIdentity");
_Static_assert(offsetof(SteamNetworkingMessage_t, m_identityPeer) == 12, "msg.identity");
_Static_assert(offsetof(SteamNetworkingMessage_t, m_nConnUserData) == 152, "msg.userdata");
_Static_assert(offsetof(SteamNetworkingMessage_t, m_nChannel) == 184, "msg.channel");

#define GAME_TAG        "cod2online"
#define TUNNEL_CHANNEL  7
#define MAX_ENTRIES     128
#define MAX_FRIEND_LOBBIES 64
#define EVQ             32
#define LOBBY_MEMBERS   32     /* clients leave right after reading the data */
#define LIST_TIMEOUT_MS 15000u
#define CREATE_RETRY_MS 10000u

static steam_flat F;

static struct {
    HMODULE dll;
    int     active;
    HSteamPipe pipe;
    ISteamX *mm, *fr, *us, *ut, *nm, *nu;
    unsigned appid;
    cod2steam_id self;
    char    version[24];
    char    status[160];
    void  (*log)(const char *);

    /* queued before init */
    cod2steam_id queued_lobby;

    /* hosting */
    int     hosting;
    cod2steam_server_info hi;
    cod2steam_id host_lobby;
    SteamAPICall_t create_call;
    DWORD   create_retry_at;
    int     lobby_type;
    char    lan_ip[32];

    /* browse */
    int     browse_state;
    SteamAPICall_t list_call;
    DWORD   list_started;
    cod2steam_lobby_entry entries[MAX_ENTRIES];
    int     n_entries;
    cod2steam_id friend_pending[MAX_FRIEND_LOBBIES];
    int     n_friend_pending;

    /* join */
    int     join_mode;
    SteamAPICall_t join_call;
    cod2steam_id joining;
    cod2steam_id joined_lobby;   /* last lobby we joined through */
    char    joined_addr[64];
    int     client_connected;

    /* events */
    cod2steam_event evq[EVQ];
    int     ev_head, ev_tail;
} S;

/* ------------------------------------------------------------------ utils */
static void logf_(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!S.log) return;
    va_start(ap, fmt);
    _vsnprintf(buf, sizeof buf - 1, fmt, ap);
    buf[sizeof buf - 1] = 0;
    va_end(ap);
    S.log(buf);
}

static void set_status(const char *s)
{
    strncpy(S.status, s, sizeof S.status - 1);
    S.status[sizeof S.status - 1] = 0;
    logf_("steam: %s", s);
}

static void cpy(char *dst, size_t cap, const char *src)
{
    if (!src) src = "";
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}

static void push_event(int type, cod2steam_id lobby, int pw, const char *addr, const char *text)
{
    cod2steam_event *e;
    int next = (S.ev_head + 1) % EVQ;
    if (next == S.ev_tail) S.ev_tail = (S.ev_tail + 1) % EVQ;   /* drop oldest */
    e = &S.evq[S.ev_head];
    memset(e, 0, sizeof *e);
    e->type = type;
    e->lobby = lobby;
    e->password = pw;
    cpy(e->addr, sizeof e->addr, addr);
    cpy(e->text, sizeof e->text, text);
    S.ev_head = next;
    if (text && *text) logf_("steam: %s", text);
}

int cod2steam_poll_event(cod2steam_event *out)
{
    if (S.ev_tail == S.ev_head) return 0;
    *out = S.evq[S.ev_tail];
    S.ev_tail = (S.ev_tail + 1) % EVQ;
    return 1;
}

static int is_private_v4(unsigned long a /* host order */)
{
    return (a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8;
}

const char *cod2steam_lan_ip(void)
{
    static char out[32];
    WSADATA wd;
    char host[256];
    struct addrinfo hints, *res = NULL, *it;
    unsigned long best = 0;
    out[0] = 0;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return out;
    if (gethostname(host, sizeof host) == 0) {
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET;
        if (getaddrinfo(host, NULL, &hints, &res) == 0) {
            for (it = res; it; it = it->ai_next) {
                unsigned long a = ntohl(((struct sockaddr_in *)it->ai_addr)->sin_addr.s_addr);
                if ((a >> 24) == 127 || (a >> 16) == 0xA9FE) continue;   /* loopback, APIPA */
                if (!best || (is_private_v4(a) && !is_private_v4(best))) best = a;
            }
            freeaddrinfo(res);
        }
    }
    WSACleanup();
    if (best)
        sprintf(out, "%lu.%lu.%lu.%lu", best >> 24, (best >> 16) & 255, (best >> 8) & 255, best & 255);
    return out;
}

static cod2steam_id parse_u64(const char *s)
{
    cod2steam_id v = 0;
    while (*s == ' ' || *s == '\t' || *s == '"') s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + (cod2steam_id)(*s++ - '0');
    return v;
}

/* Finds "+connect_lobby <id>" / "+connect <addr>" in s. */
static int parse_connect(const char *s, cod2steam_id *lobby, char *addr, size_t cap)
{
    const char *p;
    *lobby = 0;
    if (addr) addr[0] = 0;
    if (!s) return 0;
    if ((p = strstr(s, "+connect_lobby")) != NULL) {
        *lobby = parse_u64(p + 14);
        return *lobby ? 1 : 0;
    }
    if (addr && (p = strstr(s, "+connect")) != NULL && (p[8] == ' ' || p[8] == '\t')) {
        size_t n = 0;
        p += 8;
        while (*p == ' ' || *p == '\t' || *p == '"') p++;
        while (*p && *p != ' ' && *p != '\t' && *p != '"' && n + 1 < cap) addr[n++] = *p++;
        addr[n] = 0;
        return n ? 2 : 0;
    }
    return 0;
}

/* --------------------------------------------------------- loading the DLL */
#define RESOLVE(field, name) \
    do { *(FARPROC *)&F.field = GetProcAddress(S.dll, name); \
         if (!F.field) { missing = name; goto fail; } } while (0)

static int load_dll(const char *path)
{
    const char *missing = NULL;
    if (path && *path)
        S.dll = LoadLibraryExA(path, NULL, strpbrk(path, "\\/") ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
    else
        S.dll = LoadLibraryA("steam_api.dll");
    if (!S.dll) { set_status("steam_api.dll not found - Steam features off"); return 0; }

    RESOLVE(IsSteamRunning, "SteamAPI_IsSteamRunning");
    RESOLVE(InitFlat, "SteamAPI_InitFlat");
    RESOLVE(Shutdown, "SteamAPI_Shutdown");
    RESOLVE(GetHSteamPipe, "SteamAPI_GetHSteamPipe");
    RESOLVE(MD_Init, "SteamAPI_ManualDispatch_Init");
    RESOLVE(MD_RunFrame, "SteamAPI_ManualDispatch_RunFrame");
    RESOLVE(MD_GetNextCallback, "SteamAPI_ManualDispatch_GetNextCallback");
    RESOLVE(MD_FreeLastCallback, "SteamAPI_ManualDispatch_FreeLastCallback");
    RESOLVE(MD_GetAPICallResult, "SteamAPI_ManualDispatch_GetAPICallResult");

    RESOLVE(SteamMatchmaking, "SteamAPI_SteamMatchmaking_v009");
    RESOLVE(SteamFriends, "SteamAPI_SteamFriends_v017");
    RESOLVE(SteamUser, "SteamAPI_SteamUser_v023");
    RESOLVE(SteamUtils, "SteamAPI_SteamUtils_v010");
    RESOLVE(SteamNetworkingMessages, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
    RESOLVE(SteamNetworkingUtils, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004");

    RESOLVE(MM_CreateLobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    RESOLVE(MM_JoinLobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    RESOLVE(MM_LeaveLobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    RESOLVE(MM_RequestLobbyList, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    RESOLVE(MM_AddStringFilter, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter");
    RESOLVE(MM_AddDistanceFilter, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter");
    RESOLVE(MM_AddResultCountFilter, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter");
    RESOLVE(MM_GetLobbyByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    RESOLVE(MM_GetLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    RESOLVE(MM_SetLobbyData, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    RESOLVE(MM_RequestLobbyData, "SteamAPI_ISteamMatchmaking_RequestLobbyData");
    RESOLVE(MM_GetLobbyOwner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    RESOLVE(MM_SetLobbyType, "SteamAPI_ISteamMatchmaking_SetLobbyType");
    RESOLVE(MM_SetLobbyJoinable, "SteamAPI_ISteamMatchmaking_SetLobbyJoinable");

    RESOLVE(FR_GetPersonaName, "SteamAPI_ISteamFriends_GetPersonaName");
    RESOLVE(FR_GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    RESOLVE(FR_SetRichPresence, "SteamAPI_ISteamFriends_SetRichPresence");
    RESOLVE(FR_ClearRichPresence, "SteamAPI_ISteamFriends_ClearRichPresence");
    RESOLVE(FR_GetFriendCount, "SteamAPI_ISteamFriends_GetFriendCount");
    RESOLVE(FR_GetFriendByIndex, "SteamAPI_ISteamFriends_GetFriendByIndex");
    RESOLVE(FR_GetFriendGamePlayed, "SteamAPI_ISteamFriends_GetFriendGamePlayed");
    RESOLVE(FR_HasFriend, "SteamAPI_ISteamFriends_HasFriend");
    RESOLVE(FR_ActivateGameOverlayInviteDialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog");

    RESOLVE(US_GetSteamID, "SteamAPI_ISteamUser_GetSteamID");
    RESOLVE(US_BLoggedOn, "SteamAPI_ISteamUser_BLoggedOn");
    RESOLVE(UT_GetAppID, "SteamAPI_ISteamUtils_GetAppID");

    RESOLVE(NM_SendMessageToUser, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    RESOLVE(NM_ReceiveMessagesOnChannel, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    RESOLVE(NM_AcceptSessionWithUser, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    RESOLVE(NM_CloseSessionWithUser, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");

    RESOLVE(NU_InitRelayNetworkAccess, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
    RESOLVE(NU_GetLocalPingLocation, "SteamAPI_ISteamNetworkingUtils_GetLocalPingLocation");
    RESOLVE(NU_ConvertPingLocationToString, "SteamAPI_ISteamNetworkingUtils_ConvertPingLocationToString");
    RESOLVE(NU_ParsePingLocationString, "SteamAPI_ISteamNetworkingUtils_ParsePingLocationString");
    RESOLVE(NU_EstimatePingTimeFromLocalHost, "SteamAPI_ISteamNetworkingUtils_EstimatePingTimeFromLocalHost");

    RESOLVE(ID_Clear, "SteamAPI_SteamNetworkingIdentity_Clear");
    RESOLVE(ID_SetSteamID64, "SteamAPI_SteamNetworkingIdentity_SetSteamID64");
    RESOLVE(ID_GetSteamID64, "SteamAPI_SteamNetworkingIdentity_GetSteamID64");
    RESOLVE(MSG_Release, "SteamAPI_SteamNetworkingMessage_t_Release");
    return 1;

fail:
    {
        char b[160];
        _snprintf(b, sizeof b - 1, "steam_api.dll lacks %s - Steam features off", missing);
        b[sizeof b - 1] = 0;
        set_status(b);
    }
    FreeLibrary(S.dll);
    S.dll = NULL;
    memset(&F, 0, sizeof F);
    return 0;
}

/* -------------------------------------------------- Steam P2P transport */
static void make_identity(SteamNetworkingIdentity *id, uint64_t sid)
{
    F.ID_Clear(id);
    F.ID_SetSteamID64(id, sid);
}

static int tr_send(void *ctx, uint64_t peer, const void *data, int len)
{
    SteamNetworkingIdentity id;
    (void)ctx;
    make_identity(&id, peer);
    return F.NM_SendMessageToUser(S.nm, &id, data, (uint32_t)len,
        k_nSteamNetworkingSend_Unreliable | k_nSteamNetworkingSend_NoNagle |
        k_nSteamNetworkingSend_AutoRestartBrokenSession, TUNNEL_CHANNEL) == k_EResultOK;
}

static int tr_recv(void *ctx, uint64_t *peer, void *buf, int cap)
{
    SteamNetworkingMessage_t *m = NULL;
    int n;
    (void)ctx;
    if (F.NM_ReceiveMessagesOnChannel(S.nm, TUNNEL_CHANNEL, &m, 1) < 1 || !m) return 0;
    n = m->m_cbSize;
    *peer = F.ID_GetSteamID64(&m->m_identityPeer);
    if (n > cap || n <= 0) n = -1;
    else memcpy(buf, m->m_pData, n);
    F.MSG_Release(m);
    return n;
}

static void tr_close(void *ctx, uint64_t peer)
{
    SteamNetworkingIdentity id;
    (void)ctx;
    make_identity(&id, peer);
    F.NM_CloseSessionWithUser(S.nm, &id);
}

/* ------------------------------------------------------------- init/exit */
int cod2steam_init(const cod2steam_init_params *p)
{
    char err[1024], num[16];
    int r;
    if (S.active) return 1;
    S.log = p ? p->log : NULL;
    S.appid = (p && p->app_id) ? p->app_id : 480;
    cpy(S.version, sizeof S.version, p && p->mod_version ? p->mod_version : "dev");
    S.browse_state = COD2STEAM_BROWSE_IDLE;

    /* AppID: environment for steam_api, plus steam_appid.txt in the cache
     * dir (never in the game folder). */
    sprintf(num, "%u", S.appid);
    SetEnvironmentVariableA("SteamAppId", num);
    SetEnvironmentVariableA("SteamGameId", num);
    if (p && p->cache_dir && *p->cache_dir) {
        char path[MAX_PATH];
        FILE *f;
        CreateDirectoryA(p->cache_dir, NULL);
        _snprintf(path, sizeof path - 1, "%s\\steam_appid.txt", p->cache_dir);
        path[sizeof path - 1] = 0;
        if ((f = fopen(path, "w")) != NULL) { fputs(num, f); fclose(f); }
    }

    if (!load_dll(p ? p->steam_api_path : NULL)) return 0;

    /* Never start Steam ourselves: no client -> offline fallback. */
    if (!F.IsSteamRunning()) {
        set_status("Steam is not running - Steam features off (LAN/IP play still works)");
        goto unload;
    }
    err[0] = 0;
    r = F.InitFlat(err);
    if (r != k_ESteamAPIInitResult_OK) {
        char b[160];
        _snprintf(b, sizeof b - 1, "SteamAPI init failed (%d): %.100s", r, err);
        b[sizeof b - 1] = 0;
        set_status(b);
        goto unload;
    }
    F.MD_Init();
    S.pipe = F.GetHSteamPipe();
    S.mm = F.SteamMatchmaking();
    S.fr = F.SteamFriends();
    S.us = F.SteamUser();
    S.ut = F.SteamUtils();
    S.nm = F.SteamNetworkingMessages();
    S.nu = F.SteamNetworkingUtils();
    if (!S.mm || !S.fr || !S.us || !S.ut) {
        set_status("Steam interfaces unavailable - Steam features off");
        F.Shutdown();
        goto unload;
    }
    S.self = F.US_GetSteamID(S.us);
    S.active = 1;

    if (S.nu) F.NU_InitRelayNetworkAccess(S.nu);
    if (S.nm) {
        tun_transport t = { NULL, tr_send, tr_recv, tr_close };
        if (!tun_start(&t)) logf_("steam: relay worker failed to start");
    }
    {
        char b[160];
        _snprintf(b, sizeof b - 1, "online as %s (AppID %u)%s", F.FR_GetPersonaName(S.fr),
                  F.UT_GetAppID(S.ut), F.US_BLoggedOn(S.us) ? "" : " [not logged on]");
        b[sizeof b - 1] = 0;
        set_status(b);
    }
    if (S.queued_lobby) {
        cod2steam_id l = S.queued_lobby;
        S.queued_lobby = 0;
        cod2steam_join_lobby(l);
    }
    return 1;

unload:
    FreeLibrary(S.dll);
    S.dll = NULL;
    memset(&F, 0, sizeof F);
    return 0;
}

void cod2steam_shutdown(void)
{
    if (!S.active) return;
    cod2steam_host_end();
    tun_stop();
    F.FR_ClearRichPresence(S.fr);
    F.Shutdown();
    FreeLibrary(S.dll);
    S.dll = NULL;
    memset(&F, 0, sizeof F);
    {
        void (*log)(const char *) = S.log;
        memset(&S, 0, sizeof S);
        S.log = log;
    }
    cpy(S.status, sizeof S.status, "shut down");
}

int          cod2steam_active(void) { return S.active; }
const char  *cod2steam_status(void) { return S.status; }
cod2steam_id cod2steam_local_id(void) { return S.active ? S.self : 0; }
const char  *cod2steam_persona_name(void)
{
    const char *n = S.active ? F.FR_GetPersonaName(S.fr) : NULL;
    return n ? n : "";
}

/* -------------------------------------------------------------- hosting */
static void set_kv(const char *key, const char *val)
{
    const char *cur = F.MM_GetLobbyData(S.mm, S.host_lobby, key);
    if (cur && strcmp(cur, val) == 0) return;
    F.MM_SetLobbyData(S.mm, S.host_lobby, key, val);
}

static void set_kv_int(const char *key, int v)
{
    char b[16];
    sprintf(b, "%d", v);
    set_kv(key, b);
}

/* cod2steam_server_info.friends_only: 0 public, 1 friends only, 2 invite only (private lobby). */
static int lobby_type_of(int friends_only)
{
    return friends_only == 2 ? k_ELobbyTypePrivate : friends_only ? k_ELobbyTypeFriendsOnly : k_ELobbyTypePublic;
}

static void update_host_presence(void)
{
    char b[160];
    _snprintf(b, sizeof b - 1, "Hosting %s %s (%d/%d)", S.hi.map, S.hi.gametype, S.hi.players, S.hi.max_players);
    b[sizeof b - 1] = 0;
    F.FR_SetRichPresence(S.fr, "status", b);
    if (S.host_lobby && S.hi.friends_only == 2) {
        /* invite only: no "Join game" in the friends list; friends get in through a Steam invite (cod2steam_invite_overlay) */
        F.FR_SetRichPresence(S.fr, "connect", "");
        F.FR_SetRichPresence(S.fr, "steam_player_group", "");
        F.FR_SetRichPresence(S.fr, "steam_player_group_size", "");
    } else if (S.host_lobby) {
        _snprintf(b, sizeof b - 1, "+connect_lobby %llu", S.host_lobby);
        b[sizeof b - 1] = 0;
        F.FR_SetRichPresence(S.fr, "connect", b);
        _snprintf(b, sizeof b - 1, "%llu", S.host_lobby);
        F.FR_SetRichPresence(S.fr, "steam_player_group", b);
        sprintf(b, "%d", S.hi.players);
        F.FR_SetRichPresence(S.fr, "steam_player_group_size", b);
    }
}

static void push_lobby_data(void)
{
    char b[k_cchMaxSteamNetworkingPingLocationString];
    if (!S.host_lobby) return;
    set_kv("game", GAME_TAG);
    set_kv("ver", S.version);
    set_kv("name", S.hi.hostname);
    set_kv("map", S.hi.map);
    set_kv("gt", S.hi.gametype);
    set_kv_int("pl", S.hi.players);
    set_kv_int("max", S.hi.max_players);
    set_kv_int("pw", S.hi.password ? 1 : 0);
    set_kv_int("dedi", S.hi.dedicated ? 1 : 0);
    set_kv_int("port", S.hi.port);
    set_kv("ip", S.hi.public_addr);
    if (S.hi.lan_addr[0]) set_kv("lan", S.hi.lan_addr);
    else {
        if (!S.lan_ip[0]) cpy(S.lan_ip, sizeof S.lan_ip, cod2steam_lan_ip());
        if (S.lan_ip[0]) { _snprintf(b, 63, "%s:%u", S.lan_ip, S.hi.port); b[63] = 0; set_kv("lan", b); }
    }
    _snprintf(b, 31, "%llu", S.self); b[31] = 0;
    set_kv("host", b);
    set_kv_int("relay", tun_host_active() ? 1 : 0);
    set_kv_int("priv", S.hi.friends_only == 2 ? 1 : 0);   /* invite only: browsers skip it (add_entry) */
    if (S.nu) {
        SteamNetworkPingLocation_t loc;
        if (F.NU_GetLocalPingLocation(S.nu, &loc) >= 0.0f) {
            b[0] = 0;
            F.NU_ConvertPingLocationToString(S.nu, &loc, b, sizeof b);
            if (b[0]) set_kv("ploc", b);
        }
    }
    {
        int type = lobby_type_of(S.hi.friends_only);
        if (type != S.lobby_type) { F.MM_SetLobbyType(S.mm, S.host_lobby, type); S.lobby_type = type; }
    }
    update_host_presence();
}

static void start_create(void)
{
    S.lobby_type = lobby_type_of(S.hi.friends_only);
    S.create_retry_at = 0;
    S.create_call = F.MM_CreateLobby(S.mm, S.lobby_type, LOBBY_MEMBERS);
    if (!S.create_call) S.create_retry_at = GetTickCount() + CREATE_RETRY_MS;
}

void cod2steam_host_begin(const cod2steam_server_info *info)
{
    if (!S.active || !info) return;
    S.hi = *info;
    S.hi.hostname[sizeof S.hi.hostname - 1] = 0;
    S.hosting = 1;
    if (S.nm) tun_host_open(info->port);
    if (!S.host_lobby && !S.create_call) start_create();
    push_lobby_data();
    update_host_presence();
}

void cod2steam_host_update(const cod2steam_server_info *info)
{
    if (!S.active || !S.hosting || !info) return;
    if (info->port != S.hi.port && S.nm) tun_host_open(info->port);
    S.hi = *info;
    push_lobby_data();
}

void cod2steam_host_end(void)
{
    if (!S.active) return;
    if (S.host_lobby) F.MM_LeaveLobby(S.mm, S.host_lobby);
    S.host_lobby = 0;
    S.create_call = 0;    /* a late LobbyCreated is left immediately */
    S.hosting = 0;
    tun_host_close();
    F.FR_ClearRichPresence(S.fr);
}

cod2steam_id cod2steam_host_lobby(void) { return S.host_lobby; }

void cod2steam_invite_overlay(void)
{
    if (S.active && S.host_lobby) F.FR_ActivateGameOverlayInviteDialog(S.fr, S.host_lobby);
}

/* --------------------------------------------------------------- browse */
static int entry_cmp(const void *a, const void *b)
{
    const cod2steam_lobby_entry *x = a, *y = b;
    int px, py;
    if (x->friend_lobby != y->friend_lobby) return y->friend_lobby - x->friend_lobby;
    if (x->version_match != y->version_match) return y->version_match - x->version_match;
    px = x->ping_ms < 0 ? 100000 : x->ping_ms;
    py = y->ping_ms < 0 ? 100000 : y->ping_ms;
    if (px != py) return px - py;
    return y->players - x->players;
}

static const char *ld(cod2steam_id lobby, const char *key)
{
    const char *v = F.MM_GetLobbyData(S.mm, lobby, key);
    return v ? v : "";
}

/* Reads lobby data into e. Returns 0 if it is not one of our lobbies. */
static int read_lobby(cod2steam_id lobby, cod2steam_lobby_entry *e)
{
    SteamNetworkPingLocation_t loc;
    const char *s;
    if (strcmp(ld(lobby, "game"), GAME_TAG) != 0) return 0;
    memset(e, 0, sizeof *e);
    e->lobby = lobby;
    e->host = parse_u64(ld(lobby, "host"));
    if (!e->host) e->host = F.MM_GetLobbyOwner(S.mm, lobby);
    cpy(e->hostname, sizeof e->hostname, ld(lobby, "name"));
    cpy(e->map, sizeof e->map, ld(lobby, "map"));
    cpy(e->gametype, sizeof e->gametype, ld(lobby, "gt"));
    cpy(e->version, sizeof e->version, ld(lobby, "ver"));
    cpy(e->direct_addr, sizeof e->direct_addr, ld(lobby, "ip"));
    cpy(e->lan_addr, sizeof e->lan_addr, ld(lobby, "lan"));
    e->players = atoi(ld(lobby, "pl"));
    e->max_players = atoi(ld(lobby, "max"));
    e->password = atoi(ld(lobby, "pw"));
    e->dedicated = atoi(ld(lobby, "dedi"));
    e->relay = atoi(ld(lobby, "relay"));
    e->version_match = strcmp(e->version, S.version) == 0;
    e->friend_lobby = e->host && F.FR_HasFriend(S.fr, e->host, k_EFriendFlagImmediate);
    if (e->host) cpy(e->host_persona, sizeof e->host_persona, F.FR_GetFriendPersonaName(S.fr, e->host));
    e->ping_ms = -1;
    s = ld(lobby, "ploc");
    if (S.nu && *s && F.NU_ParsePingLocationString(S.nu, s, &loc))
        e->ping_ms = F.NU_EstimatePingTimeFromLocalHost(S.nu, &loc);
    return 1;
}

static void add_entry(cod2steam_id lobby, int friend_hint)
{
    cod2steam_lobby_entry e;
    int i;
    if (!read_lobby(lobby, &e)) return;
    if (atoi(ld(lobby, "priv"))) return;   /* invite-only lobby: joined through a Steam invite, never listed */
    if (friend_hint) e.friend_lobby = 1;
    for (i = 0; i < S.n_entries; i++)
        if (S.entries[i].lobby == lobby) {
            if (S.entries[i].friend_lobby) e.friend_lobby = 1;
            S.entries[i] = e;
            return;
        }
    if (S.n_entries < MAX_ENTRIES) S.entries[S.n_entries++] = e;
}

static void sort_entries(void)
{
    qsort(S.entries, S.n_entries, sizeof S.entries[0], entry_cmp);
}

void cod2steam_browse_refresh(void)
{
    int n, i;
    if (!S.active) { S.browse_state = COD2STEAM_BROWSE_FAILED; return; }
    S.n_entries = 0;
    S.n_friend_pending = 0;
    F.MM_AddStringFilter(S.mm, "game", GAME_TAG, k_ELobbyComparisonEqual);
    F.MM_AddDistanceFilter(S.mm, k_ELobbyDistanceFilterWorldwide);
    F.MM_AddResultCountFilter(S.mm, MAX_ENTRIES);
    S.list_call = F.MM_RequestLobbyList(S.mm);
    S.list_started = GetTickCount();
    S.browse_state = S.list_call ? COD2STEAM_BROWSE_PENDING : COD2STEAM_BROWSE_FAILED;

    /* Friends' lobbies: also finds friends-only lobbies that the public list
     * never returns. Data arrives as LobbyDataUpdate_t. */
    n = F.FR_GetFriendCount(S.fr, k_EFriendFlagImmediate);
    for (i = 0; i < n && S.n_friend_pending < MAX_FRIEND_LOBBIES; i++) {
        FriendGameInfo_t gi;
        cod2steam_id f = F.FR_GetFriendByIndex(S.fr, i, k_EFriendFlagImmediate);
        memset(&gi, 0, sizeof gi);
        if (!F.FR_GetFriendGamePlayed(S.fr, f, &gi)) continue;
        if ((uint32_t)(gi.m_gameID & 0xFFFFFF) != S.appid || !gi.m_steamIDLobby) continue;
        if (F.MM_RequestLobbyData(S.mm, gi.m_steamIDLobby))
            S.friend_pending[S.n_friend_pending++] = gi.m_steamIDLobby;
    }
}

int cod2steam_browse_state(void) { return S.browse_state; }
int cod2steam_browse_count(void) { return S.active ? S.n_entries : 0; }

int cod2steam_browse_get(int i, cod2steam_lobby_entry *out)
{
    if (!S.active || i < 0 || i >= S.n_entries || !out) return 0;
    *out = S.entries[i];
    return 1;
}

/* ----------------------------------------------------------------- join */
void cod2steam_set_join_mode(int mode) { S.join_mode = mode; }

int cod2steam_join_lobby(cod2steam_id lobby)
{
    if (!lobby) return 0;
    if (!S.active) {
        push_event(COD2STEAM_EV_JOIN_FAILED, lobby, 0, NULL, "Steam is not available");
        return 0;
    }
    S.joining = lobby;
    S.join_call = F.MM_JoinLobby(S.mm, lobby);
    if (!S.join_call) {
        push_event(COD2STEAM_EV_JOIN_FAILED, lobby, 0, NULL, "JoinLobby failed");
        return 0;
    }
    return 1;
}

int cod2steam_join_index(int i)
{
    if (!S.active || i < 0 || i >= S.n_entries) return 0;
    return cod2steam_join_lobby(S.entries[i].lobby);
}

int cod2steam_handle_cmdline(const char *cmdline)
{
    cod2steam_id lobby;
    if (parse_connect(cmdline, &lobby, NULL, 0) != 1) return 0;
    if (S.active) cod2steam_join_lobby(lobby);
    else S.queued_lobby = lobby;
    return 1;
}

static void finish_join(cod2steam_id lobby)
{
    cod2steam_lobby_entry e;
    char addr[64], text[192];
    int own;
    addr[0] = 0;
    if (!read_lobby(lobby, &e)) {
        own = F.MM_GetLobbyOwner(S.mm, lobby) == S.self;
        if (!own) F.MM_LeaveLobby(S.mm, lobby);
        push_event(COD2STEAM_EV_JOIN_FAILED, lobby, 0, NULL, "not a CoD2 Online lobby");
        return;
    }
    own = e.host == S.self;
    if (own) {
        sprintf(addr, "127.0.0.1:%d", atoi(ld(lobby, "port")));
    } else {
        F.MM_LeaveLobby(S.mm, lobby);   /* the lobby is an advert, not a room */
        if (S.join_mode == COD2STEAM_JOIN_AUTO && e.relay && S.nm && tun_running()) {
            unsigned short port = tun_client_open(e.host);
            if (port) sprintf(addr, "127.0.0.1:%u", port);
        }
        if (!addr[0]) cpy(addr, sizeof addr, e.direct_addr[0] ? e.direct_addr : e.lan_addr);
    }
    if (!addr[0]) {
        push_event(COD2STEAM_EV_JOIN_FAILED, lobby, 0, NULL, "host published no reachable address");
        return;
    }
    S.joined_lobby = lobby;
    cpy(S.joined_addr, sizeof S.joined_addr, addr);
    _snprintf(text, sizeof text - 1, "joining %s (%s) via %s", e.hostname, e.map, addr);
    text[sizeof text - 1] = 0;
    push_event(COD2STEAM_EV_CONNECT, lobby, e.password, addr, text);
}

void cod2steam_client_connected(const char *addr, const char *hostname, const char *map)
{
    char b[192];
    if (!S.active) return;
    S.client_connected = 1;
    if (S.hosting) { update_host_presence(); return; }
    _snprintf(b, sizeof b - 1, "Playing %s on %s", map ? map : "", hostname ? hostname : "");
    b[sizeof b - 1] = 0;
    F.FR_SetRichPresence(S.fr, "status", b);
    if (S.joined_lobby && addr && strcmp(addr, S.joined_addr) == 0)
        _snprintf(b, sizeof b - 1, "+connect_lobby %llu", S.joined_lobby);
    else if (addr && *addr && strncmp(addr, "127.", 4) != 0 && strncmp(addr, "localhost", 9) != 0)
        _snprintf(b, sizeof b - 1, "+connect %s", addr);
    else b[0] = 0;
    b[sizeof b - 1] = 0;
    F.FR_SetRichPresence(S.fr, "connect", b[0] ? b : NULL);
}

void cod2steam_client_disconnected(void)
{
    if (!S.active) return;
    S.client_connected = 0;
    tun_client_close();
    S.joined_lobby = 0;
    S.joined_addr[0] = 0;
    if (S.hosting) update_host_presence();
    else F.FR_ClearRichPresence(S.fr);
}

/* ------------------------------------------------------------- dispatch */
static void on_call_result(SteamAPICall_t call, int id, void *data, bool failed)
{
    if (call == S.create_call && id == CB_LobbyCreated) {
        LobbyCreated_t *r = data;
        S.create_call = 0;
        if (!failed && r->m_eResult == k_EResultOK) {
            if (!S.hosting) { F.MM_LeaveLobby(S.mm, r->m_ulSteamIDLobby); return; }
            S.host_lobby = r->m_ulSteamIDLobby;
            S.lobby_type = lobby_type_of(S.hi.friends_only);
            F.MM_SetLobbyJoinable(S.mm, S.host_lobby, true);
            push_lobby_data();
            push_event(COD2STEAM_EV_LOBBY_CREATED, S.host_lobby, 0, NULL, "lobby created");
        } else {
            char b[64];
            sprintf(b, "lobby creation failed (EResult %d), retrying", failed ? -1 : r->m_eResult);
            push_event(COD2STEAM_EV_INFO, 0, 0, NULL, b);
            S.create_retry_at = GetTickCount() + CREATE_RETRY_MS;
        }
    } else if (call == S.list_call && id == CB_LobbyMatchList) {
        LobbyMatchList_t *r = data;
        uint32_t i;
        S.list_call = 0;
        if (failed) { S.browse_state = COD2STEAM_BROWSE_FAILED; return; }
        for (i = 0; i < r->m_nLobbiesMatching; i++)
            add_entry(F.MM_GetLobbyByIndex(S.mm, (int)i), 0);
        sort_entries();
        S.browse_state = COD2STEAM_BROWSE_READY;
        push_event(COD2STEAM_EV_BROWSE_DONE, 0, 0, NULL, NULL);
    } else if (call == S.join_call && id == CB_LobbyEnter) {
        LobbyEnter_t *r = data;
        S.join_call = 0;
        if (failed || r->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess) {
            char b[64];
            sprintf(b, "could not enter lobby (response %u)", failed ? 0u : r->m_EChatRoomEnterResponse);
            push_event(COD2STEAM_EV_JOIN_FAILED, S.joining, 0, NULL, b);
            return;
        }
        finish_join(r->m_ulSteamIDLobby);
    }
}

static void on_callback(int id, void *data)
{
    switch (id) {
    case CB_LobbyDataUpdate: {
        LobbyDataUpdate_t *u = data;
        int i;
        if (u->m_ulSteamIDLobby != u->m_ulSteamIDMember) break;
        for (i = 0; i < S.n_friend_pending; i++) {
            if (S.friend_pending[i] != u->m_ulSteamIDLobby) continue;
            S.friend_pending[i] = S.friend_pending[--S.n_friend_pending];
            if (u->m_bSuccess) {
                add_entry(u->m_ulSteamIDLobby, 1);
                sort_entries();
                if (S.browse_state == COD2STEAM_BROWSE_READY)
                    push_event(COD2STEAM_EV_BROWSE_DONE, 0, 0, NULL, NULL);
            }
            break;
        }
        break;
    }
    case CB_GameLobbyJoinRequested: {
        GameLobbyJoinRequested_t *r = data;
        cod2steam_join_lobby(r->m_steamIDLobby);
        break;
    }
    case CB_GameRichPresenceJoinRequested: {
        GameRichPresenceJoinRequested_t *r = data;
        cod2steam_id lobby;
        char addr[64], conn[257];
        memcpy(conn, r->m_rgchConnect, 256);
        conn[256] = 0;
        switch (parse_connect(conn, &lobby, addr, sizeof addr)) {
        case 1: cod2steam_join_lobby(lobby); break;
        case 2: push_event(COD2STEAM_EV_CONNECT, 0, 0, addr, "joining friend"); break;
        }
        break;
    }
    case CB_SteamNetworkingMessagesSessionRequest: {
        SteamNetworkingIdentity *idp = data;
        cod2steam_id peer = F.ID_GetSteamID64(idp);
        int ok = tun_host_active() &&
                 (!S.hi.friends_only || F.FR_HasFriend(S.fr, peer, k_EFriendFlagImmediate));
        if (!ok && peer == tun_client_peer()) ok = 1;
        if (ok) F.NM_AcceptSessionWithUser(S.nm, idp);
        logf_("steam: P2P session request from %llu %s", peer, ok ? "accepted" : "ignored");
        break;
    }
    case CB_SteamNetworkingMessagesSessionFailed:
        logf_("steam: P2P session failed");
        break;
    }
}

void cod2steam_run_frame(void)
{
    CallbackMsg_t msg;
    DWORD now;
    if (!S.active) return;
    F.MD_RunFrame(S.pipe);
    while (F.MD_GetNextCallback(S.pipe, &msg)) {
        if (msg.m_iCallback == CB_SteamAPICallCompleted) {
            SteamAPICallCompleted_t *c = (SteamAPICallCompleted_t *)msg.m_pubParam;
            uint64_t buf[128];   /* 1 KiB, 8-aligned; our results are <= 24 bytes */
            bool failed = false;
            if (c->m_cubParam <= sizeof buf &&
                F.MD_GetAPICallResult(S.pipe, c->m_hAsyncCall, buf, (int)c->m_cubParam, c->m_iCallback, &failed))
                on_call_result(c->m_hAsyncCall, c->m_iCallback, buf, failed);
        } else {
            on_callback(msg.m_iCallback, msg.m_pubParam);
        }
        F.MD_FreeLastCallback(S.pipe);
    }
    now = GetTickCount();
    if (S.hosting && !S.host_lobby && !S.create_call && S.create_retry_at &&
        (int)(now - S.create_retry_at) >= 0)
        start_create();
    if (S.browse_state == COD2STEAM_BROWSE_PENDING && now - S.list_started > LIST_TIMEOUT_MS) {
        S.list_call = 0;
        S.browse_state = COD2STEAM_BROWSE_FAILED;
        push_event(COD2STEAM_EV_BROWSE_DONE, 0, 0, NULL, "lobby list timed out");
    }
}

/* Exposed for tests only (not in the public header). */
int cod2steam__parse_connect(const char *s, cod2steam_id *lobby, char *addr, size_t cap)
{
    return parse_connect(s, lobby, addr, cap);
}
