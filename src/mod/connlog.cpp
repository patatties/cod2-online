// Connect / load diagnostics and the connect timeout (FIXES #22).
//
// * cod2online.log gets one line per client connection state change (with the server address and the time spent
//   in the previous state), the fs_game / sv_pure of the server, "in game" with the total join time, and
//   every engine error message (com_errorMessage, e.g. "unpure client", kicks, timeouts).
// * Connect timeout: the stock client retries "Awaiting connection/challenge" forever on a black screen when the
//   server does not answer. After cod2o_connectTimeout seconds (default 30, 0 = stock behaviour) in a state before
//   the gamestate (connecting/challenging) we disconnect and show the stock error popup with the reason.
//   Downloads and map loading come after the gamestate and are never cut off.
// * Watchdog thread: if the main thread finishes no frame for 10 s (map load, a hang) the log says so, with the
//   code address it is executing (module+offset); "back after N s" when frames resume. The thread starts at load, so a
//   slow or stuck start-up (before the first frame) is logged too: then at 30/60/120/300 s, without sampling in the
//   first seconds (the Wine/Rosetta start-up crash window). COD2ONLINE_DEBUG=1 samples
//   every 5 s instead of at 10/30/60/120 s and logs a status line every 5 s while connecting.
// * Rolling console log: "+set logfile 2" (console_mp.log in <home>\main, flushed per line) is prepended to the
//   command line; the previous session's file is kept as console_mp.prev.log. A user/launcher "+set logfile" wins.
// * Raw auth status as error (FIXES #23): a server whose key check was altered ("cracked" servers) answers a client
//   with a VALID CD key with "error\nKEY_IS_GOOD" (the stock 1.3 server, exe 0x453AB9, sends "error\n<status>" when
//   the authorize server's verdict is neither accept, deny nor demo; for a genuine key the authorize server says
//   "accept KEY_IS_GOOD", so only an altered verdict compare ends up there). The stock popup showed the bare token;
//   we replace com_errorMessage with an English explanation. Nothing about the key check itself is changed.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod.h"
#include "../core/address.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"
#include "../proxy/vfs.h"

