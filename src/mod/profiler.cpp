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
//
// Options, only together with COD2O_PROFILE=1 (without them the profiler behaves exactly as above):
//   COD2O_PROFILE_MS=<1..1000>  sample interval in ms instead of 20 (the log lines stay per 10 s).
//   COD2O_PROFILE_DUMP=1        also write every sample to <home>\profile\profile-<tag>.csv for an offline,
//                               function-level analysis (tag = COD2O_BENCH_TAG, else the local start time). Log:
//                               "profile dump: writing every sample to <file> (interval <n> ms, ...)" once and
//                               "profile dump: <n> samples written (<file>)" per 10 s window. Text lines:
//     # <comment>                                header (version, interval, start time, main thread, stack range)
//     m,<base hex>,<size hex>,<module>           a loaded module; the whole list again whenever it changes
//     f,<t_ms>,<x87 control word hex>,<mxcsr hex> the main thread's FPU control words (first sample, then on change)
//     s,<t_ms>,<state>,<eip hex>[,<ret hex>]...  one sample: ms since the sampler started, client connection state
//                                                (0x00609FE0; 8 = in game), eip, then up to 12 stack values that look
//                                                like return addresses (inside a loaded module and right after a call
//                                                instruction), innermost first. Heuristic: a stale value from an
//                                                earlier call can show up as well; the analysis filters those.
//   The main thread is only suspended for the register read and one copy of up to 2 KB of its stack (no API calls,
//   no locks); all module and call-site checks run after it was resumed.
#include "profiler.h"

#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/address.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"

