// Frame pacing / vsync diagnostics and fix (FIXES.md row 24).
//
// What the renderer does (gfx_d3d_mp_x86_s.dll, see docs\ARCHITECTURE.md):
//  - R_BuildPresentParms (gfx+0x114F0) fills the D3DPRESENT_PARAMETERS: PresentationInterval is
//    D3DPRESENT_INTERVAL_ONE (1) when r_swapInterval != 0, D3DPRESENT_INTERVAL_IMMEDIATE (0x80000000) when it is 0;
//    Windowed bit = (parms.fullscreen == 0); SwapEffect DISCARD, one back buffer, D3DFMT_A8R8G8B8.
//    The same function feeds R_CreateDevice (gfx+0x12730, IDirect3D9::CreateDevice) and R_ResetDevice
//    (gfx+0x13800, IDirect3DDevice9::Reset), so r_swapInterval (LATCH) is read at device creation only.
//  - Frames are presented through IDirect3DSwapChain9::Present (slot 3) of the implicit swap chain, no extra swap
//    chains exist (r_smp_backend only adds D3DCREATE_MULTITHREADED and the render thread).
// In windowed mode (r_fullscreen 0, e.g. the prelauncher's borderless fullscreen) the interval the game asks for
// is not always what the driver/DWM ends up presenting. This module:
//  - wraps IDirect3D9::CreateDevice and IDirect3DDevice9::Reset and makes sure the presentation interval that is
//    passed on is D3DPRESENT_INTERVAL_ONE whenever r_swapInterval says vsync is wanted (also windowed), and logs
//    the parameters requested, the parameters the driver reports back (GetPresentParameters) and the dvars;
//  - hooks Present (device and swap chain, whichever the engine calls) to measure real frame times: average fps,
//    1% low, min/max frame time, and logs them to cod2online.log: cod2o_fpslog 0 = off, 1 = summary every 10 s
//    (default), 2 = a line every second. Command cod2o_fps prints the same summary on demand.
//    "present avg/max" in that summary is the wall time inside the real (outermost) Present call: driver submit plus
//    any wait for the display; avg frame time minus present avg is what the engine and renderer spend per frame.
//
// Wine (macOS): the player's r_swapInterval decides there too: 0 (the default) = D3DPRESENT_INTERVAL_IMMEDIATE,
// anything else = D3DPRESENT_INTERVAL_ONE, which DXVK turns into a Vulkan FIFO swap chain. Mod 0.2.9 to 0.2.17 always
// used IMMEDIATE under Wine, because with ONE the picture on a MacBook Air M4 (MoltenVK) only updated when the window
// lost or gained focus. D3D9 has no adaptive vsync, so off and on are the only choices.
// Mach9 on a Mac (Direct3D by mtld3d): the game's own default is vsync off, and then the picture tears all the time
// (MacBook Air M4, fixed 60 Hz: 280 to 330 frames a second, about 14% of them put up at a refresh; with vsync on all of
// them). So the first start there turns vsync on, once; cod2o_macVsyncDone, saved in the player's config, remembers it.
// After that only the player's choice counts. Not with another Direct3D under Wine: DXVK had trouble with vsync on.
// r_gpuSync is not vsync (it makes the CPU wait for the GPU). Under Wine it is forced to 0 at every device creation and
// reset, whatever the vsync choice: with the default 3 (adaptive) the same Mac ran at ~68-77 fps, with 0 at ~98-107 fps
// (2560x1664, uncapped). The game never saves this dvar, so a player cannot keep it off. The renderer (gfx+0x129BA) reads it right after CreateDevice and again in the first frame after
// its modified flag was set (gfx+0x222CA), so setting it before CreateDevice/Reset is in time. Windows is unchanged.
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "mod.h"
#include "d3dguard.h"
#include "../core/log.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

using namespace cod2;

