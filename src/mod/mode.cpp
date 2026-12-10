// Play mode: "steam" (Steam exe, Steam lobbies/relay on Spacewar 480) or "lan" (no Steam at all: LAN browser
// and direct IP only). See docs\LAUNCHER.md ("Play modes") and docs\STEAM.md.
//
//  * The launcher picks the mode and passes COD2ONLINE_MODE=steam|lan to the game.
//  * The retail (non-Steam) CoD2MP_s.exe is ALWAYS lan, whatever the environment says: retail owners play with
//    their own CD key over LAN/IP; no SteamAPI init, no Spacewar. Detected from the exe file's PE header on disk:
//    the official retail 1.3 exe has 4 sections (.text .rdata .data .rsrc) and entry point RVA 0x17DB54; the Steam
//    exe is SteamStub-wrapped (2 sections, entry 0x1000). Nothing about the DRM is touched; we only read the header.
//  * Without COD2ONLINE_MODE (game started directly, old launcher) the Steam exe stays in steam mode as before.
#include <windows.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"

namespace mod_mode {

static bool g_lan = false;
static bool g_retail = false;
static bool g_done = false;

// Reads the PE header of the running exe from disk (not from memory: the Steam stub owns the in-memory image).
static bool exeIsRetail() {
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    HANDLE h = CreateFileA(exe, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BYTE hdr[4096];
    DWORD got = 0;
    BOOL ok = ReadFile(h, hdr, sizeof(hdr), &got, NULL);
    CloseHandle(h);
    if (!ok || got < 0x400) return false;
    LONG lfanew = ((IMAGE_DOS_HEADER*)hdr)->e_lfanew;
    if (((IMAGE_DOS_HEADER*)hdr)->e_magic != IMAGE_DOS_SIGNATURE || lfanew <= 0 || lfanew > (LONG)(got - sizeof(IMAGE_NT_HEADERS32) - 4 * sizeof(IMAGE_SECTION_HEADER)))
        return false;
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(hdr + lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.NumberOfSections != 4 || nt->OptionalHeader.AddressOfEntryPoint != 0x17DB54)
        return false;
    static const char* names[4] = {".text", ".rdata", ".data", ".rsrc"};
    IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < 4; i++)
        if (strncmp((const char*)s[i].Name, names[i], 8) != 0) return false;
    return true;
}

void init() {
    if (g_done) return;
    g_done = true;
    g_retail = exeIsRetail();
    char env[16] = "";
    DWORD n = GetEnvironmentVariableA("COD2ONLINE_MODE", env, sizeof(env));
    if (n >= sizeof(env)) env[0] = 0;
    if (g_retail) {
        g_lan = true;
        if (_stricmp(env, "steam") == 0) log_info("mode: COD2ONLINE_MODE=steam ignored: retail exe has no Steam (LAN/IP only)");
    } else {
        g_lan = _stricmp(env, "lan") == 0;
    }
    log_info("mode: %s (exe: %s, COD2ONLINE_MODE=%s)", g_lan ? "lan" : "steam", g_retail ? "retail 1.3" : "Steam",
             env[0] ? env : "<unset>");
}

bool lan() { return g_lan; }
bool retailExe() { return g_retail; }

}  // namespace mod_mode
