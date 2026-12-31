// CoD2 Online prelauncher: the player's own retail CD key (Peter, 2026-12-11: "Ja, CD-key in de PLAY-tab", like the CoD4 prelauncher).
//
// - Typed in five boxes on the PLAY tab (4 characters each, a pasted "XXXX-XXXX-XXXX-XXXX-XXXX" is spread over them).
// - Kept encrypted in Documents\My Games\CoD2-Online\cdkey.dat (src\core\cdkeystore.h, shared with the mod and the launcher).
//   The mod offers it to the game at every LAN start and puts a key that the game accepted there itself.
// - An older mod (a pinned version) reads the key only where the stock retail game keeps it after its own CD-key prompt: the
//   `codkey` value under HKLM\SOFTWARE\(WOW6432Node\)Activision\Call of Duty 2. Without admin rights Windows lets the (legacy,
//   unmanifested) game read and write that value through its UAC VirtualStore copy in HKCU. So a LAN start still puts the key
//   there when the game has none, and never over a key that the game may have accepted (cdkeystore::handOver).
//   Nothing is patched or bypassed: the game checks the key exactly as it does after its own prompt.
// - A start in Steam mode does not touch the key: that one belongs to Steam.
// - Never logged, never shown in a status line, never sent: Redact() also blanks the key itself (with or without dashes) in uploads.
#pragma once
#include "common.h"
#include "../../src/core/cdkeystore.h"

namespace cdkey {

static const int kGroups = 5, kGroupLen = 4, kLen = (int)cdkeystore::kLen;

static ws KeyFile() { return cdkeystore::keyFile(g_home); }
static std::string Clean(const std::string& s) { return cdkeystore::clean(s); }
static bool Valid(const std::string& k) { return cdkeystore::valid(k); }
static std::string Dashed(const std::string& k) {
    std::string r; for (size_t i = 0; i < k.size(); i++) { if (i && i % kGroupLen == 0) r += '-'; r += k[i]; } return r;
}
static void Wipe(std::string& s) { cdkeystore::wipe(s); }
static std::string Load() { return cdkeystore::load(g_home).key; }
static bool Save(const std::string& key) { return cdkeystore::save(g_home, key); }
// The game refused the key that is in cdkey.dat now, at the last LAN start.
static bool Refused() { return cdkeystore::verdict(g_home) == cdkeystore::Verdict::Refused; }

// Will the launcher start the Steam exe? Its rule (mode.h) with what is known here: the last --steam / --lan wins, else Steam when usable.
static bool SteamStart(const std::vector<ws>& args, bool steamUsable) {
    bool steam = steamUsable;
    for (auto& a : args) { if (a == L"--steam") steam = true; else if (a == L"--lan") steam = false; }
    return steam;
}

// Where the game looks for its key. Tests: COD2O_TEST_ACTIVISION_REG = a fake key under HKCU, as in the launcher and the mod.
struct Place { HKEY root; ws path; REGSAM extra; const char* name; };
static std::vector<Place> Places() {
    ws t = EnvVar(L"COD2O_TEST_ACTIVISION_REG");
    if (!t.empty()) return {{HKEY_CURRENT_USER, t, 0, "test key"}};
    if (!EnvVar(L"COD2ONLINE_HOME").empty()) return {};   // a test folder never touches the player's real key
    return {{HKEY_LOCAL_MACHINE, L"SOFTWARE\\Activision\\Call of Duty 2", KEY_WOW64_32KEY, "HKLM"},   // written only with admin rights
            {HKEY_CURRENT_USER, L"Software\\Classes\\VirtualStore\\MACHINE\\SOFTWARE\\WOW6432Node\\Activision\\Call of Duty 2", 0, "VirtualStore"}};
}
// What the registry has, next to this key.
static cdkeystore::Registry InRegistry(const std::string& key) {
    bool any = false, other = false;
    for (auto& p : Places()) {
        HKEY k; char v[64] = {}; DWORD sz = sizeof v - 1, ty = 0;
        if (RegOpenKeyExW(p.root, p.path.c_str(), 0, KEY_QUERY_VALUE | p.extra, &k) != ERROR_SUCCESS) continue;
        LSTATUS e = RegQueryValueExA(k, "codkey", nullptr, &ty, (BYTE*)v, &sz); RegCloseKey(k);
        if ((e == ERROR_SUCCESS && sz > 1) || e == ERROR_MORE_DATA) { any = true; if (e != ERROR_SUCCESS || key != v) other = true; }
        SecureZeroMemory(v, sizeof v);
    }
    return !any ? cdkeystore::Registry::Empty : other ? cdkeystore::Registry::Other : cdkeystore::Registry::Same;
}
// Writes the key as the game's own `codkey` value. Returns where it went (for the log: never the key itself), "" on failure.
static std::string GiveToGame(const std::string& key) {
    std::string where; if (!Valid(key)) return where;
    for (auto& p : Places()) {
        HKEY k; if (RegCreateKeyExW(p.root, p.path.c_str(), 0, nullptr, 0, KEY_SET_VALUE | p.extra, nullptr, &k, nullptr) != ERROR_SUCCESS) continue;
        ws v = W(key); bool ok = RegSetValueExW(k, L"codkey", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        SecureZeroMemory(&v[0], v.size() * sizeof(wchar_t)); RegCloseKey(k);
        if (ok) where += (where.empty() ? "" : " + ") + std::string(p.name);
    }
    return where;
}
// Before a LAN game starts (StartSession).
static void PutInRegistry() {
    std::string k = Load(); if (k.empty() || Places().empty()) { Wipe(k); return; }
    if (cdkeystore::handOver(cdkeystore::verdict(g_home), InRegistry(k))) {
        std::string where = GiveToGame(k);
        Log(where.empty() ? "CD key: could not be put in the registry" : "CD key: put in the registry for an older mod (%s)", where.c_str());
    }
    Wipe(k);
}

// Blanks the key (plain and dashed) in text that leaves the PC. Called by Redact().
static void Scrub(std::string& text) {
    std::string k = Load(); if (k.empty()) return;
    std::string forms[] = {k, Dashed(k)};
    for (auto& f : forms) {
        std::string lt = text, lf = f;
        for (auto& c : lt) if (c >= 'a' && c <= 'z') c -= 32;
        for (size_t p = 0; (p = lt.find(lf, p)) != std::string::npos;) { text.replace(p, f.size(), "[CD key]"); lt.replace(p, f.size(), "[CD key]"); p += 8; }
        Wipe(f);
    }
    Wipe(k);
}

}  // namespace cdkey
