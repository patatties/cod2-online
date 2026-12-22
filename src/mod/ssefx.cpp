// SSE versions of the FX system's x87 curve and transform leaf functions (Mac / Rosetta 2 main-thread speed-up).
// Background and measurements: docs/FIXES.md row 39 and "SSE FX curves under Wine"; same technique as ssecull.cpp
// (fix 38), shared helpers in sseport.h.
//
// Why: on a Mac the game's main thread is saturated and runs CoD2's 32-bit code through Rosetta 2, which translates
// integer and SSE code to native code but emulates x87 floating point. After the renderer culling tests (fix 38) the
// FX system's small curve and transform functions are the next hottest x87 code: in the Windows profile dumps of the
// Toujane bench (COD2O_PROFILE_DUMP, 3440x1440) the four functions below take 3.3-4.0% of the busy main thread with
// 38-100% of their samples at x87 instructions; weighted with the x87 emulation cost they are predicted at about 15% of
// the Mac main thread (docs/FIXES.md "SSE FX curves under Wine").
//
// What: four functions of CoD2MP_s.exe 1.3 (the same code in the retail and the Steam exe; register conventions from
// the disassembly) are replaced by C++ versions compiled to SSE (MSVC x86 default /arch:SSE2) through a 5-byte jmp at
// their entry:
//   0x493750  key search in an FX curve (esi = iterator, [esp+4] = t): index := 0 when t < key[index].time, then
//             index++ while t > key[index + 1].time. 18 call sites.
//   0x4937F0  vec3 curve sample (eax = iterator, edi = out, [esp+4] = t): key search, then
//             frac = (t - k0.time) / (k1.time - k0.time) and out[i] = (k1.v[i] - k0.v[i]) * frac + k0.v[i].
//   0x4938C0  pair of scalar curves, blended (edi = iterator 0, ebx = iterator 1, [esp+4] = w, [esp+8] = t, result in
//             st0): a, b = ((k1.v - k0.v) * (t - k0.time)) / (k1.time - k0.time) + k0.v per curve (a is stored as a
//             float), result ((b - a) * w + a) * iterator0.scale.
//   0x42A690  vector times 3x3 matrix (eax = M, ecx = out, [esp+4..12] = v by value): out0 = (v1*m3 + v2*m6) + v0*m0,
//             out1 = (v0*m1 + v1*m4) + v2*m7, out2 = (v0*m2 + v1*m5) + v2*m8.
// FxCurve = { int dim; int keyCount; float keys[]; } (dim + 1 floats per key: time, values), iterator = { FxCurve*;
// int index; float scale; }.
// Client only: every call site is inside the FX system (0x493000-0x4A3000), and the FX system is entered only from
// cgame code (CG_EntityEvent, CG_PlayFx, smoke grenade playback, fxTest and the other cgame callers) and from the FX
// callback the renderer gets at renderer init; no server, game logic or pmove code reaches these functions (static
// caller analysis; the server only registers and frees effects at map load and shutdown).
// The listen server and a dedicated server never call them.
//
// Same results: every replacement does the same single-precision operations in the same order and the same compares,
// index updates and stores. The main thread runs x87 at 24-bit precision, round to nearest (control word 0x007F in the
// COD2O_PROFILE_DUMP "f," lines on Windows: all FX samples; Direct3D 9 sets it at device creation, the d3d9 of DXVK
// does the same); at 24-bit precision an x87 add/subtract/multiply/divide of float operands rounds exactly like the SSE
// instruction as long as the result is a finite float above FLT_MIN. The x87 registers keep a 15-bit exponent, so the
// two differ only when a result overflows, underflows or is NaN (two NaNs propagate differently). Each replacement
// therefore checks its intermediate results (multiply/divide: finite, |r| > FLT_MIN or an exact zero; add/subtract:
// finite, which is exact in the subnormal range; overflow/NaN propagates into a checked result) or, for the matrix, its
// 12 inputs (all 0 or 2^-62 <= |x| < 2^62: every product stays a normal float, every sum finite, and a sum below
// FLT_MIN is exact in both), and gives the call to the original x87 code (trampoline) when a check fails: bit-identical
// results for every input, NaN, inf and denormals included. The key search only compares floats (exact in both; a NaN
// compares false in both, the fcomp/fnstsw/test ah paths are t < key and t > key). A guard samples the x87 control word
// and MXCSR every 64th call (24-bit precision, round to nearest, x87 exceptions masked; MXCSR 0x1F80 = no FTZ/DAZ):
// when they differ, every later call runs the original x87 code and an error line is logged. The exception status flags
// (x87 SW / MXCSR) are not reproduced; no game code reads them.
//
// Default: on under Wine (Mac), off on Windows (x87 is native there; Windows behaviour unchanged).
//   COD2O_SSEFX=1        force on (Windows tests), COD2O_SSEFX=0 force off (Mac A/B baseline / opt-out)
//   COD2O_SSEFX_VERIFY=1 (tests) on + every call also runs the original x87 function on the same input and compares
//                        indexes, outputs and the 80-bit x87 return value; the game keeps the original's result. Log
//                        every 10 s: "ssefx verify: <calls> calls (<per function>), <n> differ, <n> x87 fallbacks,
//                        <n> at another x87 control word/MXCSR, <n> off the main thread"
// Log: "ssefx: on (4 FX curve/transform functions use SSE instead of x87; Wine default)" / "ssefx: off (...)".
#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <emmintrin.h>
#include <xmmintrin.h>

#include "../core/detour.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "mod.h"
#include "sseport.h"

