// SSE versions of the renderer's x87 frustum/portal culling tests (Mac / Rosetta 2 main-thread speed-up).
// Background and measurements: docs/FIXES.md row 38 and "SSE culling under Wine".
//
// Why: on a Mac the game's main thread is saturated (~100% of one core) and spends its time in CoD2's own 32-bit x86
// code. Rosetta 2 translates integer and SSE code to native ARM code, but emulates x87 floating point in software
// (x87-heavy code has been reported ~36x slower than native under Rosetta and worse in 32-bit Wine, SSE about native
// speed; CoD2 is compiled with MSVC 7.1 and does all float math on the x87 stack). The renderer front end tests every
// BSP node, cell and shadow-casting surface box against the view frustum and the portal planes with small x87 loops
// (4-6 x87 instructions per plane
// plus an fnstsw compare). On Windows these five functions take 4-9% of the busy main thread (COD2O_PROFILE_DUMP,
// Toujane bench at 1920x1080 / 3440x1440) with ~45% of their samples on x87 instructions; weighted with the x87
// emulation cost they are predicted at 10-16% of the main thread under Rosetta, and they are in every Mac profile.
//
// What: the five functions in gfx_d3d_mp_x86_s.dll (RVAs, register conventions from the disassembly) are replaced by
// C++ versions compiled to SSE (MSVC x86 default /arch:SSE2) through a 5-byte jmp at their entry:
//   0x6300  bool (Plane* planes @ecx, const box @edx, int level @ebx, int count [esp+4])   node/cell box vs frustum
//           planes (plane marker test, marker := 0xFF, box p-vertex dot <= 0 -> culled), then vs the occluder plane
//           sets (all planes <= 0 -> culled)
//   0x64B0  bool (Plane* planes @ecx, int count @eax, const box @edi, int level [esp+4])   same tests; in the sets
//           a plane with dot <= 0 gets marker := level
//   0x65C0  bool (Plane* planes @ecx, int count @eax, const box @edx, int level [esp+4])   n-vertex test: dot >= 0 ->
//           marker := level (children skip that plane), dot < 0 -> 1; then 1 if any occluder set is at this level
//   0x7E10  bool (const Poly* @eax, int nplanes @ecx, const Plane* planes @edx)           all points of a polygon
//           behind one plane -> culled
//   0x27930 bool (const Plane* planes @ecx, const box @esi)                               box vs 5 shadow planes
// Plane = { float normal[3]; float dist; uint8 boxOffset[3]; uint8 marker; } (0x14 bytes); the box offsets are byte
// offsets into the 6-float box (mins, maxs) and pick the corner per axis.
//
// Same results: every replacement does the same single-precision operations in the same order (the products are
// added in the order of the x87 code) and the same compares, branches and marker writes. The game's main thread runs
// x87 at 24-bit precision (control word 0x007F in the COD2O_PROFILE_DUMP "f," lines on Windows, from the first sample
// on; D3D9 and DXVK also set single precision at device creation without D3DCREATE_FPU_PRESERVE), and at 24-bit
// precision every x87 add/multiply of float operands rounds exactly like the SSE single-precision instruction (normal
// range; coordinates here are far from it). The self-test
// runs the original x87 code (the DLL mapped without running it) and the SSE code on 20000 cases (4000 per function:
// random boxes and planes, exact-zero and few-ulp dots, -0, NaN, all marker/level combinations, empty and full occluder
// sets) and requires identical results and marker bytes; COD2O_SSECULL_VERIFY=1 does the same on every call in a
// running game.
//
// Default: on under Wine (Mac), off on Windows (x87 is native there; Windows behaviour unchanged).
//   COD2O_SSECULL=1        force on (Windows tests), COD2O_SSECULL=0 force off (Mac A/B baseline / opt-out)
//   COD2O_SSECULL_VERIFY=1 (tests) on + every call also runs the original x87 function on the same input and
//                          compares result and marker bytes; the game keeps the original's result. Log every 10 s:
//                          "ssecull verify: <calls> calls (<per function>), <n> differ"
// Log: "ssecull: on (5 culling functions use SSE instead of x87; Wine default)" / "ssecull: off (...)".
#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vector>

#include "../core/detour.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/hooks.h"
#include "mod.h"

