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
// Record / replay of a real player's input (no OS input is ever read, captured or injected):
//
//   COD2O_BENCH_RECORD=demo1       (or console: cod2o_bench_record demo1) after the same fixed start, records the
//                                  engine's own per-frame usercmd (angles, forward/right movement, buttons) and the
//                                  client view angles to bench\demo1.rec until `cod2o_bench_record_stop` (console) or
//                                  COD2O_BENCH_RECORD_SECONDS seconds. Peter plays his own round loop on his Mac and
//                                  stops it; the file is tiny text.
//   COD2O_BENCH_REPLAY=demo1       (or console: cod2o_bench_replay demo1) after the same fixed start, feeds each
//                                  recorded usercmd back into the same client input path (the CL_CreateCmd output,
//                                  hooked at exe 0x00408BD5) and sets the same view angles, so the run repeats with
//                                  the same input; the bench measures it (one `replay` phase, per-second lines).
//                                  COD2O_BENCH_REPLAY_LOOPS=n repeats the recording n times (fixed start re-applied
//                                  at every loop). The replay clock is the accumulated recorded frame dt, so the
//                                  timeline is the same at any frame rate.
//   COD2O_BENCH=1 + COD2O_BENCH_RECORD=tag records the scripted bench's own usercmd stream (the test does this and
//   replays it).
//
// Optional: COD2O_BENCH_SETTLE_MS (default 3000), COD2O_BENCH_QUIT=1 quits the game when the run is done,
// COD2O_BENCH_SHOTS=1 back-buffer screenshots per key phase (auto in COD2ONLINE_TESTMODE=1).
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

// Fixed start on mp_toujane: mp_tdm_spawn at (2569 2274 105) yaw 210 from the map's entity lump. Same for the
// scripted bench, a manual record and a replay. The weapon is the scoped Lee-Enfield (allies sniper) with full ammo.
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

static PhaseStats computeStats(const std::vector<float>& frameMs, const std::vector<float>& presentMs) {
    PhaseStats s = {};
    s.frames = (int)frameMs.size();
    if (s.frames <= 0) return s;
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
    _snprintf_s(out, cap, _TRUNCATE,
                "%.2f s, %d frames: avg %.1f fps (%.2f ms), 1%% low %.1f fps (%.2f ms), median %.2f p95 %.2f p99 %.2f "
                "max %.2f ms, >33ms %d >50ms %d >100ms %d, present median %.2f p95 %.2f max %.2f ms, jitter stddev "
                "%.2f ms, >10%% %d, hitches %d",
                s.durationMs / 1000.0, s.frames, s.avgFps, s.avgMs, s.lowFps, s.lowMs, s.medianMs, s.p95Ms,
                s.p99Ms, s.maxMs, s.over33, s.over50, s.over100, s.presentMedianMs, s.presentP95Ms, s.presentMaxMs,
                s.jitterStdMs, s.dev10, s.hitches);
}

static std::string jsonStatsFields(const PhaseStats& s) {
    char buf[1024];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "\"duration_s\": %.3f, \"frames\": %d, \"avg_fps\": %.2f, \"avg_ms\": %.3f, \"low1_fps\": %.2f, "
                "\"low1_ms\": %.3f, \"median_ms\": %.3f, \"p95_ms\": %.3f, \"p99_ms\": %.3f, \"max_ms\": %.3f, "
                "\"over33\": %d, \"over50\": %d, \"over100\": %d, \"present_median_ms\": %.3f, "
                "\"present_p95_ms\": %.3f, \"present_max_ms\": %.3f, \"jitter_stddev_ms\": %.3f, "
                "\"jitter_over10pct\": %d, \"hitches\": %d",
                s.durationMs / 1000.0, s.frames, s.avgFps, s.avgMs, s.lowFps, s.lowMs, s.medianMs, s.p95Ms,
                s.p99Ms, s.maxMs, s.over33, s.over50, s.over100, s.presentMedianMs, s.presentP95Ms,
                s.presentMaxMs, s.jitterStdMs, s.dev10, s.hitches);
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
static void resetSessionKeepRec();
static void endPhase();