namespace mod_framepacing {

constexpr uintptr_t RVA_VIDCONFIG = 0x001D4CAC;  // gfx vidConfig: +0 width, +4 height, +8 hz, +0xc fullscreen (int)

// ================================================================ stats (written from the Present hook, any thread)
static volatile LONG g_lock = 0;
static void lock() { while (InterlockedCompareExchange(&g_lock, 1, 0) != 0) Sleep(0); }
static void unlock() { InterlockedExchange(&g_lock, 0); }

constexpr int RING = 2048;              // enough for a 1% low over ~20 s at 100 fps
static float g_ring[RING];
static int g_ringPos = 0, g_ringCount = 0;
static int g_totalFrames = 0;

static double g_winMs = 0;              // since the last log line / cod2o_fps
static int g_winFrames = 0;
static float g_winMin = 1e9f, g_winMax = 0;
static LARGE_INTEGER g_winStart = {};
static bool g_winStarted = false;
static double g_winPresentMs = 0;       // time inside the real Present calls of this window
static int g_winPresents = 0;
static double g_winPresentMax = 0;

static LARGE_INTEGER g_freq = {};
static LARGE_INTEGER g_last = {};
static bool g_haveLast = false;

static void (*g_frameObserver)(double frameMs, double presentMs) = NULL;   // bench.cpp, NULL when the bench is off
static double g_lastFrameMs = 0;        // interval between the last two Presents (frameTick)

static int g_displayHz = 0;             // display refresh at device creation
static UINT g_reqInterval = 0;          // PresentationInterval requested (after our fix)
static BOOL g_reqWindowed = -1;
static int g_reqSwap = 0;               // r_swapInterval at that moment (LATCH: it counts at device creation only)
static dvar_t* g_gpuSync = NULL;        // r_gpuSync, not latched: read when a line is logged
static UINT g_effInterval = 0;          // what the driver reports back (GetPresentParameters)
static BOOL g_effWindowed = -1;
static bool g_firstPresentLogged = false;
static DWORD g_modStart = 0;            // GetTickCount when the mod loaded, for the start-up time in the first-frame line

static dvar_t* g_fpslog = NULL;         // cod2o_fpslog: 0 off, 1 summary every 10 s, 2 every second

// Same check as logWine() in main.cpp: Wine exports its version from ntdll.
static bool runningUnderWine() {
    static const bool wine = GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != NULL;
    return wine;
}

static double ticksToMs(LONGLONG dt) {
    if (g_freq.QuadPart == 0) QueryPerformanceFrequency(&g_freq);
    return g_freq.QuadPart ? (double)dt * 1000.0 / (double)g_freq.QuadPart : 0.0;
}

struct Summary {
    int frames;
    double seconds, avgMs, avgFps, lowFps, lowMs, minMs, maxMs, presentAvgMs, presentMaxMs;
};

static int cmpFloat(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return (x > y) - (x < y);
}

// Caller holds the lock.
static Summary summarizeLocked() {
    Summary s = {};
    s.frames = g_winFrames;
    s.seconds = g_winMs / 1000.0;
    if (g_winFrames > 0 && g_winMs > 0) {
        s.avgMs = g_winMs / g_winFrames;
        s.avgFps = 1000.0 / s.avgMs;
        s.minMs = g_winMin;
        s.maxMs = g_winMax;
    }
    if (g_winPresents > 0) {
        s.presentAvgMs = g_winPresentMs / g_winPresents;
        s.presentMaxMs = g_winPresentMax;
    }
    // 1% low: average of the slowest 1% frames of the ring (all frames of the session, up to RING)
    if (g_ringCount >= 100) {
        float sorted[RING];
        int n = g_ringCount;
        memcpy(sorted, g_ring, (size_t)n * sizeof(float));
        qsort(sorted, (size_t)n, sizeof(float), cmpFloat);  // at most once per second / on demand
        int k = n / 100;
        if (k < 1) k = 1;
        double sum = 0;
        for (int i = n - k; i < n; i++) sum += sorted[i];
        s.lowMs = sum / k;
        s.lowFps = s.lowMs > 0 ? 1000.0 / s.lowMs : 0;
    }
    return s;
}

static const char* intervalName(UINT iv) {
    switch (iv) {
        case 0: return "DEFAULT";
        case 1: return "ONE";
        case 2: return "TWO";
        case 3: return "THREE";
        case 4: return "FOUR";
        case 0x80000000u: return "IMMEDIATE";
        default: return "?";
    }
}

static bool vsyncOn(UINT interval) { return interval != D3DPRESENT_INTERVAL_IMMEDIATE; }
static int gpuSyncNow() { return g_gpuSync ? g_gpuSync->current.integer : -1; }

// "on (r_swapInterval 1, interval ONE, r_gpuSync 0), limiting (...)" for the frame-time lines.
static void describeVsync(char* out, size_t size, int swap, UINT interval, int hz, double avgFps) {
    const char* verdict = "";
    if (!vsyncOn(interval)) verdict = ", NOT limiting (vsync is off)";
    else if (hz > 0 && avgFps > 0)
        verdict = avgFps > hz * 1.05 ? ", NOT limiting (fps above the display refresh)" : ", limiting (fps at or below the display refresh)";
    _snprintf_s(out, size, _TRUNCATE, "%s (r_swapInterval %d, interval %s, r_gpuSync %d)%s", vsyncOn(interval) ? "on" : "off", swap,
                intervalName(interval), gpuSyncNow(), verdict);
}

// Caller holds the lock.
static void resetWindowLocked() {
    g_winMs = 0; g_winFrames = 0; g_winMin = 1e9f; g_winMax = 0; g_winStarted = false;
    g_winPresentMs = 0; g_winPresents = 0; g_winPresentMax = 0;
}

static void logSummary(const char* why) {
    Summary s;
    int hz, reqWin, effWin, total, swap;
    UINT reqI, effI;
    lock();
    s = summarizeLocked();
    hz = g_displayHz; reqI = g_reqInterval; effI = g_effInterval; reqWin = g_reqWindowed; effWin = g_effWindowed;
    total = g_totalFrames; swap = g_reqSwap;
    resetWindowLocked();
    unlock();
    if (s.frames <= 0) return;
    char vsync[160];
    describeVsync(vsync, sizeof(vsync), swap, reqI, hz, s.avgFps);
    log_info("framepacing: %s: %.1f s, %d frames: avg %.1f fps (%.2f ms), 1%% low %.1f fps (%.2f ms), min %.2f ms (%.1f fps), max %.2f ms, "
             "present avg %.2f ms (max %.2f ms) "
             "[session %d frames; r_swapInterval asked, PresentationInterval requested 0x%08X -> driver reports 0x%08X, Windowed requested %d -> %d; "
             "display %d Hz, vsync %s]",
             why, s.seconds, s.frames, s.avgFps, s.avgMs, s.lowFps, s.lowMs, s.minMs, s.minMs > 0 ? 1000.0 / s.minMs : 0.0,
             s.maxMs, s.presentAvgMs, s.presentMaxMs, total, reqI, effI, reqWin, effWin, hz, vsync);
}

static void recordFrame(double ms) {
    lock();
    if (ms > 0 && ms < 5000) {
        g_ring[g_ringPos] = (float)ms;
        g_ringPos = (g_ringPos + 1) % RING;
        if (g_ringCount < RING) g_ringCount++;
        g_totalFrames++;
        g_winMs += ms;
        g_winFrames++;
        if ((float)ms < g_winMin) g_winMin = (float)ms;
        if ((float)ms > g_winMax) g_winMax = (float)ms;
    }
    unlock();
}

// Time spent inside one real Present call (outermost hook only, see g_presentDepth).
static void recordPresent(LONGLONG ticks) {
    double ms = ticksToMs(ticks);
    lock();
    g_winPresentMs += ms;
    g_winPresents++;
    if (ms > g_winPresentMax) g_winPresentMax = ms;
    double frameMs = g_lastFrameMs;
    unlock();
    if (g_frameObserver && frameMs > 0) g_frameObserver(frameMs, ms);
}

static void frameTick(const char* via) {
    if (g_freq.QuadPart == 0) QueryPerformanceFrequency(&g_freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_firstPresentLogged) {
        g_firstPresentLogged = true;
        log_info("framepacing: first frame presented via %s (%.1f s after the mod loaded)", via, (GetTickCount() - g_modStart) / 1000.0);
    }
    double ms = 0;
    if (g_haveLast) {
        ms = ticksToMs(now.QuadPart - g_last.QuadPart);
        if (ms > 0 && ms < 5000) {
            g_lastFrameMs = ms;
            recordFrame(ms);
        }
    }
    g_last = now;
    g_haveLast = true;

    int mode = 0;
    lock();
    if (g_fpslog && g_fpslog->type != 7) mode = g_fpslog->current.integer;
    bool start = false;
    double elapsed = 0;
    if (mode > 0) {
        if (!g_winStarted) { g_winStart = now; g_winStarted = true; start = true; }
        else elapsed = ticksToMs(now.QuadPart - g_winStart.QuadPart);
    }
    unlock();
    if (mode > 0 && !start) {
        double period = mode >= 2 ? 1.0 : 10.0;
        if (elapsed >= period * 1000.0) logSummary(mode >= 2 ? "per second" : "summary");
    }
}

// ================================================================ vtable hooks (own originals per table)
// An overlay (Steam) can wrap IDirect3D9; the wrapper's forwarder calls the real object, whose vtable is patched
// too. A call that re-enters our hook goes straight to the original of the object it is called on.
typedef HRESULT(STDMETHODCALLTYPE* CreateDeviceFn)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
                                                   IDirect3DDevice9**);
