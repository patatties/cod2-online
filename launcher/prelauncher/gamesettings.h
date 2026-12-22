// CoD2 Online prelauncher: the game's own settings file (SETTINGS tab). See docs\PRELAUNCHER.md "Game settings".
//   Documents\My Games\CoD2-Online\main\players\<profile>\config_mp.cfg
// The game writes it when it exits: a comment, "unbindall", "bind ..." lines and one 'seta name "value"' line per saved
// setting. Only the value of a changed setting is replaced; every other byte of the file (key binds, comments, line ends)
// stays as it was. No window code in here (tests: selftest.h).
//
// Types and limits of the known settings are the ones the 1.3 engine registers them with (CoD2MP_s.exe 1.3 and
// gfx_d3d_mp_x86_s.dll); the engine refuses anything outside of them.
#pragma once
#include "common.h"
#include "sessions.h"

namespace gamesettings {
enum class Type { Text, Int, Float, Bool, Choice, Mode, Refresh, ReadOnly };
enum Group { kVideo, kInput, kAudio, kHud, kNetwork, kOther, kGroups };
static const wchar_t* const kGroupNames[kGroups] = {L"Video", L"Mouse & keys", L"Audio", L"Gameplay & HUD", L"Network", L"Other"};

struct Known {
    const char* name; Group group; Type type; double lo, hi;
    const char* choices;   // Type::Choice: "value|value=what it means|..."
    const char* hint;
};
static const Known kKnown[] = {
    {"r_mode", kVideo, Type::Mode, 0, 0, "", "Resolution (width x height)"},
    {"r_displayRefresh", kVideo, Type::Refresh, 0, 0, "", "Refresh rate of the monitor"},
    {"r_fullscreen", kVideo, Type::ReadOnly, 0, 0, "", "Always fullscreen (set by the prelauncher)"},
    {"r_aspectRatio", kVideo, Type::Choice, 0, 0, "auto|standard|wide 16:10|wide 16:9", "Screen shape, auto = from the resolution"},
    {"r_swapInterval", kVideo, Type::Choice, 0, 0, "0=off|1=on", "VSync: on = no tearing, off = highest fps"},
    {"com_maxfps", kVideo, Type::Int, 0, 1000, "", "Frame rate limit, 0 = no limit"},
    {"r_gpuSync", kVideo, Type::Choice, 0, 0, "off|beginning|beforePresent|adaptive", "When the game waits for the graphics card"},
    {"r_smp_backend", kVideo, Type::Bool, 0, 1, "", "Draw on a second processor core"},
    {"r_multiGpu", kVideo, Type::Bool, 0, 1, "", "For PCs with two graphics cards (SLI / CrossFire)"},
    {"r_aaSamples", kVideo, Type::Choice, 0, 0, "1=off|2|4", "Anti-aliasing: smooth edges"},
    {"r_aaAlpha", kVideo, Type::Choice, 0, 0, "off|dither (fast)|supersample (nice)", "Anti-aliasing of fences and leaves"},
    {"r_textureMode", kVideo, Type::Choice, 0, 0, "nearest|linear|bilinear|trilinear|anisotropic", "Texture filter, anisotropic = sharpest"},
    {"r_anisotropy", kVideo, Type::Choice, 0, 0, "2|4|8|16", "Strength of the anisotropic texture filter"},
    {"r_picmip_manual", kVideo, Type::Bool, 0, 1, "", "Use r_picmip instead of automatic quality"},
    {"r_picmip", kVideo, Type::Choice, 0, 0, "0=best|1|2|3=lowest", "Texture quality"},
    {"r_picmip_bump", kVideo, Type::Choice, 0, 0, "0=best|1|2|3=lowest", "Texture quality of surface relief"},
    {"r_picmip_spec", kVideo, Type::Choice, 0, 0, "0=best|1|2|3=lowest", "Texture quality of shiny surfaces"},
    {"r_glow", kVideo, Type::Bool, 0, 1, "", "Glow around bright light"},
    {"r_drawSun", kVideo, Type::Bool, 0, 1, "", "Draw the sun and its glare"},
    {"r_gamma", kVideo, Type::Float, 0.5, 3, "", "Brightness, 1 = normal"},
    {"r_overbrightBits", kVideo, Type::Bool, 0, 1, "", "Brighter lighting"},
    {"r_inGameVideo", kVideo, Type::Bool, 0, 1, "", "Play videos inside the game"},
    {"cg_drawFPS", kVideo, Type::Choice, 0, 0, "Off|Simple|Verbose|Time", "Show the frame rate on screen"},
    {"cod2o_fovScale", kVideo, Type::Float, 0.5, 1.25, "", "Field of view factor, 1 = normal, higher = wider"},

    {"sensitivity", kInput, Type::Float, 0.01, 100, "", "Mouse speed"},
    {"m_pitch", kInput, Type::Float, -1, 1, "", "Up / down mouse factor, negative = inverted"},
    {"m_yaw", kInput, Type::Float, -1, 1, "", "Left / right mouse factor"},
    {"m_forward", kInput, Type::Float, -1, 1, "", "Walking with the mouse (free look off)"},
    {"m_side", kInput, Type::Float, -1, 1, "", "Strafing with the mouse"},
    {"m_filter", kInput, Type::Bool, 0, 1, "", "Smooth the mouse movement"},
    {"cl_mouseAccel", kInput, Type::Float, 0, 100, "", "Mouse acceleration, 0 = off"},
    {"in_mouse", kInput, Type::Bool, 0, 1, "", "Use the mouse"},
    {"cl_freelook", kInput, Type::Bool, 0, 1, "", "Look around with the mouse"},
    {"cod2o_menuOsCursor", kInput, Type::Bool, 0, 1, "", "Menu pointer moves like the Windows pointer"},
    {"cod2o_autoaffinity", kOther, Type::Bool, 0, 1, "", "Let the game use every processor core"},
    {"cod2o_connectTimeout", kNetwork, Type::Int, 0, 600, "", "Seconds before a join gives up, 0 = never"},

    {"snd_volume", kAudio, Type::Float, 0, 1, "", "Master volume, 0 = silent, 1 = full"},
    {"snd_khz", kAudio, Type::Choice, 0, 0, "11|22|44=best", "Sound quality in kHz"},
    {"snd_bits", kAudio, Type::Choice, 0, 0, "8|16=best", "Sound quality in bits"},
    {"snd_stereo", kAudio, Type::Bool, 0, 1, "", "Stereo sound"},
    {"snd_slaveFadeTime", kAudio, Type::Int, 0, 5000, "", "Fade time of background sounds (milliseconds)"},

    {"name", kHud, Type::Text, 0, 0, "", "Your player name (^1 to ^9 = colours)"},
    {"hud_enable", kHud, Type::Bool, 0, 1, "", "Show the HUD (ammo, health, compass)"},
    {"cg_drawCrosshair", kHud, Type::Bool, 0, 1, "", "Show the crosshair"},
    {"cg_crosshairAlpha", kHud, Type::Float, 0, 1, "", "Crosshair visibility, 0 = invisible, 1 = solid"},
    {"cg_crosshairDynamic", kHud, Type::Bool, 0, 1, "", "Crosshair grows while you move"},
    {"cg_drawCrosshairNames", kHud, Type::Bool, 0, 1, "", "Show the name of the player you aim at"},
    {"cg_marks", kHud, Type::Bool, 0, 1, "", "Bullet holes on walls"},
    {"cg_blood", kHud, Type::Bool, 0, 1, "", "Show blood"},
    {"cg_brass", kHud, Type::Bool, 0, 1, "", "Show ejected bullet cases"},
    {"cg_subtitles", kHud, Type::Bool, 0, 1, "", "Show subtitles"},
    {"cl_voice", kHud, Type::Bool, 0, 1, "", "Voice chat"},
    {"loc_language", kHud, Type::Choice, 0, 0, "0=English|1=French|2=German|3=Italian|4=Spanish|5=British|6=Russian|7=Polish|8=Korean|9=Taiwanese|10=Japanese|11=Chinese|12=Thai|13=Leet|14=Czech",
     "Game language, needs the game files of that language"},
    {"loc_forceEnglish", kHud, Type::Bool, 0, 1, "", "Always use English text"},

    {"rate", kNetwork, Type::Int, 1000, 25000, "", "Download limit in bytes per second, 25000 = best"},
    {"snaps", kNetwork, Type::Int, 1, 30, "", "Updates per second asked from the server"},
    {"cl_maxpackets", kNetwork, Type::Int, 10, 100, "", "Updates per second sent to the server"},
    {"cl_packetdup", kNetwork, Type::Int, 0, 5, "", "Repeat packets against packet loss"},
    {"cl_maxPing", kNetwork, Type::Int, 20, 2000, "", "Highest ping shown in the server list"},
    {"cl_timeout", kNetwork, Type::Float, 0, 3600, "", "Seconds without an answer before you are dropped"},
    {"cg_drawLagometer", kNetwork, Type::Bool, 0, 1, "", "Show the connection graph"},
};
static const Known* FindKnown(const std::string& name) { for (auto& k : kKnown) if (_stricmp(k.name, name.c_str()) == 0) return &k; return nullptr; }

// Settings TwoFly supplies for this start (env TWOFLY_COD2_SETTINGS, g_twofly in common.h): those rows are read-only
// in the SETTINGS tab and say so, and a typed value is refused, because the launcher passes TwoFly's value on the
// game command line at every start (a saved value would never count). Empty without the variable.
static const twofly::Setting* TwoFlyOverride(const std::string& name) { return twofly::Find(g_twofly.active, name); }
static std::string TwoFlyHint(const twofly::Setting& s) {
    if (s.name == "r_fullscreen" && s.value == "0") return "Borderless fullscreen (set by TwoFly on this Mac)";
    if (s.name == "com_maxfps" && s.value == "0") return "No frame-rate limit (set by TwoFly on this Mac)";
    if (s.name == "r_swapInterval" && s.value == "1") return "Vsync on, no tearing (set by TwoFly on this Mac)";
    return "Set by TwoFly (" + s.name + " " + s.value + ")";
}
// The description shown in the list and the editor: TwoFly's hint for an overridden setting, else the known hint.
static std::string Hint(const std::string& name) {
    if (const twofly::Setting* s = TwoFlyOverride(name)) return TwoFlyHint(*s);
    const Known* k = FindKnown(name); return k ? std::string(k->hint) : std::string();
}

// Other settings that the engine / the mod registers as on/off. They get a check box; any other setting without a row above is
// edited as plain text, also when its value happens to be 0 or 1 (cg_hudCompassSize 1, ui_netSource 1: other numbers are valid too).
static bool IsOtherBool(const std::string& name) {
    static const char* const b[] = {"cg_crosshairEnemyColor", "cg_descriptiveText", "cg_drawBreathHint", "cg_drawMantleHint", "cg_drawSnapshot", "cg_drawTurretCrosshair",
        "cg_hudCompassSpringyPointers", "cg_hudStanceHintPrints", "cg_noTaunt", "cg_predictItems", "cg_teamChatsOnly", "cl_allowDownload", "cl_anonymous", "cl_punkbuster",
        "cl_wwwDownload", "com_introPlayed", "con_minicon", "con_restricted", "g_allowvote", "g_antilag", "g_deadChat", "g_logSync", "g_oldVoting", "net_noipx", "net_noudp",
        "net_socksEnabled", "r_autopriority", "r_distortion", "r_ignorehwgamma", "snd_errorOnMissing", "snd_touchStreamFilesOnLoad", "steam_friendsonly", "steam_host",
        "sv_allowDownload", "sv_floodProtect", "sv_punkbuster", "sv_voice", "sv_wwwDlDisconnected", "sv_wwwDownload", "ui_browserShowDedicated", "ui_browserShowEmpty",
        "ui_browserShowFull", "ui_browserShowPure", "voice_deadChat", "voice_global", "voice_localEcho"};
    for (auto n : b) if (_stricmp(n, name.c_str()) == 0) return true;
    return false;
}
static Type TypeOf(const std::string& name, const std::string& value) {
    if (TwoFlyOverride(name)) return Type::ReadOnly;
    if (const Known* k = FindKnown(name)) return k->type;
    return IsOtherBool(name) && (value == "0" || value == "1") ? Type::Bool : Type::Text;
}
static Group GroupOf(const std::string& name) {
    if (const Known* k = FindKnown(name)) return k->group;
    std::string n = LowerA(name);
    auto starts = [&](const char* p) { return n.compare(0, strlen(p), p) == 0; };
    if (starts("r_") || starts("vid_")) return kVideo;
    if (starts("m_") || starts("in_") || starts("input_")) return kInput;
    if (starts("snd_") || starts("mss_")) return kAudio;
    if (starts("cg_") || starts("hud_")) return kHud;
    if (starts("cl_") || starts("net_")) return kNetwork;
    return kOther;
}

// ------------------------------------------------------------------ text: the game is an ANSI program
static ws ToWide(const std::string& s) {
    if (s.empty()) return ws();
    int n = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0); ws w(n, 0);
    MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &w[0], n); return w;
}
static bool FromWide(const ws& w, std::string& s) {   // false: a character this Windows' ANSI code page (and so the game) does not have
    s.clear(); if (w.empty()) return true;
    bool utf8 = GetACP() == CP_UTF8; BOOL lost = FALSE;
    int n = WideCharToMultiByte(CP_ACP, utf8 ? 0 : WC_NO_BEST_FIT_CHARS, w.data(), (int)w.size(), nullptr, 0, nullptr, utf8 ? nullptr : &lost);
    if (n <= 0 || lost) return false;
    s.resize(n); WideCharToMultiByte(CP_ACP, utf8 ? 0 : WC_NO_BEST_FIT_CHARS, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr); return true;
}

