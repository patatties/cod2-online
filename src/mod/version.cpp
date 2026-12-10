// Shows the mod version in the main menu, in the original style.
//
// The stock ui_mp/background.menu already draws the game version small in the bottom
// right corner of the main menu: itemDef "background_version_display" with
// `dvar "shortversion"` (text "1.3"), shown when ui_version_show is 1. Instead of
// shipping a modified menu file, the loaded item is pointed at our own read-only dvar
// "cod2o_versionstring" ("CoD2 Online v0.1.0 | 1.3"). Same font, size, colour and place.
// shortversion itself is untouched (it is part of the network protocol / server info).
#include <windows.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"

namespace mod_version {

static const char* const VERSION_DVAR = "cod2o_versionstring";
static const char* g_dvarName = VERSION_DVAR;  // stable pointer stored into the menu item
static int g_lastMenuCount = -1;
static char* g_lastDc = nullptr;

static void registerDvars() {
    cod2::Dvar_RegisterString("cod2o_version", COD2O_VERSION, cod2::DVAR_ROM);
    // LAN mode (mode.cpp) is marked so a troubleshooting screenshot shows which exe/mode runs.
    cod2::Dvar_RegisterString(VERSION_DVAR, mod_mode::lan() ? COD2O_NAME " v" COD2O_VERSION " | 1.3 | LAN"
                                                            : COD2O_NAME " v" COD2O_VERSION " | 1.3", cod2::DVAR_ROM);
}

static void patchMenus() {
    char* dc = menu::displayContext();
    if (!dc) return;
    int count = menu::menuCount(dc);
    if (dc == g_lastDc && count == g_lastMenuCount) return;  // menus unchanged since last scan
    g_lastDc = dc;
    g_lastMenuCount = count;

    int patched = 0;
    menu::forEachItem(dc, [&](char* menuDef, char* item) {
        const char* name = menu::itemName(item);
        const char* dvar = menu::itemDvar(item);
        if (name && dvar && strcmp(name, "background_version_display") == 0 && _stricmp(dvar, "shortversion") == 0) {
            menu::setItemDvar(item, g_dvarName);
            patched++;
        }
        (void)menuDef;
    });
    if (patched) log_info("menu: version display patched (%d item%s, %d menus loaded)", patched, patched == 1 ? "" : "s", count);
}

void install() {
    hooks::onSvInit(registerDvars);  // SV_Init runs for clients and dedicated servers
    hooks::onFrame([] {
        if (!cod2::isDedicated()) patchMenus();
    });
}

}  // namespace mod_version
