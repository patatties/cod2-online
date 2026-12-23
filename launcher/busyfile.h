// CoD2 Online: retry a file step that another program blocks for a moment. Shared by the launcher (update.h, prelaunch.h,
// selfupdate.h) and the prelauncher (launcher\prelauncher\feed.h). Header-only; the caller passes its own Log.
//
// A sync or scan client (OneDrive or iCloud on a synced Documents folder, Synology Drive, a virus scanner) opens a file we
// have just written for a moment. Renaming, replacing or deleting that file, or a folder that holds it, then fails with
// ERROR_ACCESS_DENIED or ERROR_SHARING_VIOLATION; without a retry the whole update was lost until the next start and the
// game ran the old mod (docs\FIXES.md "Busy files during an update"). busyfile::Retry runs such a step up to 10 times in
// about 2 s, logs every retry and the outcome, and returns at once on any other error with GetLastError() kept, so the
// caller handles it as before.
#pragma once
#include <windows.h>
#include <string>

namespace busyfile {
typedef void (*LogFn)(const char* fmt, ...);

// 5 access denied, 32 sharing violation, 33 lock violation, 1224 another process maps the file, 170 busy (EBUSY under Wine)
inline bool IsBusy(DWORD e) {
    return e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION || e == ERROR_USER_MAPPED_FILE || e == ERROR_BUSY;
}
// step: returns true on success, false with GetLastError() set (a Win32 file call). what: log prefix, e.g. "update: rename a -> b".
template <class F> bool Retry(LogFn log, const std::string& what, F step) {
    DWORD t0 = GetTickCount();
    for (int i = 1;; i++) {
        if (step()) { if (i > 1) log("%s: done at try %d (%lu ms)", what.c_str(), i, GetTickCount() - t0); return true; }
        DWORD e = GetLastError();
        if (!IsBusy(e) || i == 10) {
            if (i > 1) log("%s: %s at try %d (%lu ms, error %lu)", what.c_str(), IsBusy(e) ? "still busy, giving up" : "failed", i, GetTickCount() - t0, e);
            SetLastError(e); return false;
        }
        DWORD wait = i < 6 ? 50 * i : 300;   // 50, 100, 150, 200, 250, 300, 300, 300, 300 ms: 1.95 s in all
        log("%s: busy (error %lu), retry %d of 9 in %lu ms", what.c_str(), e, i, wait);
        Sleep(wait);
    }
}
} // namespace busyfile
