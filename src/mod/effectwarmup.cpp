// Effect warm-up (docs/FIXES.md row 51): on a Mac no frame waits for a shader the first time an effect appears.
//
// mtld3d (Direct3D 9 on Metal, Mach9 on a Mac) builds Metal shader libraries (11-34 ms each on a MacBook Air M4) and a
// render pipeline (4-16 ms) the first time a draw uses a new combination of shaders, vertex layout and blend state. The
// frame that draws it waits for them: 80 to 96 ms at the first shot, 82 to 84 ms at the first model in the light grid,
// 50 to 84 ms at the first grenade shellshock. mtld3d can leave such a draw out for a frame or two, but not in this
// game: the renderer reads its own picture back (glow, shellshock).
//
// The renderer ends every map load with render command 33 (CL_InitCGame -> re.EndRegistration, RB 0x32360): it draws
// every loaded image once as a small quad, so that the driver has all of them ready before play. This module does the
// same for the shaders, right behind it: for every loaded material it draws each combination of shaders, vertex layout
// and blend state that play can ask for, as one triangle whose three corners are the same point. That covers no pixel,
// so the picture stays as it was, but the driver has to have the combination ready. All of them are built side by side
// during that one frame of the loading screen.
//
// It uses the renderer's own state functions and state caches, so the renderer goes on as if nothing happened.
// On with mtld3d only. COD2O_WARMUP=0 = off, 1 = on with any Direct3D (automatic tests), 2 = the same + a log line for
// every combination.
#include <windows.h>
#include <d3d9.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mod.h"
#include "d3dguard.h"
#include "../core/log.h"
#include "../core/patch.h"
#include "../game/hooks.h"

