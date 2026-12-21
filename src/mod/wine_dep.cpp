// Keep DEP on under Wine (macOS + Rosetta 2 start-up workaround, FIXES.md row 34).
//
// Hypothesis (from the source research; work\notes\cod2-mac-perf.md run 26 and
// work\notes\cod2-mac-memset-progress.md section 5): CoD2's modules predate NX_COMPAT (CoD2MP_s_retail.exe and
// gfx_d3d_mp_x86_s.dll have DllCharacteristics 0x0000), so Wine's loader turns DEP off for the whole process
// (dlls/ntdll/loader.c alloc_module: NtSetInformationProcess(ProcessExecuteFlags, MEM_EXECUTE_OPTION_ENABLE) for
// every module without IMAGE_DLLCHARACTERISTICS_NX_COMPAT) and maps every readable page RWX
// (dlls/ntdll/unix/virtual.c force_exec: RW -> RWX). Under Rosetta 2 the first write to a fresh RWX page would
// trap through Rosetta's single exception thread, about 200x slower: DXVK's zero-fills of new buffers would run
// at ~1 MB/s instead of GB/s (run 26: 229 s inside memset for 252.9 MB; one 108-261 KB call in progress for many
// seconds).
//
// The Mac probe did NOT confirm that hypothesis (work\probes\memsetprobe-nonx.exe, runs 28/29 in
// work\notes\cod2-mac-perf.md): a non-NX exe under the same Wine 11.23 started with ProcessExecuteFlags 0x2
// (DEP off), its fresh VirtualAlloc reported Protect 0x4 (VirtualQuery shows the Win32 protection, so that alone
// does not rule out forced exec) and its first pass ran at 6.4 GB/s, i.e. fast like on Windows, which is the
// counter-evidence. The game process may differ (DXVK/MoltenVK buffers, several threads), so this is tested A/B in
// the game on the Mac.
// The log line records the process flags before and after the call, so the log shows whether the call took
// effect; if the game does not get faster, COD2O_DEP_KEEP=0 (or reverting this file) is all it takes.
//
// Wine only: turn DEP back on permanently, as early as possible (modInit, right after the Wine log line, before
// the renderer loads gfx_d3d_mp_x86_s.dll; repeated defensively at Direct3DCreate9 and CreateDevice):
//
//   NtSetInformationProcess(GetCurrentProcess(), ProcessExecuteFlags (0x22),
//                           MEM_EXECUTE_OPTION_DISABLE (0x1) | MEM_EXECUTE_OPTION_PERMANENT (0x8), 4)
//
// Wine's process.c (ProcessExecuteFlags) stores the flags and calls virtual_set_force_exec(FALSE), which strips
// the forced PROT_EXEC from all existing views; new allocations are mapped RW. Wine's loader calls with
// MEM_EXECUTE_OPTION_ENABLE for later non-NX modules (gfx_d3d_mp_x86_s.dll, the game's mss32_orig.dll) are then
// refused with STATUS_ACCESS_DENIED because MEM_EXECUTE_OPTION_PERMANENT is set, so DEP stays on.
// The ntdll functions are resolved with GetProcAddress (nothing imported), and nothing runs on Windows: the call
// and the log lines are gated on ntdll exporting wine_get_version, so Windows behaviour and log do not change.
//
// COD2O_DEP_KEEP=0 skips the call (A/B on the Mac). Default under Wine: on. Log lines (one line):
//   dep: kept on under Wine (ProcessExecuteFlags 0x2 -> 0x9: no-exec permanent); status 0x00000000
//   dep: could not keep DEP on (status 0x........; ProcessExecuteFlags was 0x........)   (hex values, %08lX / %lX)
//   dep: skipped (COD2O_DEP_KEEP=0); DEP stays off under Wine
// keepDepOn() is idempotent: after a successful call (or the opt-out) the later calls return at once.
#include "wine_dep.h"

#include <windows.h>

#include "../core/log.h"

