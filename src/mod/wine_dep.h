#pragma once
// Keep DEP on under Wine (macOS/Rosetta 2 start-up fix, FIXES #34, confirmed in the game on the Mac). Wine
// only: the call is gated on ntdll's wine_get_version, so Windows is untouched (no call, no log line).
// COD2O_DEP_KEEP=0 is a test/diagnostic opt-out that skips it (DEP stays off).
// See wine_dep.cpp for the mechanism and the exact log lines.
namespace mod_wine_dep {
void keepDepOn();  // idempotent; call from modInit() and at the start of the Direct3D hooks
void selfTest();
}  // namespace mod_wine_dep
