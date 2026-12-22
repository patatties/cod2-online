# Checks the GamesMac package of CoD2 Online: mac\GamesMac\CoD2 Online\ (twofly.json + README.txt).
# TwoFly for Mac reads twofly.json with the same rules (twofly: src\gamesmac.cpp Parse, macos\gamesmac.sh); this test fails
# on anything TwoFly would refuse, and on what would break the package itself (game files in it, a wrong game path,
# settings the CoD2 launcher ignores).
#   powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1            offline checks
#   powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1 -Online    also: the runtime URL answers with that size
#   powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1 -Download  also: download it and check the SHA-256
param([switch]$Online, [switch]$Download, [string]$Package = "")
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Package) { $Package = Join-Path $root 'mac\GamesMac\CoD2 Online' }
$script:fails = 0
function Pass($what) { Write-Host "PASS  $what" }
function Fail($what) { Write-Host "FAIL  $what"; $script:fails++ }
function Check($what, [bool]$ok) { if ($ok) { Pass $what } else { Fail $what } }

$file = Join-Path $Package 'twofly.json'
$bytes = [IO.File]::ReadAllBytes($file)
Check 'twofly.json: UTF-8 without BOM, ASCII only' (-not ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF) -and -not ($bytes | Where-Object { $_ -gt 0x7E -or ($_ -lt 0x20 -and $_ -ne 10 -and $_ -ne 13 -and $_ -ne 9) }))
Check 'twofly.json: at most 64 KB' ($bytes.Length -le 65536)
$text = [Text.Encoding]::UTF8.GetString($bytes)
$j = $text | ConvertFrom-Json

# Keys: only those TwoFly reads (a typo would silently do nothing)
$known = @('schema', 'type', 'id', 'title', 'version', 'runtime', 'exe', 'args', 'env', 'settings', 'update')
$extra = @($j.PSObject.Properties.Name | Where-Object { $known -notcontains $_ })
Check "keys: only $($known -join ', ') (extra: $($extra -join ', '))" ($extra.Count -eq 0)
Check 'schema 1' ($j.schema -eq 1)
Check 'type "mac"' ($j.type -ceq 'mac')
$modId = (Get-Content (Join-Path $root 'twofly.json') -Raw | ConvertFrom-Json).id
Check "id = the id of the mod's twofly.json ($modId)" ($j.id -ceq $modId)
Check 'title: 1 to 80 characters' ($j.title -is [string] -and $j.title.Length -ge 1 -and $j.title.Length -le 80)
Check 'version: x.y.z' ($j.version -match '^\d{1,5}\.\d{1,5}\.\d{1,5}$')

# Runtime: Mach9's own release archive, pinned by tag, size and SHA-256
$r = $j.runtime
$rkeys = @('name', 'tag', 'url', 'sha256', 'size', 'min_macos', 'arch', 'wine')
$rextra = @($r.PSObject.Properties.Name | Where-Object { $rkeys -notcontains $_ })
Check "runtime keys: only $($rkeys -join ', ')" ($rextra.Count -eq 0)
Check 'runtime.name mach9 (the runtime TwoFly knows)' ($r.name -ceq 'mach9')
Check 'runtime.tag: letters, digits, - _ .' ($r.tag -match '^[A-Za-z0-9._-]{1,64}$')
$head = "https://github.com/athei/mach9/releases/download/$($r.tag)/"
Check "runtime.url = $head<asset>.tar.xz" ($r.url.StartsWith($head, [StringComparison]::Ordinal) -and $r.url.Substring($head.Length) -match '^[A-Za-z0-9._-]{1,200}\.tar\.xz$')
Check 'runtime.url: the arm64 macOS Wine archive of that tag' ($r.url.Substring($head.Length) -ceq "wine-$($r.tag)-macos-arm64.tar.xz")
Check 'runtime.sha256: 64 lowercase hex digits' ($r.sha256 -cmatch '^[0-9a-f]{64}$')
Check 'runtime.size: whole bytes' (($r.size -is [int] -or $r.size -is [long]) -and $r.size -gt 0 -and $r.size -lt 4000000000)
Check 'runtime.min_macos: a macOS version, 27 or newer (Mach9 needs it)' ($r.min_macos -match '^\d{1,3}(\.\d{1,3}){0,2}$' -and [int]($r.min_macos.Split('.')[0]) -ge 27)
Check 'runtime.arch arm64' ($r.arch -ceq 'arm64')
Check 'runtime.wine: a relative path in the archive' ($r.wine -cmatch '^[A-Za-z0-9._-]+(/[A-Za-z0-9._-]+)*$' -and $r.wine -notmatch '(^|/)\.\.(/|$)')

