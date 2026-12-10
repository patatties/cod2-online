// Console commands of the mod (example of the command helper).
//   cod2o_info   prints version, folders and patch status
#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

namespace mod_commands {

static void cmdInfo() {
    cod2::Com_Printf("%s v%s\n", COD2O_NAME, COD2O_VERSION);
    cod2::Com_Printf("  home folder : %s (%s)\n", paths::home(), paths::homeSource());
    cod2::Com_Printf("  game folder : %s\n", paths::exeDir());
    cod2::Com_Printf("  patches failed: %d\n", patch::failures());
}

void install() {
    hooks::onSvInit([] { cod2::Cmd_AddCommand("cod2o_info", cmdInfo); });
}

}  // namespace mod_commands
