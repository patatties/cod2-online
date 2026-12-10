// High and modern resolutions: exact aspect ratio (ultrawide 21:9 / 32:9 included), Hor+ field of view with an
// aspect-independent mouse feel, a saved FOV setting (cod2o_fovScale), native resolution on the first start, r_customMode for
// arbitrary window sizes. See docs/FIXES.md #14-#18.
//
// What the stock 1.3 engine already does (own disassembly): the 2D placement (ScrPlace, exe 0x44BB70) keeps the
// 640x480 virtual screen 4:3 and centred (pillarbox), menu/HUD items anchor to the edges through their
// HORIZONTAL_ALIGN_* / VERTICAL_ALIGN_* values, the scope overlay is drawn centred, and CG_CalcFov (exe 0x4CF2E0)
// is Hor+ (the vertical FOV is that of cg_fov at 4:3, the horizontal one follows the aspect ratio). All of that
// depends on one number, vidConfig.aspectRatio, and R_SetVidInfo (gfx 0x11610) rounds that to 4:3, 16:10 or 16:9:
// on a 21:9 or 32:9 screen the picture and the UI were stretched sideways. Fixing that one value is the core fix.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/cod2.h"
#include "../game/hooks.h"

using namespace cod2;

namespace mod_widescreen {

// ---------------------------------------------------------------- addresses
// gfx_d3d_mp_x86_s.dll (RVAs)
constexpr uintptr_t RVA_CALL_SETVIDINFO  = 0x000129CA;  // in R_CreateDevice -> R_SetVidInfo(GfxWindowParms* @ eax)
constexpr uintptr_t RVA_FN_SETVIDINFO    = 0x00011610;
constexpr uintptr_t RVA_CALL_SETWNDPARMS = 0x00012D64;  // in R_Init -> R_SetWndParms(GfxWindowParms* @ esi): r_mode -> size
constexpr uintptr_t RVA_FN_SETWNDPARMS   = 0x00012C50;
constexpr uintptr_t RVA_VIDCONFIG        = 0x001D4CAC;  // vidConfig_t (11 dwords, copied to the exe by R_GetVidConfig)
constexpr uintptr_t RVA_R_ASPECTRATIO    = 0x001CE80C;  // dvar_t* r_aspectRatio (enum auto / standard / wide 16:10 / wide 16:9)

// CoD2MP_s.exe
constexpr uintptr_t FN_CG_CALCFOV        = 0x004CF2E0;  // void CG_CalcFov(): refdef fov_x/fov_y + zoom sensitivity
constexpr uintptr_t FN_CG_GETVIEWFOV     = 0x004CF1A0;  // float (st0) CG_GetViewFov(): cg_fov, ADS zoom, * cg_fovScale, >= cg_fovMin
constexpr uintptr_t FN_CG_POINTCONTENTS  = 0x004DE730;  // int (const float* point, int passEntity, int contentMask) cdecl
constexpr uintptr_t VAR_CG_ASPECT        = 0x014E5714;  // cgs.glconfig aspect ratio (copy of vidConfig.aspectRatio)
constexpr uintptr_t VAR_CG_TIME          = 0x01513C30;  // int cg.time
constexpr uintptr_t VAR_REFDEF_FOVX      = 0x01516600;  // float cg.refdef.fov_x
constexpr uintptr_t VAR_REFDEF_FOVY      = 0x01516604;  // float cg.refdef.fov_y
constexpr uintptr_t VAR_REFDEF_VIEWORG   = 0x01516608;  // vec3 cg.refdef.vieworg
constexpr uintptr_t VAR_ZOOMSENSITIVITY  = 0x01518678;  // float cg.zoomSensitivity (mouse multiplier, CL_MouseMove)
constexpr uintptr_t VAR_CG_FOV           = 0x0166BB78;  // dvar_t* cg_fov

constexpr int CONTENTS_WATER = 0x20;
constexpr float FOVSCALE_MIN = 0.5f, FOVSCALE_MAX = 1.25f;

// cod2o_fovScale: the player's own FOV factor (saved). The engine's cg_fovScale cannot be used for that: it is a cheat
// dvar and the stock gametype scripts set it on every client (_grenadeindicators.gsc: 1, or 0.75 in splitscreen).
static dvar_t* g_fovScale = NULL;

struct VidConfig {  // gfx+0x1D4CAC, same layout at exe 0x966D5C (cls.vidConfig)
    int width, height, refresh, fullscreen;
    float aspectRatio;       // display aspect (stock: rounded to 4:3 / 16:10 / 16:9)
    float pixelAspect;       // height * aspectRatio / width (1 = square pixels)
};

static uintptr_t g_gfx = 0;
static uintptr_t g_origSetVidInfo = 0;
static uintptr_t g_origSetWndParms = 0;
static bool g_firstStart = false;  // no r_mode in the config: pick the desktop mode once

static inline float* fptr(uintptr_t a) { return (float*)a; }

// ================================================================ aspect ratio (gfx)
// After the stock R_SetVidInfo: with r_aspectRatio "auto" use the exact width / height of the game's resolution
// (square pixels) instead of the nearest of 4:3 / 16:10 / 16:9. The forced values ("standard", "wide 16:10",
// "wide 16:9") keep their stock meaning.
static void __cdecl fixAspect() {
    VidConfig* vc = (VidConfig*)(g_gfx + RVA_VIDCONFIG);
    dvar_t* mode = *(dvar_t**)(g_gfx + RVA_R_ASPECTRATIO);
    float stock = vc->aspectRatio;
    if (mode && mode->current.integer == 0 && vc->width > 0 && vc->height > 0) {
        vc->aspectRatio = (float)vc->width / (float)vc->height;
        vc->pixelAspect = 1.0f;
    }
    log_info("aspect ratio: %dx%d -> %.4f (stock %.4f, r_aspectRatio %d)", vc->width, vc->height, vc->aspectRatio,
             stock, mode ? mode->current.integer : -1);
}

static __declspec(naked) void thunkSetVidInfo() {
    __asm {
        call g_origSetVidInfo   // parms still in eax
        jmp fixAspect
    }
}

// ================================================================ resolution (gfx)
// Dvar_SetFromString (exe 0x438DC0, cdecl): parses the text for the dvar type (enum: entry name or index).
static void dvarSetFromString(dvar_t* d, const char* s) { ((void(__cdecl*)(dvar_t*, const char*))0x00438DC0)(d, s); }

static const char* enumString(dvar_t* d, int i) {
    if (!d || d->type != 6 /* enum */ || i < 0 || i >= d->limitA || !d->limitB) return NULL;
    return ((const char**)(uintptr_t)d->limitB)[i];
}

// First start (no r_mode saved yet): the stock default is the first mode >= 640x480, i.e. 640x480 at 60 Hz.
// Pick the desktop resolution and the refresh rate closest to the desktop's instead.
static void pickNativeMode() {
    DEVMODEA dm = {};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm)) return;
    char want[32];
    _snprintf_s(want, sizeof(want), _TRUNCATE, "%lux%lu", dm.dmPelsWidth, dm.dmPelsHeight);
    dvar_t* rmode = Dvar_FindVar("r_mode");
    bool found = false;
    for (int i = 0; rmode && i < rmode->limitA; i++) {
        const char* s = enumString(rmode, i);
        if (s && strcmp(s, want) == 0) { found = true; break; }
    }
    if (!found) {
        log_info("first start: desktop mode %s not in the mode list, r_mode stays %s", want,
                 rmode ? enumString(rmode, rmode->current.integer) : "?");
        return;
    }
    dvarSetFromString(rmode, want);
    dvar_t* refresh = Dvar_FindVar("r_displayRefresh");
    const char* bestHz = NULL;
    int bestDiff = 1 << 30;
    for (int i = 0; refresh && i < refresh->limitA; i++) {
        const char* s = enumString(refresh, i);
        int hz = s ? atoi(s) : 0;
        int diff = abs(hz - (int)dm.dmDisplayFrequency);
        if (hz > 0 && diff < bestDiff) { bestDiff = diff; bestHz = s; }
    }
    if (bestHz) dvarSetFromString(refresh, bestHz);
    log_info("first start: r_mode %s, r_displayRefresh %s (desktop %lu Hz)", want, bestHz ? bestHz : "?",
             dm.dmDisplayFrequency);
}

