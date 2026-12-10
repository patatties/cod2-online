<#
.SYNOPSIS
  Builds a CoD2 .iwd (zip, deflate) from a source folder, e.g. assets\zz_cod2online.
  Entry names use forward slashes (ui_mp/joinserver.menu) and a fixed timestamp, so the
  same sources give the same bytes (stable launcher payload id).
#>
param(
    [Parameter(Mandatory)] [string]$Source,
    [Parameter(Mandatory)] [string]$Out
)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression
$src = (Resolve-Path $Source).Path.TrimEnd('\')
$outFull = [IO.Path]::GetFullPath($Out)
New-Item -ItemType Directory -Force (Split-Path $outFull) | Out-Null
if (Test-Path $outFull) { Remove-Item $outFull -Force }

$stamp = [DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
$fs = [IO.File]::Open($outFull, [IO.FileMode]::CreateNew)
try {
    $zip = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $files = Get-ChildItem $src -Recurse -File | Sort-Object FullName
        foreach ($f in $files) {
            $name = $f.FullName.Substring($src.Length + 1).Replace('\', '/')
            $entry = $zip.CreateEntry($name, [IO.Compression.CompressionLevel]::Optimal)
            $entry.LastWriteTime = $stamp
            $w = $entry.Open()
            try { $bytes = [IO.File]::ReadAllBytes($f.FullName); $w.Write($bytes, 0, $bytes.Length) } finally { $w.Dispose() }
        }
    } finally { $zip.Dispose() }
} finally { $fs.Dispose() }
Write-Host "iwd: $outFull ($((Get-Item $outFull).Length) bytes, $($files.Count) file(s))"
