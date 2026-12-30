// CoD2 Online repack container format v2 ("cod2pack"): raw vanilla data in .bin parts,
// a small raw mod blob + vanilla index + trailer in the .dat. Shared by the
// launcher/stub, the packer and (layouts duplicated in) src/proxy/vfs.cpp.
//
//   CoD2Online.exe = the launcher, byte for byte the CoD2Online-Launcher.exe of the release (code signed: nothing behind it)
//   CoD2Online.dat = [mod blob][vanilla index][Trailer]   (up to launcher 0.3.8 the overlay of the exe; "overlay" below)
//   CoD2Online.bin, CoD2Online.bin.001, ... = [BinHeader][raw file data]
//
// Vanilla files are stored raw (uncompressed), each file wholly inside one .bin part, so the VFS
// in mss32.dll can read and map them directly. The mod blob holds our own files (mss32.dll,
// steam_api.dll, patches/*.patch) raw and is unpacked by the stub into the small loader folder.
// All overlay offsets are relative to the overlay start, so a launcher self-update (new stub +
// same overlay) never has to touch the index or the .bin parts.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "pak_format.h"   // pak::Sha256 / Hex / SafeRelPath / serialisation helpers
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace cod2p {

constexpr uint32_t kFormat = 2;
constexpr uint32_t kMaxBins = 16;
constexpr uint64_t kDefaultSplit = 1900ull << 20;   // data bytes per .bin part (< 2 GiB with header)
constexpr uint32_t kFlagNeedsSteamBase = 1;         // payload has no game exe: game files come from the Steam install

#pragma pack(push, 1)
struct Trailer {
    char magic[8];              // "COD2RPK\0"
    uint32_t format;
    uint32_t trailerSize;       // sizeof(Trailer)
    uint64_t overlaySize;       // bytes from overlay start up to and including the trailer
    uint64_t modOff, modSize;   // mod blob, relative to overlay start
    uint8_t modSha[32];
    uint64_t vanIdxOff, vanIdxSize;
    uint8_t vanIdxSha[32];
    uint8_t buildId[16];        // identifies the vanilla part (also in every BinHeader)
    uint32_t binCount;
    uint64_t binSize[kMaxBins];
    uint8_t binSha[kMaxBins][32];
    uint64_t vanRawBytes;       // sum of the unpacked vanilla files
    char repackVersion[24];
    char modVersion[48];
    wchar_t binBase[64];        // file name base of the bins, e.g. "CoD2Online"
    uint8_t sha[32];            // SHA-256 of all bytes above
};
struct BinHeader {
    char magic[8];              // "COD2BIN\0"
    uint32_t format;
    uint32_t index, count;
    uint32_t headerSize;        // sizeof(BinHeader)
    uint8_t buildId[16];
    uint64_t dataSize;          // stream bytes in this file
    uint64_t streamOffset;      // where this file's data starts in the vanilla stream
    uint8_t reserved[8];
};
struct ModBlobHdr {
    char magic[8];              // "COD2MOD\0"
    uint32_t format;
    uint32_t count;             // entries that follow the header
    uint64_t dataSize;          // bytes of raw file data after the entry table
    char modVersion[48];
};
#pragma pack(pop)

static const char kMagicTrailer[8] = {'C','O','D','2','R','P','K','\0'};
static const char kMagicBin[8]     = {'C','O','D','2','B','I','N','\0'};
static const char kMagicMod[8]     = {'C','O','D','2','M','O','D','\0'};
static const char kMagicIdx[8]     = {'C','O','D','2','I','D','X','\0'};

struct Entry {
    std::string path;       // relative, backslashes, original case
    uint64_t size = 0;
    uint8_t sha[32] = {};
    uint64_t off = 0;       // vanilla: offset in the vanilla stream; mod: offset in the mod data section
};

struct Index {
    uint32_t flags = 0;
    std::string modVersion;
    std::string args;
    std::vector<Entry> files;
};

inline void SealTrailer(Trailer& t) {
    uint8_t d[32];
    pak::Sha256Buf(&t, offsetof(Trailer, sha), d);
    memcpy(t.sha, d, 32);
}
inline bool TrailerValid(const Trailer& t) {
    if (memcmp(t.magic, kMagicTrailer, 8) != 0 || t.format != kFormat || t.trailerSize != sizeof(Trailer)) return false;
    uint8_t d[32];
    pak::Sha256Buf(&t, offsetof(Trailer, sha), d);
    return memcmp(d, t.sha, 32) == 0;
}

// ---- vanilla index ----
inline std::vector<uint8_t> SerializeIndex(const Index& ix) {
    std::vector<uint8_t> v;
    v.insert(v.end(), kMagicIdx, kMagicIdx + 8);
    pak::P32(v, kFormat); pak::P32(v, ix.flags); pak::P32(v, (uint32_t)ix.files.size());
    pak::PStr(v, ix.modVersion); pak::PStr(v, ix.args);
    for (auto& f : ix.files) {
        pak::PStr(v, f.path); pak::P64(v, f.size); v.insert(v.end(), f.sha, f.sha + 32); pak::P64(v, f.off);
    }
    return v;
}
inline bool ParseIndex(const uint8_t* data, size_t size, Index& ix) {
    if (size < 20 || memcmp(data, kMagicIdx, 8) != 0) return false;
    pak::Reader r{data + 8, size - 8};
    uint32_t fmt = r.u32(), flags = r.u32(), nf = r.u32();
    if (!r.ok || fmt != kFormat || nf > 1000000) return false;
    ix = Index(); ix.flags = flags;
    ix.modVersion = r.str(); ix.args = r.str();
    if (!r.ok || ix.modVersion.size() > 64 || ix.args.size() > 4096) return false;
    ix.files.resize(nf);
    for (auto& f : ix.files) {
        f.path = r.str(); f.size = r.u64(); r.bytes(f.sha, 32); f.off = r.u64();
        if (!r.ok || !pak::SafeRelPath(f.path) || f.off > (1ull << 40) || f.size > (1ull << 40)) return false;
    }
    return r.ok;
}

// ---- mod blob (raw files, small) ----
inline std::vector<uint8_t> SerializeModBlob(const std::vector<Entry>& ents, const std::vector<std::vector<uint8_t>>& contents,
                                             const std::string& modVersion) {
    std::vector<uint8_t> v;
    ModBlobHdr h{}; memcpy(h.magic, kMagicMod, 8); h.format = kFormat; h.count = (uint32_t)ents.size();
    strncpy_s(h.modVersion, modVersion.c_str(), _TRUNCATE);
    // entry table is serialised first to know the data section size; entries' off = offset inside data section
    std::vector<uint8_t> tbl;
    uint64_t off = 0;
    for (size_t i = 0; i < ents.size(); i++) {
        Entry e = ents[i]; e.off = off;
        pak::PStr(tbl, e.path); pak::P64(tbl, e.size); tbl.insert(tbl.end(), e.sha, e.sha + 32); pak::P64(tbl, e.off);
        off += (uint64_t)contents[i].size();
    }
    h.dataSize = off;
    v.insert(v.end(), (const uint8_t*)&h, (const uint8_t*)&h + sizeof h);
    v.insert(v.end(), tbl.begin(), tbl.end());
    for (auto& c : contents) v.insert(v.end(), c.begin(), c.end());
    return v;
}
inline bool ParseModBlob(const uint8_t* data, size_t n, ModBlobHdr& hdr, std::vector<Entry>& ents, size_t& dataStart) {
    if (n < sizeof(ModBlobHdr)) return false;
    memcpy(&hdr, data, sizeof hdr);
    if (memcmp(hdr.magic, kMagicMod, 8) != 0 || hdr.format != kFormat || hdr.count > 4096) return false;
    pak::Reader r{data + sizeof(ModBlobHdr), n - sizeof(ModBlobHdr)};
    ents.resize(hdr.count);
    for (auto& e : ents) {
        e.path = r.str(); e.size = r.u64(); r.bytes(e.sha, 32); e.off = r.u64();
        if (!r.ok || !pak::SafeRelPath(e.path) || e.off > hdr.dataSize || e.size > hdr.dataSize - e.off) return false;
    }
    dataStart = sizeof(ModBlobHdr) + (n - sizeof(ModBlobHdr) - r.n);
    if (dataStart > n || hdr.dataSize != n - dataStart) return false;
    return true;
}

inline std::string BinName(uint32_t i) {
    if (i == 0) return ".bin";
    char b[16]; sprintf_s(b, ".bin.%03u", i); return b;
}

} // namespace cod2p
