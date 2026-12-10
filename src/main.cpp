// CoD2 Online core patch DLL - loaded by CoD2MP_s.exe as its Miles Sound System
// "mss32.dll" (proxy, see proxy/). Nothing is patched on disk.
//
// Start-up sequence:
//  1. DllMain: load mss32_orig.dll; if this is CoD2MP_s.exe 1.3, redirect the CRT's call
//     to WinMain. (The Steam exe is packed; its stub unpacks the image before it loads
//     mss32.dll, so the code is already in place here. The stub does not enter through the
//     PE entry point 0x57DB54, so the WinMain call is the first reliable place.)
//  2. WinMain hook (outside the loader lock, before any game code): resolve the home
//     folder, open the log, install all modules, then run the original WinMain.
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "core/log.h"
#include "core/patch.h"
#include "core/paths.h"
#include "game/cod2.h"
#include "game/hooks.h"
#include "mod/mod.h"
#include "proxy/proxy.h"

static bool g_headless = false;

bool mod_isHeadless() { return g_headless; }

static void modInit() {
    char env[8];
    g_headless = GetEnvironmentVariableA("COD2ONLINE_HEADLESS", env, sizeof(env)) > 0 && env[0] == '1';

    bool haveHome = paths::resolveHome();
    if (haveHome) {
        char logPath[MAX_PATH + 32];
        _snprintf_s(logPath, sizeof(logPath), _TRUNCATE, "%s\\cod2online.log", paths::home());
        log_open(logPath);
    }
    log_info("CoD2Online v%s loaded (%s)", COD2O_VERSION, __DATE__);
    log_info("game folder: %s", paths::exeDir());
    log_info("home folder: %s (%s)", haveHome ? paths::home() : "<unavailable>", paths::homeSource());
    if (g_headless) log_info("headless test mode: message boxes are answered automatically");

    mod_fixes::installEarly();
    if (!hooks::install()) log_error("some engine hooks failed; the mod may be incomplete");
    mod_fixes::install();
    mod_homepath::install();
    mod_punkbuster::install();
    mod_renderer::install();
    mod_version::install();
    mod_commands::install();
    log_info("patching done, %d patch(es) skipped", patch::failures());
}

typedef int(WINAPI* WinMainFn)(HINSTANCE, HINSTANCE, LPSTR, int);

static int WINAPI winMainHook(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    modInit();
    return ((WinMainFn)cod2::FN_WINMAIN)(inst, prev, cmdline, show);
}

// Self-test (COD2ONLINE_SELFTEST=1): verifies every patch site against the bytes it expects,
// the proxy exports and the renderer DLL, writes the result to the log and exits. Runs
// inside DllMain on the unpacked image and ends the process before any game code (and
// before the Steam DRM start-up check) runs, so it works without Steam.
static void selfTest(HMODULE self) {
    patch::setDryRun(true);
    modInit();
    patch::call("WinMain", cod2::CALL_WINMAIN, (void*)winMainHook, cod2::FN_WINMAIN);

    // every export of this DLL must resolve (forwarders load mss32_orig.dll)
    BYTE* base = (BYTE*)self;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_EXPORT_DIRECTORY* ex =
        (IMAGE_EXPORT_DIRECTORY*)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
    DWORD* names = (DWORD*)(base + ex->AddressOfNames);
    int unresolved = 0;
    for (DWORD i = 0; i < ex->NumberOfNames; i++)
        if (!GetProcAddress(self, (const char*)(base + names[i]))) {
            log_error("self-test: export %s does not resolve", (const char*)(base + names[i]));
            unresolved++;
        }
    log_info("self-test: %lu proxy exports, %d unresolved", ex->NumberOfNames, unresolved);

    mod_renderer::selfTest(paths::exeDir());
    int failed = patch::failures() + unresolved;
    log_info("self-test: %d patch sites checked, %d failed -> %s", patch::count(), failed, failed ? "FAIL" : "PASS");
    log_close();
    ExitProcess(failed ? 1 : 0);
}

static bool isCoD2MP13() {
    char exe[MAX_PATH];
    if (!GetModuleFileNameA(NULL, exe, MAX_PATH)) return false;
    const char* base = strrchr(exe, '\\');
    base = base ? base + 1 : exe;
    if (_strnicmp(base, "CoD2MP_s", 8) != 0) return false;
    return patch::matches(cod2::ADDR_VERSION_STRING, cod2::EXPECTED_VERSION, strlen(cod2::EXPECTED_VERSION) + 1);
}

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);
    if (!proxy_load(self)) {
        MessageBoxA(NULL, "CoD2 Online: " PROXY_ORIGINAL_DLL " (the original Miles mss32.dll) is missing.",
                    "CoD2 Online", MB_OK | MB_ICONERROR);
        return FALSE;
    }

    // Singleplayer or another exe/version: act as a plain Miles proxy.
    if (!isCoD2MP13()) return TRUE;

    char env[8];
    if (GetEnvironmentVariableA("COD2ONLINE_SELFTEST", env, sizeof(env)) > 0 && env[0] == '1') selfTest(self);

    patch::call("WinMain", cod2::CALL_WINMAIN, (void*)winMainHook, cod2::FN_WINMAIN);
    return TRUE;
}
