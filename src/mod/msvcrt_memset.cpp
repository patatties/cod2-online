// Redirect msvcrt.dll!memset to our own implementation. Opt-in: COD2O_MSVCRT_MEMSET=1, 2 or 3 (see below).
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
// With COD2O_MSVCRT_MEMSET=1|2|3 the export entry of the loaded msvcrt.dll is patched in memory (5-byte jmp to our
// fill). Three implementations, to tell causes apart and to see how much is zeroed, on the Mac:
//   1  rep stosb / rep stosd (__stosb/__stosd)
//   2  plain 4-byte stores, no rep prefix and no SSE
//   3  SSE2: 16-byte aligned stores (movdqa), byte prologue to 16-byte alignment and byte tail
// None uses Wine's SSE movdqu loop, and none calls a CRT function that could come back here. If the Mac start-up
// gets fast with any of them, the stall is Wine's memset (its code or store pattern under Rosetta); if all stay
// slow or hang, the stall is in the memory DXVK zeroes, not in Wine's fill.
//
// Statistics (task: how many MB are zeroed, and at what rate under Rosetta): every call through one of the three
// fills adds 1 to the call count, its length to the byte count, the TSC cycles of the fill itself to the inside
// time, and its exact size to a fixed 1024-slot size table (32 probes per slot; sizes that still do not fit are
// counted as "other"). No logging and no lock per call: two __rdtsc() reads, 64-bit counters updated with x86
// cmpxchg8b loops (MSVC's x86 <intrin.h> has only _InterlockedCompareExchange64), a 64-bit multiply (compiler
// helper __allmul) for the hash, 32-bit InterlockedIncrement/Exchange for the in-progress marker, and one
// size-table update. None of that is a memset. A small timer thread, started only when the redirect is installed,
// writes a line every 10 s while at least one memset call happened since the previous line, or while a call is
// still inside a fill:
//
//   memset: <elapsed> s, <calls> calls, <MB> MB zeroed, <ms> ms inside; top: <size> B x<count>, ...
//   memset: 20 s, 12345 calls, 1532.4 MB zeroed, 8123 ms inside; top: 4352 B x8000, 1048576 B x40, 65536 B x12
//   (when sizes did not fit the table, the top list ends with ", other x<count>")
//   (while calls are inside a fill, the line ends with "; in progress: <n> call(s) (<size> B at <ptr>, <ms> ms)":
//    the size, destination pointer and elapsed milliseconds of the most recently started one, so a stuck memset
//    keeps printing its line every 10 s with this suffix and a growing time)
//   memset: slow call, <size> B at <ptr>, still running after <ms> ms
//   (one line, the first time the most recently started call has been inside a fill for 2 s; the timer thread polls
//    every 250 ms while a call is in flight, so this appears right after the 2 s instead of at the next 10 s line)
//
//   <elapsed>  seconds since the redirect was installed (integer, rounded down; 10, 20, ... while calls keep
//              coming, or later when nothing was called in the skipped 10 s window)
//   <calls>    calls to the redirected memset since the redirect was installed
//   <MB>       bytes passed to those calls since then, in MiB (1024*1024 bytes), one decimal
//   <ms>       TSC cycles between __rdtsc() at the start and end of the fill, summed and converted to milliseconds
//              with a TSC frequency calibrated once against QueryPerformanceCounter at install (integer). It
//              includes the second __rdtsc() read, not the bookkeeping after it.
//   top        up to 6 exact sizes with the highest call count since install (count descending, size ascending):
//              "<size> B x<count>"; "other" only when non-zero = calls whose size found no free table slot.
//   <ptr>      destination pointer of the most recently started call, 8 uppercase hex digits with 0x prefix
//   <ms>       for the in-progress suffix and the slow-call line: TSC time since that call entered its fill, in
//              milliseconds (same calibration as <ms> above)
//
// The counters are cumulative, so the rate follows from two consecutive lines (delta MB / delta s, and
// MB zeroed / ms inside for the fill speed itself). The line appears only while COD2O_MSVCRT_MEMSET is set; a run
// without it (and a run with COD2O_PROFILE=1 alone) has no timer thread, no counters and no 'memset:' lines.
//
// Off by default: without COD2O_MSVCRT_MEMSET=1, 2 or 3 nothing is resolved, patched, counted or logged (Windows
// and Wine alike). Nothing is written to disk and DXVK, the game exe or the gfx DLL are not touched.
#include "msvcrt_memset.h"

