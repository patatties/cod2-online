// Main-thread sampling profiler (FIXES #29): shows in cod2online.log where the main thread spends its time, from
// WinMain on. Made for the slow loading under Wine on a Mac; works on Windows too.
//
// Enable: environment variable COD2O_PROFILE=1. Anything else: no thread, no overhead, no log lines.
//
// A sampler thread reads the main thread's registers and the top of its stack every 20 ms and logs every 10 s:
//   profile: 10 s, <N> samples: <module>+0x<RVA> x<count> (<pct>%), ...           top 8 addresses of these 10 s
//   profile total: <S> s, <N> samples: <module>+0x<RVA> x<count> (<pct>%), ...    top 8 since the start
//   profile modules: 10 s: <module> <pct>%, ...; total: <module> <pct>%, ...      all addresses added up per module
//   profile top ctx: eip=<module>+0x<RVA> eax=0x<8 hex> ebx= ecx= edx= esi= edi= ebp= esp=; stack: 0x<8 hex> (<module>+0x<RVA>), ...
// The last line is about the hottest address of these 10 s (the first one on the "profile:" line; no line without
// samples): the registers and the 10 dwords at esp from the first sample that hit it in this window. One sample, not
// an average. A stack value inside a module gets its module and offset; it may be a return address (a hint to the
// caller) or just data. "stack: -" when the stack could not be read.
//
// Apart from that line it is a flat profile: only the current address, no callers. In a 32-bit process on 64-bit Windows/Wine a thread that
// is inside a system call (waiting, file I/O, 64-bit driver code) shows the 32-bit address the call was made from,
// normally in ntdll.dll. Code outside any module (JIT, thunks) is logged as a bare 0x address, module "?".
#include "profiler.h"

#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/address.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace mod_profiler {

static const DWORD kSampleMs = 20;
static const DWORD kWindowMs = 10000;
static const size_t kTop = 8;
static const size_t kStackDwords = 10;

typedef std::unordered_map<DWORD, uint32_t> AddressCounts;
typedef std::unordered_map<std::string, uint32_t> ModuleCounts;

// The main thread's registers and the dwords at esp at one sample.
struct ContextSample {
    DWORD eax, ebx, ecx, edx, esi, edi, ebp, esp;
    DWORD stack[kStackDwords];
    size_t stackCount;   // dwords actually read
};
typedef std::unordered_map<DWORD, ContextSample> ContextSamples;

static double percent(uint32_t count, uint32_t samples) { return samples ? 100.0 * count / samples : 0.0; }