namespace mod_ssefx {

struct FxCurve {
    int dim;        // values per key (1 scalar, 3 vec3)
    int keyCount;   // not read by these functions
    float keys[1];  // keyCount x (time, value[dim])
};
struct FxIter {
    const FxCurve* curve;
    int index;
    float scale;    // read by 0x4938C0 ([edi+8])
};

enum { KEY, VEC3, RANGE, MAT3, NFN };
static const uintptr_t FN[NFN] = {0x493750, 0x4937F0, 0x4938C0, 0x42A690};

// The complete original code of the four functions (CoD2MP_s 1.3): every byte is checked before patching (nothing is
// patched when one differs) and by the self-test. The rel32 calls inside 0x4937F0 / 0x4938C0 go to 0x493750 (the exe
// has no relocations, so the bytes are fixed).
static const uint8_t CODE_KEY[] = {
    0x8B, 0x0E, 0xD9, 0x44, 0x24, 0x04, 0x8B, 0x11, 0x8B, 0x46, 0x04, 0x42, 0x0F, 0xAF, 0xC2, 0xD8, 0x5C, 0x81, 0x08,
    0x57, 0x8D, 0x7C, 0x81, 0x08, 0xDF, 0xE0, 0xF6, 0xC4, 0x05, 0x7A, 0x0A, 0xC7, 0x46, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x8D, 0x79, 0x08, 0xD9, 0x44, 0x24, 0x08, 0x8D, 0x0C, 0x97, 0xD8, 0x19, 0x5F, 0xDF, 0xE0, 0xF6, 0xC4, 0x41, 0x75,
    0x1E, 0x8D, 0x9B, 0x00, 0x00, 0x00, 0x00, 0x8B, 0x46, 0x04, 0xD9, 0x44, 0x24, 0x04, 0x40, 0x89, 0x46, 0x04, 0xD8,
    0x1C, 0x91, 0x8D, 0x0C, 0x91, 0xDF, 0xE0, 0xF6, 0xC4, 0x41, 0x74, 0xE8, 0xC3};
static const uint8_t CODE_VEC3[] = {
    0x56, 0x8B, 0xF0, 0x8B, 0x44, 0x24, 0x08, 0x50, 0xE8, 0x53, 0xFF, 0xFF, 0xFF, 0x8B, 0x4E, 0x04, 0x8B, 0x16, 0xC1,
    0xE1, 0x04, 0xD9, 0x44, 0x11, 0x08, 0x8D, 0x44, 0x11, 0x08, 0xD9, 0x44, 0x24, 0x0C, 0x83, 0xC4, 0x04, 0xD8, 0xE1,
    0x5E, 0xD9, 0x40, 0x10, 0xD8, 0xE2, 0xDE, 0xF9, 0xDD, 0xD9, 0xD9, 0x40, 0x14, 0xD8, 0x60, 0x04, 0xD8, 0xC9, 0xD8,
    0x40, 0x04, 0xD9, 0x1F, 0xD9, 0x40, 0x18, 0xD8, 0x60, 0x08, 0xD8, 0xC9, 0xD8, 0x40, 0x08, 0xD9, 0x5F, 0x04, 0xD9,
    0x40, 0x1C, 0xD8, 0x60, 0x0C, 0xD8, 0xC9, 0xD8, 0x40, 0x0C, 0xD9, 0x5F, 0x08, 0xDD, 0xD8, 0xC3};
static const uint8_t CODE_RANGE[] = {
    0x83, 0xEC, 0x08, 0x55, 0x8B, 0x6C, 0x24, 0x14, 0x56, 0x55, 0x8B, 0xF7, 0xE8, 0x7F, 0xFE, 0xFF, 0xFF, 0x8B, 0x47,
    0x04, 0x8B, 0x0F, 0xD9, 0x44, 0xC1, 0x08, 0x8D, 0x44, 0xC1, 0x08, 0xD9, 0x40, 0x04, 0x55, 0xD9, 0x40, 0x0C, 0x8B,
    0xF3, 0xD8, 0xE1, 0xD9, 0x44, 0x24, 0x20, 0xD8, 0xE3, 0xDE, 0xC9, 0xD9, 0x40, 0x08, 0xD8, 0xE3, 0xDE, 0xF9, 0xD8,
    0xC1, 0xD9, 0x5C, 0x24, 0x10, 0xDD, 0xD8, 0xDD, 0xD8, 0xE8, 0x49, 0xFE, 0xFF, 0xFF, 0x8B, 0x53, 0x04, 0x8B, 0x03,
    0xD9, 0x44, 0xD0, 0x08, 0x8D, 0x44, 0xD0, 0x08, 0xD9, 0x40, 0x04, 0x83, 0xC4, 0x08, 0xD9, 0x40, 0x0C, 0x5E, 0xD8,
    0xE1, 0x5D, 0xD9, 0x44, 0x24, 0x10, 0xD8, 0xE3, 0xDE, 0xC9, 0xD9, 0x40, 0x08, 0xD8, 0xE3, 0xDE, 0xF9, 0xD8, 0xC1,
    0xDD, 0xDA, 0xDD, 0xD8, 0xD8, 0x24, 0x24, 0xD8, 0x4C, 0x24, 0x0C, 0xD8, 0x04, 0x24, 0xD8, 0x4F, 0x08, 0x83, 0xC4,
    0x08, 0xC3};
static const uint8_t CODE_MAT3[] = {
    0xD9, 0x44, 0x24, 0x08, 0xD8, 0x48, 0x0C, 0xD9, 0x44, 0x24, 0x0C, 0xD8, 0x48, 0x18, 0xDE, 0xC1, 0xD9, 0x44, 0x24,
    0x04, 0xD8, 0x08, 0xDE, 0xC1, 0xD9, 0x19, 0xD9, 0x44, 0x24, 0x04, 0xD8, 0x48, 0x04, 0xD9, 0x44, 0x24, 0x08, 0xD8,
    0x48, 0x10, 0xDE, 0xC1, 0xD9, 0x44, 0x24, 0x0C, 0xD8, 0x48, 0x1C, 0xDE, 0xC1, 0xD9, 0x59, 0x04, 0xD9, 0x44, 0x24,
    0x04, 0xD8, 0x48, 0x08, 0xD9, 0x44, 0x24, 0x08, 0xD8, 0x48, 0x14, 0xDE, 0xC1, 0xD9, 0x44, 0x24, 0x0C, 0xD8, 0x48,
    0x20, 0xDE, 0xC1, 0xD9, 0x59, 0x08, 0xC3};
static const uint8_t* const CODE[NFN] = {CODE_KEY, CODE_VEC3, CODE_RANGE, CODE_MAT3};
static const size_t CODE_LEN[NFN] = {sizeof(CODE_KEY), sizeof(CODE_VEC3), sizeof(CODE_RANGE), sizeof(CODE_MAT3)};
static_assert(sizeof(CODE_KEY) == 89 && sizeof(CODE_VEC3) == 92 && sizeof(CODE_RANGE) == 135 && sizeof(CODE_MAT3) == 83,
              "function sizes");
// Whole instructions at each entry that move into the trampolines (no relative branch among them):
// mov ecx,[esi]; fld [esp+4] | push esi; mov esi,eax; mov eax,[esp+8] | sub esp,8; push ebp; mov ebp,[esp+14h] |
// fld [esp+8]; fmul [eax+0Ch]
static const size_t STOLEN[NFN] = {6, 7, 8, 7};

static void* g_tramp[NFN];   // the original code (trampolines); in the self-test the unpatched functions themselves

// ---------------------------------------------------------------- the SSE versions
// Self-test mutations (M != 0): each one is a plausible porting mistake; the mutation test proves the self-test's
// cases catch every one of them. The game only uses M_NONE.
enum Mutation {
    M_NONE,
    M_KEY_GE,        // advance while t >= next (ties move on)
    M_KEY_RESET_LE,  // reset when t <= key[index].time
    M_VEC3_RECIP,    // frac = (t - k0.time) * (1 / (k1.time - k0.time))
    M_VEC3_BLEND,    // out = k1.v * frac + k0.v * (1 - frac)
    M_RANGE_ASSOC,   // (k1.v - k0.v) * ((t - k0.time) / (k1.time - k0.time))
    M_RANGE_BLEND,   // (b * w + a * (1 - w)) * scale
    M_MAT3_ORDER,    // out0 = (v0*m0 + v1*m3) + v2*m6
    M_DOUBLE,        // intermediates in double precision (like x87 at 53-bit precision)
    M_NOGUARD,       // no fallback: the SSE result also for NaN/inf/denormal/overflow cases
    M_COUNT
};
static const char* const MUT_NAME[M_COUNT] = {"none", "key >=", "key reset <=", "vec3 reciprocal", "vec3 blend",
                                              "pair association", "pair blend", "matrix sum order", "double precision",
                                              "no fallback"};

template <int M> struct Prec { typedef float T; };
template <> struct Prec<M_DOUBLE> { typedef double T; };

static __forceinline uint32_t mag(float f) {   // |f| as bits (movd, no memory round trip)
    return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(_mm_set_ss(f))) & 0x7FFFFFFFu;
}
// Result checks (1 = the x87 code could give another value, run the original). See the header: an add/subtract result
// differs only when it overflows or is NaN; a multiply/divide result also at or below FLT_MIN (x87 does not
// underflow there) and when it is zero although the operands were not (underflow to zero).
static __forceinline uint32_t badSum(float r) { return (uint32_t)(mag(r) >= 0x7F800000u); }
static __forceinline uint32_t badProd(float r, float a, float b) {
    const uint32_t u = mag(r);
    return (uint32_t)(u >= 0x7F800000u) | (uint32_t)(u - 1u < 0x00800000u) |
           ((uint32_t)(u == 0) & (uint32_t)(mag(a) != 0) & (uint32_t)(mag(b) != 0));
}
static __forceinline uint32_t badQuot(float r, float num) {
    const uint32_t u = mag(r);
    return (uint32_t)(u >= 0x7F800000u) | (uint32_t)(u - 1u < 0x00800000u) |
           ((uint32_t)(u == 0) & (uint32_t)(mag(num) != 0));
}
// Matrix inputs: x != 0 and not 2^-62 <= |x| < 2^62.
static __forceinline uint32_t outsideRange(float x) {
    const uint32_t u = mag(x);
    return (uint32_t)(u != 0) & (uint32_t)(u - 0x20800000u >= 0x5E800000u - 0x20800000u);
}
static __forceinline bool overlaps(const void* a, size_t alen, const void* b, size_t blen) {
    return (uintptr_t)a < (uintptr_t)b + blen && (uintptr_t)b < (uintptr_t)a + alen;
}

