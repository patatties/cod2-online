// Virtual filesystem reading vanilla game files straight from the repack .exe/.bin parts.
// Format: launcher/cod2pack.h (kFormat 2: raw stored data, files wholly inside one .bin part, trailer
// with index + hashes). Only the main module's IAT is patched (never all loaded modules via Toolhelp:
// that crashed games after a few seconds). Virtual handles are real disk handles (a CreateFile on the
// repack .exe) so CRT validation (GetFileType / GetFileInformationByHandle) sees a file.
// Small reads go through a read-ahead buffer per virtual handle (kReadAhead): the engine asks for a few hundred
// bytes at a time, and a real disk read for each of those is very slow under Wine.
#include "vfs.h"
#include "../core/log.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>

namespace vfs {
namespace {

constexpr uint32_t kVfsFormat = 2;
constexpr uint32_t kMaxBins = 16;
constexpr DWORD kReadAhead = 64 * 1024;   // read-ahead buffer per open virtual file; reads of this size or larger bypass it

#pragma pack(push, 1)
struct Trailer {
    char magic[8];
    uint32_t format, trailerSize;
    uint64_t overlaySize;
    uint64_t modOff, modSize;
    uint8_t modSha[32];
    uint64_t vanIdxOff, vanIdxSize;
    uint8_t vanIdxSha[32];
    uint8_t buildId[16];
    uint32_t binCount;
    uint64_t binSize[kMaxBins];
    uint8_t binSha[kMaxBins][32];
    uint64_t vanRawBytes;
    char repackVersion[24];
    char modVersion[48];
    wchar_t binBase[64];
    uint8_t sha[32];
};
struct BinHeader {
    char magic[8];
    uint32_t format, index, count, headerSize;
    uint8_t buildId[16];
    uint64_t dataSize, streamOffset;
    uint8_t reserved[8];
};
#pragma pack(pop)

struct Entry { std::wstring path, lower; uint64_t size = 0, off = 0; };
struct Bin { HANDLE h = INVALID_HANDLE_VALUE; uint64_t start = 0, dataSize = 0; };
// cache holds the file bytes [cacheOff, cacheOff + cacheLen). The archive is read-only, so they never go stale: a seek
// only moves pos, and VfsRead checks the requested range against the cache. Allocated on the first small read.
struct VFile {
    const Entry* e = nullptr;
    uint64_t pos = 0;
    std::unique_ptr<uint8_t[]> cache;
    uint64_t cacheOff = 0;
    DWORD cacheLen = 0;
};
struct VMap { const Entry* e = nullptr; uint64_t size = 0; };
struct VView { void* ptr = nullptr; size_t size = 0; };
struct VFind { std::vector<WIN32_FIND_DATAW> items; size_t idx = 0; };

// Real kernel32 entry points (resolved directly; our hooks call these to avoid recursion).
HANDLE(WINAPI* pCreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
HANDLE(WINAPI* pCreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
BOOL(WINAPI* pReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
BOOL(WINAPI* pSetFilePointerEx)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD);
DWORD(WINAPI* pSetFilePointer)(HANDLE, LONG, PLONG, DWORD);
BOOL(WINAPI* pCloseHandle)(HANDLE);
DWORD(WINAPI* pGetFileAttributesW)(LPCWSTR);
DWORD(WINAPI* pGetFileAttributesA)(LPCSTR);
BOOL(WINAPI* pGetFileAttributesExW)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
BOOL(WINAPI* pGetFileAttributesExA)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
BOOL(WINAPI* pCreateDirectoryW)(LPCWSTR, LPSECURITY_ATTRIBUTES);
BOOL(WINAPI* pCreateDirectoryA)(LPCSTR, LPSECURITY_ATTRIBUTES);
HANDLE(WINAPI* pFindFirstFileW)(LPCWSTR, LPWIN32_FIND_DATAW);
HANDLE(WINAPI* pFindFirstFileA)(LPCSTR, LPWIN32_FIND_DATAA);
BOOL(WINAPI* pFindNextFileW)(HANDLE, LPWIN32_FIND_DATAW);
BOOL(WINAPI* pFindNextFileA)(HANDLE, LPWIN32_FIND_DATAA);
BOOL(WINAPI* pFindClose)(HANDLE);

bool g_active = false;
std::wstring g_selfPath, g_root;
size_t g_rootLen = 0;
std::vector<Entry> g_entries;
std::unordered_map<std::wstring, size_t> g_fileMap;
std::unordered_set<std::wstring> g_dirs;
std::vector<Bin> g_bins;
std::recursive_mutex g_mx;
std::unordered_map<HANDLE, VFile> g_files;
std::unordered_map<HANDLE, VMap> g_maps;
std::unordered_map<void*, VView> g_views;
std::unordered_map<HANDLE, VFind> g_finds;
std::unordered_set<std::wstring> g_logged;
long g_opens = 0, g_misses = 0;

// Timing statistics: wall time spent inside our own hook handling, cumulative since the start and summed over all
// threads. Calls for real files only count our lookup; the timer stops before the original API is called.
enum StatKind { kStatRead, kStatOpen, kStatOther, kStatKinds };
std::atomic<uint64_t> g_statTicks[kStatKinds];
std::atomic<uint64_t> g_readCalls, g_readBytes;   // ReadFile on virtual files only
std::atomic<uint64_t> g_diskReads, g_cacheHits;   // ReadEntryAt calls; ReadFile calls served from the read-ahead buffer
thread_local int t_hookDepth = 0;

// Two QueryPerformanceCounter calls per outermost hook call. Nested calls (a log line inside a hook can make the
// engine write its console log, which comes back through CreateFileA) are part of the outer call's time.
class HookTimer {
public:
    explicit HookTimer(StatKind kind) : kind_(kind) { if (t_hookDepth++ == 0) QueryPerformanceCounter(&start_); }
    ~HookTimer() { Stop(); }
    HookTimer(const HookTimer&) = delete;
    HookTimer& operator=(const HookTimer&) = delete;
    void SetKind(StatKind kind) { kind_ = kind; }
    void Stop() {
        if (stopped_) return;
        stopped_ = true;
        if (--t_hookDepth != 0) return;
        LARGE_INTEGER end; QueryPerformanceCounter(&end);
        g_statTicks[kind_].fetch_add((uint64_t)(end.QuadPart - start_.QuadPart), std::memory_order_relaxed);
    }
private:
    StatKind kind_;
    bool stopped_ = false;
    LARGE_INTEGER start_{};
};

void LogStatsLine(long opens, const char* why) {
    LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
    uint64_t t[kStatKinds], total = 0;
    for (int i = 0; i < kStatKinds; ++i) total += t[i] = g_statTicks[i].load(std::memory_order_relaxed);
    auto ms = [&](uint64_t ticks) { return (unsigned long long)(ticks * 1000 / (uint64_t)freq.QuadPart); };
    log_info("vfs: %ld virtual opens (hooks %llu ms total: read %llu ms / %llu calls / %llu MB, disk reads %llu, cache hits %llu, open %llu ms, other %llu ms)%s%s%s",
             opens, ms(total), ms(t[kStatRead]), (unsigned long long)g_readCalls.load(std::memory_order_relaxed),
             (unsigned long long)(g_readBytes.load(std::memory_order_relaxed) >> 20),
             (unsigned long long)g_diskReads.load(std::memory_order_relaxed),
             (unsigned long long)g_cacheHits.load(std::memory_order_relaxed), ms(t[kStatOpen]), ms(t[kStatOther]),
             why ? " [" : "", why ? why : "", why ? "]" : "");
}

std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
bool StartsWithI(const std::wstring& s, const std::wstring& p) {
    return s.size() >= p.size() && _wcsnicmp(s.c_str(), p.c_str(), p.size()) == 0;
}
std::wstring FullPath(const wchar_t* p) {
    if (!p || !*p) return L"";
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(p, MAX_PATH * 2, buf, nullptr);
    if (!n || n >= MAX_PATH * 2) return L"";
    std::wstring s(buf, n);
    if (s.rfind(L"\\\\?\\", 0) == 0) s = s.substr(4);
    for (auto& c : s) if (c == L'/') c = L'\\';
    return s;
}
std::wstring StripTrail(std::wstring s) { while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back(); return s; }
std::wstring ParentOf(const std::wstring& p) { size_t i = p.find_last_of(L'\\'); return i == std::wstring::npos ? L"" : p.substr(0, i); }
std::wstring WidenU8(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::wstring WidenA(const char* s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n - 1, 0);
    MultiByteToWideChar(CP_ACP, 0, s, -1, &w[0], n);
    return w;
}

void LoadRealFns() {
    if (pCreateFileW) return;
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
#define RES(fn, name) fn = reinterpret_cast<decltype(fn)>(GetProcAddress(k, name))
    RES(pCreateFileW, "CreateFileW"); RES(pCreateFileA, "CreateFileA");
    RES(pReadFile, "ReadFile"); RES(pSetFilePointerEx, "SetFilePointerEx"); RES(pSetFilePointer, "SetFilePointer");
    RES(pCloseHandle, "CloseHandle");
    RES(pGetFileAttributesW, "GetFileAttributesW"); RES(pGetFileAttributesA, "GetFileAttributesA");
    RES(pGetFileAttributesExW, "GetFileAttributesExW"); RES(pGetFileAttributesExA, "GetFileAttributesExA");
    RES(pCreateDirectoryW, "CreateDirectoryW"); RES(pCreateDirectoryA, "CreateDirectoryA");
    RES(pFindFirstFileW, "FindFirstFileW"); RES(pFindFirstFileA, "FindFirstFileA");
    RES(pFindNextFileW, "FindNextFileW"); RES(pFindNextFileA, "FindNextFileA"); RES(pFindClose, "FindClose");
#undef RES
}

HANDLE MakeFakeHandle() {
    // A real disk handle to our own repack exe: CRT validation sees a file; all operations on it are served by hooks.
    return pCreateFileW(g_selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
}
bool RealReadAt(HANDLE h, uint64_t off, void* buf, size_t n) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    if (!pSetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    uint8_t* p = (uint8_t*)buf; size_t done = 0;
    while (done < n) { DWORD got = 0; if (!pReadFile(h, p + done, (DWORD)(n - done), &got, nullptr) || !got) return false; done += got; }
    return true;
}
bool RealWriteFileAll(HANDLE h, const void* buf, size_t n) {
    const uint8_t* p = (const uint8_t*)buf; size_t done = 0;
    while (done < n) { DWORD w = 0; if (!WriteFile(h, p + done, (DWORD)(n - done), &w, nullptr) || !w) return false; done += w; }
    return true;
}
bool ReadAtBin(int bi, uint64_t off, void* buf, size_t n) {
    if (bi < 0 || (size_t)bi >= g_bins.size()) return false;
    Bin& b = g_bins[bi];
    if (off + n > b.dataSize) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    return RealReadAt(b.h, sizeof(BinHeader) + off, buf, n);
}
int FindBin(const Entry* e) {
    for (size_t i = 0; i < g_bins.size(); ++i)
        if (e->off >= g_bins[i].start && e->off + e->size <= g_bins[i].start + g_bins[i].dataSize) return (int)i;
    return -1;
}
bool ReadEntryAt(const Entry* e, uint64_t off, void* buf, size_t n) {
    if (off + n > e->size) return false;
    int bi = FindBin(e);
    if (bi < 0) return false;
    g_diskReads.fetch_add(1, std::memory_order_relaxed);
    return ReadAtBin(bi, e->off - g_bins[bi].start + off, buf, n);
}
const Entry* FindEntry(const std::wstring& lowerRel) {
    auto it = g_fileMap.find(lowerRel);
    return it == g_fileMap.end() ? nullptr : &g_entries[it->second];
}
bool UnderRoot(const wchar_t* path, std::wstring& relLower, bool* dirExists, bool* fileExists) {
    std::wstring full = FullPath(path);
    if (full.empty()) return false;
    std::wstring low = Lower(full);
    if (low.size() == g_rootLen) {
        if (_wcsicmp(low.c_str(), g_root.c_str()) != 0) return false;
        relLower.clear();
        if (dirExists) *dirExists = true;
        if (fileExists) *fileExists = false;
        return true;
    }
    if (low.size() <= g_rootLen || !StartsWithI(low, g_root) || low[g_rootLen] != L'\\') return false;
    relLower = low.substr(g_rootLen + 1);
    bool isFile = FindEntry(relLower) != nullptr;
    bool isDir = g_dirs.count(relLower) != 0;
    if (fileExists) *fileExists = isFile;
    if (dirExists) *dirExists = isDir;
    return true;
}
bool PhysExists(const std::wstring& full) { DWORD a = pGetFileAttributesW(full.c_str()); return a != INVALID_FILE_ATTRIBUTES; }
bool PhysFileExists(const wchar_t* path) {
    std::wstring full = FullPath(path);
    if (full.empty()) return false;
    DWORD a = pGetFileAttributesW(full.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool EnsureDirChain(const std::wstring& dir) {
    if (dir.empty()) return true;
    DWORD a = pGetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = ParentOf(dir);
    if (!parent.empty()) EnsureDirChain(parent);
    pCreateDirectoryW(dir.c_str(), nullptr);
    return true;
}
bool Materialize(const Entry* e, const std::wstring& full) {
    EnsureDirChain(ParentOf(full));
    HANDLE o = pCreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (o == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> buf(4u << 20); uint64_t off = 0; bool ok = true;
    while (off < e->size) {
        DWORD k = (DWORD)std::min<uint64_t>(e->size - off, buf.size());
        if (!ReadEntryAt(e, off, buf.data(), k) || !RealWriteFileAll(o, buf.data(), k)) { ok = false; break; }
        off += k;
    }
    pCloseHandle(o);
    return ok;
}
std::string NarrowU8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
void NoteOpen(const std::wstring& rel, uint64_t size) {
    if (g_logged.size() < 300 && g_logged.insert(rel).second) log_info("vfs open %s (%llu bytes)", NarrowU8(rel).c_str(), (unsigned long long)size);
}
bool WildMatch(const wchar_t* pat, const wchar_t* name, bool* matched) {
    if (!*pat) { *matched = (*name == 0); return true; }
    if (*pat == L'*') {
        for (const wchar_t* n = name;; ++n) {
            bool sub = false; WildMatch(pat + 1, n, &sub);
            if (sub) { *matched = true; return true; }
            if (!*n) break;
        }
        *matched = false; return true;
    }
    if (!*name) { *matched = false; return true; }
    if (*pat == L'?' || towlower(*pat) == towlower(*name)) return WildMatch(pat + 1, name + 1, matched);
    *matched = false; return true;
}
bool IsDirVirtual(const std::wstring& lowerRel) { return g_dirs.count(lowerRel) != 0; }

bool VfsTryOpen(const wchar_t* path, DWORD access, DWORD disposition, DWORD, HANDLE* out) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false;
    if (!UnderRoot(path, rel, &isDir, &isFile)) return false;
    if (PhysFileExists(path)) return false;   // extracted loader files / generated iwd on disk win
    const Entry* e = isFile ? FindEntry(rel) : nullptr;
    bool write = (access & (GENERIC_WRITE | FILE_WRITE_DATA | GENERIC_ALL)) || disposition == CREATE_ALWAYS ||
                 disposition == CREATE_NEW || disposition == TRUNCATE_EXISTING || disposition == OPEN_ALWAYS;
    if (!e) {
        if (!write && g_misses++ < 100 && g_logged.insert(L"M:" + rel).second) log_info("vfs MISS %s (dir=%d)", NarrowU8(rel).c_str(), isDir);
        return false;
    }
    if (write) return false;
    if (disposition != OPEN_EXISTING && disposition != OPEN_ALWAYS) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    HANDLE h = MakeFakeHandle();
    if (h == INVALID_HANDLE_VALUE) return false;
    VFile f; f.e = e;
    g_files[h] = std::move(f);
    NoteOpen(rel, e->size);
    if (++g_opens % 500 == 0) LogStatsLine(g_opens, nullptr);
    *out = h;
    return true;
}
bool VfsPrepareWrite(const wchar_t* path) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false;
    if (!UnderRoot(path, rel, &isDir, &isFile)) return false;
    std::wstring full = FullPath(path);
    if (PhysExists(full)) return true;
    const Entry* e = isFile ? FindEntry(rel) : nullptr;
    if (e) return Materialize(e, full);
    EnsureDirChain(ParentOf(full));
    return true;
}
bool VfsGetAttributes(const wchar_t* path, DWORD* attrs, uint64_t* size) {
    if (!g_active) return false;
    std::wstring rel; bool isDir = false, isFile = false;
    if (!UnderRoot(path, rel, &isDir, &isFile)) return false;
    if (PhysExists(FullPath(path))) return false;
    if (isFile) {
        const Entry* e = FindEntry(rel);
        if (!e) return false;
        if (attrs) *attrs = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
        if (size) *size = e->size;
        return true;
    }
    if (isDir) {
        if (attrs) *attrs = FILE_ATTRIBUTE_DIRECTORY;
        if (size) *size = 0;
        return true;
    }
    return false;
}
bool VfsIsHandle(HANDLE h) { if (!g_active) return false; std::lock_guard<std::recursive_mutex> lk(g_mx); return g_files.count(h) != 0; }
// Reads [f.pos, f.pos + k), which the caller has clamped to the file size, through the read-ahead buffer. g_mx is held.
bool ReadThroughCache(VFile& f, void* buf, DWORD k) {
    if (k >= kReadAhead) return ReadEntryAt(f.e, f.pos, buf, k);
    if (f.pos >= f.cacheOff && f.pos + k <= f.cacheOff + f.cacheLen) {
        g_cacheHits.fetch_add(1, std::memory_order_relaxed);
    } else {
        if (!f.cache) f.cache.reset(new (std::nothrow) uint8_t[kReadAhead]);
        DWORD fill = (DWORD)std::min<uint64_t>(kReadAhead, f.e->size - f.pos);
        f.cacheLen = 0;   // a failed refill may leave partial data in the buffer
        if (!f.cache || !ReadEntryAt(f.e, f.pos, f.cache.get(), fill)) return ReadEntryAt(f.e, f.pos, buf, k);
        f.cacheOff = f.pos;
        f.cacheLen = fill;
    }
    memcpy(buf, f.cache.get() + (size_t)(f.pos - f.cacheOff), k);
    return true;
}
bool VfsRead(HANDLE h, void* buf, DWORD n, DWORD* got) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h); if (it == g_files.end()) return false;
    VFile& f = it->second;
    uint64_t avail = f.pos < f.e->size ? f.e->size - f.pos : 0;
    DWORD k = (DWORD)std::min<uint64_t>(n, avail);
    bool ok = k == 0 || ReadThroughCache(f, buf, k);
    if (ok) f.pos += k;
    if (got) *got = ok ? k : 0;
    if (!ok) SetLastError(ERROR_READ_FAULT);
    return ok;
}
bool VfsSeek(HANDLE h, int64_t dist, DWORD method, int64_t* newPos) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h); if (it == g_files.end()) return false;
    VFile& f = it->second;
    int64_t base = method == FILE_BEGIN ? 0 : method == FILE_CURRENT ? (int64_t)f.pos : (int64_t)f.e->size;
    int64_t np = base + dist;
    if (np < 0) { SetLastError(ERROR_NEGATIVE_SEEK); return false; }
    f.pos = (uint64_t)np;
    if (newPos) *newPos = np;
    return true;
}
bool VfsSize(HANDLE h, uint64_t* size) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h); if (it == g_files.end()) return false;
    *size = it->second.e->size; return true;
}
bool VfsInfo(HANDLE h, BY_HANDLE_FILE_INFORMATION* info) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(h); if (it == g_files.end()) return false;
    memset(info, 0, sizeof *info);
    info->dwFileAttributes = FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE;
    info->nFileSizeHigh = (DWORD)(it->second.e->size >> 32);
    info->nFileSizeLow = (DWORD)it->second.e->size;
    info->nNumberOfLinks = 1;
    info->nFileIndexHigh = 0x4344;
    info->nFileIndexLow = (DWORD)(uintptr_t)it->second.e;
    return true;
}
bool VfsClose(HANDLE h) {
    if (!g_active) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_files.erase(h) || g_finds.erase(h) || g_maps.erase(h)) { pCloseHandle(h); return true; }
    return false;
}
bool VfsCreateMapping(HANDLE hFile, HANDLE* outMap) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_files.find(hFile); if (it == g_files.end()) return false;
    HANDLE m = MakeFakeHandle(); if (m == INVALID_HANDLE_VALUE) return false;
    g_maps[m] = VMap{it->second.e, it->second.e->size};
    *outMap = m; return true;
}
bool VfsMapView(HANDLE hMap, uint64_t off, uint64_t bytes, void** outPtr) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_maps.find(hMap); if (it == g_maps.end()) return false;
    VMap& m = it->second;
    if (off > m.size) return false;
    uint64_t avail = m.size - off;
    uint64_t n = (bytes == 0 || bytes > avail) ? avail : bytes;
    void* p = VirtualAlloc(nullptr, (size_t)n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) { log_info("vfs: VirtualAlloc %llu failed", (unsigned long long)n); return false; }
    if (n && !ReadEntryAt(m.e, off, p, (size_t)n)) { VirtualFree(p, 0, MEM_RELEASE); return false; }
    g_views[p] = VView{p, (size_t)n};
    *outPtr = p; return true;
}
bool VfsUnmapView(void* ptr) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_views.find(ptr); if (it == g_views.end()) return false;
    VirtualFree(it->second.ptr, 0, MEM_RELEASE);
    g_views.erase(it); return true;
}
bool VfsFindFirst(const wchar_t* pattern, WIN32_FIND_DATAW* out, HANDLE* outHandle) {
    if (!g_active) return false;
    std::wstring full = FullPath(pattern);
    if (full.empty()) return false;
    std::wstring low = Lower(full);
    if (low.size() < g_rootLen || !StartsWithI(low, g_root)) return false;
    size_t sl = full.find_last_of(L'\\');
    if (sl == std::wstring::npos) return false;
    std::wstring dirFull = StripTrail(full.substr(0, sl)), pat = full.substr(sl + 1);
    std::wstring relDirLow; bool vdir = false, vfile = false;
    if (!UnderRoot(dirFull.c_str(), relDirLow, &vdir, &vfile)) return false;
    bool physDir = PhysExists(dirFull);
    if (!vdir && !physDir) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    std::vector<WIN32_FIND_DATAW> items;
    std::unordered_set<std::wstring> seen;
    auto add = [&](const wchar_t* name, DWORD attr, uint64_t size) {
        std::wstring key = Lower(name);
        if (!seen.insert(key).second) return;
        WIN32_FIND_DATAW f{}; f.dwFileAttributes = attr;
        f.nFileSizeHigh = (DWORD)(size >> 32); f.nFileSizeLow = (DWORD)size;
        wcsncpy_s(f.cFileName, name, _TRUNCATE);
        items.push_back(f);
    };
    // physical directory entries first (extracted loader files, generated zz_cod2online.iwd)
    if (physDir) {
        WIN32_FIND_DATAW fd; HANDLE h = pFindFirstFileW(full.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do { add(fd.cFileName, fd.dwFileAttributes, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow); } while (pFindNextFileW(h, &fd));
            pFindClose(h);
        }
    }
    if (vdir) {
        std::wstring prefix = relDirLow.empty() ? L"" : relDirLow + L"\\";
        for (const auto& d2 : g_dirs) {
            if (d2.size() <= prefix.size() || !StartsWithI(d2, prefix)) continue;
            std::wstring rest = d2.substr(prefix.size());
            if (rest.find(L'\\') != std::wstring::npos) continue;
            bool m = false; WildMatch(pat.c_str(), rest.c_str(), &m);
            if (m) add(rest.c_str(), FILE_ATTRIBUTE_DIRECTORY, 0);
        }
        for (const auto& kv : g_fileMap) {
            const Entry& e = g_entries[kv.second];
            if (e.lower.size() <= prefix.size() || !StartsWithI(e.lower, prefix)) continue;
            std::wstring restLow = e.lower.substr(prefix.size());
            if (restLow.find(L'\\') != std::wstring::npos) continue;
            bool m = false; WildMatch(pat.c_str(), restLow.c_str(), &m);
            if (m) {
                std::wstring name = e.path.substr(e.path.find_last_of(L'\\') + 1);
                add(name.c_str(), FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_ARCHIVE, e.size);
            }
        }
    }
    if (items.empty()) { SetLastError(ERROR_FILE_NOT_FOUND); return false; }
    HANDLE h = MakeFakeHandle();
    if (h == INVALID_HANDLE_VALUE) return false;
    VFind vf; vf.items = std::move(items); vf.idx = 0;
    *out = vf.items[0];
    g_finds[h] = std::move(vf);
    *outHandle = h;
    return true;
}
bool VfsFindNext(HANDLE h, WIN32_FIND_DATAW* out) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_finds.find(h); if (it == g_finds.end()) return false;
    if (++it->second.idx >= it->second.items.size()) { SetLastError(ERROR_NO_MORE_FILES); return false; }
    *out = it->second.items[it->second.idx];
    return true;
}
bool VfsIsMapHandle(HANDLE h) { std::lock_guard<std::recursive_mutex> lk(g_mx); return g_maps.count(h) != 0; }
bool VfsIsFindHandle(HANDLE h) { std::lock_guard<std::recursive_mutex> lk(g_mx); return g_finds.count(h) != 0; }
bool VfsFindClose(HANDLE h) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    auto it = g_finds.find(h); if (it == g_finds.end()) return false;
    pCloseHandle(h); g_finds.erase(it); return true;
}

