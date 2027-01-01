// Fixes inside gfx_d3d_mp_x86_s.dll (patched right after the DLL is loaded, before R_Init).
//  - windowed mode allowed (r_fullscreen was read-only), borderless when the window size
//    equals the monitor size, a windowed size larger than the monitor is clamped to the
//    current display as a borderless window (stale r_mode on macOS/Wine), windows never
//    created off-screen
//  - started by TwoFly on macOS (TWOFLY_MAC=1) with r_fullscreen 0: always a borderless window
//    covering the current monitor at its size, whatever r_mode / r_customMode say (fix 39)
//  - lost-device recovery only on the main thread (alt-tab crash with r_smp_backend)
//  - display mode list trimmed to the 256 entries the renderer can hold, so the native
//    resolution of high-refresh monitors is not cut off
#include <windows.h>
#include <stdio.h>
#include <d3d9.h>
#include <algorithm>
#include <vector>

#include "mod.h"
#include "d3dguard.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

using namespace cod2;

namespace mod_renderer {

static uintptr_t g_gfx = 0;

// TwoFly on macOS. TwoFly.sh (twofly/macos) exports TWOFLY_MAC=1 for every Wine process it starts; TwoFly.exe ->
// CoD2Online.exe -> prelauncher -> launcher -> CoD2MP_s.exe inherit it unchanged (the launcher and the prelauncher
// pass their whole environment on, see ChildEnvironment / SessionEnv). It is the robust signal for "this window is on
// a Mac through TwoFly": it says where the game runs, independent of the settings TwoFly passes (TWOFLY_COD2_SETTINGS
// only says r_fullscreen=0, which the r_fullscreen dvar below already reflects, and a player could set that himself).
bool twoflyMac() {
    static int cached = -1;
    if (cached < 0) {
        char v[8];
        DWORD n = GetEnvironmentVariableA("TWOFLY_MAC", v, sizeof(v));
        cached = (n == 1 && v[0] == '1') ? 1 : 0;
    }
    return cached == 1;
}

// What a windowed start does with its requested client size on a display of monW x monH:
//  - started by TwoFly on macOS (displaySize) -> ALWAYS the display's size as a borderless monitor-filling window,
//    whatever the request was: the request comes from r_mode / r_customMode, and a configured r_mode that is not a
//    mode of the current display (Peter's "3440x1440" of the external ultrawide on the 1470x956 internal panel) is
//    replaced by the engine with the first (narrowest) mode of the display's list BEFORE this function sees it
//    (Dvar_RegisterEnum in R_EnumDisplayModes, gfx+0x12430 -> reset value index 0; 960x600 on that panel): a small
//    window with a title bar that fits, so the "larger than the display" clamp below never triggered (fix 39);
//  - the request fits and equals the display -> borderless popup at the monitor origin (as before);
//  - the request fits but is smaller        -> normal window with a title bar (as before);
//  - the request does NOT fit (wider or taller than the display: e.g. a stale r_mode "2560x1664" on a
//    1470x956 Wine desktop on a MacBook Retina, where macOS shrinks only the window and the back buffer stays
//    at 2560x1664 -> the picture is drawn in a small corner) -> the display's size as a borderless
//    monitor-filling window. Client size, window, back buffer, viewport and vidConfig then all have the
//    display's size (p is the same parms struct R_CreateDevice and R_SetVidInfo read afterwards).
// Plain integers, so the self-test covers the decision without a monitor.
enum WindowedWhy { WW_FITS, WW_EQUALS, WW_LARGER, WW_TWOFLY_MAC, WW_NO_MONITOR };
struct WindowedPlan {
    int width, height;
    bool borderless;  // WS_POPUP at the monitor origin
    bool clamped;     // requested size was replaced by the display size
    WindowedWhy why;
};

static WindowedPlan planWindowed(int reqW, int reqH, int monW, int monH, bool displaySize) {
    if (monW <= 0 || monH <= 0) return {reqW, reqH, false, false, WW_NO_MONITOR};  // no monitor info: leave it alone
    if (displaySize) return {monW, monH, true, reqW != monW || reqH != monH, WW_TWOFLY_MAC};
    if (reqW > monW || reqH > monH) return {monW, monH, true, true, WW_LARGER};
    if (reqW == monW && reqH == monH) return {reqW, reqH, true, false, WW_EQUALS};
    return {reqW, reqH, false, false, WW_FITS};
}

// "3440x1440" (the r_mode of the config), "960x600 (r_customMode)", or the request itself when nothing was configured.
static void configuredText(char* out, size_t cap, int reqW, int reqH) {
    char custom[32] = "", mode[32] = "";
    mod_widescreen::configuredResolution(custom, sizeof(custom), mode, sizeof(mode));
    if (custom[0]) _snprintf_s(out, cap, _TRUNCATE, "%s (r_customMode)", custom);
    else if (mode[0]) _snprintf_s(out, cap, _TRUNCATE, "%s", mode);
    else _snprintf_s(out, cap, _TRUNCATE, "%dx%d", reqW, reqH);
}

// The windowed decision as one log text ("1470x956 borderless (TwoFly on macOS: display size, configured 3440x1440)").
// configured: what the player configured (configuredText), only used for the TwoFly-on-macOS text.
static void describePlan(char* out, size_t cap, const WindowedPlan& plan, int reqW, int reqH, int monW, int monH,
                         const char* configured) {
    switch (plan.why) {
        case WW_TWOFLY_MAC:
            if (configured && configured[0])
                _snprintf_s(out, cap, _TRUNCATE, "%dx%d borderless (TwoFly on macOS: display size, configured %s)",
                            plan.width, plan.height, configured);
            else
                _snprintf_s(out, cap, _TRUNCATE, "%dx%d borderless (TwoFly on macOS: display size, requested %dx%d)",
                            plan.width, plan.height, reqW, reqH);
            break;
        case WW_LARGER:
            _snprintf_s(out, cap, _TRUNCATE, "%dx%d borderless (requested %dx%d does not fit the display %dx%d)",
                        plan.width, plan.height, reqW, reqH, monW, monH);
            break;
        case WW_EQUALS:
            _snprintf_s(out, cap, _TRUNCATE, "%dx%d borderless", plan.width, plan.height);
            break;
        default:
            _snprintf_s(out, cap, _TRUNCATE, "%dx%d windowed", plan.width, plan.height);
            break;
    }
}

// ================================================================ window creation
// Replaces R_CreateWindow (gfx+0x12A80, parms in esi, returns bool in al). Same window
// class/title/styles as the original, plus: borderless window when windowed at monitor
// resolution, a larger windowed request clamped to the display (borderless), and saved
// positions outside every monitor are moved to the primary monitor.
static bool __cdecl createWindow(gfx::WindowParms* p) {
    // The stock R_SetWndParms (gfx+0x12C50) always sets fullscreen = 1, whatever r_fullscreen says. The same parms
    // (esi) then go to the device creation, so setting the flag here also makes the D3D device windowed.
    dvar_t* fs = Dvar_FindVar("r_fullscreen");
    if (fs && fs->type == 0 /* bool */ && !fs->current.boolean) p->fullscreen = 0;
    const int reqW = p->width, reqH = p->height;
    const bool macDisplay = !p->fullscreen && twoflyMac();   // TwoFly on macOS, windowed: always the display size
    if (mod_testmode::active()) {  // background tests: never fullscreen, never on a monitor, never activated
        if (!p->fullscreen) {
            // The decision a visible window would get on the monitor at the saved position (logged). Started by TwoFly
            // on macOS the offscreen window gets that display size too, so a test sees the back buffer, viewport and
            // aspect ratio follow it; otherwise it keeps the requested size (as before).
            POINT pt = {p->x, p->y};
            MONITORINFO mi = {sizeof(mi)};
            int monW = 0, monH = 0;
            if (GetMonitorInfoA(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) {
                monW = mi.rcMonitor.right - mi.rcMonitor.left;
                monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
            }
            WindowedPlan plan = planWindowed(reqW, reqH, monW, monH, macDisplay);
            char text[192], conf[64];
            configuredText(conf, sizeof(conf), reqW, reqH);
            describePlan(text, sizeof(text), plan, reqW, reqH, monW, monH, conf);
            if (macDisplay && plan.why == WW_TWOFLY_MAC) {
                p->width = plan.width;
                p->height = plan.height;
            }
            log_info("window plan (test mode): %s; %s", text,
                     macDisplay && plan.why == WW_TWOFLY_MAC ? "this size is used for the offscreen window"
                                                             : "the offscreen window keeps the requested size");
        }
        p->fullscreen = 0;
        mod_testmode::offscreenPosition(&p->x, &p->y);
        RECT r = {0, 0, p->width, p->height};
        AdjustWindowRectEx(&r, WS_POPUP, FALSE, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
        HWND hwnd = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, "CoD2", "Call of Duty 2 Multiplayer", WS_POPUP,
                                    p->x, p->y, r.right - r.left, r.bottom - r.top, NULL, NULL, GetModuleHandleA(NULL), NULL);
        p->hwnd = hwnd;
        log_info("game window created: %dx%d offscreen at (%d, %d) (test mode)", p->width, p->height, p->x, p->y);
        return hwnd != NULL;
    }
    int monW = 0, monH = 0;
    WindowedPlan plan = {reqW, reqH, false, false, WW_NO_MONITOR};
    DWORD exStyle, style;
    if (p->fullscreen) {
        Com_Printf("Attempting %i x %i fullscreen with 32 bpp at %i hz\n", p->width, p->height, p->hz);
        exStyle = WS_EX_TOPMOST;
        style = WS_POPUP;
    } else {
        exStyle = 0;
        style = WS_CAPTION | WS_SYSMENU;
        POINT pt = {p->x, p->y};
        MONITORINFO mi = {sizeof(mi)};
        if (GetMonitorInfoA(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) {
            monW = mi.rcMonitor.right - mi.rcMonitor.left;
            monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
            plan = planWindowed(reqW, reqH, monW, monH, macDisplay);
            if (plan.why == WW_TWOFLY_MAC || plan.clamped) {
                // TwoFly on macOS (always), or a windowed request larger than the display: the current display's
                // size for the window and the back buffer, as a borderless monitor-filling window (no title bar,
                // nothing for the OS to shrink).
                p->width = plan.width;
                p->height = plan.height;
                p->x = mi.rcMonitor.left;
                p->y = mi.rcMonitor.top;
                style = WS_POPUP;
                if (plan.why == WW_TWOFLY_MAC)
                    Com_Printf("Attempting %i x %i borderless window at (%i, %i) (TwoFly on macOS: the display size)\n",
                               p->width, p->height, p->x, p->y);
                else
                    Com_Printf("Attempting %i x %i borderless window at (%i, %i) (requested %i x %i does not fit the "
                               "display)\n", p->width, p->height, p->x, p->y, reqW, reqH);
            } else if (plan.borderless) {
                style = WS_POPUP;  // borderless "fullscreen window": instant alt-tab
                p->x = mi.rcMonitor.left;
                p->y = mi.rcMonitor.top;
                Com_Printf("Attempting %i x %i borderless window at (%i, %i)\n", p->width, p->height, p->x, p->y);
            } else {
                Com_Printf("Attempting %i x %i window at (%i, %i)\n", p->width, p->height, p->x, p->y);
            }
        } else {
            Com_Printf("Attempting %i x %i window at (%i, %i)\n", p->width, p->height, p->x, p->y);
        }
    }

    RECT r = {0, 0, p->width, p->height};
    AdjustWindowRectEx(&r, style, FALSE, exStyle);
    int w = r.right - r.left, h = r.bottom - r.top;

    if (!p->fullscreen) {
        RECT wr = {p->x, p->y, p->x + w, p->y + h};
        if (!MonitorFromRect(&wr, MONITOR_DEFAULTTONULL)) {  // e.g. -32000 saved from a minimized window
            POINT origin = {0, 0};
            MONITORINFO mi = {sizeof(mi)};
            GetMonitorInfoA(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi);
            p->x = mi.rcWork.left;
            p->y = mi.rcWork.top;
            log_info("window position was off-screen, moved to (%d, %d)", p->x, p->y);
        }
    }

    HWND hwnd = CreateWindowExA(exStyle, "CoD2", "Call of Duty 2 Multiplayer", style, p->x, p->y, w, h, NULL, NULL,
                                GetModuleHandleA(NULL), NULL);
    p->hwnd = hwnd;
    if (!hwnd) {
        Com_Printf("Couldn't create a window.\n");
        log_error("CreateWindowExA failed (%lu)", GetLastError());
        return false;
    }
    Com_Printf("Game window successfully created.\n");
    if (p->fullscreen) {
        log_info("game window created: %dx%d fullscreen", p->width, p->height);
    } else {
        char text[192], conf[64];
        configuredText(conf, sizeof(conf), reqW, reqH);
        if (plan.why == WW_NO_MONITOR) _snprintf_s(text, sizeof(text), _TRUNCATE, "%dx%d windowed", p->width, p->height);
        else describePlan(text, sizeof(text), plan, reqW, reqH, monW, monH, conf);
        log_info("game window created: %s", text);
    }
    return true;
}

static __declspec(naked) void thunkCreateWindow() {
    __asm {
        push esi
        call createWindow
        add esp, 4
        ret
    }
}

// ================================================================ lost device
// IDirect3DDevice9::Reset fails with D3DERR_INVALIDCALL on any thread except the one that
// owns the window. With the render thread (r_smp_backend 1) an alt-tab could therefore end
// in "DirectX encountered an unrecoverable error". Skip recovery on the render thread; the
// device stays flagged lost and the main thread resets it on its next frame.
// Reference (reimplemented): CoD2x window.cpp R_RecoverLostDevice.
static bool __cdecl recoverLostDevice() {
    if (!isMainThread()) return false;
    return ((bool(__cdecl*)())(g_gfx + gfx::RVA_FN_RECOVERLOST))();
}

// ================================================================ display mode list
// R_EnumDisplayModes keeps at most 256 X8R8G8B8 modes in a static table (gfx+0x12460) and
// silently drops the rest. Windows 10/11 report every resolution at every refresh rate
// (plus scaled modes), so on 144/165/240 Hz monitors the list easily exceeds 256 and the
// highest resolutions - usually the native one - disappear from the menu. IDirect3D9 is
// wrapped so the renderer sees a trimmed list.
typedef IDirect3D9*(WINAPI* Direct3DCreate9Fn)(UINT);
static Direct3DCreate9Fn g_direct3DCreate9 = NULL;

typedef UINT(STDMETHODCALLTYPE* GetAdapterModeCountFn)(IDirect3D9*, UINT, D3DFORMAT);
typedef HRESULT(STDMETHODCALLTYPE* EnumAdapterModesFn)(IDirect3D9*, UINT, D3DFORMAT, UINT, D3DDISPLAYMODE*);
// Originals per patched vtable. More than one vtable gets patched when an overlay wraps IDirect3D9: the Steam
// overlay (gameoverlayrenderer.dll, loaded by SteamAPI_Init after the first renderer start) returns its own wrapper
// object from Direct3DCreate9 on the next vid_restart, whose methods forward to the real d3d9 object. Until 0.1.2 a
// single pair of globals held "the" originals: the second patch overwrote them with the overlay's forwarders, the
// forwarder called the (patched) real object, which re-entered our hook and called the forwarder again with the real
// object - read as a wrapper -> access violation in gameoverlayrenderer.dll+0x756F9 on every resolution change
// (vid_restart) with the Steam overlay on. Now each vtable keeps its own originals, and a call that re-enters the
// hook (wrapper -> real object) goes straight to the original of that object.
struct ModeHook {
    void** vtable;
    GetAdapterModeCountFn count;
    EnumAdapterModesFn enumModes;
};
static ModeHook g_modeHooks[8];
static int g_numModeHooks = 0;
static int g_modeDepth = 0;  // > 0 while our hook runs: nested calls (wrapper -> real object) pass straight through

static const ModeHook* findModeHook(IDirect3D9* d3d) {
    void** vt = *(void***)d3d;
    for (int i = 0; i < g_numModeHooks; i++)
        if (g_modeHooks[i].vtable == vt) return &g_modeHooks[i];
    // Unknown vtable with our pointers in it (e.g. a copy made by some other hook after we patched): use the
    // originals of d3d9.dll's own table if we have them.
    HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
    for (int i = 0; i < g_numModeHooks && d3d9; i++) {
        HMODULE owner = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)g_modeHooks[i].vtable, &owner) && owner == d3d9)
            return &g_modeHooks[i];
    }
    return NULL;
}

