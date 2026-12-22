// Scripted mp_toujane benchmark + fixed start + record/replay of player input.
//
// Why: the frame tears, the lower fps on a wide screen while walking around and the jitter of the whole view when
// walking and turning at the same time (Peter, 2026-12-22) need numbers that can be compared between changes to the
// mod, DXVK or TwoFly/Wine on Windows and on the Mac. This module makes the game play a fixed loop by itself:
//
//   COD2O_BENCH=1      after the player spawned (COD2O_TESTMENU=1 drives the join menus): fixed team/weapon/ammo,
//                      fixed position and view on mp_toujane (setviewpos + cl.viewangles), settle, then a fixed
//                      script of phases (idle, walk, strafe, turn, walk+turn, zoom, shoot, walk back, walk+turn)
//                      driven by the engine's own client commands (+forward, +right, +attack, toggleads, ...)
//                      through Cbuf_AddText, exactly what a key binding sends. Per-phase fps / frame time / present
//                      time / jitter statistics go to cod2online.log, a JSON summary and a per-frame CSV in
//                      Documents\My Games\CoD2-Online\bench\.
//   COD2O_BENCH_TAG    name of the output files (default: local timestamp).
//
// Recording a player's own moves (Peter, 2026-12-22: "recordstart peter1 en recordstop. Meer niet."). The only console
// commands of this module:
//
//   recordstart [name]   from the main menu, or in the player's own match on his own listen server with nobody else
//                        on it (any map, any gametype): starts (or restarts) the player's own record server (g_gametype
//                        tdm for this server only, "devmap mp_toujane" = the engine's own cheats-on map command, not
//                        advertised as a Steam lobby), answers the join menus (allies, Scoped Lee-Enfield; testmenu.cpp),
//                        applies the fixed start (the player is held still from the teleport until the recording
//                        starts) and records the engine's own per-frame usercmd (angles, forward/right movement,
//                        buttons) and the client view angles; on that record server again: a new recording from the
//                        fixed start. On someone else's server, or with other players on the own server, it refuses
//                        and changes nothing. Every outcome is shown in the centre of the screen (the engine's
//                        iprintlnbold line) as well as in the console. Name: letters, digits, - and _ (default
//                        rec-YYYYMMDD-HHMMSS); an existing bench\<name>.rec is never overwritten (-2, -3, ...).
//   recordstop           ends the recording and writes bench\<name>.rec (the player stays in the game).
//
// Environment only (the coordinator's Mac runs; no console commands):
//
//   COD2O_BENCH_RECORD=demo1       record from the fixed start until recordstop or COD2O_BENCH_RECORD_SECONDS.
//   COD2O_BENCH_REPLAY=demo1       after the same fixed start, writes the recorded input into the same client input
//                                  path (the CL_CreateCmd output, hooked at exe 0x00408BD5), time-based: the engine's
//                                  own serverTime is kept and each usercmd gets the input in effect at that time of the
//                                  recording (see ReplayCursor), so a 60 fps recording replays the same path at any
//                                  frame rate; the bench measures it (one `replay` phase, per-second lines, a summary
//                                  against the recording). COD2O_BENCH_REPLAY_LOOPS=n repeats the recording n times
//                                  (the fixed start is re-applied before every loop).
//   COD2O_BENCH=1 + COD2O_BENCH_RECORD=tag records the scripted bench's own usercmd stream (the test does this and
//   replays it).
//
// Optional: COD2O_BENCH_SETTLE_MS (default 3000), COD2O_BENCH_QUIT=1 quits the game when the run is done,
// COD2O_BENCH_SHOTS=1 back-buffer screenshots per key phase (auto in COD2ONLINE_TESTMODE=1).
//
// Cheats: the fixed start (give, setviewpos) needs sv_cheats. It only ever runs on the local listen server of this
// process with no other human player on it, on mp_toujane; anywhere else it is refused (nothing sent, no teleport).
// The record server has cheats from devmap; on a plain "map" server (the environment runs) sv_cheats is switched on
// through the dvar API for the fixed start only and restored right after it.
//
// Nothing of this is enabled without the environment variables or a console command: no frame observer, no input
// hook, no log lines, no files.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <algorithm>
#include <string>
#include <vector>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../core/paths.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"

using namespace cod2;

namespace mod_bench {

// ---------------------------------------------------------------- engine addresses (CoD2MP_s.exe 1.3)
constexpr uintptr_t VAR_CL_VIEWANGLES = 0x0098FDEC;   // vec3 cl.viewangles (pitch, yaw, roll), floats
constexpr uintptr_t VAR_REFDEF_FOVX   = 0x01516600;   // cg.refdef.fov_x
constexpr uintptr_t VAR_REFDEF_FOVY   = 0x01516604;   // cg.refdef.fov_y
constexpr uintptr_t VAR_REFDEF_VIEWORG = 0x01516608;  // vec3 cg.refdef.vieworg (camera position)
constexpr uintptr_t VAR_CLIENT_VIDCONFIG = 0x00966D5C; // cls.vidConfig: +0 width, +4 height, +8 refresh, +0xc fullscreen

constexpr uintptr_t SITE_CL_CREATECMD = 0x00408BD5;   // call CL_CreateCmd (ebx = usercmd_t* out, eax = out)
constexpr uintptr_t FN_CL_CREATECMD   = 0x00408B00;

// CG_BoldGameMessage (text in ecx): the centre line iprintlnbold shows ('g' server command -> CG_ServerCommand 0x4D1C90).
// Called on the client, so it also works on someone else's server. It reads its duration dvar (registered with the
// cgame dvars) and a console dvar without a NULL check: only called in a map, with both pointers set.
constexpr uintptr_t FN_CG_BOLDGAMEMESSAGE = 0x004BF770;
constexpr uintptr_t VAR_CG_BOLDMSG_DVAR   = 0x0166BB28;   // dvar_t*, set by CG_RegisterDvars (0x4BEE84)
constexpr uintptr_t VAR_CON_MSG_DVAR      = 0x005E1330;   // dvar_t*, set by Con_Init (0x4045E9)

// Fixed start on mp_toujane: a Toujane spawn point with open ground in front (the scripted loop walks, strafes and
// walks back without hitting a wall), facing yaw 0. Same for the scripted bench, a recording and a replay. The weapon is
// the scoped Lee-Enfield (allies sniper) with full ammo.
constexpr float START_X = 921.0f, START_Y = 1646.0f, START_Z = 216.0f;
constexpr float START_YAW = 0.0f, START_PITCH = 0.0f;
constexpr const char* BENCH_MAP = "mp_toujane";
constexpr const char* FIXED_WEAPON = "enfield_scope_mp";

// usercmd_t (0x1c bytes): +0 serverTime, +4 buttons, +8 weapon bytes, +0xc/+0x10/+0x14 angles (16-bit in int),
// +0x18 forwardmove, +0x19 rightmove, +0x1a/+0x1b bytes.
struct UserCmd {
    int serverTime;
    int buttons;
    uint8_t b8, b9, b10, b11;
    int angles[3];
    int8_t forwardmove, rightmove;
    uint8_t b1a, b1b;
};
static_assert(sizeof(UserCmd) == 0x1c, "usercmd_t layout");

// ---------------------------------------------------------------- phase script
struct BenchEvent {
    int atMs;
    const char* cmd;
    const char* marker;   // log line when sent ("" = none)
};

struct PhaseDef {
    const char* name;
    int durationMs;
    const char* startCmds[4];   // NULL-terminated lists
    const char* endCmds[4];
    float yawSpeed;             // 0 = keep
    int eventCount;
    BenchEvent events[12];
    bool screenshot;            // back-buffer screenshot halfway (test mode)
};

static const PhaseDef kPhases[] = {
    {"idle", 3000, {NULL}, {NULL}, 0, 0, {}, true},
    {"walk", 4000, {"+forward", NULL}, {"-forward", NULL}, 0, 0, {}, false},
    {"strafe_r", 2000, {"+moveright", NULL}, {"-moveright", NULL}, 0, 0, {}, false},
    {"strafe_l", 2000, {"+moveleft", NULL}, {"-moveleft", NULL}, 0, 0, {}, false},
    {"turn", 4000, {"+right", NULL}, {"-right", NULL}, 90.0f, 0, {}, false},
    {"walkturn", 6000, {"+forward", "+right", NULL}, {"-forward", "-right", NULL}, 60.0f, 0, {}, true},
    {"zoom", 3000, {"toggleads", NULL}, {"-right", NULL}, 20.0f, 1, {{1000, "+right", ""}}, true},
    {"shoot", 7000, {NULL}, {"-attack", NULL}, 0,
     9,
     {{200, "+attack", "bench: shoot: scoped shot 1"},
      {360, "-attack", ""},
      {1200, "+attack", "bench: shoot: scoped shot 2"},
      {1360, "-attack", ""},
      {2200, "+attack", "bench: shoot: scoped shot 3"},
      {2360, "-attack", ""},
      {3000, "leaveads", ""},
      {3100, "+attack", "bench: shoot: hip burst start"},
      {0, NULL, NULL}},
     true},
    {"walkback", 4000, {"+back", NULL}, {"-back", NULL}, 0, 0, {}, false},
    {"walkturn2", 6000, {"+forward", "+right", NULL}, {"-forward", "-right", NULL}, 60.0f, 0, {}, false},
};
constexpr int PHASE_COUNT = (int)(sizeof(kPhases) / sizeof(kPhases[0]));

// ================================================================ stats (pure, covered by the self-test)
struct PhaseStats {
    int frames;
    double durationMs, avgMs, avgFps, lowMs, lowFps;
    double medianMs, p95Ms, p99Ms, maxMs;
    int over33, over50, over100;
    double presentMedianMs, presentP95Ms, presentMaxMs;
    double jitterStdMs;
    int dev10, hitches;
    double periodMs;          // display period (1000 / display Hz), 0 = unknown
    double withinPeriodPct;   // share of the frame intervals within 10% of the display period, -1 = unknown
    bool hasPresent;          // present times given (not for the main-thread frame starts)
};

// Linear interpolation between the closest ranks (p = 0.5 on an even count = the mean of the two middle values).
static double percentile(const std::vector<float>& sorted, double p) {
    int n = (int)sorted.size();
    if (n <= 0) return 0.0;
    if (n == 1) return sorted[0];
    double pos = p * (n - 1);
    int lo = (int)pos;
    if (lo < 0) lo = 0;
    if (lo >= n - 1) return sorted[n - 1];
    double frac = pos - lo;
    return sorted[lo] + (sorted[lo + 1] - sorted[lo]) * frac;
}

static PhaseStats computeStats(const std::vector<float>& frameMs, const std::vector<float>& presentMs,
                               double periodMs = 0) {
    PhaseStats s = {};
    s.periodMs = periodMs;
    s.withinPeriodPct = -1;
    s.frames = (int)frameMs.size();
    if (s.frames <= 0) return s;
    if (periodMs > 0) {
        int in = 0;
        for (float f : frameMs)
            if (fabs((double)f - periodMs) <= 0.10 * periodMs) in++;
        s.withinPeriodPct = 100.0 * in / s.frames;
    }
    std::vector<float> sorted(frameMs);
    std::sort(sorted.begin(), sorted.end());
    double sum = 0;
    int c33 = 0, c50 = 0, c100 = 0;
    for (float f : frameMs) {
        sum += f;
        if (f > 33.0f) c33++;
        if (f > 50.0f) c50++;
        if (f > 100.0f) c100++;
    }
    s.durationMs = sum;
    s.avgMs = sum / s.frames;
    s.avgFps = s.avgMs > 0 ? 1000.0 / s.avgMs : 0.0;
    // 1% low: average of the slowest 1% frames (at least one frame)
    int k = s.frames / 100;
    if (k < 1) k = 1;
    double slow = 0;
    for (int i = s.frames - k; i < s.frames; i++) slow += sorted[i];
    s.lowMs = slow / k;
    s.lowFps = s.lowMs > 0 ? 1000.0 / s.lowMs : 0.0;
    s.medianMs = percentile(sorted, 0.50);
    s.p95Ms = percentile(sorted, 0.95);
    s.p99Ms = percentile(sorted, 0.99);
    s.maxMs = sorted.back();
    s.over33 = c33; s.over50 = c50; s.over100 = c100;
    double var = 0;
    for (float f : frameMs) {
        double d = f - s.avgMs;
        var += d * d;
    }
    s.jitterStdMs = sqrt(var / s.frames);
    int dev = 0, hit = 0;
    double med = s.medianMs;
    for (float f : frameMs) {
        if (fabs((double)f - med) > 0.10 * med) dev++;
        if ((double)f > 2.0 * med) hit++;
    }
    s.dev10 = dev;
    s.hitches = hit;
    s.hasPresent = !presentMs.empty();
    if (!presentMs.empty()) {
        std::vector<float> psorted(presentMs);
        std::sort(psorted.begin(), psorted.end());
        s.presentMedianMs = percentile(psorted, 0.50);
        s.presentP95Ms = percentile(psorted, 0.95);
        s.presentMaxMs = psorted.back();
    }
    return s;
}

static void formatStats(char* out, size_t cap, const PhaseStats& s) {
    char present[96] = "";
    if (s.hasPresent)
        _snprintf_s(present, sizeof(present), _TRUNCATE, "present median %.2f p95 %.2f max %.2f ms, ", s.presentMedianMs,
                    s.presentP95Ms, s.presentMaxMs);
    int n = _snprintf_s(out, cap, _TRUNCATE,
                "%.2f s, %d frames: avg %.1f fps (%.2f ms), 1%% low %.1f fps (%.2f ms), median %.2f p95 %.2f p99 %.2f "
                "max %.2f ms, >33ms %d >50ms %d >100ms %d, %sjitter stddev %.2f ms, >10%% %d, hitches %d",
                s.durationMs / 1000.0, s.frames, s.avgFps, s.avgMs, s.lowFps, s.lowMs, s.medianMs, s.p95Ms,
                s.p99Ms, s.maxMs, s.over33, s.over50, s.over100, present, s.jitterStdMs, s.dev10, s.hitches);
    if (n > 0 && s.periodMs > 0 && s.withinPeriodPct >= 0)
        _snprintf_s(out + n, cap - n, _TRUNCATE, ", within 10%% of the %.2f ms display period %.1f%%", s.periodMs,
                    s.withinPeriodPct);
}

static std::string jsonStatsFields(const PhaseStats& s) {
    char buf[1024];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "\"duration_s\": %.3f, \"frames\": %d, \"avg_fps\": %.2f, \"avg_ms\": %.3f, \"low1_fps\": %.2f, "
                "\"low1_ms\": %.3f, \"median_ms\": %.3f, \"p95_ms\": %.3f, \"p99_ms\": %.3f, \"max_ms\": %.3f, "
                "\"over33\": %d, \"over50\": %d, \"over100\": %d, \"present_median_ms\": %.3f, "
                "\"present_p95_ms\": %.3f, \"present_max_ms\": %.3f, \"jitter_stddev_ms\": %.3f, "
                "\"jitter_over10pct\": %d, \"hitches\": %d, \"display_period_ms\": %.3f, \"within10_period_pct\": %.2f",
                s.durationMs / 1000.0, s.frames, s.avgFps, s.avgMs, s.lowFps, s.lowMs, s.medianMs, s.p95Ms,
                s.p99Ms, s.maxMs, s.over33, s.over50, s.over100, s.presentMedianMs, s.presentP95Ms,
                s.presentMaxMs, s.jitterStdMs, s.dev10, s.hitches, s.periodMs, s.withinPeriodPct);
    return std::string(buf);
}

// JSON string escaping for tag / map / paths (printable ASCII from our own environment).
static std::string jsonStr(const char* in) {
    std::string out = "\"";
    for (const unsigned char* c = (const unsigned char*)(in ? in : ""); *c; c++) {
        if (*c == '"' || *c == '\\') { out += '\\'; out += (char)*c; }
        else if (*c >= 32 && *c < 127) out += (char)*c;
        else out += ' ';
    }
    out += '"';
    return out;
}

// ================================================================ runtime state
enum BenchMode { M_NONE, M_SCRIPT, M_RECORD, M_REPLAY };
enum BenchState { ST_OFF, ST_WAIT_SPAWN, ST_SETTLE, ST_RUN, ST_DONE };

static volatile LONG g_lock = 0;
static void benchLock() { while (InterlockedCompareExchange(&g_lock, 1, 0) != 0) Sleep(0); }
static void benchUnlock() { InterlockedExchange(&g_lock, 0); }

static bool g_installed = false;
static bool g_observerOn = false;
static bool g_frameCbOn = false;
static bool g_inputHookInstalled = false;
static uintptr_t g_origCreateCmd = 0;
static UserCmd* g_thunkCmd = NULL;
static void __cdecl benchOnCmdThunk(UserCmd* cmd);
static bool g_stopRecordRequested = false;
static double g_replayLastLoggedFov = 0;
static int g_replayDoneFrames = 0;
static void endReplayPhaseLike();
static void endPhase();

static BenchMode g_mode = M_NONE;
static BenchState g_state = ST_OFF;
static std::string g_tag;
static std::string g_recordTag;          // record output / replay input
static bool g_recordEnabled = false;     // record the input of this run
static int g_replayLoops = 1;
static bool g_byCommand = false;         // session started by the recordstart console command (player messages)
static double g_recordStartMs = 0;       // QPC ms when the recording began (saved line)

// recordstart's own record server
enum OwnServerState { OS_NONE, OS_STARTING, OS_UP };
static OwnServerState g_own = OS_NONE;
static int g_hostClient = -1;            // client number of the listen host (loopback) at the last fixed start

static LARGE_INTEGER g_freq = {};
static double g_tickMs = 0;
static double lastQpcMs() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_freq.QuadPart == 0) QueryPerformanceFrequency(&g_freq);
    return g_freq.QuadPart ? (double)now.QuadPart * 1000.0 / (double)g_freq.QuadPart : 0.0;
}

static double g_settleMs = 3000.0;
static double g_stateStartMs = 0;        // QPC ms at state entry
static int g_stateFrames = 0;
static double g_noMenuMs = 0;
static double g_lastFrameQpc = 0;
static double g_settleFrames = 0;

// current phase
static int g_curPhase = -1;
static double g_phaseStartMs = 0;
static double g_phaseElapsedMs = 0;
static double g_phaseLastQpc = 0;
static int g_phaseFrameCount = 0;
static int g_phaseEventsSent = 0;
static bool g_phaseShotSent = false;
static float g_phaseMinFov = 1e9f, g_phaseMaxFov = 0.0f;
static float g_phaseMinYaw = 1e9f, g_phaseMaxYaw = -1e9f;

// collect
static std::vector<std::vector<float>> g_phaseFrames;
static std::vector<std::vector<float>> g_phasePresent;
static std::vector<PhaseStats> g_phaseStats;
struct FrameRec { float tMs; uint8_t phase; float frameMs; float presentMs; float gameMs; float paceMs; };
static std::vector<float> g_gameAll;  // main-thread frame-start intervals of the run (game_ms > 0)
static std::vector<FrameRec> g_frames;
static double g_timeMs = 0;

// replay per-second bucket
static double g_replayClockMs = 0;
static double g_replayNextSecMs = 1000.0;
static std::vector<float> g_secFrames, g_secPresent;

