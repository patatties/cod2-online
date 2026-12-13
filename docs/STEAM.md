# Steam layer (src/steam)

Lobbies, server browser, invites, rich presence and a P2P relay for CoD2 Online, on
Spacewar (AppID 480). Plain C, no SDK headers, `steam_api.dll` loaded at runtime.
If the DLL is missing or the Steam client isn't running, everything becomes a no-op
and LAN/IP play keeps working.

## Steam only for Steam owners: LAN mode

Owner's rule (2026-12-10): whoever does not own CoD2 on Steam does not take part via Steam; legitimate retail owners
play LAN/direct IP. The launcher picks the mode (docs\LAUNCHER.md, "Play modes") and passes `COD2ONLINE_MODE=steam|lan`;
the official retail 1.3 exe is always lan (`src\mod\mode.cpp`, PE header check). In lan mode:
- `onComInitDone` never calls `cod2steam_init`: no `steam_api.dll` load, no `SteamAPI_InitFlat`, no AppID 480 in the
  environment, no `steam_appid.txt` check. Every `cod2steam_*` call stays a no-op (frame, browse, join, invite, host).
- Dvar `cod2o_steam_lan` = 1: the Steam tab hides Refresh, Host via Steam, Invite Friends, the host-lobby toggle, the lobby
  list and Join (`dvarTest "cod2o_steam_lan" hideDvar { "1" }` in `assets\patches\joinserver.menu.patch`); its status line
  shows only `Steam not available - LAN/IP only` (the game font has no em dash). The stock "Servers" tab (Local source,
  direct IP via `connect`) is unchanged. The version text in the main menu ends in `| LAN`.
- Verified 2026-12-10 (`run_background_test.ps1 -Mode lan`, `lanplay`): retail client and dedicated server in lan mode,
  Steam tab screenshot, LAN browser lists a local dedicated server and direct IP connect joins it, in both modes.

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

## AppID: Spacewar 480 next to the Steam DRM of AppID 2630

