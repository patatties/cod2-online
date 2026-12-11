// CoD2 Online prelauncher: the player's own retail CD key (Peter, 2026-12-11: "Ja, CD-key in de PLAY-tab", like the CoD4 prelauncher).
//
// - Typed in five boxes on the PLAY tab (4 characters each, a pasted "XXXX-XXXX-XXXX-XXXX-XXXX" is spread over them).
// - Kept encrypted with DPAPI (CryptProtectData, current Windows user) in Documents\My Games\CoD2-Online\cdkey.dat; only this
//   Windows user on this PC can decrypt it.
// - Before a game client starts it is handed to the game exactly where the stock retail game keeps it after its own CD-key prompt:
//   the `codkey` value under HKLM\SOFTWARE\(WOW6432Node\)Activision\Call of Duty 2. Without admin rights Windows lets the (legacy,
//   unmanifested) game read and write that value through its UAC VirtualStore copy in HKCU, so that copy is written too.
//   Nothing is patched or bypassed: the game checks the key exactly as it does after its own prompt.
// - Never logged, never shown in a status line, never sent: Redact() also blanks the key itself (with or without dashes) in uploads.
#pragma once
#include "common.h"
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")

namespace cdkey {

static const int kGroups = 5, kGroupLen = 4, kLen = kGroups * kGroupLen;

static ws KeyFile() { return g_home + L"\\cdkey.dat"; }

// Upper case letters and digits only (dashes, spaces and other separators dropped).
static std::string Clean(const std::string& s) {
    std::string r;
    for (char c : s) { if (c >= 'a' && c <= 'z') r += (char)(c - 32); else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) r += c; }
    return r;
}
static bool Valid(const std::string& k) { return k.size() == (size_t)kLen && Clean(k) == k; }
static std::string Dashed(const std::string& k) {
    std::string r; for (size_t i = 0; i < k.size(); i++) { if (i && i % kGroupLen == 0) r += '-'; r += k[i]; } return r;
}
static void Wipe(std::string& s) { if (!s.empty()) SecureZeroMemory(&s[0], s.size()); s.clear(); }

static std::string Load() {
    std::string blob = ReadWholeFile(KeyFile(), 4096); if (blob.empty()) return std::string();
    DATA_BLOB in = {(DWORD)blob.size(), (BYTE*)&blob[0]}, out = {};
    std::string k;
    if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        k.assign((const char*)out.pbData, out.cbData); SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    }
    if (!Valid(k)) { Wipe(k); return std::string(); }
    return k;
}
static bool Save(const std::string& key) {
    if (key.empty()) { DeleteFileW(KeyFile().c_str()); return true; }
    if (!Valid(key)) return false;
    DATA_BLOB in = {(DWORD)key.size(), (BYTE*)key.data()}, out = {};
    if (!CryptProtectData(&in, L"CoD2 Online CD key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    bool ok = WriteWhole(KeyFile(), out.pbData, out.cbData); LocalFree(out.pbData);
    return ok;
}

// Writes the key as the game's own `codkey` value. Returns where it went (for the log: never the key itself), "" on failure.
static std::string GiveToGame(const std::string& key) {
    if (!Valid(key)) return std::string();
    auto put = [&](HKEY root, const ws& path, REGSAM extra) {
        HKEY k; if (RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE | extra, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
        ws v = W(key); bool ok = RegSetValueExW(k, L"codkey", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        SecureZeroMemory(&v[0], v.size() * sizeof(wchar_t)); RegCloseKey(k); return ok;
    };
    ws t = EnvVar(L"COD2O_TEST_ACTIVISION_REG");   // tests: a fake key under HKCU, as in the launcher
    if (!t.empty()) return put(HKEY_CURRENT_USER, t, 0) ? "test key" : "";
    std::string where;
    if (put(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Activision\\Call of Duty 2", KEY_WOW64_32KEY)) where = "HKLM";   // only with admin rights
    if (put(HKEY_CURRENT_USER, L"Software\\Classes\\VirtualStore\\MACHINE\\SOFTWARE\\WOW6432Node\\Activision\\Call of Duty 2", 0))
        where += where.empty() ? "VirtualStore" : " + VirtualStore";
    return where;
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
