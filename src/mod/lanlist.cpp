// LAN list waits for slow hosts (fix 46).
//
// The stock server browser ends a LAN refresh (UI_DoServerRefresh) as soon as every server it knows has answered its
// ping. A server on a cable, or on the player's own PC, answers the broadcast within a millisecond and the ping one frame
// later, so the refresh ended 20-50 ms after the broadcast. A host whose answer takes longer - a Mac or a laptop on Wi-Fi,
// whose radio saves power and gets broadcasts only at the access point's next beacon (100-300 ms) - answered after that,
// was never pinged and so never listed (the browser lists LAN servers only after a ping). Alone on the LAN such a host did
// show up, because the stock code waits for the first answer. Measured on Windows with two fake servers that answer at
// once and after 150 ms: the slow one is listed when it is alone (pinged at +160/+176 ms) and never next to the fast one.
//
// What this module does, only for LAN refreshes (internet and favourites are unchanged):
//   * the refresh stays open until kWindowMs after the broadcast; servers that answer late are pinged and listed, and the
//     list shows what has answered so far while it waits (UI_BuildServerDisplayList(2), as the stock end does);
//   * the broadcast is sent again at +300 and +700 ms through the game's own send loop (Wi-Fi drops a broadcast now and
//     then); the servers already found stay in the list, a second answer of a known server is ignored by the engine.
// COD2O_LANLIST=0 turns it off (A/B tests).
#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>

