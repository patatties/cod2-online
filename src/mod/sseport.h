#pragma once
// Shared helpers for the SSE ports of CoD2's x87 float code (Mac / Rosetta 2 main-thread speed-up):
// ssecull.cpp (renderer culling tests, docs/FIXES.md fix 38) and ssefx.cpp (FX curves and transforms, fix 39).
// The on/off rule, environment flags, the verify log timer and the self-tests' random numbers live here so both
// modules behave the same way.
#include <windows.h>
#include <stdint.h>

namespace sseport {

inline bool isWine() { return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != NULL; }

// Environment flag: 1 on, 0 off, -1 not set (or not a single 0/1 character).
inline int envFlag(const char* name) {
    char v[8];
    DWORD n = GetEnvironmentVariableA(name, v, sizeof(v));
    if (n != 1) return -1;
    return v[0] == '1' ? 1 : v[0] == '0' ? 0 : -1;
}

// The on/off rule of every SSE port (pure, self-tested): env 1 -> on, 0 -> off, unset -> on under Wine only; the
// verify mode forces it on.
inline bool decide(int env, bool wine, bool verify) { return verify || env == 1 || (env != 0 && wine); }

// Verify log cadence: true at most once per 10 s for the given timestamp.
inline bool every10s(DWORD& last) {
    DWORD now = GetTickCount();
    if (now - last < 10000) return false;
    last = now;
    return true;
}

// Self-test random numbers (LCG; deterministic, so a failing case number can be reproduced).
struct Rng {
    uint32_t s;
    uint32_t next() {
        s = s * 1664525u + 1013904223u;
        return s >> 8;
    }
    float unit() { return (float)next() / 16777216.0f; }   // [0, 1)
    int range(int lo, int hi) { return lo + (int)(next() % (uint32_t)(hi - lo + 1)); }
};

// A random value for the self-tests: mostly uniform in [-scale, scale), sometimes 0, -0, a small integer or a
// multiple of 0.5 (exact cases).
inline float pickValue(Rng& r, float scale) {
    switch (r.range(0, 19)) {
    case 0: return 0.0f;
    case 1: return -0.0f;
    case 2: return (float)r.range(-64, 64);
    case 3: return (float)r.range(-4, 4) * 0.5f;
    default: return (r.unit() * 2.0f - 1.0f) * scale;
    }
}

}  // namespace sseport