namespace mod_effectwarmup {

// ================================================================ the renderer (gfx_d3d_mp_x86_s.dll, RVA)
constexpr uintptr_t RVA_CALL_TOUCHIMAGES = 0x00032360;  // render command 33: call RB_TouchAllImages
constexpr uintptr_t RVA_FN_TOUCHIMAGES = 0x00035D40;
constexpr uintptr_t RVA_FN_STATEBITS0 = 0x0003C880;     // cdecl (bits): blend, alpha test, colour mask, cull, fog
constexpr uintptr_t RVA_FN_STATEBITS1 = 0x0003D0B0;     // cdecl (bits): depth, stencil, polygon offset
constexpr uintptr_t RVA_FN_SETSAMPLER = 0x0003DDE0;     // eax image, edi sampler, stack: sampler state byte
constexpr uintptr_t RVA_DX_DEVICE = 0x001D1BF8;         // IDirect3DDevice9*
constexpr uintptr_t RVA_MATERIALS = 0x001D4D28;         // Material* [1024], hash table: empty places in between
constexpr uintptr_t RVA_IMAGES = 0x001D1B08;            // Image*: black, white, flat normal map, specularity, lightmap weights, light grid weights 0 and 1 (cubes)
constexpr uintptr_t RVA_DEFAULT_LIGHT = 0x001D1B28;     // LightDef* "light_dynamic"
constexpr uintptr_t RVA_WORLD = 0x001D1B9C;             // the loaded map
constexpr uintptr_t RVA_FOG = 0x001D61EC;               // the fog the map asked for: 0 none, 1 linear, 2 exponential
constexpr uintptr_t RVA_FOG_SLOT = 0x001D620C;          // 0 = no fog in use
constexpr uintptr_t RVA_FOG_NOW = 0x001D61AC;           // the fog of the last frame: follows with the next picture of the map
constexpr uintptr_t RVA_RENDERER_DVAR = 0x001CE710;     // dvar_t* r_rendererInUse: 2 = the DirectX 7 renderer
constexpr uintptr_t RVA_CACHE_BITS0 = 0x009BA480;       // the renderer's idea of the device state
constexpr uintptr_t RVA_CACHE_BITS1 = 0x009BA484;
constexpr uintptr_t RVA_CACHE_STREAM0 = 0x009BA550;     // vertex buffer, offset, stride
constexpr uintptr_t RVA_CACHE_PS = 0x009BA5B8;
constexpr uintptr_t RVA_CACHE_VS = 0x009BA5BC;
constexpr uintptr_t RVA_CACHE_LAYOUT = 0x009BA5C0;

constexpr int MATERIALS = 1024, TECHNIQUES = 34, VERTEX_TYPES = 4;
// Bytes per vertex: 0 generic (2D, effects, models), 1 the map, 2 particle clouds, 3 cached static models
constexpr UINT STRIDE[VERTEX_TYPES] = {0x40, 0x44, 0x14, 0x40};

struct Image { int type; };  // 3 = 2D, 4 = volume, 5 = cube (as D3DRESOURCETYPE)
struct LightDef { const char* name; int a, b; Image* attenuation; uint8_t sampler; };
struct MaterialTexture { uint32_t name; uint8_t sampler, kind, pad[2]; Image* image; };  // kind 5 = water, image is something else
struct Rule { uint32_t mask[2], value[2], set[2], keep[2]; };
struct RuleSet { int count; Rule rule[1]; };
struct StateMap { const char* name; const RuleSet* sets[11]; };
struct Shader { const char* name; uint8_t a[8]; IUnknown* d3d; };
struct Layouts { uint8_t a[8]; IDirect3DVertexDeclaration9* of[VERTEX_TYPES]; };
struct Arg { uint16_t type, dest; uint32_t what; };  // pixel shader: type 3 = an image of the renderer, 4 = of the material
struct Pass { const StateMap* stateMap; const Layouts* layouts; const Shader* vs; const Shader* ps; uint16_t vsArgs, psArgs; const Arg* vsArg; const Arg* psArg; };
struct Technique { const char* name; uint16_t flags, passes; Pass pass[1]; };
struct TechniqueSet { const char* name; const Technique* technique[TECHNIQUES]; };
struct Material { const char* name; uint8_t a[0x28]; uint32_t bits[2]; uint16_t textures, constants; const TechniqueSet* set; const MaterialTexture* texture; };
static_assert(sizeof(Rule) == 0x20 && sizeof(Pass) == 0x1C && sizeof(MaterialTexture) == 12 && offsetof(Shader, d3d) == 0x0C &&
              offsetof(Layouts, of) == 8 && offsetof(LightDef, attenuation) == 0x0C && offsetof(Technique, pass) == 8 &&
              offsetof(Material, bits) == 0x2C && offsetof(Material, textures) == 0x34 && offsetof(Material, set) == 0x38 &&
              offsetof(Material, texture) == 0x3C, "renderer structs");

static uintptr_t g_gfx = 0;
static bool g_verbose = false;

template <class T> static T& at(uintptr_t rva) { return *(T*)(g_gfx + rva); }

// ================================================================ rules without a device (self-test)
// The state map of a pass turns the material's state bits into the ones for this pass (RB_SetupPass 0x39A60 / 0x39AC0).
// false = no rule for this material: the renderer never draws it with this technique (it would stop with an error).
static bool passBits(const uint32_t material[2], const StateMap* map, uint32_t out[2]) {
    out[0] = material[0];
    out[1] = material[1];
    for (const RuleSet* set : map->sets) {
        const Rule* r = NULL;
        for (int i = 0; set && i < set->count && !r; i++)
            if ((material[0] & set->rule[i].mask[0]) == set->rule[i].value[0] && (material[1] & set->rule[i].mask[1]) == set->rule[i].value[1])
                r = &set->rule[i];
        if (!r) return false;
        for (int k = 0; k < 2; k++) out[k] = (out[k] & r->keep[k]) | r->set[k];
    }
    return true;
}

// What play draws in the picture itself: technique types, with the vertex types they are drawn with (bit 0 generic, 1 map,
// 2 particle cloud, 3 cached static model; RB_DrawSurfs 0x2F850 / 0x2F750). Every group of three is no fog, linear fog and
// exponential fog. Type 3 is also everything 2D, with the glow and the shellshock, on a map with fog too. Types 0-2 and
// 27-33 are depth, sky, shadow and debug drawing.
struct PlayType { int type, vertices; };
static int playTypes(int fog, PlayType out[9]) {
    static const PlayType GROUPS[] = {{3, 0xB} /* unlit */, {6, 0x2} /* lightmap */, {9, 0x1} /* light grid */, {12, 0x1} /* static model */,
                                      {15, 0x8} /* cached static model */, {18, 0xB} /* dynamic light */, {21, 0x5} /* emissive */, {24, 0x5} /* soft emissive */};
    int n = 0;
    if (fog < 0 || fog > 2) fog = 0;
    if (fog) out[n++] = {3, 0x1};
    for (const PlayType& g : GROUPS) out[n++] = {g.type + fog, g.vertices};
    return n;
}

// Combinations already drawn in this warm-up (open addressing; full = draw without remembering).
class Seen {
    uint64_t slot[4096] = {};
    int used = 0;
public:
    bool add(uint64_t key) {
        if (!key) key = 1;
        for (size_t i = (size_t)(key ^ (key >> 32)) & 4095;; i = (i + 1) & 4095) {
            if (slot[i] == key) return false;
            if (slot[i]) continue;
            if (used < 4000) { slot[i] = key; used++; }
            return true;
        }
    }
};
static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull ^ (h >> 29); }

