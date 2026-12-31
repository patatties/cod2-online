// The player's own CD key: entered once, known on every start route (FIXES #52, docs\PRELAUNCHER.md "CD key").
//
// The game reads its key from the registry value `codkey`, at start-up and every time it starts its file system again (a map
// start, a server with another mod), and writes it there after its own prompt. TwoFly's HOST and JOIN start the game without
// the prelauncher, so a key typed there never reached the game.
//
// LAN mode with the retail exe only, and not in a dedicated server, which needs no key:
//  * The game's own read (FN_READ_CDKEY) runs with the key of cdkey.dat as the registry's answer. If the game refuses that
//    key, or there is none, the same read runs again on the real registry, as in the stock game.
//  * If the game accepts the registry's key then, that key goes into cdkey.dat.
//  * When the game stores a key after its own prompt, which it does only when it accepts it, that key goes into cdkey.dat too,
//    also when Windows refuses the write to the registry.
// The game's check is never touched: every key goes through it, and its answer is only read. The log has the answer and the
// source, never the key.
//
// Steam mode: nothing is installed; the key belongs to Steam.
//
// Tests: COD2O_TEST_ACTIVISION_REG=<key under HKCU> takes the place of the game's registry key for every read and write, in
// both modes. With a test home (COD2ONLINE_HOME) and without that variable the game is left alone, so that a test never
// copies the player's real key into a test folder.
#include <windows.h>
#include <string.h>
#include <string>

#include "mod.h"
#include "../core/cdkeystore.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"

