#pragma once
// Mod modules. Each module exposes install(), called once from the entry point hook
// (before WinMain), which applies its patches and subscribes to hooks::* events.

#ifndef COD2O_VERSION
#define COD2O_VERSION "0.0.0-dev"
#endif
#define COD2O_NAME "CoD2 Online"

namespace mod_fixes      { void installEarly(); void install(); }
namespace mod_homepath   { void install(); }
namespace mod_punkbuster { void install(); }
namespace mod_version    { void install(); }
// twoflyMac(): started by TwoFly on macOS (TWOFLY_MAC=1, exported by TwoFly.sh and inherited through the launcher):
// a windowed game always fills the current display, borderless (renderer.cpp createWindow).
namespace mod_renderer   { void install(); void selfTest(const char* gameDir); bool twoflyMac(); }
namespace mod_commands   { void install(); }
namespace mod_steam      { void install(); }
namespace mod_mode       { void init(); bool lan(); bool retailExe(); }  // COD2ONLINE_MODE + retail exe detection (mode.cpp)
namespace mod_sensitivity { void install(); }
// configuredResolution(): r_customMode (if set) and r_mode as config_mp.cfg gave it (before the engine replaced a value
// that is not a mode of the current display) - for the window log.
namespace mod_widescreen  { void install(); void selfTest(const char* gameDir);
                            void configuredResolution(char* custom, size_t customCap, char* mode, size_t modeCap); }
namespace mod_menucursor  { void install(); }
// In-game mouse on a Mac (macmouse.cpp). frame(): IN_MouseMove of one frame in game, false = run the stock code;
// release(): the mouse is no longer in game (menu, focus lost).
struct HWND__;
namespace mod_macmouse    { void install(); void selfTest(); bool frame(HWND__* hwnd); void release(); }
namespace mod_testmenu    { void install(); void start(); }  // COD2O_TESTMENU=1: joins a team and spawns by itself; start(): once for recordstart (testmenu.cpp)
namespace mod_connlog     { void install(); }  // connect/load log, connect timeout, watchdog, console_mp.log (connlog.cpp)
namespace mod_lanlist     { void install(); }  // LAN server list waits for slow (Wi-Fi) hosts, broadcast sent again (fix 46)
struct IDirect3D9;
namespace mod_renderer { void logAA(IDirect3D9* d3d, unsigned adapter, unsigned type, unsigned quality); }
namespace mod_framepacing { void install(); void selfTest(); bool onDirect3D(IDirect3D9* d3d); /* true: CreateDevice is hooked on this object */
    // Bench hook (src/mod/bench.cpp): called by the Present hooks once per presented frame, after Present returned.
    // frameMs = interval since the previous Present, presentMs = wall time inside this Present. No callback registered = no overhead.
    void setFrameObserver(void (*fn)(double frameMs, double presentMs));
    // Present/vsync state from the last device create/reset (bench JSON): r_swapInterval at that moment, requested and
    // driver-reported PresentationInterval (0x80000000 IMMEDIATE, 1 ONE, ...), display refresh in Hz.
    void presentInfo(int* swapInterval, unsigned* requested, unsigned* effective, int* displayHz);
    bool drawnByMtld3d();  // the device in use belongs to mtld3d (Direct3D 9 on Metal: Mach9 on a Mac)
}
// Every loaded effect drawn once, invisibly, at the end of the map load: no wait for its shaders in play. With mtld3d
// only; COD2O_WARMUP=0|1|2 (effectwarmup.cpp).
namespace mod_effectwarmup { void install(); void selfTest(const char* gameDir); }
// Toujane benchmark (COD2O_BENCH* environment) + the player's recordstart / recordstop console commands (bench.cpp).
// privateRecordServer(): the local server is the private record server recordstart started (steam.cpp does not
// advertise it as a Steam lobby).
namespace mod_bench        { void install(); void selfTest(); bool privateRecordServer(); }
namespace mod_testmode    { void install(); bool active(); void offscreenPosition(int* x, int* y); IDirect3D9* wrapDirect3D(IDirect3D9* d3d); }
namespace mod_msvcrt_memset { void install(); void selfTest(); }  // msvcrt!memset redirect + counters, opt-in: COD2O_MSVCRT_MEMSET=1|2|3 (msvcrt_memset.cpp)
namespace mod_wine_dep     { void keepDepOn(); void selfTest(); }  // Wine only: keep DEP on (ProcessExecuteFlags 0x9), opt-out COD2O_DEP_KEEP=0 (wine_dep.cpp)
// SSE versions of the renderer's x87 culling tests (Rosetta 2 speed-up): on under Wine, COD2O_SSECULL=0|1,
// COD2O_SSECULL_VERIFY=1 (ssecull.cpp)
namespace mod_ssecull      { void install(); void selfTest(const char* gameDir); }
// SSE versions of the FX system's x87 curve/transform leaf functions (Rosetta 2 speed-up): on under Wine,
// COD2O_SSEFX=0|1, COD2O_SSEFX_VERIFY=1 (ssefx.cpp; helpers shared with ssecull.cpp in sseport.h)
namespace mod_ssefx        { void install(); void selfTest(); }
// The player's own CD key, remembered in cdkey.dat on every start route: LAN mode with the retail exe only (cdkey.cpp)
namespace mod_cdkey        { void install(); void selfTest(); }
// Mac: Wine's save of the registry (one frame of 35-70 ms) stays out of play; atExit(): from DllMain (regsave.cpp)
namespace mod_regsave      { void install(); void atExit(); void selfTest(); }

// True when started by the automated tests (COD2ONLINE_HEADLESS=1): message boxes are
// logged and answered automatically instead of blocking an invisible desktop.
bool mod_isHeadless();
