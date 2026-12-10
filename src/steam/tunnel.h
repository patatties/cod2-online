/*
 * tunnel.h - UDP <-> Steam P2P relay for CoD2 game traffic.
 *
 * Client side: a UDP socket on 127.0.0.1:<ephemeral>. The game connects to it;
 * every datagram is sent to the host's SteamID over the transport, and
 * datagrams from the host are sent back to the game.
 *
 * Host side: for every remote peer a UDP socket on 127.0.0.1:<ephemeral> that
 * is connect()ed to 127.0.0.1:<server port>. The game server therefore sees
 * each remote player as a distinct 127.0.0.1:<port> client. Only the local
 * server port is reachable through the tunnel (no open proxy).
 *
 * Wire format over the transport: 1 byte kind ('S' = to server, 'C' = to
 * client) + the raw CoD2 datagram.
 *
 * The transport is abstract so the relay logic can be tested without Steam;
 * cod2steam.c plugs in ISteamNetworkingMessages. A worker thread pumps both
 * directions (the game frame rate must not add latency).
 */
#ifndef COD2_STEAM_TUNNEL_H
#define COD2_STEAM_TUNNEL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tun_transport {
    void *ctx;
    /* Send one datagram to peer. Return 1 on success. Thread: worker. */
    int  (*send)(void *ctx, uint64_t peer, const void *data, int len);
    /* Receive one datagram. Return its length, 0 if none queued, -1 if one
     * was dropped (too big). Thread: worker. */
    int  (*recv)(void *ctx, uint64_t *peer, void *buf, int cap);
    /* Forget a peer (session close). Thread: worker or caller of tun_*_close. */
    void (*close_peer)(void *ctx, uint64_t peer);
} tun_transport;

typedef struct tun_stats {
    uint32_t c_game_to_peer, c_peer_to_game;   /* client side datagrams */
    uint32_t h_peer_to_server, h_server_to_peer; /* host side datagrams */
    uint32_t h_peers;                          /* active host-side peers */
    uint32_t dropped;
} tun_stats;

/* Start/stop the worker. tun_start copies *t. Returns 1 on success. */
int  tun_start(const tun_transport *t);
void tun_stop(void);
int  tun_running(void);

/* Client: open a local port that relays to host_peer. Returns the local port
 * (host order) or 0 on failure. Replaces any earlier client tunnel. */
unsigned short tun_client_open(uint64_t host_peer);
void tun_client_close(void);
uint64_t tun_client_peer(void);

/* Host: relay remote peers to 127.0.0.1:server_port. Returns 1 on success. */
int  tun_host_open(unsigned short server_port);
void tun_host_close(void);
int  tun_host_active(void);

void tun_get_stats(tun_stats *out);

#ifdef __cplusplus
}
#endif
#endif
