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
// releases the clip. In-game aiming is untouched (stock code path), except on a Mac: there macmouse.cpp takes over.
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

// The motion goes to the menu (the stock condition, IN_MouseMove 0x464A0D).
static bool uiHasMouse() {
    if (!(*(int*)VAR_KEYCATCHERS & KEYCATCH_UI)) return false;
    dvar_t* bypass = *(dvar_t**)VAR_BYPASSMOUSE;
    return !(bypass && bypass->current.boolean);
}

static bool wantMenuCursor() { return g_enabled && g_enabled->current.boolean && uiHasMouse(); }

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
    releaseClip();
    // The stock code computes the view delta from the window centre: put the cursor there first.
    if (*(uint8_t*)VAR_MOUSE_ACTIVE) setCursorPos(*(int*)VAR_CENTER_X, *(int*)VAR_CENTER_Y);
}

static void __cdecl hookMouseMove() {
    if (uiHasMouse()) mod_macmouse::release();
    if (!wantMenuCursor()) {
        if (g_menuMode) leaveMenuMode();
        if (!uiHasMouse() && mod_macmouse::frame(*(HWND*)VAR_HWND)) return;
        ((void(__cdecl*)())g_origMouseMove)();
        return;
    }
    if (!g_menuMode) {
        g_menuMode = true;
        g_needSync = true;
    }
    menuFrame();
}

static void __cdecl hookDeactivate() {
    mod_macmouse::release();
    releaseClip();
    g_needSync = true;
    ((void(__cdecl*)())g_origDeactivate)();
}

static void frame() {
    if (!*(uint8_t*)VAR_MOUSE_ACTIVE) {  // not captured (focus lost, console in a window, in_mouse 0)
        mod_macmouse::release();
        releaseClip();
        g_needSync = true;
        g_menuMode = false;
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
    Com_Printf("cod2o_menucursor: %s, vid %dx%d (menus in x %.1f..%.1f, cursor space = whole window), cursor %d %d\n",
               g_enabled && g_enabled->current.boolean ? "on" : "off", pl.vidW, pl.vidH, pl.offX, pl.offX + pl.width,
               d ? *(int*)(d + DC_CURSORX) : -1, d ? *(int*)(d + DC_CURSORY) : -1);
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

void install() {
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
