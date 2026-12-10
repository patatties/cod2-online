# CoD2 Online launcher + packer

`CoD2Online.exe` = native x86 launcher stub (`launcher\`) + payload appended as PE overlay (built by `tools\pack`).
No runtime dependencies; compression is the Windows Compression API (LZMS), hashes are CNG SHA-256.

## Build
- `launcher\build.bat` -> `build\launcher\launcher.exe` (stub, x86), `pack.exe` (x64), `CoD2MP_s.exe` (test dummy game).
- `tools\pack\make-full.bat` -> `build\CoD2Online.exe` (PRIVATE: contains Activision files; never commit/publish).
- Generic: `pack.exe --stub launcher.exe --out X.exe --stage <dir> [--stage <dir2>...] [--mod-version V] [--args "..."] [--exclude name]`
  Stages are overlaid in order (later wins). Default excludes: servercache.dat, games_mp.log, hunkusage.dat, instscript.vdf, pb/, punkbuster/, *.log.
- Public variant: pack only `build\mod` (no `CoD2MP_s.exe` in the stage) -> index flag NeedsSteamBase is set automatically.

## Payload format (launcher\pak_format.h)
`[stub][8 MB chunks, LZMS or raw][index][footer]`. Chunks that do not compress (iwd files are already deflated) are stored raw,
so the full build is ~3.44 GiB (< 4 GB). Footer carries index SHA-256; payload id = first 8 bytes (hex) of it, and the index holds each
file's SHA-256, so the id changes with any content change. Paths are validated (no `..`, drive or absolute paths).

## Runtime behaviour
1. `UpdateCheck()` (launcher.cpp) is the **auto-update hook**: stub, no network code yet. Contract is documented in the source.
2. Payload extracted to `%LOCALAPPDATA%\CoD2-Online\cache\<id>\` (the only place the launcher writes). Files are written as `.part`, hash-checked, then renamed,
   so an interrupted run resumes and a present file with the right size is trusted. Progress window only when work is needed.
   Other cache ids are deleted afterwards. A named mutex serialises concurrent launchers.
3. Starts `CoD2MP_s.exe` (or `CoD2SP_s.exe` with `--sp`) in the cache dir, with manifest `--args` then the user's args (e.g. `+connect ip:port`), waits, returns its exit code.
   Game settings/saves are NOT in the cache: the patch DLL redirects homepath to `Documents\My Games\CoD2-Online\`.

Launcher flags (consumed, not passed to the game): `--verify-only` (extract/hash everything, do not start; no UI), `--repair` (hash all existing files and re-extract bad ones),
`--no-ui`, `--sp`, `--mp`, `--cache-dir <p>`, `--game-dir <p>` (Steam install override), `--version`.
Env: `COD2_GAMEDIR` (Steam install override), `COD2O_UI_OFFSCREEN` (test aid: hide progress window off-screen).

## Final layout (both modes)
```
<game dir>\CoD2MP_s.exe, gfx_d3d_mp_x86_s.dll, ...   (Activision, unchanged)
<game dir>\mss32.dll         our proxy (build\mod)
<game dir>\mss32_orig.dll    the game's own Miles mss32.dll, renamed at pack time (pack --rename) or by the launcher
<game dir>\steam_api.dll     third_party\steamworks\redistributable_bin (build\mod)
<game dir>\main\iw_*.iwd ... stock data;  main\zz_cod2online.iwd  our menus (build\mod)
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
  fs_cdpath in FS_Startup, `0x00425486`, and never writes there). Our iwd still comes from the cache dir (fs_basepath).
- Deleting a cache never touches link targets (read-only attribute is only cleared when a delete fails).
- The child environment never carries `SteamAppId`/`SteamGameId`/`SteamOverlayGameId` other than 2630 (docs\STEAM.md, AppID).
## Tests (background only; see CLAUDE.md)
`tests\run_background_test.ps1` case `launcher` (dummy game + fake Steam folder: links, cdpath fallback, env, rename, Steam folder unchanged; real Steam install --verify-only), `-FullExe` (full exe --verify-only into a scratch cache).
Packer/extractor tested with fake stage (random + compressible + empty + unicode names + excluded files), corruption repair, deleted-file restore, old-cache cleanup,
dummy exe start with arg passthrough (exit code propagated), mod-only and no-payload modes, plus one full-size pack/extract/verify. `build\launcher\CoD2MP_s.exe` is the dummy game.
