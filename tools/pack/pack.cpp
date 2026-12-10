// CoD2 Online packer: builds the single-file CoD2Online.exe = launcher stub + compressed payload.
//
//   pack --stub launcher.exe --out CoD2Online.exe --stage <dir> [--stage <dir2> ...]
//        [--rename from=to] [--mod-version X] [--args "..."] [--exclude name] [--no-default-excludes]
//
// Stages are overlaid in order (later wins), so the game install can be used read-only in place.
// --rename applies to the stage given just before it, e.g. the game's own Miles DLL:
//   --stage "<Steam CoD2>" --rename mss32.dll=mss32_orig.dll --stage build\mod
// (our proxy mss32.dll comes from build\mod; the original must be kept as mss32_orig.dll).
// Uses only the Windows Compression API (LZMS) and CNG SHA-256. Chunks that do not compress
// (the game's .iwd files are already deflated) are stored raw.
// If a stage holds CoD2MP_s.exe, its icon is copied into the output exe (CopyIcons); nothing icon-related is in git.
#include "../../launcher/pak_format.h"
#include <compressapi.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <algorithm>
#include <stdio.h>
#pragma comment(lib, "cabinet.lib")
#pragma comment(lib, "bcrypt.lib")
namespace fs = std::filesystem;
using namespace pak;

static std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static std::string U8(const fs::path& p) { auto u = p.u8string(); return std::string(u.begin(), u.end()); }

struct SrcFile { std::string rel; fs::path full; uint64_t size; };
struct Task { uint32_t file; uint64_t off; uint32_t len; };
struct Result { std::vector<uint8_t> data; uint8_t method = 0; bool ready = false; bool fail = false; };

static bool ReadAt(HANDLE h, uint64_t off, void* buf, uint32_t len) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    DWORD got = 0; return ReadFile(h, buf, len, &got, nullptr) && got == len;
}
static bool WriteAll(HANDLE h, const void* p, size_t n) {
    const uint8_t* b = (const uint8_t*)p;
    while (n) { DWORD k = n > (1u << 26) ? (1u << 26) : (DWORD)n, w = 0; if (!WriteFile(h, b, k, &w, nullptr) || !w) return false; b += w; n -= w; }
    return true;
}
static std::string FmtMB(uint64_t b) { char s[32]; sprintf_s(s, "%.1f MB", b / 1048576.0); return s; }

// Gives the output exe the game's icon: copies the first RT_GROUP_ICON of the staged game exe and its RT_ICON images into
// the stub copy (the icon is Activision's, so it is never in git; it is taken from the user's/owner's own game at pack
// time). Must run BEFORE the payload is appended: UpdateResource rewrites the PE and would drop an overlay.
// Returns false (and changes nothing) if the source has no icon or anything fails; packing goes on without an icon.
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

