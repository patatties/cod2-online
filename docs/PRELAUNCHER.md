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

## Look and tabs
Styled the way you would expect from a Call of Duty 4 era launcher (Peter, 2026-12-11, after his CoD4 prelauncher): dark
olive/khaki, a header band with "CALL OF DUTY 2 ONLINE" (Bahnschrift) and the tabs PLAY / SERVERS / HOST / SETTINGS / FEEDBACK
on the right, owner-drawn buttons and check boxes (`launcher\prelauncher\theme.h`), dark list/combo/edit controls (uxtheme dark
themes), dark title bar, DPI scaling. The versions (prelauncher, launcher, mod) are shown small at the bottom right.
The whole interface is in English, like the game (Peter, 2026-12-11). The window can be resized and maximized (lists grow
with it, to see more servers); size and maximized state are kept in the ini (`win_w`, `win_h`, `win_max`).

| Tab | What |
|---|---|
| PLAY | Calm by default (Peter, 2026-12-17): one line with the version and update state ("Version 0.2.4 - up to date", "Update 0.2.5 - press PLAY to install", "Version X (pinned)", "Checking for updates...", "Offline - version X") with a small **WHAT'S NEW** link next to it that opens the release notes in an overlay (CLOSE or Esc). Play mode (auto / `--steam` / `--lan`). CD key (5 boxes, see "CD key"). The big **PLAY** button and a small **OPTIONS** link at the bottom left. Everything else sits in the **Options** overlay (same sheet, CLOSE or Esc): **Mod version** ("Newest version" or pin a release, `--mod-version X`, launcher >= 0.2.0) with **CHECK NOW**, **Create debug logs**, **Skip this window** (start the game straight away next time; hold **Shift** while starting to see the window again), Extra options, OTHER EXE..., the short info line (`CoD2Online.exe` path, launcher/mod version), and OPEN LOGS, ZIP LOGS (the logs folder as `cod2-logs-<date>.zip` on the Desktop, made with Windows' own `tar.exe`), FEEDBACK. Every client start forces exclusive fullscreen: `+set r_fullscreen 1`, passed after the extra options (`r_fullscreen` is an archive dvar, so a config may have saved 0), except when TwoFly supplies settings for this start through `TWOFLY_COD2_SETTINGS` (macOS; see the SETTINGS tab below and `docs\FIXES.md` row 35). There is no windowed / borderless option any more: a monitor-covering borderless window is presented through DWM's direct-flip path that does not wait for the vertical blank, so `Sync Every Frame` still tears there (`docs\FIXES.md` row 24). |
| SERVERS | Source: Favorites, Internet (master server `cod2master.activision.com:20710`, `master_servers` in the ini), LAN (broadcast 28960-28963), Steam (lobbies, Spacewar 480; friends' lobbies on top in gold), Recent (last 30 joined, `recent-servers.txt`). Filters like the in-game browser: name/map search, game type, map, max ping, hide empty / full / password protected / modded; sort by any column (also Source). Server names: colour codes removed, UTF-8 / Cyrillic 1251 / 1252 decoded. Right click: Join, Save/Remove favorite, Copy address (`connect ip:port`). Password field + JOIN, address field + CONNECT / ADD FAVORITE (accepts `connect ip:port`). Favorites that do not answer stay listed, greyed. |
| HOST | Listen server (the game with `+map`) or dedicated server (`+set dedicated 2`, 1 in LAN mode) with name, map, gametype, max players, password, port, Steam lobby advert (`steam_host`, `steam_friendsonly`). Dedicated: optionally join it yourself 6 s later. |
| SETTINGS | Every setting the game saves in `config_mp.cfg` of a profile, instead of editing that file by hand (Peter, 2026-12-21). Pick a row, change the value under the list (text box, check box or list of choices), **APPLY** (the value turns gold), then **SAVE**. Search by name or description; "Show" picks Common (default), All settings or one group. See "Game settings (SETTINGS tab)". |
| FEEDBACK | A message (max 1800 characters) + name, "Include logs of" a session (one row per session with its result: ok / crashed 0xC0000005 / code 1 = closed or killed / 3 = not started). SEND first shows exactly what goes to Discord (the message, every file with its size, the privacy note) and sends only after OK. Without logs only the message is sent. OPEN LOG FOLDER, ZIP LOGS, "ask after a crash". |

Steam lobbies in the prelauncher follow the owner's rule (CLAUDE.md): only when Steam runs, is logged in and knows CoD2 (AppID 2630),
same heuristic as the launcher. Before the game starts the prelauncher shuts its Steam layer down and never passes a Spacewar AppID on.
`steam_api.dll` is taken from the launcher's cache (`%LOCALAPPDATA%\CoD2-Online\cache\*\`), so the first start must go through `Play`.

## CD key
Peter, 2026-12-11 (like his CoD4 prelauncher): the PLAY tab has five boxes for the player's own retail CD key (`cdkey.h`).
- Typing moves to the next box after 4 characters; a pasted `XXXX-XXXX-XXXX-XXXX-XXXX` is spread over the boxes. Saved as soon
  as all 20 characters are there (clearing all boxes deletes it), encrypted with DPAPI for the current Windows user in
  `cdkey.dat` in the state folder.
- `cdkey.dat` is the one place where our programs keep the key (`src\core\cdkeystore.h`, used by the prelauncher, the launcher and the
  mod). **The mod gives it to the game** at every LAN start, also when TwoFly starts the game without the prelauncher (HOST, JOIN). A key
  that the game accepts, from its own prompt or from its registry value, goes into `cdkey.dat` too (`docs\FIXES.md` "CD key").
- TwoFly may write `cdkey.dat` too (Peter, 2026-12-31): in a LAN PARTY every PC gets a key of its own from the party, in the background, so
  that no two players have the same one. It may replace a key that is there; the first one it replaces stays beside it, encrypted, as
  `cdkey.own`.
- The game itself checks the key at every start. Its answer is kept in `cdkey.verdict`: `accepted` or `refused`, and a checksum of the
  encrypted file, so it counts for that key only. After a refused key the line next to the boxes says "The game did not accept this key.";
  typing another key clears it. When a game ends the boxes show the key that is in `cdkey.dat` then.
- **Registry, for an older mod only** (a pinned version reads the key nowhere else): before a LAN start of a game client the key is
  written as the game's own `codkey` value (REG_SZ, 20 characters) under `HKLM\SOFTWARE\(WOW6432Node\)Activision\Call of Duty 2` (only
  works with admin rights) and its UAC VirtualStore copy
  `HKCU\Software\Classes\VirtualStore\MACHINE\SOFTWARE\WOW6432Node\Activision\Call of Duty 2`, which is what the (unmanifested) game
  reads and writes without admin rights. That is where the stock game keeps the key after its own prompt; nothing is patched or bypassed.

  | The game's answer to the saved key | No key in the registry | Another key in the registry |
  |---|---|---|
  | not known yet | written | left alone |
  | refused | not written | left alone |
  | accepted | written | written |

  Left alone, because the game may have accepted the key that is there. An older mod gives no answer: with such a mod, correct a wrong
  key in the game's own prompt.
