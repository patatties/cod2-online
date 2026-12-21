// Redirect msvcrt.dll!memset to our own implementation. Opt-in: COD2O_MSVCRT_MEMSET=1 (or 2, see below).
//
// What we saw on the Mac (Wine 11.23 on Apple Silicon, Rosetta 2, DXVK 1.10.3; work\notes\cod2-mac-perf.md): the
// main thread of CoD2 spends tens of seconds - and sometimes minutes with frozen registers - inside Wine's
// msvcrt.dll!memset while DXVK zero-initialises newly created D3D9 buffers. The profiler's context dumps name the
// DXVK call sites (d3d9.dll is the TwoFly DXVK 1.10.3 build; RVAs from its symbol table):
//   d3d9.dll+0x6E1AA  DxvkBuffer::allocBuffer()            std::memset(handle.memory.mapPtr(0), 0, info.size)
//   d3d9.dll+0x3E0CE  D3D9Initializer::InitBuffer()        memset of a host-visible D3D9 buffer slice
//   d3d9.dll+0x1BEFA  D3D9DeviceEx::LockImage()            std::memset(physSlice.mapPtr, 0, physSlice.length)
// (d3d9.dll+0xDF8D4, the other hotspot, is DXVK's D3D9 device lock: dxvk::sync::RecursiveSpinlock::lock().)
// The samples sit at msvcrt+0x517D0 / +0x517DB: Wine's msvcrt memset writes 16 bytes at the start and 16 at the
// end and fills the middle with an SSE movdqu loop; those two stores are the first ones that touch a fresh page.
//
// With COD2O_MSVCRT_MEMSET=1 the export entry of the loaded msvcrt.dll is patched in memory (5-byte jmp to our
// fill). Two implementations, to tell two causes apart on the Mac:
//   1  rep stosb / rep stosd (__stosb/__stosd)
//   2  plain 4-byte stores, no rep prefix and no SSE
// Neither uses Wine's SSE movdqu loop, and neither calls a CRT function that could come back here. If the Mac
// start-up gets fast with either, the stall is Wine's memset (its code or store pattern under Rosetta); if both
// stay slow or hang, the stall is in the memory DXVK zeroes, not in Wine's fill.
//
// Off by default: without COD2O_MSVCRT_MEMSET=1 or 2 nothing is resolved, patched or logged (Windows and Wine
// alike). Nothing is written to disk and DXVK, the game exe or the gfx DLL are not touched.
#include "msvcrt_memset.h"

#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <string.h>

#include "../core/address.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace mod_msvcrt_memset {

typedef void* (__cdecl* MemsetFn)(void*, int, size_t);

// Variant 1 (COD2O_MSVCRT_MEMSET=1): rep stosb / rep stosd. __stosb/__stosd are compiler intrinsics, never a
// memset call, so the compiler cannot turn this function into a recursive memset either. No logging and no CRT
// calls in here: log_info() or the static CRT may use memset themselves.
static void* __cdecl ownMemsetRep(void* dst, int value, size_t count) {
    unsigned char* p = static_cast<unsigned char*>(dst);
    unsigned char b = static_cast<unsigned char>(value);

    // Head: up to 3 bytes until p is dword aligned (rep stosd is fastest aligned).
    size_t head = (4u - (reinterpret_cast<uintptr_t>(p) & 3u)) & 3u;
    if (head > count) head = count;
    if (head) {
        __stosb(p, b, head);
        p += head;
        count -= head;
    }

    // Body: one dword fill per 4 bytes.
    if (count >= 4) {
        unsigned long v = static_cast<unsigned long>(b) * 0x01010101ul;
        size_t dwords = count >> 2;
        __stosd(reinterpret_cast<unsigned long*>(p), v, dwords);
        p += dwords << 2;
        count -= dwords << 2;
    }

    // Tail: the remaining 0..3 bytes.
    if (count)
        __stosb(p, b, count);
    return dst;
}

// Variant 2 (COD2O_MSVCRT_MEMSET=2): plain dword stores. All stores are volatile, the byte loops too: otherwise the
// compiler turns a loop back into a call to memset (MSVC /O2 did that with the tail loop).
static void* __cdecl ownMemsetWords(void* dst, int value, size_t count) {
    volatile unsigned char* p = static_cast<volatile unsigned char*>(dst);
    unsigned char b = static_cast<unsigned char>(value);

    while (count && (reinterpret_cast<uintptr_t>(p) & 3u)) {
        *p++ = b;
        count--;
    }
    if (count >= 4) {
        unsigned long v = static_cast<unsigned long>(b) * 0x01010101ul;
        size_t dwords = count >> 2;
        volatile unsigned long* q = reinterpret_cast<volatile unsigned long*>(p);
        for (size_t i = 0; i < dwords; i++) q[i] = v;
        p += dwords << 2;
        count -= dwords << 2;
    }
    while (count--) *p++ = b;
    return dst;
}

