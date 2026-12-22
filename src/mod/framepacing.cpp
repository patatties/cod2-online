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
// r_gpuSync is not vsync (it makes the CPU wait for the GPU). Under Wine it is forced to 0 at every device creation and
// reset, whatever the vsync choice: with the default 3 (adaptive) the same Mac ran at ~68-77 fps, with 0 at ~98-107 fps
// (2560x1664, uncapped). The game never saves this dvar, so a player cannot keep it off. The renderer (gfx+0x129BA) reads it right after CreateDevice and again in the first frame after
// its modified flag was set (gfx+0x222CA), so setting it before CreateDevice/Reset is in time. Windows is unchanged.
//
// Wine: display-locked frame pacing (FIXES.md row 42, logic + simulation in framepacing_pacer.h). With vsync on, the
// render thread waits in our Present hook (no device lock held) until just before the swap-chain image comes free, so
// DXVK's Present blocks only ~1 ms and no longer parks the main thread's vertex-buffer locks behind the vsync wait;
// the main thread reads the frame's time (Com_EventLoop call in Com_Frame) only after the Present of the frame before
// the one it just handed over has returned, so game time is sampled on the vblank cadence. Integer divisor (every 2nd vblank, ...) with hysteresis when the frame cost does not
// fit. Vsync off is unchanged (COD2O_PACING=2, evaluation only: an even cadence at the refresh when the frame cost
// fits). Windows is unchanged (COD2O_PACING=1 forces it for tests); COD2O_PACING=0 turns it off under Wine.
#include <windows.h>
#include <mmsystem.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "mod.h"
#include "d3dguard.h"
#include "framepacing_pacer.h"
#include "../core/log.h"
#include "../core/patch.h"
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

static void (*g_frameObserver)(double frameMs, double presentMs, double gameMs, double paceMs) = NULL;  // bench.cpp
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

// ---- Wine vsync pacing (see the header comment and framepacing_pacer.h)
constexpr uintptr_t FN_FRONTENDSLEEP = 0x004624E0;     // exe, main thread: WaitForSingleObject(render-done event)
constexpr uintptr_t FN_RENDERCOMPLETED = 0x00462490;   // exe, render thread: SetEvent(render-done event)
constexpr uintptr_t IMM_FRONTENDSLEEP = 0x0041026F;    // refimport builder: mov [esp+1ECh], 4624E0h (imm32 at +7)
constexpr uintptr_t IMM_RENDERCOMPLETED = 0x004102A6;  // refimport builder: mov [esp+200h], 462490h (imm32 at +7)
constexpr uintptr_t CALL_FRAME_CLOCK = 0x00434FF0;     // Com_Frame: call Com_EventLoop; result = the frame's time
constexpr uintptr_t FN_COM_EVENTLOOP = 0x00432CC0;     //   (com_frameTime 0xC28B14), then SV_Frame, CL_Frame

static int g_pacingEnv = -1;              // COD2O_PACING: -1 unset, 0 off (diagnosis), 1 forced (tests on Windows)
static bool g_pacingWanted = false;       // Wine (or forced) and not opted out; decided in install()
static bool g_pacingHooks = false;        // FrontEndSleep / RenderCompleted hooks are in
static pacing::Pacer g_pacer;             // render thread (Present hook) + device create/reset, under g_pacerLock
static volatile LONG g_pacerLock = 0;
static volatile LONG g_paceActive = 0;    // pacer mode is not OFF (vsync on or off, from the last create/reset)
static volatile LONG g_holdMain = 0;      // main thread waits for the Present of the frame the render thread finished
static volatile LONG g_holdTimeoutUs = 0; // bound for that wait: slot + 2 ms
static volatile LONG g_presentCount = 0;  // real Presents returned
static volatile LONG g_rcCount = -1;      // g_presentCount when the render thread signalled RenderCompleted
static HANDLE g_presentEvent = NULL;      // auto-reset, set after every real Present while the hooks are in
static volatile LONG g_mtBusyUs = -1;     // main thread's own work in its latest frame (us); -1 = taken
// Main thread only: marks of the latest frame for its cost, and the hand-shake captured in FrontEndSleep.
static LARGE_INTEGER g_tStart = {}, g_tFesIn = {}, g_tFesOut = {};
static bool g_haveStart = false, g_afterFes = false;
static LONG g_holdRc = -1;                // g_presentCount at RenderCompleted of the frame before the one handed over
static LARGE_INTEGER g_clockQpc = {}, g_clockCommitted = {};  // the game's time samples (Com_EventLoop returns)
static bool g_clockHook = false;
static volatile LONG g_holds = 0, g_holdTimeouts = 0, g_holdUsSum = 0;  // since the last pacing summary
static HWND g_deviceHwnd = NULL;
static double g_nextRefreshCheck = 0;

