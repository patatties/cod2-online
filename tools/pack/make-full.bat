@echo off
rem Builds the PRIVATE full CoD2Online.exe (game + mod embedded) into ..\..\build\.
rem Stages: the Steam install of CoD2 (read only; its mss32.dll is packed as mss32_orig.dll),
rem then build\mod on top (our proxy mss32.dll, steam_api.dll, main\zz_cod2online.iwd).
rem Run build.bat first. Usage: make-full.bat [extra pack args]
setlocal
set ROOT=%~dp0..\..
set B=%ROOT%\build\launcher
set GAME=C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2
set /p MODVER=<"%ROOT%\VERSION"
for %%f in (mss32.dll steam_api.dll main\zz_cod2online.iwd) do (
    if not exist "%ROOT%\build\mod\%%f" ( echo build\mod\%%f missing - run build.bat first & exit /b 1 )
)
"%B%\pack.exe" --stub "%B%\launcher.exe" --out "%ROOT%\build\CoD2Online.exe" --stage "%GAME%" --rename mss32.dll=mss32_orig.dll --stage "%ROOT%\build\mod" --mod-version %MODVER% %*
