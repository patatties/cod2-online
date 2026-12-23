#pragma once
// Prelauncher version (independent of the launcher exe and the mod). Shown small in the window footer and title.
// PRELAUNCHER_TEST_BUILD: a copy with a high version for the self-update test (launcher\build.bat, build\launcher\pltest\).
#ifdef PRELAUNCHER_TEST_BUILD
#define PRELAUNCHER_VERSION      "9.0.0"
#define PRELAUNCHER_VERSION_W    L"9.0.0"
#define PRELAUNCHER_VERSION_NUM  9,0,0,0
#else
#define PRELAUNCHER_VERSION      "0.3.13"
#define PRELAUNCHER_VERSION_W    L"0.3.13"
#define PRELAUNCHER_VERSION_NUM  0,3,13,0
#endif
