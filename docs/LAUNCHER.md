# CoD2 Online launcher + packer

`CoD2Online.exe` = native x86 launcher stub (`launcher\`) + payload appended as PE overlay (built by `tools\pack`).
No runtime dependencies; compression is the Windows Compression API (LZMS), hashes are CNG SHA-256.

## Build
- `launcher\build.bat` -> `build\launcher\launcher.exe` (stub, x86), `pack.exe` (x64), `CoD2MP_s.exe` (test dummy game).
- `tools\pack\make-full.bat` -> `build\CoD2Online.exe` (PRIVATE: contains Activision files; never commit/publish).
- `build\launcher\menutool.exe` (`tools\menutool`): the menu patcher of `launcher\menupatch.h` as a console tool (gen/extract/apply/make; see "Menus").
  Not named `*patch*`: Windows installer detection would ask for elevation.
- Generic: `pack.exe --stub launcher.exe --out X.exe --stage <dir> [--stage <dir2>...] [--mod-version V] [--args "..."] [--exclude name]`
  Stages are overlaid in order (later wins). Default excludes: servercache.dat, games_mp.log, hunkusage.dat, instscript.vdf, pb/, punkbuster/, *.log,
  `zz_cod2online.iwd` (Activision-derived, always generated at runtime, see "Menus").
- Icon: if a stage holds `CoD2MP_s.exe`, pack.exe copies its first `RT_GROUP_ICON` + the `RT_ICON` images into the stub copy
  (`BeginUpdateResource`/`UpdateResource`, before the payload is appended: `UpdateResource` would drop an overlay). The icon is
  Activision's, so it is never in git; a source without an icon (public mod-only pack) just gives an exe without icon.
- Public variant: pack only `build\mod` (no `CoD2MP_s.exe` in the stage) -> index flag NeedsSteamBase is set automatically.

## Payload format (launcher\pak_format.h)
`[stub][8 MB chunks, LZMS or raw][index][footer]`. Chunks that do not compress (iwd files are already deflated) are stored raw,
so the full build is ~3.44 GiB (< 4 GB). Footer carries index SHA-256; payload id = first 8 bytes (hex) of it, and the index holds each
file's SHA-256, so the id changes with any content change. Paths are validated (no `..`, drive or absolute paths).

## Runtime behaviour
1. `UpdateCheck()` (`launcher\update.h`): mod auto-update, see "Auto-update" below. Never blocks or fails the start.
2. Payload extracted to `%LOCALAPPDATA%\CoD2-Online\cache\<id>\` (plus `%LOCALAPPDATA%\CoD2-Online\mod\` for updates). Files are written as `.part`, hash-checked, then renamed,
   so an interrupted run resumes and a present file with the right size is trusted. Progress window only when work is needed.
   Other cache ids are deleted afterwards. A named mutex serialises concurrent launchers.
3. Menus (payload mode, also with `--verify-only`): `main\zz_cod2online.iwd` is generated from the stock iwds + `patches\*.patch`, see "Menus".
4. Picks the play mode (see "Play modes"), then starts the Steam `CoD2MP_s.exe` (steam) or the retail `CoD2MP_s_retail.exe` (lan)
   (`CoD2SP_s.exe` with `--sp`, no mode logic) in the cache dir, with manifest `--args` then the user's args (e.g. `+connect ip:port`), waits, returns its exit code.
   Game settings/saves are NOT in the cache: the patch DLL redirects homepath to `Documents\My Games\CoD2-Online\`.

Launcher flags (consumed, not passed to the game): `--verify-only` (extract/hash everything, do not start; no UI), `--repair` (hash all existing files and re-extract bad ones),
`--no-ui`, `--no-update`, `--sp`, `--mp`, `--cache-dir <p>`, `--game-dir <p>` (Steam install override), `--version`,
`--lan` (force LAN mode), `--steam` (force Steam mode), `--detect-only` (log the mode decision, start nothing),
`--update-only` (launcher >= 0.2.3: update launcher, mod and prelauncher, then exit; see "Update only").
`--mod-version X` (launcher >= 0.2.0, set by the prelauncher, docs\PRELAUNCHER.md): use exactly mod X: the payload's own files if X is its version (or older), else the installed
`mod\X\`, else release `vX` is downloaded (`releases/tags/vX`, same checks as an update). No newer version is installed while pinned; a pinned dir is never pruned. Not available -> logged, payload's mod.
Env: `COD2O_TEST_UPDATE_URL` (tests only: replaces the release API URL, https or http://127.0.0.1), `COD2_GAMEDIR` (Steam install override), `COD2O_UI_OFFSCREEN` (test aid: hide progress window off-screen),
`COD2O_LAUNCHER_LOG=<file>` (test aid: append the launcher log there), mode test fakes `COD2O_TEST_MODE_INPUTS`, `COD2O_TEST_STEAM_REG`, `COD2O_TEST_ACTIVISION_REG` (see "Play modes").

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
  itself asks for the key (its stock CD-key prompt) and stores it there; we leave that stock behaviour alone. The prelauncher can
  also write the player's own key there (PLAY tab, Peter 2026-12-11, `docs\PRELAUNCHER.md` "CD key"); the launcher still only checks presence.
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

Payload: `tools\pack\make-full.bat` stages `W:\vanilla\call-of-duty-2\CoD2MP_s.exe` (fallback `W:\Call of Duty 2\CoD2MP_s.exe`; the owner's old retail install, read only; override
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
  (whole check <= 9 s). Offline/404/timeout/garbage: log and carry on, the game starts with what is there.
- "Mod version in use" = the newest valid update in `%LOCALAPPDATA%\CoD2-Online\mod\<version>\`, else the payload's `--mod-version`. If the tag is newer:
  download `manifest.json` (asset urls must be https on github.com / *.githubusercontent.com), check version == tag, download the
  `.pkg` named there (progress window "Updating mod X -> Y ...", only shown when a download happens), verify package SHA-256, every file's
  size + SHA-256, and that paths are exactly `mss32.dll` or `patches\<name>.patch` (never `steam_api.dll`, never an iwd, never other names).
- Install: stage in `mod\.stage-<ver>-<pid>\`, verify again, rename to `mod\<ver>\` (atomic), keep the newest 2 valid versions (rollback),
  delete older/invalid/stale ones. An update dir that fails its hash check at start is ignored (-> previous version -> payload's mod).
- Apply: after extraction, the files of the active update are copied over the run dir (`cache\<id>\`; `.overlay-files` remembers which, so a rollback
  restores the payload's file even if the size is equal); the extractor leaves those paths alone. Works in Steam mode too.
- Package format `C2MODPK1` (uncompressed, ~230 KB) and manifest layout: header of `tools\release\make-modpkg.ps1`.
- The launcher part of the exe updates itself too: see "Launcher self-update" below.
- Tests: `tests\run_background_test.ps1 -Mode update` (fake feed `tests\update_feed_server.ps1` on 127.0.0.1): offline, newer, same/older, bad file hash,
  bad package hash, path outside the whitelist (steam_api.dll, an iwd), `--no-update`, prune/rollback, damaged update dir.

## Launcher self-update (launcher\selfupdate.h)
Peter (2026-12-11): the single exe updates itself in place, like his other games; a launcher change no longer needs a new private exe.
- Each release carries the bare stub `CoD2Online-Launcher.exe` (`build\launcher\launcher.exe`, our code, no payload) and names it in
  `manifest.json` under `launcher` (file, version from its version resource, size, SHA-256).
- At a normal start (UI; not `--no-ui`/`--no-update`/`--verify-only`), before the prelauncher step: if that version is newer than
  `LAUNCHER_VERSION`, download + verify it (progress window "Updating CoD2 Online launcher ..."), and write `CoD2Online.exe.new` next to the exe:
  new stub + the unchanged chunk bytes + the index with every chunk offset moved by the stub size difference (file hashes unchanged) + footer.
  It is checked (footer, index hash, first/last chunk bytes), then `CoD2Online.exe` -> `.old` (a running exe can be renamed),
  `.new` -> `CoD2Online.exe`, `cache\<old id>` -> `cache\<new id>` (same files: nothing extracted again), and the new exe runs with the same
  command line and `COD2O_LAUNCHER_UPDATED=<old version>` (no second update); the old process waits and returns its exit code.
- `.old`/`.new` leftovers are deleted at the next start. Needs free space for one more copy of the exe (else skipped, logged).
  Every failure: logged, the old launcher carries on.
- Bootstrapping: exes from before launcher 0.2.2 cannot update themselves; replace those once by hand.
- Tests: `-Mode update` step 10 (padded stub announced as 9.0.0; `COD2O_TEST_SELFUPDATE=1` allows it with `--no-ui`).

## Update only (`--update-only`, launcher 0.2.3+, for TwoFly)
`CoD2Online.exe --update-only` runs the normal self-update and exits: never the game, never the prelauncher, never a message box.
- Same checks, files and places as a normal start: the launcher in place (as above; the new exe finishes the run with the same
  command line), the mod package into `%LOCALAPPDATA%\CoD2-Online\mod\<version>\`, and the prelauncher into
  `%LOCALAPPDATA%\CoD2-Online\prelauncher\<version>\` when the release has a newer one. Nothing is extracted, nothing is started.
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
copy in `%LOCALAPPDATA%\CoD2-Online\prelauncher\<version>\` (exe + `.sha256`, the layout of the prelauncher's own
self-update), `CoD2Online-Prelauncher.exe` next to the exe, or a download of the `prelauncher` entry of `manifest.json` in the
latest release (size + SHA-256 checked, installed into that folder). Any failure: logged, the game starts directly.
No prelauncher when: `--no-prelauncher`, `--no-ui`/`--verify-only`/`--detect-only`, any other argument (e.g. `+connect` from
a shortcut), env `COD2O_NO_PRELAUNCHER=1`, or the start comes from the prelauncher (`COD2O_FROM_PRELAUNCHER=1`, and
`COD2O_LAUNCHER_LOG`, which prelauncher 0.1/0.2 already set). Tests: `COD2O_TEST_PRELAUNCH_ONLY=1` decides, opens and exits
(0 opened, 5 not wanted, 6 none found); `run_background_test.ps1 -Mode prelauncher` covers all of this.

## Menus (Steam tab): generated on the user's machine
Neither git nor a release (nor the private exe) carries an Activision-derived menu: our edits ship as `patches\*.patch` (from `assets\patches`,
payload or mod update). After extraction/overlay/Steam seeding, inside the extract mutex, `GenerateMenus` (`launcher\menupatch.h`):
- reads each patch's target (`ui_mp/joinserver.menu`, `ui/options_look.menu`) from the stock iwds: run dir `main\*.iwd` (private payload, or hard links), or the Steam
  install's `main\` in the fs_cdpath fallback; all `*.iwd` except `zz_cod2online.iwd`, sorted by name case-insensitively, last one holding the
  file wins (as in the game). Own zip reader + inflate (no libraries, no downloads); CRC-checked.
- checks the stock SHA-256 from the patch, applies the hunks (each with an 8-hex anchor hash of its stock context), checks the result SHA-256;
- writes `main\zz_cod2online.iwd` (store-only zip, fixed timestamp, written as `.part` + rename). The zip comment `cod2o-menus <key>` holds a hash of
  (file, stock SHA-256, patch SHA-256) of every entry: same key and intact entries -> reused, nothing written.
- Any failure (stock differs, e.g. another game version; patch damaged; iwd unreadable): logged (`menus: ...`), the stale iwd is deleted, no Steam
  tab, the game starts anyway. A payload that still contains a prebuilt `main\zz_cod2online.iwd` is left alone.
`zz_cod2online.iwd` is never packed (pack.exe default exclude) and never accepted from an update. `build.bat` runs the same code
(`build\launcher\menutool.exe gen`) to put a dev copy in `build\mod\main\` for the DLL tests. Editing the menu: docs\STEAM.md.

## Final layout (both modes)
```
<game dir>\CoD2MP_s.exe, gfx_d3d_mp_x86_s.dll, ...   (Activision, unchanged)
<game dir>\CoD2MP_s_retail.exe  private exe only: the official retail 1.3 exe (LAN mode, see "Play modes")
<game dir>\mss32.dll         our proxy (build\mod)
<game dir>\mss32_orig.dll    the game's own Miles mss32.dll, renamed at pack time (pack --rename) or by the launcher
<game dir>\steam_api.dll     third_party\steamworks\redistributable_bin (build\mod)
<game dir>\patches\*.patch   our menu patches (build\mod, from assets\patches)
<game dir>\main\iw_*.iwd ... stock data;  main\zz_cod2online.iwd  our menus, generated at start (see "Menus")
```
`build.bat` stages `build\mod`; `tools\pack\make-full.bat` = `--stage <Steam CoD2> --rename mss32.dll=mss32_orig.dll --stage build\mod`.
pack.exe default excludes also drop `players\` (profiles), `mods\` (third-party mods) and `steam_appid.txt`.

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
  installer detection never elevates the 3.4 GB 32-bit exe; pack.exe's icon update keeps it. An elevated launcher is logged as a warning.
## Tests (background only; see CLAUDE.md)
`tests\run_background_test.ps1` cases `launcher` and `update` (dummy game + fake Steam folder: links, cdpath fallback, env, rename, Steam folder unchanged, menu generation with fake zip iwds + a synthetic patch;
real Steam install --verify-only incl. the hash of every generated menu), `-FullExe` (full exe --verify-only into a scratch cache: generated menu, icon resource, packed retail exe + mode detection), play mode (decision table, steam/none/ask starts, failed-DRM fallback, gathering from a fake Steam/Activision registry key and a fake running steam.exe, official-retail-exe check), `lan` / `lanplay` (retail exe in LAN mode offscreen: no SteamAPI, Steam tab note; retail dedicated server; LAN browser + direct IP connect in both modes).
Packer/extractor tested with fake stage (random + compressible + empty + unicode names + excluded files), corruption repair, deleted-file restore, old-cache cleanup,
dummy exe start with arg passthrough (exit code propagated), mod-only and no-payload modes, plus one full-size pack/extract/verify. `build\launcher\CoD2MP_s.exe` is the dummy game.