int main(int argc, char** argv) {
    std::string stub, out, modVersion, args;
    std::vector<std::string> stages; std::set<std::string> excl;
    std::vector<std::map<std::string, std::string>> renames;   // per stage: lowercase rel -> new rel
    bool defExcl = true;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i]; auto next = [&]() -> std::string { if (i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", a.c_str()); exit(2); } return argv[++i]; };
        if (a == "--stub") stub = next(); else if (a == "--out") out = next(); else if (a == "--stage") { stages.push_back(next()); renames.emplace_back(); }
        else if (a == "--rename") {
            std::string v = next(); size_t eq = v.find('=');
            if (stages.empty() || eq == std::string::npos || eq == 0 || eq + 1 == v.size()) { fprintf(stderr, "--rename from=to must follow a --stage\n"); return 2; }
            std::string from = v.substr(0, eq), to = v.substr(eq + 1);
            for (auto& c : from) if (c == '/') c = '\\'; for (auto& c : to) if (c == '/') c = '\\';
            if (!SafeRelPath(to)) { fprintf(stderr, "unsafe --rename target %s\n", to.c_str()); return 2; }
            renames.back()[Lower(from)] = to;
        }
        else if (a == "--mod-version") modVersion = next(); else if (a == "--args") args = next();
        else if (a == "--exclude") excl.insert(Lower(next())); else if (a == "--no-default-excludes") defExcl = false;
        else { fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
    }
    if (stub.empty() || out.empty() || stages.empty()) {
        fprintf(stderr, "usage: pack --stub launcher.exe --out CoD2Online.exe --stage dir [--stage dir...] [--mod-version X] [--args \"...\"] [--exclude name]\n");
        return 2;
    }
    if (defExcl) // players = profiles/config (user state), mods = third-party mods (never shipped),
    // steam_appid.txt must never sit next to the game exe (Steam DRM of AppID 2630, docs\STEAM.md).
    for (const char* e : {"servercache.dat", "games_mp.log", "hunkusage.dat", "instscript.vdf", "pb", "punkbuster", "*.log",
                          "players", "mods", "steam_appid.txt",
                          // our menu iwd is generated by the launcher on the user's machine from the stock iwds
                          // (Activision-derived): never packed, the payload carries patches\*.patch instead
                          "zz_cod2online.iwd"}) excl.insert(e);
    auto excluded = [&](const std::string& relLower) {
        // match any path component, or *.ext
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

    auto t0 = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };

    // ---- gather (later stages override earlier) ----
    std::map<std::string, SrcFile> merged;   // key: lowercase rel
    for (size_t si = 0; si < stages.size(); si++) {
        const std::string& st = stages[si];
        std::error_code ec;
        if (!fs::is_directory(st, ec)) { fprintf(stderr, "stage not a directory: %s\n", st.c_str()); return 1; }
        for (auto it = fs::recursive_directory_iterator(st, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file()) continue;
            std::string rel = U8(fs::relative(it->path(), st));
            for (auto& c : rel) if (c == '/') c = '\\';
            std::string rl = Lower(rel);
            if (excluded(rl)) continue;
            auto rn = renames[si].find(rl);
            if (rn != renames[si].end()) { printf("rename %s -> %s\n", rel.c_str(), rn->second.c_str()); rel = rn->second; rl = Lower(rel); }
            if (!SafeRelPath(rel)) { fprintf(stderr, "skipping unsafe path %s\n", rel.c_str()); continue; }
            merged[rl] = SrcFile{rel, it->path(), (uint64_t)it->file_size()};
        }
    }
    std::vector<SrcFile> files; for (auto& kv : merged) files.push_back(kv.second);
    if (files.empty()) { fprintf(stderr, "no files\n"); return 1; }
    unsigned nthreads = std::thread::hardware_concurrency(); if (nthreads < 2) nthreads = 2; if (nthreads > 24) nthreads = 24;

    Index ix; ix.modVersion = modVersion; ix.args = args;
    bool hasExe = false; uint64_t rawTotal = 0;
    for (auto& f : files) { FileEnt e; e.path = f.rel; e.size = f.size; ix.files.push_back(e); rawTotal += f.size; if (Lower(f.rel) == "cod2mp_s.exe") hasExe = true; }
    if (!hasExe) ix.flags |= kFlagNeedsSteamBase;
    printf("files: %zu, raw %s, threads %u, mode: %s\n", files.size(), FmtMB(rawTotal).c_str(), nthreads, hasExe ? "embedded game" : "mod-only (needs Steam install)");

    // ---- pass 1: per-file SHA-256 (parallel) ----
    {
        std::atomic<size_t> next{0}; std::atomic<bool> bad{false};
        std::vector<std::thread> th;
        for (unsigned t = 0; t < nthreads; t++) th.emplace_back([&] {
            std::vector<uint8_t> buf(4u << 20);
            for (;;) {
                size_t i = next++; if (i >= files.size()) return;
                HANDLE h = CreateFileW(files[i].full.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (h == INVALID_HANDLE_VALUE) { bad = true; return; }
                Sha256 s; uint64_t left = files[i].size;
                while (left) { DWORD k = left > buf.size() ? (DWORD)buf.size() : (DWORD)left, g = 0; if (!ReadFile(h, buf.data(), k, &g, nullptr) || !g) { bad = true; break; } s.update(buf.data(), g); left -= g; }
                CloseHandle(h); s.final(ix.files[i].sha);
            }
        });
        for (auto& t : th) t.join();
        if (bad) { fprintf(stderr, "read error while hashing\n"); return 1; }
        printf("hashed in %.1fs\n", since());
    }

    // ---- tasks ----
    std::vector<Task> tasks;
    for (size_t i = 0; i < files.size(); i++) {
        ix.files[i].firstChunk = (uint32_t)tasks.size();
        for (uint64_t o = 0; o < files[i].size; o += kChunkSize) tasks.push_back({(uint32_t)i, o, (uint32_t)std::min<uint64_t>(kChunkSize, files[i].size - o)});
    }
    ix.chunks.resize(tasks.size());

    // ---- output: stub copy ----
    if (!CopyFileA(stub.c_str(), out.c_str(), FALSE)) { fprintf(stderr, "cannot copy stub (err %lu)\n", GetLastError()); return 1; }
    for (auto& f : files) if (Lower(f.rel) == "cod2mp_s.exe" && !CopyIcons(f.full, out)) printf("icon: none copied (game exe has no usable icon)\n");
    HANDLE ho = CreateFileA(out.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (ho == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot open output\n"); return 1; }
    LARGE_INTEGER sz{}; GetFileSizeEx(ho, &sz); uint64_t pos = (uint64_t)sz.QuadPart;
    { LARGE_INTEGER z; z.QuadPart = (LONGLONG)pos; SetFilePointerEx(ho, z, nullptr, FILE_BEGIN); }
    // Drop any existing overlay on the stub (stub should be bare, but be safe): ignore.

    // ---- pass 2: compress (parallel), write in order ----
    std::vector<Result> res(tasks.size());
    std::mutex mu; std::condition_variable cv; size_t written = 0; std::atomic<size_t> nextTask{0}; std::atomic<bool> abortAll{false};
    const size_t window = nthreads * 3;
    std::vector<std::thread> th;
    for (unsigned t = 0; t < nthreads; t++) th.emplace_back([&] {
        COMPRESSOR_HANDLE cl = nullptr, cx = nullptr;
        CreateCompressor(COMPRESS_ALGORITHM_LZMS | COMPRESS_RAW, nullptr, &cl);
        { DWORD bs = kChunkSize; SetCompressorInformation(cl, COMPRESS_INFORMATION_CLASS_BLOCK_SIZE, &bs, sizeof bs); }
        CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF | COMPRESS_RAW, nullptr, &cx);
        std::vector<uint8_t> src(kChunkSize), dst(kChunkSize + (1u << 16));
        std::vector<HANDLE> hs(files.size(), INVALID_HANDLE_VALUE);   // handle cache per thread
        for (;;) {
            size_t i = nextTask++; if (i >= tasks.size() || abortAll) break;
            { std::unique_lock<std::mutex> lk(mu); cv.wait(lk, [&] { return i < written + window || abortAll; }); }
            if (abortAll) break;
            Task& tk = tasks[i]; Result r;
            HANDLE& h = hs[tk.file];
            if (h == INVALID_HANDLE_VALUE) h = CreateFileW(files[tk.file].full.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
            if (h == INVALID_HANDLE_VALUE || !ReadAt(h, tk.off, src.data(), tk.len)) r.fail = true;
            else {
                bool tryLzms = true;
                if (tk.len > 65536) {   // quick probe: already-compressed data is stored raw
                    SIZE_T po = 0; Compress(cx, src.data(), 65536, dst.data(), 65536 + 4096, &po);
                    if (po == 0 || po > 65536 * 95 / 100) tryLzms = false;
                }
                SIZE_T co = 0;
                if (tryLzms && Compress(cl, src.data(), tk.len, dst.data(), (SIZE_T)dst.size(), &co) && co < (SIZE_T)tk.len * 97 / 100) {
                    r.method = kMethodLzms; r.data.assign(dst.begin(), dst.begin() + co);
                } else { r.method = kMethodRaw; r.data.assign(src.begin(), src.begin() + tk.len); }
            }
            r.ready = true;
            { std::lock_guard<std::mutex> lk(mu); res[i] = std::move(r); }
            cv.notify_all();
        }
        for (HANDLE h : hs) if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (cl) CloseCompressor(cl); if (cx) CloseCompressor(cx);
    });
    int rc = 0; uint64_t payloadBytes = 0;
    double lastPrint = 0;
    for (size_t i = 0; i < tasks.size(); i++) {
        Result r;
        { std::unique_lock<std::mutex> lk(mu); cv.wait(lk, [&] { return res[i].ready; }); r = std::move(res[i]); res[i] = Result{}; res[i].ready = true; }
        if (r.fail) { fprintf(stderr, "read/compress failure at chunk %zu\n", i); rc = 1; abortAll = true; cv.notify_all(); break; }
        ix.chunks[i].offset = pos; ix.chunks[i].csize = (uint32_t)r.data.size(); ix.chunks[i].method = r.method;
        if (!WriteAll(ho, r.data.data(), r.data.size())) { fprintf(stderr, "write failed\n"); rc = 1; abortAll = true; cv.notify_all(); break; }
        pos += r.data.size(); payloadBytes += r.data.size();
        { std::lock_guard<std::mutex> lk(mu); written = i + 1; } cv.notify_all();
        if (since() - lastPrint > 5) { lastPrint = since(); printf("  %zu/%zu chunks, %s written, %.0fs\n", i + 1, tasks.size(), FmtMB(payloadBytes).c_str(), since()); fflush(stdout); }
    }
    abortAll = (rc != 0); cv.notify_all();
    for (auto& t : th) t.join();
    if (rc) { CloseHandle(ho); DeleteFileA(out.c_str()); return rc; }

    // ---- index + footer ----
    std::vector<uint8_t> idx = Serialize(ix);
    Footer ft{}; ft.indexOffset = pos; ft.indexSize = idx.size(); Sha256Buf(idx.data(), idx.size(), ft.indexSha);
    ft.formatVersion = kFormatVersion; memcpy(ft.magic, kMagic, 8);
    bool ok = WriteAll(ho, idx.data(), idx.size()) && WriteAll(ho, &ft, sizeof ft);
    CloseHandle(ho);
    if (!ok) { fprintf(stderr, "write failed\n"); DeleteFileA(out.c_str()); return 1; }
    uint64_t total = pos + idx.size() + sizeof ft;
    printf("done in %.1fs: payload id %s, payload %s (raw %s), exe %s\n", since(), Hex(ft.indexSha, 8).c_str(),
           FmtMB(payloadBytes).c_str(), FmtMB(rawTotal).c_str(), FmtMB(total).c_str());
    if (total >= 0xFFFFFFFFull) { fprintf(stderr, "WARNING: exe is >= 4 GB\n"); }
    return 0;
}