#include <windows.h>
#include <emmintrin.h>
#include <intrin.h>
#include <stdint.h>
#include <string.h>

#include "../core/address.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace mod_msvcrt_memset {

typedef void* (__cdecl* MemsetFn)(void*, int, size_t);

// ---- Statistics -------------------------------------------------------------------------------------------------
// All counters are process-wide: memset is called from the main thread, the render thread and the CS thread.
static const size_t kSizeSlots = 1024;  // power of two
static const int kSizeProbes = 32;
static const size_t kTopSizes = 6;

struct SizeSlot {
    volatile __int64 key;    // exact size + 1; 0 = empty slot
    volatile __int64 count;
};

static SizeSlot g_sizes[kSizeSlots];     // zero-initialised by the loader
static volatile __int64 g_calls = 0;
static volatile __int64 g_bytes = 0;
static volatile __int64 g_ticks = 0;     // TSC cycles spent inside the fill
static volatile __int64 g_other = 0;     // calls whose size found no free slot
static unsigned __int64 g_tscPerMs = 0;  // TSC cycles per millisecond, calibrated once
static volatile LONG g_inflight = 0;       // calls currently inside a fill (0 .. threads)
static volatile LONG g_inflightBytes = 0;  // size of the most recently started one (for a stuck call)
static volatile LONG g_inflightDst = 0;    // destination pointer of the most recently started one
static volatile __int64 g_inflightStart = 0;       // __rdtsc() when the most recently started one entered the fill
static volatile __int64 g_slowReportedStart = 0;   // start TSC of the call already reported as slow
static const unsigned long long kSlowCallMs = 2000;  // report a call once it has been inside a fill this long

// 64-bit atomics on x86: MSVC's x86 <intrin.h> only has _InterlockedCompareExchange64, so the counters use a
// cmpxchg8b loop (no soft/hardware lock around it, no library call).
static inline __int64 readCounter(volatile __int64* counter) {
    return _InterlockedCompareExchange64(counter, 0, 0);
}

static inline void addCounter(volatile __int64* counter, __int64 value) {
    __int64 old = readCounter(counter);
    for (;;) {
        const __int64 prev = _InterlockedCompareExchange64(counter, old + value, old);
        if (prev == old) return;
        old = prev;
    }
}

static inline void storeCounter(volatile __int64* counter, __int64 value) {
    __int64 old = readCounter(counter);
    for (;;) {
        const __int64 prev = _InterlockedCompareExchange64(counter, value, old);
        if (prev == old) return;
        old = prev;
    }
}

// One 10 ms busy wait against QueryPerformanceCounter, once per process (install or self-test; both on the main
// thread before the counters are used). Never calls memset.
static void calibrateTsc() {
    if (g_tscPerMs) return;
    LARGE_INTEGER freq, a, b;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
        g_tscPerMs = 1;
        return;
    }
    QueryPerformanceCounter(&a);
    const unsigned __int64 t0 = __rdtsc();
    do {
        QueryPerformanceCounter(&b);
    } while ((b.QuadPart - a.QuadPart) * 1000 < freq.QuadPart * 10);
    const unsigned __int64 t1 = __rdtsc();
    const double ms = static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
    const double perMs = ms > 0.0 ? static_cast<double>(t1 - t0) / ms : 0.0;
    g_tscPerMs = perMs >= 1.0 ? static_cast<unsigned __int64>(perMs + 0.5) : 1;
}

// Records one call. No lock; these are plain x86 cmpxchg8b loops, no library call. Keep this free of memory writes
// that the compiler could turn into a memset call (there is no array zeroing or struct copy here).
static void recordCall(size_t bytes, unsigned __int64 ticks) {
    addCounter(&g_calls, 1);
    addCounter(&g_bytes, static_cast<__int64>(bytes));
    addCounter(&g_ticks, static_cast<__int64>(ticks));

    const __int64 key = static_cast<__int64>(bytes) + 1;   // 0-byte calls get their own slot too
    const uint32_t h = static_cast<uint32_t>((static_cast<unsigned __int64>(key) * 0x9E3779B97F4A7C15ull) >> 54);
    for (int probe = 0; probe < kSizeProbes; probe++) {
        SizeSlot& slot = g_sizes[(h + static_cast<uint32_t>(probe)) & (kSizeSlots - 1)];
        const __int64 cur = readCounter(&slot.key);
        if (cur == key) {
            addCounter(&slot.count, 1);
            return;
        }
        if (cur == 0) {
            if (_InterlockedCompareExchange64(&slot.key, key, 0) == 0 || readCounter(&slot.key) == key) {
                addCounter(&slot.count, 1);
                return;
            }
        }
    }
    addCounter(&g_other, 1);
}