struct D3dHook {
    void** vtable;
    CreateDeviceFn create;
};
static D3dHook g_d3dHooks[8];
static int g_numD3dHooks = 0;
static int g_d3dDepth = 0;

static const D3dHook* findD3dHook(IDirect3D9* d3d, bool exact = false) {
    if (!d3d) return NULL;
    void** vt = *(void***)d3d;
    for (int i = 0; i < g_numD3dHooks; i++)
        if (g_d3dHooks[i].vtable == vt) return &g_d3dHooks[i];
    if (exact) return NULL;
    HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
    for (int i = 0; i < g_numD3dHooks && d3d9; i++) {
        HMODULE owner = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)g_d3dHooks[i].vtable, &owner) && owner == d3d9)
            return &g_d3dHooks[i];
    }
    return NULL;
}

typedef HRESULT(STDMETHODCALLTYPE* DevicePresentFn)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT(STDMETHODCALLTYPE* DeviceResetFn)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT(STDMETHODCALLTYPE* SwapPresentFn)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);

struct DeviceHook {
    void** vtable;
    DevicePresentFn present;
    DeviceResetFn reset;
};
static DeviceHook g_devHooks[8];
static int g_numDevHooks = 0;

struct SwapHook {
    void** vtable;
    SwapPresentFn present;
};
static SwapHook g_swapHooks[8];
static int g_numSwapHooks = 0;

static int g_presentDepth = 0;  // > 0 while a Present hook is running (wrapper -> real object: counted once)

static const DeviceHook* findDeviceHook(void** vt) {
    for (int i = 0; i < g_numDevHooks; i++)
        if (g_devHooks[i].vtable == vt) return &g_devHooks[i];
    return NULL;
}
static const SwapHook* findSwapHook(void** vt) {
    for (int i = 0; i < g_numSwapHooks; i++)
        if (g_swapHooks[i].vtable == vt) return &g_swapHooks[i];
    return NULL;
}

// ================================================================ dvars, display, window
static int dvarInt(const char* name, int def) {
    dvar_t* d = Dvar_FindVar(name);
    if (!d) return def;
    if (d->type == 7 /* string */) return def;
    if (d->type == 0 /* bool: only the low byte of the union is written, the rest is uninitialised */)
        return d->current.boolean ? 1 : 0;
    return d->current.integer;
}
static const char* dvarStr(const char* name) {
    dvar_t* d = Dvar_FindVar(name);
    return (d && d->type == 7 && d->current.string) ? d->current.string : "";
}

static void logDvars(const char* what) {
    log_info("framepacing: %s dvars: r_swapInterval=%d r_fullscreen=%d r_mode=\"%s\" r_customMode=\"%s\" r_displayRefresh=%d "
             "com_maxfps=%d (default 85) r_smp_backend=%d r_smp_backend_allowed=%d r_gpuSync=%d r_multiGpu=%d r_aaSamples=%d",
             what, dvarInt("r_swapInterval", -1), dvarInt("r_fullscreen", -1), dvarStr("r_mode"), dvarStr("r_customMode"),
             dvarInt("r_displayRefresh", -1), dvarInt("com_maxfps", -1), dvarInt("r_smp_backend", -1),
             dvarInt("r_smp_backend_allowed", -1), dvarInt("r_gpuSync", -1), dvarInt("r_multiGpu", -1),
             dvarInt("r_aaSamples", -1));
}

static void logDisplayAndWindow(IDirect3D9* d3d, UINT adapter, HWND hwnd) {
    D3DDISPLAYMODE dm = {};
    if (d3d && SUCCEEDED(d3d->GetAdapterDisplayMode(adapter, &dm)) && dm.RefreshRate)
        g_displayHz = (int)dm.RefreshRate;
    DEVMODEA dev = {};
    dev.dmSize = sizeof(dev);
    DWORD deskHz = 0, deskW = 0, deskH = 0;
    if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dev)) {
        deskHz = dev.dmDisplayFrequency; deskW = dev.dmPelsWidth; deskH = dev.dmPelsHeight;
    }
    (void)0;
    long style = 0, exstyle = 0, cw = 0, ch = 0;
    RECT wr = {};
    if (hwnd && IsWindow(hwnd)) {
        style = GetWindowLongA(hwnd, GWL_STYLE);
        exstyle = GetWindowLongA(hwnd, GWL_EXSTYLE);
        RECT cr = {};
        GetClientRect(hwnd, &cr);
        cw = cr.right - cr.left; ch = cr.bottom - cr.top;
        GetWindowRect(hwnd, &wr);
    }
    log_info("framepacing: display: adapter mode %ux%u %u Hz fmt %d; desktop %lux%lu %lu Hz; "
             "window style 0x%08lX exstyle 0x%08lX client %ldx%ld rect (%ld,%ld)-(%ld,%ld)",
             dm.Width, dm.Height, dm.RefreshRate, (int)dm.Format, deskW, deskH, deskHz,
             style, exstyle, cw, ch, wr.left, wr.top, wr.right, wr.bottom);
}

// Display refresh: the adapter mode logged at device creation, else the current desktop mode.
static int displayRefreshNow() {
    if (g_displayHz > 0) return g_displayHz;
    DEVMODEA dev = {};
    dev.dmSize = sizeof(dev);
    if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dev) && dev.dmDisplayFrequency > 1) return (int)dev.dmDisplayFrequency;
    return 0;
}

