/*
 * steamtest - console harness for the CoD2 Online Steam layer (src/steam).
 *
 *   steamtest [--dll <steam_api.dll>] [--online]
 *
 * Always runs (no Steam needed):
 *   1. connect-string parsing
 *   2. UDP relay end-to-end over an in-memory transport (game client socket ->
 *      client tunnel -> transport -> host tunnel -> fake server, and back),
 *      including a second remote peer getting its own server-side port
 *   3. no-DLL and no-Steam fallback: every API call is a safe no-op
 * With --online and a running, logged-in Steam client (never started by us):
 *   4. lobby create, list (finds own lobby), join own lobby -> connect string
 *
 * Console only: no windows, no sound, no input grabbing.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../../src/steam/cod2steam.h"
#include "../../src/steam/tunnel.h"

#pragma comment(lib, "ws2_32.lib")

int cod2steam__parse_connect(const char *s, cod2steam_id *lobby, char *addr, size_t cap);

static int g_fail, g_pass;
#define CHECK(cond, ...) do { if (cond) { g_pass++; printf("  ok   "); } else { g_fail++; printf("  FAIL "); } \
                              printf(__VA_ARGS__); printf("\n"); } while (0)

static void logline(const char *s) { printf("  [log] %s\n", s); }

/* ------------------------------------------------------------ 1. parsing */
static void test_parse(void)
{
    cod2steam_id l;
    char a[64];
    printf("[1] connect string parsing\n");
    CHECK(cod2steam__parse_connect("cod2.exe +connect_lobby 109775241234567890", &l, a, sizeof a) == 1 &&
          l == 109775241234567890ULL, "+connect_lobby <id>");
    CHECK(cod2steam__parse_connect("+connect 1.2.3.4:28960 +set x", &l, a, sizeof a) == 2 &&
          strcmp(a, "1.2.3.4:28960") == 0, "+connect <addr>");
    CHECK(cod2steam__parse_connect("+set fs_game x", &l, a, sizeof a) == 0, "no connect");
    CHECK(cod2steam__parse_connect("+connect_lobby", &l, a, sizeof a) == 0, "+connect_lobby without id");
}

/* ------------------------------------------------- 2. relay over a mock */
#define ID_CLIENT 0x1100001000000001ULL
#define ID_HOST   0x1100001000000002ULL
#define ID_PEER2  0x1100001000000003ULL

typedef struct mmsg { uint64_t from; int len; char data[2048]; } mmsg;
static struct {
    CRITICAL_SECTION cs;
    mmsg q[256]; int head, tail;
    int sent_to_peer2;
    char last_to_peer2[2048]; int last_to_peer2_len;
} M;

static void mq_push(uint64_t from, const void *d, int len)
{
    EnterCriticalSection(&M.cs);
    M.q[M.head].from = from;
    M.q[M.head].len = len;
    memcpy(M.q[M.head].data, d, len);
    M.head = (M.head + 1) % 256;
    LeaveCriticalSection(&M.cs);
}

/* One process plays both ends: what the client sends to HOST comes back in
 * as "from CLIENT", what the host sends to CLIENT comes back "from HOST". */
static int m_send(void *ctx, uint64_t peer, const void *d, int len)
{
    (void)ctx;
    if (len > 2048) return 0;
    if (peer == ID_HOST) mq_push(ID_CLIENT, d, len);
    else if (peer == ID_CLIENT) mq_push(ID_HOST, d, len);
    else if (peer == ID_PEER2) {
        EnterCriticalSection(&M.cs);
        M.sent_to_peer2++;
        memcpy(M.last_to_peer2, d, len);
        M.last_to_peer2_len = len;
        LeaveCriticalSection(&M.cs);
    } else return 0;
    return 1;
}

static int m_recv(void *ctx, uint64_t *peer, void *buf, int cap)
{
    int n = 0;
    (void)ctx;
    EnterCriticalSection(&M.cs);
    if (M.tail != M.head) {
        mmsg *m = &M.q[M.tail];
        M.tail = (M.tail + 1) % 256;
        if (m->len > cap) n = -1;
        else { memcpy(buf, m->data, m->len); n = m->len; *peer = m->from; }
    }
    LeaveCriticalSection(&M.cs);
    return n;
}

static void m_close(void *ctx, uint64_t peer) { (void)ctx; (void)peer; }

static SOCKET bind_loopback(unsigned short *port)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a;
    int len = sizeof a;
    DWORD tmo = 50;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, (struct sockaddr *)&a, sizeof a);
    getsockname(s, (struct sockaddr *)&a, &len);
    *port = ntohs(a.sin_port);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof tmo);
    return s;
}