// Interval statistics for the pacing summary line (caller holds g_lock).
struct IntervalWin {
    int n = 0, within = 0;
    double sum = 0, sumsq = 0;
    void add(double ms, double ref) {
        n++;
        sum += ms;
        sumsq += ms * ms;
        if (ref > 0 && fabs(ms - ref) <= 0.1 * ref) within++;
    }
    double sd() const { return n > 1 && sumsq / n - (sum / n) * (sum / n) > 0 ? sqrt(sumsq / n - (sum / n) * (sum / n)) : 0; }
    double pct() const { return n ? 100.0 * within / n : 0; }
};
static IntervalWin g_winGame, g_winPresentSteps;
// Game-time steps (interval between two Com_EventLoop returns in Com_Frame), all platforms: bench game_ms + summary.
static float g_lastGameMs = 0;            // g_lock
static LONG g_gameSeq = 0, g_gameSeqSeen = 0;  // g_lock / render thread
static double g_refMs = 0;                // reference for "within 10%": the pacer's slot, else the display period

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

static void logPacingSummary();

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
    logPacingSummary();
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
        if (g_paceActive) g_winPresentSteps.add(ms, g_refMs);
    }
    unlock();
}

// Time spent inside one real Present call (outermost hook only, see g_presentDepth); paceMs: the pacer's wait before.
static void recordPresent(LONGLONG ticks, double paceMs) {
    double ms = ticksToMs(ticks);
    lock();
    g_winPresentMs += ms;
    g_winPresents++;
    if (ms > g_winPresentMax) g_winPresentMax = ms;
    double frameMs = g_lastFrameMs;
    double gameMs = 0;  // main-thread frame-start interval completed since the last Present, 0 if none
    if (g_gameSeq != g_gameSeqSeen) {
        g_gameSeqSeen = g_gameSeq;
        gameMs = g_lastGameMs;
    }
    unlock();
    if (g_frameObserver && frameMs > 0) g_frameObserver(frameMs, ms, gameMs, paceMs);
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

static const D3dHook* findD3dHook(IDirect3D9* d3d) {
    if (!d3d) return NULL;
    void** vt = *(void***)d3d;
    for (int i = 0; i < g_numD3dHooks; i++)
        if (g_d3dHooks[i].vtable == vt) return &g_d3dHooks[i];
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

// ================================================================ Wine vsync pacing (framepacing_pacer.h)
static void pacerLock() { while (InterlockedCompareExchange(&g_pacerLock, 1, 0) != 0) YieldProcessor(); }
static void pacerUnlock() { InterlockedExchange(&g_pacerLock, 0); }

static double qpcMs(LONGLONG t) {
    if (g_freq.QuadPart == 0) QueryPerformanceFrequency(&g_freq);
    return (double)t * 1000.0 / (double)g_freq.QuadPart;
}
static double nowMs() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return qpcMs(t.QuadPart);
}

// Sleep most of the way, then yield-spin the last ~2 ms: with a 1 ms timer resolution (timeBeginPeriod below, and
// nanosleep under Wine) Sleep(1) takes 1-2 ms, so the real Present starts within ~0.1 ms of the target.
static void waitUntilMs(double target) {
    for (;;) {
        double left = target - nowMs();
        if (left <= 0.0) return;
        if (left > 3.0) Sleep((DWORD)(left - 2.0));
        else if (left > 2.0) Sleep(1);
        else SwitchToThread();
    }
}

// Refresh of the monitor the game window is on (the window can be moved to another display).
static int monitorRefresh(HWND hwnd) {
    if (!hwnd) return 0;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXA mi;
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoA(mon, &mi)) return 0;
    DEVMODEA dm = {};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return 0;
    return dm.dmDisplayFrequency > 1 ? (int)dm.dmDisplayFrequency : 0;
}

// Refresh for the pacer: the window's monitor, else the adapter mode / desktop (displayRefreshNow).
static int pacingHz() {
    int hz = monitorRefresh(g_deviceHwnd);
    return hz >= 20 ? hz : displayRefreshNow();
}

