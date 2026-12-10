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
4. Starts `CoD2MP_s.exe` (or `CoD2SP_s.exe` with `--sp`) in the cache dir, with manifest `--args` then the user's args (e.g. `+connect ip:port`), waits, returns its exit code.
   Game settings/saves are NOT in the cache: the patch DLL redirects homepath to `Documents\My Games\CoD2-Online\`.

Launcher flags (consumed, not passed to the game): `--verify-only` (extract/hash everything, do not start; no UI), `--repair` (hash all existing files and re-extract bad ones),
`--no-ui`, `--no-update`, `--sp`, `--mp`, `--cache-dir <p>`, `--game-dir <p>` (Steam install override), `--version`.
Env: `COD2O_TEST_UPDATE_URL` (tests only: replaces the release API URL, https or http://127.0.0.1), `COD2_GAMEDIR` (Steam install override), `COD2O_UI_OFFSCREEN` (test aid: hide progress window off-screen).

## Auto-update (mod only)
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
- Only the mod updates. The 3.4 GB private exe is never replaced (its payload = game + mod base never changes).
  Future game-less public launcher self-update: same check against the same release feed, with a third asset `CoD2Online-Public.exe` (+ its SHA-256
  in the manifest); download to `%LOCALAPPDATA%\CoD2-Online\launcher\<ver>\`, verify, start it with the same command line (`CreateProcess`) and exit
  (the old `UpdateCheck` contract: "newer launcher took over -> exit 0"); a running exe cannot be overwritten, so never replace in place.
- Tests: `tests\run_background_test.ps1 -Mode update` (fake feed `tests\update_feed_server.ps1` on 127.0.0.1): offline, newer, same/older, bad file hash,
  bad package hash, path outside the whitelist (steam_api.dll, an iwd), `--no-update`, prune/rollback, damaged update dir.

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
real Steam install --verify-only incl. the hash of every generated menu), `-FullExe` (full exe --verify-only into a scratch cache: generated menu, icon resource).
Packer/extractor tested with fake stage (random + compressible + empty + unicode names + excluded files), corruption repair, deleted-file restore, old-cache cleanup,
dummy exe start with arg passthrough (exit code propagated), mod-only and no-payload modes, plus one full-size pack/extract/verify. `build\launcher\CoD2MP_s.exe` is the dummy game.
