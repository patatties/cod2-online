@echo off
rem Builds the Steam layer: build\steam\cod2steam.lib and build\steam\steamtest.exe
rem Usage: src\steam\build.bat [test]   ("test" also runs steamtest.exe)
setlocal
set ROOT=%~dp0..\..
pushd "%ROOT%"
set ROOT=%CD%
if not defined VCINSTALLDIR call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
if not exist build\steam mkdir build\steam

rem /MT: static CRT, same as the patch DLL. C11 for _Static_assert/stdbool.
set CFLAGS=/nologo /c /std:c11 /O2 /MT /W4 /wd4100 /wd4996 /DWIN32 /D_WIN32_WINNT=0x0601

cl %CFLAGS% /Fobuild\steam\cod2steam.obj src\steam\cod2steam.c || goto fail
cl %CFLAGS% /Fobuild\steam\tunnel.obj src\steam\tunnel.c || goto fail
lib /nologo /out:build\steam\cod2steam.lib build\steam\cod2steam.obj build\steam\tunnel.obj || goto fail

cl %CFLAGS% /Fobuild\steam\steamtest.obj tests\steam\steamtest.c || goto fail
link /nologo /subsystem:console /out:build\steam\steamtest.exe build\steam\steamtest.obj build\steam\cod2steam.lib ws2_32.lib || goto fail

echo build ok: build\steam\cod2steam.lib build\steam\steamtest.exe
if /i "%1"=="test" build\steam\steamtest.exe
popd
exit /b %ERRORLEVEL%
:fail
echo BUILD FAILED
popd
exit /b 1
