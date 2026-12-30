// CoD2 Online packer: builds the VFS repack (CoD2Online.exe + CoD2Online.bin[.NNN]).
//
//   pack --stub launcher.exe --out CoD2Online.exe --stage <vanilla dir> [--rename from=to] [--mod-stage <mod dir>]
//        [--mod-version X] [--repack-version X] [--args "..."] [--exclude name] [--no-default-excludes]
//        [--bin-dir <dir>] [--bin-base <name>] [--dat] [--reuse <CoD2Online.dat or an exe of the old form>]
//
// --dat (the repack for players): the exe is the stub byte for byte, so a code signature stays valid; mod blob, index and
// trailer go to <out>.dat next to it. Without it (tests) they go behind the stub in the exe, as launchers up to 0.3.8 have them.
// --reuse: no --stage; the vanilla index and the hashes of the .bin parts come from an existing repack whose .bin files stay as
// they are. Only the mod files (--mod-stage) are new.
//
// Vanilla files (from --stage) are stored raw, each file wholly inside one <.bin> part (< 2 GiB per part);
// our mod files (from --mod-stage) are stored raw in a small mod blob in the exe overlay. If no staged
// directory holds CoD2MP_s.exe, the output is the public mod-only payload (no bins, NeedsSteamBase);
// in that case all staged files go into the mod blob.
// Uses CNG SHA-256 only. No compression (the VFS reads the raw data directly).
// If a stage holds CoD2MP_s.exe, its icon is copied into the output exe (CopyIcons); nothing icon-related is in git.
#include "../../launcher/cod2pack.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <thread>
#include <algorithm>
#include <stdio.h>
#pragma comment(lib, "bcrypt.lib")
namespace fs = std::filesystem;
using namespace cod2p;
using pak::Sha256;
using pak::Hex;

static std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static std::string U8(const fs::path& p) { auto u = p.u8string(); return std::string(u.begin(), u.end()); }
static std::wstring Widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static std::string Narrow(const wchar_t* w) { return U8(fs::path(w)); }
static std::string FmtMB(uint64_t b) { char s[32]; sprintf_s(s, "%.1f MB", b / 1048576.0); return s; }

struct SrcFile { std::string rel; fs::path full; uint64_t size; uint8_t sha[32] = {}; };

static bool HashFile(const fs::path& p, const uint8_t* expectedSize, uint8_t out[32]) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    Sha256 s; std::vector<uint8_t> buf(4u << 20); uint64_t total = 0; bool ok = true;
    for (;;) {
        DWORD g = 0;
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &g, nullptr)) { ok = false; break; }
        if (!g) break;
        s.update(buf.data(), g); total += g;
    }
    CloseHandle(h);
    if (!ok || (expectedSize && total != (uint64_t)*expectedSize)) return false;
    s.final(out);
    return true;
}

