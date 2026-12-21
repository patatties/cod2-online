#pragma once
// Code address -> "module.dll+0xRVA" for the log (watchdog in mod/connlog.cpp, mod/profiler.cpp).
// Takes the loader lock: never call it while another thread is suspended.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Writes "module.dll+0xRVA", or "0xADDRESS" when the address is in no module. withAbsolute appends " (0xADDRESS)"
// to the module form.
inline void describeAddress(DWORD eip, char* out, size_t cap, bool withAbsolute = true) {
    HMODULE mod = NULL;
    char path[MAX_PATH] = "";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)eip, &mod) && mod) {
        GetModuleFileNameA(mod, path, MAX_PATH);
        const char* base = strrchr(path, '\\');
        base = base ? base + 1 : path;
        DWORD rva = eip - (DWORD)(uintptr_t)mod;
        if (withAbsolute) _snprintf_s(out, cap, _TRUNCATE, "%s+0x%lX (0x%08lX)", base, rva, eip);
        else _snprintf_s(out, cap, _TRUNCATE, "%s+0x%lX", base, rva);
    } else {
        _snprintf_s(out, cap, _TRUNCATE, "0x%08lX", eip);
    }
}
