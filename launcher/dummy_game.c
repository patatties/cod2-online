/* Test helper (not shipped): stands in for CoD2MP_s.exe. Writes its args + cwd to args.txt and exits 7. */
#include <windows.h>
#include <stdio.h>
int main(void) {
    char cwd[MAX_PATH]; GetCurrentDirectoryA(MAX_PATH, cwd);
    FILE* f = fopen("args.txt", "w"); if (!f) return 3;
    fprintf(f, "cwd=%s\ncmd=%s\n", cwd, GetCommandLineA()); fclose(f);
    return 7;
}