// Device create/reset (main thread; the render thread is not presenting): pace for the interval that is passed on.
static void pacerReset(UINT interval, int hz, const char* what) {
    if (!g_pacingWanted) return;
    pacing::Mode mode = vsyncOn(interval) ? pacing::MODE_FIFO
                        : pacing::pacesVsyncOff(g_pacingEnv) ? pacing::MODE_IMMEDIATE : pacing::MODE_OFF;
    char line[320] = "";
    pacerLock();
    g_pacer.reset(mode, hz, nowMs());
    bool active = g_pacer.mode() != pacing::MODE_OFF;
    g_pacer.takeDecision(line, sizeof(line));
    pacerUnlock();
    InterlockedExchange(&g_paceActive, active ? 1 : 0);
    InterlockedExchange(&g_holdMain, 0);  // until the first paced frame
    g_nextRefreshCheck = nowMs() + 5000.0;
    static bool timerPeriod = false;      // Sleep(1) = 1 ms on Windows (COD2O_PACING=1 tests); Wine: no effect
    if (active && !timerPeriod) timerPeriod = timeBeginPeriod(1) == TIMERR_NOERROR;
    if (mode == pacing::MODE_OFF)
        _snprintf_s(line, sizeof(line), _TRUNCATE, "vsync off is not paced (unchanged; COD2O_PACING=2 tries an even "
                    "cadence at the refresh)");
    log_info("framepacing: pacing %s at %s (%s; %s): %s", active ? "on" : "off", what,
             vsyncOn(interval) ? "vsync on: frames follow the vertical blank"
                               : "vsync off: no display clock",
             runningUnderWine() ? "Wine" : "forced by COD2O_PACING", line);
}

// Render thread, Present hook (outermost), before the real Present: wait until the pacer's target. No device lock is
// held here, so the main thread's buffer locks are not parked behind this wait. Returns the time waited.
static double paceBeforePresent() {
    double now = nowMs();
    LONG busyUs = InterlockedExchange(&g_mtBusyUs, -1);
    char line[320];
    pacerLock();
    double target = g_pacer.beforePresent(now, busyUs >= 0 ? busyUs / 1000.0 : -1.0);
    bool decided = g_pacer.takeDecision(line, sizeof(line));
    bool hold = g_pacer.holdMainThread();
    double slot = g_pacer.on() ? g_pacer.slotMs() : 0.0;
    double ref = slot > 0 ? slot : g_pacer.reportedPeriodMs();
    pacerUnlock();
    lock();
    g_refMs = ref;
    unlock();
    InterlockedExchange(&g_holdTimeoutUs, (LONG)((slot + 2.0) * 1000.0));
    InterlockedExchange(&g_holdMain, hold ? 1 : 0);
    if (decided) log_info("framepacing: pacing: %s", line);
    if (target > now) waitUntilMs(target);
    return nowMs() - now;
}

// Render thread, after the real Present returned (t0 = called, t1 = returned).
static void paceAfterPresent(LONGLONG t0, LONGLONG t1) {
    if (g_paceActive) {
        pacerLock();
        g_pacer.afterPresent(qpcMs(t0), qpcMs(t1));
        pacerUnlock();
    }
    if (g_pacingHooks) {  // hand-shake for the main thread's wait (holdForPresent)
        InterlockedIncrement(&g_presentCount);
        if (g_presentEvent) SetEvent(g_presentEvent);
    }
    // Every 5 s, after the Present (the render thread has slack here, not right before a Present): has the window
    // moved to a display with another refresh?
    double now = qpcMs(t1);
    if (g_paceActive && now >= g_nextRefreshCheck) {
        g_nextRefreshCheck = now + 5000.0;
        int hz = monitorRefresh(g_deviceHwnd);
        pacerLock();
        double rep = g_pacer.reportedPeriodMs();
        pacing::Mode mode = g_pacer.mode();
        bool moved = hz >= 20 && rep > 0 && fabs(hz - 1000.0 / rep) > 2.0;
        int oldHz = rep > 0 ? (int)(1000.0 / rep + 0.5) : 0;
        if (moved) g_pacer.reset(mode, hz, now);
        pacerUnlock();
        if (moved) log_info("framepacing: pacing: display refresh %d -> %d Hz (window on another display?): restarted", oldHz, hz);
    }
}

typedef void(__cdecl* VoidFn)();
static bool g_holdBroken = false;  // the hand-shake timed out too often: hold off for the session (fail-safe)
static LONG g_timeoutAt = -1;      // main thread: g_presentCount at the last timed-out hold