// start pose / dvar info
static float g_startPos[3] = {}, g_startAngles[3] = {}, g_startFov[2] = {};
static float g_endPos[3] = {}, g_endAngles[3] = {}, g_endFov[2] = {};
static float g_savedYawSpeed = 0;
static bool g_haveSavedYawSpeed = false;

static bool envStr(const char* name, char* out, size_t cap) {
    DWORD n = GetEnvironmentVariableA(name, out, (DWORD)cap);
    return n > 0 && n < cap;
}
static bool envOne(const char* name) {
    char b[8];
    return envStr(name, b, sizeof(b)) && b[0] == '1';
}
static double envDouble(const char* name, double def) {
    char b[32];
    if (!envStr(name, b, sizeof(b))) return def;
    return atof(b);
}

static void sanitizeTag(const char* in, std::string& out) {
    out.clear();
    for (const char* c = in; c && *c && out.size() < 48; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' ||
            *c == '-' || *c == '.')
            out += *c;
    }
    if (out.empty()) out = "bench";
}

static void timestampTag(std::string& out) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char b[32];
    _snprintf_s(b, sizeof(b), _TRUNCATE, "%04d%02d%02d-%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);
    out = b;
}

static void benchDir(char* out, size_t cap) {
    _snprintf_s(out, cap, _TRUNCATE, "%s\\bench", paths::home());
    CreateDirectoryA(out, NULL);
}
static void benchPath(const char* fileName, char* out, size_t cap) {
    char dir[MAX_PATH];
    benchDir(dir, sizeof(dir));
    _snprintf_s(out, cap, _TRUNCATE, "%s\\%s", dir, fileName);
}

static bool runningUnderWine(std::string& version) {
    typedef const char*(__cdecl* WineGetVersionFn)();
    WineGetVersionFn fn = (WineGetVersionFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version");
    if (!fn) return false;
    const char* v = fn();
    version = v ? v : "";
    return true;
}

static int dvarInt(const char* name, int def) {
    dvar_t* d = Dvar_FindVar(name);
    if (!d || d->type == 7) return def;
    if (d->type == 0) return d->current.boolean ? 1 : 0;
    return d->current.integer;
}
static const char* dvarStr(const char* name) {
    dvar_t* d = Dvar_FindVar(name);
    return (d && d->type == 7 && d->current.string) ? d->current.string : "";
}
static void setDvarFloat(const char* name, float v) {
    dvar_t* d = Dvar_FindVar(name);
    if (d && d->type != 7 && d->type != 0) Dvar_SetFloat(d, v);
}

static void readPose(float pos[3], float angles[3], float fov[2]) {
    const float* va = (const float*)VAR_CL_VIEWANGLES;
    const float* vo = (const float*)VAR_REFDEF_VIEWORG;
    angles[0] = va[0]; angles[1] = va[1]; angles[2] = va[2];
    pos[0] = vo[0]; pos[1] = vo[1]; pos[2] = vo[2];
    fov[0] = *(const float*)VAR_REFDEF_FOVX;
    fov[1] = *(const float*)VAR_REFDEF_FOVY;
}

static void setViewAngles(float pitch, float yaw, float roll) {
    float* va = (float*)VAR_CL_VIEWANGLES;
    va[0] = pitch; va[1] = yaw; va[2] = roll;
}

static void cbuf(const char* fmt, ...) {
    char cmd[256];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(cmd, sizeof(cmd), _TRUNCATE, fmt, ap);
    va_end(ap);
    size_t len = strlen(cmd);
    if (len + 2 < sizeof(cmd)) {
        cmd[len] = '\n';
        cmd[len + 1] = 0;
    }
    Cbuf_AddText(cmd);
}

// ---------------------------------------------------------------- engine sites (recordstart, guard, replay checks)
// Engine bytes the server view, the player messages, the shot count and the poses depend on: the svs.clients loop
// of SV_Status_f, the loopback test of the "is this client local" helper, devmap -> sv_cheats in SV_Map_f, the game's
// own sv_cheats pointer, the dvar set routine Dvar_SetString runs (source 0: no latch, no console line; used for
// g_gametype), getammocount's ammo/clip arrays, ps.origin and ps.viewheight in setviewpos, delta_angles/pers.cmd in
// SetClientViewAngle, SV_UserMove's "only newer serverTimes run" test and the client's centre line
// (CG_BoldGameMessage). Checked once on first use (and in the self-test); on any other exe build recordstart and the
// fixed start refuse instead of guessing.
struct EngineSite { const char* what; uintptr_t addr; const char* bytes; size_t len; };
static const EngineSite kEngineSites[] = {
    {"SV_Status_f sv_running", 0x00452520, "\xA1\x08\x61\xC2\x00", 5},
    {"SV_Status_f sv_maxclients", 0x00452568, "\xA1\x10\x28\xD5\x00", 5},
    {"SV_Status_f svs.clients", 0x00452570, "\x8B\x35\x0C\x57\xD3\x00", 6},
    {"SV_Status_f remoteAddress", 0x0045267D, "\x8D\x86\xD4\xE6\x06\x00", 6},
    {"SV_Status_f client_t size", 0x0045271E, "\x81\xC6\x64\x10\x0B\x00", 6},
    {"local client = loopback", 0x00457A48, "\x83\xF8\x02", 3},
    {"SV_Map_f devmap", 0x00451C5D, "\xB9\x18\xC3\x5A\x00", 5},
    {"SV_Map_f sv_cheats", 0x00451C88, "\xA1\x4C\x28\xD5\x00", 5},
    {"G_RegisterDvars sv_cheats", 0x004FB5BA, "\xA3\xEC\x7D\x89\x01", 5},
    {"g_entities client", 0x0052CA8C, "\x8B\x91\xD8\x44\x74\x01", 6},
    {"Dvar_SetFromString (Dvar_SetString)", 0x00438900, "\x8A\x4B\x06\x81\xEC\x00\x04\x00\x00", 9},
    {"getammocount ammo/clip", 0x005053C7,
     "\x8B\x04\x85\x00\x82\x72\x01\x8B\x8E\x58\x01\x00\x00\x8B\x90\xD0\x01\x00\x00\x8B\x80\xC8\x01\x00\x00"
     "\x8B\xB4\x81\x44\x01\x00\x00\x8B\x94\x91\x44\x03\x00\x00", 39},
    {"setviewpos ps.origin", 0x0051BB34, "\x8B\x86\x58\x01\x00\x00\x8B\x0F\x89\x48\x14", 11},
    {"setviewpos z - ps.viewheight", 0x005038BB, "\xD8\xA0\xF8\x00\x00\x00", 6},
    {"SetClientViewAngle delta_angles", 0x004FDC7D, "\xBD\xD4\x26\x00\x00\xB8\x54\x00\x00\x00", 10},
    {"SV_UserMove serverTime order", 0x004562D6, "\x3B\x85\x24\x08\x02\x00", 6},
    {"CG_BoldGameMessage (centre line)", 0x004BF770,
     "\xB8\x0C\x10\x00\x00\xE8\xB6\x6C\x0C\x00\xA1\x28\xBB\x66\x01\x53\x55\x56\x8B\xF1", 20},
};
constexpr int ENGINE_SITE_COUNT = (int)(sizeof(kEngineSites) / sizeof(kEngineSites[0]));

// gclient_t / weapon def fields (see the sites above)
constexpr uintptr_t GC_PS_ORIGIN = 0x14;      // vec3 ps.origin (server position, feet)
constexpr uintptr_t GC_DELTA_ANGLES = 0x54;   // int[3] ps.delta_angles
constexpr uintptr_t GC_PS_WEAPON = 0xd4;      // int ps.weapon
constexpr uintptr_t GC_VIEWHEIGHT = 0xf8;     // float ps.viewheight (setviewpos puts the feet at z - viewheight)
constexpr uintptr_t GC_AMMO = 0x144;          // int[128] ps.ammo (by ammo index)
constexpr uintptr_t GC_AMMOCLIP = 0x344;      // int[128] ps.ammoclip (by clip index)
constexpr uintptr_t GC_PERS_CMD_ANGLES = 0x26d4;   // int[3] pers.cmd.angles (last usercmd the server ran)
constexpr uintptr_t VAR_BG_WEAPONDEFS = 0x01728200; // WeaponDef*[] by weapon index
constexpr uintptr_t WEAPDEF_AMMO_INDEX = 0x1c8, WEAPDEF_CLIP_INDEX = 0x1d0;

static int checkEngineSites(const char** firstBad) {
    int bad = 0;
    for (int i = 0; i < ENGINE_SITE_COUNT; i++) {
        if (!patch::matches(kEngineSites[i].addr, kEngineSites[i].bytes, kEngineSites[i].len)) {
            if (!bad && firstBad) *firstBad = kEngineSites[i].what;
            bad++;
        }
    }
    return bad;
}

static int g_engineState = -1;   // -1 not checked yet, 0 differs, 1 ok
static bool engineOk() {
    if (g_engineState < 0) {
        const char* bad = "";
        int n = checkEngineSites(&bad);
        g_engineState = n == 0 ? 1 : 0;
        if (n) log_error("bench: %d engine site(s) differ (first: %s); recordstart and the fixed start are off", n, bad);
    }
    return g_engineState == 1;
}

// ---------------------------------------------------------------- sv_cheats
// The record server has cheats from devmap. On a plain "map" server (environment runs with +map mp_toujane) the fixed
// start switches sv_cheats on through the dvar API (sv_cheats is DVAR_INIT: the console `set` refuses it) and restores
// the previous values as soon as the fixed start commands are through. The dvar by name, the server's pointer (what
// devmap sets) and the game's own pointer (exe 0x01897DEC, what CheatsOk reads) are all covered.
constexpr int CHEAT_DVARS = 3;
static bool g_cheatsPoked = false;
static bool g_cheatsPrev[CHEAT_DVARS] = {false, false, false};

static dvar_t* cheatsDvar(int which) {
    dvar_t* d = which == 0 ? Dvar_FindVar("sv_cheats")
              : which == 1 ? *(dvar_t**)VAR_SV_CHEATS_DVAR : *(dvar_t**)VAR_GAME_CHEATS_DVAR;
    return (d && d->type == 0) ? d : NULL;
}
static bool cheatsOn() {
    bool any = false;
    for (int i = 0; i < CHEAT_DVARS; i++) {
        dvar_t* d = cheatsDvar(i);
        if (!d) continue;
        if (!d->current.boolean) return false;
        any = true;
    }
    return any;
}
static void setCheats(dvar_t* d, bool on) {
    if (!d) return;
    Dvar_SetBool(d, on);
    d->current.boolean = on;
    d->modified = true;
}
// Returns the note for the fixed start log line.
static const char* cheatsForFixedStart() {
    if (cheatsOn()) return "sv_cheats already on: devmap";
    if (!g_cheatsPoked) {
        for (int i = 0; i < CHEAT_DVARS; i++) {
            dvar_t* d = cheatsDvar(i);
            g_cheatsPrev[i] = d && d->current.boolean;
        }
        g_cheatsPoked = true;
    }
    for (int i = 0; i < CHEAT_DVARS; i++) setCheats(cheatsDvar(i), true);
    return "sv_cheats on for the fixed start only";
}
static void restoreCheats(const char* when) {
    if (!g_cheatsPoked) return;
    g_cheatsPoked = false;
    // reverse order: the dvar by name (index 0) usually is the same object as the others and ends with its own value
    for (int i = CHEAT_DVARS - 1; i >= 0; i--) setCheats(cheatsDvar(i), g_cheatsPrev[i]);
    dvar_t* d = cheatsDvar(0);
    log_info("bench: sv_cheats restored to %d %s", d ? (int)d->current.boolean : -1, when);
}

// ---------------------------------------------------------------- local server view
struct ServerView {
    int clientState;      // VAR_CLIENT_STATE: <= 1 main menu, 2..7 connecting/loading, 8 in game
    bool serverRunning;   // sv_running: a server runs in this process
    bool localServer;     // connected to that server (cls.servername "localhost")
    bool toujane;         // mapname mp_toujane
    bool ownRecordServer; // the record server recordstart started (devmap mp_toujane), still up
    int otherHumans;      // connected clients that are neither the loopback host nor bots; -1 unknown
    int hostClient;       // client number of the loopback host, -1 none
};

static bool svRunning() {
    dvar_t* d = *(dvar_t**)VAR_SV_RUNNING_DVAR;
    return d && d->current.boolean;
}

static void readServerView(ServerView& v) {
    v.clientState = *(volatile int*)VAR_CLIENT_STATE;
    v.serverRunning = svRunning();
    v.localServer = v.serverRunning && _stricmp((const char*)VAR_CLS_SERVERNAME, "localhost") == 0;
    v.toujane = _stricmp(dvarStr("mapname"), BENCH_MAP) == 0;
    v.ownRecordServer = g_own == OS_UP && v.serverRunning && v.toujane && cheatsOn();
    v.otherHumans = -1;
    v.hostClient = -1;
    if (!v.serverRunning || !engineOk()) return;
    char* clients = *(char**)VAR_SVS_CLIENTS;
    dvar_t* maxc = *(dvar_t**)VAR_SV_MAXCLIENTS_DVAR;
    if (!clients || !maxc) return;
    int n = maxc->current.integer;
    if (n < 0) n = 0;
    if (n > 64) n = 64;
    int others = 0;
    for (int i = 0; i < n; i++) {
        const char* cl = clients + (size_t)i * CLIENT_T_SIZE;
        if (*(const int*)(cl + CLIENT_T_STATE) < 2) continue;   // free or zombie slot
        int type = *(const int*)(cl + CLIENT_T_ADR_TYPE);
        if (type == NA_LOOPBACK) {
            if (v.hostClient < 0) v.hostClient = i;
        } else if (type != NA_BOT) {
            others++;
        }
    }
    v.otherHumans = others;
}

// What recordstart does in a given situation (pure: covered by the self-test).
//   busy (a session is starting or recording)                       -> refused: busy
//   main menu, no server                                            -> start the own record server
//   main menu while a server is still starting                      -> refused: still starting
//   connected to someone else's server (or connecting to one)       -> refused: someone else's server
//   own listen server with other human players (or unknown)         -> refused: other players (cheats safety)
//   own listen server, still loading                                -> refused: still starting
//   own record server (devmap mp_toujane, cheats from devmap)       -> record here, from the fixed start
//   own listen server with nobody else, any map / gametype          -> restart it as the own record server
//     (Peter's own Toujane match: client 8, server 1, local 1, mp_toujane, own record server 0, other players 0)
enum RecordStartAction { RS_START_SERVER, RS_RECORD_HERE, RS_RESTART_SERVER, RS_REFUSE_BUSY, RS_REFUSE_STARTING,
                         RS_REFUSE_REMOTE, RS_REFUSE_PLAYERS };
static RecordStartAction decideRecordStart(const ServerView& v, bool busy) {
    if (busy) return RS_REFUSE_BUSY;
    if (v.clientState <= 1) return v.serverRunning ? RS_REFUSE_STARTING : RS_START_SERVER;   // main menu
    if (!v.localServer) return RS_REFUSE_REMOTE;                    // someone else's server (or connecting to one)
    if (v.otherHumans != 0) return RS_REFUSE_PLAYERS;               // hosting with other players (or unknown)
    if (v.clientState != CLIENT_STATE_ACTIVE) return RS_REFUSE_STARTING;
    if (v.ownRecordServer && v.toujane) return RS_RECORD_HERE;
    return RS_RESTART_SERVER;                                       // the player's own match, nobody else on it
}
static const char* recordStartActionName(RecordStartAction a) {
    switch (a) {
        case RS_START_SERVER: return "start own record server";
        case RS_RECORD_HERE: return "record on the own record server";
        case RS_RESTART_SERVER: return "restart as the own record server (own listen server, nobody else on it)";
        case RS_REFUSE_BUSY: return "refused: busy";
        case RS_REFUSE_STARTING: return "refused: server still starting";
        case RS_REFUSE_REMOTE: return "refused: connected to another server";
        default: return "refused: hosting a server with other players";
    }
}

// Where the fixed start may run (pure): only the listen server of this process, nobody else on it, mp_toujane.
enum FixedStartVerdict { FS_OK, FS_REMOTE, FS_UNKNOWN, FS_PLAYERS, FS_MAP };
static FixedStartVerdict checkFixedStart(const ServerView& v) {
    if (!v.serverRunning || !v.localServer) return FS_REMOTE;
    if (v.otherHumans < 0 || v.hostClient < 0) return FS_UNKNOWN;
    if (v.otherHumans > 0) return FS_PLAYERS;
    if (!v.toujane) return FS_MAP;
    return FS_OK;
}
static const char* fixedStartWhy(FixedStartVerdict f) {
    switch (f) {
        case FS_OK: return "ok";
        case FS_REMOTE: return "not on the local listen server of this game (remote server)";
        case FS_UNKNOWN: return "local server state unknown";
        case FS_PLAYERS: return "other players are on the server";
        default: return "the map is not mp_toujane";
    }
}

// The listen host's own game client (g_entities[client].client, gclient_t*), NULL if there is none.
static void* hostGclient() {
    if (g_hostClient < 0 || g_hostClient >= 64) return NULL;
    return *(void**)(VAR_G_ENTITIES + (uintptr_t)g_hostClient * GENTITY_SIZE + 0x158);
}

// setviewpos leaves EF_TELEPORT_BIT (ps.eFlags bit 1, gclient + 0xA0) set; while it is on, client movement input is
// not applied to the predicted player (he stands still). Cleared every settle frame after the teleport.
static void clearTeleportBit() {
    void* cl = hostGclient();
    if (cl) *(int*)((uintptr_t)cl + 0xa0) &= ~2;
}

// Server-side pose of the listen host: ps.origin and the view angles the server uses
// (SHORT2ANGLE(pers.cmd.angles + delta_angles)), in -180..180.
struct ServerPose { float origin[3]; float view[3]; };
static float shortToAngle(int s) {
    float a = (float)((s & 0xffff) * (360.0 / 65536.0));
    return a > 180.0f ? a - 360.0f : a;
}
static bool readServerPose(ServerPose& p) {
    if (!engineOk()) return false;
    void* gc = hostGclient();
    if (!gc) return false;
    const float* o = (const float*)((uintptr_t)gc + GC_PS_ORIGIN);
    const int* cmdA = (const int*)((uintptr_t)gc + GC_PERS_CMD_ANGLES);
    const int* delta = (const int*)((uintptr_t)gc + GC_DELTA_ANGLES);
    for (int i = 0; i < 3; i++) {
        p.origin[i] = o[i];
        p.view[i] = shortToAngle(cmdA[i] + delta[i]);
    }
    return true;
}

// ps.commandTime: the serverTime of the last usercmd the server ran for the listen host
static bool serverCommandTime(int* t) {
    if (!engineOk()) return false;
    void* gc = hostGclient();
    if (!gc) return false;
    *t = *(const int*)gc;
    return true;
}

static int currentWeapon() {
    void* gc = hostGclient();
    return gc ? *(const int*)((uintptr_t)gc + GC_PS_WEAPON) : 0;
}
// ammo + clip of one weapon of the listen host (what the getammocount script method returns), -1 if unknown
static int weaponAmmoTotal(int weapon) {
    if (!engineOk() || weapon <= 0 || weapon >= 128) return -1;
    void* gc = hostGclient();
    if (!gc) return -1;
    const char* def = ((const char* const*)VAR_BG_WEAPONDEFS)[weapon];
    if (!def) return -1;
    int ai = *(const int*)(def + WEAPDEF_AMMO_INDEX);
    int ci = *(const int*)(def + WEAPDEF_CLIP_INDEX);
    if (ai < 0 || ai >= 128 || ci < 0 || ci >= 128) return -1;
    return *(const int*)((uintptr_t)gc + GC_AMMO + ai * 4) + *(const int*)((uintptr_t)gc + GC_AMMOCLIP + ci * 4);
}

// ---------------------------------------------------------------- player messages
// The engine's own centre line (what iprintlnbold shows), called on the client: works on any server, only in a map
// (the cgame draws it). False when it could not be shown (main menu, loading): the console line is all there is then.
static bool centerPrint(const char* text) {
    if (!engineOk() || *(volatile int*)VAR_CLIENT_STATE != CLIENT_STATE_ACTIVE) return false;
    if (!*(void* volatile*)VAR_CG_BOLDMSG_DVAR || !*(void* volatile*)VAR_CON_MSG_DVAR) return false;
    const uintptr_t fn = FN_CG_BOLDGAMEMESSAGE;
    __asm {
        mov ecx, text
        call fn
    }
    log_info("bench: on screen: %s", text);
    return true;
}

// One line for the player in the console (and console_mp.log); cod2online.log gets it once (log_quiet: no second
// "CoD2Online:" copy in the console).
static void say(const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);
    Com_Printf("%s\n", msg);
    log_quiet("%s", msg);
}

