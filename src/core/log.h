#pragma once
// Plain-text log of the mod: <home>\cod2online.log (rewritten on every start).
// Also mirrored to OutputDebugString. Thread safe. Usable before the engine is up;
// once the console exists, log_info() lines are also printed in the game console.

void log_open(const char* path);   // may be called once the home folder is known
void log_close();
void log_info(const char* fmt, ...);
void log_error(const char* fmt, ...);
// Like log_info, but not echoed to the game console (for lines the caller prints to the player itself).
void log_quiet(const char* fmt, ...);
void log_setConsoleReady(bool ready);  // set by the hooks once Com_Printf is safe