// 0x493750: same compares and index stores as the x87 loop (a NaN t or key time compares false in both: no reset, no
// step; the fcomp/fnstsw/"test ah,5; jp" path is t < key, "test ah,41h; je" is t > key).
template <int M> static __forceinline void keySearch(FxIter* it, float t) {
    const uint8_t* c = (const uint8_t*)it->curve;
    const int stride = *(const int*)c + 1;   // floats per key: time + dim values
    const float* keys = (const float*)(c + 8);
    const float* k = keys + it->index * stride;
    if (M == M_KEY_RESET_LE ? t <= *k : t < *k) {
        it->index = 0;
        k = keys;
    }
    const float* next = k + stride;
    while (M == M_KEY_GE ? t >= *next : t > *next) {
        it->index++;
        next += stride;
    }
}

// 0x4937F0 (keys of 4 floats addressed as index * 16 bytes, like the original). 1 = done, 0 = run the original.
template <int M> static __forceinline int vec3Sample(FxIter* it, float* out, float t) {
    typedef typename Prec<M>::T T;
    keySearch<M>(it, t);
    const float* k0 = (const float*)((const uint8_t*)it->curve + 8 + it->index * 16);
    const float* k1 = k0 + 4;
    if (overlaps(out, 12, k0, 32)) return 0;
    const T d2 = (T)t - (T)k0[0];
    const T d3 = (T)k1[0] - (T)k0[0];
    const T frac = M == M_VEC3_RECIP ? d2 * ((T)1 / d3) : d2 / d3;
    uint32_t bad = badQuot((float)frac, (float)d2);
    float r[3];
    for (int i = 0; i < 3; i++) {
        const T dv = (T)k1[1 + i] - (T)k0[1 + i];
        const T m = dv * frac;
        const T s = M == M_VEC3_BLEND ? (T)k1[1 + i] * frac + (T)k0[1 + i] * ((T)1 - frac) : m + (T)k0[1 + i];
        r[i] = (float)s;
        bad |= badProd((float)m, (float)dv, (float)frac) | badSum(r[i]);
    }
    if (bad && M != M_NOGUARD) return 0;
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
    return 1;
}

// One scalar curve of 0x4938C0 (keys of 2 floats addressed as index * 8 bytes).
template <int M> static __forceinline typename Prec<M>::T sample1(FxIter* it, float t, uint32_t& bad) {
    typedef typename Prec<M>::T T;
    keySearch<M>(it, t);
    const float* k = (const float*)((const uint8_t*)it->curve + 8 + it->index * 8);   // k0.time k0.v k1.time k1.v
    const T d1 = (T)k[3] - (T)k[1];
    const T d2 = (T)t - (T)k[0];
    const T p = d1 * d2;
    const T d3 = (T)k[2] - (T)k[0];
    const T q = M == M_RANGE_ASSOC ? d1 * (d2 / d3) : p / d3;
    const T v = q + (T)k[1];
    bad |= badProd((float)p, (float)d1, (float)d2) | badQuot((float)q, (float)p) | badSum((float)v);
    return v;
}
// 0x4938C0: result into *res (the thunk loads it into st0). 1 = done, 0 = run the original.
template <int M> static __forceinline int rangeSample(float* res, FxIter* it0, FxIter* it1, float w, float t) {
    typedef typename Prec<M>::T T;
    uint32_t bad = 0;
    const T a = (T)(float)sample1<M>(it0, t, bad);   // the original stores a as a float
    const T b = sample1<M>(it1, t, bad);
    const float scale = it0->scale;
    const T e = b - a;
    const T f = e * (T)w;
    const T g = f + a;
    const T h = M == M_RANGE_BLEND ? (b * (T)w + a * ((T)1 - (T)w)) * (T)scale : g * (T)scale;
    bad |= badProd((float)f, (float)e, w) | badProd((float)h, (float)g, scale);
    if (bad && M != M_NOGUARD) return 0;
    *res = (float)h;
    return 1;
}

// 0x42A690. 1 = done, 0 = run the original.
template <int M> static __forceinline int mat3(const float* m, float* out, const float* v) {
    typedef typename Prec<M>::T T;
    if (overlaps(out, 12, m, 36) || overlaps(out, 12, v, 12)) return 0;
    uint32_t bad = 0;
    for (int i = 0; i < 9; i++) bad |= outsideRange(m[i]);
    for (int i = 0; i < 3; i++) bad |= outsideRange(v[i]);
    if (bad && M != M_NOGUARD) return 0;
    const T v0 = v[0], v1 = v[1], v2 = v[2];
    if (M == M_MAT3_ORDER) {
        out[0] = (float)((v0 * (T)m[0] + v1 * (T)m[3]) + v2 * (T)m[6]);
    } else {
        const T a = v1 * (T)m[3], b = v2 * (T)m[6], c = v0 * (T)m[0];
        out[0] = (float)((a + b) + c);
    }
    const T a1 = v0 * (T)m[1], b1 = v1 * (T)m[4], c1 = v2 * (T)m[7];
    out[1] = (float)((a1 + b1) + c1);
    const T a2 = v0 * (T)m[2], b2 = v1 * (T)m[5], c2 = v2 * (T)m[8];
    out[2] = (float)((a2 + b2) + c2);
    return 1;
}

// ---------------------------------------------------------------- FPU guard
// x87: 24-bit precision (bits 8-9 = 0), round to nearest (bits 10-11 = 0), exceptions masked (bits 0-5);
// MXCSR: exceptions masked, round to nearest, no FTZ, no DAZ (0x1F80; the status bits 0-5 are ignored).
static __forceinline bool fpuMatches(unsigned cw, unsigned mxcsr) {
    return (cw & 0x0F3F) == 0x003F && (mxcsr & 0xFFC0) == 0x1F80;
}
static unsigned fpuCw() {
    unsigned short cw;
    __asm fnstcw cw
    return cw;
}
static volatile LONG g_off;   // 1: the guard saw another control word; every call runs the original x87 code
static unsigned g_tick;
static bool g_quiet;          // self-test: the guard does not log

static __declspec(noinline) void checkFpu() {
    unsigned cw = fpuCw(), mx = _mm_getcsr();
    if (fpuMatches(cw, mx)) return;
    if (InterlockedExchange(&g_off, 1) == 0 && !g_quiet)
        log_error("ssefx: x87 control word 0x%04X / MXCSR 0x%08X at an FX call (not 24-bit precision, round to "
                  "nearest, masked, no FTZ/DAZ); the FX functions use the original x87 code from now on",
                  cw, mx);
}
static __forceinline bool sseAllowed() {
    if ((++g_tick & 63) == 0) checkFpu();
    return g_off == 0;
}

// ---------------------------------------------------------------- entry thunks (the jmp at each function start)
// Same register contract as the originals; they also keep ecx/edx (0x42A690: eax/ecx/edx, which the original leaves
// alone) and touch no x87 register except the st0 result of 0x4938C0. A 0 from the C++ version (guard, check failed)
// jumps to the trampoline with the entry registers and stack, i.e. the original runs as if called directly.
static int __cdecl implKey(FxIter* it, float t) {
    if (!sseAllowed()) return 0;
    keySearch<M_NONE>(it, t);
    return 1;
}
static int __cdecl implVec3(FxIter* it, float* out, float t) {
    if (!sseAllowed()) return 0;
    return vec3Sample<M_NONE>(it, out, t);
}
static int __cdecl implRange(float* res, FxIter* it0, FxIter* it1, float w, float t) {
    if (!sseAllowed()) return 0;
    return rangeSample<M_NONE>(res, it0, it1, w, t);
}
static int __cdecl implMat3(const float* m, float* out, const float* v) {
    if (!sseAllowed()) return 0;
    return mat3<M_NONE>(m, out, v);
}

