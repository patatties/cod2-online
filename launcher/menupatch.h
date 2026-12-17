// CoD2 Online: menu patches applied on the user's machine (header-only; used by launcher.cpp and tools\menutool).
//
// The public repo and releases never carry Activision content, so our edited menus are not shipped. Instead we ship
// patch files (assets\patches\*.patch) that hold only OUR lines. At start the launcher reads the stock file from the
// user's own iwds (zip; later iwd in sort order wins, as in the game), checks its SHA-256, applies the patch, checks the
// result's SHA-256 and writes a store-only zip main\zz_cod2online.iwd ("zz_" sorts last, so it overrides the stock menu).
// The iwd carries a key (stock + patch hashes) in its zip comment: same key -> reused, no rewrite.
// Any failure: logged, the iwd is left out (no Steam tab), the game still starts.
//
// Patch format (text, UTF-8/ASCII, LF or CRLF; '#' lines and empty lines outside content are ignored):
//   cod2o-menupatch 1
//   file ui_mp/joinserver.menu          path inside the iwds (case-insensitive, '/')
//   stock-sha256 <64 hex>               exact stock input (all bytes)
//   result-sha256 <64 hex>              exact output (all bytes)
//   @@ <line> <count> <anchor>          hunk: at stock line <line> (1-based; the lines before it are copied), drop <count>
//   +<text>                             stock lines and insert the following '+' lines (EOL = the stock file's EOL)
//   ...
// Hunks are in ascending order and do not overlap. <anchor> = first 8 hex of SHA-256 over the stock context of the hunk:
// the line before <line> (empty at line 1) followed by the dropped lines, each without its EOL and followed by "\n".
// So the patch carries no stock text at all: only positions, counts and hashes, plus our own lines.
// Make a patch: build\launcher\menutool.exe make --stock s --edited e --file ui_mp/joinserver.menu --out p (tools\menutool).
#pragma once
#include "pak_format.h"
#include <algorithm>
#include <string>
#include <vector>
#include <stdio.h>
#include <stdarg.h>

namespace menupatch {
typedef std::wstring ws;
typedef void (*LogFn)(const char* fmt, ...);

static const wchar_t kOutName[] = L"zz_cod2online.iwd";

// ------------------------------------------------------------------ small helpers
inline std::string ShaHex(const void* p, size_t n) { uint8_t d[32]; pak::Sha256Buf(p, n, d); return pak::Hex(d, 32); }
inline uint32_t Crc32(const void* data, size_t n) {
    static uint32_t t[256]; static bool init = false;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; } init = true; }
    uint32_t c = 0xFFFFFFFFu; const uint8_t* b = (const uint8_t*)data;
    for (size_t i = 0; i < n; i++) c = t[(c ^ b[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
inline uint16_t Rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
inline uint32_t Rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
inline void Wr16(std::string& s, uint16_t v) { s += (char)(v & 0xFF); s += (char)(v >> 8); }
inline void Wr32(std::string& s, uint32_t v) { for (int i = 0; i < 4; i++) s += (char)((v >> (8 * i)) & 0xFF); }
inline std::string LowerA(std::string s) { for (auto& c : s) { if (c == '\\') c = '/'; c = (char)tolower((unsigned char)c); } return s; }
inline std::wstring LowerW(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
inline std::wstring Wide(const std::string& s) {
    if (s.empty()) return ws(); int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0); ws w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n); return w;
}
inline std::string Narrow(const ws& w) {
    if (w.empty()) return std::string(); int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr); std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr); return s;
}
inline bool ReadFileAll(const ws& p, std::string& out, size_t maxBytes = 64u << 20) {
    out.clear(); HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; bool ok = GetFileSizeEx(h, &sz) && (uint64_t)sz.QuadPart <= maxBytes;
    if (ok) { out.resize((size_t)sz.QuadPart); DWORD g = 0; ok = out.empty() || (ReadFile(h, &out[0], (DWORD)out.size(), &g, nullptr) && g == out.size()); }
    CloseHandle(h); return ok;
}
inline bool WriteFileAll(const ws& p, const std::string& d) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; bool ok = d.empty() || (WriteFile(h, d.data(), (DWORD)d.size(), &w, nullptr) && w == d.size());
    CloseHandle(h); return ok;
}