namespace mod_profiler {

static const DWORD kDefaultSampleMs = 20;
static const DWORD kWindowMs = 10000;
static const size_t kTop = 8;
static const size_t kStackDwords = 10;
static const size_t kDumpStackDwords = 512;   // 2 KB of stack scanned for return addresses per sample
static const size_t kDumpReturns = 12;        // return addresses kept per sample

typedef std::unordered_map<DWORD, uint32_t> AddressCounts;
typedef std::unordered_map<std::string, uint32_t> ModuleCounts;

// The main thread's registers and the dwords at esp at one sample.
struct ContextSample {
    DWORD eax, ebx, ecx, edx, esi, edi, ebp, esp;
    DWORD stack[kStackDwords];
    size_t stackCount;   // dwords actually read
};
typedef std::unordered_map<DWORD, ContextSample> ContextSamples;

struct SamplerParams {
    HANDLE mainThread;
    DWORD sampleMs;
    bool dump;
    DWORD stackBase;   // top of the main thread's stack (NT_TIB.StackBase), for the dump's stack copy
    DWORD stackLimit;
};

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

// ---------------------------------------------------------------- COD2O_PROFILE_DUMP=1

struct ModuleRange {
    DWORD base, end;
    std::string name;
};

// Loaded modules, sorted by base. Read with K32EnumProcessModules (no loader lock), only while the main thread runs.
class ModuleMap {
public:
    bool refresh() {
        typedef BOOL(WINAPI * EnumFn)(HANDLE, HMODULE*, DWORD, LPDWORD);
        typedef BOOL(WINAPI * InfoFn)(HANDLE, HMODULE, void*, DWORD);
        typedef DWORD(WINAPI * NameFn)(HANDLE, HMODULE, LPSTR, DWORD);
        static EnumFn enumMods = NULL;
        static InfoFn modInfo = NULL;
        static NameFn modName = NULL;
        if (!enumMods) {
            HMODULE k = GetModuleHandleA("kernel32.dll");
            enumMods = (EnumFn)GetProcAddress(k, "K32EnumProcessModules");
            modInfo = (InfoFn)GetProcAddress(k, "K32GetModuleInformation");
            modName = (NameFn)GetProcAddress(k, "K32GetModuleBaseNameA");
            if (!enumMods || !modInfo || !modName) return false;
        }
        HMODULE mods[512];
        DWORD need = 0;
        if (!enumMods(GetCurrentProcess(), mods, sizeof(mods), &need)) return false;
        size_t n = std::min<size_t>(need / sizeof(HMODULE), 512);
        std::vector<ModuleRange> list;
        list.reserve(n);
        for (size_t i = 0; i < n; i++) {
            struct { LPVOID base; DWORD size; LPVOID entry; } info;   // MODULEINFO
            char name[MAX_PATH] = "";
            if (!modInfo(GetCurrentProcess(), mods[i], &info, sizeof(info))) continue;
            modName(GetCurrentProcess(), mods[i], name, sizeof(name));
            ModuleRange r;
            r.base = (DWORD)(uintptr_t)info.base;
            r.end = r.base + info.size;
            r.name = name[0] ? name : "?";
            for (char& c : r.name)
                if (c == ',' || c == '\r' || c == '\n') c = '_';
            list.push_back(r);
        }
        std::sort(list.begin(), list.end(), [](const ModuleRange& a, const ModuleRange& b) { return a.base < b.base; });
        bool changed = list.size() != m_list.size();
        for (size_t i = 0; !changed && i < list.size(); i++)
            changed = list[i].base != m_list[i].base || list[i].end != m_list[i].end || list[i].name != m_list[i].name;
        m_list.swap(list);
        return changed;
    }
    const ModuleRange* find(DWORD a) const {
        auto it = std::upper_bound(m_list.begin(), m_list.end(), a,
                                   [](DWORD v, const ModuleRange& r) { return v < r.base; });
        if (it == m_list.begin()) return NULL;
        --it;
        return a < it->end ? &*it : NULL;
    }
    void write(std::string& out) const {
        char line[MAX_PATH + 48];
        for (const ModuleRange& r : m_list) {
            _snprintf_s(line, sizeof(line), _TRUNCATE, "m,%08lX,%08lX,%s\n", r.base, r.end - r.base, r.name.c_str());
            out += line;
        }
    }

private:
    std::vector<ModuleRange> m_list;
};

// The main thread's stack from esp up to its top, at most `cap` dwords. Plain copy, no API call: runs while the
// main thread is suspended (it may hold any lock).
static size_t copyStack(DWORD esp, const SamplerParams& p, DWORD* out, size_t cap) {
    if (esp < p.stackLimit || esp >= p.stackBase) return 0;
    size_t n = (p.stackBase - esp) / sizeof(DWORD);
    if (n > cap) n = cap;
    __try {
        memcpy(out, (const void*)(uintptr_t)esp, n * sizeof(DWORD));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return n;
}

// True when the bytes right before `v` (inside module [base, end)) are a call instruction: call rel32, call reg,
// call [reg], call [reg+disp8/disp32], call [sib(+disp)], call [abs32]. Runs after the main thread was resumed.
static bool afterCall(DWORD v, DWORD base, DWORD end) {
    if (v < base + 0x1000 + 8 || v >= end) return false;
    const BYTE* p = (const BYTE*)(uintptr_t)v;
    __try {
        if (p[-5] == 0xE8) return true;
        BYTE m;
        if (p[-2] == 0xFF) {   // FF /2 with mod 11 (call reg) or mod 00 (call [reg], not SIB/disp32)
            m = p[-1];
            if ((m & 0xF8) == 0xD0) return true;
            if ((m & 0xF8) == 0x10 && (m & 7) != 4 && (m & 7) != 5) return true;
        }
        if (p[-3] == 0xFF) {   // call [reg+disp8] / call [sib]
            m = p[-2];
            if ((m & 0xF8) == 0x50 && (m & 7) != 4) return true;
            if (m == 0x14) return true;
        }
        if (p[-4] == 0xFF && p[-3] == 0x54) return true;   // call [sib+disp8]
        if (p[-6] == 0xFF) {   // call [abs32] / call [reg+disp32]
            m = p[-5];
            if (m == 0x15 || ((m & 0xF8) == 0x90 && (m & 7) != 4)) return true;
        }
        if (p[-7] == 0xFF && (p[-6] == 0x94 || p[-6] == 0x14)) return true;   // call [sib+disp32]
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return false;
}

class Dump {
public:
    bool open(const SamplerParams& p) {
        char dir[MAX_PATH], tagEnv[64] = "", tag[64] = "";
        if (!paths::home()[0]) return false;
        _snprintf_s(dir, sizeof(dir), _TRUNCATE, "%s\\profile", paths::home());
        CreateDirectoryA(dir, NULL);
        DWORD n = GetEnvironmentVariableA("COD2O_BENCH_TAG", tagEnv, sizeof(tagEnv));
        size_t t = 0;
        for (DWORD i = 0; n < sizeof(tagEnv) && i < n && t < 48; i++) {
            char c = tagEnv[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                c == '.')
                tag[t++] = c;
        }
        tag[t] = 0;
        SYSTEMTIME st;
        GetLocalTime(&st);
        if (!tag[0])
            _snprintf_s(tag, sizeof(tag), _TRUNCATE, "%04d%02d%02d-%02d%02d%02d", st.wYear, st.wMonth, st.wDay,
                        st.wHour, st.wMinute, st.wSecond);
        _snprintf_s(m_path, sizeof(m_path), _TRUNCATE, "%s\\profile-%s.csv", dir, tag);
        m_file = CreateFileA(m_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (m_file == INVALID_HANDLE_VALUE) {
            log_error("profile dump: cannot create %s (error %lu)", m_path, GetLastError());
            return false;
        }
        char head[512];
        _snprintf_s(head, sizeof(head), _TRUNCATE,
                    "# cod2o-profile-dump 1\n# mod %s, interval %lu ms, main thread %lu, stack 0x%08lX-0x%08lX\n"
                    "# start %04d-%02d-%02d %02d:%02d:%02d.%03d local = t_ms 0\n"
                    "# m,base,size,module | f,t_ms,x87cw,mxcsr | s,t_ms,state,eip,ret...\n",
                    COD2O_VERSION, p.sampleMs, GetThreadId(p.mainThread), p.stackLimit, p.stackBase, st.wYear,
                    st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        m_buf = head;
        QueryPerformanceFrequency(&m_freq);
        QueryPerformanceCounter(&m_start);
        m_modules.refresh();
        m_modules.write(m_buf);
        m_lastRefresh = GetTickCount();
        log_info("profile dump: writing every sample to %s (interval %lu ms, up to %u return addresses per sample)",
                 m_path, p.sampleMs, (unsigned)kDumpReturns);
        return true;
    }

    // After ResumeThread: one sample line (and module / FPU lines when they changed).
    void add(const CONTEXT& c, const DWORD* stack, size_t count) {
        if (m_file == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        unsigned long ms = (unsigned long)((now.QuadPart - m_start.QuadPart) * 1000 / m_freq.QuadPart);
        // a module we do not know yet (the renderer DLL, a sound provider): refresh, at most once a second
        if (!m_modules.find(c.Eip) && GetTickCount() - m_lastRefresh > 1000) refreshModules();
        char line[64 + kDumpReturns * 10];
        if ((c.ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
            DWORD cw = c.FloatSave.ControlWord & 0xFFFF;
            DWORD mxcsr = 0;
            if ((c.ContextFlags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS)
                memcpy(&mxcsr, c.ExtendedRegisters + 24, sizeof(mxcsr));   // FXSAVE layout: MXCSR at +24
            if (!m_haveFpu || cw != m_cw || mxcsr != m_mxcsr) {
                _snprintf_s(line, sizeof(line), _TRUNCATE, "f,%lu,%04lX,%08lX\n", ms, cw, mxcsr);
                m_buf += line;
                m_haveFpu = true;
                m_cw = cw;
                m_mxcsr = mxcsr;
            }
        }
        int state = *(volatile int*)cod2::VAR_CLIENT_STATE;
        int len = _snprintf_s(line, sizeof(line), _TRUNCATE, "s,%lu,%d,%lX", ms, state, c.Eip);
        size_t rets = 0;
        for (size_t i = 0; i < count && rets < kDumpReturns && len > 0; i++) {
            DWORD v = stack[i];
            const ModuleRange* r = m_modules.find(v);
            if (!r || !afterCall(v, r->base, r->end)) continue;
            int add = _snprintf_s(line + len, sizeof(line) - len, _TRUNCATE, ",%lX", v);
            if (add < 0) break;
            len += add;
            rets++;
        }
        m_buf += line;
        m_buf += '\n';
        m_samples++;
        // written about once a second, so a game that quits (COD2O_BENCH_QUIT) or crashes loses at most ~1 s
        if (m_buf.size() > 256 * 1024 || GetTickCount() - m_lastFlush >= 1000) flush();
    }

    // Once per log window: refresh the module list, write the buffer, one log line.
    void window() {
        if (m_file == INVALID_HANDLE_VALUE) return;
        refreshModules();
        flush();
        log_info("profile dump: %lu samples written (%s)", m_samples, m_path);
    }

private:
    void refreshModules() {
        m_lastRefresh = GetTickCount();
        if (m_modules.refresh()) m_modules.write(m_buf);
    }
    void flush() {
        DWORD written = 0;
        if (!m_buf.empty()) WriteFile(m_file, m_buf.data(), (DWORD)m_buf.size(), &written, NULL);
        m_buf.clear();
        m_lastFlush = GetTickCount();
    }

    HANDLE m_file = INVALID_HANDLE_VALUE;
    char m_path[MAX_PATH] = "";
    std::string m_buf;
    ModuleMap m_modules;
    LARGE_INTEGER m_freq = {}, m_start = {};
    DWORD m_lastRefresh = 0, m_lastFlush = 0;
    unsigned long m_samples = 0;
    bool m_haveFpu = false;
    DWORD m_cw = 0, m_mxcsr = 0;
};

// All profiler state lives on this thread's stack; no other thread touches it.
static DWORD WINAPI sampler(void* param) {
    SamplerParams p = *(SamplerParams*)param;
    delete (SamplerParams*)param;
    HANDLE mainThread = p.mainThread;
    AddressCounts window, total;
    ModuleCounts totalModules;
    ContextSamples contexts;   // per address of this window: its first sample
    uint32_t windowSamples = 0, totalSamples = 0;
    Dump dump;
    std::vector<DWORD> dumpStack;
    if (p.dump) {
        if (dump.open(p)) dumpStack.resize(kDumpStackDwords);
        else p.dump = false;
    }
    const DWORD start = GetTickCount();
    DWORD windowStart = start;
    for (;;) {
        Sleep(p.sampleMs);
        // Between suspend and resume only the register and stack read: the main thread may hold any lock (heap, loader, log).
        CONTEXT c;
        c.ContextFlags = p.dump ? (CONTEXT_FULL | CONTEXT_FLOATING_POINT | CONTEXT_EXTENDED_REGISTERS) : CONTEXT_FULL;
        BOOL got = FALSE;
        DWORD stack[kStackDwords] = {};
        SIZE_T stackBytes = 0;
        size_t dumpCount = 0;
        if (SuspendThread(mainThread) != (DWORD)-1) {
            got = GetThreadContext(mainThread, &c);
            if (got) {
                ReadProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)c.Esp, stack, sizeof(stack), &stackBytes);
                if (p.dump) dumpCount = copyStack(c.Esp, p, dumpStack.data(), dumpStack.size());
            }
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
            if (p.dump) dump.add(c, dumpStack.data(), dumpCount);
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
        if (p.dump) dump.window();
        window.clear();
        contexts.clear();
        windowSamples = 0;
        windowStart = now;
    }
}

// "1".."1000" -> ms; not set -> 0; anything else -> 0 and a log line.
static DWORD envMs(const char* name) {
    char v[16];
    DWORD n = GetEnvironmentVariableA(name, v, sizeof(v));
    if (!n) return 0;
    char* end = NULL;
    long ms = n < sizeof(v) ? strtol(v, &end, 10) : 0;
    if (n >= sizeof(v) || end == v || *end || ms < 1 || ms > 1000) {
        log_info("profile: %s ignored (1..1000 ms), sampling every %lu ms", name, kDefaultSampleMs);
        return 0;
    }
    return (DWORD)ms;
}

void install() {
    char env[8];
    if (GetEnvironmentVariableA("COD2O_PROFILE", env, sizeof(env)) != 1 || env[0] != '1') return;
    if (patch::dryRun()) return;   // self-test: runs inside DllMain and exits
    DWORD tid = GetCurrentThreadId();
    HANDLE mainThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    SamplerParams* p = new SamplerParams();
    p->mainThread = mainThread;
    p->sampleMs = kDefaultSampleMs;
    DWORD ms = envMs("COD2O_PROFILE_MS");
    if (ms) p->sampleMs = ms;
    char dumpEnv[8];
    p->dump = GetEnvironmentVariableA("COD2O_PROFILE_DUMP", dumpEnv, sizeof(dumpEnv)) == 1 && dumpEnv[0] == '1';
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();   // this is the main thread
    p->stackBase = (DWORD)(uintptr_t)tib->StackBase;
    p->stackLimit = (DWORD)(uintptr_t)tib->StackLimit;
    // StackLimit is the lowest committed page right now; the stack grows below it later, so allow the whole reserve.
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(tib->StackLimit, &mbi, sizeof(mbi))) p->stackLimit = (DWORD)(uintptr_t)mbi.AllocationBase;
    HANDLE thread = mainThread ? CreateThread(NULL, 0, sampler, p, 0, NULL) : NULL;
    if (!thread) {
        log_error("profile: sampler not started (error %lu)", GetLastError());
        if (mainThread) CloseHandle(mainThread);
        delete p;
        return;
    }
    CloseHandle(thread);
    if (ms) log_info("profile: sampler started, main thread tid %lu (interval %lu ms, COD2O_PROFILE_MS)", tid, ms);
    else log_info("profile: sampler started, main thread tid %lu", tid);
}

}  // namespace mod_profiler