// Main thread, at the frame's clock read: wait until the Present of the frame before the one just handed over has
// returned (rc captured in FrontEndSleep), so the time is read right after a vertical blank. Bounded (slot + 2 ms).
static void holdForPresent(LONG rc) {
    LONG pc = g_presentCount;
    if (rc < 0 || pc > rc) return;  // no hand-shake yet, or that Present already returned
    if (pc == g_timeoutAt) return;  // no Present since the last timeout (minimised, loading): do not wait every frame
    LONG timeoutUs = g_holdTimeoutUs;
    if (timeoutUs <= 0) return;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    bool timeout = false;
    for (;;) {
        if (g_presentCount > rc) break;
        QueryPerformanceCounter(&t1);
        double left = timeoutUs / 1000.0 - ticksToMs(t1.QuadPart - t0.QuadPart);
        if (left <= 0) { timeout = true; break; }
        WaitForSingleObject(g_presentEvent, (DWORD)(left + 0.999));
    }
    QueryPerformanceCounter(&t1);
    InterlockedIncrement(&g_holds);
    InterlockedExchangeAdd(&g_holdUsSum, (LONG)(ticksToMs(t1.QuadPart - t0.QuadPart) * 1000.0));
    if (timeout) {
        InterlockedIncrement(&g_holdTimeouts);
        g_timeoutAt = g_presentCount;
    }
}

// ri.FrontEndSleep (main thread, end of every SMP frame, before the hand-over): runs the original wait for the
// render thread, then notes which Present the next frame's clock read has to wait for.
static void __cdecl hookFrontEndSleep() {
    QueryPerformanceCounter(&g_tFesIn);
    ((VoidFn)FN_FRONTENDSLEEP)();
    g_holdRc = g_rcCount;  // RenderCompleted of the frame before has happened (that is what FrontEndSleep waited for)
    QueryPerformanceCounter(&g_tFesOut);
    g_afterFes = true;
}

// ri.RenderCompleted (render thread, right before the frame's Present): remember how many Presents had returned.
static void __cdecl hookRenderCompleted() {
    InterlockedExchange(&g_rcCount, g_presentCount);  // before the event: FrontEndSleep returns after this
    ((VoidFn)FN_RENDERCOMPLETED)();
}

// Com_Frame's call of Com_EventLoop (main thread): the frame's time is read when it returns. All platforms record when
// that happened (game-time steps for the bench and the pacing summary); with pacing on, the first call after a
// hand-over first waits for the Present (holdForPresent) and hands the main thread's cost of the frame before to the
// pacer: its own work from the last clock read to FrontEndSleep plus FrontEndSleep -> here, without the waits.
// Com_EventLoop takes the time (the empty event's evTime) only after it processed every queued event; a server
// snapshot (20 Hz) can take milliseconds under Rosetta, so that read would come late in every such frame. With pacing
// on, the frame's time is the moment the frame started (right after the hold, on the vertical-blank cadence): the same
// clock, read earlier by the event processing time (whole ms), never earlier than the previous frame's time.
static volatile LONG g_timeShifts = 0, g_timeShiftMsSum = 0;
static int __cdecl hookFrameClock() {
    bool fresh = false;
    if (g_afterFes) {
        g_afterFes = false;
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        if (g_haveStart) {
            double busy = ticksToMs(g_tFesIn.QuadPart - g_tStart.QuadPart) + ticksToMs(t.QuadPart - g_tFesOut.QuadPart);
            if (busy >= 0) InterlockedExchange(&g_mtBusyUs, (LONG)((busy < 10000.0 ? busy : 10000.0) * 1000.0));
        }
        fresh = g_holdMain && g_presentEvent && !g_holdBroken;
        if (fresh) holdForPresent(g_holdRc);
        QueryPerformanceCounter(&g_tStart);
        g_haveStart = true;
    }
    int t = ((int(__cdecl*)())FN_COM_EVENTLOOP)();
    QueryPerformanceCounter(&g_clockQpc);  // with com_maxfps the loop may call again: the last call is the sample
    if (fresh) {
        int late = (int)(ticksToMs(g_clockQpc.QuadPart - g_tStart.QuadPart) + 0.5);
        if (late >= 1 && late < 50) {
            t -= late;
            g_clockQpc = g_tStart;
            InterlockedIncrement(&g_timeShifts);
            InterlockedExchangeAdd(&g_timeShiftMsSum, late);
        }
    }
    return t;
}

// Main thread, start of every Com_Frame (all platforms): the previous frame's time sample is final now.
static void onFrameStart() {
    LARGE_INTEGER c = g_clockQpc;
    if (!c.QuadPart || c.QuadPart == g_clockCommitted.QuadPart) return;
    if (g_clockCommitted.QuadPart) {
        double ms = ticksToMs(c.QuadPart - g_clockCommitted.QuadPart);
        if (ms > 0 && ms < 5000) {
            lock();
            g_lastGameMs = (float)ms;
            g_gameSeq++;
            if (g_paceActive) g_winGame.add(ms, g_refMs);
            unlock();
        }
    }
    g_clockCommitted = c;
}

