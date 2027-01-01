// Standalone x86 regression. Run from a VS x86 shell in an empty build folder:
// cl /nologo /std:c++17 /EHsc /O2 /Gy <path>\aa_guard.cpp /link /OPT:REF && aa_guard.exe
// Exercise the real installer in private test memory, never load the game or its logger.
#include <windows.h>
#include <cstdio>
#include "../src/game/cod2.h"
static BYTE* image;
static bool denySecond;
static BOOL WINAPI protect(void* p, SIZE_T n, DWORD flags, DWORD* old) {
    if (denySecond && flags == PAGE_EXECUTE_READWRITE && (BYTE*)p + n > image + 0x25000) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return VirtualProtect(p, n, flags, old);
}
static bool failFlush;
static BOOL WINAPI flush(HANDLE proc, LPCVOID p, SIZE_T n) {
    if (failFlush) { failFlush = false; SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    return FlushInstructionCache(proc, p, n);
}
#define FlushInstructionCache flush
#define VirtualProtect protect
#define VAR_GFX_MODULE ((uintptr_t)&image)
#include "../src/core/patch.cpp"
#include "../src/mod/renderer.cpp"
#undef VAR_GFX_MODULE
#undef VirtualProtect
#undef FlushInstructionCache
void log_info(const char*, ...) {}
void log_error(const char*, ...) {}
bool mod_testmode::active() { return false; }
bool d3dguard::run(const char*, void (*fn)(void*), void* ctx) { fn(ctx); return true; }
// Unused parts of renderer.cpp normally link to the game.
#pragma comment(lib, "user32.lib")
int cod2::Com_Printf(const char*, ...) { return 0; }
cod2::dvar_t* cod2::Dvar_FindVar(const char*) { return nullptr; }
bool cod2::isMainThread() { return false; }
void mod_widescreen::configuredResolution(char*, size_t, char*, size_t) {}
bool mod_framepacing::onDirect3D(IDirect3D9*) { return false; }
IDirect3D9* mod_testmode::wrapDirect3D(IDirect3D9* d) { return d; }
void mod_testmode::offscreenPosition(int*, int*) {}
void mod_wine_dep::keepDepOn() {}
void d3dguard::selfTest() {}
void hooks::onFrame(Callback) {}
void hooks::onGfxLoaded(GfxCallback) {}
using namespace mod_renderer;
static int failed;
static void check(bool ok, const char* s) { printf("%s: %s\n", ok ? "PASS" : "FAIL", s); failed += !ok; }
static bool safeFrame() {
    __try {
        __if_exists(mod_renderer::logDevice) { mod_renderer::logDevice(); }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static void init() {
    for (auto& b : CLEAR_BRANCHES) memcpy(image + b.rva, b.from, b.len);
}
static int changed() {
    int n = 0;
    for (auto& b : CLEAR_BRANCHES) n += !memcmp(image + b.rva, b.to, b.len);
    return n;
}
int main() {
    image = (BYTE*)VirtualAlloc(nullptr, 0x200000, MEM_RESERVE, PAGE_NOACCESS);
    if (!image || !VirtualAlloc(image, 0x26000, MEM_COMMIT, PAGE_READWRITE)) return 2;
    g_gfx = (uintptr_t)image;
    init(); image[CLEAR_BRANCHES[2].rva] ^= 1;
    fixAntiAliasing();
    printf("site 3 mismatch: %d/4 patched\n", changed());
    check(changed() == 0, "unexpected third site leaves all code alone");
    check(safeFrame(), "no reads from unavailable renderer data");
    init(); denySecond = true; fixAntiAliasing(); denySecond = false;
    MEMORY_BASIC_INFORMATION m = {};
    VirtualQuery(image + CLEAR_BRANCHES[0].rva, &m, sizeof(m));
    check(!changed() && m.Protect == PAGE_READWRITE, "second page denied: no partial writes or permission leak");
    init(); failFlush = true; fixAntiAliasing();
    check(!changed() && strcmp(g_aaWay, "full clear"), "failed instruction cache flush rolls back");
    const auto& first = CLEAR_BRANCHES[0];
    init(); memcpy(image + first.rva, first.to, first.len); fixAntiAliasing();
    check(changed() == 1 && strcmp(g_aaWay, "full clear"), "mixed input unchanged");
    init(); patch::setDryRun(true); int before = patch::count(); fixAntiAliasing(); patch::setDryRun(false);
    check(!changed() && patch::count() - before == 4, "dry run verifies four sites without writing");
    fixAntiAliasing(); check(changed() == 4, "supported image");
    fixAntiAliasing(); check(changed() == 4 && !strcmp(g_aaWay, "full clear"), "repeated install");
    init(); image[CLEAR_BRANCHES[2].rva] ^= 1; fixAntiAliasing();
    check(!changed() && safeFrame() && (!g_aaWay || strcmp(g_aaWay, "full clear")), "different image reloaded at same base");
    init(); fixAntiAliasing(); check(changed() == 4, "fresh supported reload at same base");
    VirtualFree(image, 0, MEM_RELEASE);
    return failed != 0;
}