// Around the stock R_SetWndParms (r_mode -> parms width/height): first-start default, and r_customMode for windows
// of any size (the r_mode list only has display modes; a 3440x1440 window on a 2560x1440 monitor is not one).
static void __cdecl beforeSetWndParms() {
    if (g_firstStart) {
        g_firstStart = false;
        pickNativeMode();
    }
}

static void __cdecl afterSetWndParms(gfx::WindowParms* p) {
    dvar_t* custom = Dvar_FindVar("r_customMode");
    dvar_t* fs = Dvar_FindVar("r_fullscreen");
    if (!custom || custom->type != 7 /* string */ || !custom->current.string || !custom->current.string[0]) return;
    int w = 0, h = 0;
    if (sscanf_s(custom->current.string, "%dx%d", &w, &h) != 2 || w < 640 || h < 480 || w > 16384 || h > 16384) {
        log_error("r_customMode \"%s\" ignored (expected WIDTHxHEIGHT, at least 640x480)", custom->current.string);
        return;
    }
    if (!fs || fs->current.boolean) {  // fullscreen needs a real display mode (and a failed one retries r_mode)
        log_info("r_customMode %dx%d ignored in fullscreen (r_fullscreen 0 for a window of any size)", w, h);
        return;
    }
    p->width = w;
    p->height = h;
    log_info("r_customMode: window %dx%d instead of r_mode", w, h);
}