// Pacing line after every frame-time summary (cod2o_fpslog), Wine/forced only.
static void logPacingSummary() {
    if (!g_pacingWanted || !g_paceActive) return;
    pacing::Window w;
    double p50 = 0, p90 = 0, slot, period, rep, sigma;
    bool on, fitOk;
    int fitN;
    const char* state;
    pacerLock();
    w = g_pacer.takeWindow();
    g_pacer.costQuantiles(&p50, &p90);
    state = g_pacer.stateName();
    on = g_pacer.on();
    slot = g_pacer.slotMs();
    period = g_pacer.periodMs();
    rep = g_pacer.reportedPeriodMs();
    fitOk = g_pacer.fitOk();
    sigma = g_pacer.fitSigmaMs();
    fitN = g_pacer.fitSamples();
    pacerUnlock();
    IntervalWin game, steps;
    lock();
    game = g_winGame;
    steps = g_winPresentSteps;
    g_winGame = IntervalWin();
    g_winPresentSteps = IntervalWin();
    unlock();
    LONG holds = InterlockedExchange(&g_holds, 0), timeouts = InterlockedExchange(&g_holdTimeouts, 0);
    LONG holdUs = InterlockedExchange(&g_holdUsSum, 0);
    LONG shifts = InterlockedExchange(&g_timeShifts, 0), shiftMs = InterlockedExchange(&g_timeShiftMsSum, 0);
    double ref = on ? slot : rep;
    char fit[128];
    if (fitOk) _snprintf_s(fit, sizeof(fit), _TRUNCATE, "measured %.4f ms from %d vblank-aligned Present returns, sd %.2f ms", period, fitN, sigma);
    else _snprintf_s(fit, sizeof(fit), _TRUNCATE, "reported %.3f ms", rep);
    log_info("framepacing: pacing: %s, slot %.3f ms (display period %s); last %d frames: game-time steps sd %.2f ms, "
             "%.1f%% within 10%% of %.2f ms; Present starts sd %.2f ms, %.1f%% within 10%%; pacer wait avg %.2f ms "
             "(max %.2f), wake-up %.3f ms late on avg (max %.3f); late %d, hitches %d; frame cost p50 %.1f p90 %.1f ms; "
             "main thread held %ld times, avg %.2f ms, %ld timeouts; time read at the frame start in %ld frames "
             "(avg %.1f ms before the end of the event processing)",
             state, ref, fit, w.frames, game.sd(), game.pct(), ref, steps.sd(), steps.pct(),
             w.wakeN ? w.waitSumMs / w.wakeN : 0.0, w.waitMaxMs, w.wakeN ? w.wakeErrSumMs / w.wakeN : 0.0, w.wakeErrMaxMs,
             w.late, w.hitches, p50, p90, holds, holds ? holdUs / 1000.0 / holds : 0.0, timeouts, shifts,
             shifts ? (double)shiftMs / shifts : 0.0);
    if (holds >= 10 && timeouts * 2 > holds && !g_holdBroken) {
        g_holdBroken = true;
        log_error("framepacing: pacing: the main thread's wait for the Present timed out %ld of %ld times: that wait is "
                  "off for this session (the render thread keeps pacing)", timeouts, holds);
    }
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

static void logEffective(const char* what, IDirect3DDevice9* dev, HRESULT hr) {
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
    }
    log_info("framepacing: %s effective: hr=0x%08X Windowed=%d PresentationInterval=0x%08X (%s) SwapEffect=%d BackBuffer=%ux%u "
             "fmt=%d count=%u%s",
             what, (unsigned)hr, haveEff ? (int)eff.Windowed : -1, haveEff ? eff.PresentationInterval : 0,
             haveEff ? intervalName(eff.PresentationInterval) : "n/a", haveEff ? (int)eff.SwapEffect : -1,
             haveEff ? eff.BackBufferWidth : 0, haveEff ? eff.BackBufferHeight : 0, haveEff ? (int)eff.BackBufferFormat : -1,
             haveEff ? eff.BackBufferCount : 0, haveEff ? "" : " (GetPresentParameters failed)");
}