// ------------------------------------------------------------------ values
static std::vector<std::pair<std::string, std::string>> Choices(const Known& k) {   // value, meaning
    std::vector<std::pair<std::string, std::string>> r; std::string s = k.choices;
    for (size_t p = 0; p < s.size();) {
        size_t e = s.find('|', p); if (e == std::string::npos) e = s.size();
        std::string c = s.substr(p, e - p); size_t q = c.find('=');
        r.push_back(q == std::string::npos ? std::make_pair(c, std::string()) : std::make_pair(c.substr(0, q), c.substr(q + 1)));
        p = e + 1;
    }
    return r;
}
static std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = s.find_first_not_of(" \t"); return i == std::string::npos ? std::string() : s.substr(i);
}
static bool ParseNumber(const std::string& s, bool whole, double& v) {   // plain decimal notation only, no exponent / hex / nan
    size_t i = !s.empty() && (s[0] == '-' || s[0] == '+') ? 1 : 0, digits = 0, dots = 0;
    for (size_t p = i; p < s.size(); p++) { if (s[p] >= '0' && s[p] <= '9') digits++; else if (s[p] == '.' && !whole) dots++; else return false; }
    if (!digits || dots > 1 || s.size() > 20) return false;
    v = atof(s.c_str()); return true;
}
// Checks a new value and puts it in the form that goes into the file. false: `why` says what is wrong with it.
static bool Check(const std::string& name, const std::string& cur, const std::string& typed, std::string& out, std::string& why) {
    out = typed;
    for (unsigned char c : out) if (c < 32 || c == 127) { why = "a value cannot contain line breaks or control characters"; return false; }
    if (out.size() > 1000) { why = "the value is too long"; return false; }
    // The engine reads \" inside a quoted value as a quote, but it has no escape for the backslash itself, and it splits a line at a
    // ';' by counting quotes, escaped or not. These two would break the line apart.
    if (!out.empty() && out.back() == '\\') { why = "a value cannot end with a backslash"; return false; }
    if (out.find('"') != std::string::npos && out.find(';') != std::string::npos) { why = "a value cannot contain both a quote and a ';'"; return false; }
    const Known* k = FindKnown(name); Type t = TypeOf(name, cur);
    if (const twofly::Setting* s = TwoFlyOverride(name)) { why = LowerA(TwoFlyHint(*s)); return false; }
    if (t == Type::Text) {
        if (k && _stricmp(name.c_str(), "name") == 0 && (Trim(out).empty() || out.find_first_of("\\;\"") != std::string::npos)) {   // user info separators
            why = "a player name cannot be empty or contain \\ ; or a quote"; return false;
        }
        return true;
    }
    out = Trim(out);
    if (t == Type::ReadOnly) { why = LowerA(k->hint); return false; }
    if (t == Type::Bool) { if (out == "0" || out == "1") return true; why = "must be 0 (off) or 1 (on)"; return false; }
    if (t == Type::Choice) {
        std::string list;
        for (auto& c : Choices(*k)) { if (_stricmp(c.first.c_str(), out.c_str()) == 0) { out = c.first; return true; } list += (list.empty() ? "" : ", ") + c.first; }
        if (out == cur) return true;
        why = "must be one of: " + list; return false;
    }
    if (t == Type::Mode) {
        int w = 0, h = 0, n = 0;
        if (sscanf_s(out.c_str(), "%5dx%5d%n", &w, &h, &n) == 2 && (size_t)n == out.size() && Fmt("%dx%d", w, h) == out && w >= 640 && h >= 480 && w <= 16384 && h <= 16384) return true;
        why = "must be a resolution like 1920x1080 (at least 640x480)"; return false;
    }
    if (t == Type::Refresh) {
        int hz = 0, n = 0;
        if (sscanf_s(out.c_str(), "%4d Hz%n", &hz, &n) == 1 && n && (size_t)n == out.size() && Fmt("%d Hz", hz) == out && hz >= 1) return true;
        if (out == cur) return true;
        why = "must be a refresh rate like 60 Hz"; return false;
    }
    bool whole = t == Type::Int; double v = 0;
    if (!whole) { size_t c = out.find(','); if (c != std::string::npos && out.find('.') == std::string::npos) out[c] = '.'; }   // 0,5 -> 0.5
    if (!ParseNumber(out, whole, v) || v < k->lo || v > k->hi) { why = Fmt("must be a %snumber from %g to %g", whole ? "whole " : "", k->lo, k->hi); return false; }
    return true;
}