__declspec(naked) static void thunkKey() {   // esi it, [esp+4] t
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]
        push esi
        call implKey
        add esp, 8
        pop edx
        pop ecx
        test eax, eax
        jz orig
        ret
    orig:
        jmp dword ptr [g_tramp + 0]
    }
}
__declspec(naked) static void thunkVec3() {   // eax it, edi out, [esp+4] t
    __asm {
        push eax
        push ecx
        push edx
        push dword ptr [esp + 16]
        push edi
        push eax
        call implVec3
        add esp, 12
        pop edx
        pop ecx
        test eax, eax
        pop eax
        jz orig
        ret
    orig:
        jmp dword ptr [g_tramp + 4]
    }
}
__declspec(naked) static void thunkRange() {   // edi it0, ebx it1, [esp+4] w, [esp+8] t -> st0
    __asm {
        push ecx
        push edx
        sub esp, 4
        mov eax, esp
        push dword ptr [esp + 20]
        push dword ptr [esp + 20]
        push ebx
        push edi
        push eax
        call implRange
        add esp, 20
        test eax, eax
        jz orig
        fld dword ptr [esp]
        add esp, 4
        pop edx
        pop ecx
        ret
    orig:
        add esp, 4
        pop edx
        pop ecx
        jmp dword ptr [g_tramp + 8]
    }
}
__declspec(naked) static void thunkMat3() {   // eax M, ecx out, [esp+4..12] v
    __asm {
        push eax
        push ecx
        push edx
        lea edx, [esp + 16]
        push edx
        push ecx
        push eax
        call implMat3
        add esp, 12
        test eax, eax
        pop edx
        pop ecx
        pop eax
        jz orig
        ret
    orig:
        jmp dword ptr [g_tramp + 12]
    }
}

// ---------------------------------------------------------------- calling the original x87 functions
// (register conventions as above; `fn` = trampoline in the game, or the unpatched function in the self-test)
static void callKey(void* fn, FxIter* it, float t) {
    __asm {
        push esi
        mov esi, it
        push t
        call fn
        add esp, 4
        pop esi
    }
}
static void callVec3(void* fn, FxIter* it, float* dst, float t) {
    __asm {
        push edi
        mov eax, it
        mov edi, dst
        push t
        call fn
        add esp, 4
        pop edi
    }
}
static void callRange(void* fn, FxIter* it0, FxIter* it1, float w, float t, uint8_t* res80) {
    __asm {
        push edi
        push ebx
        mov edi, it0
        mov ebx, it1
        push t
        push w
        call fn
        add esp, 8
        mov eax, res80
        fstp tbyte ptr [eax]
        pop ebx
        pop edi
    }
}
static void callMat3(void* fn, const float* m, float* dst, const float* v) {
    __asm {
        mov eax, m
        mov ecx, dst
        mov edx, v
        push dword ptr [edx + 8]
        push dword ptr [edx + 4]
        push dword ptr [edx]
        call fn
        add esp, 12
    }
}
static void toExt(float f, uint8_t* ext80) {   // what an x87 caller sees after fld dword
    __asm {
        fld f
        mov eax, ext80
        fstp tbyte ptr [eax]
    }
}

// ---------------------------------------------------------------- COD2O_SSEFX_VERIFY=1
// Every call runs the original (trampoline) and the SSE version on the same input: the state the original may change
// (iterator indexes, the output vector) is saved, the original runs and its results are kept, the input is put back,
// the SSE version runs and is compared, then the original's results are put back (the game sees exactly the original
// behaviour). The originals of 0x4937F0 / 0x4938C0 call 0x493750, which then is verified too (nested).
struct VerifyStats {
    unsigned long calls[NFN];
    unsigned long differ, fallback, fpuOther, otherThread;
};
static VerifyStats g_v;
static DWORD g_vLastLog, g_mainThread;

// false: the x87 control word / MXCSR does not match (the SSE version is not run, the call is counted)
static bool vEnter(int fn) {
    g_v.calls[fn]++;
    if (GetCurrentThreadId() != g_mainThread) g_v.otherThread++;
    if (fpuMatches(fpuCw(), _mm_getcsr())) return true;
    g_v.fpuOther++;
    return false;
}
static void vLog() {
    if (!sseport::every10s(g_vLastLog)) return;
    log_info("ssefx verify: %lu calls (0x493750 %lu, 0x4937F0 %lu, 0x4938C0 %lu, 0x42A690 %lu), %lu differ, %lu x87 "
             "fallbacks, %lu at another x87 control word/MXCSR, %lu off the main thread",
             g_v.calls[KEY] + g_v.calls[VEC3] + g_v.calls[RANGE] + g_v.calls[MAT3], g_v.calls[KEY], g_v.calls[VEC3],
             g_v.calls[RANGE], g_v.calls[MAT3], g_v.differ, g_v.fallback, g_v.fpuOther, g_v.otherThread);
}
static void vMismatch(int fn, const char* detail) {
    if (++g_v.differ <= 10) log_error("ssefx verify: 0x%06X differs (%s)", (unsigned)FN[fn], detail);
}

static void __cdecl verifyKey(FxIter* it, float t) {
    const bool cmp = vEnter(KEY);
    const int before = it->index;
    callKey(g_tramp[KEY], it, t);
    const int orig = it->index;
    if (cmp) {
        it->index = before;
        keySearch<M_NONE>(it, t);
        if (it->index != orig) {
            char d[96];
            _snprintf_s(d, sizeof(d), _TRUNCATE, "index %d -> x87 %d, SSE %d, t 0x%08X", before, orig, it->index,
                        *(const uint32_t*)&t);
            vMismatch(KEY, d);
        }
        it->index = orig;
    }
    vLog();
}
static void __cdecl verifyVec3(FxIter* it, float* out, float t) {
    const bool cmp = vEnter(VEC3);
    const int before = it->index;
    float o[3], x87[3];
    memcpy(o, out, sizeof(o));
    callVec3(g_tramp[VEC3], it, out, t);
    const int idx = it->index;
    memcpy(x87, out, sizeof(x87));
    if (cmp) {
        it->index = before;
        memcpy(out, o, sizeof(o));
        if (!vec3Sample<M_NONE>(it, out, t)) g_v.fallback++;
        else if (it->index != idx || memcmp(out, x87, sizeof(x87)) != 0) {
            char d[160];
            _snprintf_s(d, sizeof(d), _TRUNCATE, "x87 %08X %08X %08X, SSE %08X %08X %08X", *(uint32_t*)&x87[0],
                        *(uint32_t*)&x87[1], *(uint32_t*)&x87[2], *(uint32_t*)&out[0], *(uint32_t*)&out[1],
                        *(uint32_t*)&out[2]);
            vMismatch(VEC3, d);
        }
        it->index = idx;
        memcpy(out, x87, sizeof(x87));
    }
    vLog();
}
static void __cdecl verifyRange(uint8_t* res80, FxIter* it0, FxIter* it1, float w, float t) {
    const bool cmp = vEnter(RANGE);
    const int b0 = it0->index, b1 = it1->index;
    callRange(g_tramp[RANGE], it0, it1, w, t, res80);
    const int o0 = it0->index, o1 = it1->index;
    if (cmp) {
        it0->index = b0;
        it1->index = b1;
        float r;
        if (!rangeSample<M_NONE>(&r, it0, it1, w, t)) g_v.fallback++;
        else {
            uint8_t e[10];
            toExt(r, e);
            if (memcmp(e, res80, 10) != 0 || it0->index != o0 || it1->index != o1) {
                char d[96];
                _snprintf_s(d, sizeof(d), _TRUNCATE, "SSE %08X, indexes x87 %d/%d SSE %d/%d", *(uint32_t*)&r, o0, o1,
                            it0->index, it1->index);
                vMismatch(RANGE, d);
            }
        }
        it0->index = o0;
        it1->index = o1;
    }
    vLog();
}
static void __cdecl verifyMat3(const float* m, float* out, const float* v) {
    const bool cmp = vEnter(MAT3);
    float o[3], x87[3];
    memcpy(o, out, sizeof(o));
    callMat3(g_tramp[MAT3], m, out, v);
    memcpy(x87, out, sizeof(x87));
    if (cmp) {
        memcpy(out, o, sizeof(o));
        if (!mat3<M_NONE>(m, out, v)) g_v.fallback++;
        else if (memcmp(out, x87, sizeof(x87)) != 0) {
            char d[160];
            _snprintf_s(d, sizeof(d), _TRUNCATE, "x87 %08X %08X %08X, SSE %08X %08X %08X", *(uint32_t*)&x87[0],
                        *(uint32_t*)&x87[1], *(uint32_t*)&x87[2], *(uint32_t*)&out[0], *(uint32_t*)&out[1],
                        *(uint32_t*)&out[2]);
            vMismatch(MAT3, d);
        }
        memcpy(out, x87, sizeof(x87));
    }
    vLog();
}

