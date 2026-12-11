// CoD2 Online prelauncher: server browser back end (plain UDP, Quake-3 style out-of-band packets, CoD2 1.3 = protocol 118).
//  Internet: "getservers 118 full empty" to the master server(s) -> list of ip:port, then "getinfo" to each.
//  LAN:      "getinfo" broadcast to ports 28960-28963.
//  Favorites: "getinfo" to each saved address (Documents\My Games\CoD2-Online\favorites.txt).
//  Recent:    "getinfo" to the servers joined last (recent-servers.txt, newest first).
// Steam lobbies come from src\steam\cod2steam.c (prelauncher.cpp). Nothing here sends anything but these queries.
#pragma once
#include "common.h"

enum Source { kSrcFav = 0, kSrcInternet = 1, kSrcLan = 2, kSrcSteam = 3, kSrcRecent = 4 };
static const char* SourceName(int s) { static const char* n[] = {"Favorite", "Internet", "LAN", "Steam", "Recent"}; return s >= 0 && s <= 4 ? n[s] : "?"; }
struct ServerInfo {
    std::string addr;          // "a.b.c.d:port" ("" for a Steam lobby without a direct address)
    std::string name, map, gametype, version, persona, mod;   // mod: fs_game of a modded server ("" = stock)
    int players = -1, maxPlayers = 0, ping = -1, protocol = 0;
    bool password = false, responded = false, isFriend = false;
    int source = kSrcInternet;
    unsigned long long lobby = 0;   // Steam lobby id (source Steam)
};

static const char* kDefaultMasters = "cod2master.activision.com:20710";
static const int kProtocol = 118;

