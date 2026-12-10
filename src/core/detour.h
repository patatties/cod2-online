#pragma once
// Inline function detour with trampoline (x86, no disassembler).
//
// The caller passes the exact prologue bytes that will be moved into the trampoline
// (`stolen`, at least 5 bytes, whole instructions only, no relative jumps/calls inside).
// The detour is refused if the function does not start with those bytes.
//
//   static void* g_orig_Foo;  // call this to run the original function
//   detour::install("Foo", 0x00401000, hook_Foo, "\x55\x8B\xEC\x83\xEC\x10", 6, &g_orig_Foo);
//
// For call sites that already use `call rel32`, prefer patch::call (cheaper, no trampoline).
#include <stdint.h>
#include <stddef.h>

namespace detour {

bool install(const char* name, uintptr_t target, const void* hook, const void* stolen, size_t stolenLen,
             void** trampoline);

}  // namespace detour
