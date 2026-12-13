/*
 * cod2steam.h - Steam layer for CoD2 Online (lobbies, server browser, invites,
 * rich presence, P2P relay). Plain C API, __cdecl, single-threaded: call
 * everything from the game's main thread. See docs/STEAM.md.
 *
 * If steam_api.dll is missing or the Steam client is not running,
 * cod2steam_init() returns 0 and every other function is a harmless no-op
 * (getters return 0 / empty), so LAN and direct-IP play are unaffected.
 */
#ifndef COD2_STEAM_H
#define COD2_STEAM_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long long cod2steam_id;   /* SteamID64 / lobby id */

typedef struct cod2steam_init_params {
    const char *mod_version;     /* e.g. "0.1.0"; stored in lobby key "ver" */
    unsigned    app_id;          /* 0 -> 480 (Spacewar) */
    const char *steam_api_path;  /* full path to steam_api.dll; NULL -> "steam_api.dll" via default search */
    const char *cache_dir;       /* optional; steam_appid.txt is written here (never in the game dir) */
    void      (*log)(const char *line); /* optional, lines without trailing newline */
} cod2steam_init_params;

/* Returns 1 when Steam is up and logged on, 0 for the no-op fallback. */
int          cod2steam_init(const cod2steam_init_params *p);
void         cod2steam_shutdown(void);
void         cod2steam_run_frame(void);   /* every frame (client) / every server frame */
int          cod2steam_active(void);
const char  *cod2steam_status(void);      /* one-line status for the UI / console */
const char  *cod2steam_persona_name(void);/* "" if inactive */
cod2steam_id cod2steam_local_id(void);

/* ---------------------------------------------------------------- hosting */
typedef struct cod2steam_server_info {
    char           hostname[64];   /* raw sv_hostname (colour codes allowed) */
    char           map[64];        /* mapname, e.g. "mp_toujane" */
    char           gametype[32];   /* g_gametype, e.g. "tdm" */
    int            players;
    int            max_players;
    int            password;       /* 1 if g_password set */
    int            dedicated;      /* 1 = dedicated server the player hosts */
    int            friends_only;   /* 0 = public, 1 = friends-only lobby, 2 = invite only (private lobby) */
    unsigned short port;           /* server UDP port (net_port) */
    char           public_addr[64];/* optional "a.b.c.d:port" if known (cvar), else "" */
    char           lan_addr[64];   /* optional; "" -> auto-detected LAN IPv4 + port */
} cod2steam_server_info;

/* Call when the local player starts a listen server or (as a client) is on a
 * server they host. Creates the lobby asynchronously, enables the P2P relay
 * to 127.0.0.1:port and sets rich presence. Calling again = update. */
void         cod2steam_host_begin(const cod2steam_server_info *info);
/* Map change / player count change. Cheap; only changed keys are written. */
void         cod2steam_host_update(const cod2steam_server_info *info);
/* Server shut down or player disconnected: leave lobby, stop relay. */
void         cod2steam_host_end(void);
cod2steam_id cod2steam_host_lobby(void);   /* 0 while not (yet) created */
void         cod2steam_invite_overlay(void);/* Steam overlay invite dialog for our lobby */

/* ----------------------------------------------------------------- browse */
#define COD2STEAM_BROWSE_IDLE    0
#define COD2STEAM_BROWSE_PENDING 1
#define COD2STEAM_BROWSE_READY   2
#define COD2STEAM_BROWSE_FAILED  3

typedef struct cod2steam_lobby_entry {
    cod2steam_id lobby;
    cod2steam_id host;
    char hostname[64];
    char host_persona[64];
    char map[64];
    char gametype[32];
    char version[24];
    char direct_addr[64];   /* public ip:port or "" */
    char lan_addr[64];      /* lan ip:port or "" */
    int  players, max_players;
    int  password;
    int  dedicated;
    int  friend_lobby;      /* host is a Steam friend */
    int  version_match;     /* version == our mod_version */
    int  relay;             /* host accepts P2P relay */
    int  ping_ms;           /* estimate, -1 if unknown */
} cod2steam_lobby_entry;

void cod2steam_browse_refresh(void);       /* async; friends' lobbies first */
int  cod2steam_browse_state(void);
int  cod2steam_browse_count(void);
int  cod2steam_browse_get(int index, cod2steam_lobby_entry *out); /* 1 ok */

/* ------------------------------------------------------------------- join */
#define COD2STEAM_JOIN_AUTO   0  /* relay if host offers it, else direct, else LAN */
#define COD2STEAM_JOIN_DIRECT 1  /* direct/LAN address only */
void cod2steam_set_join_mode(int mode);

/* Async; result arrives as COD2STEAM_EV_CONNECT or COD2STEAM_EV_JOIN_FAILED. */
int  cod2steam_join_lobby(cod2steam_id lobby);
int  cod2steam_join_index(int browse_index);
/* Parses "+connect_lobby <id>" from a command line (Steam's lobby-launch
 * form). May be called before init: the join is queued and starts once Steam
 * is up. Returns 1 if a lobby id was found. ("+connect <addr>" stays the
 * game's own business.) */
int  cod2steam_handle_cmdline(const char *cmdline);

/* Tell us about the game's own connection state (rich presence, relay life). */
void cod2steam_client_connected(const char *addr, const char *hostname, const char *map);
void cod2steam_client_disconnected(void);

/* ----------------------------------------------------------------- events */
#define COD2STEAM_EV_NONE          0
#define COD2STEAM_EV_CONNECT       1  /* execute "connect <addr>" (prompt password if flagged) */
#define COD2STEAM_EV_JOIN_FAILED   2  /* text = reason */
#define COD2STEAM_EV_LOBBY_CREATED 3  /* lobby = our hosted lobby */
#define COD2STEAM_EV_BROWSE_DONE   4  /* list changed; re-read entries */
#define COD2STEAM_EV_INFO          5  /* text for the console */

typedef struct cod2steam_event {
    int          type;
    cod2steam_id lobby;
    int          password;      /* CONNECT: server needs a password */
    char         addr[64];      /* CONNECT: e.g. "127.0.0.1:41234" or "1.2.3.4:28960" */
    char         text[192];
} cod2steam_event;

int  cod2steam_poll_event(cod2steam_event *out);  /* 1 if an event was returned */

/* -------------------------------------------------------------- utilities */
/* "a.b.c.d" of the first private/LAN IPv4 of this machine, "" if none. */
const char *cod2steam_lan_ip(void);

#ifdef __cplusplus
}
#endif
#endif
