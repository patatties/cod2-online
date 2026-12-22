// Menu cursor = Windows cursor (cod2o_menuOsCursor, default 1).
//
// Stock CoD2 1.3 has no DirectInput/raw mouse: IN_MouseMove (exe 0x4649C0, run from IN_Frame 0x464B30 while the
// mouse is active) reads GetCursorPos, warps the OS cursor back to the window centre (SetCursorPos) and sends the
// difference either to the game view (cl.mouseDx/Dy, with "sensitivity") or, when the UI key catcher is set
// (keyCatchers 0x96B654 & 8, and cl_bypassMouseInput is 0), to UI_MouseEvent (0x538490, dx @ ecx, dy on the stack),
// which adds it to the UI cursor (int x/y at display context +0x0C/+0x10, clamped 0..640/0..480). One OS pixel = one
// cursor unit, and the cursor space is stretched over the WHOLE window (it is drawn, and hit-tested in
// Rect_ContainsPoint 0x53A460, with scaleVirtualToFull = width/640, height/480 at 0xC94C10/14, while the menus
// themselves sit in the centred 4:3 area): at 3440x1440 one mouse pixel moved the menu cursor 5.4 screen pixels
// sideways and 3 down.
//
// With cod2o_menuOsCursor 1 IN_MouseMove is detoured. While the UI catcher is set the OS cursor is NOT warped: its
// absolute position in the client area (Windows speed and "Enhance pointer precision"; physical pixels, the process
// is per-monitor DPI aware) is mapped onto the same full-window cursor space (x * 640 / clientWidth,
// y * 480 / clientHeight) and the UI cursor is moved there through UI_MouseEvent, so hover/focus handling runs as
// before and the menu cursor sits exactly under the Windows pointer, also over the pillarbox bars (items anchored to
// the screen edges, like the version text, are drawn there). While a menu has the mouse the OS cursor is confined to
// the client area (ClipCursor). On entering a menu (and when the mouse is activated again after alt-tab) the OS
// cursor is put where the UI cursor is, so the menu cursor never jumps. Leaving the menu re-centres the OS cursor
// before the stock code reads it: the view does not jump. IN_DeactivateMouse (0x4648E0, alt-tab / focus loss)
// releases the clip. In-game aiming is untouched (stock code path).
//
// In game on a macOS host (Wine on Darwin; FIXES 42, fault 2 of the vsync judder analysis): stock IN_MouseMove calls
// SetCursorPos(centre) after every GetCursorPos, so every frame with motion warps the pointer. Wine's Mac driver then
// drops the mouse events from before the warp and macOS sends about one mouse event per display refresh: the next frame
// sees no motion, the one after it two frames' worth, and while turning the view moves only every second frame
// (Peter's recording peter1.rec: after a turning frame the next one stands still in 72% of the cases, after a still
// one the view moves in 89%, whatever the frame time). There the in-game branch takes the motion relative to the
// previous pointer position, keeps the hidden pointer in the client area (ClipCursor) and re-centres it only when it has
// drifted half way to an edge, or a little while the mouse rests (no motion to lose). SetCursorPos with the position
// just read keeps Wine's cursor cache fresh without a warp (win32u calls the driver only when the position changes).
// The motion reaches cl.mouseDx/Dy exactly like the stock code, so sensitivity, m_yaw etc. are unchanged. Windows and
// Wine on Linux keep the stock code; COD2O_MOUSEWARP=1 restores it on the Mac (diagnosis).
//
// Test aids, test mode only (COD2ONLINE_TESTMODE=1, never moves the real cursor or sends real input):
//   cod2o_testcursor <x> <y> [clientW clientH]   pretend the OS cursor is at client pixel x,y (client size defaults
//                                                 to the window's) and run the menu-cursor update once
//   cod2o_testcursor item <itemName>              same, at the screen centre of that (centre-aligned) item
//   cod2o_testkey <key> <0|1>                     queue a key event through Sys_QueEvent (K_MOUSE1 = 200, K_ENTER 13)
//   cod2o_testchar <text> | #<code>               queue char events (Sys_QueEvent SE_CHAR; #8 = backspace)
// cod2o_menucursor (always) prints the state and the UI cursor.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod.h"
#include "../core/detour.h"
#include "../core/log.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"