// ---------------------------------------------------------------- hooks ----
using CreateFileW_t = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileA_t = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using ReadFile_t = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
using SetFilePointer_t = DWORD(WINAPI*)(HANDLE, LONG, PLONG, DWORD);
using SetFilePointerEx_t = BOOL(WINAPI*)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD);
using GetFileSize_t = DWORD(WINAPI*)(HANDLE, LPDWORD);
using GetFileSizeEx_t = BOOL(WINAPI*)(HANDLE, PLARGE_INTEGER);
using GetFileInfoBH_t = BOOL(WINAPI*)(HANDLE, LPBY_HANDLE_FILE_INFORMATION);
using CloseHandle_t = BOOL(WINAPI*)(HANDLE);
using CreateFileMappingW_t = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCWSTR);
using CreateFileMappingA_t = HANDLE(WINAPI*)(HANDLE, LPSECURITY_ATTRIBUTES, DWORD, DWORD, DWORD, LPCSTR);
using MapViewOfFile_t = LPVOID(WINAPI*)(HANDLE, DWORD, DWORD, DWORD, SIZE_T);
using MapViewOfFileEx_t = LPVOID(WINAPI*)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID);
using UnmapViewOfFile_t = BOOL(WINAPI*)(LPCVOID);
using GetFileAttributesW_t = DWORD(WINAPI*)(LPCWSTR);
using GetFileAttributesA_t = DWORD(WINAPI*)(LPCSTR);
using GetFileAttributesExW_t = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using GetFileAttributesExA_t = BOOL(WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using FindFirstFileW_t = HANDLE(WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using FindFirstFileA_t = HANDLE(WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using FindNextFileW_t = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAW);
using FindNextFileA_t = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAA);
using FindClose_t = BOOL(WINAPI*)(HANDLE);
using CreateDirectoryW_t = BOOL(WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
using CreateDirectoryA_t = BOOL(WINAPI*)(LPCSTR, LPSECURITY_ATTRIBUTES);

CreateFileW_t oCreateFileW; CreateFileA_t oCreateFileA;
ReadFile_t oReadFile; SetFilePointer_t oSetFilePointer; SetFilePointerEx_t oSetFilePointerEx;
GetFileSize_t oGetFileSize; GetFileSizeEx_t oGetFileSizeEx; GetFileInfoBH_t oGetFileInfoBH;
CloseHandle_t oCloseHandle;
CreateFileMappingW_t oCreateFileMappingW; CreateFileMappingA_t oCreateFileMappingA;
MapViewOfFile_t oMapViewOfFile; MapViewOfFileEx_t oMapViewOfFileEx; UnmapViewOfFile_t oUnmapViewOfFile;
GetFileAttributesW_t oGetFileAttributesW; GetFileAttributesA_t oGetFileAttributesA;
GetFileAttributesExW_t oGetFileAttributesExW; GetFileAttributesExA_t oGetFileAttributesExA;
FindFirstFileW_t oFindFirstFileW; FindFirstFileA_t oFindFirstFileA;
FindNextFileW_t oFindNextFileW; FindNextFileA_t oFindNextFileA; FindClose_t oFindClose;
CreateDirectoryW_t oCreateDirectoryW; CreateDirectoryA_t oCreateDirectoryA;

bool IsWrite(DWORD access, DWORD disp) {
    return (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_ALL)) ||
           disp == CREATE_ALWAYS || disp == CREATE_NEW || disp == TRUNCATE_EXISTING;
}
HANDLE WINAPI hCreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    HookTimer timer(kStatOpen);
    if (name && IsWrite(access, disp)) { VfsPrepareWrite(name); timer.Stop(); return oCreateFileW(name, access, share, sa, disp, flags, tmpl); }
    if (name) { HANDLE vh = nullptr; if (VfsTryOpen(name, access, disp, flags, &vh)) return vh; }
    timer.Stop();
    return oCreateFileW(name, access, share, sa, disp, flags, tmpl);
}
HANDLE WINAPI hCreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    HookTimer timer(kStatOpen);
    if (name) {
        std::wstring w = WidenA(name);
        if (IsWrite(access, disp)) { VfsPrepareWrite(w.c_str()); timer.Stop(); return oCreateFileA(name, access, share, sa, disp, flags, tmpl); }
        HANDLE vh = nullptr;
        if (VfsTryOpen(w.c_str(), access, disp, flags, &vh)) return vh;
    }
    timer.Stop();
    return oCreateFileA(name, access, share, sa, disp, flags, tmpl);
}
DWORD WINAPI hGetFileAttributesW(LPCWSTR name) {
    HookTimer timer(kStatOther);
    DWORD a = 0; uint64_t sz = 0;
    if (name && VfsGetAttributes(name, &a, &sz)) return a;
    timer.Stop();
    return oGetFileAttributesW(name);
}
DWORD WINAPI hGetFileAttributesA(LPCSTR name) {
    HookTimer timer(kStatOther);
    if (name) { std::wstring w = WidenA(name); DWORD a = 0; uint64_t sz = 0; if (VfsGetAttributes(w.c_str(), &a, &sz)) return a; }
    timer.Stop();
    return oGetFileAttributesA(name);
}
BOOL WINAPI hGetFileAttributesExW(LPCWSTR name, GET_FILEEX_INFO_LEVELS lvl, LPVOID info) {
    HookTimer timer(kStatOther);
    DWORD a = 0; uint64_t sz = 0;
    if (name && lvl == GetFileExInfoStandard && VfsGetAttributes(name, &a, &sz)) {
        auto* d = (WIN32_FILE_ATTRIBUTE_DATA*)info; memset(d, 0, sizeof *d);
        d->dwFileAttributes = a; d->nFileSizeHigh = (DWORD)(sz >> 32); d->nFileSizeLow = (DWORD)sz;
        return TRUE;
    }
    timer.Stop();
    return oGetFileAttributesExW(name, lvl, info);
}
BOOL WINAPI hGetFileAttributesExA(LPCSTR name, GET_FILEEX_INFO_LEVELS lvl, LPVOID info) {
    HookTimer timer(kStatOther);
    if (name) { std::wstring w = WidenA(name); DWORD a = 0; uint64_t sz = 0;
        if (lvl == GetFileExInfoStandard && VfsGetAttributes(w.c_str(), &a, &sz)) {
            auto* d = (WIN32_FILE_ATTRIBUTE_DATA*)info; memset(d, 0, sizeof *d);
            d->dwFileAttributes = a; d->nFileSizeHigh = (DWORD)(sz >> 32); d->nFileSizeLow = (DWORD)sz;
            return TRUE;
        }
    }
    timer.Stop();
    return oGetFileAttributesExA(name, lvl, info);
}
BOOL WINAPI hReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) {
        if (ov) log_info("vfs: ReadFile with OVERLAPPED on a virtual file (served synchronously)");
        timer.SetKind(kStatRead);
        DWORD g = 0; BOOL ok = VfsRead(h, buf, n, &g) ? TRUE : FALSE;
        g_readCalls.fetch_add(1, std::memory_order_relaxed);
        g_readBytes.fetch_add(g, std::memory_order_relaxed);
        if (got) *got = g;
        return ok;
    }
    timer.Stop();
    return oReadFile(h, buf, n, got, ov);
}
DWORD WINAPI hSetFilePointer(HANDLE h, LONG dist, PLONG high, DWORD method) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) {
        int64_t d = (int64_t)dist; if (high) d |= ((int64_t)*high << 32);
        int64_t np = 0; if (!VfsSeek(h, d, method, &np)) return INVALID_SET_FILE_POINTER;
        if (high) *high = (LONG)((uint64_t)np >> 32);
        return (DWORD)((uint64_t)np & 0xFFFFFFFFu);
    }
    timer.Stop();
    return oSetFilePointer(h, dist, high, method);
}
BOOL WINAPI hSetFilePointerEx(HANDLE h, LARGE_INTEGER dist, PLARGE_INTEGER newPos, DWORD method) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) { int64_t np = 0; if (!VfsSeek(h, dist.QuadPart, method, &np)) return FALSE; if (newPos) newPos->QuadPart = np; return TRUE; }
    timer.Stop();
    return oSetFilePointerEx(h, dist, newPos, method);
}
DWORD WINAPI hGetFileSize(HANDLE h, LPDWORD high) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) { uint64_t sz = 0; if (!VfsSize(h, &sz)) return INVALID_FILE_SIZE; if (high) *high = (DWORD)(sz >> 32); return (DWORD)(sz & 0xFFFFFFFFu); }
    timer.Stop();
    return oGetFileSize(h, high);
}
BOOL WINAPI hGetFileSizeEx(HANDLE h, PLARGE_INTEGER sz) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) { uint64_t s = 0; if (!VfsSize(h, &s)) return FALSE; sz->QuadPart = (LONGLONG)s; return TRUE; }
    timer.Stop();
    return oGetFileSizeEx(h, sz);
}
BOOL WINAPI hGetFileInfoBH(HANDLE h, LPBY_HANDLE_FILE_INFORMATION info) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) return VfsInfo(h, info) ? TRUE : FALSE;
    timer.Stop();
    return oGetFileInfoBH(h, info);
}
HANDLE WINAPI hCreateFileMappingW(HANDLE h, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCWSTR name) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) { HANDLE m = nullptr; if (VfsCreateMapping(h, &m)) return m; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    timer.Stop();
    return oCreateFileMappingW(h, sa, prot, hi, lo, name);
}
HANDLE WINAPI hCreateFileMappingA(HANDLE h, LPSECURITY_ATTRIBUTES sa, DWORD prot, DWORD hi, DWORD lo, LPCSTR name) {
    HookTimer timer(kStatOther);
    if (VfsIsHandle(h)) { HANDLE m = nullptr; if (VfsCreateMapping(h, &m)) return m; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    timer.Stop();
    return oCreateFileMappingA(h, sa, prot, hi, lo, name);
}
LPVOID WINAPI hMapViewOfFile(HANDLE hMap, DWORD access, DWORD hi, DWORD lo, SIZE_T bytes) {
    HookTimer timer(kStatOther);
    if (VfsIsMapHandle(hMap)) { uint64_t off = ((uint64_t)hi << 32) | lo; void* p = nullptr; if (VfsMapView(hMap, off, bytes, &p)) return p; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    timer.Stop();
    return oMapViewOfFile(hMap, access, hi, lo, bytes);
}
LPVOID WINAPI hMapViewOfFileEx(HANDLE hMap, DWORD access, DWORD hi, DWORD lo, SIZE_T bytes, LPVOID base) {
    HookTimer timer(kStatOther);
    if (VfsIsMapHandle(hMap)) { uint64_t off = ((uint64_t)hi << 32) | lo; void* p = nullptr; if (VfsMapView(hMap, off, bytes, &p)) return p; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return nullptr; }
    timer.Stop();
    return oMapViewOfFileEx(hMap, access, hi, lo, bytes, base);
}
BOOL WINAPI hUnmapViewOfFile(LPCVOID p) {
    HookTimer timer(kStatOther);
    if (VfsUnmapView(const_cast<void*>(p))) return TRUE;
    timer.Stop();
    return oUnmapViewOfFile(p);
}
BOOL WINAPI hFindNextFileW(HANDLE h, LPWIN32_FIND_DATAW fd) {
    HookTimer timer(kStatOther);
    if (VfsIsFindHandle(h)) return VfsFindNext(h, fd) ? TRUE : FALSE;
    timer.Stop();
    return oFindNextFileW(h, fd);
}
void ConvFind(const WIN32_FIND_DATAW& w, WIN32_FIND_DATAA& a) {
    memset(&a, 0, sizeof a);
    a.dwFileAttributes = w.dwFileAttributes; a.ftCreationTime = w.ftCreationTime; a.ftLastAccessTime = w.ftLastAccessTime;
    a.ftLastWriteTime = w.ftLastWriteTime; a.nFileSizeHigh = w.nFileSizeHigh; a.nFileSizeLow = w.nFileSizeLow;
    WideCharToMultiByte(CP_ACP, 0, w.cFileName, -1, a.cFileName, MAX_PATH, nullptr, nullptr);
    WideCharToMultiByte(CP_ACP, 0, w.cAlternateFileName, -1, a.cAlternateFileName, 14, nullptr, nullptr);
}
BOOL WINAPI hFindNextFileA(HANDLE h, LPWIN32_FIND_DATAA fd) {
    HookTimer timer(kStatOther);
    if (VfsIsFindHandle(h)) { WIN32_FIND_DATAW wd{}; if (!VfsFindNext(h, &wd)) return FALSE; ConvFind(wd, *fd); return TRUE; }
    timer.Stop();
    return oFindNextFileA(h, fd);
}
HANDLE WINAPI hFindFirstFileW(LPCWSTR name, LPWIN32_FIND_DATAW fd) {
    HookTimer timer(kStatOther);
    HANDLE vh = nullptr;
    if (name && VfsFindFirst(name, fd, &vh)) return vh;
    timer.Stop();
    return oFindFirstFileW(name, fd);
}
HANDLE WINAPI hFindFirstFileA(LPCSTR name, LPWIN32_FIND_DATAA fd) {
    HookTimer timer(kStatOther);
    if (name) { std::wstring w = WidenA(name); WIN32_FIND_DATAW wd{}; HANDLE vh = nullptr;
        if (VfsFindFirst(w.c_str(), &wd, &vh)) { ConvFind(wd, *fd); return vh; } }
    timer.Stop();
    return oFindFirstFileA(name, fd);
}
BOOL WINAPI hFindClose(HANDLE h) {
    HookTimer timer(kStatOther);
    if (VfsFindClose(h)) return TRUE;
    timer.Stop();
    return oFindClose(h);
}
BOOL WINAPI hCloseHandle(HANDLE h) {
    HookTimer timer(kStatOther);
    if ((VfsIsHandle(h) || VfsIsMapHandle(h) || VfsIsFindHandle(h)) && VfsClose(h)) return TRUE;
    timer.Stop();
    return oCloseHandle(h);
}
BOOL WINAPI hCreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa) {
    HookTimer timer(kStatOther);
    if (name) { DWORD a = 0; uint64_t sz = 0; if (VfsGetAttributes(name, &a, &sz) && (a & FILE_ATTRIBUTE_DIRECTORY)) return TRUE; }
    timer.Stop();
    return oCreateDirectoryW(name, sa);
}
BOOL WINAPI hCreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES sa) {
    HookTimer timer(kStatOther);
    if (name) { std::wstring w = WidenA(name); DWORD a = 0; uint64_t sz = 0; if (VfsGetAttributes(w.c_str(), &a, &sz) && (a & FILE_ATTRIBUTE_DIRECTORY)) return TRUE; }
    timer.Stop();
    return oCreateDirectoryA(name, sa);
}

