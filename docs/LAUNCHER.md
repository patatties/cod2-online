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

## Steam mode (public variant)
- No payload at all: runs the Steam install directly.
- Mod-only payload (NeedsSteamBase): Steam install found via registry `SteamPath` + `libraryfolders.vdf` + `appmanifest_2630.acf`. The mod files are extracted to the cache dir,
  the engine `*.exe`/`*.dll` + `miles\` are **copied** from the Steam install into it (never modified there), and the game is started from the cache dir with
  `+set fs_basepath "<steam install>"`. OPEN: the DLL agent must confirm fs_basepath makes the engine find `main\*.iwd` in the Steam dir while exe/mod DLL live in the cache dir
  (and how the mod DLL gets loaded alongside).

## Tests (background only; see CLAUDE.md)
Packer/extractor tested with fake stage (random + compressible + empty + unicode names + excluded files), corruption repair, deleted-file restore, old-cache cleanup,
dummy exe start with arg passthrough (exit code propagated), mod-only and no-payload modes, plus one full-size pack/extract/verify. `build\launcher\CoD2MP_s.exe` is the dummy game.