// The kTop highest counts, highest first (equal counts: by key, so the output is stable).
template <class Map>
static std::vector<std::pair<typename Map::key_type, uint32_t>> top(const Map& counts) {
    typedef std::pair<typename Map::key_type, uint32_t> Entry;
    std::vector<Entry> v(counts.begin(), counts.end());
    size_t n = v.size() < kTop ? v.size() : kTop;
    std::partial_sort(v.begin(), v.begin() + n, v.end(), [](const Entry& a, const Entry& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    v.resize(n);
    return v;
}

static std::string addressList(const AddressCounts& counts, uint32_t samples) {
    std::string out;
    for (const auto& e : top(counts)) {
        char where[MAX_PATH + 32], one[MAX_PATH + 80];
        describeAddress(e.first, where, sizeof(where), false);
        _snprintf_s(one, sizeof(one), _TRUNCATE, "%s%s x%u (%.1f%%)", out.empty() ? "" : ", ", where, e.second,
                    percent(e.second, samples));
        out += one;
    }
    return out.empty() ? "-" : out;
}

static std::string moduleList(const ModuleCounts& counts, uint32_t samples) {
    std::string out;
    for (const auto& e : top(counts)) {
        char one[MAX_PATH + 32];
        _snprintf_s(one, sizeof(one), _TRUNCATE, "%s%s %.1f%%", out.empty() ? "" : ", ", e.first.c_str(),
                    percent(e.second, samples));
        out += one;
    }
    return out.empty() ? "-" : out;
}

static std::string moduleOf(DWORD eip) {
    char where[MAX_PATH + 32];
    describeAddress(eip, where, sizeof(where), false);
    char* plus = strrchr(where, '+');
    if (!plus) return "?";
    *plus = 0;
    return where;
}

static void logContext(DWORD eip, const ContextSample& s) {
    char where[MAX_PATH + 32];
    std::string stack;
    for (size_t i = 0; i < s.stackCount; i++) {
        char one[MAX_PATH + 64];
        describeAddress(s.stack[i], where, sizeof(where), false);
        bool inModule = strrchr(where, '+') != NULL;
        _snprintf_s(one, sizeof(one), _TRUNCATE, inModule ? "%s0x%08lX (%s)" : "%s0x%08lX", i ? ", " : "", s.stack[i],
                    where);
        stack += one;
    }
    describeAddress(eip, where, sizeof(where), false);
    log_info("profile top ctx: eip=%s eax=0x%08lX ebx=0x%08lX ecx=0x%08lX edx=0x%08lX esi=0x%08lX edi=0x%08lX "
             "ebp=0x%08lX esp=0x%08lX; stack: %s", where, s.eax, s.ebx, s.ecx, s.edx, s.esi, s.edi, s.ebp, s.esp,
             stack.empty() ? "-" : stack.c_str());
}

// All profiler state lives on this thread's stack; no other thread touches it.
static DWORD WINAPI sampler(void* param) {
    HANDLE mainThread = (HANDLE)param;
    AddressCounts window, total;
    ModuleCounts totalModules;
    ContextSamples contexts;   // per address of this window: its first sample
    uint32_t windowSamples = 0, totalSamples = 0;
    const DWORD start = GetTickCount();
    DWORD windowStart = start;
    for (;;) {
        Sleep(kSampleMs);
        // Between suspend and resume only the register and stack read: the main thread may hold any lock (heap, loader, log).
        CONTEXT c;
        c.ContextFlags = CONTEXT_FULL;
        BOOL got = FALSE;
        DWORD stack[kStackDwords] = {};
        SIZE_T stackBytes = 0;
        if (SuspendThread(mainThread) != (DWORD)-1) {
            got = GetThreadContext(mainThread, &c);
            if (got)
                ReadProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)c.Esp, stack, sizeof(stack), &stackBytes);
            ResumeThread(mainThread);
        }
        if (got) {
            if (++window[c.Eip] == 1) {
                ContextSample s = {c.Eax, c.Ebx, c.Ecx, c.Edx, c.Esi, c.Edi, c.Ebp, c.Esp};
                memcpy(s.stack, stack, sizeof(stack));
                s.stackCount = stackBytes / sizeof(DWORD);
                contexts[c.Eip] = s;
            }
            windowSamples++;
        }

        DWORD now = GetTickCount();
        if (now - windowStart < kWindowMs) continue;
        ModuleCounts windowModules;
        for (const auto& e : window) {
            std::string module = moduleOf(e.first);
            windowModules[module] += e.second;
            totalModules[module] += e.second;
            total[e.first] += e.second;
        }
        totalSamples += windowSamples;
        DWORD secs = (now - windowStart + 500) / 1000;
        log_info("profile: %lu s, %u samples: %s", secs, windowSamples, addressList(window, windowSamples).c_str());
        log_info("profile total: %lu s, %u samples: %s", (now - start + 500) / 1000, totalSamples,
                 addressList(total, totalSamples).c_str());
        log_info("profile modules: %lu s: %s; total: %s", secs, moduleList(windowModules, windowSamples).c_str(),
                 moduleList(totalModules, totalSamples).c_str());
        if (!window.empty()) {
            DWORD hottest = top(window)[0].first;
            logContext(hottest, contexts[hottest]);
        }
        window.clear();
        contexts.clear();
        windowSamples = 0;
        windowStart = now;
    }
}

void install() {
    char env[8];
    if (GetEnvironmentVariableA("COD2O_PROFILE", env, sizeof(env)) != 1 || env[0] != '1') return;
    if (patch::dryRun()) return;   // self-test: runs inside DllMain and exits
    DWORD tid = GetCurrentThreadId();
    HANDLE mainThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    HANDLE thread = mainThread ? CreateThread(NULL, 0, sampler, mainThread, 0, NULL) : NULL;
    if (!thread) {
        log_error("profile: sampler not started (error %lu)", GetLastError());
        if (mainThread) CloseHandle(mainThread);
        return;
    }
    CloseHandle(thread);
    log_info("profile: sampler started, main thread tid %lu", tid);
}

}  // namespace mod_profiler