__declspec(naked) static void vthunkKey() {
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]
        push esi
        call verifyKey
        add esp, 8
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void vthunkVec3() {
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]
        push edi
        push eax
        call verifyVec3
        add esp, 12
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void vthunkRange() {
    __asm {
        push ecx
        push edx
        sub esp, 12
        mov eax, esp
        push dword ptr [esp + 28]
        push dword ptr [esp + 28]
        push ebx
        push edi
        push eax
        call verifyRange
        add esp, 20
        fld tbyte ptr [esp]
        add esp, 12
        pop edx
        pop ecx
        ret
    }
}
__declspec(naked) static void vthunkMat3() {
    __asm {
        push eax
        push ecx
        push edx
        lea edx, [esp + 16]
        push edx
        push ecx
        push eax
        call verifyMat3
        add esp, 12
        pop edx
        pop ecx
        pop eax
        ret
    }
}

// ---------------------------------------------------------------- install
static int codeDiffers() {
    int n = 0;
    for (int i = 0; i < NFN; i++)
        if (!patch::matches(FN[i], CODE[i], CODE_LEN[i])) n++;
    return n;
}

void install() {
    if (patch::dryRun()) return;
    const int env = sseport::envFlag("COD2O_SSEFX");
    const bool verify = sseport::envFlag("COD2O_SSEFX_VERIFY") == 1;
    if (!sseport::decide(env, sseport::isWine(), verify)) {
        log_info("ssefx: off (%s; the FX curve and transform functions stay x87)",
                 env == 0 ? "COD2O_SSEFX=0" : "Windows default, COD2O_SSEFX=1 turns it on");
        return;
    }
    const int bad = codeDiffers();
    if (bad) {
        log_error("ssefx: %d of the 4 FX functions differ from the CoD2MP_s 1.3 code, FX left unchanged", bad);
        return;
    }
    g_mainThread = GetCurrentThreadId();
    g_vLastLog = GetTickCount();
    const void* const thunk[NFN] = {(const void*)thunkKey, (const void*)thunkVec3, (const void*)thunkRange,
                                    (const void*)thunkMat3};
    const void* const vthunk[NFN] = {(const void*)vthunkKey, (const void*)vthunkVec3, (const void*)vthunkRange,
                                     (const void*)vthunkMat3};
    static const char* const DNAME[NFN] = {"ssefx 0x493750", "ssefx 0x4937F0", "ssefx 0x4938C0", "ssefx 0x42A690"};
    for (int i = 0; i < NFN; i++)
        if (!detour::install(DNAME[i], FN[i], verify ? vthunk[i] : thunk[i], CODE[i], STOLEN[i], &g_tramp[i])) {
            // detour logs which one; the ones installed before stay (each function gives the same results alone)
            log_error("ssefx: could not install all detours");
            return;
        }
    log_info("ssefx: on (4 FX curve/transform functions use SSE instead of x87; %s)%s",
             env == 1 ? "COD2O_SSEFX=1" : verify ? "COD2O_SSEFX_VERIFY=1" : "Wine default",
             verify ? ", verify: every call is compared with the original x87 function" : "");
}

// ---------------------------------------------------------------- self-test
// Runs in the self-test process (COD2ONLINE_SELFTEST=1: DllMain on the unpacked exe image, nothing patched). The
// original x87 functions are called at their addresses and the SSE versions through the entry thunks with the same
// registers, on random and edge cases, with the x87 precision control at 24 bits like the game's main thread.
static float fromBits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

// A value for the curves, matrices and vectors: mostly ordinary FX numbers, with `edge` also the cases the fallback is
// for (0, -0, denormals, near FLT_MIN, tiny, huge, inf, quiet and signalling NaNs with random payloads).
static float fxValue(sseport::Rng& r, int edge) {
    if (edge) {
        switch (r.range(0, 11)) {
        case 0: return 0.0f;
        case 1: return -0.0f;
        case 2: return fromBits((uint32_t)r.range(1, 0x7FFFFF) | (r.range(0, 1) ? 0x80000000u : 0));   // denormal
        case 3: return fromBits(0x00800000u + (uint32_t)r.range(0, 0x1FFFFF)) * (r.range(0, 1) ? 1.0f : -1.0f);
        case 4: return (r.unit() * 2.0f - 1.0f) * 1e-30f;
        case 5: return (r.unit() * 2.0f - 1.0f) * 1e30f;
        case 6: return (r.unit() * 2.0f - 1.0f) * 3e38f;
        case 7: return r.range(0, 1) ? INFINITY : -INFINITY;
        case 8: return fromBits(0x7FC00000u | (uint32_t)r.range(0, 0x3FFFFF) | (r.range(0, 1) ? 0x80000000u : 0));
        case 9: return fromBits(0x7F800001u + (uint32_t)r.range(0, 0x3FFFFE));   // signalling NaN
        case 10: return (r.unit() * 2.0f - 1.0f) * 1e-20f;
        default: return (r.unit() * 2.0f - 1.0f) * 1e20f;
        }
    }
    switch (r.range(0, 5)) {
    case 0: return sseport::pickValue(r, 1.0f);
    case 1: return r.unit();
    case 2: return sseport::pickValue(r, 255.0f);
    case 3: return sseport::pickValue(r, 3000.0f);
    case 4: return (float)r.range(0, 4) * 0.25f;
    default: return (r.unit() * 2.0f - 1.0f) * 50.0f;
    }
}

// A curve: dim 1 or 3, 2-8 keys with ascending times (mostly 0 .. 1; sometimes equal times, 1-ulp steps or an
// odd time), then 4 sentinel keys at +inf, so no search leaves the buffer (both versions read them alike).
struct CurveBuf {
    int dim, count;
    float keys[4 * 12];
};
static void makeCurve(sseport::Rng& r, CurveBuf& c, int dim, int edge) {
    const int n = r.range(2, 8), stride = dim + 1;
    c.dim = dim;
    c.count = n;
    float time = r.range(0, 4) == 0 ? sseport::pickValue(r, 1.0f) : 0.0f;
    for (int k = 0; k < n; k++) {
        float* key = c.keys + k * stride;
        if (k > 0) {
            const int s = r.range(0, 9);
            if (s == 1) time = nextafterf(time, 2.0f);
            else if (s > 1) time += r.unit() * 0.5f + (s == 9 ? 0.0f : 0.001f);
        }
        if (k == n - 1 && r.range(0, 3) != 0 && time < 1.0f) time = 1.0f;
        key[0] = edge && r.range(0, 15) == 0 ? fxValue(r, 1) : time;
        for (int d = 0; d < dim; d++) key[1 + d] = fxValue(r, edge && r.range(0, 3) == 0);
    }
    for (int k = n; k < n + 4; k++) {
        float* key = c.keys + k * stride;
        key[0] = INFINITY;
        for (int d = 0; d < dim; d++) key[1 + d] = 0.0f;
    }
}
static float keyTime(const CurveBuf& c, int k) { return c.keys[k * (c.dim + 1)]; }
// t: inside the curve, exactly on a key, one ulp next to a key, before the first key, or special.
static float pickT(sseport::Rng& r, const CurveBuf& c, int edge) {
    const float first = keyTime(c, 0), last = keyTime(c, c.count - 1);
    switch (r.range(0, 9)) {
    case 0: return keyTime(c, r.range(0, c.count - 1));
    case 1: return nextafterf(keyTime(c, r.range(0, c.count - 1)), r.range(0, 1) ? 1e30f : -1e30f);
    case 2: return first - r.unit();
    case 3: return edge ? fxValue(r, 1) : last;
    default: return first + (last - first) * r.unit();
    }
}