static BenchMode g_mode = M_NONE;
static BenchState g_state = ST_OFF;
static std::string g_tag;
static std::string g_recordTag;          // record output / replay input
static bool g_recordEnabled = false;     // record the input of this run
static int g_replayLoops = 1;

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
struct FrameRec { float tMs; uint8_t phase; float frameMs; float presentMs; };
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


static std::vector<std::string> g_fixedQueue;
static double g_fixedNextMs = 0;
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

static bool currentWeaponMatchesFixed() {
    const uintptr_t base = 0x01744380;   // g_entities, stride 0x230 (entity 0 = the listen host)
    void* client = *(void**)(base + 0x158);
    if (!client) return false;
    int cur = *(int*)((uintptr_t)client + 0xd4);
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

static void sendFixedStart() {
    // Host/listen server: sv_cheats is a DVAR_INIT dvar (the console `set` refuses it: "sv_cheats is read only"),
    // so it is set through the engine's dvar API (the cheat checks read the current value). The engine commands are
    // sent one per 250 ms frame batch: several client->server commands in the same frame were not all applied.
    dvar_t* cheats = Dvar_FindVar("sv_cheats");
    if (cheats && cheats->type == 0) {
        Dvar_SetBool(cheats, true);
        cheats->current.boolean = true;
        cheats->modified = true;
    }
    // The game code's cheat check reads its own dvar pointer at exe 0x01897DEC (G_InitGame registers sv_cheats there),
    // which is not always the dvar Dvar_FindVar returns: set it too.
    dvar_t* gameCheats = *(dvar_t**)0x01897DEC;
    if (gameCheats && gameCheats->type == 0) {
        Dvar_SetBool(gameCheats, true);
        gameCheats->current.boolean = true;
        gameCheats->modified = true;
    }
    g_fixedQueue.clear();
    fixedQueuePush("give %s", FIXED_WEAPON);
    fixedQueuePush("give ammo");
    fixedQueuePush("setviewpos %.0f %.0f %.0f %.0f", START_X, START_Y, START_Z, START_YAW);
    g_fixedNextMs = lastQpcMs();
    g_settleTimerStarted = false;
    log_info("bench: fixed start: team allies (join menu), weapon %s, ammo full, setviewpos %.0f %.0f %.0f yaw %.0f (sv_cheats set)",
             FIXED_WEAPON, START_X, START_Y, START_Z, START_YAW);
}

// ---------------------------------------------------------------- record / replay file
struct RecFrame {
    float dtMs;
    int sdt;             // cmd serverTime delta since the previous frame (ms): keeps the server clock identical
    float vpitch, vyaw, vroll;
    int a[3];
    int buttons;
    int fwd, right;
    int b8, b9, b1a, b1b;
};

static std::vector<RecFrame> g_rec;

static bool writeRec(const char* tag) {
    char file[MAX_PATH], path[MAX_PATH];
    _snprintf_s(file, sizeof(file), _TRUNCATE, "%s.rec", tag);
    benchPath(file, path, sizeof(path));
    FILE* f = NULL;
    if (fopen_s(&f, path, "w") || !f) {
        log_error("bench: cannot write %s", path);
        return false;
    }
    fprintf(f, "cod2o-bench-rec 1\n");
    fprintf(f, "map %s\n", BENCH_MAP);
    fprintf(f, "start %.2f %.2f %.2f %.2f %.2f\n", START_X, START_Y, START_Z, START_YAW, START_PITCH);
    fprintf(f, "frames %d\n", (int)g_rec.size());
    fprintf(f, "# i dt_ms serverTime_delta_ms viewPitch viewYaw viewRoll cmdA0 cmdA1 cmdA2 buttons fwd right b8 b9 b1a b1b\n");
    for (size_t i = 0; i < g_rec.size(); i++) {
        const RecFrame& r = g_rec[i];
        fprintf(f, "%d %.3f %d %.4f %.4f %.4f %d %d %d %d %d %d %d %d %d %d\n", (int)i, r.dtMs, r.sdt, r.vpitch,
                r.vyaw, r.vroll, r.a[0], r.a[1], r.a[2], r.buttons, r.fwd, r.right, r.b8, r.b9, r.b1a, r.b1b);
    }
    fclose(f);
    log_info("bench: recorded %d frames to %s", (int)g_rec.size(), path);
    return true;
}

static bool readRec(const char* tag, int* outCount) {
    g_rec.clear();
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
    bool ok = true;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cod2o-bench-rec ", 16) == 0) {
            version = atoi(line + 16);
        } else if (strncmp(line, "frames ", 7) == 0) {
            frames = atoi(line + 7);
        } else if (line[0] == '#' || line[0] == 'm' || line[0] == 's' || line[0] == '\n' || line[0] == '\r') {
            continue;
        } else {
            RecFrame r = {};
            int idx = 0;
            if (sscanf_s(line, "%d %f %d %f %f %f %d %d %d %d %d %d %d %d %d %d", &idx, &r.dtMs, &r.sdt,
                         &r.vpitch, &r.vyaw, &r.vroll, &r.a[0], &r.a[1], &r.a[2], &r.buttons, &r.fwd, &r.right,
                         &r.b8, &r.b9, &r.b1a, &r.b1b) == 16) {
                g_rec.push_back(r);
            }
        }
    }
    fclose(f);
    if (version != 1 || frames < 0 || (int)g_rec.size() != frames) {
        log_error("bench: bad recording %s (version %d, frames %d, read %d)", path, version, frames, (int)g_rec.size());
        return false;
    }
    if (outCount) *outCount = (int)g_rec.size();
    log_info("bench: loaded recording %s (%d frames)", path, (int)g_rec.size());
    return ok;
}

