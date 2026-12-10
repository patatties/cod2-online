// Console commands of the mod (example of the command helper).
//   cod2o_info                   prints version, folders and patch status
//   cod2o_menu open|close <menu> opens/closes a loaded UI menu like the menu scripts' "open"/"close"
//                                (runs its onOpen/onClose; used by the background tests)
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"

namespace mod_commands {

static void cmdInfo() {
    cod2::Com_Printf("%s v%s\n", COD2O_NAME, COD2O_VERSION);
    cod2::Com_Printf("  home folder : %s (%s)\n", paths::home(), paths::homeSource());
    cod2::Com_Printf("  game folder : %s\n", paths::exeDir());
    cod2::Com_Printf("  patches failed: %d\n", patch::failures());
}

static void closeMenu(char* dc, void* m) {
    const uintptr_t fn = cod2::FN_MENU_CLOSE;
    __asm {
        push esi
        mov esi, dc
        mov eax, m
        call fn
        pop esi
    }
}

static void cmdMenu() {
    const char* op = cod2::Cmd_Argv(1);
    const char* name = cod2::Cmd_Argv(2);
    bool open = _stricmp(op, "open") == 0;
    if (cod2::Cmd_Argc() != 3 || (!open && _stricmp(op, "close") != 0)) {
        cod2::Com_Printf("usage: cod2o_menu open|close <menu>\n");
        return;
    }
    char* dc = menu::displayContext();
    void* m = dc ? ((void*(__cdecl*)(char*, const char*))cod2::FN_MENUS_FINDBYNAME)(dc, name) : nullptr;
    if (!m) {
        cod2::Com_Printf("cod2o_menu: menu '%s' not loaded\n", name);
        return;
    }
    if (open) ((void(__cdecl*)(char*, void*))cod2::FN_MENUS_OPEN)(dc, m);
    else closeMenu(dc, m);
    log_info("cod2o_menu: %s %s", open ? "opened" : "closed", name);
}

void install() {
    // Menu_Close takes its arguments in registers: check its prologue before ever calling it (also in the self-test).
    static const char kMenuClose[] = "\x81\xEC\xF4\x02\x00\x00\x57\x8B\xF8";
    bool closeOk = patch::bytes("Menu_Close", cod2::FN_MENU_CLOSE, kMenuClose, kMenuClose, 9);
    hooks::onSvInit([] { cod2::Cmd_AddCommand("cod2o_info", cmdInfo); });
    if (closeOk) hooks::onClInit([] { cod2::Cmd_AddCommand("cod2o_menu", cmdMenu); });
}

}  // namespace mod_commands