static std::vector<D3DDISPLAYMODE> g_modes;
static UINT g_modesAdapter = ~0u;
static D3DFORMAT g_modesFormat = D3DFMT_UNKNOWN;

static void buildModes(IDirect3D9* d3d, const ModeHook* h, UINT adapter, D3DFORMAT fmt) {
    g_modes.clear();
    g_modesAdapter = adapter;
    g_modesFormat = fmt;
    g_modeDepth++;
    UINT n = h->count(d3d, adapter, fmt);
    std::vector<D3DDISPLAYMODE> all;
    for (UINT i = 0; i < n; i++) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(h->enumModes(d3d, adapter, fmt, i, &m)) && m.Width >= 640 && m.Height >= 480)
            all.push_back(m);
    }
    D3DDISPLAYMODE desk = {};
    d3d->GetAdapterDisplayMode(adapter, &desk);
    g_modeDepth--;
    if (all.size() <= (size_t)gfx::MAX_DISPLAY_MODES) {
        g_modes = all;
        log_info("display modes (adapter %u): %u, no trimming needed", adapter, (unsigned)all.size());
        return;
    }

    // 1) per resolution keep 60 Hz, the desktop rate and the highest rate
    std::vector<D3DDISPLAYMODE> kept;
    for (const D3DDISPLAYMODE& m : all) {
        UINT maxHz = 0;
        for (const D3DDISPLAYMODE& o : all)
            if (o.Width == m.Width && o.Height == m.Height && o.RefreshRate > maxHz) maxHz = o.RefreshRate;
        if (m.RefreshRate == 60 || m.RefreshRate == desk.RefreshRate || m.RefreshRate == maxHz) kept.push_back(m);
    }
    // 2) still too many: drop the smallest resolutions
    while (kept.size() > (size_t)gfx::MAX_DISPLAY_MODES) {
        auto smallest = std::min_element(kept.begin(), kept.end(), [](const D3DDISPLAYMODE& a, const D3DDISPLAYMODE& b) {
            return (UINT64)a.Width * a.Height < (UINT64)b.Width * b.Height;
        });
        UINT w = smallest->Width, h = smallest->Height;
        kept.erase(std::remove_if(kept.begin(), kept.end(),
                                  [&](const D3DDISPLAYMODE& m) { return m.Width == w && m.Height == h; }),
                   kept.end());
    }
    g_modes = kept;
    log_info("display modes (adapter %u): %u reported, trimmed to %u (renderer limit %d)", adapter,
             (unsigned)all.size(), (unsigned)kept.size(), gfx::MAX_DISPLAY_MODES);
}

