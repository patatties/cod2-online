// Payload ("pak") format shared by launcher and packer.
//
//   [ PE launcher stub ][ chunk data ... ][ index ][ Footer ]
//
// Footer (fixed size, last bytes of the file) locates the index and carries its SHA-256.
// The payload id (cache directory name) is the hex of the first 8 bytes of that SHA-256; the index
// contains every file's SHA-256, so the id changes whenever any payload byte changes.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace pak {

constexpr uint32_t kChunkSize     = 8u << 20;   // uncompressed chunk size (last chunk of a file may be smaller)
constexpr uint32_t kFormatVersion = 1;
constexpr uint32_t kFlagNeedsSteamBase = 1;     // payload has no game exe: game files come from the Steam install

enum : uint8_t { kMethodRaw = 0, kMethodLzms = 1 };

#pragma pack(push, 1)
struct Footer {
    uint64_t indexOffset;
    uint64_t indexSize;
    uint8_t  indexSha[32];
    uint32_t formatVersion;
    uint32_t reserved;
    char     magic[8];          // "COD2ONLP"
};
#pragma pack(pop)
static const char kMagic[8] = {'C','O','D','2','O','N','L','P'};

struct FileEnt { std::string path; uint64_t size = 0; uint8_t sha[32] = {}; uint32_t firstChunk = 0; };
struct Chunk   { uint64_t offset = 0; uint32_t csize = 0; uint8_t method = 0; };
struct Index {
    uint32_t chunkSize = kChunkSize;
    uint32_t flags = 0;
    std::string modVersion;     // version string of the payload (mod/game bundle)
    std::string args;           // extra command line args always passed to the game
    std::vector<FileEnt> files;
    std::vector<Chunk> chunks;
};

// ---- SHA-256 via Windows CNG (no external code) ----
struct Sha256 {
    BCRYPT_ALG_HANDLE a = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
    Sha256() { BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, nullptr, 0); BCryptCreateHash(a, &h, nullptr, 0, nullptr, 0, 0); }
    ~Sha256() { if (h) BCryptDestroyHash(h); if (a) BCryptCloseAlgorithmProvider(a, 0); }
    void update(const void* p, size_t n) {
        const uint8_t* b = (const uint8_t*)p;
        while (n) { ULONG k = n > (1u << 24) ? (1u << 24) : (ULONG)n; BCryptHashData(h, (PUCHAR)b, k, 0); b += k; n -= k; }
    }
    void final(uint8_t out[32]) { BCryptFinishHash(h, out, 32, 0); }
};
inline void Sha256Buf(const void* p, size_t n, uint8_t out[32]) { Sha256 s; s.update(p, n); s.final(out); }
inline std::string Hex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef"; std::string s;
    for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}

// ---- index (de)serialisation ----
inline void P32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i))); }
inline void P64(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; i++) v.push_back((uint8_t)(x >> (8 * i))); }
inline void PStr(std::vector<uint8_t>& v, const std::string& s) { P32(v, (uint32_t)s.size()); v.insert(v.end(), s.begin(), s.end()); }

inline std::vector<uint8_t> Serialize(const Index& ix) {
    std::vector<uint8_t> v;
    P32(v, 0x31584449u /*IDX1*/); P32(v, ix.chunkSize); P32(v, ix.flags);
    P32(v, (uint32_t)ix.files.size()); P32(v, (uint32_t)ix.chunks.size());
    PStr(v, ix.modVersion); PStr(v, ix.args);
    for (auto& f : ix.files) { PStr(v, f.path); P64(v, f.size); v.insert(v.end(), f.sha, f.sha + 32); P32(v, f.firstChunk); }
    for (auto& c : ix.chunks) { P64(v, c.offset); P32(v, c.csize); v.push_back(c.method); }
    return v;
}

struct Reader {
    const uint8_t* p; size_t n; bool ok = true;
    bool take(size_t k) { if (k > n) { ok = false; return false; } return true; }
    uint32_t u32() { if (!take(4)) return 0; uint32_t x = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; p += 4; n -= 4; return x; }
    uint64_t u64() { uint64_t lo = u32(); uint64_t hi = u32(); return lo | hi << 32; }
    uint8_t u8() { if (!take(1)) return 0; n--; return *p++; }
    std::string str() { uint32_t l = u32(); if (!ok || !take(l)) return {}; std::string s((const char*)p, l); p += l; n -= l; return s; }
    void bytes(void* d, size_t k) { if (!take(k)) return; memcpy(d, p, k); p += k; n -= k; }
};

// A payload path must be relative, with no drive, no "..", no empty parts.
inline bool SafeRelPath(const std::string& s) {
    if (s.empty() || s[0] == '\\' || s[0] == '/') return false;
    if (s.find(':') != std::string::npos) return false;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find_first_of("\\/", i); if (j == std::string::npos) j = s.size();
        std::string part = s.substr(i, j - i);
        if (part.empty() || part == "." || part == "..") return false;
        if (part.back() == '.' || part.back() == ' ') return false;
        i = j + 1;
    }
    return true;
}

inline bool Parse(const uint8_t* data, size_t size, Index& ix) {
    Reader r{data, size};
    if (r.u32() != 0x31584449u) return false;
    ix.chunkSize = r.u32(); ix.flags = r.u32();
    uint32_t nf = r.u32(), nc = r.u32();
    if (!r.ok || ix.chunkSize < 4096 || ix.chunkSize > (64u << 20)) return false;
    if (nf > 1000000 || nc > 4000000) return false;
    ix.modVersion = r.str(); ix.args = r.str();
    ix.files.resize(nf); ix.chunks.resize(nc);
    for (auto& f : ix.files) { f.path = r.str(); f.size = r.u64(); r.bytes(f.sha, 32); f.firstChunk = r.u32(); }
    for (auto& c : ix.chunks) { c.offset = r.u64(); c.csize = r.u32(); c.method = r.u8(); }
    if (!r.ok) return false;
    for (auto& f : ix.files) {
        if (!SafeRelPath(f.path)) return false;
        uint64_t n = (f.size + ix.chunkSize - 1) / ix.chunkSize;
        if ((uint64_t)f.firstChunk + n > nc) return false;
    }
    return true;
}

} // namespace pak