// Gives the output exe the game's icon: copies the first RT_GROUP_ICON of the staged game exe and its RT_ICON images into
// the stub copy (the icon is Activision's, so it is never in git; it is taken from the owner's own game at pack time).
// Must run BEFORE the payload is appended: UpdateResource rewrites the PE and would drop an overlay.
#pragma pack(push, 2)
struct GrpIconDir { WORD reserved, type, count; };
struct GrpIconEnt { BYTE w, h, colors, reserved; WORD planes, bits; DWORD bytes; WORD id; };
#pragma pack(pop)
static BOOL CALLBACK FirstName(HMODULE, LPCWSTR, LPWSTR name, LONG_PTR p) {
    auto* out = (std::wstring*)p; *out = IS_INTRESOURCE(name) ? L"#" + std::to_wstring((ULONG_PTR)name) : std::wstring(name); return FALSE;
}
static bool CopyIcons(const fs::path& src, const std::string& out) {
    HMODULE m = LoadLibraryExW(src.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!m) return false;
    bool ok = false; std::wstring gname;
    EnumResourceNamesW(m, MAKEINTRESOURCEW(14) /*RT_GROUP_ICON*/, FirstName, (LONG_PTR)&gname);
    HRSRC r = gname.empty() ? nullptr : FindResourceW(m, gname[0] == L'#' ? MAKEINTRESOURCEW(_wtoi(gname.c_str() + 1)) : gname.c_str(), MAKEINTRESOURCEW(14));
    HGLOBAL g = r ? LoadResource(m, r) : nullptr; DWORD gsz = r ? SizeofResource(m, r) : 0;
    const BYTE* gp = g ? (const BYTE*)LockResource(g) : nullptr;
    if (gp && gsz >= sizeof(GrpIconDir)) {
        const GrpIconDir* d = (const GrpIconDir*)gp; const GrpIconEnt* e = (const GrpIconEnt*)(gp + sizeof(GrpIconDir));
        if (d->type == 1 && d->count && gsz >= sizeof(GrpIconDir) + d->count * sizeof(GrpIconEnt)) {
            HANDLE u = BeginUpdateResourceA(out.c_str(), FALSE);
            ok = u != nullptr;
            const WORD lang = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
            for (WORD i = 0; ok && i < d->count; i++) {
                HRSRC ri = FindResourceW(m, MAKEINTRESOURCEW(e[i].id), MAKEINTRESOURCEW(3) /*RT_ICON*/);
                HGLOBAL gi = ri ? LoadResource(m, ri) : nullptr; void* pi = gi ? LockResource(gi) : nullptr;
                ok = pi && UpdateResourceW(u, MAKEINTRESOURCEW(3), MAKEINTRESOURCEW(e[i].id), lang, pi, SizeofResource(m, ri));
            }
            if (ok) ok = UpdateResourceW(u, MAKEINTRESOURCEW(14), MAKEINTRESOURCEW(1), lang, (void*)gp, gsz);
            if (u && !EndUpdateResourceW(u, !ok)) ok = false;
            if (ok) printf("icon: %u image(s) copied from %s\n", d->count, U8(src).c_str());
        }
    }
    FreeLibrary(m);
    return ok;
}

static bool ReadWhole(const fs::path& p, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; if (!GetFileSizeEx(h, &sz) || sz.QuadPart > (LONGLONG)(1ull << 32)) { CloseHandle(h); return false; }
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    bool ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size());
    CloseHandle(h);
    return ok;
}
static bool WriteAll(HANDLE h, const void* p, size_t n) {
    const uint8_t* b = (const uint8_t*)p;
    while (n) { DWORD k = n > (1u << 26) ? (1u << 26) : (DWORD)n, w = 0; if (!WriteFile(h, b, k, &w, nullptr) || !w) return false; b += w; n -= w; }
    return true;
}