static bool ParseAddr(const std::string& s, sockaddr_in& a, int defPort = 28960) {
    std::string host = s; int port = defPort; size_t c = s.rfind(':');
    if (c != std::string::npos) { host = s.substr(0, c); port = atoi(s.c_str() + c + 1); }
    while (!host.empty() && host[0] == ' ') host.erase(0, 1);
    if (host.empty() || port <= 0 || port > 65535) return false;
    addrinfo hints = {}, *res = nullptr; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
    a = *(sockaddr_in*)res->ai_addr; a.sin_port = htons((u_short)port); freeaddrinfo(res); return true;
}
static std::string AddrStr(const sockaddr_in& a) {
    const uint8_t* b = (const uint8_t*)&a.sin_addr; return Fmt("%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], ntohs(a.sin_port));
}
// Normalises user input ("1.2.3.4", "host:port") to ip:port; "" if it cannot be resolved.
static std::string NormalizeAddr(const std::string& in) { sockaddr_in a; return ParseAddr(in, a) ? AddrStr(a) : std::string(); }

static std::string InfoValue(const std::string& info, const char* key) {
    std::string k = std::string("\\") + key + "\\"; size_t p = 0;
    for (;;) {   // keys and values alternate; make sure we match a key, not a value
        p = info.find(k, p); if (p == std::string::npos) return std::string();
        size_t cnt = 0; for (size_t i = 0; i < p; i++) if (info[i] == '\\') cnt++;
        if (cnt % 2 == 0) break;
        p++;
    }
    size_t s = p + k.size(), e = info.find('\\', s); return info.substr(s, e == std::string::npos ? std::string::npos : e - s);
}
static bool ParseInfoResponse(const char* d, int n, ServerInfo& si) {
    static const char pre[] = "\xff\xff\xff\xffinfoResponse";
    if (n < (int)sizeof pre - 1 || memcmp(d, pre, sizeof pre - 1)) return false;
    std::string info(d + sizeof pre - 1, n - (sizeof pre - 1)); size_t nl = info.find('\n'); if (nl != std::string::npos) info = info.substr(nl + 1);
    si.name = InfoValue(info, "hostname"); si.map = InfoValue(info, "mapname"); si.gametype = InfoValue(info, "gametype");
    si.players = atoi(InfoValue(info, "clients").c_str()); si.maxPlayers = atoi(InfoValue(info, "sv_maxclients").c_str());
    si.password = atoi(InfoValue(info, "pswrd").c_str()) != 0; si.protocol = atoi(InfoValue(info, "protocol").c_str());
    std::string fs = InfoValue(info, "fs_game"); if (fs.empty()) fs = InfoValue(info, "game");
    for (auto p : {"mods/", "mods\\"}) if (LowerA(fs).compare(0, 5, p) == 0) fs = fs.substr(5);
    si.mod = !fs.empty() && LowerA(fs) != "main" ? fs : (InfoValue(info, "mod") == "1" ? std::string("mod") : std::string());
    si.responded = true; return true;
}

typedef void (*ServerSink)(void* ctx, const ServerInfo& si);

// Sends getinfo to every target (and/or broadcasts), collects answers until `waitMs` after the last send. Calls sink per answer.
static void QueryInfo(const std::vector<sockaddr_in>& targets, bool lanBroadcast, int source, int waitMs, std::atomic<bool>& cancel, ServerSink sink, void* ctx) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); if (s == INVALID_SOCKET) return;
    BOOL yes = TRUE; setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof yes);
    sockaddr_in me = {}; me.sin_family = AF_INET; bind(s, (sockaddr*)&me, sizeof me);
    static const char q[] = "\xff\xff\xff\xffgetinfo xxx";
    struct Sent { uint32_t ip; uint16_t port; DWORD t; bool done; };
    std::vector<Sent> sent; DWORD lastSend = GetTickCount();
    auto pump = [&](int ms) {
        DWORD until = GetTickCount() + ms;
        while (!cancel) {
            DWORD now = GetTickCount(); if ((int)(until - now) <= 0) break;
            fd_set rf; FD_ZERO(&rf); FD_SET(s, &rf); timeval tv = {0, (long)std::min<DWORD>(until - now, 50) * 1000};
            if (select(0, &rf, nullptr, nullptr, &tv) <= 0) continue;
            char buf[4096]; sockaddr_in from; int fl = sizeof from;
            int n = recvfrom(s, buf, sizeof buf - 1, 0, (sockaddr*)&from, &fl); if (n <= 0) continue;
            ServerInfo si; if (!ParseInfoResponse(buf, n, si)) continue;
            si.addr = AddrStr(from); si.source = source; DWORD rt = GetTickCount();
            Sent* hit = nullptr; bool emit = false;
            for (auto& x : sent) if (x.ip == from.sin_addr.s_addr && x.port == from.sin_port) { hit = &x; break; }
            if (hit) { if (!hit->done) { hit->done = true; si.ping = (int)(rt - hit->t); emit = true; } }
            else if (lanBroadcast) { si.ping = (int)(rt - lastSend); sent.push_back({from.sin_addr.s_addr, from.sin_port, lastSend, true}); emit = true; }
            if (emit) sink(ctx, si);
        }
    };
    for (size_t i = 0; i < targets.size() && !cancel; i++) {
        sendto(s, q, sizeof q - 1, 0, (const sockaddr*)&targets[i], sizeof targets[i]);
        sent.push_back({targets[i].sin_addr.s_addr, targets[i].sin_port, GetTickCount(), false}); lastSend = GetTickCount();
        if (i % 40 == 39) pump(15);   // pace: about 2500 queries/s, while reading answers
    }
    if (lanBroadcast) {
        for (int port = 28960; port <= 28963; port++) {
            sockaddr_in b = {}; b.sin_family = AF_INET; b.sin_port = htons((u_short)port); b.sin_addr.s_addr = INADDR_BROADCAST;
            sendto(s, q, sizeof q - 1, 0, (sockaddr*)&b, sizeof b);
        }
        lastSend = GetTickCount();
    }
    pump(waitMs);
    // one retry for the ones that did not answer (packet loss), shorter wait
    if (!cancel && !targets.empty()) {
        size_t resent = 0;
        for (auto& x : sent) if (!x.done) { sockaddr_in a = {}; a.sin_family = AF_INET; a.sin_addr.s_addr = x.ip; a.sin_port = x.port; sendto(s, q, sizeof q - 1, 0, (sockaddr*)&a, sizeof a); x.t = GetTickCount(); if (++resent % 40 == 0 && !lanBroadcast) pump(15); }
        if (resent) pump(waitMs / 2);
    }
    closesocket(s);
}

// Asks the master servers for the internet server list (ip:port).
static std::vector<sockaddr_in> MasterList(const std::string& masters, std::atomic<bool>& cancel, std::string& err) {
    std::vector<sockaddr_in> out; std::vector<sockaddr_in> ms;
    size_t i = 0;
    while (i < masters.size()) {
        size_t e = masters.find_first_of(",; ", i); if (e == std::string::npos) e = masters.size();
        std::string m = masters.substr(i, e - i); i = e + 1; sockaddr_in a;
        if (!m.empty() && ParseAddr(m, a, 20710)) ms.push_back(a); else if (!m.empty()) Log("servers: master %s not resolved", m.c_str());
    }
    if (ms.empty()) { err = "master server not found (DNS)"; return out; }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); if (s == INVALID_SOCKET) { err = "no UDP socket"; return out; }
    sockaddr_in me = {}; me.sin_family = AF_INET; bind(s, (sockaddr*)&me, sizeof me);
    std::string q = Fmt("\xff\xff\xff\xffgetservers %d full empty", kProtocol);
    for (auto& m : ms) sendto(s, q.data(), (int)q.size(), 0, (sockaddr*)&m, sizeof m);
    std::vector<uint64_t> seen; int eots = 0; DWORD until = GetTickCount() + 3000;
    while (!cancel && (int)(until - GetTickCount()) > 0 && eots < (int)ms.size()) {
        fd_set rf; FD_ZERO(&rf); FD_SET(s, &rf); timeval tv = {0, 100000};
        if (select(0, &rf, nullptr, nullptr, &tv) <= 0) continue;
        char buf[8192]; sockaddr_in from; int fl = sizeof from; int n = recvfrom(s, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
        static const char pre[] = "\xff\xff\xff\xffgetserversResponse";
        if (n < (int)sizeof pre - 1 || memcmp(buf, pre, sizeof pre - 1)) continue;
        until = GetTickCount() + 1500;
        for (int p = sizeof pre - 1; p < n; p++) {
            if (buf[p] != '\\') continue;
            if (p + 4 <= n && !memcmp(buf + p + 1, "EOT", 3)) { eots++; break; }
            if (p + 7 > n) break;
            sockaddr_in a = {}; a.sin_family = AF_INET; memcpy(&a.sin_addr, buf + p + 1, 4); memcpy(&a.sin_port, buf + p + 5, 2);
            uint64_t key = ((uint64_t)a.sin_addr.s_addr << 16) | a.sin_port;
            if (a.sin_addr.s_addr && a.sin_port && std::find(seen.begin(), seen.end(), key) == seen.end()) { seen.push_back(key); out.push_back(a); }
            p += 6;
        }
    }
    closesocket(s);
    if (out.empty() && err.empty()) err = "the master server returned no servers";
    Log("servers: master list %zu servers", out.size());
    return out;
}

