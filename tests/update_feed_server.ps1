<#
  Fake GitHub release feed for the launcher update test (tests\run_background_test.ps1, case update).
  Listens on 127.0.0.1 only. Serves <Root>\<scenario>\api.json at /<scenario>/api (with @BASE@ replaced by
  http://127.0.0.1:<port>/<scenario>) and <Root>\<scenario>\files\<name> at /<scenario>/files/<name>.
  The update list (launcher\updatelist.h) and its files: <Root>\<scenario>\u\<path> at /<scenario>/u/<path>; when <path>.half exists only half
  of the file arrives and then the connection is gone.
  Appends one line per request to <Root>\requests.log. Writes <Root>\ready when listening. Stops when <Root>\stop exists.
#>
param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][int]$Port)
$ErrorActionPreference = "Stop"
$l = New-Object Net.HttpListener
$l.Prefixes.Add("http://127.0.0.1:$Port/")
$l.Start()
Set-Content (Join-Path $Root "ready") "ok"
while (-not (Test-Path (Join-Path $Root "stop"))) {
    $t = $l.GetContextAsync()
    while (-not $t.Wait(200)) { if (Test-Path (Join-Path $Root "stop")) { break } }
    if (-not $t.IsCompleted) { continue }
    $c = $t.Result; $rq = $c.Request; $rs = $c.Response
    try {
        $p = $rq.Url.AbsolutePath.TrimStart('/')
        Add-Content (Join-Path $Root "requests.log") $p
        $parts = $p -split '/', 3
        $bytes = $null; $half = $false
        if ($parts.Count -ge 2 -and $parts[0] -match '^[\w.-]+$') {
            if ($parts[1] -eq "api") {
                $f = Join-Path $Root "$($parts[0])\api.json"
                if (Test-Path $f) { $bytes = [Text.Encoding]::UTF8.GetBytes(((Get-Content $f -Raw).Replace("@BASE@", "http://127.0.0.1:$Port/$($parts[0])"))) }
            } elseif ($parts[1] -eq "files" -and $parts.Count -eq 3 -and $parts[2] -match '^[\w.-]+$') {
                $f = Join-Path $Root "$($parts[0])\files\$($parts[2])"
                if (Test-Path $f) { $bytes = [IO.File]::ReadAllBytes($f) }
            } elseif ($parts[1] -eq "u" -and $parts.Count -eq 3 -and $parts[2] -match '^[\w./-]+$' -and $parts[2] -notmatch '\.\.') {
                $f = Join-Path $Root "$($parts[0])\u\$($parts[2].Replace('/', '\'))"
                if (Test-Path $f -PathType Leaf) { $bytes = [IO.File]::ReadAllBytes($f); $half = Test-Path "$f.half" }
            }
        }
        if ($half) { $rs.ContentLength64 = $bytes.Length; $rs.OutputStream.Write($bytes, 0, [int]($bytes.Length / 2)); $rs.OutputStream.Flush(); $rs.Abort(); continue }
        if ($bytes) { $rs.StatusCode = 200; $rs.OutputStream.Write($bytes, 0, $bytes.Length) } else { $rs.StatusCode = 404 }
    } catch { $rs.StatusCode = 500 } finally { $rs.Close() }
}
$l.Stop()
