// Statelessness: everything the game writes goes to the mod home folder
// (Documents\My Games\CoD2-Online) instead of the game folder.
//
// fs_homepath is the engine's writable root (config_mp.cfg and players\ profiles,
// screenshots, games_mp.log / console_mp.log, hunkusage.dat, server cache, downloaded
// mod/iwd files). It defaults to fs_basepath (= current directory). It is an INIT dvar,
// so it is set by prepending "+set fs_homepath ..." to the command line before Com_Init
// parses it. A user-supplied +set fs_homepath later on the command line still wins.
// fs_basepath is untouched: base data (main\*.iwd) keeps loading from the game folder.
//
// The crash marker file "__CoD2MP_s" is written relative to the current directory
// (WIN_CheckCrash / Sys_*); its sprintf format is redirected into the home folder too.
#include <stdio.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

namespace mod_homepath {

static char g_crashFormat[MAX_PATH + 16];

static void checkResult() {
    cod2::dvar_t* home = *(cod2::dvar_t**)cod2::VAR_FS_HOMEPATH;
    cod2::dvar_t* base = *(cod2::dvar_t**)cod2::VAR_FS_BASEPATH;
    const char* h = home && home->current.string ? home->current.string : "?";
    const char* b = base && base->current.string ? base->current.string : "?";
    log_info("fs_basepath = %s", b);
    if (_stricmp(h, paths::home()) == 0)
        log_info("homepath redirected: fs_homepath = %s", h);
    else
        log_error("fs_homepath is '%s', expected '%s' (overridden on the command line?)", h, paths::home());
}

void install() {
    if (!paths::home()[0]) {
        log_error("no home folder, fs_homepath stays at the game default");
        return;
    }
    char set[MAX_PATH + 64];
    _snprintf_s(set, sizeof(set), _TRUNCATE, "+set fs_homepath \"%s\" ", paths::home());
    hooks::prependCommandLine(set);

    // WIN_GetCrashFileName: sprintf(buf, "__%s", exeName) -> "<home>\__%s"
    _snprintf_s(g_crashFormat, sizeof(g_crashFormat), _TRUNCATE, "%s\\__%%s", paths::home());
    patch::u32("crash marker path", 0x00466250, 0x005AE4A8, (uint32_t)(uintptr_t)g_crashFormat);

    hooks::onComInitDone(checkResult);
}

}  // namespace mod_homepath