// IAT patch of the main module only (never all modules via Toolhelp).
struct HookSlot { ULONG_PTR* slot = nullptr; void* fn = nullptr; };
std::vector<HookSlot> g_hooks;
// The official exe's import table is the same in the retail 1.3 exe and the unpacked Steam exe (identical .text/.data;
// only imports/resources differ). SteamStub replaces the in-memory import DIRECTORY with its own 4-function kernel32
// table (and resolves the original IAT slots itself), so the directory walk below cannot see the game's imports on
// the Steam exe. The kernel32 IAT slot addresses are fixed in both images; fall back to them after checking that the
// slot still points at the expected kernel32 export (never patch an unknown value).
struct KnownSlot { const char* func; uint32_t rva; };
constexpr KnownSlot kKernel32Slots[] = {
    {"CreateFileA", 0x00193238}, {"ReadFile", 0x00193184}, {"SetFilePointer", 0x001930A0},
    {"CloseHandle", 0x0019315C}, {"GetFileAttributesA", 0x001931C8}, {"FindFirstFileA", 0x001930F4},
    {"FindNextFileA", 0x001930F0}, {"FindClose", 0x00193100}, {"CreateDirectoryA", 0x001930EC},
};
static uint32_t KnownSlotRva(const char* dll, const char* func) {
    if (_stricmp(dll, "KERNEL32.dll") != 0) return 0;
    for (const auto& k : kKernel32Slots) if (!strcmp(k.func, func)) return k.rva;
    return 0;
}
static void* InstallSlot(ULONG_PTR* slot, void* real, void* hook) {
    void* prev = (void*)*slot;
    if (prev == hook) return nullptr;
    if (real && prev != real) return nullptr;
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
    *slot = (ULONG_PTR)hook;
    VirtualProtect(slot, sizeof(void*), old, &old);
    g_hooks.push_back(HookSlot{slot, hook});
    return prev;
}
void* PatchIat(const char* dll, const char* func, void* hook) {
    HMODULE mod = GetModuleHandleW(nullptr);
    auto base = (BYTE*)mod;
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    HMODULE target = GetModuleHandleA(dll);
    void* real = target ? (void*)GetProcAddress(target, func) : nullptr;
    if (dir.VirtualAddress) {
        for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp) {
            if (_stricmp((char*)(base + imp->Name), dll) != 0) continue;
            auto thunk = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
            auto orig = imp->OriginalFirstThunk ? (IMAGE_THUNK_DATA*)(base + imp->OriginalFirstThunk) : nullptr;
            for (; thunk->u1.Function; ++thunk, orig = orig ? orig + 1 : nullptr) {
                bool match = false;
                if (orig && !(orig->u1.Ordinal & IMAGE_ORDINAL_FLAG)) {
                    // SteamStub sets OriginalFirstThunk == FirstThunk and stores resolved addresses there: only
                    // read a name when the value really points inside the image (never dereference an address).
                    uintptr_t v = (uintptr_t)orig->u1.AddressOfData;
                    if (v >= 0x1000 && v < nt->OptionalHeader.SizeOfImage) {
                        auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + v);
                        match = strcmp((char*)ibn->Name, func) == 0;
                    }
                }
                if (!match && real) match = (void*)thunk->u1.Function == real;
                if (match) {
                    void* prev = InstallSlot((ULONG_PTR*)&thunk->u1.Function, real, hook);
                    if (prev) return prev;
                }
            }
        }
    }
    uint32_t rva = KnownSlotRva(dll, func);
    if (rva) {
        ULONG_PTR* slot = (ULONG_PTR*)(base + rva);
        void* prev = InstallSlot(slot, real, hook);
        if (prev) {
            log_info("vfs: IAT slot fallback for %s!%s at +0x%X (import directory hidden by the packed exe)", dll, func, rva);
            return prev;
        }
        if (*(void**)slot != hook)
            log_info("vfs: IAT slot fallback %s!%s at +0x%X holds %p, expected %p: left alone", dll, func, rva,
                     *(void**)slot, real);
    }
    log_info("vfs: IAT %s!%s not imported by the main module", dll, func);
    return nullptr;
}
template <typename T> void Hook(const char* dll, const char* func, T hook, T& orig) {
    void* prev = PatchIat(dll, func, (void*)hook);
    if (prev) orig = (T)prev;
    else if (!orig) orig = (T)GetProcAddress(GetModuleHandleA(dll), func);
}

