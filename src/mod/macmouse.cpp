// In-game mouse on a Mac: Wine on a macOS host only (FIXES 44). Windows and Wine on Linux never get past install().
//
// Stock IN_MouseMove (exe 0x4649C0) reads the pointer, takes its distance to the window centre as the motion of this
// frame and warps it back to the centre with SetCursorPos. Wine's Mac driver throws away every mouse event with a time
// stamp from before a warp (cocoa_app.m, handleMouseMove:). So a frame that sees motion costs the motion that is still on
// its way: at 60 fps the view moves only every second frame while turning, at a few hundred fps it stutters now and then.
//
// Here the motion comes from the mouse events themselves: a low-level mouse hook on a thread of its own gets every mouse move
// with the new position of the pointer. The hidden pointer just moves over the window and stays inside it. It goes back to the
// middle when the hand rests, so that costs nothing; while it moves only when it comes near the edge of the window, and the
// motion the driver then throws away is filled in (Motion::putBack).
//   * It is the motion of the pointer, so the speed is the stock one. Raw input would not be: Wine fills it with
//     unaccelerated device counts as soon as macOS reports a GameController mouse (cocoa_gcmouse.m).
//   * It goes to cl.mouseDx/Dy like in IN_MouseMove: sensitivity, m_yaw, m_pitch and m_filter work as before.
//   * It is spread evenly over the frames, see Motion below.
//
// Retina mode of Wine's Mac driver (HKCU\Software\Wine\Mac Driver, RetinaMode): Windows then counts the panel's pixels, two
// per macOS point, and the same hand movement arrives as twice the motion. Half of it goes to the game (the odd pixel is
// kept for the next frame), so the mouse speed is the same with and without it.
//
// COD2O_MOUSEWARP=1    the stock code, to compare
// COD2O_MOUSESPREAD=0  the motion as it arrives, not spread
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/hooks.h"

namespace mod_macmouse {

constexpr uintptr_t VAR_MOUSE_INDEX = 0x0098FDB8;  // int cl.mouseIndex (IN_MouseMove 0x464A32)
constexpr uintptr_t VAR_MOUSE_DX    = 0x0098FDA8;  // int cl.mouseDx[2]
constexpr uintptr_t VAR_MOUSE_DY    = 0x0098FDB0;  // int cl.mouseDy[2]

// ---------------------------------------------------------------- even motion
// The moves do not come one by one. On macOS 27 the game gets them once per refresh of the display: one event for all reports of
// the mouse since the last one, with the time stamp of the FIRST report and the position after the LAST. At 125 reports a second
// and 60 fps that is 2, 2, 3, 2 ... reports per frame, so a perfectly steady turn is uneven on the screen. And when a frame asks
// just before the event comes it gets nothing, and the next one double.
//
// What an event says for certain: just before its time stamp the pointer was where the event before it left it. These points are
// the way of the hand. The way after the newest point is an estimate: the speed so far says when the last position was reached,
// and the next event corrects it. Each frame gets the way up to its own time minus `behind`, just enough that the way is known
// by then. That is learned from the last events; at 60 fps the view is 3 to 5 ms later than with the plain motion.
// Nothing is lost, and only a put-back makes something up. Events that do come one by one work in the same way.
constexpr double REST_MS = 40.0;        // no event for longer than this: the hand rests
constexpr double REACH_MS = 25.0;       // so long the motion goes on by itself after a put-back
constexpr double MAX_BEHIND_MS = 20.0;
constexpr LONG RING = 1024;             // events between two frames
constexpr int POINTS = 64, OVERS = 64;  // powers of 2

struct Motion {
    // ---- from the hook thread to the game's thread
    struct Event { double arrived, stamp; int dx, dy; bool fromMiddle; };
    Event ev[RING];
    volatile LONG head, tail;

    // ---- the game's thread only
    struct Point { double t, end, x, y; };  // at `t` the hand left (x, y), at `end` it was at the next point
    Point way[POINTS];
    int points;
    double x, y, end, arrived;        // the last event: the position after it, when that was reached, when the event came
    double vx, vy;                    // the speed before it, pixels per ms
    double soonest, latest;           // learned: the next time stamp, seen from the arrival of an event
    double offNow, offBefore, since;  // from the clock of the time stamps to ours
    double behind, over;              // `over`: how far this frame went past the known way
    double overs[OVERS];
    int overCount;
    double frameAt, clock, period, wobble;  // the times of the frames, evened out
    int misses;
    double until, outX, outY;         // the way was given to the game up to here
    double putBack;                   // when the pointer was put back in the middle; 0 = the first event after that has come
    int moves, waits;                 // for the log: events while the hand moved, how often the view had to wait for one
    double gaps;                      // the time between them, ms

