<#
  Fakes for the prelauncher self-test (tests\run_background_test.ps1, case prelauncher). 127.0.0.1 only.
  HTTP on -HttpPort: POST /webhook = fake Discord (body saved to <Root>\discord-<n>.bin, answers 200 + JSON).
  UDP on -UdpPort: answers "getinfo" like a CoD2 1.3 server (mp_toujane, 3/16) and "getservers" like a master server
  (two entries, then EOT). Writes <Root>\ready when listening; stops when <Root>\stop exists.
#>
param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][int]$HttpPort, [Parameter(Mandatory)][int]$UdpPort)
$ErrorActionPreference = "Stop"
$l = New-Object Net.HttpListener
$l.Prefixes.Add("http://127.0.0.1:$HttpPort/")
$l.Start()
$udp = New-Object Net.Sockets.UdpClient((New-Object Net.IPEndPoint([Net.IPAddress]::Loopback, $UdpPort)))
$udp.Client.ReceiveTimeout = 50
$oob = [byte[]](0xFF, 0xFF, 0xFF, 0xFF)
$n = 0
Set-Content (Join-Path $Root "ready") "ok"
$t = $l.GetContextAsync()
while (-not (Test-Path (Join-Path $Root "stop"))) {
    if ($t.Wait(30)) {
        $c = $t.Result; $rq = $c.Request; $rs = $c.Response
        try {
            if ($rq.HttpMethod -eq "POST" -and $rq.Url.AbsolutePath -eq "/webhook") {
                $ms = New-Object IO.MemoryStream; $rq.InputStream.CopyTo($ms); $n++
                [IO.File]::WriteAllBytes((Join-Path $Root "discord-$n.bin"), $ms.ToArray())
                Set-Content (Join-Path $Root "discord-$n.ct") $rq.ContentType
                $b = [Text.Encoding]::UTF8.GetBytes('{"id":"1","type":0}'); $rs.StatusCode = 200; $rs.OutputStream.Write($b, 0, $b.Length)
            } else { $rs.StatusCode = 404 }
        } catch { $rs.StatusCode = 500 } finally { $rs.Close() }
        $t = $l.GetContextAsync()
    }
    try {
        $from = New-Object Net.IPEndPoint([Net.IPAddress]::Any, 0)
        $d = $udp.Receive([ref]$from)
        $s = [Text.Encoding]::ASCII.GetString($d, 4, $d.Length - 4)
        if ($s.StartsWith("getinfo")) {
            $r = $oob + [Text.Encoding]::ASCII.GetBytes("infoResponse`n\hostname\^1Fake ^7Server\mapname\mp_toujane\clients\3\sv_maxclients\16\gametype\tdm\pswrd\0\protocol\118")
            [void]$udp.Send($r, $r.Length, $from)
        } elseif ($s.StartsWith("getservers")) {
            $r = $oob + [Text.Encoding]::ASCII.GetBytes("getserversResponse`n") + [byte[]](0x5C, 1, 2, 3, 4, 0x6F, 0x00, 0x5C, 5, 6, 7, 8, 0x6F, 0x01) + [Text.Encoding]::ASCII.GetBytes("\EOT") + [byte[]](0, 0, 0)
            [void]$udp.Send($r, $r.Length, $from)
        }
    } catch [Net.Sockets.SocketException] { }
}
$udp.Close(); $l.Stop()
