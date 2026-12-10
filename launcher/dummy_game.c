/* Test helper (not shipped): stands in for CoD2MP_s.exe. Writes its args, cwd, the Steam AppID
 * environment it inherited and its PATH to args.txt and exits 7. */
#include <windows.h>
#include <stdio.h>
int main(void) {
    char cwd[MAX_PATH], v[64];
    static char path[32768];
    const char* keys[] = {"SteamAppId", "SteamGameId", "SteamOverlayGameId"};
    int i;
    GetCurrentDirectoryA(MAX_PATH, cwd);
    FILE* f = fopen("args.txt", "w"); if (!f) return 3;
    fprintf(f, "cwd=%s\ncmd=%s\n", cwd, GetCommandLineA());
    for (i = 0; i < 3; i++)
        fprintf(f, "env %s=%s\n", keys[i], GetEnvironmentVariableA(keys[i], v, sizeof v) ? v : "<unset>");
    fprintf(f, "env PATH=%s\n", GetEnvironmentVariableA("PATH", path, sizeof path) ? path : "<unset>");
    fclose(f);
    return 7;
}