// ------------------------------------------------------------------ favorites (favorites.txt: "ip:port<TAB>name" per line, UTF-8)
struct Favorite { std::string addr, name; };
static ws FavoritesPath() { return g_home + L"\\favorites.txt"; }
static std::vector<Favorite> LoadFavorites() {
    std::vector<Favorite> r; std::string t = ReadWholeFile(FavoritesPath(), 1 << 20); size_t i = 0;
    while (i < t.size()) {
        size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size();
        std::string l = t.substr(i, e - i); i = e + 1; while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        size_t tab = l.find('\t'); Favorite f; f.addr = l.substr(0, tab); if (tab != std::string::npos) f.name = l.substr(tab + 1);
        if (!f.addr.empty()) r.push_back(f);
    }
    return r;
}
static void SaveFavorites(const std::vector<Favorite>& f) {
    std::string t = "# CoD2 Online favorieten: adres<TAB>naam\r\n"; for (auto& x : f) t += x.addr + "\t" + x.name + "\r\n";
    WriteWhole(FavoritesPath(), t.data(), t.size());
}

// ------------------------------------------------------------------ recent servers (recent-servers.txt: "ip:port<TAB>name<TAB>unix time", newest first)
static ws RecentPath() { return g_home + L"\\recent-servers.txt"; }
static std::vector<Favorite> LoadRecent() {
    std::vector<Favorite> r; std::string t = ReadWholeFile(RecentPath(), 1 << 20); size_t i = 0;
    while (i < t.size()) {
        size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size();
        std::string l = t.substr(i, e - i); i = e + 1; while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        size_t t1 = l.find('\t'); Favorite f; f.addr = l.substr(0, t1);
        if (t1 != std::string::npos) { size_t t2 = l.find('\t', t1 + 1); f.name = l.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1); }
        if (!f.addr.empty()) r.push_back(f);
    }
    return r;
}
// Puts addr on top (once), keeps the newest 30.
static void AddRecent(const std::string& addr, const std::string& name) {
    if (addr.empty()) return;
    std::vector<Favorite> r = LoadRecent(); std::string keep = name;
    for (size_t i = 0; i < r.size(); i++) if (r[i].addr == addr) { if (keep.empty()) keep = r[i].name; r.erase(r.begin() + i); break; }
    r.insert(r.begin(), {addr, StripColors(keep.empty() ? addr : keep)}); if (r.size() > 30) r.resize(30);
    std::string t = "# CoD2 Online recent servers: address<TAB>name<TAB>unix time\r\n";
    long long now = (long long)time(nullptr);
    for (size_t i = 0; i < r.size(); i++) t += r[i].addr + "\t" + r[i].name + "\t" + std::to_string(i == 0 ? now : 0) + "\r\n";
    WriteWhole(RecentPath(), t.data(), t.size());
}

// Server names arrive as raw bytes: UTF-8 when that is valid, otherwise Windows-1251 when there are 3+ high bytes, mostly Cyrillic-range, else 1252.
static ws DisplayName(const std::string& raw) {
    std::string s = StripColors(raw); if (s.empty()) return ws();
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    UINT cp = CP_UTF8;
    if (n <= 0) { int hi = 0, cyr = 0; for (unsigned char c : s) if (c >= 0x80) { hi++; if (c >= 0xC0) cyr++; } cp = (hi >= 3 && cyr * 4 >= hi * 3) ? 1251 : 1252; n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0); }
    ws w(n, 0); MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), &w[0], n);
    for (auto& c : w) if (c < 32) c = L' ';
    return w;
}
