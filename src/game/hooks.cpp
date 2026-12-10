#include "hooks.h"

#include <string.h>
#include <string>
#include <vector>

#include "cod2.h"
#include "../core/log.h"
#include "../core/patch.h"

namespace hooks {

namespace {
std::vector<Callback> g_svInit, g_clInit, g_comInitDone, g_frame;
std::vector<GfxCallback> g_gfxLoaded;
struct MenuScript { std::string name; MenuScriptHandler fn; };
std::vector<MenuScript> g_menuScripts;
std::string g_prefix;          // text prepended to the command line
char g_cmdline[8192];          // command line handed to the original Com_Init
uintptr_t g_origRunMenuScript = cod2::FN_UI_RUNMENUSCRIPT;

void run(std::vector<Callback>& list) {
    for (Callback cb : list) cb();
}

// ---- Com_Init(char* cmdline), cdecl
void __cdecl hook_Com_Init(const char* cmdline) {
    log_setConsoleReady(true);
    _snprintf_s(g_cmdline, sizeof(g_cmdline), _TRUNCATE, "%s%s", g_prefix.c_str(), cmdline ? cmdline : "");
    log_info("Com_Init command line: %s", g_cmdline);
    ((void(__cdecl*)(const char*))cod2::FN_COM_INIT)(g_cmdline);
    log_info("Com_Init done (%s)", cod2::isDedicated() ? "dedicated server" : "client");
    run(g_comInitDone);
}

void __cdecl hook_SV_Init() {
    run(g_svInit);
    ((void(__cdecl*)())cod2::FN_SV_INIT)();
}

void __cdecl hook_CL_Init() {
    run(g_clInit);
    ((void(__cdecl*)())cod2::FN_CL_INIT)();
}

void __cdecl hook_Com_Frame() {
    run(g_frame);
    ((void(__cdecl*)())cod2::FN_COM_FRAME)();
}

int __cdecl hook_LoadGfx() {
    int ret = ((int(__cdecl*)())cod2::FN_LOAD_GFX)();
    HMODULE gfx = *(HMODULE*)cod2::VAR_GFX_MODULE;
    if (!gfx) {
        log_error("renderer DLL handle not found after load");
        return ret;
    }
    log_info("renderer loaded at 0x%08X", (unsigned)(uintptr_t)gfx);
    for (GfxCallback cb : g_gfxLoaded) cb(gfx);
    return ret;
}

// ---- UI_RunMenuScript(char** args @ ecx)
// Peeks the next token; if a module registered it, the module handles it, otherwise the
// original function runs. Tokenisation follows the engine: skip whitespace, then a quoted
// token or a run up to the next whitespace. The menu parser stores every script token quoted
// (`"uiScript" "steamRefresh" ;`, seen 2026-12-10), so the quotes must be stripped here.
bool __cdecl dispatchMenuScript(char** args) {
    if (!args || !*args || g_menuScripts.empty()) return false;
    const char* p = *args;
    while (*p && (unsigned char)*p <= ' ') p++;
    const char* start = p;
    size_t len;
    if (*p == '"') {
        start = ++p;
        while (*p && *p != '"') p++;
        len = (size_t)(p - start);
        if (*p == '"') p++;
    } else {
        while (*p && (unsigned char)*p > ' ' && *p != ';') p++;
        len = (size_t)(p - start);
    }
    if (!len) return false;
    for (MenuScript& s : g_menuScripts) {
        if (s.name.size() == len && _strnicmp(s.name.c_str(), start, len) == 0) {
            *args = (char*)p;
            if (!s.fn(args)) log_error("menu script '%s' failed", s.name.c_str());
            return true;
        }
    }
    return false;
}

__declspec(naked) void hook_UI_RunMenuScript() {
    __asm {
        pushad
        push ecx
        call dispatchMenuScript
        add esp, 4
        test al, al
        popad                  // popad does not change flags
        jnz handled
        jmp dword ptr [g_origRunMenuScript]  // tail call: ecx and return address untouched
    handled:
        ret
    }
}
}  // namespace

void onSvInit(Callback cb) { g_svInit.push_back(cb); }
void onClInit(Callback cb) { g_clInit.push_back(cb); }
void onComInitDone(Callback cb) { g_comInitDone.push_back(cb); }
void onFrame(Callback cb) { g_frame.push_back(cb); }
void onGfxLoaded(GfxCallback cb) { g_gfxLoaded.push_back(cb); }
void prependCommandLine(const char* text) { g_prefix += text; }
void addMenuScript(const char* name, MenuScriptHandler handler) { g_menuScripts.push_back({name, handler}); }

bool install() {
    bool ok = true;
    ok &= patch::call("Com_Init", cod2::CALL_COM_INIT, (void*)hook_Com_Init, cod2::FN_COM_INIT);
    ok &= patch::call("SV_Init", cod2::CALL_SV_INIT, (void*)hook_SV_Init, cod2::FN_SV_INIT);
    ok &= patch::call("CL_Init", cod2::CALL_CL_INIT, (void*)hook_CL_Init, cod2::FN_CL_INIT);
    ok &= patch::call("Com_Frame", cod2::CALL_COM_FRAME, (void*)hook_Com_Frame, cod2::FN_COM_FRAME);
    ok &= patch::call("LoadGfx", cod2::CALL_LOAD_GFX, (void*)hook_LoadGfx, cod2::FN_LOAD_GFX);
    ok &= patch::call("UI_RunMenuScript", cod2::CALL_UI_RUNMENUSCRIPT, (void*)hook_UI_RunMenuScript,
                      cod2::FN_UI_RUNMENUSCRIPT);
    return ok;
}

}  // namespace hooks