static __declspec(naked) void thunkSetWndParms() {
    __asm {
        call beforeSetWndParms   // cdecl, no args; esi (parms) is callee-saved
        call g_origSetWndParms
        push esi
        call afterSetWndParms
        add esp, 4
        ret
    }
}

// ================================================================ field of view (exe)
// Replaces CG_CalcFov. Same Hor+ maths as the stock function (vertical FOV = cg_fov at 4:3, horizontal from the
// aspect ratio, underwater wobble), but the zoom sensitivity is computed from the 4:3 FOV: stock divides the
// horizontal FOV by cg_fov, so on a wide screen the mouse was faster than at 4:3 even without zoom (x1.19 at 16:9,
// x1.41 at 21:9, x1.64 at 32:9). Now the mouse feels the same on every screen; at 4:3 nothing changes. The view FOV is
// multiplied by cod2o_fovScale (after the engine's cg_fovScale and cg_fovMin).
static int __cdecl calcFov() {
    const float deg2rad = 0.017453292f, rad2deg = 57.295776f;
    float viewFov = ((float(__cdecl*)())FN_CG_GETVIEWFOV)();
    float userScale = g_fovScale ? g_fovScale->current.value : 1.0f;
    if (userScale < FOVSCALE_MIN || userScale > FOVSCALE_MAX) userScale = 1.0f;
    viewFov *= userScale;
    float tanHalfY = tanf(viewFov * deg2rad * 0.5f) * 0.75f;
    float aspect = *fptr(VAR_CG_ASPECT);
    float fovX = atanf(aspect * tanHalfY) * rad2deg * 2.0f;
    float fovY = atanf(tanHalfY) * rad2deg * 2.0f;
    float fov43 = viewFov / userScale;  // the player's FOV setting does not change the mouse speed
    typedef int(__cdecl * PointContentsFn)(const float*, int, int);
    if (((PointContentsFn)FN_CG_POINTCONTENTS)(fptr(VAR_REFDEF_VIEWORG), -1, CONTENTS_WATER)) {
        float wobble = sinf((float)*(int*)VAR_CG_TIME * 0.0025132743f);
        fovX += wobble;
        fovY -= wobble;
        fov43 += wobble;
    }
    *fptr(VAR_REFDEF_FOVX) = fovX;
    *fptr(VAR_REFDEF_FOVY) = fovY;
    dvar_t* cgFov = *(dvar_t**)VAR_CG_FOV;
    *fptr(VAR_ZOOMSENSITIVITY) = (cgFov && cgFov->current.value > 0) ? fov43 / cgFov->current.value : 1.0f;
    return *(int*)&fovX;  // the stock function left fov_x in eax
}