// If building the list faults, the game gets d3d9's own untrimmed list from then on (the renderer keeps the first 256).
static bool g_modesFailed = false;

static void buildModesGuarded(IDirect3D9* d3d, const ModeHook* h, UINT adapter, D3DFORMAT fmt) {
    log_info("d3d: display modes enter (adapter %u, fmt %d)", adapter, (int)fmt);
    int depth = g_modeDepth;
    if (d3dguard::step("display mode list", [&] { buildModes(d3d, h, adapter, fmt); })) return;
    g_modeDepth = depth;
    g_modesFailed = true;
}

static UINT STDMETHODCALLTYPE hookGetAdapterModeCount(IDirect3D9* d3d, UINT adapter, D3DFORMAT fmt) {
    const ModeHook* h = findModeHook(d3d);
    if (!h) {  // cannot happen with the table above; never guess an original
        log_error("display modes: unknown IDirect3D9 vtable %p, no modes", (void*)*(void***)d3d);
        return 0;
    }
    if (g_modeDepth > 0) return h->count(d3d, adapter, fmt);  // wrapper -> real object: the real list
    if (!g_modesFailed) buildModesGuarded(d3d, h, adapter, fmt);
    if (g_modesFailed) return h->count(d3d, adapter, fmt);
    return (UINT)g_modes.size();
}

