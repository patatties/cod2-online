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
#include "mod/msvcrt_memset.h"
#include "mod/profiler.h"
#include "mod/wine_dep.h"
#include "proxy/proxy.h"
#include "proxy/vfs.h"

static bool g_headless = false;

bool mod_isHeadless() { return g_headless; }

// Wine (macOS/Linux) exports its version from ntdll; first thing to know when reading a log.
static void logWine() {
    typedef const char*(__cdecl* WineGetVersionFn)();
    WineGetVersionFn version = (WineGetVersionFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version");
    if (version) log_info("wine: running under Wine %s", version());
    else log_info("wine: not Wine");
}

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
    logWine();
    mod_wine_dep::keepDepOn();  // Wine only: keep DEP on (FIXES #34); before the renderer loads more non-NX modules
    if (g_headless) log_info("headless test mode: message boxes are answered automatically");
    mod_profiler::install();   // COD2O_PROFILE=1 only; first, so it covers the whole start-up
    mod_msvcrt_memset::install();   // COD2O_MSVCRT_MEMSET=1|2|3 only: Wine's msvcrt!memset is slow/hangs at start-up on macOS
    vfs::install();     // VFS repack only (COD2ONLINE_VFS_EXE set): serve game files from the .exe/.bin parts
    mod_mode::init();   // steam | lan, before any module that looks at it

    mod_fixes::installEarly();
    if (!hooks::install()) log_error("some engine hooks failed; the mod may be incomplete");
    mod_fixes::install();
    mod_homepath::install();
    mod_punkbuster::install();
    mod_renderer::install();
    mod_version::install();
    mod_commands::install();
    mod_steam::install();
    mod_sensitivity::install();
    mod_widescreen::install();
    mod_menucursor::install();
    mod_macmouse::install();
    mod_testmode::install();
    mod_connlog::install();
    mod_lanlist::install();    // LAN server list: slow (Wi-Fi) hosts are listed too (fix 46); COD2O_LANLIST=0 = stock
    mod_framepacing::install();
    mod_effectwarmup::install();   // shaders of all loaded effects ready before play (mtld3d on a Mac); COD2O_WARMUP=0|1|2
    mod_testmenu::install();   // COD2O_TESTMENU=1 only
    mod_bench::install();      // recordstart / recordstop commands; COD2O_BENCH* environment runs (bench.cpp)
    mod_ssecull::install();    // renderer culling tests in SSE instead of x87: Wine default, COD2O_SSECULL=0|1
    mod_ssefx::install();      // FX curve/transform functions in SSE instead of x87: Wine default, COD2O_SSEFX=0|1
    mod_regsave::install();    // Mac: Wine's save of the registry stays out of play
    mod_cdkey::install();      // LAN mode: the game gets the player's key from cdkey.dat, and what it accepts goes there
    log_info("patching done, %d patch(es) skipped", patch::failures());
}

typedef int(WINAPI* WinMainFn)(HINSTANCE, HINSTANCE, LPSTR, int);

// Tells the launcher that the game reached WinMain (COD2ONLINE_STARTED_EVENT = name of an event it created). For the
// Steam exe this means the SteamStub start-up check (Steam running, AppID 2630 owned) passed; if the game exits
// without it, the launcher knows the Steam check failed and offers LAN mode (docs\LAUNCHER.md, "Play modes").
static void signalStarted() {
    char name[128];
    DWORD n = GetEnvironmentVariableA("COD2ONLINE_STARTED_EVENT", name, sizeof(name));
    if (!n || n >= sizeof(name)) return;
    HANDLE e = OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    if (e) {
        SetEvent(e);
        CloseHandle(e);
    }
    SetEnvironmentVariableA("COD2ONLINE_STARTED_EVENT", NULL);
}

static int WINAPI winMainHook(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    signalStarted();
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
    // The log must be readable by another process while the game runs: the prelauncher and the launcher watch
    // cod2online.log for the first presented frame (`open ... _SH_DENYWR`, see log.cpp).
    {
        char lp[MAX_PATH + 32];
        _snprintf_s(lp, sizeof(lp), _TRUNCATE, "%s\\cod2online.log", paths::home());
        HANDLE h = CreateFileA(lp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        char b[96] = {0}; DWORD got = 0;
        bool ok = h != INVALID_HANDLE_VALUE && ReadFile(h, b, sizeof b - 1, &got, nullptr) && strstr(b, "CoD2Online v") != nullptr;
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (ok) log_info("self-test: log readable while open: ok");
        else log_error("self-test: log readable while open: FAILED");
    }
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
    mod_widescreen::selfTest(paths::exeDir());
    mod_framepacing::selfTest();
    mod_effectwarmup::selfTest(paths::exeDir());
    mod_macmouse::selfTest();
    mod_bench::selfTest();
    mod_msvcrt_memset::selfTest();
    mod_wine_dep::selfTest();
    mod_ssecull::selfTest(paths::exeDir());
    mod_ssefx::selfTest();
    mod_regsave::selfTest();
    mod_cdkey::selfTest();
    int failed = patch::failures() + unresolved;
    log_info("self-test: %d patch sites checked, %d failed -> %s", patch::count(), failed, failed ? "FAIL" : "PASS");
    log_close();
    ExitProcess(failed ? 1 : 0);
}

// Dev aid (COD2ONLINE_DUMPIMAGE=<file>): writes the unpacked exe image as a PE file whose
// sections have raw offset == RVA, so `dumpbin /disasm` can read it (the file on disk is
// encrypted by SteamStub). Runs in DllMain before the DRM check; the process then exits.
static void dumpImage(const char* path) {
    BYTE* base = (BYTE*)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    DWORD size = nt->OptionalHeader.SizeOfImage;
    BYTE* copy = (BYTE*)VirtualAlloc(NULL, size, MEM_COMMIT, PAGE_READWRITE);
    if (!copy) ExitProcess(3);
    for (DWORD off = 0; off < size; off += 0x1000) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(base + off, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT &&
            !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            memcpy(copy + off, base + off, 0x1000);
    }
    IMAGE_NT_HEADERS* cnt = (IMAGE_NT_HEADERS*)(copy + ((IMAGE_DOS_HEADER*)copy)->e_lfanew);
    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(cnt);
    for (WORD i = 0; i < cnt->FileHeader.NumberOfSections; i++) {
        sec[i].PointerToRawData = sec[i].VirtualAddress;
        sec[i].SizeOfRawData = sec[i].Misc.VirtualSize;
    }
    cnt->OptionalHeader.FileAlignment = cnt->OptionalHeader.SectionAlignment;
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    if (h != INVALID_HANDLE_VALUE) {
        WriteFile(h, copy, size, &w, NULL);
        CloseHandle(h);
    }
    ExitProcess(w == size ? 0 : 4);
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
    if (reason == DLL_PROCESS_DETACH) mod_regsave::atExit();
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
    char dump[MAX_PATH];
    DWORD dn = GetEnvironmentVariableA("COD2ONLINE_DUMPIMAGE", dump, sizeof(dump));
    if (dn > 0 && dn < sizeof(dump)) dumpImage(dump);
    if (GetEnvironmentVariableA("COD2ONLINE_SELFTEST", env, sizeof(env)) > 0 && env[0] == '1') selfTest(self);

    patch::call("WinMain", cod2::CALL_WINMAIN, (void*)winMainHook, cod2::FN_WINMAIN);
    return TRUE;
}
