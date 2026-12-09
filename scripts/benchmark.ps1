param([int]$Runs = 3, [string]$Executable = 'build/x64/Release/VibeBrowser.exe')
$ErrorActionPreference = 'Stop'
if ($Runs -lt 1) { throw 'Runs must be positive' }
$trace = Join-Path $env:TEMP "vibe-benchmark-$PID.txt"
$prior = $env:VIBE_STARTUP_TRACE
$server = $null
$app = $null
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()
$url = "http://127.0.0.1:$port/index.html"
try {
    $server = Start-Process -PassThru -WindowStyle Hidden python -ArgumentList '-u','tests/fixture_server.py',$port
    for ($probe = 0; $probe -lt 20; $probe++) {
        try { Invoke-WebRequest $url -TimeoutSec 1 | Out-Null; break }
        catch { if ($probe -eq 19) { throw }; Start-Sleep -Milliseconds 100 }
    }
    $samples = for ($i = 1; $i -le $Runs; $i++) {
        Remove-Item $trace -ErrorAction SilentlyContinue
        $env:VIBE_STARTUP_TRACE = $trace
        $app = Start-Process -PassThru (Resolve-Path $Executable) -ArgumentList $url
        $deadline = [DateTime]::UtcNow.AddSeconds(35)
        while (!(Test-Path $trace) -and !$app.HasExited -and [DateTime]::UtcNow -lt $deadline) {
            Start-Sleep -Milliseconds 100
        }
        if (!(Test-Path $trace)) { throw "No startup trace for warm launch $i" }
        $marks = ConvertFrom-StringData (Get-Content $trace -Raw)
        [pscustomobject]@{
            Launch = $i
            ShellMs = [double]$marks['native-window']
            EnvironmentMs = [double]$marks['environment-ready'] - [double]$marks['environment-request']
            ControllerMs = [double]$marks['controller-ready'] - [double]$marks['environment-ready']
            FirstPageMs = [double]$marks['first-navigation-complete']
        }
        $app.Refresh()
        if (!$app.CloseMainWindow() -or !$app.WaitForExit(10000)) { throw "Browser did not exit after warm launch $i" }
    }
    $samples | Format-Table -AutoSize | Out-String | Write-Host
    $ordered = @($samples.FirstPageMs | Sort-Object)
    $middle = [int][Math]::Floor($ordered.Count / 2)
    $median = if ($ordered.Count % 2) { $ordered[$middle] } else { ($ordered[$middle - 1] + $ordered[$middle]) / 2 }
    Write-Host "Warm-process navigation median: $median ms (reused profile and OS caches)"
} finally {
    $env:VIBE_STARTUP_TRACE = $prior
    Remove-Item $trace -ErrorAction SilentlyContinue
    if ($app -and !$app.HasExited) { Stop-Process -Id $app.Id -Force }
    if ($server -and !$server.HasExited) { Stop-Process -Id $server.Id -Force }
}
