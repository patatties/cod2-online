/* Test helper (not shipped): stands in for CoD2MP_s.exe. Writes its args, cwd, the Steam AppID
 * environment it inherited, its PATH and the play mode (COD2ONLINE_MODE) to args.txt and exits 7.
 * Like the patch DLL at WinMain it sets the launcher's COD2ONLINE_STARTED_EVENT, unless DUMMY_DRM_FAIL=1
 * (simulates the Steam DRM refusing to start: the game ends before WinMain).
 * DUMMY_EXITS=<hex>,<hex>,...: exit code per run (the last one repeats) instead of 7, each run adds its command line to
 * runs.txt; DUMMY_RUN_MS: how long each run stays alive (start-up crash retry tests).
 * DUMMY_LOGS=<c>,<c>,...: what each run writes to the mod log COD2O_TEST_GAMELOG (the last one repeats): h = under Wine, no
 * frame (hang), p = under Wine + first frame, o = no Wine line (old mod), n = under Wine, Present not hooked, D = under Wine
 * + a dedicated server command line, e = under Wine + an engine error dialog, m = under Wine + a message box, - = no log at all. The log is opened
 * share-readable and stays open while the run lasts, like the real mod (src\core\log.cpp), so the guard must be able to read
 * it while the game runs. A run that is not killed adds a
 * line to ended.txt. DUMMY_SHADERS=<text>: each run adds that text and a line end to mtld3d_shaders.bin next to it, like mtld3d
 * on a Mac. DUMMY_CHILD=1: CoD2Online.exe starts CoD2MP_s_retail.exe next to it and waits, like the real launcher;
 * a hanging game then also starts winedbg.exe (both copies of this program). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <share.h>
/* Entry number `run` of a comma separated list; the last one repeats. */
static char* entry(char* p, int run) {
    char* q;
    while (run-- > 0 && (q = strchr(p, ',')) != NULL) p = q + 1;
    return p;
}
static HANDLE start(const char* exe) {
    STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi; char cmd[MAX_PATH + 64];
    sprintf(cmd, "\"%s\" child", exe);
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return NULL;
    CloseHandle(pi.hThread); return pi.hProcess;
}
/* The game and its winedbg.exe end at the same moment: one writes at a time, or their lines land on top of each other. */
static void ended(const char* who) {
    FILE* f; int i;
    for (i = 0; !(f = _fsopen("ended.txt", "a", _SH_DENYRW)) && i < 200; i++) Sleep(5);
    if (f) { fprintf(f, "%s\n", who); fclose(f); }
}
int main(void) {
    char cwd[MAX_PATH], v[64], ev[128];
    static char path[32768];
    const char* keys[] = {"SteamAppId", "SteamGameId", "SteamOverlayGameId", "COD2ONLINE_MODE", "TWOFLY_MAC"};
    static char logs[256];
    char self[MAX_PATH], kind = 0;
    int i, child = GetEnvironmentVariableA("DUMMY_CHILD", v, sizeof v) && v[0] == '1';
    DWORD runMs = GetEnvironmentVariableA("DUMMY_RUN_MS", v, sizeof v) ? (DWORD)atoi(v) : 0;
    GetModuleFileNameA(NULL, self, MAX_PATH);
    if (strstr(self, "winedbg.exe")) { Sleep(runMs); ended("winedbg"); return 0; }
    if (child && strstr(self, "CoD2Online.exe")) {
        DWORD code = 99; HANDLE h = start("CoD2MP_s_retail.exe"); if (!h) return 98;
        WaitForSingleObject(h, INFINITE); GetExitCodeProcess(h, &code); return (int)code;
    }
    GetCurrentDirectoryA(MAX_PATH, cwd);
    FILE* f = fopen("args.txt", "w"); if (!f) return 3;
    fprintf(f, "cwd=%s\ncmd=%s\n", cwd, GetCommandLineA());
    for (i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++)
        fprintf(f, "env %s=%s\n", keys[i], GetEnvironmentVariableA(keys[i], v, sizeof v) ? v : "<unset>");
    fprintf(f, "env PATH=%s\n", GetEnvironmentVariableA("PATH", path, sizeof path) ? path : "<unset>");
    fclose(f);
    if (!(GetEnvironmentVariableA("DUMMY_DRM_FAIL", v, sizeof v) && v[0] == '1') &&
        GetEnvironmentVariableA("COD2ONLINE_STARTED_EVENT", ev, sizeof ev)) {
        HANDLE e = OpenEventA(EVENT_MODIFY_STATE, FALSE, ev);
        if (e) { SetEvent(e); CloseHandle(e); }
    }
    if (GetEnvironmentVariableA("DUMMY_EXITS", path, sizeof path)) {
        int run = 0, c;
        f = fopen("runs.txt", "a+"); if (!f) return 3;
        fseek(f, 0, SEEK_SET); while ((c = fgetc(f)) != EOF) if (c == '\n') run++;
        fseek(f, 0, SEEK_END); fprintf(f, "%s\n", GetCommandLineA()); fclose(f);
        FILE* logf = NULL;
        if (GetEnvironmentVariableA("DUMMY_SHADERS", v, sizeof v) && (f = fopen("mtld3d_shaders.bin", "ab")) != NULL) { fprintf(f, "%s\n", v); fclose(f); }
        if (GetEnvironmentVariableA("DUMMY_LOGS", logs, sizeof logs)) kind = *entry(logs, run);
        if (kind && kind != '-' && GetEnvironmentVariableA("COD2O_TEST_GAMELOG", cwd, sizeof cwd) && (logf = _fsopen(cwd, "w", _SH_DENYWR)) != NULL) {
            fprintf(logf, "00:00:00.000 [info] CoD2Online v0.0.0 loaded (test)\n");
            if (kind != 'o') fprintf(logf, "00:00:00.000 [info] wine: running under Wine 11.23\n");
            if (kind == 'p') fprintf(logf, "00:00:00.000 [info] framepacing: first frame presented via IDirect3DSwapChain9::Present\n");
            if (kind == 'n') fprintf(logf, "00:00:00.000 [ERROR] framepacing: Present not hooked (test)\n");
            if (kind == 'D') fprintf(logf, "00:00:00.000 [info] Com_Init command line: +set dedicated 1 +map mp_toujane\n");
            if (kind == 'e') fprintf(logf, "00:00:00.000 [ERROR] engine error: Server 127.0.0.1:28999 does not answer (test)\n");
            if (kind == 'm') fprintf(logf, "00:00:00.000 [ERROR] message box 'Error': test\n");
            fflush(logf);
        }
        if (child && kind == 'h') { HANDLE h = start("winedbg.exe"); if (h) CloseHandle(h); }
        Sleep(runMs);
        if (logf) fclose(logf);
        ended("game");
        return (int)strtoul(entry(path, run), NULL, 16);
    }
    return 7;
}
