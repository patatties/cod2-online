#include "patch.h"

#include <windows.h>
#include <string.h>

#include "log.h"

namespace patch {

static int g_failures = 0;
static int g_count = 0;
static bool g_dry = false;

int failures() { return g_failures; }
int count() { return g_count; }
void setDryRun(bool dry) { g_dry = dry; }
bool dryRun() { return g_dry; }

bool write(uintptr_t addr, const void* data, size_t len) {
    g_count++;
    if (g_dry) return true;
    DWORD old;
    if (!VirtualProtect((void*)addr, len, PAGE_EXECUTE_READWRITE, &old))
        return false;
    memcpy((void*)addr, data, len);
    VirtualProtect((void*)addr, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, len);
    return true;
}

bool matches(uintptr_t addr, const void* expected, size_t len) {
    __try {
        return memcmp((const void*)addr, expected, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool fail(const char* name, uintptr_t addr, const char* why) {
    g_failures++;
    log_error("patch '%s' at 0x%08X skipped: %s", name, (unsigned)addr, why);
    return false;
}

bool bytes(const char* name, uintptr_t addr, const void* expected, const void* replacement, size_t len) {
    if (matches(addr, replacement, len)) { g_count++; return true; }  // already applied
    if (!matches(addr, expected, len)) return fail(name, addr, "unexpected original bytes");
    if (!write(addr, replacement, len)) return fail(name, addr, "VirtualProtect failed");
    return true;
}

bool nop(const char* name, uintptr_t addr, const void* expected, size_t len) {
    uint8_t buf[64];
    if (len > sizeof(buf)) return fail(name, addr, "nop too long");
    memset(buf, 0x90, len);
    return bytes(name, addr, expected, buf, len);
}

uintptr_t relTarget(uintptr_t site) {
    uint8_t op = *(const uint8_t*)site;
    if (op != 0xE8 && op != 0xE9) return 0;
    int32_t rel = *(const int32_t*)(site + 1);
    return site + 5 + rel;
}

bool call(const char* name, uintptr_t site, const void* target, uintptr_t expectedTarget, uintptr_t* original) {
    if (*(const uint8_t*)site != 0xE8) return fail(name, site, "no call instruction");
    uintptr_t current = relTarget(site);
    if (current == (uintptr_t)target) {  // already applied
        g_count++;
        if (original) *original = expectedTarget;
        return true;
    }
    if (expectedTarget && current != expectedTarget) return fail(name, site, "unexpected call target");
    if (original) *original = current;
    uint8_t buf[5];
    buf[0] = 0xE8;
    int32_t rel = (int32_t)((uintptr_t)target - (site + 5));
    memcpy(buf + 1, &rel, 4);
    if (!write(site, buf, 5)) return fail(name, site, "VirtualProtect failed");
    return true;
}

bool jmp(const char* name, uintptr_t addr, const void* expected5, const void* target) {
    uint8_t buf[5];
    buf[0] = 0xE9;
    int32_t rel = (int32_t)((uintptr_t)target - (addr + 5));
    memcpy(buf + 1, &rel, 4);
    return bytes(name, addr, expected5, buf, 5);
}

bool u32(const char* name, uintptr_t addr, uint32_t expected, uint32_t value) {
    return bytes(name, addr, &expected, &value, 4);
}

}  // namespace patch