// Crafted 0x4938C0 cases where x87 (15-bit exponent) and SSE give different results unless the fallback catches
// them: an underflow and an overflow that come back into the normal range, two NaNs with different payloads (x87
// keeps the larger significand, SSE the first operand), an underflow inside one curve sample.
static void craftRangeCase(int k, CurveBuf& c0, CurveBuf& c1, float& w, float& scale, float& t) {
    CurveBuf* cs[2] = {&c0, &c1};
    for (CurveBuf* c : cs) {
        c->dim = 1;
        c->count = 2;
        for (int i = 0; i < 6; i++) {
            c->keys[i * 2] = i < 2 ? (float)i : INFINITY;
            c->keys[i * 2 + 1] = 0.0f;
        }
    }
    t = 0.5f;
    w = 0.5f;
    scale = 1.0f;
    switch (k % 4) {
    case 0:   // b - a = 1e-25, w = 1e-25: (b - a) * w underflows in SSE, * 1e30 brings it back on x87
        c1.keys[1] = c1.keys[3] = 1e-25f;
        w = 1e-25f;
        scale = 1e30f;
        break;
    case 1:   // (b - a) * w = 2e40 overflows in SSE, * 1e-20 brings it back on x87
        c1.keys[1] = c1.keys[3] = 1e30f;
        c0.keys[1] = c0.keys[3] = -1e30f;
        w = 1e10f;
        scale = 1e-20f;
        break;
    case 2:   // two NaNs
        c0.keys[1] = c0.keys[3] = fromBits(0x7FC12345u);
        c1.keys[1] = c1.keys[3] = fromBits(0x7FC00001u);
        break;
    default:  // (k1.v - k0.v) * (t - k0.time) underflows, / (k1.time - k0.time) brings it back
        c0.keys[3] = 1e-30f;
        c0.keys[2] = 1e-20f;
        t = 5e-21f;
        break;
    }
}

struct Counts {
    int cases[NFN], differ[NFN], fallback[NFN], moves, resets;
};

// The C++ version with mutation M (M_NONE = what the thunks run): 1 = result produced, 0 = would run the original.
template <int M>
static int runCompute(int fn, FxIter* it0, FxIter* it1, float* out, float w, float t, const float* m, const float* v,
                      float* res) {
    switch (fn) {
    case KEY: keySearch<M>(it0, t); return 1;
    case VEC3: return vec3Sample<M>(it0, out, t);
    case RANGE: return rangeSample<M>(res, it0, it1, w, t);
    default: return mat3<M>(m, out, v);
    }
}
typedef int (*ComputeFn)(int, FxIter*, FxIter*, float*, float, float, const float*, const float*, float*);
static const ComputeFn COMPUTE[M_COUNT] = {runCompute<0>, runCompute<1>, runCompute<2>, runCompute<3>, runCompute<4>,
                                           runCompute<5>, runCompute<6>, runCompute<7>, runCompute<8>, runCompute<9>};

// Calls a thunk with the original's registers and checks what the caller may rely on afterwards: ebx/esi/edi (and
// the input registers the original keeps) always; ecx/edx also kept on the SSE path (the originals clobber them, so
// not after a fallback); 0x42A690 keeps eax/ecx/edx like the original. Also the x87 stack depth (TOP).
static int g_regBad, g_stackBad;
static void callThunkChecked(int fn, bool fellBack, FxIter* it0, FxIter* it1, float* dst, float w, float t,
                             const float* m, const float* v, uint8_t* res80) {
    static const void* const TH[NFN] = {(const void*)thunkKey, (const void*)thunkVec3, (const void*)thunkRange,
                                        (const void*)thunkMat3};
    const void* th = TH[fn];
    unsigned sw0, sw1, regA = 0, regB = 0, regC = 0, regD = 0, regS = 0, regI = 0;
    __asm {
        fnstsw ax
        movzx eax, ax
        mov sw0, eax
    }
    bool ok = true;
    switch (fn) {
    case KEY:
        __asm {
            push ebx
            push esi
            push edi
            mov esi, it0
            mov ebx, 0x0BADB001
            mov edi, 0x0BADD001
            mov ecx, 0x0BADC001
            mov edx, 0x0BADE001
            push t
            call th
            add esp, 4
            mov regB, ebx
            mov regS, esi
            mov regI, edi
            mov regC, ecx
            mov regD, edx
            pop edi
            pop esi
            pop ebx
        }
        ok = regB == 0x0BADB001 && regS == (unsigned)(uintptr_t)it0 && regI == 0x0BADD001 &&
             (fellBack || (regC == 0x0BADC001 && regD == 0x0BADE001));
        break;
    case VEC3:
        __asm {
            push ebx
            push esi
            push edi
            mov eax, it0
            mov edi, dst
            mov ebx, 0x0BADB001
            mov esi, 0x0BAD5001
            mov ecx, 0x0BADC001
            mov edx, 0x0BADE001
            push t
            call th
            add esp, 4
            mov regB, ebx
            mov regS, esi
            mov regI, edi
            mov regC, ecx
            mov regD, edx
            pop edi
            pop esi
            pop ebx
        }
        ok = regB == 0x0BADB001 && regS == 0x0BAD5001 && regI == (unsigned)(uintptr_t)dst &&
             (fellBack || (regC == 0x0BADC001 && regD == 0x0BADE001));
        break;
    case RANGE:
        __asm {
            push ebx
            push esi
            push edi
            mov edi, it0
            mov ebx, it1
            mov esi, 0x0BAD5001
            mov ecx, 0x0BADC001
            mov edx, 0x0BADE001
            push t
            push w
            call th
            add esp, 8
            mov eax, res80
            fstp tbyte ptr [eax]
            mov regB, ebx
            mov regS, esi
            mov regI, edi
            mov regC, ecx
            mov regD, edx
            pop edi
            pop esi
            pop ebx
        }
        ok = regB == (unsigned)(uintptr_t)it1 && regS == 0x0BAD5001 && regI == (unsigned)(uintptr_t)it0 &&
             (fellBack || (regC == 0x0BADC001 && regD == 0x0BADE001));
        break;
    default:
        __asm {
            push ebx
            push esi
            push edi
            mov edx, v
            push dword ptr [edx + 8]
            push dword ptr [edx + 4]
            push dword ptr [edx]
            mov eax, m
            mov ecx, dst
            mov ebx, 0x0BADB001
            mov esi, 0x0BAD5001
            mov edi, 0x0BADD001
            mov edx, 0x0BADE001
            call th
            add esp, 12
            mov regA, eax
            mov regB, ebx
            mov regS, esi
            mov regI, edi
            mov regC, ecx
            mov regD, edx
            pop edi
            pop esi
            pop ebx
        }
        ok = regA == (unsigned)(uintptr_t)m && regB == 0x0BADB001 && regS == 0x0BAD5001 && regI == 0x0BADD001 &&
             regC == (unsigned)(uintptr_t)dst && regD == 0x0BADE001;
        break;
    }
    __asm {
        fnstsw ax
        movzx eax, ax
        mov sw1, eax
    }
    if (!ok) g_regBad++;
    if ((sw0 & 0x3800) != (sw1 & 0x3800)) g_stackBad++;   // x87 stack depth (TOP) changed
}

