@echo off
rem Builds launcher\launcher.exe (x86 stub), the prelauncher CoD2Online-Prelauncher.exe (x86), tools\pack\pack.exe (x64), tools\menutool (x86)
rem and a test dummy game, into ..\build\launcher\.
setlocal
set VS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build
set ROOT=%~dp0..
set OUT=%ROOT%\build\launcher
if not exist "%OUT%" mkdir "%OUT%"
call "%VS%\vcvars32.bat" >nul || exit /b 1
pushd "%OUT%"
rc /nologo /fo launcher.res "%~dp0launcher.rc" || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE "%~dp0launcher.cpp" launcher.res /Fe:launcher.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:"%~dp0launcher.manifest" /MANIFESTUAC:NO || exit /b 1
cl /nologo /O1 /MT "%~dp0dummy_game.c" /Fe:CoD2MP_s.exe /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup >nul || exit /b 1
rem menutool: named so that Windows installer detection does not ask for elevation ("*patch*" names do); asInvoker manifest too
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE "%~dp0..\tools\menutool\menutool.cpp" /Fe:menutool.exe /link /SUBSYSTEM:CONSOLE /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" >nul || exit /b 1
rem prelauncher (CoD2Online-Prelauncher.exe): webhook header from secrets\discord_webhook.txt (gitignored), Steam layer compiled in
if not exist "%OUT%\gen" mkdir "%OUT%\gen"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\tools\gen_webhook.ps1" -Out "%OUT%\gen\webhook_gen.h" || exit /b 1
set "PLDIR=%~dp0prelauncher"
cl /nologo /c /O2 /MT /std:c11 /W3 /D_CRT_SECURE_NO_WARNINGS "%~dp0..\src\steam\cod2steam.c" "%~dp0..\src\steam\tunnel.c" >nul || exit /b 1
rc /nologo /fo prelauncher.res "%PLDIR%\prelauncher.rc" || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /utf-8 /I"%OUT%\gen" "%PLDIR%\prelauncher.cpp" cod2steam.obj tunnel.obj prelauncher.res /Fe:CoD2Online-Prelauncher.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:"%PLDIR%\prelauncher.manifest" /MANIFESTUAC:NO || exit /b 1
rem test copy with version 9.0.0 (self-update test only, never shipped)
if not exist pltest mkdir pltest
rc /nologo /d PRELAUNCHER_TEST_BUILD /fo pltest\prelauncher.res "%PLDIR%\prelauncher.rc" || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /utf-8 /DPRELAUNCHER_TEST_BUILD /I"%OUT%\gen" "%PLDIR%\prelauncher.cpp" cod2steam.obj tunnel.obj pltest\prelauncher.res /Fo:pltest\ /Fe:pltest\CoD2Online-Prelauncher.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:"%PLDIR%\prelauncher.manifest" /MANIFESTUAC:NO >nul || exit /b 1
del cod2steam.obj tunnel.obj prelauncher.res pltest\*.obj pltest\prelauncher.res 2>nul
popd
call "%VS%\vcvars64.bat" >nul || exit /b 1
pushd "%OUT%"
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 "%~dp0..\tools\pack\pack.cpp" /Fe:pack.exe || exit /b 1
del *.obj launcher.res 2>nul
popd
echo build OK: %OUT%
