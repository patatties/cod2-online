// Play mode decision (docs\LAUNCHER.md, "Play modes"). Pure logic, no system access: the launcher gathers the
// inputs (registry, processes, files), ChooseMode decides. Tested via --detect-only with faked inputs.
//
// Legitimate ownership paths only (we never bypass copy protection):
//   steam: Steam running + logged in + CoD2 (AppID 2630) in the library -> the Steam exe; its own SteamStub DRM is the
//          final ownership check (the launcher falls back when it refuses, see launcher.cpp).
//   lan:   the official, unmodified retail 1.3 exe (SHA-256 checked) with the player's OWN CD key, entered in the
//          game's stock CD-key prompt or in the prelauncher's PLAY tab, and kept in the registry (codkey) and in our own
//          cdkey.dat. LAN / direct IP only, no Steam.
//   none:  neither -> a message, nothing is started.
#pragma once
#include <string>

namespace mode {

enum Forced { kAuto = 0, kForceSteam = 1, kForceLan = 2 };
enum Outcome {
    kSteam,     // start the Steam exe, COD2ONLINE_MODE=steam
    kLan,       // start the retail exe, COD2ONLINE_MODE=lan
    kAskLan,    // no usable Steam, retail exe available but no CD key stored yet: ask the user (own key?) first
    kNone,      // nothing usable: explain, start nothing
};

struct Inputs {
    Forced forced = kAuto;
    bool haveSteamExe = false;    // Steam (SteamStub-wrapped) CoD2MP_s.exe in the game dir
    bool haveRetailExe = false;   // official retail 1.3 exe (hash-checked) in the game dir
    bool steamRunning = false;    // HKCU\Software\Valve\Steam\ActiveProcess pid is a live steam.exe
    bool steamLoggedIn = false;   // ActiveProcess\ActiveUser != 0
    bool ownsApp = false;         // Steam\Apps\2630 key or appmanifest_2630.acf (heuristic; the DRM decides)
    bool cdKeyStored = false;     // the game's codkey registry value exists (presence only, never read), or cdkey.dat has a key
};

struct Decision { Outcome outcome; std::string reason; };

inline Decision ChooseMode(const Inputs& in) {
    if (in.forced == kForceSteam)
        return in.haveSteamExe ? Decision{kSteam, "--steam"} : Decision{kNone, "--steam: no Steam CoD2MP_s.exe in the game folder"};
    if (in.forced == kForceLan)
        return in.haveRetailExe ? Decision{kLan, "--lan"} : Decision{kNone, "--lan: no official retail 1.3 exe in the game folder"};
    bool steamOk = in.steamRunning && in.steamLoggedIn && in.ownsApp;
    if (in.haveSteamExe && steamOk) return {kSteam, "Steam running, logged in, AppID 2630 in the library"};
    std::string why = !in.haveSteamExe ? "no Steam exe" : !in.steamRunning ? "Steam not running"
                    : !in.steamLoggedIn ? "Steam not logged in" : "AppID 2630 not in the Steam library";
    if (!in.haveRetailExe) return {kNone, why + ", no retail exe"};
    if (in.cdKeyStored) return {kLan, why + ", retail exe + CD key stored"};
    return {kAskLan, why + ", retail exe, no CD key stored yet"};
}

inline const char* Name(Outcome o) {
    switch (o) {
    case kSteam: return "steam";
    case kLan: return "lan";
    case kAskLan: return "ask-lan";
    default: return "none";
    }
}

}  // namespace mode
