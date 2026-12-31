#pragma once
// The player's own retail CD key, remembered in one place: My Games\CoD2-Online\cdkey.dat. Header only, Win32 only: used by
// the mod (src/mod/cdkey.cpp), the launcher and the prelauncher. See docs\PRELAUNCHER.md "CD key".
//
//  * cdkey.dat holds the 20 characters, encrypted with DPAPI: only this Windows user on this PC can read them.
//  * cdkey.verdict holds what the game said about the key in cdkey.dat: "accepted" or "refused", and a checksum of the
//    encrypted file. Another key makes another file, so an old verdict never counts for a new key, whoever saved it.
//  * The game checks every key itself, at every start. Nothing here checks one, and a verdict is never shown to the game.
//  * A key is never logged. Callers wipe their copies.
#include <windows.h>
#include <wincrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#pragma comment(lib, "crypt32.lib")

namespace cdkeystore {

constexpr size_t kLen = 20;

inline void wipe(std::string& s) {
    if (!s.empty()) SecureZeroMemory(&s[0], s.size());
    s.clear();
}
// Upper case letters and digits only (dashes, spaces and other separators dropped).
inline std::string clean(const std::string& s) {
    std::string r;
    for (char c : s) {
        if (c >= 'a' && c <= 'z') r += (char)(c - 32);
        else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) r += c;
    }
    return r;
}
// The form only: 20 characters. Whether it is a good key is for the game to say.
inline bool valid(const std::string& k) { return k.size() == kLen && clean(k) == k; }

// ---------------------------------------------------------------- files
inline std::wstring keyFile(const std::wstring& home) { return home + L"\\cdkey.dat"; }
inline std::wstring verdictFile(const std::wstring& home) { return home + L"\\cdkey.verdict"; }

// false with GetLastError() when the file cannot be opened.
inline bool readSmall(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    char b[4096];
    DWORD n = 0;
    out.clear();
    if (ReadFile(h, b, sizeof(b), &n, NULL)) out.assign(b, n);
    CloseHandle(h);
    return true;
}
inline bool writeSmall(const std::wstring& path, const void* data, size_t size) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h, data, (DWORD)size, &n, NULL) && n == size;
    CloseHandle(h);
    return ok;
}
inline bool removeFile(const std::wstring& path) { return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND; }

// Checksum (FNV-1a) of the encrypted file. It says nothing about the key: DPAPI encrypts the same key differently each time.
inline std::string stampOf(const std::string& blob) {
    if (blob.empty()) return std::string();
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : blob) h = (h ^ c) * 1099511628211ull;
    char t[17];
    snprintf(t, sizeof(t), "%016llx", (unsigned long long)h);
    return t;
}

struct Saved {
    std::string key;     // "" = no key that can be used (no file, or not readable by this Windows user)
    std::string stamp;   // of the encrypted file, "" = no file
    bool busy = false;   // another program holds the file: there may be a key in it, so do not replace it
    ~Saved() { wipe(key); }
};
inline Saved load(const std::wstring& home) {
    Saved s;
    std::string blob;
    for (int i = 0; !readSmall(keyFile(home), blob); i++) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return s;
        if (i == 5) { s.busy = true; return s; }
        Sleep(20);
    }
    s.stamp = stampOf(blob);
    if (blob.empty()) return s;
    DATA_BLOB in = {(DWORD)blob.size(), (BYTE*)&blob[0]}, out = {};
    if (CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        s.key.assign((const char*)out.pbData, out.cbData);
        SecureZeroMemory(out.pbData, out.cbData);
        LocalFree(out.pbData);
    }
    if (!valid(s.key)) wipe(s.key);
    return s;
}
// "" removes the key. A new file has no verdict yet.
inline bool save(const std::wstring& home, const std::string& key) {
    if (key.empty()) { removeFile(verdictFile(home)); return removeFile(keyFile(home)); }
    if (!valid(key)) return false;
    DATA_BLOB in = {(DWORD)key.size(), (BYTE*)key.data()}, out = {};
    if (!CryptProtectData(&in, L"CoD2 Online CD key", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    bool ok = writeSmall(keyFile(home), out.pbData, out.cbData);
    LocalFree(out.pbData);
    return ok;
}

// ---------------------------------------------------------------- what the game said about the key in cdkey.dat
enum class Verdict { Unknown, Refused, Accepted };

inline std::string verdictLine(Verdict v, const std::string& stamp) {
    return std::string(v == Verdict::Accepted ? "accepted " : "refused ") + stamp + "\r\n";
}
inline Verdict verdict(const std::wstring& home) {
    std::string blob, line;
    if (!readSmall(keyFile(home), blob) || blob.empty() || !readSmall(verdictFile(home), line)) return Verdict::Unknown;
    const std::string stamp = stampOf(blob);
    return line == verdictLine(Verdict::Accepted, stamp)  ? Verdict::Accepted
           : line == verdictLine(Verdict::Refused, stamp) ? Verdict::Refused
                                                          : Verdict::Unknown;
}
// stamp: of the file the key came from (Saved::stamp). Writes only when it changes something.
inline void setVerdict(const std::wstring& home, const std::string& stamp, Verdict v) {
    if (stamp.empty() || v == Verdict::Unknown) return;
    const std::string line = verdictLine(v, stamp);
    std::string old;
    if (readSmall(verdictFile(home), old) && old == line) return;
    writeSmall(verdictFile(home), line.data(), line.size());
}

// ---------------------------------------------------------------- decisions (no system access; self-tests go through every case)
enum class Key { None, Refused, Accepted };       // a key the game was offered, and its answer; None = there is no key
enum class Source { None, Saved, Registry };

// Start of a LAN game, in the mod: the game is offered the key of cdkey.dat first. When there is none or the game refuses
// it, the game reads its own registry value as it always did.
inline bool needRegistry(Key saved) { return saved != Key::Accepted; }

struct Start {
    Source use;      // the key the game plays with
    bool save;       // put the registry's key in cdkey.dat: the game accepted it, and cdkey.dat has none or a refused one
    Verdict saved;   // to remember about the key that is in cdkey.dat now
};
inline Start decideStart(Key saved, Key registry) {
    if (saved == Key::Accepted) return {Source::Saved, false, Verdict::Accepted};
    if (registry == Key::Accepted) return {Source::Registry, true, Verdict::Unknown};
    return {Source::None, false, saved == Key::Refused ? Verdict::Refused : Verdict::Unknown};
}

// Start of a LAN game, in the prelauncher: does the key of cdkey.dat go into the registry? An older mod reads the key only
// there, so it still does when the game has no key yet. A key that is there already may be one the game accepted; only a
// key that the game accepted too may take its place.
enum class Registry { Empty, Same, Other };
inline bool handOver(Verdict saved, Registry registry) {
    if (saved == Verdict::Refused || registry == Registry::Same) return false;
    return registry == Registry::Empty || saved == Verdict::Accepted;
}

}  // namespace cdkeystore