// Snapshot BEFORE Com_Init can create config_mp.cfg. Never infer freshness from 85/off,
// a missing r_mode or a missing mod marker. Allow only an absent/empty players tree or
// active.txt plus one completely empty directory (a newly named profile). No file reads.
static bool emptyPlayers(const char* dir, bool top) {
    char path[MAX_PATH];
    if (_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\*", dir) < 0) return false;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(path, &fd);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool active = false, profile = false, ok = true;
    do {
        const char* name = fd.cFileName;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (!top || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) { ok = false; break; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (profile || _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\%s", dir, name) < 0 || !emptyPlayers(path, false)) {
                ok = false; break;
            }
            profile = true;
        } else if (!_stricmp(name, "active.txt")) active = true;
        else { ok = false; break; }
    } while (FindNextFileA(h, &fd));
    ok = ok && GetLastError() == ERROR_NO_MORE_FILES && active == profile;
    FindClose(h);
    return ok;
}

static bool cleanRoot(const char* root) {
    if (!root || !*root) return false;
    const char* dirs[] = { "", "\\main" };
    const char* files[] = { "config_mp.cfg", "autoexec.cfg", "autoexec_mp.cfg", "players" };
    for (const char* dir : dirs) {
        char path[MAX_PATH];
        if (_snprintf_s(path, sizeof(path), _TRUNCATE, "%s%s", root, dir) < 0) return false;
        DWORD parent = GetFileAttributesA(path);
        if (parent == INVALID_FILE_ATTRIBUTES) return *dir && GetLastError() == ERROR_FILE_NOT_FOUND;
        if (!(parent & FILE_ATTRIBUTE_DIRECTORY) || (parent & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        for (const char* file : files) {
            if (_snprintf_s(path, sizeof(path), _TRUNCATE, "%s%s\\%s", root, dir, file) < 0) return false;
            DWORD attr = GetFileAttributesA(path);
            if (attr == INVALID_FILE_ATTRIBUTES) {
                if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
            } else if (strcmp(file, "players") || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
                       (attr & FILE_ATTRIBUTE_REPARSE_POINT) || !emptyPlayers(path, true)) return false;
        }
    }
    return true;
}

static bool cleanWindowsStart() {
    if (runningUnderWine() || mod_renderer::twoflyMac() || GetEnvironmentVariableA("COD2O_TEST_MACVSYNC", NULL, 0) ||
        GetEnvironmentVariableA("TWOFLY_COD2_SETTINGS", NULL, 0)) return false;
    // Include explicit stock values, alternate config sources and indirect commands.
    const char* veto[] = { "com_maxfps", "r_swapinterval", "fs_homepath", "fs_basepath", "fs_cdpath", "fs_game", "exec", "vstr" };
    for (const char* p = strchr(GetCommandLineA(), '+'); p && *p; ++p)
        for (const char* v : veto) if (!_strnicmp(p, v, strlen(v))) return false;
    return cleanRoot(paths::home()) && cleanRoot(paths::exeDir());
}

static bool g_freshWindows = false;
static void windowsDefaultsOnce(const D3DPRESENT_PARAMETERS* pp) {
    if (!g_freshWindows) return;
    g_freshWindows = false; // no retry on vid_restart or a change in the video menu
    if (!pp || isDedicated() || _stricmp(dvarStr("fs_homepath"), paths::home()) ||
        _stricmp(dvarStr("fs_basepath"), paths::exeDir())) return;
    dvar_t* swap = Dvar_FindVar("r_swapInterval");
    dvar_t* cap = Dvar_FindVar("com_maxfps");
    if (!swap || swap->type != 0 || swap->current.boolean || swap->latched.boolean ||
        !cap || cap->type != 5 || cap->current.integer != 85 || cap->latched.integer != 85) return;
    // The engine waits floor(1000 / com_maxfps) whole milliseconds. At 144 Hz a
    // literal 144 selects 6 ms (~167 fps); 142 selects the nearer 7 ms (~143 fps).
    // Leave sync entirely to the player. There is no frame-loop timer here.
    int hz = !pp->Windowed && pp->FullScreen_RefreshRateInHz > 1 ? (int)pp->FullScreen_RefreshRateInHz : g_displayHz;
    if (hz < 2 || hz > 1000) return;
    int frameMs = (1000 + hz / 2) / hz;
    int limit = 1000 / frameMs;
    if (limit > hz) limit = hz;
    Dvar_SetInt(cap, limit);
    if (cap->current.integer == limit)
        log_info("framepacing: fresh Windows profile: %d Hz, vsync off, com_maxfps %d", hz, limit);
}

// Vsync on: the engine's own frame cap (default 85, or a value saved in the config) must not sit below the panel's
// refresh. A cap under the refresh makes the frame limiter and vsync fight: each frame waits 1 or 2 vertical blanks
// (judder). Raise it to 0 (uncapped) once, live through the engine's dvar setter; vsync then sets the pace.
static void adjustMaxFps() {
    if (dvarInt("r_swapInterval", 0) == 0) return;
    dvar_t* maxfps = Dvar_FindVar("com_maxfps");
    if (!maxfps || maxfps->type == 7 /* string */ || maxfps->type == 0 /* bool */) return;
    int cur = maxfps->current.integer;
    int hz = displayRefreshNow();
    if (cur <= 0 || hz <= 0 || cur >= hz) return;
    Dvar_SetInt(maxfps, 0);
    log_info("framepacing: com_maxfps %d -> 0 (vsync on, display %d Hz)", cur, hz);
}

// Wine only: is there a GPU sync to turn off? Takes wine as an argument so that the self-test covers it on Windows too.
static bool mustForceGpuSyncOff(bool wine, int gpuSync) { return wine && gpuSync != 0; }

// ================================================================ vsync at the first start on a Mac, see the header comment
// mtld3d names itself as the display driver. COD2O_TEST_MACVSYNC=1 (automatic tests on Windows only): as if it did.
static bool drawnByMtld3d(IDirect3D9* d3d) {
    char t[4] = "";
    if (GetEnvironmentVariableA("COD2O_TEST_MACVSYNC", t, sizeof(t)) == 1 && t[0] == '1') return true;
    D3DADAPTER_IDENTIFIER9 id = {};
    return runningUnderWine() && d3d && SUCCEEDED(d3d->GetAdapterIdentifier(0, 0, &id)) && strncmp(id.Driver, "mtld3d", sizeof(id.Driver)) == 0;
}
static bool g_mtld3d = false;  // the answer for the device in use
bool drawnByMtld3d() { return g_mtld3d; }

// Does this start itself say what vsync must be ("+set r_swapInterval 0", or TwoFly's settings)?
static bool namesVsync(const char* text) {
    static const char name[] = "r_swapinterval";
    for (; text && *text; text++)
        if (_strnicmp(text, name, sizeof(name) - 1) == 0) return true;
    return false;
}
static bool vsyncNamedForThisStart() {
    static char env[4096];
    DWORD n = GetEnvironmentVariableA("TWOFLY_COD2_SETTINGS", env, sizeof(env));
    return namesVsync(GetCommandLineA()) || (n > 0 && n < sizeof(env) && namesVsync(env));
}

enum class FirstVsync { Nothing, Remember, TurnOn };
static FirstVsync firstVsync(bool mac, bool done, bool named, int swapInterval) {
    if (!mac || done) return FirstVsync::Nothing;
    return named || swapInterval != 0 ? FirstVsync::Remember : FirstVsync::TurnOn;
}

// Before the device is made, so that this very start has it. The engine's own setters change a latched dvar at once.
static void macVsyncOnce(IDirect3D9* d3d) {
    dvar_t* swap = Dvar_FindVar("r_swapInterval");
    if (!swap || swap->type == 7 /* string: not registered by the renderer */ || !drawnByMtld3d(d3d)) return;
    dvar_t* done = Dvar_RegisterBool("cod2o_macVsyncDone", false, DVAR_ARCHIVE);
    FirstVsync what = firstVsync(true, !done || done->current.boolean, vsyncNamedForThisStart(), dvarInt("r_swapInterval", 0));
    if (what == FirstVsync::Nothing) return;
    if (what == FirstVsync::TurnOn) {
        if (swap->type == 0 /* bool, what the 1.3 renderer registers */) Dvar_SetBool(swap, true);
        else Dvar_SetInt(swap, 1);
    }
    Dvar_SetBool(done, true);
    log_info("framepacing: first start on a Mac: vsync %s", what == FirstVsync::TurnOn ? "turned on (r_swapInterval 0 -> 1); from now on the player's own choice counts"
                                                                                      : "left as it was chosen");
}

// See the header comment. r_gpuSync is an enum (off, beginning, beforePresent, adaptive) without the latch flag, so
// the engine's int setter changes it at once.
static void forceGpuSyncOff() {
    if (!runningUnderWine()) return;
    dvar_t* sync = Dvar_FindVar("r_gpuSync");
    if (!sync || sync->type == 7 /* string */ || sync->type == 0 /* bool */) return;
    int cur = sync->current.integer;
    if (!mustForceGpuSyncOff(true, cur)) return;
    Dvar_SetInt(sync, 0);
    log_info("framepacing: r_gpuSync %d -> 0 under Wine (GPU sync: measured ~35%% fps loss in DXVK/MoltenVK on macOS)", cur);
}

// ================================================================ present parameters: fix + log
// The interval to pass on. Takes wine as an argument so that the self-test covers the Wine branch on Windows too.
static UINT chooseInterval(bool wine, int swapInterval, UINT asked) {
    if (swapInterval != 0) return D3DPRESENT_INTERVAL_ONE;
    return wine ? D3DPRESENT_INTERVAL_IMMEDIATE : asked;
}

// The parameters as the renderer built them (see the header comment) + our fix: when r_swapInterval says vsync is
// wanted, make sure D3DPRESENT_INTERVAL_ONE reaches the device, windowed or not. Off under Wine: always IMMEDIATE.
static void fixPresentParms(const char* what, D3DPRESENT_PARAMETERS* pp) {
    if (!pp) return;
    const bool wine = runningUnderWine();
    int swap = dvarInt("r_swapInterval", 0);
    UINT before = pp->PresentationInterval;
    pp->PresentationInterval = chooseInterval(wine, swap, before);
    if (pp->PresentationInterval != before)
        log_info("framepacing: %s: PresentationInterval 0x%08X (%s) -> 0x%08X (D3DPRESENT_INTERVAL_%s) because r_swapInterval=%d%s",
                 what, before, intervalName(before), pp->PresentationInterval, intervalName(pp->PresentationInterval), swap,
                 wine ? " under Wine" : "");
    dvar_t* sync = Dvar_FindVar("r_gpuSync");
    g_gpuSync = sync && sync->type != 7 /* string */ && sync->type != 0 /* bool */ ? sync : NULL;
    g_reqSwap = swap;
    g_reqInterval = pp->PresentationInterval;
    g_reqWindowed = pp->Windowed;
    log_info("framepacing: vsync %s (r_swapInterval=%d, PresentationInterval=0x%08X (%s), r_gpuSync=%d)%s",
             vsyncOn(pp->PresentationInterval) ? "on" : "off", swap, pp->PresentationInterval,
             intervalName(pp->PresentationInterval), gpuSyncNow(), wine ? " under Wine" : "");
    log_info("framepacing: %s requested: Windowed=%d PresentationInterval=0x%08X (%s) (r_swapInterval=%d) SwapEffect=%d "
             "BackBuffer=%ux%u fmt=%d count=%u msaa=%u/%u depthFmt=%d Flags=0x%lX RefreshInHz=%u hwnd=%p",
             what, (int)pp->Windowed, pp->PresentationInterval, intervalName(pp->PresentationInterval), swap,
             (int)pp->SwapEffect, pp->BackBufferWidth, pp->BackBufferHeight, (int)pp->BackBufferFormat, pp->BackBufferCount,
             (unsigned)pp->MultiSampleType, (unsigned)pp->MultiSampleQuality, (int)pp->AutoDepthStencilFormat,
             pp->Flags, pp->FullScreen_RefreshRateInHz, pp->hDeviceWindow);
}

// Shown when vsync is on in a window that covers the whole monitor (borderless fullscreen): Windows presents such a
// window through the direct-flip path, so the interval the game asked for is not what reaches the display.
static void logVsyncHint(HWND hwnd, BOOL windowed, UINT interval) {
    if (runningUnderWine() || !windowed || interval != D3DPRESENT_INTERVAL_ONE) return;
    RECT wr = {};
    if (!hwnd || !GetWindowRect(hwnd, &wr)) return;
    MONITORINFO mi = {sizeof(mi)};
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    if (!mon || !GetMonitorInfoA(mon, &mi)) return;
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    if (ww >= mi.rcMonitor.right - mi.rcMonitor.left && wh >= mi.rcMonitor.bottom - mi.rcMonitor.top)
        log_info("framepacing: r_swapInterval is on but the game window covers the monitor (%dx%d, borderless fullscreen): "
                 "Windows presents such a window through DWM's direct-flip path, which does not wait for the vertical blank, "
                 "so the screen can tear even though D3DPRESENT_INTERVAL_ONE is set. Use exclusive fullscreen "
                 "(prelauncher: 'Borderless fullscreen' off, r_fullscreen 1) for vsync, or com_maxfps = the monitor refresh.",
                 ww, wh);
}

static void logEffective(const char* what, IDirect3DDevice9* dev, HRESULT hr, IDirect3D9* d3d = NULL, UINT adapter = 0) {
    D3DPRESENT_PARAMETERS eff = {};
    bool haveEff = false;
    IDirect3DSwapChain9* sc = NULL;
    if (dev && SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        if (SUCCEEDED(sc->GetPresentParameters(&eff))) haveEff = true;
        sc->Release();
    }
    if (haveEff) {
        g_effInterval = eff.PresentationInterval;
        g_effWindowed = eff.Windowed;
        if (d3d) mod_renderer::logAA(d3d, adapter, eff.MultiSampleType, eff.MultiSampleQuality);
    }
    log_info("framepacing: %s effective: hr=0x%08X Windowed=%d PresentationInterval=0x%08X (%s) SwapEffect=%d BackBuffer=%ux%u "
             "fmt=%d count=%u%s",
             what, (unsigned)hr, haveEff ? (int)eff.Windowed : -1, haveEff ? eff.PresentationInterval : 0,
             haveEff ? intervalName(eff.PresentationInterval) : "n/a", haveEff ? (int)eff.SwapEffect : -1,
             haveEff ? eff.BackBufferWidth : 0, haveEff ? eff.BackBufferHeight : 0, haveEff ? (int)eff.BackBufferFormat : -1,
             haveEff ? eff.BackBufferCount : 0, haveEff ? "" : " (GetPresentParameters failed)");
}

// ================================================================ hooks
// Installation only. A new wrapper can have its own methods, but not a single slot
// redirected to unrelated code. For a known table only accept the saved original.
static HMODULE ownerOf(void* address) {
    HMODULE owner = NULL;
    if (address) GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    (LPCSTR)address, &owner);
    return owner;
}
static void* initialSlot(void** vt, int slot) {
    void* fn = vt[slot];
    HMODULE owner = ownerOf(fn);
    return owner && (owner == GetModuleHandleA("d3d9.dll") || owner == ownerOf(vt) || owner == ownerOf(vt[0])) ? fn : NULL;
}

// Reset and Present are adjacent. Check and unprotect the whole pair before writing
// either; on contention undo only our own writes, not an overlay's replacement.
static bool replaceSlots(void** at, void* original, void* hook, void* original2 = NULL, void* hook2 = NULL) {
    void* saved[] = {original, original2};
    void* target[] = {hook, hook2};
    int count = hook2 ? 2 : 1;
    for (int i = 0; i < count; ++i)
        if (!saved[i] || saved[i] == target[i] || (at[i] != saved[i] && at[i] != target[i])) return false;
    if (at[0] == hook && (!hook2 || at[1] == hook2)) return true;
    SIZE_T size = count * sizeof(void*);
    MEMORY_BASIC_INFORMATION region;
    if (!VirtualQuery(at, &region, sizeof(region)) || (BYTE*)at + size > (BYTE*)region.BaseAddress + region.RegionSize) return false;
    DWORD old, tmp;
    if (!VirtualProtect(at, size, PAGE_READWRITE, &old)) return false;
    bool changed[2] = {};
    int i = 0;
    for (; i < count; ++i) {
        void* seen = InterlockedCompareExchangePointer(at + i, target[i], saved[i]);
        if (seen != saved[i] && seen != target[i]) break;
        changed[i] = seen == saved[i];
    }
    if (i == count && VirtualProtect(at, size, old, &tmp)) return true;
    while (i-- > 0) if (changed[i]) InterlockedCompareExchangePointer(at + i, saved[i], target[i]);
    if (!VirtualProtect(at, size, old, &tmp)) log_error("framepacing: cannot restore vtable protection (%lu)", GetLastError());
    return false;
}

static void hookDevice(IDirect3DDevice9* dev);

// Entry line of CreateDevice/Reset: the parameters as the renderer passed them, before anything of ours runs.
static void logEnter(const char* call, const D3DPRESENT_PARAMETERS* pp, HWND focus) {
    if (!pp) {
        log_info("framepacing: %s enter: no present parameters", call);
        return;
    }
    log_info("framepacing: %s enter: Windowed=%d PresentationInterval=0x%08X BackBuffer=%ux%u fmt=%d SwapEffect=%d "
             "Flags=0x%lX hDeviceWindow=%p focus=%p",
             call, (int)pp->Windowed, pp->PresentationInterval, pp->BackBufferWidth, pp->BackBufferHeight,
             (int)pp->BackBufferFormat, (int)pp->SwapEffect, pp->Flags, pp->hDeviceWindow, focus);
}

static HRESULT STDMETHODCALLTYPE hookCreateDevice(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND hwnd, DWORD flags,
                                                  D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    const D3dHook* h = findD3dHook(d3d);
    if (!h) {
        log_error("framepacing: CreateDevice on an unknown IDirect3D9 vtable %p, not hooked", d3d ? (void*)*(void***)d3d : NULL);
        return E_FAIL;
    }
    if (g_d3dDepth > 0) return h->create(d3d, adapter, type, hwnd, flags, pp, out);  // wrapper -> real object
    g_d3dDepth++;
    d3dguard::step("CreateDevice: DEP", [] { mod_wine_dep::keepDepOn(); });  // Wine only, idempotent (FIXES #34)
    logEnter("CreateDevice", pp, hwnd);
    d3dguard::step("CreateDevice: GPU sync", [] { forceGpuSyncOff(); });  // before the dvars are logged
    d3dguard::step("CreateDevice: which Direct3D", [&] { g_mtld3d = drawnByMtld3d(d3d); });
    d3dguard::step("CreateDevice: vsync on a Mac", [&] { macVsyncOnce(d3d); });
    d3dguard::step("CreateDevice: display log", [&] {
        logDisplayAndWindow(d3d, adapter, hwnd ? hwnd : (pp ? pp->hDeviceWindow : NULL));
    });
    d3dguard::step("CreateDevice: Windows profile", [&] { windowsDefaultsOnce(pp); });
    d3dguard::step("CreateDevice: dvar log", [] { logDvars("create"); });
    d3dguard::step("CreateDevice: vsync fix", [&] {
        adjustMaxFps();
        fixPresentParms("device create", pp);
    });
    HRESULT hr = h->create(d3d, adapter, type, hwnd, flags, pp, out);
    g_d3dDepth--;
    log_info("framepacing: CreateDevice -> hr=0x%08X", (unsigned)hr);
    d3dguard::step("CreateDevice: result log", [&] {
        logEffective("device create", (SUCCEEDED(hr) && out) ? *out : NULL, hr, d3d, adapter);
        if (SUCCEEDED(hr) && out && *out)
            logVsyncHint(hwnd ? hwnd : (pp ? pp->hDeviceWindow : NULL), g_reqWindowed, g_reqInterval);
    });
    if (SUCCEEDED(hr) && out && *out) d3dguard::step("CreateDevice: device hooks", [&] { hookDevice(*out); });
    return hr;
}

static HRESULT STDMETHODCALLTYPE hookReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp) {
    const DeviceHook* h = findDeviceHook(*(void***)dev);
    if (!h) return D3DERR_INVALIDCALL;
    if (g_d3dDepth > 0) return h->reset(dev, pp);
    g_d3dDepth++;
    logEnter("Reset", pp, NULL);
    d3dguard::step("Reset: GPU sync", [] { forceGpuSyncOff(); });
    d3dguard::step("Reset: vsync fix", [&] {
        logDvars("reset");
        adjustMaxFps();
        fixPresentParms("device reset", pp);
    });
    HRESULT hr = h->reset(dev, pp);
    g_d3dDepth--;
    log_info("framepacing: Reset -> hr=0x%08X", (unsigned)hr);
    d3dguard::step("Reset: result log", [&] { logEffective("device reset", dev, hr); });
    return hr;
}

static HRESULT STDMETHODCALLTYPE hookDevicePresent(IDirect3DDevice9* dev, const RECT* a, const RECT* b, HWND w,
                                                   const RGNDATA* r) {
    const DeviceHook* h = findDeviceHook(*(void***)dev);
    if (!h) return D3DERR_INVALIDCALL;
    bool outer = (g_presentDepth++ == 0);
    if (outer) frameTick("IDirect3DDevice9::Present");
    LARGE_INTEGER t0, t1;
    if (outer) QueryPerformanceCounter(&t0);
    HRESULT hr = h->present(dev, a, b, w, r);
    if (outer) {
        QueryPerformanceCounter(&t1);
        recordPresent(t1.QuadPart - t0.QuadPart);
    }
    g_presentDepth--;
    return hr;
}

static HRESULT STDMETHODCALLTYPE hookSwapPresent(IDirect3DSwapChain9* sc, const RECT* a, const RECT* b, HWND w,
                                                 const RGNDATA* r, DWORD f) {
    const SwapHook* h = findSwapHook(*(void***)sc);
    if (!h) return D3DERR_INVALIDCALL;
    bool outer = (g_presentDepth++ == 0);
    if (outer) frameTick("IDirect3DSwapChain9::Present");
    LARGE_INTEGER t0, t1;
    if (outer) QueryPerformanceCounter(&t0);
    HRESULT hr = h->present(sc, a, b, w, r, f);
    if (outer) {
        QueryPerformanceCounter(&t1);
        recordPresent(t1.QuadPart - t0.QuadPart);
    }
    g_presentDepth--;
    return hr;
}

static void hookDevice(IDirect3DDevice9* dev) {
    void** vt = *(void***)dev;
    const DeviceHook* known = findDeviceHook(vt);
    if (!known && g_numDevHooks == _countof(g_devHooks)) {
        log_error("framepacing: too many device vtables, Present not hooked");
        return;
    }
    void* reset = known ? (void*)known->reset : initialSlot(vt, 16);
    void* present = known ? (void*)known->present : initialSlot(vt, 17);
    if (!replaceSlots(vt + 16, reset, (void*)hookReset, present, (void*)hookDevicePresent)) {
        log_error("framepacing: device vtable %p not hooked (unexpected slot or write failed)", (void*)vt);
        return;
    }
    if (!known) g_devHooks[g_numDevHooks++] = {vt, (DevicePresentFn)present, (DeviceResetFn)reset};
    g_firstPresentLogged = false;  // log a real first Present for this device too
    g_haveLast = false;            // do not time the gap between two devices
    log_info("framepacing: device vtable %p hooked (Present=ok Reset=ok)", (void*)vt);
    IDirect3DSwapChain9* sc = NULL;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        void** svt = *(void***)sc;
        const SwapHook* chain = findSwapHook(svt);
        void* fn = chain ? (void*)chain->present : initialSlot(svt, 3);
        bool restored = chain && svt[3] == fn;
        // A later wrapper (e.g. cod2o_screenshot) can still forward to our hook.
        // Leave it alone; the next actual Present, not the slot, proves forwarding.
        if (chain && !restored && svt[3] != (void*)hookSwapPresent) {
            log_info("framepacing: swap chain vtable %p changed by another hook, left intact", (void*)svt);
        } else if ((chain || g_numSwapHooks < _countof(g_swapHooks)) && replaceSlots(svt + 3, fn, (void*)hookSwapPresent)) {
            if (!chain) g_swapHooks[g_numSwapHooks++] = {svt, (SwapPresentFn)fn};
            log_info("framepacing: swap chain vtable %p hooked (Present ok)%s", (void*)svt, restored ? " after reload" : "");
        } else log_error("framepacing: swap chain Present not hooked (unexpected slot, capacity or write failed)");
        sc->Release();
    }
}