// 5-byte jmp rel32 at the export entry. Verifies the bytes read back; the caller logs.
static bool patchEntry(MemsetFn target, void* replacement) {
    unsigned char code[5];
    code[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(replacement) -
                                       (reinterpret_cast<uintptr_t>(target) + sizeof(code)));
    memcpy(code + 1, &rel, sizeof(rel));

    if (!patch::write(reinterpret_cast<uintptr_t>(target), code, sizeof(code)))
        return false;
    return patch::matches(reinterpret_cast<uintptr_t>(target), code, sizeof(code));
}

void install() {
    char env[8];
    if (GetEnvironmentVariableA("COD2O_MSVCRT_MEMSET", env, sizeof(env)) != 1 || (env[0] != '1' && env[0] != '2'))
        return;
    if (patch::dryRun()) return;   // self-test: runs inside DllMain and exits

    HMODULE msvcrt = GetModuleHandleA("msvcrt.dll");
    if (!msvcrt) msvcrt = LoadLibraryA("msvcrt.dll");
    if (!msvcrt) {
        log_error("memset: msvcrt.dll is not loaded; COD2O_MSVCRT_MEMSET redirect not installed");
        return;
    }
    MemsetFn target = reinterpret_cast<MemsetFn>(GetProcAddress(msvcrt, "memset"));
    if (!target) {
        log_error("memset: msvcrt.dll!memset not found; COD2O_MSVCRT_MEMSET redirect not installed");
        return;
    }

    char where[MAX_PATH + 32];
    describeAddress(static_cast<DWORD>(reinterpret_cast<uintptr_t>(target)), where, sizeof(where), false);
    unsigned char before[5];
    memcpy(before, reinterpret_cast<const void*>(target), sizeof(before));

    const bool words = env[0] == '2';
    void* replacement = reinterpret_cast<void*>(words ? &ownMemsetWords : &ownMemsetRep);
    if (!patchEntry(target, replacement)) {
        log_error("memset: redirecting %s to the mod's own memset failed (COD2O_MSVCRT_MEMSET=%c)", where, env[0]);
        return;
    }
    log_info("memset: redirected %s (was %02X %02X %02X %02X %02X) to the mod's own implementation (%s, "
             "COD2O_MSVCRT_MEMSET=%c)", where, before[0], before[1], before[2], before[3], before[4],
             words ? "4-byte stores" : "rep stos", env[0]);
}

// Fills buf with 0x5A, calls fn(buf + off, value, len) and checks the return value and every byte.
static bool checkFill(void* (__cdecl* fn)(void*, int, size_t)) {
    unsigned char buf[384];
    struct Case { size_t off, len; int value; };
    static const Case cases[] = {
        {0, 0, 0x11}, {0, 1, 0x00}, {1, 2, 0xA5}, {2, 3, 0xFF}, {3, 4, 0x5A}, {4, 16, 0x00}, {5, 17, 0xC3},
        {7, 63, 0x00}, {8, 64, 0x7E}, {9, 65, 0x00}, {15, 129, 0x81}, {31, 257, 0x00}, {0, 384, 0x00},
        {1, 383, 0xA5}, {3, 380, 0x7E},
    };
    for (const Case& c : cases) {
        memset(buf, 0x5A, sizeof(buf));
        void* ret = fn(buf + c.off, c.value, c.len);
        if (ret != buf + c.off) return false;
        for (size_t i = 0; i < sizeof(buf); i++) {
            unsigned char want = (i >= c.off && i < c.off + c.len) ? static_cast<unsigned char>(c.value) : 0x5A;
            if (buf[i] != want) return false;
        }
    }
    return true;
}

// Self-test (COD2O_SELFTEST, dry run): correctness of both fill implementations and the resolution of
// msvcrt!memset. The actual redirect is not written in a dry run; tests\run_background_test.ps1 -Mode fpslog runs
// a real game with COD2O_MSVCRT_MEMSET=1.
void selfTest() {
    bool rep = checkFill(&ownMemsetRep);
    bool words = checkFill(&ownMemsetWords);
    if (rep && words)
        log_info("self-test: own memset ok (rep stos and 4-byte stores: aligned, unaligned, zero length, all byte values, 384 bytes)");
    else
        log_error("self-test: own memset FAILED (rep stos %s, 4-byte stores %s)", rep ? "ok" : "fail", words ? "ok" : "fail");

    HMODULE msvcrt = GetModuleHandleA("msvcrt.dll");
    void* target = msvcrt ? reinterpret_cast<void*>(GetProcAddress(msvcrt, "memset")) : nullptr;
    if (target) {
        char where[MAX_PATH + 32];
        describeAddress(static_cast<DWORD>(reinterpret_cast<uintptr_t>(target)), where, sizeof(where), false);
        log_info("self-test: msvcrt!memset at %s (redirect target for COD2O_MSVCRT_MEMSET=1|2)", where);
    } else {
        log_error("self-test: msvcrt!memset not found");
    }
}

}  // namespace mod_msvcrt_memset