static HRESULT STDMETHODCALLTYPE hookEnumAdapterModes(IDirect3D9* d3d, UINT adapter, D3DFORMAT fmt, UINT i,
                                                      D3DDISPLAYMODE* out) {
    const ModeHook* h = findModeHook(d3d);
    if (!h) {
        log_error("display modes: unknown IDirect3D9 vtable %p", (void*)*(void***)d3d);
        return D3DERR_INVALIDCALL;
    }
    if (g_modeDepth > 0) return h->enumModes(d3d, adapter, fmt, i, out);
    if (!g_modesFailed && (adapter != g_modesAdapter || fmt != g_modesFormat)) buildModesGuarded(d3d, h, adapter, fmt);
    if (g_modesFailed) return h->enumModes(d3d, adapter, fmt, i, out);
    if (!out || i >= g_modes.size()) return D3DERR_INVALIDCALL;
    *out = g_modes[i];
    return D3D_OK;
}

// The two slots are patched in the object's own vtable (d3d9.dll's, or an overlay's wrapper table). A private copy
// of the table (17 IDirect3D9 methods) crashed: the object is really an IDirect3D9Ex and d3d9.dll calls its own
// methods past slot 16 through the object's vtable (call to NULL in d3d9.dll, observed 2026-12-10, Windows 11).
static bool hookModeVtable(IDirect3D9* d3d) {
    void** vt = *(void***)d3d;
    if (vt[6] == (void*)hookGetAdapterModeCount && vt[7] == (void*)hookEnumAdapterModes) return true;  // patched before
    ModeHook* h = NULL;
    for (int i = 0; i < g_numModeHooks && !h; i++)
        if (g_modeHooks[i].vtable == vt) h = &g_modeHooks[i];  // same address again, e.g. d3d9.dll reloaded
    if (!h && g_numModeHooks == _countof(g_modeHooks)) {
        log_error("display modes: too many IDirect3D9 vtables, list not trimmed for %p", (void*)vt);
        return false;
    }
    DWORD old;
    if (!VirtualProtect(&vt[6], 2 * sizeof(void*), PAGE_READWRITE, &old)) {
        log_error("display modes: IDirect3D9 vtable not writable (%lu), list not trimmed", GetLastError());
        return false;
    }
    if (!h) h = &g_modeHooks[g_numModeHooks++];
    h->vtable = vt;
    h->count = (GetAdapterModeCountFn)vt[6];
    h->enumModes = (EnumAdapterModesFn)vt[7];
    vt[6] = (void*)hookGetAdapterModeCount;
    vt[7] = (void*)hookEnumAdapterModes;
    VirtualProtect(&vt[6], 2 * sizeof(void*), old, &old);
    HMODULE owner = NULL;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)vt, &owner))
        GetModuleFileNameA(owner, name, sizeof(name));
    const char* base = strrchr(name, '\\');
    log_info("display modes: IDirect3D9 vtable %p (%s) hooked", (void*)vt, base ? base + 1 : name);
    return true;
}

