@echo off
rem Builds everything (MSVC 2022 BuildTools, the game is 32-bit):
rem   build\steam\cod2steam.lib + steamtest.exe   (src\steam\build.bat)
rem   build\mss32.dll                              (patch DLL, links cod2steam.lib)
rem   build\mod\                                   (mod stage: what the launcher/packer ships)
rem       mss32.dll, steam_api.dll, patches\*.patch (our menu edits, from assets\patches)
rem       main\zz_cod2online.iwd (dev only: generated from the Steam install, never shipped)
rem   build\launcher\launcher.exe, pack.exe, menutool.exe (launcher\build.bat)
rem mss32_orig.dll (the game's own Miles DLL) is NOT ours and never staged here: the packer
rem (tools\pack\make-full.bat, --rename) and the launcher's Steam-install mode rename the
rem game's mss32.dll to mss32_orig.dll.
rem Usage: build.bat [debug]
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat"
if not defined VSCMD_VER (
    if not exist "%VCVARS%" ( echo vcvars32.bat not found & exit /b 1 )
    call "%VCVARS%" >nul || exit /b 1
)

set /p VERSION=<VERSION
for /f "tokens=* delims= " %%v in ("%VERSION%") do set "VERSION=%%v"
if "%VERSION%"=="" ( echo VERSION file empty & exit /b 1 )

rem ---- Steam layer
call src\steam\build.bat || ( echo Steam layer build failed & exit /b 1 )

rem ---- patch DLL
set "OUT=build\obj"
if not exist "%OUT%" mkdir "%OUT%"

set "CFLAGS=/nologo /c /std:c++17 /W3 /EHsc /O2 /MT /Zi /GS /DWIN32 /D_WINDOWS /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS /DCOD2O_VERSION=\"%VERSION%\""
if /i "%1"=="debug" set "CFLAGS=/nologo /c /std:c++17 /W3 /EHsc /Od /MTd /Zi /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS /DCOD2O_VERSION=\"%VERSION%-debug\""

set SOURCES=src\main.cpp src\proxy\proxy.cpp src\proxy\vfs.cpp src\core\log.cpp src\core\patch.cpp src\core\detour.cpp src\core\paths.cpp src\game\cod2.cpp src\game\hooks.cpp src\game\menu.cpp src\mod\fixes.cpp src\mod\homepath.cpp src\mod\punkbuster.cpp src\mod\renderer.cpp src\mod\version.cpp src\mod\commands.cpp src\mod\steam.cpp src\mod\sensitivity.cpp src\mod\widescreen.cpp src\mod\menucursor.cpp src\mod\macmouse.cpp src\mod\testmode.cpp src\mod\mode.cpp src\mod\connlog.cpp src\mod\lanlist.cpp src\mod\framepacing.cpp src\mod\effectwarmup.cpp src\mod\d3dguard.cpp src\mod\profiler.cpp src\mod\testmenu.cpp src\mod\wine_dep.cpp src\mod\bench.cpp src\mod\ssecull.cpp src\mod\ssefx.cpp src\mod\regsave.cpp src\mod\cdkey.cpp

cl %CFLAGS% /Fo%OUT%\ /Fd%OUT%\vc.pdb %SOURCES% || exit /b 1

rem msvcrt_memset.cpp holds the SSE2 fill variant (COD2O_MSVCRT_MEMSET=3, <emmintrin.h>): /arch:SSE2 is set
rem explicitly for this file only (MSVC 19.44 also defaults to SSE2 on x86); the other sources keep the default flags.
cl %CFLAGS% /arch:SSE2 /Fo%OUT%\ /Fd%OUT%\vc.pdb src\mod\msvcrt_memset.cpp || exit /b 1

set OBJS=
for %%s in (%SOURCES%) do set "OBJS=!OBJS! %OUT%\%%~ns.obj"
set "OBJS=!OBJS! %OUT%\msvcrt_memset.obj"

rem crypt32.dll (cdkey.dat) is loaded at the first use, so only in LAN mode
link /nologo /DLL /MACHINE:X86 /SAFESEH:NO /DEBUG /OPT:REF /OPT:ICF /DEF:src\proxy\mss32.def /OUT:build\mss32.dll /PDB:build\mss32.pdb /IMPLIB:%OUT%\mss32.lib %OBJS% build\steam\cod2steam.lib advapi32.lib user32.lib kernel32.lib shell32.lib ole32.lib winmm.lib ws2_32.lib delayimp.lib /DELAYLOAD:crypt32.dll || exit /b 1
echo Built build\mss32.dll (CoD2 Online v%VERSION%)

rem ---- launcher + packer + menutool (menutool is needed for the mod stage below)
call launcher\build.bat || ( echo launcher build failed & exit /b 1 )

rem ---- mod stage: build\mod
if not exist build\mod\main mkdir build\mod\main
if not exist build\mod\patches mkdir build\mod\patches
copy /y build\mss32.dll build\mod\mss32.dll >nul || exit /b 1
set "STEAMAPI=third_party\steamworks\redistributable_bin\steam_api.dll"
if not exist "%STEAMAPI%" ( echo %STEAMAPI% missing - see third_party\steamworks\README.txt & exit /b 1 )
copy /y "%STEAMAPI%" build\mod\steam_api.dll >nul || exit /b 1
del /q build\mod\patches\*.patch 2>nul
copy /y assets\patches\*.patch build\mod\patches\ >nul || exit /b 1
rem Local dev only: main\zz_cod2online.iwd generated from the Steam install's stock iwds with the same code the
rem launcher runs on the user's machine (launcher\menupatch.h). It is Activision-derived: pack.exe never packs it,
rem make-modpkg never ships it. Without a game install the build goes on (no Steam tab in the dev test folder).
set "GAMEMAIN=C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2\main"
if defined COD2_GAMEDIR set "GAMEMAIN=%COD2_GAMEDIR%\main"
build\launcher\menutool.exe gen --iwd-dir "%GAMEMAIN%" --patches build\mod\patches --out build\mod\main\zz_cod2online.iwd || echo WARNING: build\mod\main\zz_cod2online.iwd not generated (no stock CoD2 1.3 iwds in "%GAMEMAIN%")
echo Staged build\mod (mss32.dll, steam_api.dll, patches\*.patch; dev: main\zz_cod2online.iwd)
echo build.bat: all done
