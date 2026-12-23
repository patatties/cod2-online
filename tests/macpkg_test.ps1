# Checks the Mac app of CoD2 Online: mac\app\ (Call of Duty 2.app's launcher, Info.plist template, manifest, build script).
# The manifest twofly.json is read by the app itself and by TwoFly for Mac with the same rules (twofly: src\gamesmac.cpp
# Parse, macos\gamesmac.sh); this test fails on anything they would refuse, and on what would break the app (game files or
# images in the repo, a wrong game path, settings the CoD2 launcher ignores).
#   powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1            offline checks
#   powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1 -Online    also: the runtime URL answers with that size
#   powershell -ExecutionPolicy Bypass -File tests\macpkg_test.ps1 -Download  also: download it and check the SHA-256
param([switch]$Online, [switch]$Download, [string]$Package = "")
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $Package) { $Package = Join-Path $root 'mac\app' }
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
$pkgDir = Join-Path $fakeRoot 'GamesMac\Call of Duty 2.app'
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
Check 'update.asset twofly-mac.json, update.checksums checksums.txt, update.launcher cod2-mac-launcher.sh' ($u.asset -ceq 'twofly-mac.json' -and $u.checksums -ceq 'checksums.txt' -and $u.launcher -ceq 'cod2-mac-launcher.sh')
$releasing = Get-Content (Join-Path $root 'docs\RELEASING.md') -Raw
Check 'docs\RELEASING.md uploads twofly-mac.json and lists it in checksums.txt' ($releasing.Contains('twofly-mac.json') -and $releasing.Contains('checksums.txt'))

# The folder: sources only (no game files, no images: the app's icon is made from the game's exe at build time)
$files = @(Get-ChildItem -LiteralPath $Package -Recurse -Force -File | ForEach-Object { $_.FullName.Substring($Package.Length + 1) })
Check "mac\app holds only Info.plist.in, build.py, launcher.sh, twofly.json (has: $($files -join ', '))" ((@($files | Sort-Object) -join '|') -eq 'build.py|Info.plist.in|launcher.sh|twofly.json')
$launcher = [IO.File]::ReadAllBytes((Join-Path $Package 'launcher.sh'))
Check 'launcher.sh: LF only, ASCII only, #!/bin/bash' (-not ($launcher | Where-Object { $_ -eq 13 -or $_ -gt 0x7E }) -and [Text.Encoding]::ASCII.GetString($launcher, 0, 12) -ceq "#!/bin/bash`n")
$ltext = [Text.Encoding]::ASCII.GetString($launcher)
Check 'launcher.sh: no apostrophe inside ${...} (macOS bash 3.2 mis-parses it)' ($ltext -notmatch '\$\{[A-Za-z_]+:[-+][^}]*''')
Check 'launcher.sh: no heredoc inside $( ) (macOS bash 3.2 mis-parses it)' ($ltext -notmatch '\$\(cat <<')
Check 'launcher.sh: knows the runtime source of the manifest' ($ltext.Contains("'https://github.com/athei/mach9/releases/download/'"))
Check 'launcher.sh: no internal paths' ($ltext -notmatch '(?i)C:\\DEV|W:\\|cod2-perf')
Check 'launcher.sh: the program that brings the game to the front stays until the Wine session ends (the game only comes after PLAY)' ($ltext -match '(?s)wait "\$gpid".*"\$wineserver" -w.*\nprogress_close\n')
$plist = Get-Content -LiteralPath (Join-Path $Package 'Info.plist.in') -Raw
foreach ($kv in @(@('CFBundleExecutable', 'Call of Duty 2'), @('CFBundleName', 'Call of Duty 2'), @('CFBundleIdentifier', 'nl.patatties.cod2online'), @('LSMinimumSystemVersion', $j.runtime.min_macos), @('CFBundleShortVersionString', '@VERSION@'))) {
    Check "Info.plist.in: $($kv[0]) = $($kv[1])" ($plist -match ('<key>' + $kv[0] + '</key>\s*<string>' + [regex]::Escape($kv[1]) + '</string>'))
}
Check 'Info.plist.in: LSUIElement, arm64' ($plist -match '<key>LSUIElement</key>\s*<true/>' -and $plist -match '<key>LSArchitecturePriority</key>\s*<array>\s*<string>arm64</string>\s*</array>')
# The build: the same bytes twice, the launcher executable in the zip, no symlinks
$py = (Get-Command python -ErrorAction SilentlyContinue).Source
if ($py) {
    $o1 = Join-Path ([IO.Path]::GetTempPath()) 'macapp-1'; $o2 = Join-Path ([IO.Path]::GetTempPath()) 'macapp-2'
    & $py (Join-Path $Package 'build.py') --out $o1 | Out-Null
    & $py (Join-Path $Package 'build.py') --out $o2 | Out-Null
    $h1 = (Get-FileHash (Join-Path $o1 'CoD2Online-mac-app.zip')).Hash; $h2 = (Get-FileHash (Join-Path $o2 'CoD2Online-mac-app.zip')).Hash
    Check "build: reproducible zip ($($h1.Substring(0, 12)))" ($h1 -eq $h2)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $z = [IO.Compression.ZipFile]::OpenRead((Join-Path $o1 'CoD2Online-mac-app.zip'))
    $modes = @{}; foreach ($e in $z.Entries) { $modes[$e.FullName] = [Convert]::ToString(($e.ExternalAttributes -shr 16) -band 0xFFFF, 8) }
    $z.Dispose()
    Check 'build: the launcher is 100755 in the zip' ($modes['Call of Duty 2.app/Contents/MacOS/Call of Duty 2'] -eq '100755')
    Check 'build: no symlinks, no icon without --game-exe' (-not ($modes.Values | Where-Object { $_ -like '12*' }) -and -not $modes.ContainsKey('Call of Duty 2.app/Contents/Resources/AppIcon.icns'))
    Check 'build: twofly-mac.json and cod2-mac-launcher.sh as release assets' ((Test-Path (Join-Path $o1 'twofly-mac.json')) -and (Test-Path (Join-Path $o1 'cod2-mac-launcher.sh')))
    Remove-Item -Recurse -Force $o1, $o2
} else { Fail 'build: python not found' }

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