// ---------------------------------------------------------------- frame observer (Present, any thread)
static void frameObserver(double frameMs, double presentMs) {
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
        g_frames.push_back(r);
        g_secFrames.push_back((float)frameMs);
        g_secPresent.push_back((float)presentMs);
    }
    benchUnlock();
}

// ---------------------------------------------------------------- input hook: record + replay
static void logReplayChange(const RecFrame& f, const RecFrame* prev, int frameIdx, bool first) {
    if (first) {
        log_info("bench: replay frame 0: move fwd=%d right=%d buttons=0x%X view yaw %.1f pitch %.1f", f.fwd, f.right,
                 f.buttons, f.vyaw, f.vpitch);
        return;
    }
    if (f.fwd != prev->fwd || f.right != prev->right) {
        log_info("bench: replay: move fwd=%d right=%d (frame %d)", f.fwd, f.right, frameIdx);
    }
    if (f.buttons != prev->buttons) {
        log_info("bench: replay: buttons 0x%X -> 0x%X fire=%d (frame %d)", prev->buttons, f.buttons, f.buttons & 1,
                 frameIdx);
    }
}

static double g_recLastMs = 0;
static bool g_recHaveLast = false;
static int g_recLastServerTime = 0;

static void recordCmd(UserCmd* cmd) {
    RecFrame r = {};
    double now = lastQpcMs();
    r.dtMs = g_recHaveLast ? (float)(now - g_recLastMs) : 0.0f;
    if (r.dtMs < 0) r.dtMs = 0;
    r.sdt = g_recHaveLast ? cmd->serverTime - g_recLastServerTime : 0;
    if (r.sdt < 0) r.sdt = 0;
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
    if (g_rec.size() >= 200000) g_recordEnabled = false;   // safety cap
}

static int g_replayIndex = 0;
static int g_replayLoop = 0;
static bool g_replayInputDone = false;
static bool g_replayPaused = false;
static double g_replayPauseUntil = 0;
static bool g_replayHavePrev = false;
static RecFrame g_replayPrev = {};
static bool g_replayServerTimeSet = false;
static int g_replayServerTime = 0;

