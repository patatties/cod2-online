<#
.SYNOPSIS
  Builds the public "mod package" + manifest for a GitHub release, from build\mod\ (run build.bat first).
  Output (build\release\): cod2online-mod-<version>.pkg, manifest.json, CoD2Online-Prelauncher.exe, CoD2Online-Launcher.exe -> the release assets.
  Only our own files go in: mss32.dll (proxy) and patches\*.patch (menu patches; the launcher applies them to the
  user's own stock menus). Never steam_api.dll, never an iwd or any other Activision(-derived) file.
.PARAMETER Version
  Defaults to the VERSION file.
.PARAMETER Out
  Output folder, default build\release.
.NOTES
  Package format ("C2MODPK1", read by launcher\update.h): magic(8) u32 count { u16 pathLen, path (/), u64 size, data }... (little endian).
  Manifest: { format:1, name, version, package, package_size, package_sha256, files:[{path,size,sha256}] }.
#>
param(
    [string]$Version,
    [string]$Out,
    [string]$ModDir,          # tests: alternate stage instead of build\mod
    [switch]$NoVersionCheck,  # tests: skip the "DLL contains this version" check
    [string]$Prelauncher,     # default build\launcher\CoD2Online-Prelauncher.exe
    [switch]$NoPrelauncher,   # tests / mod-only: no prelauncher asset
    [string]$Launcher,        # default build\launcher\launcher.exe (the bare stub, no payload)
    [switch]$NoLauncher,      # tests / mod-only: no launcher asset
    [switch]$Unsigned,        # tests: do not sign (never for a release)
    [string]$SignTool = "C:\DEV\GamesDev\twofly\tools\sign.ps1"
)
$ErrorActionPreference = "Stop"
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not $Version) { $Version = (Get-Content (Join-Path $repo "VERSION") -Raw).Trim() }
if ($Version -notmatch '^\d+(\.\d+){1,3}$') { throw "bad version '$Version' (expected e.g. 0.2.0)" }
if (-not $Out) { $Out = Join-Path $repo "build\release" }
$mod = if ($ModDir) { (Resolve-Path $ModDir).Path } else { Join-Path $repo "build\mod" }

