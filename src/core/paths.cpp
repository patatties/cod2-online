#include "paths.h"

#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <string>

#include "log.h"

namespace paths {

static char g_home[MAX_PATH] = "";
static char g_exeDir[MAX_PATH] = "";
static const char* g_source = "";

// Wide -> ANSI (CP_ACP) without lossy replacement; falls back to the 8.3 short path.
static bool toAnsi(const std::wstring& w, char* out, size_t outLen) {
    BOOL lossy = FALSE;
    int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, out, (int)outLen, NULL, &lossy);
    if (n > 0 && !lossy) return true;
    wchar_t shortPath[MAX_PATH];
    DWORD s = GetShortPathNameW(w.c_str(), shortPath, MAX_PATH);
    if (s == 0 || s >= MAX_PATH) return false;
    lossy = FALSE;
    n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, shortPath, -1, out, (int)outLen, NULL, &lossy);
    return n > 0 && !lossy;
}

// mkdir -p (no shell32: may run under the loader lock in self-test mode).
static bool createDirs(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2 && !createDirs(path.substr(0, slash))) return false;
    return CreateDirectoryW(path.c_str(), NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool resolveHome() {
    {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
        if (n && n < MAX_PATH) {
            char* slash = strrchr(exe, '\\');
            if (slash) *slash = 0;
            strcpy_s(g_exeDir, exe);
        }
    }

    std::wstring dir;
    wchar_t env[MAX_PATH];
    DWORD e = GetEnvironmentVariableW(L"COD2ONLINE_HOME", env, MAX_PATH);
    if (e > 0 && e < MAX_PATH) {
        dir = env;
        g_source = "COD2ONLINE_HOME";
    } else {
        PWSTR docs = NULL;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, NULL, &docs)) || !docs) {
            CoTaskMemFree(docs);
            log_error("SHGetKnownFolderPath(FOLDERID_Documents) failed");
            return false;
        }
        dir = std::wstring(docs) + L"\\My Games\\CoD2-Online";
        CoTaskMemFree(docs);
        g_source = "FOLDERID_Documents";
    }
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();

    if (!createDirs(dir)) {
        log_error("cannot create home folder (error %lu)", GetLastError());
        return false;
    }
    char ansi[MAX_PATH];
    if (!toAnsi(dir, ansi, sizeof(ansi))) {
        log_error("home folder has no ANSI path; keeping the game's default home path");
        return false;
    }
    // The engine splits its command line on '+' and uses '"' for quoting.
    if (strchr(ansi, '+') || strchr(ansi, '"') || strlen(ansi) > 200) {
        log_error("home folder path unsupported by the engine: %s", ansi);
        return false;
    }
    strcpy_s(g_home, ansi);
    return true;
}

const char* home() { return g_home; }
const char* exeDir() { return g_exeDir; }
const char* homeSource() { return g_source; }

}  // namespace paths
