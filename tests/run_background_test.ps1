<#
.SYNOPSIS
  Background test of CoD2 Online (patch DLL, Steam layer, launcher layouts). Never shows a
  window, plays no sound, never touches mouse/keyboard focus, never starts Steam, never
  modifies the Steam install or the owner's profile.

.DESCRIPTION
  Test game folder: $TestRoot\game (local NTFS, default %LOCALAPPDATA%\CoD2-Online-test).
  It holds copies of the small binaries (CoD2MP_s.exe, gfx_d3d_mp_x86_s.dll, the original
  mss32.dll renamed to mss32_orig.dll, our build\mss32.dll, build\mod\steam_api.dll) and
  main\*.iwd as HARD LINKS to the Steam files (no copy, no admin rights; the game only reads
  iwds), plus our build\mod\main\zz_cod2online.iwd. Whatever the game writes lands in the
  test folder, never in the Steam folder; the script reports any file that appears in the
  game folder (statelessness check).
  Home folder: $TestRoot\home, passed via COD2ONLINE_HOME (wiped before each run), so the
  owner's real Documents\My Games\CoD2-Online is not touched.

  Every process runs on its own invisible desktop (CreateDesktop + STARTUPINFO.lpDesktop)
  inside a job object: no visible window, no focus stealing, no input; on timeout the job
  (only the processes started here and their children) is terminated. Client runs windowed
  (r_fullscreen 0), mouse off (in_mouse 0), all sound off (snd_enable2D/3D/Stream 0,
  snd_volume 0; the miles\ provider folder is not copied into the test folder).
  COD2ONLINE_HEADLESS=1 makes the DLL log and answer engine message boxes.

  Cases (offline = no Steam client needed):
    selftest   offline. COD2ONLINE_SELFTEST=1: inside DllMain the DLL verifies every patch
               site (incl. the UI feeder detours of the Steam tab), all 364 proxy exports and
               the renderer DLL, logs and exits before any game code runs.
    steamlayer offline. build\steam\steamtest.exe (Steam layer unit/fallback tests).
    launcher   offline. A mod-only (public) pack + the dummy game: Steam-install mode with
               hard links (same volume), the fs_cdpath fallback (cache on another volume),
               mss32.dll -> mss32_orig.dll, no steam_appid.txt, SteamAppId/SteamGameId not
               passed to the game, nothing written into the (fake and real) Steam folder.
    fullexe    offline, only with -FullExe: build\CoD2Online.exe --verify-only into a scratch
               cache that is deleted afterwards (extracts ~3.4 GB).
  Need the Steam client running (Steam DRM of CoD2MP_s.exe; this script never starts Steam):
    client     test layout, main menu: DLL markers, version text, homepath redirect, Steam
               init online, Steam tab menu loaded, screenshot + config in home, nothing
               written to the game folder.
    dedicated  dedicated LAN server (dedicated 1) loading mp_toujane, console_mp.log in home.
    packed     the public launcher layout on the real Steam install (cache + hard links): game
               boots, version text, homepath redirect, Steam tab menu, Steam folder unchanged.
    steamonline steamtest --online: lobby create/list/join own lobby (Spacewar 480).
  Without Steam those are reported SKIPPED (-RequireRuntime turns that into a fail).

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tests\run_background_test.ps1
  powershell -ExecutionPolicy Bypass -File tests\run_background_test.ps1 -FullExe