namespace mod_wine_dep {

typedef LONG(WINAPI* NtSetInformationProcessFn)(HANDLE, ULONG, PVOID, ULONG);
typedef LONG(WINAPI* NtQueryInformationProcessFn)(HANDLE, ULONG, PVOID, ULONG, PULONG);

static const ULONG kProcessExecuteFlags = 0x22;  // ProcessExecuteFlags (PROCESSINFOCLASS)
static const ULONG kExecDisable = 0x1;           // MEM_EXECUTE_OPTION_DISABLE
static const ULONG kExecPermanent = 0x8;         // MEM_EXECUTE_OPTION_PERMANENT
static const ULONG kKeepDepFlags = kExecDisable | kExecPermanent;  // 0x9

static bool g_done = false;  // succeeded or skipped: keepDepOn() returns at once from then on

// Same check as logWine() in main.cpp: Wine exports its version from ntdll.
static bool runningUnderWine() {
    return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != NULL;
}

// Pure decision (self-testable on Windows): keep DEP only under Wine, and COD2O_DEP_KEEP=0 turns it off.
static bool envDisablesDep(const char* value) { return value && value[0] == '0' && value[1] == '\0'; }
static bool shouldKeepDep(bool wine, const char* envValue) { return wine && !envDisablesDep(envValue); }

// Current ProcessExecuteFlags of this process for the log (same query as the probe; 0xFFFFFFFF if it fails).
static ULONG currentExecFlags(HMODULE ntdll) {
    NtQueryInformationProcessFn query =
        ntdll ? (NtQueryInformationProcessFn)GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
    if (!query) return 0xFFFFFFFF;
    ULONG flags = 0xFFFFFFFF;
    ULONG returned = 0;
    if (query(GetCurrentProcess(), kProcessExecuteFlags, &flags, sizeof(flags), &returned) < 0) return 0xFFFFFFFF;
    return flags;
}

void keepDepOn() {
    if (g_done) return;
    if (!runningUnderWine()) return;  // Windows: no call, no log line

    char env[16] = {};
    DWORD n = GetEnvironmentVariableA("COD2O_DEP_KEEP", env, sizeof(env));
    const char* envValue = (n > 0 && n < sizeof(env)) ? env : "";
    if (!shouldKeepDep(true, envValue)) {
        g_done = true;
        log_info("dep: skipped (COD2O_DEP_KEEP=0); DEP stays off under Wine");
        return;
    }

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    NtSetInformationProcessFn set =
        ntdll ? (NtSetInformationProcessFn)GetProcAddress(ntdll, "NtSetInformationProcess") : NULL;
    if (!set) {
        log_error("dep: could not keep DEP on (NtSetInformationProcess not found in ntdll.dll)");
        g_done = true;  // it will not appear later either
        return;
    }
    const ULONG before = currentExecFlags(ntdll);
    ULONG flags = kKeepDepFlags;
    LONG status = set(GetCurrentProcess(), kProcessExecuteFlags, &flags, sizeof(flags));
    if (status >= 0) {
        g_done = true;
        const ULONG after = currentExecFlags(ntdll);
        log_info("dep: kept on under Wine (ProcessExecuteFlags 0x%lX -> 0x%lX: no-exec permanent); status 0x%08lX",
                 (unsigned long)before, (unsigned long)after, (unsigned long)status);
    } else {
        // Not g_done: the Direct3D hooks try again (e.g. if Wine refused it this early).
        log_error("dep: could not keep DEP on (status 0x%08lX; ProcessExecuteFlags was 0x%lX)", (unsigned long)status,
                  (unsigned long)before);
    }
}

void selfTest() {
    const bool ruleOk = !shouldKeepDep(false, "") && !shouldKeepDep(false, "0") && !shouldKeepDep(false, "1") &&
                        shouldKeepDep(true, "") && shouldKeepDep(true, "1") && shouldKeepDep(true, "00") &&
                        !shouldKeepDep(true, "0");
    if (ruleOk)
        log_info("self-test: DEP keep rule ok (Wine: on by default, off with COD2O_DEP_KEEP=0; Windows: untouched)");
    else
        log_error("self-test: DEP keep rule wrong (Wine: on by default, off with COD2O_DEP_KEEP=0; Windows: untouched)");
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    void* set = ntdll ? (void*)GetProcAddress(ntdll, "NtSetInformationProcess") : NULL;
    void* query = ntdll ? (void*)GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
    if (set && query)
        log_info("self-test: ntdll!NtSetInformationProcess and ntdll!NtQueryInformationProcess resolve (DEP keep "
                 "under Wine)");
    else
        log_error("self-test: ntdll!NtSetInformationProcess or ntdll!NtQueryInformationProcess not found");
}

}  // namespace mod_wine_dep
