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

static int SelfTest(const ws& outFile, const ws& gameExe) {
    std::string out; int fails = 0;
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
    // CD key: format, DPAPI round trip, hand-over to a fake registry key, scrubbed from uploads (a made-up key; the real file is put back)
    {
        check("cd key format", cdkey::Clean("abcd-1234 efgh-5678-ijkl") == "ABCD1234EFGH5678IJKL" && cdkey::Valid("ABCD1234EFGH5678IJKL") &&
              !cdkey::Valid("ABCD1234") && cdkey::Dashed("ABCD1234EFGH5678IJKL") == "ABCD-1234-EFGH-5678-IJKL");
        bool had = FileExists(cdkey::KeyFile()); std::string old = ReadWholeFile(cdkey::KeyFile(), 4096);
        bool sv = cdkey::Save("ABCD1234EFGH5678IJKL"); std::string raw = ReadWholeFile(cdkey::KeyFile(), 4096);
        check("cd key stored encrypted", sv && cdkey::Load() == "ABCD1234EFGH5678IJKL" && raw.find("ABCD") == std::string::npos);
        std::string red = Redact("seta x \"abcd-1234-efgh-5678-ijkl\"\r\nkey ABCD1234EFGH5678IJKL here\r\n");
        check("cd key scrubbed from uploads", red.find("ABCD") == std::string::npos && red.find("abcd") == std::string::npos && red.find("[CD key]") != std::string::npos, red);
        ws treg = L"Software\\CoD2OnlineSelftest\\Call of Duty 2"; SetEnvironmentVariableW(L"COD2O_TEST_ACTIVISION_REG", treg.c_str());
        std::string where = cdkey::GiveToGame(cdkey::Load());
        wchar_t buf[64] = {}; DWORD sz = sizeof buf, ty = 0; HKEY k; bool got = false;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, treg.c_str(), 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) { got = RegQueryValueExW(k, L"codkey", nullptr, &ty, (BYTE*)buf, &sz) == ERROR_SUCCESS; RegCloseKey(k); }
        check("cd key handed to the game's codkey value", where == "test key" && got && ty == REG_SZ && ws(buf) == L"ABCD1234EFGH5678IJKL", where);
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\CoD2OnlineSelftest"); SetEnvironmentVariableW(L"COD2O_TEST_ACTIVISION_REG", nullptr);
        if (had) WriteWhole(cdkey::KeyFile(), old.data(), old.size()); else cdkey::Save("");
        check("cd key removed", had || cdkey::Load().empty());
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
    check("start-up crash rule", IsStartCrash(true, 0xC0000005, 4000) && IsStartCrash(true, 0xC0000005, 19999) && !IsStartCrash(true, 0xC0000005, 20000) &&
          !IsStartCrash(true, 0xC0000005, 600000) && !IsStartCrash(false, 0xC0000005, 4000) && !IsStartCrash(true, 0, 4000) &&
          !IsStartCrash(true, 1, 4000) && !IsStartCrash(true, 3, 4000) && !IsStartCrash(true, 0xC0000409, 4000));
    const std::string wine = "[info] wine: running under Wine 11.23\n", frame = "[info] framepacing: first frame presented via IDirect3DSwapChain9::Present\n";
    check("start-up log rule", ClassifyStartLog(wine) == StartLog::Waiting && ClassifyStartLog(wine + frame) == StartLog::Presented &&
          ClassifyStartLog("[info] wine: not Wine\n") == StartLog::Unknown && ClassifyStartLog("[info] CoD2Online v0.2.4 loaded\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[error] framepacing: CreateDevice not hooked (5)\n") == StartLog::Unknown &&
          ClassifyStartLog(wine + "[error] d3d: exception 0xC0000005 in x\n") == StartLog::Unknown);
    out += fails ? "RESULT FAIL\r\n" : "RESULT PASS\r\n";
    WriteWhole(outFile, out.data(), out.size());
    return fails ? 1 : 0;
}