// ------------------------------------------------------------------ inflate (RFC 1951, after zlib's puff.c)
struct Inflater {
    const uint8_t* in; size_t inLen, inPos = 0; uint32_t bitbuf = 0; int bitcnt = 0; std::string& out; size_t maxOut; bool err = false;
    Inflater(const uint8_t* p, size_t n, std::string& o, size_t mx) : in(p), inLen(n), out(o), maxOut(mx) {}
    struct Huff { short count[16]; short symbol[320]; };

    int Bits(int need) {
        uint32_t v = bitbuf;
        while (bitcnt < need) {
            if (inPos >= inLen) { err = true; return 0; }
            v |= (uint32_t)in[inPos++] << bitcnt; bitcnt += 8;
        }
        bitbuf = v >> need; bitcnt -= need;
        return (int)(v & ((1u << need) - 1));
    }
    int Decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; len++) {
            code |= Bits(1); if (err) return -1;
            int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count; first += count; first <<= 1; code <<= 1;
        }
        err = true; return -1;
    }
    // returns <0 over-subscribed, 0 complete, >0 incomplete
    static int Build(Huff& h, const short* length, int n) {
        for (int len = 0; len <= 15; len++) h.count[len] = 0;
        for (int s = 0; s < n; s++) h.count[length[s]]++;
        if (h.count[0] == n) return 0;
        int left = 1;
        for (int len = 1; len <= 15; len++) { left <<= 1; left -= h.count[len]; if (left < 0) return left; }
        short offs[16]; offs[1] = 0;
        for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h.count[len];
        for (int s = 0; s < n; s++) if (length[s] != 0) h.symbol[offs[length[s]]++] = (short)s;
        return left;
    }
    bool Stored() {
        bitbuf = 0; bitcnt = 0;
        if (inPos + 4 > inLen) return false;
        unsigned len = in[inPos] | in[inPos + 1] << 8, nlen = in[inPos + 2] | in[inPos + 3] << 8; inPos += 4;
        if (len != (~nlen & 0xFFFF) || inPos + len > inLen || out.size() + len > maxOut) return false;
        out.append((const char*)in + inPos, len); inPos += len; return true;
    }
    bool Codes(const Huff& lencode, const Huff& distcode) {
        static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            int sym = Decode(lencode); if (err || sym < 0) return false;
            if (sym < 256) { if (out.size() >= maxOut) return false; out += (char)sym; continue; }
            if (sym == 256) return true;
            sym -= 257; if (sym >= 29) return false;
            int len = lbase[sym] + Bits(lext[sym]);
            int ds = Decode(distcode); if (err || ds < 0 || ds >= 30) return false;
            size_t dist = (size_t)dbase[ds] + (size_t)Bits(dext[ds]); if (err) return false;
            if (dist > out.size() || out.size() + len > maxOut) return false;
            size_t from = out.size() - dist;
            for (int k = 0; k < len; k++) out += out[from + k];
        }
    }
    bool Fixed() {
        static Huff lencode, distcode; static bool built = false;
        if (!built) {
            short l[320]; int s = 0;
            for (; s < 144; s++) l[s] = 8; for (; s < 256; s++) l[s] = 9; for (; s < 280; s++) l[s] = 7; for (; s < 288; s++) l[s] = 8;
            Build(lencode, l, 288);
            for (s = 0; s < 30; s++) l[s] = 5;
            Build(distcode, l, 30);
            built = true;
        }
        return Codes(lencode, distcode);
    }
    bool Dynamic() {
        static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        short lengths[320]; Huff lencode, distcode;
        int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4; if (err || nlen > 286 || ndist > 30) return false;
        int idx;
        for (idx = 0; idx < ncode; idx++) lengths[order[idx]] = (short)Bits(3);
        for (; idx < 19; idx++) lengths[order[idx]] = 0;
        if (err || Build(lencode, lengths, 19) != 0) return false;
        idx = 0;
        while (idx < nlen + ndist) {
            int sym = Decode(lencode); if (err || sym < 0) return false;
            if (sym < 16) { lengths[idx++] = (short)sym; continue; }
            short len = 0; int rep;
            if (sym == 16) { if (idx == 0) return false; len = lengths[idx - 1]; rep = 3 + Bits(2); }
            else if (sym == 17) rep = 3 + Bits(3);
            else rep = 11 + Bits(7);
            if (err || idx + rep > nlen + ndist) return false;
            while (rep--) lengths[idx++] = len;
        }
        if (lengths[256] == 0) return false;
        int e = Build(lencode, lengths, nlen); if (e < 0 || (e > 0 && nlen - lencode.count[0] != 1)) return false;
        e = Build(distcode, lengths + nlen, ndist); if (e < 0 || (e > 0 && ndist - distcode.count[0] != 1)) return false;
        return Codes(lencode, distcode);
    }
    bool Run() {
        int last;
        do {
            last = Bits(1); int type = Bits(2); if (err) return false;
            bool ok = type == 0 ? Stored() : type == 1 ? Fixed() : type == 2 ? Dynamic() : false;
            if (!ok || err) return false;
        } while (!last);
        return true;
    }
};
inline bool Inflate(const uint8_t* in, size_t n, size_t expectSize, std::string& out) {
    out.clear(); out.reserve(expectSize);
    Inflater z(in, n, out, expectSize);
    return z.Run() && out.size() == expectSize;
}

