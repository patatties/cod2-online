#pragma once
// Wine on a Mac only: the folder where the Wine server keeps the registry (system.reg, userdef.reg, user.reg), whether the
// server may make new files there, and the moments at which it saves. Header only, Win32 only: used by the mod
// (src/mod/regsave.cpp, which explains the why), by the launcher (it gives the right back when a game ended without doing
// so) and by the test program.
#include <windows.h>
#include <string.h>
#include <wchar.h>

namespace regfolder {

inline double clockMs() {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return c.QuadPart * 1000.0 / freq.QuadPart;
}
inline long long ticks(const FILETIME& f) { return ((long long)f.dwHighDateTime << 32) | f.dwLowDateTime; }
inline long long wallNow() { FILETIME f; GetSystemTimeAsFileTime(&f); return ticks(f); }   // 100 ns units

inline bool onMac() {
    typedef void(__cdecl* HostVersion)(const char**, const char**);
    HostVersion f = (HostVersion)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_host_version");
    const char *system = NULL, *release = NULL;
    if (f) f(&system, &release);
    return system && strcmp(system, "Darwin") == 0;
}

// ---------------------------------------------------------------- the folder
class Folder {
public:
    ~Folder() { if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_); }

    // Opens the folder of this Wine session. false: not found, or its rights cannot be read or changed.
    bool open() {
        DWORD n = GetEnvironmentVariableW(L"WINECONFIGDIR", path_, kPath);   // set by Wine: \??\unix\Users\...
        if (!n || n >= kPath) return false;
        if (wcsncmp(path_, L"\\??\\", 4) == 0) path_[1] = L'\\';
        handle_ = CreateFileW(path_, READ_CONTROL | WRITE_DAC | WRITE_OWNER, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        bool writable;
        return handle_ != INVALID_HANDLE_VALUE && read(&writable);
    }

    // Can the server make a file here? false: could not be read.
    bool read(bool* writable) {
        BYTE sd[1024], everyone[SECURITY_MAX_SID_SIZE];
        DWORD n = 0, sidSize = sizeof(everyone);
        PSID owner = NULL;
        PACL acl = NULL;
        BOOL has = FALSE, def = FALSE;
        if (!GetKernelObjectSecurity(handle_, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, sd, sizeof(sd), &n) ||
            !GetSecurityDescriptorOwner(sd, &owner, &def) || !GetSecurityDescriptorDacl(sd, &has, &acl, &def) || !owner || !has ||
            !acl || !CreateWellKnownSid(WinWorldSid, NULL, everyone, &sidSize))
            return false;
        DWORD mine = 0;
        others_ = 0;
        for (DWORD i = 0; i < acl->AceCount; i++) {
            ACCESS_ALLOWED_ACE* ace = NULL;
            if (!GetAce(acl, i, (void**)&ace) || ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
            if (EqualSid(&ace->SidStart, owner)) mine |= ace->Mask;
            else if (EqualSid(&ace->SidStart, everyone)) others_ |= ace->Mask;
        }
        *writable = (mine & FILE_ADD_FILE) != 0;
        return true;
    }

    // Gives or takes the right to make files (Unix mode 0755 <-> 0555, or 0700 <-> 0500). Reading and opening what is there
    // always stays possible. Wine turns the access list into the mode (server/file.c sd_to_mode) and counts an entry of the
    // user for his group too, so the plain way would give 0755 back as 0775. With an owner that is not in the process token
    // it takes the branch "only the owner"; the owner itself is not stored (server/change.c dir_set_sd).
    bool setWritable(bool on) {
        const DWORD kRead = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE, kWrite = FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD;
        BYTE aclBuffer[256], everyone[SECURITY_MAX_SID_SIZE];
        PACL acl = (PACL)aclBuffer;
        DWORD sidSize = sizeof(everyone);
        SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
        PSID nobody = NULL;
        SECURITY_DESCRIPTOR sd;
        if (!AllocateAndInitializeSid(&nt, 5, SECURITY_NT_NON_UNIQUE, 2630, 2630, 2630, 2630, 0, 0, 0, &nobody)) return false;
        const DWORD others = on ? others_ : others_ & ~(FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | FILE_DELETE_CHILD);
        bool ok = CreateWellKnownSid(WinWorldSid, NULL, everyone, &sidSize) && InitializeAcl(acl, sizeof(aclBuffer), ACL_REVISION) &&
                  AddAccessAllowedAce(acl, ACL_REVISION, on ? kRead | kWrite : kRead, nobody) &&
                  (!others || AddAccessAllowedAce(acl, ACL_REVISION, others, everyone)) &&
                  InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorOwner(&sd, nobody, FALSE) &&
                  SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) &&
                  SetKernelObjectSecurity(handle_, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &sd);
        FreeSid(nobody);
        return ok;
    }

    // The newest save: every save makes new files, so it is the creation time of the newest one. 0 = no file found.
    long long lastSave() const {
        static const wchar_t* const kFiles[] = {L"system.reg", L"userdef.reg", L"user.reg"};
        long long newest = 0;
        for (const wchar_t* name : kFiles) {
            wchar_t file[kPath + 16];
            WIN32_FILE_ATTRIBUTE_DATA d;
            _snwprintf_s(file, _TRUNCATE, L"%s\\%s", path_, name);
            if (GetFileAttributesExW(file, GetFileExInfoStandard, &d) && ticks(d.ftCreationTime) > newest) newest = ticks(d.ftCreationTime);
        }
        return newest;
    }

private:
    static const DWORD kPath = 1024;
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    DWORD others_ = 0;        // rights of everyone else, as found
    wchar_t path_[kPath] = L"";
};

// ---------------------------------------------------------------- the server's clock
// When the server says it started (SystemTimeOfDayInformation, BootTime), 0 = unknown.
inline long long serverStart() {
    typedef LONG(WINAPI* Query)(ULONG, void*, ULONG, ULONG*);
    Query query = (Query)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySystemInformation");
    long long info[6] = {};
    ULONG n = 0;
    return query && query(3, info, sizeof(info), &n) >= 0 ? info[0] : 0;
}

struct Window { double from, to; };   // ms on clockMs()

// The next stretch of time in which the server can save. It does so every 30 s (server/registry.c save_period), counted from
// its own start or its last save. `base` is a little late in both cases: the server sets its timer before it reads the
// registry files, and only then gives the time as its start; and the newest file of a save is its last one. Measured on an
// M4: 12-16 ms late after a start, 67 ms after a save, and no drift in two minutes.
inline Window nextSave(double now, double base) {
    const double period = 30000, lead = 400, tail = 100, drift = 4;
    double n = now > base ? (double)(long long)((now - base) / period) : 0;
    if (n < 1) n = 1;
    while (base + n * period + tail + n * drift <= now) n++;
    Window w = {base + n * period - lead, base + n * period + tail + n * drift};
    return w;
}

// ---------------------------------------------------------------- keeping the save out of play
struct Keeper {
    Folder folder;
    bool (*inPlay)() = NULL;       // asked all through a window
    bool (*mayHold)() = NULL;      // asked once per window; false = let this save happen
    void (*held)(long windows, double ms) = NULL;   // after every window in which it was kept away: how often, how long in all
    volatile LONG closed = 0;      // the right is (about to be) taken away
    long windows = 0;
    double closedMs = 0;