// ================================================================ command + install
static void cmdFps() {
    if (Cmd_Argc() > 1 && _stricmp(Cmd_Argv(1), "reset") == 0) {
        lock();
        g_ringPos = g_ringCount = g_totalFrames = 0;
        resetWindowLocked();
        unlock();
        log_info("cod2o_fps: statistics reset");
        Com_Printf("cod2o_fps: statistics reset\n");
        return;
    }
    Summary s;
    int hz, reqWin, effWin, total, swap;
    UINT reqI, effI;
    lock();
    s = summarizeLocked();
    hz = g_displayHz; reqI = g_reqInterval; effI = g_effInterval; reqWin = g_reqWindowed; effWin = g_effWindowed;
    total = g_totalFrames; swap = g_reqSwap;
    unlock();
    if (s.frames <= 0) {
        Com_Printf("cod2o_fps: no frames presented yet\n");
        return;
    }
    char vsync[160];
    describeVsync(vsync, sizeof(vsync), swap, reqI, hz, s.avgFps);
    Com_Printf("cod2o_fps: %.1f s, %d frames: avg %.1f fps (%.2f ms), 1%% low %.1f fps (%.2f ms), min %.2f ms, max %.2f ms, "
               "present avg %.2f ms (max %.2f ms); "
               "display %d Hz, vsync %s, PresentationInterval requested 0x%08X -> driver 0x%08X, Windowed %d -> %d\n",
               s.seconds, s.frames, s.avgFps, s.avgMs, s.lowFps, s.lowMs, s.minMs, s.maxMs,
               s.presentAvgMs, s.presentMaxMs, hz, vsync, reqI, effI, reqWin, effWin);
    logSummary("cod2o_fps");
}

