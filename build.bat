@echo off
rem Builds everything (MSVC 2022 BuildTools, the game is 32-bit):
rem   build\steam\cod2steam.lib + steamtest.exe   (src\steam\build.bat)
rem   build\mss32.dll                              (patch DLL, links cod2steam.lib)
rem   build\mod\                                   (mod stage: what the launcher/packer ships)
rem       mss32.dll, steam_api.dll, main\zz_cod2online.iwd
rem   build\launcher\launcher.exe, pack.exe         (launcher\build.bat)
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

set SOURCES=src\main.cpp src\proxy\proxy.cpp src\core\log.cpp src\core\patch.cpp src\core\detour.cpp src\core\paths.cpp src\game\cod2.cpp src\game\hooks.cpp src\game\menu.cpp src\mod\fixes.cpp src\mod\homepath.cpp src\mod\punkbuster.cpp src\mod\renderer.cpp src\mod\version.cpp src\mod\commands.cpp src\mod\steam.cpp

cl %CFLAGS% /Fo%OUT%\ /Fd%OUT%\vc.pdb %SOURCES% || exit /b 1

set OBJS=
for %%s in (%SOURCES%) do set "OBJS=!OBJS! %OUT%\%%~ns.obj"

link /nologo /DLL /MACHINE:X86 /SAFESEH:NO /DEBUG /OPT:REF /OPT:ICF /DEF:src\proxy\mss32.def /OUT:build\mss32.dll /PDB:build\mss32.pdb /IMPLIB:%OUT%\mss32.lib %OBJS% build\steam\cod2steam.lib user32.lib kernel32.lib shell32.lib ole32.lib winmm.lib ws2_32.lib || exit /b 1
echo Built build\mss32.dll (CoD2 Online v%VERSION%)

rem ---- mod stage: build\mod
if not exist build\mod\main mkdir build\mod\main
copy /y build\mss32.dll build\mod\mss32.dll >nul || exit /b 1
set "STEAMAPI=third_party\steamworks\redistributable_bin\steam_api.dll"
if not exist "%STEAMAPI%" ( echo %STEAMAPI% missing - see third_party\steamworks\README.txt & exit /b 1 )
copy /y "%STEAMAPI%" build\mod\steam_api.dll >nul || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_iwd.ps1 -Source assets\zz_cod2online -Out build\mod\main\zz_cod2online.iwd || exit /b 1
echo Staged build\mod (mss32.dll, steam_api.dll, main\zz_cod2online.iwd)

rem ---- launcher + packer
call launcher\build.bat || ( echo launcher build failed & exit /b 1 )
echo build.bat: all done