bool InitArchive(const std::wstring& repackExe, const std::wstring& root) {
    g_selfPath = FullPath(repackExe.c_str());
    g_root = Lower(StripTrail(FullPath(root.c_str())));
    g_rootLen = g_root.size();
    HANDLE f = pCreateFileW(g_selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { log_info("vfs: cannot open repack exe %s", NarrowU8(g_selfPath).c_str()); return false; }
    LARGE_INTEGER sz{}; GetFileSizeEx(f, &sz);
    Trailer t{}; bool ok = (uint64_t)sz.QuadPart > sizeof(t) && RealReadAt(f, (uint64_t)sz.QuadPart - sizeof(t), &t, sizeof t) &&
                           !memcmp(t.magic, "COD2RPK\0", 8) && t.format == kVfsFormat && t.trailerSize == sizeof(t) &&
                           t.binCount <= kMaxBins && t.overlaySize <= (uint64_t)sz.QuadPart &&
                           t.vanIdxSize < (64u << 20);
    if (!ok) { pCloseHandle(f); log_info("vfs: no compatible repack trailer in %s", g_selfPath.empty() ? "?" : NarrowU8(g_selfPath).c_str()); return false; }
    uint64_t stubSize = (uint64_t)sz.QuadPart - t.overlaySize;
    std::vector<uint8_t> idx((size_t)t.vanIdxSize);
    ok = RealReadAt(f, stubSize + t.vanIdxOff, idx.data(), idx.size());
    pCloseHandle(f);
    if (!ok || idx.size() < 20 || memcmp(idx.data(), "COD2IDX\0", 8) != 0) { log_info("vfs: bad index"); return false; }
    uint32_t fmt = 0, flags = 0, cnt = 0;
    memcpy(&fmt, idx.data() + 8, 4); memcpy(&flags, idx.data() + 12, 4); memcpy(&cnt, idx.data() + 16, 4);
    if (fmt != kVfsFormat || cnt > 1000000) { log_info("vfs: index format mismatch"); return false; }
    size_t o = 20;
    auto rdU32 = [&](uint32_t& v) -> bool { if (o + 4 > idx.size()) return false; memcpy(&v, idx.data() + o, 4); o += 4; return true; };
    auto rdU64 = [&](uint64_t& v) -> bool { if (o + 8 > idx.size()) return false; memcpy(&v, idx.data() + o, 8); o += 8; return true; };
    auto rdStr = [&](std::string& v) -> bool { uint32_t n = 0; if (!rdU32(n) || n > 65536 || o + n > idx.size()) return false; v.assign((const char*)idx.data() + o, n); o += n; return true; };
    std::string modVer, args;
    if (!rdStr(modVer) || !rdStr(args)) { log_info("vfs: index header truncated"); return false; }
    g_entries.clear(); g_entries.reserve(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        std::string path; uint64_t size = 0, off = 0;
        if (!rdStr(path) || !rdU64(size) || o + 32 > idx.size()) { log_info("vfs: index truncated"); return false; }
        o += 32;
        if (!rdU64(off)) { log_info("vfs: index truncated"); return false; }
        Entry e; e.path = WidenU8(path); e.lower = Lower(e.path);
        for (auto& c : e.path) if (c == L'/') c = L'\\';
        for (auto& c : e.lower) if (c == L'/') c = L'\\';
        e.size = size; e.off = off;
        if (e.path.empty() || e.off + e.size > t.vanRawBytes) { log_info("vfs: bad entry"); return false; }
        g_entries.push_back(std::move(e));
    }
    if (g_entries.empty()) { log_info("vfs: empty index"); return false; }
    std::wstring exeDir = ParentOf(g_selfPath);
    uint64_t expectOff = 0;
    g_bins.clear();
    for (uint32_t i = 0; i < t.binCount; ++i) {
        wchar_t suf[16] = L"";
        if (i) swprintf_s(suf, L".%03u", i);
        std::wstring p = exeDir + L"\\" + std::wstring(t.binBase) + L".bin" + suf;
        HANDLE h = pCreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (h == INVALID_HANDLE_VALUE) { log_info("vfs: missing %s", NarrowU8(p).c_str()); return false; }
        LARGE_INTEGER fsz{}; GetFileSizeEx(h, &fsz);
        BinHeader bh{};
        bool bok = (uint64_t)fsz.QuadPart == t.binSize[i] && RealReadAt(h, 0, &bh, sizeof bh) &&
                   !memcmp(bh.magic, "COD2BIN\0", 8) && bh.format == kVfsFormat && bh.headerSize == sizeof(bh) &&
                   bh.index == i && bh.count == t.binCount && !memcmp(bh.buildId, t.buildId, 16) &&
                   (uint64_t)fsz.QuadPart == bh.dataSize + sizeof(BinHeader) && bh.streamOffset == expectOff;
        if (!bok) { pCloseHandle(h); log_info("vfs: %s does not match the exe", NarrowU8(p).c_str()); return false; }
        g_bins.push_back(Bin{h, bh.streamOffset, bh.dataSize});
        expectOff += bh.dataSize;
    }
    if (expectOff != t.vanRawBytes) { log_info("vfs: data size mismatch"); return false; }
    g_fileMap.clear(); g_dirs.clear();
    g_dirs.insert(L"");
    for (size_t i = 0; i < g_entries.size(); ++i) {
        Entry& e = g_entries[i];
        g_fileMap[e.lower] = i;
        size_t pos = 0;
        while (true) {
            size_t bs = e.path.find(L'\\', pos);
            if (bs == std::wstring::npos) break;
            std::wstring dirLow = Lower(e.path.substr(0, bs));
            g_dirs.insert(dirLow);
            pos = bs + 1;
        }
    }
    g_active = true;
    log_info("vfs active: root %s, %zu files, %u bins, repack %s, mod %s", NarrowU8(g_root).c_str(), g_entries.size(), t.binCount, t.repackVersion, t.modVersion);
    log_info("vfs: stock game data is read straight from the repack .exe/.bin parts (nothing unpacked)");
    return true;
}

} // namespace

