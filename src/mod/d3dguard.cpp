#include "d3dguard.h"

#include <windows.h>
#include <string.h>

#include "../core/log.h"

namespace d3dguard {

static int filter(const EXCEPTION_RECORD* rec, DWORD* code, void** addr) {
    // Debugger events and a used-up stack are not ours to swallow.
    if (rec->ExceptionCode == EXCEPTION_BREAKPOINT || rec->ExceptionCode == EXCEPTION_SINGLE_STEP ||
        rec->ExceptionCode == EXCEPTION_STACK_OVERFLOW)
        return EXCEPTION_CONTINUE_SEARCH;
    *code = rec->ExceptionCode;
    *addr = rec->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}

static void logException(const char* step, DWORD code, void* addr) {
    char path[MAX_PATH] = "?";
    HMODULE owner = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &owner))
        GetModuleFileNameA(owner, path, sizeof(path));
    const char* base = strrchr(path, '\\');
    log_error("d3d: exception 0x%08X in %s at %p (%s+0x%X)", (unsigned)code, step, addr, base ? base + 1 : path,
              (unsigned)((uintptr_t)addr - (uintptr_t)owner));
}

bool run(const char* step, void (*fn)(void*), void* ctx) {
    DWORD code = 0;
    void* addr = NULL;
    __try {
        fn(ctx);
        return true;
    } __except (filter(GetExceptionInformation()->ExceptionRecord, &code, &addr)) {
        logException(step, code, addr);
        return false;
    }
}

void selfTest() {
    bool completed = step("self-test (deliberate)", [] {
        volatile int* volatile bad = NULL;
        *bad = 1;
    });
    if (completed)
        log_error("self-test: d3d exception guard did not catch");
    else
        log_info("self-test: d3d exception guard ok");
}

}  // namespace d3dguard