static void send_to(SOCKET s, unsigned short port, const char *d, int len)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    sendto(s, d, len, 0, (struct sockaddr *)&a, sizeof a);
}

/* Fake CoD2 server: echoes "echo:" + payload to whoever sent it. */
static int server_pump(SOCKET srv, unsigned short *last_from_port)
{
    char buf[2048];
    struct sockaddr_in from;
    int fl = sizeof from, n, k = 0;
    while ((n = recvfrom(srv, buf + 5, sizeof buf - 5, 0, (struct sockaddr *)&from, &fl)) > 0) {
        memcpy(buf, "echo:", 5);
        sendto(srv, buf, n + 5, 0, (struct sockaddr *)&from, fl);
        if (last_from_port) *last_from_port = ntohs(from.sin_port);
        fl = sizeof from;
        k++;
    }
    return k;
}

static void test_relay(void)
{
    WSADATA wd;
    tun_transport t = { NULL, m_send, m_recv, m_close };
    unsigned short srv_port, game_port, tun_port, p1 = 0, p2 = 0;
    SOCKET srv, game;
    char buf[2048], big[1400];
    int i, got = 0, n, rtt_ok = 0;
    LARGE_INTEGER f, t0, t1;
    double worst = 0;
    tun_stats st;

    printf("[2] UDP relay over in-memory transport\n");
    WSAStartup(MAKEWORD(2, 2), &wd);
    InitializeCriticalSection(&M.cs);
    srv = bind_loopback(&srv_port);
    { u_long nb = 1; ioctlsocket(srv, FIONBIO, &nb); }
    game = bind_loopback(&game_port);

    CHECK(tun_start(&t), "worker started");
    CHECK(tun_host_open(srv_port), "host relay -> 127.0.0.1:%u", srv_port);
    tun_port = tun_client_open(ID_HOST);
    CHECK(tun_port != 0, "client tunnel on 127.0.0.1:%u", tun_port);

    QueryPerformanceFrequency(&f);
    for (i = 0; i < 200; i++) {
        char msg[64];
        int len = sprintf(msg, "pkt%03d", i);
        QueryPerformanceCounter(&t0);
        send_to(game, tun_port, msg, len);
        /* serve until the echo comes back */
        for (n = 0; n < 20000; n++) {
            server_pump(srv, &p1);
            {
                u_long avail = 0;
                ioctlsocket(game, FIONREAD, &avail);
                if (avail) break;
            }
            SwitchToThread();
        }
        n = recv(game, buf, sizeof buf, 0);
        QueryPerformanceCounter(&t1);
        if (n == len + 5 && memcmp(buf, "echo:", 5) == 0 && memcmp(buf + 5, msg, len) == 0) {
            double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
            got++;
            if (ms > worst) worst = ms;
            if (ms < 5) rtt_ok++;
        }
    }
    CHECK(got == 200, "200/200 round trips game->server->game (%d ok)", got);
    printf("       worst round trip %.2f ms (%d of 200 under 5 ms)\n", worst, rtt_ok);

    /* full-size datagram */
    for (i = 0; i < (int)sizeof big; i++) big[i] = (char)(i * 7);
    send_to(game, tun_port, big, sizeof big);
    for (n = 0; n < 200 && !server_pump(srv, NULL); n++) Sleep(1);
    n = recv(game, buf, sizeof buf, 0);
    CHECK(n == (int)sizeof big + 5 && memcmp(buf + 5, big, sizeof big) == 0, "1400-byte datagram intact");

    /* second remote peer gets its own server-side socket */
    {
        char m[] = "Shello2";
        mq_push(ID_PEER2, m, (int)sizeof m - 1);
        for (n = 0; n < 200; n++) { if (server_pump(srv, &p2)) break; Sleep(1); }
        for (n = 0; n < 200 && !M.sent_to_peer2; n++) Sleep(1);
        CHECK(p2 && p2 != p1, "peer2 seen by server on its own port (%u vs %u)", p2, p1);
        CHECK(M.sent_to_peer2 == 1 && M.last_to_peer2_len == 12 && M.last_to_peer2[0] == 'C' &&
              memcmp(M.last_to_peer2 + 1, "echo:hello2", 11) == 0, "reply routed back to peer2 only");
    }

    /* junk / wrong-direction messages are dropped */
    {
        char m[] = "Cspoof";
        tun_get_stats(&st);
        n = st.dropped;
        mq_push(ID_PEER2, m, (int)sizeof m - 1);   /* 'C' from a non-host peer */
        Sleep(30);
        tun_get_stats(&st);
        CHECK(st.dropped == (uint32_t)n + 1, "client-bound packet from non-host peer dropped");
    }

    tun_get_stats(&st);
    printf("       stats: c_out=%u c_in=%u h_in=%u h_out=%u peers=%u dropped=%u\n",
           st.c_game_to_peer, st.c_peer_to_game, st.h_peer_to_server, st.h_server_to_peer, st.h_peers, st.dropped);
    CHECK(st.h_peers == 2, "2 host-side peers");
    tun_client_close();
    tun_host_close();
    tun_get_stats(&st);
    CHECK(st.h_peers == 0, "host relay closed");
    tun_stop();
    CHECK(!tun_running(), "worker stopped");
    closesocket(srv);
    closesocket(game);
    WSACleanup();
}