static IDirect3D9* WINAPI hookDirect3DCreate9(UINT sdk) {
    // Step log: the last line in cod2online.log tells whether a start-up crash is inside d3d9 or in our hooks.
    log_info("d3d: Direct3DCreate9(sdk %u) enter", sdk);
    d3dguard::step("Direct3DCreate9: DEP", [] { mod_wine_dep::keepDepOn(); });  // Wine only, idempotent (FIXES #34)
    IDirect3D9* d3d = g_direct3DCreate9(sdk);
    log_info("d3d: Direct3DCreate9 -> %p", (void*)d3d);
    d3d = mod_testmode::wrapDirect3D(d3d);  // tests only: simulates the Steam overlay's wrapper
    if (!d3d) return NULL;
    // Each hook is optional: if one faults, the game goes on with the object as d3d9 returned it.
    bool modes = false, create = false;
    d3dguard::step("display mode hook", [&] { modes = hookModeVtable(d3d); });
    // vsync fix + frame-time log: hooks CreateDevice on the same vtable
    d3dguard::step("CreateDevice hook", [&] { create = mod_framepacing::onDirect3D(d3d); });
    if (modes && create) log_info("d3d: hooks installed (modes+CreateDevice)");
    else log_info("d3d: hooks incomplete (modes=%s CreateDevice=%s)", modes ? "yes" : "no", create ? "yes" : "no");
    return d3d;
}