    void reset() {
        memset((void*)this, 0, sizeof(*this));
        offNow = offBefore = 1e18;
        since = arrived = until = -1e18;
        latest = 8.0;
        behind = 3.0;
        period = 1000.0 / 60.0;
        over = -1e18;
    }

    // The mouse comes (back) into the game: motion from before does not count. What was learned stays.
    void start() {
        tail = head;
        points = 0;
        x = y = outX = outY = vx = vy = putBack = 0.0;
        arrived = until = over = -1e18;
    }

    // One event: `stamp` is its own time (whole ms on another clock), `now` when it arrived. false = no room.
    bool push(double stamp, double now, int dx, int dy, bool fromMiddle) {
        LONG h = head;
        if (h - tail >= RING) return false;
        Event e = {now, stamp, dx, dy, fromMiddle};
        ev[h & (RING - 1)] = e;
        MemoryBarrier();
        head = h + 1;
        return true;
    }

    Point& point(int i) { return way[i & (POINTS - 1)]; }
    void addPoint(double t) {
        Point p = {t, t, x, y};
        point(points++) = p;
    }

    void add(const Event& e) {
        // The smallest difference ties the two clocks together. They run equally fast; only when the Mac sleeps one of them stands
        // still, so what is more than half a minute to a minute old does not count.
        double off = e.arrived - e.stamp;
        if (e.arrived - since > 30000.0) {
            offBefore = e.arrived - since > 60000.0 ? 1e18 : offNow;
            offNow = off;
            since = e.arrived;
        }
        if (off < offNow) offNow = off;
        double t = e.stamp + min(offNow, offBefore);
        if (points && t < point(points - 1).t) t = point(points - 1).t;
        bool back = e.fromMiddle && putBack != 0.0;
        bool moving = points && t - point(points - 1).t < (back ? 1.5 * REST_MS : REST_MS);
        double sx = 0.0, sy = 0.0;  // the speed over the last 8 ms or more
        if (moving && !back) {
            double next = t - arrived;
            soonest = max(-20.0, min(next, soonest + 0.05));
            latest = max(soonest + 0.5, min(20.0, max(next, latest - 0.05)));
            if (over > -1e17) {
                overs[overCount++ & (OVERS - 1)] = over;
                waits += over > behind + 1.0;
            }
            moves++;
            gaps += e.arrived - arrived;
            for (int i = points - 1; i >= 0 && i > points - POINTS; i--) {
                double d = t - point(i).t;
                if (d < 7.5) continue;
                if (d < REST_MS) sx = (x - point(i).x) / d, sy = (y - point(i).y) / d;
                break;
            }
        }
        over = -1e18;
        arrived = e.arrived;
        if (back) {
            if (moving) {  // the driver threw away what happened until the put-back: the same speed fills it in
                double to = max(end, putBack + (soonest + latest) / 2 + 2.0);  // 2 ms: a report on its way to the game
                point(points - 1).end = end;
                addPoint(end);
                x += vx * (to - end);
                y += vy * (to - end);
                t = to;
                sx = vx;
                sy = vy;
            }
            putBack = 0.0;
        } else if (moving && t - point(points - 1).t < 0.5) {  // one more report with the same time stamp
            x += e.dx;
            y += e.dy;
            end = max(end, arrived + soonest);
            return;
        }
        if (moving) point(points - 1).end = t;
        addPoint(t);
        x += e.dx;
        y += e.dy;
        double speed = sqrt(sx * sx + sy * sy), length = sqrt((double)e.dx * e.dx + (double)e.dy * e.dy);
        end = speed > 0.0 ? t + length / speed : arrived + (soonest + latest) / 2;
        end = max(t + 0.5, min(arrived + latest, max(arrived + soonest, end)));
        point(points - 1).end = end;
        vx = speed > 0.0 ? sx : e.dx / (end - t);
        vy = speed > 0.0 ? sy : e.dy / (end - t);
    }