// Count of recorded calls for one exact size in the current size table (-1 if the size is not in it). Self-test
// only; the running stats read the table in logStatsLine().
static __int64 sizeCount(size_t size) {
    const __int64 key = static_cast<__int64>(size) + 1;
    const uint32_t h = static_cast<uint32_t>((static_cast<unsigned __int64>(key) * 0x9E3779B97F4A7C15ull) >> 54);
    for (int probe = 0; probe < kSizeProbes; probe++) {
        SizeSlot& slot = g_sizes[(h + static_cast<uint32_t>(probe)) & (kSizeSlots - 1)];
        const __int64 cur = readCounter(&slot.key);
        if (cur == 0) return -1;
        if (cur == key) return readCounter(&slot.count);
    }
    return -1;
}

// In-progress marker of a starting call: size, destination pointer and start TSC, then the in-flight count. The
// timer thread reads the triplet when g_inflight > 0, so the fields are written first. With overlapping calls the
// last start wins; the marker is there to find a stuck call, it is not an exact per-call record. No lock, no CRT.
static inline void beginCall(void* dst, size_t bytes, unsigned __int64 t0) {
    InterlockedExchange(&g_inflightBytes, bytes > 0x7FFFFFFFu ? 0x7FFFFFFF : static_cast<LONG>(bytes));
    InterlockedExchange(&g_inflightDst, static_cast<LONG>(reinterpret_cast<uintptr_t>(dst)));
    storeCounter(&g_inflightStart, static_cast<__int64>(t0));
    InterlockedIncrement(&g_inflight);
}

// Variant 1 (COD2O_MSVCRT_MEMSET=1): rep stosb / rep stosd. __stosb/__stosd are compiler intrinsics, never a
// memset call, so the compiler cannot turn this function into a recursive memset either. No logging and no CRT
// calls in here: log_info() or the static CRT may use memset themselves.
static void* __cdecl ownMemsetRep(void* dst, int value, size_t count) {
    const size_t bytes = count;
    const unsigned __int64 t0 = __rdtsc();
    beginCall(dst, bytes, t0);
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
    const unsigned __int64 ticks = __rdtsc() - t0;
    InterlockedDecrement(&g_inflight);
    recordCall(bytes, ticks);
    return dst;
}

// Variant 2 (COD2O_MSVCRT_MEMSET=2): plain dword stores. All stores are volatile, the byte loops too: otherwise the
// compiler turns a loop back into a call to memset (MSVC /O2 did that with the tail loop).
static void* __cdecl ownMemsetWords(void* dst, int value, size_t count) {
    const size_t bytes = count;
    const unsigned __int64 t0 = __rdtsc();
    beginCall(dst, bytes, t0);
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
    const unsigned __int64 ticks = __rdtsc() - t0;
    InterlockedDecrement(&g_inflight);
    recordCall(bytes, ticks);
    return dst;
}

// 16-byte aligned store loop (movdqa), written as a naked function in inline asm: MSVC's x86 intrinsics
// _mm_store_si128 / _mm_store_ps both lower to movups, and this variant exists to measure real aligned movdqa
// stores under Rosetta. cdecl arguments (p at [esp+4], blocks at [esp+8], vec at [esp+12]); EDI is preserved.
static void __declspec(naked) __cdecl sse2Body(unsigned char* p, size_t blocks, const void* vec) {
    __asm {
        push edi
        mov edi, [esp + 8]
        mov ecx, [esp + 12]
        mov eax, [esp + 16]
        movdqu xmm0, xmmword ptr [eax]
    memset16_loop:
        movdqa xmmword ptr [edi], xmm0
        add edi, 16
        dec ecx
        jnz memset16_loop
        pop edi
        ret
    }
}