bool onDirect3D(IDirect3D9* d3d) {
    if (!d3d) return false;
    void** vt = *(void***)d3d;
    // The fallback for CALLS through copied vtables must never supply an install target.
    const D3dHook* known = findD3dHook(d3d, true);
    if (!known && g_numD3dHooks == _countof(g_d3dHooks)) {
        log_error("framepacing: too many IDirect3D9 vtables, CreateDevice not hooked for %p", (void*)vt);
        return false;
    }
    void* create = known ? (void*)known->create : initialSlot(vt, 16);
    bool restored = known && vt[16] == create;
    if (!replaceSlots(vt + 16, create, (void*)hookCreateDevice)) {
        log_error("framepacing: CreateDevice not hooked (unexpected slot or write failed) on %p", (void*)vt);
        return false;
    }
    if (!known) g_d3dHooks[g_numD3dHooks++] = {vt, (CreateDeviceFn)create};
    log_info("framepacing: CreateDevice hooked on vtable %p%s", (void*)vt, restored ? " after reload" : "");
    return true;
}

void setFrameObserver(void (*fn)(double frameMs, double presentMs)) { g_frameObserver = fn; }

void presentInfo(int* swapInterval, unsigned* requested, unsigned* effective, int* displayHz) {
    lock();
    if (swapInterval) *swapInterval = g_reqSwap;
    if (requested) *requested = g_reqInterval;
    if (effective) *effective = g_effInterval;
    if (displayHz) *displayHz = g_displayHz;
    unlock();
}