    // Where the hand was at time t.
    void at(double t, double* px, double* py) {
        double toX = x, toY = y;
        if (putBack != 0.0 && t > end) {  // the driver throws an event away now: go on at the same speed
            *px = x + vx * min(REACH_MS, t - end);
            *py = y + vy * min(REACH_MS, t - end);
            return;
        }
        for (int i = points - 1; i >= 0 && i > points - POINTS; i--) {
            const Point& p = point(i);
            if (t >= p.t) {
                double part = p.end > p.t ? min(1.0, (t - p.t) / (p.end - p.t)) : 1.0;
                toX = p.x + (toX - p.x) * part;
                toY = p.y + (toY - p.y) * part;
                break;
            }
            toX = p.x;
            toY = p.y;
        }
        *px = toX;
        *py = toY;
    }

    // `behind` so that all but the worst of the last frames stay on the known way.
    double wanted() const {
        double most = -1e18, second = -1e18;
        int n = min(overCount, OVERS);
        for (int i = 0; i < n; i++) {
            if (overs[i] > most) second = most, most = overs[i];
            else if (overs[i] > second) second = overs[i];
        }
        return n ? min(MAX_BEHIND_MS, (n > 8 ? second : most) + 0.5) : behind;
    }

    // The motion for the frame that started at `frameStart`. The game asks twice in a frame, the second time gives what is new.
    void take(double frameStart, int* dx, int* dy) {
        for (; tail != head; tail++) {
            MemoryBarrier();
            add(ev[tail & (RING - 1)]);
        }
        double step = frameStart - frameAt;
        bool newFrame = step > 0.0;
        if (newFrame) {  // with vsync the pictures come at even times, the frames start a little early or late
            frameAt = frameStart;
            double err = frameStart - clock - period;
            if (fabs(err) < 4.0) {
                clock += period + 0.1 * err;
                period += 0.01 * err;
                wobble += 0.05 * (fabs(err) - wobble);
                misses = 0;
            } else {
                clock = frameStart;
                if (++misses > 3) period = max(1.0, min(50.0, step)), wobble = period, misses = 0;
            }
        }
        double now = wobble < 0.15 * period ? clock : frameStart;
        *dx = *dy = 0;
        if (!points) return;
        if (now - arrived < REST_MS) {
            over = now - end;
            if (newFrame) behind += max(-0.01 * step, min(0.03 * step, wanted() - behind));
        } else {
            over = -1e18;
            behind = wanted();
        }
        if (putBack != 0.0 && frameStart - putBack > 60.0) putBack = 0.0;
        if (now - behind > until) until = now - behind;
        double px, py;
        at(until, &px, &py);
        *dx = (int)floor(px - outX + 0.5);
        *dy = (int)floor(py - outY + 0.5);
        outX += *dx;
        outY += *dy;
    }
};

// Pure (self-test): motion / div; the remainder is carried to the next call, so no motion is lost.
static int divideMotion(int d, int div, int* rem) {
    int sum = d + *rem, out = sum / div;
    *rem = sum - out * div;
    return out;
}

// ---------------------------------------------------------------- the event thread
enum State { OFF, WANTED, STARTING, RUNNING, FAILED };
static volatile LONG g_state = OFF;
static Motion g_motion;
static bool g_spread = true;
static volatile LONG g_dx = 0, g_dy = 0;  // motion not used yet that is not in g_motion
static volatile LONG g_movedAt = 0;       // the last event, ms

static double nowMs() {
    LARGE_INTEGER t;
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}
// Whole ms for the variables both threads use. It wraps: a Mac that is on for 25 days is past the end of a LONG.
static LONG wholeMs(double ms) { return (LONG)(LONGLONG)ms; }

// The position of the pointer. An event carries a position, the motion is the distance to the one before it. When the game's
// thread has put the pointer back in the middle, a few events from before that can still come: they go on from the old
// position, and the first one that is nearer to the middle starts there.
struct Pointer {
    volatile LONG x, y;  // after the last event (writer: the hook thread)
    volatile LONG back;  // 1 = put back in the middle, no event from after that yet
    POINT middle;        // set before `back`, like backAt
    LONG backAt;         // ms

    static int apart(int ax, int ay, int bx, int by) { return max(abs(ax - bx), abs(ay - by)); }