// A result the player must see: `screen` in the centre of the screen (in a map) and `console` in the console.
static void tell(const char* screen, const char* consoleFmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, consoleFmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, consoleFmt, ap);
    va_end(ap);
    say("%s", msg);
    centerPrint(screen);
}

// Where the recordings are, as the player knows the folder.
static void friendlyBenchDir(char* out, size_t cap) {
    if (strcmp(paths::homeSource(), "FOLDERID_Documents") == 0)
        _snprintf_s(out, cap, _TRUNCATE, "Documents/My Games/CoD2-Online/bench");
    else
        _snprintf_s(out, cap, _TRUNCATE, "%s\\bench", paths::home());
}

// ---------------------------------------------------------------- g_gametype for the record server
// The record server is team deathmatch. g_gametype is set to tdm through the dvar API (source "code": no latching,
// no console line) right before devmap, and the player's own value is put back as soon as the server runs (the game
// read its gametype at G_InitGame), so a saved config never holds our value.
static std::string g_savedGametype;
static bool g_gametypeChanged = false;

static void setRecordGametype() {
    dvar_t* d = Dvar_FindVar("g_gametype");
    if (!d || d->type != 7 || !d->current.string) return;
    if (_stricmp(d->current.string, "tdm") == 0) return;
    g_savedGametype = d->current.string;
    Dvar_SetString(d, "tdm");
    g_gametypeChanged = true;
    log_info("recordstart: g_gametype %s -> tdm for the record server", g_savedGametype.c_str());
}
static void restoreGametype() {
    if (!g_gametypeChanged) return;
    g_gametypeChanged = false;
    dvar_t* d = Dvar_FindVar("g_gametype");
    if (d && d->type == 7) Dvar_SetString(d, g_savedGametype.c_str());
    log_info("recordstart: g_gametype restored to %s (the player's own setting)", g_savedGametype.c_str());
}

// ---------------------------------------------------------------- fixed start
static std::vector<std::string> g_fixedQueue;
static double g_fixedNextMs = 0;
static double g_fixedLastSentMs = 0;
static int g_fixedFramesSince = 0;
static bool g_settleTimerStarted = false;
static double g_settleTimerStartMs = 0;

static void fixedQueuePush(const char* fmt, ...) {
    char cmd[192];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(cmd, sizeof(cmd), _TRUNCATE, fmt, ap);
    va_end(ap);
    g_fixedQueue.push_back(cmd);
}

// Sends the next queued fixed start command (one per 350 ms: several client->server commands in the same frame were
// not all applied). True while commands are still queued.
static bool fixedQueueTick(double now) {
    if (g_fixedQueue.empty()) return false;
    if (now >= g_fixedNextMs) {
        const std::string& cmd = g_fixedQueue.front();
        log_info("bench: fixed start cmd: %s", cmd.c_str());
        cbuf("%s", cmd.c_str());
        g_fixedQueue.erase(g_fixedQueue.begin());
        g_fixedNextMs = now + 350.0;
        g_fixedLastSentMs = now;
        g_fixedFramesSince = 0;
    }
    return true;
}

// sv_cheats back to its old value once the server has run the last fixed start command (0.5 s and 5 frames after it
// was sent).
static void maybeRestoreCheats(double now) {
    if (g_cheatsPoked && g_fixedQueue.empty() && now - g_fixedLastSentMs >= 500.0 && g_fixedFramesSince >= 5)
        restoreCheats("after the fixed start");
}

static bool currentWeaponMatchesFixed() {
    void* client = hostGclient();
    if (!client) return false;
    int cur = *(int*)((uintptr_t)client + GC_PS_WEAPON);
    if (cur <= 0) return false;
    uintptr_t expected = 0;
    const char* w = FIXED_WEAPON;
    const uintptr_t fn = 0x00513b70;     // name -> weapon def pointer
    __asm {
        pushad
        mov eax, w
        call fn
        mov expected, eax
        popad
    }
    uintptr_t current = 0x005D9F80 + (uintptr_t)cur * 0x2c;
    return expected != 0 && current == expected;
}

// Where the fixed start puts the player, and the view the player is held at until the run starts.
//  - nominal (scripted bench, recordstart, replays of version 1/2 recordings): setviewpos 921 1646 216 yaw 0 (the VIEW
//    position: the engine puts the feet at z - ps.viewheight + 1), view angles (0, 0, 0);
//  - a version 3 recording's replay: the recording's own start pose (startpose line: the server's feet origin and view
//    yaw when the recording began) and hold angles that give the replay the recording's delta_angles, so every recorded
//    usercmd angle means the same view (targetFromRecording).
struct FixedTarget {
    bool fromRecording;
    float x, y, z;          // nominal: setviewpos view position; from a recording: the feet (ps.origin)
    float yaw;              // setviewpos yaw (server view yaw right after the teleport)
    float holdView[3];      // client view angles held from the fixed start until the run starts
    int holdCmd[3];         // usercmd angles held in that time (16-bit)
};
static FixedTarget g_target = {false, START_X, START_Y, START_Z, START_YAW, {START_PITCH, START_YAW, 0.0f}, {0, 0, 0}};
static float g_targetView[3] = {START_X, START_Y, START_Z};   // where the fixed start check expects the camera

static int angleToShort(float a) { return ((int)(a * 65536.0f / 360.0f)) & 0xffff; }   // ANGLE2SHORT (CL_CreateCmd)
static float shortToDeg(int s) {
    float a = (float)((s & 0xffff) * (360.0 / 65536.0));
    return a > 180.0f ? a - 360.0f : a;
}

static void nominalTarget(FixedTarget& t) {
    t.fromRecording = false;
    t.x = START_X; t.y = START_Y; t.z = START_Z;
    t.yaw = START_YAW;
    t.holdView[0] = START_PITCH; t.holdView[1] = START_YAW; t.holdView[2] = 0.0f;
    for (int i = 0; i < 3; i++) t.holdCmd[i] = angleToShort(t.holdView[i]);
}

// ---------------------------------------------------------------- holding the player still (pure part: self-test)
// From the fixed start until the run (recording, replay loop, scripted phases) starts, the player's own input is
// dropped in the CL_CreateCmd output: no movement, no buttons (fire, ADS, jump, crouch, prone), the view held at the
// hold angles. Without it the player could walk away from the start during the settle (Peter's recording on 0.2.27:
// 72 units between the teleport and the 'Recording' line), and the recording began somewhere else than its header said.
// True when the usercmd had player input.
static bool holdCmd(UserCmd* cmd, const int hold[3]) {
    bool input = cmd->forwardmove != 0 || cmd->rightmove != 0 || cmd->buttons != 0 ||
                 (cmd->angles[0] & 0xffff) != hold[0] || (cmd->angles[1] & 0xffff) != hold[1] ||
                 (cmd->angles[2] & 0xffff) != hold[2];
    cmd->forwardmove = 0;
    cmd->rightmove = 0;
    cmd->buttons = 0;
    for (int i = 0; i < 3; i++) cmd->angles[i] = hold[i];
    return input;
}
static int g_holdInputCmds = 0;          // usercmds with player input dropped since the last fixed start
static bool g_testSettleInput = false;   // COD2O_BENCH_TEST_SETTLE_INPUT=1 (tests): pretend the player walks, fires and
                                         // turns during the hold, so a test can show that none of it gets through

// Queues the fixed start. Refused (false: nothing sent, no cheats, no teleport) unless this process hosts the listen
// server the player is on, nobody else is on it and the map is mp_toujane.
//
// The player is held still at the hold angles from here on (onUserCmd): setviewpos sets delta_angles = its angles - the
// last usercmd angles the server ran, so with the usercmd at the hold angles the view is exactly the start view in
// every run (and a recording's usercmd angles mean the same in its replay).
static bool sendFixedStart() {
    ServerView v;
    readServerView(v);
    FixedStartVerdict fv = engineOk() ? checkFixedStart(v) : FS_UNKNOWN;
    if (fv != FS_OK) {
        log_error("bench: fixed start refused: %s; no cheats, no teleport", fixedStartWhy(fv));
        return false;
    }
    g_hostClient = v.hostClient;
    const char* cheatsNote = cheatsForFixedStart();
    g_fixedQueue.clear();
    fixedQueuePush("give %s", FIXED_WEAPON);
    fixedQueuePush("give ammo");
    if (g_target.fromRecording) {
        // setviewpos takes the view position: feet + ps.viewheight (the engine adds 1 unit, the player then stands on
        // the ground where the recording began)
        float vh = 60.0f;
        void* gc = hostGclient();
        if (gc) {
            float h = *(const float*)((uintptr_t)gc + GC_VIEWHEIGHT);
            if (h > 1.0f && h < 100.0f) vh = h;
        }
        g_targetView[0] = g_target.x; g_targetView[1] = g_target.y; g_targetView[2] = g_target.z + vh;
        fixedQueuePush("setviewpos %.2f %.2f %.2f %.2f", g_target.x, g_target.y, g_target.z + vh, g_target.yaw);
        log_info("bench: fixed start: team allies (join menu), weapon %s, ammo full, setviewpos %.2f %.2f %.2f yaw %.2f = "
                 "the recording's start pose (feet %.2f %.2f %.2f, viewheight %.1f; hold angles %d %d %d) (%s; local "
                 "listen server, host client %d, no other players)", FIXED_WEAPON, g_target.x, g_target.y,
                 g_target.z + vh, g_target.yaw, g_target.x, g_target.y, g_target.z, vh, g_target.holdCmd[0],
                 g_target.holdCmd[1], g_target.holdCmd[2], cheatsNote, v.hostClient);
    } else {
        g_targetView[0] = START_X; g_targetView[1] = START_Y; g_targetView[2] = START_Z;
        fixedQueuePush("setviewpos %.0f %.0f %.0f %.0f", START_X, START_Y, START_Z, START_YAW);
        log_info("bench: fixed start: team allies (join menu), weapon %s, ammo full, setviewpos %.0f %.0f %.0f yaw %.0f (%s; "
                 "local listen server, host client %d, no other players)",
                 FIXED_WEAPON, START_X, START_Y, START_Z, START_YAW, cheatsNote, v.hostClient);
    }
    g_fixedNextMs = lastQpcMs() + 200.0;   // the start angles reach the server first
    g_fixedLastSentMs = lastQpcMs();
    g_fixedFramesSince = 0;
    g_settleTimerStarted = false;
    g_holdInputCmds = 0;
    setViewAngles(g_target.holdView[0], g_target.holdView[1], g_target.holdView[2]);
    return true;
}

// ---------------------------------------------------------------- record / replay file
// Text file bench\<name>.rec. Frame lines (unchanged since version 1):
//   i dt_ms serverTime_delta_ms viewPitch viewYaw viewRoll cmdA0 cmdA1 cmdA2 buttons fwd right b8 b9 b1a b1b
// Version 2 adds header lines with what the recording did, so a replay can compare itself with it:
//   duration <server ms> <wall ms>, presses <attack presses the server ran>, shots <ammo used, -1 unknown>,
//   end <x y z> <pitch yaw roll> <ms> (the player's server position and view angles when the recording stopped, and
//   the server time they belong to in ms since the first recorded frame).
// Version 1 files still load (no comparison values).
// Version 3 adds the pose the recording really started from, so its replay can start there:
//   startpose <x y z> <pitch yaw roll> <d0 d1 d2>: the player's server position (feet) and view angles when the first
//   usercmd was recorded, and ps.delta_angles then (16-bit units). The "start" line keeps the nominal fixed start.
// Version 1 and 2 files replay from the nominal fixed start as before.
constexpr int REC_VERSION = 3;

struct RecFrame {
    float dtMs;
    int sdt;             // cmd serverTime delta since the previous frame (ms)
    float vpitch, vyaw, vroll;
    int a[3];
    int buttons;
    int fwd, right;
    int b8, b9, b1a, b1b;
};

struct RecInfo {
    int version;
    int gameMs;          // -1 unknown
    double wallMs;       // -1 unknown
    int presses;         // -1 unknown
    int shots;           // -1 unknown
    bool haveEnd;
    float end[6];        // x y z pitch yaw roll
    int endAtMs;         // server time of that pose, ms since the first recorded frame (-1 unknown)
    bool haveStart;      // version 3: the pose the recording started from
    float start[6];      // x y z (feet) pitch yaw roll (server view)
    bool haveStartDelta;
    int startDelta[3];   // ps.delta_angles then (16-bit)
};

static std::vector<RecFrame> g_rec;
static RecInfo g_recInfo = {};

static void recInfoUnknown(RecInfo& info) {
    info = RecInfo{};
    info.gameMs = -1;
    info.wallMs = -1;
    info.presses = -1;
    info.shots = -1;
    info.endAtMs = -1;
}

// One header line of a .rec file (pure: covered by the self-test). True if the line was a header line.
static bool parseRecHeaderLine(const char* line, int* version, int* frames, RecInfo& info) {
    if (strncmp(line, "cod2o-bench-rec ", 16) == 0) { *version = atoi(line + 16); return true; }
    if (strncmp(line, "frames ", 7) == 0) { *frames = atoi(line + 7); return true; }
    if (strncmp(line, "duration ", 9) == 0) {
        int g = -1;
        double w = -1;
        if (sscanf_s(line + 9, "%d %lf", &g, &w) == 2) { info.gameMs = g; info.wallMs = w; }
        return true;
    }
    if (strncmp(line, "presses ", 8) == 0) { info.presses = atoi(line + 8); return true; }
    if (strncmp(line, "shots ", 6) == 0) { info.shots = atoi(line + 6); return true; }
    if (strncmp(line, "end ", 4) == 0) {
        float e[6];
        int at = -1;
        int n = sscanf_s(line + 4, "%f %f %f %f %f %f %d", &e[0], &e[1], &e[2], &e[3], &e[4], &e[5], &at);
        if (n >= 6) {
            memcpy(info.end, e, sizeof(e));
            info.haveEnd = true;
            info.endAtMs = n == 7 ? at : -1;
        }
        return true;
    }
    if (strncmp(line, "startpose ", 10) == 0) {
        float s[6];
        int d[3];
        int n = sscanf_s(line + 10, "%f %f %f %f %f %f %d %d %d", &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &d[0],
                         &d[1], &d[2]);
        if (n >= 6) {
            memcpy(info.start, s, sizeof(s));
            info.haveStart = true;
        }
        if (n == 9) {
            for (int i = 0; i < 3; i++) info.startDelta[i] = d[i] & 0xffff;
            info.haveStartDelta = true;
        }
        return true;
    }
    if (strncmp(line, "map ", 4) == 0 || strncmp(line, "start ", 6) == 0 || line[0] == '#' || line[0] == '\n' ||
        line[0] == '\r' || line[0] == 0)
        return true;
    return false;
}

// The fixed start of a version 3 recording's replay (pure: covered by the self-test). setviewpos sets
// delta_angles = ANGLE2SHORT(0, yaw, 0) - the usercmd angles the server ran last; holding the usercmd at
// ANGLE2SHORT(0, yaw, 0) - the recorded delta_angles gives the replay the recording's delta_angles.
static void targetFromRecording(const RecInfo& info, FixedTarget& t) {
    t.fromRecording = true;
    t.x = info.start[0]; t.y = info.start[1]; t.z = info.start[2];
    t.yaw = info.start[4];
    const int tele[3] = {0, angleToShort(t.yaw), 0};
    for (int i = 0; i < 3; i++) {
        int d = info.haveStartDelta ? info.startDelta[i] : 0;
        t.holdCmd[i] = (tele[i] - d) & 0xffff;
        t.holdView[i] = shortToDeg(t.holdCmd[i]);
    }
}

static bool writeRec(const char* tag, const RecInfo& info) {
    char file[MAX_PATH], path[MAX_PATH];
    _snprintf_s(file, sizeof(file), _TRUNCATE, "%s.rec", tag);
    benchPath(file, path, sizeof(path));
    FILE* f = NULL;
    if (fopen_s(&f, path, "w") || !f) {
        log_error("bench: cannot write %s", path);
        return false;
    }
    fprintf(f, "cod2o-bench-rec %d\n", REC_VERSION);
    fprintf(f, "map %s\n", BENCH_MAP);
    fprintf(f, "start %.2f %.2f %.2f %.2f %.2f\n", START_X, START_Y, START_Z, START_YAW, START_PITCH);
    fprintf(f, "duration %d %.1f\n", info.gameMs, info.wallMs);
    fprintf(f, "presses %d\n", info.presses);
    fprintf(f, "shots %d\n", info.shots);
    if (info.haveEnd)
        fprintf(f, "end %.2f %.2f %.2f %.2f %.2f %.2f %d\n", info.end[0], info.end[1], info.end[2], info.end[3],
                info.end[4], info.end[5], info.endAtMs);
    if (info.haveStart)
        fprintf(f, "startpose %.2f %.2f %.2f %.2f %.2f %.2f %d %d %d\n", info.start[0], info.start[1], info.start[2],
                info.start[3], info.start[4], info.start[5], info.startDelta[0], info.startDelta[1],
                info.startDelta[2]);
    fprintf(f, "frames %d\n", (int)g_rec.size());
    fprintf(f, "# i dt_ms serverTime_delta_ms viewPitch viewYaw viewRoll cmdA0 cmdA1 cmdA2 buttons fwd right b8 b9 b1a b1b\n");
    for (size_t i = 0; i < g_rec.size(); i++) {
        const RecFrame& r = g_rec[i];
        fprintf(f, "%d %.3f %d %.4f %.4f %.4f %d %d %d %d %d %d %d %d %d %d\n", (int)i, r.dtMs, r.sdt, r.vpitch,
                r.vyaw, r.vroll, r.a[0], r.a[1], r.a[2], r.buttons, r.fwd, r.right, r.b8, r.b9, r.b1a, r.b1b);
    }
    bool ok = !ferror(f);
    fclose(f);
    if (!ok) {
        log_error("bench: writing %s failed", path);
        return false;
    }
    log_info("bench: recorded %d frames to %s", (int)g_rec.size(), path);
    return true;
}

