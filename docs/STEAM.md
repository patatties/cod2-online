# Steam layer (src/steam)

Lobbies, server browser, invites, rich presence and a P2P relay for CoD2 Online, on
Spacewar (AppID 480). Plain C, no SDK headers, `steam_api.dll` loaded at runtime.
If the DLL is missing or the Steam client isn't running, everything becomes a no-op
and LAN/IP play keeps working.

## Files

| Path | What |
|---|---|
| `src/steam/cod2steam.h` | Public C API (the only header the patch DLL includes) |
| `src/steam/cod2steam.c` | Init, manual callback dispatch, lobbies, browse, join, presence |
| `src/steam/tunnel.h/.c` | UDP <-> Steam P2P relay (transport-agnostic, worker thread) |
| `src/steam/steam_flat.h` | Hand-declared flat API subset, callback ids, struct layouts |
| `src/steam/build.bat` | Builds `build\steam\cod2steam.lib` + `build\steam\steamtest.exe` (`build.bat test` also runs it) |
| `tests/steam/steamtest.c` | Console test harness |

Build: `src\steam\build.bat` (MSVC 2022 x86, `/MT`, `/std:c11`). The patch DLL either links
`build\steam\cod2steam.lib` (+ `ws2_32.lib winmm.lib`, pulled in by `#pragma comment`) or
compiles `cod2steam.c` and `tunnel.c` into its own build with `/std:c11`.

Runtime: `steam_api.dll` (from `third_party/steamworks/redistributable_bin`, gitignored) must ship
next to the patch DLL/launcher; pass its full path in `steam_api_path`.

## AppID

`cod2steam_init` sets the `SteamAppId` and `SteamGameId` environment variables (default 480)
before `SteamAPI_InitFlat`, and writes `steam_appid.txt` into `cache_dir`
(use `%USERPROFILE%\Documents\My Games\CoD2-Online\steam`). Nothing is written to the game folder.
We never start Steam: if `SteamAPI_IsSteamRunning()` is false we don't call init.

## API (cod2steam.h)

All calls on the game's main thread. Every function is safe when inactive.

| Call | When the DLL calls it |
|---|---|
| `cod2steam_init(&params)` | Once at startup (after the mod version is known). Returns 1 if online. Retry is allowed later (e.g. Steam started after the game). |
| `cod2steam_handle_cmdline(GetCommandLineA())` | At startup, before or after init. Picks up `+connect_lobby <id>`. |
| `cod2steam_run_frame()` | Every client frame, and every server frame on a dedicated server. Cheap. |
| `cod2steam_poll_event(&ev)` | After `run_frame`, in a loop. See events below. |
| `cod2steam_host_begin(&info)` | Local listen server finished spawning (`SV_SpawnServer`), or the player is connected to a dedicated server running on this machine. |
| `cod2steam_host_update(&info)` | Map change and every ~2 s (player count). Only changed lobby keys are written. |
| `cod2steam_host_end()` | Server shut down / host disconnected. Leaves the lobby, stops the relay. |
| `cod2steam_client_connected(addr, hostname, map)` | Client reached CA_ACTIVE (sets rich presence). |
| `cod2steam_client_disconnected()` | Client disconnected (closes the client relay port). |
| `cod2steam_browse_refresh()` / `_state()` / `_count()` / `_get(i,&e)` | Server browser "Steam" source. |
| `cod2steam_join_lobby(id)` / `cod2steam_join_index(i)` | User picks an entry. Async -> event. |
| `cod2steam_set_join_mode(AUTO/DIRECT)` | Cvar `steam_joinmode` (0 = relay when offered, 1 = direct IP only). |
| `cod2steam_invite_overlay()` | "Invite friends" button (needs the Steam overlay). |
| `cod2steam_status()`, `cod2steam_persona_name()`, `cod2steam_lan_ip()` | UI / console info. |

`cod2steam_server_info`: hostname, map, gametype, players, max_players, password (flag only, never the
password), dedicated, friends_only (lobby type), port, public_addr (optional, e.g. from a cvar
`steam_publicaddr`; Steam does not tell a client its public IP), lan_addr (optional; auto-detected).

Events (`cod2steam_event.type`):

