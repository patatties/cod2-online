@echo off
rem Builds build\release\cod2online-mod-<VERSION>.pkg + manifest.json from build\mod (run build.bat first).
rem See docs\RELEASING.md. Usage: make-modpkg.bat [-Version x.y.z] [-Out dir]
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0make-modpkg.ps1" %*
exit /b %errorlevel%
