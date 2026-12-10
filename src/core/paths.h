#pragma once
// Writable home folder of the mod:
//   %USERPROFILE%\Documents\My Games\CoD2-Online  (FOLDERID_Documents, so redirected/OneDrive
//   Documents folders are respected)
// Override with the environment variable COD2ONLINE_HOME (used by the automated tests).

namespace paths {

// Resolves and creates the home folder. Returns false if no usable ANSI path exists
// (the engine works with ANSI paths); then the game keeps its default behaviour.
bool resolveHome();

const char* home();       // ANSI path without trailing backslash ("" if unresolved)
const char* exeDir();     // folder of CoD2MP_s.exe
const char* homeSource(); // "COD2ONLINE_HOME" or "FOLDERID_Documents"

}  // namespace paths