    void close() {
        InterlockedExchange(&closed, 1);   // first the note, then the act: a process that ends in between still gives it back
        folder.setWritable(false);
    }
    void open() {
        if (folder.setWritable(true)) InterlockedExchange(&closed, 0);
    }

    // The thread. Never returns.
    void run() {
        long long base = 0;
        double baseMs = 0;
        for (;;) {
            const long long start = serverStart(), saved = folder.lastSave(), newest = saved > start ? saved : start;
            if (newest != base) {
                base = newest;
                baseMs = clockMs() - (wallNow() - base) / 10000.0;
            }
            const Window w = nextSave(clockMs(), baseMs);
            const double wait = w.from - clockMs();
            if (wait > 0) {
                Sleep(wait > 1000 ? 1000 : (DWORD)wait + 1);   // not in one go: a save while a map loads moves the base
                continue;
            }
            const bool may = !mayHold || mayHold();
            const double before = closedMs;
            double since = 0;
            for (;;) {
                const bool over = clockMs() >= w.to, want = !over && may && inPlay();
                if (want && !closed) {
                    since = clockMs();
                    close();
                } else if (!want && closed) {
                    open();   // tried again until it works
                    if (!closed) closedMs += clockMs() - since;
                }
                if (over && !closed) break;
                Sleep(5);
            }
            if (closedMs > before) {
                windows++;
                if (held) held(windows, closedMs);
            }
        }
    }
};

}  // namespace regfolder
