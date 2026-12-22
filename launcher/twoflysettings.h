// TwoFly game settings (env TWOFLY_COD2_SETTINGS): space-separated dvar=value pairs, e.g. "r_fullscreen=0 com_maxfps=0".
// TwoFly (macOS side, twofly/macos/TwoFly.sh) exports it so the Mac-optimal settings do not live only in My Games:
// a fresh Mac or a wiped My Games still plays optimally. Resolution is never part of it (it depends on the display).
//
// Only a small allow-list may be overridden this way (AllowedName: window, frame limit, vsync and picture quality; the
// name spelled exactly as the game spells it). The text is parsed strictly and is never treated as a command line:
// names are [A-Za-z0-9_]+, values are [A-Za-z0-9._]+ (no quotes, no spaces, no '+' / ';'). Unknown names and malformed
// pairs are reported in Parsed::ignored (with a reason, for the log) and ignored. A name given twice keeps the last
// value, like CoD2's own +set left to right.
// Without the environment variable nothing is parsed or logged (Windows behaviour is unchanged).
// See docs\ARCHITECTURE.md "TwoFly game settings".
#pragma once
#include <string>
#include <vector>

namespace twofly {
struct Setting { std::string name, value; };
struct Parsed { std::vector<Setting> active; std::vector<std::string> ignored; };   // ignored: "<reason>: <token>"

inline bool AllowedName(const std::string& n) { return n == "r_fullscreen" || n == "com_maxfps" || n == "r_swapInterval" || n == "r_aaSamples" || n == "r_anisotropy" || n == "r_textureMode" || n == "r_picmip_manual" || n == "r_picmip" || n == "r_picmip_bump" || n == "r_picmip_spec"; }
inline bool ValidName(const std::string& n) {
    if (n.empty()) return false;
    for (char c : n) if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}
inline bool ValidValue(const std::string& v) {
    if (v.empty()) return false;
    for (char c : v) if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_')) return false;
    return true;
}
inline Parsed Parse(const std::string& raw) {
    Parsed r;
    size_t p = 0;
    while (p < raw.size()) {
        while (p < raw.size() && (raw[p] == ' ' || raw[p] == '\t' || raw[p] == '\r' || raw[p] == '\n')) p++;
        if (p >= raw.size()) break;
        size_t e = p; while (e < raw.size() && raw[e] != ' ' && raw[e] != '\t' && raw[e] != '\r' && raw[e] != '\n') e++;
        std::string tok = raw.substr(p, e - p); p = e;
        size_t eq = tok.find('=');
        if (eq == std::string::npos) { r.ignored.push_back("malformed pair: " + tok); continue; }
        std::string name = tok.substr(0, eq), value = tok.substr(eq + 1);
        if (!ValidName(name) || !ValidValue(value)) { r.ignored.push_back("malformed pair: " + tok); continue; }
        if (!AllowedName(name)) { r.ignored.push_back("unknown setting: " + tok); continue; }
        bool found = false;
        for (auto& s : r.active) if (s.name == name) { s.value = value; found = true; break; }
        if (!found) r.active.push_back({name, value});
    }
    return r;
}
inline const Setting* Find(const std::vector<Setting>& v, const std::string& name) {
    for (auto& s : v) if (s.name == name) return &s;
    return nullptr;
}
// "r_fullscreen=0 com_maxfps=0" (for the log line).
inline std::string Describe(const std::vector<Setting>& v) {
    std::string r; for (auto& s : v) r += (r.empty() ? "" : " ") + s.name + "=" + s.value; return r;
}
// True when a game argument string already ends with "+set <name> <value>" for every setting, in this order
// (preceded by a space or nothing). The prelauncher appends them to its session arguments (AppendTwoFlyArgs);
// the launcher must not append a second copy then. Values from Parse are ASCII, so a plain char -> wchar_t
// widening is enough and this header stays free of the launchers' string helpers.
inline bool ArgsEndWithSettings(const std::wstring& args, const std::vector<Setting>& v) {
    if (v.empty()) return false;
    std::wstring want;
    for (const Setting& s : v) {
        if (!want.empty()) want += L' ';
        want += L"+set ";
        for (char c : s.name) want += (wchar_t)(unsigned char)c;
        want += L' ';
        for (char c : s.value) want += (wchar_t)(unsigned char)c;
    }
    if (args.size() < want.size()) return false;
    size_t at = args.size() - want.size();
    if (args.compare(at, want.size(), want) != 0) return false;
    return at == 0 || args[at - 1] == L' ';
}
}   // namespace twofly
