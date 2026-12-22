// Test hook: drives the join menus of a match into the spawned 3D world without any input (FIXES #32). Made for
// measuring real in-game fps on a machine where nobody can click (a Mac driven from a shell, Wine).
//
// Enable: environment variable COD2O_TESTMENU=1. Anything else: no frame callback, no overhead, no log lines.
//
// After "+map <map>" the client sits in the script menu serverinfo_<gametype> ("Click to Continue"). The stock GSC
// (maps/mp/gametypes/_menus.gsc) then goes, one script menu response at a time:
//   serverinfo_*  "close"          -> team_*     "allies"   -> weapon_*   <sniper rifle>   -> the player spawns
// The hook sends those responses with the engine's own client command "openScriptMenu <menu> <response>" (handler exe
// 0x410920, what a menu click's scriptMenuResponse does): the server cannot tell it from a click. No key, mouse or
// focus is involved, so it also works in the normal (not offscreen) mode.
//
// The handler ignores the command until the menu has been painted once, so a menu is answered after it has been open
// for kSettleMs, and again every kRetryMs while it stays open. The command goes through the engine's command buffer:
// while a "wait" or a cfg is still running from that buffer, the response waits behind it.
//
// Log lines: "testmenu: ..." - enabled, one per answered menu, "in game (spawned)". After that the hook is done.
//
// recordstart (bench.cpp) uses the same answers through start(): once, for the record server it just started (allies,
// on mp_toujane the Scoped Lee-Enfield of weapon_british). That run gives up after kStartLimitMs without a spawn, so a
// team menu the player opens later himself is never answered for him.
#include <windows.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"

