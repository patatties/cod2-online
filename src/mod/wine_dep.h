#pragma once
// Keep DEP on under Wine (macOS/Rosetta 2 start-up workaround, FIXES #34). Wine only: the call is gated on
// ntdll's wine_get_version, so Windows is untouched (no call, no log line). COD2O_DEP_KEEP=0 skips it (A/B).
// See wine_dep.cpp for the mechanism and the exact log lines.
namespace mod_wine_dep {
void keepDepOn();  // idempotent; call from modInit() and at the start of the Direct3D hooks
void selfTest();
}  // namespace mod_wine_dep
