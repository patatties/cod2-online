/* Test helper (not shipped): stands in for CoD2MP_s.exe. Writes its args, cwd, the Steam AppID
 * environment it inherited, its PATH and the play mode (COD2ONLINE_MODE) to args.txt and exits 7.
 * Like the patch DLL at WinMain it sets the launcher's COD2ONLINE_STARTED_EVENT, unless DUMMY_DRM_FAIL=1
 * (simulates the Steam DRM refusing to start: the game ends before WinMain). */
#include <windows.h>
#include <stdio.h>
int main(void) {
    char cwd[MAX_PATH], v[64], ev[128];
    static char path[32768];
    const char* keys[] = {"SteamAppId", "SteamGameId", "SteamOverlayGameId", "COD2ONLINE_MODE"};
    int i;
    GetCurrentDirectoryA(MAX_PATH, cwd);
    FILE* f = fopen("args.txt", "w"); if (!f) return 3;
    fprintf(f, "cwd=%s\ncmd=%s\n", cwd, GetCommandLineA());
    for (i = 0; i < 4; i++)
        fprintf(f, "env %s=%s\n", keys[i], GetEnvironmentVariableA(keys[i], v, sizeof v) ? v : "<unset>");
    fprintf(f, "env PATH=%s\n", GetEnvironmentVariableA("PATH", path, sizeof path) ? path : "<unset>");
    fclose(f);
    if (!(GetEnvironmentVariableA("DUMMY_DRM_FAIL", v, sizeof v) && v[0] == '1') &&
        GetEnvironmentVariableA("COD2ONLINE_STARTED_EVENT", ev, sizeof ev)) {
        HANDLE e = OpenEventA(EVENT_MODIFY_STATE, FALSE, ev);
        if (e) { SetEvent(e); CloseHandle(e); }
    }
    return 7;
}
