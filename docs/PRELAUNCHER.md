# CoD2 Online prelauncher

`CoD2Online-Prelauncher.exe` (`launcher\prelauncher\`) is a small window in front of `CoD2Online.exe`. Owner's request
(2026-12-11): keep track of versions, make debug logs and send them to Discord on request, and host/join/favorites from one
place instead of digging through the CoD2 menus. It is our own code only (no Activision files), so it ships publicly as a
release asset and updates itself.

Just start `CoD2Online.exe` (launcher 0.2.1+): a plain start (no arguments) opens the prelauncher, fetching it from the latest
release the first time (see `docs\LAUNCHER.md` "Prelauncher"). Every game start from the prelauncher runs `CoD2Online.exe`
again with `COD2O_FROM_PRELAUNCHER=1`, which starts the game. `CoD2Online.exe --no-prelauncher` (or any game argument such as
`+connect`) skips the prelauncher. Starting `CoD2Online-Prelauncher.exe` directly still works. `Other exe...` picks another
`CoD2Online.exe`; the choice is remembered (a start via `CoD2Online.exe` passes `--game-exe` with that exe).

## Tabs
The whole interface is in English, like the game (Peter, 2026-12-11). The window can be resized and maximized (lists grow
with it, to see more servers); size and maximized state are kept in the ini (`win_w`, `win_h`, `win_max`).

| Tab | What |
|---|---|
| Play | Mod version: "Newest version" (auto-update as before) or pin a release (`--mod-version X`, launcher >= 0.2.0). Release notes of the selected version. Play mode (auto / `--steam` / `--lan`), debug logs on/off, extra options, info about the exe (launcher version, mod inside the exe, downloaded mods). |
| Servers | Favorites, Internet (master server `cod2master.activision.com:20710`, `master_servers` in the ini), LAN (broadcast 28960-28963) and Steam lobbies (Spacewar 480, `src\steam\cod2steam.c` compiled in). Join = `+connect ip:port` (with `+set password`), Steam lobby = `+connect_lobby <id>` (the game does the relay). Favorites: toggle from the list or a typed IP, kept in `favorites.txt`. Filters like the in-game browser: name/map search, game type (dm/tdm/sd/ctf/hq), map, max ping, hide empty / full / password protected / modded (Mod column shows `fs_game`); sort by column. Filters are kept in `prelauncher.ini`. |
| Host | Listen server (the game with `+map`) or dedicated server (`+set dedicated 2`, 1 in LAN mode) with name, map, gametype, max players, password, port, Steam lobby advert (`steam_host`, `steam_friendsonly`). Dedicated: optionally join it yourself 6 s later. |
| Debug logs | One row per session, result (ok / crashed 0xC0000005 / code 1 = closed or killed / 3 = not started). Description + name, "Send to Discord", "Open log folder" (double click opens the session folder). |

Steam lobbies in the prelauncher follow the owner's rule (CLAUDE.md): only when Steam runs, is logged in and knows CoD2 (AppID 2630),
same heuristic as the launcher. Before the game starts the prelauncher shuts its Steam layer down and never passes a Spacewar AppID on.
`steam_api.dll` is taken from the launcher's cache (`%LOCALAPPDATA%\CoD2-Online\cache\*\`), so the first start must go through `Play`.

## Debug logs
Every start through the prelauncher is a session: `Documents\My Games\CoD2-Online\logs\<yyyy-mm-dd_hh-mm-ss>\`
- `session.ini` kind, start/end, exit code, mod, mode, args, sent flag; `system.txt` Windows, CPU, RAM, GPU, monitors (resolution, Hz, scaling), Steam state, versions, settings.
- `launcher.log` via `COD2O_LAUNCHER_LOG` (every launcher version supports it).
- `cod2online.log` (patch DLL) and `main\console_mp.log` copied from the home folder after the session, only if written during it.
  Debug mode passes `+set logfile 2` (unbuffered console log, survives a crash) and `COD2ONLINE_DEBUG=1` to the launcher/game
  (the patch DLL may log more when it is set; the prelauncher adds no logging to the mod itself).
- `config_mp.cfg` of the newest profile (`main\players\*`).
Newest 30 sessions are kept. The prelauncher's own log: `logs\prelauncher.log` (rotated at 1 MB); its tail goes along with an upload.

After a session that did not end with 0 (or 3, not started) the prelauncher asks whether to send the logs (setting on the Debuglogs tab).

## Discord
Upload = one webhook message: summary (who, session, result, versions, the description) + the files as attachments
(`multipart/form-data`, `payload_json` + `files[n]`, `?wait=true`). Discord allows 10 MB per message: above 8 MB in total the
largest files are cut to their END (where the error usually is). `allowed_mentions` is empty and `@` is rewritten, so nobody gets pinged.
Privacy filter on everything uploaded: the user profile path becomes `%USERPROFILE%`; lines with a CD key or a password value
(`set/seta ... password`) are blanked. The CD key is never read by our code anyway.

Webhook URL: NOT in git. A Discord webhook in a public repo gets revoked by Discord's secret scanning, and the repo is public.
The build reads `secrets\discord_webhook.txt` (gitignored, one line) or env `COD2O_DISCORD_WEBHOOK` and writes
`build\launcher\gen\webhook_gen.h` (`tools\gen_webhook.ps1`), XOR-obfuscated so it is not a plain string in the exe. The owner
accepted that it can be extracted from the exe (2026-12-11). Without it the build warns and the send button says no webhook is built in.
`discord_webhook=` in `prelauncher.ini` overrides it (e.g. after the webhook was rotated).

## Self-update
Rule: exes in public repos update themselves at start. A release carries `CoD2Online-Prelauncher.exe` and the manifest says
`"prelauncher": { "file", "version", "size", "sha256" }` (`tools\release\make-modpkg.ps1`). At start the prelauncher fetches the
release list (`api.github.com/repos/patatties/cod2-online/releases`, also used for the version list); when the newest non-prerelease
names a newer prelauncher it is downloaded (https, github.com hosts only, size + SHA-256), installed to
`%LOCALAPPDATA%\CoD2-Online\prelauncher\<version>\` (+ `.sha256`) and started with `--origin <folder of CoD2Online.exe>`; the old
one exits (only when no game/server/upload is running; otherwise at the next start). Every later start of the original exe hands
over to the newest valid installed copy (hash + version resource must match). A copy started with `--origin` never hands over
again, so a bad install cannot loop. The newest two are kept.

## State (CLAUDE.md: stateless exe, state in Documents\My Games)
`Documents\My Games\CoD2-Online\prelauncher.ini` (UTF-16: exe path, version choice, mode, debug, extra options, name, host
settings, server source, `master_servers`, `discord_webhook`), `favorites.txt` (`ip:port<TAB>name`), `logs\`.
`COD2ONLINE_HOME` overrides the folder (tests), like the patch DLL.

## Flags
`--no-update` (no self-update, no hand-over), `--game-exe <path>`, `--origin <dir>` (set by the hand-over),
`--selftest --out <file> [--game-exe <exe>]` (tests, no window).
Test-only env: `COD2O_LOCAL_ROOT`, `COD2O_PRELAUNCHER_FEED`, `COD2O_TEST_WEBHOOK` (http://127.0.0.1 only), `COD2O_TEST_UDP`.

## Build and tests
`launcher\build.bat` builds `build\launcher\CoD2Online-Prelauncher.exe` and a 9.0.0 test copy in `build\launcher\pltest\` (self-update
test only, never shipped). `tests\run_background_test.ps1 -Mode prelauncher` (no window: `--selftest`, fake feed, fake Discord,
fake CoD2 server/master in `tests\prelauncher_fakes.ps1`, stand-in game exe; then the hand-over on a hidden desktop).
The launcher's `--mod-version` is covered by `-Mode update` (step 9).