using namespace cod2;

namespace mod_menucursor {

constexpr uintptr_t FN_IN_MOUSEMOVE       = 0x004649C0;  // void IN_MouseMove()
constexpr uintptr_t FN_IN_DEACTIVATEMOUSE = 0x004648E0;  // void IN_DeactivateMouse()
constexpr uintptr_t FN_UI_MOUSEEVENT      = 0x00538490;  // void UI_MouseEvent(int dx @ ecx, int dy) cdecl
constexpr uintptr_t FN_SYS_QUEEVENT       = 0x00465B70;  // void Sys_QueEvent(int time @ eax, type, value, value2, ptrLen, ptr)
constexpr uintptr_t VAR_HWND              = 0x00D7713C;  // HWND of the game window
constexpr uintptr_t VAR_KEYCATCHERS       = 0x0096B654;  // int, 8 = UI
constexpr uintptr_t VAR_BYPASSMOUSE       = 0x006067D0;  // dvar_t* cl_bypassMouseInput
constexpr uintptr_t VAR_MOUSE_ACTIVE      = 0x00D52A68;  // byte, mouse activated (captured, hidden, recentred)
constexpr uintptr_t VAR_CENTER_X          = 0x00D52A5C;  // int, window centre (screen) used by IN_MouseMove
constexpr uintptr_t VAR_CENTER_Y          = 0x00D52A54;
constexpr uintptr_t VAR_VIDCONFIG         = 0x00966D5C;  // cls.vidConfig: +0 width, +4 height, +0x14 pixelAspect
constexpr uintptr_t IAT_SETCURSORPOS      = 0x005932D8;  // exe import slot (replaced by the test mode)
constexpr uintptr_t VAR_MOUSE_INDEX       = 0x0098FDB8;  // int cl.mouseIndex (IN_MouseMove 0x464A32)
constexpr uintptr_t VAR_MOUSE_DX          = 0x0098FDA8;  // int cl.mouseDx[2]
constexpr uintptr_t VAR_MOUSE_DY          = 0x0098FDB0;  // int cl.mouseDy[2]
constexpr int KEYCATCH_UI = 8;
constexpr int DC_CURSORX = 0x0C, DC_CURSORY = 0x10;
constexpr int ITEM_RECT = 0x00;  // windowDef rect (x, y, w, h floats, origin applied) at the start of itemDef

static void* g_origMouseMove = nullptr;
static void* g_origDeactivate = nullptr;
static dvar_t* g_enabled = nullptr;
static bool g_menuMode = false;   // last IN_MouseMove ran the menu branch
static bool g_needSync = true;    // put the OS cursor on the UI cursor before reading it
static bool g_clipped = false;
static RECT g_clipRect;
static bool g_noWarp = false;     // in game without a warp per frame (Wine on Darwin, COD2O_MOUSEWARP != 1)
static bool g_haveLast = false;   // g_last* valid (reset on (de)activation, menus, focus loss, a moved window)
static int g_lastX = 0, g_lastY = 0, g_lastCx = 0, g_lastCy = 0;
static unsigned g_recentres = 0;

// The centred 4:3 area the menus are laid out in (ScrPlace 0x44BB70: width h * 4/3 / pixelAspect), in back-buffer
// pixels. Only needed to find where a (centre-aligned) menu item is on the screen (test aid, info command).
struct Placement {
    int vidW, vidH;
    float width;  // width of the 640-unit menu area in back-buffer pixels
    float offX;   // its left edge
};

static bool placement(Placement* p) {
    const char* vc = (const char*)VAR_VIDCONFIG;
    p->vidW = *(const int*)(vc + 0);
    p->vidH = *(const int*)(vc + 4);
    float pixelAspect = *(const float*)(vc + 0x14);
    if (p->vidW <= 0 || p->vidH <= 0) return false;
    if (!(pixelAspect > 0.01f && pixelAspect < 100.0f)) pixelAspect = 1.0f;
    p->width = p->vidH * (4.0f / 3.0f) / pixelAspect;
    p->offX = (p->vidW - p->width) * 0.5f;
    return true;
}

static char* dc() { return *(char**)VAR_UI_DISPLAYCONTEXT; }

// Client pixel (client area cw x ch) -> UI cursor position: the cursor space covers the whole window.
static void clientToUi(int px, int py, int cw, int ch, int* ux, int* uy) {
    int x = (int)floorf((float)px * 640.0f / cw + 0.5f), y = (int)floorf((float)py * 480.0f / ch + 0.5f);
    *ux = x < 0 ? 0 : x > 640 ? 640 : x;
    *uy = y < 0 ? 0 : y > 480 ? 480 : y;
}

static void uiToClient(float ux, float uy, int cw, int ch, int* px, int* py) {
    *px = (int)floorf(ux * cw / 640.0f + 0.5f);
    *py = (int)floorf(uy * ch / 480.0f + 0.5f);
    if (*px >= cw) *px = cw - 1;
    if (*py >= ch) *py = ch - 1;
}

static void uiMouseEvent(int deltaX, int deltaY) {
    const uintptr_t fn = FN_UI_MOUSEEVENT;
    __asm {
        push deltaY
        mov ecx, deltaX
        call fn
        add esp, 4
    }
}

// The engine's own SetCursorPos import (the test mode replaces it with a no-op).
static void setCursorPos(int x, int y) { (*(BOOL(WINAPI**)(int, int))IAT_SETCURSORPOS)(x, y); }

static void releaseClip() {
    if (!g_clipped) return;
    g_clipped = false;
    if (!mod_testmode::active()) ClipCursor(NULL);
}

// Confines the OS cursor to the client area (re-applied when the window moved or Windows reset the clip).
static void applyClip(HWND hwnd, int cw, int ch) {
    RECT r = {0, 0, cw, ch};
    MapWindowPoints(hwnd, NULL, (POINT*)&r, 2);
    RECT cur;
    if (g_clipped && EqualRect(&r, &g_clipRect) && GetClipCursor(&cur) && EqualRect(&cur, &r)) return;
    g_clipRect = r;
    g_clipped = true;
    if (!mod_testmode::active()) ClipCursor(&r);
}

static bool wantMenuCursor() {
    if (!g_enabled || !g_enabled->current.boolean) return false;
    if (!(*(int*)VAR_KEYCATCHERS & KEYCATCH_UI)) return false;
    dvar_t* bypass = *(dvar_t**)VAR_BYPASSMOUSE;
    return !(bypass && bypass->current.boolean);
}

// Moves the UI cursor to client pixel (px, py) of a cw x ch client area; returns the UI position.
static void moveUiTo(int px, int py, int cw, int ch, int* ux, int* uy) {
    clientToUi(px, py, cw, ch, ux, uy);
    char* d = dc();
    if (!d) return;
    int cx = *(int*)(d + DC_CURSORX), cy = *(int*)(d + DC_CURSORY);
    if (cx != *ux || cy != *uy) uiMouseEvent(*ux - cx, *uy - cy);
}

// One menu frame with the real OS cursor.
static void menuFrame() {
    HWND hwnd = *(HWND*)VAR_HWND;
    if (!hwnd || GetForegroundWindow() != hwnd) {
        releaseClip();
        g_needSync = true;
        return;
    }
    RECT rc;
    char* d = dc();
    if (!d || !GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return;
    int cw = rc.right, ch = rc.bottom;
    applyClip(hwnd, cw, ch);
    if (g_needSync) {  // OS cursor -> where the UI cursor is (entering a menu, mouse re-activated)
        g_needSync = false;
        POINT p;
        uiToClient((float)*(int*)(d + DC_CURSORX), (float)*(int*)(d + DC_CURSORY), cw, ch, (int*)&p.x, (int*)&p.y);
        ClientToScreen(hwnd, &p);
        setCursorPos(p.x, p.y);
        return;
    }
    POINT p;
    if (!GetCursorPos(&p) || !ScreenToClient(hwnd, &p)) return;
    int ux, uy;
    moveUiTo(p.x, p.y, cw, ch, &ux, &uy);
}

static void leaveMenuMode() {
    g_menuMode = false;
    g_needSync = true;
    g_haveLast = false;
    releaseClip();
    // The stock code computes the view delta from the window centre: put the cursor there first.
    if (*(uint8_t*)VAR_MOUSE_ACTIVE) setCursorPos(*(int*)VAR_CENTER_X, *(int*)VAR_CENTER_Y);
}

// ---------------------------------------------------------------- in game without a warp per frame (macOS)
struct NoWarpStep {
    int dx, dy;     // motion since the previous frame
    bool recentre;  // put the pointer back in the centre now
};

// Pure (self-test): pointer at p, at last after the previous frame, window centre c, client half sizes.
static NoWarpStep noWarpStep(int px, int py, int lastX, int lastY, int cx, int cy, int halfW, int halfH) {
    NoWarpStep s;
    s.dx = px - lastX;
    s.dy = py - lastY;
    int ox = abs(px - cx), oy = abs(py - cy);
    bool halfWay = 2 * ox > halfW || 2 * oy > halfH;                              // half way to an edge: now
    bool resting = s.dx == 0 && s.dy == 0 && (8 * ox > halfW || 8 * oy > halfH);  // off centre and still: free
    s.recentre = halfWay || resting;
    return s;
}

// The stock UI delivery condition (IN_MouseMove 0x464A0D): the UI key catcher has the mouse.
static bool uiHasMouse() {
    if (!(*(int*)VAR_KEYCATCHERS & KEYCATCH_UI)) return false;
    dvar_t* bypass = *(dvar_t**)VAR_BYPASSMOUSE;
    return !(bypass && bypass->current.boolean);
}

static void inGameNoWarp() {
    HWND hwnd = *(HWND*)VAR_HWND;
    if (!hwnd || GetForegroundWindow() != hwnd) {  // stock: no mouse while another window has the focus
        releaseClip();
        g_haveLast = false;
        return;
    }
    RECT rc;
    POINT p;
    if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0 || !GetCursorPos(&p)) return;
    applyClip(hwnd, rc.right, rc.bottom);
    int cx = *(int*)VAR_CENTER_X, cy = *(int*)VAR_CENTER_Y;
    if (!g_haveLast || cx != g_lastCx || cy != g_lastCy) {  // (re)activated: the stock code put the pointer there
        g_lastX = g_lastCx = cx;
        g_lastY = g_lastCy = cy;
        g_haveLast = true;
    }
    NoWarpStep st = noWarpStep(p.x, p.y, g_lastX, g_lastY, cx, cy, rc.right / 2, rc.bottom / 2);
    if (st.recentre) {
        g_lastX = cx;
        g_lastY = cy;
        g_recentres++;
        setCursorPos(cx, cy);
    } else {
        g_lastX = p.x;
        g_lastY = p.y;
        setCursorPos(p.x, p.y);  // same position: no warp, only refreshes Wine's cursor cache
    }
    if (st.dx == 0 && st.dy == 0) return;
    int idx = *(int*)VAR_MOUSE_INDEX & 1;  // as IN_MouseMove 0x464A32: cl.mouseDx/Dy[cl.mouseIndex] += delta
    ((int*)VAR_MOUSE_DX)[idx] += st.dx;
    ((int*)VAR_MOUSE_DY)[idx] += st.dy;
}

static void __cdecl hookMouseMove() {
    if (!wantMenuCursor()) {
        if (g_menuMode) leaveMenuMode();
        if (g_noWarp && !uiHasMouse()) inGameNoWarp();
        else ((void(__cdecl*)())g_origMouseMove)();
        return;
    }
    if (!g_menuMode) {
        g_menuMode = true;
        g_needSync = true;
    }
    menuFrame();
}

static void __cdecl hookDeactivate() {
    releaseClip();
    g_needSync = true;
    g_haveLast = false;
    ((void(__cdecl*)())g_origDeactivate)();
}

static void frame() {
    if (!*(uint8_t*)VAR_MOUSE_ACTIVE) {  // not captured (focus lost, console in a window, in_mouse 0)
        releaseClip();
        g_needSync = true;
        g_menuMode = false;
        g_haveLast = false;
    }
}

// ---------------------------------------------------------------- commands
static void cmdInfo() {
    Placement pl;
    char* d = dc();
    if (!placement(&pl)) {
        Com_Printf("cod2o_menucursor: no video config\n");
        return;
    }
    Com_Printf("cod2o_menucursor: %s, vid %dx%d (menus in x %.1f..%.1f, cursor space = whole window), cursor %d %d; "
               "in-game mouse: %s (%u re-centres)\n",
               g_enabled && g_enabled->current.boolean ? "on" : "off", pl.vidW, pl.vidH, pl.offX, pl.offX + pl.width,
               d ? *(int*)(d + DC_CURSORX) : -1, d ? *(int*)(d + DC_CURSORY) : -1,
               g_noWarp ? "no warp per frame (macOS)" : "stock warp per frame", g_recentres);
}

static bool findItemRect(const char* name, float* r) {
    bool found = false;
    char* d = dc();
    if (!d) return false;
    menu::forEachItem(d, [&](char*, char* item) {
        const char* n = menu::itemName(item);
        if (!found && n && strcmp(n, name) == 0) {
            memcpy(r, item + ITEM_RECT, 4 * sizeof(float));
            found = true;
        }
    });
    return found;
}

static void cmdTestCursor() {
    if (!mod_testmode::active()) {
        Com_Printf("cod2o_testcursor: test mode only\n");
        return;
    }
    HWND hwnd = *(HWND*)VAR_HWND;
    Placement pl;
    RECT rc = {};
    if (!hwnd || !placement(&pl) || !GetClientRect(hwnd, &rc)) return;
    int cw = rc.right, ch = rc.bottom, px, py;
    if (Cmd_Argc() >= 3 && strcmp(Cmd_Argv(1), "item") == 0) {
        float r[4];
        if (!findItemRect(Cmd_Argv(2), r)) {
            log_error("cod2o_testcursor: item %s not found", Cmd_Argv(2));
            return;
        }
        log_info("cod2o_testcursor: item %s rect %.1f %.1f %.1f %.1f", Cmd_Argv(2), r[0], r[1], r[2], r[3]);
        // where the item is drawn (centre-aligned: in the 4:3 area), in client pixels
        px = (int)floorf((pl.offX + (r[0] + r[2] * 0.5f) * pl.width / 640.0f) * cw / pl.vidW + 0.5f);
        py = (int)floorf((r[1] + r[3] * 0.5f) * ch / 480.0f + 0.5f);
    } else if (Cmd_Argc() >= 3) {
        px = atoi(Cmd_Argv(1));
        py = atoi(Cmd_Argv(2));
        if (Cmd_Argc() >= 5) {
            cw = atoi(Cmd_Argv(3));
            ch = atoi(Cmd_Argv(4));
        }
    } else {
        Com_Printf("usage: cod2o_testcursor <x> <y> [clientW clientH] | item <name>\n");
        return;
    }
    if (cw <= 0 || ch <= 0) return;
    // ClipCursor semantics: the OS cursor stays inside the client area (right/bottom exclusive).
    int clx = px < 0 ? 0 : px >= cw ? cw - 1 : px;
    int cly = py < 0 ? 0 : py >= ch ? ch - 1 : py;
    int ux = -1, uy = -1;
    bool want = wantMenuCursor();
    if (want) moveUiTo(clx, cly, cw, ch, &ux, &uy);
    char* d = dc();
    log_info("cod2o_testcursor: client %d %d in %dx%d, vid %dx%d -> ui %d %d, cursor %d %d%s", clx, cly, cw, ch,
             pl.vidW, pl.vidH, ux, uy, d ? *(int*)(d + DC_CURSORX) : -1, d ? *(int*)(d + DC_CURSORY) : -1,
             want ? "" : " (menu cursor not active)");
}

static void queueEvent(int evType, int value, int value2) {
    const uintptr_t fn = FN_SYS_QUEEVENT;
    __asm {
        push 0
        push 0
        push value2
        push value
        push evType
        xor eax, eax
        call fn
        add esp, 20
    }
}

static void cmdTestKey() {
    if (!mod_testmode::active() || Cmd_Argc() < 3) return;
    queueEvent(1 /* SE_KEY */, atoi(Cmd_Argv(1)), atoi(Cmd_Argv(2)));
    log_info("cod2o_testkey: key %s down %s queued", Cmd_Argv(1), Cmd_Argv(2));
}

static void cmdTestChar() {
    if (!mod_testmode::active() || Cmd_Argc() < 2) return;
    const char* text = Cmd_Argv(1);
    if (text[0] == '#' && text[1]) queueEvent(2 /* SE_CHAR */, atoi(text + 1), 0);  // #8 = backspace
    else
        for (const char* c = text; *c; c++) queueEvent(2 /* SE_CHAR */, (unsigned char)*c, 0);
    log_info("cod2o_testchar: \"%s\" queued", Cmd_Argv(1));
}

// ---------------------------------------------------------------- host + self-test
// Wine on a macOS host: ntdll exports wine_get_host_version (sysname "Darwin"); Windows has no such export.
static bool wineOnDarwin() {
    typedef void(__cdecl * HostFn)(const char**, const char**);
    HostFn fn = (HostFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_host_version");
    if (!fn) return false;
    const char *sys = NULL, *rel = NULL;
    fn(&sys, &rel);
    return sys && strcmp(sys, "Darwin") == 0;
}

// Steady turn of v pixels per frame in a w x h client area against a model of Wine on macOS: one mouse event per frame;
// a real warp makes the driver drop the next event, whose motion shows up with the one after it (the pointer position
// macOS keeps still has it). Returns the share of frames without motion; *total = the motion the game got.
static double simTurn(bool noWarp, int frames, int v, int w, int h, int* total, unsigned* recentres) {
    const int cx = w / 2, cy = h / 2;
    int osX = cx, visX = cx;  // macOS pointer / what GetCursorPos returns (x only; y stays at the centre)
    bool dropNext = false;
    int lastX = cx, zero = 0, sum = 0;
    unsigned rec = 0;
    for (int f = 0; f < frames; f++) {
        osX += v;  // this refresh's mouse event
        if (osX > w - 1) osX = w - 1;  // ClipCursor
        if (dropNext) dropNext = false;
        else visX = osX;
        int target, dx;
        if (noWarp) {
            NoWarpStep st = noWarpStep(visX, cy, lastX, cy, cx, cy, w / 2, h / 2);
            dx = st.dx;
            target = st.recentre ? cx : visX;
            lastX = target;
            if (st.recentre) rec++;
        } else {
            dx = visX - cx;
            target = cx;
        }
        if (target != visX) {  // a real warp (win32u calls the driver only when the position changes)
            osX = visX = target;
            dropNext = true;
        }
        if (dx == 0) zero++;
        sum += dx;
    }
    *total = sum;
    if (recentres) *recentres = rec;
    return 100.0 * zero / frames;
}

void selfTest() {
    NoWarpStep a = noWarpStep(483, 300, 480, 300, 480, 300, 480, 300);   // small move near the centre
    NoWarpStep b = noWarpStep(725, 300, 720, 300, 480, 300, 480, 300);   // more than half way to the right edge
    NoWarpStep c = noWarpStep(545, 300, 545, 300, 480, 300, 480, 300);   // resting off centre (65 > 480/8)
    NoWarpStep d = noWarpStep(500, 310, 500, 310, 480, 300, 480, 300);   // resting near the centre
    NoWarpStep e = noWarpStep(480, 455, 480, 440, 480, 300, 480, 300);   // vertical: more than half way down
    bool unit = a.dx == 3 && a.dy == 0 && !a.recentre && b.dx == 5 && b.recentre && c.recentre && c.dx == 0 &&
                !d.recentre && e.recentre && e.dy == 15;
    int totStock = 0, totNoWarp = 0;
    unsigned rec = 0;
    const int frames = 600, v = 3;
    double zStock = simTurn(false, frames, v, 960, 600, &totStock, NULL);
    double zNoWarp = simTurn(true, frames, v, 960, 600, &totNoWarp, &rec);
    bool model = zStock >= 45.0 && zNoWarp <= 3.0 && abs(totNoWarp - frames * v) <= 2 * v && abs(totStock - frames * v) <= 2 * v;
    log_info("self-test: in-game mouse on macOS, steady turn of %d px per frame for %d frames (model: a warp hides the "
             "next mouse event): stock warp per frame %.1f%% of the frames without motion, no warp per frame %.1f%% "
             "(%u re-centres); motion delivered %d / %d px of %d", v, frames, zStock, zNoWarp, rec, totStock, totNoWarp,
             frames * v);
    if (unit && model) log_info("self-test: in-game mouse without per-frame warp ok (macOS hosts only; Windows stock)");
    else log_error("self-test: in-game mouse without per-frame warp wrong (step %d, model %d)", unit, model);
}

void install() {
    char env[8] = "";
    bool stockWarp = GetEnvironmentVariableA("COD2O_MOUSEWARP", env, sizeof(env)) > 0 && env[0] == '1';
    bool darwin = wineOnDarwin();
    g_noWarp = darwin && !stockWarp;
    if (GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version"))  // Wine only: Windows log unchanged
        log_info("menucursor: in-game mouse: %s", g_noWarp ? "macOS host: no pointer warp per frame (re-centred only "
                                                             "near the window edge; COD2O_MOUSEWARP=1 = stock)"
                                                           : darwin ? "stock warp per frame (COD2O_MOUSEWARP=1)"
                                                                    : "stock (not a macOS host)");
    hooks::onClInit([] {
        g_enabled = Dvar_RegisterBool("cod2o_menuOsCursor", true, DVAR_ARCHIVE);
        Cmd_AddCommand("cod2o_menucursor", cmdInfo);
        if (mod_testmode::active()) {
            Cmd_AddCommand("cod2o_testcursor", cmdTestCursor);
            Cmd_AddCommand("cod2o_testkey", cmdTestKey);
            Cmd_AddCommand("cod2o_testchar", cmdTestChar);
        }
    });
    detour::install("IN_MouseMove (menu cursor)", FN_IN_MOUSEMOVE, (void*)hookMouseMove,
                    "\x83\xEC\x08\xFF\x15\xDC\x32\x59\x00", 9, &g_origMouseMove);
    detour::install("IN_DeactivateMouse (menu cursor clip)", FN_IN_DEACTIVATEMOUSE, (void*)hookDeactivate,
                    "\xA0\x69\x2A\xD5\x00", 5, &g_origDeactivate);
    hooks::onFrame(frame);
}

}  // namespace mod_menucursor
