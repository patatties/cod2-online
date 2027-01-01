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
| 14 | Ultrawide (21:9, 32:9) and any non-16:9/16:10 resolution: picture and menus stretched sideways | The stock engine already does Hor+ (CG_CalcFov keeps the vertical FOV of `cg_fov` at 4:3) and keeps the 640x480 UI 4:3 and centred (ScrPlace, exe `0x44BB70`; HUD items anchor to the edges through their `HORIZONTAL_ALIGN_*`), but R_SetVidInfo (gfx `0x11610`, called at `0x129CA`) rounds `vidConfig.aspectRatio` to 4:3, 16:10 or 16:9 (21:9 and 32:9 became 16:9). Call wrapped: with `r_aspectRatio auto` the aspect is now exactly width / height of the game resolution (square pixels, `pixelAspect` 1); the forced values keep their stock meaning. Everything that depends on the aspect (world FOV, viewmodel, ADS zoom, scope overlay, UI pillarbox) follows. Logged as `aspect ratio: WxH -> a` | `src/mod/widescreen.cpp` | Own analysis; PCGamingWiki "Call of Duty 2" (Hor+ up to 16:9, ultrawide stretched) |
| 15 | Wide screens: mouse faster than at 4:3 without zooming (x1.19 at 16:9, x1.41 at 21:9, x1.64 at 32:9) | CG_CalcFov (exe `0x4CF2E0`) replaced by a C reimplementation (same Hor+ maths and underwater wobble); the zoom sensitivity is computed from the 4:3 FOV instead of the horizontal one, so hip fire is 1.0 on every screen and ADS scales as at 4:3 | `widescreen.cpp` | Own analysis |
| 16 | No FOV setting (`cg_fov` and `cg_fovScale` are cheat dvars; the stock gametype scripts force `cg_fovScale` 1 on every client, `_grenadeindicators.gsc`) | New saved dvar `cod2o_fovScale` 0.5-1.25 (default 1), multiplies the view FOV (also when zoomed); does not change the mouse speed. E.g. 32:9 players who find ~131 deg horizontal too wide use 0.85 | `widescreen.cpp` | own |
| 17 | First start opens at 640x480 60 Hz (the "optimal settings" dialog is disabled, fix 3, and the stock `r_mode` default is the first mode >= 640x480) | When no `r_mode` is saved, the desktop resolution of the primary monitor and the closest `r_displayRefresh` are selected before R_SetWndParms (gfx call `0x12D64`). The full mode list (1440p, 4K, 21:9, 32:9, every refresh rate) stays selectable in Options > Graphics (`dvarEnumList r_mode`; fix 10 keeps it under 256 modes). Logged as `first start: r_mode ...` | `widescreen.cpp` | own |
| 18 | Window sizes that are not a display mode (e.g. a 3440x1440 window on a 2560x1440 monitor) | New saved dvar `r_customMode "WIDTHxHEIGHT"` (empty = off), used with `r_fullscreen 0` (ignored in fullscreen: fullscreen needs a real mode); `vid_restart` applies it | `widescreen.cpp` | CoD4 `r_customMode` (idea) |
| 19 | Menu cursor feels nothing like the Windows mouse: too fast and anisotropic on big/wide screens (3440x1440: one mouse pixel moved it 5.4 screen pixels sideways, 3 down), no Windows pointer speed/acceleration | Stock IN_MouseMove (exe `0x4649C0`) warps the OS cursor to the window centre every frame and feeds the pixel delta to UI_MouseEvent (`0x538490`), whose cursor space (int x/y at UI context +0x0C/+0x10, 0..640 x 0..480) is stretched over the whole window (drawn and hit-tested with scaleVirtualToFull `0xC94C10`/`14`, Rect_ContainsPoint `0x53A460`). IN_MouseMove detoured: while the UI key catcher is set (`0x96B654` & 8, `cl_bypassMouseInput` 0) the OS cursor is no longer warped; its absolute client position (Windows speed + "Enhance pointer precision", physical pixels thanks to fix 4, so correct at 150-200 %) is mapped to x * 640 / clientWidth, y * 480 / clientHeight and the UI cursor is moved there through UI_MouseEvent (hover/focus as before): the menu cursor sits exactly under the Windows pointer, also over the pillarbox bars (edge-anchored items live there). While a menu has the mouse the OS cursor is confined to the client area (ClipCursor, every mode); IN_DeactivateMouse (`0x4648E0`, alt-tab/focus loss) and leaving the menu release it. Entering a menu or re-activating the mouse puts the OS cursor on the UI cursor (no cursor jump); leaving a menu re-centres it before the stock code reads it (no view jump). In-game aiming unchanged. Saved dvar `cod2o_menuOsCursor` (default 1; 0 = stock feel) | `src/mod/menucursor.cpp` | Own disassembly |
| 20 | Options > Look: clicking the typed sensitivity value (0.1.2-0.1.3) never focused the field; the click moved the slider to 30 instead | The UI gives mouse focus to the LAST item under the cursor (Menu_HandleMouseMove `0x542330` walks the item list backwards) and the stock slider row `look` (`rect 0 105 OPTIONS_BIND_SIZE`, defined further down the file) covers the field. The field's itemDef now comes after the slider in `assets/patches/options_look.menu.patch`; the `mouseExit` commit was dropped (with the OS cursor a small slip off the field would rewrite the text while typing; `leaveFocus` and the menu's `onClose` still clamp/apply) | `options_look.menu.patch`, `sensitivity.cpp` | Own disassembly |
| 21 | In a match, Esc had no way to the options: only Main Menu (menu music, main menu screen) > Options, and Back/Esc there landed in the main menu instead of the game | The Esc menu in a match is the script menu `ingame` (`ui_mp/scriptmenus/ingame.menu`, `g_scriptMainMenu`). It gets "6. Options" (key 6 too; same font, size, colours and sounds as 1-5) that opens the wrapper menu `cod2o_options_ingame` (same file: fullScreen, black behind, opens `bg` + the stock `options_menu` with all its pages: Controls/Look incl. the typed sensitivity, Graphics, Sound, Voice, Game Options). `ui_cod2o_optsingame` 1 tells `ui_mp/options.menu` (onClose: `uiScript closeMenuOnDvar`/`openMenuOnDvar`) to close the wrapper and reopen `ingame` instead of the main menu; Back has an in-game twin (`dvarTest`). `ingame`'s onOpen resets the dvar, `options_menu`'s onOpen too when not connected (`execOnDvarIntValue cl_ingame 0`), so Main Menu > Options behaves as stock. Stock rules stay: on a listen server Graphics > Apply shows the stock "can not change settings while running a server" | `ingame.menu.patch`, `options.menu.patch` | Own analysis of the stock menus |
| 22 | Joining a server that never answers (owner 2026-12-11: Hellas eXtreme+, pure fs_game mod, 3440x1440): the stock client retries "Awaiting connection/challenge" forever on a black screen, and nothing in our log showed where a join got stuck | `cod2o_connectTimeout` (saved, default 30 s, 0 = stock): after that long before the gamestate (connecting/challenging) the engine's own `Com_Error(ERR_DROP)` (`0x4324C0`, longjmps to the main-loop setjmp `0x435276`) drops to the main menu with the stock error popup "Server <addr> does not answer". Downloads/map loading come after the gamestate and are never cut off. Diagnostics: connect state changes, server address, fs_game/sv_pure and join time in `cod2online.log`, every `com_errorMessage`, a watchdog thread (no frame for 10 s: code address + exe/gfx return addresses on the stack), `console_mp.log` by default (see "Connect diagnostics") | `src/mod/connlog.cpp` | Own disassembly (`CL_Disconnect_f` `0x40D5B0`, client states 0 disconnected .. 3 connecting, 4 challenging, 5 connected, 7 primed, 8 active) |
| 23 | Joining some servers (owner 2026-12-11: "Taszar_Lan", 185.80.50.230:28960, 1.3, CoDJumper mod, sv_punkbuster 0) ends 0.5 s after connect in a popup that only says "KEY_IS_GOOD" | Not a client bug: the stock 1.3 server (exe `0x453AB9`) sends `error\n<status>` when the authorize server's verdict is neither `accept`, `deny` nor `demo`. For a genuine key the verdict is `accept KEY_IS_GOOD`, so only a server whose verdict compare was altered ("cracked" servers, which let in invalid keys) turns a valid key away with this. The client's key handshake (`getKeyAuthorize` at `0x40D130`) is stock; none of our patches touch it. Fix: `com_errorMessage` `KEY_IS_GOOD` is replaced by an English explanation in the popup, and `cod2online.log` names the server. We do not alter the key check (no way to join such a server with a genuine key) | `src/mod/connlog.cpp` | Own disassembly; CoD2x `SV_AuthorizeIpPacket` (read only) |
| 24 | "Sync Every Frame" (`r_swapInterval 1`) still tears, fps far above the monitor refresh; no way to measure real fps / frame times | Not a mod bug: the renderer already asks for `D3DPRESENT_INTERVAL_ONE` whenever `r_swapInterval != 0`, windowed and fullscreen alike (`R_BuildPresentParms`, gfx `0x114F0`; read at device creation only, options Apply runs `vid_restart`), and the driver reports ONE back. A borderless window covering the monitor is presented by Windows through DWM's direct-flip path, which does not wait for the vertical blank, so ONE does not stop tearing there; exclusive fullscreen does. Fix: the prelauncher's "Borderless fullscreen" option is removed (Peter, 2026-12-17; it only forced that window), so the game always starts in exclusive fullscreen: every client start passes `+set r_fullscreen 1` (after the extra options; `r_fullscreen` is an archive dvar, so a config may hold 0) and the old `borderless` / `borderless_applied` ini keys are deleted; `framepacing.cpp` wraps `IDirect3D9::CreateDevice` / `IDirect3DDevice9::Reset` (forces ONE when `r_swapInterval != 0`, logs requested + driver-reported present parameters, dvars, display refresh and a warning for a monitor-covering window) and hooks Present for a frame-time log: `cod2o_fpslog` 0/1/2 (default 1 = summary every 10 s), command `cod2o_fps [reset]`. `com_maxfps` default is 85 (exe `0x4340CC`); with vsync on it is raised live to 0 (uncapped) when it is below the display refresh (`framepacing: com_maxfps 90 -> 0 (vsync on, display 100 Hz)`). Under Wine (macOS) `r_swapInterval` decides too: 1 = ONE, 0 (default) = `D3DPRESENT_INTERVAL_IMMEDIATE` (mod 0.2.9 to 0.2.17 always forced IMMEDIATE there); `r_gpuSync`, a GPU sync and not vsync, is forced to 0 there (default 3: ~68-77 fps, 0: ~98-107 fps on a Mac) | `src/mod/framepacing.cpp`, `renderer.cpp`, `prelauncher.cpp` | Own disassembly of `gfx_d3d_mp_x86_s.dll`; MS "D3DPRESENT" docs; DWM direct-flip behaviour |
| 25 | Start-up crash in the Direct3D9 path under Wine (macOS, Wine 11.23 with wined3d, 0xC0000005 right after "Getting Direct3D 9 interface..."): the log did not show whether d3d9 or our hooks crashed | Diagnosis only, cause unknown: logs whether the game runs under Wine and every Direct3D9 start-up step; our own hook steps are guarded, see "Direct3D9 step log" | `src/main.cpp`, `renderer.cpp`, `framepacing.cpp`, `d3dguard.cpp` | own |
| 26 | On a Mac with Apple Silicon (Wine 11.23 + DXVK/MoltenVK under Rosetta 2) about half of the starts crash within 4-5 s, right after Direct3D 9 device creation: exit code `0xC0000005` or `0xC0000354` | Not our code. Both exit codes are the same crash: `0xC0000005` from `wine: Unhandled page fault on read access to 00002DC1 at address ...1239`, and `0xC0000354` = `STATUS_DEBUGGER_INACTIVE`, which Wine (`server/debugger.c`) gives a debuggee terminated when the crash handler `winedbg` (crash dialog off) exits with kill-on-close. It is WineHQ bug 60494, a duplicate of 60034 ("Known Rosetta bug"): a 32->64-bit far jump in `wow64cpu` (`syscall_32to64`) keeps running in 32-bit mode under Rosetta 2, so `mov 0x2dc1(%rip),%edx` faults on `0x2DC1`. Fixed in Wine, not in the mod: TwoFly's macOS build makes `wow64cpu.dll` from Wine 11.23 source with CodeWeavers' CrossOver 26.3 "CW HACK 20760" workaround (`lcall`/`lretq` when the CPU brand is VirtualApple; `macos/wine/wow64cpu-rosetta2.patch`, `macos/build-wow64cpu.sh`, patatties/twofly#9). (An earlier note here called it "not proven" because bug 60494 comment 0 tried a different thunk-only `push/lret` variant; the full CrossOver patch is the one the bug reporter and comment 11 verified.) The start-up guard stays as a fallback for slow starts: a start-up crash starts the game again, at most 5 times, in the prelauncher for its sessions and in the launcher for direct starts (row 30) | `launcher/launcher.cpp`, `launcher/prelauncher/prelauncher.cpp`, `sessions.h`; fix in patatties/twofly (macos/build-wow64cpu.sh) | own logs (`launcher-guard-run19.log`) + WineHQ 60494/60034 + Wine `server/debugger.c` |
| 27 | On that Mac the crashed game (row 26) usually does not end: Wine's crash dialog / `winedbg` holds it, the screen stays black and the automatic restart never comes. Starts can also take long to their first frame (7-115 s: DXVK compiles its pipelines on MoltenVK under Rosetta, a fresh start is usually faster), and some show no frame at all | Wine only: the crash dialog is switched off (`ShowCrashDialog=0`) and a client start whose `cod2online.log` shows `wine: running under Wine` but no `framepacing: first frame presented` after 60 s is ended (the game and the game/`winedbg` processes below it) and started again, sharing the 5 restarts with the crash rule; the 6th (last) start gets 3x the limit (180 s). The prelauncher does this for its sessions (`docs/PRELAUNCHER.md`); the launcher does it for every direct start (`docs/LAUNCHER.md` "Start-up guard under Wine"). Dedicated servers, `--sp`, logs without the Wine line, logs showing an error dialog (`engine error:` / `message box '`) and Windows are never touched | `launcher/launcher.cpp`, `launcher/prelauncher/sessions.h`, `prelauncher.cpp` | own |
| 28 | Changing a game setting such as `r_swapInterval`, `r_mode` or `com_maxfps` meant editing `config_mp.cfg` by hand | New **SETTINGS** tab in the prelauncher: every setting in the profile's config can be searched, changed, checked against the engine's own limits and saved. Only the changed values are written, with a backup (`config_mp.cfg.bak`), never while the game runs (`docs\PRELAUNCHER.md` "Game settings") | `launcher/prelauncher/gamesettings.h`, `prelauncher.cpp` | own work; types and limits from own disassembly |
| 29 | Loading takes 80-200+ s on a Mac (Wine under Rosetta) and about 6 s on Windows; the VFS accounts for under 1 s of it | Diagnosis only: a sampling profiler for the main thread, off unless the environment variable `COD2O_PROFILE=1` is set, see "Main-thread profiler" | `src/mod/profiler.cpp`, `src/core/address.h` | own |
| 30 | A direct start under Wine (TwoFly host/join, command line; not through the prelauncher) had none of the start-up protection the prelauncher gives its sessions: a start-up crash ended the start and a start without a first frame stayed black | Launcher 0.3.3: under Wine the launcher switches Wine's crash dialog off, starts the game again after a start-up crash (0xC0000005, or another exception code 0xC0000000-0xCFFFFFFF under Wine, within 20 s after the game reached WinMain; at most 5 restarts) and ends and restarts a start whose `cod2online.log` has the Wine line but no `framepacing: first frame presented` 60 s after the game started (the game and the game/`winedbg.exe` processes below it are ended; the 6th start gets 180 s). Every game start logs its exit code and duration (`game ended: exit code ...`). Never for prelauncher sessions (`COD2O_FROM_PRELAUNCHER`), dedicated servers (`+set dedicated 1\|2`), `--sp`, logs showing an error dialog (`engine error:` / `message box '`), or Windows. `docs/LAUNCHER.md` "Start-up guard under Wine"; tests `-Mode launcher` | `launcher/launcher.cpp`, `launcher/dummy_game.c` | own logs (Mac perf sessions) + WineHQ 60494 |
| 31 | The prelauncher's start-up hang watchdog (row 27) could not read `cod2online.log` while the game ran: `fopen_s(path, "w")` opens a file with deny-all sharing on Windows (a second open gets error 32), so the session log looked empty/unknown and the watchdog never saw a hang. The launcher's watchdog needs the same. A start-up retry also overwrote the log of the failed attempt | `src/core/log.cpp` opens the log with `_fsopen(path, "w", _SH_DENYWR)`: other writers stay out (as before), readers can read while the game runs; the previous log is kept as `cod2online.prev.log` (like `console_mp.prev.log`). Self-test: `self-test: log readable while open: ok`; the launcher tests' stand-in game holds its log open like the real mod | `src/core/log.cpp`, `src/main.cpp` | Windows sharing test (error 32 with `fopen_s`, OK with `_fsopen(_SH_DENYWR)`) |
| 32 | In-game fps on a Mac could not be measured: `+map` stops in the "Click to Continue" screen and nobody can click there | Test hook, off unless the environment variable `COD2O_TESTMENU=1` is set: the join menus answer themselves until the player has spawned, see "Test hook: auto-start into gameplay" | `src/mod/testmenu.cpp` | own |
| 33 | Mac start (Wine 11.23 + Rosetta 2, DXVK 1.10.3): the main thread spends tens of seconds, sometimes minutes with frozen registers, in Wine's `msvcrt.dll!memset` while DXVK zeroes newly created D3D9 buffers (`d3d9.dll+0x6E1AA` `DxvkBuffer::allocBuffer`, `+0x3E0CE` `D3D9Initializer::InitBuffer`, `+0x1BEFA` `D3D9DeviceEx::LockImage`; samples at `msvcrt+0x517D0`/`+0x517DB`, the first store into a fresh page). After the redirect the samples move to the same work in our own fill (42-71% of the start), so the volume of zeroing had to be measured | Opt-in `COD2O_MSVCRT_MEMSET=1`, `2` or `3`: the export entry of the loaded `msvcrt.dll` is patched in memory (5-byte jmp) to our own fill: `1` = `rep stosb`/`rep stosd`, `2` = plain 4-byte stores (no Wine code, no SSE `movdqu` loop, no CRT call), `3` = SSE2 16-byte aligned stores (`movdqa`, byte prologue/tail; this file only is compiled with `/arch:SSE2`). Counters per call (calls, bytes, time inside the fill by `rdtsc` calibrated against QPC, exact size in a 1024-slot table) and a `memset:` line every 10 s from an own timer thread, while memset is called: `memset: <elapsed> s, <calls> calls, <MB> MB zeroed, <ms> ms inside; top: <size> B x<count>, ...` (e.g. `memset: 20 s, 12345 calls, 1532.4 MB zeroed, 8123 ms inside; top: 4352 B x8000, 1048576 B x40, 65536 B x12`; optional `, other x<count>` when a size did not fit the table). Nothing on disk, DXVK and the game are not touched; off by default. Self-test checks all three fills (all 256 byte values, sizes 0-64 B, odd sizes to 384 B, offsets 0-31, 4 MB + 37 B), the counters and the line format; `-Mode fpslog` runs a real game with 1, 2 and 3. See "Wine msvcrt memset redirect" | `src/mod/msvcrt_memset.cpp`, `src/main.cpp`, `build.bat`, `tests/run_background_test.ps1` | Own analysis of the Mac profiler dumps; DXVK 1.10.3 symbol table + source |
| 34 | Mac start-up (Wine 11.23 on Apple Silicon, Rosetta 2, DXVK 1.10.3) was very slow: DXVK's zero-fills ran at ~2 MB/s (run 26: 229 s in memset for 252.9 MB; run 30 arm B, `COD2O_DEP_KEEP=0`: 53-127 s inside memset for 61-253 MB, single 116-256 B calls still running after 2-24+ s, first frame 49-53 s, map loaded (primed) 87.5 s, spawned 210 s or not at all in 420 s). **Cause (confirmed in the game, run 30):** `CoD2MP_s_retail.exe` and `gfx_d3d_mp_x86_s.dll` lack `NX_COMPAT` (DllCharacteristics 0), so Wine's loader turns DEP off for the whole process and maps every readable page W+X (RWX); under Rosetta 2 the first write to a fresh W+X page traps through Rosetta's single exception thread (~3.5 ms per 4 KiB page, ~200x slower). The standalone Mac probe (runs 28/29) did not show it because Wine kept the probe's pages plain RW (Protect 0x4); in the game with DEP off the pages are W+X | Wine only: keep DEP on permanently with `NtSetInformationProcess(GetCurrentProcess(), ProcessExecuteFlags (0x22), MEM_EXECUTE_OPTION_DISABLE (0x1) \| MEM_EXECUTE_OPTION_PERMANENT (0x8))` right after the Wine log line in `modInit`, and idempotently at the start of `Direct3DCreate9` / `CreateDevice`. Wine strips the forced `PROT_EXEC` from all views and maps new memory RW; its loader's later `ENABLE` calls for non-NX modules get `STATUS_ACCESS_DENIED` because of `PERMANENT`, so DEP stays on. Resolved with `GetProcAddress` (nothing imported), gated on `wine_get_version` so Windows behaviour and log are unchanged. Run 30 A/B: with the call (arm A) memset 223.2 MB in 41-43 ms (~5 GB/s), first frame 3.4-3.6 s after mod load, map loaded (primed) 7.0-7.2 s, spawned 20 s, 0 guard restarts, no slow-call lines, flat profile (all < 3.5%); without it (arm B) the slow numbers above. `COD2O_DEP_KEEP=0` is a test/diagnostic opt-out (DEP stays off). Log: `dep: kept on under Wine (ProcessExecuteFlags 0x2 -> 0x9: no-exec permanent); status 0x00000000` (flags before -> after the call, queried with `NtQueryInformationProcess`; or `dep: could not keep DEP on (status 0x...; ProcessExecuteFlags was 0x...)`, `dep: skipped (COD2O_DEP_KEEP=0); DEP stays off under Wine`) | `src/mod/wine_dep.cpp`, `src/main.cpp`, `renderer.cpp`, `framepacing.cpp`, `build.bat`, `tests/run_background_test.ps1` | Wine 11.23 source (`dlls/ntdll/loader.c`, `dlls/ntdll/unix/process.c`, `virtual.c`) and athei/wine-build#3, Highball 0.10.5, LuidgiAlt/crossover-rosetta-patches, kyrios/aoe2-mac-softfault; confirmed by the Mac A/B run 30 (see "Wine DEP kept on") |

| 35 | On a Mac (Wine 11.23, DXVK 1.10.3, MoltenVK 1.4.2, Rosetta 2, Apple M4) a fresh `My Games\CoD2-Online` (wiped profile) starts exclusive fullscreen at 3440x1440 with stock dvars (`r_fullscreen 1`, `com_maxfps 85`, `r_displayRefresh "60 Hz"` on a 100 Hz panel): 58-63 fps in game, present avg 10-12 ms, 1% low ~4 fps, spikes 225-590 ms, the window starts minimized and the panel is switched to 60 Hz. The same 3440x1440 as a borderless window runs ~120 fps avg (1% low ~58, present avg 5.3-6.7 ms, max frame 14-18 ms) and vsync on works (60.0 fps tight). On a Mac under Wine the exclusive-fullscreen path (display mode switch / flips) is the problem; Mac-optimal settings must not live only in My Games (a fresh or other Mac, or a wiped My Games, must still play optimally), and resolution is excluded (it changes with the display) | Launcher 0.3.4 + prelauncher 0.3.10 accept TwoFly's settings from the environment variable `TWOFLY_COD2_SETTINGS` (space-separated `dvar=value` pairs, contract with TwoFly's `macos/TwoFly.sh`; first set `r_fullscreen=0 com_maxfps=0`). Strict parse and allow-list (`r_fullscreen`, `com_maxfps` only; names `[a-z0-9_]+`, values `[A-Za-z0-9._]+`, never a command line; unknown names and malformed pairs logged and ignored). The launcher appends `+set <dvar> <value>` after every other game argument for client starts on both paths (direct starts and prelauncher sessions, also after an older prelauncher's `+set r_fullscreen 1`), never for dedicated servers (`+set dedicated 1\|2`) or `--sp`. The prelauncher no longer adds `+set r_fullscreen 1` when TwoFly sets `r_fullscreen`, passes TwoFly's settings at the end of every client session's arguments, and its SETTINGS tab shows those rows read-only with TwoFly's hint and refuses a new value. Without the variable (Windows) nothing changes: same command line, same settings UI, no new log lines | `launcher/twoflysettings.h`, `launcher/launcher.cpp`, `launcher/prelauncher/common.h`, `launcher/prelauncher/gamesettings.h`, `launcher/prelauncher/prelauncher.cpp`, `launcher/prelauncher/selftest.h`, `tests/run_background_test.ps1` | Mac measurements 2026-12-21/22 (mod 0.2.23, TwoFly 0.4.22; `work\notes\cod2-mac-optimal-settings.md`); Peter 2026-12-22 |
| 36 | Windowed play (`r_fullscreen 0`, e.g. TwoFly's settings on macOS) with a stale `r_mode` from the config: on Peter's MacBook Air M4 Retina (Wine desktop/adapter 1470x956 60 Hz) `config_mp.cfg` still had `r_mode "2560x1664"` (from fullscreen sessions on that display / an external 3440x1440 monitor). CoD2 created a 2560x1664 windowed window with a 2560x1664 back buffer; macOS shrank only the window to the 1470x956 desktop (title bar added), the 3D image was drawn in the top-left ~58% x 63% rectangle (a mini picture) and the rest was clear colour while the HUD was spread over the whole window. With the external 3440x1440 monitor it worked (r_mode matched the desktop). Also the game command line carried `+set r_fullscreen 0 +set com_maxfps 0` twice (prelauncher and launcher both appended them): `Com_Init command line: +set r_fullscreen 0 +set com_maxfps 0 +set r_fullscreen 0 +set com_maxfps 0` | `R_CreateWindow` (`src/mod/renderer.cpp`) clamps a windowed request that does not fit the monitor: a pure rule (`planWindowed`) compares the requested client size with the monitor rect of the monitor the window is on (`GetMonitorInfoA` of `MonitorFromPoint`, 1470x956 here). If the request is wider or taller than the monitor, `p->width`/`p->height` become the monitor size, `p->x`/`p->y` the monitor origin and the existing borderless `WS_POPUP` path is used; the same parms go on to `R_CreateDevice` / `R_BuildPresentParms` and `R_SetVidInfo`, so back buffer, client, window, viewport and aspect all use the clamped size. A windowed request that fits stays a normal window as before (borderless when equal to the monitor); fullscreen and the offscreen test mode (`game window created: ... offscreen ... (test mode)`) are untouched. Log: `game window created: 1470x956 borderless (requested 2560x1664 does not fit the display 1470x956)`, then `aspect ratio: 1470x956 -> 1.5377 (...)`. TwoFly settings are appended exactly once: `twofly::ArgsEndWithSettings` detects the pair sequence the prelauncher put at the end of its session arguments and the launcher then logs `twofly settings: ... already at the end of the game arguments (prelauncher); not appended again` instead of appending a second copy; direct starts and older prelaunchers still get them appended once by the launcher | `src/mod/renderer.cpp`, `launcher/twoflysettings.h`, `launcher/launcher.cpp`, `launcher/prelauncher/common.h`, `launcher/prelauncher/selftest.h`, `tests/run_background_test.ps1` | Mac log + screenshot 2026-12-22 (mod 0.2.24, TwoFly 0.4.24); own analysis |
| 37 | Frame tears / low fps on higher resolutions and jitter while moving and turning could not be weighed against a repeatable measurement (Peter, 2026-12-22): a Toujane benchmark with recording of his own play; then (Peter, 2026-12-22) "recordstart peter1 en recordstop. Meer niet." and a replay that holds at any frame rate (he records at 60 Hz with vsync, replays run at 100-800 fps) | `src/mod/bench.cpp`: the only console commands are `recordstart [name]` and `recordstop`. `recordstart` in the main menu starts the player's own record server (g_gametype tdm through the dvar API, put back once the server runs; `devmap mp_toujane` = the engine's own cheats-on map command; not advertised as a Steam lobby), answers the join menus (allies, Scoped Lee-Enfield; `testmenu.cpp` start()), applies the fixed start and records the client's own usercmd stream (CL_CreateCmd call-site hook) with an on-screen line `Recording <name> - type recordstop to finish` (iprintlnbold path); on the record server again it records anew from the fixed start; on someone else's server, while hosting with other players or in a normal match it refuses and changes nothing. Names letters/digits/-/_ (default rec-YYYYMMDD-HHMMSS), an existing bench/<name>.rec gets -2, -3. `recordstop` writes bench/<name>.rec (version 2: duration, attack presses, shots from the ammo count, end pose) and prints `Saved <name> (N s, N frames) to Documents/My Games/CoD2-Online/bench`; the player stays in the game. The scripted 41 s loop (idle, walk, strafe, turn, walkturn, zoom, shoot, walkback, walkturn2; per-phase fps/1% low/percentiles/present/jitter/hitches in log, JSON, CSV) and replays run only from the environment (`COD2O_BENCH`, `COD2O_BENCH_TAG`, `COD2O_BENCH_QUIT`, `COD2O_BENCH_SETTLE_MS`, `COD2O_BENCH_SHOTS`, `COD2O_BENCH_REPLAY`, `COD2O_BENCH_REPLAY_LOOPS`, `COD2O_BENCH_RECORD`, `COD2O_BENCH_RECORD_SECONDS`). Replays are time-based: the engine's own `serverTime` is kept, the input in effect at that time of the recording is applied (movement/held buttons from the covering frame, view and usercmd angles interpolated the short way round, every recorded press exactly once, holds for their recorded length, frames with the same serverTime repeat the last input), and a summary compares duration, attack presses, shots and end pose with the recording. Fixed start (`give enfield_scope_mp`, `give ammo`, `setviewpos 921 1646 216 0`, view angles held at the start angles from before the teleport so delta_angles is the same in every run, `EF_TELEPORT_BIT` cleared) only on the listen server of this game with nobody else on it, on mp_toujane; on a plain `map` server sv_cheats is on for the fixed start only and restored right after. docs/BENCH.md; tests -Mode bench (record at 60 fps, replays at 0 and 125), -Mode recordstart, self-test | `src/mod/bench.cpp`, `src/mod/testmenu.cpp`, `src/mod/steam.cpp`, `src/core/log.cpp`, `src/game/cod2.h`, `src/mod/framepacing.cpp`, `src/mod/mod.h`, `src/main.cpp`, `build.bat`, `tests/run_background_test.ps1`, `docs/BENCH.md` | own analysis (setviewpos 0x00503730 / 0x0051BAF0, SetClientViewAngle 0x004FDA90, CL_CreateCmd 0x00408BD5, give 0x00501970 / BG_GetWeaponIndexForName 0x00513B70, SV_Map_f devmap 0x00451B60, SV_Status_f 0x00452520, SV_UserMove 0x004562D6, SV_SendServerCommand 0x0045A670 / iprintlnbold 0x00504B30, getammocount 0x00505370) |
| 38 | On a Mac (MacBook Air M4, Rosetta 2, Wine 11.23, DXVK 1.10.3) the Toujane bench runs about 105 fps with 36% of the frames over 10 ms (Peter's fixed 100 Hz panel), at any resolution; one thread, the game's main thread, is at ~100% CPU inside CoD2's own 32-bit code (CoD2MP_s_retail.exe ~50-70%, gfx_d3d_mp_x86_s.dll ~20-45% of its samples), and no Wine/DXVK/MoltenVK/dvar setting changes that (sweep of 2026-12-22). Rosetta 2 translates integer and SSE code to native code but emulates x87 floating point, and CoD2 (MSVC 7.1) does all its float math with x87 | `src/mod/ssecull.cpp`: the renderer's five box/polygon-vs-plane culling tests in gfx_d3d_mp_x86_s.dll (RVAs 0x6300, 0x64B0, 0x65C0, 0x7E10, 0x27930; frustum, portal/occluder and shadow planes; the hottest renderer functions in the Mac profiles) are replaced by SSE versions with exactly the same results (same single-precision operations in the same order at the game's 24-bit x87 precision; a self-test runs the original x87 code against them, `COD2O_SSECULL_VERIFY=1` compares every call in a running game). On by default under Wine, off on Windows (unchanged); `COD2O_SSECULL=0` turns it off, `=1` on. Diagnosis tools: `COD2O_PROFILE_MS` and `COD2O_PROFILE_DUMP=1` (per-sample CSV with return addresses and FPU control words for a function-level analysis), see "SSE culling under Wine" and "Main-thread profiler" | `src/mod/ssecull.cpp`, `src/mod/profiler.cpp` | own |
| 39 | After fix 38 the Mac main thread (Rosetta 2) still spends much of its time in emulated x87 code; the next hottest x87 functions in the Windows profile dumps of the Toujane bench are the FX system's curve and transform helpers in CoD2MP_s.exe (key search in an FX curve 0x493750, vec3 curve sample 0x4937F0, blended scalar curve pair 0x4938C0, vector times 3x3 matrix 0x42A690): 3.3-4.0% of the busy main-thread samples on Windows, 38-100% of them at x87 instructions, predicted at about 15% of the Mac main thread | `src/mod/ssefx.cpp`: the four functions are replaced by SSE versions with exactly the same results (same single-precision operations in the same order, the same compares and index updates; an intermediate result that x87 would keep outside the float range (overflow, underflow, NaN) or an x87 control word / MXCSR other than 24-bit / round to nearest sends the call to the original x87 code). Client and visual only: the FX system is only reached from cgame and the renderer. On by default under Wine, off on Windows (unchanged); `COD2O_SSEFX=0` turns it off, `=1` on; `COD2O_SSEFX_VERIFY=1` compares every call with the original. The on/off rule, flags and self-test helpers are shared with fix 38 (`src/mod/sseport.h`). See "SSE FX curves under Wine" | `src/mod/ssefx.cpp`, `src/mod/sseport.h`, `src/mod/ssecull.cpp`, `src/mod/mod.h`, `src/main.cpp`, `build.bat`, `tests/run_background_test.ps1`, `docs/ARCHITECTURE.md`, `docs/BENCH.md` | own |
| 40 | Peter's Mac (2026-12-22 18:01, TwoFly 0.4.24, mod 0.2.27, MacBook panel only, Wine desktop 1470x956 60 Hz, external ultrawide unplugged): the game opened as a small window with a title bar (`game window created: 960x600 windowed`, `aspect ratio: 960x600 -> 1.6000`) instead of full screen. Cause (mechanism confirmed on Windows; logged on the Mac from now on): `config_mp.cfg` has `r_mode "3440x1440"` (the ultrawide); `R_EnumDisplayModes` re-registers `r_mode` as an enum of the current display's modes and the stock dvar code replaces a value that is not in that list with the enum's default (the first mode >= 640x480: 960x600 on that panel) before the window is created. That request fits the display, so the fix-36 clamp (only for larger requests) did not apply. The stock engine also writes the fallback over the configured `r_mode` whenever it saves the config | Started by TwoFly on macOS (`TWOFLY_MAC=1`, exported by `TwoFly.sh` and inherited by the game through the prelauncher and the launcher) with `r_fullscreen 0`, a windowed game is always the borderless `WS_POPUP` window covering the current monitor at its size (back buffer = client = window = display; viewport and aspect at that size), whatever `r_mode` / `r_customMode` say (`planWindowed(..., displaySize)`). The video menu's `r_mode` shows that display mode for the session and `config_mp.cfg` keeps the player's own `r_mode` (the config writer's value call at 0x0043A418 is hooked, only with `TWOFLY_MAC=1`). Logs: `twofly: started by TwoFly on macOS (TWOFLY_MAC=1) ...`, `resolution: r_mode "3440x1440" from the config is not a mode of this display (...); the engine fell back to 960x600`, `game window created: 1470x956 borderless (TwoFly on macOS: display size, configured 3440x1440)`, `resolution: config_mp.cfg keeps r_mode "3440x1440" (...)`. Without `TWOFLY_MAC` (Windows) nothing changes (fix-36 rule, no extra patch). See "TwoFly on macOS: always the display size" | `src/mod/renderer.cpp`, `src/mod/widescreen.cpp`, `src/mod/mod.h`, `launcher/dummy_game.c`, `tests/run_background_test.ps1` | Peter's Mac log 2026-12-22 18:01; own analysis (gfx 0x10012430 mode list + enum registration, exe 0x0043A3D0 config writer); Windows test `-Mode twoflymac` |
| 41 | Peter 2026-12-22 18:02 (mod 0.2.27): `recordstart` typed in his own empty Toujane match was refused (`client state 8, server running 1, local 1, map mp_toujane, own record server 0, other players 0 -> refused: in a match that is not the record server`), only in the console: nothing visible happened, he played on, typed `recordstop` (`no recording running`, also only in the console) and believed he had recorded. In his later recording from the main menu he moved ~72 units between the teleport and the 'Recording' line (`fixed start check ok: vieworg (993.2 1630.2 216.0) near target (921 1646 216)`: the player could move during the 3 s settle) while the `.rec` header said the nominal start, so a replay started from another pose than the recording | `recordstart` on the player's own listen server with nobody else on it (any map, any gametype) restarts it as the record server exactly as from the main menu (`devmap mp_toujane`, tdm, menus answered, fixed start) and records; only someone else's server and other human players are refused (cheats safety), with the reason. Every outcome is shown in the centre of the screen with the engine's own bold line (`CG_BoldGameMessage` 0x004BF770, called on the client: what `iprintlnbold` ends in): `Recording <name> - type recordstop to finish`, `Saved <name> (N s, N frames)`, `recordstart refused: <reason>`, `recordstop: no recording running` (plus the restart / back-to-start / cancel lines, and `Get ready - recording <name> starts in a moment` at the teleport); the console and log lines stay. From the fixed start until the run starts the player is held still (movement, buttons and turning dropped from the `CL_CreateCmd` output, view held at the start angles). `.rec` version 3 adds `startpose x y z pitch yaw roll d0 d1 d2` (server origin, view angles and delta_angles when the first usercmd was recorded); a version 3 replay first puts the player on exactly that pose (setviewpos at the recorded feet + viewheight and yaw, usercmd held so the replay gets the recorded delta_angles); version 1/2 files replay from the nominal fixed start as before. See "recordstart in the own match, results on screen, exact start pose" | `src/mod/bench.cpp`, `tests/run_background_test.ps1`, `docs/BENCH.md`, `docs/ARCHITECTURE.md` | Peter's Mac logs 2026-12-22 18:02 and 18:17; own analysis (CG_BoldGameMessage 0x004BF770 / CG_ServerCommand 0x004D1C90, Cmd_SetViewpos_f 0x00503730: z - ps.viewheight at gclient+0xF8, TeleportPlayer 0x0051BAF0: z + 1) |
| 43 | A replay of the same recording took another path at another frame rate (Peter's `peter1`, recorded at 60 fps with vsync: 23.6 units off at 102 fps on the Mac, ~1600 units off at 105 fps in another run; on Windows end poses up to 1618 units apart), so fps comparisons made with replays were not valid. Cause: the time-based replay sent one usercmd per rendered frame, and `Pmove` moves the player once per usercmd with the velocity rounded to whole units after every step, so other time steps give another path. Second cause, in the stock engine: the first usercmd of a packet is delta-coded against the client's last snapshot (`cl.snap.ps`) but decoded against the server's live player state, so now and then the server runs a usercmd with an old view angle or button. Third cause: the server's own frames (20 per second) also move the player (a mounted machine gun, damage), and which usercmds run before which server frame differed in every run | Replays are command-exact: the server gets exactly the recorded usercmds with their own time steps, none in a frame where none is due (`cl.cmdNumber` goes back), all due ones in order on a slow frame (extra ring slots + `CL_WritePacket`), from the recorded player state; each one between the same server frames as recorded (`base` on the server's 50 ms grid; a hook before every game frame runs what belongs before it); the first usercmd of every packet goes out in full while recording and replaying; the picture between two usercmds comes from a display-only command in the client's prediction. `.rec` version 4 adds the start state, ammo/clips and the server position and server frame of every usercmd; versions 1-3 still load. Every replay compares each usercmd the server runs, the path, 5 s checkpoints and the end pose with the recording and logs the result (also in the JSON). `COD2O_BENCH_REPLAY_TIMEBASED=1` (diagnosis) brings the old replay back. See "Command-exact replays" | `src/mod/bench.cpp`, `tests/run_background_test.ps1`, `docs/BENCH.md`, `docs/ARCHITECTURE.md` | own analysis (exe 0x00408BB0 CL_CreateNewCommands, 0x00408E80 CL_WritePacket, 0x004091A5 / 0x00444B10 usercmd writer, 0x004449C0 base usercmd, 0x004560B0 SV_UserMove, 0x0045C860 SV_Frame loop, 0x004FD1B0 G_RunFrame, 0x0051AF70 Pmove); Windows tests `-Mode replayexact`, `replayfile`, `bench`, `recordstart` |
| 44 | On a Mac turning with the mouse stutters, whatever the frame rate: with vsync on (60 fps) the view moves only every second frame, at a few hundred fps it stands still now and then. Owner, 2026-12-23 (MacBook Air M4, Mach9): vsync on "one big stutter fest", vsync off "now and then stutters as if I have low fps while I push 300". A recording of real play (`peter1.rec`, 60 fps, vsync): after a frame that turns the view the next one stands still in 72% of the cases, after one that stands still it turns in 89%. Stock `IN_MouseMove` (exe 0x4649C0) puts the pointer back in the window centre with `SetCursorPos` in every frame with motion. Under Wine on macOS that is a real pointer warp, and Wine's Mac driver throws away every mouse event with a time stamp from before a warp, so the motion that is still on its way is lost to that frame. macOS 27 makes it worse: it hands the moves over once per refresh of the display, with the time stamp of the first report in them, so one warp costs a whole refresh of motion. The fault is in Wine, not in the Direct3D layer: Wine 11 with DXVK and Mach9 (Wine 12, Direct3D 9 on Metal) both have it | `src/mod/macmouse.cpp`, only when Wine runs on macOS (`wine_get_host_version` says `Darwin`): in game the motion comes from the mouse events (a low-level mouse hook on its own thread) instead of the pointer position. The hidden pointer moves over the window and goes back to the middle while the hand rests, or near the edge of the window (what the driver throws away then is filled in). The motion is spread evenly over the frames by the time stamps of the events. Same speed per move of the pointer as before, also in Retina mode of Wine's Mac driver (2 pixels per point: half the motion). `COD2O_MOUSEWARP=1` = the stock code, `COD2O_MOUSESPREAD=0` = motion as it arrives. Windows and Wine on Linux: unchanged |
| 45 | On the MacBook (60 Hz panel, no variable refresh) CoD2 on Mach9 tears whenever vsync is off, which is the stock default (`r_swapInterval 0`), and the Mac package or TwoFly could not switch it on: the launcher took only `r_fullscreen` and `com_maxfps` from `TWOFLY_COD2_SETTINGS` and ignored everything else, so a fresh Mac or a wiped `My Games` starts with tearing and with the stock picture quality, while the M4 has a multiple of the needed speed left | The allow-list also takes vsync and picture quality: `r_swapInterval`, `r_aaSamples`, `r_textureMode`, `r_anisotropy`, `r_picmip_manual`, `r_picmip`, `r_picmip_bump`, `r_picmip_spec`. Names must be spelled as the game spells them (capitals are now valid in a name; another spelling is reported as an unknown setting). Everything else about the hand-over stays as in fix 35: strict parsing, never a command line, last on the game's command line, read-only in SETTINGS with the reason. Without the variable nothing changes. See "Vsync and picture settings" | `launcher/twoflysettings.h`, `launcher/prelauncher/gamesettings.h`, `launcher/prelauncher/selftest.h`, `tests/run_background_test.ps1`, `docs/ARCHITECTURE.md`, `docs/LAUNCHER.md`, `docs/PRELAUNCHER.md` | measured on a MacBook Air M4 with Mach9 v0.8.1 (when each frame reaches the glass, from the Metal HUD's present log and the display's refresh grid); tests `-Mode launcher`, `prelauncher`, `tests\macpkg_test.ps1` |
| 47 | A MacBook Air has a fixed 60 Hz panel, and the game's own default is vsync off (`r_swapInterval 0`): on Mach9 the picture then tears all the time (281 to 330 frames a second, 14% of them put up at a refresh), until the player finds the option | The first start on Mach9 turns vsync on, once, before the device is made; `cod2o_macVsyncDone "1"` in the player's config remembers it, and from then on only the player's own choice counts. A first start that names `r_swapInterval` itself (command line, TwoFly's settings) is left as it is. Only when Direct3D says it is `mtld3d`, so nothing changes on Windows or with DXVK. See "Frame pacing and vsync" | `src/mod/framepacing.cpp` | Previous Mac measurements (Metal's present log against the display's refresh grid); test `-Mode fpslog` |
| 48 | A self-update was lost when another program held a file the launcher had just written. The launcher writes a new mod into `cache\mod\.stage-<ver>-<pid>\` (a new prelauncher into `cache\prelauncher\.stage-<pid>\`, a new launcher into `CoD2Online.exe.new`) and renames it into place; a sync or scan client that opens a new file at that moment makes the rename fail (`update: rename failed (error 5)`, `launcher\update.h`), and the game starts with the old mod until a later start gets the update. v0.2.30 release tests with the test folder under `C:\DEV` (backed up by Synology Drive): `-Mode update` 41/7, 45/3, 44/4, under `%LOCALAPPDATA%` 48/0; again before this fix (2026-12-23): 48/0, 47/1, 41/7 under `C:\DEV`. Players hit it when `Documents` is synced (OneDrive on Windows, iCloud on a Mac) or the exe sits in a synced folder | `launcher\busyfile.h` (`busyfile::Retry`, shared by the launcher and the prelauncher): a rename, replace or delete that fails with access denied (5), sharing violation (32), lock violation (33), a mapped section (1224) or busy (170, EBUSY under Wine) is tried again, 10 tries in about 2 s (50, 100, 150, 200, 250, then 300 ms apart); every retry and the outcome are logged (`update: rename .stage-0.5.0-23560 -> 0.5.0: busy (error 5), retry 1 of 9 in 50 ms`, `...: done at try 2 (62 ms)`, or `...: still busy, giving up at try 10 (2063 ms, error 5)` followed by the old failure line). Any other error fails at once, as before, and nothing waits when nothing is held. Used for the mod install rename, the overlay copy and replace and the removal of an overlay file no longer used, the prelauncher install rename (launcher and the prelauncher's own self-update), and the exe renames of the launcher self-update (and the restore of `.old`, now logged when it fails). Test aid `COD2O_TEST_BUSY_MS=<ms>` holds a just-written file. See "Busy files during an update" | `launcher/busyfile.h`, `launcher/update.h`, `launcher/prelaunch.h`, `launcher/selfupdate.h`, `launcher/prelauncher/feed.h`, `tests/run_background_test.ps1`, `docs/LAUNCHER.md`, `docs/PRELAUNCHER.md` | v0.2.30 release tests (`work\notes\v0.2.30.md`); tests `-Mode update` (test folder under `C:\DEV` and under `%LOCALAPPDATA%`), `launcher`, `prelauncher` |
| 49 | A prelauncher that updated itself while it was open left no window at all: it showed for a second or two, disappeared, and the player had to start the exe again. The open copy installs the new one, starts it with `--origin` and keeps its own window until the new one is up (`HandOver` in `launcher\prelauncher\feed.h` waits for that); the new copy looked for a prelauncher window first, found that one, took it for "already running" and ended itself, and then the old copy closed as planned. In every prelauncher up to 0.3.13, on Windows and on a Mac. TwoFly hides it, because it updates the prelauncher before the start (`--update-only`); a plain start of the exe and the Mac app do not. Seen on 2026-12-23 on a MacBook Air M4: launcher 0.3.7 opened the installed 0.3.12, that one installed 0.3.13 and handed over, and no window came for 120 s | A copy started with `--origin` counts only a window of its own version (window title) as "already running". A hand-over always goes to a newer version, so the window of the copy that is about to close no longer counts, while two quick starts still end up with one window. Only the new copy decides, so a prelauncher with this fix also takes over correctly from every older one | `launcher/prelauncher/prelauncher.cpp`, `tests/run_background_test.ps1`, `docs/PRELAUNCHER.md` | test `-Mode prelauncher` (an open prelauncher installs 9.0.0 and hands over; the new copy must make its own window): fails before the fix, passes after it |
| 50 | On a Mac one frame takes 35 to 70 ms about 30 s after every start. With HOST and JOIN in TwoFly the game goes straight into a map, so the player sees it. Wine's server saves the registry at that moment: 3 to 4 MB of text, and it has one thread, so no program gets an answer meanwhile, and every frame asks it something. The first save after a start always writes everything, also when nothing changed | In a map the mod takes away the right to make files in the folder of the registry for half a second around the moment of each save (every 30 s). The server then changes nothing and tries again 30 s later, so the save comes at the first turn out of play (menu, loading map) or at the end of the game, as always. A CD key that is not on disk yet is saved right away. The right comes back after each window, when the game ends, by the launcher after a game that was killed, and at every start. Mac hosts only. See "Registry save on a Mac" | `src/mod/regsave.cpp`, `src/core/regfolder.h`, `launcher/launcher.cpp` | Wine source (`server/registry.c`, `file.c`, `change.c`); measured on a MacBook Air M4 |
| 51 | On a Mac the picture stood still the first time an effect appeared: 80 to 96 ms at the first shot, 82 to 84 ms at the first model lit by the light grid, 50 to 84 ms at the first grenade shellshock (MacBook Air M4, Mach9 v0.8.1, empty shader caches). mtld3d builds the Metal shaders and the pipeline of an effect in the frame that draws it first. The list of what it built (`mtld3d_shaders.bin`, next to the running exe) was in the launcher's temporary folder, so it was gone after every game | (1) At the end of the map load the mod draws every combination of shaders, vertex layout and blend state of the loaded materials once, as a triangle without a surface: everything is built behind the loading screen and no pixel changes. (2) The launcher keeps `mtld3d_shaders.bin` in `My Games\CoD2-Online\cache\shaders` between two games. (1) only when Direct3D says it is `mtld3d`, (2) only under Wine: nothing changes on Windows. See "Effect warm-up and shader cache on a Mac" | `src/mod/effectwarmup.cpp`, `src/mod/framepacing.cpp` (`drawnByMtld3d`), `launcher/shadercache.h`, `launcher/launcher.cpp`, `docs/LAUNCHER.md` | mtld3d v0.19.1 source, own disassembly of the renderer; tests `-Mode selftest`, `-Mode launcher` (the kept file, nine cases), `-Mode fpslog` (every combination drawn, every texture of the kind its shader wants) |
| 52 | A player had to enter his CD key again, with every key typed in the prelauncher when he used HOST or JOIN in TwoFly. The game reads the key only from its registry value, and only the prelauncher put it there; TwoFly starts the game without the prelauncher. A wrong key typed in the prelauncher was also put over the good one at every PLAY, and a key typed in the game was not kept by us | LAN mode, retail exe: the mod offers the key of `cdkey.dat` to the game's own read, then the registry's. A key the game accepts goes into `cdkey.dat`. The prelauncher never puts a refused key over another one, and says so next to the boxes. The launcher does not ask "Do you own ...?" when `cdkey.dat` has a key. In Steam mode the key is left alone. See "CD key" | `src/mod/cdkey.cpp`, `src/core/cdkeystore.h`, `launcher/launcher.cpp`, `launcher/prelauncher/cdkey.h` | own disassembly; tests `-Mode cdkey` (JOIN, HOST, PLAY, the game's own prompt; made-up keys), `-Mode selftest` and `-Mode prelauncher` (every combination, with a stand-in for the game's answer) |
| 53 | White screen in the game with anti-aliasing on: only the compass, the clock and the ammo are drawn. Seen on the owner's laptop on 2026-12-30 (`r_aaSamples 4`, `msaa=4/2`), and reported for CoD2 on AMD cards since 2007 with "turn anti-aliasing off" as the advice. A fault in the renderer, not in the driver: it takes the highest quality level the driver has for the samples, and when that is not 0 and soft smoke (`r_zFeather`) or shadows (`sc_enable`) are on, it starts the view with a Clear of the colour only. It takes the depth of an earlier pass to be there already, but with anti-aliasing that pass has a depth buffer of its own. So the depth of the view is never cleared, the whole world fails the depth test, and the glow makes the empty picture white. No Direct3D call fails, so nothing was in the log. AMD has 5 levels at 2x and 3 at 4x, NVIDIA has 1 now (level 0), so there it does not show | The four places that choose the short Clear always take the way of level 0: colour, depth and stencil. Samples, quality level and settings stay as they were. When the renderer has other bytes there nothing is changed and the log says so. A log line `aa: GPU "..."` names the GPU, the driver, the samples and the way that was taken. See "Anti-aliasing: white screen" | `src/mod/renderer.cpp`, `src/mod/framepacing.cpp`, `tests/aa_guard.cpp` | own disassembly and a trace of the Direct3D calls; pictures on an AMD Radeon 780M and an NVIDIA RTX 4070 Laptop; test `-Mode selftest` checks the bytes |

## High and modern resolutions (fixes 10, 14-18)

* Tested 2026-12-10 in the offscreen test mode (`tests\run_background_test.ps1 -Mode widescreen`, back-buffer
  screenshots looked at): first start without `r_mode` -> 3440x1440 (the desktop) + desktop refresh; 1920x1080,
  2560x1080 (21:9) and 3200x900 (32:9) windows: exact aspect, square pixels, main menu pillarboxed 4:3/16:9 band
  with round compass and logo, version text anchored at the right edge; mp_toujane at 2560x1080 with
  `cod2o_fovScale 1.1`: world not stretched, fov_x 119.56 / fov_y 71.83 (= Hor+ of 88 at 4:3), zoom sensitivity 1,
  setting kept from and saved to the config. In-game HUD, scopes and viewmodel at 150-200 %
  scaling were checked in the code only (no player spawn / no mouse in background tests): they all use the same
  aspect value (ScrPlace for HUD, scope overlay `0x4C8970` centre-aligned, refdef FOV for the viewmodel), and the
  process is per-monitor DPI aware (fix 4), so window, back buffer and cursor coordinates are physical pixels.
  The menu cursor is not aspect-dependent: its space spans the whole window (fix 19, tested in "Menu cursor" below).
* Text and crosshair are scaled with the 480-unit-high virtual screen, so they keep their size at 1440p/4K (the
  bitmap fonts get softer, not smaller).
* `cod2o_widescreen` (console) prints vidConfig, refdef FOV and zoom sensitivity.
* Sources: PCGamingWiki "Call of Duty 2" (widescreen/ultrawide/FOV notes), CoD2x (`drawing.h` align enums,
  `cod2_menu.h` display context; no licence, nothing copied), own disassembly.

## Menu cursor and the typed sensitivity field (fixes 19, 20)

* Tested 2026-12-10 in the offscreen test mode, `tests\run_background_test.ps1 -Mode menucursor`, windows 640x480,
  1920x1080 and 3440x1440. The real cursor is never read or moved: the test-only command `cod2o_testcursor <x> <y>
  [clientW clientH]` injects a client position into the same mapping the detour uses (corners, centre, quarters, the
  left pillarbox bar, a position outside the window = clamped like ClipCursor, and a client area half the back buffer
  for 200 % scaling), checked against the UI cursor variables; back-buffer screenshot `cursor.bmp` shows the cursor
  drawn exactly at the injected pixel. Clicks and typing go through the game's own event queue (Sys_QueEvent `0x465B70`,
  `cod2o_testkey 200 1/0` = K_MOUSE1, `cod2o_testchar`, `cod2o_testkey 13` = Enter): at all three sizes a click on the
  sensitivity value focuses the field, "12.5" is typed and saved as `seta sensitivity "12.5"` (before fix 20 the same
  click set the slider to 30). The test scripts run from `<home>\main\cod2o_test.cfg` (`+exec`): the engine keeps only
  32 startup `+` commands.
* Not covered by background tests (would need the real mouse/focus): the live IN_MouseMove path with GetCursorPos,
  ClipCursor and SetCursorPos, alt-tab release, fullscreen. Checked in the code; the decision logic (menu vs. game,
  cl_bypassMouseInput, re-centre on leave) is shared with the tested path except for the OS calls.
* `cod2o_menucursor` prints on/off, the video size, where the 4:3 menu area is and the UI cursor.

## Options in the in-game Esc menu (fix 21)

* Tested 2026-12-10 in the offscreen test mode, `tests\run_background_test.ps1 -Mode ingameoptions`: listen server
  (`devmap mp_toujane`) at 640x480 and 2560x1080; Esc/clicks/key 6/typing injected through Sys_QueEvent, the open-menu
  stack logged by `cod2o_menus` after every step. Esc -> `ingame` with "6. Options" (screenshot); click -> wrapper +
  `bg` + `options_menu`, no `main`; Look page, sensitivity typed 12.5 (applied, saved); Esc -> `ingame`; Esc -> game;
  key 6 -> Options, Back -> `ingame`; Main Menu > Options > Back still ends in the main menu (stock).
* Not covered: script menu responses to the server (e.g. "2. Change Team", the server info "close") get no reply in
  the offscreen test mode, so the server info menu is closed on the UI side in the test; Graphics > Apply with
  `vid_restart` while connected to a remote server (stock flow, the dvar is reset when `ingame` opens again).

## Frame pacing and vsync (fix 24)

* Where the engine decides (gfx `0x114F0`, called from `R_CreateDevice` gfx `0x12730` and `R_ResetDevice` gfx `0x13800`):
  `D3DPRESENT_PARAMETERS` = back buffer A8R8G8B8, 1 back buffer, MSAA from `r_aaSamples`, `SwapEffect` DISCARD,
  `Windowed` = `parms.fullscreen == 0`, `AutoDepthStencilFormat` D24S8, `Flags` 0, `FullScreen_RefreshRateInHz` =
  `parms.hz` in fullscreen (0 in windowed), `PresentationInterval` = `r_swapInterval` != 0 ? `D3DPRESENT_INTERVAL_ONE`
  (1) : `D3DPRESENT_INTERVAL_IMMEDIATE` (0x80000000). The same function feeds both calls, so the interval is the same
  in windowed and fullscreen. `r_swapInterval` (gfx `0x1CE7E4`, flags 0x2021 = ARCHIVE|LATCH|RENDERER, default 0) is
  read nowhere else: it takes effect at device creation, i.e. after `vid_restart`. The options menu does that:
  Apply -> `vid_restart_popmenu` -> Yes runs `exec ui/options_graphics_set.cfg` (`setfromdvar r_swapinterval
  ui_r_swapinterval`) and `exec vid_restart` (`ui_mp/vid_restart.menu`); on a listen server Apply is hidden (stock).
* Frames are presented with `IDirect3DSwapChain9::Present` (vtable slot 3) of the implicit swap chain (gfx `0x33F3D`);
  the device `Present` (slot 17) is not used on this path. No extra swap chains exist; `r_smp_backend` (default 1)
  only adds `D3DCREATE_MULTITHREADED` (BehaviorFlags 0x44 instead of 0x40) and the render thread.
* Measured in the offscreen test (`-Mode fpslog`, retail exe, 60 Hz display): `r_swapInterval 1`, `r_fullscreen 0`
  -> requested ONE, driver reports ONE (`GetPresentParameters`), frames ~30.5 ms = 32.8 fps (2 vblanks per present:
  DWM composition with 1 back buffer); `r_swapInterval 0` -> requested/effective IMMEDIATE, ~950 fps. With a window
  that covers the whole monitor (what the prelauncher's removed 'Borderless fullscreen' option made) Windows takes the
  direct-flip path and the interval no longer holds; the owner's report (100 Hz monitor, borderless, 144 fps, still
  tearing) is that case, and the reason the option is gone (the prelauncher always starts the game in exclusive fullscreen).
  Exclusive fullscreen cannot be created on an offscreen window, so that path is not in the automated test.
* `framepacing.cpp`: CreateDevice/Reset wrapper (forces ONE when `r_swapInterval != 0`, logs everything) + Present
  hooks. Log lines in `cod2online.log` (`framepacing: ...`): dvars, display/window, requested + effective present
  parameters, first Present, then `cod2o_fpslog` 1 = summary every 10 s (default), 2 = every second: avg fps, 1% low,
  min/max frame time, `present avg/max` (time inside the real Present call), display Hz and
  whether vsync is limiting. `cod2o_fps [reset]` prints the same on demand.
* On a clean native Windows client, set a finite `com_maxfps` once before the first device. The engine truncates
  `1000 / com_maxfps` to whole milliseconds: at 144 Hz, 142 selects 7 ms instead of 6. Use the nearest whole ms
  for the selected exclusive mode or adapter refresh, without forcing vsync. Only seed stock 85/off with clean
  home and game roots before `Com_Init`: no saved profile, config, autoexec, pacing arguments, TwoFly settings
  or alternate path. An empty named profile is fine. Never reapply on `vid_restart`. The low-cap rule below still applies.
* `vid_restart` can reload d3d9 at the same address with its original slots. Reattach CreateDevice, device Reset/Present
  and swap-chain Present only over their own saved originals. Check the device pair together. A wrapper gets its own
  entry; a foreign replacement is left alone. Log the first actual Present after each successful device creation.
* `com_maxfps` default is 85 (`Dvar_RegisterInt` at exe `0x4340CC`, range 0..1000, 0 = uncapped, no latch needed).
  With vsync on that default (or a saved value like 90) sits below a 100 Hz panel, so the limiter and vsync fight
  (each frame waits 1 or 2 vblanks = judder). `framepacing.cpp` therefore raises `com_maxfps` once, live through
  `Dvar_SetInt` (`0x438BF0`), when `r_swapInterval != 0` and `0 < com_maxfps < display refresh`: at `onComInitDone`
  (after the config ran) and at every device create/reset (so a `vid_restart` after changing the option counts).
  Log: `framepacing: com_maxfps 90 -> 0 (vsync on, display 100 Hz)`. It is a saved dvar, so the config keeps the new
  value; with vsync off nothing is changed. The registered 85 default is left alone: with vsync off it is the stock
  behaviour, and the runtime adjustment covers it (and saved values) whenever vsync is on.
* `r_swapInterval` is the only vsync setting, and off / on are the only choices: D3D9 has no adaptive vsync, only
  IMMEDIATE and ONE to FOUR (every n-th refresh). The player sets it in the prelauncher (SETTINGS, "VSync") or in the game
  (Options > Graphics > "Sync Every Frame", the stock control; the mod adds no second one). Both write the same line in
  `config_mp.cfg`.
* Each CreateDevice/Reset logs the choice in one line: `framepacing: vsync on (r_swapInterval=1,
  PresentationInterval=0x00000001 (ONE), r_gpuSync=3)`, with ` under Wine` behind it there. The frame-time lines repeat it:
  `display 60 Hz, vsync on (r_swapInterval 1, interval ONE, r_gpuSync 3), limiting (fps at or below the display refresh)`.
  With vsync off the verdict is always `NOT limiting (vsync is off)`.
* Under Wine (macOS; `wine_get_version` in ntdll) the player's choice counts too: `r_swapInterval 1` -> ONE, 0 (the
  default) -> IMMEDIATE, and `com_maxfps` is raised with vsync on as on Windows. Mod 0.2.9 to 0.2.17 always forced
  IMMEDIATE there, because with ONE (a Vulkan FIFO swap chain) the picture on a MacBook Air M4 (Wine 11.23, DXVK 1.10.3,
  MoltenVK 1.4.2) only updated when the window lost or gained focus. That has not been measured again yet: if it still
  happens it is in the DXVK/MoltenVK present path, and vsync off avoids it. The self-test covers the Wine rule on Windows.
* On Mach9 (Direct3D by mtld3d, `GetAdapterIdentifier` says driver `mtld3d`) vsync works: measured on a MacBook Air M4 with
  the game in front, all presents land on the refresh with vsync on, 14% with vsync off. So the first start there turns it
  on, once: `framepacing: first start on a Mac: vsync turned on (r_swapInterval 0 -> 1); from now on the player's own choice
  counts`. This happens in the `CreateDevice` wrapper, so it counts for that same start, and the engine saves both
  `r_swapInterval "1"` and `cod2o_macVsyncDone "1"`. Turn it off in the prelauncher (SETTINGS, "VSync") or in the game
  (Options > Graphics > "Sync Every Frame") and it stays off. Test on Windows: `COD2O_TEST_MACVSYNC=1`.
* `r_gpuSync` is not vsync: it makes the CPU wait for the GPU. Under Wine it is forced to 0 (off), with vsync on or off, at
  every CreateDevice/Reset that reaches our hooks. Measured on a Mac (Wine 11.23, our DXVK 1.10.3, MoltenVK 1.4.2,
  2560x1664, `com_maxfps 0`, pregame screen): default 3 (adaptive) ~68-77 fps,
  one core at 100% and only 0.03 ms in Present; 0 ~98-107 fps, repeatable, 1% low from 0.4 to ~70 fps. The game registers the
  dvar without ARCHIVE or LATCH (gfx `0xAC5A`, flags 0x2000), so it is back at 3 on every start and a player cannot keep it
  off. The renderer copies it to gfx `0x1D4810` right after CreateDevice (gfx `0x129BA`) and again in the next frame when the
  dvar was modified (gfx `0x222CA`), so the forced value counts from the first frame. Log, just before the `create dvars`
  line (which then shows `r_gpuSync=0`): `framepacing: r_gpuSync 3 -> 0 under Wine (GPU sync: measured ~35% fps loss in
  DXVK/MoltenVK on macOS)`. An `r_gpuSync` from the config or the command line is overridden too; one typed in the console
  holds until the next device create/reset. On Windows the dvar is not touched.

## Direct3D9 step log (fix 25)

* The watchdog thread starts when the mod loads (not at `Com_Init done`), so a slow or stuck **start-up** shows where the main
  thread is: `watchdog: main thread has not finished a frame for 30 s (starting up, no finished frame yet), executing at
  d3d9.dll+0x... (0x...); stack: ...` at 30/60/120/300 s (no SuspendThread sampling in the first seconds, also with
  `COD2ONLINE_DEBUG`: that is the Wine/Rosetta crash window; the first `Com_Frame` call still counts as start-up). After the
  first frame the usual 10/30/60/120/300 s rule and the `(client state ...)` text apply. The first-frame
  line carries the start-up time: `framepacing: first frame presented via <where> (11.2 s after the mod loaded)`.
* `cod2online.log` starts with `wine: running under Wine <version>` or `wine: not Wine` (`wine_get_version` in ntdll).
* The last line before a crash tells where it happened:
  * `d3d: Direct3DCreate9(sdk 32) enter`: inside d3d9's `Direct3DCreate9` (Wine: d3d9/wined3d), before any vtable hook.
  * `d3d: Direct3DCreate9 -> <object>`: in our vtable hooks. `d3d: hooks installed (modes+CreateDevice)`: past them.
    After a `vid_restart` it reads `d3d: hooks incomplete (modes=yes CreateDevice=no)`: d3d9.dll was reloaded and
    `framepacing.cpp` does not hook it again (known gap since fix 24), so no CreateDevice lines follow.
  * `d3d: display modes enter`: while listing the display modes.
  * `framepacing: CreateDevice enter` / `Reset enter`: in our logging or vsync fix, until `framepacing: device
    create/reset requested`; after that line, inside d3d9's own call. `CreateDevice -> hr=` / `Reset -> hr=`: it returned.
* Our own steps run in an SEH guard (`d3dguard.cpp`): a fault is logged as `d3d: exception 0x<code> in <step> at
  <address> (<module>+0x<offset>)` and the game goes on without that step. The game's own calls into d3d9
  (`Direct3DCreate9`, `CreateDevice`, `Reset`) and the per-frame Present hooks are not guarded.

## Connect diagnostics (fix 22)

* Owner's report 2026-12-11: joined Hellas eXtreme+ (167.235.230.6:28964, fs_game `/hellas_extreme`, sv_pure 1, played
  there the evening before), black screen, no log. Evidence: nothing in `<home>\hellas_extreme` and no `servercache.dat`
  write that day (both happen when the gamestate arrives, checked in the test), no `steam: shutting down` (no clean quit),
  no crash/hang event or dump: most likely the client never got an answer and sat on the stock "Awaiting connection" screen (black
  with one small line of text, endless retries, reproduced offscreen). The same mod with its own menus, pure, without our
  `zz_cod2online.iwd` on the server, joins fine with 0.1.6 at 640x480 and 3440x1440 (offscreen test with the owner's
  downloaded iwds and a local dedicated server). Why that server ignored the client (server down/restarting, ban, its
  firewall) cannot be seen from the client; the next occurrence is now in the logs.
* Logs to collect (all in `%USERPROFILE%\Documents\My Games\CoD2-Online`): `cod2online.log` (`connect:`, `engine error:`,
  `watchdog:` lines), `main\console_mp.log` (engine console, `logfile 2` = flushed per line, prepended to the command
  line so a `+set logfile` from the user/launcher wins), `main\console_mp.prev.log` (previous session).
* `COD2ONLINE_DEBUG=1`: "still connecting" status every 5 s, watchdog samples every 5 s during a stall.
* Test: `tests\run_background_test.ps1 -Mode connect`.

## Main-thread profiler (fix 29)

* Set `COD2O_PROFILE=1` in the game's environment. Without it there is no thread and no log line.
* A sampler thread starts at the beginning of the mod's start-up (WinMain), reads the main thread's instruction pointer
  every 20 ms and writes three lines to `cod2online.log` every 10 s, top 8 each:
  * `profile: 10 s, <N> samples: <module>+0x<RVA> x<count> (<pct>%), ...`: addresses in the last 10 s.
  * `profile total: <S> s, <N> samples: ...`: addresses since the start.
  * `profile modules: 10 s: <module> <pct>%, ...; total: <module> <pct>%, ...`: all addresses added up per module.
* Flat profile, no callers. A thread inside a system call shows the 32-bit address the call was made from, normally in
  `ntdll.dll`, so waiting, file I/O and 64-bit driver code all end up there. Code outside any module is a bare `0x`
  address (module `?`).
* The last, incomplete window before the game exits is not logged.
* `COD2O_PROFILE_MS=<1..1000>` (only with `COD2O_PROFILE=1`): sample every N ms instead of 20 (the log lines stay
  per 10 s); the start line then reads `profile: sampler started, main thread tid <tid> (interval <N> ms,
  COD2O_PROFILE_MS)`. An invalid value logs `profile: COD2O_PROFILE_MS ignored (1..1000 ms), sampling every 20 ms`.
* `COD2O_PROFILE_DUMP=1` (only with `COD2O_PROFILE=1`): also writes every sample to
  `<home>\profile\profile-<tag>.csv` (tag = `COD2O_BENCH_TAG`, else the local start time) for an offline,
  function-level analysis. Lines: `# ...` header (version, mod version, interval, start time, main thread, stack
  range); `m,<base>,<size>,<module>` the loaded modules (again whenever the list changes);
  `f,<t_ms>,<x87 control word>,<mxcsr>` the main thread's FPU control words (first sample, then on change; 007F =
  24-bit x87 precision); `s,<t_ms>,<client state>,<eip>[,<ret>...]` one sample with up to 12 stack values that look
  like return addresses (inside a module, right after a call instruction; innermost first; may contain a stale
  value). Written in blocks (at least once a second) and at exit; log: `profile dump: writing every sample to
  <file> (...)` once and `profile dump: <n> samples written (<file>)` per 10 s window. The main thread is only
  suspended for the register read and one copy of up to 2 KB of its stack; everything else runs after the resume.
* Test: `tests\run_background_test.ps1 -Mode profile`.

## Test hook: auto-start into gameplay (`COD2O_TESTMENU=1`, fix 32)

* Set `COD2O_TESTMENU=1` in the game's environment (the launcher passes it on, like `COD2O_PROFILE`) and start with
  `+map <map>`: the client joins the allies, takes the sniper rifle and spawns, without key, mouse or focus. Without the
  variable (or with any other value) nothing is installed and nothing is logged.
* The screen a multiplayer match opens with is the script menu `serverinfo_<gametype>` (`serverinfo_dm`:
  `ui_mp/scriptmenus/serverinfo_dm.menu`), not `ui/pregame.menu`. The stock scripts (`maps/mp/gametypes/_menus.gsc`)
  go on with every response the client sends:

  | Open menu | Response | Then |
  |---|---|---|
  | `serverinfo_*` | `close` | team menu |
  | `team_*` | `allies` | weapon menu |
  | `weapon_british` / `_american` / `_russian` / `_german` | `enfield_scope_mp` / `springfield_mp` / `mosin_nagant_sniper_mp` / `kar98k_sniper_mp` | spawn |

* The response is the engine's own client command `openScriptMenu <menu> <response>` (handler exe `0x410920`), the same
  path as a click on a `scriptMenuResponse` item. A menu is answered once it has been open for 0.3 s (the handler
  ignores the command before the menu was painted) and again every 2 s while it stays open; after 10 tries the hook
  logs an error and stops. One second without a join menu after the weapon choice counts as spawned; then it is done.
* Log: `testmenu: enabled (COD2O_TESTMENU=1)`, `testmenu: server menu 'serverinfo_dm' answered (close)`,
  `testmenu: team menu answered (allies)`, `testmenu: weapon menu 'weapon_british' answered (enfield_scope_mp)`,
  `testmenu: in game (spawned)`. The `framepacing:` (`cod2o_fpslog`) and `profile:` (`COD2O_PROFILE=1`) lines after the
  last one are about real gameplay. The spawn point is random, so compare several runs.
* Do not combine it with `+wait N` or `+exec` of a cfg with `wait`: they hold the command buffer the responses go
  through, so the menus stay open until the cfg has finished.
* Windows, retail exe, offscreen, `mp_toujane` (2026-12-21): spawned 2 s after joining, each menu answered once,
  screenshot shows the 3D world, HUD and Scoped Lee-Enfield. Not run on a Mac yet; the same five lines are expected there.
* Test: `tests\run_background_test.ps1 -Mode fpslog` (screenshot `<TestRoot>\home-testmenu\testmenu_spawned.bmp`; also
  checks that nothing happens without the variable).

## Wine msvcrt memset redirect (fix 33)

* On the Mac (Wine 11.23 + Rosetta 2, DXVK 1.10.3) the profiler shows the main thread inside Wine's
  `msvcrt.dll!memset` (`msvcrt+0x517D0` / `+0x517DB`). The callers in `d3d9.dll` resolved with the DXVK 1.10.3
  symbol table: `+0x6E1AA` `DxvkBuffer::allocBuffer()` (`std::memset(handle.memory.mapPtr(0), 0, info.size)`
  for a new host-visible buffer), `+0x3E0CE` `D3D9Initializer::InitBuffer()` (host-visible D3D9 buffer slice,
  `InitHostVisibleBuffer` inlined), `+0x1BEFA` `D3D9DeviceEx::LockImage()` (`std::memset(physSlice.mapPtr, 0,
  physSlice.length)`). `d3d9.dll+0xDF8D4` is `sync::RecursiveSpinlock::lock()`: the D3D9 device lock
  (`D3D9Multithread`), i.e. the main thread waiting for the thread that holds it.
* `COD2O_MSVCRT_MEMSET=1`, `2` or `3`: the export entry of the loaded `msvcrt.dll` is patched in memory (5-byte
  jmp) to our own fill: `1` = `rep stosb`/`rep stosd` (`ownMemsetRep`), `2` = plain 4-byte stores
  (`ownMemsetWords`, no SSE, no `rep`), `3` = SSE2 16-byte aligned stores (`ownMemsetSse2`: byte prologue to
  16-byte alignment, `sse2Body` loop with `movdqa`, byte tail; MSVC's x86 `_mm_store_si128` lowers to `movups`,
  so the body is a naked inline-asm function; `msvcrt_memset.cpp` is the only file compiled with `/arch:SSE2`).
  Nothing on disk, DXVK/game untouched. Off by default: without the variable nothing is resolved, patched,
  counted, timed or logged. On the Mac the log line is
  `memset: redirected msvcrt.dll+0x517B0 (was 66 90 55 89 E5) to the mod's own implementation (rep stos,
  COD2O_MSVCRT_MEMSET=1)` (Windows has another `msvcrt.dll`).
* Statistics of the redirected memset (only while `COD2O_MSVCRT_MEMSET` is set): every call through our fill
  adds 1 to the call count, its length to the byte count, the `rdtsc` cycles of the fill itself to the inside
  time (TSC frequency calibrated once against `QueryPerformanceCounter` at install) and its exact size to a
  1024-slot size table (hash with 32 probes per slot; a size that finds no slot is counted as `other`). No
  logging or lock per call, no CRT call in the fill path: two `__rdtsc()` reads and four x86 64-bit CAS
  increments. A timer thread, started when the redirect is installed, writes a line every 10 s as long as at
  least one call happened since the previous line (otherwise it stays quiet, so the elapsed second count can
  skip a multiple of 10):
  `memset: 20 s, 12345 calls, 1532.4 MB zeroed, 8123 ms inside; top: 4352 B x8000, 1048576 B x40, 65536 B x12`
  Fields: seconds since the redirect was installed; cumulative calls; cumulative bytes passed, in MiB
  (`1024*1024` bytes), one decimal; cumulative milliseconds between the two `rdtsc` reads of the fills
  (integer; includes the second read, not the bookkeeping); `top:` the 6 most frequent exact sizes since
  install (count descending, then size ascending) as `<size> B x<count>`; `, other x<count>` is appended only
  when sizes overflowed the table. While calls are inside a fill the line ends with
  `; in progress: <n> call(s) (<size> B at <ptr>, <ms> ms)`: the size, destination pointer (`0x%08lX`) and
  elapsed milliseconds of the most recently started one. The timer also logs when no call finished since the
  last line, so a stuck memset keeps printing its line every 10 s with this suffix (calls unchanged, elapsed and
  in-progress ms growing). The timer thread wakes every 250 ms while running (to watch the in-progress call); the
  statistics line itself still comes every 10 s. The first time the most recently started call has been inside a
  fill for 2 s the timer logs one line `memset: slow call, <size> B at <ptr>, still running after <ms> ms` (once
  per call, so it shows up right away instead of at the next 10 s line). A quiet stretch with no calls and nothing
  in progress logs nothing (the next line's second count is then larger than +10). The values are cumulative, so the rate comes from two
  consecutive lines (delta MB / delta s) and the fill speed from MB zeroed / ms inside. Example from the
  self-test (all three fills; the ms value depends on the machine): `memset: 0 s, 3495 calls, 24.1 MB zeroed,
  1 ms inside; top: 33 B x807, 0 B x39, 1 B x39, 2 B x39, 3 B x39, 4 B x39`.
* Self-test: `self-test: own memset ok (rep stos, 4-byte stores and SSE2 16-byte stores: sizes 0-64 B and odd
  sizes to 384 B, offsets 0-31, all 256 byte values, 4 MB + 37 B)`,
  `self-test: own memset counters ok (3495 calls, 25306224 bytes, top 6 sizes, 0 other; 33 B x807, 4194341 B
  x3)`, a `memset: 0 s, ...` line, a second one ending in `; in progress: 1 call (4352 B at 0x0EA52D00, <ms> ms)`
  (the suffix of a stuck call, from an artificial 5 s old call), `memset: slow call, 4352 B at 0x0EA52D00, still
  running after <ms> ms` (the slow-call line) and `self-test: msvcrt!memset at ... (redirect target for
  COD2O_MSVCRT_MEMSET=1|2|3)`.
  Test: `tests\run_background_test.ps1 -Mode selftest`; `-Mode fpslog` runs a real game with
  `COD2O_MSVCRT_MEMSET=1` (`rep stos`), `2` (`4-byte stores`) and `3` (SSE2, in the `+map mp_toujane` run with
  `COD2O_TESTMENU=1` + `COD2O_PROFILE=1`): each must log the redirect, and the `=3` run must log a `memset:`
  statistics line with calls, MB, ms and top sizes, and reach its first frame / in-game spawn.

## Wine DEP kept on (fix 34)

* Confirmed on the Mac (Wine 11.23, Rosetta 2, DXVK 1.10.3) in the A/B run 30 with mod 0.2.22 (results in
  `result-30.txt`, logs `gamelog-run30-*.txt`): keeping DEP on under Wine is the fix for the slow CoD2 start-up,
  not just a hypothesis.
* Before: run 26 (mod 0.2.21, `COD2O_MSVCRT_MEMSET=3`) spent 229 s inside the redirected memset for 252.9 MB
  (~1 MB/s), with single 108-261 KB calls in progress for many seconds (`work\notes\cod2-mac-perf.md`,
  `work\notes\cod2-mac-memset-progress.md` section 5).
* **Cause** (from the Wine source, confirmed in the game): CoD2's exe and renderer DLL have
  `DllCharacteristics 0x0000` (no `NX_COMPAT`). Wine's loader (`dlls/ntdll/loader.c`, `alloc_module`) calls
  `NtSetInformationProcess(ProcessExecuteFlags, MEM_EXECUTE_OPTION_ENABLE)` for every such module, so the whole
  process runs with DEP off: `dlls/ntdll/unix/virtual.c` adds `PROT_EXEC` to every readable mapping (RW -> W+X).
  Under Rosetta 2 the first write to a fresh W+X page traps through Rosetta's single exception thread, about
  3.5 ms per 4 KiB page (~200x slower). Known upstream reports: athei/wine-build#3, Highball 0.10.5,
  LuidgiAlt/crossover-rosetta-patches, kyrios/aoe2-mac-softfault.
* The standalone probe did not show it (runs 28/29 in `work\notes\cod2-mac-perf.md`): `memsetprobe.exe` and
  `memsetprobe-nonx.exe` (no `NX_COMPAT`, like `CoD2MP_s_retail.exe`) started with `ProcessExecuteFlags 0x2`
  (DEP off), but Wine kept the probe's pages plain RW (Protect 0x4), so their first pass ran at 6.4-6.5 GB/s,
  fast like on Windows. In the game with DEP off the pages are W+X and the Rosetta fault path is slow.
* **Run 30 A/B** (mod 0.2.22, TwoFly 0.4.22, `+map mp_toujane`, `+set r_swapInterval 0`, `COD2O_PROFILE=1`,
  `COD2O_MSVCRT_MEMSET=3`, alternating A/B):

  | | arm A: DEP kept on (default) | arm B: DEP stays off (`COD2O_DEP_KEEP=0`) |
  |---|---|---|
  | `dep:` log line | `dep: kept on under Wine (ProcessExecuteFlags 0x2 -> 0x9: no-exec permanent); status 0x00000000` | `dep: skipped (COD2O_DEP_KEEP=0); DEP stays off under Wine` |
  | first frame after mod load | 3.4-3.6 s | 49.1-53.2 s |
  | map loaded (primed) | 6.96-7.15 s | 87.5 s (B1: not reached, no spawn in 420 s) |
  | spawned | 20 s | 210 s (B2); none in 420 s (B1) |
  | memset inside | 41-43 ms for 223.2 MB (~5 GB/s, platform speed) | 52.9-127.5 s for 61.0-252.4 MB (~2 MB/s) |
  | slow-call lines | none | 116 B still running after 2067 ms (in progress 24+ s at `0x0FBB51B8`), 256 B at `0x14CF0000`, 8 MB |
  | profile / top module | flat, everything < 3.5% | 56-86% in memset (B1 `msvcrt+0x4B651` 86.5%, B2 `mss32+0x1EBE1` 56.0%) |
  | start-up guard restarts | 0 | 1 (B1) |
  | in-game fps (30 s) | 150.5 (A1) / 106.3 (A2) | 105.6 (B2) |

  Start-up went from ~200 s to ~20 s (first frame 3.4 s, map loaded 7 s). In-game fps is scene-dependent (A1/A2
  differ); the load times are the hard evidence.
* `src/mod/wine_dep.cpp`: Wine only (gated on `wine_get_version` in ntdll), right after
  `wine: running under Wine ...` in `modInit` and idempotently at the start of `hookDirect3DCreate9` and
  `hookCreateDevice`: `NtSetInformationProcess(GetCurrentProcess(), ProcessExecuteFlags (0x22),
  MEM_EXECUTE_OPTION_DISABLE (0x1) | MEM_EXECUTE_OPTION_PERMANENT (0x8), 4)`, resolved with `GetProcAddress` on
  `ntdll.dll` (nothing imported). Wine's `process.c` stores `execute_flags = 0x9` and calls
  `virtual_set_force_exec(FALSE)`: every existing view loses the forced `PROT_EXEC` and new allocations are mapped
  RW. Later loader calls with `ENABLE` for `gfx_d3d_mp_x86_s.dll` (and the game's `mss32_orig.dll`) return
  `STATUS_ACCESS_DENIED` because `PERMANENT` is set, so DEP stays on. Wine's loader still prints its
  `disabling no-exec because of L"..."` warning for those DLLs (the warning comes before the call), but the call
  returns `STATUS_ACCESS_DENIED`.
* Log (one line): `dep: kept on under Wine (ProcessExecuteFlags 0x2 -> 0x9: no-exec permanent); status
  0x00000000` (flags before -> after the call, read with `NtQueryInformationProcess`; 0xFFFFFFFF if that query
  fails); on failure `dep: could not keep DEP on (status 0x...; ProcessExecuteFlags was 0x...)` (the Direct3D
  hooks retry then); with `COD2O_DEP_KEEP=0` `dep: skipped (COD2O_DEP_KEEP=0); DEP stays off under Wine`. On
  Windows nothing is called and no `dep:` line is logged, so Windows behaviour is unchanged.
* `COD2O_DEP_KEEP=0` is a test/diagnostic opt-out: it skips the call, so DEP stays off under Wine and the old,
  slow start-up comes back. Default under Wine: on.
* Self-test: `self-test: DEP keep rule ok (Wine: on by default, off with COD2O_DEP_KEEP=0; Windows: untouched)` and
  `self-test: ntdll!NtSetInformationProcess and ntdll!NtQueryInformationProcess resolve (DEP keep under Wine)`;
  `-Mode selftest` also checks that no `dep:` line appears on Windows, and `-Mode fpslog` repeats that in a real
  game run.
* Risk: code executed from data pages would fault; CoD2 1.3 has no JIT and PunkBuster is disabled by the mod.
  `COD2O_DEP_KEEP=0` restores the old behaviour without a rebuild if that ever shows up.

## TwoFly game settings (fix 35)

* Peter (2026-12-22): which CoD2 settings are optimal on a Mac is decided from TwoFly and never lives only in `My Games`:
  a fresh or other Mac, or a wiped `My Games`, must still play optimally. Resolution is excluded (it changes with the
  display). TwoFly's macOS side (`twofly/macos/TwoFly.sh`) exports `TWOFLY_COD2_SETTINGS` for `CoD2Online.exe`; first set:
  `r_fullscreen=0 com_maxfps=0`.
* Contract: space-separated `dvar=value` pairs, values contain no spaces. The launcher (`launcher\twoflysettings.h`,
  `launcher.cpp`) and the prelauncher (`launcher\prelauncher\common.h`, `prelauncher.cpp`) parse it strictly: names
  `[A-Za-z0-9_]+`, values `[A-Za-z0-9._]+` (no quotes, no `+`, `;` or space), allow-list: `r_fullscreen`, `com_maxfps` and,
  since fix 45, vsync and picture quality (see below).
  The text is never treated as a command line: only these validated tokens become `+set <name> <value>`. Unknown names
  (`unknown setting: <token>`) and malformed pairs (`malformed pair: <token>`) are logged and ignored; a name given twice
  keeps the last value. Without the variable nothing is parsed or logged.
* Launcher: for client starts (not `--sp`, not `+set dedicated 1|2`) it appends `+set <name> <value>` for every accepted
  setting after every other argument (`Quote(exe)`, payload args, `+set fs_cdpath`, the user's arguments, the prelauncher's
  arguments), so they win over the config and over any earlier `+set` (CoD2 runs `+set` commands left to right, last wins).
  That covers both paths: a direct start (TwoFly HOST/JOIN: `CoD2Online.exe +connect ip:port`) and a prelauncher session
  (`CoD2Online.exe ... -> launcher -> game`), also from an older prelauncher that still forces `+set r_fullscreen 1`. Log:
  `twofly settings: r_fullscreen=0 com_maxfps=0 appended to the game command line (after all other arguments)`, then the
  usual `start (lan mode): ... +set r_fullscreen 0 +set com_maxfps 0`.
* Prelauncher: `AppendFullscreenArgs` still adds `+set r_fullscreen 1` for every client start on Windows (fix 24), but not
  when TwoFly sets `r_fullscreen`; `StartSession` appends TwoFly's settings after all other prelauncher arguments of a
  client session (so a new prelauncher also works with an older launcher), and `AppendTwoFlyArgs` adds nothing when the
  arguments already end with the same pairs. The launcher appends them too at the very end unless they are already
  there (fix 36, `twofly::ArgsEndWithSettings`), so they also win over an older launcher's own `+set` and the game
  command line carries them exactly once. Dedicated servers never get them. At start it logs `twofly settings:
  r_fullscreen=0 com_maxfps=0 (set by TwoFly for this start)` plus any ignored pairs.
* SETTINGS tab: with TwoFly's settings active `r_fullscreen` shows `Borderless fullscreen (set by TwoFly on this Mac)` and
  `com_maxfps` `No frame-rate limit (set by TwoFly on this Mac)`; both rows are read-only (text box read-only, APPLY off)
  and a typed value is refused with that reason (`settings: com_maxfps: no frame-rate limit (set by twofly on this mac)`),
  so no value is written that TwoFly would override at start. Other rows work as before.
* On Windows (no `TWOFLY_COD2_SETTINGS`): zero change - same command line, same settings UI, no new log lines.
* Tests: `-Mode prelauncher` (self-test: parsing valid/malformed/unknown/last-wins, no forced `+set r_fullscreen 1`,
  read-only rows and hints, refused values, client-start arguments; a session with the variable logs it and carries
  `+set r_fullscreen 0 +set com_maxfps 0` instead of the forced `+set r_fullscreen 1`; SETTINGS tab
  screenshot + refused save with the variable, another row still saves), `-Mode launcher` (no variable: command line and
  log unchanged; variable: appended after `+set r_fullscreen 1 +connect ...`; dedicated never gets it; malformed pairs and
  unknown names logged and ignored, never passed on).
* Mac verification (coordinator, still open): `TWOFLY_COD2_SETTINGS='r_fullscreen=0 com_maxfps=0' wine CoD2Online.exe ...`
  -> `game window created: <display size> borderless` in `cod2online.log`, `com_maxfps=0` in the `create dvars` line, and
  the launcher log's game command line ending in `+set r_fullscreen 0 +set com_maxfps 0` (once: fix 36).

### Vsync and picture settings (fix 45)

* Why: on the MacBook Air M4 (Mach9 v0.8.1, internal 60 Hz panel) the frames reach the glass on the refresh with
  `r_swapInterval 1` (100% on the grid, no tearing) and at any moment with `r_swapInterval 0` (270 to 330 changes per second
  spread over the refresh, so 4 to 5 tears in every refresh). The stock default is 0. The launcher could not be told.
* Allowed now, next to `r_fullscreen` and `com_maxfps`: `r_swapInterval` (vsync), `r_aaSamples` (multisampling),
  `r_textureMode` and `r_anisotropy` (texture filtering), `r_picmip_manual`, `r_picmip`, `r_picmip_bump`, `r_picmip_spec`
  (texture sizes). Not allowed on purpose: anything about the resolution (it changes with the display) and every dvar that is
  not about the picture. `r_aaAlpha` is left out because Mach9's Direct3D layer has no supersampled alpha test.
* These values win over the config at every start, like the first two. The SETTINGS rows are read-only and say why:
  `Vsync on, no tearing (set by TwoFly on this Mac)`, for the others `Set by TwoFly (r_aaSamples 4)`. A change in the game's
  own options menu lasts until the next start.
* An older launcher logs `twofly settings: ignored unknown setting: ...` (or `malformed pair` for names with a capital) and
  starts the game as before, so a package may already carry the new names.

## Windowed size clamp (fix 36)

* Problem (Peter's MacBook Air M4, internal Retina display, mod 0.2.24 + TwoFly 0.4.24, 2026-12-22): TwoFly exports
  `TWOFLY_COD2_SETTINGS="r_fullscreen=0 com_maxfps=0"`, so the game runs windowed. Wine's desktop/adapter mode is
  1470x956 60 Hz (points), but `config_mp.cfg` still had `r_mode "2560x1664"` from earlier fullscreen sessions on that
  display or the external 3440x1440 monitor. `cod2online.log`: `game window created: 2560x1664 windowed`,
  `d3d: display modes (adapter 0): 14, no trimming needed`, `framepacing: display: adapter mode 1470x956 60 Hz fmt 22;
  desktop 1470x956 60 Hz; ... client 1476x936 ...`, `aspect ratio: 2560x1664 -> 1.5385`. On screen: a normal window with
  a title bar, the 3D image only in the top-left ~58% x 63% rectangle (a mini picture), the rest flat clear colour, the
  HUD (timer, fps) over the whole window. macOS had clamped the window to the desktop while the game kept a 2560x1664
  back buffer. With the external 3440x1440 monitor as the main display it worked (r_mode matched the desktop).
* Fix: `createWindow` (`src/mod/renderer.cpp`) asks the pure rule `planWindowed(reqW, reqH, monW, monH)` for windowed
  starts (`!p->fullscreen`, not the offscreen test mode; the monitor is `GetMonitorInfoA(MonitorFromPoint({p->x,p->y},
  MONITOR_DEFAULTTONEAREST))`):
  - request fits and equals the monitor -> borderless `WS_POPUP` at the monitor origin (as before, fix 8);
  - request fits and is smaller -> normal window with a title bar (as before);
  - request wider or taller than the monitor -> the monitor's size and origin for `p->width`/`p->height`/`p->x`/`p->y`,
    borderless `WS_POPUP` (the existing borderless path). The parms struct is the same one `R_CreateDevice` /
    `R_BuildPresentParms` and `R_SetVidInfo` read afterwards, so the D3D9 back buffer, client area, window, viewport and
    vidConfig aspect all get the display size; the config's `r_mode` is left alone (a bigger monitor next time still
    gets its own mode, every start/vid_restart clamps again if needed).
  Fullscreen is untouched; `mod_testmode` still creates the window offscreen at the requested size and logs
  `game window created: <W>x<H> offscreen at (x, y) (test mode)`.
  On Windows the same rule applies to windowed starts (the prelauncher still forces `+set r_fullscreen 1` for every
  client start, so fullscreen play is unchanged); an `r_customMode` window larger than the monitor is clamped too.
* Logs (Mac, expected after this fix): `game window created: 1470x956 borderless (requested 2560x1664 does not fit the
  display 1470x956)` with `Com_Printf` `Attempting 1470 x 956 borderless window at (0, 0) (requested 2560 x 1664 does not
  fit the display)`; then `framepacing: display: ... window style 0x80000000 exstyle 0x00000000 client 1470x956 rect
  (0,0)-(1470,956)`, `framepacing: device create requested: ... BackBuffer=1470x956 ...` and `aspect ratio: 1470x956 ->
  1.5377 (stock 1.6000, r_aspectRatio 0)`. A windowed request that fits logs `game window created: 960x600 windowed`
  (unchanged).
* TwoFly settings appear exactly once on the game command line: `twofly::ArgsEndWithSettings` in
  `launcher/twoflysettings.h` matches the trailing `+set name value` pairs; the prelauncher appends them to its session
  arguments (`AppendTwoFlyArgs`, also idempotent) and the launcher (`run()` in `launcher.cpp`) skips its own append when
  the command line already ends with them, logging `twofly settings: r_fullscreen=0 com_maxfps=0 already at the end of
  the game arguments (prelauncher); not appended again`. Direct starts and sessions from prelaunchers before 0.3.10
  still get them appended once by the launcher. On the Mac the engine log then shows
  `Com_Init command line: ... +set r_fullscreen 0 +set com_maxfps 0` once.
* Tests: `-Mode selftest` (`self-test: windowed clamp rule ok (fits: normal window unchanged; equals display: borderless;
  larger: display size borderless)`; pure cases: 2560x1664 on 1470x956 -> 1470x956 clamped, 1470x956 equal -> borderless,
  960x600 and 1280x800 -> normal window, 1280x1200 -> clamped, 2560x1440 on 3440x1440 -> normal window, 3440x1440 equal
  -> borderless, 0x0 monitor -> unchanged), `-Mode launcher` (prelauncher-style args ending in the settings: the dummy
  game's command line carries each pair once and the log says `... already at the end of the game arguments
  (prelauncher); not appended again`; direct start still appends once), `-Mode prelauncher` (self-test: argument tail
  detection and a second `AppendTwoFlyArgs` adds nothing; session args carry the pairs exactly once), `-Mode fpslog`
  (test mode line unchanged). `-Mode widescreen` is covered by the same code path but not rerun here (it needs the
  Steam install and testmode offscreen windows; the testmode branch is untouched).
* Not verified on real hardware: the visible result on the Mac can only be confirmed by Peter's next start under TwoFly
  (expected: borderless 1470x956 fullscreen window, picture and HUD filling the whole screen). Background tests run the
  game only in the offscreen test mode (which keeps the requested size by design), so the real windowed clamp path is
  covered by the pure self-test case and the code path, not by a Windows run with a visible window.

## SSE culling under Wine (fix 38)

* Why: on a Mac the game's main thread is the bottleneck (one core at ~100%, the rest idle) and it runs CoD2's own
  32-bit code through Rosetta 2. Rosetta translates integer and SSE instructions to native ARM code, but x87
  floating point is emulated and costs many times more. CoD2 is built with MSVC 7.1 and uses x87 for all float
  math (exe: 45875 x87 vs 327 SSE instructions; gfx DLL: 22619 vs 659). A per-sample profile of the Toujane bench
  on Windows (`COD2O_PROFILE_DUMP=1`), weighted with the x87 share of each function, and the Mac profiles point at
  the same functions; the renderer's culling tests are the hottest renderer code there.
* What: five functions in `gfx_d3d_mp_x86_s.dll` are replaced through a 5-byte `jmp` at their entry (the
  originals stay callable through trampolines):
  * `0x6300` and `0x64B0`: an AABB (6 floats) against the view-frustum planes (p-vertex picked per axis by the
    plane's byte offsets, `dot <= 0` = outside) and then against the occluder/portal plane sets; they update the
    per-plane marker byte (0xFF, or the level for planes the box is fully behind) exactly like the original.
  * `0x65C0`: the n-vertex test (`dot >= 0` -> the children skip that plane) plus the occluder-set level check.
  * `0x7E10`: all points of a polygon behind one of the planes -> culled.
  * `0x27930`: an AABB against the 5 shadow-volume planes.
* Same results: the C++ versions do the same single-precision multiplies and adds in the same order and the same
  compares (NaN included) as the x87 code. The main thread's x87 control word is 0x007F (24-bit precision) on
  Windows from start-up (profile dump `f,` lines); at 24-bit precision an x87 add/multiply of floats rounds exactly
  like the SSE instruction. Render-only: these functions only decide what is drawn; no game logic, movement,
  prediction or server code uses them.
* Default: on under Wine (`ntdll!wine_get_version` present), off on Windows (Windows behaviour unchanged).
  `COD2O_SSECULL=0` = off (A/B baseline, opt-out), `COD2O_SSECULL=1` = on (also on Windows).
  `COD2O_SSECULL_VERIFY=1` (tests; implies on): every call also runs the original x87 function on the same input
  (with the plane arrays saved and restored) and compares the result and every marker byte; the game keeps the
  original's result. Log every 10 s: `ssecull verify: <calls> calls (0x6300 <n>, 0x64B0 <n>, 0x65C0 <n>, 0x7E10
  <n>, 0x27930 <n>), <n> differ`; the first 10 differences each get an error line.
* Safety: before patching, the five entry sequences and seven loop-body byte sequences must match the 1.3 DLL;
  otherwise nothing is changed and `ssecull: <n> code site(s) of gfx_d3d_mp_x86_s.dll differ, culling left
  unchanged` is logged.
* Log: `ssecull: on (5 culling functions use SSE instead of x87; Wine default)` (or `COD2O_SSECULL=1` /
  `COD2O_SSECULL_VERIFY=1`), `ssecull: off (Windows default, COD2O_SSECULL=1 turns it on; the renderer's culling
  tests stay x87)`, `ssecull: off (COD2O_SSECULL=0; ...)`.
* Measured on Windows (RTX 4070 PC, offscreen Toujane bench, `COD2O_PROFILE_MS=2`, `COD2O_PROFILE_DUMP=1`): the
  five functions take 3.9% (1920x1080) to 9.1% (3440x1440) of the busy main-thread samples with x87; with
  `COD2O_SSECULL=1` they are gone from the profile and the SSE code takes about 0.6x their native time. In-game
  verify runs at 1920x1080, 2560x1080 and 3440x1440: about 100 million calls per run, 0 differ. Back-buffer
  screenshots x87 vs SSE differ in the same range as two x87 runs or two SSE runs among themselves (0.05-6.4% vs
  0.1-5.5% of the pixels by more than 32 levels at 1920x1080; the bench is time-based, not frame-exact). Frame
  rates on Windows: within run-to-run noise (x87 is native there).
* Expected on a Mac: the Windows profile weighted with the x87 cost predicts these functions at 10-16% of the
  main thread under Rosetta, so up to about 10-18% more frames per second when the main thread is the limit.
  A/B: the same bench twice with `COD2O_SSECULL=0` and without it (plus `COD2O_PROFILE=1`): compare `bench:
  summary` (avg fps, frames over 10 ms) and the `gfx_d3d_mp_x86_s.dll` share in `profile modules:`; one run with
  `COD2O_SSECULL_VERIFY=1` must log `0 differ`, and a `COD2O_PROFILE_DUMP=1` run shows the x87 control word
  under Wine (`f,` lines; 007F expected).
* Test: `tests\run_background_test.ps1 -Mode selftest` (rule; equivalence of the five SSE functions with the
  original x87 code, the DLL mapped without running it, 20000 cases incl. exact-zero and few-ulp dots) and
  `-Mode fpslog` (verify in a real match, 0 differ; off by default on Windows).

## SSE FX curves under Wine (fix 39)

* Why: after fix 38 the Mac main thread is still saturated and still spends much of its time in emulated x87 code.
  The next hottest x87 functions in the Windows per-sample profile of the Toujane bench (`COD2O_PROFILE_DUMP=1`,
  3440x1440, 2 ms) are four small helpers of the FX system (smoke, dust, muzzle flashes, impacts): together 3.3-4.0%
  of the busy main-thread samples, 38-100% of them at x87 instructions. Weighted with the x87 cost under Rosetta (the
  model of fix 38: an x87 sample counts 37x, other code 1.3x) that is 14.5-15.0% of the Mac main thread.
* What: the four functions of `CoD2MP_s.exe` 1.3 (the same code in the Steam and the retail exe) are replaced through a
  5-byte `jmp` at their entry (the originals stay callable through trampolines):
  * `0x493750` (18 call sites): key search in an FX curve (`esi` = iterator `{curve, index, scale}`, curve =
    `{int dim; int keyCount; float keys[]}` with `dim + 1` floats per key): index := 0 when `t < key[index].time`, then
    index + 1 while `t > key[index + 1].time`.
  * `0x4937F0` (6 call sites): a vec3 curve at `t` (`eax` = iterator, `edi` = out):
    `frac = (t - k0.time) / (k1.time - k0.time)`, `out[i] = (k1.v[i] - k0.v[i]) * frac + k0.v[i]`.
  * `0x4938C0` (15 call sites): two scalar curves at `t` blended with `w` (`edi`, `ebx` = iterators, result in `st0`):
    per curve `((k1.v - k0.v) * (t - k0.time)) / (k1.time - k0.time) + k0.v`, result
    `((b - a) * w + a) * scale` (`a` stored as a float like the original).
  * `0x42A690` (4 call sites): a vector times a 3x3 matrix (`eax` = matrix, `ecx` = out, vector on the stack), with the
    original's sum order (`out0 = (v1*m3 + v2*m6) + v0*m0`, ...).
  The verify run of the bench at 1920x1080 counts about 11 000 calls per frame (7 400 of them key searches).
* Same results: the SSE versions do the same single-precision operations in the same order and the same compares,
  index updates and stores. The main thread runs x87 at 24-bit precision, round to nearest (control word 0x007F, set
  by Direct3D 9 at device creation; DXVK's d3d9 does the same); at 24-bit precision an x87 add/subtract/multiply/divide of floats rounds
  exactly like the SSE instruction as long as the result stays a finite float above FLT_MIN (x87 registers keep a
  15-bit exponent). Each SSE version therefore checks its intermediate results (multiply/divide: finite and above
  FLT_MIN or an exact zero; add/subtract: finite) or, for the matrix, its 12 inputs, and hands the call to the original
  x87 code when a check fails: identical results for every input, NaN, infinities and denormals included. The key
  search only compares (a NaN compares false in both). A guard reads the x87 control word and MXCSR every 64th call
  (24-bit precision, round to nearest, exceptions masked; no FTZ/DAZ): otherwise every later call runs the x87 code
  and `ssefx: x87 control word 0x.... / MXCSR 0x........ at an FX call (...); the FX functions use the original x87
  code from now on` is logged. The x87/SSE exception status flags are not reproduced (no game code reads them).
* Client only: every call site is inside the FX system (0x493000-0x4A3000), and the FX system is only entered from
  cgame code (CG_EntityEvent, CG_PlayFx, smoke grenade playback, `fxTest` and the other cgame callers) and through the
  callback the renderer gets at renderer init. The server touches the FX system only to register/free effects (map load, shutdown), which
  does not reach these functions. A listen or dedicated server never calls them; nothing here can change game state.
* Default: on under Wine (`ntdll!wine_get_version` present), off on Windows (Windows behaviour unchanged).
  `COD2O_SSEFX=0` = off (A/B baseline, opt-out), `COD2O_SSEFX=1` = on (also on Windows).
  `COD2O_SSEFX_VERIFY=1` (tests; implies on): every call also runs the original x87 function on the same input (the
  iterator indexes and the output saved and restored) and compares indexes, outputs and the 80-bit `st0` result; the
  game keeps the original's result. Log every 10 s: `ssefx verify: <calls> calls (0x493750 <n>, 0x4937F0 <n>,
  0x4938C0 <n>, 0x42A690 <n>), <n> differ, <n> x87 fallbacks, <n> at another x87 control word/MXCSR, <n> off the main
  thread`; the first 10 differences each get an error line.
* Safety: all 399 bytes of the four functions must match the 1.3 exe before anything is patched; otherwise
  `ssefx: <n> of the 4 FX functions differ from the CoD2MP_s 1.3 code, FX left unchanged` is logged.
* Log: `ssefx: on (4 FX curve/transform functions use SSE instead of x87; Wine default)` (or `COD2O_SSEFX=1` /
  `COD2O_SSEFX_VERIFY=1`), `ssefx: off (Windows default, COD2O_SSEFX=1 turns it on; the FX curve and transform
  functions stay x87)`, `ssefx: off (COD2O_SSEFX=0; ...)`.
* Measured on Windows (RTX 4070 PC, offscreen Toujane bench): verify runs with 0 differences, 0 x87 fallbacks, every
  call at control word 0x007F / MXCSR 0x1F80 and on the main thread: 261 million calls (bench, 1920x1080, together
  with `COD2O_SSECULL_VERIFY=1`: 114 million culling calls, 0 differ), 811 million calls (bench, 3440x1440, a smoke
  grenade effect started every second in front of the player with the stock `fxTest` command), 263 million calls
  (standing in the smoke, 1920x1080). Profile A/B, two pairs at 3440x1440 (`COD2O_PROFILE_MS=2`,
  `COD2O_PROFILE_DUMP=1`): the four functions go from 3.3-4.0% of the busy samples to 0.00-0.02% (the jmp); the SSE
  code takes 4.4-5.3% on Windows, about 1.3x the native x87 time (the range checks; x87 is native there, so it stays
  off on Windows). Bench fps unchanged within noise (A 564.5 / 549.0, B 563.8 / 549.5).
* Expected on a Mac: the same profiles weighted with the x87 cost predict the main-thread time per frame at 0.85-0.87x
  (the FX part from about 15% to 1.5%), so up to about 15% more frames per second when the main thread is the limit;
  with fix 38 together 0.78x (about +28%). A/B: the same bench alternating A (`COD2O_SSEFX=0 COD2O_SSECULL=0`) and B
  (defaults), three pairs (docs/BENCH.md); `COD2O_SSEFX=0` alone isolates the FX part. One run with
  `COD2O_SSEFX_VERIFY=1` must log `0 differ` and no `ssefx: x87 control word` error.
* Not ported: `0x4951D0` (0.1-0.25% predicted: little x87 of its own, its cost is in the four functions above) and
  `0x495D80` (1.2-2.2%: three `_ftol` calls for the colour bytes, little gain for its size); with the other FX
  functions that keep x87 code (`0x495B50`, `0x4953A0`, `0x494F20`, `0x495ED0`: 0.1-2.6% each) they are candidates for
  a follow-up once the Mac A/B confirms the model.
* Test: `tests\run_background_test.ps1 -Mode selftest` (rule; all code bytes; equivalence of the original x87
  functions called in place with the SSE versions through their entry thunks on 80000 random and edge cases at 24-bit
  precision: indexes, outputs, 80-bit `st0`, registers and x87 stack depth identical, NaN/inf/denormal/overflow cases
  go to the x87 code; sensitivity at 53/64-bit precision; mutation test: 9 deliberate porting mistakes must each make
  cases differ; the guard; the verify mode) and `-Mode fpslog` (verify in a real match with smoke grenade effects on
  screen, 0 differ; off by default on Windows).

## TwoFly on macOS: always the display size (fix 40)

* Problem (Peter's MacBook, 2026-12-22 18:01, TwoFly 0.4.24, mod 0.2.27, internal Retina panel only, Wine desktop
  1470x956 60 Hz): `game window created: 960x600 windowed`, `framepacing: display: adapter mode 1470x956 60 Hz fmt 22;
  desktop 1470x956 60 Hz; window style 0x04C80000 ... client 960x600`, `aspect ratio: 960x600 -> 1.6000`; Peter played
  in a small window with a title bar. `config_mp.cfg`: `seta r_mode "3440x1440"` (his ultrawide, unplugged);
  `r_fullscreen 0` came from TwoFly (`TWOFLY_COD2_SETTINGS="r_fullscreen=0 com_maxfps=0"`).
* Cause: the config creates `r_mode` as a string dvar before the renderer starts; `R_EnumDisplayModes` (gfx+0x12430)
  registers `r_mode` as an enum of the current display's modes (sorted by width, then height), and the stock dvar code
  replaces a value that is not in the list with the enum's default, the first mode >= 640x480. `createWindow` only ever
  saw that small request; it fits the display, so fix 36 (clamp only when the request is larger) kept a normal window.
  Confirmed on Windows (1920x1080 desktop, retail exe, `-Mode twoflymac`): config `r_mode "3440x1440"` ->
  `resolution: r_mode "3440x1440" from the config is not a mode of this display (17 modes, 640x480 .. 1920x1080); the
  engine fell back to 640x480`, window 640x480; after quitting, the stock engine had written `seta r_mode "640x480"`
  into `config_mp.cfg` (the ultrawide mode lost). On the Mac the same line will name the panel's fallback (960x600 in
  Peter's log).
* Fix (only when started by TwoFly on macOS):
  - Signal `TWOFLY_MAC=1`: `twofly/macos/TwoFly.sh` exports it for the Wine process; prelauncher (`SessionEnv`) and
    launcher (`ChildEnvironment`) pass their environment on, so the game process sees it (tests below). Chosen over
    "TwoFly's settings say `r_fullscreen 0`": it says where the game runs, and `r_fullscreen 0` alone can also be a
    Windows player's own choice. `TWOFLY_MAC` is never set on Windows (TwoFly's Windows side does not export it).
  - `planWindowed(reqW, reqH, monW, monH, displaySize)` (`src/mod/renderer.cpp`, pure): with `displaySize` (TWOFLY_MAC
    and `r_fullscreen 0`) always the monitor's size, borderless, at the monitor origin; `createWindow` applies it to the
    parms `R_CreateDevice` / `R_SetVidInfo` read, so back buffer = client = window = display, viewport and aspect follow.
    Fullscreen (`r_fullscreen 1`) is untouched. Without `TWOFLY_MAC` the fix-36 rule is unchanged.
  - Video menu: `showDisplayModeInRmode` (`src/mod/widescreen.cpp`, right before `R_SetWndParms`) puts `r_mode` on the
    display mode for the session (when it is in the mode list), so the menu shows what is played.
  - Config: the player's `r_mode` from the config is captured before the renderer re-registers it; the config writer's
    value call (`Dvar_WriteVariables`, call site 0x0043A418 -> 0x00435FC0) is hooked and writes that value while
    `r_mode` still holds the shown display mode (a mode picked in the menu is written as usual). Installed only with
    `TWOFLY_MAC=1`; the self-test checks the site on every run.
  - Offscreen test mode: the decision is logged (`window plan (test mode): ...`); for `TWOFLY_MAC` only, the offscreen
    window gets the display size too.
* Logs (Mac, expected): `twofly: started by TwoFly on macOS (TWOFLY_MAC=1): a windowed game fills the current display,
  borderless, ...`, `resolution: r_mode from the config: 3440x1440`, `resolution: r_mode "3440x1440" from the config is
  not a mode of this display (N modes, ... .. ...); the engine fell back to 960x600`, `resolution: TwoFly on macOS: r_mode
  shows the display mode 1470x956 for this session (was 960x600); config_mp.cfg keeps r_mode "3440x1440"`,
  `game window created: 1470x956 borderless (TwoFly on macOS: display size, configured 3440x1440)`, `aspect ratio:
  1470x956 -> 1.5377 (...)`, at quit `resolution: config_mp.cfg keeps r_mode "3440x1440" (this TwoFly-on-macOS session
  plays at 1470x956)`.
* Tests (Windows, 2026-12-22): `-Mode selftest` `self-test: TwoFly-on-macOS window rule ok (configured mode larger,
  smaller, not in the display's list (engine fallback 960x600), equal, external ultrawide: always the display size,
  borderless; without TWOFLY_MAC the fix-36 rule)` + the fix-36 cases unchanged; `-Mode twoflymac` (new, retail exe,
  offscreen, 1920x1080 desktop) 14/14: with `TWOFLY_MAC=1` and config `r_mode "3440x1440"` -> `window plan (test mode):
  1920x1080 borderless (TwoFly on macOS: display size, configured 3440x1440)`, `aspect ratio: 1920x1080 -> 1.7778`,
  `cod2o_widescreen: 1920x1080`, config after quit still `seta r_mode "3440x1440"`; config `r_mode "640x480"` (a smaller
  mode) -> 1920x1080 borderless, config keeps `640x480`; without `TWOFLY_MAC` -> `640x480 windowed` (the fix-36 rule) and
  the engine's own fallback write; `-Mode launcher`: the stand-in game logs `env TWOFLY_MAC=1` behind the launcher
  (with TwoFly's settings on its command line) and `<unset>` without it; `-Mode prelauncher`: `env TWOFLY_MAC=1` behind
  a prelauncher session.
* Not verified on real hardware: the visible window on the Mac (Peter's next TwoFly start, external monitor unplugged
  and plugged in).

## recordstart in the own match, results on screen, exact start pose (fix 41)

* Problem 1 (Peter, Mac, 2026-12-22 18:02, mod 0.2.27): `recordstart` in his own empty Toujane match ->
  `recordstart: client state 8, server running 1, local 1, map mp_toujane, own record server 0, other players 0 ->
  refused: in a match that is not the record server` and `recordstart: only from the main menu or on your own record
  server (leave the match first)` - in the console only. He stayed standing, played, typed `recordstop` (`no recording
  running`, console only) and believed he had recorded.
* Problem 2 (his recording from the main menu, 18:17): `bench: fixed start check ok: vieworg (993.2 1630.2 216.0) near
  target (921 1646 216)` - the player could move during the 3 s check window between `setviewpos` (18:17:15.99) and
  `Recording` (18:17:19.03), but the `.rec` header said `start 921.00 1646.00 216.00 ...`: a replay started 72 units away
  from where the recording really started.
* Fix (`src/mod/bench.cpp`):
  - `decideRecordStart` (pure, self-test): busy -> refused; main menu -> start the record server (main menu while a
    server is still starting -> refused); someone else's server -> refused; own listen server with other human players
    (or unknown) -> refused; own listen server still loading -> refused; own record server -> back to the fixed start;
    **own listen server with nobody else, any map, any gametype -> restart it as the record server** (Peter's state).
    The restart is the main-menu path over the running server (`g_gametype` tdm for the start, `devmap mp_toujane`,
    `testmenu` answers the join menus, fixed start); `ownServerTick` only counts the record server as up after a new
    `sv_serverid` or after the client left the old map (the old match is also on mp_toujane with `sv_running` 1).
    A Steam lobby of the old match is left as soon as recordstart takes over (`steam.cpp` `hostTick`:
    `privateRecordServer()` is true from the restart on; existing code, not exercised by the tests, which run
    without Steam).
  - On screen: `tell()` prints the console/log line and calls the engine's own centre line on the client,
    `CG_BoldGameMessage` (0x004BF770, text in `ecx`; where the `iprintlnbold` server command ends up,
    `CG_ServerCommand` 0x004D1C90), so it also works on someone else's server; only in a map (its dvar pointers
    `[0x0166BB28]` / `[0x005E1330]` set; in the main menu the console line is all there is). Logged as
    `bench: on screen: <text>`. Texts: `Recording <name> - type recordstop to finish`, `Saved <name> (N s, N frames)`,
    `recordstart refused: you are on someone else's server` / `... other players are on your server` / `... the server
    is still starting` / `... already recording <name> - type recordstop first` / `... <name> is about to start`,
    `recordstart: restarting as your Toujane record server for <name> ...`, `recordstart: back to the start for <name>
    ...`, `Get ready - recording <name> starts in a moment` (at the teleport: why the player cannot move yet),
    `recordstart: cancelled - <why>`, `recordstop: no recording running`, `recordstop: <name> cancelled`. The
    server-side `SV_SendServerCommand` path (own server only) is gone.
  - Held still: from `sendFixedStart` until the run starts (`ST_SETTLE`; the settle before replay loop 2+),
    `onUserCmd` drops movement, buttons (fire, ADS, jump, crouch, prone) and turning from the `CL_CreateCmd` output
    (`holdCmd`, pure) and holds the usercmd angles and `cl.viewangles` at the hold angles; the input hook is now on for
    every bench mode. `COD2O_BENCH_TEST_SETTLE_INPUT=1` (tests only) feeds walking, firing and turning into those
    usercmds.
  - `.rec` version 3: `startpose <x y z> <pitch yaw roll> <d0 d1 d2>` = the server origin (feet), view angles and
    `ps.delta_angles` read right before the first recorded usercmd (`bench: recording start pose: ...` in the log). The
    `start` line keeps the nominal fixed start; versions 1 and 2 still load and replay from the nominal fixed start.
  - Replay of a version 3 recording: the fixed start uses the recorded pose (`targetFromRecording`, pure):
    `setviewpos <x> <y> <z + ps.viewheight> <yaw>` (`Cmd_SetViewpos_f` 0x00503730 subtracts `ps.viewheight`, float at
    `gclient+0xF8`; `TeleportPlayer` 0x0051BAF0 adds 1 unit, the player then stands where the recording began) and the
    usercmd held at `ANGLE2SHORT(0, yaw, 0) - recorded delta_angles`, so the replay gets the recording's
    `delta_angles` and every recorded usercmd angle means the same view. Each loop logs `bench: replay loop N start
    pose: ... -> the recording's start pose` (origin within 0.5 units, yaw within 0.05 deg, same `delta_angles`).
  - Engine sites: +`CG_BoldGameMessage` prologue, +`setviewpos z - ps.viewheight`, -`SV_SendServerCommand` (17 sites).
* Tests (Windows, retail exe, offscreen, background, 2026-12-22, final build of the branch):
  - `-Mode selftest` 33/33: `recordstart rules ok (... own match with nobody else, any map (Peter's Toujane match:
    client 8, server 1, local 1, own record server 0, other players 0) -> restart as the record server; ...)`,
    `bench record format ok (...; version 3: start pose + delta_angles)` (a version 2 header has no start pose),
    `bench fixed start hold ok (movement, buttons and turning dropped, weapon kept; version 3 replay target ...)`,
    `bench engine sites ok (17 sites ...)`.
  - `-Mode recordstart` 55/55. From the main menu (`+recordstart wintest`, with `COD2O_BENCH_TEST_SETTLE_INPUT=1`:
    walking, firing and turning fed into every held usercmd): `bench: recording start pose: server origin (921.00
    1646.00 156.12) view pitch 0.00 yaw 0.00 roll 0.00, delta_angles 0 0 0; 0.00 units from the fixed start (921
    1646); player input held back during the fixed start: 245 usercmd(s)`; on screen `Get ready - recording wintest
    starts in a moment`, then `Recording wintest - type recordstop to finish`; `Saved wintest (7 s, 432 frames)`;
    `wintest.rec` version 3 with `startpose 921.00 1646.00 156.12 0.00 0.00 0.00 0 0 0`; on the record server again
    `recordstart: back to the start for wintest-2 ...` (on screen), `Saved wintest-2`; `recordstop` without a
    recording -> `recordstop: no recording running` on screen. Replay of `wintest` twice (`+map mp_toujane`, 125 fps):
    `replay loop 1 start pose: ... 0.09 units, yaw 0.00 deg off -> the recording's start pose`, loop 2 0.09 units,
    end pose 0.1 units. A copy of `wintest.rec` moved to where Peter's recording really began (`startpose 993.20
    1630.20 156.00 0.00 12.50 0.00 0 2275 0`) -> `setviewpos 993.20 1630.20 216.00 yaw 12.50 = the recording's start
    pose`, `replay loop 1 start pose: server origin (993.20 1630.20 156.16) view yaw 12.50 ..., delta_angles 0 2275
    0; ...: 0.16 units, yaw 0.00 deg off -> the recording's start pose`, end pose 0.0 units from the moved end. A
    version 2 copy (no `startpose`) -> `replay starts from the fixed start (version 2 recording: no start pose)`,
    `setviewpos 921 1646 216 yaw 0`, end pose 0.2 units. Peter's situation (`+map mp_toujane`, `g_gametype dm`,
    spawned through the join menus, then `recordstart wintest3` by rcon): `client state 8, server running 1, local 1,
    map mp_toujane, own record server 0, other players 0 -> restart as the own record server (own listen server,
    nobody else on it)`, on screen `recordstart: restarting as your Toujane record server for wintest3 ...`, `own
    record server is up (devmap mp_toujane, g_gametype tdm, sv_cheats 1, not advertised; restarted over the
    player's own match)`, `sv_serverid 16 -> 32, client left the old map 1`, `g_gametype restored to dm`, recording
    start 0.00 units from the fixed start (246 usercmds with input dropped), `Get ready` and `Recording wintest3`
    on screen, a second `recordstart` -> on screen `recordstart refused: already recording wintest3 - type
    recordstop first`, `Saved wintest3 (11 s, 659 frames)` on screen, `wintest3.rec` version 3. The back-buffer
    screenshots of the test show the centre lines.
  - `-Mode bench` 84/84: the scripted run's `rec1.rec` is version 3 (`startpose`, 0 usercmds dropped: no input
    during the settle); both replays (unlimited and 125 fps) start on its start pose; end pose 30.4 / 6.2 units
    (the frame-step effect documented in `docs\BENCH.md`, as before).
  - `-Mode twoflymac` 14/14, `-Mode launcher` 89 (1 skip: no second volume), `-Mode prelauncher` 77, `-Mode fpslog` 54
    (the last three on the build before the `Get ready` line, which they do not use).
* Not verified: the Mac (Peter's next session); a live refusal on someone else's server or with other players on the
  own server (connecting needs a CD key the test machine does not have; the self-test table covers both).

## Command-exact replays (fix 43)

* What the engine does. `CL_CreateNewCommands` (0x00408BB0) makes one usercmd per client frame into `cl.cmds[128]`;
  `CL_WritePacket` (0x00408E80) sends the ones since the last packet(s); `SV_UserMove` (0x004560B0) runs every one that
  is newer than the last (`call 0x00456010` at 0x004562E2); `Pmove` runs from `ps.commandTime` to `cmd.serverTime` and
  rounds the velocity at the end of the step. There is no `pmove_fixed`. The same input cut into other steps is another
  path; walls, jumps and doorways turn units into hundreds of units.
* The stock packet flaw. 0x00408EDA builds the base for the first usercmd of a packet from the client's last snapshot
  (`cl.snap.ps`), 0x004561BE builds the server's from the live player state. When a field equals the client's base it is
  sent as "unchanged" and the server keeps its own value. Seen in the first command-exact build with `peter1`: 5 / 9 / 10
  of 5142 usercmds arrived with one wrong field at 60 / 125 / 0 fps (e.g. angle 5445 for 5446, button 0x1000 of
  the sights missing), and the end poses were 1612 units apart. The self-test sends 4000 packets through the engine's own
  writer and reader with different bases: 2051 arrive changed the stock way, 0 with the first usercmd in full. Normal play
  is not changed: out of scope here, and the effect there is a usercmd with the previous angle or button now and then.
* The server frames. The second build ran `peter1` identically three times (60, 125, 0 fps) and then, on the same code, 20
  units apart: all 5142 usercmds exact, but Peter mounts a machine gun at 23.3 s and gets off at 26.1 s. The gun places
  the player in the server's frames. Proof: with the usercmds unchanged and only the assumed 50 ms grid shifted, the
  position on the gun takes the two values seen in that test, and shifts of 35 to 45 ms give the position 4 s after it
  (2181.454 2074.358 40.488) to the last digit.
* What the mod does: five call-site hooks (usercmd creation, packet writer, server run, server frame, client prediction), only
  attached for a recording, replay or bench. Description and limits: `docs\BENCH.md` "Replays are command-exact";
  addresses: `docs\ARCHITECTURE.md`.
* Results (Windows, retail exe, offscreen, 2026-12-22; tables in `docs\BENCH.md` "Verified on Windows"):
  * the 31 s movement script recorded at 60 fps, replayed at `com_maxfps` 30, 60, 125, 250 and 0: every one of the 1945
    usercmds run once and unchanged, whole path, 5 s checkpoints and end pose 0.000 units, 3/3 presses, 3/3 shots;
  * a run on the mounted machine gun at 30, 125 (four loops), 250 and 0: 436 of 436 usercmds, 0.000 units; the same usercmds
    not held to their server frames (`COD2O_BENCH_REPLAY_FREE_FRAMES=1`): 11.8 units off the path;
  * `peter1.rec` (version 2) at 60, 125, 0, 30, 250 and 125 again: the same path, 0.000 units apart (2.084 units from
    Peter's end);
  * counter-check with `COD2O_BENCH_REPLAY_TIMEBASED=1`: 32 to 72 units off the path of the script; `peter1` end poses at 60
    and 125 fps 839 units apart;
  * `-Mode selftest`, `bench` and `recordstart` pass; version 2 and 3 files still load and replay.
* Not verified: the Mac (Wine); a version 4 recording of a real player.

## In-game mouse on a Mac (fix 44)

* Fault: stock `IN_MouseMove` reads the pointer, takes the distance to the window centre as this frame's motion and warps
  the pointer back to the centre. On Windows the next motion is counted from there. On macOS, Wine's `SetCursorPos` ends
  in a real warp of the pointer, and `handleMouseMove:` (`dlls/winemac.drv/cocoa_app.m`) drops every mouse event with a
  time stamp at or before the last warp.
* macOS 27 hands mouse moves over once per refresh of the display (measured on a hosted Mac, 125 and 1000 reports a second,
  the game at 60 and 300 fps): one event for all reports since the last one, with the time stamp of the first report and the
  position after the last. So a warp drops a whole refresh of motion, and the view stands still in most frames of a turn.
* Now, on macOS hosts only (`wine_get_host_version` = `Darwin`), `src/mod/macmouse.cpp` takes the place of the stock code in
  game (menus keep the Windows pointer, fix 19):
  * a low-level mouse hook (`WH_MOUSE_LL`) on a thread of its own sees every mouse move: motion = position of the event minus
    the position before it. Against an edge Wine adds the motion to the position, so it keeps counting there;
  * the hidden pointer moves over the window, confined to it minus 1/16 on each side (away from the menu bar, the Dock and
    the hot corners). It goes back to the middle when the hand rests for 40 ms, which costs nothing. While the hand moves that
    only happens when it is more than 36% of the window away from the middle; the event the driver drops then is filled in
    with the speed the hand had;
  * the motion is added to `cl.mouseDx/Dy[cl.mouseIndex]` exactly like the stock code does, so `sensitivity`, `m_yaw`,
    `m_pitch` and `m_filter` work as before;
  * after a menu, the console or alt-tab it starts again: motion from before does not turn the view.
* Even motion (`Motion` in `macmouse.cpp`): 125 reports a second at 60 fps are 2 or 3 per frame, so a steady turn is uneven
  even without lost events, and a frame that asks just before the event comes gets nothing and the next one double. What an
  event says for certain is that the pointer was at the position of the event before it until its own time stamp. These points
  are the way of the hand; where it goes after the newest point follows from the speed so far, and the next event corrects it.
  Each frame gets the way up to its own time, put back just enough that the way is known by then (learned from the last
  64 events). At 60 fps the view is 3 to 5 ms later than with the plain motion. Nothing is lost, and only a
  put-back makes something up.
* The stock code loses motion, so the same hand movement turns the view further than before the fix. `sensitivity` sets it
  right.
* Fresh motion: Wine before 12 hands the driver's mouse events over when the game asks for messages, so the mod asks once more
  right before it takes the motion (`GetQueueStatus` with every input flag, for nothing less the Mac driver hands them over;
  `event.c`, `get_event_mask`). Wine 12 (Mach9) hands them over at once.
* Not used: raw input. As soon as macOS reports a GameController mouse, Wine fills `WM_INPUT` with unaccelerated device
  counts (`cocoa_gcmouse.m`), so the mouse speed would depend on the device.
* Retina mode: with `HKCU\Software\Wine\Mac Driver` `RetinaMode` = `y` Windows counts the panel's pixels, two per macOS
  point; half of the motion goes to the game and the odd pixel is kept, so the mouse speed is the same.
* Log (macOS hosts only): `macmouse: in-game mouse on the mouse events, motion spread evenly over the frames`; if the hook
  cannot be set: `macmouse: no mouse events (error N), the stock mouse stays`. Every 10 s with
  motion one line on how it goes: `macmouse: last 10 s: 492 moves, one per 16.7 ms; the view had to wait for one 3 times; ...`.
* `COD2O_MOUSEWARP=1` = the stock code, `COD2O_MOUSESPREAD=0` = the motion as it arrives (both only to compare).
* Measured on a hosted Mac (macOS 27.0.1, Mach9 v0.8.1), 2026-12-23: this file and the stock logic in a small test program,
  motion sent through the system's own mouse input (relative, 1200 pixels a second). Steady turn of 5 s, stock and with the fix:

  | Frames, reports | Motion lost | Frames that stand still | Deviation from an even turn (95% of the frames) |
  |---|---|---|---|
  | 60 fps, 125/s | 15% -> 0% | 42% -> 0% | 186% -> 25% |
  | 60 fps, 1000/s | 36% -> 1% | 49% -> 0% | 109% -> 23% |
  | 60 fps, 89/s | 28% -> 0% | 45% -> 0% | 114% -> 35% |
  | 300 fps, 125/s | 12% -> 1% | 84% -> 2% | 386% -> 58% |
  | 300 fps, 1000/s | 12% -> 1% | 89% -> 0% | 725% -> 37% |

  Short swipes with a rest in between: the stock code loses 11 to 30% of the motion, the fix less than 2%. Not measured yet: a
  real mouse, and the screen of a MacBook.

## LAN list: slow (Wi-Fi) hosts are listed too (fix 46)

* Problem (night test 2026-12-23, D4): Peter's Mac hosting over Wi-Fi (Mach9) answered a LAN broadcast from this PC and 400 of
  400 unicast probes, but the game's own LAN list on Windows missed it in both refreshes, while a Windows server on the same PC
  was listed. Earlier (`work\notes\mach9-mac-lead.md` T3) the Mac was listed 3 of 4 times, when it was the only server.
* Cause (stock engine, CoD2MP_s 1.3). `UI_DoServerRefresh` (0x00539490) ends a refresh as soon as no ping is pending and at
  least one server is known (`test esi, esi` at 0x00539515 -> `UI_BuildServerDisplayList(2)` + `UI_StopServerRefresh`
  0x00539410). LAN servers are listed only after their ping. A server on a cable or on the same PC answers the broadcast at
  once and its ping one frame later (+15 ms), so the refresh ended after ~30 ms; a host that answers the broadcast later is
  added to the list (`cls.localServers`, 0x0068A544) but never pinged. On Wi-Fi with power saving the access point holds
  broadcasts until its next beacon: the Mac answered in 100-200 ms. Alone on the LAN such a host shows up, because the stock
  code waits for the first answer. The broadcast goes out once per refresh (two copies at the same moment to 28960-28963), so
  a broadcast that Wi-Fi drops loses the host for that refresh.
* What the mod does (`src\mod\lanlist.cpp`), only for the LAN source: the refresh stays open until 1500 ms after its broadcast
  and the list shows what has answered so far (`UI_BuildServerDisplayList(2)` each frame), so late answers are pinged and
  listed; the broadcast is sent again at +300 and +700 ms through the engine's own send loop (`CL_LocalServers_f` after its
  list reset, 0x00411B1C, on a frame like its own; the servers found stay). Internet and favourites are unchanged.
  `COD2O_LANLIST=0` = stock. Sites: call 0x00539697 (`Cbuf_AddText("localservers\n")` in `UI_StartServerRefresh`: start
  time), jmp 0x00539490 (resends), jmp 0x00539515 (stop check); the code they return into is checked too (all or nothing).
* Results (Windows, retail exe, offscreen, 2026-12-23; `work\tmp\gamesmac-run\lanrace2.py`: fake LAN servers in the test
  script, one answering at once, one after 150 or 400 ms, optionally dropping the first broadcast of each refresh; two
  refreshes per case; the same build with `COD2O_LANLIST=0` and without; evidence in
  `work\notes\gamesmac-evidence\lan-2026-12-23\race2-*`):

  | case (two refreshes each) | stock: slow host listed | fix 46 |
  |---|---|---|
  | slow host (150 ms) alone | 2/2 | 2/2 |
  | fast + slow (150 ms) | 0/2, game: "1 servers listed" | 2/2, "2 servers listed", ping 162 |
  | fast + slow (400 ms) | 0/2 | 2/2 |
  | slow alone, first broadcast lost | 0/2, the refresh never ends | 2/2, pinged at +450 ms |
  | fast + slow, first broadcast lost | 0/2 | 2/2 |

  The fast host: listed 6/6 in both, pinged at +15 ms in both. A LAN refresh now ends after ~1505 ms instead of ~30 ms.
  Self-test (`COD2ONLINE_SELFTEST=1`, retail exe): 43 patch sites, 0 failed.
* Not verified: the real Mac as the host with this build (its screen was locked that night); the Steam exe (same code; the
  self-test checks the sites).

## Busy files during an update (fix 48)

* Problem (v0.2.30 release, 2026-12-23): `tests\run_background_test.ps1 -Mode update` failed 41/7 and 45/3 with its test
  folder under `C:\DEV\...\work\tmp`; a run with `COD2O_LAUNCHER_LOG` (44/4) showed `update: rename failed (error 5)`:
  `MoveFileExW(.stage-<ver>-<pid> -> <ver>)` refused right after the staged files had been written and checked. With the test
  folder under `%LOCALAPPDATA%` the same build passed 48/0. Before this fix again (same day, same launcher code): 48/0, 47/1 and
  41/7 under `C:\DEV`, 48/0 under `%LOCALAPPDATA%`; in the release runs the prelauncher install (`--update-only`) failed the same way.
* Cause: another program opens a file we have just written, for a moment. While it is open the folder holding it cannot be
  renamed (error 5), and a file it holds without delete sharing cannot be renamed or replaced (error 32). `C:\DEV` is backed up
  by Synology Drive and also seen by OneDrive, the search indexer and Defender. A diagnostic build (not shipped) asked right after
  a refused rename which processes had the stage folder or a file in it open (`NtQueryInformationFile`,
  FileProcessIdsUsingFileInformation): none any more, so the hold is shorter than that query; the next try 50 ms later worked.
  Players get the same when `Documents` is synced (OneDrive on Windows, iCloud on a Mac: `My Games\CoD2-Online\cache\mod` and
  `cache\prelauncher` live there) or the exe sits in a synced folder (`CoD2Online.exe.new` -> `CoD2Online.exe`). The launcher
  behaved as designed (logged, the game starts with the mod it has, the next start tries again), but the update came a start
  or more later.
* What the launcher and the prelauncher do (`launcher\busyfile.h`, `busyfile::Retry`): a rename, replace or delete that fails
  with 5 (access denied), 32 (sharing violation), 33 (lock violation), 1224 (a mapped section is open) or 170 (busy: what EBUSY
  becomes under Wine) is tried again, 10 tries in about 2 s (50, 100, 150, 200, 250, 300, 300, 300, 300 ms apart). Every retry
  is logged once, and the outcome; any other error returns at once with its error code, so every caller keeps its old handling
  and log line. Steps: the mod install rename (`update.h`, also for a pinned version), placing an overlay file (copy to `.part`
  and replace, each retried on its own so a replace that waits does not copy again) and removing an overlay file no longer used
  (`update.h`), the prelauncher install rename (`prelaunch.h`: a plain start without an installed prelauncher and `--update-only`;
  `prelauncher\feed.h`: its own self-update), and the launcher self-update's `CoD2Online.exe` -> `.old`, `.new` ->
  `CoD2Online.exe` and the restore of `.old` (`selfupdate.h`; a failed restore is now logged). Left as they were: best-effort
  cleanups (`.stage-*` and old versions are pruned at the next start; `.old`/`.new` are removed at the next start, where the old
  image may still be running and a wait would cost every start after an update 2 s), reads and writes.
* Test aid `COD2O_TEST_BUSY_MS=<ms>`: the launcher keeps a file it has just written open (no delete sharing) for that long on
  another thread: the staged `.manifest.json` (mod), the staged `.sha256` (prelauncher), `CoD2Online.exe.new` (self-update).
  `-Mode update` step 12 uses it.
* Results (Windows, 2026-12-23; commands and logs in `work\notes\update-rename-retry.md`):

  | `-Mode update` | before (launcher as in v0.2.30) | with fix 48 |
  |---|---|---|
  | test folder under `C:\DEV\...\work\tmp` | 48/0, 47/1, 41/7: 3 renames refused (error 5) | 57/0 in 9 of 9 runs; 6 renames were refused at the first try by a real (short) hold, all done at try 2 (47-78 ms; one was the prelauncher install). A diagnostic build: 3 runs 48/0, 4 refused renames done at try 2 |
  | test folder under `%LOCALAPPDATA%` | 48/0 | 57/0 in 3 of 3 runs |
  | step 12 (new), held 600 ms | - | mod, prelauncher and new exe each done at try 6 (781-829 ms) |
  | step 12, held 4 s | - | gave up at try 10 (2063 ms, error 5), then the old `rename failed (error 5)`; the game started with 0.2.0, the next start installed 0.3.0, no `.stage` left |

  `-Mode launcher` 90/0 (1 skip: no second volume), `-Mode prelauncher` 77/0, `-Mode selftest` 52/0: as in the v0.2.30 release.
* Not verified: a player's synced `Documents` (OneDrive on Windows; iCloud on a Mac under Wine: whether macOS reports such a
  hold at all, and as which error), and which program holds the files under `C:\DEV`.

## Registry save on a Mac (fix 50)

* What the player sees: one frame of 35 to 70 ms about 30 s after every start (MacBook Air M4, Mach9 v0.8.1). With HOST and JOIN in
  TwoFly the game goes straight into a map, so that falls in play.
* Cause (`server/registry.c` of Wine 12.0-rc2, which Mach9 v0.8.1 is built from): the Wine server looks every 30 s (`save_period`),
  counted from its own start, whether the registry changed, and writes each changed branch as a whole. It has one thread, so no
  program gets an answer meanwhile, and the game asks it something in every frame. Wine 11.23 (TwoFly's older Mac runtime) and Wine's
  newest source of 2026-12-23 have the same code; that was compared, the fix was only run with Mach9 v0.8.1.
* The first save always writes everything. `key_init()` marks every key as changed, also the keys the server reads from the files at its
  start, and nothing takes these marks off. Three servers without any program each wrote all three files 30.0 s after their start,
  with the same content as before: `system.reg` (4.06 MB) in 66 to 69 ms.
* Every start also changes something: Wine itself writes 40 keys again (audio devices, graphics card, screen, mouse, keyboard, fonts;
  38 of them in `system.reg`). One changed key is enough to have the whole file written.
* Looked at, and not enough:
  * keep the registry the same from start to start: the first save does not look at what changed;
  * save at a better moment: no program can ask for it (`RegFlushKey` does nothing in the server);
  * a smaller registry: 71 ms with everything, 54 without the certificates, 46 without the time zones too, 16 without the COM classes too,
    and then Wine is broken.
* What the mod does: the server writes a new file next to the old one and then renames it. If it cannot make that file it stops at once,
  leaves everything as it is and tries again 30 s later. So in a map (connection state 8, active) `src/mod/regsave.cpp` takes away the right to make
  files in that folder (mode 0755 -> 0555) from 0.4 s before until 0.1 s after each moment of a save, and gives it back. Each change takes
  0.3 ms, on a thread of its own. The save comes at the first of these moments out of play, or at the end: the server saves when
  its last program has ended.
* The moments follow from the time the server gives as its start (`SystemTimeOfDayInformation`) or from its last save (the newest of the
  three files). Measured: within 16 ms of the start + 30, 60, 90 and 120 s.
* Never left behind: the right comes back at the end of the window, when the process ends (`DllMain`), by the launcher when the game was
  killed inside a window, and at the next start by the launcher and the mod. With the right gone Wine starts and runs as always; it only
  saves no registry.
* CD key: the game keeps it in the registry (our own copy is `cdkey.dat`, see "CD key"). As long as the key changed after the last save, the mod does not hold the save back.
  It looks at the time of the change, never at the key. All other settings of the game are in its config files.
* Log: `registry save: kept out of play (Mac)` at the start; `registry save: kept out of play, 1 time(s) so far (folder closed for 0.5 s in
  all)` after the first window and then every 20; `registry save: the folder was read-only, writable again` after a kill.
* `COD2O_REGSAVE=0` = off (only to compare).
* Measured live (2026-12-23, MacBook Air M4, Mach9 v0.8.1, vsync on, straight into mp_toujane, 60 s recorded per start), opened as an
  app, as a player does, with the game in front: five starts in a row through `launcher.sh` with the fix. The longest frame of the whole
  60 s is 20.0, 19.8, 19.9, 19.5 and 35.1 ms, and there is no save in play (it comes 79.6 to 79.9 s after the start, when the game has
  ended). The 35.1 ms is not from the registry: it is in a row of frames of 33 to 35 ms around a change of the screen's brightness by
  macOS. Four starts without the fix on the same morning, also opened as an app (another start script, one of them with vsync off): 35.5,
  39.2, 45.4 and 56.9 ms at the save.
* Measured before that, the released build and this one in turns, but started from the shell of a background program (see the test rule
  below). "At the save" = the frame in which the released build saves:

  | Route, starts | Released build: longest frame at the save | With the fix: longest frame in the 60 s |
  |---|---|---|
  | app (`launcher.sh`), 5 + 5 | 59.5, 45.9, 68.2, 51.9, 46.6 ms | 20.8, 21.5, 42.8, 41.7, 38.6 ms, no save in play |
  | TwoFly (`gamesmac.sh`, HOST), 2 + 5 | 46.5, 34.1 ms | 20.4, 22.9, 20.4, 20.7, 34.9 ms, no save in play (without the frame at 45 s, see below) |

  The frames of 25 to 43 ms in the later starts are in both builds: macOS was busy with work of its own (`ANECompilerService`, 68 s of
  CPU in each run). The start takes as long as before (12.4 to 13.3 s to the spawn, before 12.6 to 13.2 s).
* Test rule from this: start a Mac test with `open`, not from the shell of a background program. Nearly all threads of a game started
  from such a shell run at priority 20 (opened as an app: its first thread 36, the renderer's frame threads 47), so other programs can
  hold it up. Both builds then had one more long frame in many starts, 44 to 46 s after the start (33.7 to 81.5 ms in 5 of these 7 TwoFly
  starts), when macOS replaces a group of Spotlight's processes. In the five starts opened as an app those processes came at the same
  moment, and in four of them no frame of the whole 60 s is longer than 20 ms (the fifth has the row above).
* `kill -9` in the moment the folder is closed (off screen, through the app and through TwoFly): only the game: the launcher opens the
  folder within 0.1 s and even that save still comes; everything at once, or Wine's server: the folder stays closed, the old files are
  whole, and the next start opens it within 1 s; the launcher or the start script: the game goes on and opens it itself.

## Effect warm-up and shader cache on a Mac (fix 51)

* Problem (MacBook Air M4, Mach9 v0.8.1, vsync on, 1710x1112, 4x anti-aliasing): the picture stood still the first time an
  effect appeared. With nothing in macOS's own Metal cache, as on a new Mac or after a macOS update: 80 to 96 ms at the first
  shot, 82 to 84 ms at the first model lit by the light grid, 50 to 84 ms at the first grenade shellshock (three starts).
* Cause: mtld3d (Direct3D 9 on Metal) builds a Metal library for every shader variant (11 to 34 ms each) and a pipeline for
  every new combination of shaders, vertex layout, blend state and target format (4 to 16 ms), in the frame that draws it first;
  measured with a timing library in front of mtld3d. Its `shader.asyncCompile` (on by default) can leave such a draw out for a
  frame or two, but only when no later picture depends on this one. This renderer reads its own picture back (glow, shellshock),
  so the frame waits. No mtld3d setting changes that without missing effects.
* The list of what it built, `mtld3d_shaders.bin`, sits next to the game's exe. That is the launcher's temporary folder, so it
  was gone after every game, on the app route and on the TwoFly route.
* The mod draws everything once at the end of the map load (`src/mod/effectwarmup.cpp`), right behind render command 33, with which
  the engine itself draws every loaded image once. For every loaded material it goes through the technique types that play uses with
  this map's fog, and draws one triangle for each combination of shaders, state bits and vertex layout that was not there yet.
  Its three corners are the same point, so no pixel changes. It uses the renderer's own state functions and keeps its idea of
  the device state right. Toujane: 366 combinations of 391 materials.
  * The fog decides which shaders play uses. It is taken from what the map asked for: the fog of the last frame is still "none"
    at that moment on a Mac.
  * The draws stand inside an occlusion query. On the loading screen mtld3d may leave a draw out while its shaders are being
    built, and then builds the pipeline at the next such draw, in play. It never leaves out a draw that is counted.
  * mtld3d makes a separate shader for each kind of texture (2D, cube, volume), so every sampler gets a texture of the kind its
    shader declares. The first version gave the two light grid tables, which are cubes, a 2D stand-in: the first model in the
    light grid still took 65 to 85 ms. `COD2O_WARMUP=2` compares the kinds; `-Mode fpslog` checks that none differs.
  * Not drawn: the debug techniques, which play never uses, and depth, sky and shadow with their own targets. The first picture of
    the map uses those (measured), behind the loading screen.
* Only when Direct3D says it is `mtld3d`, so nothing changes on Windows or with DXVK. Log: `effectwarmup: N combinations of M
  materials drawn once at the end of the map load (x ms, ...)`. `COD2O_WARMUP=0|1|2` is for tests only.
* The launcher keeps `mtld3d_shaders.bin` in `My Games\CoD2-Online\cache\shaders` between two games (`launcher\shadercache.h`, see
  docs\LAUNCHER.md "Shader cache on a Mac"), so a later start builds everything before the first picture. It holds the game's
  own shaders, so it is made on the player's Mac and never shipped.
* Measured on both real start routes with empty caches (`mp_toujane`, 65 s of play with input, three starts each): 0.2.34 built 14
  to 16 libraries and 16 to 19 pipelines in play, together 485 to 582 ms, and three to five frames per start of 50 to 96 ms
  waited for them. With this fix: none built in play, no frame that waited.
  * Loading screen: 0.3 to 0.45 s longer at the very first start (198 libraries and 310 pipelines, where 0.2.34 builds 131 and
    64 there; `mp_matmata`, with the most combinations: 0.4 s), a later start as long as before.
  * Between the effects nothing changed: graphics time and processor time per picture are the same.
  * All 15 stock maps (Windows, offscreen): 306 to 382 combinations. Together they need 1.6 times as many as Toujane alone, so
    the kept file stays small (207 KB after the first game on Toujane; mtld3d packs it into 24 KB at the next start).
* Other long frames have another cause and are still there: Wine saves its registry about 29 s after the start, and macOS starts
  Spotlight workers about 44 s after the start.

## Anti-aliasing: white screen (fix 53)

* RVAs in `gfx_d3d_mp_x86_s.dll`: `0x11480` picks the samples and the quality level (`0x1D4814`, `0x1D4818`). `0x24DB0`,
  `0x250E1`, `0x251C0` and `0x253C0` choose the flags of the first Clear of the view: 7 (colour, depth, stencil) at level 0,
  else 1 (colour) when `sc_enable` or `r_zFeather` is on.
* Proof, AMD Radeon 780M (32.0.11038.3), AA 4x, `mp_toujane`, share of white pixels (AA off: 0.07%):

  | Changed | White | Clear of the view |
  |---|---|---|
  | nothing (4 samples, level 2) | 97.6% | 1 |
  | level 1 | 97.6% | 1 |
  | level 0 | 0.07% | 7 |
  | only the renderer's own number to 0, the surfaces stay at level 2 | 0.08% | 7 |
  | `r_zFeather 0` and `sc_enable 0` (only one of the two: 97.6%) | 0.07% | 7 |
  | this fix | 0.08% | 7 |

  The other way round on NVIDIA: with only the renderer's number set to 1 its picture breaks too (40.6% white, Clear 1).
* Not the cause, although it looked like it: the copy of the multisampled picture to a texture for the glow. It works on both
  GPUs, and with `r_glow 0` the world is gone as well (one flat colour, the fog).
* Test mode only: `COD2O_TEST_AAFIX=0` leaves the renderer as it was, to show the fault.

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

The game keeps its key in `HKLM\SOFTWARE\(WOW6432Node\)Activision\Call of Duty 2\codkey`. It reads it at start-up and every
time it starts its file system again (a map start), and writes it there after its own prompt, only when it accepts the key.

**Steam mode:** the Steam installer (`instscript.vdf`) writes the key. The DLL does nothing with it.

**LAN mode, retail exe (fix 52, `src/mod/cdkey.cpp`):** the player's own key is kept in `My Games\CoD2-Online\cdkey.dat` (DPAPI).

1. The game's own read (`0x433230`, called at `0x42572A`) runs with the key of `cdkey.dat` as the registry's answer. For this the exe's
   imports of the five registry functions are replaced; the exe uses them for this key only.
2. When there is no such key or the game refuses it, the same read runs on the real registry, as in the stock game. A key it accepts
   there goes into `cdkey.dat`.
3. When the game stores a key after its own prompt, that key goes into `cdkey.dat` too, also when Windows refuses the registry key.

| `cdkey.dat` | Registry | The game plays with | `cdkey.dat` afterwards |
|---|---|---|---|
| accepted | not looked at | `cdkey.dat` | the same |
| none or refused | accepted | the registry | the registry's key |
| none or refused | none or refused | no key: the game asks | the same |

The game's check is not changed, and every key goes through it. The answer is kept in `cdkey.verdict`, for the prelauncher
(`docs\PRELAUNCHER.md` "CD key"); it is never given to the game. A dedicated server needs no key and is left alone.

Log: `CD key: accepted (saved key)`, `CD key: refused (saved key)`, `CD key: accepted (registry), saved`, `CD key: refused (registry)`,
`CD key: accepted (entered in the game), saved`, `CD key: none`. Never the key or a part of it.

Tests: `COD2O_TEST_ACTIVISION_REG=<key under HKCU>` takes the place of the registry key for every read and write, in both modes. With
a test home (`COD2ONLINE_HOME`) and without that variable the mod does nothing with the key, so a real key never ends up in a test
folder. `-Mode cdkey` starts the game as TwoFly and the prelauncher do, with made-up keys, which the game refuses. What follows after
the game accepts a key is tested in the self-tests with a stand-in answer: that needs a real key otherwise.

A server that answers `KEY_IS_GOOD` as an error refuses a VALID key (fix 23): a modified server; join another one.

## Not applied (considered)

* CoD2x static-model-cache crash fix (gfx `0x1F53F`): CoD2x notes the crash appeared with its
  own changes, not proven for the stock game.
* Raw mouse input, dvar limit 1280 -> 4096, tick rate changes, LAN scan range, console tweaks:
  gameplay/feature changes, not Windows-compatibility fixes.

## Open points

* The Steam exe is wrapped in Steam DRM (SteamStub): it only runs while the Steam client is
  running ("Failed to find Steam" otherwise). The automated runtime tests (client menu,
  dedicated server) therefore need Steam running; without it only the self-test runs.
* Fixes 1-20 are verified at the byte level by the self-test; their runtime effect has not
  been observed yet in this environment (Steam was not running). Fixes 14-18: runtime-tested, see "High and modern
  resolutions".
