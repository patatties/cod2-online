// Main-thread sampling profiler (FIXES #29): shows in cod2online.log where the main thread spends its time, from
// WinMain on. Made for the slow loading under Wine on a Mac; works on Windows too.
//
// Enable: environment variable COD2O_PROFILE=1. Anything else: no thread, no overhead, no log lines.
//
// A sampler thread reads the main thread's instruction pointer every 20 ms and logs every 10 s:
//   profile: 10 s, <N> samples: <module>+0x<RVA> x<count> (<pct>%), ...           top 8 addresses of these 10 s
//   profile total: <S> s, <N> samples: <module>+0x<RVA> x<count> (<pct>%), ...    top 8 since the start
//   profile modules: 10 s: <module> <pct>%, ...; total: <module> <pct>%, ...      all addresses added up per module
//
// It is a flat profile: only the current address, no callers. In a 32-bit process on 64-bit Windows/Wine a thread that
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

typedef std::unordered_map<DWORD, uint32_t> AddressCounts;
typedef std::unordered_map<std::string, uint32_t> ModuleCounts;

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

// All profiler state lives on this thread's stack; no other thread touches it.
static DWORD WINAPI sampler(void* param) {
    HANDLE mainThread = (HANDLE)param;
    AddressCounts window, total;
    ModuleCounts totalModules;
    uint32_t windowSamples = 0, totalSamples = 0;
    const DWORD start = GetTickCount();
    DWORD windowStart = start;
    for (;;) {
        Sleep(kSampleMs);
        // Between suspend and resume only the register read: the main thread may hold any lock (heap, loader, log).
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        BOOL got = FALSE;
        if (SuspendThread(mainThread) != (DWORD)-1) {
            got = GetThreadContext(mainThread, &c);
            ResumeThread(mainThread);
        }
        if (got) {
            window[c.Eip]++;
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
        window.clear();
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
