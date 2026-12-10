@echo off
rem Builds launcher\launcher.exe (x86 stub), tools\pack\pack.exe (x64), tools\menutool (x86) and a test dummy game, into ..\build\launcher\.
setlocal
set VS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build
set ROOT=%~dp0..
set OUT=%ROOT%\build\launcher
if not exist "%OUT%" mkdir "%OUT%"
call "%VS%\vcvars32.bat" >nul || exit /b 1
pushd "%OUT%"
rc /nologo /fo launcher.res "%~dp0launcher.rc" || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE "%~dp0launcher.cpp" launcher.res /Fe:launcher.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:"%~dp0launcher.manifest" /MANIFESTUAC:NO || exit /b 1
cl /nologo /O1 /MT "%~dp0dummy_game.c" /Fe:CoD2MP_s.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
rem menutool: named so that Windows installer detection does not ask for elevation ("*patch*" names do); asInvoker manifest too
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE "%~dp0..\tools\menutool\menutool.cpp" /Fe:menutool.exe /link /SUBSYSTEM:CONSOLE /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" >nul || exit /b 1
popd
call "%VS%\vcvars64.bat" >nul || exit /b 1
pushd "%OUT%"
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 "%~dp0..\tools\pack\pack.cpp" /Fe:pack.exe || exit /b 1
del *.obj launcher.res 2>nul
popd
echo build OK: %OUT%
