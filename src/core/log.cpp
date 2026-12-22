#include "log.h"

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <share.h>

#include "../game/cod2.h"

static CRITICAL_SECTION g_lock;
static bool g_lockReady = false;
static FILE* g_file = NULL;
static bool g_console = false;

// Lines logged before the file is open are kept and written once it is.
static char g_early[8192];
static size_t g_earlyLen = 0;

static void ensureLock() {
    if (!g_lockReady) {
        InitializeCriticalSection(&g_lock);
        g_lockReady = true;
    }
}

void log_open(const char* path) {
    ensureLock();
    EnterCriticalSection(&g_lock);
    if (!g_file) {
        // Keep the previous session's log (a start-up retry overwrites this one): cod2online.log -> cod2online.prev.log.
        size_t n = strlen(path);
        if (n > 4 && _stricmp(path + n - 4, ".log") == 0) {
            char prev[MAX_PATH + 32];
            _snprintf_s(prev, sizeof(prev), _TRUNCATE, "%.*s.prev.log", (int)(n - 4), path);
            MoveFileExA(path, prev, MOVEFILE_REPLACE_EXISTING);
        }
        // Shared for reading: the prelauncher's start-up watchdog and the launcher's read cod2online.log while the game runs.
        // fopen_s opens with deny-all sharing on Windows (a second open gets error 32); _fsopen(_SH_DENYWR) keeps other
        // writers out but lets readers in.
        g_file = _fsopen(path, "w", _SH_DENYWR);
        if (g_file && g_earlyLen) {
            fwrite(g_early, 1, g_earlyLen, g_file);
            fflush(g_file);
        }
    }
    LeaveCriticalSection(&g_lock);
}

void log_close() {
    if (!g_lockReady) return;
    EnterCriticalSection(&g_lock);
    if (g_file) { fclose(g_file); g_file = NULL; }
    LeaveCriticalSection(&g_lock);
}

void log_setConsoleReady(bool ready) { g_console = ready; }

static void logv(const char* level, const char* fmt, va_list ap, bool console = true) {
    ensureLock();
    char msg[2048];
    vsnprintf(msg, sizeof(msg), fmt, ap);

    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[2200];
    int n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%02d:%02d:%02d.%03d [%s] %s\n",
                        t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, level, msg);
    if (n < 0) n = (int)strlen(line);

    EnterCriticalSection(&g_lock);
    if (g_file) {
        fwrite(line, 1, n, g_file);
        fflush(g_file);
    } else if (g_earlyLen + n < sizeof(g_early)) {
        memcpy(g_early + g_earlyLen, line, n);
        g_earlyLen += n;
    }
    LeaveCriticalSection(&g_lock);

    OutputDebugStringA(line);

    // The console is only safe to use from the main thread after Com_Init started.
    if (console && g_console && cod2::isMainThread())
        cod2::Com_Printf("^5CoD2Online^7: %s\n", msg);
}

void log_quiet(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); logv("info", fmt, ap, false); va_end(ap);
}

void log_info(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); logv("info", fmt, ap); va_end(ap);
}

void log_error(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); logv("ERROR", fmt, ap); va_end(ap);
}