/* ------------------------------------------------------- 3. fallback path */
static void exercise_noop(const char *what)
{
    cod2steam_server_info si;
    cod2steam_lobby_entry e;
    cod2steam_event ev;
    int i, failed = 0;
    memset(&si, 0, sizeof si);
    strcpy(si.hostname, "test"); strcpy(si.map, "mp_toujane"); strcpy(si.gametype, "tdm");
    si.port = 28960; si.max_players = 16;
    cod2steam_host_begin(&si);
    cod2steam_host_update(&si);
    cod2steam_invite_overlay();
    cod2steam_browse_refresh();
    cod2steam_client_connected("1.2.3.4:28960", "x", "mp_carentan");
    for (i = 0; i < 5; i++) cod2steam_run_frame();
    CHECK(cod2steam_browse_state() == COD2STEAM_BROWSE_FAILED, "%s: browse -> FAILED", what);
    CHECK(cod2steam_browse_count() == 0 && !cod2steam_browse_get(0, &e), "%s: no entries", what);
    CHECK(cod2steam_host_lobby() == 0 && cod2steam_local_id() == 0, "%s: no lobby / id", what);
    CHECK(cod2steam_join_lobby(1234) == 0, "%s: join refused", what);
    while (cod2steam_poll_event(&ev)) if (ev.type == COD2STEAM_EV_JOIN_FAILED) failed++;
    CHECK(failed == 1, "%s: JOIN_FAILED event", what);
    CHECK(cod2steam_persona_name()[0] == 0, "%s: empty persona", what);
    cod2steam_client_disconnected();
    cod2steam_host_end();
    cod2steam_shutdown();
}

static void test_fallback(const char *dll, int *steam_up)
{
    cod2steam_init_params p;
    char cache[MAX_PATH], f[MAX_PATH];
    printf("[3] fallback without Steam\n");

    GetTempPathA(sizeof cache, cache);
    strcat(cache, "cod2steam_test");
    memset(&p, 0, sizeof p);
    p.mod_version = "test";
    p.log = logline;
    p.cache_dir = cache;

    p.steam_api_path = "Z:\\does\\not\\exist\\steam_api.dll";
    CHECK(cod2steam_init(&p) == 0 && !cod2steam_active(), "missing DLL -> init 0 (%s)", cod2steam_status());
    exercise_noop("no dll");

    sprintf(f, "%s\\steam_appid.txt", cache);
    {
        FILE *fp = fopen(f, "r");
        char b[16] = { 0 };
        if (fp) { fgets(b, sizeof b, fp); fclose(fp); }
        CHECK(strcmp(b, "480") == 0, "steam_appid.txt=480 written to cache dir");
        GetEnvironmentVariableA("SteamAppId", b, sizeof b);
        CHECK(strcmp(b, "480") == 0, "SteamAppId env = 480");
    }

    CHECK(cod2steam_handle_cmdline("game.exe +connect_lobby 109775240000000001") == 1,
          "+connect_lobby queued before init");

    p.steam_api_path = dll;
    *steam_up = cod2steam_init(&p);
    printf("       real DLL: init=%d status=\"%s\"\n", *steam_up, cod2steam_status());
    if (!*steam_up) {
        CHECK(!cod2steam_active(), "Steam unavailable -> offline mode");
        exercise_noop("no steam");
    }
}

/* ---------------------------------------------------------- 4. online path */
static int wait_event(int type, cod2steam_event *out, DWORD ms)
{
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < ms) {
        cod2steam_run_frame();
        while (cod2steam_poll_event(out)) {
            if (out->type == type) return 1;
            printf("       event %d %s %s\n", out->type, out->addr, out->text);
        }
        Sleep(15);
    }
    return 0;
}

