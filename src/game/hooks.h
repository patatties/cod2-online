#pragma once
// Engine lifecycle hook points. Modules subscribe callbacks; hooks.cpp owns the patches.
//
// Order of events in a client start:
//   preInit (before CRT/WinMain, from the entry point hook)
//   comInitCmdline (may rewrite the command line) -> svInit -> clInit -> gfxLoaded -> comInitDone
//   frame (every Com_Frame, main thread)
// A dedicated server gets the same order without clInit / gfxLoaded.
#include <windows.h>

namespace hooks {

typedef void (*Callback)();
typedef void (*GfxCallback)(HMODULE gfx);
// Return true if the command was handled (and consumed from *args).
typedef bool (*MenuScriptHandler)(char** args);

void onSvInit(Callback cb);       // before the original SV_Init: register server dvars/commands
void onClInit(Callback cb);       // before the original CL_Init: register client dvars/commands
void onComInitDone(Callback cb);  // after Com_Init finished (configs executed, renderer up on a client)
void onFrame(Callback cb);        // start of every frame
void onGfxLoaded(GfxCallback cb); // renderer DLL loaded, before R_Init runs: patch the gfx DLL here

// Command line seen by Com_Init. Modules may prepend "+set" commands (see homepath.cpp).
void prependCommandLine(const char* text);

// Register a handler for `uiScript <name> ...` in menu files (e.g. "uiScript steamRefresh").
// The handler gets the script cursor after the name; it must consume its own arguments.
void addMenuScript(const char* name, MenuScriptHandler handler);

// Installs all engine hooks. Called once from the entry point hook.
bool install();

}  // namespace hooks
