<#
.SYNOPSIS
  Background test of the CoD2 Online DLL. Never shows a window, plays no sound, never
  touches mouse/keyboard focus, never modifies the Steam install or the owner's profile.

.DESCRIPTION
  Test game folder: $TestRoot\game (local NTFS, default %LOCALAPPDATA%\CoD2-Online-test).
  It holds copies of the small binaries (CoD2MP_s.exe, gfx_d3d_mp_x86_s.dll, the original
  mss32.dll renamed to mss32_orig.dll, our build\mss32.dll) and main\*.iwd as HARD LINKS to
  the Steam files (no copy, no admin rights; the game only reads iwds). Whatever the game
  writes lands in the test folder, never in the Steam folder; the script reports any file
  that appears in the game folder (statelessness check).
  Home folder: $TestRoot\home, passed via COD2ONLINE_HOME (wiped before each run), so the
  owner's real Documents\My Games\CoD2-Online is not touched.

  Every process runs on its own invisible desktop (CreateDesktop + STARTUPINFO.lpDesktop):
  no visible window, no focus stealing, no input. Client runs windowed (r_fullscreen 0),
  mouse off (in_mouse 0), all sound off (snd_enable2D/3D/Stream 0, snd_volume 0; the miles\
  provider folder is not copied). COD2ONLINE_HEADLESS=1 makes the DLL log and answer engine
  message boxes instead of blocking. Only the process started here is terminated (by handle).

  Cases:
    selftest   always runs. COD2ONLINE_SELFTEST=1: inside DllMain the DLL verifies every
               patch site, all 364 proxy exports and the renderer DLL, logs and exits before
               any game code runs. Works without Steam.
    client     main menu: DLL log markers, menu version patch, screenshot taken by the game,
               config_mp.cfg written to the home folder on quit, nothing written to game dir.
    dedicated  dedicated LAN server (dedicated 1) loading mp_toujane, console_mp.log in home.

  The Steam build is wrapped in Steam DRM: the game (client or dedicated) only starts while
  the Steam client runs ("Failed to find Steam" otherwise). This script never starts Steam;
  without it the client/dedicated cases are SKIPPED (-RequireRuntime turns that into a fail).

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tests\run_background_test.ps1 -Mode all
#>
param(
    [ValidateSet("selftest", "client", "dedicated", "all")] [string]$Mode = "all",
    [string]$GameDir = "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2",
    [string]$TestRoot = (Join-Path $env:LOCALAPPDATA "CoD2-Online-test"),
    [int]$TimeoutSec = 90,
    [switch]$RequireRuntime
)
$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
$dll = Join-Path $repo "build\mss32.dll"
$version = (Get-Content (Join-Path $repo "VERSION") -Raw).Trim()
if (-not (Test-Path $dll)) { throw "build\mss32.dll missing - run build.bat first" }

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class HiddenLauncher {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct STARTUPINFO {
        public int cb; public string lpReserved; public string lpDesktop; public string lpTitle;
        public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
        public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateDesktopW(string name, IntPtr dev, IntPtr mode, int flags, uint access, IntPtr sa);
    [DllImport("user32.dll", SetLastError = true)] static extern bool CloseDesktop(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string app, System.Text.StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit,
        uint flags, IntPtr env, string cwd, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateProcess(IntPtr h, uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr h, out uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr h);

    // Runs exe on a fresh invisible desktop; returns "exit:<code>" or "timeout" (process killed).
    public static string Run(string exe, string args, string cwd, string desktopName, int timeoutMs, out int pid) {
        pid = 0;
        IntPtr desk = CreateDesktopW(desktopName, IntPtr.Zero, IntPtr.Zero, 0, 0x10000000 /*GENERIC_ALL*/, IntPtr.Zero);
        if (desk == IntPtr.Zero) throw new Exception("CreateDesktop failed: " + Marshal.GetLastWin32Error());
        try {
            STARTUPINFO si = new STARTUPINFO();
            si.cb = Marshal.SizeOf(typeof(STARTUPINFO));
            si.lpDesktop = desktopName;
            si.dwFlags = 1; si.wShowWindow = 7; // STARTF_USESHOWWINDOW, SW_SHOWMINNOACTIVE
            PROCESS_INFORMATION pi;
            var cmd = new System.Text.StringBuilder("\"" + exe + "\" " + args);
            if (!CreateProcessW(exe, cmd, IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, cwd, ref si, out pi))
                throw new Exception("CreateProcess failed: " + Marshal.GetLastWin32Error());
            pid = pi.dwProcessId;
            try {
                if (WaitForSingleObject(pi.hProcess, (uint)timeoutMs) == 0) {
                    uint code; GetExitCodeProcess(pi.hProcess, out code);
                    return "exit:" + code;
                }
                TerminateProcess(pi.hProcess, 1);   // only the process we started
                WaitForSingleObject(pi.hProcess, 10000);
                return "timeout";
            } finally { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        } finally { CloseDesktop(desk); }
    }
}
"@

function Prepare-TestGame {
    $game = Join-Path $TestRoot "game"
    New-Item -ItemType Directory -Force (Join-Path $game "main") | Out-Null
    Copy-Item (Join-Path $GameDir "CoD2MP_s.exe") $game -Force
    Copy-Item (Join-Path $GameDir "gfx_d3d_mp_x86_s.dll") $game -Force
    Copy-Item (Join-Path $GameDir "mss32.dll") (Join-Path $game "mss32_orig.dll") -Force
    Copy-Item $dll (Join-Path $game "mss32.dll") -Force
    foreach ($iwd in Get-ChildItem (Join-Path $GameDir "main") -Filter *.iwd) {
        $link = Join-Path $game "main\$($iwd.Name)"
        if (-not (Test-Path $link)) { New-Item -ItemType HardLink -Path $link -Target $iwd.FullName | Out-Null }
    }
    return $game
}

function Get-Snapshot($dir) {
    Get-ChildItem $dir -Recurse -File | ForEach-Object { "$($_.FullName)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }
}

function Test-SteamRunning {
    $ap = Get-ItemProperty "HKCU:\Software\Valve\Steam\ActiveProcess" -ErrorAction SilentlyContinue
    if (-not $ap -or -not $ap.pid) { return $false }
    $p = Get-Process -Id $ap.pid -ErrorAction SilentlyContinue
    return [bool]($p -and $p.ProcessName -match "^steam$")
}

$script:failed = 0
function Check($ok, $what) {
    if ($ok) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what"; $script:failed++ }
}

# Starts the game hidden with the given env vars; returns @{ Result; Log; Home; New }.
function Invoke-Game($homeName, $gameArgs, $envVars) {
    $game = Prepare-TestGame
    $home_ = Join-Path $TestRoot $homeName
    if (Test-Path $home_) { Remove-Item $home_ -Recurse -Force }
    $before = Get-Snapshot $game
    $envVars["COD2ONLINE_HOME"] = $home_
    foreach ($k in $envVars.Keys) { Set-Item "Env:$k" $envVars[$k] }
    $procId = 0
    try {
        $result = [HiddenLauncher]::Run((Join-Path $game "CoD2MP_s.exe"), $gameArgs, $game,
            "CoD2OnlineTest_$PID", $TimeoutSec * 1000, [ref]$procId)
    } finally {
        foreach ($k in $envVars.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    }
    Write-Host "  process $procId -> $result"
    $log = Join-Path $home_ "cod2online.log"
    $text = if (Test-Path $log) { Get-Content $log -Raw } else { "" }
    $after = Get-Snapshot $game
    $new = @(Compare-Object @($before) @($after) | Where-Object SideIndicator -eq "=>" |
        ForEach-Object { ($_.InputObject -split "\|")[0] })
    return @{ Result = $result; Log = $text; Home = $home_; New = $new }
}

function Show-Log($text) {
    if ($text) { $text -split "`n" | Where-Object { $_.Trim() } | ForEach-Object { Write-Host "  | $($_.TrimEnd())" } }
}

function Run-Case($name, $gameArgs, [scriptblock]$checks) {
    Write-Host "== $name"
    $common = "+set in_mouse 0 +set snd_enable2D 0 +set snd_enable3D 0 +set snd_enableStream 0 +set snd_volume 0 +set com_introPlayed 1"
    $r = Invoke-Game "home" "$common $gameArgs" @{ COD2ONLINE_HEADLESS = "1" }
    Check ($r.Log -match [regex]::Escape("CoD2Online v$version loaded")) "DLL loaded marker (v$version)"
    Check ($r.Log -match "homepath redirected: fs_homepath = ") "fs_homepath redirected to the home folder"
    Check ($r.Log -match "PunkBuster disabled") "PunkBuster disabled"
    Check ($r.Log -match "patching done, 0 patch\(es\) skipped") "all patches applied"
    Check ($r.New.Count -eq 0) "nothing written into the game folder$(if ($r.New.Count) { ': ' + ($r.New -join ', ') })"
    & $checks $r
    Show-Log $r.Log
}

# ---- self-test: no Steam needed, no window
Write-Host "== self-test (patch sites, proxy exports, renderer DLL)"
$st = Invoke-Game "home-selftest" "" @{ COD2ONLINE_SELFTEST = "1" }
Check ($st.Log -match [regex]::Escape("CoD2Online v$version loaded")) "DLL loaded marker (v$version)"
Check ($st.Log -match "self-test: 364 proxy exports, 0 unresolved") "all 364 Miles exports resolve"
Check ($st.Log -match "self-test: Direct3DCreate9 import slot ok") "renderer DLL import slot"
Check (($st.Log -match "self-test: \d+ patch sites checked, 0 failed -> PASS") -and $st.Result -eq "exit:0") "every patch site has the expected bytes"
Show-Log $st.Log

if ($Mode -ne "selftest" -and -not (Test-SteamRunning)) {
    Write-Host "== client/dedicated SKIPPED: the Steam client is not running. The Steam build's DRM"
    Write-Host "   stops the game with 'Failed to find Steam'. Start Steam yourself, then re-run."
    if ($RequireRuntime) { $script:failed++ }
    $Mode = "selftest"
}

if ($Mode -in "client", "all") {
    # "wait N" delays the following startup commands by N frames: menu first, then a
    # screenshot, then a clean quit (which writes config_mp.cfg).
    Run-Case "client (main menu, hidden desktop)" "+set r_fullscreen 0 +set r_mode 640x480 +wait 600 +screenshotJpeg +wait 100 +quit" {
        param($r)
        Check ($r.Log -match "game window created: 640x480 windowed") "windowed renderer started"
        Check ($r.Log -match "menu: version display patched") "version shown in main menu (menu item patched)"
        Check ($r.Result -like "exit:*") "game quit by itself (no hang)"
        $cfg = Get-ChildItem $r.Home -Recurse -Filter config_mp.cfg -ErrorAction SilentlyContinue
        Check ($cfg) "config_mp.cfg written to the home folder"
        $shot = Get-ChildItem $r.Home -Recurse -Include *.jpg, *.tga -ErrorAction SilentlyContinue
        Check ($shot) "screenshot written to the home folder$(if ($shot) { ': ' + $shot[0].FullName })"
    }
}
if ($Mode -in "dedicated", "all") {
    Run-Case "dedicated LAN server" "+set dedicated 1 +set sv_maxclients 4 +set logfile 1 +map mp_toujane +wait 200 +cod2o_info +wait 100 +quit" {
        param($r)
        Check ($r.Log -match "Com_Init done \(dedicated server\)") "dedicated server initialised"
        $console = Get-ChildItem $r.Home -Recurse -Filter console_mp.log -ErrorAction SilentlyContinue
        Check ($console) "console_mp.log written to the home folder"
        if ($console) { Check ((Get-Content $console[0].FullName -Raw) -match "CoD2 Online v$version") "cod2o_info output in console_mp.log" }
    }
}

if ($script:failed) { Write-Host "RESULT: $script:failed check(s) failed"; exit 1 }
Write-Host "RESULT: all checks passed"