// ------------------------------------------------------------------ the file
struct Entry {
    size_t line, pos, len;           // the value (with its quotes) inside that line
    bool archive;                    // seta (true) or set
    std::string name, value, saved;  // saved = the value in the file
    bool Changed() const { return value != saved; }
};
static std::string QuoteValue(const std::string& v) {
    std::string r = "\""; for (char c : v) { if (c == '"') r += '\\'; r += c; } return r + "\"";
}

class Config {
public:
    ws path;
    std::vector<Entry> entries;   // in file order
    bool Loaded() const { return m_loaded; }
    void Clear() { path.clear(); entries.clear(); m_lines.clear(); m_raw.clear(); m_loaded = false; }

    void Parse(const std::string& bytes) {
        m_raw = bytes; m_lines.clear(); entries.clear(); m_loaded = true;
        for (size_t p = 0; p < bytes.size();) {
            size_t e = bytes.find('\n', p); e = e == std::string::npos ? bytes.size() : e + 1;
            m_lines.push_back(bytes.substr(p, e - p)); p = e;
            Entry en; if (!ParseLine(m_lines.back(), en)) continue;
            en.line = m_lines.size() - 1;
            // the same setting twice (hand-edited file): the engine keeps the last one, so that is the one to show and change
            for (size_t i = 0; i < entries.size(); i++) if (_stricmp(entries[i].name.c_str(), en.name.c_str()) == 0) { entries.erase(entries.begin() + i); break; }
            entries.push_back(en);
        }
    }
    std::string Text() const {
        std::vector<const Entry*> at(m_lines.size(), nullptr); for (auto& e : entries) if (e.Changed()) at[e.line] = &e;
        std::string r; r.reserve(m_raw.size() + 256);
        for (size_t i = 0; i < m_lines.size(); i++) {
            const std::string& l = m_lines[i]; const Entry* e = at[i];
            if (e) r += l.substr(0, e->pos) + QuoteValue(e->value) + l.substr(e->pos + e->len); else r += l;
        }
        return r;
    }
    Entry* Find(const std::string& name) { for (auto& e : entries) if (_stricmp(e.name.c_str(), name.c_str()) == 0) return &e; return nullptr; }
    int Changed() const { int n = 0; for (auto& e : entries) if (e.Changed()) n++; return n; }
    bool SetValue(const std::string& name, const std::string& value, std::string& why) {
        Entry* e = Find(name); if (!e) { why = "not in this config"; return false; }
        if (value == e->value || value == e->saved) { e->value = value; return true; }   // unchanged, or back to what the file has
        std::string v; if (!Check(e->name, e->saved, value, v, why)) return false;
        e->value = v; return true;
    }
    bool Load(const ws& p, std::string& why) {
        Clear(); path = p; std::string b; if (!Read(b, why)) return false;
        Parse(b); return true;
    }
    // The game (or an editor) may have written the file since it was loaded: take the new contents and put the changes on top.
    // Returns the names of changes that no longer have a line.
    std::string Refresh(std::string& why) {
        std::string b, lost; if (!Read(b, why) || b == m_raw) return lost;
        std::vector<Entry> old = entries; Parse(b);
        for (auto& o : old) if (o.Changed()) { if (Entry* e = Find(o.name)) e->value = o.value; else lost += (lost.empty() ? "" : ", ") + o.name; }
        return lost;
    }
    // Writes the changes: backup (config_mp.cfg.bak = the file before this save), temp file, then an atomic replace.
    bool Save(int& saved, std::string& why) {
        saved = 0; why.clear();
        std::string lost = Refresh(why); if (!why.empty()) return false;
        if (!lost.empty()) { why = "no longer in this config: " + lost; return false; }
        int n = Changed(); if (!n) { why = "nothing changed"; return false; }
        ws bak = path + L".bak", tmp = path + L".tmp"; std::string out = Text();
        if ((!FileExists(bak) || FileTime64(bak) < FileTime64(path)) && !CopyFileW(path.c_str(), bak.c_str(), FALSE)) { why = Fmt("could not make the backup (error %lu)", GetLastError()); return false; }
        if (!WriteWhole(tmp, out.data(), out.size())) { why = Fmt("could not write next to the config (error %lu)", GetLastError()); DeleteFileW(tmp.c_str()); return false; }
        if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DWORD e = GetLastError(); DeleteFileW(tmp.c_str());
            why = Fmt("could not replace the config (error %lu%s)", e, e == ERROR_ACCESS_DENIED ? ": is the file read-only?" : ""); return false;
        }
        Parse(out); saved = n; return true;
    }