namespace mod_connlog {

static bool g_debug = false;
static bool g_comErrorOk = false;   // Com_Error prologue as expected (checked at install and by the self-test)
static cod2::dvar_t* g_timeout = NULL;
static int g_state = -1;
static DWORD g_stateSince = 0;     // tick of the last state change
static DWORD g_connectStart = 0;   // tick when the state left "disconnected"
static DWORD g_lastStatus = 0;
static bool g_timedOut = false;
static DWORD g_reportMenusAt = 0;   // after a timeout: log which menus the drop left open (error popup)
static char g_lastError[256];
static volatile LONG g_lastFrame = 0;   // GetTickCount of the last frame (watchdog)
static volatile LONG g_frames = 0;      // Com_Frame calls since the mod loaded (<= 1: start-up, no finished frame yet)
static volatile LONG g_clientState = 0;

static const char* stateName(int s) {
    // clientState (exe 0x609FE0), names after the stock connect screen texts
    static const char* names[] = {"disconnected", "cinematic", "logo", "connecting (awaiting connection)",
                                  "challenging (awaiting challenge)", "connected (awaiting gamestate / downloading)",
                                  "loading map", "primed (map loaded)", "active (in game)"};
    return s >= 0 && s < (int)(sizeof(names) / sizeof(names[0])) ? names[s] : "?";
}

// Value of a dvar as text, whatever its type (type 0 bool, 1 float, 5 int, 7 string; reading .string of a
// non-string dvar crashes: sv_pure is a bool).
static const char* dvarStr(const char* name) {
    static char buf[4][32];
    static int slot = 0;
    cod2::dvar_t* d = cod2::Dvar_FindVar(name);
    if (!d) return "";
    if (d->type == 7) return d->current.string ? d->current.string : "";
    char* b = buf[slot++ & 3];
    if (d->type == 0) _snprintf_s(b, 32, _TRUNCATE, "%d", d->current.boolean ? 1 : 0);
    else if (d->type == 1) _snprintf_s(b, 32, _TRUNCATE, "%g", d->current.value);
    else if (d->type == 5) _snprintf_s(b, 32, _TRUNCATE, "%d", d->current.integer);
    else _snprintf_s(b, 32, _TRUNCATE, "(type %d)", d->type);
    return b;
}

static void copySafe(char* out, size_t cap, const char* in) {   // printable ASCII only (log stays one line)
    size_t n = 0;
    for (; in && *in && n + 1 < cap; in++) out[n++] = (*in >= 32 && *in < 127) ? *in : ' ';
    out[n] = 0;
}

static const char* server() { return (const char*)cod2::VAR_CLS_SERVERNAME; }

// Engine error tokens that the stock popup shows raw, with a readable English text (FIXES #23).
static const char* kKeyIsGoodText =
    "This server refused your valid CD key (it answered \"KEY_IS_GOOD\"). Modified (\"cracked\") servers do this to "
    "players with a genuine key. CoD2 Online does not change the key check; please join another server.";

static bool isToken(const char* err, const char* token) {   // case-insensitive, surrounding whitespace ignored
    while (*err == ' ' || *err == '\t' || *err == '\n' || *err == '\r') err++;
    size_t n = strlen(token);
    if (_strnicmp(err, token, n) != 0) return false;
    for (err += n; *err; err++)
        if (*err != ' ' && *err != '\t' && *err != '\n' && *err != '\r') return false;
    return true;
}

// Returns true when com_errorMessage was replaced (the next frame sees the new text).
static bool explainError(const char* err) {
    if (!isToken(err, "KEY_IS_GOOD")) return false;
    char addr[96];
    copySafe(addr, sizeof(addr), server());
    // No "key_" in this line: the prelauncher's upload filter drops lines containing it.
    log_error("connect: server %s refused a valid CD key (auth status 'KEY IS GOOD' sent back as an error): a modified "
              "(\"cracked\") server that turns away genuine keys. Not caused by CoD2 Online; join another server", addr);
    cod2::dvar_t* d = cod2::Dvar_FindVar("com_errorMessage");
    if (!d || d->type != 7) return false;
    cod2::Dvar_SetString(d, kKeyIsGoodText);
    return true;
}

static void giveUp(int seconds) {
    char addr[96], msg[256];
    copySafe(addr, sizeof(addr), server());
    log_error("connect: no answer from %s after %d s (%s); giving up (cod2o_connectTimeout %d). The server is down, "
              "unreachable from this network, or ignores this client (ban / firewall)", addr, seconds,
              stateName(g_state), g_timeout ? g_timeout->current.integer : 0);
    _snprintf_s(msg, sizeof(msg), _TRUNCATE, "Server %s does not answer (%d seconds).", addr, seconds);
    g_timedOut = true;
    g_reportMenusAt = GetTickCount() + 1000;
    // The engine's own drop: disconnects and shows the stock error popup with the message (as "Server connection
    // timed out" etc. do). Com_Error longjmps to the setjmp in the main loop (exe 0x435276) around the frame body we
    // run in; nothing on our stack needs unwinding. Fallback if the code is not what we expect: a queued disconnect.
    if (g_comErrorOk)
        ((void(__cdecl*)(int, const char*, ...))cod2::FN_COM_ERROR)(cod2::ERR_DROP, "%s", msg);
    cod2::Cbuf_AddText("disconnect\n");
}

static void frame() {
    DWORD now = GetTickCount();
    InterlockedExchange(&g_lastFrame, (LONG)now);
    InterlockedIncrement(&g_frames);
    if (cod2::isDedicated()) return;
    int st = *(volatile int*)cod2::VAR_CLIENT_STATE;
    InterlockedExchange(&g_clientState, st);

    // engine error messages (Com_Error drop -> error popup)
    const char* err = dvarStr("com_errorMessage");
    if (strncmp(err, g_lastError, sizeof(g_lastError) - 1) != 0) {
        strncpy_s(g_lastError, sizeof(g_lastError), err, _TRUNCATE);
        char shown[sizeof(g_lastError)];
        copySafe(shown, sizeof(shown), err);
        if (shown[0]) log_info("engine error: %s", shown);
        explainError(shown);
    }

    if (st != g_state) {
        char addr[96];
        copySafe(addr, sizeof(addr), server());
        DWORD in = g_state >= 0 ? now - g_stateSince : 0;
        if (g_state < 3 && st >= 3) {
            g_connectStart = now;
            g_timedOut = false;
            log_info("connect: %s -> %s, server %s", stateName(g_state), stateName(st), addr);
        } else if (st >= 5 && g_state < 5 && g_state > 1) {
            log_info("connect: %s -> %s after %lu ms: server %s answered", stateName(g_state), stateName(st), in, addr);
        } else if (st == cod2::CLIENT_STATE_ACTIVE) {
            char game[64];
            copySafe(game, sizeof(game), dvarStr("fs_game"));
            log_info("connect: in game on %s (fs_game '%s', sv_pure %s), %.1f s after connect", addr, game, dvarStr("sv_pure"),
                     g_connectStart ? (now - g_connectStart) / 1000.0 : 0.0);
        } else {
            log_info("connect: %s -> %s after %lu ms (server %s)", g_state >= 0 ? stateName(g_state) : "start",
                     stateName(st), in, addr);
        }
        if (st >= 7 && g_state < 7) vfs::LogStats("map loaded");   // once per map load (primed, or straight to active)
        g_state = st;
        g_stateSince = now;
        g_lastStatus = now;
    }

    if (g_reportMenusAt && (int)(now - g_reportMenusAt) >= 0) {
        g_reportMenusAt = 0;
        char* dc = menu::displayContext();
        char* stack[menu::MAX_OPEN_MENUS];
        int n = dc ? menu::openMenus(dc, stack, menu::MAX_OPEN_MENUS) : 0;
        char line[256] = "";
        for (int i = 0; i < n; i++) {
            const char* m = menu::menuName(stack[i]);
            if (i) strncat_s(line, sizeof(line), " ", _TRUNCATE);
            strncat_s(line, sizeof(line), m ? m : "?", _TRUNCATE);
        }
        log_info("connect: after the timeout: client state %s, open menus [%s]", stateName(st), line);
    }

    if (st == 3 || st == 4) {   // before the gamestate: nothing from the server yet
        int secs = (int)((now - g_stateSince) / 1000);
        int limit = g_timeout ? g_timeout->current.integer : 0;
        if (g_debug && now - g_lastStatus >= 5000) {
            g_lastStatus = now;
            log_info("connect: still %s after %d s", stateName(st), secs);
        }
        if (limit > 0 && secs >= limit && !g_timedOut) giveUp(secs);
    }
}

// ------------------------------------------------------------------ watchdog
static DWORD WINAPI watchdog(void*) {
    DWORD tid = 0;
    while (!(tid = *(volatile DWORD*)cod2::VAR_MAIN_THREAD_ID)) {
        if (cod2::isDedicated()) return 0;
        Sleep(500);
    }
    HANDLE main = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    static const int marks[] = {10, 30, 60, 120, 300};
    static const int marksStart[] = {30, 60, 120, 300};   // start-up: no sampling in the first seconds (Wine/Rosetta crash window)
    int next = 0;
    bool stalled = false;
    for (;;) {
        Sleep(1000);
        if (cod2::isDedicated()) return 0;   // dedicated servers present no frames (no framepacing first-frame line): nothing to watch
        DWORD last = (DWORD)g_lastFrame;
        if (!last) continue;
        DWORD secs = (GetTickCount() - last) / 1000;
        if (secs < 10) {
            if (stalled) log_info("watchdog: main thread back (frames running again)");
            stalled = false;
            next = 0;
            continue;
        }
        bool starting = g_frames <= 1;   // frame() runs at the start of Com_Frame: the first frame itself is still start-up
        const int* m = starting ? marksStart : marks;
        int nmarks = starting ? 4 : 5;
        bool due = g_debug ? (secs >= (DWORD)(starting ? 30 : 10) && (!stalled || secs % 5 == 0)) : (next < nmarks && (int)secs >= m[next]);
        if (!due) continue;
        if (!g_debug) next++;
        stalled = true;
        // Suspend only to read eip; resume before anything that may take a lock the main thread could hold.
        DWORD eip = 0, stack[96] = {};
        SIZE_T got = 0;
        if (main && SuspendThread(main) != (DWORD)-1) {
            CONTEXT c;
            c.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(main, &c)) {
                eip = c.Eip;
                ReadProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)c.Esp, stack, sizeof(stack), &got);
            }
            ResumeThread(main);
        }
        char where[MAX_PATH + 48];
        describeAddress(eip, where, sizeof(where));
        // Likely callers: stack values that point into the game exe code (0x401000-0x593000) or the renderer DLL.
        HMODULE gfx = *(HMODULE*)cod2::VAR_GFX_MODULE;
        char callers[160] = "";
        int found = 0;
        for (SIZE_T i = 0; i < got / 4 && found < 6; i++) {
            DWORD v = stack[i];
            bool exe = v >= 0x401000 && v < 0x593000;
            bool inGfx = gfx && v >= (DWORD)(uintptr_t)gfx && v < (DWORD)(uintptr_t)gfx + 0x1D0000;
            if (!exe && !inGfx) continue;
            char one[32];
            _snprintf_s(one, sizeof(one), _TRUNCATE, inGfx ? " gfx+0x%lX" : " 0x%06lX", inGfx ? v - (DWORD)(uintptr_t)gfx : v);
            strncat_s(callers, sizeof(callers), one, _TRUNCATE);
            found++;
        }
        if (starting)
            log_info("watchdog: main thread has not finished a frame for %lu s (starting up, no finished frame yet), executing at %s; stack:%s",
                     secs, where, found ? callers : " -");
        else
            log_info("watchdog: main thread has not finished a frame for %lu s (client state %s), executing at %s; "
                     "stack:%s", secs, stateName((int)g_clientState), where, found ? callers : " -");
    }
}

