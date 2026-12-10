// PunkBuster is disabled (owner's decision; its master servers are gone and its DLLs
// crash on modern Windows). The engine only loads pb\pbcl.dll / pb\pbsv.dll through two
// loader functions; both are replaced by a function that reports a load failure, which
// is exactly how the game behaves when the pb folder is missing: cl_punkbuster and
// sv_punkbuster stay 0, PB commands and packets are ignored.
// Reference (reimplemented, CoD2x has no license): CoD2x src/shared/punkbuster.cpp.
#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace mod_punkbuster {

// The callers pass the PB state object in eax and only test the result for NULL.
static const char* __cdecl pbLoadDisabled() { return "PunkBuster is disabled (CoD2 Online)"; }

void install() {
    static const unsigned char subEsp400[5] = {0x81, 0xEC, 0x00, 0x04, 0x00};  // sub esp,400h
    bool ok = true;
    ok &= patch::jmp("PB client loader", 0x004BB730, subEsp400, (void*)pbLoadDisabled);  // stPbCl::LoadClientDll
    ok &= patch::jmp("PB server loader", 0x004BD3E0, subEsp400, (void*)pbLoadDisabled);  // stPbSv::LoadServerDll

    // UI "JoinServer": a server announcing sv_punkbuster 1 would open "enable PunkBuster?"
    // (joinpb_popmenu) instead of connecting. PB cannot be enabled any more: just connect.
    static const unsigned char jne[1] = {0x75}, jmp[1] = {0xEB};
    ok &= patch::bytes("PB join popup", 0x0053593F, jne, jmp, 1);
    log_info("PunkBuster disabled%s", ok ? "" : " (some patches failed)");
}

}  // namespace mod_punkbuster