// ------------------------------------------------------------------ zip (read one entry / list, write store-only)
struct ZipEnt { std::string name; uint16_t method = 0, flags = 0; uint32_t crc = 0, csize = 0, usize = 0, localOff = 0; };
struct ZipDir { std::vector<ZipEnt> ents; std::string comment; };

inline bool ReadAt(HANDLE h, uint64_t off, void* buf, DWORD n) {
    LARGE_INTEGER o; o.QuadPart = (LONGLONG)off; DWORD g = 0;
    return SetFilePointerEx(h, o, nullptr, FILE_BEGIN) && ReadFile(h, buf, n, &g, nullptr) && g == n;
}
// Byte-range source for zip reads: a disk iwd (handle) or a virtual iwd in the repack archive (launcher).
struct IZipReader {
    virtual ~IZipReader() {}
    virtual bool ReadAt(uint64_t off, void* buf, DWORD n) = 0;
    virtual uint64_t Size() = 0;
};
struct HandleZipReader : IZipReader {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    explicit HandleZipReader(HANDLE hh) : h(hh) { LARGE_INTEGER sz; if (GetFileSizeEx(hh, &sz)) size = (uint64_t)sz.QuadPart; }
    bool ReadAt(uint64_t off, void* buf, DWORD n) override { return menupatch::ReadAt(h, off, buf, n); }
    uint64_t Size() override { return size; }
};
// Reads the central directory. No zip64 (iwds are < 4 GB), no multi-disk.
inline bool ZipReadDir(IZipReader& rd, ZipDir& d, std::string& err) {
    uint64_t fsz = rd.Size(); if (fsz < 22) { err = "not a zip (too small)"; return false; }
    DWORD tail = (DWORD)std::min<uint64_t>(fsz, 22 + 65535);
    std::vector<uint8_t> t(tail); if (!rd.ReadAt(fsz - tail, t.data(), tail)) { err = "read error"; return false; }
    int e = -1; for (int i = (int)tail - 22; i >= 0; i--) if (Rd32(&t[i]) == 0x06054b50u) { e = i; break; }
    if (e < 0) { err = "not a zip (no end of central directory)"; return false; }
    uint16_t count = Rd16(&t[e + 10]); uint32_t cdSize = Rd32(&t[e + 12]), cdOff = Rd32(&t[e + 16]); uint16_t clen = Rd16(&t[e + 20]);
    if ((uint64_t)e + 22 + clen <= tail) d.comment.assign((const char*)&t[e + 22], clen);
    if (count == 0xFFFF || cdOff == 0xFFFFFFFFu || (uint64_t)cdOff + cdSize > fsz || cdSize > (64u << 20)) { err = "unsupported zip (zip64 or bad directory)"; return false; }
    std::vector<uint8_t> cd(cdSize); if (cdSize && !rd.ReadAt(cdOff, cd.data(), cdSize)) { err = "read error"; return false; }
    size_t p = 0;
    for (unsigned i = 0; i < count; i++) {
        if (p + 46 > cd.size() || Rd32(&cd[p]) != 0x02014b50u) { err = "bad central directory"; return false; }
        ZipEnt z; z.flags = Rd16(&cd[p + 8]); z.method = Rd16(&cd[p + 10]); z.crc = Rd32(&cd[p + 16]); z.csize = Rd32(&cd[p + 20]); z.usize = Rd32(&cd[p + 24]);
        uint16_t nl = Rd16(&cd[p + 28]), xl = Rd16(&cd[p + 30]), cl = Rd16(&cd[p + 32]); z.localOff = Rd32(&cd[p + 42]);
        if (p + 46 + nl > cd.size()) { err = "bad central directory"; return false; }
        z.name.assign((const char*)&cd[p + 46], nl); p += 46 + (size_t)nl + xl + cl;
        d.ents.push_back(std::move(z));
    }
    return true;
}
inline bool ZipReadEnt(IZipReader& rd, const ZipEnt& z, std::string& out, std::string& err) {
    if (z.flags & 1) { err = "encrypted entry"; return false; }
    if (z.usize > (16u << 20) || z.csize > (16u << 20)) { err = "entry too large"; return false; }
    uint8_t lh[30]; if (!rd.ReadAt(z.localOff, lh, 30) || Rd32(lh) != 0x04034b50u) { err = "bad local header"; return false; }
    uint64_t data = (uint64_t)z.localOff + 30 + Rd16(lh + 26) + Rd16(lh + 28);
    std::vector<uint8_t> c(z.csize); if (z.csize && !rd.ReadAt(data, c.data(), z.csize)) { err = "read error"; return false; }
    if (z.method == 0) { if (z.csize != z.usize) { err = "bad stored entry"; return false; } out.assign((const char*)c.data(), c.size()); }
    else if (z.method == 8) { if (!Inflate(c.data(), c.size(), z.usize, out)) { err = "inflate failed"; return false; } }
    else { err = "unsupported compression method " + std::to_string(z.method); return false; }
    if (Crc32(out.data(), out.size()) != z.crc) { err = "CRC mismatch"; return false; }
    return true;
}
// 1 = found (out filled), 0 = not in this zip, -1 = error
inline int ZipFind(IZipReader& rd, const std::string& name, std::string& out, std::string& err) {
    ZipDir d; int r = -1; std::string want = LowerA(name);
    if (ZipReadDir(rd, d, err)) {
        r = 0;
        for (auto& z : d.ents) if (LowerA(z.name) == want) { r = ZipReadEnt(rd, z, out, err) ? 1 : -1; break; }
    }
    return r;
}
inline int ZipFind(const ws& zip, const std::string& name, std::string& out, std::string& err) {
    HANDLE h = CreateFileW(zip.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = "cannot open (error " + std::to_string(GetLastError()) + ")"; return -1; }
    HandleZipReader rd(h);
    int r = ZipFind(rd, name, out, err);
    CloseHandle(h); return r;
}
// Store-only zip, fixed timestamp (2026-01-01 00:00) -> same input, same bytes.
inline std::string ZipStore(const std::vector<std::pair<std::string, std::string>>& files, const std::string& comment) {
    const uint16_t dosTime = 0, dosDate = (uint16_t)(((2026 - 1980) << 9) | (1 << 5) | 1);
    std::string z, cd; std::vector<uint32_t> offs;
    for (auto& f : files) {
        uint32_t crc = Crc32(f.second.data(), f.second.size()), n = (uint32_t)f.second.size();
        offs.push_back((uint32_t)z.size());
        Wr32(z, 0x04034b50u); Wr16(z, 10); Wr16(z, 0); Wr16(z, 0); Wr16(z, dosTime); Wr16(z, dosDate);
        Wr32(z, crc); Wr32(z, n); Wr32(z, n); Wr16(z, (uint16_t)f.first.size()); Wr16(z, 0);
        z += f.first; z += f.second;
        Wr32(cd, 0x02014b50u); Wr16(cd, 20); Wr16(cd, 10); Wr16(cd, 0); Wr16(cd, 0); Wr16(cd, dosTime); Wr16(cd, dosDate);
        Wr32(cd, crc); Wr32(cd, n); Wr32(cd, n); Wr16(cd, (uint16_t)f.first.size()); Wr16(cd, 0); Wr16(cd, 0); Wr16(cd, 0); Wr16(cd, 0);
        Wr32(cd, 0); Wr32(cd, offs.back()); cd += f.first;
    }
    uint32_t cdOff = (uint32_t)z.size(); z += cd;
    Wr32(z, 0x06054b50u); Wr16(z, 0); Wr16(z, 0); Wr16(z, (uint16_t)files.size()); Wr16(z, (uint16_t)files.size());
    Wr32(z, (uint32_t)cd.size()); Wr32(z, cdOff); Wr16(z, (uint16_t)comment.size()); z += comment;
    return z;
}