// ------------------------------------------------------------------ console log
static void rotateConsoleLog() {
    char cur[MAX_PATH + 32], prev[MAX_PATH + 32];
    _snprintf_s(cur, sizeof(cur), _TRUNCATE, "%s\\main\\console_mp.log", paths::home());
    _snprintf_s(prev, sizeof(prev), _TRUNCATE, "%s\\main\\console_mp.prev.log", paths::home());
    if (GetFileAttributesA(cur) != INVALID_FILE_ATTRIBUTES) MoveFileExA(cur, prev, MOVEFILE_REPLACE_EXISTING);
}

void install() {
    char env[8];
    static const char kComError[] = "\x55\x8B\xEC\x83\xE4\xF8\x83\xEC\x08";
    g_comErrorOk = patch::bytes("Com_Error (connect timeout)", cod2::FN_COM_ERROR, kComError, kComError, 9);
    g_debug = GetEnvironmentVariableA("COD2ONLINE_DEBUG", env, sizeof(env)) > 0 && env[0] == '1';
    if (paths::home()[0]) {
        rotateConsoleLog();
        hooks::prependCommandLine("+set logfile 2 ");
    }
    hooks::onSvInit([] {
        g_timeout = cod2::Dvar_RegisterInt("cod2o_connectTimeout", 30, 0, 600, cod2::DVAR_ARCHIVE);
        // Test mode only (COD2ONLINE_TESTMODE=1): block the main thread for N s, for the watchdog regression test.
        if (mod_testmode::active())
            cod2::Cmd_AddCommand("cod2o_teststall", [] { Sleep(1000 * (DWORD)atoi(cod2::Cmd_Argc() > 1 ? cod2::Cmd_Argv(1) : "12")); });
    });
    hooks::onFrame(frame);
    hooks::onComInitDone([] { if (g_debug) log_info("debug logging on (COD2ONLINE_DEBUG=1)"); });
    // The watchdog also covers the start-up phase (before the first frame): start it now, with the current tick as the last
    // "frame". The thread itself waits for the engine's main thread id and leaves a dedicated server alone.
    InterlockedExchange(&g_lastFrame, (LONG)GetTickCount());
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
}

}  // namespace mod_connlog
