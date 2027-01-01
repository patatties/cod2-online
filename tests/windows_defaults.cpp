// Standalone x86 test: real Win32 file queries, real policy and D3D interval selection.
// Game dvars, command line, timing and callbacks are inert stand-ins. No DLL, D3D object or window.
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <filesystem>
#include <fstream>
#include "src/core/paths.h"
static std::string command, root, base;
static bool dedicated, mac, wine, denyBool, denyInt;
static const char* fakeCommand() { return command.c_str(); }
static FARPROC WINAPI fakeProc(HMODULE, LPCSTR name) {
    return wine && !strcmp(name, "wine_get_version") ? (FARPROC)1 : nullptr;
}
#define GetCommandLineA fakeCommand
#define GetProcAddress fakeProc
#include "src/mod/framepacing.cpp"
#undef GetCommandLineA
#undef GetProcAddress
namespace paths {
const char* home() {return root.c_str();}
const char* exeDir() {return base.c_str();}
}
namespace mod_renderer { bool twoflyMac() {return mac;} }
namespace mod_renderer { void logAA(IDirect3D9*,unsigned,unsigned,unsigned) {} }
namespace mod_wine_dep { void keepDepOn() {} }
namespace d3dguard { bool run(const char*, void (*fn)(void*), void* p) {fn(p); return true;} }
namespace hooks {
static Callback done;
void onComInitDone(Callback f) {done=f;}
void onClInit(Callback) {}
void onGfxLoaded(GfxCallback) {}
}
void log_info(const char*, ...) {}
void log_error(const char*, ...) {}
namespace cod2 {
static dvar_t swapD, fpsD, homeD, baseD, fsD;
dvar_t* Dvar_FindVar(const char* n) {
    if (!strcmp(n,"com_maxfps")) return &fpsD;
    if (!strcmp(n,"r_swapInterval")) return &swapD;
    if (!strcmp(n,"fs_homepath")) return &homeD;
    if (!strcmp(n,"fs_basepath")) return &baseD;
    if (!strcmp(n,"r_fullscreen")) return &fsD;
    return nullptr;
}
void Dvar_SetInt(dvar_t* d, int v) {if(denyInt)return;d->latched.integer=d->current.integer=v;}
void Dvar_SetBool(dvar_t* d, bool v) {if(denyBool)return;d->latched.boolean=d->current.boolean=v;}
dvar_t* Dvar_RegisterInt(const char*,int,int,int,uint16_t) {return nullptr;}
dvar_t* Dvar_RegisterBool(const char*,bool,uint16_t) {return nullptr;}
void Cmd_AddCommand(const char*, void(*)()) {}
bool isDedicated() {return dedicated;}
int Cmd_Argc() {return 0;}
const char* Cmd_Argv(int) {return "";}
int Com_Printf(const char*,...) {return 0;}
}
using namespace mod_framepacing;
static int checks, failures;
static void setup(const char* path="clean",const char* args="",const char* tf=nullptr, const char* exe="base") {
    char cwd[MAX_PATH]; GetCurrentDirectoryA(sizeof cwd,cwd);
    root=std::string(cwd)+"\\"+path; base=std::string(cwd)+"\\"+exe;
    command=std::string("test.exe ")+args;
    SetEnvironmentVariableA("TWOFLY_COD2_SETTINGS",tf);
    swapD={}; fpsD={}; homeD={}; baseD={}; fsD={};
    fpsD.type=5; fpsD.reset.integer=85; Dvar_SetInt(&fpsD,85);
    homeD.type=baseD.type=7; homeD.current.string=paths::home(); baseD.current.string=paths::exeDir();
    Dvar_SetBool(&fsD,true);
    install();
}
static void device(const char* name,int hz,int swap,int fps,UINT exclusiveHz=0) {
    g_displayHz=hz;
    D3DPRESENT_PARAMETERS pp={}; pp.Windowed=!exclusiveHz; pp.FullScreen_RefreshRateInHz=exclusiveHz;
    pp.PresentationInterval=swapD.current.boolean?D3DPRESENT_INTERVAL_ONE:D3DPRESENT_INTERVAL_IMMEDIATE;
#ifndef BASELINE
    windowsDefaultsOnce(&pp);
#endif
    adjustMaxFps();
    fixPresentParms("device create", &pp);
    if(hooks::done) hooks::done();
    bool ok=swapD.current.boolean==(swap!=0) && fpsD.current.integer==fps && pp.PresentationInterval==(swap?D3DPRESENT_INTERVAL_ONE:D3DPRESENT_INTERVAL_IMMEDIATE);
    ++checks; if(!ok) ++failures;
    printf("%s %-27s %uHz swap=%d cap=%d interval=0x%08X (want %d/%d)\n",ok?"PASS":"FAIL",name,exclusiveHz?exclusiveHz:hz,swapD.current.boolean,fpsD.current.integer,pp.PresentationInterval,swap,fps);
}
// Synthetic COM tables: only GetSwapChain and Release are invoked. Refill the same
// storage just as the DLL loader does. No real D3D object or change to a game process.
static void checkTable(bool ok,const char* name) {
    ++checks; if(!ok) ++failures;
    printf("%s %s\n",ok?"PASS":"FAIL",name);
}
static void* fakeSwap[4];
static void** chain=fakeSwap;
static HRESULT STDMETHODCALLTYPE getChain(IDirect3DDevice9*,UINT,IDirect3DSwapChain9** out) {
    *out=(IDirect3DSwapChain9*)&chain;return S_OK;
}
static ULONG STDMETHODCALLTYPE releaseChain(IDirect3DSwapChain9*) {return 1;}
static void original() {}
static volatile int called;
static void other() { ++called; }
static void tables() {
    static void *d3d[17],*dev[18],*copy[17];
    void **d=d3d,**v=dev,**c=copy;
    auto api=(IDirect3D9*)&d; auto device=(IDirect3DDevice9*)&v;
    void* fn=(void*)original; void* foreign=(void*)other;
    d3d[0]=dev[0]=fakeSwap[0]=copy[0]=fn;
    d3d[16]=dev[16]=dev[17]=fakeSwap[3]=fn;
    dev[14]=(void*)getChain;fakeSwap[2]=(void*)releaseChain;
    checkTable(onDirect3D(api) && onDirect3D(api) && g_numD3dHooks==1,"idempotent D3D");
    hookDevice(device); hookDevice(device);
    checkTable(g_numDevHooks==1 && g_numSwapHooks==1,"idempotent device/chain");
    d3d[16]=dev[16]=dev[17]=fakeSwap[3]=fn;
    checkTable(onDirect3D(api) && d3d[16]==(void*)hookCreateDevice && g_numD3dHooks==1 &&
               (void*)g_d3dHooks[0].create==fn,"reload D3D");
    hookDevice(device);
    checkTable(dev[16]==(void*)hookReset && dev[17]==(void*)hookDevicePresent && g_numDevHooks==1 &&
               (void*)g_devHooks[0].reset==fn && (void*)g_devHooks[0].present==fn,"reload device");
    checkTable(fakeSwap[3]==(void*)hookSwapPresent && g_numSwapHooks==1 &&
               (void*)g_swapHooks[0].present==fn,"reload chain");
    fakeSwap[3]=foreign;
    hookDevice(device);
    checkTable(fakeSwap[3]==foreign && g_numSwapHooks==1 && (void*)g_swapHooks[0].present==fn,
               "leave a later swap-chain wrapper in place");
    d3d[16]=dev[17]=fakeSwap[3]=foreign;dev[16]=fn;
    checkTable(!onDirect3D(api) && d3d[16]==foreign && (void*)g_d3dHooks[0].create==fn,"foreign CreateDevice untouched");
    hookDevice(device);
    checkTable(dev[16]==fn && dev[17]==foreign && fakeSwap[3]==foreign,"no partial repair over a foreign slot");
    copy[16]=(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetCurrentProcessId");
    void* outsider=copy[16];
    checkTable(!onDirect3D((IDirect3D9*)&c) && copy[16]==outsider && g_numD3dHooks==1,"foreign module on fresh table untouched");
    copy[16]=(void*)hookCreateDevice;
    onDirect3D((IDirect3D9*)&c);
    checkTable(g_numD3dHooks==1 && copy[16]==(void*)hookCreateDevice,"never register a copied proxy as original");
}

int main(int argc,char**) {
    // From an x86 developer shell in an empty scratch directory:
    // cl /std:c++17 /EHsc /O1 /Gy /I<repo> <repo>\tests\windows_defaults.cpp user32.lib /link /OPT:REF
    // Run once without arguments, then once with "wine" (Wine detection is process-cached).
    namespace fs = std::filesystem;
    auto cwd = fs::current_path();
    auto scratch = cwd / ("win-defaults-" + std::to_string(GetCurrentProcessId()));
    if (!fs::create_directory(scratch)) return 2;
    fs::current_path(scratch);
    for (auto path : {"base", "clean", "seed/main/players/new", "mixed/main/players/a"}) fs::create_directories(path);
    for (auto file : {"seed/main/players/active.txt", "existing/main/players/a/config_mp.cfg",
                      "partial/main/players/b/config_mp.cfg", "legacy/players/c/config_mp.cfg",
                      "backup/main/players/d/config_mp.cfg.bak", "mixed/main/players/b/config_mp.cfg",
                      "bad/main/players", "autoexec/main/autoexec.cfg"}) {
        fs::create_directories(fs::path(file).parent_path());
        std::ofstream out(file);
        if (!out) return 2;
        if (strstr(file, "active.txt")) out << "new";
        if (strstr(file, "partial/")) out << "seta r_swapInterval 0\n";
    }
    wine=argc>1;
    if(wine) {
        setup(); device("Wine clean",144,0,85);
        setup(); Dvar_SetBool(&swapD,true);device("Wine existing fix",144,1,0);
    } else {
        tables();
        setup("seed","+set r_fullscreen 0"); Dvar_SetBool(&fsD,false); device("auto0 offscreen 85/144",144,0,142);
        setup(); device("unseeded",144,0,142,144);
        Dvar_SetBool(&swapD,false); Dvar_SetInt(&fpsD,85); device("player vid_restart",144,0,85);
        setup("seed","+set r_fullscreen 1"); device("prelauncher defaults",60,0,142,144);
        const int limits[][2]={{60,58},{75,75},{100,100},{120,120},{165,165},{240,240},{360,333},{540,500}};
        for(const auto& row:limits) {setup();device("direct",row[0],0,row[1]);}
        setup();device("unknown Hz",0,0,85);
        for(const char* path:{"existing","partial","legacy","backup","mixed","bad","autoexec","missing"}) {setup(path);device(path,144,0,85);}
        setup("clean","",nullptr,"existing");device("game tree profile",144,0,85);
        setup("bad/main/players");device("parent is file",144,0,85);
        setup("seed");Dvar_SetInt(&fpsD,288);Dvar_SetBool(&swapD,true);device("already saved pair",144,1,288);
        setup("existing");Dvar_SetBool(&swapD,true);Dvar_SetInt(&fpsD,30);device("legacy low + sync",144,1,0);
        setup("existing");Dvar_SetBool(&swapD,true);device("legacy 85 + sync",144,1,0);
        setup("existing");Dvar_SetBool(&swapD,true);device("legacy 85 above refresh",60,1,85);
        setup("seed","+set com_maxfps 30 +set r_swapInterval 1");Dvar_SetInt(&fpsD,30);Dvar_SetBool(&swapD,true);device("CLI low + sync",144,1,0);
        setup("seed","+set r_swapInterval 1 +set com_maxfps 240");Dvar_SetInt(&fpsD,240);Dvar_SetBool(&swapD,true);device("CLI high + sync",144,1,240);
        setup("seed","+set r_swapInterval 0 +set com_maxfps 0");Dvar_SetInt(&fpsD,0);device("explicit uncapped",144,0,0);
        setup();device("lower exclusive",144,0,58,60);
        for(const char* cmd:{"+SET COM_MaxFps 85","+seta r_swapinterval 0","+com_maxfps 85","+exec file.cfg","+set fs_homepath other","+set fs_game mod"}) {setup("seed",cmd);device(cmd,144,0,85);}
        setup("clean","","r_swapInterval=0");device("TwoFly",144,0,85);
        setup();Dvar_SetInt(&fpsD,125);device("chosen cap",144,0,125);
        setup();swapD.latched.boolean=true;device("pending choice",144,0,85);
        setup();fpsD.type=7;device("unknown type",144,0,85);
        setup();homeD.current.string="other";device("home mismatch",144,0,85);
        setup();denyBool=true;device("swap setter not needed",144,0,142);denyBool=false;
        setup();denyInt=true;device("setter refused cap",144,0,85);denyInt=false;
        dedicated=true;setup();device("server",144,0,85);dedicated=false;
        mac=true;setup();device("TwoFly Mac",144,0,85);mac=false;
        SetEnvironmentVariableA("COD2O_TEST_MACVSYNC","1");setup();device("Mac QA bypass",144,0,85);
    }
    fs::current_path(cwd);
    fs::remove_all(scratch);
    printf("%d checks, %d failed\n",checks,failures);return failures?1:0;
}