static bool readRec(const char* tag, int* outCount) {
    g_rec.clear();
    recInfoUnknown(g_recInfo);
    char file[MAX_PATH], path[MAX_PATH];
    _snprintf_s(file, sizeof(file), _TRUNCATE, "%s.rec", tag);
    benchPath(file, path, sizeof(path));
    FILE* f = NULL;
    if (fopen_s(&f, path, "r") || !f) {
        log_error("bench: cannot open recording %s", path);
        return false;
    }
    char line[512];
    int version = 0, frames = -1;
    while (fgets(line, sizeof(line), f)) {
        if (parseRecHeaderLine(line, &version, &frames, g_recInfo)) continue;
        RecFrame r = {};
        int idx = 0;
        if (sscanf_s(line, "%d %f %d %f %f %f %d %d %d %d %d %d %d %d %d %d", &idx, &r.dtMs, &r.sdt, &r.vpitch,
                     &r.vyaw, &r.vroll, &r.a[0], &r.a[1], &r.a[2], &r.buttons, &r.fwd, &r.right, &r.b8, &r.b9,
                     &r.b1a, &r.b1b) == 16)
            g_rec.push_back(r);
    }
    fclose(f);
    g_recInfo.version = version;
    if (version < 1 || version > REC_VERSION || frames < 0 || (int)g_rec.size() != frames || g_rec.empty()) {
        log_error("bench: bad recording %s (version %d, frames %d, read %d)", path, version, frames, (int)g_rec.size());
        return false;
    }
    if (outCount) *outCount = (int)g_rec.size();
    log_info("bench: loaded recording %s (version %d, %d frames)", path, version, (int)g_rec.size());
    return true;
}

// ---------------------------------------------------------------- time-based playback (pure: covered by the self-test)
// The timeline. The server runs a usercmd only when its serverTime is newer than the last one it ran (SV_UserMove,
// exe 0x004562D6), so recorded frames with a serverTime delta of 0 never reached the game: the timeline is frame 0
// plus every frame with a delta > 0, at its accumulated server time (ms since the first recorded frame). Frame k
// covers the server time (t[k-1], t[k]].
struct PlayFrame {
    int t;
    RecFrame f;
};

static void buildPlayback(const std::vector<RecFrame>& rec, std::vector<PlayFrame>& out) {
    out.clear();
    int t = 0;
    for (size_t i = 0; i < rec.size(); i++) {
        if (i > 0) {
            if (rec[i].sdt <= 0) continue;
            t += rec[i].sdt;
        }
        PlayFrame p;
        p.t = t;
        p.f = rec[i];
        out.push_back(p);
    }
}

static int countPresses(const std::vector<PlayFrame>& play, int bit) {
    int n = 0, prev = 0;
    for (const PlayFrame& p : play) {
        int on = (int)(((unsigned)p.f.buttons >> bit) & 1u);
        if (on && !prev) n++;
        prev = on;
    }
    return n;
}

static int lerpShortAngle(int a, int b, double frac) {
    int d = ((b - a + 32768) & 0xffff) - 32768;   // shortest way round in 1/65536 turns
    return (a + (int)floor(d * frac + 0.5)) & 0xffff;
}
static float lerpAngle(float a, float b, double frac) {
    return (float)(a + remainder((double)b - (double)a, 360.0) * frac);
}

struct ReplayOut {
    int buttons;
    int a[3];
    float view[3];
    int fwd, right, b8, b9, b1a, b1b;
    int attackPresses;   // presses of the attack button that start in this output
    bool done;           // the whole recording has been played
};

// Gives the input in effect at a server time `clock` (ms since the first recorded frame), for one replay usercmd:
//  - movement (forward/right) and the other bytes from the recorded frame covering that time;
//  - view and usercmd angles interpolated between the two recorded frames around it (the shortest way round);
//  - every recorded button press exactly once: presses are counted when their frame's time has passed; a pending
//    press is delivered on the next output (after a one-output release if the button is still down), so a tap that
//    fits inside one replay frame is not lost and a double tap is not merged; held buttons follow the recording, so
//    holds last their recorded duration;
//  - the weapon bytes (b8, b9): every recorded change once, in order.
// done: the clock reached the end of the recording and nothing is pending.
struct ReplayCursor {
    const std::vector<PlayFrame>* play = NULL;
    int next = 0;
    int pending[32] = {};
    unsigned outButtons = 0;
    std::vector<int> q8, q9;
    int out8 = 0, out9 = 0;

    void reset(const std::vector<PlayFrame>* p) {
        play = p;
        next = 0;
        memset(pending, 0, sizeof(pending));
        outButtons = 0;
        q8.clear();
        q9.clear();
        out8 = out9 = 0;
    }
    int durationMs() const { return play && !play->empty() ? play->back().t : 0; }

    int cover(int clock) const {
        const std::vector<PlayFrame>& P = *play;
        int n = (int)P.size();
        if (clock <= 0 || n == 1) return 0;
        if (clock >= P[n - 1].t) return n - 1;
        int lo = 1, hi = n - 1;   // first frame with t >= clock
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (P[mid].t >= clock) hi = mid;
            else lo = mid + 1;
        }
        return lo;
    }

    void tick(int clock, ReplayOut& o) {
        o = ReplayOut{};
        const std::vector<PlayFrame>& P = *play;
        int n = (int)P.size();
        if (n == 0) {
            o.done = true;
            return;
        }
        int k = cover(clock);
        for (; next <= k; next++) {
            const RecFrame& cur = P[next].f;
            unsigned prevButtons = next > 0 ? (unsigned)P[next - 1].f.buttons : 0u;
            unsigned rise = (unsigned)cur.buttons & ~prevButtons;
            for (int b = 0; b < 32; b++)
                if ((rise >> b) & 1u) pending[b]++;
            if (next == 0 || cur.b8 != P[next - 1].f.b8) q8.push_back(cur.b8);
            if (next == 0 || cur.b9 != P[next - 1].f.b9) q9.push_back(cur.b9);
        }
        const RecFrame& f = P[k].f;
        unsigned out = 0;
        bool anyPending = false;
        for (int b = 0; b < 32; b++) {
            unsigned mask = 1u << b;
            bool prev = (outButtons & mask) != 0, want = ((unsigned)f.buttons & mask) != 0, on;
            if (pending[b] > 0) {
                if (prev) {
                    on = false;          // release first: the pending press must be a new press
                } else {
                    on = true;
                    pending[b]--;
                }
            } else {
                on = want;
            }
            if (on) out |= mask;
            if (b == 0 && on && !prev) o.attackPresses++;
            if (pending[b] > 0) anyPending = true;
        }
        outButtons = out;
        o.buttons = (int)out;
        if (k == 0 || clock >= P[k].t) {
            for (int i = 0; i < 3; i++) o.a[i] = f.a[i] & 0xffff;
            o.view[0] = f.vpitch; o.view[1] = f.vyaw; o.view[2] = f.vroll;
        } else {
            const RecFrame& p = P[k - 1].f;
            double frac = (double)(clock - P[k - 1].t) / (double)(P[k].t - P[k - 1].t);
            for (int i = 0; i < 3; i++) o.a[i] = lerpShortAngle(p.a[i], f.a[i], frac);
            o.view[0] = lerpAngle(p.vpitch, f.vpitch, frac);
            o.view[1] = lerpAngle(p.vyaw, f.vyaw, frac);
            o.view[2] = lerpAngle(p.vroll, f.vroll, frac);
        }
        o.fwd = f.fwd; o.right = f.right; o.b1a = f.b1a; o.b1b = f.b1b;
        if (!q8.empty()) { out8 = q8.front(); q8.erase(q8.begin()); }
        if (!q9.empty()) { out9 = q9.front(); q9.erase(q9.begin()); }
        o.b8 = out8;
        o.b9 = out9;
        o.done = clock >= P[n - 1].t && !anyPending && q8.empty() && q9.empty();
    }
};

// ---------------------------------------------------------------- frame observer (Present, any thread)
// frameMs: interval between Present calls (render thread); presentMs: inside the real Present; gameMs: main-thread
// frame-start interval completed since the previous Present (0 if none); paceMs: Wine vsync pacing wait (0 otherwise).
static void frameObserver(double frameMs, double presentMs, double gameMs, double paceMs) {
    if (frameMs <= 0 || frameMs >= 5000 || presentMs < 0) return;
    benchLock();
    if (g_state == ST_RUN && g_curPhase >= 0 && g_curPhase < (int)g_phaseFrames.size()) {
        g_phaseFrames[g_curPhase].push_back((float)frameMs);
        g_phasePresent[g_curPhase].push_back((float)presentMs);
        FrameRec r;
        g_timeMs += frameMs;
        r.tMs = (float)g_timeMs;
        r.phase = (uint8_t)g_curPhase;
        r.frameMs = (float)frameMs;
        r.presentMs = (float)presentMs;
        r.gameMs = (float)gameMs;
        r.paceMs = (float)paceMs;
        g_frames.push_back(r);
        if (gameMs > 0 && gameMs < 5000) g_gameAll.push_back((float)gameMs);
        g_secFrames.push_back((float)frameMs);
        g_secPresent.push_back((float)presentMs);
    }
    benchUnlock();
}

// ---------------------------------------------------------------- input hook: record + replay
static double g_recLastMs = 0;
static bool g_recHaveLast = false;
static int g_recLastServerTime = 0;
static int g_recFirstServerTime = 0;

// Version 3: the pose the recording really starts from (beginRecording, right before its first usercmd).
static bool g_recStartHave = false;
static ServerPose g_recStartPose = {};
static int g_recStartDelta[3] = {0, 0, 0};

static bool readDeltaAngles(int d[3]) {
    if (!engineOk()) return false;
    void* gc = hostGclient();
    if (!gc) return false;
    const int* p = (const int*)((uintptr_t)gc + GC_DELTA_ANGLES);
    for (int i = 0; i < 3; i++) d[i] = p[i] & 0xffff;
    return true;
}