// ================================================================ install
// RVA of the IAT slot of dll!func in a mapped image (0 if not imported).
static uintptr_t importSlotRva(HMODULE module, const char* dll, const char* func) {
    BYTE* base = (BYTE*)module;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return 0;
    for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp((const char*)(base + d->Name), dll) != 0) continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        for (DWORD i = 0; names[i].u1.AddressOfData; i++) {
            if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + names[i].u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, func) == 0) return d->FirstThunk + i * sizeof(IMAGE_THUNK_DATA);
        }
    }
    return 0;
}

// ================================================================ anti-aliasing: the world is gone (FIXES 53)
// The view starts with a Clear. With soft smoke (r_zFeather) or shadows (sc_enable) on the renderer clears only the colour
// when the quality level of the anti-aliasing is not 0: it takes the depth of an earlier pass to be there already. That pass
// has its own depth buffer (no samples), so the multisampled one is never cleared, nothing passes the depth test, and the
// glow makes the empty picture white. The renderer takes the highest level the driver has: 0 on NVIDIA now, 2 at 4x on AMD.
// The four places below test that level. Now they always take the way of level 0: clear colour, depth and stencil. The
// samples and the level itself stay as they were.
struct ClearBranch { uintptr_t rva; uint8_t len; uint8_t from[5], to[5]; };
static const ClearBranch CLEAR_BRANCHES[] = {
    {0x00024DB8, 5, {0x85, 0xC0, 0x56, 0x74, 0x2E}, {0x85, 0xC0, 0x56, 0xEB, 0x2E}},  // test eax,eax / push esi / je -> jmp
    {0x000250E6, 4, {0x85, 0xC0, 0x74, 0x26}, {0x85, 0xC0, 0xEB, 0x26}},              // test eax,eax / je -> jmp
    {0x000251C8, 4, {0x85, 0xC0, 0x74, 0x26}, {0x85, 0xC0, 0xEB, 0x26}},
    {0x000253C5, 4, {0x85, 0xC0, 0x74, 0x26}, {0x85, 0xC0, 0xEB, 0x26}},
};
static const char* g_aaWay = "";  // for the log line of the device

static void fixAntiAliasing() {
    char t[4] = "";  // test mode only: COD2O_TEST_AAFIX=0 leaves the renderer as it was, to show the fault
    if (mod_testmode::active() && GetEnvironmentVariableA("COD2O_TEST_AAFIX", t, sizeof(t)) == 1 && t[0] == '0') {
        g_aaWay = "the game's own (test)";
        return;
    }
    // Before R_Init, on each load (including reloads at the same address). A partial match is not a known image.
    g_aaWay = "NOT fixed";
    bool original = true, installed = true;
    for (const ClearBranch& b : CLEAR_BRANCHES) {
        original &= patch::matches(g_gfx + b.rva, b.from, b.len);
        installed &= patch::matches(g_gfx + b.rva, b.to, b.len);
        if (patch::dryRun()) patch::bytes("depth clear with anti-aliasing", g_gfx + b.rva, b.from, b.to, b.len);
    }
    if (!original && !installed) {
        log_error("aa: NOT fixed, unexpected or mixed renderer bytes; no changes made");
        return;
    }
    if (patch::dryRun()) return;
    if (!installed) {
        // Make every site writable before changing any code. Unwind in reverse: three sites share a page.
        DWORD old[_countof(CLEAR_BRANCHES)];
        size_t n = 0;
        for (const ClearBranch& b : CLEAR_BRANCHES) {
            if (!VirtualProtect((void*)(g_gfx + b.rva), b.len, PAGE_EXECUTE_READWRITE, &old[n])) {
                log_error("aa: NOT fixed, VirtualProtect at +0x%X failed (%lu); no changes made", (unsigned)b.rva, GetLastError());
                break;
            }
            ++n;
        }
        installed = n == _countof(CLEAR_BRANCHES);
        if (installed) {
            for (const ClearBranch& b : CLEAR_BRANCHES) memcpy((void*)(g_gfx + b.rva), b.to, b.len);
            if (!FlushInstructionCache(GetCurrentProcess(), NULL, 0)) {
                log_error("aa: NOT fixed, FlushInstructionCache failed (%lu); reverting", GetLastError());
                for (const ClearBranch& b : CLEAR_BRANCHES) memcpy((void*)(g_gfx + b.rva), b.from, b.len);
                FlushInstructionCache(GetCurrentProcess(), NULL, 0);
                installed = false;
            }
        }
        while (n) {
            const ClearBranch& b = CLEAR_BRANCHES[--n];
            DWORD ignored;
            if (!VirtualProtect((void*)(g_gfx + b.rva), b.len, old[n], &ignored))
                log_error("aa: restoring page protection at +0x%X failed (%lu)", (unsigned)b.rva, GetLastError());
        }
    }
    if (installed) g_aaWay = "full clear";
}

