// Background test mode (COD2ONLINE_TESTMODE=1, set only by tests\run_background_test.ps1).
//
// The renderer cases need a real Direct3D device, which does not start on an invisible desktop, so they run on the
// user's desktop. In test mode the game must stay out of the user's way completely:
//  - the window is created beyond the right edge of all monitors, as a tool window (no taskbar button) that never
//    activates (WS_EX_NOACTIVATE), see mod_renderer createWindow;
//  - the focus/capture/cursor functions the engine imports from user32 (exe and renderer DLL) are replaced:
//    SetForegroundWindow, SetActiveWindow, SetFocus, BringWindowToTop, SetCapture, ClipCursor, SetCursorPos do
//    nothing, ShowWindow never activates, SetWindowPos/MoveWindow never move the window back on screen or activate it;
//  - screenshots come from the back buffer (cod2o_screenshot), because the stock screenshot command reads the
//    screen, which shows whatever is in front of (or, offscreen, nowhere near) the game window.
// Sound and mouse are switched off by the test's command line (snd_* 0, in_mouse 0).
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <ctype.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

using namespace cod2;

namespace mod_testmode {

constexpr uintptr_t EXE_IAT_START = 0x00593000;  // user32/kernel32 import slots of the unpacked exe
constexpr uintptr_t EXE_IAT_END   = 0x00593800;
constexpr uintptr_t RVA_GFX_DEVICE = 0x001D1BF8;  // IDirect3DDevice9* (gfx R_CreateDevice stores it, 0x12EF0)

static int g_active = -1;

bool active() {
    if (g_active < 0) {
        char env[4];
        g_active = GetEnvironmentVariableA("COD2ONLINE_TESTMODE", env, sizeof(env)) > 0 && env[0] == '1';
    }
    return g_active == 1;
}

void offscreenPosition(int* x, int* y) {
    *x = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 64;
    *y = GetSystemMetrics(SM_YVIRTUALSCREEN);
}

// ================================================================ user32 replacements
static BOOL WINAPI fakeTrueHwnd(HWND) { return TRUE; }
static HWND WINAPI fakeSetFocus(HWND) { return NULL; }
static HWND WINAPI fakeSetCapture(HWND) { return NULL; }
static BOOL WINAPI fakeClipCursor(const RECT*) { return TRUE; }
static BOOL WINAPI fakeSetCursorPos(int, int) { return TRUE; }
static BOOL WINAPI testShowWindow(HWND hwnd, int cmd) {
    if (cmd != SW_HIDE) cmd = SW_SHOWNOACTIVATE;  // never activate; no minimized caption on the desktop either
    return ShowWindow(hwnd, cmd);
}
static BOOL WINAPI testSetWindowPos(HWND hwnd, HWND after, int x, int y, int w, int h, UINT flags) {
    return SetWindowPos(hwnd, after == HWND_TOPMOST ? HWND_BOTTOM : after, x, y, w, h,
                        flags | SWP_NOMOVE | SWP_NOACTIVATE);
}
static BOOL WINAPI testMoveWindow(HWND hwnd, int, int, int w, int h, BOOL repaint) {
    return SetWindowPos(hwnd, NULL, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | (repaint ? 0 : SWP_NOREDRAW));
}

struct Replacement { const char* name; void* fn; };
static const Replacement g_repl[] = {
    {"SetForegroundWindow", (void*)fakeTrueHwnd}, {"SetActiveWindow", (void*)fakeSetFocus},
    {"SetFocus", (void*)fakeSetFocus},            {"BringWindowToTop", (void*)fakeTrueHwnd},
    {"SetCapture", (void*)fakeSetCapture},        {"ClipCursor", (void*)fakeClipCursor},
    {"SetCursorPos", (void*)fakeSetCursorPos},    {"ShowWindow", (void*)testShowWindow},
    {"SetWindowPos", (void*)testSetWindowPos},    {"MoveWindow", (void*)testMoveWindow},
};

// Replaces every slot in [start, end) that holds a resolved user32 function from the table.
static int replaceSlots(uintptr_t start, uintptr_t end, const char* what) {
    HMODULE user32 = GetModuleHandleA("user32.dll");
    int n = 0;
    for (const Replacement& r : g_repl) {
        uintptr_t real = (uintptr_t)GetProcAddress(user32, r.name);
        if (!real) continue;
        for (uintptr_t a = start; a + 4 <= end; a += 4) {
            if (*(uintptr_t*)a != real) continue;
            uintptr_t v = (uintptr_t)r.fn;
            if (patch::write(a, &v, sizeof(v))) n++;
        }
    }
    log_info("test mode: %d user32 focus/capture import(s) replaced in %s", n, what);
    return n;
}

static void onGfxLoaded(HMODULE module) {
    BYTE* base = (BYTE*)module;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY iat = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IAT];
    if (iat.VirtualAddress) replaceSlots((uintptr_t)base + iat.VirtualAddress, (uintptr_t)base + iat.VirtualAddress + iat.Size, "the renderer");
}