void selfTest() {
    const UINT ONE = D3DPRESENT_INTERVAL_ONE, IMMEDIATE = D3DPRESENT_INTERVAL_IMMEDIATE, TWO = D3DPRESENT_INTERVAL_TWO;
    bool windows = chooseInterval(false, 1, ONE) == ONE && chooseInterval(false, 1, IMMEDIATE) == ONE &&
                   chooseInterval(false, 0, IMMEDIATE) == IMMEDIATE && chooseInterval(false, 0, TWO) == TWO;
    bool wine = chooseInterval(true, 1, ONE) == ONE && chooseInterval(true, 1, IMMEDIATE) == ONE &&
                chooseInterval(true, 0, IMMEDIATE) == IMMEDIATE && chooseInterval(true, 0, ONE) == IMMEDIATE;
    if (windows && wine) log_info("self-test: present interval choice ok (Windows and Wine)");
    else log_error("self-test: present interval choice wrong (Windows %s, Wine %s)", windows ? "ok" : "wrong", wine ? "ok" : "wrong");

    typedef FirstVsync F;
    bool other = firstVsync(false, false, false, 0) == F::Nothing && firstVsync(false, false, true, 1) == F::Nothing;
    bool mac = firstVsync(true, false, false, 0) == F::TurnOn && firstVsync(true, false, false, 1) == F::Remember &&
               firstVsync(true, false, true, 0) == F::Remember && firstVsync(true, true, false, 0) == F::Nothing &&
               namesVsync("game.exe +set R_SwapInterval 0") && !namesVsync("game.exe +set r_swap 1") && !namesVsync("") && !namesVsync(NULL);
    if (other && mac) log_info("self-test: vsync at the first start on a Mac ok");
    else log_error("self-test: vsync at the first start on a Mac wrong (Mac %s, others %s)", mac ? "ok" : "wrong", other ? "ok" : "wrong");

    bool syncWindows = !mustForceGpuSyncOff(false, 3) && !mustForceGpuSyncOff(false, 0);
    bool syncWine = mustForceGpuSyncOff(true, 3) && mustForceGpuSyncOff(true, 1) && !mustForceGpuSyncOff(true, 0);
    if (syncWindows && syncWine) log_info("self-test: GPU sync choice ok (Windows and Wine)");
    else log_error("self-test: GPU sync choice wrong (Windows %s, Wine %s)", syncWindows ? "ok" : "wrong", syncWine ? "ok" : "wrong");
}

void install() {
    g_modStart = GetTickCount();
    g_freshWindows = cleanWindowsStart();
    hooks::onClInit([] { Cmd_AddCommand("cod2o_fps", cmdFps); });
    // After Com_Init the config has been executed: a saved com_maxfps (or the 85 default) is known here.
    hooks::onComInitDone([] { adjustMaxFps(); });
    hooks::onGfxLoaded([](HMODULE) {
        static bool once = false;
        if (once) return;
        once = true;
        g_fpslog = Dvar_RegisterInt("cod2o_fpslog", 1, 0, 2, DVAR_ARCHIVE);
        log_info("framepacing: cod2o_fpslog %d (0 off, 1 summary every 10 s, 2 every second); com_maxfps default is 85",
                 g_fpslog ? g_fpslog->current.integer : 0);
    });
}

}  // namespace mod_framepacing