// Variant 3 (COD2O_MSVCRT_MEMSET=3): SSE2 16-byte aligned stores (movdqa). Small unaligned prologue of byte stores
// until p is 16-byte aligned, a 16-byte store loop (sse2Body), byte tail for the remaining 0..15 bytes. Built with
// /arch:SSE2 for this file only (build.bat). The byte loops are volatile so MSVC does not replace them with a
// memset call (which would jump straight back here).
static void* __cdecl ownMemsetSse2(void* dst, int value, size_t count) {
    const size_t bytes = count;
    const unsigned __int64 t0 = __rdtsc();
    beginCall(dst, bytes, t0);
    unsigned char* p = static_cast<unsigned char*>(dst);
    const unsigned char b = static_cast<unsigned char>(value);

    // Head: 0..15 bytes until p is 16-byte aligned.
    size_t head = (16u - (reinterpret_cast<uintptr_t>(p) & 15u)) & 15u;
    if (head > count) head = count;
    if (head) {
        volatile unsigned char* q = p;
        for (size_t i = 0; i < head; i++) q[i] = b;
        p += head;
        count -= head;
    }

    // Body: one aligned 16-byte store per 16 bytes.
    if (count >= 16) {
        const size_t blocks = count >> 4;
        const __m128i v = _mm_set1_epi8(static_cast<char>(b));
        sse2Body(p, blocks, &v);
        p += blocks << 4;
        count -= blocks << 4;
    }

    // Tail: the remaining 0..15 bytes.
    if (count) {
        volatile unsigned char* q = p;
        for (size_t i = 0; i < count; i++) q[i] = b;
    }
    const unsigned __int64 ticks = __rdtsc() - t0;
    InterlockedDecrement(&g_inflight);
    recordCall(bytes, ticks);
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

// ---- 'memset:' statistics line ----------------------------------------------------------------------------------
static void appendText(char* buf, size_t cap, size_t* len, const char* text) {
    while (*text && *len + 1 < cap) buf[(*len)++] = *text++;
    buf[*len] = 0;
}

// Milliseconds the most recently started in-progress call has been inside its fill (0 when none / unknown).
static unsigned long long inflightElapsedMs() {
    const unsigned long long start = static_cast<unsigned long long>(readCounter(&g_inflightStart));
    if (!start) return 0;
    const unsigned long long now = __rdtsc();
    const unsigned long long perMs = g_tscPerMs ? g_tscPerMs : 1;
    return now >= start ? (now - start) / perMs : 0;
}

// One 'memset: slow call' line the first time the most recently started call has been inside a fill for
// kSlowCallMs. Called by the timer thread; the self-test calls it once by hand with an artificial 5 s old call.
static void checkSlowCall() {
    if (InterlockedCompareExchange(&g_inflight, 0, 0) <= 0) return;
    const unsigned long long start = static_cast<unsigned long long>(readCounter(&g_inflightStart));
    if (!start || start == static_cast<unsigned long long>(readCounter(&g_slowReportedStart))) return;
    const unsigned long long perMs = g_tscPerMs ? g_tscPerMs : 1;
    const unsigned long long now = __rdtsc();
    if (now < start || now - start < kSlowCallMs * perMs) return;
    storeCounter(&g_slowReportedStart, static_cast<__int64>(start));
    const LONG bytes = InterlockedCompareExchange(&g_inflightBytes, 0, 0);
    const LONG dst = InterlockedCompareExchange(&g_inflightDst, 0, 0);
    log_info("memset: slow call, %ld B at 0x%08lX, still running after %llu ms", bytes, static_cast<unsigned long>(dst),
             (now - start) / perMs);
}

static void logStatsLine(unsigned long long elapsedSec) {
    const __int64 calls = readCounter(&g_calls);
    const __int64 bytes = readCounter(&g_bytes);
    const __int64 ticks = readCounter(&g_ticks);
    const unsigned __int64 perMs = g_tscPerMs ? g_tscPerMs : 1;
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    const __int64 ms = ticks / static_cast<__int64>(perMs);

    struct TopSize {
        unsigned long long size;
        __int64 count;
    };
    TopSize top[kTopSizes] = {};
    size_t n = 0;
    for (size_t i = 0; i < kSizeSlots; i++) {
        const __int64 key = readCounter(&g_sizes[i].key);
        if (!key) continue;
        const __int64 c = readCounter(&g_sizes[i].count);
        if (c <= 0) continue;
        TopSize cand = {static_cast<unsigned long long>(key - 1), c};
        size_t pos = n < kTopSizes ? n : kTopSizes;
        while (pos > 0 && (cand.count > top[pos - 1].count ||
                           (cand.count == top[pos - 1].count && cand.size < top[pos - 1].size)))
            pos--;
        if (pos >= kTopSizes) continue;
        const size_t last = n < kTopSizes ? n : kTopSizes - 1;
        for (size_t j = last; j > pos; j--) top[j] = top[j - 1];
        top[pos] = cand;
        if (n < kTopSizes) n++;
    }

    char list[512];
    list[0] = 0;
    size_t len = 0;
    for (size_t i = 0; i < n; i++) {
        char one[64];
        _snprintf_s(one, sizeof(one), _TRUNCATE, "%s%llu B x%lld", i ? ", " : "", top[i].size, top[i].count);
        appendText(list, sizeof(list), &len, one);
    }
    const __int64 other = readCounter(&g_other);
    if (other > 0) {
        char one[64];
        _snprintf_s(one, sizeof(one), _TRUNCATE, "%sother x%lld", n ? ", " : "", other);
        appendText(list, sizeof(list), &len, one);
    }
    if (!len) appendText(list, sizeof(list), &len, "-");

    const LONG inFlight = InterlockedCompareExchange(&g_inflight, 0, 0);
    char progress[128];
    progress[0] = 0;
    if (inFlight > 0) {
        const LONG inFlightBytes = InterlockedCompareExchange(&g_inflightBytes, 0, 0);
        const LONG inFlightDst = InterlockedCompareExchange(&g_inflightDst, 0, 0);
        _snprintf_s(progress, sizeof(progress), _TRUNCATE, "; in progress: %ld call%s (%ld B at 0x%08lX, %llu ms)",
                    inFlight, inFlight == 1 ? "" : "s", inFlightBytes, static_cast<unsigned long>(inFlightDst),
                    inflightElapsedMs());
    }

    log_info("memset: %llu s, %lld calls, %.1f MB zeroed, %lld ms inside; top: %s%s", elapsedSec, calls, mb, ms,
             list, progress);
}

// Timer thread: wakes 4 times a second so a call that is still inside a fill after 2 s is reported right away
// (checkSlowCall), and writes one 'memset:' statistics line every 10 s while memset was called since the previous
// line, or while a call is still inside a fill (a stuck memset). Started only with the redirect installed; exits
// with the process. `param` is the GetTickCount64() value taken at install.
static DWORD WINAPI statsThread(void* param) {
    const ULONGLONG start = static_cast<ULONGLONG>(reinterpret_cast<ULONG_PTR>(param));
    __int64 lastCalls = 0;
    ULONGLONG nextStatsMs = 10000;
    for (;;) {
        Sleep(250);
        checkSlowCall();
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed < nextStatsMs) continue;
        while (nextStatsMs + 10000 <= elapsed) nextStatsMs += 10000;   // thread was held up: no burst of old lines
        const ULONGLONG statsMs = nextStatsMs;
        nextStatsMs += 10000;
        const __int64 calls = readCounter(&g_calls);
        const LONG inFlight = InterlockedCompareExchange(&g_inflight, 0, 0);
        if (calls == lastCalls && inFlight == 0) continue;
        lastCalls = calls;
        logStatsLine(static_cast<unsigned long long>(statsMs / 1000));
    }
}

