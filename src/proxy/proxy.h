#pragma once
#include <windows.h>

// File name of the renamed original Miles DLL, next to the game exe.
#define PROXY_ORIGINAL_DLL "mss32_orig.dll"

// Loads mss32_orig.dll and resolves the cdecl jump stubs. Called from DllMain.
bool proxy_load(HMODULE self);
