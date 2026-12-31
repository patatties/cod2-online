# CoD2 Online launcher + packer

`CoD2Online.exe` = native x86 launcher (`launcher\`), code signed and nothing behind it; `CoD2Online.dat` = mod blob + vanilla index + trailer
(up to launcher 0.3.8 these were an overlay of the exe);
the raw vanilla game data lives in `CoD2Online.bin`, `CoD2Online.bin.001`, ... next to the exe (built by `tools\pack`).
No runtime dependencies; hashes are CNG SHA-256, the game reads its data straight from the `.bin` parts via the VFS in
`mss32.dll` (`src\proxy\vfs.cpp`), so nothing large is ever unpacked.

## Build
- `launcher\build.bat` -> `build\launcher\launcher.exe` (stub, x86), `pack.exe` (x64), `CoD2MP_s.exe` (test dummy game).
- `tools\pack\make-full.bat` -> `build\CoD2Online.exe` + `build\CoD2Online.bin*` (PRIVATE: contains Activision files; never commit/publish).
  (`COD2_GAMEDIR` overrides the CoD2 install; a stage that already holds `CoD2MP_s_retail.exe` is used as is.)
  `repack\build-repack.bat` (local, never on GitHub) copies the result to `repack\dist\` and verifies it.
- `build\launcher\menutool.exe` (`tools\menutool`): the menu patcher of `launcher\menupatch.h` as a console tool (gen/extract/apply/make; see "Menus").
  Not named `*patch*`: Windows installer detection would ask for elevation.
- Generic: `pack.exe --stub launcher.exe --out X.exe --stage <dir> [--rename from=to] [--mod-stage <dir>] [--mod-version V] [--args "..."] [--exclude name] [--dat] [--reuse <.dat or old exe>]`
  `--dat`: the exe is the stub byte for byte and the rest goes to `X.dat` (the repack for players). `--reuse`: new mod files on the unchanged `.bin` parts.
  Files from `--stage` are vanilla data; files from `--mod-stage` are our mod files (mod blob). If no stage holds `CoD2MP_s.exe`,
  the output is the public mod-only payload (no bins, NeedsSteamBase): all staged files go into the mod blob.
  Default excludes: servercache.dat, games_mp.log, hunkusage.dat, instscript.vdf, pb/, punkbuster/, *.log,
  `zz_cod2online.iwd` (Activision-derived, always generated at runtime, see "Menus"), players/, mods/, steam_appid.txt.
- Icon (not with `--dat`): if a stage holds `CoD2MP_s.exe`, pack.exe copies its first `RT_GROUP_ICON` + the `RT_ICON` images into the stub copy
  (`BeginUpdateResource`/`UpdateResource`, before the payload is appended: `UpdateResource` would drop an overlay). The icon is
  Activision's, so it is never in git; a source without an icon (public mod-only pack) just gives an exe without icon.

## Payload format (launcher\cod2pack.h, format 2)
`CoD2Online.exe` = the released `CoD2Online-Launcher.exe`, `CoD2Online.dat = [mod blob][vanilla index][Trailer]` ("overlay" below), plus `CoD2Online.bin`, `CoD2Online.bin.001`, ...
`[BinHeader][raw file data]`.
- Vanilla files are stored **raw** (uncompressed, no chunk headers), each file wholly inside one `.bin` part; parts stay below 2 GiB
  (`1900 MiB` data per part). The vanilla index (in the `.dat`) holds every file's path, size, SHA-256 and stream offset.
- The mod blob is small, raw, and holds our files (`mss32.dll`, `steam_api.dll`, `patches\*.patch`).
- The Trailer (fixed size, at the very end of the `.dat`) carries `overlaySize`, mod blob and index offsets/hashes, buildId, the
  size and SHA-256 of every `.bin` part, repack/mod version, bin base name and its own SHA-256. All overlay offsets are relative
  to the overlay start, so they are the same in the `.dat` and behind an old exe. Paths are
  validated (no `..`, drive or absolute paths). The payload id is the first 8 hex bytes of the trailer SHA-256.
- Legacy format 1 (`pak_format.h`: 8 MB LZMS chunks in the exe) is kept only for reading old exes in the prelauncher.

## Runtime behaviour (full VFS repack)
1. `UpdateCheck()` (`launcher\update.h`): mod auto-update, see "Auto-update" below. Never blocks or fails the start.
2. The launcher extracts **only the loader subset** Windows/engine need on disk before the mod DLL is active: the top-level
   files (CoD2MP_s.exe, CoD2MP_s_retail.exe, CoD2SP_s.exe, gfx_d3d*.dll, mss32_orig.dll, bitmaps, localization.txt, ...),
   `miles\` and `Docs\` (52 files, ~11 MB) plus the small mod blob, into `%TEMP%\CoD2Online\` (in ~0.25 s). An old leftover loader
   folder is removed at the start; the folder is removed again when the launcher exits (also after a crash: the next start cleans it).
   The 3.5 GB `main\*.iwd` files are **never** unpacked.
3. Menus: `main\zz_cod2online.iwd` is generated from the stock iwds read straight out of the `.bin` parts (virtual byte-range
   zip reader in `menupatch.h`) + `patches\*.patch`, see "Menus"; written into the loader folder.
4. Play mode is picked from the extracted exes (see "Play modes"). The game is started from the loader folder with
   `COD2ONLINE_VFS_EXE=<the .dat>` (the exe when the data is still in it) and `COD2ONLINE_VFS_ROOT=<loader folder>`; the patch DLL (`src\proxy\vfs.cpp`) serves every
   vanilla file from the `.exe`/`.bin` parts through IAT hooks (main module only). `mss32.dll` proxy, `steam_api.dll` and patches
   are real files in the loader folder (physical files win over the archive). Settings/saves stay in `Documents\My Games\CoD2-Online\`.
5. The launcher no longer creates `%LOCALAPPDATA%\CoD2-Online\cache\`; old 3.5 GB caches from earlier exes are removed best effort
   at the first start. Mod updates and the prelauncher cache live in `Documents\My Games\CoD2-Online\cache\` (`mod\`, `prelauncher\`;
   on a Mac also `shaders\`, see "Shader cache on a Mac");
   old `%LOCALAPPDATA%\CoD2-Online\mod|prelauncher` folders from launchers before 0.3.2 are removed best effort at the first start.
   `--verify-only` rehashes the trailer, index, mod blob and every `.bin` part and unpacks nothing.
- Mod-only payloads (public variant, NeedsSteamBase) keep the old cache dir layout: mod blob extracted into
  `%LOCALAPPDATA%\CoD2-Online\cache\<id>\` + Steam engine files seeded / iwds hard-linked around it (see "Steam mode").
- `--verify-only` (full archive: trailer/index/mod blob/every `.bin` SHA-256; mod-only: extract/seed and verify menus, no game),
  `--repair` (full archive: verify only; mod-only: re-extract bad files), `--no-ui`, `--no-update`, `--sp`, `--mp`, `--cache-dir <p>`,
  `--game-dir <p>` (Steam install override), `--version`, `--lan`, `--steam`, `--detect-only`, `--update-only` (launcher >= 0.2.3),
  `--mod-version X` as before.
`--mod-version X` (launcher >= 0.2.0, set by the prelauncher, docs\PRELAUNCHER.md): use exactly mod X: the payload's own files if X is its version (or older), else the installed
`mod\X\`, else release `vX` is downloaded (`releases/tags/vX`, same checks as an update). No newer version is installed while pinned; a pinned dir is never pruned. Not available -> logged, payload's mod.
Env: `COD2O_TEST_UPDATE_URL` (tests only: replaces the release API URL, https or http://127.0.0.1), `COD2_GAMEDIR` (Steam install override), `COD2O_UI_OFFSCREEN` (test aid: hide progress window off-screen),
`COD2O_LAUNCHER_LOG=<file>` (test aid: append the launcher log there), `COD2O_TEST_BUSY_MS=<ms>` (test aid: hold a file the updater has just written, see "Auto-update (mod)"), mode test fakes `COD2O_TEST_MODE_INPUTS`, `COD2O_TEST_STEAM_REG`, `COD2O_TEST_ACTIVISION_REG` (see "Play modes"),
start-up guard test fakes `COD2O_TEST_WINE`, `COD2O_TEST_WINE_REG`, `COD2O_TEST_CRASH_WINDOW_MS`, `COD2O_TEST_STARTUP_MS`, `COD2O_TEST_GAMELOG` (see "Start-up guard under Wine").
`TWOFLY_COD2_SETTINGS` (set by TwoFly on macOS): game settings for this start, e.g. `r_fullscreen=0 com_maxfps=0 r_swapInterval=1`; allow-list `r_fullscreen`, `com_maxfps`, `r_swapInterval`, `r_aaSamples`, `r_textureMode`, `r_anisotropy`, `r_picmip_manual`, `r_picmip`, `r_picmip_bump`, `r_picmip_spec`, appended as `+set <name> <value>` after every other game argument for client starts (never dedicated servers or `--sp`). Exactly once: when the prelauncher's session arguments already end with the same `+set` pairs the launcher skips its own append (`twofly settings: ... already at the end of the game arguments (prelauncher); not appended again`); direct starts and older prelaunchers still get them appended here (fix 36). Without it nothing changes. See `docs\ARCHITECTURE.md` "TwoFly game settings".

## Windowed size clamp (fix 36)
With `r_fullscreen 0` (TwoFly on macOS, or a player's own windowed start) a requested `r_mode` / `r_customMode` that is
wider or taller than the monitor (e.g. a stale `r_mode "2560x1664"` on a 1470x956 Wine desktop) is clamped to the monitor
rect: the game window becomes a borderless `WS_POPUP` window at the monitor origin with the monitor's width x height,
and the D3D9 back buffer, viewport and aspect use that size too (no mini picture). A windowed size that fits stays a
normal window (borderless when it equals the monitor); fullscreen is untouched. Log: `game window created: 1470x956
borderless (requested 2560x1664 does not fit the display 1470x956)`. Details: `docs\FIXES.md` row 36, `docs\ARCHITECTURE.md`
"Windowed size clamp".

## Start-up guard under Wine (launcher 0.3.3+)
On a Mac (Wine 11.23 on Apple Silicon through Rosetta 2) a direct start (TwoFly host/join, the command line; anything that does
not come from the prelauncher) can crash a few seconds in (`0xC0000005`, or `0xC0000354` = `STATUS_DEBUGGER_INACTIVE` when the
crash handler ends; WineHQ bug 60494 / 60034, a Rosetta fault in `wow64cpu`), or show no first frame for a long time or at all
(DXVK compiles its pipelines on MoltenVK: 7-115 s measured; some starts never get there). The crash itself is fixed in TwoFly's
Wine since patatties/twofly#9: its `wow64cpu.dll` is built from Wine 11.23 source with CodeWeavers' CrossOver 26.3
`lcall`/`lretq` workaround; the guard below stays as a fallback (and for slow starts). The launcher gives such a start the same
protection the prelauncher gives its own sessions
(`docs\PRELAUNCHER.md`). It is active only when the launcher runs under Wine (`HKCU\Software\Wine` exists), no
`COD2O_FROM_PRELAUNCHER` is set (the prelauncher's session: it has its own retry and watchdog) and the game command line is not a
dedicated server (`+set dedicated 1` or `2`; a dedicated server never shows a frame). On Windows nothing changes.
- **Crash dialog**: `HKCU\Software\Wine\WineDbg\ShowCrashDialog` = 0, so a crashed game ends instead of being held by `winedbg`
  (`wine: crash dialog disabled (ShowCrashDialog=0)`, logged only when it had to be changed).
- **Start-up crash**: the game died within 20 s with `0xC0000005` (or under Wine with another exception code,
  `0xC0000000`-`0xCFFFFFFF`; 0/3 are normal ends, 1 is a kill, `0xFFFFFFFF` is `exit(-1)` after an error dialog) **after it
  reached WinMain** (the game's `COD2ONLINE_STARTED_EVENT`; a Steam DRM failure ends before that and is never retried): the
  game is started again with the same arguments, at most 5 times.
- **First-frame watchdog**: 60 s after the game started, a `cod2online.log` of this start that has `wine: running under Wine`
  but no `framepacing: first frame presented` (and not "not hooked", "Present=failed", "d3d: exception", "engine error:" or
  "message box '", and not a dedicated server command line) means the start hangs: the game and the game/`winedbg.exe` processes below it are
  ended and it is started again, sharing the 5 restarts with the crash rule. The log must also be at least half of those
  60 s old. A start that shows its first frame is never touched again. The 6th (last) start gets three times the limit
  (180 s) before it is given up, so a slow Mac is not killed six times in a row. The 60 s keeps the fast healthy starts
  (9-36 s measured) and restarts the rare one that takes longer (113 s in the 2026-12-21 logs: a fresh start is usually
  faster); it replaced 35 s, which cut a measured 35.8 s start short. The mod opens `cod2online.log` share-readable
  (`_fsopen(..., _SH_DENYWR)`, `src\core\log.cpp`), so the watchdog can read it while the game runs.
- **Log** (`launcher.log` / `COD2O_LAUNCHER_LOG`): `start-up guard: on (Wine): crash retry within 20 s and first-frame watchdog
  60 s, up to 5 restarts`; every start `game ended: exit code <n> (0x<hex>) after <s> s` (+ `(before WinMain)`); `start-up guard:
  the game crashed at start-up (0xC0000005 after 10.1 s); starting it again (1/5)`; `start-up guard: no first frame 60 s after
  the start; stopped CoD2MP_s_retail.exe, winedbg.exe` + `start-up guard: starting the game again (1/5)`; after the last one
  `start-up guard: 6 starts crashed, not retrying` or `6 starts failed, not restarting` (exit code 1).
- **Never touched**: dedicated servers (`+set dedicated 1|2`), `--sp`, a log of an earlier run, a log without the
  Wine line (old mod), a log with a dedicated server command line (another process holds the file), a log showing an error
  dialog (`engine error:` or a Windows message box, e.g. a fatal start-up error the player is reading), and Windows.
Tests: `-Mode launcher` (`COD2O_TEST_WINE=1` plus `COD2O_TEST_WINE_REG` fake registry key; the stand-in game simulates exits
and logs via `DUMMY_EXITS`, `DUMMY_LOGS`, `DUMMY_RUN_MS`, `DUMMY_CHILD`).

## Registry folder on a Mac (fix 50)
In a map the mod closes the folder of Wine's registry for half a second in every 30 s (`docs\FIXES.md` "Registry save on a Mac"). A game
that is killed in such a moment leaves it read-only; Wine would run on, but save no registry. The launcher makes it writable again after
every game and at its own start, and logs it: `wine: the registry folder was read-only after the game: writable again`. macOS hosts only.

## Shader cache on a Mac (launcher\shadercache.h, fix 51)
On a Mac mtld3d (Direct3D 9 on Metal) writes every shader and pipeline it built to `mtld3d_shaders.bin` next to the game's exe,
and builds them all at the next start, before the first picture. The game runs from the temporary loader folder, which is removed
after every game, so that file never saw a second start. Under Wine, with the full package, the launcher keeps it in
`Documents\My Games\CoD2-Online\cache\shaders\` between two games:
- right before the game starts it is moved into the loader folder (`shader cache: 118 KB put next to the game`);
- after a game that showed a picture (`framepacing: first frame presented` in its `cod2online.log`) it is moved back
  (`shader cache: 131 KB kept for the next start`);
- a start that crashed or hung loses it (`shader cache: dropped, the start failed`; in a prelauncher session it just stays behind
  in the loader folder), so a damaged file can never stop the game twice;
- a launcher that was killed leaves the loader folder behind: the next start saves the file from it first, by the same rule.
Dedicated servers and `--sp` do not touch it. mtld3d checks the file itself (version, checksum per record, cut-off end) and starts
an empty one when it does not fit. Deleting it is harmless: the next start builds the shaders again.
Tests: `-Mode launcher`, a small full package with the stand-in game (`DUMMY_SHADERS`).

## Play modes (who may play, and how)
Owner's rule (2026-12-10): whoever does not have the game on Steam must not take part via Steam, but the game keeps working in
LAN/IP mode for legitimate retail owners. We never circumvent copy protection: no DRM bypass, no unwrapping/patching of the
Steam stub, no CD-key generation, no cracked or no-CD exe. Only two legitimate ownership paths, decided by `launcher\mode.h`:

| Mode | Who | Exe | What works |
|---|---|---|---|
| steam | Steam running + logged in + CoD2 (AppID 2630) in the library | Steam `CoD2MP_s.exe` (SteamStub DRM checks ownership itself) | Steam lobbies/relay (Spacewar 480) + LAN + direct IP |
| lan | the player's own retail CD key | official retail 1.3 exe, packed as `CoD2MP_s_retail.exe` | LAN browser ("Local") + direct IP only; no SteamAPI init, no Spacewar, Steam tab shows only "Steam not available - LAN/IP only" |
| none | neither | - | a message explaining both options; nothing is started (exit 3) |

Detection (offline, a few ms; `--detect-only` logs it):
- Steam running: `HKCU\Software\Valve\Steam\ActiveProcess\pid` is a live process whose image is `steam.exe` (the value survives a crash);
  logged in: `ActiveProcess\ActiveUser` != 0. In the library: `HKCU\Software\Valve\Steam\Apps\2630` exists or an `appmanifest_2630.acf`
  is in a Steam library. Steam's real licence list is not readable offline, so this is a heuristic; the Steam exe's own DRM is the final check.
- Retail exe: `CoD2MP_s_retail.exe` next to the Steam exe (private payload), or a retail `CoD2MP_s.exe` in `--game-dir` (own retail install).
  It is only used if it is byte-for-byte the official file: 1,974,272 bytes, SHA-256 `8f482e647b250babe098c6e3deb10129f9a935d013e852c99689cf8dff0d12cc`
  (`kRetailSha256`); anything else is logged and ignored.
- CD key stored: the `codkey` value exists under `HKLM\SOFTWARE\(WOW6432Node\)Activision\Call of Duty 2` (or its UAC VirtualStore copy).
  Only its presence is queried (`RegQueryValueEx` without a data buffer); the key is never read, logged or sent. The stock retail game
  itself asks for the key (its stock CD-key prompt) and stores it there; we leave that stock behaviour alone.
  A key in `cdkey.dat` (typed in the prelauncher, or accepted by the game before; `docs\PRELAUNCHER.md` "CD key") counts too. The
  launcher looks at that file only when it is about to ask the question below, and only whether there is a key in it. The mod gives
  the key to the game, which checks it itself.
- Decision (auto): Steam usable -> steam. Else retail exe + key stored -> lan. Else retail exe, no key yet -> dialog "Do you own Call of Duty 2
  with your own retail CD key? Start in LAN mode?" (Yes -> lan, the game asks for the key; No -> nothing started). Else -> none.
  `--lan` / `--steam` force a mode (still only with the matching exe). `--no-ui` never asks: ask -> not started (exit 3).
- Fallback: the launcher creates an event and passes its name in `COD2ONLINE_STARTED_EVENT`; the patch DLL sets it when the game reaches
  WinMain, i.e. after the SteamStub check passed. If the Steam exe exits without it, the DRM refused (it has shown its own
  "Failed to find Steam"/ownership message: that one dialog is accepted, we never touch the stub) and the launcher offers LAN mode
  with the same Yes/No question (if a retail exe is present), or explains the two options.
- The game gets `COD2ONLINE_MODE=steam|lan`. The DLL (`src\mod\mode.cpp`) treats the retail exe (PE header: 4 sections, entry RVA
  0x17DB54) as lan whatever the variable says. In lan mode `cod2steam_init` is never called (no `steam_api.dll` load, no AppID 480),
  `cod2o_steam_lan` = 1 hides the Steam tab's lobby controls (`dvarTest`/`hideDvar` in `joinserver.menu.patch`) and the version
  text says `| LAN`. The child gets the Steam folder on PATH only in steam mode.

Payload: `tools\pack\make-full.bat` stages `W:\Call of Duty 2\CoD2MP_s.exe` (the owner's old retail install, read only; override
`COD2_RETAIL_EXE`) as `CoD2MP_s_retail.exe` after checking its SHA-256 (any other file: build error). Activision file: never in git
(`.gitignore` `CoD2MP_s*.exe`) or a public release; the public mod-only variant has no retail exe (LAN mode only via `--game-dir <own retail install>`).

Authenticity of that retail exe (checked 2026-12-10, without running anything but our DLL's own in-process compare): PE time stamp
2006-05-02, linker 7.10, four standard sections, no overlay, PDB path `c:\builds\pc_1.3_1_1\...`, build string `pc_1.3_1_1`, all stock
CD-key strings and code present, no crack-group strings; byte-identical (git blob SHA-1 `5abdd429...`) to the `bin/windows/CoD2MP_s.exe`
that the CoD2x project publishes as the 1.3 retail binary; and its whole `.text` (1,645,581 bytes) and `.data` are identical to the
unpacked image of Valve's Steam exe (only imports, debug directory and resources differ), so no CD-key/no-CD code patch is in it.

## Auto-update (mod)
Policy (CLAUDE.md): mods in public repos auto-update at start. Public repo `github.com/patatties/cod2-online`; procedure in `docs\RELEASING.md`.
- Every start (payload mode; not with `--no-update`; `--verify-only` stays offline): WinHTTP GET
  `https://api.github.com/repos/patatties/cod2-online/releases/latest`, User-Agent `CoD2Online-Launcher` (nothing else is sent), timeouts 3 s each
  (one question <= 5 s; a GitHub that never answers is asked once per start: 4 s, and 4 s more when the update list never answers either). Offline/404/timeout/garbage: log and carry on, the game starts with what is there.
- **Signed update list first, GitHub second** (Peter, 2026-12-31; `launcher\updatelist.h`, used by the mod update, the launcher self-update and
  the prelauncher): one signed file (ECDSA P-256) names the newest releases with the size and SHA-256 of every file, and the files are next to it.
  A wrong signature, a lower serial than the last list, or half a file is no answer: GitHub is asked as described here. A file with
  another size or SHA-256 is fetched from GitHub, and must be the same file there. When the list was compared with GitHub more than a
  day ago GitHub is asked as well (once a day), and when it has another version that one counts until the list is newer. Kept in
  `cache\updates-list.json` and `cache\updates-github.txt`. Not used by the Mac app (`mac\app`), which still asks GitHub.
  Test env: `COD2O_TEST_UPDATES`, `COD2O_TEST_UPDATES_KEY`, `COD2O_TEST_UPDATES_GITHUB`, `COD2O_TEST_UNREACHABLE=<part of a server name>[;<part>]`. Tests: `-Mode update` step 13, `-Mode prelauncher`.
- "Mod version in use" = the newest valid update in `Documents\My Games\CoD2-Online\cache\mod\<version>\`, else the payload's `--mod-version`. If the tag is newer:
  download `manifest.json` (asset urls must be https on github.com / *.githubusercontent.com), check version == tag, download the
  `.pkg` named there (progress window "Updating mod X -> Y ...", only shown when a download happens), verify package SHA-256, every file's
  size + SHA-256, and that paths are exactly `mss32.dll` or `patches\<name>.patch` (never `steam_api.dll`, never an iwd, never other names).
- Install: stage in `mod\.stage-<ver>-<pid>\`, verify again, rename to `mod\<ver>\` (atomic), keep the newest 2 valid versions (rollback),
  delete older/invalid/stale ones. An update dir that fails its hash check at start is ignored (-> previous version -> payload's mod).
- Busy files (fix 48, `launcher\busyfile.h`): a sync or scan client (OneDrive or iCloud on a synced Documents folder, Synology
  Drive, a virus scanner) opens a file we have just written for a moment, and a rename/replace/delete of it or of its folder then
  fails with access denied / sharing violation. Those steps (the stage rename, placing an overlay file, removing an old overlay file,
  the prelauncher install rename, the exe renames of the launcher self-update) are tried up to 10 times in ~2 s, every retry and
  the outcome in the log (`update: rename .stage-0.5.0-23560 -> 0.5.0: busy (error 5), retry 1 of 9 in 50 ms`, `...: done at try 2
  (62 ms)` / `...: still busy, giving up at try 10 (2063 ms, error 5)`); other errors fail at once as before.
- Apply: after the loader extraction / mod blob unpack, the files of the active update are copied over the loader folder (full
  repack) or run dir (`cache\<id>\`; mod-only variant, `.overlay-files` remembers which, so a rollback restores the payload's file
  even if the size is equal).
- Package format `C2MODPK1` (uncompressed, ~230 KB) and manifest layout: header of `tools\release\make-modpkg.ps1`.
- The launcher part of the exe updates itself too: see "Launcher self-update" below.
- Tests: `tests\run_background_test.ps1 -Mode update` (fake feed `tests\update_feed_server.ps1` on 127.0.0.1): offline, newer, same/older, bad file hash,
  bad package hash, path outside the whitelist (steam_api.dll, an iwd), `--no-update`, prune/rollback, damaged update dir; step 12
  holds a just-written file with `COD2O_TEST_BUSY_MS=<ms>` (test aid: kept open without delete sharing for that long): 600 ms ->
  retried and installed (mod, prelauncher, new launcher exe), 4 s -> gives up after ~2 s as before, the next start installs it.

## Launcher self-update (launcher\selfupdate.h)
Peter (2026-12-11): the single exe updates itself in place, like his other games; a launcher change no longer needs a new private exe.
- Each release carries the bare stub `CoD2Online-Launcher.exe` (`build\launcher\launcher.exe`, our code, no payload) and names it in
  `manifest.json` under `launcher` (file, version from its version resource, size, SHA-256).
- At a normal start (UI; not `--no-ui`/`--no-update`/`--verify-only`), before the prelauncher step: if that version is newer than
  `LAUNCHER_VERSION`, download + verify it (progress window "Updating CoD2 Online launcher ..."), and write it as `CoD2Online.exe.new` next to the exe.
  It becomes the exe byte for byte: one byte more and its code signature is worthless. The `.dat` and the `.bin` parts stay untouched.
  It is read back and checked, then `CoD2Online.exe` -> `.old` (a running exe can be renamed),
  `.new` -> `CoD2Online.exe` (each rename, and the restore of `.old` when the second one fails, is retried for ~2 s while a sync or
  scan client holds the file: see "Busy files" above), and the new exe runs with the same
  command line and `COD2O_LAUNCHER_UPDATED=<old version>` (no second update); the old process waits and returns its exit code.
- `.old`/`.new` leftovers are deleted at the next start. 
  Every failure: logged, the old launcher carries on.
- Launchers up to 0.3.8 write [new launcher][mod blob][index][trailer] into the exe. The first start of the new launcher moves that data to
  `CoD2Online.dat` (`MoveDataOut`: `.dat` first, then the exe, so a start that is cut off can be done again) and the exe is the released
  launcher again. Not possible (read-only folder, disk full): the game starts from the exe as it is and the next start tries again.
  Data in the exe wins over a `.dat` next to it: only an older launcher or an older copy puts it there.
- Bootstrapping: exes from before launcher 0.2.2 cannot update themselves; replace those once by hand.
- Tests: `-Mode update` step 10 (padded stub announced as 9.0.0; `COD2O_TEST_SELFUPDATE=1` allows it with `--no-ui`).

## Update only (`--update-only`, launcher 0.2.3+, for TwoFly)
`CoD2Online.exe --update-only` runs the normal self-update and exits: never the game, never the prelauncher, never a message box.
- Same checks, files and places as a normal start: the launcher in place (as above; the new exe finishes the run with the same
  command line), the mod package into `Documents\My Games\CoD2-Online\cache\mod\<version>\`, and the prelauncher into
  `Documents\My Games\CoD2-Online\cache\prelauncher\<version>\` when the release has a newer one. Nothing is extracted, nothing is started.
- A progress window only while something downloads; `--update-only --no-ui` shows no window at all.
- Exit code: `0` up to date or updated, `1` an update failed (offline, bad download, busy), `2` updates are off (`--no-update`,
  or an exe without a game payload, which has nothing to update). `--mod-version X` works as at a normal start.
- One line per run in `Documents\My Games\CoD2-Online\logs\update.log`, e.g.
  `2026-12-13 18:00:00 update-only (launcher 0.2.3): exit 0: up to date: launcher 0.2.3, mod 0.1.13, prelauncher 0.3.0`.
- `Documents\My Games\CoD2-Online\mod-version.txt` holds the mod version the exe starts (the newest installed update, else the
  payload's mod); written by `--update-only` and by every normal start. TwoFly reads it (profile `versionFile`).
- An exe older than launcher 0.2.3 does not know the switch (it would start the game): it gets 0.2.3 at its next normal start.
- Tests: `run_background_test.ps1 -Mode update` step 11.

## Prelauncher (launcher\prelaunch.h)
A plain start of `CoD2Online.exe` (no arguments, UI allowed) opens `CoD2Online-Prelauncher.exe` with `--game-exe <this exe>`
and exits (Peter, 2026-12-11: the normal exe must show the prelauncher). Where it comes from, first hit wins: the newest valid
copy in `Documents\My Games\CoD2-Online\cache\prelauncher\<version>\` (exe + `.sha256`, the layout of the prelauncher's own
self-update), `CoD2Online-Prelauncher.exe` next to the exe, or a download of the `prelauncher` entry of `manifest.json` in the
latest release (size + SHA-256 checked, installed into that folder). Any failure: logged, the game starts directly.
No prelauncher when: `--no-prelauncher`, `--no-ui`/`--verify-only`/`--detect-only`, any other argument (e.g. `+connect` from
a shortcut), env `COD2O_NO_PRELAUNCHER=1`, or the start comes from the prelauncher (`COD2O_FROM_PRELAUNCHER=1`, and
`COD2O_LAUNCHER_LOG`, which prelauncher 0.1/0.2 already set). Tests: `COD2O_TEST_PRELAUNCH_ONLY=1` decides, opens and exits
(0 opened, 5 not wanted, 6 none found); `run_background_test.ps1 -Mode prelauncher` covers all of this.

## Menus (Steam tab): generated on the user's machine
Neither git nor a release (nor the private exe) carries an Activision-derived menu: our edits ship as `patches\*.patch` (from `assets\patches`,
payload or mod update). After extraction/overlay/Steam seeding, inside the extract mutex, `GenerateMenus` (`launcher\menupatch.h`):
- reads each patch's target (`ui_mp/joinserver.menu`, `ui/options_look.menu`) from the stock iwds: for the full VFS repack straight
  from the `.bin` parts through a virtual byte-range zip reader (never unpacked); for the mod-only variant from run dir `main\*.iwd`
  (hard links) or the Steam install's `main\` in the fs_cdpath fallback; all `*.iwd` except `zz_cod2online.iwd`, sorted by name
  case-insensitively, last one holding the file wins (as in the game). Own zip reader + inflate (no libraries, no downloads); CRC-checked.
- checks the stock SHA-256 from the patch, applies the hunks (each with an 8-hex anchor hash of its stock context), checks the result SHA-256;
- writes `main\zz_cod2online.iwd` (store-only zip, fixed timestamp, written as `.part` + rename). The zip comment `cod2o-menus <key>` holds a hash of
  (file, stock SHA-256, patch SHA-256) of every entry: same key and intact entries -> reused, nothing written.
- Any failure (stock differs, e.g. another game version; patch damaged; iwd unreadable): logged (`menus: ...`), the stale iwd is deleted, no Steam
  tab, the game starts anyway. A payload that still contains a prebuilt `main\zz_cod2online.iwd` is left alone.
`zz_cod2online.iwd` is never packed (pack.exe default exclude) and never accepted from an update. `build.bat` runs the same code
(`build\launcher\menutool.exe gen`) to put a dev copy in `build\mod\main\` for the DLL tests. Editing the menu: docs\STEAM.md.

## Final layout
Full VFS repack (on disk, next to each other):
```
CoD2Online.exe        the launcher, signed                                 ~0.5 MB
CoD2Online.dat        mod blob, vanilla index, trailer                     ~1 MB
CoD2Online.bin        raw vanilla stream part 0 (BinHeader + files)        ~1.79 GiB
CoD2Online.bin.001    raw vanilla stream part 1                            ~1.74 GiB
```
At runtime the launcher extracts only the loader subset + mod files to `%TEMP%\CoD2Online\` (removed on exit):
```
%TEMP%\CoD2Online\CoD2MP_s.exe, CoD2MP_s_retail.exe, CoD2SP_s.exe, gfx_d3d*.dll
%TEMP%\CoD2Online\mss32.dll         our proxy (build\mod), mss32_orig.dll the game's own Miles DLL
%TEMP%\CoD2Online\steam_api.dll     third_party\steamworks\redistributable_bin (build\mod)
%TEMP%\CoD2Online\patches\*.patch   our menu patches (build\mod)
%TEMP%\CoD2Online\miles\, Docs\, localization.txt, bitmaps, version.inf
%TEMP%\CoD2Online\main\zz_cod2online.iwd  our menus, generated at start from the .bin iwds (see "Menus")
```
`main\*.iwd` are NOT in that folder: the VFS in `mss32.dll` (`src\proxy\vfs.cpp`) serves them (and every other vanilla file)
straight from `CoD2Online.exe`/`.bin*` via IAT hooks on the game exe's kernel32 imports (main module only). Virtual handles are
real disk handles (CreateFile on the repack exe) so CRT checks pass; physical loader files win over archive entries; `FindFirstFile`
merges physical and virtual entries (so the generated zip iwd is seen next to the stock iwds); write-opens inside the loader folder
materialize the virtual file into the temp folder; writes/state go to the game's `fs_homepath` = `Documents\My Games\CoD2-Online\`.
`build.bat` stages `build\mod`; `tools\pack\make-full.bat` = `--stage <CoD2> --rename mss32.dll=mss32_orig.dll --mod-stage build\mod`.
pack.exe default excludes also drop `players\` (profiles), `mods\` (third-party mods) and `steam_appid.txt`.

Mod-only (public) variant keeps the old runtime layout: mod files + seeded Steam engine files in `cache\<id>\`, `main\*.iwd` hard-linked
(or read via `+set fs_cdpath`). See "Steam mode".

## Steam mode (public variant)
- No payload at all: runs the Steam install directly (stock game, no mod).
- Mod-only payload (NeedsSteamBase): Steam install found via registry `SteamPath` + `libraryfolders.vdf` + `appmanifest_2630.acf`. The mod files are extracted to the cache dir,
  then (inside the extract mutex) the Steam install's top-level files and `miles\` are **copied** (never `servercache.dat`, logs, `instscript.vdf`, `steam_appid.txt`;
  never over a mod file; `mss32.dll` -> `mss32_orig.dll`) and `main\*.iwd` are **hard-linked** (no copy, no admin, read-only use). The cache dir is the game's
  fs_basepath; the DLL points fs_homepath to `Documents\My Games\CoD2-Online`, so nothing is written to the Steam folder (same approach as the DLL test folder).
- Cache on another volume than the Steam library (hard link fails): no links; the game gets `+set fs_cdpath "<steam install>"` (the engine reads paks from
  fs_cdpath in FS_Startup, `0x00425486`, and never writes there). Our iwd still comes from the cache dir (fs_basepath), generated from the
  Steam install's iwds.
- Deleting a cache never touches link targets (read-only attribute is only cleared when a delete fails).
- The child environment never carries `SteamAppId`/`SteamGameId`/`SteamOverlayGameId` other than 2630 (docs\STEAM.md, AppID).
- The child's PATH gets the Steam client folder appended (both modes): without it the SteamStub DRM shows "Failed to find Steam"
  even with Steam running (docs\STEAM.md, AppID).
- Manifest `launcher\launcher.manifest` (embedded by `launcher\build.bat`): `asInvoker` + Windows 10/11 supportedOS, so Windows
  installer detection never elevates the 32-bit launcher; pack.exe's icon update keeps it. An elevated launcher is logged as a warning.
## Tests (background only; see CLAUDE.md)
`tests\run_background_test.ps1` cases `launcher` and `update` (dummy game + fake Steam folder: links, cdpath fallback, env, rename, Steam folder unchanged, menu generation with fake zip iwds + a synthetic patch;
real Steam install --verify-only incl. the hash of every generated menu), `repack` (full VFS repack, retail exe LAN mode offscreen: loader subset + mod files extracted to `%TEMP%\CoD2Online`, menus from the virtual `.bin` iwds, DLL log `vfs active` + virtual opens of `main\iw_*.iwd`, main menu reached, temp folder removed, no cache dir, My Games small, `--verify-only` hashes all parts), `-FullExe` (build\CoD2Online.exe `--verify-only`: trailer/index/mod blob/.bin SHA-256, no extraction, icon resource, .bin parts > 3 GB), play mode (decision table, steam/none/ask starts, failed-DRM fallback, gathering from a fake Steam/Activision registry key and a fake running steam.exe, official-retail-exe check), `lan` / `lanplay` (retail exe in LAN mode offscreen: no SteamAPI, Steam tab note; retail dedicated server; LAN browser + direct IP connect in both modes).
Packer/extractor tested with fake stage (random + compressible + empty + unicode names + excluded files), corruption/repair paths, deleted-file restore, old-cache cleanup,
dummy exe start with arg passthrough (exit code propagated), mod-only and no-payload modes, plus one full-size pack/verify. `build\launcher\CoD2MP_s.exe` is the dummy game.
