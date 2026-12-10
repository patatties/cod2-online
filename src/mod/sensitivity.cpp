// Typed mouse sensitivity in Options > Look.
//
// The stock ui/options_look.menu shows the "sensitivity" value next to the slider as a
// decoration (not clickable). Our menu patch (assets/patches/options_look.menu.patch) hides
// that text when this module is active (dvar cod2o_sens_edit = 1) and puts an editable field
// with the same font, colour and position in its place, bound to the string dvar
// ui_cod2o_sens. The field cannot edit "sensitivity" itself: the engine reads the field's
// text back from its dvar after every key, and "sensitivity" (domain 0.01..100) rejects
// intermediate text such as "" or "0", which would make the field impossible to edit.
//
// Sync, every client frame:
//   sensitivity changed (slider, console, config)  -> ui_cod2o_sens = value with <= 2 decimals
//   ui_cod2o_sens changed (typing) and it is a number in the slider range 1..30
//                                                    -> sensitivity = value rounded to 2 decimals
// uiScript cod2oSensCommit (field loses focus / mouse leaves it / menu closes): the typed text
// is clamped to 1..30 (rounded to 2 decimals) and applied; text that is not a number is dropped.
// The field then shows the applied value. uiScript cod2oSensSync (menu opens) drops any stale text.
// Singleplayer: the DLL is inactive there, cod2o_sens_edit does not exist, the stock text stays.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod.h"
#include "../core/log.h"
#include "../game/cod2.h"
#include "../game/hooks.h"
#include "../game/menu.h"

namespace mod_sensitivity {

static const float kMin = 1.0f;   // the stock slider's range (dvarfloat "sensitivity" 5 1 30)
static const float kMax = 30.0f;

static cod2::dvar_t* g_sens = nullptr;
static cod2::dvar_t* g_field = nullptr;
static float g_lastSens = -1.0f;   // sensitivity value last seen / set by us
static char g_lastText[256] = "";   // ui_cod2o_sens text last seen / written by us

// "12.5", "7.34", "5": at most 2 decimals, no trailing zeros.
static void format(float v, char* out, size_t n) {
    _snprintf_s(out, n, _TRUNCATE, "%.2f", v);
    char* dot = strchr(out, '.');
    if (!dot) return;
    char* end = out + strlen(out) - 1;
    while (end > dot && *end == '0') *end-- = 0;
    if (end == dot) *end = 0;
}

// Plain decimal number ("12", "12.5", ".5", "3."), nothing else.
static bool parse(const char* s, float* out) {
    while (*s == ' ') s++;
    if (!*s) return false;
    int digits = 0, dots = 0;
    for (const char* p = s; *p && *p != ' '; p++) {
        if (*p >= '0' && *p <= '9') digits++;
        else if (*p == '.') dots++;
        else return false;
    }
    if (!digits || dots > 1) return false;
    *out = (float)atof(s);
    return true;
}

static float round2(float v) { return (float)(floor(v * 100.0 + 0.5) / 100.0); }

static bool ready() {
    if (!g_sens) g_sens = cod2::Dvar_FindVar("sensitivity");
    return g_sens && g_field && g_sens->type == 1 /* float */;
}

static void showValue() {
    char text[32];
    format(g_sens->current.value, text, sizeof(text));
    g_lastSens = g_sens->current.value;
    strncpy_s(g_lastText, text, _TRUNCATE);
    if (strcmp(g_field->current.string ? g_field->current.string : "", text) != 0) cod2::Dvar_SetString(g_field, text);
}

static void apply(float v) {
    cod2::Dvar_SetFloat(g_sens, v);
    log_info("sensitivity: set to %.2f (typed)", v);
    g_lastSens = g_sens->current.value;
}

// Logs once that the patched options_look menu (with our field) is loaded.
static void checkMenuLoaded() {
    static bool found = false;
    static int lastCount = -1;
    if (found) return;
    char* dc = menu::displayContext();
    int count = menu::menuCount(dc);
    if (!dc || count == lastCount) return;
    lastCount = count;
    menu::forEachItem(dc, [&](char* menuDef, char* item) {
        const char* n = menu::itemName(item);
        if (!found && n && strcmp(n, "cod2o_sensitivity_edit") == 0) {
            const char* m = menu::menuName(menuDef);
            log_info("menu: typed sensitivity field loaded (menu %s)", m ? m : "?");
            found = true;
        }
    });
}

static void frame() {
    if (cod2::isDedicated() || !ready()) return;
    checkMenuLoaded();
    const char* text = g_field->current.string ? g_field->current.string : "";
    if (strncmp(text, g_lastText, sizeof(g_lastText) - 1) != 0) {  // typed
        strncpy_s(g_lastText, text, _TRUNCATE);
        float v;
        if (parse(text, &v) && v >= kMin && v <= kMax) apply(round2(v));
        return;
    }
    if (g_sens->current.value != g_lastSens) showValue();  // slider, console or config
}

static bool commit(char**) {
    if (!ready()) return true;
    const char* text = g_field->current.string ? g_field->current.string : "";
    char shown[32];
    format(g_sens->current.value, shown, sizeof(shown));
    if (strcmp(text, shown) == 0) { showValue(); return true; }  // nothing typed: keep the exact (slider) value
    float v;
    if (parse(text, &v)) {
        float c = round2(v < kMin ? kMin : v > kMax ? kMax : v);
        if (v < kMin || v > kMax) log_info("sensitivity: typed %s is outside %g..%g, clamped", text, kMin, kMax);
        if (c != g_sens->current.value) apply(c);
    }
    showValue();
    return true;
}

static bool sync(char**) {
    if (ready()) showValue();
    log_info("sensitivity: options menu opened, field shows %s", g_lastText);
    return true;
}

void install() {
    hooks::onClInit([] {
        cod2::Dvar_RegisterString("cod2o_sens_edit", "1", cod2::DVAR_ROM);  // menu: show the typed field
        g_field = cod2::Dvar_RegisterString("ui_cod2o_sens", "", 0);
    });
    hooks::onFrame(frame);
    hooks::addMenuScript("cod2oSensCommit", commit);
    hooks::addMenuScript("cod2oSensSync", sync);
}

}  // namespace mod_sensitivity