// One case of one function: the original (x87, at its address) against the thunk (mut < 0) or the C++ version with
// mutation `mut`. Returns 1 when the outcomes differ; *fellBack = the SSE side gave the call to the original.
static int compareCase(int fn, int mut, sseport::Rng& r, int caseNo, bool* fellBack, Counts* cnt) {
    CurveBuf c0, c1;
    float w = 0.5f, scale = 1.0f, t = 0.0f, mtx[9], vec[3];
    const int edge = r.range(0, 9) == 0;
    if (fn == RANGE && caseNo % 50 == 49) craftRangeCase(caseNo / 50, c0, c1, w, scale, t);
    else {
        makeCurve(r, c0, fn == VEC3 ? 3 : 1, edge);
        makeCurve(r, c1, 1, edge);
        t = pickT(r, c0, edge);
        w = r.range(0, 7) == 0 ? (float)r.range(0, 1) : edge && r.range(0, 1) ? fxValue(r, 1) : r.unit();
        scale = edge && r.range(0, 1) ? fxValue(r, 1) : fxValue(r, 0);
    }
    for (int i = 0; i < 9; i++)
        mtx[i] = r.range(0, 4) == 0 ? (float)r.range(-1, 1) : fxValue(r, edge && r.range(0, 2) == 0);
    for (int i = 0; i < 3; i++) vec[i] = fxValue(r, edge && r.range(0, 2) == 0);
    if (fn == MAT3 && caseNo % 50 == 49) {   // v1*m3 = 1e40 and v2*m6 = -1e40 cancel on x87, inf - inf = NaN in SSE
        vec[1] = vec[2] = 1e20f;
        mtx[3] = 1e20f;
        mtx[6] = -1e20f;
    }
    const int start0 = r.range(0, 9) == 0 ? r.range(0, c0.count) : r.range(0, c0.count - 1);
    const int start1 = r.range(0, c1.count - 1);
    CurveBuf d0 = c0, d1 = c1;   // the SSE side gets its own copies (a write to the curve would show)
    FxIter x0 = {(const FxCurve*)&c0, start0, scale}, x1 = {(const FxCurve*)&c1, start1, 1.0f};
    FxIter s0 = {(const FxCurve*)&d0, start0, scale}, s1 = {(const FxCurve*)&d1, start1, 1.0f};
    float outX[3] = {-1.0f, -2.0f, -3.0f}, outS[3] = {-1.0f, -2.0f, -3.0f};
    uint8_t resX[10] = {}, resS[10] = {};

    switch (fn) {   // the original x87 code
    case KEY: callKey((void*)FN[KEY], &x0, t); break;
    case VEC3: callVec3((void*)FN[VEC3], &x0, outX, t); break;
    case RANGE: callRange((void*)FN[RANGE], &x0, &x1, w, t, resX); break;
    default: callMat3((void*)FN[MAT3], mtx, outX, vec); break;
    }
    if (mut < 0) {
        // the decision the thunk makes for this input (the C++ version on separate state)
        FxIter p0 = {(const FxCurve*)&d0, start0, scale}, p1 = {(const FxCurve*)&d1, start1, 1.0f};
        float po[3] = {0, 0, 0}, pr = 0.0f;
        *fellBack = !runCompute<M_NONE>(fn, &p0, &p1, po, w, t, mtx, vec, &pr) || g_off != 0;
        callThunkChecked(fn, *fellBack, &s0, &s1, outS, w, t, mtx, vec, resS);
    } else {
        float rf = 0.0f;
        *fellBack = !COMPUTE[mut](fn, &s0, &s1, outS, w, t, mtx, vec, &rf);
        if (*fellBack) return 0;   // the thunk would run the original: the same result by construction
        if (fn == RANGE) toExt(rf, resS);
    }
    if (cnt && fn == KEY) {
        if (x0.index != start0) cnt->moves++;
        if (x0.index == 0 && start0 != 0) cnt->resets++;
    }
    if (memcmp(&c0, &d0, sizeof(c0)) != 0 || memcmp(&c1, &d1, sizeof(c1)) != 0) return 1;   // curves are read-only
    switch (fn) {
    case KEY: return x0.index != s0.index;
    case VEC3: return x0.index != s0.index || memcmp(outX, outS, sizeof(outX)) != 0;
    case RANGE: return x0.index != s0.index || x1.index != s1.index || memcmp(resX, resS, 10) != 0;
    default: return memcmp(outX, outS, sizeof(outX)) != 0;
    }
}

// kCases cases per function at x87 precision `pc`; the SSE side through the thunks (mut < 0) or a C++ mutation.
// Leaves the x87 precision at 24 bits.
static int pass(unsigned pc, int mut, int kCases, Counts* cnt) {
    unsigned tmp = 0;
    _controlfp_s(&tmp, pc, _MCW_PC);
    int differ = 0;
    for (int fn = 0; fn < NFN; fn++) {
        sseport::Rng r = {0xF00Du + (uint32_t)fn * 7919u};
        for (int c = 0; c < kCases; c++) {
            bool fb = false;
            const int d = compareCase(fn, mut, r, c, &fb, cnt);
            differ += d;
            if (!cnt) continue;
            cnt->cases[fn]++;
            cnt->differ[fn] += d;
            cnt->fallback[fn] += fb;
            if (d && mut < 0 && pc == _PC_24 && cnt->differ[fn] <= 3)
                log_error("self-test: ssefx case %d of 0x%06X differs (x87 vs SSE through the thunk)", c,
                          (unsigned)FN[fn]);
        }
    }
    _controlfp_s(&tmp, _PC_24, _MCW_PC);
    return differ;
}

// The guard: with another x87 precision or rounding, or MXCSR DAZ/FTZ, every call must go to the original code within
// 64 calls and stay there (results then identical to the original under that control word).
static bool guardTest(char* why, size_t whyLen) {
    struct Mode {
        unsigned pc, rc, mxcsr;
        const char* name;
    } modes[] = {{_PC_53, _RC_NEAR, 0x1F80, "53-bit"}, {_PC_64, _RC_NEAR, 0x1F80, "64-bit"},
                 {_PC_24, _RC_DOWN, 0x1F80, "round down"}, {_PC_24, _RC_NEAR, 0x1FC0, "DAZ"},
                 {_PC_24, _RC_NEAR, 0x9F80, "FTZ"}};
    bool ok = true;
    for (const Mode& md : modes) {
        g_off = 0;
        g_tick = 0;
        unsigned cw = 0, tmp = 0;
        const unsigned mx = _mm_getcsr();
        _controlfp_s(&cw, 0, 0);
        _controlfp_s(&tmp, md.pc | md.rc, _MCW_PC | _MCW_RC);
        _mm_setcsr(md.mxcsr);
        sseport::Rng r = {0x6A12Du};
        int afterOff = 0, differAfterOff = 0;
        for (int c = 0; c < 400; c++) {
            bool fb;
            const bool wasOff = g_off != 0;
            const int d = compareCase(c % NFN, -1, r, c, &fb, nullptr);
            if (wasOff) {
                afterOff++;
                differAfterOff += d;
            }
        }
        _mm_setcsr(mx);
        _controlfp_s(&tmp, cw, _MCW_PC | _MCW_RC);
        if (!g_off || afterOff < 300 || differAfterOff) {
            ok = false;
            _snprintf_s(why, whyLen, _TRUNCATE, "%s: off %d, %d calls after, %d differ", md.name, (int)g_off,
                        afterOff, differAfterOff);
        }
    }
    g_off = 0;
    g_tick = 0;
    return ok;
}