#>
param(
    [ValidateSet("selftest", "steamlayer", "launcher", "update", "client", "dedicated", "packed", "steamonline", "all")] [string]$Mode = "all",
    [string]$GameDir = "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 2",
    [string]$TestRoot = (Join-Path $env:LOCALAPPDATA "CoD2-Online-test"),
    [int]$TimeoutSec = 90,
    [switch]$FullExe,
    [switch]$UserDesktop,
    [switch]$RequireRuntime
)
$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
$dll = Join-Path $repo "build\mss32.dll"
$modStage = Join-Path $repo "build\mod"
$launcherDir = Join-Path $repo "build\launcher"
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
    [StructLayout(LayoutKind.Sequential)]
    struct JOBOBJECT_BASIC_LIMIT_INFORMATION {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit; public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize; public uint ActiveProcessLimit;
        public UIntPtr Affinity; public uint PriorityClass, SchedulingClass;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct IO_COUNTERS { public ulong a, b, c, d, e, f; }
    [StructLayout(LayoutKind.Sequential)]
    struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION {
        public JOBOBJECT_BASIC_LIMIT_INFORMATION Basic; public IO_COUNTERS Io;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }
    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateDesktopW(string name, IntPtr dev, IntPtr mode, int flags, uint access, IntPtr sa);
    [DllImport("user32.dll", SetLastError = true)] static extern bool CloseDesktop(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string app, System.Text.StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit,
        uint flags, IntPtr env, string cwd, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr h, out uint code);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint ResumeThread(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObjectW(IntPtr sa, string name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr proc);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool TerminateJobObject(IntPtr job, uint code);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(IntPtr job, int cls, ref JOBOBJECT_EXTENDED_LIMIT_INFORMATION info, int len);

    // Runs exe on a fresh invisible desktop inside a kill-on-close job (children included);
    // returns "exit:<code>" or "timeout" (job terminated: only processes started here).
    public static string Run(string exe, string args, string cwd, string desktopName, int timeoutMs, out int pid) {
        pid = 0;
        IntPtr desk = IntPtr.Zero;
        if (desktopName != null) {
            desk = CreateDesktopW(desktopName, IntPtr.Zero, IntPtr.Zero, 0, 0x10000000 /*GENERIC_ALL*/, IntPtr.Zero);
            if (desk == IntPtr.Zero) throw new Exception("CreateDesktop failed: " + Marshal.GetLastWin32Error());
        }
        IntPtr job = CreateJobObjectW(IntPtr.Zero, null);
        try {
            var lim = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
            lim.Basic.LimitFlags = 0x2000; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            SetInformationJobObject(job, 9, ref lim, Marshal.SizeOf(typeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION)));
            STARTUPINFO si = new STARTUPINFO();
            si.cb = Marshal.SizeOf(typeof(STARTUPINFO));
            si.lpDesktop = desktopName;
            si.dwFlags = 1; si.wShowWindow = 7; // STARTF_USESHOWWINDOW, SW_SHOWMINNOACTIVE
            PROCESS_INFORMATION pi;
            var cmd = new System.Text.StringBuilder("\"" + exe + "\" " + args);
            if (!CreateProcessW(exe, cmd, IntPtr.Zero, IntPtr.Zero, false, 0x4 /*CREATE_SUSPENDED*/, IntPtr.Zero, cwd, ref si, out pi))
                throw new Exception("CreateProcess failed: " + Marshal.GetLastWin32Error());
            pid = pi.dwProcessId;
            AssignProcessToJobObject(job, pi.hProcess);
            ResumeThread(pi.hThread);
            try {
                if (WaitForSingleObject(pi.hProcess, (uint)timeoutMs) == 0) {
                    uint code; GetExitCodeProcess(pi.hProcess, out code);
                    return "exit:" + code;
                }
                TerminateJobObject(job, 1);   // only the processes started here
                WaitForSingleObject(pi.hProcess, 10000);
                return "timeout";
            } finally { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        } finally { CloseHandle(job); if (desk != IntPtr.Zero) CloseDesktop(desk); }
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
    if (Test-Path "$modStage\steam_api.dll") { Copy-Item "$modStage\steam_api.dll" $game -Force }
    if (Test-Path "$modStage\main\zz_cod2online.iwd") { Copy-Item "$modStage\main\zz_cod2online.iwd" (Join-Path $game "main") -Force }
    foreach ($iwd in Get-ChildItem (Join-Path $GameDir "main") -Filter *.iwd) {
        $link = Join-Path $game "main\$($iwd.Name)"
        if (-not (Test-Path $link)) { New-Item -ItemType HardLink -Path $link -Target $iwd.FullName | Out-Null }
    }
    return $game
}

function Get-Snapshot($dir) {
    Get-ChildItem $dir -Recurse -File -Force | ForEach-Object { "$($_.FullName)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)|$([int]$_.Attributes)" }
}
function Get-NewFiles($before, $after) {
    @(Compare-Object @($before) @($after) | Where-Object SideIndicator -eq "=>" | ForEach-Object { ($_.InputObject -split "\|")[0] })
}

function Test-SteamRunning {
    $ap = Get-ItemProperty "HKCU:\Software\Valve\Steam\ActiveProcess" -ErrorAction SilentlyContinue
    if (-not $ap -or -not $ap.pid) { return $false }
    $p = Get-Process -Id $ap.pid -ErrorAction SilentlyContinue
    return [bool]($p -and $p.ProcessName -match "^steam$")
}

# Same file (hard link) test via fsutil-free .NET: compare volume serial + file index.
Add-Type -TypeDefinition @"
using System; using System.IO; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class FileId {
    [StructLayout(LayoutKind.Sequential)] struct BHFI { public uint attr; public long c, a, w; public uint vol, sizeHi, sizeLo, links, idxHi, idxLo; }
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetFileInformationByHandle(SafeFileHandle h, out BHFI i);
    public static string Id(string path) {
        using (var f = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) {
            BHFI i; if (!GetFileInformationByHandle(f.SafeFileHandle, out i)) return "";
            return i.vol + ":" + i.idxHi + ":" + i.idxLo;
        }
    }
}
"@

$script:failed = 0
$script:skipped = @()
function Check($ok, $what) {
    if ($ok) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what"; $script:failed++ }
}
function Skip($what) { Write-Host "  SKIP  $what"; $script:skipped += $what }

function Invoke-Hidden($exe, $exeArgs, $cwd, $envVars, [switch]$Game) {
    $desk = if ($Game -and $UserDesktop) { $null } else { "CoD2OnlineTest_$PID" }
    foreach ($k in $envVars.Keys) { Set-Item "Env:$k" $envVars[$k] }
    $procId = 0
    try {
        $result = [HiddenLauncher]::Run($exe, $exeArgs, $cwd, $desk, $TimeoutSec * 1000, [ref]$procId)
    } finally {
        foreach ($k in $envVars.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    }
    Write-Host "  process $procId -> $result"
    return $result
}

# Starts the game hidden with the given env vars; returns @{ Result; Log; Home; New }.
function Invoke-Game($homeName, $gameArgs, $envVars) {
    $game = Prepare-TestGame
    $home_ = Join-Path $TestRoot $homeName
    if (Test-Path $home_) { Remove-Item $home_ -Recurse -Force }
    $before = Get-Snapshot $game
    $envVars["COD2ONLINE_HOME"] = $home_
    $result = Invoke-Hidden (Join-Path $game "CoD2MP_s.exe") $gameArgs $game $envVars -Game
    $log = Join-Path $home_ "cod2online.log"
    $text = if (Test-Path $log) { Get-Content $log -Raw } else { "" }
    return @{ Result = $result; Log = $text; Home = $home_; New = (Get-NewFiles $before (Get-Snapshot $game)) }
}

function Show-Log($text) {
    if ($text) { $text -split "`n" | Where-Object { $_.Trim() } | ForEach-Object { Write-Host "  | $($_.TrimEnd())" } }
}

$common = "+set in_mouse 0 +set snd_enable2D 0 +set snd_enable3D 0 +set snd_enableStream 0 +set snd_volume 0 +set com_introPlayed 1"

function Check-GameLog($r, [switch]$Client) {
    Check ($r.Log -match [regex]::Escape("CoD2Online v$version loaded")) "DLL loaded marker (v$version)"
    Check ($r.Log -match "homepath redirected: fs_homepath = ") "fs_homepath redirected to the home folder"
    Check ($r.Log -match "PunkBuster disabled") "PunkBuster disabled"
    Check ($r.Log -match "patching done, 0 patch\(es\) skipped") "all patches applied"
    Check ($r.Log -match "steam: init online") "Steam layer online (Spacewar 480) after the DRM check"
    if ($Client) {
        Check ($r.Log -match "menu: version display patched") "version shown in main menu (menu item patched)"
        Check ($r.Log -match "menu: Steam browser tab loaded") "Steam tab menu loaded from zz_cod2online.iwd"
    }
}

function Run-Case($name, $gameArgs, [scriptblock]$checks, [switch]$Client) {
    Write-Host "== $name"
    $r = Invoke-Game "home" "$common $gameArgs" @{ COD2ONLINE_HEADLESS = "1" }
    Check-GameLog $r -Client:$Client
    Check ($r.New.Count -eq 0) "nothing written into the game folder$(if ($r.New.Count) { ': ' + ($r.New -join ', ') })"
    & $checks $r
    Show-Log $r.Log
}

# Console tool, output captured (stderr too; PowerShell 5.1 would turn stderr lines into errors).
function Invoke-Native($exe, [string[]]$argv) {
    $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try { $o = & $exe @argv 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $eap }
    return $o
}

function Want($case) { return $Mode -eq "all" -or $Mode -eq $case }

# ---------------------------------------------------------------- selftest (offline)
if (Want "selftest") {
    Write-Host "== self-test (patch sites, proxy exports, renderer DLL)"
    $st = Invoke-Game "home-selftest" "" @{ COD2ONLINE_SELFTEST = "1" }
    Check ($st.Log -match [regex]::Escape("CoD2Online v$version loaded")) "DLL loaded marker (v$version)"
    Check ($st.Log -match "self-test: 364 proxy exports, 0 unresolved") "all 364 Miles exports resolve"
    Check ($st.Log -match "self-test: Direct3DCreate9 import slot ok") "renderer DLL import slot"
    Check (($st.Log -match "self-test: \d+ patch sites checked, 0 failed -> PASS") -and $st.Result -eq "exit:0") "every patch site (incl. Steam tab feeder detours) has the expected bytes"
    Show-Log $st.Log
}

# ---------------------------------------------------------------- Steam layer (offline)
if (Want "steamlayer") {
    Write-Host "== Steam layer (steamtest, offline part)"
    $exe = Join-Path $repo "build\steam\steamtest.exe"
    $out = Invoke-Native $exe @("--dll", "$modStage\steam_api.dll")
    Check ($LASTEXITCODE -eq 0 -and ($out -match "\d+ passed, 0 failed")) "steamtest: $(($out | Select-String 'passed') -join '')"
}

# ---------------------------------------------------------------- launcher layouts (offline)
function New-ModPack($out) {
    Invoke-Native (Join-Path $launcherDir "pack.exe") @("--stub", (Join-Path $launcherDir "launcher.exe"), "--out", $out, "--stage", $modStage, "--mod-version", $version) | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "pack.exe failed" }
}
function New-FakeSteam($dir) {
    if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
    New-Item -ItemType Directory -Force "$dir\main", "$dir\miles" | Out-Null
    Copy-Item (Join-Path $launcherDir "CoD2MP_s.exe") $dir
    [IO.File]::WriteAllText("$dir\mss32.dll", "original miles")
    [IO.File]::WriteAllText("$dir\gfx_d3d_mp_x86_s.dll", "renderer")
    [IO.File]::WriteAllText("$dir\miles\mssmp3.asi", "provider")
    [IO.File]::WriteAllText("$dir\main\iw_00.iwd", "base data")
    [IO.File]::WriteAllText("$dir\main\localized_english_iw00.iwd", "loc data")
    [IO.File]::WriteAllText("$dir\servercache.dat", "state")
}
function Read-Args($cache) {
    $f = Get-ChildItem $cache -Recurse -Filter args.txt -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($f) { Get-Content $f.FullName -Raw } else { "" }
}

if (Want "launcher") {
    Write-Host "== launcher: public (mod-only) pack, Steam-install mode"
    $lt = Join-Path $TestRoot "launcher"
    if (Test-Path $lt) { Remove-Item $lt -Recurse -Force }
    New-Item -ItemType Directory -Force $lt | Out-Null
    $pack = Join-Path $lt "CoD2Online-public.exe"
    New-ModPack $pack
    $fake = Join-Path $lt "fake steam"
    New-FakeSteam $fake
    $fakeBefore = Get-Snapshot $fake

    # (a) cache on the same volume: hard links, no fs_cdpath, Steam AppID env not inherited
    $cache = Join-Path $lt "cache"
    $res = Invoke-Hidden $pack "--no-ui --no-update --cache-dir `"$cache`" --game-dir `"$fake`" +set test 1" $lt @{ SteamAppId = "480"; SteamGameId = "480" }
    $args_ = Read-Args $cache
    $root = (Get-ChildItem $cache -Directory | Select-Object -First 1).FullName
    Check ($res -eq "exit:7") "game (dummy) started from the cache dir, exit code passed through"
    Check ($args_ -match "\+set test 1") "user args passed through"
    Check ($args_ -notmatch "fs_cdpath|fs_basepath") "same volume: no fs_cdpath/fs_basepath override"
    Check ($args_ -match "env SteamAppId=<unset>" -and $args_ -match "env SteamGameId=<unset>") "SteamAppId/SteamGameId=480 not passed to the game (DRM 2630)"
    Check ((Get-Content "$root\mss32_orig.dll" -Raw) -eq "original miles") "Steam mss32.dll copied as mss32_orig.dll"
    Check ((Get-FileHash "$root\mss32.dll").Hash -eq (Get-FileHash "$modStage\mss32.dll").Hash) "our proxy mss32.dll not overwritten"
    Check ((Test-Path "$root\steam_api.dll") -and (Test-Path "$root\main\zz_cod2online.iwd")) "steam_api.dll + zz_cod2online.iwd in place"
    Check ([FileId]::Id("$root\main\iw_00.iwd") -eq [FileId]::Id("$fake\main\iw_00.iwd")) "iwds hard-linked (same file id)"
    Check (Test-Path "$root\miles\mssmp3.asi") "miles\ copied"
    Check (-not (Test-Path "$root\servercache.dat") -and -not (Test-Path "$root\steam_appid.txt")) "no state files / steam_appid.txt next to the exe"
    $diff = Get-NewFiles $fakeBefore (Get-Snapshot $fake)
    Check ($diff.Count -eq 0) "fake Steam folder unchanged$(if ($diff.Count) { ': ' + ($diff -join ', ') })"

    # (b) cache on another volume (repo build folder on the share): fs_cdpath fallback
    $xcache = Join-Path $repo "build\test-xvol-cache"
    if ((Split-Path -Qualifier $xcache) -ne (Split-Path -Qualifier $lt)) {
        if (Test-Path $xcache) { Remove-Item $xcache -Recurse -Force }
        $res = Invoke-Hidden $pack "--no-ui --no-update --cache-dir `"$xcache`" --game-dir `"$fake`"" $lt @{}
        $args_ = Read-Args $xcache
        $xroot = (Get-ChildItem $xcache -Directory | Select-Object -First 1).FullName
        Check ($res -eq "exit:7" -and $args_ -match ([regex]::Escape("+set fs_cdpath `"$fake`""))) "other volume: +set fs_cdpath <steam> fallback"
        Check (-not (Test-Path "$xroot\main\iw_00.iwd") -and (Test-Path "$xroot\main\zz_cod2online.iwd")) "other volume: stock iwds read from fs_cdpath, our iwd from the cache"
        Remove-Item $xcache -Recurse -Force
    } else { Skip "launcher cross-volume fallback (no second volume)" }

    # (c) the real Steam install, --verify-only (no game start): links + Steam folder untouched
    if (Test-Path (Join-Path $GameDir "CoD2MP_s.exe")) {
        $steamBefore = Get-Snapshot $GameDir
        $rcache = Join-Path $lt "realcache"
        $res = Invoke-Hidden $pack "--verify-only --no-update --cache-dir `"$rcache`" --game-dir `"$GameDir`"" $lt @{}
        $rroot = (Get-ChildItem $rcache -Directory | Select-Object -First 1).FullName
        $iwds = Get-ChildItem (Join-Path $GameDir "main") -Filter *.iwd
        $linked = @($iwds | Where-Object { [FileId]::Id($_.FullName) -eq [FileId]::Id("$rroot\main\$($_.Name)") })
        Check ($res -eq "exit:0") "real Steam install: --verify-only OK"
        Check ($linked.Count -eq $iwds.Count) "real Steam install: $($linked.Count)/$($iwds.Count) iwds hard-linked"
        Check ((Get-FileHash "$rroot\mss32_orig.dll").Hash -eq (Get-FileHash (Join-Path $GameDir "mss32.dll")).Hash) "real Steam install: mss32_orig.dll = Steam mss32.dll"
        Remove-Item $rcache -Recurse -Force
        $diff = Get-NewFiles $steamBefore (Get-Snapshot $GameDir)
        Check ($diff.Count -eq 0) "Steam folder unchanged (also after deleting the cache)$(if ($diff.Count) { ': ' + ($diff -join ', ') })"
    } else { Skip "launcher on the real Steam install (not found)" }
}

# ---------------------------------------------------------------- mod auto-update (offline, fake release feed on 127.0.0.1)
if (Want "update") {
    Write-Host "== update: mod auto-update against a fake local release feed"
    $ut = Join-Path $TestRoot "update"
    if (Test-Path $ut) { Remove-Item $ut -Recurse -Force }
    New-Item -ItemType Directory -Force $ut | Out-Null
    $mk = Join-Path $repo "tools\release\make-modpkg.ps1"
    function New-FakeMod($dir, $tag) {
        New-Item -ItemType Directory -Force "$dir\main" | Out-Null
        [IO.File]::WriteAllText("$dir\mss32.dll", "proxy dll $tag")
        [IO.File]::WriteAllText("$dir\main\zz_cod2online.iwd", "iwd $tag")
    }
    # payload mod = 0.1.0 (small fake stage; real launcher stub, dummy game, fake Steam folder)
    $stage0 = Join-Path $ut "stage0"; New-FakeMod $stage0 "0.1.0"; [IO.File]::WriteAllText("$stage0\steam_api.dll", "steam api")
    $upack = Join-Path $ut "CoD2Online-public.exe"
    Invoke-Native (Join-Path $launcherDir "pack.exe") @("--stub", (Join-Path $launcherDir "launcher.exe"), "--out", $upack, "--stage", $stage0, "--mod-version", "0.1.0") | Out-Null
    $ufake = Join-Path $ut "fake steam"; New-FakeSteam $ufake
    $fakeBefore = Get-Snapshot $ufake
    $feed = Join-Path $ut "feed"; New-Item -ItemType Directory -Force $feed | Out-Null
    # a scenario = feed\<name>\api.json + files\ (manifest.json + package built by make-modpkg)
    function New-Scenario($name, $ver, $tag, [scriptblock]$tamper) {
        $d = Join-Path $feed $name; New-Item -ItemType Directory -Force "$d\files" | Out-Null
        $m = Join-Path $ut "m-$name"; New-FakeMod $m $tag
        & powershell -NoProfile -ExecutionPolicy Bypass -File $mk -Version $ver -ModDir $m -Out "$d\files" -NoVersionCheck | Out-Null
        if ($tamper) { & $tamper "$d\files" }
        $pkg = (Get-ChildItem "$d\files" -Filter *.pkg).Name
        $api = @{ tag_name = "v$ver"; assets = @(
            @{ name = "manifest.json"; browser_download_url = "@BASE@/files/manifest.json" },
            @{ name = $pkg; browser_download_url = "@BASE@/files/$pkg" }) } | ConvertTo-Json -Depth 5
        [IO.File]::WriteAllText("$d\api.json", $api)
    }
    function Edit-Bytes($file, $offsetFromEnd) { $b = [IO.File]::ReadAllBytes($file); $b[$b.Length - $offsetFromEnd] = $b[$b.Length - $offsetFromEnd] -bxor 0xFF; [IO.File]::WriteAllBytes($file, $b) }
    New-Scenario "v020" "0.2.0" "0.2.0"
    New-Scenario "v010" "0.1.0" "0.1.0-same"
    New-Scenario "v030" "0.3.0" "0.3.0"
    New-Scenario "v040" "0.4.0" "0.4.0"
    New-Scenario "v050" "0.5.0" "0.5.0"
    New-Scenario "badfile" "0.9.0" "0.9.0" { param($d)   # a file inside the package differs from the manifest, but the package hash itself is made consistent
        $p = (Get-ChildItem $d -Filter *.pkg).FullName; Edit-Bytes $p 3
        $h = (Get-FileHash $p -Algorithm SHA256).Hash.ToLower(); $mf = "$d\manifest.json"
        [IO.File]::WriteAllText($mf, [regex]::Replace((Get-Content $mf -Raw), '"package_sha256":\s*"[0-9a-f]{64}"', "`"package_sha256`": `"$h`"")) }
    New-Scenario "badpkg" "0.9.1" "0.9.1" { param($d) $f = "$d\manifest.json"; $t = Get-Content $f -Raw; $m = [regex]::Match($t, '"package_sha256":\s*"([0-9a-f]{2})'); [IO.File]::WriteAllText($f, $t.Replace($m.Value, $m.Value.Substring(0, $m.Value.Length - 2) + $(if ($m.Groups[1].Value -eq "00") { "11" } else { "00" }))) }   # package hash wrong
    New-Scenario "badpath" "0.9.2" "0.9.2" { param($d) $f = "$d\manifest.json"; [IO.File]::WriteAllText($f, (Get-Content $f -Raw).Replace('"mss32.dll"', '"steam_api.dll"')) }  # path outside the whitelist

    $port = Get-Random -Minimum 20000 -Maximum 40000
    $srv = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $repo "tests\update_feed_server.ps1"), "-Root", $feed, "-Port", $port)
    try {
        for ($i = 0; $i -lt 50 -and -not (Test-Path "$feed\ready"); $i++) { Start-Sleep -Milliseconds 200 }
        Check (Test-Path "$feed\ready") "fake feed server listening on 127.0.0.1:$port"
        $cache = Join-Path $ut "work\cache"; $modRoot = Join-Path $ut "work\mod"
        function Start-Launcher($scenario, $extra = "") {
            $envv = @{}; if ($scenario) { $envv["COD2O_TEST_UPDATE_URL"] = "http://127.0.0.1:$port/$scenario/api" }
            $sw = [Diagnostics.Stopwatch]::StartNew()
            $r = Invoke-Hidden $upack "--no-ui --cache-dir `"$cache`" --game-dir `"$ufake`" $extra" $ut $envv
            $script:lastMs = $sw.ElapsedMilliseconds
            $root = (Get-ChildItem $cache -Directory | Select-Object -First 1).FullName
            return @{ Res = $r; Root = $root; Dll = (Get-Content "$root\mss32.dll" -Raw); Iwd = (Get-Content "$root\main\zz_cod2online.iwd" -Raw) }
        }
        function Mod-Dirs { @(Get-ChildItem $modRoot -Directory -Force -ErrorAction SilentlyContinue | ForEach-Object Name) }
        function Pkg-Requests($name) { @((Get-Content "$feed\requests.log" -ErrorAction SilentlyContinue) | Where-Object { $_ -like "*/files/*$name*.pkg" }).Count }

        # (1) offline: feed unreachable (closed port) and name that does not resolve -> game starts with the payload's mod
        $closed = Get-Random -Minimum 41000 -Maximum 42000
        $envv = @{ COD2O_TEST_UPDATE_URL = "http://127.0.0.1:$closed/x/api" }
        $r = Invoke-Hidden $upack "--no-ui --cache-dir `"$cache`" --game-dir `"$ufake`"" $ut $envv
        $root = (Get-ChildItem $cache -Directory | Select-Object -First 1).FullName
        Check ($r -eq "exit:7") "offline (connection refused): game still starts"
        Check ((Get-Content "$root\mss32.dll" -Raw) -eq "proxy dll 0.1.0" -and -not (Test-Path $modRoot)) "offline: payload mod in use, no update dir"
        $r = Invoke-Hidden $upack "--no-ui --cache-dir `"$cache`" --game-dir `"$ufake`"" $ut @{ COD2O_TEST_UPDATE_URL = "https://cod2o-no-such-host.invalid/api" }
        Check ($r -eq "exit:7") "offline (name does not resolve): game still starts"

        # (2) newer version -> installed + overlaid
        $s = Start-Launcher "v020"
        Check ($s.Res -eq "exit:7") "newer release: game starts"
        Check ($s.Dll -eq "proxy dll 0.2.0" -and $s.Iwd -eq "iwd 0.2.0") "newer release: 0.2.0 files overlaid onto the run dir"
        Check ((Mod-Dirs) -join "," -eq "0.2.0" -and (Test-Path "$modRoot\0.2.0\.manifest.json")) "newer release: installed to mod\0.2.0 (no .stage leftovers)"
        Check (-not (Test-Path "$modRoot\0.2.0\steam_api.dll")) "update dir holds no steam_api.dll"

        # (3) same version / older feed -> nothing downloaded, overlay stays (and the cache is not re-extracted)
        $n = Pkg-Requests "0.2.0"
        $s = Start-Launcher "v020"
        Check ($s.Dll -eq "proxy dll 0.2.0" -and (Pkg-Requests "0.2.0") -eq $n) "same version: no package download, 0.2.0 still active"
        $s = Start-Launcher "v010"
        Check ($s.Dll -eq "proxy dll 0.2.0" -and (Pkg-Requests "0.1.0") -eq 0) "older release on the feed: ignored"

        # (4) rejected updates: bad file hash, bad package hash, path outside the whitelist
        foreach ($b in @(@("badfile", "0.9.0", "file in package differs from manifest"), @("badpkg", "0.9.1", "package hash wrong"), @("badpath", "0.9.2", "steam_api.dll in the manifest"))) {
            $s = Start-Launcher $b[0]
            Check ($s.Res -eq "exit:7" -and $s.Dll -eq "proxy dll 0.2.0" -and (Mod-Dirs) -join "," -eq "0.2.0") "rejected ($($b[2])): game starts, 0.2.0 stays, nothing installed"
        }

        # (5) --no-update ignores a newer feed
        $s = Start-Launcher "v030" "--no-update"
        Check ($s.Dll -eq "proxy dll 0.2.0" -and (Mod-Dirs) -join "," -eq "0.2.0") "--no-update: newer feed ignored"

        # (6) install 0.3.0, 0.4.0, 0.5.0: previous version kept, older cleaned
        $s = Start-Launcher "v030"; Check ($s.Dll -eq "proxy dll 0.3.0") "0.3.0 installed"
        $s = Start-Launcher "v040"; Check ($s.Dll -eq "proxy dll 0.4.0") "0.4.0 installed"
        Check ((Mod-Dirs) -join "," -eq "0.3.0,0.4.0") "0.2.0 cleaned, previous (0.3.0) kept for rollback: $((Mod-Dirs) -join ',')"

        # (7) rollback: current update damaged on disk -> previous one is used (still offline-safe, --no-update)
        Edit-Bytes "$modRoot\0.4.0\mss32.dll" 1
        $s = Start-Launcher "" "--no-update"
        Check ($s.Res -eq "exit:7" -and $s.Dll -eq "proxy dll 0.3.0") "damaged 0.4.0: falls back to 0.3.0"
        $s = Start-Launcher "v050"
        Check ($s.Dll -eq "proxy dll 0.5.0" -and (Mod-Dirs) -join "," -eq "0.3.0,0.5.0") "damaged 0.4.0 removed on the next online start, 0.5.0 installed: $((Mod-Dirs) -join ',')"

        # (8) deleting the update dirs returns to the payload's mod (the cache restores its files)
        Remove-Item $modRoot -Recurse -Force
        $s = Start-Launcher "" "--no-update"
        Check ($s.Dll -eq "proxy dll 0.1.0" -and $s.Iwd -eq "iwd 0.1.0") "no update dirs: payload's own mod files restored"
        Check (-not (Test-Path "$ut\work\mod")) "no-update start created no mod dir"
        Check (@(Get-NewFiles $fakeBefore (Get-Snapshot $ufake)).Count -eq 0) "fake Steam folder unchanged"
    } finally {
        Set-Content "$feed\stop" "x"
        if (-not $srv.WaitForExit(5000)) { Stop-Process -Id $srv.Id -Force }
    }
    Remove-Item $ut -Recurse -Force -ErrorAction SilentlyContinue
}

# ---------------------------------------------------------------- full exe verify (offline, opt-in)
if ($FullExe) {
    Write-Host "== full exe: CoD2Online.exe --verify-only into a scratch cache"
    $full = Join-Path $repo "build\CoD2Online.exe"
    $fcache = Join-Path $TestRoot "fullcache"
    if (Test-Path $fcache) { Remove-Item $fcache -Recurse -Force }
    $old = $TimeoutSec; $TimeoutSec = 1800
    $res = Invoke-Hidden $full "--verify-only --cache-dir `"$fcache`"" $TestRoot @{}
    $TimeoutSec = $old
    $froot = (Get-ChildItem $fcache -Directory | Select-Object -First 1).FullName
    Check ($res -eq "exit:0") "full exe: every file extracted and hash-verified"
    Check ((Get-FileHash "$froot\mss32_orig.dll").Hash -eq (Get-FileHash (Join-Path $GameDir "mss32.dll")).Hash) "full exe: mss32_orig.dll = Steam mss32.dll"
    Check ((Get-FileHash "$froot\mss32.dll").Hash -eq (Get-FileHash "$modStage\mss32.dll").Hash) "full exe: mss32.dll = our proxy"
    Check ((Test-Path "$froot\steam_api.dll") -and (Test-Path "$froot\main\zz_cod2online.iwd")) "full exe: steam_api.dll + zz_cod2online.iwd"
    $bad = @(Get-ChildItem $froot -Recurse -Force | Where-Object { $_.Name -in "players", "mods", "steam_appid.txt", "servercache.dat" })
    Check ($bad.Count -eq 0) "full exe: no profiles/mods/state files$(if ($bad.Count) { ': ' + ($bad.FullName -join ', ') })"
    Remove-Item $fcache -Recurse -Force
}

# ---------------------------------------------------------------- runtime cases (need Steam)
$runtime = @("client", "dedicated", "packed", "steamonline") | Where-Object { Want $_ }
if ($runtime -and -not (Test-SteamRunning)) {
    $runtimeWhy = "Steam client not running; the Steam DRM stops the game with 'Failed to find Steam'. Start Steam, then re-run"
} elseif (-not $UserDesktop) {
    # Observed 2026-12-10 with Steam running and logged in: on an invisible desktop the Steam DRM
    # of CoD2MP_s.exe still shows "Failed to find Steam" (it does not see the Steam client from
    # another desktop). In-game runs need the user's desktop: -UserDesktop (owner's decision;
    # the window is windowed, minimized/no-activate, silent, mouse off, but it is on screen).
    $runtimeWhy = "game cases need -UserDesktop: the Steam DRM does not find Steam from an invisible desktop"
    $steamOnly = @($runtime | Where-Object { $_ -eq "steamonline" })
    foreach ($c in @($runtime | Where-Object { $_ -ne "steamonline" })) { Skip "$c ($runtimeWhy)" }
    $runtime = $steamOnly
    $runtimeWhy = $null
}
if ($runtimeWhy) {
    foreach ($c in $runtime) { Skip "$c ($runtimeWhy)" }
    if ($RequireRuntime) { $script:failed++ }
    $runtime = @()
}

if ($runtime -contains "client") {
    # "wait N" delays the following startup commands by N frames: menu first, then a
    # screenshot, then a clean quit (which writes config_mp.cfg).
    Run-Case "client (main menu, hidden desktop)" "+set r_fullscreen 0 +set r_mode 640x480 +wait 600 +screenshotJpeg +wait 100 +steam_status +quit" -Client {
        param($r)
        Check ($r.Log -match "game window created: 640x480 windowed") "windowed renderer started"
        Check ($r.Result -like "exit:*") "game quit by itself (no hang)"
        Check ($r.Log -match "steam: shutting down") "Steam shut down on quit"
        $cfg = Get-ChildItem $r.Home -Recurse -Filter config_mp.cfg -ErrorAction SilentlyContinue
        Check ($cfg) "config_mp.cfg written to the home folder"
        $shot = Get-ChildItem $r.Home -Recurse -Include *.jpg, *.tga -ErrorAction SilentlyContinue
        Check ($shot) "screenshot written to the home folder$(if ($shot) { ': ' + $shot[0].FullName })"
    }
}
if ($runtime -contains "dedicated") {
    Run-Case "dedicated LAN server" "+set dedicated 1 +set sv_maxclients 4 +set logfile 1 +set steam_host 0 +map mp_toujane +wait 200 +cod2o_info +wait 100 +quit" {
        param($r)
        Check ($r.Log -match "Com_Init done \(dedicated server\)") "dedicated server initialised"
        $console = Get-ChildItem $r.Home -Recurse -Filter console_mp.log -ErrorAction SilentlyContinue
        Check ($console) "console_mp.log written to the home folder"
        if ($console) { Check ((Get-Content $console[0].FullName -Raw) -match "CoD2 Online v$version") "cod2o_info output in console_mp.log" }
    }
}
if ($runtime -contains "packed") {
    Write-Host "== packed layout (public launcher, Steam-install mode, real Steam install)"
    $pt = Join-Path $TestRoot "packed"
    New-Item -ItemType Directory -Force $pt | Out-Null
    $pack = Join-Path $pt "CoD2Online-public.exe"
    New-ModPack $pack
    $home_ = Join-Path $TestRoot "home-packed"
    if (Test-Path $home_) { Remove-Item $home_ -Recurse -Force }
    $steamBefore = Get-Snapshot $GameDir
    $pcache = Join-Path $pt "cache"
    $res = Invoke-Hidden $pack "--no-ui --cache-dir `"$pcache`" --game-dir `"$GameDir`" $common +set r_fullscreen 0 +set r_mode 640x480 +wait 600 +quit" $pt @{ COD2ONLINE_HOME = $home_; COD2ONLINE_HEADLESS = "1" } -Game
    $r = @{ Result = $res; Log = $(if (Test-Path "$home_\cod2online.log") { Get-Content "$home_\cod2online.log" -Raw } else { "" }) }
    Check-GameLog $r -Client
    Check ($r.Log -match [regex]::Escape("game folder: $pcache")) "game runs from the launcher cache dir"
    Check ($res -like "exit:*") "game quit by itself (no hang)"
    $diff = Get-NewFiles $steamBefore (Get-Snapshot $GameDir)
    Check ($diff.Count -eq 0) "nothing written into the Steam folder$(if ($diff.Count) { ': ' + ($diff -join ', ') })"
    Show-Log $r.Log
    Remove-Item $pcache -Recurse -Force
}
if ($runtime -contains "steamonline") {
    Write-Host "== Steam layer online (steamtest --online: create/list/join own lobby, Spacewar 480)"
    $out = Invoke-Native (Join-Path $repo "build\steam\steamtest.exe") @("--dll", "$modStage\steam_api.dll", "--online")
    $out | ForEach-Object { Write-Host "  | $_" }
    Check ($LASTEXITCODE -eq 0 -and ($out -match "\d+ passed, 0 failed") -and -not ($out -match "ONLINE PATH UNVERIFIED")) "steamtest --online"
}

if ($script:skipped.Count) {
    Write-Host "SKIPPED:"
    $script:skipped | ForEach-Object { Write-Host "  - $_" }
}
if ($script:failed) { Write-Host "RESULT: $script:failed check(s) failed"; exit 1 }
Write-Host "RESULT: all checks passed$(if ($script:skipped.Count) { " ($($script:skipped.Count) skipped)" })"