| Event | DLL action |
|---|---|
| `COD2STEAM_EV_CONNECT` | `Cbuf_AddText("connect <ev.addr>\n")`. If `ev.password`, open the password popup first and set `password`. |
| `COD2STEAM_EV_JOIN_FAILED` | Show `ev.text` in an error popup. |
| `COD2STEAM_EV_LOBBY_CREATED` | Optional console line. |
| `COD2STEAM_EV_BROWSE_DONE` | Refresh the browser list (entries may also arrive late: friends' lobbies). |
| `COD2STEAM_EV_INFO` | Console line. |

Logging goes through `params.log` (route to `Com_Printf`).

## Menu: "Steam" tab in the original server browser

The browser keeps its stock look; the DLL adds a fourth source next to Local/Internet/Favorites.
Proposed hooks (the DLL agent owns them):

- Source button "Steam" -> command `steam_refresh` -> `cod2steam_browse_refresh()`.
  While `cod2steam_browse_state()` is PENDING show "Refreshing..."; if Steam is inactive, show
  `cod2steam_status()` in the status line instead of a list.
- Feeder rows come from `cod2steam_browse_get(i)`, already sorted: friends first, then matching
  mod version, then ping, then player count. Columns map to the stock ones:
  server name = `hostname` (prefix a friend marker when `friend_lobby`), map = `map`,
  players = `players/max_players`, type = `gametype`, ping = `ping_ms` (`-1` -> "?"),
  password lock = `password`. Grey out rows with `version_match == 0`.
- "Join" / double click -> command `steam_join <row>` -> `cod2steam_join_index(row)`; the CONNECT
  event does the rest.
- In the host / pause menu: "Invite friends" -> `steam_invite` -> `cod2steam_invite_overlay()`;
  cvar `steam_friendsonly` (0/1) feeds `info.friends_only`.
- Small status text (main menu, next to the mod version): `cod2steam_status()`.

## Lobby data (keys)

The lobby is an advert, not a room: clients read it and leave immediately, so when the host leaves,
the lobby is gone. Member limit 32. Type public or friends-only.

| Key | Value |
|---|---|
| `game` | `cod2online` (the list filter; we never see other Spacewar lobbies) |
| `ver` | mod version |
| `name`, `map`, `gt` | sv_hostname, mapname, g_gametype |
| `pl`, `max` | players, max players |
| `pw`, `dedi`, `relay` | 0/1 flags |
| `port` | server UDP port |
| `ip` | public `ip:port` if the host supplied it, else empty |
| `lan` | LAN `ip:port` |
| `host` | host SteamID64 |
| `ploc` | Steam ping-location string; clients get `ping_ms` via `EstimatePingTimeFromLocalHost` |

Browse = `RequestLobbyList` with string filter `game=cod2online`, worldwide distance, max 128
results, plus friends' lobbies found through `GetFriendGamePlayed` (AppID 480 + lobby id) and
fetched with `RequestLobbyData` (this also finds friends-only lobbies, which the public list never
returns).

## Join flow

1. `JoinLobby` -> `LobbyEnter_t` -> read keys -> check `game` tag -> leave lobby
   (except our own lobby -> `127.0.0.1:<port>`).
2. Address: join mode AUTO and `relay=1` -> open a client relay port and connect to
   `127.0.0.1:<relayport>`; otherwise `ip`, otherwise `lan`.
3. `COD2STEAM_EV_CONNECT`.

Also handled: `GameLobbyJoinRequested_t` (friends list "Join game" / accepted invite), and
`GameRichPresenceJoinRequested_t` (rich presence `connect` = `+connect_lobby <id>` or `+connect <addr>`).
Rich presence: `status` ("Hosting mp_toujane tdm (3/16)" / "Playing ... on ..."), `connect`,
`steam_player_group(_size)`.

Caveat: Steam launches **Spacewar**, not our game, when a friend clicks "Join" while our game isn't
running. In-game joins (game already running) work. The launcher can work around this by passing
`+connect_lobby <id>` itself (it's what `cod2steam_handle_cmdline` parses).

## NAT / relay (no port forwarding)

Implemented, transport-agnostic, verified end-to-end over an in-memory transport; the Steam leg is
unverified (see below).

```
 friend's game --UDP--> 127.0.0.1:R  [client tunnel]
                         | ISteamNetworkingMessages, channel 7, unreliable+NoNagle
                         v   (Steam picks direct P2P/ICE where allowed, else Valve relays/SDR)
 host's Steam ----------> [host tunnel] socket 127.0.0.1:Pn --UDP--> 127.0.0.1:<server port>
```

- Wire format: 1 byte kind (`S` to server, `C` to client) + the raw CoD2 datagram (<= 16 KiB).
- Host: one loopback socket per remote SteamID, `connect()`ed to the local server port only (not an
  open proxy). Idle peers are dropped after 120 s and their Steam session closed.
- Host accepts a `SteamNetworkingMessagesSessionRequest_t` only while hosting; for friends-only
  lobbies only from friends.
- A worker thread pumps both directions (`select` on the sockets, 1 ms Steam poll,
  `timeBeginPeriod(1)`), so the game/server frame rate adds no latency. Local overhead measured
  in the test: < 0.3 ms round trip.
- ICE (direct P2P) follows the user's Steam setting "allow direct connections (IP sharing)";
  we don't override it. Without it, traffic goes over Valve's relay network (adds some ms).
- Server side, relayed players appear as `127.0.0.1:<port>`: CoD2 treats them as LAN
  (no authorize check, rate not capped) and an IP ban would hit all relayed players; kick by
  name/slot instead. Ping shown in the scoreboard is the tunnel's real end-to-end ping.

## Sources and layouts

Function names/versions: `dumpbin /exports` of the shipped `steam_api.dll`
(SteamMatchmaking_v009, SteamFriends_v017, SteamUser_v023, SteamUtils_v010,
SteamNetworkingMessages_SteamAPI_v002, SteamNetworkingUtils_SteamAPI_v004, ManualDispatch_*,
InitFlat). The loader resolves 54 exports by name and refuses to go online if any is missing:
this ran against the real DLL in the test (all resolved).

Signatures and callback ids: Steamworks API reference (partner.steamgames.com/doc/api:
ISteamMatchmaking, ISteamFriends, ISteamNetworkingMessages, ISteamNetworkingUtils, steam_api
manual dispatch) and the SDK's `k_iSteam*Callbacks` bases (Friends 300, Matchmaking 500,
Utils 700, NetworkingMessages 1250). All flat exports are `__cdecl`; C++ references are pointers;
`bool` is 1 byte.

Packing: Windows uses `VALVE_CALLBACK_PACK_LARGE` = pack(8) = MSVC's natural x86 layout.
`SteamNetworkingIdentity` (136 bytes) is pack(1) (confirmed against Steamworks.NET
`SteamNetworkingIdentity.cs`, `Pack = 1`); `SteamNetworkingMessage_t` field order from
Steamworks.NET `SteamNetworkingMessage_t.cs`. We only read `m_pData`, `m_cbSize`,
`m_identityPeer` (offset 12) and go through `SteamAPI_SteamNetworkingIdentity_*` helpers for
identities. `_Static_assert`s in `cod2steam.c` pin every offset used:
LobbyCreated_t (result @0, lobby @8, 16 B), LobbyEnter_t (response @16, 24 B),
LobbyDataUpdate_t (24 B), GameLobbyJoinRequested_t (16 B), GameRichPresenceJoinRequested_t (264 B),
FriendGameInfo_t (lobby @16, 24 B), CallbackMsg_t (16 B), SteamAPICallCompleted_t (16 B).

## Verification status (2026-12-10)

`src\steam\build.bat test` -> 32/32 passed, Steam client not running on the dev box:

- Verified: build (x86, /W4 clean), connect-string parsing, the whole relay logic (200 round trips,
  1400-byte datagrams, per-peer server ports, reply routing, spoofed-direction drop, idle/close),
  `steam_appid.txt`/env AppID, missing-DLL fallback, real `steam_api.dll` loads and all exports
  resolve, Steam-not-running fallback (every API call a no-op, join -> JOIN_FAILED event).
- **Unverified (needs a running, logged-in Steam client)**: InitFlat, lobby create/list/join,
  lobby data, friends' lobbies, ping estimates, rich presence, invites, and the Steam P2P leg of
  the relay. `steamtest --online` covers create/list/join-own-lobby when Steam runs. The P2P leg
  needs two Steam accounts on two machines (Steam can't message yourself).

## Open issues

- Run `build\steam\steamtest.exe --online` once with Steam running; then a two-account test of
  the relay (friend behind NAT, no port forwarding).
- `steam_api.dll` signature isn't checked (WinVerifyTrust) before loading.
- Spacewar launches instead of our game when joining from the friends list while not running
  (see Join flow): launcher-side fix.
- Public IP is unknown to Steam clients; direct joins without the relay need `public_addr`.