# whitelist: exactly what launcher\update.h accepts
$rel = @("mss32.dll") + @(Get-ChildItem (Join-Path $mod "patches") -Filter "*.patch" -File -ErrorAction SilentlyContinue | Sort-Object Name | ForEach-Object { "patches/$($_.Name)" })
foreach ($r in $rel) { if (-not (Test-Path (Join-Path $mod ($r -replace '/', '\')))) { throw "$r missing in build\mod - run build.bat first" } }
if ($rel.Count -lt 2) { throw "no patches\*.patch in build\mod" }

# sanity: the DLL must be the build of this version (its version string is embedded)
$dllBytes = [IO.File]::ReadAllBytes((Join-Path $mod "mss32.dll"))
$needle = [Text.Encoding]::ASCII.GetBytes($Version)
$found = $false
for ($i = 0; $i -le $dllBytes.Length - $needle.Length -and -not $found; $i++) {
    if ($dllBytes[$i] -ne $needle[0]) { continue }
    $m = $true; for ($k = 1; $k -lt $needle.Length; $k++) { if ($dllBytes[$i + $k] -ne $needle[$k]) { $m = $false; break } }
    if ($m) { $found = $true }
}
if (-not $found -and -not $NoVersionCheck) { throw "build\mod\mss32.dll does not contain version $Version - rebuild (build.bat) after bumping VERSION" }

# Our own programs are signed right after the build, before anything is packed or hashed: every byte written to them later
# breaks the signature. The full repack (tools\pack\make-full.bat) takes the same signed files, so run this first.
if (-not $Prelauncher) { $Prelauncher = Join-Path $repo "build\launcher\CoD2Online-Prelauncher.exe" }
if (-not $Launcher) { $Launcher = Join-Path $repo "build\launcher\launcher.exe" }
if (-not $Unsigned) {
    $own = @((Join-Path $mod "mss32.dll")) + $(if (-not $NoPrelauncher) { $Prelauncher }) + $(if (-not $NoLauncher) { $Launcher })
    $todo = @($own | Where-Object { (Get-AuthenticodeSignature -LiteralPath $_).Status -ne "Valid" })
    if ($todo) { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $SignTool @todo; if ($LASTEXITCODE) { throw "signing failed or is not set up (exit $LASTEXITCODE): no release without signatures" } }
    foreach ($f in $own) { if ((Get-AuthenticodeSignature -LiteralPath $f).Status -ne "Valid") { throw "$f has no valid signature: no release" } }
} elseif ($Out -eq (Join-Path $repo "build\release")) { throw "-Unsigned is for tests: give another -Out" }

New-Item -ItemType Directory -Force $Out | Out-Null
$pkgName = "cod2online-mod-$Version.pkg"
$pkgPath = Join-Path $Out $pkgName
$sha = [Security.Cryptography.SHA256]::Create()
function Hex($b) { -join ($b | ForEach-Object { $_.ToString("x2") }) }

$ms = New-Object IO.MemoryStream
$bw = New-Object IO.BinaryWriter($ms)
$bw.Write([Text.Encoding]::ASCII.GetBytes("C2MODPK1"))
$bw.Write([uint32]$rel.Count)
$files = @()
foreach ($r in $rel) {
    $bytes = [IO.File]::ReadAllBytes((Join-Path $mod ($r -replace '/', '\')))
    $pb = [Text.Encoding]::ASCII.GetBytes($r)
    $bw.Write([uint16]$pb.Length); $bw.Write($pb); $bw.Write([uint64]$bytes.Length); $bw.Write($bytes)
    $files += [ordered]@{ path = $r; size = $bytes.Length; sha256 = (Hex $sha.ComputeHash($bytes)) }
}
$bw.Flush()
$pkgBytes = $ms.ToArray()
[IO.File]::WriteAllBytes($pkgPath, $pkgBytes)

$manifest = [ordered]@{
    format = 1; name = "cod2online-mod"; version = $Version
    package = $pkgName; package_size = $pkgBytes.Length; package_sha256 = (Hex $sha.ComputeHash($pkgBytes))
    files = @($files)
}
# Prelauncher (self-updating, launcher\prelauncher): third release asset + its own entry. Old launchers ignore the key.
# It is our own exe (no Activision code); its version comes from its version resource.
if ((Test-Path $Prelauncher) -and -not $NoPrelauncher) {
    $pb = [IO.File]::ReadAllBytes($Prelauncher)
    $fv = [Diagnostics.FileVersionInfo]::GetVersionInfo((Resolve-Path $Prelauncher).Path)
    $pv = "$($fv.FileMajorPart).$($fv.FileMinorPart).$($fv.FileBuildPart)"
    Copy-Item $Prelauncher (Join-Path $Out "CoD2Online-Prelauncher.exe") -Force
    $manifest["prelauncher"] = [ordered]@{ file = "CoD2Online-Prelauncher.exe"; version = $pv; size = $pb.Length; sha256 = (Hex $sha.ComputeHash($pb)) }
    Write-Host "  prelauncher $pv ($($pb.Length) bytes) -> CoD2Online-Prelauncher.exe (third release asset)"
} elseif (-not $NoPrelauncher) { throw "$Prelauncher missing - run build.bat first (or pass -NoPrelauncher)" }
# Launcher stub (launcher\selfupdate.h): fourth release asset CoD2Online-Launcher.exe + "launcher" entry. Existing
# CoD2Online.exe files replace themselves with it (the payload is in the .dat). Our own exe, no payload, no Activision code.
if ((Test-Path $Launcher) -and -not $NoLauncher) {
    $lb = [IO.File]::ReadAllBytes($Launcher)
    $tail = [Text.Encoding]::ASCII.GetString($lb, $lb.Length - 8, 8)
    if ($tail -eq "COD2ONLP") { throw "$Launcher carries a payload - use the bare stub build\launcher\launcher.exe" }
    $fv = [Diagnostics.FileVersionInfo]::GetVersionInfo((Resolve-Path $Launcher).Path)
    $lv = "$($fv.FileMajorPart).$($fv.FileMinorPart).$($fv.FileBuildPart)"
    Copy-Item $Launcher (Join-Path $Out "CoD2Online-Launcher.exe") -Force
    $manifest["launcher"] = [ordered]@{ file = "CoD2Online-Launcher.exe"; version = $lv; size = $lb.Length; sha256 = (Hex $sha.ComputeHash($lb)) }
    Write-Host "  launcher $lv ($($lb.Length) bytes) -> CoD2Online-Launcher.exe (fourth release asset)"
} elseif (-not $NoLauncher) { throw "$Launcher missing - run launcher\build.bat first (or pass -NoLauncher)" }
$json = $manifest | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText((Join-Path $Out "manifest.json"), $json, (New-Object Text.UTF8Encoding($false)))
Write-Host "mod package $Version -> $Out"
Write-Host "  $pkgName ($($pkgBytes.Length) bytes), manifest.json, files: $($rel -join ', ')"