static float angleDiff(float a, float b) {
    float d = fmodf(a - b, 360.0f);
    if (d > 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return fabsf(d);
}

static void captureRecordStart() {
    g_recStartHave = readServerPose(g_recStartPose) && readDeltaAngles(g_recStartDelta);
    if (!g_recStartHave) {
        log_error("bench: recording start pose unknown (no server state of the listen host); the replay uses the fixed "
                  "start");
        return;
    }
    const ServerPose& p = g_recStartPose;
    float off = hypotf(p.origin[0] - g_targetView[0], p.origin[1] - g_targetView[1]);
    log_info("bench: recording start pose: server origin (%.2f %.2f %.2f) view pitch %.2f yaw %.2f roll %.2f, "
             "delta_angles %d %d %d; %.2f units from the fixed start (%.0f %.0f); player input held back during the "
             "fixed start: %d usercmd(s)", p.origin[0], p.origin[1], p.origin[2], p.view[0], p.view[1], p.view[2],
             g_recStartDelta[0], g_recStartDelta[1], g_recStartDelta[2], off, g_targetView[0], g_targetView[1],
             g_holdInputCmds);
}

static void recordCmd(UserCmd* cmd) {
    RecFrame r = {};
    double now = lastQpcMs();
    r.dtMs = g_recHaveLast ? (float)(now - g_recLastMs) : 0.0f;
    if (r.dtMs < 0) r.dtMs = 0;
    r.sdt = g_recHaveLast ? cmd->serverTime - g_recLastServerTime : 0;
    if (r.sdt < 0) r.sdt = 0;
    if (!g_recHaveLast) g_recFirstServerTime = cmd->serverTime;
    g_recLastMs = now;
    g_recHaveLast = true;
    g_recLastServerTime = cmd->serverTime;
    const float* va = (const float*)VAR_CL_VIEWANGLES;
    r.vpitch = va[0]; r.vyaw = va[1]; r.vroll = va[2];
    r.a[0] = cmd->angles[0]; r.a[1] = cmd->angles[1]; r.a[2] = cmd->angles[2];
    r.buttons = cmd->buttons;
    r.fwd = cmd->forwardmove; r.right = cmd->rightmove;
    r.b8 = cmd->b8; r.b9 = cmd->b9; r.b1a = cmd->b1a; r.b1b = cmd->b1b;
    g_rec.push_back(r);
    if (g_rec.size() >= 400000) g_recordEnabled = false;   // safety cap (over an hour at 100 fps)
}

// replay state
static std::vector<PlayFrame> g_play;
static ReplayCursor g_cursor;
static int g_playPresses = 0;            // attack presses in the timeline
static int g_replayLoop = 0;
static bool g_replayInputDone = false;
static bool g_replayPaused = false;      // loop 2+: the fixed start is being re-applied (benchFrame drives it)
static bool g_loopSettleStarted = false;
static double g_loopSettleStartMs = 0;
static bool g_tickStarted = false;
static int g_tickS0 = 0, g_tickLastS = 0, g_tickClock = 0;
static double g_loopWallStartMs = 0;
static double g_loopBaseMs = 0;          // server ms of the finished loops (per-second lines)
static ReplayOut g_lastOut = {};
static bool g_haveLastOut = false;
static int g_loopPresses = 0;
// first loop result, compared with the recording in the summary
static double g_firstLoopWallMs = -1;
static int g_firstLoopGameMs = -1;
static int g_firstLoopPresses = -1;
static int g_firstLoopShots = -1;
static bool g_replayEndHave = false;
static ServerPose g_replayEndPose = {};
static const char* g_replayEndHow = "";   // how the replay end pose was taken
static int g_loop0S0 = 0;                // serverTime of the first replay usercmd (loop 1)
static bool g_endSampleHave = false;     // last server pose sample of loop 1 (benchFrame)
static int g_endSampleAt = 0;
static ServerPose g_endSample = {};
static bool g_fallbackHave = false;      // server pose at the end of loop 1 (version 1 recordings, or no sample)
static ServerPose g_fallbackPose = {};
static double g_loop0EndMs = 0;
static int g_runWeapon = 0;              // weapon index at the start of the measured run (or replay loop)
static int g_runAmmoStart = -1;          // its ammo + clip then

// Version 3 recordings: where the replay loop really starts, against where the recording started (the fixed start
// put the player on the recording's start pose; the hold kept him there).
static void logReplayStartPose(int loop) {
    if (!g_target.fromRecording || !g_recInfo.haveStart) return;
    ServerPose p;
    int d[3];
    if (!readServerPose(p) || !readDeltaAngles(d)) return;
    const float* s = g_recInfo.start;
    float off = sqrtf((p.origin[0] - s[0]) * (p.origin[0] - s[0]) + (p.origin[1] - s[1]) * (p.origin[1] - s[1]) +
                      (p.origin[2] - s[2]) * (p.origin[2] - s[2]));
    float dyaw = angleDiff(p.view[1], s[4]);
    bool deltaSame = !g_recInfo.haveStartDelta ||
                     (d[0] == g_recInfo.startDelta[0] && d[1] == g_recInfo.startDelta[1] && d[2] == g_recInfo.startDelta[2]);
    bool exact = off < 0.5f && dyaw < 0.05f && deltaSame;
    log_info("bench: replay loop %d start pose: server origin (%.2f %.2f %.2f) view yaw %.2f pitch %.2f, delta_angles "
             "%d %d %d; the recording started at (%.2f %.2f %.2f) yaw %.2f, delta_angles %d %d %d: %.2f units, yaw %.2f "
             "deg off -> %s", loop, p.origin[0], p.origin[1], p.origin[2], p.view[1], p.view[0], d[0], d[1], d[2], s[0],
             s[1], s[2], s[4], g_recInfo.startDelta[0], g_recInfo.startDelta[1], g_recInfo.startDelta[2], off, dyaw,
             exact ? "the recording's start pose" : "NOT the recording's start pose");
}

static void applyReplayOut(UserCmd* cmd, const ReplayOut& o) {
    cmd->buttons = o.buttons;
    cmd->angles[0] = o.a[0]; cmd->angles[1] = o.a[1]; cmd->angles[2] = o.a[2];
    cmd->b8 = (uint8_t)o.b8; cmd->b9 = (uint8_t)o.b9;
    cmd->forwardmove = (int8_t)o.fwd; cmd->rightmove = (int8_t)o.right;
    cmd->b1a = (uint8_t)o.b1a; cmd->b1b = (uint8_t)o.b1b;
    setViewAngles(o.view[0], o.view[1], o.view[2]);
}

static void logReplayOut(const ReplayOut& o, bool first, double sec) {
    if (first) {
        log_info("bench: replay frame 0: move fwd=%d right=%d buttons=0x%X view yaw %.1f pitch %.1f", o.fwd, o.right,
                 o.buttons, o.view[1], o.view[0]);
        return;
    }
    if (o.fwd != g_lastOut.fwd || o.right != g_lastOut.right)
        log_info("bench: replay: move fwd=%d right=%d (%.2f s)", o.fwd, o.right, sec);
    if (o.buttons != g_lastOut.buttons)
        log_info("bench: replay: buttons 0x%X -> 0x%X fire=%d (%.2f s)", g_lastOut.buttons, o.buttons, o.buttons & 1, sec);
}

static void replayApply(UserCmd* cmd) {
    if (g_play.empty() || g_replayInputDone || g_replayPaused) return;
    int s = cmd->serverTime;
    ReplayOut o;
    bool first = false;
    if (!g_tickStarted) {
        g_tickStarted = true;
        g_tickS0 = s;
        g_tickLastS = s;
        g_tickClock = 0;
        g_cursor.reset(&g_play);
        g_loopWallStartMs = lastQpcMs();
        g_loopPresses = 0;
        if (g_replayLoop == 0) {
            g_loop0S0 = s;
            g_endSampleHave = false;
        }
        first = true;
        g_cursor.tick(0, o);
    } else if (s - g_tickLastS <= 0) {
        // same serverTime as the last usercmd: the server will not run it; repeat the last output unchanged
        if (g_haveLastOut) applyReplayOut(cmd, g_lastOut);
        return;
    } else {
        g_tickLastS = s;
        g_tickClock = s - g_tickS0;
        g_cursor.tick(g_tickClock, o);
    }
    applyReplayOut(cmd, o);
    double sec = g_tickClock / 1000.0;
    logReplayOut(o, first, sec);
    for (int i = 0; i < o.attackPresses; i++) {
        g_loopPresses++;
        log_info("bench: replay: fire press %d at %.2f s", g_loopPresses, sec);
    }
    g_lastOut = o;
    g_haveLastOut = true;
    g_replayClockMs = g_loopBaseMs + g_tickClock;
    if (!o.done) return;

    double wallMs = lastQpcMs() - g_loopWallStartMs;
    log_info("bench: replay: loop %d/%d played: %.2f s wall, %d ms server time, %d attack presses", g_replayLoop + 1,
             g_replayLoops, wallMs / 1000.0, g_tickClock, g_loopPresses);
    if (g_replayLoop == 0) {
        g_firstLoopWallMs = wallMs;
        g_firstLoopGameMs = g_tickClock;
        g_firstLoopPresses = g_loopPresses;
        g_fallbackHave = readServerPose(g_fallbackPose);
        g_loop0EndMs = lastQpcMs();
    }
    g_loopBaseMs += g_tickClock;
    g_replayLoop++;
    g_tickStarted = false;
    g_haveLastOut = false;
    if (g_replayLoop >= g_replayLoops) {
        g_replayInputDone = true;
        log_info("bench: replay: input done (%d loops)", g_replayLoops);
        return;
    }
    if (g_replayLoop == 1 && g_runAmmoStart >= 0) {
        int now = weaponAmmoTotal(g_runWeapon);
        g_firstLoopShots = now >= 0 ? g_runAmmoStart - now : -1;
    }
    // the next loop starts from the fixed start again: the commands and the settle are done by benchFrame
    if (!sendFixedStart()) {
        g_replayInputDone = true;
        log_error("bench: replay: loop %d/%d not started (fixed start refused)", g_replayLoop + 1, g_replayLoops);
        return;
    }
    g_replayPaused = true;
    g_loopSettleStarted = false;
    log_info("bench: replay: loop %d/%d, fixed start re-applied", g_replayLoop + 1, g_replayLoops);
}

static bool holdActive() {
    return g_state == ST_SETTLE || (g_mode == M_REPLAY && g_state == ST_RUN && g_replayPaused);
}

static void onUserCmd(UserCmd* cmd) {
    if (!cmd) return;
    if (holdActive()) {
        if (g_testSettleInput) {   // tests only: what a player walking, firing and turning would put into the usercmd
            cmd->forwardmove = 127;
            cmd->rightmove = -127;
            cmd->buttons |= 1;
            cmd->angles[1] = (cmd->angles[1] + 3000) & 0xffff;
        }
        if (holdCmd(cmd, g_target.holdCmd)) g_holdInputCmds++;
        setViewAngles(g_target.holdView[0], g_target.holdView[1], g_target.holdView[2]);
        return;   // nothing is recorded or replayed while the player is held
    }
    if (g_recordEnabled) recordCmd(cmd);
    if (g_mode == M_REPLAY && g_state == ST_RUN) replayApply(cmd);
}

// Naked call-site hook on `call CL_CreateCmd` (0x00408BD5, ebx = out buffer, returns eax = out). The original
// function and our C handler run with all registers saved; the original's return value is passed through.
__declspec(naked) static void createCmdThunk() {
    __asm {
        pushfd
        pushad
        call dword ptr [g_origCreateCmd]
        mov g_thunkCmd, eax
        push eax
        call benchOnCmdThunk
        add esp, 4
        popad
        mov eax, g_thunkCmd
        popfd
        ret
    }
}
static void __cdecl benchOnCmdThunk(UserCmd* cmd) { onUserCmd(cmd); }

static bool ensureInputHook() {
    if (g_inputHookInstalled) return true;
    if (!patch::call("CL_CreateCmd (bench record/replay)", SITE_CL_CREATECMD, (void*)createCmdThunk,
                     FN_CL_CREATECMD, &g_origCreateCmd)) {
        log_error("bench: CL_CreateCmd call site 0x%08X not patched; record/replay unavailable", (unsigned)SITE_CL_CREATECMD);
        return false;
    }
    g_inputHookInstalled = true;
    return true;
}

// ---------------------------------------------------------------- output (log lines, JSON, CSV)
static std::vector<std::string> g_phaseNames;

// Display period for the "within 10%" share (display Hz from the last device create/reset).
static double benchPeriodMs() {
    int swap = 0, hz = 0;
    unsigned reqI = 0, effI = 0;
    mod_framepacing::presentInfo(&swap, &reqI, &effI, &hz);
    return hz > 0 ? 1000.0 / hz : 0.0;
}

static void logPhaseStats(const char* name, const PhaseStats& s) {
    char buf[1024];
    formatStats(buf, sizeof(buf), s);
    log_info("bench: phase %s: %s", name, buf);
}

static void logPoseLine(const char* what) {
    float pos[3], ang[3], fov[2];
    readPose(pos, ang, fov);
    log_info("bench: %s pose vieworg (%.1f %.1f %.1f) angles (pitch %.2f yaw %.2f roll %.2f) fov %.2f/%.2f", what,
             pos[0], pos[1], pos[2], ang[0], ang[1], ang[2], fov[0], fov[1]);
}

// replay vs recording (summary line + JSON)
struct ReplayCheck {
    bool have;
    double wallS, recWallS, pct;
    int gameMs, recGameMs;
    int presses, recPresses;
    int shots, recShots;
    bool haveDist;
    double dist, distXY, yawDiff, pitchDiff;
};
static ReplayCheck g_check = {};

static void useFallbackEndPose();

static void computeReplayCheck() {
    ReplayCheck& c = g_check;
    c = ReplayCheck{};
    c.have = g_firstLoopWallMs >= 0;
    if (!c.have) return;
    double recWall = g_recInfo.wallMs;
    if (recWall < 0) {   // version 1: sum of the recorded frame times
        recWall = 0;
        for (const RecFrame& r : g_rec) recWall += r.dtMs;
    }
    c.wallS = g_firstLoopWallMs / 1000.0;
    c.recWallS = recWall / 1000.0;
    c.pct = recWall > 0 ? (g_firstLoopWallMs - recWall) * 100.0 / recWall : 0.0;
    c.gameMs = g_firstLoopGameMs;
    c.recGameMs = g_play.empty() ? 0 : g_play.back().t;
    c.presses = g_firstLoopPresses;
    c.recPresses = g_playPresses;
    c.shots = g_firstLoopShots;
    c.recShots = g_recInfo.shots;
    useFallbackEndPose();
    c.haveDist = g_replayEndHave && g_recInfo.haveEnd;
    if (c.haveDist) {
        double dx = g_replayEndPose.origin[0] - g_recInfo.end[0];
        double dy = g_replayEndPose.origin[1] - g_recInfo.end[1];
        double dz = g_replayEndPose.origin[2] - g_recInfo.end[2];
        c.distXY = sqrt(dx * dx + dy * dy);
        c.dist = sqrt(dx * dx + dy * dy + dz * dz);
        c.yawDiff = fabs(remainder((double)g_replayEndPose.view[1] - g_recInfo.end[4], 360.0));
        c.pitchDiff = fabs(remainder((double)g_replayEndPose.view[0] - g_recInfo.end[3], 360.0));
    }
}

static void logReplayCheck(double avgFps) {
    const ReplayCheck& c = g_check;
    if (!c.have) {
        log_error("bench: replay summary: %s: the replay did not finish", g_recordTag.c_str());
        return;
    }
    char shots[32], recShots[32], pose[256];
    if (c.shots >= 0) _snprintf_s(shots, sizeof(shots), _TRUNCATE, "%d", c.shots);
    else strcpy_s(shots, "n/a");
    if (c.recShots >= 0) _snprintf_s(recShots, sizeof(recShots), _TRUNCATE, "%d", c.recShots);
    else strcpy_s(recShots, "n/a");
    if (c.haveDist)
        _snprintf_s(pose, sizeof(pose), _TRUNCATE,
                    "end pose %.1f units from the recorded end (xy %.1f), yaw diff %.2f deg, pitch diff %.2f deg (%s)",
                    c.dist, c.distXY, c.yawDiff, c.pitchDiff, g_replayEndHow);
    else
        _snprintf_s(pose, sizeof(pose), _TRUNCATE, "end pose n/a (recording version %d has no end pose)",
                    g_recInfo.version);
    log_info("bench: replay summary: %s, %d loop(s), avg %.1f fps, com_maxfps %d: duration %.2f s (recorded %.2f s, "
             "%+.2f%%), server time %d ms (recorded %d ms), attack presses %d (recorded %d), shots %s (recorded %s), %s",
             g_recordTag.c_str(), g_replayLoops, avgFps, dvarInt("com_maxfps", -1), c.wallS, c.recWallS, c.pct,
             c.gameMs, c.recGameMs, c.presses, c.recPresses, shots, recShots, pose);
}

static bool writeJson(double settleMs, int swap, unsigned reqI, unsigned effI, int hz) {
    char fileName[MAX_PATH], path[MAX_PATH], stamp[32];
    _snprintf_s(fileName, sizeof(fileName), _TRUNCATE, "bench-%s.json", g_tag.c_str());
    benchPath(fileName, path, sizeof(path));
    std::string wineVer;
    bool wine = runningUnderWine(wineVer);
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snprintf_s(stamp, sizeof(stamp), _TRUNCATE, "%04d-%02d-%02dT%02d:%02d:%02d", st.wYear, st.wMonth, st.wDay,
               st.wHour, st.wMinute, st.wSecond);
    int vidW = *(const int*)(VAR_CLIENT_VIDCONFIG + 0);
    int vidH = *(const int*)(VAR_CLIENT_VIDCONFIG + 4);
    int vidFs = *(const int*)(VAR_CLIENT_VIDCONFIG + 0xc);

    std::vector<float> allF, allP;
    for (size_t p = 0; p < g_phaseFrames.size(); p++) {
        allF.insert(allF.end(), g_phaseFrames[p].begin(), g_phaseFrames[p].end());
        allP.insert(allP.end(), g_phasePresent[p].begin(), g_phasePresent[p].end());
    }
    PhaseStats total = computeStats(allF, allP, hz > 0 ? 1000.0 / hz : 0.0);
    std::vector<float> gameAll;
    benchLock();
    gameAll = g_gameAll;
    benchUnlock();
    PhaseStats game = computeStats(gameAll, std::vector<float>(), hz > 0 ? 1000.0 / hz : 0.0);
    char pacing[128] = "";
    mod_framepacing::pacingInfo(pacing, sizeof(pacing));

    FILE* f = NULL;
    if (fopen_s(&f, path, "w") || !f) {
        log_error("bench: cannot write %s", path);
        return false;
    }
    fprintf(f, "{\n");
    fprintf(f, "  \"version\": \"1\",\n");
    fprintf(f, "  \"tag\": %s,\n", jsonStr(g_tag.c_str()).c_str());
    fprintf(f, "  \"mod_version\": %s,\n", jsonStr(COD2O_VERSION).c_str());
    fprintf(f, "  \"map\": %s,\n", jsonStr(BENCH_MAP).c_str());
    const char* modeName = g_mode == M_SCRIPT ? "scripted" : (g_mode == M_RECORD ? "record" : "replay");
    fprintf(f, "  \"mode\": \"%s\",\n", modeName);
    fprintf(f, "  \"platform\": \"%s\",\n", wine ? "wine" : "windows");
    if (wine) fprintf(f, "  \"wine_version\": %s,\n", jsonStr(wineVer.c_str()).c_str());
    fprintf(f, "  \"timestamp\": \"%s\",\n", stamp);
    fprintf(f, "  \"settle_ms\": %.0f,\n", settleMs);
    fprintf(f, "  \"resolution\": {\"backbuffer_width\": %d, \"backbuffer_height\": %d, \"fullscreen\": %d, "
               "\"r_mode\": %s, \"r_customMode\": %s},\n", vidW, vidH, vidFs, jsonStr(dvarStr("r_mode")).c_str(),
            jsonStr(dvarStr("r_customMode")).c_str());
    fprintf(f, "  \"dvars\": {\"r_swapInterval\": %d, \"presentation_interval_requested\": \"0x%08X\", "
               "\"presentation_interval_effective\": \"0x%08X\", \"display_hz\": %d, \"com_maxfps\": %d, "
               "\"r_smp_backend\": %d, \"r_aaSamples\": %d, \"cl_yawspeed\": %.1f},\n",
            swap, reqI, effI, hz, dvarInt("com_maxfps", -1), dvarInt("r_smp_backend", -1), dvarInt("r_aaSamples", -1),
            (double)dvarInt("cl_yawspeed", -1));
    fprintf(f, "  \"start\": {\"target\": [%.2f, %.2f, %.2f, %.2f, %.2f], \"vieworg\": [%.2f, %.2f, %.2f], "
               "\"angles\": [%.2f, %.2f, %.2f], \"fov\": [%.2f, %.2f]},\n", START_X, START_Y, START_Z, START_YAW,
            START_PITCH, g_startPos[0], g_startPos[1], g_startPos[2], g_startAngles[0], g_startAngles[1],
            g_startAngles[2], g_startFov[0], g_startFov[1]);
    fprintf(f, "  \"end\": {\"vieworg\": [%.2f, %.2f, %.2f], \"angles\": [%.2f, %.2f, %.2f], \"fov\": [%.2f, %.2f]},\n",
            g_endPos[0], g_endPos[1], g_endPos[2], g_endAngles[0], g_endAngles[1], g_endAngles[2], g_endFov[0],
            g_endFov[1]);
    if (g_mode == M_REPLAY && g_check.have) {
        const ReplayCheck& c = g_check;
        fprintf(f, "  \"replay_check\": {\"recording\": %s, \"loops\": %d, \"duration_s\": %.3f, \"recorded_duration_s\": %.3f, "
                   "\"duration_diff_pct\": %.3f, \"server_ms\": %d, \"recorded_server_ms\": %d, \"attack_presses\": %d, "
                   "\"recorded_attack_presses\": %d, \"shots\": %d, \"recorded_shots\": %d, \"end_distance\": %.2f, "
                   "\"end_distance_xy\": %.2f, \"end_yaw_diff\": %.3f, \"end_pitch_diff\": %.3f},\n",
                jsonStr(g_recordTag.c_str()).c_str(), g_replayLoops, c.wallS, c.recWallS, c.pct, c.gameMs, c.recGameMs,
                c.presses, c.recPresses, c.shots, c.recShots, c.haveDist ? c.dist : -1.0, c.haveDist ? c.distXY : -1.0,
                c.haveDist ? c.yawDiff : -1.0, c.haveDist ? c.pitchDiff : -1.0);
    }
    fprintf(f, "  \"phases\": [\n");
    for (size_t p = 0; p < g_phaseNames.size() && p < g_phaseStats.size(); p++) {
        fprintf(f, "    {\"name\": %s, %s}%s\n", jsonStr(g_phaseNames[p].c_str()).c_str(),
                jsonStatsFields(g_phaseStats[p]).c_str(), p + 1 < g_phaseNames.size() ? "," : "");
    }
    fprintf(f, "  ],\n");
    fprintf(f, "  \"total\": {%s},\n", jsonStatsFields(total).c_str());
    fprintf(f, "  \"game_frame_starts\": {%s},\n", jsonStatsFields(game).c_str());
    fprintf(f, "  \"pacing\": %s\n", jsonStr(pacing).c_str());
    fprintf(f, "}\n");
    fclose(f);
    log_info("bench: wrote %s", path);
    return true;
}

static bool writeCsv() {
    char fileName[MAX_PATH], path[MAX_PATH];
    _snprintf_s(fileName, sizeof(fileName), _TRUNCATE, "bench-%s.csv", g_tag.c_str());
    benchPath(fileName, path, sizeof(path));
    FILE* f = NULL;
    if (fopen_s(&f, path, "w") || !f) {
        log_error("bench: cannot write %s", path);
        return false;
    }
    fprintf(f, "t_ms,phase,frame_ms,present_ms,game_ms,pace_ms\n");
    for (const FrameRec& r : g_frames) {
        const char* pn = r.phase < g_phaseNames.size() ? g_phaseNames[r.phase].c_str() : "?";
        fprintf(f, "%.3f,%s,%.3f,%.3f,%.3f,%.3f\n", r.tMs, pn, r.frameMs, r.presentMs, r.gameMs, r.paceMs);
    }
    fclose(f);
    log_info("bench: wrote %s (%d frames)", path, (int)g_frames.size());
    return true;
}

// ---------------------------------------------------------------- phase engine
static void startPhase(int idx) {
    benchLock();
    g_curPhase = idx;
    benchUnlock();
    g_phaseStartMs = lastQpcMs();
    g_phaseLastQpc = g_phaseStartMs;
    g_phaseElapsedMs = 0;
    g_phaseFrameCount = 0;
    g_phaseEventsSent = 0;
    g_phaseShotSent = false;
    g_phaseMinFov = 1e9f;
    g_phaseMaxFov = 0;
    g_phaseMinYaw = 1e9f;
    g_phaseMaxYaw = -1e9f;
    const PhaseDef& p = kPhases[idx];
    if (p.yawSpeed > 0) setDvarFloat("cl_yawspeed", p.yawSpeed);
    for (int c = 0; p.startCmds[c]; c++) cbuf("%s", p.startCmds[c]);
    log_info("bench: phase %s start", p.name);
}

static void startPhaseDeferredShot(int idx) {
    const PhaseDef& p = kPhases[idx];
    if (!p.screenshot || g_phaseShotSent) return;
    bool test = mod_testmode::active() || envOne("COD2O_BENCH_SHOTS");
    if (!test) return;
    if (g_phaseElapsedMs >= p.durationMs * 0.5) {
        char shot[128];
        _snprintf_s(shot, sizeof(shot), _TRUNCATE, "bench_%s_%s", g_tag.c_str(), p.name);
        cbuf("cod2o_screenshot %s", shot);
        g_phaseShotSent = true;
    }
}

static void finishSession();

static void endPhase() {
    int idx = g_curPhase;
    const PhaseDef& p = kPhases[idx];
    for (int c = 0; p.endCmds[c]; c++) cbuf("%s", p.endCmds[c]);
    // copy the collected frames and close the phase under the lock (frames of the transition are dropped, so the
    // phase lists and the CSV hold the same frames), then compute outside
    std::vector<float> fm, pm;
    benchLock();
    if (idx < (int)g_phaseFrames.size()) {
        fm = g_phaseFrames[idx];
        pm = g_phasePresent[idx];
    }
    g_curPhase = -1;
    benchUnlock();
    PhaseStats s = computeStats(fm, pm, benchPeriodMs());
    if (idx < (int)g_phaseStats.size()) g_phaseStats[idx] = s;
    logPhaseStats(p.name, s);
    // pose + fov range at the end of the phase (for move/turn/zoom proof in the log)
    float pos[3], ang[3], fov[2];
    readPose(pos, ang, fov);
    log_info("bench: phase %s pose vieworg (%.1f %.1f %.1f) angles (pitch %.2f yaw %.2f) fov %.2f, minfov %.2f maxfov %.2f, yawrange %.1f",
             p.name, pos[0], pos[1], pos[2], ang[0], ang[1], fov[0], g_phaseMinFov < 1e8f ? g_phaseMinFov : fov[0],
             g_phaseMaxFov, g_phaseMaxYaw > -1e8f ? g_phaseMaxYaw - g_phaseMinYaw : 0.0f);
    if (idx + 1 < PHASE_COUNT) {
        startPhase(idx + 1);
    } else {
        finishSession();
    }
}

static void beginMeasurement();
static void finishRecording();

static const char* g_finishKind = "";   // "script", "record", "replay"

static void finishSession() {
    if (g_state != ST_RUN) return;
    if (g_mode == M_SCRIPT) {
        // stop the scripted input (a recording / replay never touches the player's own keys)
        cbuf("-forward"); cbuf("-back"); cbuf("-moveright"); cbuf("-moveleft"); cbuf("-left"); cbuf("-right");
        cbuf("-attack"); cbuf("leaveads");
    }
    if (g_haveSavedYawSpeed) {
        setDvarFloat("cl_yawspeed", g_savedYawSpeed);
        g_haveSavedYawSpeed = false;
    }
    if (g_mode == M_REPLAY && g_replayLoops == 1 && g_runAmmoStart >= 0) {
        int now = weaponAmmoTotal(g_runWeapon);
        g_firstLoopShots = now >= 0 ? g_runAmmoStart - now : -1;
    }
    if (g_recordEnabled) finishRecording();

    benchLock();
    g_state = ST_DONE;
    float* va = (float*)VAR_CL_VIEWANGLES;
    const float* vo = (const float*)VAR_REFDEF_VIEWORG;
    g_endAngles[0] = va[0]; g_endAngles[1] = va[1]; g_endAngles[2] = va[2];
    g_endPos[0] = vo[0]; g_endPos[1] = vo[1]; g_endPos[2] = vo[2];
    g_endFov[0] = *(const float*)VAR_REFDEF_FOVX;
    g_endFov[1] = *(const float*)VAR_REFDEF_FOVY;
    benchUnlock();
    logPoseLine("end");
    PhaseStats total;
    {
        std::vector<float> allF, allP;
        for (size_t p = 0; p < g_phaseFrames.size(); p++) {
            allF.insert(allF.end(), g_phaseFrames[p].begin(), g_phaseFrames[p].end());
            allP.insert(allP.end(), g_phasePresent[p].begin(), g_phasePresent[p].end());
        }
        total = computeStats(allF, allP, benchPeriodMs());
        char sbuf[1024];
        formatStats(sbuf, sizeof(sbuf), total);
        log_info("bench: summary: %s", sbuf);
        std::vector<float> gameAll;
        benchLock();
        gameAll = g_gameAll;
        benchUnlock();
        PhaseStats game = computeStats(gameAll, std::vector<float>(), benchPeriodMs());
        formatStats(sbuf, sizeof(sbuf), game);
        log_info("bench: game-time steps (intervals between the game's time reads, main thread): %s", sbuf);
    }
    if (g_mode == M_REPLAY) {
        computeReplayCheck();
        logReplayCheck(total.avgFps);
    }

    log_info("bench: run done (%s, tag %s)", g_finishKind, g_tag.c_str());
    int swap = 0, hz = 0;
    unsigned reqI = 0, effI = 0;
    mod_framepacing::presentInfo(&swap, &reqI, &effI, &hz);
    writeJson(g_settleMs, swap, reqI, effI, hz);
    writeCsv();
    restoreCheats("(run done)");
    bool byCommand = g_byCommand;
    g_byCommand = false;
    if (!byCommand && envOne("COD2O_BENCH_QUIT")) cbuf("quit");
}

// ---------------------------------------------------------------- spawn detection (same menus as testmenu)
static bool inJoinMenu() {
    char* dc = menu::displayContext();
    if (!dc) return false;
    char* stack[menu::MAX_OPEN_MENUS];
    int n = menu::openMenus(dc, stack, menu::MAX_OPEN_MENUS);
    for (int i = n - 1; i >= 0; i--) {
        const char* name = menu::menuName(stack[i]);
        if (!name) continue;
        if (strncmp(name, "serverinfo_", 11) == 0 || strncmp(name, "team_", 5) == 0 ||
            strncmp(name, "weapon_", 7) == 0)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------- recordstart's own record server
static double g_ownStartMs = 0;
static bool g_ownRestart = false;        // recordstart restarted the player's own running server (devmap over it)
static int g_ownPrevServerId = 0;        // its sv_serverid before the devmap
static bool g_ownSawDrop = false;        // the client left the old map (the map change has started)

static int serverId() {
    dvar_t* d = Dvar_FindVar("sv_serverid");
    return (d && d->type == 5 /* int */) ? d->current.integer : 0;
}

// A recordstart session that has not started recording yet ends without a file.
static void cancelSession(const char* why) {
    if (why) {
        char line[200];
        _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstart: cancelled - %s", why);
        tell(line, "%s", line);
    }
    restoreCheats("(session cancelled)");
    g_fixedQueue.clear();
    benchLock();
    g_state = ST_OFF;
    g_curPhase = -1;
    benchUnlock();
    g_recordEnabled = false;
    g_byCommand = false;
}

// Follows the record server recordstart started: up (put the player's g_gametype back), or gone. When recordstart
// restarted the player's own running server, the old server (same map, same sv_running) must not count as up: only
// a new server (new sv_serverid, or the client having left the old map) does.
static void ownServerTick(double now) {
    if (g_own == OS_NONE) return;
    bool running = svRunning();
    bool toujane = _stricmp(dvarStr("mapname"), BENCH_MAP) == 0;
    if (g_own == OS_STARTING) {
        if (g_ownRestart && !g_ownSawDrop && *(volatile int*)VAR_CLIENT_STATE != CLIENT_STATE_ACTIVE) g_ownSawDrop = true;
        int id = serverId();
        bool fresh = !g_ownRestart || g_ownSawDrop || id != g_ownPrevServerId;
        if (running && toujane && fresh) {
            g_own = OS_UP;
            log_info("recordstart: own record server is up (devmap %s, g_gametype %s, sv_cheats %d, not advertised%s)",
                     BENCH_MAP, dvarStr("g_gametype"), cheatsOn() ? 1 : 0,
                     g_ownRestart ? "; restarted over the player's own match" : "");
            if (g_ownRestart)
                log_info("recordstart: the player's match was replaced by the record server (sv_serverid %d -> %d, "
                         "client left the old map %d)", g_ownPrevServerId, id, g_ownSawDrop ? 1 : 0);
            restoreGametype();
        } else if (now - g_ownStartMs > 60000.0) {
            restoreGametype();
            g_own = OS_NONE;
            if (g_byCommand && g_state != ST_RUN) cancelSession("the record server did not start (see the console)");
        }
        return;
    }
    if (!running || !toujane || !cheatsOn()) {
        g_own = OS_NONE;
        log_info("recordstart: own record server closed");
    }
}

// The replay's end pose is taken at the same server time as the recording's ("end ... <ms>"): every frame the server
// pose of the listen host is sampled with its ps.commandTime; the first sample at or past the recorded end time is
// interpolated with the one before it (position linearly, angles the short way round).
static void useFallbackEndPose() {
    if (g_replayEndHave || !g_fallbackHave) return;
    g_replayEndPose = g_fallbackPose;
    g_replayEndHave = true;
    g_replayEndHow = "at the end of the replay";
}

static void replayEndSampleTick(double now) {
    if (g_replayEndHave || (g_replayLoop == 0 && !g_tickStarted)) return;
    // version 1 recording (no end time), or loop 2 already running: the pose at the end of loop 1
    if (g_recInfo.endAtMs < 0 || (g_replayLoop >= 1 && !g_replayInputDone && now - g_loop0EndMs >= 150.0)) {
        if (g_replayLoop >= 1) useFallbackEndPose();
        return;
    }
    int ct;
    ServerPose p;
    if (!serverCommandTime(&ct) || !readServerPose(p)) return;
    int at = ct - g_loop0S0;
    if (at < g_recInfo.endAtMs) {
        g_endSample = p;
        g_endSampleAt = at;
        g_endSampleHave = true;
        return;
    }
    if (g_endSampleHave && at > g_endSampleAt) {
        double f = (double)(g_recInfo.endAtMs - g_endSampleAt) / (double)(at - g_endSampleAt);
        for (int i = 0; i < 3; i++) {
            g_replayEndPose.origin[i] = (float)(g_endSample.origin[i] + (p.origin[i] - g_endSample.origin[i]) * f);
            g_replayEndPose.view[i] = lerpAngle(g_endSample.view[i], p.view[i], f);
        }
        log_info("bench: replay end pose at %d ms (the recording's end): interpolated between the server states at %d "
                 "and %d ms: origin (%.1f %.1f %.1f) view yaw %.2f pitch %.2f", g_recInfo.endAtMs, g_endSampleAt, at,
                 g_replayEndPose.origin[0], g_replayEndPose.origin[1], g_replayEndPose.origin[2],
                 g_replayEndPose.view[1], g_replayEndPose.view[0]);
        g_replayEndHow = "at the recording's end time";
    } else {
        g_replayEndPose = p;
        log_info("bench: replay end pose at %d ms (the recording's end at %d ms): origin (%.1f %.1f %.1f) view yaw %.2f "
                 "pitch %.2f", at, g_recInfo.endAtMs, p.origin[0], p.origin[1], p.origin[2], p.view[1], p.view[0]);
        g_replayEndHow = at == g_recInfo.endAtMs ? "at the recording's end time" : "first server state after the recording's end time";
    }
    g_replayEndHave = true;
}

// ---------------------------------------------------------------- main per-frame logic
static void endReplayPhaseLike();

static void benchFrame() {
    double now = lastQpcMs();
    ownServerTick(now);
    if (g_state == ST_OFF || g_state == ST_DONE) return;
    if (isDedicated()) return;
    double dt = g_stateFrames > 0 && g_lastFrameQpc > 0 ? now - g_lastFrameQpc : 0.0;
    g_lastFrameQpc = now;
    if (dt < 0) dt = 0;
    g_fixedFramesSince++;
    maybeRestoreCheats(now);

    if (*(volatile int*)VAR_CLIENT_STATE != CLIENT_STATE_ACTIVE) {
        if (g_byCommand) {
            bool left = *(volatile int*)VAR_CLIENT_STATE <= 1 && g_own != OS_STARTING;   // back in the main menu
            if (!left) {   // the record server is still loading / connecting
                g_stateFrames = 0;
                g_noMenuMs = 0;
                return;
            }
            if (g_state == ST_RUN && g_mode == M_RECORD) {
                say("recordstart: you left the record server - saving %s", g_recordTag.c_str());
                endReplayPhaseLike();
                return;
            }
            cancelSession("you left the record server");
            return;
        }
        if (g_state != ST_WAIT_SPAWN) {
            log_info("bench: left the game, waiting for a spawn again");
            g_state = ST_WAIT_SPAWN;
            g_curPhase = -1;
        }
        g_stateFrames = 0;
        g_noMenuMs = 0;
        g_stateStartMs = now;
        return;
    }

    if (g_state == ST_WAIT_SPAWN) {
        if (g_byCommand && g_own == OS_STARTING) return;   // ownServerTick sees the server come up
        if (inJoinMenu()) {
            g_noMenuMs = 0;
            g_stateFrames = 0;
            return;
        }
        g_noMenuMs += dt;
        g_stateFrames++;
        if (g_noMenuMs >= 1200.0 && g_stateFrames >= 8) {
            log_info("bench: in game (spawned), fixing start pose");
            if (!sendFixedStart()) {
                if (g_byCommand) {
                    cancelSession("the fixed start is only for your own record server");
                } else {
                    benchLock();
                    g_state = ST_DONE;
                    benchUnlock();
                }
                return;
            }
            g_state = ST_SETTLE;
            g_stateStartMs = now;
            g_stateFrames = 0;
            g_settleFrames = 0;
            if (g_byCommand && g_mode == M_RECORD) {
                // the player is held still from here until the 'Recording' line: say why
                char line[160];
                _snprintf_s(line, sizeof(line), _TRUNCATE, "Get ready - recording %s starts in a moment",
                            g_recordTag.c_str());
                tell(line, "%s", line);
            }
        }
        return;
    }

    if (g_state == ST_SETTLE) {
        // the hold angles through the whole fixed start (sendFixedStart; onUserCmd holds the usercmd too)
        setViewAngles(g_target.holdView[0], g_target.holdView[1], g_target.holdView[2]);
        if (fixedQueueTick(now)) return;
        if (!g_settleTimerStarted) {
            g_settleTimerStarted = true;
            g_settleTimerStartMs = now;
            g_settleFrames = 0;
            if (currentWeaponMatchesFixed())
                log_info("bench: fixed start weapon ok: %s", FIXED_WEAPON);
            else
                log_error("bench: fixed start weapon check FAILED: active weapon is not %s; pick the Scoped Lee-Enfield in the weapon menu", FIXED_WEAPON);
        }
        clearTeleportBit();
        g_settleFrames++;
        g_stateFrames++;
        double el = now - g_settleTimerStartMs;
        if (el >= g_settleMs && g_settleFrames >= 20) {
            float pos[3], ang[3], fov[2];
            readPose(pos, ang, fov);
            g_startPos[0] = pos[0]; g_startPos[1] = pos[1]; g_startPos[2] = pos[2];
            g_startAngles[0] = ang[0]; g_startAngles[1] = ang[1]; g_startAngles[2] = ang[2];
            g_startFov[0] = fov[0]; g_startFov[1] = fov[1];
            logPoseLine("start");
            ServerPose sp = {};
            bool haveSp = readServerPose(sp);
            if (fabs(pos[0] - g_targetView[0]) > 120.0f || fabs(pos[1] - g_targetView[1]) > 120.0f ||
                pos[2] < g_targetView[2] - 200.0f || pos[2] > g_targetView[2] + 250.0f) {
                log_error("bench: fixed start check FAILED: vieworg (%.1f %.1f %.1f) is not near target (%.0f %.0f %.0f)",
                          pos[0], pos[1], pos[2], g_targetView[0], g_targetView[1], g_targetView[2]);
                if (g_byCommand) {
                    cancelSession("could not put you at the start (are you spawned?) - type recordstart again");
                    return;
                }
            } else {
                log_info("bench: fixed start check ok: vieworg (%.1f %.1f %.1f) near target (%.0f %.0f %.0f), yaw %.1f; "
                         "server origin (%.1f %.1f %.1f) view yaw %.2f pitch %.2f; player held still (%d usercmd(s) "
                         "with input dropped)",
                         pos[0], pos[1], pos[2], g_targetView[0], g_targetView[1], g_targetView[2], ang[1],
                         haveSp ? sp.origin[0] : 0.0f, haveSp ? sp.origin[1] : 0.0f, haveSp ? sp.origin[2] : 0.0f,
                         haveSp ? sp.view[1] : 0.0f, haveSp ? sp.view[0] : 0.0f, g_holdInputCmds);
            }
            beginMeasurement();
        }
        return;
    }

    if (g_state != ST_RUN) return;

    // ---- running
    if (g_mode == M_SCRIPT) {
        const PhaseDef& p = kPhases[g_curPhase];
        g_phaseElapsedMs += dt;
        g_phaseFrameCount++;
        float fov = *(const float*)VAR_REFDEF_FOVX;
        if (fov < g_phaseMinFov) g_phaseMinFov = fov;
        if (fov > g_phaseMaxFov) g_phaseMaxFov = fov;
        float yawNow = ((const float*)VAR_CL_VIEWANGLES)[1];
        if (yawNow < g_phaseMinYaw) g_phaseMinYaw = yawNow;
        if (yawNow > g_phaseMaxYaw) g_phaseMaxYaw = yawNow;
        for (int e = 0; e < p.eventCount; e++) {
            if (g_phaseEventsSent <= e && g_phaseElapsedMs >= (double)p.events[e].atMs) {
                // send events in time order
                if (g_phaseEventsSent == e) {
                    cbuf("%s", p.events[e].cmd);
                    if (p.events[e].marker && p.events[e].marker[0]) log_info("%s", p.events[e].marker);
                    g_phaseEventsSent++;
                }
            }
        }
        startPhaseDeferredShot(g_curPhase);
        if (g_phaseElapsedMs >= (double)p.durationMs && g_phaseFrameCount >= 3) {
            endPhase();
        }
    } else if (g_mode == M_RECORD) {
        if (g_phaseFrames.empty() || g_curPhase != 0) return;
        // metrics already collected by the observer; stop is requested by recordstop or the time limit
        double maxSec = envDouble("COD2O_BENCH_RECORD_SECONDS", -1.0);
        if ((maxSec > 0 && now - g_stateStartMs >= maxSec * 1000.0) || g_stopRecordRequested) {
            log_info("bench: record stop (%s)", g_stopRecordRequested ? "recordstop" : "time limit");
            endReplayPhaseLike();
        }
    } else if (g_mode == M_REPLAY) {
        replayEndSampleTick(now);
        if (g_replayPaused) {
            // loop 2+: fixed start again, then a short settle before the recorded input resumes
            setViewAngles(g_target.holdView[0], g_target.holdView[1], g_target.holdView[2]);
            if (fixedQueueTick(now)) return;
            if (!g_loopSettleStarted) {
                g_loopSettleStarted = true;
                g_loopSettleStartMs = now;
            }
            clearTeleportBit();
            if (now - g_loopSettleStartMs >= 1500.0) {
                g_replayPaused = false;
                g_runAmmoStart = weaponAmmoTotal(g_runWeapon);
                log_info("bench: replay: loop %d/%d start", g_replayLoop + 1, g_replayLoops);
                logReplayStartPose(g_replayLoop + 1);
            }
        }
        float fov = *(const float*)VAR_REFDEF_FOVX;
        if (fabs(fov - g_replayLastLoggedFov) > 5.0f) {
            if (g_replayLastLoggedFov > 0)
                log_info("bench: replay: zoom fov %.1f -> %.1f (%.2f s)", g_replayLastLoggedFov, fov, g_replayClockMs / 1000.0);
            g_replayLastLoggedFov = fov;
        }
        // per-second lines on the replay's server clock
        while (g_replayClockMs >= g_replayNextSecMs) {
            std::vector<float> fm, pm;
            benchLock();
            fm.swap(g_secFrames);
            pm.swap(g_secPresent);
            benchUnlock();
            if (!fm.empty()) {
                PhaseStats s = computeStats(fm, pm, benchPeriodMs());
                char buf[1024];
                formatStats(buf, sizeof(buf), s);
                log_info("bench: replay %d s: %s", (int)(g_replayNextSecMs / 1000.0), buf);
            }
            g_replayNextSecMs += 1000.0;
        }
        if (g_replayInputDone) {
            if (++g_replayDoneFrames >= 3) endReplayPhaseLike();
        }
    }
}

// shared finish for a single-phase run (record / replay), collects stats before finishSession
static void endReplayPhaseLike() {
    if (g_state != ST_RUN) return;
    std::vector<float> fm, pm;
    benchLock();
    if (!g_phaseFrames.empty()) { fm = g_phaseFrames[0]; pm = g_phasePresent[0]; }
    g_curPhase = -1;
    benchUnlock();
    PhaseStats s = computeStats(fm, pm, benchPeriodMs());
    if (!g_phaseStats.empty()) g_phaseStats[0] = s;
    logPhaseStats(g_phaseNames.empty() ? "run" : g_phaseNames[0].c_str(), s);
    finishSession();
}

// ---------------------------------------------------------------- start / stop
// reset the measurement state (keeps a loaded recording for a replay)
static void resetMeasurement() {
    benchLock();
    g_frames.clear();
    g_phaseFrames.clear();
    g_phasePresent.clear();
    g_phaseStats.clear();
    g_phaseNames.clear();
    g_secFrames.clear();
    g_secPresent.clear();
    g_gameAll.clear();
    g_timeMs = 0;
    g_curPhase = -1;
    benchUnlock();
    g_replayLoop = 0;
    g_replayInputDone = false;
    g_replayPaused = false;
    g_tickStarted = false;
    g_haveLastOut = false;
    g_loopBaseMs = 0;
    g_replayClockMs = 0;
    g_replayNextSecMs = 1000.0;
    g_replayLastLoggedFov = 0;
    g_replayDoneFrames = 0;
    g_stopRecordRequested = false;
    g_firstLoopWallMs = -1;
    g_firstLoopGameMs = -1;
    g_firstLoopPresses = -1;
    g_firstLoopShots = -1;
    g_replayEndHave = false;
    g_replayEndHow = "";
    g_endSampleHave = false;
    g_fallbackHave = false;
    g_check = ReplayCheck{};
}

static void beginRecording() {
    if (!ensureInputHook()) return;
    captureRecordStart();
    g_rec.clear();
    g_recHaveLast = false;
    g_recordEnabled = true;
    g_recordStartMs = lastQpcMs();
    if (g_byCommand) {
        char line[160];
        _snprintf_s(line, sizeof(line), _TRUNCATE, "Recording %s - type recordstop to finish", g_recordTag.c_str());
        tell(line, "%s", line);
    } else {
        log_info("bench: recording input to %s.rec (stop with recordstop or COD2O_BENCH_RECORD_SECONDS)",
                 g_recordTag.c_str());
    }
}

static void finishRecording() {
    g_recordEnabled = false;
    if (g_recordTag.empty()) return;
    std::vector<PlayFrame> play;
    buildPlayback(g_rec, play);
    RecInfo info;
    recInfoUnknown(info);
    info.version = REC_VERSION;
    info.gameMs = play.empty() ? 0 : play.back().t;
    double wall = 0;
    for (const RecFrame& r : g_rec) wall += r.dtMs;
    info.wallMs = wall;
    info.presses = countPresses(play, 0);
    int ammoNow = weaponAmmoTotal(g_runWeapon);
    info.shots = (g_runAmmoStart >= 0 && ammoNow >= 0) ? g_runAmmoStart - ammoNow : -1;
    if (g_recStartHave) {
        info.haveStart = info.haveStartDelta = true;
        for (int i = 0; i < 3; i++) {
            info.start[i] = g_recStartPose.origin[i];
            info.start[3 + i] = g_recStartPose.view[i];
            info.startDelta[i] = g_recStartDelta[i];
        }
    }
    ServerPose sp;
    int ct = 0;
    if (readServerPose(sp) && serverCommandTime(&ct)) {
        info.haveEnd = true;
        info.end[0] = sp.origin[0]; info.end[1] = sp.origin[1]; info.end[2] = sp.origin[2];
        info.end[3] = sp.view[0]; info.end[4] = sp.view[1]; info.end[5] = sp.view[2];
        info.endAtMs = ct - g_recFirstServerTime;   // the last usercmd the server has run (usually the one before last)
        if (info.endAtMs < 0) info.endAtMs = 0;
    }
    log_info("bench: recording %s: %.2f s wall, %d ms server time, %d frames (%d the server ran), attack presses %d, "
             "shots %d, end server origin (%.1f %.1f %.1f) view yaw %.2f pitch %.2f at %d ms",
             g_recordTag.c_str(), wall / 1000.0, info.gameMs, (int)g_rec.size(), (int)play.size(), info.presses,
             info.shots, info.end[0], info.end[1], info.end[2], info.end[4], info.end[3], info.endAtMs);
    if (!writeRec(g_recordTag.c_str(), info)) {
        char line[160];
        _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstop: could not write %s.rec", g_recordTag.c_str());
        tell(line, "recordstop: could not write %s.rec (see cod2online.log)", g_recordTag.c_str());
        return;
    }
    char dir[MAX_PATH];
    friendlyBenchDir(dir, sizeof(dir));
    int seconds = (int)floor(wall / 1000.0 + 0.5);
    char line[160];
    _snprintf_s(line, sizeof(line), _TRUNCATE, "Saved %s (%d s, %d frames)", g_recordTag.c_str(), seconds, (int)g_rec.size());
    if (g_byCommand) tell(line, "%s to %s", line, dir);
    else say("%s to %s", line, dir);
}

static void beginMeasurement() {
    resetMeasurement();
    g_state = ST_RUN;
    g_stateStartMs = lastQpcMs();
    g_phaseLastQpc = g_stateStartMs;
    g_lastFrameQpc = g_stateStartMs;
    g_stateFrames = 1;
    g_runWeapon = currentWeapon();
    g_runAmmoStart = weaponAmmoTotal(g_runWeapon);
    cbuf("leaveads");
    if (g_mode == M_SCRIPT) {
        // the scripted turns use the turn keys at a fixed speed; the player's cl_yawspeed comes back at the end
        dvar_t* ys = Dvar_FindVar("cl_yawspeed");
        if (ys && ys->type != 7 && ys->type != 0) {
            g_savedYawSpeed = ys->current.value;
            g_haveSavedYawSpeed = true;
        }
        setDvarFloat("cl_yawspeed", 90.0f);
        g_phaseNames.clear();
        for (int i = 0; i < PHASE_COUNT; i++) g_phaseNames.push_back(kPhases[i].name);
        g_phaseFrames.assign(PHASE_COUNT, {});
        g_phasePresent.assign(PHASE_COUNT, {});
        g_phaseStats.assign(PHASE_COUNT, PhaseStats{});
        g_finishKind = "script";
        benchLock();
        g_curPhase = 0;
        benchUnlock();
        startPhase(0);
        if (!g_recordTag.empty() && g_inputHookInstalled) {
            captureRecordStart();
            g_rec.clear();
            g_recHaveLast = false;
            g_recordEnabled = true;
            log_info("bench: recording scripted input to %s.rec", g_recordTag.c_str());
        }
    } else if (g_mode == M_RECORD) {
        g_phaseNames.push_back("record");
        g_phaseFrames.assign(1, {});
        g_phasePresent.assign(1, {});
        g_phaseStats.assign(1, PhaseStats{});
        g_finishKind = "record";
        benchLock();
        g_curPhase = 0;
        benchUnlock();
        beginRecording();
    } else if (g_mode == M_REPLAY) {
        g_phaseNames.push_back("replay");
        g_phaseFrames.assign(1, {});
        g_phasePresent.assign(1, {});
        g_phaseStats.assign(1, PhaseStats{});
        g_finishKind = "replay";
        benchLock();
        g_curPhase = 0;
        benchUnlock();
        g_replayInputDone = g_play.empty();
        log_info("bench: replay start (%s, %d frames, %d the server ran, %.2f s server time, %d attack presses, "
                 "%d loop(s); time-based)", g_recordTag.c_str(), (int)g_rec.size(), (int)g_play.size(),
                 g_play.empty() ? 0.0 : g_play.back().t / 1000.0, g_playPresses, g_replayLoops);
        logReplayStartPose(1);
    }
}

static void ensureObserverAndFrame() {
    if (!g_installed) return;
    if (!g_observerOn) {
        mod_framepacing::setFrameObserver(frameObserver);
        g_observerOn = true;
    }
    if (!g_frameCbOn) {
        hooks::onFrame(benchFrame);
        g_frameCbOn = true;
    }
}

static bool activate(BenchMode mode, const std::string& tag, const std::string& recTag, bool byCommand) {
    g_mode = mode;
    g_tag = tag;
    g_recordTag = recTag;
    g_recordEnabled = false;
    g_byCommand = byCommand;
    g_fixedQueue.clear();
    g_settleTimerStarted = false;
    g_stateFrames = 0;
    g_noMenuMs = 0;
    g_stateStartMs = lastQpcMs();
    g_lastFrameQpc = g_stateStartMs;
    g_settleMs = envDouble("COD2O_BENCH_SETTLE_MS", 3000.0);
    if (g_settleMs < 100.0) g_settleMs = 100.0;
    if (g_settleMs > 30000.0) g_settleMs = 30000.0;
    resetMeasurement();
    g_rec.clear();
    g_play.clear();
    g_recStartHave = false;
    g_testSettleInput = envOne("COD2O_BENCH_TEST_SETTLE_INPUT");
    nominalTarget(g_target);
    if (mode == M_REPLAY) {
        int n = 0;
        if (!readRec(recTag.c_str(), &n)) {
            log_error("bench: replay '%s' not started (recording missing or invalid)", recTag.c_str());
            g_state = ST_OFF;
            return false;
        }
        buildPlayback(g_rec, g_play);
        g_playPresses = countPresses(g_play, 0);
        if (g_recInfo.haveStart) {
            targetFromRecording(g_recInfo, g_target);
            log_info("bench: replay starts from the recording's start pose: feet (%.2f %.2f %.2f), view yaw %.2f "
                     "pitch %.2f, delta_angles %d %d %d", g_target.x, g_target.y, g_target.z, g_recInfo.start[4],
                     g_recInfo.start[3], g_recInfo.startDelta[0], g_recInfo.startDelta[1], g_recInfo.startDelta[2]);
        } else {
            log_info("bench: replay starts from the fixed start (version %d recording: no start pose)", g_recInfo.version);
        }
    }
    // the input hook also holds the player still during every fixed start
    if (!ensureInputHook()) { /* scripted bench still runs; no hold, record/replay input stays empty */ }
    g_state = ST_WAIT_SPAWN;
    ensureObserverAndFrame();
    log_info("bench: enabled (%s, tag %s%s%s)",
             mode == M_SCRIPT ? "COD2O_BENCH=1" : (mode == M_RECORD ? (byCommand ? "recordstart" : "record") : "replay"),
             tag.c_str(), recTag.empty() ? "" : ", recording ", recTag.empty() ? "" : recTag.c_str());
    return true;
}

// ---------------------------------------------------------------- recordstart / recordstop
// Recording names: letters, digits, - and _ (pure: covered by the self-test).
static bool validRecordName(const char* s) {
    if (!s || !*s) return false;
    size_t n = strlen(s);
    if (n > 40) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

// base, or base-2, base-3, ... when bench\<name>.rec exists (pure apart from `exists`)
static std::string uniqueRecordName(const std::string& base, bool (*exists)(const char*, void*), void* ctx) {
    if (!exists(base.c_str(), ctx)) return base;
    for (int i = 2; i < 1000; i++) {
        char b[96];
        _snprintf_s(b, sizeof(b), _TRUNCATE, "%s-%d", base.c_str(), i);
        if (!exists(b, ctx)) return b;
    }
    std::string ts;
    timestampTag(ts);
    return base + "-" + ts;
}

static bool recFileExists(const char* name, void*) {
    char file[MAX_PATH], path[MAX_PATH];
    _snprintf_s(file, sizeof(file), _TRUNCATE, "%s.rec", name);
    benchPath(file, path, sizeof(path));
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static void cmdRecordStart() {
    int argc = Cmd_Argc();
    const char* arg = argc >= 2 ? Cmd_Argv(1) : "";
    if (argc > 2 || (argc == 2 && !validRecordName(arg))) {
        tell("recordstart refused: use only letters, digits, - and _ in the name",
             "recordstart refused: use a name with only letters, digits, - and _ (example: recordstart peter1)");
        return;
    }
    if (!g_installed || !engineOk()) {
        tell("recordstart refused: not available in this game version",
             "recordstart refused: not available in this game version");
        return;
    }
    ServerView v;
    readServerView(v);
    bool busy = g_state == ST_WAIT_SPAWN || g_state == ST_SETTLE || g_state == ST_RUN;
    RecordStartAction a = decideRecordStart(v, busy);
    log_info("recordstart: client state %d, server running %d, local %d, map %s, own record server %d, other players "
             "%d -> %s", v.clientState, v.serverRunning ? 1 : 0, v.localServer ? 1 : 0, dvarStr("mapname"),
             v.ownRecordServer ? 1 : 0, v.otherHumans, recordStartActionName(a));
    char line[200];
    switch (a) {
        case RS_REFUSE_BUSY:
            if (g_byCommand && g_mode == M_RECORD && g_state == ST_RUN) {
                _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstart refused: already recording %s - type recordstop first",
                            g_recordTag.c_str());
                tell(line, "%s", line);
            } else if (g_byCommand) {
                _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstart refused: %s is about to start", g_recordTag.c_str());
                tell(line, "%s - wait for the 'Recording' line", line);
            } else {
                tell("recordstart refused: a benchmark run is busy",
                     "recordstart refused: a benchmark run is busy - wait until it is done");
            }
            return;
        case RS_REFUSE_STARTING:
            tell("recordstart refused: the server is still starting",
                 "recordstart refused: the server is still starting - try again in a moment");
            return;
        case RS_REFUSE_REMOTE:
            tell("recordstart refused: you are on someone else's server",
                 "recordstart refused: you are on someone else's server - record on your own server or from the main menu");
            return;
        case RS_REFUSE_PLAYERS:
            tell("recordstart refused: other players are on your server",
                 "recordstart refused: other players are on your server - record when you are alone on it, or from the "
                 "main menu");
            return;
        default:
            break;
    }
    std::string base;
    if (argc == 2) {
        base = arg;
    } else {
        std::string ts;
        timestampTag(ts);
        base = "rec-" + ts;
    }
    std::string name = uniqueRecordName(base, recFileExists, NULL);
    if (name != base) log_info("recordstart: %s.rec exists, this recording becomes %s.rec", base.c_str(), name.c_str());
    g_replayLoops = 1;
    if (a == RS_START_SERVER || a == RS_RESTART_SERVER) {
        setRecordGametype();
        g_own = OS_STARTING;
        g_ownStartMs = lastQpcMs();
        g_ownRestart = a == RS_RESTART_SERVER;
        g_ownPrevServerId = serverId();
        g_ownSawDrop = false;
        if (!activate(M_RECORD, name, name, true)) return;
        mod_testmenu::start();
        cbuf("devmap %s", BENCH_MAP);
        if (a == RS_RESTART_SERVER) {
            _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstart: restarting as your Toujane record server for %s ...",
                        name.c_str());
            tell(line, "%s", line);
        } else {
            say("recordstart: starting your own Toujane record server for %s ...", name.c_str());
        }
    } else {
        if (!activate(M_RECORD, name, name, true)) return;
        _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstart: back to the start for %s ...", name.c_str());
        tell(line, "%s", line);
    }
}

static void cmdRecordStop() {
    if (g_mode == M_RECORD && g_state == ST_RUN && g_recordEnabled) {
        g_stopRecordRequested = true;
        log_info("recordstop: stop requested (%s)", g_recordTag.c_str());
        return;
    }
    if (g_mode == M_RECORD && g_byCommand && (g_state == ST_WAIT_SPAWN || g_state == ST_SETTLE)) {
        std::string name = g_recordTag;
        cancelSession(NULL);
        char line[160];
        _snprintf_s(line, sizeof(line), _TRUNCATE, "recordstop: %s cancelled", name.c_str());
        tell(line, "%s (the recording had not started yet)", line);
        return;
    }
    tell("recordstop: no recording running", "recordstop: no recording running (start one with recordstart <name>)");
}

bool privateRecordServer() { return g_own != OS_NONE; }

// ================================================================ install + self-test
void install() {
    hooks::onClInit([] {
        Cmd_AddCommand("recordstart", cmdRecordStart);
        Cmd_AddCommand("recordstop", cmdRecordStop);
    });
    if (patch::dryRun()) return;
    // The two commands work without any environment variable; the frame observer, the frame callback and the input
    // hook are only attached when a session actually starts (activate()).
    g_installed = true;

    char tagEnv[64], recEnv[64], replayEnv[64];
    bool bench = envOne("COD2O_BENCH");
    bool haveRec = envStr("COD2O_BENCH_RECORD", recEnv, sizeof(recEnv));
    bool haveReplay = envStr("COD2O_BENCH_REPLAY", replayEnv, sizeof(replayEnv));
    if (!bench && !haveRec && !haveReplay) return;

    std::string tag;
    if (envStr("COD2O_BENCH_TAG", tagEnv, sizeof(tagEnv))) sanitizeTag(tagEnv, tag);
    else timestampTag(tag);
    char loops[16];
    if (envStr("COD2O_BENCH_REPLAY_LOOPS", loops, sizeof(loops))) {
        int n = atoi(loops);
        if (n > 0 && n <= 100) g_replayLoops = n;
    }
    std::string rec;
    if (bench) {
        if (haveRec) sanitizeTag(recEnv, rec);
        activate(M_SCRIPT, tag, rec, false);
    } else if (haveRec) {
        sanitizeTag(recEnv, rec);
        activate(M_RECORD, tag, rec, false);
    } else {
        sanitizeTag(replayEnv, rec);
        activate(M_REPLAY, tag, rec, false);
    }
}

// ---- self-test helpers
static bool selfTestExists(const char* name, void* ctx) {
    const std::vector<std::string>* names = (const std::vector<std::string>*)ctx;
    for (const std::string& n : *names)
        if (n == name) return true;
    return false;
}

static RecFrame stFrame(int sdt, int buttons, int a1, float vyaw, int fwd) {
    RecFrame r = {};
    r.dtMs = (float)sdt;
    r.sdt = sdt;
    r.vyaw = vyaw;
    r.a[1] = a1;
    r.buttons = buttons;
    r.fwd = fwd;
    r.b8 = 9;
    r.b9 = 3;
    return r;
}

// Plays a timeline with ticks every `stepMs` and returns: attack presses delivered, ms the ADS bit (0x1000) was on,
// the number of ticks; `outs` gets every output.
static void stPlay(const std::vector<PlayFrame>& play, int stepMs, int* presses, int* adsMs, int* ticks,
                   std::vector<ReplayOut>* outs) {
    ReplayCursor c;
    c.reset(&play);
    *presses = 0;
    *adsMs = 0;
    *ticks = 0;
    int clock = 0, prevClock = 0;
    bool prevAds = false;
    for (int guard = 0; guard < 100000; guard++) {
        ReplayOut o;
        c.tick(clock, o);
        (*ticks)++;
        *presses += o.attackPresses;
        if (prevAds) *adsMs += clock - prevClock;
        prevAds = (o.buttons & 0x1000) != 0;
        if (outs) outs->push_back(o);
        if (o.done) break;
        prevClock = clock;
        clock += stepMs;
    }
}

// Pure checks run in COD2ONLINE_SELFTEST=1 (inside DllMain, dry run): phase table, stats math, formatting, record
// names, recordstart / fixed start rules, the time-based replay, the engine sites.
void selfTest() {
    int sumMs = 0;
    bool namesOk = true;
    for (int i = 0; i < PHASE_COUNT; i++) {
        sumMs += kPhases[i].durationMs;
        if (!kPhases[i].name || !kPhases[i].name[0] || kPhases[i].durationMs <= 0) namesOk = false;
        if (i > 0 && strcmp(kPhases[i].name, kPhases[i - 1].name) == 0) namesOk = false;
    }
    bool tableOk = namesOk && PHASE_COUNT == 10 && sumMs == 41000 && strcmp(kPhases[0].name, "idle") == 0 &&
                   strcmp(kPhases[PHASE_COUNT - 1].name, "walkturn2") == 0;
    if (tableOk)
        log_info("self-test: bench phase table ok (%d phases, %d ms: idle 3000, walk 4000, strafe 2000+2000, turn 4000, "
                 "walkturn 6000, zoom 3000, shoot 7000, walkback 4000, walkturn2 6000)", PHASE_COUNT, sumMs);
    else
        log_error("self-test: bench phase table wrong (%d phases, %d ms)", PHASE_COUNT, sumMs);

    // stats math: 1..100 ms frame times
    std::vector<float> f, p;
    for (int i = 1; i <= 100; i++) { f.push_back((float)i); p.push_back((float)(i * 0.1)); }
    PhaseStats s = computeStats(f, p);
    bool mathOk = s.frames == 100 && fabs(s.avgMs - 50.5) < 1e-6 && fabs(s.avgFps - 1000.0 / 50.5) < 1e-6 &&
                  fabs(s.medianMs - 50.5) < 1e-6 && fabs(s.p95Ms - 95.05) < 1e-3 && fabs(s.p99Ms - 99.01) < 1e-3 &&
                  fabs(s.maxMs - 100.0) < 1e-6 && fabs(s.lowMs - 100.0) < 1e-6 && fabs(s.lowFps - 10.0) < 1e-6 &&
                  s.over33 == 67 && s.over50 == 50 && s.over100 == 0 && fabs(s.presentMaxMs - 10.0) < 1e-4 &&
                  fabs(s.presentMedianMs - 5.05) < 1e-3 && s.hitches == 0 && s.dev10 == 90 && s.jitterStdMs > 28.0 &&
                  s.jitterStdMs < 29.6;
    // jitter thresholds on a small set: 10,10,20,40 -> median 15, all >10% off, one hitch (>30)
    std::vector<float> j = {10.0f, 10.0f, 20.0f, 40.0f};
    PhaseStats js = computeStats(j, j);
    mathOk = mathOk && fabs(js.medianMs - 15.0) < 1e-6 && js.dev10 == 4 && js.hitches == 1 &&
             js.over33 == 1 && js.over50 == 0;
    if (mathOk)
        log_info("self-test: bench stats ok (median 50.5 p95 95.05 p99 99.01 max 100, 1%% low 100 ms / 10 fps, "
                 ">33ms 67 >50ms 50, jitter thresholds 10/10/20/40: median 15, 4 off, 1 hitch)");
    else
        log_error("self-test: bench stats wrong (median %.3f p95 %.3f p99 %.3f max %.3f low %.3f over33 %d over50 %d "
                  "dev %d hitches %d)", s.medianMs, s.p95Ms, s.p99Ms, s.maxMs, s.lowMs, s.over33, s.over50, s.dev10,
                  s.hitches);

    // formatting: stats line, JSON fields, CSV header / rec header
    char line[1024];
    formatStats(line, sizeof(line), s);
    std::string jf = jsonStatsFields(s);
    bool fmtOk = strstr(line, "avg 19.8 fps (50.50 ms)") && strstr(line, "1% low 10.0 fps (100.00 ms)") &&
                 strstr(line, "median 50.50 p95 95.05 p99 99.01 max 100.00 ms") &&
                 strstr(line, ">33ms 67 >50ms 50 >100ms 0") &&
                 strstr(line, "present median 5.05 p95 9.5") && strstr(line, "max 10.00 ms") &&
                 strstr(line, "jitter stddev") && strstr(line, "hitches 0") &&
                 strstr(jf.c_str(), "\"frames\": 100") && strstr(jf.c_str(), "\"avg_fps\": 19.80") &&
                 strstr(jf.c_str(), "\"low1_fps\": 10.00") && strstr(jf.c_str(), "\"hitches\": 0");
    if (fmtOk) log_info("self-test: bench log/json formatting ok");
    else log_error("self-test: bench formatting wrong: %s | json: %s", line, jf.c_str());

    // record frame line + version 2 header lines + JSON string escaping
    RecFrame r = {16.7f, 16, 1.5f, 2.5f, 0.0f, {1, 2, 3}, 0x1001, 127, -127, 0, 1, 0, 0};
    char rl[256];
    _snprintf_s(rl, sizeof(rl), _TRUNCATE, "%d %.3f %d %.4f %.4f %.4f %d %d %d %d %d %d %d %d %d %d", 0, r.dtMs,
                r.sdt, r.vpitch, r.vyaw, r.vroll, r.a[0], r.a[1], r.a[2], r.buttons, r.fwd, r.right, r.b8, r.b9,
                r.b1a, r.b1b);
    int i0 = 0, sdt = 0, a0 = 0, a1 = 0, a2 = 0, btn = 0, fw = 0, rt = 0, b8 = 0, b9 = 0, b1a = 0, b1b = 0;
    float dt = 0, vp = 0, vy = 0, vr = 0;
    bool recFmt = sscanf_s(rl, "%d %f %d %f %f %f %d %d %d %d %d %d %d %d %d %d", &i0, &dt, &sdt, &vp, &vy, &vr,
                           &a0, &a1, &a2, &btn, &fw, &rt, &b8, &b9, &b1a, &b1b) == 16 && i0 == 0 &&
                  fabs(dt - 16.7f) < 0.01 && sdt == 16 && a0 == 1 && a2 == 3 && btn == 0x1001 && fw == 127 &&
                  rt == -127 && b1a == 0 && b1b == 0 && jsonStr("a\"b").find("a\\\"b") != std::string::npos;
    RecInfo hi;
    recInfoUnknown(hi);
    int ver = 0, frames = -1;
    bool hdr = parseRecHeaderLine("cod2o-bench-rec 2\n", &ver, &frames, hi) &&
               parseRecHeaderLine("duration 41003 41012.5\n", &ver, &frames, hi) &&
               parseRecHeaderLine("presses 4\n", &ver, &frames, hi) && parseRecHeaderLine("shots 3\n", &ver, &frames, hi) &&
               parseRecHeaderLine("end 1.50 -2.00 216.13 -1.00 -40.25 0.00 41040\n", &ver, &frames, hi) &&
               parseRecHeaderLine("frames 2463\n", &ver, &frames, hi) && parseRecHeaderLine("map mp_toujane\n", &ver, &frames, hi) &&
               parseRecHeaderLine("start 921.00 1646.00 216.00 0.00 0.00\n", &ver, &frames, hi) &&
               !parseRecHeaderLine("0 0.000 0 0.0 0.0 0.0 0 0 0 0 0 0 9 3 0 0\n", &ver, &frames, hi) && ver == 2 &&
               frames == 2463 && hi.gameMs == 41003 && fabs(hi.wallMs - 41012.5) < 1e-6 && hi.presses == 4 &&
               hi.shots == 3 && hi.haveEnd && fabs(hi.end[4] + 40.25f) < 1e-4f && hi.endAtMs == 41040 &&
               !hi.haveStart;   // version 2: no start pose (the replay uses the nominal fixed start)
    // version 3: the pose the recording really started from (Peter's 0.2.27 recording started 72 units off)
    RecInfo h3;
    recInfoUnknown(h3);
    bool hdr3 = parseRecHeaderLine("cod2o-bench-rec 3\n", &ver, &frames, h3) &&
                parseRecHeaderLine("startpose 993.20 1630.20 156.13 0.00 12.50 0.00 0 65000 0\n", &ver, &frames, h3) &&
                ver == 3 && h3.haveStart && h3.haveStartDelta && fabs(h3.start[0] - 993.2f) < 1e-3f &&
                fabs(h3.start[1] - 1630.2f) < 1e-3f && fabs(h3.start[2] - 156.13f) < 1e-3f && fabs(h3.start[4] - 12.5f) < 1e-4f &&
                h3.startDelta[0] == 0 && h3.startDelta[1] == 65000 && h3.startDelta[2] == 0;
    if (recFmt && hdr && hdr3)
        log_info("self-test: bench record format ok (frame line 16 fields, %.1f ms, serverTime delta %d, buttons 0x%X; "
                 "version 2 header: duration, presses, shots, end pose; version 3: start pose + delta_angles)", dt, sdt, btn);
    else
        log_error("self-test: bench record format wrong: %s (header %d, version 3 %d)", rl, hdr ? 1 : 0, hdr3 ? 1 : 0);

    // holding the player still during the fixed start, and a version 3 replay's start
    UserCmd hc = {};
    hc.forwardmove = 127; hc.rightmove = -127; hc.buttons = 0x1001; hc.b8 = 9; hc.b9 = 3;
    hc.angles[0] = 100; hc.angles[1] = 2000; hc.angles[2] = 0;
    const int zero[3] = {0, 0, 0};
    bool hadInput = holdCmd(&hc, zero);
    UserCmd again = hc;
    bool hadInput2 = holdCmd(&again, zero);
    bool holdOk = hadInput && !hadInput2 && hc.forwardmove == 0 && hc.rightmove == 0 && hc.buttons == 0 &&
                  hc.angles[0] == 0 && hc.angles[1] == 0 && hc.angles[2] == 0 && hc.b8 == 9 && hc.b9 == 3;
    FixedTarget nt, vt, rd;
    nominalTarget(nt);
    targetFromRecording(h3, vt);               // delta 0 65000 0
    RecInfo h3z = h3;
    h3z.startDelta[1] = 0;
    targetFromRecording(h3z, rd);              // delta 0
    int yaw125 = angleToShort(12.5f);          // 2275
    bool targetOk = !nt.fromRecording && nt.x == START_X && nt.holdCmd[0] == 0 && nt.holdCmd[1] == 0 &&
                    vt.fromRecording && fabs(vt.x - 993.2f) < 1e-3f && fabs(vt.z - 156.13f) < 1e-3f &&
                    fabs(vt.yaw - 12.5f) < 1e-4f && yaw125 == 2275 && vt.holdCmd[0] == 0 &&
                    vt.holdCmd[1] == ((yaw125 - 65000) & 0xffff) && vt.holdCmd[2] == 0 &&
                    rd.holdCmd[1] == yaw125 && fabs(rd.holdView[1] - 12.4969f) < 1e-3f &&
                    angleToShort(-1.44f) == 65274;   // CL_CreateCmd's ANGLE2SHORT (truncation, as in a real recording)
    if (holdOk && targetOk)
        log_info("self-test: bench fixed start hold ok (movement, buttons and turning dropped, weapon kept; version 3 "
                 "replay target: the recorded feet position and view yaw, hold angles from the recorded delta_angles)");
    else
        log_error("self-test: bench fixed start hold wrong (hold %d, target %d: %d %d %d)", holdOk ? 1 : 0,
                  targetOk ? 1 : 0, vt.holdCmd[0], vt.holdCmd[1], vt.holdCmd[2]);

    // record names: valid characters, default/unique names
    std::vector<std::string> taken = {"peter1", "peter1-2", "x_1"};
    bool namesRuleOk = validRecordName("peter1") && validRecordName("Rec-2026_12") && !validRecordName("") &&
                       !validRecordName("a b") && !validRecordName("a.b") && !validRecordName("..\\x") &&
                       !validRecordName("p/1") && !validRecordName("0123456789012345678901234567890123456789X") &&
                       uniqueRecordName("peter1", selfTestExists, &taken) == "peter1-3" &&
                       uniqueRecordName("peter2", selfTestExists, &taken) == "peter2" &&
                       uniqueRecordName("x_1", selfTestExists, &taken) == "x_1-2";
    if (namesRuleOk)
        log_info("self-test: recordstart names ok (letters/digits/-/_ only, max 40; peter1 taken twice -> peter1-3)");
    else
        log_error("self-test: recordstart names wrong");

    // recordstart / fixed start rules
    ServerView menuV = {1, false, false, false, false, -1, -1};
    ServerView loadingV = {1, true, true, true, false, 0, 0};
    ServerView remoteV = {CLIENT_STATE_ACTIVE, false, false, true, false, -1, -1};
    ServerView hostOthersV = {CLIENT_STATE_ACTIVE, true, true, true, true, 1, 0};
    ServerView hostUnknownV = {CLIENT_STATE_ACTIVE, true, true, true, true, -1, -1};
    ServerView ownV = {CLIENT_STATE_ACTIVE, true, true, true, true, 0, 0};
    // Peter 2026-12-22 18:02: "client state 8, server running 1, local 1, map mp_toujane, own record server 0, other
    // players 0" - his own (empty) Toujane match. Refused on 0.2.27; must start now.
    ServerView peterV = {CLIENT_STATE_ACTIVE, true, true, true, false, 0, 0};
    ServerView otherMapV = {CLIENT_STATE_ACTIVE, true, true, false, false, 0, 0};       // own match, other map/gametype
    ServerView matchOthersV = {CLIENT_STATE_ACTIVE, true, true, false, false, 2, 0};    // own match with 2 players
    ServerView ownLoadingV = {5, true, true, true, false, 0, 0};                        // own listen server loading
    ServerView connectingV = {5, false, false, false, false, -1, -1};
    bool rulesOk = decideRecordStart(menuV, false) == RS_START_SERVER &&
                   decideRecordStart(menuV, true) == RS_REFUSE_BUSY &&
                   decideRecordStart(peterV, true) == RS_REFUSE_BUSY &&
                   decideRecordStart(loadingV, false) == RS_REFUSE_STARTING &&
                   decideRecordStart(remoteV, false) == RS_REFUSE_REMOTE &&
                   decideRecordStart(connectingV, false) == RS_REFUSE_REMOTE &&
                   decideRecordStart(hostOthersV, false) == RS_REFUSE_PLAYERS &&
                   decideRecordStart(hostUnknownV, false) == RS_REFUSE_PLAYERS &&
                   decideRecordStart(matchOthersV, false) == RS_REFUSE_PLAYERS &&
                   decideRecordStart(ownLoadingV, false) == RS_REFUSE_STARTING &&
                   decideRecordStart(peterV, false) == RS_RESTART_SERVER &&
                   decideRecordStart(otherMapV, false) == RS_RESTART_SERVER &&
                   decideRecordStart(ownV, false) == RS_RECORD_HERE &&
                   checkFixedStart(remoteV) == FS_REMOTE && checkFixedStart(menuV) == FS_REMOTE &&
                   checkFixedStart(hostOthersV) == FS_PLAYERS && checkFixedStart(hostUnknownV) == FS_UNKNOWN &&
                   checkFixedStart(otherMapV) == FS_MAP && checkFixedStart(ownV) == FS_OK &&
                   checkFixedStart(peterV) == FS_OK;
    if (rulesOk)
        log_info("self-test: recordstart rules ok (main menu -> own server; own match with nobody else, any map (Peter's "
                 "Toujane match: client 8, server 1, local 1, own record server 0, other players 0) -> restart as the "
                 "record server; record server -> back to the start; remote server, other players -> refused; fixed "
                 "start only on the own listen server with nobody else, on mp_toujane)");
    else
        log_error("self-test: recordstart rules wrong");

    // time-based replay: recorded at 8 ms steps (1 frame tap of attack at 24 ms, ADS held over 32..120 ms), a double tap
    // 2 ms apart, a 0-delta frame the server never ran; played at 17 ms, 1 ms and 50 ms steps
    std::vector<RecFrame> rec;
    rec.push_back(stFrame(0, 0, 0, 0.0f, 0));
    for (int t = 8; t <= 200; t += 8) {
        int b = 0;
        if (t == 24) b |= 1;
        if (t >= 40 && t <= 120) b |= 0x1000;
        if (t == 160 || t == 176) b |= 1;
        rec.push_back(stFrame(8, b, (t * 64) & 0xffff, t * 0.5f, t >= 64 ? 127 : 0));
        if (t == 96) rec.push_back(stFrame(0, 0x1001, 0, 0.0f, 0));   // same serverTime: never ran
    }
    std::vector<PlayFrame> play;
    buildPlayback(rec, play);
    int recPresses = countPresses(play, 0);
    int pr17, ads17, tk17, pr1, ads1, tk1, pr50, ads50, tk50;
    stPlay(play, 17, &pr17, &ads17, &tk17, NULL);
    stPlay(play, 1, &pr1, &ads1, &tk1, NULL);
    stPlay(play, 50, &pr50, &ads50, &tk50, NULL);
    // double tap inside one 20 ms tick: press, release, press
    std::vector<RecFrame> dbl;
    dbl.push_back(stFrame(0, 0, 0, 0.0f, 0));
    for (int t = 2; t <= 40; t += 2) dbl.push_back(stFrame(2, (t == 10 || t == 14) ? 1 : 0, 0, 0.0f, 0));
    std::vector<PlayFrame> dplay;
    buildPlayback(dbl, dplay);
    std::vector<ReplayOut> douts;
    int prD, adsD, tkD;
    stPlay(dplay, 20, &prD, &adsD, &tkD, &douts);
    bool dblSeq = douts.size() >= 4 && (douts[1].buttons & 1) && !(douts[2].buttons & 1) && (douts[3].buttons & 1);
    // angles: interpolation the short way round (65530 -> 10) and between view yaws
    bool angOk = lerpShortAngle(65530, 10, 0.5) == 2 && lerpShortAngle(10, 65530, 0.5) == 2 &&
                 lerpShortAngle(100, 300, 0.25) == 150 && fabs(lerpAngle(359.0f, 1.0f, 0.5) - 360.0f) < 1e-4f &&
                 fabs(lerpAngle(-1119.0f, -1121.0f, 0.5) + 1120.0f) < 1e-3f;
    ReplayCursor mid;
    mid.reset(&play);
    ReplayOut mo;
    mid.tick(12, mo);   // between the frames at 8 ms (yaw 4, a 512) and 16 ms (yaw 8, a 1024)
    bool midOk = fabs(mo.view[1] - 6.0f) < 1e-3f && mo.a[1] == 768 && mo.b8 == 9 && mo.b9 == 3;
    bool replayOk = play.size() == 26 && play.back().t == 200 && recPresses == 3 && pr17 == 3 && pr1 == 3 &&
                    pr50 == 3 && prD == 2 && dblSeq && ads1 == 88 && ads17 >= 80 && ads17 <= 104 &&
                    angOk && midOk;
    if (replayOk)
        log_info("self-test: bench time-based replay ok (timeline %d frames / %d ms, a 0-delta frame dropped; attack "
                 "presses %d recorded -> %d at 17 ms, %d at 1 ms, %d at 50 ms steps; double tap in one step -> press, "
                 "release, press; ADS hold 88 ms -> %d ms at 1 ms, %d ms at 17 ms steps; angles the short way round)",
                 (int)play.size(), play.back().t, recPresses, pr17, pr1, pr50, ads1, ads17);
    else
        log_error("self-test: bench time-based replay wrong (frames %d, end %d, presses %d/%d/%d/%d, double %d seq %d, "
                  "ads %d/%d, angles %d, mid %d: yaw %.3f a %d)", (int)play.size(), play.empty() ? -1 : play.back().t,
                  recPresses, pr17, pr1, pr50, prD, dblSeq ? 1 : 0, ads1, ads17, angOk ? 1 : 0, midOk ? 1 : 0,
                  mo.view[1], mo.a[1]);

    // engine sites + the CL_CreateCmd call site (dry run: verifies the expected target bytes only)
    const char* bad = "";
    int nb = checkEngineSites(&bad);
    if (nb == 0) log_info("self-test: bench engine sites ok (%d sites: server view, devmap/sv_cheats, messages, ammo, pose)",
                          ENGINE_SITE_COUNT);
    else log_error("self-test: bench engine sites: %d differ (first: %s)", nb, bad);
    uintptr_t orig = 0;
    bool site = patch::call("CL_CreateCmd (bench record/replay)", SITE_CL_CREATECMD, (void*)createCmdThunk,
                            FN_CL_CREATECMD, &orig);
    if (site) log_info("self-test: bench CL_CreateCmd call site ok (0x%08X -> 0x%08X)", (unsigned)SITE_CL_CREATECMD,
                       (unsigned)FN_CL_CREATECMD);
    else log_error("self-test: bench CL_CreateCmd call site 0x%08X unexpected", (unsigned)SITE_CL_CREATECMD);
}

}  // namespace mod_bench
