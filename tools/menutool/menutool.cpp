// menutool: developer/build tool around launcher\menupatch.h (the launcher does the same at runtime).
// The tool is named menutool, not *patch*: Windows installer detection would demand elevation for an exe named "...patch".
//   menutool  gen     --iwd-dir <dir> [--iwd-dir <dir>...] --patches <dir> --out <zz_cod2online.iwd>
//   menutool  extract --iwd-dir <dir> [--iwd-dir ...] --file ui_mp/joinserver.menu --out <file>   (stock file, for editing)
//   menutool  apply   --stock <file> --patch <file> --out <file>
//   menutool  make    --stock <file> --edited <file> --file ui_mp/joinserver.menu --out <patch>
// Editing a menu: extract the stock file, apply the patch, edit the result OUTSIDE the repo, make a new patch.
// Never commit the stock or edited menu (Activision content): only the patch goes into git.
#include "../../launcher/menupatch.h"
#pragma comment(lib, "bcrypt.lib")
using namespace menupatch;

static void LogOut(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { fprintf(stderr, "usage: menutool gen|extract|apply|make ... (see source)\n"); return 2; }
    ws cmd = argv[1], out, patches, stock, edited, patch; std::string file; std::vector<ws> dirs;
    for (int i = 2; i < argc; i++) {
        ws a = argv[i]; if (i + 1 >= argc) { fprintf(stderr, "missing value for %ls\n", a.c_str()); return 2; }
        ws v = argv[++i];
        if (a == L"--iwd-dir") dirs.push_back(v); else if (a == L"--patches") patches = v; else if (a == L"--out") out = v;
        else if (a == L"--stock") stock = v; else if (a == L"--edited") edited = v; else if (a == L"--patch") patch = v;
        else if (a == L"--file") file = Narrow(v);
        else { fprintf(stderr, "unknown arg %ls\n", a.c_str()); return 2; }
    }
    std::string err;
    if (cmd == L"gen") {
        if (dirs.empty() || patches.empty() || out.empty()) { fprintf(stderr, "gen needs --iwd-dir, --patches, --out\n"); return 2; }
        return Generate(dirs, patches, out, LogOut) ? 0 : 1;
    }
    if (cmd == L"extract") {
        if (dirs.empty() || file.empty() || out.empty()) { fprintf(stderr, "extract needs --iwd-dir, --file, --out\n"); return 2; }
        std::vector<ws> iwds;
        for (auto& d : dirs) { WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((d + L"\\*.iwd").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) continue;
            do { if (LowerW(fd.cFileName) != LowerW(kOutName)) iwds.push_back(d + L"\\" + fd.cFileName); } while (FindNextFileW(h, &fd)); FindClose(h); }
        std::sort(iwds.begin(), iwds.end(), [](const ws& x, const ws& y) { return _wcsicmp(x.substr(x.find_last_of(L'\\')).c_str(), y.substr(y.find_last_of(L'\\')).c_str()) < 0; });
        for (size_t k = iwds.size(); k-- > 0;) {
            std::string data; int r = ZipFind(iwds[k], file, data, err);
            if (r < 0) { fprintf(stderr, "%ls: %s\n", iwds[k].c_str(), err.c_str()); return 1; }
            if (r == 1) { if (!WriteFileAll(out, data)) return 1; printf("%s from %ls (%zu bytes, sha256 %s)\n", file.c_str(), iwds[k].c_str(), data.size(), ShaHex(data.data(), data.size()).c_str()); return 0; }
        }
        fprintf(stderr, "%s not found\n", file.c_str()); return 1;
    }
    if (cmd == L"apply") {
        std::string s, t, o; Patch p;
        if (!ReadFileAll(stock, s) || !ReadFileAll(patch, t)) { fprintf(stderr, "cannot read input\n"); return 1; }
        if (!ParsePatch(t, p, err) || !ApplyPatch(s, p, o, err)) { fprintf(stderr, "apply failed: %s\n", err.c_str()); return 1; }
        if (!WriteFileAll(out, o)) return 1;
        printf("applied %zu hunk(s) -> %ls (sha256 %s)\n", p.hunks.size(), out.c_str(), p.resultSha.c_str()); return 0;
    }
    if (cmd == L"make") {
        std::string s, e, t;
        if (file.empty() || !ReadFileAll(stock, s) || !ReadFileAll(edited, e)) { fprintf(stderr, "make needs readable --stock, --edited and --file\n"); return 2; }
        if (!MakePatch(s, e, file, t, err)) { fprintf(stderr, "make failed: %s\n", err.c_str()); return 1; }
        if (!WriteFileAll(out, t)) return 1;
        Patch p; ParsePatch(t, p, err); size_t add = 0, del = 0; for (auto& h : p.hunks) { add += h.add.size(); del += h.count; }
        printf("patch %ls: %zu hunk(s), +%zu line(s), -%zu stock line(s)\n", out.c_str(), p.hunks.size(), add, del); return 0;
    }
    fprintf(stderr, "unknown command\n"); return 2;
}