// Called by the guarded CreateDevice result log, not per frame. Never read renderer globals for diagnostics.
void logAA(IDirect3D9* d3d, unsigned adapter, unsigned type, unsigned quality) {
    D3DADAPTER_IDENTIFIER9 id = {};
    HRESULT hr = d3d->GetAdapterIdentifier(adapter, 0, &id);
    id.Description[sizeof(id.Description) - 1] = id.Driver[sizeof(id.Driver) - 1] = 0;
    log_info("aa: GPU \"%s\" vendor 0x%04X device 0x%04X driver %s %u.%u.%u.%u (adapter %u, hr=0x%08X), anti-aliasing %ux "
             "quality %u, depth clear: %s",
             id.Description, (unsigned)id.VendorId, (unsigned)id.DeviceId, id.Driver, HIWORD(id.DriverVersion.HighPart),
             LOWORD(id.DriverVersion.HighPart), HIWORD(id.DriverVersion.LowPart), LOWORD(id.DriverVersion.LowPart), adapter,
             (unsigned)hr, type ? type : 1u, quality, g_aaWay);
}

static void onGfxLoaded(HMODULE module) {
    g_gfx = (uintptr_t)module;

    // r_fullscreen: ROM|RENDERER -> ARCHIVE|LATCH|CHANGEABLE_RESET|RENDERER (windowed mode)
    patch::u32("r_fullscreen flags", g_gfx + gfx::RVA_R_FULLSCREEN_FLAGS, 0x2040,
               DVAR_ARCHIVE | DVAR_LATCH | DVAR_CHANGEABLE_RESET | DVAR_RENDERER);

    patch::call("R_CreateWindow", g_gfx + gfx::RVA_CALL_CREATEWINDOW, (void*)thunkCreateWindow,
                g_gfx + gfx::RVA_FN_CREATEWINDOW);
    patch::call("R_RecoverLostDevice", g_gfx + gfx::RVA_CALL_RECOVERLOST, (void*)recoverLostDevice,
                g_gfx + gfx::RVA_FN_RECOVERLOST);
    fixAntiAliasing();

    uintptr_t slot = g_gfx + gfx::RVA_IAT_DIRECT3DCREATE9;
    if (patch::dryRun()) {  // self-test on an unbound image: check the import table instead
        if (importSlotRva(module, "d3d9.dll", "Direct3DCreate9") == gfx::RVA_IAT_DIRECT3DCREATE9)
            log_info("self-test: Direct3DCreate9 import slot ok");
        else
            log_error("self-test: Direct3DCreate9 import slot mismatch");
        return;
    }
    FARPROC real = GetProcAddress(GetModuleHandleA("d3d9.dll"), "Direct3DCreate9");
    if (real && *(uintptr_t*)slot == (uintptr_t)real) {
        g_direct3DCreate9 = (Direct3DCreate9Fn)real;
        patch::u32("Direct3DCreate9 import", slot, (uint32_t)(uintptr_t)real, (uint32_t)(uintptr_t)hookDirect3DCreate9);
    } else if (*(uintptr_t*)slot != (uintptr_t)hookDirect3DCreate9) {
        log_error("Direct3DCreate9 import slot not found, display mode list not trimmed");
    }
}

void install() {
    if (twoflyMac() && !patch::dryRun())
        log_info("twofly: started by TwoFly on macOS (TWOFLY_MAC=1): a windowed game fills the current display, "
                 "borderless, whatever r_mode / r_customMode say");
    hooks::onGfxLoaded(onGfxLoaded);
}

