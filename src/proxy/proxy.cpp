// Miles Sound System proxy.
//
// The game loads "mss32.dll" from its own folder. Our DLL takes that name and the original
// Miles DLL is renamed to mss32_orig.dll. Decorated (stdcall) exports are linker forwarders
// (see mss32.def); the few cdecl exports are jump stubs filled in here.
#include <windows.h>
#include "proxy.h"
#include "../core/log.h"

#define MSS_STUB(name) extern "C" FARPROC mss_ptr_##name = NULL;
#include "mss32_stubs.inc"
#undef MSS_STUB

#define MSS_STUB(name) \
    extern "C" __declspec(naked) void mss_stub_##name() { __asm { jmp dword ptr [mss_ptr_##name] } }
#include "mss32_stubs.inc"
#undef MSS_STUB

static HMODULE g_original = NULL;

static void resolveStub(FARPROC* slot, const char* name) {
    *slot = GetProcAddress(g_original, name);
}

bool proxy_load(HMODULE self) {
    // Load mss32_orig.dll from the folder of this DLL (= game folder), never via the search path.
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(self, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    char* slash = strrchr(path, '\\');
    if (!slash) return false;
    strcpy_s(slash + 1, MAX_PATH - (slash + 1 - path), PROXY_ORIGINAL_DLL);

    g_original = LoadLibraryA(path);
    if (!g_original) return false;

#define MSS_STUB(name) resolveStub(&mss_ptr_##name, #name);
#include "mss32_stubs.inc"
#undef MSS_STUB
    return true;
}
