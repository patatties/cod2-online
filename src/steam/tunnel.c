/* tunnel.c - see tunnel.h */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mswsock.h>
#include <mmsystem.h>
#include <string.h>
#include "tunnel.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winmm.lib")

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#define TUN_MAX_PEERS   64
#define TUN_BUF         (16384 + 64)
#define TUN_IDLE_MS     120000u

typedef struct host_peer {
    uint64_t id;
    SOCKET   s;
    DWORD    last;
} host_peer;

static struct {
    CRITICAL_SECTION lock;
    int              lock_init;
    HANDLE           thread;
    volatile LONG    quit;
    int              wsa;
    tun_transport    tr;

    /* client */
    SOCKET           c_sock;
    uint64_t         c_peer;
    struct sockaddr_in c_game;   /* learned from first packet */
    int              c_have_game;

    /* host */
    int              h_active;
    unsigned short   h_port;
    host_peer        peers[TUN_MAX_PEERS];

    tun_stats        st;
} T = { 0 };

static SOCKET udp_loopback_socket(unsigned short connect_port)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a;
    u_long nb = 1;
    BOOL off = FALSE;
    DWORD ret = 0;
    int bufsz = 256 * 1024;
    if (s == INVALID_SOCKET) return s;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { closesocket(s); return INVALID_SOCKET; }
    ioctlsocket(s, FIONBIO, &nb);
    /* Don't let an ICMP port-unreachable kill recvfrom with WSAECONNRESET. */
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &ret, NULL, NULL);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&bufsz, sizeof bufsz);
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&bufsz, sizeof bufsz);
    if (connect_port) {
        a.sin_port = htons(connect_port);
        if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { closesocket(s); return INVALID_SOCKET; }
    }
    return s;
}

static unsigned short sock_port(SOCKET s)
{
    struct sockaddr_in a;
    int len = sizeof a;
    if (getsockname(s, (struct sockaddr *)&a, &len) != 0) return 0;
    return ntohs(a.sin_port);
}

static host_peer *host_find(uint64_t id, int create)
{
    int i, free_i = -1;
    for (i = 0; i < TUN_MAX_PEERS; i++) {
        if (T.peers[i].s != INVALID_SOCKET && T.peers[i].s != 0 && T.peers[i].id == id) return &T.peers[i];
        if ((T.peers[i].s == INVALID_SOCKET || T.peers[i].s == 0) && free_i < 0) free_i = i;
    }
    if (!create || free_i < 0) return NULL;
    T.peers[free_i].s = udp_loopback_socket(T.h_port);
    if (T.peers[free_i].s == INVALID_SOCKET) { T.peers[free_i].s = 0; return NULL; }
    T.peers[free_i].id = id;
    T.peers[free_i].last = GetTickCount();
    T.st.h_peers++;
    return &T.peers[free_i];
}

static void host_drop(host_peer *p, int tell_transport)
{
    if (!p->s) return;
    closesocket(p->s);
    p->s = 0;
    if (tell_transport && T.tr.close_peer) T.tr.close_peer(T.tr.ctx, p->id);
    p->id = 0;
    if (T.st.h_peers) T.st.h_peers--;
}

/* One pump iteration. Caller holds the lock. Returns work done. */
static int pump(char *buf)
{
    int work = 0, n, i, guard;
    uint64_t peer;

    /* Steam -> local sockets */
    for (guard = 0; guard < 256 && T.tr.recv; guard++) {
        n = T.tr.recv(T.tr.ctx, &peer, buf, TUN_BUF);
        if (n == 0) break;
        if (n < 0 || n < 2) { T.st.dropped++; continue; }
        work++;
        if (buf[0] == 'C') {
            if (T.c_sock && peer == T.c_peer && T.c_have_game) {
                sendto(T.c_sock, buf + 1, n - 1, 0, (struct sockaddr *)&T.c_game, sizeof T.c_game);
                T.st.c_peer_to_game++;
            } else T.st.dropped++;
        } else if (buf[0] == 'S') {
            host_peer *hp = T.h_active ? host_find(peer, 1) : NULL;
            if (hp) {
                send(hp->s, buf + 1, n - 1, 0);
                hp->last = GetTickCount();
                T.st.h_peer_to_server++;
            } else T.st.dropped++;
        } else T.st.dropped++;
    }

    /* client socket -> host */
    if (T.c_sock) {
        for (guard = 0; guard < 256; guard++) {
            struct sockaddr_in from;
            int fl = sizeof from;
            n = recvfrom(T.c_sock, buf + 1, TUN_BUF - 1, 0, (struct sockaddr *)&from, &fl);
            if (n < 0) break;
            if (from.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) { T.st.dropped++; continue; }
            T.c_game = from;
            T.c_have_game = 1;
            buf[0] = 'S';
            if (T.tr.send && T.tr.send(T.tr.ctx, T.c_peer, buf, n + 1)) T.st.c_game_to_peer++;
            else T.st.dropped++;
            work++;
        }
    }

    /* host sockets -> peers, plus idle expiry */
    if (T.h_active) {
        DWORD now = GetTickCount();
        for (i = 0; i < TUN_MAX_PEERS; i++) {
            host_peer *hp = &T.peers[i];
            if (!hp->s) continue;
            for (guard = 0; guard < 256; guard++) {
                n = recv(hp->s, buf + 1, TUN_BUF - 1, 0);
                if (n < 0) break;
                buf[0] = 'C';
                if (T.tr.send && T.tr.send(T.tr.ctx, hp->id, buf, n + 1)) T.st.h_server_to_peer++;
                else T.st.dropped++;
                work++;
            }
            if (now - hp->last > TUN_IDLE_MS) host_drop(hp, 1);
        }
    }
    return work;
}