// ================================================================ back-buffer screenshot
typedef HRESULT(STDMETHODCALLTYPE* PresentFn)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
static PresentFn g_present = NULL;
typedef HRESULT(STDMETHODCALLTYPE* SwapPresentFn)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
static SwapPresentFn g_swapPresent = NULL;
static IDirect3DDevice9* g_device = NULL;
static char g_shotPath[MAX_PATH];
static volatile LONG g_shotPending = 0;

static bool writeBmp(const char* path, const BYTE* bits, int pitch, int w, int h) {
    FILE* f = NULL;
    if (fopen_s(&f, path, "wb") || !f) return false;
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    ih.biSize = sizeof(ih);
    ih.biWidth = w;
    ih.biHeight = -h;  // top-down
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + (DWORD)w * h * 4;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    for (int y = 0; y < h; y++) fwrite(bits + (size_t)y * pitch, 4, w, f);
    fclose(f);
    return true;
}

static void capture(IDirect3DDevice9* dev) {
    IDirect3DSurface9 *bb = NULL, *rt = NULL, *sys = NULL;
    D3DSURFACE_DESC d = {};
    HRESULT hr = dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (SUCCEEDED(hr)) hr = bb->GetDesc(&d);
    IDirect3DSurface9* src = bb;
    if (SUCCEEDED(hr) && d.MultiSampleType != D3DMULTISAMPLE_NONE) {  // resolve MSAA first
        hr = dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, NULL);
        if (SUCCEEDED(hr)) hr = dev->StretchRect(bb, NULL, rt, NULL, D3DTEXF_NONE);
        src = rt;
    }
    if (SUCCEEDED(hr)) hr = dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (SUCCEEDED(hr)) hr = dev->GetRenderTargetData(src, sys);
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(hr) && d.Format != D3DFMT_X8R8G8B8 && d.Format != D3DFMT_A8R8G8B8) hr = E_NOTIMPL;
    if (SUCCEEDED(hr)) hr = sys->LockRect(&lr, NULL, D3DLOCK_READONLY);
    if (SUCCEEDED(hr)) {
        bool ok = writeBmp(g_shotPath, (const BYTE*)lr.pBits, lr.Pitch, (int)d.Width, (int)d.Height);
        sys->UnlockRect();
        log_info("cod2o_screenshot: %ux%u back buffer -> %s%s", d.Width, d.Height, g_shotPath, ok ? "" : " (write failed)");
    } else {
        log_error("cod2o_screenshot failed (0x%08lx, format %d)", hr, (int)d.Format);
    }
    if (sys) sys->Release();
    if (rt) rt->Release();
    if (bb) bb->Release();
}

static HRESULT STDMETHODCALLTYPE hookPresent(IDirect3DDevice9* dev, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    if (InterlockedExchange(&g_shotPending, 0)) capture(dev);
    return g_present(dev, a, b, w, r);
}

static HRESULT STDMETHODCALLTYPE hookSwapPresent(IDirect3DSwapChain9* sc, const RECT* a, const RECT* b, HWND w, const RGNDATA* r, DWORD f) {
    if (g_device && InterlockedExchange(&g_shotPending, 0)) capture(g_device);
    return g_swapPresent(sc, a, b, w, r, f);
}

static bool hookSlot(void** slot, void* hook, void** original) {
    if (*slot == hook) return true;
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = *slot;
    *slot = hook;
    VirtualProtect(slot, sizeof(void*), old, &old);
    return true;
}

