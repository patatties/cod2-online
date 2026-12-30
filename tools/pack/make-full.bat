@echo off
rem Builds the PRIVATE full VFS repack into ..\build\ (CoD2Online.exe + CoD2Online.bin parts).
rem Vanilla files are stored RAW in the .bin parts (each < 2 GiB); our mod files go into the exe's mod blob.
rem Stages: the CoD2 install (read only; its mss32.dll is stored as mss32_orig.dll), then build\mod as --mod-stage
rem (our proxy mss32.dll, steam_api.dll, patches\*.patch). The game's stock iwds stay in the .bins and are served by
rem the VFS in mss32.dll; the launcher generates zz_cod2online.iwd at start from them. pack.exe copies the icon of
rem the staged CoD2MP_s.exe into the exe (never stored in git).
rem LAN mode (docs\LAUNCHER.md "Play modes"): the official retail 1.3 CoD2MP_s.exe (owner's old retail install, read only;
rem override with COD2_RETAIL_EXE) is staged as CoD2MP_s_retail.exe after its SHA-256 is checked. A stage that already
rem holds CoD2MP_s_retail.exe (e.g. a prepared game folder) is used as is. Any other file is refused (never a modified
rem or no-CD exe); without it the exe is built without LAN mode.
rem The exe is the released launcher itself, signature and all; our mod files and the index go to CoD2Online.dat next to it.
rem Run build.bat first, then tools\release\make-modpkg.bat (it signs our programs). Usage: make-full.bat [extra pack args]
setlocal
set ROOT=%~dp0..\..
set B=%ROOT%\build\launcher
set GAME=C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2
if defined COD2_GAMEDIR set "GAME=%COD2_GAMEDIR%"
set /p MODVER=<"%ROOT%\VERSION"
for %%f in (mss32.dll steam_api.dll patches\joinserver.menu.patch patches\options_look.menu.patch patches\ingame.menu.patch patches\options.menu.patch) do (
    if not exist "%ROOT%\build\mod\%%f" ( echo build\mod\%%f missing - run build.bat first & exit /b 1 )
)
if not exist "%GAME%\CoD2MP_s.exe" ( echo ERROR: %GAME%\CoD2MP_s.exe not found - set COD2_GAMEDIR to the CoD2 install & exit /b 1 )
set RETAILARG=
if exist "%GAME%\CoD2MP_s_retail.exe" goto pack
set RETAIL=W:\Call of Duty 2\CoD2MP_s.exe
if defined COD2_RETAIL_EXE set "RETAIL=%COD2_RETAIL_EXE%"
set RSTAGE=%ROOT%\build\retail-stage
if exist "%RSTAGE%" rmdir /s /q "%RSTAGE%"
if not exist "%RETAIL%" ( echo WARNING: %RETAIL% not found - building WITHOUT LAN mode ^(retail exe^) & goto pack )
rem SHA-256 of the official retail 1.3 exe (launcher\launcher.cpp kRetailSha256)
powershell -NoProfile -Command "if ((Get-FileHash -Algorithm SHA256 -LiteralPath $env:RETAIL).Hash -ne '8F482E647B250BABE098C6E3DEB10129F9A935D013E852C99689CF8DFF0D12CC') { exit 1 }" || ( echo ERROR: %RETAIL% is not the official retail 1.3 CoD2MP_s.exe - refused & exit /b 1 )
mkdir "%RSTAGE%" || exit /b 1
copy /y "%RETAIL%" "%RSTAGE%\CoD2MP_s_retail.exe" >nul || exit /b 1
set RETAILARG=--stage "%RSTAGE%"
:pack
powershell -NoProfile -Command "if (@($env:B + '\launcher.exe', ($env:ROOT + '\build\mod\mss32.dll') | Where-Object { (Get-AuthenticodeSignature -LiteralPath $_).Status -ne 'Valid' })) { exit 1 }" || ( echo ERROR: launcher.exe or mss32.dll is not signed - run tools\release\make-modpkg.bat first & exit /b 1 )
del /q "%ROOT%\build\CoD2Online.bin*" 2>nul
"%B%\pack.exe" --dat --stub "%B%\launcher.exe" --out "%ROOT%\build\CoD2Online.exe" --stage "%GAME%" --rename mss32.dll=mss32_orig.dll --mod-stage "%ROOT%\build\mod" %RETAILARG% --mod-version %MODVER% --repack-version %MODVER% --bin-dir "%ROOT%\build" %*
set RC=%ERRORLEVEL%
if exist "%RSTAGE%" rmdir /s /q "%RSTAGE%"
exit /b %RC%