void install() {
    char env[8];
    if (GetEnvironmentVariableA("COD2O_MSVCRT_MEMSET", env, sizeof(env)) != 1 ||
        env[0] < '1' || env[0] > '3')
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

    const char variant = env[0];
    void* replacement = variant == '1' ? reinterpret_cast<void*>(&ownMemsetRep)
                      : variant == '2' ? reinterpret_cast<void*>(&ownMemsetWords)
                                       : reinterpret_cast<void*>(&ownMemsetSse2);
    const char* name = variant == '1' ? "rep stos"
                     : variant == '2' ? "4-byte stores"
                                      : "SSE2 16-byte stores";
    calibrateTsc();
    if (!patchEntry(target, replacement)) {
        log_error("memset: redirecting %s to the mod's own memset failed (COD2O_MSVCRT_MEMSET=%c)", where, variant);
        return;
    }
    log_info("memset: redirected %s (was %02X %02X %02X %02X %02X) to the mod's own implementation (%s, "
             "COD2O_MSVCRT_MEMSET=%c)", where, before[0], before[1], before[2], before[3], before[4], name, variant);

    HANDLE thread = CreateThread(NULL, 0, statsThread, reinterpret_cast<LPVOID>(static_cast<ULONG_PTR>(GetTickCount64())), 0, NULL);
    if (thread) CloseHandle(thread);
    else log_error("memset: statistics timer not started (error %lu)", GetLastError());
}