// cod2o_screenshot [name]: writes <home>\<name>.bmp (default cod2o_shot) from the next presented frame.
static void cmdScreenshot() {
    HMODULE gfxModule = *(HMODULE*)VAR_GFX_MODULE;
    IDirect3DDevice9* dev = gfxModule ? *(IDirect3DDevice9**)((uintptr_t)gfxModule + RVA_GFX_DEVICE) : NULL;
    if (!dev) {
        log_error("cod2o_screenshot: no Direct3D device");
        return;
    }
    g_device = dev;
    // The frame is presented either through the device or through its implicit swap chain: hook both.
    bool ok = hookSlot(&(*(void***)dev)[17], (void*)hookPresent, (void**)&g_present);
    IDirect3DSwapChain9* sc = NULL;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        ok = hookSlot(&(*(void***)sc)[3], (void*)hookSwapPresent, (void**)&g_swapPresent) && ok;
        sc->Release();
    }
    if (!ok) log_error("cod2o_screenshot: Present not hooked (%lu)", GetLastError());
    const char* name = Cmd_Argc() > 1 ? Cmd_Argv(1) : "cod2o_shot";
    for (const char* c = name; *c; c++)
        if (!(isalnum((unsigned char)*c) || *c == '_' || *c == '-')) name = "cod2o_shot";
    _snprintf_s(g_shotPath, sizeof(g_shotPath), _TRUNCATE, "%s\\%s.bmp", paths::home(), name);
    log_info("cod2o_screenshot: requested (device %p)", (void*)dev);
    InterlockedExchange(&g_shotPending, 1);
}

// ================================================================ overlay simulation (COD2ONLINE_TEST_D3DWRAP=1)
// The Steam overlay (gameoverlayrenderer.dll) is loaded by SteamAPI_Init, after the first renderer start. From the
// next Direct3DCreate9 on (vid_restart) it hands the game its own IDirect3D9 wrapper, whose methods forward to the real
// object: this = this->inner, then jump through the real vtable. Our display-mode hook crashed in exactly that setup
// (0.1.2, resolution change). Whether the real overlay is injected depends on the Steam client's settings, so the
// regression test builds the same wrapper here, also from the second Direct3DCreate9 on.
struct D3DWrap {
    void** vtbl;
    IDirect3D9* inner;
};

#define COD2O_FWD(n)                       \
    static __declspec(naked) void fwd##n() { \
        __asm mov eax, [esp + 4]           \
        __asm mov ecx, [eax + 4]           \
        __asm mov [esp + 4], ecx           \
        __asm mov eax, [ecx]               \
        __asm jmp dword ptr [eax + 4 * n]  \
    }
COD2O_FWD(0) COD2O_FWD(1) COD2O_FWD(3) COD2O_FWD(4) COD2O_FWD(5) COD2O_FWD(6) COD2O_FWD(7) COD2O_FWD(8)
COD2O_FWD(9) COD2O_FWD(10) COD2O_FWD(11) COD2O_FWD(12) COD2O_FWD(13) COD2O_FWD(14) COD2O_FWD(15) COD2O_FWD(16)
#undef COD2O_FWD

static ULONG STDMETHODCALLTYPE wrapRelease(D3DWrap* w) {
    ULONG refs = w->inner->Release();
    if (refs == 0) delete w;
    return refs;
}

static void* g_wrapVtbl[17] = {(void*)fwd0,  (void*)fwd1,  (void*)wrapRelease, (void*)fwd3,  (void*)fwd4,  (void*)fwd5,
                               (void*)fwd6,  (void*)fwd7,  (void*)fwd8,        (void*)fwd9,  (void*)fwd10, (void*)fwd11,
                               (void*)fwd12, (void*)fwd13, (void*)fwd14,       (void*)fwd15, (void*)fwd16};

IDirect3D9* wrapDirect3D(IDirect3D9* d3d) {
    static int calls = 0;
    char env[4];
    if (!d3d || !active() || GetEnvironmentVariableA("COD2ONLINE_TEST_D3DWRAP", env, sizeof(env)) == 0 || env[0] != '1')
        return d3d;
    if (++calls < 2) return d3d;  // like the overlay: the first renderer start sees the real object
    D3DWrap* w = new D3DWrap{g_wrapVtbl, d3d};
    log_info("test mode: IDirect3D9 %p wrapped like the Steam overlay (%p)", (void*)d3d, (void*)w);
    return (IDirect3D9*)w;
}

void install() {
    hooks::onClInit([] { Cmd_AddCommand("cod2o_screenshot", cmdScreenshot); });
    if (!active() || patch::dryRun()) return;
    log_info("test mode: game window offscreen, never activated, no focus/capture/cursor changes");
    replaceSlots(EXE_IAT_START, EXE_IAT_END, "the exe");
    hooks::onGfxLoaded(onGfxLoaded);
}

}  // namespace mod_testmode
