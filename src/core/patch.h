#pragma once
// Memory patching helpers for the running game image.
//
// Every patch names itself and states the bytes it expects to find. If the bytes differ
// (other exe version, another mod already patched it) the patch is skipped and logged,
// so a wrong address never corrupts code silently. All helpers return true on success.
#include <stdint.h>
#include <stddef.h>

namespace patch {

// Raw write with VirtualProtect + FlushInstructionCache. No checks.
bool write(uintptr_t addr, const void* data, size_t len);

// True if memory at addr equals the given bytes.
bool matches(uintptr_t addr, const void* expected, size_t len);

// Replace `len` bytes, but only if they currently equal `expected`.
bool bytes(const char* name, uintptr_t addr, const void* expected, const void* replacement, size_t len);

// Fill `len` bytes with NOP (0x90), only if they equal `expected`.
bool nop(const char* name, uintptr_t addr, const void* expected, size_t len);

// Redirect an existing `call rel32` (E8) at `site` to `target`.
// If expectedTarget != 0 the current call target must equal it.
// The previous target is returned through `original` (may be NULL).
bool call(const char* name, uintptr_t site, const void* target, uintptr_t expectedTarget, uintptr_t* original = nullptr);

// Write `jmp rel32` (E9) at addr, only if the 5 bytes there equal `expected`.
bool jmp(const char* name, uintptr_t addr, const void* expected5, const void* target);

// Replace a 32-bit value (pointer, push immediate, ...) only if it equals `expected`.
bool u32(const char* name, uintptr_t addr, uint32_t expected, uint32_t value);

// Target of a call/jmp rel32 at `site` (0 if the opcode is not E8/E9).
uintptr_t relTarget(uintptr_t site);

// Number of patches that were skipped because of unexpected bytes.
int failures();
// Number of patches checked (dry run) or applied.
int count();

// Dry run (self-test): every helper only verifies the expected bytes and writes nothing.
void setDryRun(bool dry);
bool dryRun();

}  // namespace patch