namespace mod_cdkey {

using cdkeystore::Key;

static const char GAME_KEY[] = "SOFTWARE\\Activision\\Call of Duty 2";
static const char VALUE[] = "codkey";
static const HKEY OURS = (HKEY)(ULONG_PTR)0x7C0D2F01;  // stands for a registry key in the game's hands; never a real handle

static decltype(&RegCreateKeyA) g_create;
static decltype(&RegSetValueExA) g_set;
static decltype(&RegQueryValueExA) g_query;
static decltype(&RegOpenKeyA) g_open;
static decltype(&RegCloseKey) g_close;

static std::wstring g_home;
static char g_testKey[256];          // COD2O_TEST_ACTIVISION_REG, "" = the real place
static bool g_remember = false;      // LAN mode, retail exe: cdkey.dat takes part
static const std::string* g_offer;   // set while the game reads the key of cdkey.dat
static std::string g_registry;       // the registry's key as the game just read it; wiped after the decision
static int g_logged = -1;            // the answers in the log so far: the game reads its key again at every map start

// ---------------------------------------------------------------- the game's registry calls
static bool isGameKey(HKEY root, LPCSTR sub) { return root == HKEY_LOCAL_MACHINE && sub && _stricmp(sub, GAME_KEY) == 0; }
static bool isValue(LPCSTR name) { return name && _stricmp(name, VALUE) == 0; }

static void rememberStored(const BYTE* data, DWORD size);

static LSTATUS WINAPI openKey(HKEY root, LPCSTR sub, PHKEY out) {
    if (!isGameKey(root, sub)) return g_open(root, sub, out);
    if (g_offer) {
        *out = OURS;
        return ERROR_SUCCESS;
    }
    return g_testKey[0] ? g_open(HKEY_CURRENT_USER, g_testKey, out) : g_open(root, sub, out);
}

static LSTATUS WINAPI queryValue(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    if (key == OURS) {
        const DWORD need = (DWORD)cdkeystore::kLen + 1;
        if (!g_offer || !isValue(name) || !data || !size) return ERROR_FILE_NOT_FOUND;
        if (*size < need) return ERROR_MORE_DATA;
        memcpy(data, g_offer->c_str(), need);
        *size = need;
        if (type) *type = REG_SZ;
        return ERROR_SUCCESS;
    }
    LSTATUS e = g_query(key, name, reserved, type, data, size);
    if (g_remember && e == ERROR_SUCCESS && isValue(name) && data && size) g_registry.assign((const char*)data, strnlen((const char*)data, *size));
    return e;
}

static LSTATUS WINAPI createKey(HKEY root, LPCSTR sub, PHKEY out) {
    if (!isGameKey(root, sub)) return g_create(root, sub, out);
    LSTATUS e = g_testKey[0] ? g_create(HKEY_CURRENT_USER, g_testKey, out) : g_create(root, sub, out);
    if (e == ERROR_SUCCESS || !g_remember) return e;
    log_quiet("CD key: Windows refuses the game's registry key (error %ld)", e);
    *out = OURS;  // the game goes on and stores its key; cdkey.dat gets it
    return ERROR_SUCCESS;
}

static LSTATUS WINAPI setValue(HKEY key, LPCSTR name, DWORD reserved, DWORD type, const BYTE* data, DWORD size) {
    LSTATUS e = key == OURS ? ERROR_SUCCESS : g_set(key, name, reserved, type, data, size);
    if (g_remember && isValue(name) && data) rememberStored(data, size);
    return e;
}

static LSTATUS WINAPI closeKey(HKEY key) { return key == OURS ? ERROR_SUCCESS : g_close(key); }

// ---------------------------------------------------------------- cdkey.dat
// accepted: a key the game has just accepted.
static bool remember(const std::string& accepted) {
    std::string key = cdkeystore::clean(accepted);
    bool ok = cdkeystore::valid(key);
    if (ok && cdkeystore::load(g_home).key != key) ok = cdkeystore::save(g_home, key);
    if (ok) cdkeystore::setVerdict(g_home, cdkeystore::load(g_home).stamp, cdkeystore::Verdict::Accepted);
    cdkeystore::wipe(key);
    return ok;
}

static void rememberStored(const BYTE* data, DWORD size) {
    std::string key((const char*)data, strnlen((const char*)data, size));
    const bool ok = remember(key);
    cdkeystore::wipe(key);
    log_quiet("CD key: accepted (entered in the game)%s", ok ? ", saved" : ", could not be saved");
}

// ---------------------------------------------------------------- the read
// The game's own read, with its own check. It keeps a key it accepts and fills the buffer with spaces otherwise.
static Key askGame() {
    ((void(__cdecl*)())cod2::FN_READ_CDKEY)();
    if (*(const char*)cod2::VAR_CDKEY != ' ') return Key::Accepted;
    return g_offer || !g_registry.empty() ? Key::Refused : Key::None;
}

static void start(Key (*ask)()) {
    static const char* const kAnswer[] = {"none", "refused", "accepted"};
    cdkeystore::Saved saved = cdkeystore::load(g_home);
    Key own = Key::None, registry = Key::None;
    if (!saved.key.empty()) {
        g_offer = &saved.key;
        own = ask();
        g_offer = nullptr;
    }
    if (cdkeystore::needRegistry(own)) registry = ask();
    const cdkeystore::Start d = cdkeystore::decideStart(own, registry);
    cdkeystore::setVerdict(g_home, saved.stamp, d.saved);
    const char* kept = !d.save ? "" : saved.busy ? ", not saved: cdkey.dat is in use" : remember(g_registry) ? ", saved" : ", could not be saved";
    cdkeystore::wipe(g_registry);

    const int answers = (int)own * 3 + (int)registry;
    if (answers == g_logged) return;
    g_logged = answers;
    if (own != Key::None) log_quiet("CD key: %s (saved key)", kAnswer[(int)own]);
    if (registry != Key::None) log_quiet("CD key: %s (registry)%s", kAnswer[(int)registry], kept);
    if (own == Key::None && registry == Key::None) log_quiet("CD key: none");
}

static void __cdecl readKey() { start(askGame); }

// The first read comes before the game has its `dedicated` dvar, so the command line has to say it.
static bool dedicatedServer() {
    char line[8192];
    strncpy_s(line, GetCommandLineA(), _TRUNCATE);
    _strlwr_s(line);
    for (const char* p = line; (p = strstr(p, "set dedicated")) != nullptr;) {
        p += 13;
        while (*p == ' ' || *p == '"') p++;
        if (*p >= '1' && *p <= '9') return true;
    }
    return false;
}

// ---------------------------------------------------------------- install
static bool replaceImport(const char* name, uintptr_t callSite, uintptr_t slot, const void* hook, void* original) {
    BYTE call[6] = {0xFF, 0x15};  // call dword ptr [slot]
    memcpy(call + 2, &slot, 4);
    const uint32_t current = *(const uint32_t*)slot;
    if (!current || !patch::matches(callSite, call, sizeof(call))) {
        log_error("CD key: %s is not where it should be; the game keeps its own way", name);
        return false;
    }
    *(uint32_t*)original = current;
    return patch::u32(name, slot, current, (uint32_t)(uintptr_t)hook);
}

void install() {
    DWORD n = GetEnvironmentVariableA("COD2O_TEST_ACTIVISION_REG", g_testKey, sizeof(g_testKey));
    if (n >= sizeof(g_testKey)) g_testKey[0] = 0;
    const bool testHome = strcmp(paths::homeSource(), "COD2ONLINE_HOME") == 0;
    g_remember = mod_mode::lan() && mod_mode::retailExe() && !dedicatedServer() && paths::home()[0] && (g_testKey[0] || !testHome);
    if (!g_remember && !g_testKey[0]) return;
    if (patch::dryRun() && !mod_mode::retailExe()) return;  // the Steam exe has no imports yet when the self-test runs
    wchar_t home[MAX_PATH];
    if (!MultiByteToWideChar(CP_ACP, 0, paths::home(), -1, home, MAX_PATH)) home[0] = 0;
    g_home = home;
    bool ok = replaceImport("RegCreateKeyA import", 0x004333E4, cod2::IAT_REGCREATEKEYA, createKey, &g_create);
    ok = ok && replaceImport("RegSetValueExA import", 0x00433438, cod2::IAT_REGSETVALUEEXA, setValue, &g_set);
    ok = ok && replaceImport("RegCloseKey import", 0x00433442, cod2::IAT_REGCLOSEKEY, closeKey, &g_close);
    ok = ok && replaceImport("RegQueryValueExA import", 0x004332B6, cod2::IAT_REGQUERYVALUEEXA, queryValue, &g_query);
    ok = ok && replaceImport("RegOpenKeyA import", 0x00433241, cod2::IAT_REGOPENKEYA, openKey, &g_open);
    if (ok && g_remember) patch::call("CD key read", cod2::CALL_READ_CDKEY, (void*)readKey, cod2::FN_READ_CDKEY);
}

// ---------------------------------------------------------------- self-test
// Every combination of a saved key and a registry key through the code above, with files and the test registry. The game's
// check cannot run here and a real key is not available, so a stand-in answers: standIn() exists only for this function, and
// the process ends right after the self-test.
static const char kGood[] = "GOODGOODGOODGOOD0001", kGood2[] = "GOODGOODGOODGOOD0002", kBad[] = "WRONGWRONGWRONG00001", kBad2[] = "WRONGWRONGWRONG00002";

static Key standIn() {  // calls the registry like the game's own read
    HKEY key;
    char b[32];
    DWORD type = 0, size = cdkeystore::kLen + 1;
    if (openKey(HKEY_LOCAL_MACHINE, GAME_KEY, &key) != ERROR_SUCCESS) return Key::None;
    const LSTATUS e = queryValue(key, VALUE, NULL, &type, (BYTE*)b, &size);
    closeKey(key);
    if (e != ERROR_SUCCESS || size != cdkeystore::kLen + 1) return Key::None;
    return strncmp(b, "GOOD", 4) == 0 ? Key::Accepted : Key::Refused;
}

static void setTestRegistry(const char* value) {
    HKEY key;
    RegDeleteTreeA(HKEY_CURRENT_USER, g_testKey);
    if (!value || g_create(HKEY_CURRENT_USER, g_testKey, &key) != ERROR_SUCCESS) return;
    g_set(key, VALUE, 0, REG_SZ, (const BYTE*)value, (DWORD)strlen(value) + 1);
    g_close(key);
}
static std::string testRegistry() {
    char b[32] = "";
    DWORD size = sizeof(b);
    return RegGetValueA(HKEY_CURRENT_USER, g_testKey, VALUE, RRF_RT_REG_SZ, NULL, b, &size) == ERROR_SUCCESS ? b : "";
}

void selfTest() {
    if (!g_remember) return;  // Steam mode, or no test registry
    if (!g_testKey[0] || !g_open || !g_create) {
        log_info("self-test: CD key flow skipped (COD2O_TEST_ACTIVISION_REG not set)");
        return;
    }
    using cdkeystore::Verdict;
    struct Case { const char *saved, *registry, *after; Verdict verdict; };
    static const Case kCases[] = {
        {nullptr, nullptr, "", Verdict::Unknown},     {nullptr, kBad, "", Verdict::Unknown},        {nullptr, kGood, kGood, Verdict::Accepted},
        {kBad, nullptr, kBad, Verdict::Refused},      {kBad, kBad2, kBad, Verdict::Refused},        {kBad, kGood, kGood, Verdict::Accepted},
        {kGood, nullptr, kGood, Verdict::Accepted},   {kGood, kBad, kGood, Verdict::Accepted},      {kGood, kGood2, kGood, Verdict::Accepted},
    };
    int bad = 0, n = 0;
    for (const Case& c : kCases) {
        n++;
        cdkeystore::save(g_home, c.saved ? c.saved : "");
        setTestRegistry(c.registry);
        start(standIn);
        const bool ok = cdkeystore::load(g_home).key == c.after && cdkeystore::verdict(g_home) == c.verdict &&
                        testRegistry() == (c.registry ? c.registry : "") && g_registry.empty() && !g_offer;
        if (!ok) {
            log_error("self-test: CD key case %d wrong", n);
            bad++;
        }
    }
    // the game stores a key after its own prompt: once in the registry, once when Windows refuses the registry key
    for (int refused = 0; refused < 2; refused++) {
        cdkeystore::save(g_home, kBad);
        setTestRegistry(nullptr);
        HKEY key = OURS;
        if (!refused && createKey(HKEY_LOCAL_MACHINE, GAME_KEY, &key) != ERROR_SUCCESS) key = NULL;
        setValue(key, VALUE, 0, REG_SZ, (const BYTE*)kGood, sizeof(kGood));
        closeKey(key);
        if (cdkeystore::load(g_home).key != kGood || cdkeystore::verdict(g_home) != Verdict::Accepted || testRegistry() != (refused ? "" : kGood)) {
            log_error("self-test: CD key entered in the game: wrong%s", refused ? " (registry refused)" : "");
            bad++;
        }
    }
    cdkeystore::save(g_home, "");
    setTestRegistry(nullptr);
    if (!bad) log_info("self-test: CD key ok (%d starts, 2 keys entered in the game; stand-in for the game's answer)", n);
}

}  // namespace mod_cdkey