namespace mod_testmenu {

// Times are paired with a frame count: one long frame (loading, shader compiles) must not count as "open long
// enough" or as "no reaction" - a second serverinfo "close" would open the team menu again.
static const DWORD kSettleMs = 300;
static const int   kSettleFrames = 3;
static const DWORD kRetryMs = 2000;
static const int   kRetryFrames = 20;
static const DWORD kSpawnedMs = 1000;   // no join menu for this long after the weapon choice = in the game
static const int   kMaxAttempts = 10;   // per menu
static const int   kLoggedRetries = 3;
static const DWORD kStartLimitMs = 120000;   // start(): give up without a spawn after this long

enum Kind { NONE, SERVERINFO, TEAM, WEAPON };

static bool  g_done = false;
static bool  g_registered = false;   // frame callback attached
static DWORD g_deadline = 0;         // start(): GetTickCount() limit, 0 = none (COD2O_TESTMENU=1)
static bool  g_weaponAnswered = false;
static char  g_menu[64] = "";    // the join menu being handled, "" = none open
static int   g_attempts = 0;     // responses sent to g_menu
static DWORD g_since = 0;        // tick of the last change: menu opened/closed, or response sent
static int   g_frames = 0;       // frames since then

static Kind kindOf(const char* name) {
    if (strncmp(name, "serverinfo_", 11) == 0) return SERVERINFO;
    if (strncmp(name, "team_", 5) == 0) return TEAM;
    if (strncmp(name, "weapon_", 7) == 0) return WEAPON;
    return NONE;
}

static const char* responseFor(Kind kind, const char* name) {
    if (kind == SERVERINFO) return "close";
    if (kind == TEAM) return "allies";
    if (strcmp(name, "weapon_american") == 0) return "springfield_mp";
    if (strcmp(name, "weapon_russian") == 0) return "mosin_nagant_sniper_mp";
    if (strcmp(name, "weapon_german") == 0) return "kar98k_sniper_mp";
    return "enfield_scope_mp";   // weapon_british
}

// The name becomes part of a console command: letters, digits and '_' only.
static bool plainName(const char* name) {
    for (const char* c = name; *c; c++)
        if (!isalnum((unsigned char)*c) && *c != '_') return false;
    return strlen(name) < sizeof(g_menu);
}

// The topmost open join menu.
static Kind findJoinMenu(char* dc, const char** name) {
    char* stack[menu::MAX_OPEN_MENUS];
    for (int i = menu::openMenus(dc, stack, menu::MAX_OPEN_MENUS) - 1; i >= 0; i--) {
        const char* n = menu::menuName(stack[i]);
        Kind kind = n ? kindOf(n) : NONE;
        if (kind != NONE && plainName(n)) {
            *name = n;
            return kind;
        }
    }
    return NONE;
}

static void track(const char* name, DWORD now) {
    strncpy_s(g_menu, sizeof(g_menu), name, _TRUNCATE);
    g_attempts = 0;
    g_since = now;
    g_frames = 0;
}

static void answer(Kind kind, DWORD now) {
    const char* response = responseFor(kind, g_menu);
    char cmd[160];
    _snprintf_s(cmd, sizeof(cmd), _TRUNCATE, "openScriptMenu %s %s\n", g_menu, response);
    cod2::Cbuf_AddText(cmd);
    g_attempts++;
    g_since = now;
    g_frames = 0;
    if (g_attempts > 1) {
        if (g_attempts <= 1 + kLoggedRetries) log_info("testmenu: retry openScriptMenu %s %s", g_menu, response);
        return;
    }
    if (kind == SERVERINFO) log_info("testmenu: server menu '%s' answered (%s)", g_menu, response);
    else if (kind == TEAM) log_info("testmenu: team menu answered (%s)", response);
    else log_info("testmenu: weapon menu '%s' answered (%s)", g_menu, response);
    if (kind == WEAPON) g_weaponAnswered = true;
}

static void frame() {
    if (g_done || cod2::isDedicated()) return;
    DWORD now = GetTickCount();
    if (g_deadline && (int)(now - g_deadline) > 0) {
        log_info("testmenu: no spawn within %u s, stopped answering menus", (unsigned)(kStartLimitMs / 1000));
        g_done = true;
        g_deadline = 0;
        return;
    }
    if (*(volatile int*)cod2::VAR_CLIENT_STATE != cod2::CLIENT_STATE_ACTIVE) {   // not in a match (yet): start over
        g_weaponAnswered = false;
        track("", now);
        return;
    }
    char* dc = menu::displayContext();
    if (!dc) return;
    const char* name = "";
    Kind kind = findJoinMenu(dc, &name);
    if (strcmp(name, g_menu) != 0) track(name, now);
    g_frames++;
    DWORD elapsed = now - g_since;

    if (kind == NONE) {
        if (g_weaponAnswered && elapsed >= kSpawnedMs && g_frames >= kSettleFrames) {
            log_info("testmenu: in game (spawned)");
            g_done = true;
            g_deadline = 0;
        }
        return;
    }
    bool due = g_attempts == 0 ? elapsed >= kSettleMs && g_frames >= kSettleFrames
                               : elapsed >= kRetryMs && g_frames >= kRetryFrames;
    if (!due) return;
    if (g_attempts >= kMaxAttempts) {
        log_error("testmenu: menu '%s' still open after %d responses, giving up", g_menu, g_attempts);
        g_done = true;
        return;
    }
    answer(kind, now);
}

static void attach() {
    if (g_registered) return;
    hooks::onFrame(frame);
    g_registered = true;
}

void install() {
    char env[8];
    if (GetEnvironmentVariableA("COD2O_TESTMENU", env, sizeof(env)) != 1 || env[0] != '1') return;
    if (patch::dryRun()) return;   // self-test: runs inside DllMain and exits
    log_info("testmenu: enabled (COD2O_TESTMENU=1)");
    attach();
}

// Called from the recordstart console command (inside the command buffer, never from a frame callback: the frame
// callback list must not grow while it is being run).
void start() {
    if (patch::dryRun()) return;
    g_done = false;
    g_weaponAnswered = false;
    track("", GetTickCount());
    g_deadline = GetTickCount() + kStartLimitMs;
    log_info("testmenu: answering the join menus for recordstart (allies, scoped sniper rifle)");
    attach();
}

}  // namespace mod_testmenu