// ================================================================ commands
static void cmdWidescreen() {
    VidConfig* vc = (VidConfig*)0x00966D5C;  // cls.vidConfig
    dvar_t* fov = *(dvar_t**)VAR_CG_FOV;
    dvar_t* scale = g_fovScale;
    Com_Printf("vidConfig %dx%d %d Hz %s, aspect %.4f (pixel %.3f)\n", vc->width, vc->height, vc->refresh,
               vc->fullscreen ? "fullscreen" : "windowed", vc->aspectRatio, vc->pixelAspect);
    Com_Printf("cg_fov %.1f, cod2o_fovScale %.2f, refdef fov_x %.2f fov_y %.2f, zoom sensitivity %.3f\n",
               fov ? fov->current.value : 0.f, scale ? scale->current.value : 0.f, *fptr(VAR_REFDEF_FOVX),
               *fptr(VAR_REFDEF_FOVY), *fptr(VAR_ZOOMSENSITIVITY));
    log_info("cod2o_widescreen: %dx%d aspect %.4f pixel %.3f, cg_fov %.1f scale %.2f, fov_x %.2f fov_y %.2f, zoomsens %.3f",
             vc->width, vc->height, vc->aspectRatio, vc->pixelAspect, fov ? fov->current.value : 0.f,
             scale ? scale->current.value : 0.f, *fptr(VAR_REFDEF_FOVX), *fptr(VAR_REFDEF_FOVY),
             *fptr(VAR_ZOOMSENSITIVITY));
}

// ================================================================ install
static void patchGfx(HMODULE module) {
    g_gfx = (uintptr_t)module;
    patch::call("R_SetVidInfo (aspect ratio)", g_gfx + RVA_CALL_SETVIDINFO, (void*)thunkSetVidInfo,
                g_gfx + RVA_FN_SETVIDINFO, &g_origSetVidInfo);
    patch::call("R_SetWndParms (native mode, r_customMode)", g_gfx + RVA_CALL_SETWNDPARMS, (void*)thunkSetWndParms,
                g_gfx + RVA_FN_SETWNDPARMS, &g_origSetWndParms);
}

static void onGfxLoaded(HMODULE module) {
    patchGfx(module);
    // Before R_Init registers r_mode: a value from config_mp.cfg (or +set) already exists as a dvar.
    static bool once = false;
    if (!once) {
        once = true;
        g_firstStart = Dvar_FindVar("r_mode") == NULL;
        log_info("resolution: %s", g_firstStart ? "no r_mode saved yet, the desktop mode becomes the default"
                                                : "r_mode from the config");
    }
    Dvar_RegisterString("r_customMode", "", DVAR_ARCHIVE);
}

static void patchExe() {
    static const uint8_t calcFovStart[5] = {0x83, 0xEC, 0x08, 0xE8, 0xB8};  // sub esp,8 / call CG_GetViewFov
    patch::jmp("CG_CalcFov", FN_CG_CALCFOV, calcFovStart, (void*)calcFov);
}

void install() {
    patchExe();
    hooks::onGfxLoaded(onGfxLoaded);
    hooks::onClInit([] {
        Cmd_AddCommand("cod2o_widescreen", cmdWidescreen);
        g_fovScale = Dvar_RegisterFloat("cod2o_fovScale", 1.0f, FOVSCALE_MIN, FOVSCALE_MAX, DVAR_ARCHIVE);
    });
}

void selfTest(const char* gameDir) {
    char path[MAX_PATH];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\gfx_d3d_mp_x86_s.dll", gameDir);
    HMODULE image = LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!image) {
        log_error("self-test: cannot map %s", path);
        return;
    }
    patchGfx((HMODULE)((uintptr_t)image & ~(uintptr_t)3));
    FreeLibrary(image);
}

}  // namespace mod_widescreen
