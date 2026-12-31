#pragma once
// CoD2MP_s.exe 1.3 (Steam build 76657, unpacked image identical to retail 1.3 "pc_1.3_1_1").
// All addresses are absolute (image base 0x400000, no relocation). Addresses of
// gfx_d3d_mp_x86_s.dll are RVAs (the DLL can be relocated). See docs/ARCHITECTURE.md.
//
// Calling conventions were checked against the disassembly; several engine functions
// take arguments in registers (noted per function) and are wrapped in inline asm.
#include <stdint.h>

namespace cod2 {

// ---------------------------------------------------------------- identification
constexpr uintptr_t ADDR_VERSION_STRING = 0x0059B6C0;  // "pc_1.3_1_1"
constexpr const char* EXPECTED_VERSION  = "pc_1.3_1_1";
constexpr uintptr_t CALL_WINMAIN        = 0x0057DCD3;  // in CRT startup -> WinMain(hInst, hPrev, cmdline, show) stdcall
constexpr uintptr_t FN_WINMAIN          = 0x00466460;

// ---------------------------------------------------------------- engine hook sites (call rel32)
constexpr uintptr_t CALL_COM_INIT   = 0x00434A66;  // in Com_Init_Try   -> Com_Init(char* cmdline) cdecl
constexpr uintptr_t FN_COM_INIT     = 0x00434460;
constexpr uintptr_t CALL_SV_INIT    = 0x00434860;  // in Com_Init       -> SV_Init()
constexpr uintptr_t FN_SV_INIT      = 0x004596D0;
constexpr uintptr_t CALL_CL_INIT    = 0x004348B4;  // in Com_Init       -> CL_Init() (client only)
constexpr uintptr_t FN_CL_INIT      = 0x00410A10;
constexpr uintptr_t CALL_COM_FRAME  = 0x00435282;  // in main loop      -> Com_Frame body
constexpr uintptr_t FN_COM_FRAME    = 0x00434F70;
constexpr uintptr_t CALL_LOAD_GFX   = 0x004102B5;  // in CL_InitRef     -> load gfx_d3d_mp_x86_s.dll
constexpr uintptr_t FN_LOAD_GFX     = 0x00464E80;
constexpr uintptr_t CALL_UI_RUNMENUSCRIPT = 0x0053BDF2;  // "uiScript" handler -> UI_RunMenuScript(char** args @ ecx)
constexpr uintptr_t FN_UI_RUNMENUSCRIPT   = 0x00534D60;

// ---------------------------------------------------------------- UI (menus, list feeders)
// Feeder functions of the UI listbox. Each starts with `fld dword ptr ds:[005C3D8Ch]`
// (D9 05 8C 3D 5C 00) and compares the float feeder id. Register arguments noted.
constexpr uintptr_t FN_UI_FEEDERCOUNT     = 0x00537470;  // int (float feederID) cdecl
constexpr uintptr_t FN_UI_FEEDERITEMTEXT  = 0x00537600;  // const char* (float feederID, int* handle) cdecl, eax = column, ecx = index
constexpr uintptr_t FN_UI_FEEDERSELECTION = 0x00537B00;  // void (float feederID) cdecl, eax = index
constexpr uintptr_t FN_MENUS_FINDBYNAME   = 0x0053AC30;  // menuDef_t* (UiContext* dc, const char* name) cdecl
constexpr uintptr_t FN_MENUS_OPEN         = 0x0053E4E0;  // void (UiContext* dc, menuDef_t* menu) cdecl (what "open <menu>" calls)
constexpr uintptr_t FN_MENU_CLOSE         = 0x0053ACD0;  // void (menuDef_t* menu @ eax, UiContext* dc @ esi) (what "close <menu>" calls; runs onClose)

// ---------------------------------------------------------------- client / commands
constexpr uintptr_t VAR_CLIENT_STATE   = 0x00609FE0;  // int connstate: 0 disconnected ... 8 active (in game)
constexpr int       CLIENT_STATE_ACTIVE = 8;
constexpr uintptr_t VAR_CLS_SERVERNAME = 0x0068A410;  // char[]: address given to "connect" (used by "reconnect")
constexpr uintptr_t PUSH_QUIT_HANDLER  = 0x004346B2;  // imm32 of `push Com_Quit_f` before Cmd_AddCommand("quit")
constexpr uintptr_t FN_COM_QUIT_F      = 0x004326C0;
constexpr uintptr_t FN_COM_ERROR       = 0x004324C0;  // Com_Error(int code, const char* fmt, ...) cdecl, longjmps to 0x435276
constexpr int       ERR_DROP           = 1;           // drop to the main menu, error popup (CL_Disconnect_f 0x40D5B0 uses 3)

// ---------------------------------------------------------------- local server (listen / dedicated)
// From SV_Status_f (0x00452520): svs.clients, the client_t stride and the fields it prints; NET_AdrToString
// (0x004476E0) and SV_IsLocalClient-style check 0x00457A30: netadr type 0 = bot, 2 = loopback (the listen host),
// 4 = IP. SV_Map_f (0x00451B60) handles "map" and "devmap": Dvar_SetBool(sv_cheats, Cmd_Argv(0) == "devmap") after
// SV_SpawnServer, so devmap is the engine's own way to a cheats-on server.
constexpr uintptr_t VAR_SV_RUNNING_DVAR  = 0x00C26108;  // dvar_t* "sv_running" (bool, ROM)
constexpr uintptr_t VAR_SV_MAXCLIENTS_DVAR = 0x00D52810; // dvar_t* "sv_maxclients" (int)
constexpr uintptr_t VAR_SV_CHEATS_DVAR   = 0x00D5284C;  // dvar_t* "sv_cheats" of the server (what devmap sets)
constexpr uintptr_t VAR_GAME_CHEATS_DVAR = 0x01897DEC;  // dvar_t* "sv_cheats" as registered by the game (CheatsOk)
constexpr uintptr_t VAR_SVS_CLIENTS      = 0x00D3570C;  // client_t* svs.clients (NULL before the first server)
constexpr uintptr_t CLIENT_T_SIZE        = 0x000B1064;  // sizeof(client_t)
constexpr uintptr_t CLIENT_T_STATE       = 0x0;         // int: 0 free, 1 zombie, 2 connected, 3 primed, 4 active
constexpr uintptr_t CLIENT_T_ADR_TYPE    = 0x0006E6D4;  // netchan.remoteAddress.type
constexpr int       NA_BOT = 0, NA_LOOPBACK = 2;
constexpr uintptr_t FN_SV_SENDSERVERCOMMAND = 0x0045A670; // (client_t* cl @ eax (NULL = all), int type, fmt, ...) cdecl
constexpr uintptr_t VAR_G_ENTITIES       = 0x01744380;  // gentity_t[], stride 0x230; +0x158 gclient_t*
constexpr uintptr_t GENTITY_SIZE         = 0x230;

// ---------------------------------------------------------------- globals
constexpr uintptr_t VAR_MAIN_THREAD_ID   = 0x00D528D8;  // DWORD, 0 until Sys init
constexpr uintptr_t VAR_DEDICATED        = 0x00C22F00;  // dvar_t*
constexpr uintptr_t VAR_FS_HOMEPATH      = 0x00B1E7E0;  // dvar_t*
constexpr uintptr_t VAR_FS_BASEPATH      = 0x00B1B6D0;  // dvar_t*
constexpr uintptr_t VAR_GFX_MODULE       = 0x00D53E80;  // HMODULE of gfx_d3d_mp_x86_s.dll
constexpr uintptr_t VAR_UI_DISPLAYCONTEXT = 0x005DCB10; // char* UI display context
constexpr uintptr_t VAR_CMD_ARGC         = 0x00B1A480;  // int
constexpr uintptr_t VAR_CMD_ARGV         = 0x00B17A80;  // char*[]
constexpr uintptr_t IAT_MESSAGEBOXA      = 0x005932C8;  // exe import slot of user32!MessageBoxA
// The game's CD key in the registry (src/mod/cdkey.cpp). The registry imports below are used for nothing else.
constexpr uintptr_t CALL_READ_CDKEY      = 0x0042572A;  // in FS_Startup (start-up, and every restart of the file system) -> FN_READ_CDKEY
constexpr uintptr_t FN_READ_CDKEY        = 0x00433230;  // void(): reads `codkey`, checks it, keeps it only when it is good
constexpr uintptr_t VAR_CDKEY            = 0x005CEFB4;  // char[17], spaces = no key
constexpr uintptr_t IAT_REGCREATEKEYA    = 0x00593000;
constexpr uintptr_t IAT_REGSETVALUEEXA   = 0x00593008;
constexpr uintptr_t IAT_REGQUERYVALUEEXA = 0x0059300C;
constexpr uintptr_t IAT_REGOPENKEYA      = 0x00593010;
constexpr uintptr_t IAT_REGCLOSEKEY      = 0x00593014;

// ---------------------------------------------------------------- dvars
enum DvarFlags : uint16_t {
    DVAR_ARCHIVE         = 0x0001,  // saved to config_mp.cfg
    DVAR_USERINFO        = 0x0002,
    DVAR_SERVERINFO      = 0x0004,
    DVAR_SYSTEMINFO      = 0x0008,
    DVAR_INIT            = 0x0010,  // only settable from the command line
    DVAR_LATCH           = 0x0020,
    DVAR_ROM             = 0x0040,
    DVAR_CHEAT           = 0x0080,
    DVAR_CHANGEABLE_RESET = 0x1000,
    DVAR_RENDERER        = 0x2000,
};

union DvarValue {
    bool boolean;
    int integer;
    float value;
    const char* string;
    uint8_t color[4];
};

struct dvar_t {
    const char* name;
    uint16_t flags;
    uint8_t type;
    bool modified;
    DvarValue current;
    DvarValue latched;
    DvarValue reset;
    int32_t limitA;
    int32_t limitB;
    dvar_t* next;
    dvar_t* hashNext;
};
static_assert(sizeof(dvar_t) == 0x24, "dvar_t layout");

// ---------------------------------------------------------------- engine functions
int  Com_Printf(const char* fmt, ...);              // 0x00431EE0 cdecl
void Cbuf_AddText(const char* text);                // 0x00420AD0 text @ eax
void Cmd_AddCommand(const char* name, void (*fn)()); // 0x004212F0 cdecl
int  Cmd_Argc();
const char* Cmd_Argv(int i);

dvar_t* Dvar_FindVar(const char* name);                                       // 0x004373A0
dvar_t* Dvar_RegisterBool(const char* name, bool value, uint16_t flags);       // 0x00438040
dvar_t* Dvar_RegisterInt(const char* name, int value, int min, int max, uint16_t flags); // 0x004380A0
dvar_t* Dvar_RegisterFloat(const char* name, float value, float min, float max, uint16_t flags); // 0x00438100
dvar_t* Dvar_RegisterString(const char* name, const char* value, uint16_t flags); // 0x00438340
void    Dvar_SetString(dvar_t* dvar, const char* value);                       // 0x00438CA0
void    Dvar_SetInt(dvar_t* dvar, int value);                                  // 0x00438BF0
void    Dvar_SetBool(dvar_t* dvar, bool value);                                // 0x00438B90
void    Dvar_SetFloat(dvar_t* dvar, float value);                              // 0x00438C10

bool isMainThread();
bool isDedicated();  // false until the dedicated dvar exists

// ---------------------------------------------------------------- gfx_d3d_mp_x86_s.dll (RVAs)
namespace gfx {
constexpr uintptr_t RVA_IAT_DIRECT3DCREATE9 = 0x0010C1F0;  // import slot d3d9!Direct3DCreate9
constexpr uintptr_t RVA_CALL_CREATEWINDOW   = 0x00012D69;  // in R_Init  -> R_CreateWindow(GfxWindowParms* @ esi)
constexpr uintptr_t RVA_FN_CREATEWINDOW     = 0x00012A80;
constexpr uintptr_t RVA_CALL_RECOVERLOST    = 0x00034140;  // in RB_ExecuteRenderCommands -> R_RecoverLostDevice()
constexpr uintptr_t RVA_FN_RECOVERLOST      = 0x00013960;
constexpr uintptr_t RVA_R_FULLSCREEN_FLAGS  = 0x0000BA44;  // imm32 of "push 2040h" before registering r_fullscreen
constexpr uintptr_t RVA_MAX_MODES_CHECK     = 0x00012460;  // "cmp eax,100h": mode table holds 256 entries
constexpr int       MAX_DISPLAY_MODES       = 256;
constexpr uintptr_t RVA_VAR_DIRECT3D        = 0x001D1BF4;  // IDirect3D9*
constexpr uintptr_t RVA_VAR_DEVICE          = 0x001D1BF8;  // IDirect3DDevice9*
constexpr uintptr_t RVA_VAR_ADAPTER         = 0x001D1BFC;  // UINT, the adapter the device was made on
constexpr uintptr_t RVA_VAR_AA_TYPE         = 0x001D4814;  // D3DMULTISAMPLE_TYPE of the back buffer and its depth buffer
constexpr uintptr_t RVA_VAR_AA_QUALITY      = 0x001D4818;  // the driver's highest quality level for it (levels - 1)

// Window parameters passed in esi to R_CreateWindow.
struct WindowParms {
    void* hwnd;        // +0x00 out
    int hz;            // +0x04
    uint8_t fullscreen;// +0x08 (byte)
    uint8_t pad[3];
    int x;             // +0x0C
    int y;             // +0x10
    int width;         // +0x14
    int height;        // +0x18
};
}  // namespace gfx

}  // namespace cod2
