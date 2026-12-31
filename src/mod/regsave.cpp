// Mac: Wine's save of the registry stays out of play (FIXES #50).
//
// The hitch: about 30 s after the start one frame takes 35-70 ms. With HOST and JOIN in TwoFly the game goes straight into
// a map, so the player sees it in every session.
//
// Cause (Wine 12.0-rc2 of Mach9 v0.8.1, server/registry.c; the same code is in Wine's own newest source): the Wine server
// writes the registry to disk 30 s after its start and then every 30 s, if something changed. It has one thread and answers
// no program while it writes: 3-4 MB of text. Every frame asks it something, so the frame of that moment waits. The first
// save always writes everything, also when nothing changed: the server marks each key it reads at its own start as changed
// (key_init), and nothing takes those marks off. So it does not help to keep the registry the same, and a program cannot ask for
// the save at a better moment (RegFlushKey does nothing).
//
// What we do: the server writes a new file next to the old one and then renames it. If it cannot make that file, it stops
// at once, changes nothing, and tries again 30 s later. So in a map we take away the right to make files in that folder
// for the moment of the save, half a second in every 30 s, and give it back. The save then happens as always at the first
// turn out of play: a menu, a loading map, or the end of the game (the server saves when its last program has ended).
//
// Nothing can be left behind for long: the right comes back at the end of the window, when the process ends (atExit), by
// the launcher when the game was killed inside a window (launcher.cpp RepairRegistryFolder), and at the next start by the
// launcher and here. With the right gone Wine starts and runs as always, it only cannot save.
//
// COD2O_REGSAVE=0: test switch, off (Wine saves in play, the old behaviour).
#include <windows.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/regfolder.h"
#include "../game/cod2.h"

namespace mod_regsave {

static regfolder::Keeper g_keeper;

static bool inPlay() { return *(volatile int*)cod2::VAR_CLIENT_STATE == cod2::CLIENT_STATE_ACTIVE; }

// The game keeps the CD key in the registry (our own copy is cdkey.dat). A key that is not on disk yet goes there with the
// next save, in play or not. Only the time of the change is looked at, never the key.
static bool cdKeyOnDisk() {
    HKEY key;
    FILETIME changed = {};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Activision\\Call of Duty 2", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return true;
    LSTATUS e = RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &changed);
    RegCloseKey(key);
    return e == ERROR_SUCCESS && regfolder::ticks(changed) <= g_keeper.folder.lastSave();
}

static void held(long windows, double ms) {
    if (windows == 1 || windows % 20 == 0)
        log_quiet("registry save: kept out of play, %ld time(s) so far (folder closed for %.1f s in all)", windows, ms / 1000);
}

static DWORD WINAPI thread(void*) {
    g_keeper.run();
    return 0;
}

void install() {
    if (patch::dryRun() || !regfolder::onMac()) return;
    char env[8];
    if (GetEnvironmentVariableA("COD2O_REGSAVE", env, sizeof(env)) == 1 && env[0] == '0') {
        log_info("registry save: not kept out of play (COD2O_REGSAVE=0)");
        return;
    }
    bool writable = true;
    if (!g_keeper.folder.open() || !g_keeper.folder.read(&writable)) {
        log_error("registry save: Wine's registry folder cannot be opened (error %lu); Wine saves in play", GetLastError());
        return;
    }
    if (!writable) log_info("registry save: the folder was read-only, %s", g_keeper.folder.setWritable(true) ? "writable again" : "not repaired");
    g_keeper.inPlay = inPlay;
    g_keeper.mayHold = cdKeyOnDisk;
    g_keeper.held = held;
    HANDLE t = CreateThread(NULL, 0, thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    log_info("registry save: %s", t ? "kept out of play (Mac)" : "no thread, Wine saves in play");
}

// From DllMain when the process ends: the thread is gone already, perhaps in the middle of a window.
void atExit() {
    if (g_keeper.closed) g_keeper.open();
}

void selfTest() {
    struct Case { double now, base, from, to; };
    static const Case kCases[] = {
        {5000, 0, 29600, 30104},                // the first save after the start
        {29900, 0, 29600, 30104},               // inside that window
        {30200, 0, 59600, 60108},               // past it: the next one
        {3701000, 100000, 3729600, 3730584},    // an hour in which there was nothing to save
    };
    int bad = 0;
    for (const Case& c : kCases) {
        const regfolder::Window w = regfolder::nextSave(c.now, c.base);
        if (w.from != c.from || w.to != c.to) {
            log_error("self-test: registry save window at %.0f: %.0f-%.0f instead of %.0f-%.0f", c.now, w.from, w.to, c.from, c.to);
            bad++;
        }
    }
    if (!bad) log_info("self-test: registry save windows ok (Mac only: %s here)", regfolder::onMac() ? "on" : "off");
}

}  // namespace mod_regsave