namespace mod_ssecull {

#pragma pack(push, 1)
struct Plane {
    float n[3];
    float dist;
    uint8_t off[3];
    uint8_t marker;
};
#pragma pack(pop)
static_assert(sizeof(Plane) == 0x14, "Plane layout");

// gfx_d3d_mp_x86_s.dll RVAs
static const uintptr_t RVA_A = 0x6300, RVA_B = 0x64B0, RVA_C = 0x65C0, RVA_E = 0x7E10, RVA_D = 0x27930;
static const uintptr_t RVA_SET_COUNT = 0x1CE5C0;   // int: number of occluder plane sets
static const uintptr_t RVA_SETS = 0x1CE5C4;        // uint8_t**: the sets (+0x18 level, +0x1C count, +0x20 Plane*)

// Exact first bytes of each function (whole instructions, no relative branches): checked before patching and moved
// into the trampolines (the originals stay callable for COD2O_SSECULL_VERIFY and the self-test).
static const uint8_t PRO_A[] = {0x56, 0x57, 0x8B, 0x7C, 0x24, 0x0C};   // push esi; push edi; mov edi,[esp+0Ch]
static const uint8_t PRO_B[] = {0x53, 0x56, 0x8B, 0xF0, 0x33, 0xD2};   // push ebx; push esi; mov esi,eax; xor edx,edx
static const uint8_t PRO_C[] = {0x53, 0x56, 0x32, 0xDB, 0x85, 0xC0};   // push ebx; push esi; xor bl,bl; test eax,eax
static const uint8_t PRO_E[] = {0x53, 0x55, 0x56, 0x57, 0x8B, 0xF9};   // push ebx/ebp/esi/edi; mov edi,ecx
static const uint8_t PRO_D[] = {0x33, 0xD2, 0x83, 0xC1, 0x04};         // xor edx,edx; add ecx,4
// A few more bytes per function that must match too (the loop bodies the replacements reproduce).
struct Body {
    uintptr_t rva;
    uint8_t bytes[16];
    size_t len;
};
static const Body BODIES[] = {
    {0x631E, {0xD9, 0x04, 0x10, 0x0F, 0xB6, 0x41, 0xFE, 0xD8, 0x49, 0xED, 0xD9, 0x04, 0x10}, 13},   // fld [eax+edx]; movzx; fmul [ecx-13h]; fld
    {0x633F, {0xD8, 0x1D}, 2},                                                                      // fcomp dword [0.0f]
    {0x64D0, {0xD9, 0x04, 0x38, 0x0F, 0xB6, 0x41, 0xFE, 0xD8, 0x49, 0xED}, 10},
    {0x65E5, {0xD9, 0x47, 0x0C, 0xD8, 0x49, 0xEF}, 6},                                              // fld [edi+0Ch]; fmul [ecx-11h]
    {0x6612, {0xF6, 0xC4, 0x01}, 3},                                                                // test ah,1
    {0x7E30, {0xD9, 0x41, 0x04, 0xD8, 0x4E, 0x04, 0xD9, 0x41, 0x08, 0xD8, 0x4E, 0x08, 0xDE, 0xC1}, 14},
    {0x2796A, {0x83, 0xFA, 0x05}, 3},                                                               // cmp edx,5
};

static uintptr_t g_gfx = 0;
static void* g_orig[5];   // trampolines: A B C E D

static inline float at(const uint8_t* p, int off) {
    float v;
    memcpy(&v, p + off, sizeof(v));
    return v;
}
static inline int setCount() { return *(volatile int*)(g_gfx + RVA_SET_COUNT); }
static inline uint8_t* setAt(int k) { return (*(uint8_t***)(g_gfx + RVA_SETS))[k]; }
static inline int setLevel(const uint8_t* s) { return *(const int*)(s + 0x18); }
static inline int setPlaneCount(const uint8_t* s) { return *(const int*)(s + 0x1C); }
static inline Plane* setPlanes(const uint8_t* s) { return *(Plane* const*)(s + 0x20); }

// ---------------------------------------------------------------- the SSE versions
// (MSVC x86 compiles float math to SSE scalar instructions; /fp:precise keeps the order and single precision.)

// 0x6300
static int __cdecl sseA(Plane* planes, const uint8_t* box, int level, int count) {
    for (int i = 0; i < count; i++) {
        Plane& p = planes[i];
        if (level > (int)p.marker) continue;
        p.marker = 0xFF;
        float d = at(box, p.off[0]) * p.n[0];
        d = d + at(box, p.off[1]) * p.n[1];
        d = d + at(box, p.off[2]) * p.n[2];
        d = d + p.dist;
        if (d <= 0.0f) return 1;
    }
    for (int k = 0; k < setCount(); k++) {
        const uint8_t* s = setAt(k);
        if (level > setLevel(s)) continue;
        Plane* pl = setPlanes(s);
        bool front = false;
        for (int i = 0; i < setPlaneCount(s); i++) {
            Plane& p = pl[i];
            if (level > (int)p.marker) continue;
            p.marker = 0xFF;
            float d = at(box, p.off[1]) * p.n[1];
            d = d + at(box, p.off[0]) * p.n[0];
            d = d + at(box, p.off[2]) * p.n[2];
            d = d + p.dist;
            if (d > 0.0f) {
                front = true;
                break;
            }
        }
        if (!front) return 1;
    }
    return 0;
}

// 0x64B0
static int __cdecl sseB(Plane* planes, int count, const uint8_t* box, int level) {
    for (int i = 0; i < count; i++) {
        Plane& p = planes[i];
        if (level > (int)p.marker) continue;
        p.marker = 0xFF;
        float d = at(box, p.off[0]) * p.n[0];
        d = d + at(box, p.off[1]) * p.n[1];
        d = d + at(box, p.off[2]) * p.n[2];
        d = d + p.dist;
        if (d <= 0.0f) return 1;
    }
    for (int k = 0; k < setCount(); k++) {
        const uint8_t* s = setAt(k);
        if (level > setLevel(s)) continue;
        if (setPlaneCount(s) <= 0) return 1;
        Plane* pl = setPlanes(s);
        bool allBehind = true;
        for (int i = 0; i < setPlaneCount(s); i++) {
            Plane& p = pl[i];
            if (level > (int)p.marker) continue;
            p.marker = 0xFF;
            float d = at(box, p.off[1]) * p.n[1];
            d = d + at(box, p.off[0]) * p.n[0];
            d = d + at(box, p.off[2]) * p.n[2];
            d = d + p.dist;
            if (d > 0.0f) allBehind = false;
            else p.marker = (uint8_t)level;   // also for NaN, like the x87 branch
        }
        if (allBehind) return 1;
    }
    return 0;
}

// 0x65C0
static int __cdecl sseC(Plane* planes, int count, const uint8_t* box, int level) {
    bool behind = false;
    if (count > 0) {
        for (int i = 0; i < count; i++) {
            Plane& p = planes[i];
            if (level > (int)p.marker) continue;
            float d = at(box, 0x0C - p.off[0]) * p.n[0];
            d = d + at(box, 0x14 - p.off[1]) * p.n[1];
            d = d + at(box, 0x1C - p.off[2]) * p.n[2];
            d = d + p.dist;
            if (!(d >= 0.0f)) behind = true;   // x87 C0: below zero or unordered
            else p.marker = (uint8_t)level;
        }
        if (behind) return 1;
    }
    int n = setCount();
    for (int k = 0; k < n; k++)
        if (level <= setLevel(setAt(k))) return 1;
    return 0;
}

// 0x7E10
static int __cdecl sseE(const uint8_t* poly, unsigned nplanes, const Plane* planes) {
    if (!nplanes) return 0;
    const float* pts = *(const float* const*)(poly + 0x20);
    unsigned npts = poly[0x24];
    for (; nplanes; nplanes--, planes++) {
        unsigned n = npts;
        const float* pt = pts;
        if (!n) return 1;
        bool front = false;
        for (; n; n--, pt += 3) {
            float d = pt[1] * planes->n[1];
            d = d + pt[2] * planes->n[2];
            d = d + pt[0] * planes->n[0];
            d = d + planes->dist;
            if (d > 0.0f) {
                front = true;
                break;
            }
        }
        if (!front) return 1;
    }
    return 0;
}

// 0x27930
static int __cdecl sseD(const Plane* planes, const uint8_t* box) {
    for (int i = 0; i < 5; i++) {
        const Plane& p = planes[i];
        float d = at(box, p.off[0]) * p.n[0];
        d = d + at(box, p.off[1]) * p.n[1];
        d = d + at(box, p.off[2]) * p.n[2];
        d = d + p.dist;
        if (d <= 0.0f) return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- calling the original x87 functions
// (register conventions as above; `fn` = trampoline in the game, or the function in the self-test's mapped image)
static int callA(void* fn, Plane* planes, const uint8_t* box, int level, int count) {
    int r;
    __asm {
        push ebx
        mov ecx, planes
        mov edx, box
        mov ebx, level
        push count
        call fn
        add esp, 4
        pop ebx
        movzx eax, al
        mov r, eax
    }
    return r;
}
static int callB(void* fn, Plane* planes, int count, const uint8_t* box, int level) {
    int r;
    __asm {
        push edi
        mov ecx, planes
        mov eax, count
        mov edi, box
        push level
        call fn
        add esp, 4
        pop edi
        movzx eax, al
        mov r, eax
    }
    return r;
}
static int callC(void* fn, Plane* planes, int count, const uint8_t* box, int level) {
    int r;
    __asm {
        mov ecx, planes
        mov eax, count
        mov edx, box
        push level
        call fn
        add esp, 4
        movzx eax, al
        mov r, eax
    }
    return r;
}
static int callE(void* fn, const uint8_t* poly, unsigned nplanes, const Plane* planes) {
    int r;
    __asm {
        mov eax, poly
        mov ecx, nplanes
        mov edx, planes
        call fn
        movzx eax, al
        mov r, eax
    }
    return r;
}
static int callD(void* fn, const Plane* planes, const uint8_t* box) {
    int r;
    __asm {
        push esi
        mov ecx, planes
        mov esi, box
        call fn
        pop esi
        movzx eax, al
        mov r, eax
    }
    return r;
}

// ---------------------------------------------------------------- COD2O_SSECULL_VERIFY=1
// Both versions on the same input: the plane arrays they may write (the call's planes and every occluder set's
// planes) are saved, the original runs, its result and bytes are kept, the input is put back, the SSE version runs
// and is compared, then the original's bytes are restored (the game sees exactly the original behaviour).
struct Region {
    uint8_t* p;
    size_t len;
};
static unsigned long g_calls[5], g_differ;
static DWORD g_lastLog;

static void collect(std::vector<Region>& r, Plane* planes, int count, bool sets) {
    if (planes && count > 0) r.push_back({(uint8_t*)planes, (size_t)count * sizeof(Plane)});
    if (!sets) return;
    for (int k = 0; k < setCount(); k++) {
        const uint8_t* s = setAt(k);
        if (setPlaneCount(s) > 0) r.push_back({(uint8_t*)setPlanes(s), (size_t)setPlaneCount(s) * sizeof(Plane)});
    }
}
static void save(const std::vector<Region>& r, std::vector<uint8_t>& out) {
    out.clear();
    for (const Region& x : r) out.insert(out.end(), x.p, x.p + x.len);
}
static void restore(const std::vector<Region>& r, const std::vector<uint8_t>& in) {
    size_t o = 0;
    for (const Region& x : r) {
        memcpy(x.p, in.data() + o, x.len);
        o += x.len;
    }
}
static void verifyLog() {
    DWORD now = GetTickCount();
    if (now - g_lastLog < 10000) return;
    g_lastLog = now;
    log_info("ssecull verify: %lu calls (0x6300 %lu, 0x64B0 %lu, 0x65C0 %lu, 0x7E10 %lu, 0x27930 %lu), %lu differ",
             g_calls[0] + g_calls[1] + g_calls[2] + g_calls[3] + g_calls[4], g_calls[0], g_calls[1], g_calls[2],
             g_calls[3], g_calls[4], g_differ);
}
static void mismatch(const char* fn, int orig, int sse) {
    if (++g_differ <= 10) log_error("ssecull verify: %s differs (x87 %d, SSE %d)", fn, orig, sse);
}

template <class RunOrig, class RunSse>
static int verifyCall(int which, const char* name, std::vector<Region>& regions, RunOrig runOrig, RunSse runSse) {
    static std::vector<uint8_t> before, afterOrig, afterSse;
    save(regions, before);
    int r0 = runOrig();
    save(regions, afterOrig);
    restore(regions, before);
    int r1 = runSse();
    save(regions, afterSse);
    restore(regions, afterOrig);
    g_calls[which]++;
    if (r0 != r1 || afterOrig != afterSse) mismatch(name, r0, r1);
    verifyLog();
    return r0;
}
static int __cdecl verifyA(Plane* planes, const uint8_t* box, int level, int count) {
    std::vector<Region> r;
    collect(r, planes, count, true);
    return verifyCall(0, "0x6300", r, [&] { return callA(g_orig[0], planes, box, level, count); },
                      [&] { return sseA(planes, box, level, count); });
}
static int __cdecl verifyB(Plane* planes, int count, const uint8_t* box, int level) {
    std::vector<Region> r;
    collect(r, planes, count, true);
    return verifyCall(1, "0x64B0", r, [&] { return callB(g_orig[1], planes, count, box, level); },
                      [&] { return sseB(planes, count, box, level); });
}
static int __cdecl verifyC(Plane* planes, int count, const uint8_t* box, int level) {
    std::vector<Region> r;
    collect(r, planes, count, false);
    return verifyCall(2, "0x65C0", r, [&] { return callC(g_orig[2], planes, count, box, level); },
                      [&] { return sseC(planes, count, box, level); });
}
static int __cdecl verifyE(const uint8_t* poly, unsigned nplanes, const Plane* planes) {
    std::vector<Region> r;
    return verifyCall(3, "0x7E10", r, [&] { return callE(g_orig[3], poly, nplanes, planes); },
                      [&] { return sseE(poly, nplanes, planes); });
}
static int __cdecl verifyD(const Plane* planes, const uint8_t* box) {
    std::vector<Region> r;
    return verifyCall(4, "0x27930", r, [&] { return callD(g_orig[4], planes, box); }, [&] { return sseD(planes, box); });
}

// ---------------------------------------------------------------- entry thunks (the jmp at each function start)
// Same register contract as the originals; they keep ecx/edx too (stricter than the originals) and touch no x87.
static int(__cdecl* g_implA)(Plane*, const uint8_t*, int, int) = sseA;
static int(__cdecl* g_implB)(Plane*, int, const uint8_t*, int) = sseB;
static int(__cdecl* g_implC)(Plane*, int, const uint8_t*, int) = sseC;
static int(__cdecl* g_implE)(const uint8_t*, unsigned, const Plane*) = sseE;
static int(__cdecl* g_implD)(const Plane*, const uint8_t*) = sseD;

__declspec(naked) static void thunkA() {   // ecx planes, edx box, ebx level, [esp+4] count
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]
        push ebx
        push edx
        push ecx
        call g_implA
        add esp, 16
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void thunkB() {   // ecx planes, eax count, edi box, [esp+4] level
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]
        push edi
        push eax
        push ecx
        call g_implB
        add esp, 16
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void thunkC() {   // ecx planes, eax count, edx box, [esp+4] level
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]
        push edx
        push eax
        push ecx
        call g_implC
        add esp, 16
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void thunkE() {   // eax poly, ecx nplanes, edx planes
    __asm {
        push ecx
        push edx
        push edx
        push ecx
        push eax
        call g_implE
        add esp, 12
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void thunkD() {   // ecx planes, esi box
    __asm {
        push ecx
        push edx
        push esi
        push ecx
        call g_implD
        add esp, 8
        pop edx
        pop ecx
        ret
    }
}

// ---------------------------------------------------------------- install
static bool isWine() { return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != NULL; }

// 1 on, 0 off, -1 not set
static int envFlag(const char* name) {
    char v[8];
    DWORD n = GetEnvironmentVariableA(name, v, sizeof(v));
    if (n != 1) return -1;
    return v[0] == '1' ? 1 : v[0] == '0' ? 0 : -1;
}

// Decision (pure, self-test): env 1 -> on, 0 -> off, unset -> on under Wine only; verify forces on.
static bool decide(int env, bool wine, bool verify) { return verify || env == 1 || (env != 0 && wine); }

static bool sitesMatch(uintptr_t gfx, int* bad) {
    struct Site {
        uintptr_t rva;
        const uint8_t* bytes;
        size_t len;
    } sites[] = {{RVA_A, PRO_A, sizeof(PRO_A)}, {RVA_B, PRO_B, sizeof(PRO_B)}, {RVA_C, PRO_C, sizeof(PRO_C)},
                 {RVA_E, PRO_E, sizeof(PRO_E)}, {RVA_D, PRO_D, sizeof(PRO_D)}};
    int n = 0;
    for (const Site& s : sites)
        if (!patch::matches(gfx + s.rva, s.bytes, s.len)) n++;
    for (const Body& b : BODIES)
        if (!patch::matches(gfx + b.rva, b.bytes, b.len)) n++;
    if (bad) *bad = n;
    return n == 0;
}

static void onGfxLoaded(HMODULE module) {
    int env = envFlag("COD2O_SSECULL");
    bool verify = envFlag("COD2O_SSECULL_VERIFY") == 1;
    bool wine = isWine();
    if (!decide(env, wine, verify)) {
        log_info("ssecull: off (%s; the renderer's culling tests stay x87)",
                 env == 0 ? "COD2O_SSECULL=0" : "Windows default, COD2O_SSECULL=1 turns it on");
        return;
    }
    uintptr_t gfx = (uintptr_t)module;
    int bad = 0;
    if (!sitesMatch(gfx, &bad)) {
        log_error("ssecull: %d code site(s) of gfx_d3d_mp_x86_s.dll differ, culling left unchanged", bad);
        return;
    }
    g_gfx = gfx;
    if (verify) {
        g_implA = verifyA;
        g_implB = verifyB;
        g_implC = verifyC;
        g_implE = verifyE;
        g_implD = verifyD;
        g_lastLog = GetTickCount();
    }
    bool ok = detour::install("ssecull 0x6300", gfx + RVA_A, (void*)thunkA, PRO_A, sizeof(PRO_A), &g_orig[0]) &&
              detour::install("ssecull 0x64B0", gfx + RVA_B, (void*)thunkB, PRO_B, sizeof(PRO_B), &g_orig[1]) &&
              detour::install("ssecull 0x65C0", gfx + RVA_C, (void*)thunkC, PRO_C, sizeof(PRO_C), &g_orig[2]) &&
              detour::install("ssecull 0x7E10", gfx + RVA_E, (void*)thunkE, PRO_E, sizeof(PRO_E), &g_orig[3]) &&
              detour::install("ssecull 0x27930", gfx + RVA_D, (void*)thunkD, PRO_D, sizeof(PRO_D), &g_orig[4]);
    if (!ok) {
        log_error("ssecull: could not install all detours");   // detour logs which one; earlier ones stay (same results)
        return;
    }
    log_info("ssecull: on (5 culling functions use SSE instead of x87; %s)%s",
             env == 1 ? "COD2O_SSECULL=1" : verify ? "COD2O_SSECULL_VERIFY=1" : "Wine default",
             verify ? ", verify: every call is compared with the original x87 function" : "");
}

void install() {
    if (patch::dryRun()) return;
    hooks::onGfxLoaded(onGfxLoaded);
}

// ---------------------------------------------------------------- self-test
// Runs the original x87 code (gfx_d3d_mp_x86_s.dll mapped with DONT_RESOLVE_DLL_REFERENCES: relocated and executable,
// no DllMain, no imports; the five functions call nothing) and the SSE versions on the same random and edge cases,
// with the x87 precision control at 24 bits like the game's main thread.
struct Rng {
    uint32_t s;
    uint32_t next() {
        s = s * 1664525u + 1013904223u;
        return s >> 8;
    }
    float unit() { return (float)next() / 16777216.0f; }   // [0, 1)
    int range(int lo, int hi) { return lo + (int)(next() % (uint32_t)(hi - lo + 1)); }
};

static float pickValue(Rng& r, float scale) {
    switch (r.range(0, 19)) {
    case 0: return 0.0f;
    case 1: return -0.0f;
    case 2: return (float)r.range(-64, 64);
    case 3: return (float)r.range(-4, 4) * 0.5f;
    default: return (r.unit() * 2.0f - 1.0f) * scale;
    }
}

// The corner a plane test reads: p-vertex (box + off) for 0x6300/0x64B0/0x27930, n-vertex (box + 0xC/0x14/0x1C - off)
// for 0x65C0.
static float corner(const float* box, const Plane& p, int a, bool nvertex) {
    int off = nvertex ? (0x0C + 8 * a) - p.off[a] : p.off[a];
    return box[off / 4];
}

// mode 0: random plane; 1: dot exactly 0 (integer axis normal); 2: dot within a few ulps of 0 with non-integer values,
// so the sign depends on the rounding of each operation (a different order or precision flips some of them);
// 3: clearly in front (dist well above the dot).
static void makePlane(Rng& r, Plane& p, const float* box, int mode, bool nvertex) {
    for (int a = 0; a < 3; a++) {
        p.n[a] = r.range(0, 9) == 0 ? (float)r.range(-1, 1) : r.unit() * 2.0f - 1.0f;
        p.off[a] = (uint8_t)(a * 4 + (p.n[a] < 0 || r.range(0, 7) == 0 ? 12 : 0));   // mostly the engine's sign rule
    }
    p.dist = pickValue(r, 3000.0f);
    if (mode == 1) {
        int a = r.range(0, 2);
        p.n[0] = p.n[1] = p.n[2] = 0.0f;
        p.n[a] = (float)r.range(-1, 1);
        if (p.n[a] == 0.0f) p.n[a] = 1.0f;
        p.dist = -(corner(box, p, a, nvertex) * p.n[a]);
    } else if (mode == 2 || mode == 3) {
        double s = 0.0;
        for (int a = 0; a < 3; a++) s += (double)corner(box, p, a, nvertex) * p.n[a];
        float d = (float)-s;
        if (mode == 3) d += 50.0f + r.unit() * 500.0f;
        for (int k = r.range(-3, 3); k; k += k > 0 ? -1 : 1) d = nextafterf(d, k > 0 ? 1e30f : -1e30f);
        p.dist = d;
    }
    int m = r.range(0, 9);
    p.marker = (uint8_t)(m < 6 ? r.range(0, 8) : m < 8 ? 0xFF : r.range(0, 255));
}

static int planeMode(Rng& r) {
    int m = r.range(0, 9);
    return m < 3 ? 0 : m < 4 ? 1 : m < 8 ? 2 : 3;
}

// One pass over kCases random cases with the given x87 precision; returns the number of differing cases.
static int equivalencePass(uintptr_t gfx, unsigned pc, int kCases, int* culled, int* cases) {
    void* fA = (void*)(gfx + RVA_A);
    void* fB = (void*)(gfx + RVA_B);
    void* fC = (void*)(gfx + RVA_C);
    void* fE = (void*)(gfx + RVA_E);
    void* fD = (void*)(gfx + RVA_D);
    int* setCountPtr = (int*)(gfx + RVA_SET_COUNT);
    uint8_t*** setsPtr = (uint8_t***)(gfx + RVA_SETS);
    unsigned cw = 0, tmp = 0;
    _controlfp_s(&cw, 0, 0);
    _controlfp_s(&tmp, pc, _MCW_PC);
    Rng r = {0xC0D2u};
    int differ = 0;
    struct SetBuf {
        uint8_t head[0x24];
        Plane planes[8];
    };
    for (int c = 0; c < kCases; c++) {
        int which = c % 5;
        bool nvertex = which == 2;
        float box[6];
        for (int a = 0; a < 3; a++) {
            box[a] = pickValue(r, 3000.0f);
            box[a + 3] = box[a] + (r.range(0, 4) == 0 ? 0.0f : r.unit() * 600.0f);
        }
        if (r.range(0, 199) == 0) {
            uint32_t nan = 0x7FC00000u;
            memcpy(&box[r.range(0, 5)], &nan, 4);
        }
        int level = r.range(0, 9) == 0 ? r.range(-2, 300) : r.range(0, 8);
        int count = r.range(0, 8);
        Plane planes[8], planesSse[8];
        for (int i = 0; i < 8; i++) makePlane(r, planes[i], box, which == 4 && i != 2 ? 3 : planeMode(r), nvertex);
        SetBuf sets[3], setsSse[3];
        uint8_t* setPtrs[3];
        uint8_t* setPtrsSse[3];
        int nsets = r.range(0, 3) == 0 ? r.range(1, 3) : 0;
        for (int k = 0; k < 3; k++) {
            memset(sets[k].head, 0, sizeof(sets[k].head));
            int lvl = r.range(0, 8), n = r.range(0, 4) == 0 ? 0 : r.range(1, 8);
            memcpy(sets[k].head + 0x18, &lvl, 4);
            memcpy(sets[k].head + 0x1C, &n, 4);
            for (int i = 0; i < 8; i++) makePlane(r, sets[k].planes[i], box, planeMode(r), false);
            setsSse[k] = sets[k];
            Plane* pp = sets[k].planes;
            memcpy(sets[k].head + 0x20, &pp, 4);
            pp = setsSse[k].planes;
            memcpy(setsSse[k].head + 0x20, &pp, 4);
            setPtrs[k] = sets[k].head;
            setPtrsSse[k] = setsSse[k].head;
        }
        memcpy(planesSse, planes, sizeof(planes));
        int r0 = 0, r1 = 0;
        const uint8_t* b = (const uint8_t*)box;
        *setCountPtr = nsets;
        if (which == 0 || which == 1) {
            *setsPtr = setPtrs;
            r0 = which == 0 ? callA(fA, planes, b, level, count) : callB(fB, planes, count, b, level);
            *setsPtr = setPtrsSse;
            r1 = which == 0 ? sseA(planesSse, b, level, count) : sseB(planesSse, count, b, level);
        } else if (which == 2) {
            *setsPtr = setPtrs;
            r0 = callC(fC, planes, count, b, level);
            r1 = sseC(planesSse, count, b, level);
        } else if (which == 3) {
            float pts[3 * 12];
            for (int i = 0; i < 36; i++) pts[i] = pickValue(r, 3000.0f);
            uint8_t poly[0x28] = {};
            float* pp = pts;
            memcpy(poly + 0x20, &pp, 4);
            poly[0x24] = (uint8_t)(r.range(0, 9) == 0 ? 0 : r.range(1, 12));
            unsigned np = (unsigned)r.range(0, 6);
            for (unsigned i = 0; i < np && poly[0x24]; i++) {   // planes near a point: (y*ny + z*nz) + x*nx order
                if (r.range(0, 2) == 0) continue;
                const float* pt = pts + 3 * r.range(0, poly[0x24] - 1);
                double s = (double)pt[1] * planes[i].n[1] + (double)pt[2] * planes[i].n[2] + (double)pt[0] * planes[i].n[0];
                float d = (float)-s;
                for (int k = r.range(-3, 3); k; k += k > 0 ? -1 : 1) d = nextafterf(d, k > 0 ? 1e30f : -1e30f);
                planes[i].dist = d;
            }
            memcpy(planesSse, planes, sizeof(planes));
            r0 = callE(fE, poly, np, planes);
            r1 = sseE(poly, np, planesSse);
        } else {
            r0 = callD(fD, planes, b);
            r1 = sseD(planesSse, b);
        }
        cases[which]++;
        culled[which] += r0;
        bool same = r0 == r1 && memcmp(planes, planesSse, sizeof(planes)) == 0;
        for (int k = 0; k < 3 && same; k++)
            same = memcmp(sets[k].planes, setsSse[k].planes, sizeof(sets[k].planes)) == 0;
        if (!same) {
            differ++;
            if (pc == _PC_24 && differ <= 3)
                log_error("self-test: ssecull case %d (function %d) differs: x87 %d, SSE %d", c, which, r0, r1);
        }
    }
    _controlfp_s(&tmp, cw, _MCW_PC);
    return differ;
}

static void selfTestEquivalence(const char* gameDir) {
    char path[MAX_PATH];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\gfx_d3d_mp_x86_s.dll", gameDir);
    HMODULE image = LoadLibraryExA(path, NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!image) {
        log_error("self-test: ssecull cannot map %s (error %lu)", path, GetLastError());
        return;
    }
    uintptr_t gfx = (uintptr_t)image;
    int bad = 0;
    if (!sitesMatch(gfx, &bad)) {
        log_error("self-test: ssecull code sites wrong (%d differ)", bad);
        FreeLibrary(image);
        return;
    }
    uintptr_t saveGfx = g_gfx;
    g_gfx = gfx;
    DWORD oldProtect = 0;   // the sets globals live in the image's .data (copy-on-write: our private copy)
    VirtualProtect((void*)(gfx + RVA_SET_COUNT), 8, PAGE_READWRITE, &oldProtect);
    int* setCountPtr = (int*)(gfx + RVA_SET_COUNT);
    uint8_t*** setsPtr = (uint8_t***)(gfx + RVA_SETS);
    int savedCount = *setCountPtr;
    uint8_t** savedSets = *setsPtr;

    const int kCases = 20000;
    int culled[5] = {}, cases[5] = {}, culled53[5] = {}, cases53[5] = {};
    // the game's main thread after device creation: x87 control word 0x007F (24-bit precision)
    int differ = equivalencePass(gfx, _PC_24, kCases, culled, cases);
    // the same cases at 53-bit x87 precision: some near-zero dots round differently, so a wrong order or precision in
    // the SSE code would show up (proves the cases are sensitive enough)
    int differ53 = equivalencePass(gfx, _PC_53, kCases, culled53, cases53);

    *setCountPtr = savedCount;
    *setsPtr = savedSets;
    g_gfx = saveGfx;
    FreeLibrary(image);
    if (differ == 0 && differ53 > 0)
        log_info("self-test: ssecull equivalence ok (x87 vs SSE at 24-bit x87 precision, %d cases: 0x6300 %d/%d culled, "
                 "0x64B0 %d/%d, 0x65C0 %d/%d, 0x7E10 %d/%d, 0x27930 %d/%d; results and marker bytes identical; "
                 "sensitivity: %d cases differ at 53-bit precision)",
                 kCases, culled[0], cases[0], culled[1], cases[1], culled[2], cases[2], culled[3], cases[3], culled[4],
                 cases[4], differ53);
    else
        log_error("self-test: ssecull equivalence wrong (%d of %d cases differ at 24-bit precision; %d at 53-bit)", differ,
                  kCases, differ53);
}

void selfTest(const char* gameDir) {
    bool rule = decide(-1, true, false) && !decide(-1, false, false) && decide(1, false, false) &&
                !decide(0, true, false) && decide(0, false, true) && decide(-1, false, true);
    if (rule)
        log_info("self-test: ssecull rule ok (Wine: on by default, off with COD2O_SSECULL=0; Windows: off unless "
                 "COD2O_SSECULL=1; COD2O_SSECULL_VERIFY=1 on)");
    else
        log_error("self-test: ssecull rule wrong");
    selfTestEquivalence(gameDir);
}

}  // namespace mod_ssecull
