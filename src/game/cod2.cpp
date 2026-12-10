#include "cod2.h"

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>

namespace cod2 {

int Com_Printf(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    typedef int(__cdecl * Fn)(const char*, ...);
    return ((Fn)0x00431EE0)("%s", buf);
}

void Cbuf_AddText(const char* text) {
    const uintptr_t fn = 0x00420AD0;
    __asm {
        mov eax, text
        call fn
    }
}

void Cmd_AddCommand(const char* name, void (*fn)()) {
    typedef void(__cdecl * Fn)(const char*, void (*)());
    ((Fn)0x004212F0)(name, fn);
}

int Cmd_Argc() { return *(int*)VAR_CMD_ARGC; }

const char* Cmd_Argv(int i) {
    if (i < 0 || i >= Cmd_Argc()) return "";
    return ((char**)VAR_CMD_ARGV)[i];
}

dvar_t* Dvar_FindVar(const char* name) {
    typedef dvar_t*(__cdecl * Fn)(const char*);
    return ((Fn)0x004373A0)(name);
}

dvar_t* Dvar_RegisterBool(const char* name, bool value, uint16_t flags) {
    typedef dvar_t*(__cdecl * Fn)(const char*, int, int);
    return ((Fn)0x00438040)(name, value ? 1 : 0, flags);
}

dvar_t* Dvar_RegisterInt(const char* name, int value, int min, int max, uint16_t flags) {
    typedef dvar_t*(__cdecl * Fn)(const char*, int, int, int, int);
    return ((Fn)0x004380A0)(name, value, min, max, flags);
}

dvar_t* Dvar_RegisterFloat(const char* name, float value, float min, float max, uint16_t flags) {
    typedef dvar_t*(__cdecl * Fn)(const char*, float, float, float, int);
    return ((Fn)0x00438100)(name, value, min, max, flags);
}

dvar_t* Dvar_RegisterString(const char* name, const char* value, uint16_t flags) {
    typedef dvar_t*(__cdecl * Fn)(const char*, const char*, int);
    return ((Fn)0x00438340)(name, value, flags);
}

void Dvar_SetString(dvar_t* dvar, const char* value) {
    typedef void(__cdecl * Fn)(dvar_t*, const char*);
    ((Fn)0x00438CA0)(dvar, value);
}

void Dvar_SetInt(dvar_t* dvar, int value) {
    typedef void(__cdecl * Fn)(dvar_t*, int);
    ((Fn)0x00438BF0)(dvar, value);
}

void Dvar_SetBool(dvar_t* dvar, bool value) {
    typedef void(__cdecl * Fn)(dvar_t*, int);
    ((Fn)0x00438B90)(dvar, value ? 1 : 0);
}

void Dvar_SetFloat(dvar_t* dvar, float value) {
    typedef void(__cdecl * Fn)(dvar_t*, float);
    ((Fn)0x00438C10)(dvar, value);
}

bool isMainThread() {
    DWORD id = *(volatile DWORD*)VAR_MAIN_THREAD_ID;
    return id == 0 || id == GetCurrentThreadId();
}

bool isDedicated() {
    dvar_t* d = *(dvar_t**)VAR_DEDICATED;
    return d && d->current.integer != 0;
}

}  // namespace cod2