The Steam build of `CoD2MP_s.exe` is wrapped in SteamStub DRM for **AppID 2630**. The stub runs
before WinMain: it unpacks the image, loads the imports (our `mss32.dll` DllMain runs here, it only
installs the WinMain hook), checks the Steam client and only then starts the CRT/WinMain. If the
stub saw AppID 480 at that moment (env `SteamAppId`/`SteamGameId`, or a `steam_appid.txt` in the
game's working folder, which steam_api-style code reads) it could check the wrong app and refuse
to start. So:

- `cod2steam_init` is called from `hooks::onComInitDone` (src/mod/steam.cpp), long after the DRM
  check passed. Only then does it set `SteamAppId`/`SteamGameId`=480, **in-process**
  (`SetEnvironmentVariable`), right before `SteamAPI_InitFlat`. The game starts no child processes.
- `steam_appid.txt` is written only to `cache_dir` = `Documents\My Games\CoD2-Online\steam`, never
  to the game/cache folder. The DLL logs an error if a `steam_appid.txt` sits next to the exe;
  `pack.exe` excludes it by default and the launcher deletes it from the cache game folder.
- The launcher never sets these variables and strips `SteamAppId`/`SteamGameId`/`SteamOverlayGameId`
  from the child environment unless they say 2630 (e.g. when the launcher itself was started by Steam
  as a non-Steam shortcut). Tested (`tests\run_background_test.ps1`, case launcher).
- `steam_api.dll` is loaded by full path (`<game dir>\steam_api.dll`) with `LoadLibrary` at init
  time, not imported, so it plays no part in the DRM start-up.
- We never start Steam: if `SteamAPI_IsSteamRunning()` is false we don't call init.

Observed 2026-12-10 (Steam running, logged in): `steamtest --online` (Spacewar 480) works: init,
lobby create, lobby list (own lobby appears after 1-2 refreshes, Steam's search index lags a few
seconds), lobby data round trip, join own lobby. The game itself could not be run in the background
test: the DRM stub showed "Failed to find Steam" even with Steam running. Cause (found 2026-12-10, also seen by the
owner double-clicking CoD2Online.exe): the stub only finds Steam when the Steam client folder (steamclient.dll,
tier0_s.dll, vstdlib_s.dll) is on the DLL search path. The launcher appends it to the game's PATH
(`ChildEnvironment`, folder of `HKCU\Software\Valve\Steam\ActiveProcess\SteamClientDll`, else `SteamPath`);
the test script does the same. Not the desktop, not elevation. Earlier note, now explained:
(it does not see the Steam client from another desktop). Game runs therefore need the user's
desktop (`run_background_test.ps1 -UserDesktop`, owner's decision); the DRM interplay with 480 in
a running game is still unverified.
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

## Integration in the patch DLL (src/mod/steam.cpp)

| What | How |
|---|---|
| Init | `onComInitDone`: `cod2steam_handle_cmdline(GetCommandLineA())` (+connect_lobby), then `cod2steam_init` (480, `<exe dir>\steam_api.dll`, cache `<home>\steam`, log -> cod2online.log/console). |
| Frame | `onFrame`: `set_join_mode(steam_joinmode)`, `run_frame`, events, hosting, client state. |
| CONNECT | `Cbuf_AddText("connect <addr>")`; with `password` flag first the popup `cod2o_steam_password` (opened via `Menus_FindByName`/`Menus_Open`), OK -> connect. In game the current `password` dvar is used. |
| JOIN_FAILED | shown in the browser status line (`cod2o_steam_status`) and the log. |
| Hosting | while `sv_running` and `steam_host` (default 1): the local server's own `getinfo` answer (UDP to 127.0.0.1:`net_port` every 2 s) gives players/hostname/map/gametype/password; first -> `host_begin`, any change (map, players, `steam_friendsonly`) -> `host_update`, server gone -> `host_end`. Listen and dedicated servers. |
| Client | client state `0x00609FE0` reaches 8 (active) -> `client_connected(cls.servername @0x0068A410)` (not when hosting); state < 3 -> `client_disconnected`. |
| Shutdown | the `quit` command handler (push imm at `0x004346B2`, Com_Quit_f `0x004326C0`) is wrapped: `host_end` + `cod2steam_shutdown`, then the original. On a crash Steam drops the lobby when the process dies. |

Dvars: `steam_host` (1), `steam_friendsonly` (1), `steam_lobbytype` (""), `steam_joinmode` (0), `steam_publicaddr` (""),
UI: `cod2o_steam_status`, `cod2o_steam_selected`, `cod2o_steam_selpw`.
Commands: `steam_status`, `steam_refresh`, `steam_list`, `steam_join <row>`, `steam_invite`, `connect_lobby <id>`.

### Who may join the hosted lobby
`steam_friendsonly` (saved, the menu toggle): 1 friends-only lobby, 0 public. `steam_lobbytype` (not saved, for one start, e.g. from
TwoFly: `+set steam_lobbytype private`) wins when set: `public` (everyone sees it in the lobby browser), `friends` (friends only) or
`private` (invite only: a private Steam lobby, joinable only through a Steam invite; also `invite`/`inviteonly`). Invite only: no
"Join game" in the Steam friends list (rich presence `connect` cleared), lobby key `priv=1` so browsers never list it, and friends get
in with the Invite button (`steam_invite`, Steam overlay) or Steam's friends list "Invite to game". Unknown value: logged, `steam_friendsonly` is used.

## Menu: "Steam" tab in the original server browser

Our edits to the stock 1.3 `ui_mp/joinserver.menu` (iw_15.iwd) live in git only as a patch:
`assets/patches/joinserver.menu.patch` (our added lines + line numbers/hashes of the stock lines, no stock text; format in
`launcher\menupatch.h`). The repo and releases never contain the stock or the edited menu (Activision content).
The launcher builds `main\zz_cod2online.iwd` (store-only zip, `zz_` sorts last so it overrides the stock file) on the user's
machine at every start, from the user's own iwds (docs\LAUNCHER.md, "Menus"); `build.bat` does the same into `build\mod` for
local tests (`build\launcher\menutool.exe gen`). If the stock file differs (hash) or anything fails, the iwd is left out:
no Steam tab, the game starts normally.

Editing the menu (keep the stock/edited files outside the repo):
```
build\launcher\menutool.exe extract --iwd-dir "<CoD2>\main" --file ui_mp/joinserver.menu --out %TEMP%\stock.menu
build\launcher\menutool.exe apply --stock %TEMP%\stock.menu --patch assets\patches\joinserver.menu.patch --out %TEMP%\edited.menu
  (edit %TEMP%\edited.menu)
build\launcher\menutool.exe make --stock %TEMP%\stock.menu --edited %TEMP%\edited.menu --file ui_mp/joinserver.menu --out assets\patches\joinserver.menu.patch
```
Menu syntax pitfalls (the stock parser, `console_mp.log` shows "Menu load error"): anything after the 4 `rect` values on the
same line is read as horzAlign/vertAlign, so write `rect` on its own line (no one-line itemDefs); add a `menuDef` only after
the closing brace of the last stock menu. `run_background_test.ps1 -Mode client` fails on any load error in our menus.


- Two tab buttons top left: **Servers** (stock view) and **Steam**. The menu always opens on Servers;
  the Steam tab hides the stock items (groups `grpStock`, `grpTabs`, `grpColumn`, `grpIcons`) and shows `grpSteam`.
- Steam view, same fonts/colours/geometry as the stock list: a stock `ITEM_TYPE_LISTBOX` with
  **`feeder 64`**, column outlines and headers: friend marker (`*`), password, server name, map,
  players, gametype, mod version (red if different), ping. Rows are pre-sorted (friends, version, ping, players).
- Buttons: Refresh List (`uiScript steamRefresh`), Host via Steam (`setdvar steam_host 1; open createserver`),
  Invite Friends (`uiScript steamInvite`, needs our hosted lobby and the Steam overlay), Join / double click
  (`uiScript steamJoin`), friends-only/public toggle (`steam_friendsonly`), status line (`cod2o_steam_status`).
- Feeder: the UI listbox calls three exe functions that compare the float feeder id. Each is detoured
  with a 5-byte jmp; the naked hook checks `feederID == 64.0f` (`0x42800000`) and otherwise jumps to a
  trampoline that replays the stolen `fld dword ptr ds:[005C3D8Ch]` and continues at +6:

| Address | Function | Arguments |
|---|---|---|
| `0x00537470` | UI_FeederCount | `[esp+4]` float feederID; returns int |
| `0x00537600` | UI_FeederItemText | `[esp+4]` feederID, `[esp+8]` int* handle (0 = text), eax = column, ecx = row; returns char* |
| `0x00537B00` | UI_FeederSelection | `[esp+4]` feederID, eax = row |
| `0x0053AC30` / `0x0053E4E0` | Menus_FindByName(dc, name) / Menus_Open(dc, menu) | cdecl, dc = `*(0x005DCB10)` |

  Found from the stock server feeder (FEEDER_SERVERS = 2.0 at `0x005C3E38`, display list `0x019800DC`,
  count `0x0199395C`); callers in Item_ListBox_Paint at `0x00541304`/`0x005413F4` (item+0x2D8 = feeder id).
  The self-test checks all prologues. The DLL logs `menu: Steam browser tab loaded` when the menu is present.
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

- Game runtime with Steam: DRM 2630 + SteamAPI 480 in one process verified 2026-12-10 (client main menu with Steam tab,
  dedicated server; `run_background_test.ps1`, client/packed with `-UserDesktop`). Hosting/joining in game still unverified.
- The invite overlay only works if Steam injected its overlay (games launched by Steam); otherwise invite from the friends list.

- Run `build\steam\steamtest.exe --online` once with Steam running; then a two-account test of
  the relay (friend behind NAT, no port forwarding).
- `steam_api.dll` signature isn't checked (WinVerifyTrust) before loading.
- Spacewar launches instead of our game when joining from the friends list while not running
  (see Join flow): launcher-side fix.
- Public IP is unknown to Steam clients; direct joins without the relay need `public_addr`.