// ================================================================ drawing
struct Bound { Image* image; uint8_t sampler; };

static Bound whiteImage() { return {at<Image*>(RVA_IMAGES + 4), 0x32}; }

// The image a pass takes from the renderer (table at 0x38FF0). What only exists inside a scene (lightmap of a surface,
// shadow map, the picture itself) gets a stand-in of the same kind, 2D: the driver looks at the kind, not at the content.
// false = the map has nothing of the sort, so play never draws this pass.
static bool rendererImage(uint32_t what, Bound* out) {
    uint8_t* world = at<uint8_t*>(RVA_WORLD);
    *out = whiteImage();
    switch (what) {
    case 0: case 1: case 2: out->sampler = 0x01; return true;                      // white, black, flat normal map
    case 3: case 5: case 6: case 7: {                                              // specularity, light grid weights (cubes), lightmap weights
        Image* table = at<Image*>(RVA_IMAGES + 4 * (what == 7 ? 4 : what));
        if (table) out->image = table;
        return true;
    }
    case 4: if (world) *out = {*(Image**)(world + 0x10C), 0x72}; return world && out->image;  // light of static models
    case 16: if (world) *out = {*(Image**)(world + 0x20), world[0x24]}; return world && out->image;  // sky
    case 17: case 18: {                                                            // how a light fades out
        const LightDef* light = at<LightDef*>(RVA_DEFAULT_LIGHT);
        if (light && light->attenuation) *out = {light->attenuation, light->sampler};
        return true;
    }
    case 21: out->sampler = 0x31; return true;
    default: return what <= 23;
    }
}

static bool materialImage(const Material* m, uint32_t name, Bound* out) {
    *out = whiteImage();
    for (int i = 0; i < m->textures; i++) {
        const MaterialTexture& t = m->texture[i];
        if (t.name != name) continue;
        if (t.image && t.kind != 5) *out = {t.image, t.sampler};
        else out->sampler = t.sampler;
        return true;
    }
    return false;
}

static void setSampler(int index, const Bound& b) {
    uintptr_t fn = g_gfx + RVA_FN_SETSAMPLER;
    Image* image = b.image;
    uint32_t state = b.sampler;
    __asm {
        push ebx
        push esi
        push edi
        push state
        mov eax, image
        mov edi, index
        call fn
        add esp, 4
        pop edi
        pop esi
        pop ebx
    }
}