// ================================================================ hooks
static bool hookVtableSlot(void** vt, int slot, void* hook, void** original) {
    if (vt[slot] == hook) return true;
    DWORD old;
    if (!VirtualProtect(&vt[slot], sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = vt[slot];
    vt[slot] = hook;
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
    return true;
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
    d3dguard::step("CreateDevice: display log", [&] {
        logDvars("create");
        logDisplayAndWindow(d3d, adapter, hwnd ? hwnd : (pp ? pp->hDeviceWindow : NULL));
    });
    if (g_pacingWanted && (hwnd || pp)) g_deviceHwnd = hwnd ? hwnd : pp->hDeviceWindow;
    d3dguard::step("CreateDevice: vsync fix", [&] {
        adjustMaxFps();
        fixPresentParms("device create", pp);
    });
    if (pp && g_pacingWanted)
        d3dguard::step("CreateDevice: pacing", [&] { pacerReset(pp->PresentationInterval, pacingHz(), "device create"); });
    HRESULT hr = h->create(d3d, adapter, type, hwnd, flags, pp, out);
    g_d3dDepth--;
    log_info("framepacing: CreateDevice -> hr=0x%08X", (unsigned)hr);
    d3dguard::step("CreateDevice: result log", [&] {
        logEffective("device create", (SUCCEEDED(hr) && out) ? *out : NULL, hr);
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
    if (pp && g_pacingWanted)
        d3dguard::step("Reset: pacing", [&] { pacerReset(pp->PresentationInterval, pacingHz(), "device reset"); });
    HRESULT hr = h->reset(dev, pp);
    g_d3dDepth--;
    log_info("framepacing: Reset -> hr=0x%08X", (unsigned)hr);
    d3dguard::step("Reset: result log", [&] { logEffective("device reset", dev, hr); });
    return hr;
}

// Both Present hooks: frame-time sample at entry, the pacer's wait (Wine), the real Present, its duration.
template <class RealPresent>
static HRESULT presentOuter(const char* via, RealPresent real) {
    if (g_presentDepth++ > 0) {  // wrapper -> real object: counted once
        HRESULT hr = real();
        g_presentDepth--;
        return hr;
    }
    frameTick(via);
    double paceMs = g_paceActive ? paceBeforePresent() : 0.0;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    HRESULT hr = real();
    QueryPerformanceCounter(&t1);
    if (g_pacingWanted) paceAfterPresent(t0.QuadPart, t1.QuadPart);
    recordPresent(t1.QuadPart - t0.QuadPart, paceMs);
    g_presentDepth--;
    return hr;
}

static HRESULT STDMETHODCALLTYPE hookDevicePresent(IDirect3DDevice9* dev, const RECT* a, const RECT* b, HWND w,
                                                   const RGNDATA* r) {
    const DeviceHook* h = findDeviceHook(*(void***)dev);
    if (!h) return D3DERR_INVALIDCALL;
    return presentOuter("IDirect3DDevice9::Present", [&] { return h->present(dev, a, b, w, r); });
}

static HRESULT STDMETHODCALLTYPE hookSwapPresent(IDirect3DSwapChain9* sc, const RECT* a, const RECT* b, HWND w,
                                                 const RGNDATA* r, DWORD f) {
    const SwapHook* h = findSwapHook(*(void***)sc);
    if (!h) return D3DERR_INVALIDCALL;
    return presentOuter("IDirect3DSwapChain9::Present", [&] { return h->present(sc, a, b, w, r, f); });
}

static void hookDevice(IDirect3DDevice9* dev) {
    void** vt = *(void***)dev;
    if (!findDeviceHook(vt)) {
        if (g_numDevHooks == _countof(g_devHooks)) {
            log_error("framepacing: too many device vtables, Present not hooked");
            return;
        }
        DeviceHook* h = &g_devHooks[g_numDevHooks];
        bool ok = hookVtableSlot(vt, 17 /* Present */, (void*)hookDevicePresent, (void**)&h->present) &&
                  hookVtableSlot(vt, 16 /* Reset */, (void*)hookReset, (void**)&h->reset);
        if (ok) { h->vtable = vt; g_numDevHooks++; }
        log_info("framepacing: device vtable %p hooked (Present=%s Reset=%s)", (void*)vt, ok ? "ok" : "failed", ok ? "ok" : "failed");
    }
    IDirect3DSwapChain9* sc = NULL;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        void** svt = *(void***)sc;
        if (!findSwapHook(svt) && g_numSwapHooks < _countof(g_swapHooks)) {
            SwapHook* h = &g_swapHooks[g_numSwapHooks];
            if (hookVtableSlot(svt, 3 /* Present */, (void*)hookSwapPresent, (void**)&h->present)) {
                h->vtable = svt;
                g_numSwapHooks++;
                log_info("framepacing: swap chain vtable %p hooked (Present ok)", (void*)svt);
            } else {
                log_error("framepacing: swap chain Present not hooked (%lu)", GetLastError());
            }
        }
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
    // Vtable known from an earlier Direct3DCreate9. The slot can be the original again: vid_restart reloads d3d9.dll.
    if (findD3dHook(d3d)) return vt[16] == (void*)hookCreateDevice;
    if (g_numD3dHooks == _countof(g_d3dHooks)) {
        log_error("framepacing: too many IDirect3D9 vtables, CreateDevice not hooked for %p", (void*)vt);
        return false;
    }
    D3dHook* h = &g_d3dHooks[g_numD3dHooks];
    if (hookVtableSlot(vt, 16 /* CreateDevice */, (void*)hookCreateDevice, (void**)&h->create)) {
        h->vtable = vt;
        g_numD3dHooks++;
        log_info("framepacing: CreateDevice hooked on vtable %p", (void*)vt);
        return true;
    }
    log_error("framepacing: CreateDevice not hooked (%lu)", GetLastError());
    return false;
}

void setFrameObserver(void (*fn)(double frameMs, double presentMs, double gameMs, double paceMs)) { g_frameObserver = fn; }

void pacingInfo(char* out, size_t cap) {
    if (!out || !cap) return;
    if (!g_pacingWanted) {
        _snprintf_s(out, cap, _TRUNCATE, "off (%s)", g_pacingEnv == 0 ? "COD2O_PACING=0" : "Windows");
        return;
    }
    pacerLock();
    _snprintf_s(out, cap, _TRUNCATE, "%s, slot %.3f ms", g_pacer.stateName(), g_pacer.on() ? g_pacer.slotMs() : 0.0);
    pacerUnlock();
}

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

    bool syncWindows = !mustForceGpuSyncOff(false, 3) && !mustForceGpuSyncOff(false, 0);
    bool syncWine = mustForceGpuSyncOff(true, 3) && mustForceGpuSyncOff(true, 1) && !mustForceGpuSyncOff(true, 0);
    if (syncWindows && syncWine) log_info("self-test: GPU sync choice ok (Windows and Wine)");
    else log_error("self-test: GPU sync choice wrong (Windows %s, Wine %s)", syncWindows ? "ok" : "wrong", syncWine ? "ok" : "wrong");

    // Wine vsync pacing: who gets it, and the pacer driven through the deterministic simulation of the game's two
    // threads, DXVK's device lock and a 3-image FIFO swap chain (framepacing_pacer.h), with the Mac's measured costs.
    bool policy = !pacing::wanted(false, -1) && pacing::wanted(true, -1) && !pacing::wanted(true, 0) &&
                  pacing::wanted(false, 1) && !pacing::wanted(false, 0) && pacing::wanted(false, 2) &&
                  !pacing::pacesVsyncOff(-1) && !pacing::pacesVsyncOff(1) && pacing::pacesVsyncOff(2);
    auto runSim = [](int hz, bool fifo, bool paced, double scale, bool displayPaced) {
        pacing::sim::Setup su;
        su.hz = hz;
        su.fifo = fifo;
        su.paced = paced;
        su.cScale = scale;
        su.displayPaced = displayPaced;
        return pacing::sim::run(su);
    };
    pacing::sim::Result before60 = runSim(60, true, false, 1.0, true), paced60 = runSim(60, true, true, 1.0, true);
    pacing::sim::Result before100 = runSim(100, true, false, 1.0, true), paced100 = runSim(100, true, true, 1.0, true);
    pacing::sim::Result fast100 = runSim(100, true, true, 0.5, true), off60 = runSim(60, false, true, 0.85, true);
    pacing::sim::Result off100 = runSim(100, false, true, 1.0, true), hidden60 = runSim(60, true, true, 1.0, false);
    pacing::sim::Result slow60 = runSim(60, true, true, 3.0, true);
    bool judder = before60.game.within < 50 && before60.game.sdCore > 3.0 && before100.game.within < 50;
    bool smooth60 = paced60.on && paced60.divisor == 1 && paced60.game.within > 90 && paced60.game.sdCore < 1.5 &&
                    fabs(paced60.game.mean - 1000.0 / 60) < 0.05 && paced60.latencyMs - before60.latencyMs < 1000.0 / 60;
    bool half100 = paced100.on && paced100.divisor == 2 && paced100.game.within > 90 && paced100.game.sdCore < 1.5 &&
                   fabs(paced100.game.mean - 20.0) < 0.2;
    bool full100 = fast100.on && fast100.divisor == 1 && fast100.game.within > 90;
    bool vsyncOff = off60.on && off60.game.within > 90 && fabs(off60.game.mean - 1000.0 / 60) < 0.2 && !off100.on;
    bool hidden = !hidden60.on && strstr(hidden60.decisions, "not pacing") != NULL;  // stopped by itself
    bool paused = !slow60.on;
    log_info("self-test: wine vsync pacing simulation (Mac main-thread costs from Peter's replay, 3-image FIFO): "
             "60 Hz before: game steps %.1f%% within 10%% of 16.67 ms, sd %.2f ms (core %.2f), screen-vs-game step "
             "mismatch sd %.2f ms; paced: %s, %.1f%% within, sd %.2f ms (core %.2f), mismatch sd %.2f ms, latency %+.1f ms; "
             "100 Hz before %.1f%% within 10%% of 10 ms, paced every %d. vblank %.1f%% within 10%% of %.2f ms; faster "
             "machine at 100 Hz every %d. vblank %.1f%%; vsync off (COD2O_PACING=2) 60 Hz %s %.1f%%, 100 Hz %s; "
             "Present not waiting for the display: pacing %s; 3x slower: %s",
             before60.game.within, before60.game.sd, before60.game.sdCore, before60.mismatchSd,
             paced60.on ? "every vblank" : "off", paced60.game.within, paced60.game.sd, paced60.game.sdCore,
             paced60.mismatchSd, paced60.latencyMs - before60.latencyMs, before100.game.within, paced100.divisor,
             paced100.game.within, paced100.refMs, fast100.divisor, fast100.game.within,
             off60.on ? "even cadence" : "uncapped", off60.game.within, off100.on ? "capped" : "uncapped",
             hidden60.on ? "still on" : "stopped by itself", slow60.on ? "still pacing" : "paused");
    if (policy && judder && smooth60 && half100 && full100 && vsyncOff && hidden && paused)
        log_info("self-test: wine vsync pacing ok (Wine on, Windows off, COD2O_PACING 0/1/2; 23/10 judder before, "
                 "even steps after; 1/2 refresh when the cost does not fit; off by itself when Present does not wait "
                 "for the display; vsync off (COD2O_PACING=2 only) capped only when it fits)");
    else
        log_error("self-test: wine vsync pacing wrong (policy %d, judder before %d, 60 Hz %d, 100 Hz half %d, 100 Hz "
                  "full %d, vsync off %d, hidden %d, paused %d)", policy, judder, smooth60, half100, full100, vsyncOff,
                  hidden, paused);
}

// Wine vsync pacing: policy (COD2O_PACING) and the hooks. The refimport table the exe gives the renderer is built from
// immediates (0x410210..), so patching two of them routes ri.FrontEndSleep / ri.RenderCompleted through us at every
// renderer load (vid_restart included); that only happens when pacing is wanted (Wine, or COD2O_PACING=1/2 for tests).
// The frame clock hook (Com_EventLoop call in Com_Frame) is in on every platform: there it only measures the game-time
// steps for the bench (game_ms) and passes the call through; it waits only while the pacer is on.
static void installPacing() {
    char env[16] = "";
    if (GetEnvironmentVariableA("COD2O_PACING", env, sizeof(env)) > 0) g_pacingEnv = atoi(env);
    const bool wine = runningUnderWine();
    g_pacingWanted = pacing::wanted(wine, g_pacingEnv);
    bool clock = patch::call("frame clock: Com_EventLoop in Com_Frame -> hook", CALL_FRAME_CLOCK,
                             (void*)hookFrameClock, FN_COM_EVENTLOOP);
    if (!patch::dryRun()) g_clockHook = clock;
    if (g_pacingWanted || patch::dryRun()) {
        bool fes = patch::u32("pacing: ri.FrontEndSleep -> hook", IMM_FRONTENDSLEEP, (uint32_t)FN_FRONTENDSLEEP,
                              (uint32_t)(uintptr_t)hookFrontEndSleep);
        bool rc = patch::u32("pacing: ri.RenderCompleted -> hook", IMM_RENDERCOMPLETED, (uint32_t)FN_RENDERCOMPLETED,
                             (uint32_t)(uintptr_t)hookRenderCompleted);
        if (!patch::dryRun()) {
            g_pacingHooks = fes && rc && g_clockHook;
            if (g_pacingHooks) g_presentEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
        }
    }
    if (patch::dryRun()) return;
    if (g_pacingWanted)
        log_info("framepacing: vsync pacing wanted (%s); main-thread hand-over hooks %s; decided per device: vsync on = "
                 "frames on the vertical blank, vsync off = %s",
                 g_pacingEnv == 1 ? "COD2O_PACING=1" : g_pacingEnv == 2 ? "COD2O_PACING=2" : "Wine; COD2O_PACING=0 turns it off",
                 g_pacingHooks ? "in" : "NOT in (render-thread pacing only)",
                 pacing::pacesVsyncOff(g_pacingEnv) ? "even cadence if the frame cost fits the refresh (evaluation)"
                                                    : "unchanged (not paced)");
    else
        log_info("framepacing: vsync pacing off (%s)", g_pacingEnv == 0 ? "COD2O_PACING=0" : "Windows; COD2O_PACING=1 forces it");
}

void install() {
    g_modStart = GetTickCount();
    installPacing();
    hooks::onFrame(onFrameStart);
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