private:
    std::vector<std::string> m_lines;   // with their own line ends
    std::string m_raw; bool m_loaded = false;

    bool Read(std::string& b, std::string& why) const {
        if (!FileExists(path)) { why = "the config is gone"; return false; }
        b = ReadWholeFile(path); if (b.empty() || b.size() != FileSize64(path)) { why = "could not read the config"; return false; }
        return true;
    }
    // set|seta name "value"   (also: name value without quotes, and a // comment behind it). Anything else is not a setting.
    static bool ParseLine(const std::string& l, Entry& e) {
        size_t end = l.size(); while (end && (l[end - 1] == '\n' || l[end - 1] == '\r')) end--;
        auto blank = [&](size_t p) { return p < end && (l[p] == ' ' || l[p] == '\t'); };
        auto skip = [&](size_t p) { while (blank(p)) p++; return p; };
        auto word = [&](size_t p) { while (p < end && !blank(p)) p++; return p; };
        size_t a = skip(0), b = word(a); std::string cmd = LowerA(l.substr(a, b - a));
        if (cmd != "seta" && cmd != "set") return false;
        e.archive = cmd == "seta";
        a = skip(b); b = word(a); e.name = l.substr(a, b - a);
        if (e.name.empty() || e.name.find_first_of("\"/;") != std::string::npos) return false;
        a = skip(b); if (a >= end) return false;
        e.pos = a; e.value.clear();
        if (l[a] == '"') {
            for (b = a + 1; b < end && l[b] != '"'; b++) { if (l[b] == '\\' && b + 1 < end && l[b + 1] == '"') b++; e.value += l[b]; }
            if (b >= end) return false;   // no closing quote
            b++;
        } else {
            b = word(a); e.value = l.substr(a, b - a);
            if (e.value.find_first_of("\"/;") != std::string::npos) return false;
        }
        e.len = b - a; e.saved = e.value;
        a = skip(b); return a >= end || l.compare(a, 2, "//") == 0;
    }
};