bool active() { return g_active; }

void LogStats(const char* why) {
    if (!g_active) return;
    long opens;
    { std::lock_guard<std::recursive_mutex> lk(g_mx); opens = g_opens; }
    LogStatsLine(opens, why);
}

void install() {
    if (g_active) return;
    LoadRealFns();
    char exeA[MAX_PATH * 2]; DWORD en = GetEnvironmentVariableA("COD2ONLINE_VFS_EXE", exeA, sizeof exeA);
    if (!en || en >= sizeof exeA) return;   // TwoFly path / loose mod: run from the real game folder, no VFS
    std::wstring exe = WidenA(exeA);
    wchar_t rootBuf[MAX_PATH * 2]; DWORD rn = GetEnvironmentVariableW(L"COD2ONLINE_VFS_ROOT", rootBuf, MAX_PATH * 2);
    std::wstring root;
    if (rn && rn < MAX_PATH * 2) root.assign(rootBuf, rn);
    else {
        wchar_t mod[MAX_PATH * 2]; DWORD mn = GetModuleFileNameW(nullptr, mod, MAX_PATH * 2);
        if (mn && mn < MAX_PATH * 2) { std::wstring mp(mod, mn); size_t sl = mp.find_last_of(L'\\'); if (sl != std::wstring::npos) root = mp.substr(0, sl); }
    }
    if (root.empty()) { log_info("vfs: no game root (COD2ONLINE_VFS_ROOT missing); VFS disabled"); return; }
    if (!InitArchive(exe, root)) return;
    Hook("KERNEL32.dll", "CreateFileW", hCreateFileW, oCreateFileW);
    Hook("KERNEL32.dll", "CreateFileA", hCreateFileA, oCreateFileA);
    Hook("KERNEL32.dll", "ReadFile", hReadFile, oReadFile);
    Hook("KERNEL32.dll", "SetFilePointer", hSetFilePointer, oSetFilePointer);
    Hook("KERNEL32.dll", "SetFilePointerEx", hSetFilePointerEx, oSetFilePointerEx);
    Hook("KERNEL32.dll", "GetFileSize", hGetFileSize, oGetFileSize);
    Hook("KERNEL32.dll", "GetFileSizeEx", hGetFileSizeEx, oGetFileSizeEx);
    Hook("KERNEL32.dll", "GetFileInformationByHandle", hGetFileInfoBH, oGetFileInfoBH);
    Hook("KERNEL32.dll", "CloseHandle", hCloseHandle, oCloseHandle);
    Hook("KERNEL32.dll", "CreateFileMappingW", hCreateFileMappingW, oCreateFileMappingW);
    Hook("KERNEL32.dll", "CreateFileMappingA", hCreateFileMappingA, oCreateFileMappingA);
    Hook("KERNEL32.dll", "MapViewOfFile", hMapViewOfFile, oMapViewOfFile);
    Hook("KERNEL32.dll", "MapViewOfFileEx", hMapViewOfFileEx, oMapViewOfFileEx);
    Hook("KERNEL32.dll", "UnmapViewOfFile", hUnmapViewOfFile, oUnmapViewOfFile);
    Hook("KERNEL32.dll", "GetFileAttributesW", hGetFileAttributesW, oGetFileAttributesW);
    Hook("KERNEL32.dll", "GetFileAttributesA", hGetFileAttributesA, oGetFileAttributesA);
    Hook("KERNEL32.dll", "GetFileAttributesExW", hGetFileAttributesExW, oGetFileAttributesExW);
    Hook("KERNEL32.dll", "GetFileAttributesExA", hGetFileAttributesExA, oGetFileAttributesExA);
    Hook("KERNEL32.dll", "FindFirstFileW", hFindFirstFileW, oFindFirstFileW);
    Hook("KERNEL32.dll", "FindFirstFileA", hFindFirstFileA, oFindFirstFileA);
    Hook("KERNEL32.dll", "FindNextFileW", hFindNextFileW, oFindNextFileW);
    Hook("KERNEL32.dll", "FindNextFileA", hFindNextFileA, oFindNextFileA);
    Hook("KERNEL32.dll", "FindClose", hFindClose, oFindClose);
    Hook("KERNEL32.dll", "CreateDirectoryW", hCreateDirectoryW, oCreateDirectoryW);
    Hook("KERNEL32.dll", "CreateDirectoryA", hCreateDirectoryA, oCreateDirectoryA);
    log_info("vfs: %zu IAT hooks installed on the main module (kernel32)", g_hooks.size());
}

} // namespace vfs
