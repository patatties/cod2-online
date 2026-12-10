@echo off
rem Builds the PRIVATE full CoD2Online.exe (game + mod embedded) into ..\..\build\.
rem Stages: Steam install of CoD2 (read only), then build\mod (patch DLL output) on top if it exists.
rem Usage: make-full.bat [extra pack args, e.g. --mod-version 0.1.0]
setlocal
set ROOT=%~dp0..\..
set B=%ROOT%\build\launcher
set GAME=C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2
set /p MODVER=<"%ROOT%\VERSION"
set MODARG=
if exist "%ROOT%\build\mod" set MODARG=--stage "%ROOT%\build\mod"
"%B%\pack.exe" --stub "%B%\launcher.exe" --out "%ROOT%\build\CoD2Online.exe" --stage "%GAME%" %MODARG% --mod-version %MODVER% %*
