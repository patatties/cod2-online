@echo off
rem Builds the PRIVATE full CoD2Online.exe (game + mod embedded) into ..\..\build\.
rem Stages: the Steam install of CoD2 (read only; its mss32.dll is packed as mss32_orig.dll),
rem then build\mod on top (our proxy mss32.dll, steam_api.dll, patches\*.patch). The menu iwd is NOT packed (pack.exe
rem default-excludes zz_cod2online.iwd): the launcher generates it at start from the payload's stock iwds, as in the
rem public variant. pack.exe copies the icon of the staged CoD2MP_s.exe into the exe (never stored in git).
rem LAN mode (docs\LAUNCHER.md "Play modes"): the official retail 1.3 CoD2MP_s.exe (owner's old retail install, read only;
rem override with COD2_RETAIL_EXE) is staged as CoD2MP_s_retail.exe after its SHA-256 is checked. Any other file is
rem refused (never a modified or no-CD exe); without it the exe is built without LAN mode.
rem Run build.bat first. Usage: make-full.bat [extra pack args]
setlocal
set ROOT=%~dp0..\..
set B=%ROOT%\build\launcher
set GAME=C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2
set /p MODVER=<"%ROOT%\VERSION"
for %%f in (mss32.dll steam_api.dll patches\joinserver.menu.patch patches\options_look.menu.patch patches\ingame.menu.patch patches\options.menu.patch) do (
    if not exist "%ROOT%\build\mod\%%f" ( echo build\mod\%%f missing - run build.bat first & exit /b 1 )
)
rem Retail exe source: W:\vanilla\call-of-duty-2 (W:\GamesDev\AGENTS.md), fallback to the old W:\Call of Duty 2 copy.
set "RETAIL=W:\vanilla\call-of-duty-2\CoD2MP_s.exe"
if not exist "%RETAIL%" set "RETAIL=W:\Call of Duty 2\CoD2MP_s.exe"
if defined COD2_RETAIL_EXE set "RETAIL=%COD2_RETAIL_EXE%"
set RSTAGE=%ROOT%\build\retail-stage
set RETAILARG=
if exist "%RSTAGE%" rmdir /s /q "%RSTAGE%"
if not exist "%RETAIL%" ( echo WARNING: %RETAIL% not found - building WITHOUT LAN mode ^(retail exe^) & goto pack )
rem SHA-256 of the official retail 1.3 exe (launcher\launcher.cpp kRetailSha256)
powershell -NoProfile -Command "if ((Get-FileHash -Algorithm SHA256 -LiteralPath $env:RETAIL).Hash -ne '8F482E647B250BABE098C6E3DEB10129F9A935D013E852C99689CF8DFF0D12CC') { exit 1 }" || ( echo ERROR: %RETAIL% is not the official retail 1.3 CoD2MP_s.exe - refused & exit /b 1 )
mkdir "%RSTAGE%" || exit /b 1
copy /y "%RETAIL%" "%RSTAGE%\CoD2MP_s_retail.exe" >nul || exit /b 1
set RETAILARG=--stage "%RSTAGE%"
:pack
"%B%\pack.exe" --stub "%B%\launcher.exe" --out "%ROOT%\build\CoD2Online.exe" --stage "%GAME%" --rename mss32.dll=mss32_orig.dll --stage "%ROOT%\build\mod" %RETAILARG% --mod-version %MODVER% %*
set RC=%ERRORLEVEL%
if exist "%RSTAGE%" rmdir /s /q "%RSTAGE%"
exit /b %RC%