int main(int argc, char** argv) {
    std::string stub, out, modVersion, repackVersion, args, binDir, binBase, reuse;
    std::vector<std::string> stages, modStages;
    std::set<std::string> excl;
    std::vector<std::map<std::string, std::string>> renames, modRenames;
    bool defExcl = true, lastMod = false, dat = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i]; auto next = [&]() -> std::string { if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", a.c_str()); exit(2); } return argv[++i]; };
        if (a == "--stub") stub = next(); else if (a == "--out") out = next();
        else if (a == "--stage") { stages.push_back(next()); renames.emplace_back(); lastMod = false; }
        else if (a == "--mod-stage") { modStages.push_back(next()); modRenames.emplace_back(); lastMod = true; }
        else if (a == "--rename") {
            std::string v = next(); size_t eq = v.find('=');
            if ((stages.empty() && modStages.empty()) || eq == std::string::npos || eq == 0 || eq + 1 == v.size()) { fprintf(stderr, "--rename from=to must follow a --stage\n"); return 2; }
            std::string from = v.substr(0, eq), to = v.substr(eq + 1);
            for (auto& c : from) if (c == '/') c = '\\'; for (auto& c : to) if (c == '/') c = '\\';
            if (!pak::SafeRelPath(to)) { fprintf(stderr, "unsafe --rename target %s\n", to.c_str()); return 2; }
            if (lastMod && !modRenames.empty()) modRenames.back()[Lower(from)] = to;
            else if (!renames.empty()) renames.back()[Lower(from)] = to;
            else modRenames.back()[Lower(from)] = to;
        }
        else if (a == "--mod-version") modVersion = next(); else if (a == "--repack-version") repackVersion = next();
        else if (a == "--args") args = next();
        else if (a == "--exclude") excl.insert(Lower(next())); else if (a == "--no-default-excludes") defExcl = false;
        else if (a == "--bin-dir") binDir = next(); else if (a == "--bin-base") binBase = next();
        else if (a == "--dat") dat = true; else if (a == "--reuse") reuse = next();
        else { fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
    }
    if (stub.empty() || out.empty() || (stages.empty() && modStages.empty())) {
        fprintf(stderr, "usage: pack --stub launcher.exe --out CoD2Online.exe --stage dir [--mod-stage dir] [--mod-version X] ...\n");
        return 2;
    }
    if (defExcl) // players = profiles/config (user state), mods = third-party mods (never shipped),
    // steam_appid.txt must never sit next to the game exe (Steam DRM of AppID 2630, docs\STEAM.md).
    for (const char* e : {"servercache.dat", "games_mp.log", "hunkusage.dat", "instscript.vdf", "pb", "punkbuster", "*.log",
                          "players", "mods", "steam_appid.txt", "zz_cod2online.iwd"}) excl.insert(e);
    auto excluded = [&](const std::string& relLower) {
        size_t i = 0;
        while (i <= relLower.size()) {
            size_t j = relLower.find_first_of("\\/", i); if (j == std::string::npos) j = relLower.size();
            std::string part = relLower.substr(i, j - i);
            if (excl.count(part)) return true;
            for (auto& e : excl) if (e.size() > 1 && e[0] == '*' && part.size() >= e.size() - 1 && part.compare(part.size() - (e.size() - 1), e.size() - 1, e, 1, std::string::npos) == 0) return true;
            i = j + 1;
        }
        return false;
    };
    auto gather = [&](const std::vector<std::string>& dirs, const std::vector<std::map<std::string, std::string>>& rns, std::map<std::string, SrcFile>& merged) {
        for (size_t si = 0; si < dirs.size(); si++) {
            const std::string& st = dirs[si];
            std::error_code ec;
            if (!fs::is_directory(st, ec)) { fprintf(stderr, "stage not a directory: %s\n", st.c_str()); exit(1); }
            for (auto it = fs::recursive_directory_iterator(st, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) break;
                if (!it->is_regular_file()) continue;
                std::string rel = U8(fs::relative(it->path(), st));
                for (auto& c : rel) if (c == '/') c = '\\';
                std::string rl = Lower(rel);
                if (excluded(rl)) continue;
                auto rn = rns[si].find(rl);
                if (rn != rns[si].end()) { printf("rename %s -> %s\n", rel.c_str(), rn->second.c_str()); rel = rn->second; rl = Lower(rel); }
                if (!pak::SafeRelPath(rel)) { fprintf(stderr, "skipping unsafe path %s\n", rel.c_str()); continue; }
                merged[rl] = SrcFile{rel, it->path(), (uint64_t)it->file_size()};
            }
        }
    };

    auto t0 = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };

    // ---- gather ----
    std::map<std::string, SrcFile> vanMap, modMap; uint64_t vanRaw0 = 0;
    gather(stages, renames, vanMap);
    gather(modStages, modRenames, modMap);
    bool fullMode = vanMap.count("cod2mp_s.exe") != 0 || !reuse.empty();
    Trailer was{}; Index wasIx;
    if (!reuse.empty()) {
        std::vector<uint8_t> f;
        if (!stages.empty() || !ReadWhole(reuse, f) || f.size() < sizeof was) { fprintf(stderr, "--reuse: cannot read %s, or --stage given too\n", reuse.c_str()); return 1; }
        memcpy(&was, f.data() + f.size() - sizeof was, sizeof was);
        uint8_t h[32]; const uint8_t* ov = nullptr;
        if (TrailerValid(was) && was.overlaySize <= f.size() && was.vanIdxOff + was.vanIdxSize <= was.overlaySize) { ov = f.data() + f.size() - was.overlaySize + was.vanIdxOff; pak::Sha256Buf(ov, (size_t)was.vanIdxSize, h); }
        if (!ov || memcmp(h, was.vanIdxSha, 32) || !ParseIndex(ov, (size_t)was.vanIdxSize, wasIx)) { fprintf(stderr, "--reuse: no valid repack data in %s\n", reuse.c_str()); return 1; }
        vanRaw0 = was.vanRawBytes;
    }
    if (!fullMode) {
        // public mod-only payload: every staged file is a mod file
        for (auto& kv : vanMap) modMap[kv.first] = kv.second;
        vanMap.clear();
    } else {
        // mod files win over vanilla files with the same path (their bytes are never duplicated in the vanilla index)
        for (auto& kv : modMap) vanMap.erase(kv.first);
    }
    std::vector<SrcFile> vanFiles, modFiles;
    for (auto& kv : vanMap) vanFiles.push_back(kv.second);
    for (auto& kv : modMap) modFiles.push_back(kv.second);
    if (vanFiles.empty() && modFiles.empty()) { fprintf(stderr, "no files\n"); return 1; }
    uint64_t vanRaw = vanRaw0; for (auto& f : vanFiles) vanRaw += f.size;
    printf("files: %zu, vanilla raw %s, mode: %s (%zu vanilla + %zu mod)\n", vanFiles.size() + modFiles.size(), FmtMB(vanRaw).c_str(),
           fullMode ? "embedded game" : "mod-only (needs Steam install)", vanFiles.size(), modFiles.size());

    // ---- output: stub copy + icon ----
    if (!CopyFileA(stub.c_str(), out.c_str(), FALSE)) { fprintf(stderr, "cannot copy stub (err %lu)\n", GetLastError()); return 1; }
    if (fullMode && !dat && reuse.empty() && !CopyIcons(vanMap["cod2mp_s.exe"].full, out)) printf("icon: none copied (game exe has no usable icon)\n");

    // ---- bin base/dir ----
    fs::path outPath(out);
    if (binDir.empty()) binDir = outPath.parent_path().string();
    if (binBase.empty()) binBase = outPath.stem().string();
    if (binBase.empty()) binBase = "CoD2Online";
    uint64_t split = kDefaultSplit;

    // ---- write vanilla bins (raw; one file wholly in one bin) ----
    std::vector<uint64_t> binSizes; std::vector<std::string> binPaths;
    struct BinInfo { uint64_t streamOffset = 0, dataSize = 0; };
    std::vector<BinInfo> bins;
    Index ix; ix.modVersion = modVersion; ix.args = args;
    if (!fullMode) ix.flags |= kFlagNeedsSteamBase;
    if (!reuse.empty()) { ix.files = wasIx.files; if (args.empty()) ix.args = wasIx.args; }
    {
        std::vector<uint8_t> buf(4u << 20);
        HANDLE cur = INVALID_HANDLE_VALUE;
        uint64_t curData = 0, streamOff = 0;
        auto closeBin = [&]() {
            if (cur == INVALID_HANDLE_VALUE) return;
            // placeholder header is written in the finalize pass once buildId is known
            CloseHandle(cur); cur = INVALID_HANDLE_VALUE;
        };
        auto openBin = [&]() -> bool {
            closeBin();
            uint32_t idx = (uint32_t)bins.size();
            std::string p = (fs::path(binDir) / (binBase + BinName(idx))).string();
            cur = CreateFileA(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (cur == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create bin %s (err %lu)\n", p.c_str(), GetLastError()); return false; }
            uint8_t zero[sizeof(BinHeader)] = {};
            if (!WriteAll(cur, zero, sizeof zero)) return false;
            bins.push_back(BinInfo{streamOff, 0});
            binPaths.push_back(p);
            curData = 0;
            return true;
        };
        for (size_t i = 0; i < vanFiles.size(); i++) {
            SrcFile& f = vanFiles[i];
            if (f.size > (2ull << 30) - 4096) { fprintf(stderr, "file too large for one part: %s (%llu bytes)\n", f.rel.c_str(), (unsigned long long)f.size); return 1; }
            if (cur == INVALID_HANDLE_VALUE || (curData && curData + f.size > split)) { if (!openBin()) return 1; }
            BinInfo& bi = bins.back();
            ix.files.push_back(Entry{f.rel, f.size, {}, bi.streamOffset + curData});
            Entry& e = ix.files.back();
            HANDLE src = CreateFileW(f.full.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (src == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot read %s\n", f.rel.c_str()); return 1; }
            Sha256 sh; uint64_t left = f.size;
            while (left) {
                DWORD k = left > buf.size() ? (DWORD)buf.size() : (DWORD)left, g = 0;
                if (!ReadFile(src, buf.data(), k, &g, nullptr) || !g) { fprintf(stderr, "read error %s\n", f.rel.c_str()); CloseHandle(src); return 1; }
                sh.update(buf.data(), g);
                if (!WriteAll(cur, buf.data(), g)) { fprintf(stderr, "write error (disk full?) %s\n", f.rel.c_str()); CloseHandle(src); return 1; }
                left -= g;
            }
            CloseHandle(src);
            sh.final(e.sha);
            curData += f.size; bi.dataSize += f.size; streamOff += f.size;
        }
        closeBin();
        for (auto& bi : bins) { binSizes.push_back(sizeof(BinHeader) + bi.dataSize); }
        printf("vanilla: %zu bin(s), %s raw, written in %.1fs\n", bins.size(), FmtMB(vanRaw).c_str(), since());
    }

    // ---- mod blob ----
    std::vector<Entry> modEnts; std::vector<std::vector<uint8_t>> modContents;
    {
        Index mtmp;
        for (auto& f : modFiles) {
            std::vector<uint8_t> data;
            if (!ReadWhole(f.full, data) || data.size() != f.size) { fprintf(stderr, "cannot read mod file %s\n", f.rel.c_str()); return 1; }
            Entry e; e.path = f.rel; e.size = f.size;
            Sha256 s; s.update(data.data(), data.size()); s.final(e.sha);
            modEnts.push_back(e); modContents.push_back(std::move(data));
        }
    }
    std::vector<uint8_t> modBlob = SerializeModBlob(modEnts, modContents, modVersion);
    modContents.clear(); modContents.shrink_to_fit();

    // ---- index + buildId ----
    std::vector<uint8_t> idx = SerializeIndex(ix);
    uint8_t idxSha[32]; pak::Sha256Buf(idx.data(), idx.size(), idxSha);
    Trailer tr{}; memcpy(tr.magic, kMagicTrailer, 8); tr.format = kFormat; tr.trailerSize = sizeof(Trailer);
    memcpy(tr.buildId, idxSha, 16);

    // ---- finalize bins: real headers with buildId, then SHA-256 of each part ----
    for (size_t i = 0; i < bins.size(); i++) {
        BinHeader bh{}; memcpy(bh.magic, kMagicBin, 8); bh.format = kFormat; bh.index = (uint32_t)i; bh.count = (uint32_t)bins.size();
        bh.headerSize = sizeof(BinHeader); memcpy(bh.buildId, tr.buildId, 16); bh.dataSize = bins[i].dataSize; bh.streamOffset = bins[i].streamOffset;
        HANDLE h = CreateFileA(binPaths[i].c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot reopen bin %s\n", binPaths[i].c_str()); return 1; }
        LARGE_INTEGER z{}; SetFilePointerEx(h, z, nullptr, FILE_BEGIN);
        bool ok = WriteAll(h, &bh, sizeof bh) && FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok) { fprintf(stderr, "cannot write bin header %s\n", binPaths[i].c_str()); return 1; }
        tr.binSize[i] = bins[i].dataSize + sizeof(BinHeader);
        if (fs::file_size(binPaths[i]) != tr.binSize[i] || !HashFile(binPaths[i], nullptr, tr.binSha[i])) {
            fprintf(stderr, "cannot hash %s\n", binPaths[i].c_str()); return 1;
        }
    }
    tr.binCount = (uint32_t)bins.size();
    if (!reuse.empty()) {   // the .bin files carry this buildId
        tr.binCount = was.binCount; memcpy(tr.buildId, was.buildId, sizeof tr.buildId);
        memcpy(tr.binSize, was.binSize, sizeof tr.binSize); memcpy(tr.binSha, was.binSha, sizeof tr.binSha);
    }

    // ---- overlay: mod blob + index + trailer; to the .dat, or behind the stub in the exe ----
    tr.modOff = 0; tr.modSize = modBlob.size();
    pak::Sha256Buf(modBlob.data(), modBlob.size(), tr.modSha);
    tr.vanIdxOff = modBlob.size(); tr.vanIdxSize = idx.size(); memcpy(tr.vanIdxSha, idxSha, 32);
    tr.vanRawBytes = vanRaw;
    strncpy_s(tr.repackVersion, (repackVersion.empty() ? modVersion : repackVersion).c_str(), _TRUNCATE);
    strncpy_s(tr.modVersion, modVersion.c_str(), _TRUNCATE);
    if (!reuse.empty()) binBase = Narrow(was.binBase);
    std::wstring wbase = Widen(binBase); wcsncpy_s(tr.binBase, wbase.c_str(), _TRUNCATE);
    tr.overlaySize = (uint64_t)modBlob.size() + idx.size() + sizeof(Trailer);
    pak::Sha256Buf((const uint8_t*)&tr, offsetof(Trailer, sha), tr.sha);

    if (dat) out = fs::path(out).replace_extension(".dat").string();
    HANDLE ho = CreateFileA(out.c_str(), GENERIC_WRITE, 0, nullptr, dat ? CREATE_ALWAYS : OPEN_EXISTING, 0, nullptr);
    if (ho == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot open output\n"); return 1; }
    LARGE_INTEGER sz{}; GetFileSizeEx(ho, &sz);
    SetFilePointerEx(ho, sz, nullptr, FILE_BEGIN);   // append right after the stub (FILE_END adds the offset)
    bool ok = WriteAll(ho, modBlob.data(), modBlob.size()) && WriteAll(ho, idx.data(), idx.size()) && WriteAll(ho, &tr, sizeof tr) && FlushFileBuffers(ho);
    CloseHandle(ho);
    if (!ok) { fprintf(stderr, "write failed\n"); DeleteFileA(out.c_str()); return 1; }
    uint64_t total = (uint64_t)sz.QuadPart + tr.overlaySize;
    printf("done in %.1fs: trailer id %s, mod blob %s (%zu files), index %zu files (%zu bytes), bins %u, %s %s\n",
           since(), Hex(tr.sha, 8).c_str(), FmtMB(modBlob.size()).c_str(), modEnts.size(), ix.files.size(), idx.size(),
           tr.binCount, dat ? ".dat" : "exe", FmtMB(total).c_str());
    if (total >= (2ull << 30)) fprintf(stderr, "WARNING: exe is >= 2 GiB\n");
    return 0;
}