// The verify thunks on random cases: every result must be the original's, the counters must add up.
static bool verifyModeTest(unsigned long* calls, unsigned long* fallbacks) {
    const VerifyStats saved = g_v;
    const DWORD savedThread = g_mainThread, savedLog = g_vLastLog;
    memset(&g_v, 0, sizeof(g_v));
    g_mainThread = GetCurrentThreadId();
    g_vLastLog = GetTickCount();
    static const void* const VT[NFN] = {(const void*)vthunkKey, (const void*)vthunkVec3, (const void*)vthunkRange,
                                        (const void*)vthunkMat3};
    sseport::Rng r = {0x5EF1u};
    int wrong = 0;
    const int kCases = 4000;
    for (int c = 0; c < kCases * NFN; c++) {
        const int fn = c % NFN;
        CurveBuf c0, c1;
        const int edge = r.range(0, 9) == 0;
        makeCurve(r, c0, fn == VEC3 ? 3 : 1, edge);
        makeCurve(r, c1, 1, edge);
        const float t = pickT(r, c0, edge), w = r.unit(), scale = fxValue(r, edge && r.range(0, 1));
        float mtx[9], vec[3];
        for (int i = 0; i < 9; i++) mtx[i] = fxValue(r, edge && r.range(0, 2) == 0);
        for (int i = 0; i < 3; i++) vec[i] = fxValue(r, edge && r.range(0, 2) == 0);
        FxIter a0 = {(const FxCurve*)&c0, r.range(0, c0.count - 1), scale}, a1 = {(const FxCurve*)&c1, 0, 1.0f};
        FxIter b0 = a0, b1 = a1;
        float oa[3] = {}, ob[3] = {};
        uint8_t ra[10] = {}, rb[10] = {};
        void* vt = (void*)VT[fn];
        switch (fn) {
        case KEY:
            callKey((void*)FN[KEY], &a0, t);
            callKey(vt, &b0, t);
            wrong += a0.index != b0.index;
            break;
        case VEC3:
            callVec3((void*)FN[VEC3], &a0, oa, t);
            callVec3(vt, &b0, ob, t);
            wrong += a0.index != b0.index || memcmp(oa, ob, sizeof(oa)) != 0;
            break;
        case RANGE:
            callRange((void*)FN[RANGE], &a0, &a1, w, t, ra);
            callRange(vt, &b0, &b1, w, t, rb);
            wrong += a0.index != b0.index || a1.index != b1.index || memcmp(ra, rb, 10) != 0;
            break;
        default:
            callMat3((void*)FN[MAT3], mtx, oa, vec);
            callMat3(vt, mtx, ob, vec);
            wrong += memcmp(oa, ob, sizeof(oa)) != 0;
            break;
        }
    }
    const bool ok = wrong == 0 && g_v.differ == 0 && g_v.fpuOther == 0 && g_v.otherThread == 0 && g_v.fallback > 0 &&
                    g_v.calls[KEY] == (unsigned long)kCases && g_v.calls[VEC3] == (unsigned long)kCases &&
                    g_v.calls[RANGE] == (unsigned long)kCases && g_v.calls[MAT3] == (unsigned long)kCases;
    *calls = g_v.calls[KEY] + g_v.calls[VEC3] + g_v.calls[RANGE] + g_v.calls[MAT3];
    *fallbacks = g_v.fallback;
    if (!ok)
        log_error("self-test: ssefx verify mode wrong (%d results not the original's; %lu calls, %lu differ, %lu x87 "
                  "fallbacks, %lu at another control word, %lu off the thread)",
                  wrong, *calls, g_v.differ, g_v.fallback, g_v.fpuOther, g_v.otherThread);
    g_v = saved;
    g_mainThread = savedThread;
    g_vLastLog = savedLog;
    return ok;
}

void selfTest() {
    const bool rule = sseport::decide(-1, true, false) && !sseport::decide(-1, false, false) &&
                      sseport::decide(1, false, false) && !sseport::decide(0, true, false) &&
                      sseport::decide(0, false, true) && sseport::decide(-1, false, true);
    if (rule)
        log_info("self-test: ssefx rule ok (Wine: on by default, off with COD2O_SSEFX=0; Windows: off unless "
                 "COD2O_SSEFX=1; COD2O_SSEFX_VERIFY=1 on)");
    else
        log_error("self-test: ssefx rule wrong");

    const int bad = codeDiffers();
    if (bad) {
        log_error("self-test: ssefx code wrong (%d of the 4 FX functions differ from the 1.3 exe)", bad);
        return;
    }
    log_info("self-test: ssefx code ok (0x493750 89 B, 0x4937F0 92 B, 0x4938C0 135 B, 0x42A690 83 B match the 1.3 "
             "exe)");

    // the game's main thread: x87 24-bit precision, round to nearest, masked; MXCSR 0x1F80
    void* savedTramp[NFN];
    memcpy(savedTramp, g_tramp, sizeof(savedTramp));
    for (int i = 0; i < NFN; i++) g_tramp[i] = (void*)FN[i];   // fallback = the unpatched original
    unsigned cw = 0, tmp = 0;
    _controlfp_s(&cw, 0, 0);
    _controlfp_s(&tmp, _PC_24 | _RC_NEAR, _MCW_PC | _MCW_RC);
    const unsigned mx = _mm_getcsr();
    _mm_setcsr(0x1F80);
    g_quiet = true;
    g_off = 0;
    g_tick = 0;

    // 1. equivalence through the thunks at 24-bit precision
    const int kCases = 20000;
    Counts c24 = {};
    g_regBad = g_stackBad = 0;
    const int differ = pass(_PC_24, -1, kCases, &c24);
    const bool guardTripped = g_off != 0;
    // 2. sensitivity: the same cases with the original at 53- and 64-bit precision against the unchanged C++ version
    //    must differ in some cases (the cases notice rounding)
    Counts c53 = {}, c64 = {};
    g_off = 0;
    pass(_PC_53, M_NONE, kCases, &c53);
    pass(_PC_64, M_NONE, kCases, &c64);
    const int sens53 = c53.differ[VEC3] + c53.differ[RANGE] + c53.differ[MAT3];
    const int sens64 = c64.differ[VEC3] + c64.differ[RANGE] + c64.differ[MAT3];
    // 3. mutation test: every deliberate porting mistake must make cases differ
    int caught = 0;
    char mutLine[512] = "";
    for (int m = 1; m < M_COUNT; m++) {
        const int d = pass(_PC_24, m, kCases / 4, nullptr);
        if (d > 0) caught++;
        char part[64];
        _snprintf_s(part, sizeof(part), _TRUNCATE, "%s%s %d", m > 1 ? ", " : "", MUT_NAME[m], d);
        strncat_s(mutLine, sizeof(mutLine), part, _TRUNCATE);
    }
    // 4. the FPU guard
    char guardWhy[128] = "";
    const bool guard = guardTest(guardWhy, sizeof(guardWhy));
    // 5. the verify mode
    unsigned long vCalls = 0, vFallbacks = 0;
    const bool verify = verifyModeTest(&vCalls, &vFallbacks);

    _mm_setcsr(mx);
    _controlfp_s(&tmp, cw, _MCW_PC | _MCW_RC);
    g_quiet = false;
    g_off = 0;
    g_tick = 0;
    memcpy(g_tramp, savedTramp, sizeof(savedTramp));

    const int fallbacks = c24.fallback[VEC3] + c24.fallback[RANGE] + c24.fallback[MAT3];
    if (differ == 0 && !guardTripped && g_regBad == 0 && g_stackBad == 0 && sens53 > 0 && sens64 > 0 &&
        fallbacks > 0 && c24.moves > 0 && c24.resets > 0)
        log_info("self-test: ssefx equivalence ok (original x87 vs SSE through the entry thunks at 24-bit x87 "
                 "precision, %d cases: 0x493750 %d (%d index moves, %d resets), 0x4937F0 %d, 0x4938C0 %d, 0x42A690 "
                 "%d; indexes, outputs, 80-bit st0 results, registers and x87 stack identical; %d cases went to the "
                 "x87 code (NaN/inf/denormal/overflow: 0x4937F0 %d, 0x4938C0 %d, 0x42A690 %d); sensitivity: %d cases "
                 "differ at 53-bit and %d at 64-bit precision)",
                 kCases * NFN, c24.cases[KEY], c24.moves, c24.resets, c24.cases[VEC3], c24.cases[RANGE],
                 c24.cases[MAT3], fallbacks, c24.fallback[VEC3], c24.fallback[RANGE], c24.fallback[MAT3], sens53,
                 sens64);
    else
        log_error("self-test: ssefx equivalence wrong (%d of %d cases differ at 24-bit precision; registers %d, x87 "
                  "stack %d, guard tripped %d; sensitivity %d/%d; fallbacks %d; index moves %d, resets %d)",
                  differ, kCases * NFN, g_regBad, g_stackBad, (int)guardTripped, sens53, sens64, fallbacks, c24.moves,
                  c24.resets);
    if (caught == M_COUNT - 1)
        log_info("self-test: ssefx mutation test ok (%d/%d deliberate porting mistakes caught; differing cases: %s)",
                 caught, M_COUNT - 1, mutLine);
    else
        log_error("self-test: ssefx mutation test wrong (%d/%d caught: %s)", caught, M_COUNT - 1, mutLine);
    if (guard)
        log_info("self-test: ssefx guard ok (x87 precision 53/64-bit, rounding down, MXCSR DAZ or FTZ -> the original "
                 "x87 code within 64 calls, results identical)");
    else
        log_error("self-test: ssefx guard wrong (%s)", guardWhy);
    if (verify)
        log_info("self-test: ssefx verify mode ok (%lu calls, 0 differ, %lu x87 fallbacks; the game keeps the "
                 "original results)",
                 vCalls, vFallbacks);
}

}  // namespace mod_ssefx