// ------------------------------------------------------------------ what the monitors offer
static void DisplayModes(std::vector<std::string>& modes, std::vector<std::string>& rates) {
    std::vector<std::pair<DWORD, DWORD>> m; std::vector<DWORD> r;
    DISPLAY_DEVICEW dd = {}; dd.cb = sizeof dd;
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); i++, dd.cb = sizeof dd) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        DEVMODEW dm = {}; dm.dmSize = sizeof dm;
        for (DWORD j = 0; EnumDisplaySettingsW(dd.DeviceName, j, &dm); j++) {
            if (dm.dmPelsWidth < 640 || dm.dmPelsHeight < 480) continue;
            m.push_back({dm.dmPelsWidth, dm.dmPelsHeight}); if (dm.dmDisplayFrequency > 1) r.push_back(dm.dmDisplayFrequency);
        }
    }
    std::sort(m.rbegin(), m.rend()); m.erase(std::unique(m.begin(), m.end()), m.end());
    std::sort(r.rbegin(), r.rend()); r.erase(std::unique(r.begin(), r.end()), r.end());
    modes.clear(); rates.clear();
    for (auto& x : m) modes.push_back(Fmt("%lux%lu", x.first, x.second));
    for (auto x : r) rates.push_back(Fmt("%lu Hz", x));
}

// The game or a dedicated server that this prelauncher did not start itself (it rewrites the config when it exits). Not looked at
// when the state folder is a test one (COD2ONLINE_HOME): a game on this PC then uses another config.
static bool GameProcessRunning() {
    if (!EnvVar(L"COD2ONLINE_HOME").empty()) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e = {}; e.dwSize = sizeof e; bool hit = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !hit; ok = Process32NextW(snap, &e)) { ws n = Lower(e.szExeFile); hit = n == L"cod2mp_s.exe" || n == L"cod2mp_s_retail.exe"; }
    CloseHandle(snap); return hit;
}
}  // namespace gamesettings
