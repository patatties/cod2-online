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
| 10 | High-refresh monitors: native resolution missing from the resolution list | The renderer stores at most 256 display modes (gfx `0x12460`, `cmp eax,100h`) and drops the rest; Windows 10/11 list every resolution x refresh rate, so >256 is common at 144-240 Hz and the largest resolutions are cut. `Direct3DCreate9` import (gfx IAT `0x10C1F0`) is wrapped and slots 6/7 of d3d9.dll's own IDirect3D9 vtable are patched (a private 17-entry copy crashed: d3d9 calls its Ex methods through the object, runtime 2026-12-10); `GetAdapterModeCount`/`EnumAdapterModes` return a list <= 256: modes below 640x480 dropped (the game ignores them), then per resolution only 60 Hz, the desktop rate and the highest rate, then the smallest resolutions. Logged as `display modes ... trimmed to N`. Originals are kept per patched vtable and a call that re-enters the hook goes straight to the original: the Steam overlay (loaded by SteamAPI_Init after the first renderer start) returns its own forwarding IDirect3D9 wrapper from the next `Direct3DCreate9`, and 0.1.0-0.1.2 overwrote the one saved original with the overlay's forwarder, so every resolution change (`vid_restart`) recursed and crashed to the desktop in `gameoverlayrenderer.dll+0x756F9` (fixed 2026-12-10; regression case in `-Mode widescreen`, `COD2ONLINE_TEST_D3DWRAP=1`) | `renderer.cpp` | Own analysis of `gfx_d3d_mp_x86_s.dll` |
| 11 | Program Files / VirtualStore: config, profiles, screenshots, logs written into the game folder (fails or lands in VirtualStore) | Writable home redirected to `Documents\My Games\CoD2-Online` (statelessness, see below) | `src/mod/homepath.cpp` | CoD2x README "Administrator rights" (problem description); own fix |
| 12 | PunkBuster DLLs crash / PB is dead | PB client/server DLL loaders replaced by "load failed" (`0x004BB730`, `0x004BD3E0`); join-server PB popup skipped (`0x0053593F`) | `src/mod/punkbuster.cpp` | CoD2x `src/shared/punkbuster.cpp` |
| 13 | Message boxes block invisible/background runs and hide error text | `MessageBoxA` import slot `0x005932C8` wrapped: every engine message box is logged; with `COD2ONLINE_HEADLESS=1` it is answered automatically | `fixes.cpp` | own |
| 14 | Ultrawide (21:9, 32:9) and any non-16:9/16:10 resolution: picture and menus stretched sideways | The stock engine already does Hor+ (CG_CalcFov keeps the vertical FOV of `cg_fov` at 4:3) and keeps the 640x480 UI 4:3 and centred (ScrPlace, exe `0x44BB70`; HUD items anchor to the edges through their `HORIZONTAL_ALIGN_*`), but R_SetVidInfo (gfx `0x11610`, called at `0x129CA`) rounds `vidConfig.aspectRatio` to 4:3, 16:10 or 16:9 (21:9 and 32:9 became 16:9). Call wrapped: with `r_aspectRatio auto` the aspect is now exactly width / height of the game resolution (square pixels, `pixelAspect` 1); the forced values keep their stock meaning. Everything that depends on the aspect (world FOV, viewmodel, ADS zoom, scope overlay, UI pillarbox, cursor hit test) follows. Logged as `aspect ratio: WxH -> a` | `src/mod/widescreen.cpp` | Own analysis; PCGamingWiki "Call of Duty 2" (Hor+ up to 16:9, ultrawide stretched) |
| 15 | Wide screens: mouse faster than at 4:3 without zooming (x1.19 at 16:9, x1.41 at 21:9, x1.64 at 32:9) | CG_CalcFov (exe `0x4CF2E0`) replaced by a C reimplementation (same Hor+ maths and underwater wobble); the zoom sensitivity is computed from the 4:3 FOV instead of the horizontal one, so hip fire is 1.0 on every screen and ADS scales as at 4:3 | `widescreen.cpp` | Own analysis |
| 16 | No FOV setting (`cg_fov` and `cg_fovScale` are cheat dvars; the stock gametype scripts force `cg_fovScale` 1 on every client, `_grenadeindicators.gsc`) | New saved dvar `cod2o_fovScale` 0.5-1.25 (default 1), multiplies the view FOV (also when zoomed); does not change the mouse speed. E.g. 32:9 players who find ~131 deg horizontal too wide use 0.85 | `widescreen.cpp` | own |
| 17 | First start opens at 640x480 60 Hz (the "optimal settings" dialog is disabled, fix 3, and the stock `r_mode` default is the first mode >= 640x480) | When no `r_mode` is saved, the desktop resolution of the primary monitor and the closest `r_displayRefresh` are selected before R_SetWndParms (gfx call `0x12D64`). The full mode list (1440p, 4K, 21:9, 32:9, every refresh rate) stays selectable in Options > Graphics (`dvarEnumList r_mode`; fix 10 keeps it under 256 modes). Logged as `first start: r_mode ...` | `widescreen.cpp` | own |
| 18 | Window sizes that are not a display mode (e.g. a 3440x1440 window on a 2560x1440 monitor) | New saved dvar `r_customMode "WIDTHxHEIGHT"` (empty = off), used with `r_fullscreen 0` (ignored in fullscreen: fullscreen needs a real mode); `vid_restart` applies it | `widescreen.cpp` | CoD4 `r_customMode` (idea) |

## High and modern resolutions (fixes 10, 14-18)

* Tested 2026-12-10 in the offscreen test mode (`tests\run_background_test.ps1 -Mode widescreen`, back-buffer
  screenshots looked at): first start without `r_mode` -> 3440x1440 (the desktop) + desktop refresh; 1920x1080,
  2560x1080 (21:9) and 3200x900 (32:9) windows: exact aspect, square pixels, main menu pillarboxed 4:3/16:9 band
  with round compass and logo, version text anchored at the right edge; mp_toujane at 2560x1080 with
  `cod2o_fovScale 1.1`: world not stretched, fov_x 119.56 / fov_y 71.83 (= Hor+ of 88 at 4:3), zoom sensitivity 1,
  setting kept from and saved to the config. In-game HUD, scopes, viewmodel and the menu cursor at 150-200 %
  scaling were checked in the code only (no player spawn / no mouse in background tests): they all use the same
  aspect value (ScrPlace for HUD, scope overlay `0x4C8970` centre-aligned, refdef FOV for the viewmodel), and the
  process is per-monitor DPI aware (fix 4), so window, back buffer and cursor coordinates are physical pixels.
* Text and crosshair are scaled with the 480-unit-high virtual screen, so they keep their size at 1440p/4K (the
  bitmap fonts get softer, not smaller).
* `cod2o_widescreen` (console) prints vidConfig, refdef FOV and zoom sensitivity.
* Sources: PCGamingWiki "Call of Duty 2" (widescreen/ultrawide/FOV notes), CoD2x (`drawing.h` align enums,
  `cod2_menu.h` display context; no licence, nothing copied), own disassembly.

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
* Fixes 1-18 are verified at the byte level by the self-test; their runtime effect has not
  been observed yet in this environment (Steam was not running). Fixes 14-18: runtime-tested, see "High and modern
  resolutions".