static void replayApply(UserCmd* cmd) {
    if (g_rec.empty()) return;
    if (g_replayPaused) {
        if (lastQpcMs() < g_replayPauseUntil) return;
        g_replayPaused = false;
    }
    if (g_replayInputDone) return;
    if (g_replayIndex >= (int)g_rec.size()) {
        g_replayLoop++;
        if (g_replayLoop >= g_replayLoops) {
            g_replayInputDone = true;
            log_info("bench: replay: input done (%d loops)", g_replayLoops);
            return;
        }
        sendFixedStart();
        g_replayIndex = 0;
        g_replayServerTimeSet = false;
        g_replayPaused = true;
        g_replayPauseUntil = lastQpcMs() + 500.0;
        log_info("bench: replay: loop %d/%d, fixed start re-applied", g_replayLoop + 1, g_replayLoops);
        return;
    }
    const RecFrame& f = g_rec[g_replayIndex];
    if (g_replayServerTimeSet) g_replayServerTime += f.sdt;
    else { g_replayServerTime = cmd->serverTime; g_replayServerTimeSet = true; }
    cmd->serverTime = g_replayServerTime;
    cmd->buttons = f.buttons;
    cmd->angles[0] = f.a[0]; cmd->angles[1] = f.a[1]; cmd->angles[2] = f.a[2];
    cmd->b8 = (uint8_t)f.b8; cmd->b9 = (uint8_t)f.b9;
    cmd->forwardmove = (int8_t)f.fwd; cmd->rightmove = (int8_t)f.right;
    cmd->b1a = (uint8_t)f.b1a; cmd->b1b = (uint8_t)f.b1b;
    setViewAngles(f.vpitch, f.vyaw, f.vroll);
    if (g_replayIndex == 0) {
        logReplayChange(f, NULL, 0, true);
    } else {
        logReplayChange(f, &g_replayPrev, g_replayIndex, false);
    }
    g_replayPrev = f;
    g_replayHavePrev = true;
    g_replayClockMs += f.dtMs;
    g_replayIndex++;
}

