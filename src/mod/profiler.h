#pragma once
// Main-thread sampling profiler, off unless COD2O_PROFILE=1 (profiler.cpp).

namespace mod_profiler {

// Call on the main thread, as early as possible. Without COD2O_PROFILE=1 it does nothing: no thread, no log lines.
void install();

}  // namespace mod_profiler
