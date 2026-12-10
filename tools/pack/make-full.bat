@echo off
rem Builds the PRIVATE full CoD2Online.exe (game + mod embedded) into ..\..\build\.
rem Stages: the Steam install of CoD2 (read only; its mss32.dll is packed as mss32_orig.dll),
rem then build\mod on top (our proxy mss32.dll, steam_api.dll, patches\*.patch). The menu iwd is NOT packed (pack.exe
rem default-excludes zz_cod2online.iwd): the launcher generates it at start from the payload's stock iwds, as in the
rem public variant. pack.exe copies the icon of the staged CoD2MP_s.exe into the exe (never stored in git).
rem Run build.bat first. Usage: make-full.bat [extra pack args]
setlocal
set ROOT=%~dp0..\..
set B=%ROOT%\build\launcher
set GAME=C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2
set /p MODVER=<"%ROOT%\VERSION"
for %%f in (mss32.dll steam_api.dll patches\joinserver.menu.patch patches\options_look.menu.patch patches\ingame.menu.patch patches\options.menu.patch) do (
    if not exist "%ROOT%\build\mod\%%f" ( echo build\mod\%%f missing - run build.bat first & exit /b 1 )
)
"%B%\pack.exe" --stub "%B%\launcher.exe" --out "%ROOT%\build\CoD2Online.exe" --stage "%GAME%" --rename mss32.dll=mss32_orig.dll --stage "%ROOT%\build\mod" --mod-version %MODVER% %*