static void onUserCmd(UserCmd* cmd) {
    if (!cmd) return;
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
static std::vector<PhaseDef> g_phaseList;   // copy of the table used for this run (scripted)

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
    PhaseStats total = computeStats(allF, allP);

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
    fprintf(f, "  \"phases\": [\n");
    for (size_t p = 0; p < g_phaseNames.size() && p < g_phaseStats.size(); p++) {
        fprintf(f, "    {\"name\": %s, %s}%s\n", jsonStr(g_phaseNames[p].c_str()).c_str(),
                jsonStatsFields(g_phaseStats[p]).c_str(), p + 1 < g_phaseNames.size() ? "," : "");
    }
    fprintf(f, "  ],\n");
    fprintf(f, "  \"total\": {%s}\n", jsonStatsFields(total).c_str());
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
    fprintf(f, "t_ms,phase,frame_ms,present_ms\n");
    for (const FrameRec& r : g_frames) {
        const char* pn = r.phase < g_phaseNames.size() ? g_phaseNames[r.phase].c_str() : "?";
        fprintf(f, "%.3f,%s,%.3f,%.3f\n", r.tMs, pn, r.frameMs, r.presentMs);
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
    PhaseStats s = computeStats(fm, pm);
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

static void endReplayPhase() {
    // called from onFrame after the replay input stream finished (+ a couple of frames for the last input)
    std::vector<float> fm, pm;
    benchLock();
    fm = g_phaseFrames[0];
    pm = g_phasePresent[0];
    benchUnlock();
    PhaseStats s = computeStats(fm, pm);
    if (!g_phaseStats.empty()) g_phaseStats[0] = s;
    logPhaseStats(g_phaseNames.empty() ? "replay" : g_phaseNames[0].c_str(), s);
    finishSession();
}

static const char* g_finishKind = "";   // "script", "record", "replay"

static void finishSession() {
    if (g_state != ST_RUN) return;
    // stop input, restore cl_yawspeed
    cbuf("-forward"); cbuf("-back"); cbuf("-moveright"); cbuf("-moveleft"); cbuf("-left"); cbuf("-right");
    cbuf("-attack"); cbuf("leaveads");
    if (g_haveSavedYawSpeed) {
        setDvarFloat("cl_yawspeed", g_savedYawSpeed);
        g_haveSavedYawSpeed = false;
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
    {
        std::vector<float> allF, allP;
        for (size_t p = 0; p < g_phaseFrames.size(); p++) {
            allF.insert(allF.end(), g_phaseFrames[p].begin(), g_phaseFrames[p].end());
            allP.insert(allP.end(), g_phasePresent[p].begin(), g_phasePresent[p].end());
        }
        PhaseStats total = computeStats(allF, allP);
        char sbuf[1024];
        formatStats(sbuf, sizeof(sbuf), total);
        log_info("bench: summary: %s", sbuf);
    }

    log_info("bench: run done (%s, tag %s)", g_finishKind, g_tag.c_str());
    int swap = 0, hz = 0;
    unsigned reqI = 0, effI = 0;
    mod_framepacing::presentInfo(&swap, &reqI, &effI, &hz);
    writeJson(g_settleMs, swap, reqI, effI, hz);
    writeCsv();
    if (envOne("COD2O_BENCH_QUIT")) cbuf("quit");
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

// ---------------------------------------------------------------- main per-frame logic
static void benchFrame() {
    if (g_state == ST_OFF || g_state == ST_DONE) return;
    if (isDedicated()) return;
    double now = lastQpcMs();
    double dt = g_stateFrames > 0 && g_lastFrameQpc > 0 ? now - g_lastFrameQpc : 0.0;
    g_lastFrameQpc = now;
    if (dt < 0) dt = 0;

    if (*(volatile int*)VAR_CLIENT_STATE != CLIENT_STATE_ACTIVE) {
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
        if (inJoinMenu()) {
            g_noMenuMs = 0;
            g_stateFrames = 0;
            return;
        }
        g_noMenuMs += dt;
        g_stateFrames++;
        if (g_noMenuMs >= 1200.0 && g_stateFrames >= 8) {
            log_info("bench: in game (spawned), fixing start pose");
            sendFixedStart();
            g_state = ST_SETTLE;
            g_stateStartMs = now;
            g_stateFrames = 0;
            g_settleFrames = 0;
        }
        return;
    }

    if (g_state == ST_SETTLE) {
        // engine commands one per 250 ms, then the settle timer
        if (!g_fixedQueue.empty()) {
            if (now >= g_fixedNextMs) {
                const std::string& cmd = g_fixedQueue.front();
                log_info("bench: fixed start cmd: %s", cmd.c_str());
                cbuf("%s", cmd.c_str());
                g_fixedQueue.erase(g_fixedQueue.begin());
                g_fixedNextMs = now + 350.0;
            }
            return;
        }
        if (!g_settleTimerStarted) {
            g_settleTimerStarted = true;
            g_settleTimerStartMs = now;
            g_settleFrames = 0;
            if (currentWeaponMatchesFixed())
                log_info("bench: fixed start weapon ok: %s", FIXED_WEAPON);
            else
                log_error("bench: fixed start weapon check FAILED: active weapon is not %s; pick the Scoped Lee-Enfield in the weapon menu", FIXED_WEAPON);
        }
        // keep the exact start view while the map streams in
        if (g_settleFrames >= 2) setViewAngles(START_PITCH, START_YAW, 0.0f);
        // setviewpos leaves EF_TELEPORT_BIT set in the server player state; while that bit is on, client movement
        // input is not applied to the predicted player (the player stands still). Clear it once the teleport is in.
        {
            void* cl = *(void**)(0x01744380 + 0x158);
            if (cl) *(int*)((uintptr_t)cl + 0xa0) &= ~2;
        }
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
            if (fabs(pos[0] - START_X) > 120.0f || fabs(pos[1] - START_Y) > 120.0f ||
                pos[2] < START_Z - 200.0f || pos[2] > START_Z + 250.0f)
                log_error("bench: fixed start check FAILED: vieworg (%.1f %.1f %.1f) is not near target (%.0f %.0f %.0f)",
                          pos[0], pos[1], pos[2], START_X, START_Y, START_Z);
            else
                log_info("bench: fixed start check ok: vieworg (%.1f %.1f %.1f) near target (%.0f %.0f %.0f), yaw %.1f",
                         pos[0], pos[1], pos[2], START_X, START_Y, START_Z, ang[1]);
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
        // metrics already collected by the observer; stop is requested by console command or timer
        static double maxSec = -1;
        if (maxSec < 0) maxSec = envDouble("COD2O_BENCH_RECORD_SECONDS", -1.0);
        if ((maxSec > 0 && now - g_stateStartMs >= maxSec * 1000.0) || g_stopRecordRequested) {
            log_info("bench: record stop (%s)", g_stopRecordRequested ? "console command" : "time limit");
            endReplayPhaseLike();
        }
    } else if (g_mode == M_REPLAY) {
        float fov = *(const float*)VAR_REFDEF_FOVX;
        if (fabs(fov - g_replayLastLoggedFov) > 5.0f) {
            if (g_replayLastLoggedFov > 0)
                log_info("bench: replay: zoom fov %.1f -> %.1f (frame %d)", g_replayLastLoggedFov, fov, g_replayIndex);
            g_replayLastLoggedFov = fov;
        }
        // per-second lines on the accumulated recorded clock
        while (g_replayClockMs >= g_replayNextSecMs) {
            std::vector<float> fm, pm;
            benchLock();
            fm.swap(g_secFrames);
            pm.swap(g_secPresent);
            benchUnlock();
            if (!fm.empty()) {
                PhaseStats s = computeStats(fm, pm);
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
    if (g_mode == M_RECORD) {
        if (g_recordEnabled) { /* finishRecording is called in finishSession */ }
    }
    std::vector<float> fm, pm;
    benchLock();
    if (!g_phaseFrames.empty()) { fm = g_phaseFrames[0]; pm = g_phasePresent[0]; }
    g_curPhase = -1;
    benchUnlock();
    PhaseStats s = computeStats(fm, pm);
    if (!g_phaseStats.empty()) g_phaseStats[0] = s;
    logPhaseStats(g_phaseNames.empty() ? "run" : g_phaseNames[0].c_str(), s);
    finishSession();
}

// ---------------------------------------------------------------- start / stop
static void resetSession() {
    benchLock();
    g_frames.clear();
    g_phaseFrames.clear();
    g_phasePresent.clear();
    g_phaseStats.clear();
    g_phaseNames.clear();
    g_secFrames.clear();
    g_secPresent.clear();
    g_timeMs = 0;
    benchUnlock();
    g_rec.clear();
    g_replayIndex = 0;
    g_replayLoop = 0;
    g_replayInputDone = false;
    g_replayPaused = false;
    g_replayHavePrev = false;
    g_replayClockMs = 0;
    g_replayNextSecMs = 1000.0;
    g_replayLastLoggedFov = 0;
    g_stopRecordRequested = false;
    g_replayDoneFrames = 0;
    g_curPhase = -1;
}

static void beginRecording(bool standalone) {
    if (!ensureInputHook()) return;
    g_rec.clear();
    g_recHaveLast = false;
    g_recordEnabled = true;
    log_info("bench: recording input to %s.rec (%s)", g_recordTag.c_str(),
             standalone ? "stop with cod2o_bench_record_stop" : "scripted bench");
}

static void finishRecording() {
    g_recordEnabled = false;
    if (g_recordTag.empty()) return;
    writeRec(g_recordTag.c_str());
}

static void beginMeasurement() {
    resetSessionKeepRec();
    g_state = ST_RUN;
    g_stateStartMs = lastQpcMs();
    g_phaseLastQpc = g_stateStartMs;
    g_lastFrameQpc = g_stateStartMs;
    g_stateFrames = 1;
    // capture current cl_yawspeed to restore at the end
    dvar_t* ys = Dvar_FindVar("cl_yawspeed");
    if (ys && ys->type != 7 && ys->type != 0) {
        g_savedYawSpeed = ys->current.value;
        g_haveSavedYawSpeed = true;
    }
    setDvarFloat("cl_yawspeed", 90.0f);
    cbuf("leaveads");
    if (g_mode == M_SCRIPT) {
        g_phaseNames.clear();
        for (int i = 0; i < PHASE_COUNT; i++) g_phaseNames.push_back(kPhases[i].name);
        g_phaseFrames.assign(PHASE_COUNT, {});
        g_phasePresent.assign(PHASE_COUNT, {});
        g_phaseStats.assign(PHASE_COUNT, PhaseStats{});
        g_finishKind = "script";
        g_curPhase = 0;
        benchLock();
        g_curPhase = 0;
        benchUnlock();
        startPhase(0);
        if (!g_recordTag.empty() && g_inputHookInstalled) {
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
        g_curPhase = 0;
        g_finishKind = "record";
        beginRecording(true);
    } else if (g_mode == M_REPLAY) {
        g_phaseNames.push_back("replay");
        g_phaseFrames.assign(1, {});
        g_phasePresent.assign(1, {});
        g_phaseStats.assign(1, PhaseStats{});
        g_curPhase = 0;
        g_finishKind = "replay";
        g_replayIndex = 0;
        g_replayLoop = 0;
        g_replayClockMs = 0;
        g_replayNextSecMs = 1000.0;
        g_replayHavePrev = false;
        g_replayServerTimeSet = false;
        g_replayDoneFrames = 0;
        g_replayInputDone = g_rec.empty();
        log_info("bench: replay start (%s, %d frames, %d loop(s))", g_recordTag.c_str(), (int)g_rec.size(), g_replayLoops);
    }
}

// reset measurement state without clearing the loaded recording (replay) or dropping a record start
static void resetSessionKeepRec() {
    benchLock();
    g_frames.clear();
    g_phaseFrames.clear();
    g_phasePresent.clear();
    g_phaseStats.clear();
    g_phaseNames.clear();
    g_secFrames.clear();
    g_secPresent.clear();
    g_timeMs = 0;
    benchUnlock();
    g_replayIndex = 0;
    g_replayLoop = 0;
    g_replayInputDone = false;
    g_replayPaused = false;
    g_replayHavePrev = false;
    g_replayClockMs = 0;
    g_replayNextSecMs = 1000.0;
    g_replayLastLoggedFov = 0;
    g_replayDoneFrames = 0;
    g_stopRecordRequested = false;
    g_curPhase = -1;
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

static void activate(BenchMode mode, const std::string& tag, const std::string& recTag) {
    g_mode = mode;
    g_tag = tag;
    g_recordTag = recTag;
    g_recordEnabled = false;
    g_state = ST_WAIT_SPAWN;
    g_fixedQueue.clear();
    g_settleTimerStarted = false;
    g_stateFrames = 0;
    g_noMenuMs = 0;
    g_stateStartMs = lastQpcMs();
    g_lastFrameQpc = g_stateStartMs;
    g_settleMs = envDouble("COD2O_BENCH_SETTLE_MS", 3000.0);
    if (g_settleMs < 100.0) g_settleMs = 100.0;
    if (g_settleMs > 30000.0) g_settleMs = 30000.0;
    resetSession();
    if (mode == M_REPLAY) {
        int n = 0;
        if (!readRec(recTag.c_str(), &n)) {
            log_error("bench: replay '%s' not started (recording missing or invalid)", recTag.c_str());
            g_state = ST_OFF;
            return;
        }
    }
    if (mode == M_REPLAY || (mode == M_SCRIPT && !recTag.empty())) {
        if (!ensureInputHook()) { /* scripted bench still runs; record/replay input stays empty */ }
    }
    ensureObserverAndFrame();
    log_info("bench: enabled (%s, tag %s%s%s)", mode == M_SCRIPT ? "COD2O_BENCH=1" : (mode == M_RECORD ? "record" : "replay"),
             tag.c_str(), recTag.empty() ? "" : ", recording ", recTag.empty() ? "" : recTag.c_str());
}

// ---------------------------------------------------------------- console commands
static void cmdBench() {
    std::string tag;
    char envTag[64];
    if (Cmd_Argc() > 1 && Cmd_Argv(1)[0]) sanitizeTag(Cmd_Argv(1), tag);
    else if (envStr("COD2O_BENCH_TAG", envTag, sizeof(envTag))) sanitizeTag(envTag, tag);
    else timestampTag(tag);
    std::string rec;
    if (g_recordTag.size() && g_recordEnabled) rec = g_recordTag;
    activate(M_SCRIPT, tag, rec);
}

static void cmdBenchRecord() {
    if (Cmd_Argc() < 2 || !Cmd_Argv(1)[0]) {
        log_error("bench: usage: cod2o_bench_record <tag>");
        Com_Printf("usage: cod2o_bench_record <tag>\n");
        return;
    }
    std::string tag, rec;
    char envTag[64];
    sanitizeTag(Cmd_Argv(1), rec);
    if (envStr("COD2O_BENCH_TAG", envTag, sizeof(envTag))) sanitizeTag(envTag, tag);
    else timestampTag(tag);
    activate(M_RECORD, tag, rec);
}

static void cmdBenchRecordStop() {
    g_stopRecordRequested = true;
    log_info("bench: record stop requested");
}

static void cmdBenchReplay() {
    if (Cmd_Argc() < 2 || !Cmd_Argv(1)[0]) {
        log_error("bench: usage: cod2o_bench_replay <tag>");
        Com_Printf("usage: cod2o_bench_replay <tag>\n");
        return;
    }
    std::string tag, rec;
    char envTag[64];
    sanitizeTag(Cmd_Argv(1), rec);
    if (envStr("COD2O_BENCH_TAG", envTag, sizeof(envTag))) sanitizeTag(envTag, tag);
    else timestampTag(tag);
    g_replayLoops = 1;
    char loops[16];
    if (envStr("COD2O_BENCH_REPLAY_LOOPS", loops, sizeof(loops))) {
        int n = atoi(loops);
        if (n > 0 && n <= 100) g_replayLoops = n;
    }
    activate(M_REPLAY, tag, rec);
}

// ================================================================ install + self-test
void install() {
    hooks::onClInit([] {
        Cmd_AddCommand("cod2o_bench", cmdBench);
        Cmd_AddCommand("cod2o_bench_record", cmdBenchRecord);
        Cmd_AddCommand("cod2o_bench_record_stop", cmdBenchRecordStop);
        Cmd_AddCommand("cod2o_bench_replay", cmdBenchReplay);
    });
    if (patch::dryRun()) return;
    // Commands (cod2o_bench, cod2o_bench_record, cod2o_bench_replay) work without any environment variable; the
    // frame observer and onFrame callback are only attached when a bench actually starts (activate()).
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
    if (bench) {
        std::string rec;
        if (haveRec) sanitizeTag(recEnv, rec);
        activate(M_SCRIPT, tag, rec);
    } else if (haveRec) {
        std::string rec;
        sanitizeTag(recEnv, rec);
        activate(M_RECORD, tag, rec);
    } else if (haveReplay) {
        std::string rec;
        sanitizeTag(replayEnv, rec);
        activate(M_REPLAY, tag, rec);
    }
}

// Pure checks run in COD2ONLINE_SELFTEST=1 (inside DllMain, dry run): phase table, stats math, formatting, patch site.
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

    // record header format + JSON string escaping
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
    if (recFmt) log_info("self-test: bench record line format ok (16 fields, %.1f ms, serverTime delta %d, buttons 0x%X)", dt, sdt, btn);
    else log_error("self-test: bench record line format wrong: %s", rl);

    // the CL_CreateCmd call site (dry run: verifies the expected target bytes only)
    uintptr_t orig = 0;
    bool site = patch::call("CL_CreateCmd (bench record/replay)", SITE_CL_CREATECMD, (void*)createCmdThunk,
                            FN_CL_CREATECMD, &orig);
    if (site) log_info("self-test: bench CL_CreateCmd call site ok (0x%08X -> 0x%08X)", (unsigned)SITE_CL_CREATECMD,
                       (unsigned)FN_CL_CREATECMD);
    else log_error("self-test: bench CL_CreateCmd call site 0x%08X unexpected", (unsigned)SITE_CL_CREATECMD);
}

}  // namespace mod_bench
