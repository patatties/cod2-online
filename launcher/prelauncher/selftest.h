// CoD2 Online prelauncher: --selftest (background test, no window). Driven by tests\run_background_test.ps1 -Mode prelauncher.
//   CoD2Online-Prelauncher.exe --selftest --out <file> [--game-exe <exe>]
// Env (all optional, tests only): COD2ONLINE_HOME (state dir), COD2O_LOCAL_ROOT, COD2O_PRELAUNCHER_FEED (fake release list),
// COD2O_TEST_WEBHOOK (fake Discord on 127.0.0.1), COD2O_TEST_UDP (fake CoD2 server + master on 127.0.0.1:port).
// Writes "PASS name" / "FAIL name: why" lines and "RESULT PASS|FAIL"; exit code 0 = all passed.
#pragma once
#include "common.h"
#include "feed.h"
#include "sessions.h"
#include "servers.h"
#include "gamesettings.h"

static int SelfTest(const ws& outFile, const ws& gameExe) {
    std::string out; int fails = 0;
    // wWinMain parsed TWOFLY_COD2_SETTINGS before this; the self-test checks the TwoFly rules itself (with and without
    // overrides), so start from no overrides whatever the environment of this run is.
    g_twofly = twofly::Parsed();
    auto check = [&](const char* name, bool ok, const std::string& why = std::string()) {
        out += ok ? Fmt("PASS %s\r\n", name) : Fmt("FAIL %s: %s\r\n", name, why.c_str()); if (!ok) fails++;
        WriteWhole(outFile, out.data(), out.size());   // keep partial results if a later step crashes
    };
    // privacy filter
    std::string prof = A(EnvVar(L"USERPROFILE"));
    std::string in = "path " + prof + "\\Documents\\x\r\nseta rcon_password \"geheim\"\r\nCD Key is ABCD\r\nset g_password x\r\nnormal line\r\n";
    std::string r = Redact(in);
    check("redact profile path", r.find(prof) == std::string::npos && r.find("%USERPROFILE%\\Documents") != std::string::npos, r);
    check("redact secrets", r.find("geheim") == std::string::npos && r.find("ABCD") == std::string::npos && r.find("g_password x") == std::string::npos, r);
    check("redact keeps normal lines", r.find("normal line") != std::string::npos, r);
    // info response parsing
    const char pkt[] = "\xff\xff\xff\xffinfoResponse\n\\hostname\\^1Test ^7Server\\mapname\\mp_toujane\\clients\\3\\sv_maxclients\\16\\gametype\\tdm\\pswrd\\1\\protocol\\118";
    ServerInfo si; bool ok = ParseInfoResponse(pkt, (int)sizeof pkt - 1, si);
    check("parse infoResponse", ok && StripColors(si.name) == "Test Server" && si.map == "mp_toujane" && si.players == 3 && si.maxPlayers == 16 && si.password && si.protocol == 118,
          si.name + "|" + si.map);
    check("info key vs value", InfoValue("\\a\\hostname\\hostname\\x", "hostname") == "x", InfoValue("\\a\\hostname\\hostname\\x", "hostname"));
    check("normalize address", NormalizeAddr("127.0.0.1") == "127.0.0.1:28960" && NormalizeAddr("127.0.0.1:1234") == "127.0.0.1:1234", NormalizeAddr("127.0.0.1"));
    // favorites round trip
    std::vector<Favorite> f0 = LoadFavorites(); SaveFavorites({{"1.2.3.4:28960", "Een server"}, {"5.6.7.8:28961", ""}});
    auto f1 = LoadFavorites(); check("favorites round trip", f1.size() == 2 && f1[0].name == "Een server" && f1[1].addr == "5.6.7.8:28961");
    SaveFavorites(f0);
    // recent servers round trip (newest first, no duplicates); the old file is put back
    {
        bool had = FileExists(RecentPath()); std::string old = ReadWholeFile(RecentPath(), 1 << 20);
        DeleteFileW(RecentPath().c_str());
        AddRecent("1.2.3.4:28960", "^1Old"); AddRecent("5.6.7.8:28960", "New"); AddRecent("1.2.3.4:28960", "");
        auto rc = LoadRecent();
        check("recent servers", rc.size() == 2 && rc[0].addr == "1.2.3.4:28960" && rc[0].name == "Old" && rc[1].addr == "5.6.7.8:28960",
              Fmt("%zu entries", rc.size()));
        if (had) WriteWhole(RecentPath(), old.data(), old.size()); else DeleteFileW(RecentPath().c_str());
    }
    // CD key: format, DPAPI round trip, the game's answer, a fake registry key, scrubbed from uploads (made-up keys; the real files are put back)
    {
        using cdkeystore::Verdict; using cdkeystore::Registry; using cdkeystore::Key; using cdkeystore::Source;
        check("cd key format", cdkey::Clean("abcd-1234 efgh-5678-ijkl") == "ABCD1234EFGH5678IJKL" && cdkey::Valid("ABCD1234EFGH5678IJKL") &&
              !cdkey::Valid("ABCD1234") && cdkey::Dashed("ABCD1234EFGH5678IJKL") == "ABCD-1234-EFGH-5678-IJKL");
        bool had = FileExists(cdkey::KeyFile()); std::string old = ReadWholeFile(cdkey::KeyFile(), 4096);
        const ws vf = cdkeystore::verdictFile(g_home); bool hadV = FileExists(vf); std::string oldV = ReadWholeFile(vf, 4096);
        bool sv = cdkey::Save("ABCD1234EFGH5678IJKL"); std::string raw = ReadWholeFile(cdkey::KeyFile(), 4096);
        check("cd key stored encrypted", sv && cdkey::Load() == "ABCD1234EFGH5678IJKL" && raw.find("ABCD") == std::string::npos);
        std::string red = Redact("seta x \"abcd-1234-efgh-5678-ijkl\"\r\nkey ABCD1234EFGH5678IJKL here\r\n");
        check("cd key scrubbed from uploads", red.find("ABCD") == std::string::npos && red.find("abcd") == std::string::npos && red.find("[CD key]") != std::string::npos, red);
        {   // the files of a session as they would be sent, and the preview of them
            SessionInfo s; s.dir = g_home + L"\\key-selftest"; MkDirs(s.dir);
            const std::string line = "x ABCD1234EFGH5678IJKL y abcd-1234-efgh-5678-ijkl z\r\n";
            for (auto f : {L"\\cod2online.log", L"\\launcher.log", L"\\console_mp.log", L"\\config_mp.cfg", L"\\system.txt"}) WriteWhole(s.dir + f, line.data(), line.size());
            std::string all = FeedbackPreview(&s, "", "x", "", ""); size_t n = 0; for (auto& f : SessionFiles(s)) { all += f.data; n++; }
            check("cd key not in the upload or its preview", n >= 5 && LowerA(all).find("efgh") == std::string::npos && all.find("[CD key]") != std::string::npos, Fmt("%zu files", n));
            RemoveTree(s.dir);
        }
        // what the game said about it: kept with the key, gone with another key
        auto stamp = [&] { return cdkeystore::load(g_home).stamp; };
        bool v0 = cdkeystore::verdict(g_home) == Verdict::Unknown; cdkeystore::setVerdict(g_home, stamp(), Verdict::Refused);
        bool v1 = cdkey::Refused(); cdkeystore::setVerdict(g_home, stamp(), Verdict::Accepted); bool v2 = cdkeystore::verdict(g_home) == Verdict::Accepted;
        cdkeystore::setVerdict(g_home, stamp(), Verdict::Refused); std::string vt = ReadWholeFile(vf, 4096); cdkey::Save("ABCD1234EFGH5678IJKM");
        check("cd key: the game's answer belongs to one key", v0 && v1 && v2 && vt.find("ABCD") == std::string::npos && cdkeystore::verdict(g_home) == Verdict::Unknown);
        cdkey::Save("ABCD1234EFGH5678IJKL");
        // the rules, every case. The answers are made up here: only the game checks a key.
        {
            struct { Key saved, registry; Source use; bool save; Verdict verdict; } st[] = {
                {Key::None, Key::None, Source::None, false, Verdict::Unknown},        {Key::None, Key::Refused, Source::None, false, Verdict::Unknown},
                {Key::None, Key::Accepted, Source::Registry, true, Verdict::Unknown}, {Key::Refused, Key::None, Source::None, false, Verdict::Refused},
                {Key::Refused, Key::Refused, Source::None, false, Verdict::Refused},  {Key::Refused, Key::Accepted, Source::Registry, true, Verdict::Unknown},
                {Key::Accepted, Key::None, Source::Saved, false, Verdict::Accepted},  {Key::Accepted, Key::Refused, Source::Saved, false, Verdict::Accepted},
                {Key::Accepted, Key::Accepted, Source::Saved, false, Verdict::Accepted}};
            std::string wrong; int i = 0;
            for (auto& c : st) { auto d = cdkeystore::decideStart(c.saved, c.registry); i++; if (d.use != c.use || d.save != c.save || d.saved != c.verdict) wrong += Fmt("start %d ", i); }
            struct { Verdict saved; Registry registry; bool put; } ho[] = {
                {Verdict::Unknown, Registry::Empty, true},   {Verdict::Unknown, Registry::Same, false},  {Verdict::Unknown, Registry::Other, false},
                {Verdict::Refused, Registry::Empty, false},  {Verdict::Refused, Registry::Same, false},  {Verdict::Refused, Registry::Other, false},
                {Verdict::Accepted, Registry::Empty, true},  {Verdict::Accepted, Registry::Same, false}, {Verdict::Accepted, Registry::Other, true}};
            i = 0; for (auto& c : ho) { i++; if (cdkeystore::handOver(c.saved, c.registry) != c.put) wrong += Fmt("registry %d ", i); }
            check("cd key rules", wrong.empty() && cdkeystore::needRegistry(Key::None) && cdkeystore::needRegistry(Key::Refused) && !cdkeystore::needRegistry(Key::Accepted), wrong);
            check("cd key: Steam mode is recognised", cdkey::SteamStart({}, true) && !cdkey::SteamStart({}, false) && cdkey::SteamStart({L"--steam"}, false) && !cdkey::SteamStart({L"--lan"}, true) &&
                  !cdkey::SteamStart({L"--steam", L"--lan"}, true) && cdkey::SteamStart({L"--lan", L"+set", L"x", L"--steam"}, false));
        }
        // the registry, a fake one: put there when it is empty, never over a key that may be a good one
        const ws oldReg = EnvVar(L"COD2O_TEST_ACTIVISION_REG"), treg = L"Software\\CoD2OnlineSelftest\\Call of Duty 2"; SetEnvironmentVariableW(L"COD2O_TEST_ACTIVISION_REG", treg.c_str());
        auto inReg = [&] { wchar_t b[64] = {}; DWORD sz = sizeof b; return RegGetValueW(HKEY_CURRENT_USER, treg.c_str(), L"codkey", RRF_RT_REG_SZ, nullptr, b, &sz) == ERROR_SUCCESS ? A(b) : std::string(); };
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\CoD2OnlineSelftest");
        const std::string mine = "ABCD1234EFGH5678IJKL", game = "ZZZZ1234EFGH5678IJKL"; std::string wrong;
        auto put = [&](Verdict v, const std::string& before, const std::string& after, const char* what) {
            cdkey::Save(mine); cdkeystore::setVerdict(g_home, stamp(), v);
            RegDeleteTreeW(HKEY_CURRENT_USER, treg.c_str()); if (!before.empty()) cdkey::GiveToGame(before);
            cdkey::PutInRegistry(); if (inReg() != after) wrong += std::string(what) + "; ";
        };
        put(Verdict::Unknown, "", mine, "empty registry"); put(Verdict::Unknown, game, game, "another key there"); put(Verdict::Refused, "", "", "refused key, empty registry");
        put(Verdict::Refused, game, game, "refused key, another key there"); put(Verdict::Accepted, game, mine, "accepted key, another key there");
        check("cd key in the registry for an older mod, never over a key the game may have accepted", wrong.empty(), wrong);
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\CoD2OnlineSelftest"); SetEnvironmentVariableW(L"COD2O_TEST_ACTIVISION_REG", nullptr);
        check("cd key: a test folder never touches the real registry key", EnvVar(L"COD2ONLINE_HOME").empty() || cdkey::Places().empty());
        SetEnvironmentVariableW(L"COD2O_TEST_ACTIVISION_REG", oldReg.empty() ? nullptr : oldReg.c_str());
        cdkey::Save(""); check("cd key removed", cdkey::Load().empty() && !FileExists(cdkey::KeyFile()) && !FileExists(vf));
        if (had) WriteWhole(cdkey::KeyFile(), old.data(), old.size());
        if (hadV) WriteWhole(vf, oldV.data(), oldV.size());
    }
    // server names: UTF-8, Cyrillic 1251, Latin 1252, colour codes and control chars
    check("display name utf-8", DisplayName("^2Caf\xc3\xa9") == L"Café");
    check("display name 1251", DisplayName("\xd1\xe5\xf0\xe2\xe5\xf0") == L"Сервер");
    check("display name 1252", DisplayName("Caf\xe9\x01x") == L"Café x");
    // feedback preview tells what is sent and that the CD key is not
    {
        std::string pv = FeedbackPreview(nullptr, "tester", "hello", "0.2.2", "0.1.10");
        check("feedback preview", pv.find("hello") != std::string::npos && pv.find("No log files") != std::string::npos, pv);
        SessionInfo fake; fake.dir = g_home + L"\\no-such-session";
        std::string pv2 = FeedbackPreview(&fake, "", "x", "", "");
        check("feedback preview with logs", pv2.find("CD key is never sent") != std::string::npos, pv2);
    }
    // exclusive fullscreen: every client start carries '+set r_fullscreen 1' (r_fullscreen is an ARCHIVE dvar, a config may hold 0);
    // the removed 'Borderless fullscreen' option leaves no stored keys behind
    {
        std::vector<ws> a = {L"+connect", L"127.0.0.1:28960"};
        AppendFullscreenArgs(a);
        check("client start forces exclusive fullscreen", a.size() == 5 && a[2] == L"+set" && a[3] == L"r_fullscreen" && a[4] == L"1", A(a.empty() ? ws() : a.back()));
        bool hadIni = FileExists(g_ini); std::string old = hadIni ? ReadWholeFile(g_ini, 1 << 20) : std::string();
        IniSet(L"borderless", L"1"); IniSet(L"borderless_applied", L"1"); IniSet(L"debug", L"1");
        CleanupLegacyIni();
        check("old borderless ini keys removed", IniGet(L"borderless", L"").empty() && IniGet(L"borderless_applied", L"").empty() && IniGet(L"debug", L"") == L"1",
              A(IniGet(L"borderless", L"")) + "/" + A(IniGet(L"borderless_applied", L"")));
        if (hadIni) WriteWhole(g_ini, old.data(), old.size()); else DeleteFileW(g_ini.c_str());
    }
    // TwoFly settings (env TWOFLY_COD2_SETTINGS, twoflysettings.h): strict dvar=value parsing, allow-list only, last wins
    {
        twofly::Parsed p = twofly::Parse("r_fullscreen=0 com_maxfps=0");
        check("twofly settings: valid pairs", p.active.size() == 2 && p.ignored.empty() && p.active[0].name == "r_fullscreen" && p.active[0].value == "0" &&
              p.active[1].name == "com_maxfps" && p.active[1].value == "0" && twofly::Describe(p.active) == "r_fullscreen=0 com_maxfps=0",
              twofly::Describe(p.active) + Fmt(" active=%zu ignored=%zu", p.active.size(), p.ignored.size()));
        p = twofly::Parse("r_fullscreen=0 r_fullscreen=1");
        check("twofly settings: the last pair wins", p.active.size() == 1 && p.active[0].value == "1" && p.ignored.empty(), twofly::Describe(p.active));
        p = twofly::Parse(" r_gamma=2\tbogus=1  r_fullscreen=0 ");
        check("twofly settings: unknown names are ignored", p.active.size() == 1 && p.active[0].name == "r_fullscreen" && p.ignored.size() == 2 &&
              p.ignored[0] == "unknown setting: r_gamma=2" && p.ignored[1] == "unknown setting: bogus=1", twofly::Describe(p.active) + Fmt(" ignored=%zu", p.ignored.size()));
        p = twofly::Parse("r_fullscreen com_maxfps=0;+quit r_fullscreen=0=1 =5 R_FULLSCREEN=0 r_fullscreen=\"0\" com_maxfps=abc! r_fullscreen=0");
        check("twofly settings: malformed pairs are ignored, never a command line", p.active.size() == 1 && p.active[0].name == "r_fullscreen" && p.active[0].value == "0" && p.ignored.size() == 7 &&
              p.ignored[0] == "malformed pair: r_fullscreen" && p.ignored[1] == "malformed pair: com_maxfps=0;+quit" && p.ignored[2] == "malformed pair: r_fullscreen=0=1" &&
              p.ignored[3] == "malformed pair: =5" && p.ignored[4] == "unknown setting: R_FULLSCREEN=0" && p.ignored[5] == "malformed pair: r_fullscreen=\"0\"" &&
              p.ignored[6] == "malformed pair: com_maxfps=abc!", twofly::Describe(p.active) + Fmt(" ignored=%zu", p.ignored.size()));
        p = twofly::Parse("");
        check("twofly settings: empty env is nothing", p.active.empty() && p.ignored.empty());
        const char* mac = "r_fullscreen=0 com_maxfps=0 r_swapInterval=1 r_aaSamples=4 r_textureMode=anisotropic r_anisotropy=16 r_picmip_manual=1 r_picmip=0 r_picmip_bump=0 r_picmip_spec=0";
        p = twofly::Parse(mac);
        check("twofly settings: vsync and the picture settings for a Mac are accepted, names as the game spells them", p.active.size() == 10 && p.ignored.empty() && twofly::Describe(p.active) == mac,
              twofly::Describe(p.active) + Fmt(" active=%zu ignored=%zu", p.active.size(), p.ignored.size()));
        p = twofly::Parse("r_swapinterval=1 R_AASAMPLES=4 r_aaAlpha=1 sv_cheats=1 rcon_password=x fs_game=y");
        check("twofly settings: other spellings and every other dvar are refused", p.active.empty() && p.ignored.size() == 6 && p.ignored[0] == "unknown setting: r_swapinterval=1" &&
              p.ignored[3] == "unknown setting: sv_cheats=1" && p.ignored[5] == "unknown setting: fs_game=y", Fmt("active=%zu ignored=%zu", p.active.size(), p.ignored.size()));
    }
    // TwoFly settings for this start: the prelauncher stops forcing r_fullscreen 1, the SETTINGS rows are read-only with
    // TwoFly's hint and refuse a new value; without the variable everything is as before
    {
        twofly::Parsed saved = g_twofly;
        g_twofly = twofly::Parsed();
        std::vector<ws> plain = {L"+connect", L"127.0.0.1:28960"}; AppendFullscreenArgs(plain);
        check("twofly settings: without the variable the rows are as before", gamesettings::TypeOf("com_maxfps", "85") == gamesettings::Type::Int &&
              gamesettings::TypeOf("r_fullscreen", "1") == gamesettings::Type::ReadOnly && gamesettings::Hint("com_maxfps") == "Frame rate limit, 0 = no limit" &&
              gamesettings::Hint("r_fullscreen") == "Always fullscreen (set by the prelauncher)", gamesettings::Hint("com_maxfps"));
        g_twofly = twofly::Parse("r_fullscreen=0 com_maxfps=0");
        std::vector<ws> tf = {L"+connect", L"127.0.0.1:28960"}; AppendFullscreenArgs(tf);
        check("twofly settings: no forced r_fullscreen 1 when TwoFly sets r_fullscreen", plain.size() == 5 && plain[2] == L"+set" && plain[3] == L"r_fullscreen" && plain[4] == L"1" &&
              tf.size() == 2 && tf[0] == L"+connect" && tf[1] == L"127.0.0.1:28960", A(tf.empty() ? ws() : tf.back()));
        AppendTwoFlyArgs(tf);
        check("twofly settings: client starts carry TwoFly's settings after their other arguments", tf.size() == 8 && tf[0] == L"+connect" && tf[1] == L"127.0.0.1:28960" &&
              tf[2] == L"+set" && tf[3] == L"r_fullscreen" && tf[4] == L"0" && tf[5] == L"+set" && tf[6] == L"com_maxfps" && tf[7] == L"0",
              tf.size() == 8 ? A(tf.back()) : Fmt("%zu args", tf.size()));
        AppendTwoFlyArgs(tf);   // a second call must not add another copy
        check("twofly settings: settings appended exactly once (a second append adds nothing)", tf.size() == 8 && tf[7] == L"0", Fmt("%zu args", tf.size()));
        {
            const std::vector<twofly::Setting> act = {{"r_fullscreen", "0"}, {"com_maxfps", "0"}};
            std::vector<twofly::Setting> other = {{"r_fullscreen", "1"}, {"com_maxfps", "0"}};
            check("twofly settings: settings already at the end of the arguments are recognised",
                  twofly::ArgsEndWithSettings(L"+connect 1.2.3.4:28960 +set r_fullscreen 0 +set com_maxfps 0", act) &&
                  twofly::ArgsEndWithSettings(L"+set r_fullscreen 0 +set com_maxfps 0", act) &&
                  !twofly::ArgsEndWithSettings(L"+connect 1.2.3.4:28960 +set r_fullscreen 0", act) &&
                  !twofly::ArgsEndWithSettings(L"+set r_fullscreen 0 +set com_maxfps 0 extra", act) &&
                  !twofly::ArgsEndWithSettings(L"x+set r_fullscreen 0 +set com_maxfps 0", act) &&
                  !twofly::ArgsEndWithSettings(L"+set r_fullscreen 0 +set com_maxfps 0", other) &&
                  !twofly::ArgsEndWithSettings(L"", act),
                  "tail cases");
        }
        check("twofly settings: SETTINGS rows are read-only with TwoFly's hint",
              gamesettings::Hint("r_fullscreen") == "Borderless fullscreen (set by TwoFly on this Mac)" && gamesettings::Hint("com_maxfps") == "No frame-rate limit (set by TwoFly on this Mac)" &&
              gamesettings::TypeOf("r_fullscreen", "0") == gamesettings::Type::ReadOnly && gamesettings::TypeOf("com_maxfps", "85") == gamesettings::Type::ReadOnly &&
              gamesettings::Hint("sensitivity") == "Mouse speed" && gamesettings::TypeOf("sensitivity", "5") == gamesettings::Type::Float,
              gamesettings::Hint("r_fullscreen") + " | " + gamesettings::Hint("com_maxfps"));
        {
            twofly::Parsed two = g_twofly; g_twofly = twofly::Parse("r_swapInterval=1 r_aaSamples=4");
            gamesettings::Config m; std::string no; m.Parse("seta r_swapInterval \"1\"\r\nseta r_aaSamples \"4\"\r\nseta r_anisotropy \"8\"\r\n");
            bool v = m.SetValue("r_swapInterval", "0", no), a = m.SetValue("r_aaSamples", "2", no), free = m.SetValue("r_anisotropy", "16", no);
            check("twofly settings: vsync from TwoFly is read-only and says why, other video rows can still be changed", !v && !a && free && m.Changed() == 1 &&
                  gamesettings::Hint("r_swapInterval") == "Vsync on, no tearing (set by TwoFly on this Mac)" && gamesettings::Hint("r_aaSamples") == "Set by TwoFly (r_aaSamples 4)" &&
                  gamesettings::TypeOf("r_swapInterval", "0") == gamesettings::Type::ReadOnly, gamesettings::Hint("r_swapInterval") + " | " + gamesettings::Hint("r_aaSamples"));
            g_twofly = two;
        }
        gamesettings::Config c; c.Parse("seta com_maxfps \"85\"\r\nseta r_fullscreen \"1\"\r\nseta sensitivity \"5\"\r\n"); std::string why;
        bool ok1 = c.SetValue("com_maxfps", "120", why); std::string why1 = why;
        bool ok2 = c.SetValue("r_fullscreen", "0", why); std::string why2 = why;
        bool ok3 = c.SetValue("sensitivity", "3", why);
        check("twofly settings: an overridden row refuses a new value, others still work", !ok1 && !ok2 && ok3 && c.Changed() == 1 && c.Find("sensitivity")->value == "3" &&
              why1 == "no frame-rate limit (set by twofly on this mac)" && why2 == "borderless fullscreen (set by twofly on this mac)", why1 + " | " + why2);
        g_twofly = saved;
    }
    // game settings (SETTINGS tab): parse, change, check and save a config_mp.cfg like the game writes it
    {
        const std::string cfg = "// generated by Call of Duty, do not modify\r\nunbindall\r\nbind TAB \"+scores\"\r\nbind F \"say \\\"seta com_maxfps\\\"\"\r\n\r\n"
            "seta com_maxfps \"85\"\r\nseta r_swapInterval \"1\"\r\nset r_gpuSync \"adaptive\"\r\nseta name \"^1Te st \\\"x\\\" \xe9\"\r\nseta cg_hudChatPosition \"5 150\"\n"
            "seta g_banIPs \"\"\r\nseta r_mode \"1470x956\"\r\nseta sensitivity \"5\"\r\n  seta  ui_netSource   1  // note\r\nseta broken \"no end\r\nseta cg_drawFPS \"Off\"";
        auto with = [&](std::string s, const char* a, const char* b) { size_t p = s.find(a); return p == std::string::npos ? "?" : s.replace(p, strlen(a), b); };
        auto diff = [&](const std::string& got) { return Fmt("%zu bytes: ", got.size()) + got; };
        gamesettings::Config c; std::string why; c.Parse(cfg);
        check("settings: unchanged file is byte-identical", c.Text() == cfg, diff(c.Text()));
        check("settings: only setting lines are settings", c.entries.size() == 10 && c.Find("COM_MAXFPS") && !c.Find("broken") && !c.Find("TAB"), Fmt("%zu", c.entries.size()));
        check("settings: values parsed", c.Find("name") && c.Find("name")->value == "^1Te st \"x\" \xe9" && c.Find("cg_hudChatPosition")->value == "5 150" && c.Find("g_banIPs")->value.empty() &&
              c.Find("ui_netSource")->value == "1" && c.Find("com_maxfps")->archive && !c.Find("r_gpuSync")->archive);
        bool s1 = c.SetValue("com_maxfps", "120", why);
        check("settings: one change touches one value", s1 && c.Changed() == 1 && c.Text() == with(cfg, "maxfps \"85\"", "maxfps \"120\""), why + diff(c.Text()));
        c.SetValue("com_maxfps", "85", why);
        check("settings: back to the old value is no change", c.Changed() == 0 && c.Text() == cfg);
        c.SetValue("r_gpuSync", "OFF", why);
        check("settings: set stays set, choice spelled like the game", c.Text() == with(cfg, "set r_gpuSync \"adaptive\"", "set r_gpuSync \"off\""), diff(c.Text()));
        c.Parse(cfg); bool s2 = c.SetValue("cg_hudChatPosition", "^2a \"b\" c", why); gamesettings::Config c2; c2.Parse(c.Text());
        check("settings: spaces, quotes and colours survive", s2 && c.Text() == with(cfg, "\"5 150\"\n", "\"^2a \\\"b\\\" c\"\n") && c2.Find("cg_hudChatPosition")->value == "^2a \"b\" c", why + diff(c.Text()));
        c.Parse(cfg); c.SetValue("ui_netSource", "2", why);
        check("settings: unknown setting, text around it kept", c.Text() == with(cfg, "ui_netSource   1  // note", "ui_netSource   \"2\"  // note"), diff(c.Text()));
        c.Parse(cfg); std::string bad;
        const char* const refused[][2] = {{"cg_hudChatPosition", "a\nseta x 1"}, {"cg_hudChatPosition", "a\\"}, {"cg_hudChatPosition", "\";quit"}, {"com_maxfps", "abc"}, {"com_maxfps", "1001"}, {"com_maxfps", "-1"},
            {"com_maxfps", "60.5"}, {"com_maxfps", ""}, {"r_swapInterval", "2"}, {"r_mode", "big"}, {"r_mode", "1920x1080x"}, {"sensitivity", "0"}, {"sensitivity", "nan"}, {"cg_drawFPS", "1"}, {"r_gpuSync", "x"}, {"name", ""}, {"nope", "1"}};
        for (auto& r : refused) { why.clear(); if (c.SetValue(r[0], r[1], why) || why.empty()) bad += std::string(r[0]) + "=" + r[1] + " "; }
        check("settings: wrong values refused with a reason", bad.empty() && c.Changed() == 0 && c.Text() == cfg, bad);
        const char* const fine[][2] = {{"com_maxfps", "0"}, {"com_maxfps", " 250 "}, {"r_mode", "3440x1440"}, {"sensitivity", "2,5"}, {"sensitivity", ".75"}, {"cg_drawFPS", "simple"}, {"name", "^1Peter 2"}};
        for (auto& r : fine) { why.clear(); if (!c.SetValue(r[0], r[1], why)) bad += std::string(r[0]) + "=" + r[1] + ": " + why + " "; }
        check("settings: good values accepted", bad.empty() && c.Find("com_maxfps")->value == "250" && c.Find("sensitivity")->value == ".75" && c.Find("cg_drawFPS")->value == "Simple", bad);
        // vsync: one row, a plain off / on choice for the game's own r_swapInterval
        const gamesettings::Known* vs = gamesettings::FindKnown("r_swapInterval"); auto vc = vs ? gamesettings::Choices(*vs) : std::vector<std::pair<std::string, std::string>>();
        int vsRows = 0; for (auto& k : gamesettings::kKnown) if (LowerA(k.hint).find("vsync") != std::string::npos) vsRows++;
        check("settings: vsync is one off / on choice", vs && vs->type == gamesettings::Type::Choice && vs->group == gamesettings::kVideo && vsRows == 1 && vc.size() == 2 &&
              vc[0] == std::make_pair(std::string("0"), std::string("off")) && vc[1] == std::make_pair(std::string("1"), std::string("on")), Fmt("%d rows, %zu choices", vsRows, vc.size()));
        c.Parse(cfg); bad.clear();
        for (const char* v : {"0", "1", " 0 "}) { why.clear(); if (!c.SetValue("R_SWAPINTERVAL", v, why)) bad += std::string(v) + ": " + why + " "; }
        check("settings: vsync takes 0 and 1", bad.empty() && c.Text() == with(cfg, "r_swapInterval \"1\"", "r_swapInterval \"0\""), bad + diff(c.Text()));
        c.Parse(cfg);
        for (const char* v : {"2", "x", "", "on"}) { why.clear(); if (c.SetValue("r_swapInterval", v, why) || why != "must be one of: 0, 1") bad += std::string(v) + ": " + why + " "; }
        check("settings: vsync refuses anything else with a reason", bad.empty() && c.Changed() == 0 && c.Text() == cfg, bad);
        c.Parse("seta com_maxfps \"60\"\r\nseta com_maxfps \"85\"\r\n"); c.SetValue("com_maxfps", "90", why);
        check("settings: the last of a double setting counts", c.entries.size() == 1 && c.Text() == "seta com_maxfps \"60\"\r\nseta com_maxfps \"90\"\r\n", c.Text());
        // files: backup, atomic save, and a file that the game rewrote in the meantime
        ws dir = g_home + L"\\settings-selftest", f = dir + L"\\config_mp.cfg", bak = f + L".bak"; MkDirs(dir); DeleteFileW(bak.c_str()); WriteWhole(f, cfg.data(), cfg.size());
        int n = 0; bool ld = c.Load(f, why); c.SetValue("com_maxfps", "120", why); bool sv = c.Save(n, why); std::string first = with(cfg, "\"85\"", "\"120\"");
        check("settings: saved with a backup of the old file", ld && sv && n == 1 && c.Changed() == 0 && ReadWholeFile(f) == first && ReadWholeFile(bak) == cfg && !FileExists(f + L".tmp"), why);
        check("settings: nothing changed, nothing written", !c.Save(n, why) && n == 0 && ReadWholeFile(f) == first && ReadWholeFile(bak) == cfg, why);
        Sleep(30); c.SetValue("sensitivity", "3", why); std::string game = with(first, "\"5 150\"", "\"6 160\""); WriteWhole(f, game.data(), game.size());
        sv = c.Save(n, why);
        check("settings: what the game wrote in between is kept", sv && n == 1 && ReadWholeFile(f) == with(game, "sensitivity \"5\"", "sensitivity \"3\"") && ReadWholeFile(bak) == game, why + ReadWholeFile(f));
        const std::string von = cfg, voff = with(cfg, "r_swapInterval \"1\"", "r_swapInterval \"0\"");
        for (auto& flip : {std::make_pair(von, voff), std::make_pair(voff, von)}) {   // on -> off, off -> on
            const bool on = flip.second == von; DeleteFileW(bak.c_str()); WriteWhole(f, flip.first.data(), flip.first.size());
            ld = c.Load(f, why) && c.SetValue("r_swapInterval", on ? "1" : "0", why); sv = ld && c.Save(n, why);
            check(on ? "settings: vsync off -> on saved, only that value changed" : "settings: vsync on -> off saved, only that value changed",
                  sv && n == 1 && ReadWholeFile(f) == flip.second && ReadWholeFile(bak) == flip.first, why + diff(ReadWholeFile(f)));
        }
        DeleteFileW(f.c_str()); c.SetValue("sensitivity", "4", why);
        check("settings: a config that is gone is not written", !c.Save(n, why) && !FileExists(f) && !why.empty(), why);
        DeleteFileW(bak.c_str()); RemoveDirectoryW(dir.c_str());
        std::string tbl; for (auto& k : gamesettings::kKnown) if (strlen(k.hint) > 52 || (k.type == gamesettings::Type::Choice) != (*k.choices != 0)) tbl += std::string(k.name) + " ";
        check("settings: table of known settings", tbl.empty(), tbl);
    }
    // ZIP LOGS uses Windows' own tar.exe
    {
        ws tmp = EnvVar(L"TEMP") + L"\\cod2o-ziptest"; CreateDirectoryW(tmp.c_str(), nullptr);
        ws f = tmp + L"\\a.txt"; WriteWhole(f, "zip me", 6); ws zip = EnvVar(L"TEMP") + L"\\cod2o-ziptest.zip";
        std::string err = ZipFolder(tmp, zip);
        if (err.find("not found") != std::string::npos) out += "SKIP zip logs: " + err + "\r\n";
        else check("zip logs", err.empty() && FileSize64(zip) > 0, err);
        DeleteFileW(f.c_str()); RemoveDirectoryW(tmp.c_str()); DeleteFileW(zip.c_str());
    }
    // webhook obfuscation round trip (the built-in one, if any; never printed)
    check("webhook url shape", WebhookUrl().empty() || WebhookUrl().compare(0, 8, "https://") == 0 || WebhookUrl().compare(0, 7, "http://") == 0);
    // UDP: fake server + master
    std::string udp = A(EnvVar(L"COD2O_TEST_UDP"));
    if (!udp.empty()) {
        std::atomic<bool> cancel{false}; std::vector<ServerInfo> got;
        sockaddr_in a; ParseAddr(udp, a);
        QueryInfo({a}, false, kSrcFav, 1500, cancel, [](void* c, const ServerInfo& s) { ((std::vector<ServerInfo>*)c)->push_back(s); }, &got);
        check("getinfo to fake server", got.size() == 1 && got[0].map == "mp_toujane" && got[0].ping >= 0, Fmt("%zu answers", got.size()));
        std::string err; auto list = MasterList(udp, cancel, err);
        check("master list", list.size() == 2, Fmt("%zu entries, %s", list.size(), err.c_str()));
    }
    // release feed + self-update into COD2O_LOCAL_ROOT
    if (!EnvVar(L"COD2O_PRELAUNCHER_FEED").empty()) {
        std::vector<Release> rels; std::string err; bool fr = FetchReleases(rels, err);
        check("release list", fr && rels.size() >= 2 && rels[0].ver == "0.9.0", err + Fmt(" (%zu)", rels.size()));
        std::string nv; bool su = fr && SelfUpdate(rels, nv);
        ws exe; std::string ver; bool inst = NewestInstalledPrelauncher(exe, ver);
        check("self-update installs newer prelauncher", su && nv == "9.0.0" && inst && ver == "9.0.0", nv + "/" + ver);
    }
    // a session with a stand-in game exe: folder, session.ini, system.txt, exit code, launcher log env
    if (!gameExe.empty()) {
        SessionStart st; st.kind = "selftest"; st.mode = "auto"; st.pin = "latest"; st.expectedMod = "0.0.0"; st.gameExe = gameExe; st.exe = ReadGameExe(gameExe);
        st.args = {L"+set", L"logfile", L"2", L"+connect", L"127.0.0.1:28960"};
        SessionProc sp; DWORD err = 0; bool b = BeginSession(st, sp, err);
        DWORD code = b ? FinishSession(sp) : err;
        SessionInfo s = ReadSession(sp.dir, sp.dir.substr(g_logsDir.size() + 1));
        check("session runs and records exit code", b && s.ended && (DWORD)s.exitCode == code && code == 7, Fmt("begin=%d code=%lu recorded=%lld", b, code, s.exitCode));
        std::string sys = ReadWholeFile(sp.dir + L"\\system.txt");
        check("system.txt written", sys.find("Windows:") != std::string::npos && sys.find("exitcode 7") != std::string::npos, sys.substr(0, 200));
        std::string argsTxt = ReadWholeFile(DirOf(gameExe) + L"\\args.txt");
        check("arguments reach the game", argsTxt.find("+connect 127.0.0.1:28960") != std::string::npos, argsTxt.substr(0, 300));
        AppendText(sp.dir + L"\\cod2online.log", "fake mod log line\r\nseta rcon_password \"geheim\"\r\n");
        bool real = EnvVar(L"COD2O_SELFTEST_REAL_DISCORD") == L"1";   // one-off check of the built-in webhook (posts a TEST message)
        if (!EnvVar(L"COD2O_TEST_WEBHOOK").empty() || real) {
            SendResult sr = SendSession(s, "selftest", real ? "TEST: check of the built-in webhook while building the prelauncher. Can be deleted."
                                                            : "selftest, @everyone must not ping");
            check("send to (fake) Discord", sr.ok, sr.msg);
            check("session marked as sent", ReadSession(sp.dir, s.id).sent);
        }
        out += "SESSIONDIR " + A(sp.dir) + "\r\n";
    }
    // start-up crash rule with the real 20 s window (the restarts themselves: run_background_test.ps1 -Mode prelauncher)
    SetEnvironmentVariableW(L"COD2O_TEST_CRASH_WINDOW_MS", nullptr);
    const bool onWine = UnderWine();
    check("start-up crash rule", IsStartCrash(true, 0xC0000005, 4000) && IsStartCrash(true, 0xC0000005, 19999) && !IsStartCrash(true, 0xC0000005, 20000) &&
          !IsStartCrash(true, 0xC0000005, 600000) && !IsStartCrash(false, 0xC0000005, 4000) && !IsStartCrash(true, 0, 4000) &&
          !IsStartCrash(true, 1, 4000) && !IsStartCrash(true, 3, 4000) && !IsStartCrash(true, 0xFFFFFFFF, 4000) &&
          IsStartCrash(true, 0xC0000409, 4000) == onWine);
    const std::string wine = "[info] wine: running under Wine 11.23\n", frame = "[info] framepacing: first frame presented via IDirect3DSwapChain9::Present\n";
    check("start-up log rule", ClassifyStartLog(wine) == StartLog::Waiting && ClassifyStartLog(wine + frame) == StartLog::Presented &&
          ClassifyStartLog("[info] wine: not Wine\n") == StartLog::Unknown && ClassifyStartLog("[info] CoD2Online v0.2.4 loaded\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[error] framepacing: CreateDevice not hooked (5)\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[error] d3d: exception 0xC0000005 in x\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[ERROR] engine error: Server 127.0.0.1:28999 does not answer\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[ERROR] message box 'Error': fatal\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[info] Com_Init command line: +SET DEDICATED 1 +map mp_toujane\n") == StartLog::Unknown);
    out += fails ? "RESULT FAIL\r\n" : "RESULT PASS\r\n";
    WriteWhole(outFile, out.data(), out.size());
    return fails ? 1 : 0;
}
