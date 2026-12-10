@echo off
rem Builds build\mss32.dll (32-bit) with MSVC 2022 BuildTools. Usage: build.bat [debug]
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

set "OUT=build\obj"
if not exist "%OUT%" mkdir "%OUT%"

set "CFLAGS=/nologo /c /std:c++17 /W3 /EHsc /O2 /MT /Zi /GS /DWIN32 /D_WINDOWS /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /DCOD2O_VERSION=\"%VERSION%\""
if /i "%1"=="debug" set "CFLAGS=/nologo /c /std:c++17 /W3 /EHsc /Od /MTd /Zi /DWIN32 /D_WINDOWS /D_CRT_SECURE_NO_WARNINGS /DCOD2O_VERSION=\"%VERSION%-debug\""

set SOURCES=src\main.cpp src\proxy\proxy.cpp src\core\log.cpp src\core\patch.cpp src\core\detour.cpp src\core\paths.cpp src\game\cod2.cpp src\game\hooks.cpp src\game\menu.cpp src\mod\fixes.cpp src\mod\homepath.cpp src\mod\punkbuster.cpp src\mod\renderer.cpp src\mod\version.cpp src\mod\commands.cpp

cl %CFLAGS% /Fo%OUT%\ /Fd%OUT%\vc.pdb %SOURCES% || exit /b 1

set OBJS=
for %%s in (%SOURCES%) do set "OBJS=!OBJS! %OUT%\%%~ns.obj"

link /nologo /DLL /MACHINE:X86 /SAFESEH:NO /DEBUG /OPT:REF /OPT:ICF /DEF:src\proxy\mss32.def /OUT:build\mss32.dll /PDB:build\mss32.pdb /IMPLIB:%OUT%\mss32.lib %OBJS% user32.lib kernel32.lib shell32.lib ole32.lib winmm.lib || exit /b 1

echo Built build\mss32.dll (CoD2 Online v%VERSION%)
