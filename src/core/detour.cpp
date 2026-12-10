#include "detour.h"

#include <windows.h>
#include <string.h>

#include "log.h"
#include "patch.h"

namespace detour {

bool install(const char* name, uintptr_t target, const void* hook, const void* stolen, size_t stolenLen,
             void** trampoline) {
    if (stolenLen < 5 || stolenLen > 32) {
        log_error("detour '%s': stolen length %u invalid", name, (unsigned)stolenLen);
        return false;
    }
    if (!patch::matches(target, stolen, stolenLen)) {
        log_error("detour '%s' at 0x%08X skipped: unexpected prologue", name, (unsigned)target);
        return false;
    }

    // Trampoline: stolen bytes + jmp back to target+stolenLen.
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        log_error("detour '%s': VirtualAlloc failed", name);
        return false;
    }
    memcpy(tramp, stolen, stolenLen);
    tramp[stolenLen] = 0xE9;
    int32_t back = (int32_t)((target + stolenLen) - ((uintptr_t)tramp + stolenLen + 5));
    memcpy(tramp + stolenLen + 1, &back, 4);
    FlushInstructionCache(GetCurrentProcess(), tramp, 64);
    if (trampoline) *trampoline = tramp;

    // Entry: jmp hook, rest of the stolen bytes become int3 (never executed).
    uint8_t entry[32];
    memset(entry, 0xCC, sizeof(entry));
    entry[0] = 0xE9;
    int32_t rel = (int32_t)((uintptr_t)hook - (target + 5));
    memcpy(entry + 1, &rel, 4);
    if (!patch::write(target, entry, stolenLen)) {
        log_error("detour '%s': write failed", name);
        return false;
    }
    return true;
}

}  // namespace detour