static void setBits(uintptr_t fn, uintptr_t cache, uint32_t bits) {
    if (at<uint32_t>(cache) == bits) return;
    ((void(__cdecl*)(uint32_t))(g_gfx + fn))(bits);
    at<uint32_t>(cache) = bits;
}

struct Counts { int materials, passes, drawn, skipped, wrongKind; };

// COD2O_WARMUP=2 only: samplers for which the pixel shader declares another kind of texture (2D, cube, volume) than the one
// that is set. mtld3d makes a shader for each kind, so then play would still wait for the right one.
static int wrongKinds(const Shader* ps, const Bound* image, const uint16_t* slot, int samplers) {
    static DWORD code[0x4000];
    UINT bytes = 0;
    IDirect3DPixelShader9* d3d = (IDirect3DPixelShader9*)ps->d3d;
    if (FAILED(d3d->GetFunction(NULL, &bytes)) || bytes > sizeof(code) || FAILED(d3d->GetFunction(code, &bytes)) || code[0] < D3DPS_VERSION(2, 0)) return 0;
    int wrong = 0;
    for (UINT i = 1; i + 2 < bytes / 4 && code[i] != D3DPS_END();) {
        const DWORD op = code[i] & D3DSI_OPCODE_MASK, reg = code[i + 2];
        const bool comment = op == D3DSIO_COMMENT;
        if (op == D3DSIO_DCL && ((reg & D3DSP_REGTYPE_MASK) >> D3DSP_REGTYPE_SHIFT | (reg & D3DSP_REGTYPE_MASK2) >> D3DSP_REGTYPE_SHIFT2) == D3DSPR_SAMPLER) {
            const DWORD kind = code[i + 1] & D3DSP_TEXTURETYPE_MASK;
            const int want = kind == D3DSTT_CUBE ? D3DRTYPE_CUBETEXTURE : kind == D3DSTT_VOLUME ? D3DRTYPE_VOLUMETEXTURE : D3DRTYPE_TEXTURE;
            for (int k = 0; k < samplers; k++) {
                if (slot[k] != (reg & D3DSP_REGNUM_MASK) || (image[k].image && image[k].image->type == want)) continue;
                log_info("effectwarmup: sampler %d of %s wants a texture of kind %d, set is kind %d", slot[k], ps->name, want, image[k].image ? image[k].image->type : 0);
                wrong++;
            }
        }
        i += 1 + (comment ? (code[i] & D3DSI_COMMENTSIZE_MASK) >> D3DSI_COMMENTSIZE_SHIFT : (code[i] & D3DSI_INSTLENGTH_MASK) >> D3DSI_INSTLENGTH_SHIFT);
    }
    return wrong;
}

constexpr uint32_t BITS0_CULL = 0x0000C000;  // which side is drawn: not part of a pipeline

