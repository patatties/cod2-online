// Virtual filesystem for the CoD2 Online VFS repack: serves the vanilla game files (main\*.iwd, 3.5 GB)
// straight from the repack .exe/.bin parts without unpacking them. Only the small loader subset
// (exe's, DLLs, miles\, docs\) is extracted to %TEMP%\CoD2Online by the launcher.
#pragma once
#include <windows.h>

namespace vfs {
void install();          // called from modInit: reads COD2ONLINE_VFS_EXE/ROOT, opens the archive, patches the IAT
bool active();
} // namespace vfs
