// Modern-Windows fixes for CoD2MP_s.exe that need no renderer (see docs/FIXES.md).
#include <windows.h>
#include <mmsystem.h>
#include <stdlib.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

namespace mod_fixes {

// ---------------------------------------------------------------- DPI awareness
// Without a manifest the game is DPI-unaware: at 125-200 % scaling Windows bitmap-stretches
// the windowed game (blurry, wrong client size) and reports scaled mouse/monitor coordinates.
static void setDpiAware() {
    HMODULE user32 = GetModuleHandleA("user32.dll");
    typedef BOOL(WINAPI * SetCtx)(HANDLE);
    SetCtx setCtx = user32 ? (SetCtx)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
    if (setCtx && setCtx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */)) {
        log_info("DPI awareness: per-monitor v2");
        return;
    }
    typedef BOOL(WINAPI * SetAware)();
    SetAware setAware = user32 ? (SetAware)GetProcAddress(user32, "SetProcessDPIAware") : NULL;
    if (setAware && setAware()) log_info("DPI awareness: system aware");
    else log_error("DPI awareness could not be set (error %lu)", GetLastError());
}

// ---------------------------------------------------------------- timer resolution
// The frame limiter (com_maxfps) sleeps with Sleep()/timeGetTime(). Since Windows 10 2004
// the 1 ms timer resolution is per process and no longer inherited from other programs,
// so without this the game sleeps in 15.6 ms steps: uneven frame pacing, fps caps at 64.
static void setTimerResolution() {
    MMRESULT r = timeBeginPeriod(1);
    if (r == TIMERR_NOERROR) log_info("timer resolution: 1 ms");
    else log_error("timeBeginPeriod(1) failed (%u)", r);

    // Opt out of Windows 11 power throttling of the timer resolution when the window is
    // hidden/minimized (PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION).
    typedef BOOL(WINAPI * SetInfo)(HANDLE, int, LPVOID, DWORD);
    SetInfo setInfo = (SetInfo)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
    if (setInfo) {
        struct { ULONG Version, ControlMask, StateMask; } state = {1, 0x4, 0};
        setInfo(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &state, sizeof(state));
    }
}

// ---------------------------------------------------------------- CPU affinity
// Old "fix" guides and compatibility shims pin the game to one core; the multithreaded
// renderer (r_smp_backend) then stalls. Use all cores unless cod2o_autoaffinity is 0.
static void applyAffinity() {
    cod2::dvar_t* d = cod2::Dvar_RegisterBool("cod2o_autoaffinity", true, cod2::DVAR_ARCHIVE);
    if (!d || !d->current.boolean) {
        log_info("CPU affinity left unchanged (cod2o_autoaffinity 0)");
        return;
    }
    DWORD_PTR proc = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) return;
    if (proc == sys) {
        log_info("CPU affinity: all cores (mask 0x%08X)", (unsigned)sys);
        return;
    }
    if (SetProcessAffinityMask(GetCurrentProcess(), sys))
        log_info("CPU affinity: 0x%08X -> all cores 0x%08X", (unsigned)proc, (unsigned)sys);
    else
        log_error("SetProcessAffinityMask failed (%lu)", GetLastError());
}

// ---------------------------------------------------------------- message boxes
// Every engine MessageBoxA (fatal errors, DirectX errors, safe-mode questions) goes through
// one import slot. Log the text; in headless test runs answer it instead of blocking on an
// invisible desktop.
typedef int(WINAPI* MessageBoxAFn)(HWND, LPCSTR, LPCSTR, UINT);
static MessageBoxAFn g_messageBoxA = NULL;

static int WINAPI hookMessageBoxA(HWND hwnd, LPCSTR text, LPCSTR caption, UINT type) {
    log_error("message box '%s': %s", caption ? caption : "", text ? text : "");
    if (mod_isHeadless()) {
        UINT kind = type & 0xF;
        if (kind == MB_YESNO || kind == MB_YESNOCANCEL) return IDNO;
        if (kind == MB_OKCANCEL || kind == MB_RETRYCANCEL) return IDCANCEL;
        if (kind == MB_ABORTRETRYIGNORE) return IDABORT;
        return IDOK;
    }
    return g_messageBoxA(hwnd, text, caption, type);
}

static void hookMessageBoxes() {
    FARPROC real = GetProcAddress(GetModuleHandleA("user32.dll"), "MessageBoxA");
    uintptr_t current = *(uintptr_t*)cod2::IAT_MESSAGEBOXA;
    if (!real || current != (uintptr_t)real) {
        if (patch::dryRun()) { log_info("self-test: MessageBoxA import not bound yet (checked at run time)"); return; }
        log_error("MessageBoxA import slot not found, message boxes are not logged");
        return;
    }
    g_messageBoxA = (MessageBoxAFn)real;
    patch::u32("MessageBoxA import", cod2::IAT_MESSAGEBOXA, (uint32_t)current, (uint32_t)(uintptr_t)hookMessageBoxA);
}

void installEarly() {
    setDpiAware();
    setTimerResolution();
}

void install() {
    // Black screen / multi-minute hang at startup: the voice-chat init enumerates the
    // Windows mixer lines (mixerGetLineInfoA) and on modern Windows this loops for a very
    // long time or never finishes when no/unusual capture devices exist. Skip the voice
    // mixer init and the voice packet path that depends on it (voice chat is lost).
    // Reference: CoD2x hook.cpp "Patch black screen / long loading on game startup".
    static const unsigned char pushEbp[1] = {0x55}, ret[1] = {0xC3};
    patch::bytes("voice mixer init", 0x004B8DD0, pushEbp, ret, 1);
    static const unsigned char callVoicePacket[5] = {0xE8, 0x7D, 0xFC, 0xFF, 0xFF};
    patch::nop("CL_VoicePacket call", 0x0040E94E, callVoicePacket, 5);

    // "Run in safe mode?" after any crash (marker file __CoD2MP_s left behind): modal
    // dialog before the window exists, hides behind other windows. Always skip it.
    static const unsigned char jne6[2] = {0x75, 0x06};
    patch::nop("safe mode dialog 1", 0x004664CD, jne6, 2);
    static const unsigned char jle[1] = {0x7E}, jmp[1] = {0xEB};
    patch::bytes("safe mode dialog 2", 0x004664D3, jle, jmp, 1);

    // "Set Optimal Settings?" / "Recommended Settings Update" modal dialogs on first start
    // and after a driver/hardware change: they reset the user's video settings and block
    // startup. Skipped; defaults from default_mp.cfg are used.
    static const unsigned char callOpt1[5] = {0xE8, 0x18, 0xF9, 0xFF, 0xFF};
    static const unsigned char callOpt2[5] = {0xE8, 0x34, 0x6D, 0x00, 0x00};
    patch::nop("optimal settings dialog 1", 0x004345C3, callOpt1, 5);
    patch::nop("optimal settings dialog 2", 0x0042D1A7, callOpt2, 5);

    hookMessageBoxes();
    hooks::onComInitDone(applyAffinity);
}

}  // namespace mod_fixes