void selfTest(const char* gameDir) {
    // Windowed size rule (planWindowed, no monitor needed): a request that fits stays a normal window (borderless
    // when it equals the display); a request larger than the display is clamped to the display as a borderless
    // window (the macOS/Wine case: stale r_mode 2560x1664 on a 1470x956 desktop).
    const WindowedPlan stale = planWindowed(2560, 1664, 1470, 956, false);
    const WindowedPlan exact = planWindowed(1470, 956, 1470, 956, false);
    const WindowedPlan tiny = planWindowed(960, 600, 1470, 956, false);   // not "small": a Windows header macro
    const WindowedPlan mid = planWindowed(1280, 800, 1470, 956, false);
    const WindowedPlan tall = planWindowed(1280, 1200, 1470, 956, false);
    const WindowedPlan wide = planWindowed(2560, 1440, 3440, 1440, false);
    const WindowedPlan wideExact = planWindowed(3440, 1440, 3440, 1440, false);
    const WindowedPlan noMonitor = planWindowed(2560, 1664, 0, 0, false);
    bool clamp = stale.width == 1470 && stale.height == 956 && stale.borderless && stale.clamped &&
                 exact.width == 1470 && exact.height == 956 && exact.borderless && !exact.clamped &&
                 tiny.width == 960 && tiny.height == 600 && !tiny.borderless && !tiny.clamped &&
                 mid.width == 1280 && mid.height == 800 && !mid.borderless && !mid.clamped &&
                 tall.width == 1470 && tall.height == 956 && tall.borderless && tall.clamped &&
                 wide.width == 2560 && wide.height == 1440 && !wide.borderless && !wide.clamped &&
                 wideExact.width == 3440 && wideExact.height == 1440 && wideExact.borderless && !wideExact.clamped &&
                 noMonitor.width == 2560 && noMonitor.height == 1664 && !noMonitor.borderless && !noMonitor.clamped;
    if (clamp)
        log_info("self-test: windowed clamp rule ok (fits: normal window unchanged; equals display: borderless; "
                 "larger: display size borderless)");
    else
        log_error("self-test: windowed clamp rule wrong");

    // Started by TwoFly on macOS (displaySize): ALWAYS the display's size, borderless, whatever was requested. The
    // request a 3440x1440 r_mode becomes on the 1470x956 internal panel is not 3440x1440 but the engine's fallback
    // (the panel's first mode, 960x600 in Peter's log): "not in the display's list" is that smaller fallback request.
    const WindowedPlan macLarger = planWindowed(3440, 1440, 1470, 956, true);      // configured mode larger
    const WindowedPlan macSmaller = planWindowed(1280, 832, 1470, 956, true);      // a smaller mode of the panel
    const WindowedPlan macFallback = planWindowed(960, 600, 1470, 956, true);      // 3440x1440 not in the list -> 960x600
    const WindowedPlan macEqual = planWindowed(1470, 956, 1470, 956, true);        // equal
    const WindowedPlan macWide = planWindowed(2560, 1080, 3440, 1440, true);       // external ultrawide, r_customMode
    const WindowedPlan macNoMonitor = planWindowed(960, 600, 0, 0, true);          // no monitor info: unchanged
    char macText[192] = "";
    describePlan(macText, sizeof(macText), macFallback, 960, 600, 1470, 956, "3440x1440");
    auto isDisplay = [](const WindowedPlan& w, int mw, int mh, bool replaced) {
        return w.width == mw && w.height == mh && w.borderless && w.clamped == replaced && w.why == WW_TWOFLY_MAC;
    };
    bool mac = isDisplay(macLarger, 1470, 956, true) && isDisplay(macSmaller, 1470, 956, true) &&
               isDisplay(macFallback, 1470, 956, true) && isDisplay(macEqual, 1470, 956, false) &&
               isDisplay(macWide, 3440, 1440, true) && macNoMonitor.width == 960 && macNoMonitor.height == 600 &&
               !macNoMonitor.borderless && macNoMonitor.why == WW_NO_MONITOR &&
               strcmp(macText, "1470x956 borderless (TwoFly on macOS: display size, configured 3440x1440)") == 0 &&
               // the same requests without TwoFly on macOS keep the fix-36 rule (Windows behaviour unchanged)
               !planWindowed(960, 600, 1470, 956, false).borderless && planWindowed(3440, 1440, 1470, 956, false).clamped;
    if (mac)
        log_info("self-test: TwoFly-on-macOS window rule ok (configured mode larger, smaller, not in the display's list "
                 "(engine fallback 960x600), equal, external ultrawide: always the display size, borderless; without "
                 "TWOFLY_MAC the fix-36 rule)");
    else
        log_error("self-test: TwoFly-on-macOS window rule wrong (%s)", macText);

    char path[MAX_PATH];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\gfx_d3d_mp_x86_s.dll", gameDir);
    HMODULE image = LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!image) {
        log_error("self-test: cannot map %s", path);
        return;
    }
    onGfxLoaded((HMODULE)((uintptr_t)image & ~(uintptr_t)3));
    FreeLibrary(image);
    d3dguard::selfTest();
}

}  // namespace mod_renderer
