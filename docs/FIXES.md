# CoD2 Online - fixes in the core DLL (multiplayer, CoD2MP_s.exe 1.3)

All fixes are applied in memory by `build\mss32.dll` (Miles proxy). Nothing is patched on
disk. Every code patch checks the original bytes first and is skipped (and logged in
`cod2online.log`) if they differ. `COD2ONLINE_SELFTEST=1` verifies all patch sites without
starting the game (see `tests\run_background_test.ps1`).

Status legend: **verified** = checked by the self-test (bytes at the patch site match) and
reasoned from the disassembly; **runtime** = also observed in a running game.
Runtime checks need the Steam client running (Steam DRM), see "Open points" below.

CoD2x (https://github.com/eyza-cod2/CoD2x) has no license file, so no code was copied.
Where a fix was learned from CoD2x it was reimplemented and the source file is named.

| # | Problem | Fix | Where | Source |
|---|---------|-----|-------|--------|
| 1 | Black screen / very long hang at startup on Windows 10/11, "plug in a microphone" workaround | Skip the voice-chat mixer init (`mixerGetLineInfoA` loop) by `ret` at `0x004B8DD0`; NOP the dependent `CL_VoicePacket` call at `0x0040E94E`. Voice chat is unavailable. | `src/mod/fixes.cpp` | CoD2x `src/mss32/hook.cpp`; Steam forum threads about black screen + microphone |
| 2 | "Run in safe mode?" dialog after any crash (modal, often behind other windows) | `0x004664CD` jne -> nop, `0x004664D3` jle -> jmp | `fixes.cpp` | CoD2x `hook.cpp` |
| 3 | "Set Optimal Settings?" / "Recommended Settings Update" dialogs reset video settings and block start | NOP calls at `0x004345C3`, `0x0042D1A7` | `fixes.cpp` | CoD2x `hook.cpp` |
| 4 | DPI scaling: game is DPI-unaware, windowed game is bitmap-stretched/blurry, wrong window/client size and mouse coordinates at 125-200 % | `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`, fallback `SetProcessDPIAware`, before any game window exists | `fixes.cpp` | Microsoft DPI docs |
| 5 | Frame pacing / com_maxfps: Windows 10 2004+ no longer shares the 1 ms timer resolution between processes, the game sleeps in 15.6 ms steps | `timeBeginPeriod(1)` + opt out of Windows 11 timer-resolution power throttling (`ProcessPowerThrottling`, `IGNORE_TIMER_RESOLUTION`) | `fixes.cpp` | Microsoft `timeBeginPeriod` / `SetProcessInformation` docs |
| 6 | CPU affinity: old guides / compatibility shims pin the game to one core, stalls with the render thread | After Com_Init: if the process affinity is restricted, set it to all cores. Opt out: `seta cod2o_autoaffinity 0` | `fixes.cpp` | CoD2x `affinity.cpp` (`com_autoaffinity`) |
| 7 | Windowed mode / alt-tab: `r_fullscreen` is registered read-only by the renderer | Flags `ROM|RENDERER` -> `ARCHIVE|LATCH|CHANGEABLE_RESET|RENDERER` (gfx RVA `0xBA44`). The stock `R_SetWndParms` (gfx `0x12C50`) also hard-codes `fullscreen = 1`; our `R_CreateWindow` (row 8) clears it when `r_fullscreen` is 0 (same parms go to the D3D device), so `r_fullscreen 0` (command line, config or + `vid_restart`) gives a window. Before 2026-12-10 the flag change alone still gave fullscreen | `src/mod/renderer.cpp` | CoD2x `window.cpp` |
| 8 | Alt-tab friendly borderless mode; windows restored at -32000 (minimized) or on a removed monitor | `R_CreateWindow` replaced (gfx call `0x12D69`): windowed at exactly monitor size -> borderless popup on that monitor; positions outside all monitors move to the primary work area. Fullscreen path unchanged | `renderer.cpp` | CoD2x `window.cpp` (behaviour), reimplemented |
| 9 | "DirectX encountered an unrecoverable error" after alt-tab with the render thread (`r_smp_backend`): `IDirect3DDevice9::Reset` only works on the window thread | `R_RecoverLostDevice` call (gfx `0x34140`) wrapped: returns "still lost" on non-main threads, the main thread resets next frame | `renderer.cpp` | CoD2x `window.cpp` |
| 10 | High-refresh monitors: native resolution missing from the resolution list | The renderer stores at most 256 display modes (gfx `0x12460`, `cmp eax,100h`) and drops the rest; Windows 10/11 list every resolution x refresh rate, so >256 is common at 144-240 Hz and the largest resolutions are cut. `Direct3DCreate9` import (gfx IAT `0x10C1F0`) is wrapped and slots 6/7 of d3d9.dll's own IDirect3D9 vtable are patched (a private 17-entry copy crashed: d3d9 calls its Ex methods through the object, runtime 2026-12-10); `GetAdapterModeCount`/`EnumAdapterModes` return a list <= 256: modes below 640x480 dropped (the game ignores them), then per resolution only 60 Hz, the desktop rate and the highest rate, then the smallest resolutions. Logged as `display modes ... trimmed to N` | `renderer.cpp` | Own analysis of `gfx_d3d_mp_x86_s.dll` |
| 11 | Program Files / VirtualStore: config, profiles, screenshots, logs written into the game folder (fails or lands in VirtualStore) | Writable home redirected to `Documents\My Games\CoD2-Online` (statelessness, see below) | `src/mod/homepath.cpp` | CoD2x README "Administrator rights" (problem description); own fix |
| 12 | PunkBuster DLLs crash / PB is dead | PB client/server DLL loaders replaced by "load failed" (`0x004BB730`, `0x004BD3E0`); join-server PB popup skipped (`0x0053593F`) | `src/mod/punkbuster.cpp` | CoD2x `src/shared/punkbuster.cpp` |
| 13 | Message boxes block invisible/background runs and hide error text | `MessageBoxA` import slot `0x005932C8` wrapped: every engine message box is logged; with `COD2ONLINE_HEADLESS=1` it is answered automatically | `fixes.cpp` | own |

## Statelessness (home folder)

* `fs_homepath` = `%USERPROFILE%\Documents\My Games\CoD2-Online` (via `SHGetKnownFolderPath(FOLDERID_Documents)`,
  so OneDrive/redirected Documents work). Override: environment variable `COD2ONLINE_HOME`.
  Implemented by prepending `+set fs_homepath "<home>"` to the command line before Com_Init
  parses it (`fs_homepath` is an INIT dvar; a later user `+set fs_homepath` still wins).
* Written below fs_homepath by the engine (runtime check pending, see Open points): `main\players\<profile>\config_mp.cfg`, `main\screenshots`,
  `main\games_mp.log` / `console_mp.log`, `main\hunkusage.dat`, `servercache.dat`, downloaded
  `mods\...` / iwds, plus the mod's own `cod2online.log`.
* The crash marker `__CoD2MP_s` (normally written into the current directory) is redirected
  to the home folder by replacing its sprintf format (`push` at `0x0046624F`).
* `fs_basepath` is unchanged: `main\*.iwd` and `mods\` still load from the game folder,
  which can therefore be read-only.
* Not redirected: the registry (`HKLM\SOFTWARE\Activision\Call of Duty 2`, written by the
  Steam installer; the game reads `codkey` there).
* If the Documents path cannot be expressed in the ANSI code page (the engine is ANSI) the
  8.3 short path is used; if that also fails the game keeps its default home and logs an error.

## CD key

Unchanged. The Steam installer (`instscript.vdf`) writes the key to
`HKLM\SOFTWARE\(WOW6432Node\)Activision\Call of Duty 2\codkey`; the exe reads it there as
it always did. The DLL neither reads nor logs the key.

## Not applied (considered)

* CoD2x static-model-cache crash fix (gfx `0x1F53F`): CoD2x notes the crash appeared with its
  own changes, not proven for the stock game.
* Raw mouse input, dvar limit 1280 -> 4096, tick rate changes, LAN scan range, console tweaks:
  gameplay/feature changes, not Windows-compatibility fixes.

## Open points

* The Steam exe is wrapped in Steam DRM (SteamStub): it only runs while the Steam client is
  running ("Failed to find Steam" otherwise). The automated runtime tests (client menu,
  dedicated server) therefore need Steam running; without it only the self-test runs.
* Fixes 1-13 are verified at the byte level by the self-test; their runtime effect has not
  been observed yet in this environment (Steam was not running).
