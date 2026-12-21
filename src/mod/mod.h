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
namespace mod_renderer   { void install(); void selfTest(const char* gameDir); }
namespace mod_commands   { void install(); }
namespace mod_steam      { void install(); }
namespace mod_mode       { void init(); bool lan(); bool retailExe(); }  // COD2ONLINE_MODE + retail exe detection (mode.cpp)
namespace mod_sensitivity { void install(); }
namespace mod_widescreen  { void install(); void selfTest(const char* gameDir); }
namespace mod_menucursor  { void install(); }
namespace mod_testmenu    { void install(); }  // COD2O_TESTMENU=1: joins a team and spawns by itself (testmenu.cpp)
namespace mod_connlog     { void install(); }  // connect/load log, connect timeout, watchdog, console_mp.log (connlog.cpp)
struct IDirect3D9;
namespace mod_framepacing { void install(); void selfTest(); bool onDirect3D(IDirect3D9* d3d); /* true: CreateDevice is hooked on this object */ }  // vsync fix + fps/frame-time log (framepacing.cpp)
namespace mod_testmode    { void install(); bool active(); void offscreenPosition(int* x, int* y); IDirect3D9* wrapDirect3D(IDirect3D9* d3d); }
namespace mod_msvcrt_memset { void install(); void selfTest(); }  // msvcrt!memset redirect + counters, opt-in: COD2O_MSVCRT_MEMSET=1|2|3 (msvcrt_memset.cpp)
namespace mod_wine_dep     { void keepDepOn(); void selfTest(); }  // Wine only: keep DEP on (ProcessExecuteFlags 0x9), opt-out COD2O_DEP_KEEP=0 (wine_dep.cpp)

// True when started by the automated tests (COD2ONLINE_HEADLESS=1): message boxes are
// logged and answered automatically instead of blocking an invisible desktop.
bool mod_isHeadless();