// ------------------------------------------------------------------ patch: lines, parse, apply, make
// Splits into lines that keep their EOL ("\n" or "\r\n"); the last line may have none.
inline std::vector<std::string> SplitKeep(const std::string& s) {
    std::vector<std::string> v; size_t i = 0;
    while (i < s.size()) { size_t e = s.find('\n', i); if (e == std::string::npos) e = s.size() - 1; v.push_back(s.substr(i, e - i + 1)); i = e + 1; }
    return v;
}
inline std::string StripEol(const std::string& l) { size_t n = l.size(); if (n && l[n - 1] == '\n') n--; if (n && l[n - 1] == '\r') n--; return l.substr(0, n); }
inline std::string Eol(const std::vector<std::string>& lines) { return !lines.empty() && lines[0].size() >= 2 && lines[0].compare(lines[0].size() - 2, 2, "\r\n") == 0 ? "\r\n" : "\n"; }
inline std::string Anchor(const std::vector<std::string>& stock, size_t line0, size_t count) {   // line0: 0-based hunk start
    std::string ctx = (line0 > 0 ? StripEol(stock[line0 - 1]) : std::string()) + "\n";
    for (size_t k = 0; k < count; k++) ctx += StripEol(stock[line0 + k]) + "\n";
    return ShaHex(ctx.data(), ctx.size()).substr(0, 8);
}