- In Steam mode the prelauncher and the mod do not touch the key: that one belongs to Steam.
- Never logged (the logs only have the game's answer and the place), never in a status line, never sent: Redact() blanks the key itself, plain
  or dashed, in every upload, on top of the lines with "cd key"/"codkey"/"key_" (the engine's `console_mp.log` can contain it).
- A wrong key is refused by servers like any wrong key; "KEY_IS_GOOD" refusals come from modified servers (see `src\mod\connlog.cpp`).

## Game settings (SETTINGS tab)
Code: `gamesettings.h` (file, types, checks) and the settings part of `prelauncher.cpp`.
- **File:** `Documents\My Games\CoD2-Online\main\players\<profile>\config_mp.cfg`. The last used profile opens first, the Profile
  list has the others. No config yet: the tab says to start the game once. RELOAD reads the file again (asks first when there
  are unsaved changes, like closing the window does).
- **Only changed values are written.** Key binds, comments, order, line ends, `set` or `seta` and every other setting stay byte for byte
  the same. Settings that are not in the file are not added. If the game rewrote the file after it was loaded, the changes go on top of
  the new contents.
- **Backup:** each save first copies the file to `config_mp.cfg.bak` (so that is the config before the last save), writes a temp file and
  replaces the config in one step.
- **Never while the game runs:** the game rewrites this file when it exits. SAVE is off during a session of this prelauncher and
  refuses ("Close the game first.") when it sees another `CoD2MP_s.exe` / `CoD2MP_s_retail.exe`. Changes apply at the next start.
- **Checks:** about 60 known settings have a description and the type and limits the 1.3 engine registers them with (`kKnown`), so
  `com_maxfps abc` or `r_mode big` is refused with the reason. The other on/off settings get a check box; everything else is plain
  text. A value can never break its line: no line breaks, no backslash at the end, no `;` together with a quote; a typed `"` is written
  as `\"`, which the engine reads back.
- **VSync** is the row `r_swapInterval` (type "vsync" in the search box): `0 (off)` = highest fps, `1 (on)` = no tearing
  (on Mach9, a Mac, the first start of the game turns it on, once: `docs\FIXES.md` row 47). It is the
  same setting as "Sync Every Frame" in the game's own graphics options and counts from the next game start, on Windows and under
  Wine (macOS). There is no adaptive choice: Direct3D 9 does not have one.
- **`r_fullscreen` is read-only here:** every client start passes `+set r_fullscreen 1`, whatever the config says. When TwoFly supplies settings for this start in the environment (`TWOFLY_COD2_SETTINGS`, macOS: `r_fullscreen=0 com_maxfps=0`), `r_fullscreen` and `com_maxfps` are read-only too and their row says so: `Borderless fullscreen (set by TwoFly on this Mac)` and `No frame-rate limit (set by TwoFly on this Mac)`; so are the vsync and picture settings TwoFly passes (`Vsync on, no tearing (set by TwoFly on this Mac)`, `Set by TwoFly (r_aaSamples 4)`; `docs\FIXES.md` row 45); a typed value is refused with that reason, because the launcher appends TwoFly's values on the game command line at every start (`docs\FIXES.md` row 35). The prelauncher then does not add `+set r_fullscreen 1`, and its client sessions pass TwoFly's settings at the end of their arguments (the launcher adds them too unless the arguments already end with the same pairs, so they win either way and appear exactly once; dedicated servers never get them). Without the variable nothing changes.
- `r_smp_backend`, `r_gpuSync`, `r_multiGpu` and `cl_timeout` are known too, but the game does not save them by itself, so they only show
  up in a config that has them.
- `prelauncher.log`: `settings: saved 2 changed setting(s) to <path>`, or `settings: com_maxfps: must be a whole number from 0 to 1000`.

## Debug logs
Every start through the prelauncher is a session: `Documents\My Games\CoD2-Online\logs\<yyyy-mm-dd_hh-mm-ss>\`
- `session.ini` kind, start/end, exit code, mod, mode, args, sent flag; `system.txt` Windows, CPU, RAM, GPU, monitors (resolution, Hz, scaling), Steam state, versions, settings.
- `launcher.log` via `COD2O_LAUNCHER_LOG` (every launcher version supports it).
- `cod2online.log` (patch DLL) and `main\console_mp.log` copied from the home folder after the session, only if written during it.
  Debug mode passes `+set logfile 2` (unbuffered console log, survives a crash) and `COD2ONLINE_DEBUG=1` to the launcher/game
  (the patch DLL may log more when it is set; the prelauncher adds no logging to the mod itself).
- `config_mp.cfg` of the newest profile (`main\players\*`).
Newest 30 sessions are kept. The prelauncher's own log: `logs\prelauncher.log` (rotated at 1 MB); its tail goes along with an upload.

After a session that did not end with 0 (or 3, not started) the prelauncher asks whether to send feedback; yes opens the FEEDBACK tab with that session selected (nothing is sent without the preview and OK).

### Restart after a start-up crash
A client start (PLAY, JOIN, connect, Steam lobby, host with client) that ends with 0xC0000005 within 20 s is started again with the
same arguments, at most 5 times, each as its own session. Reason: Wine on Apple Silicon crashes on about a third of the starts
(`docs\FIXES.md` row 26). Also under Wine another exception code in that window counts as a crash (`0xC0000000`-`0xCFFFFFFF`,
e.g. `0xC0000029`); exit code 1 (a kill) and `0xFFFFFFFF` (`exit(-1)` after an error dialog) do not. Dedicated servers, other
exit codes and crashes later in the game are never retried. `prelauncher.log`:
`session <dir> ended in a crash after 4 s; retrying (1/5)`, and after the last one `...; 6 starts crashed, not retrying`; the status line
and the crashed session's `system.txt` say it too. The feedback question only comes after the last attempt. The 20 s run from the start of
CoD2Online.exe, so a first start that also downloads an update can fall outside it.
Tests: `COD2O_TEST_CRASH_WINDOW_MS` (another limit), `COD2O_TEST_START=host` (skip-window start presses HOST).

### Wine: crash dialog off and the start-up hang watchdog
On the Mac the crashed game usually does not end: Wine's crash dialog / `winedbg` holds it, the window stays black and the session
never finishes, so the restart above never happens. Two things, both only when the prelauncher itself runs under Wine (registry key
`HKCU\Software\Wine` exists); on Windows nothing changes. A direct start (TwoFly host/join, the command line) gets the same
protection from the launcher itself (`docs\LAUNCHER.md` "Start-up guard under Wine"); the two never overlap, because the
prelauncher sets `COD2O_FROM_PRELAUNCHER` for its own starts.
- **Crash dialog.** At start-up the prelauncher sets `HKCU\Software\Wine\WineDbg\ShowCrashDialog` to 0, so Wine ends a crashed program.
  Logged only when it had to be changed: `wine: crash dialog disabled (ShowCrashDialog=0)`. It applies to the whole Wine prefix and the
  previous value is not put back: the dialog only ever blocks an unattended start.
- **Watchdog.** While a client session starts, its thread reads `Documents\My Games\CoD2-Online\cod2online.log` every second (only a log
  written during this session; the mod opens it share-readable, `_fsopen(..., _SH_DENYWR)` in `src\core\log.cpp`). If 60 s after
  the start that log has `wine: running under Wine` but no `framepacing: first frame
  presented`, the start hangs: CoD2Online.exe and the `CoD2MP_s_retail.exe` / `CoD2MP_s.exe` / `winedbg.exe` processes below it are ended
  and the game is started again, sharing the 5 restarts with the crash rule. The game must also have had its log for at least half
  of those 60 s, so a start that first downloads an update is not cut short. 60 s (was 35 s): a healthy Mac start was measured at
  35.8 s to its first frame (DXVK/MoltenVK pipeline compilation); 35 s cut that start short. The 6th (last) start gets three times
  the limit (180 s), so a slow Mac is not killed six times in a row.
- **Never touched:** a session that has shown its first frame (a later hang is not a start-up hang), dedicated servers, other CoD2
  processes that do not belong to the session, a log without the Wine line (old mod), a log with a dedicated server command line
  (another process holds the same file), a log showing an error dialog (`engine error:` or a Windows message box), and a log saying that the mod could not hook
  Present or skipped a Direct3D step (then the first-frame line may never come in a healthy game).

`prelauncher.log`: `session <dir> did not reach the main menu in 60 s; restarting (1/5)`, after the last one `...; 6 starts failed, not
restarting`; the session's `system.txt`: `The game did not start (black screen); starting it again (1/5) ...`. Exit code of an ended session: 1.
Tests: `COD2O_TEST_WINE=1`, `COD2O_TEST_WINE_REG` (another key than `Software\Wine`), `COD2O_TEST_STARTUP_MS`, `COD2O_TEST_GAMELOG`.

## Discord
Upload = one webhook message: summary (who, session, result, versions, the description) + the files as attachments
(`multipart/form-data`, `payload_json` + `files[n]`, `?wait=true`). Discord allows 10 MB per message: above 8 MB in total the
largest files are cut to their END (where the error usually is). `allowed_mentions` is empty and `@` is rewritten, so nobody gets pinged.
Privacy filter on everything uploaded: the user profile path becomes `%USERPROFILE%`; lines with a CD key or a password value
(`set/seta ... password`) are blanked, and the saved CD key itself is replaced by `[CD key]` wherever it appears.

Webhook URL: NOT in git. A Discord webhook in a public repo gets revoked by Discord's secret scanning, and the repo is public.
The build reads `secrets\discord_webhook.txt` (gitignored, one line) or env `COD2O_DISCORD_WEBHOOK` and writes
`build\launcher\gen\webhook_gen.h` (`tools\gen_webhook.ps1`), XOR-obfuscated so it is not a plain string in the exe. The owner
accepted that it can be extracted from the exe (2026-12-11). Without it the build warns and the send button says no webhook is built in.
`discord_webhook=` in `prelauncher.ini` overrides it (e.g. after the webhook was rotated).

## Self-update
Rule: exes in public repos update themselves at start. A release carries `CoD2Online-Prelauncher.exe` and the manifest says
`"prelauncher": { "file", "version", "size", "sha256" }` (`tools\release\make-modpkg.ps1`). At start the prelauncher fetches the
release list (the signed update list, else `api.github.com/repos/patatties/cod2-online/releases`, see docs\LAUNCHER.md "Auto-update (mod)"; also used for the version list); when the newest non-prerelease
names a newer prelauncher it is downloaded (https, github.com hosts only, size + SHA-256), installed to
`Documents\My Games\CoD2-Online\cache\prelauncher\<version>\` (+ `.sha256`; prelauncher 0.3.2+, before that `%LOCALAPPDATA%\CoD2-Online\prelauncher\`) and started with `--origin <folder of CoD2Online.exe>`; the old
one exits (only when no game/server/upload is running; otherwise at the next start). Every later start of the original exe hands
over to the newest valid installed copy (hash + version resource must match). A copy started with `--origin` never hands over
again, so a bad install cannot loop. An open copy that hands over keeps its window until the new copy's window is up, so a copy with
`--origin` counts only a window of its own version as "already running" (docs\FIXES.md row 49). The newest two are kept. The install renames a staged folder (`.stage-<pid>` -> `<version>`);
while a sync or scan client holds the new file for a moment that rename is retried for ~2 s and logged (`launcher\busyfile.h`,
docs\LAUNCHER.md "Auto-update (mod)").

## State (CLAUDE.md: stateless exe, state in Documents\My Games)
`Documents\My Games\CoD2-Online\prelauncher.ini` (UTF-16: exe path, version choice, mode, debug, extra options, name, host
settings, server source, filters, `skip_window`, `master_servers`, `discord_webhook`), `favorites.txt` (`ip:port<TAB>name`),
`recent-servers.txt` (`ip:port<TAB>name<TAB>unix time`, newest first), `cdkey.dat` (DPAPI), `cdkey.verdict` (the game's answer to that key), `logs\`.
`COD2ONLINE_HOME` overrides the folder (tests), like the patch DLL. The old `borderless` / `borderless_applied` keys (removed option) are deleted from the ini at start.

## Flags
`--no-update` (no self-update, no hand-over), `--game-exe <path>`, `--origin <dir>` (set by the hand-over),
`--selftest --out <file> [--game-exe <exe>]` (tests, no window).
Test-only env: `COD2O_LOCAL_ROOT`, `COD2O_PRELAUNCHER_FEED`, `COD2O_TEST_WEBHOOK` (http://127.0.0.1 only), `COD2O_TEST_UDP`,
`COD2O_SCREENSHOT=<file.bmp>` + `COD2O_TAB=0..4` (3 = FEEDBACK, 4 = SETTINGS) + `COD2O_SCREENSHOT_MS` (show without activating, save the window with PrintWindow, exit; no hand-over or self-update restart), `COD2O_OVERLAY=notes|options` (with a screenshot on tab 0: open that PLAY overlay first),
`COD2O_TEST_SETTINGS_APPLY="r_swapInterval=0;com_maxfps=120"` (check and save these settings right after the config is loaded; one refused value = nothing saved),
`COD2O_TEST_SETTINGS_FILTER=swap` (fills the SETTINGS search box).
`COD2ONLINE_TESTMODE=1` also shows the window without activating it.

## Build and tests
`launcher\build.bat` builds `build\launcher\CoD2Online-Prelauncher.exe` and a 9.0.0 test copy in `build\launcher\pltest\` (self-update
test only, never shipped). `tests\run_background_test.ps1 -Mode prelauncher` (no window: `--selftest`, fake feed, fake Discord,
fake CoD2 server/master in `tests\prelauncher_fakes.ps1`, stand-in game exe; then the hand-over on a hidden desktop (at the start and
by a copy whose window is already open), and a
screenshot of every tab on the hidden desktop, kept in `<TestRoot>\prelauncher-shots\tab0..3.bmp`, plus the two PLAY overlays in `tab0-notes.bmp` and `tab0-options.bmp` and the SETTINGS tab with a small config in `tab4*.bmp`, which also checks a save and a refused value on disk). The selftest also checks the forced `+set r_fullscreen 1` argument, the TwoFly settings (env `TWOFLY_COD2_SETTINGS`: parsing, no forced `r_fullscreen 1`, read-only SETTINGS rows, refused values, appended exactly once; `docs\FIXES.md` rows 35 and 36) and the removal of the old borderless ini keys.
The launcher's `--mod-version` is covered by `-Mode update` (step 9).