    // The motion of an event at `pt`. `area` = where the pointer can be: Wine adds motion against its edge to the position there.
    // *fromMiddle: this is the first event after the pointer was put back.
    POINT motion(POINT pt, LONG now, const RECT& area, bool* fromMiddle) {
        int fromX = x, fromY = y;
        *fromMiddle = false;
        if (back) {
            if (apart(pt.x, pt.y, middle.x, middle.y) < apart(pt.x, pt.y, fromX, fromY)) {
                fromX = middle.x;
                fromY = middle.y;
                *fromMiddle = true;
                back = 0;
            } else if (now - backAt > 100) {
                back = 0;  // it did not work: the next frame may try again
            }
        }
        x = max(area.left, min(area.right - 1, pt.x));
        y = max(area.top, min(area.bottom - 1, pt.y));
        POINT d = {pt.x - fromX, pt.y - fromY};
        return d;
    }
};
static Pointer g_pointer;
static RECT g_area = {-32768, -32768, 32767, 32767};  // our ClipCursor rectangle in game

// Nothing here may ask Wine for the pointer: the Mac driver's main thread waits for the answer of this hook.
static LRESULT CALLBACK mouseEvent(int code, WPARAM msg, LPARAM lp) {
    if (code == HC_ACTION && msg == WM_MOUSEMOVE) {
        const MSLLHOOKSTRUCT* m = (const MSLLHOOKSTRUCT*)lp;
        double now = nowMs();
        bool fromMiddle;
        POINT d = g_pointer.motion(m->pt, wholeMs(now), g_area, &fromMiddle);
        g_movedAt = wholeMs(now);
        if (!g_spread || !g_motion.push(m->time, now, d.x, d.y, fromMiddle)) {
            InterlockedExchangeAdd(&g_dx, d.x);
            InterlockedExchangeAdd(&g_dy, d.y);
        }
    }
    return CallNextHookEx(NULL, code, msg, lp);
}

static DWORD WINAPI eventThread(void*) {
    HMODULE self = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)mouseEvent, &self);
    if (!SetWindowsHookExA(WH_MOUSE_LL, mouseEvent, self, 0)) {
        log_error("macmouse: no mouse events (error %lu), the stock mouse stays", GetLastError());
        InterlockedExchange(&g_state, FAILED);
        return 1;
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    InterlockedExchange(&g_state, RUNNING);
    log_info("macmouse: in-game mouse on the mouse events%s", g_spread ? ", motion spread evenly over the frames" : "");
    for (;;) {  // once a second also without events: Wine skips the hook of a thread that left its queue alone for 5 s
        MSG msg;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 1000, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
    }
}

static bool running() {
    if (g_state == WANTED) {
        g_state = STARTING;
        g_motion.reset();
        HANDLE t = CreateThread(NULL, 0, eventThread, NULL, 0, NULL);
        if (t) CloseHandle(t);
        else g_state = FAILED;
    }
    return g_state == RUNNING;
}

// ---------------------------------------------------------------- the game's side
static bool g_playing = false;  // the previous frame was in game too
static int g_pixelsPerPoint = 1, g_remX = 0, g_remY = 0;
static double g_frameStart = 0.0;
static int g_backs = 0, g_backsMoving = 0;

static void newFrame() {
    static double since = 0.0;
    g_frameStart = nowMs();
    if (g_frameStart - since < 10000.0) return;
    since = g_frameStart;
    Motion& m = g_motion;
    if (m.moves > 60)
        log_info("macmouse: last 10 s: %d moves, one per %.1f ms; the view had to wait for one %d times; pointer put back %d times, %d of them "
                 "while moving (behind %.1f ms, next stamp %.1f to %.1f ms after a move, frame %.2f ms, wobble %.2f)",
                 m.moves, m.gaps / m.moves, m.waits, g_backs, g_backsMoving, m.behind, m.soonest, m.latest, m.period, m.wobble);
    m.moves = m.waits = g_backs = g_backsMoving = 0;
    m.gaps = 0.0;
}

// Wine before 12 hands mouse events over when the game asks for messages, and only when it asks for every kind of input
// (winemac.drv event.c, get_event_mask): QS_ALLINPUT, touch and pen included, whatever Windows version this file is built
// for. The game asked before the server's part of this frame, so ask again: the last milliseconds count too. Wine 12 hands
// them over at once.
constexpr UINT ALL_INPUT = 0x1CFF;

void release() {
    if (!g_playing) return;
    g_playing = false;
    ClipCursor(NULL);
    RECT all = {-32768, -32768, 32767, 32767};
    g_area = all;
}

