#pragma once
// Redirect msvcrt.dll!memset to our own implementation (Wine on macOS start-up workaround), with call/byte/time
// counters and a periodic 'memset:' statistics line. Opt-in with COD2O_MSVCRT_MEMSET=1, 2 or 3; see
// msvcrt_memset.cpp for what it is for, the variants and the exact log format.
namespace mod_msvcrt_memset {
void install();
void selfTest();
}  // namespace mod_msvcrt_memset
