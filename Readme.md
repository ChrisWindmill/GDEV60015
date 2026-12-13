

Telemetry Monitor:
http://127.0.0.1:5011/api/telemetry/feed?after=0

Powershell (rolling monitor)
$seq = 0; while ($true) { $r = Invoke-RestMethod "http://127.0.0.1:5011/api/telemetry/feed?after=$seq"; $r.lines | ForEach-Object { $_ }; $seq = $r.sequence; Start-Sleep -Milliseconds 500 }