bool frame(HWND hwnd) {
    if (!running()) return false;
    GetQueueStatus(ALL_INPUT);
    int dx, dy, mx = 0, my = 0;
    g_motion.take(g_frameStart, &mx, &my);
    dx = mx + InterlockedExchange(&g_dx, 0);
    dy = my + InterlockedExchange(&g_dy, 0);
    RECT rc, cur;
    if (!hwnd || GetForegroundWindow() != hwnd) {  // like the stock code: no mouse while another window has the focus
        release();
        return true;
    }
    if (!GetClientRect(hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return true;
    // a little away from the edges: the menu bar, the Dock and the hot corners stay out of the way
    RECT area = {rc.right / 16, rc.bottom / 16, rc.right - rc.right / 16, rc.bottom - rc.bottom / 16};
    POINT middle = {rc.right / 2, rc.bottom / 2};
    MapWindowPoints(hwnd, NULL, (POINT*)&area, 2);
    MapWindowPoints(hwnd, NULL, &middle, 1);
    bool first = !g_playing;
    g_playing = true;
    if (first || !EqualRect(&area, &g_area) || !GetClipCursor(&cur) || !EqualRect(&cur, &area)) {
        ClipCursor(&area);
        g_area = area;
    }
    bool rest = wholeMs(nowMs()) - g_movedAt > (LONG)REST_MS;
    double away = max(fabs((double)g_pointer.x - middle.x) / rc.right, fabs((double)g_pointer.y - middle.y) / rc.bottom);
    if (first || (!g_pointer.back && away > (rest ? 0.05 : 0.36))) {
        g_pointer.middle = middle;
        g_pointer.backAt = wholeMs(nowMs());
        InterlockedExchange(&g_pointer.back, 1);
        SetCursorPos(middle.x, middle.y);
        if (!rest) g_motion.putBack = nowMs();
        g_backs++;
        g_backsMoving += !rest;
    }
    if (first) {  // activated or back from a menu: what moved before does not turn the view
        g_motion.start();
        return true;
    }
    int i = *(int*)VAR_MOUSE_INDEX & 1;
    ((int*)VAR_MOUSE_DX)[i] += divideMotion(dx, g_pixelsPerPoint, &g_remX);
    ((int*)VAR_MOUSE_DY)[i] += divideMotion(dy, g_pixelsPerPoint, &g_remY);
    return true;
}

// ---------------------------------------------------------------- host + self-test
// ntdll of Wine exports wine_get_host_version ("Darwin" on macOS); Windows has no such export.
static bool wineOnDarwin() {
    typedef void(__cdecl * HostFn)(const char**, const char**);
    HostFn fn = (HostFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_host_version");
    if (!fn) return false;
    const char *sys = NULL, *rel = NULL;
    fn(&sys, &rel);
    return sys && strcmp(sys, "Darwin") == 0;
}

// Retina mode, for the whole prefix (macdrv_main.c, setup_options: the first letter counts).
static bool isYes(const char* v) { return *v == 'y' || *v == 'Y' || *v == 't' || *v == 'T' || *v == '1'; }
static bool retinaMode() {
    HKEY key;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Wine\\Mac Driver", 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    char v[16] = "";
    DWORD size = sizeof(v) - 1, type = 0;
    LONG rc = RegQueryValueExA(key, "RetinaMode", NULL, &type, (BYTE*)v, &size);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS && type == REG_SZ && isYes(v);
}

struct Turn {
    double worst;  // largest deviation of one frame's motion from the average, %
    double late;   // the view behind the hand on average, ms
    int still;     // frames without motion
    int lost;      // motion that never came, px
};

// A steady turn of 1200 pixels a second for 10 s with a mouse that reports every `every` ms, `fps` frames a second of which the
// first starts at `frameAt`. bundled: like macOS 27, one event per refresh of a 60 Hz display with the stamp of its first report
// and the position after its last. plain: the motion as it comes. putBackEvery > 0: so often the pointer goes back to the middle
// while the hand moves, and the driver throws away the event that began before that.
static Turn turnModel(bool plain, double every, bool bundled, double fps, double frameAt, double putBackEvery = 0.0) {
    static Motion m;
    m.reset();
    Turn r = {};
    unsigned seed = 1;
    auto upTo = [&seed](double most) {
        seed = seed * 1103515245u + 12345u;
        return ((seed >> 16) % 1000) * 0.001 * most;
    };
    const double speed = 1.2, last = 10000.0;
    double report = every, arrive = 0.0, stamp = 0.0, warp = -1.0, nextWarp = putBackEvery > 0.0 ? 2000.0 : 1e18;
    int at = 0, before = 0, n = 0, got = 0, waiting = 0, refresh = 0;
    bool have = false, fromMiddle = false;
    for (int f = 0;; f++) {
        double start = frameAt + f * 1000.0 / fps + upTo(1.0), now = start + 1.5;
        if (start > last + 200.0) break;
        for (;;) {
            if (!have) {  // the next event
                double close = bundled ? 0.0 : report;
                while (bundled && (close = refresh * 1000.0 / 60.0 + 4.3) < report) refresh++;
                stamp = floor(report);
                for (; report <= close && report <= last; report += every) at = (int)(report * speed);
                arrive = close + 3.0 + upTo(0.6);
                have = true;
            }
            if (arrive > now || (report > last && at == before)) break;
            have = false;
            if (stamp <= warp) continue;
            if (plain) waiting += at - before;
            else m.push(stamp + 5000000.0, arrive, at - before, 0, fromMiddle);
            fromMiddle = false;
            before = at;
        }
        int dx = waiting, dy = 0;
        waiting = 0;
        if (!plain) m.take(start, &dx, &dy);
        got += dx;
        if (now > nextWarp) {
            nextWarp += putBackEvery;
            warp = m.putBack = now;
            before = (int)(floor(now / every) * every * speed);  // where the pointer was
            fromMiddle = true;
        }
        if (now > 1500.0 && now < last - 100.0) {
            n++;
            if (dx == 0) r.still++;
            r.worst = max(r.worst, 100.0 * fabs(dx * fps / (1000.0 * speed) - 1.0));
            r.late += now - got / speed;
        }
    }
    r.late /= n;
    r.lost = at - got;
    return r;
}

void selfTest() {
    // {report every ms, bundled per refresh, fps, start of the first frame}: the frames ask 2 ms after the event comes, and just when it comes
    const struct { double every; bool bundled; double fps, frameAt, worst, late; } turns[] = {
        {8.0, true, 60, 9.0, 16, 17},   {8.0, true, 60, 6.0, 16, 32},    {1.0, true, 60, 9.0, 11, 10},   {1.0, true, 60, 6.0, 11, 26},
        {11.25, true, 60, 9.0, 36, 21}, {16.0, true, 60, 9.0, 41, 26},   {8.0, false, 60, 9.0, 16, 16},  {1.0, false, 60, 9.0, 11, 8},
        {8.0, true, 300, 0.7, 1e9, 32}, {8.0, false, 300, 0.7, 1e9, 16},
    };
    bool ok = true;
    char text[600] = "";
    for (auto& c : turns) {
        Turn t = turnModel(false, c.every, c.bundled, c.fps, c.frameAt);
        bool good = t.worst <= c.worst && t.late <= c.late && t.still == 0 && t.lost == 0;
        ok = ok && good;
        size_t len = strlen(text);
        _snprintf_s(text + len, sizeof(text) - len, _TRUNCATE, "%s%.4g ms%s %.0f fps: %.0f%%, %.1f ms%s", len ? "; " : "", c.every, c.bundled ? " bundled" : "",
                    c.fps, t.worst, t.late, good ? "" : " WRONG");
        if (!good) log_error("self-test: in-game mouse on a Mac: turn %.4g ms: worst %.0f%%, late %.1f, still %d, lost %d", c.every, t.worst, t.late, t.still, t.lost);
    }
    Turn plain = turnModel(true, 8.0, true, 60, 9.0), unlucky = turnModel(true, 8.0, true, 60, 6.0), back = turnModel(false, 8.0, true, 60, 9.0, 610.0);
    log_info("self-test: in-game mouse on a Mac, steady turn (model; reports every .., largest deviation of a frame, view behind the hand): %s", text);
    log_info("self-test: in-game mouse on a Mac, the same with the motion as it comes: %.0f%%, %.1f ms; frames that ask just when it comes: %.0f%%, %d frames "
             "without motion; with the pointer put back every 0.6 s: %.0f%%, %d frames without motion, %d of 12000 px lost",
             plain.worst, plain.late, unlucky.worst, unlucky.still, back.worst, back.still, back.lost);
    ok = ok && plain.worst > 35.0 && plain.lost == 0 && unlucky.still > 20 && back.worst < 75.0 && back.still == 0 && abs(back.lost) < 25;

    static Motion m;  // more events than there is room for: the caller gets them back
    m.reset();
    int kept = 0, dx, dy, sum = 0;
    for (int i = 0; i < RING + 10; i++) kept += m.push(i, i, 1, -1, false) ? 1 : 0;
    m.take(100000.0, &dx, &dy);
    ok = ok && kept == RING && dx == RING && dy == -RING;
    m.push(5.0, 200000.0, 7, 0, false);  // another clock (the Mac slept): the motion still comes, in the next frames
    for (double t = 200000.0; t < 200100.0; t += 10.0) {
        m.take(t, &dx, &dy);
        sum += dx;
    }
    ok = ok && sum == 7;
    if (ok) log_info("self-test: in-game mouse on a Mac ok (even motion, none lost)");
    else log_error("self-test: in-game mouse on a Mac wrong (kept %d, %d %d, late event %d)", kept, dx, dy, sum);

    // The pointer: put back in the middle at 300, one event from before that still comes; then motion against an edge.
    static Pointer w;
    w = Pointer();
    RECT area = {0, 0, 1000, 600};
    const POINT to[] = {{280, 0}, {300, 5}, {320, 10}, {520, 303}, {545, 306}, {999, 306}, {1010, 306}, {1012, 306}};
    int way[2] = {0, 0}, fromMiddle = 0;
    for (int i = 0; i < 8; i++) {
        if (i == 2) {
            w.middle.x = 500;
            w.middle.y = 300;
            w.back = 1;
        }
        bool first;
        POINT d = w.motion(to[i], i, area, &first);
        way[0] += d.x;
        way[1] += d.y;
        if (first) fromMiddle += i;
    }
    const double days = 24.0 * 3600.0 * 1000.0;  // also right after 24.8 days, when whole ms do not fit in a LONG any more
    bool longOn = wholeMs(24.9 * days + 50.0) - wholeMs(24.9 * days) == 50 && wholeMs(60.0 * days + 50.0) - wholeMs(60.0 * days) == 50;
    if (way[0] == 320 + 45 + 454 + 11 + 13 && way[1] == 10 + 6 && !w.back && fromMiddle == 3 && longOn)
        log_info("self-test: in-game mouse on a Mac: the pointer goes back to the middle without a jump in the view");
    else log_error("self-test: in-game mouse on a Mac: wrong motion around the way back to the middle (%d, %d; %d)", way[0], way[1], fromMiddle);

    const int steps[] = {3, 3, 1, 0, 1, -5, -1, 1, -7, 2, 40, -3};
    int rem = 0, in = 0, out = 0, rem1 = 0, out1 = 0;
    bool close = true;
    for (int st : steps) {
        in += st;
        out += divideMotion(st, 2, &rem);
        out1 += divideMotion(st, 1, &rem1);
        close = close && abs(2 * out - in) <= 1;
    }
    if (close && 2 * out + rem == in && out1 == in && rem1 == 0 && isYes("y") && isYes("Y") && !isYes("n") && !isYes(""))
        log_info("self-test: in-game mouse in the Mac driver's Retina mode ok (2 pixels per point: half the motion, none lost)");
    else
        log_error("self-test: in-game mouse in Retina mode wrong (in %d, out %d, remainder %d, off %d)", in, out, rem, out1);
}

void install() {
    if (!wineOnDarwin() || patch::dryRun() || mod_testmode::active()) return;  // the test mode never touches the real pointer
    char v[4] = "";
    if (GetEnvironmentVariableA("COD2O_MOUSEWARP", v, sizeof(v)) && v[0] == '1') {
        log_info("macmouse: off (COD2O_MOUSEWARP=1): stock in-game mouse with a pointer warp per frame");
        return;
    }
    if (GetEnvironmentVariableA("COD2O_MOUSESPREAD", v, sizeof(v)) && v[0] == '0') g_spread = false;
    if (retinaMode()) {
        g_pixelsPerPoint = 2;
        log_info("macmouse: Retina mode of Wine's Mac driver: 2 pixels per point, in-game mouse motion halved (same speed as without it)");
    }
    hooks::onFrame(newFrame);
    g_state = WANTED;
}

}  // namespace mod_macmouse
