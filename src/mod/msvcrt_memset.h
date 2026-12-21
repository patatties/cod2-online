#pragma once
// Redirect msvcrt.dll!memset to our own implementation (Wine on macOS start-up workaround).
// Opt-in with COD2O_MSVCRT_MEMSET=1; see msvcrt_memset.cpp for what it is for and why.
namespace mod_msvcrt_memset {
void install();
void selfTest();
}  // namespace mod_msvcrt_memset