namespace mod_lanlist {
namespace {

constexpr uintptr_t FN_UI_DOSERVERREFRESH = 0x00539490;  // void (), every UI frame; starts with mov eax, [refreshActive]
constexpr uintptr_t AT_STOP_CHECK = 0x00539515;          // test esi (wait), esi; jne keep; mov eax, 2 (-> build + stop)
constexpr uintptr_t RESUME_STOP = 0x0053951E;            // call UI_BuildServerDisplayList (eax 2); call UI_StopServerRefresh
constexpr uintptr_t RESUME_KEEP = 0x00539528;            // xor eax, eax; pop esi; jmp UI_BuildServerDisplayList (eax 0)
constexpr uintptr_t CALL_LAN_CBUF = 0x00539697;          // UI_StartServerRefresh, LAN: Cbuf_AddText("localservers\n")
constexpr uintptr_t FN_CBUF_ADDTEXT = 0x004214C0;        // void (const char*) cdecl
constexpr uintptr_t FN_BUILD_DISPLAY_LIST = 0x005365C0;  // void (int force @ eax); 2 = update without the 1 s throttle
constexpr uintptr_t FN_CL_LOCALSERVERS = 0x00411A90;     // CL_LocalServers_f: reset the LAN list, then 2 x 4 broadcasts
constexpr uintptr_t CL_LOCALSERVERS_SEND = 0x00411B1C;   // ... its send loop (after the reset), ebp frame of 0x20 bytes
constexpr uintptr_t UI_DC_PTR = 0x005DCB10;              // UiContext*; realTime at +4
constexpr uintptr_t UI_NETSOURCE_PTR = 0x0196FFEC;       // dvar_t* ui_netSource; integer at +8 (0 = LAN)
constexpr uintptr_t REFRESH_ACTIVE = 0x019800D4;         // uiInfo.serverStatus.refreshActive
constexpr uintptr_t NUM_LOCAL_SERVERS = 0x0068A540;      // cls.numlocalservers
constexpr int kWindowMs = 1500;
constexpr int kResendMs[2] = {300, 700};

int g_start;      // realTime of the LAN refresh's broadcast, 0 = none open
int g_resent;     // broadcasts sent again in this refresh
bool g_kept;      // the stop was held back at least once
uintptr_t g_resumeEntry = FN_UI_DOSERVERREFRESH + 5;
uintptr_t g_refreshActive = REFRESH_ACTIVE;
uintptr_t g_resumeStop = RESUME_STOP;
uintptr_t g_resumeKeep = RESUME_KEEP;
uintptr_t g_buildList = FN_BUILD_DISPLAY_LIST;
uintptr_t g_cbufAddText = FN_CBUF_ADDTEXT;
uintptr_t g_sendLoop = CL_LOCALSERVERS_SEND;

int realTime() { return *(int*)(*(uintptr_t*)UI_DC_PTR + 4); }
bool lanSource() {
    uintptr_t d = *(uintptr_t*)UI_NETSOURCE_PTR;
    return d && *(int*)(d + 8) == 0;
}

// CL_LocalServers_f's send loop on a frame like its own, without the list reset before it. It returns to our caller
// through its own epilogue (pop edi, esi, ebx; mov esp, ebp; pop ebp; ret).
__declspec(naked) void broadcastAgain() {
    __asm {
        push ebp
        mov ebp, esp
        sub esp, 0x20
        push ebx
        push esi
        push edi
        jmp dword ptr [g_sendLoop]
    }
}

void __cdecl onLanRefreshStart() {
    g_start = realTime();
    if (!g_start) g_start = 1;
    g_resent = 0;
    g_kept = false;
}

void __cdecl onRefreshFrame() {
    if (!g_start || !*(int*)REFRESH_ACTIVE || !lanSource()) return;
    if (g_resent < 2 && realTime() - g_start >= kResendMs[g_resent]) {
        ++g_resent;
        broadcastAgain();
    }
}

// true: hold the stock stop back (LAN refresh younger than kWindowMs)
bool __cdecl keepOpen() {
    if (!g_start) return false;
    int age = realTime() - g_start;
    if (lanSource() && age >= 0 && age < kWindowMs) {
        g_kept = true;
        return true;
    }
    log_info("lanlist: LAN refresh ends after %d ms with %d server(s) (broadcast sent %d time(s)%s)", age,
             *(int*)NUM_LOCAL_SERVERS, 1 + g_resent, g_kept ? "" : ", nothing held back");
    g_start = 0;
    return false;
}

__declspec(naked) void hookRefreshEntry() {  // at UI_DoServerRefresh: mov eax, [refreshActive]
    __asm {
        pushad
        call onRefreshFrame
        popad
        mov eax, g_refreshActive
        mov eax, [eax]
        jmp dword ptr [g_resumeEntry]
    }
}

__declspec(naked) void hookStopCheck() {  // at test esi, esi; jne keep; mov eax, 2
    __asm {
        test esi, esi
        jnz keep                // stock: no server known yet, keep waiting
        pushad
        call keepOpen
        test al, al
        popad                   // popad does not change flags
        jnz show
        mov eax, 2
        jmp dword ptr [g_resumeStop]
    show:
        mov eax, 2
        call dword ptr [g_buildList]
    keep:
        jmp dword ptr [g_resumeKeep]
    }
}

__declspec(naked) void hookLanCbuf() {  // replaces call Cbuf_AddText("localservers\n") in UI_StartServerRefresh
    __asm {
        pushad
        call onLanRefreshStart
        popad
        jmp dword ptr [g_cbufAddText]
    }
}

}  // namespace

void install() {
    char v[8] = {0};
    if (GetEnvironmentVariableA("COD2O_LANLIST", v, sizeof v) && v[0] == '0') {
        log_info("lanlist: off (COD2O_LANLIST=0)");
        return;
    }
    static const unsigned char entry[5] = {0xA1, 0xD4, 0x00, 0x98, 0x01};       // mov eax, [0x019800D4]
    static const unsigned char stop[5] = {0x85, 0xF6, 0x75, 0x0F, 0xB8};        // test esi, esi; jne +0F; mov eax, ...
    static const unsigned char stopTail[10] = {0xE8, 0x9D, 0xD0, 0xFF, 0xFF, 0xE8, 0xE8, 0xFE, 0xFF, 0xFF};
    static const unsigned char keepTail[3] = {0x33, 0xC0, 0x5E};                 // xor eax, eax; pop esi
    static const unsigned char prologue[9] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x20, 0x53, 0x56, 0x57};
    static const unsigned char sendStart[3] = {0x8D, 0x55, 0xE0};                // lea edx, [ebp-0x20]
    // All or nothing (a partial set would only fall back to the stock behaviour, but keep it clean). The code the hooks
    // jump back into or call is checked too; a site that differs is reported through patch::bytes, which logs it and
    // counts it as a failed patch (self-test).
    struct Site { const char* name; uintptr_t at; const unsigned char* bytes; size_t len; };
    const Site sites[] = {{"LAN refresh frame", FN_UI_DOSERVERREFRESH, entry, sizeof entry},
                          {"LAN refresh stop check", AT_STOP_CHECK, stop, sizeof stop},
                          {"LAN refresh stop path", RESUME_STOP, stopTail, sizeof stopTail},
                          {"LAN refresh keep path", RESUME_KEEP, keepTail, sizeof keepTail},
                          {"CL_LocalServers_f prologue", FN_CL_LOCALSERVERS, prologue, sizeof prologue},
                          {"CL_LocalServers_f send loop", CL_LOCALSERVERS_SEND, sendStart, sizeof sendStart}};
    bool all = true;
    if (patch::relTarget(CALL_LAN_CBUF) != FN_CBUF_ADDTEXT) {
        all = false;
        patch::call("LAN refresh start", CALL_LAN_CBUF, (void*)hookLanCbuf, FN_CBUF_ADDTEXT);  // fails: logged and counted
    }
    for (const Site& s : sites) {
        if (patch::matches(s.at, s.bytes, s.len)) continue;
        all = false;
        patch::bytes(s.name, s.at, s.bytes, s.bytes, s.len);
    }
    if (!all) {
        log_error("lanlist: unexpected code at the server browser sites, not applied");
        return;
    }
    bool ok = patch::call("LAN refresh start", CALL_LAN_CBUF, (void*)hookLanCbuf, FN_CBUF_ADDTEXT);
    ok &= patch::jmp("LAN refresh stop check", AT_STOP_CHECK, stop, (void*)hookStopCheck);
    ok &= patch::jmp("LAN refresh frame", FN_UI_DOSERVERREFRESH, entry, (void*)hookRefreshEntry);
    log_info("lanlist: LAN refresh waits %d ms for slow hosts, broadcast again at +%d/+%d ms%s", kWindowMs, kResendMs[0],
             kResendMs[1], ok ? "" : " (some patches failed)");
}

}  // namespace mod_lanlist