static void warmPass(IDirect3DDevice9* dev, const Material* m, const PlayType& play, const Pass& p, Seen& seen, Counts& n) {
    n.passes++;
    uint32_t bits[2];
    Bound image[16];
    int samplers = 0;
    uint16_t slot[16];
    if (!p.stateMap || !p.layouts || !p.vs || !p.ps || !p.vs->d3d || !p.ps->d3d || !passBits(m->bits, p.stateMap, bits)) { n.skipped++; return; }
    uint64_t key = mix(mix(mix(14695981039346656037ull, (uintptr_t)p.vs->d3d), (uintptr_t)p.ps->d3d), bits[0] & ~BITS0_CULL);
    for (int i = 0; i < p.psArgs; i++) {
        const Arg& a = p.psArg[i];
        if ((a.type != 3 && a.type != 4) || samplers == _countof(image)) continue;
        Bound& b = image[samplers];
        if (!(a.type == 3 ? rendererImage(a.what, &b) : materialImage(m, a.what, &b))) { n.skipped++; return; }
        slot[samplers++] = a.dest;
        key = mix(key, (uint64_t)a.dest << 32 | (uint64_t)(b.image ? b.image->type : 0) << 8 | (b.sampler & 3));
    }
    bool set = false;
    for (int v = 0; v < VERTEX_TYPES; v++) {
        IDirect3DVertexDeclaration9* layout = p.layouts->of[v];
        if (!layout || !(play.vertices >> v & 1) || !seen.add(mix(mix(key, (uintptr_t)layout), STRIDE[v]))) continue;
        if (!set) {
            set = true;
            setBits(RVA_FN_STATEBITS0, RVA_CACHE_BITS0, bits[0]);
            setBits(RVA_FN_STATEBITS1, RVA_CACHE_BITS1, bits[1]);
            dev->SetPixelShader((IDirect3DPixelShader9*)p.ps->d3d);
            dev->SetVertexShader((IDirect3DVertexShader9*)p.vs->d3d);
            at<IUnknown*>(RVA_CACHE_PS) = p.ps->d3d;
            at<IUnknown*>(RVA_CACHE_VS) = p.vs->d3d;
            for (int i = 0; i < samplers; i++) setSampler(slot[i], image[i]);
            if (g_verbose) n.wrongKind += wrongKinds(p.ps, image, slot, samplers);
        }
        dev->SetVertexDeclaration(layout);
        at<IDirect3DVertexDeclaration9*>(RVA_CACHE_LAYOUT) = layout;
        static const uint8_t corners[3 * 0x44] = {};  // three times the same point
        dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, corners, STRIDE[v]);
        n.drawn++;
        if (g_verbose) log_info("effectwarmup: type %d vertex %d bits %08X %08X vs %s ps %s material %s", play.type, v, bits[0], bits[1], p.vs->name, p.ps->name, m->name);
    }
}

static void warmUp() {
    IDirect3DDevice9* dev = at<IDirect3DDevice9*>(RVA_DX_DEVICE);
    const uint8_t* renderer = at<const uint8_t*>(RVA_RENDERER_DVAR);
    if (!dev || !at<Image*>(RVA_IMAGES + 4) || !renderer || *(const int*)(renderer + 8) == 2) return;
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    static Seen seen;
    seen = Seen();
    Counts n = {};
    const int fog = at<int>(RVA_FOG_SLOT) ? at<int>(RVA_FOG) : 0;
    PlayType types[9];
    const int count = playTypes(fog, types);
    if (g_verbose) {
        IDirect3DSurface9 *rt = NULL, *ds = NULL;
        D3DSURFACE_DESC d = {}, z = {};
        if (SUCCEEDED(dev->GetRenderTarget(0, &rt)) && rt) { rt->GetDesc(&d); rt->Release(); }
        if (SUCCEEDED(dev->GetDepthStencilSurface(&ds)) && ds) { ds->GetDesc(&z); ds->Release(); }
        log_info("effectwarmup: fog of the map %d, of the last frame %d; target %ux%u format %d samples %d, depth format %d samples %d", fog,
                 at<int>(RVA_FOG_NOW), d.Width, d.Height, (int)d.Format, (int)d.MultiSampleType, (int)z.Format, (int)z.MultiSampleType);
    }
    // mtld3d leaves a draw out of a picture that is made anew every frame (the loading screen) while its shaders are
    // still being built, and would build its pipeline at the next such draw: in play. A draw that is counted it never
    // leaves out: it waits for it at the end of the frame. The count itself is not used.
    IDirect3DQuery9* query = NULL;
    const bool counting = SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_OCCLUSION, &query)) && query && SUCCEEDED(query->Issue(D3DISSUE_BEGIN));
    for (int i = 0; i < MATERIALS; i++) {
        const Material* m = at<Material*>(RVA_MATERIALS + i * 4);
        if (!m || !m->set) continue;
        n.materials++;
        for (int t = 0; t < count; t++) {
            const Technique* tech = m->set->technique[types[t].type];
            for (int k = 0; tech && k < tech->passes; k++) warmPass(dev, m, types[t], tech->pass[k], seen, n);
        }
    }
    if (counting) query->Issue(D3DISSUE_END);
    if (query) query->Release();
    memset(&at<uint8_t>(RVA_CACHE_STREAM0), 0, 12);  // DrawPrimitiveUP leaves no vertex buffer set
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    log_info("effectwarmup: %d combinations of %d materials drawn once at the end of the map load (%.1f ms, fog %d, %d passes, %d not for this map)",
             n.drawn, n.materials, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart, fog, n.passes, n.skipped);
    if (!counting) log_info("effectwarmup: no occlusion query, the driver may leave some of them for later");
    if (g_verbose) log_info("effectwarmup: %d textures of another kind than the shader wants", n.wrongKind);
}