# The game: the Windows repack next to GamesMac, by a relative path (never a copy of it)
$fakeRoot = Join-Path ([IO.Path]::GetTempPath()) 'macpkg-root'
$pkgDir = Join-Path $fakeRoot 'GamesMac\CoD2 Online'
$resolved = [IO.Path]::GetFullPath((Join-Path $pkgDir ($j.exe -replace '/', '\')))
Check "exe: relative ($($j.exe))" ($j.exe -is [string] -and $j.exe -notmatch '^[\\/]' -and $j.exe -notmatch ':')
Check 'exe: resolves to Games\CoD2 Online\CoD2Online.exe next to GamesMac' ($resolved -eq (Join-Path $fakeRoot 'Games\CoD2 Online\CoD2Online.exe'))
Check "exe: matches TwoFly's CoD2 card (CoD2*.exe)" ((Split-Path $resolved -Leaf) -like 'CoD2*.exe')

# Arguments and environment
Check 'args: a list of at most 32 strings' ($null -ne $j.args -and @($j.args).Count -le 32 -and -not (@($j.args) | Where-Object { $_ -isnot [string] -or $_ -eq '' -or $_ -match '[\x00-\x1F]' }))
$denied = @('WINEPREFIX', 'WINESERVER', 'WINELOADER', 'WINEDLLPATH', 'WINEARCH', 'WINEUSERNAME', 'PATH', 'HOME', 'USER', 'LOGNAME', 'SHELL', 'TMPDIR', 'IFS', 'ENV', 'BASH_ENV', 'CDPATH', 'PS4', 'SHELLOPTS', 'BASHOPTS')
$envNames = @($j.env.PSObject.Properties.Name)
foreach ($n in $envNames) {
    $v = $j.env.$n
    $ok = $n -match '^[A-Za-z_][A-Za-z0-9_]{0,63}$' -and $denied -notcontains $n.ToUpper() -and $n.ToUpper() -notmatch '^(DYLD_|LD_|BASH_FUNC)' -and $v -is [string] -and $v -notmatch '[\x00-\x1F]'
    Check "env $n allowed" $ok
}
Check 'env TWOFLY_MAC=1 (the mod draws borderless at the display size on a Mac)' ($j.env.TWOFLY_MAC -ceq '1')

# Settings: only the dvars the CoD2 launcher takes from TWOFLY_COD2_SETTINGS (launcher\twoflysettings.h AllowedName)
$s = $j.settings
Check 'settings.env TWOFLY_COD2_SETTINGS' ($s.env -ceq 'TWOFLY_COD2_SETTINGS' -and $envNames -notcontains 'TWOFLY_COD2_SETTINGS')
$allowLine = (Select-String -LiteralPath (Join-Path $root 'launcher\twoflysettings.h') -Pattern 'inline bool AllowedName').Line
foreach ($k in $s.values.PSObject.Properties.Name) {
    Check "settings $k is one the launcher applies (AllowedName)" ($allowLine.Contains('n == "' + $k + '"'))
    Check "settings $k value as the launcher parses it ([A-Za-z0-9._]+)" ($s.values.$k -is [string] -and $s.values.$k -cmatch '^[A-Za-z0-9._]{1,64}$')
}

# Updates: a newer manifest comes as a release asset of this repo, listed in checksums.txt
$u = $j.update
Check 'update: github-releases of patatties/cod2-online' ($u.provider -ceq 'github-releases' -and $u.repo -ceq 'patatties/cod2-online')
Check 'update.asset twofly-mac.json, update.checksums checksums.txt' ($u.asset -ceq 'twofly-mac.json' -and $u.checksums -ceq 'checksums.txt')
$releasing = Get-Content (Join-Path $root 'docs\RELEASING.md') -Raw
Check 'docs\RELEASING.md uploads twofly-mac.json and lists it in checksums.txt' ($releasing.Contains('twofly-mac.json') -and $releasing.Contains('checksums.txt'))

# The folder: only the manifest and the README (no game files, no programs: OneDrive on a Mac drops exec bits and signatures)
$files = @(Get-ChildItem -LiteralPath $Package -Recurse -Force | ForEach-Object { $_.FullName.Substring($Package.Length + 1) })
Check "package holds only twofly.json and README.txt (has: $($files -join ', '))" ((@($files | Sort-Object) -join '|') -eq 'README.txt|twofly.json')
$readme = Get-Content -LiteralPath (Join-Path $Package 'README.txt') -Raw
Check 'README.txt: English ASCII, short, no internal paths' ($readme -notmatch '[^\x09\x0A\x0D\x20-\x7E]' -and ($readme -split "`n").Count -le 30 -and $readme -notmatch '(?i)C:\\DEV|W:\\|OneDrive\\games')

if ($Online -or $Download) {
    $req = [Net.HttpWebRequest]::Create($r.url)
    $req.Method = 'HEAD'
    $req.AllowAutoRedirect = $true
    $req.UserAgent = 'cod2-online-macpkg-test'
    $resp = $req.GetResponse()
    Check "runtime.url answers with $($r.size) bytes (got $($resp.ContentLength))" ($resp.ContentLength -eq $r.size)
    $resp.Close()
}
if ($Download) {
    $tmp = Join-Path ([IO.Path]::GetTempPath()) "macpkg-$($r.tag).tar.xz"
    (New-Object Net.WebClient).DownloadFile($r.url, $tmp)
    $sha = (Get-FileHash -Algorithm SHA256 $tmp).Hash.ToLower()
    Check "runtime SHA-256 $sha" ($sha -ceq $r.sha256 -and (Get-Item $tmp).Length -eq $r.size)
    Remove-Item $tmp -Force
}

if ($script:fails) { Write-Host "$($script:fails) check(s) FAILED"; exit 1 }
Write-Host 'all checks passed'
exit 0