static void test_online(void)
{
    cod2steam_server_info si;
    cod2steam_event ev;
    cod2steam_lobby_entry e;
    int i, found = -1;
    char want[32];

    printf("[4] online (Steam running)\n");
    /* the queued +connect_lobby id is bogus; expect a JOIN_FAILED */
    CHECK(wait_event(COD2STEAM_EV_JOIN_FAILED, &ev, 15000), "bogus queued lobby -> JOIN_FAILED (%s)", ev.text);

    memset(&si, 0, sizeof si);
    strcpy(si.hostname, "^1steamtest"); strcpy(si.map, "mp_toujane"); strcpy(si.gametype, "tdm");
    si.players = 1; si.max_players = 16; si.port = 28960; si.friends_only = 0;
    cod2steam_host_begin(&si);
    CHECK(wait_event(COD2STEAM_EV_LOBBY_CREATED, &ev, 20000), "lobby created %llu", cod2steam_host_lobby());
    si.players = 3;
    cod2steam_host_update(&si);

    /* Steam's lobby search index lags a few seconds behind CreateLobby/SetLobbyData:
     * refresh up to 6 times, 3 s apart. */
    {
        int attempt, ready = 0;
        for (attempt = 0; attempt < 6 && found < 0; attempt++) {
            if (attempt) { DWORD t0 = GetTickCount(); while (GetTickCount() - t0 < 3000) { cod2steam_run_frame(); Sleep(20); } }
            cod2steam_browse_refresh();
            ready = wait_event(COD2STEAM_EV_BROWSE_DONE, &ev, 20000) && cod2steam_browse_state() == COD2STEAM_BROWSE_READY;
            for (i = 0; cod2steam_browse_get(i, &e); i++) {
                printf("       #%d %s %s %s %d/%d ping=%d friend=%d ver=%s relay=%d\n", i, e.hostname, e.map,
                       e.gametype, e.players, e.max_players, e.ping_ms, e.friend_lobby, e.version, e.relay);
                if (e.lobby == cod2steam_host_lobby()) found = i;
            }
            printf("       refresh %d: %d entries\n", attempt + 1, cod2steam_browse_count());
        }
        CHECK(ready, "lobby list ready (%d entries)", cod2steam_browse_count());
    }
    CHECK(found >= 0, "own lobby in list");
    if (found >= 0) {
        cod2steam_browse_get(found, &e);
        CHECK(e.players == 3 && e.max_players == 16 && strcmp(e.map, "mp_toujane") == 0, "lobby data round-trips");
    }
    /* invite only (steam_lobbytype private): private lobby, never listed (priv=1), still joinable by id (a Steam invite) */
    si.friends_only = 2;
    cod2steam_host_update(&si);
    {
        int attempt, listed = 0;
        for (attempt = 0; attempt < 3; attempt++) {
            DWORD t0 = GetTickCount(); while (GetTickCount() - t0 < 3000) { cod2steam_run_frame(); Sleep(20); }
            cod2steam_browse_refresh();
            wait_event(COD2STEAM_EV_BROWSE_DONE, &ev, 20000);
            listed = 0;
            for (i = 0; cod2steam_browse_get(i, &e); i++) if (e.lobby == cod2steam_host_lobby()) listed = 1;
        }
        CHECK(!listed, "invite-only lobby is not in the lobby list");
    }
    cod2steam_join_lobby(cod2steam_host_lobby());
    sprintf(want, "127.0.0.1:%u", si.port);
    CHECK(wait_event(COD2STEAM_EV_CONNECT, &ev, 15000) && strcmp(ev.addr, want) == 0,
          "join own lobby -> connect %s", ev.addr);
    printf("       P2P loopback to self is not supported by Steam; two accounts are needed (see docs/STEAM.md)\n");
    cod2steam_host_end();
    cod2steam_shutdown();
}

int main(int argc, char **argv)
{
    const char *dll = NULL;
    char def[MAX_PATH];
    int online = 0, i, steam_up = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dll") && i + 1 < argc) dll = argv[++i];
        else if (!strcmp(argv[i], "--online")) online = 1;
    }
    if (!dll) {
        /* exe lives in <repo>\build\steam\ */
        char *p;
        GetModuleFileNameA(NULL, def, sizeof def);
        for (i = 0; i < 3 && (p = strrchr(def, '\\')) != NULL; i++) *p = 0;
        strcat(def, "\\third_party\\steamworks\\redistributable_bin\\steam_api.dll");
        dll = def;
    }
    printf("steamtest: dll=%s\n", dll);

    test_parse();
    test_relay();
    test_fallback(dll, &steam_up);
    if (steam_up && online) test_online();
    else if (steam_up) { printf("[4] skipped (Steam up; pass --online to create a real lobby)\n"); cod2steam_shutdown(); }
    else printf("[4] skipped: Steam client not running -> ONLINE PATH UNVERIFIED\n");

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