static DWORD WINAPI worker(LPVOID unused)
{
    static char buf[TUN_BUF];
    (void)unused;
    while (!T.quit) {
        fd_set rd;
        int nsock = 0, i, work;
        struct timeval tv = { 0, 1000 };

        EnterCriticalSection(&T.lock);
        work = pump(buf);
        FD_ZERO(&rd);
        if (T.c_sock) { FD_SET(T.c_sock, &rd); nsock++; }
        for (i = 0; i < TUN_MAX_PEERS; i++)
            if (T.peers[i].s) { FD_SET(T.peers[i].s, &rd); nsock++; }
        LeaveCriticalSection(&T.lock);

        if (work) continue;
        /* Steam messages have no socket to wait on; poll at ~1 ms (the game
         * sets timeBeginPeriod(1), so this is real ms resolution in-game). */
        if (nsock) select(0, &rd, NULL, NULL, &tv);
        else Sleep(T.c_sock || T.h_active ? 1 : 10);
    }
    return 0;
}

int tun_start(const tun_transport *t)
{
    WSADATA wd;
    if (T.thread) return 1;
    if (!T.lock_init) { InitializeCriticalSection(&T.lock); T.lock_init = 1; }
    if (!T.wsa) { if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return 0; T.wsa = 1; }
    T.tr = *t;
    timeBeginPeriod(1);   /* 1 ms select/Sleep granularity for the pump */
    T.quit = 0;
    T.thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    return T.thread != NULL;
}

int tun_running(void) { return T.thread != NULL; }

void tun_stop(void)
{
    if (!T.thread) return;
    tun_client_close();
    tun_host_close();
    InterlockedExchange(&T.quit, 1);
    WaitForSingleObject(T.thread, 5000);
    CloseHandle(T.thread);
    timeEndPeriod(1);
    T.thread = NULL;
    if (T.wsa) { WSACleanup(); T.wsa = 0; }
}

unsigned short tun_client_open(uint64_t host_peer_id)
{
    unsigned short port = 0;
    if (!T.thread) return 0;
    tun_client_close();
    EnterCriticalSection(&T.lock);
    T.c_sock = udp_loopback_socket(0);
    if (T.c_sock == INVALID_SOCKET) T.c_sock = 0;
    if (T.c_sock) {
        T.c_peer = host_peer_id;
        T.c_have_game = 0;
        port = sock_port(T.c_sock);
    }
    LeaveCriticalSection(&T.lock);
    return port;
}

void tun_client_close(void)
{
    uint64_t peer = 0;
    if (!T.lock_init) return;
    EnterCriticalSection(&T.lock);
    if (T.c_sock) {
        closesocket(T.c_sock);
        T.c_sock = 0;
        peer = T.c_peer;
        T.c_peer = 0;
        T.c_have_game = 0;
    }
    LeaveCriticalSection(&T.lock);
    if (peer && T.tr.close_peer) T.tr.close_peer(T.tr.ctx, peer);
}

uint64_t tun_client_peer(void) { return T.c_sock ? T.c_peer : 0; }

int tun_host_open(unsigned short server_port)
{
    if (!T.thread || !server_port) return 0;
    EnterCriticalSection(&T.lock);
    if (T.h_active && T.h_port != server_port) {
        int i;
        for (i = 0; i < TUN_MAX_PEERS; i++) host_drop(&T.peers[i], 1);
    }
    T.h_port = server_port;
    T.h_active = 1;
    LeaveCriticalSection(&T.lock);
    return 1;
}

void tun_host_close(void)
{
    int i;
    if (!T.lock_init) return;
    EnterCriticalSection(&T.lock);
    for (i = 0; i < TUN_MAX_PEERS; i++) host_drop(&T.peers[i], 1);
    T.h_active = 0;
    T.h_port = 0;
    LeaveCriticalSection(&T.lock);
}

int tun_host_active(void) { return T.h_active; }

void tun_get_stats(tun_stats *out)
{
    if (!T.lock_init) { memset(out, 0, sizeof *out); return; }
    EnterCriticalSection(&T.lock);
    *out = T.st;
    LeaveCriticalSection(&T.lock);
}