static int envMode() {
    char t[4] = "";
    return GetEnvironmentVariableA("COD2O_WARMUP", t, sizeof(t)) == 1 && t[0] >= '0' && t[0] <= '2' ? t[0] - '0' : -1;
}

// Render command 33, see the header comment.
static void __cdecl touchImages() {
    ((void(__cdecl*)())(g_gfx + RVA_FN_TOUCHIMAGES))();
    static const int mode = envMode();
    static bool failed = false;
    if (failed || !(mode < 0 ? mod_framepacing::drawnByMtld3d() : mode > 0)) return;
    g_verbose = mode == 2;
    failed = !d3dguard::step("effect warm-up", [] { warmUp(); });
}

static void onGfxLoaded(HMODULE gfx) {
    g_gfx = (uintptr_t)gfx;
    patch::call("RB_TouchAllImages", g_gfx + RVA_CALL_TOUCHIMAGES, (void*)touchImages, g_gfx + RVA_FN_TOUCHIMAGES);
}

void install() { hooks::onGfxLoaded(onGfxLoaded); }

void selfTest(const char* gameDir) {
    char path[MAX_PATH];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\gfx_d3d_mp_x86_s.dll", gameDir);
    HMODULE image = LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (image) {
        onGfxLoaded((HMODULE)((uintptr_t)image & ~(uintptr_t)3));  // dry run: only looks whether the call is there
        FreeLibrary(image);
    } else {
        log_error("self-test: cannot map %s", path);
    }

    const RuleSet keepAll = {1, {{{0, 0}, {0, 0}, {0, 0}, {~0u, ~0u}}}};
    const RuleSet blend = {1, {{{0xF, 0}, {5, 0}, {0x100, 2}, {~0xFu, ~0u}}}};
    StateMap map = {"test", {}};
    for (const RuleSet*& s : map.sets) s = &keepAll;
    map.sets[3] = &blend;
    const uint32_t yes[2] = {0x15, 0x30}, no[2] = {0x16, 0x30};
    uint32_t out[2] = {};
    bool rules = passBits(yes, &map, out) && out[0] == 0x110 && out[1] == 0x32 && !passBits(no, &map, out);
    PlayType t[9];
    bool types = playTypes(0, t) == 8 && t[0].type == 3 && t[0].vertices == 0xB && t[7].type == 24 && playTypes(7, t) == 8 &&
                 playTypes(2, t) == 9 && t[0].type == 3 && t[0].vertices == 1 && t[1].type == 5 && t[8].type == 26;
    static Seen seen;
    bool set = seen.add(5) && !seen.add(5) && seen.add(5 + 4096) && !seen.add(5 + 4096) && seen.add(0) && !seen.add(0);
    for (uint64_t i = 1; i < 5000; i++) seen.add(i * 7919);  // more than fit: must end
    if (rules && types && set) log_info("self-test: effect warm-up rules ok");
    else log_error("self-test: effect warm-up rules wrong (state bits %s, technique types %s, set %s)", rules ? "ok" : "wrong", types ? "ok" : "wrong", set ? "ok" : "wrong");
}

}  // namespace mod_effectwarmup