struct Hunk { size_t line = 0, count = 0; std::string anchor; std::vector<std::string> add; };   // line: 1-based
struct Patch { std::string file, stockSha, resultSha; std::vector<Hunk> hunks; };

inline bool IsHex(const std::string& s, size_t n) { if (s.size() != n) return false; for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false; return true; }
inline bool ParsePatch(const std::string& text, Patch& p, std::string& err) {
    p = Patch(); bool magic = false; Hunk* cur = nullptr; size_t ln = 0, i = 0;
    while (i < text.size()) {
        size_t e = text.find('\n', i); if (e == std::string::npos) e = text.size();
        std::string l = text.substr(i, e - i); i = e + 1; ln++;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty() && l[0] == '+') { if (!cur) { err = "line " + std::to_string(ln) + ": content outside a hunk"; return false; } cur->add.push_back(l.substr(1)); continue; }
        if (l.empty() || l[0] == '#') continue;
        char k[32] = {}, v[600] = {};
        if (!magic) { if (l != "cod2o-menupatch 1") { err = "not a cod2o-menupatch 1 file"; return false; } magic = true; continue; }
        if (l.compare(0, 3, "@@ ") == 0) {
            unsigned long a = 0, b = 0; char anc[16] = {};
            if (sscanf_s(l.c_str() + 3, "%lu %lu %15s", &a, &b, anc, (unsigned)sizeof anc) != 3 || a == 0 || !IsHex(anc, 8)) { err = "line " + std::to_string(ln) + ": bad hunk header"; return false; }
            Hunk h; h.line = a; h.count = b; h.anchor = anc;
            if (!p.hunks.empty() && h.line < p.hunks.back().line + p.hunks.back().count) { err = "line " + std::to_string(ln) + ": hunks overlap or out of order"; return false; }
            p.hunks.push_back(h); cur = &p.hunks.back(); continue;
        }
        if (sscanf_s(l.c_str(), "%31s %599s", k, (unsigned)sizeof k, v, (unsigned)sizeof v) != 2) { err = "line " + std::to_string(ln) + ": unknown line"; return false; }
        std::string key = k, val = v;
        if (key == "file") p.file = val;
        else if (key == "stock-sha256") p.stockSha = val;
        else if (key == "result-sha256") p.resultSha = val;
        else { err = "line " + std::to_string(ln) + ": unknown key " + key; return false; }
    }
    if (!magic || p.file.empty() || !IsHex(p.stockSha, 64) || !IsHex(p.resultSha, 64)) { err = "patch header incomplete"; return false; }
    for (char c : p.file) if (!(isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.' || c == '/')) { err = "bad file name in patch"; return false; }
    if (p.file.find("..") != std::string::npos || p.file[0] == '/') { err = "bad file name in patch"; return false; }
    return true;
}
inline bool ApplyPatch(const std::string& stock, const Patch& p, std::string& out, std::string& err) {
    if (ShaHex(stock.data(), stock.size()) != p.stockSha) { err = "stock file differs from the expected version (SHA-256 mismatch)"; return false; }
    std::vector<std::string> L = SplitKeep(stock); std::string eol = Eol(L);
    out.clear(); size_t pos = 0;   // 0-based next stock line to copy
    for (auto& h : p.hunks) {
        size_t at = h.line - 1;
        if (at < pos || at + h.count > L.size()) { err = "hunk @" + std::to_string(h.line) + " outside the file"; return false; }
        if (Anchor(L, at, h.count) != h.anchor) { err = "hunk @" + std::to_string(h.line) + ": anchor mismatch"; return false; }
        for (; pos < at; pos++) out += L[pos];
        for (auto& a : h.add) out += a + eol;
        pos = at + h.count;
    }
    for (; pos < L.size(); pos++) out += L[pos];
    if (ShaHex(out.data(), out.size()) != p.resultSha) { err = "patched result differs from the expected one (SHA-256 mismatch)"; out.clear(); return false; }
    return true;
}
// Line diff (LCS) stock -> edited; only our inserted lines become patch text. Fails if the result would not round-trip.
inline bool MakePatch(const std::string& stock, const std::string& edited, const std::string& file, std::string& patchText, std::string& err) {
    std::vector<std::string> a = SplitKeep(stock), b = SplitKeep(edited); std::string eol = Eol(a);
    size_t n = a.size(), m = b.size();
    if (n > 20000 || m > 20000) { err = "file too large for the line diff"; return false; }
    std::vector<uint16_t> L((n + 1) * (m + 1), 0);
    auto at = [&](size_t i, size_t j) -> uint16_t& { return L[i * (m + 1) + j]; };
    for (size_t i = n; i-- > 0;) for (size_t j = m; j-- > 0;) at(i, j) = a[i] == b[j] ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
    std::vector<Hunk> hunks; size_t i = 0, j = 0;
    while (i < n || j < m) {
        if (i < n && j < m && a[i] == b[j] && at(i, j) == at(i + 1, j + 1) + 1) { i++; j++; continue; }
        Hunk h; h.line = i + 1;
        while (i < n || j < m) {
            if (i < n && j < m && a[i] == b[j] && at(i, j) == at(i + 1, j + 1) + 1) break;
            if (i < n && (j >= m || at(i + 1, j) >= at(i, j + 1))) { h.count++; i++; }
            else {
                if (b[j].size() < eol.size() || b[j].compare(b[j].size() - eol.size(), eol.size(), eol) != 0 || StripEol(b[j]).find('\r') != std::string::npos) { err = "edited line " + std::to_string(j + 1) + " does not end with the stock file's EOL"; return false; }
                h.add.push_back(StripEol(b[j])); j++;
            }
        }
        h.anchor = Anchor(a, h.line - 1, h.count); hunks.push_back(h);
    }
    std::string t = "# CoD2 Online patch for the stock CoD2 1.3 " + file + " (applied on the user's machine by the launcher,\n"
                    "# launcher\\menupatch.h). Holds only our lines; stock lines are referenced by number + hash, never copied.\n"
                    "cod2o-menupatch 1\nfile " + file + "\nstock-sha256 " + ShaHex(stock.data(), stock.size()) + "\nresult-sha256 " + ShaHex(edited.data(), edited.size()) + "\n";
    for (auto& h : hunks) {
        t += "@@ " + std::to_string(h.line) + " " + std::to_string(h.count) + " " + h.anchor + "\n";
        for (auto& s : h.add) t += "+" + s + "\n";
    }
    Patch p; std::string out;
    if (!ParsePatch(t, p, err) || !ApplyPatch(stock, p, out, err) || out != edited) { if (err.empty()) err = "round trip failed"; return false; }
    patchText = t; return true;
}

// ------------------------------------------------------------------ generate main\zz_cod2online.iwd
// Stock iwds as byte-range readers: disk files (menutool, public launcher) or virtual iwds inside the
// repack archive (full launcher: VFS repack, the stock iwds are never unpacked).
struct StockIwd { ws name; IZipReader* rd; };
// Sorted by name (case-insensitive) like the game; last one holding a file wins. patchDir: *.patch. outIwd: the iwd to write.
// Returns 1 = written, 2 = up to date (cache hit), 0 = nothing to generate / failed (outIwd removed).
inline int GenerateFrom(std::vector<StockIwd> iwds, const ws& patchDir, const ws& outIwd, LogFn log) {
    std::vector<ws> patches;
    { WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((patchDir + L"\\*.patch").c_str(), &fd);
      if (h != INVALID_HANDLE_VALUE) { do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) patches.push_back(fd.cFileName); } while (FindNextFileW(h, &fd)); FindClose(h); } }
    std::sort(patches.begin(), patches.end(), [](const ws& x, const ws& y) { return _wcsicmp(x.c_str(), y.c_str()) < 0; });
    ws outName = LowerW(outIwd.substr(outIwd.find_last_of(L'\\') + 1));
    auto drop = [&](const char* why) { if (DeleteFileW(outIwd.c_str())) log("menus: removed stale %s", Narrow(outName).c_str()); if (why) log("menus: %s - no Steam tab menu, the game starts without it", why); return 0; };
    if (patches.empty()) return drop("no patch files");
    std::sort(iwds.begin(), iwds.end(), [](const StockIwd& a, const StockIwd& b) { return a.name < b.name; });
    if (iwds.empty()) return drop("no stock iwds found");

    std::vector<std::pair<std::string, std::string>> files; std::string key;
    for (auto& pn : patches) {
        std::string text, err; Patch p;
        if (!ReadFileAll(patchDir + L"\\" + pn, text, 4u << 20) || !ParsePatch(text, p, err)) { log("menus: %s unreadable: %s", Narrow(pn).c_str(), err.c_str()); continue; }
        std::string stock; int r = 0;
        for (size_t k = iwds.size(); k-- > 0 && r == 0;) {
            std::string e; r = ZipFind(*iwds[k].rd, p.file, stock, e);
            if (r < 0) { log("menus: %s: %s (skipped)", Narrow(iwds[k].name).c_str(), e.c_str()); r = 0; }
            else if (r == 1) log("menus: stock %s from %s", p.file.c_str(), Narrow(iwds[k].name).c_str());
        }
        if (r != 1) { log("menus: %s not found in the stock iwds", p.file.c_str()); continue; }
        std::string out;
        if (!ApplyPatch(stock, p, out, err)) { log("menus: %s: %s", Narrow(pn).c_str(), err.c_str()); continue; }
        bool dup = false; for (auto& f : files) if (LowerA(f.first) == LowerA(p.file)) dup = true;
        if (dup) { log("menus: %s: %s already patched by another file", Narrow(pn).c_str(), p.file.c_str()); continue; }
        files.emplace_back(p.file, out);
        key += p.file + ":" + p.stockSha + ":" + ShaHex(text.data(), text.size()) + ";";
    }
    if (files.empty()) return drop("no menu could be patched");
    std::string comment = "cod2o-menus " + ShaHex(key.data(), key.size()).substr(0, 32);

    // cache: same key and every entry intact -> keep
    HANDLE h = CreateFileW(outIwd.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        HandleZipReader rd(h); ZipDir d; std::string e; bool ok = ZipReadDir(rd, d, e) && d.comment == comment && d.ents.size() == files.size();
        for (size_t k = 0; ok && k < files.size(); k++) { std::string data; ok = d.ents[k].name == files[k].first && ZipReadEnt(rd, d.ents[k], data, e) && data == files[k].second; }
        CloseHandle(h);
        if (ok) { log("menus: %s up to date (%zu file(s))", Narrow(outName).c_str(), files.size()); return 2; }
    }
    std::string zip = ZipStore(files, comment);
    ws part = outIwd + L".part";
    SetFileAttributesW(outIwd.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!WriteFileAll(part, zip) || !MoveFileExW(part.c_str(), outIwd.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DWORD le = GetLastError(); DeleteFileW(part.c_str()); log("menus: cannot write %s (error %lu)", Narrow(outIwd).c_str(), le); return drop(nullptr);
    }
    log("menus: wrote %s (%zu file(s), %zu bytes)", Narrow(outIwd).c_str(), files.size(), zip.size());
    return 1;
}
// Disk variant: iwdDirs: folders with the stock iwds (later folder wins for equal names).
inline int Generate(const std::vector<ws>& iwdDirs, const ws& patchDir, const ws& outIwd, LogFn log) {
    ws outName = LowerW(outIwd.substr(outIwd.find_last_of(L'\\') + 1));
    std::vector<std::pair<ws, ws>> iwds;   // (lower name, full path)
    for (auto& d : iwdDirs) {
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((d + L"\\*.iwd").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ws ln = LowerW(fd.cFileName); if (ln == outName) continue;
            bool found = false; for (auto& e : iwds) if (e.first == ln) { e.second = d + L"\\" + fd.cFileName; found = true; }
            if (!found) iwds.emplace_back(ln, d + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(iwds.begin(), iwds.end());
    std::vector<HANDLE> hs; std::vector<StockIwd> src;
    for (auto& e : iwds) {
        HANDLE h = CreateFileW(e.second.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        hs.push_back(h);
        src.push_back(StockIwd{e.first, new HandleZipReader(h)});
    }
    int r = GenerateFrom(src, patchDir, outIwd, log);
    for (auto& s : src) delete s.rd;
    for (auto h : hs) CloseHandle(h);
    return r;
}

} // namespace menupatch