// Fills region (regionSize bytes) with 0x5A, calls fn(region + off, value, len) and checks the returned pointer,
// the guard before and after and every filled byte. Adds the call to *outCalls / *outBytes.
static bool checkFillOne(void* (__cdecl* fn)(void*, int, size_t), unsigned char* region, size_t regionSize,
                         size_t off, size_t len, int value, size_t* outCalls, unsigned long long* outBytes) {
    for (size_t i = 0; i < regionSize; i++) region[i] = 0x5A;
    void* ret = fn(region + off, value, len);
    (*outCalls)++;
    (*outBytes) += len;
    if (ret != region + off) return false;
    const unsigned char want = static_cast<unsigned char>(value);
    for (size_t i = 0; i < off; i++)
        if (region[i] != 0x5A) return false;
    for (size_t i = 0; i < len; i++)
        if (region[off + i] != want) return false;
    for (size_t i = off + len; i < regionSize; i++)
        if (region[i] != 0x5A) return false;
    return true;
}

// Correctness of one fill implementation: every byte value, lengths 0..64 at 13 offsets, odd sizes up to the
// 512-byte buffer, and four big sizes up to 4 MiB + 37 bytes with a guard before and after.
static bool checkFill(void* (__cdecl* fn)(void*, int, size_t), size_t* outCalls, unsigned long long* outBytes) {
    unsigned char buf[512];
    static const int values[] = {0x00, 0xFF, 0xA5, 0x5A, 0x7E, 0x81, 0x01, 0x80};
    static const size_t offsets[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31};
    static const size_t odd[] = {65, 66, 67, 127, 128, 129, 130, 255, 256, 257, 383, 384};
    struct Big {
        size_t off, len;
        int value;
    };
    static const Big big[] = {
        {0, 1u << 20, 0x00},
        {1, (1u << 20) + 33, 0xA5},
        {7, (2u << 20) + 7, 0x5A},
        {15, (4u << 20) + 37, 0x7E},
    };

    size_t calls = 0;
    unsigned long long bytes = 0;
    bool ok = true;

    // All 256 byte values, unaligned destination, odd length.
    for (int v = 0; v < 256 && ok; v++)
        ok = checkFillOne(fn, buf, sizeof(buf), 3, 33, v, &calls, &bytes);

    // Every length 0..64 at 13 offsets, cycling through the extreme byte values.
    for (size_t len = 0; len <= 64 && ok; len++)
        for (size_t k = 0; k < sizeof(offsets) / sizeof(offsets[0]) && ok; k++)
            ok = checkFillOne(fn, buf, sizeof(buf), offsets[k], len, values[(len + k) % 8], &calls, &bytes);

    // Odd sizes up to the size of the stack buffer.
    for (size_t j = 0; j < sizeof(odd) / sizeof(odd[0]) && ok; j++)
        for (size_t k = 0; k < 5 && ok; k++)
            ok = checkFillOne(fn, buf, sizeof(buf), offsets[k], odd[j], values[(j + k) % 8], &calls, &bytes);

    // Big sizes with a guard around the filled range.
    unsigned char* bigBuf =
        static_cast<unsigned char*>(VirtualAlloc(NULL, (4u << 20) + 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!bigBuf) return false;
    for (size_t i = 0; i < sizeof(big) / sizeof(big[0]) && ok; i++)
        ok = checkFillOne(fn, bigBuf, big[i].off + big[i].len + 64, big[i].off, big[i].len, big[i].value, &calls,
                          &bytes);
    VirtualFree(bigBuf, 0, MEM_RELEASE);

    *outCalls = calls;
    *outBytes = bytes;
    return ok;
}

// Self-test (COD2O_SELFTEST, dry run): correctness of the three fill implementations, the counters/size table and
// the resolution of msvcrt!memset. The actual redirect is not written in a dry run; tests\run_background_test.ps1
// runs real games with COD2O_MSVCRT_MEMSET=1, 2 and 3.
void selfTest() {
    calibrateTsc();
    storeCounter(&g_calls, 0);
    storeCounter(&g_bytes, 0);
    storeCounter(&g_ticks, 0);
    storeCounter(&g_other, 0);
    InterlockedExchange(&g_inflight, 0);
    InterlockedExchange(&g_inflightBytes, 0);
    InterlockedExchange(&g_inflightDst, 0);
    storeCounter(&g_inflightStart, 0);
    storeCounter(&g_slowReportedStart, 0);
    for (size_t i = 0; i < kSizeSlots; i++) {
        g_sizes[i].key = 0;
        g_sizes[i].count = 0;
    }

    size_t calls[3] = {};
    unsigned long long bytes[3] = {};
    bool rep = checkFill(&ownMemsetRep, &calls[0], &bytes[0]);
    bool words = checkFill(&ownMemsetWords, &calls[1], &bytes[1]);
    bool sse2 = checkFill(&ownMemsetSse2, &calls[2], &bytes[2]);
    if (rep && words && sse2)
        log_info("self-test: own memset ok (rep stos, 4-byte stores and SSE2 16-byte stores: sizes 0-64 B and odd "
                 "sizes to 384 B, offsets 0-31, all 256 byte values, 4 MB + 37 B)");
    else
        log_error("self-test: own memset FAILED (rep stos %s, 4-byte stores %s, SSE2 16-byte stores %s)",
                  rep ? "ok" : "fail", words ? "ok" : "fail", sse2 ? "ok" : "fail");

    const __int64 gotCalls = readCounter(&g_calls);
    const __int64 gotBytes = readCounter(&g_bytes);
    const __int64 gotOther = readCounter(&g_other);
    const __int64 wantCalls = static_cast<__int64>(calls[0] + calls[1] + calls[2]);
    const __int64 wantBytes = static_cast<__int64>(bytes[0] + bytes[1] + bytes[2]);
    // 33 B: 256 byte values + 13 offsets per fill = 269 x 3 = 807; 4 MiB + 37 B: one per fill = 3.
    const __int64 size33 = sizeCount(33);
    const __int64 size4m = sizeCount((4u << 20) + 37);
    const bool countersOk = gotCalls == wantCalls && gotBytes == wantBytes && gotOther == 0 && size33 == 807 &&
                            size4m == 3 && InterlockedCompareExchange(&g_inflight, 0, 0) == 0;
    if (countersOk)
        log_info("self-test: own memset counters ok (%lld calls, %lld bytes, top 6 sizes, 0 other; 33 B x%lld, "
                 "4194341 B x%lld)", gotCalls, gotBytes, size33, size4m);
    else
        log_error("self-test: own memset counters FAILED (expected %lld calls / %lld bytes / 0 other / 33 B x807 / "
                  "4194341 B x3, got %lld / %lld / %lld / %lld / %lld)", wantCalls, wantBytes, gotCalls, gotBytes,
                  gotOther, size33, size4m);
    logStatsLine(0);   // the periodic 'memset:' line from the self-test fills (elapsed 0 s)
    // A call inside a fill: the slow-call line (after 2 s) and the line with the in-progress suffix (size,
    // destination, elapsed) that a stuck memset prints every 10 s. Artificial 5 s old call at 0x0EA52D00.
    InterlockedExchange(&g_inflight, 1);
    InterlockedExchange(&g_inflightBytes, 4352);
    InterlockedExchange(&g_inflightDst, static_cast<LONG>(0x0EA52D00));
    storeCounter(&g_inflightStart, static_cast<__int64>(__rdtsc() - 5000ull * g_tscPerMs));
    checkSlowCall();
    logStatsLine(0);
    InterlockedExchange(&g_inflight, 0);
    InterlockedExchange(&g_inflightBytes, 0);
    InterlockedExchange(&g_inflightDst, 0);
    storeCounter(&g_inflightStart, 0);
    storeCounter(&g_slowReportedStart, 0);

    HMODULE msvcrt = GetModuleHandleA("msvcrt.dll");
    void* target = msvcrt ? reinterpret_cast<void*>(GetProcAddress(msvcrt, "memset")) : nullptr;
    if (target) {
        char where[MAX_PATH + 32];
        describeAddress(static_cast<DWORD>(reinterpret_cast<uintptr_t>(target)), where, sizeof(where), false);
        log_info("self-test: msvcrt!memset at %s (redirect target for COD2O_MSVCRT_MEMSET=1|2|3)", where);
    } else {
        log_error("self-test: msvcrt!memset not found");
    }
}

}  // namespace mod_msvcrt_memset
