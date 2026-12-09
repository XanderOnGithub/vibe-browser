param([string]$Executable = 'build/x64/Release/VibeBrowser.exe')
$ErrorActionPreference = 'Stop'
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class BrowserTest {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string title);
    public static IntPtr MainWindow() { return FindWindow("VibeBrowser.Window", null); }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string className, IntPtr title);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, string text);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
}
'@
function Wait-For([string]$Description, [scriptblock]$Condition, [int]$Seconds = 30) {
    $deadline = [DateTime]::UtcNow.AddSeconds($Seconds)
    do {
        $value = & $Condition
        if ($value) { return $value }
        Start-Sleep -Milliseconds 200
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Timed out waiting for $Description"
}

$listener = [net.sockets.TcpListener]::new([net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()
$app = $null
$server = $null
try {
    $server = Start-Process -PassThru -WindowStyle Hidden python -ArgumentList '-m', 'http.server', $port,
        '--bind', '127.0.0.1', '--directory', 'tests/fixtures'
    $baseUrl = "http://127.0.0.1:$port"
    Wait-For 'the loopback HTTP test server' {
        try {
            (Invoke-WebRequest "$baseUrl/index.html" -TimeoutSec 2).StatusCode -eq 200
        } catch { $false }
    } | Out-Null
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $app = Start-Process -PassThru (Resolve-Path $Executable) -ArgumentList "$baseUrl/index.html"
    $window = Wait-For 'the Vibe Browser window' {
        if ($app.HasExited) { throw "Browser failed to create a window. Exit code $($app.ExitCode)." }
        $found = [BrowserTest]::MainWindow()
        if ($found -ne [IntPtr]::Zero) { $found }
    }
    Write-Host "Native window observed at $($clock.ElapsedMilliseconds) ms (one run, 200 ms polling)"
    Wait-For 'WebView2 navigation and page title' {
        $app.Refresh()
        if ($app.HasExited) { throw "Browser exited with code $($app.ExitCode)" }
        $app.MainWindowTitle -like 'Vibe Smoke Fixture One*'
    } | Out-Null
    Write-Host "First local page title observed at $($clock.ElapsedMilliseconds) ms"
    $shellBytes = $app.WorkingSet64
    $processTree = Get-CimInstance Win32_Process
    $knownIds = [System.Collections.Generic.HashSet[int]]::new()
    $queue = [System.Collections.Generic.Queue[int]]::new()
    $queue.Enqueue($app.Id)
    while ($queue.Count) {
        $parent = $queue.Dequeue()
        if (!$knownIds.Add($parent)) { continue }
        foreach ($child in $processTree | Where-Object { $_.ParentProcessId -eq $parent }) {
            $queue.Enqueue($child.ProcessId)
        }
    }
    $treeBytes = ($processTree | Where-Object { $knownIds.Contains($_.ProcessId) } |
        Measure-Object -Property WorkingSetSize -Sum).Sum
    Write-Host "Local page working set in bytes, shell $shellBytes, process tree sum $treeBytes"
    $forwarding = Start-Process -PassThru (Resolve-Path $Executable) -ArgumentList "$baseUrl/second.html"
    if (!$forwarding.WaitForExit(10000) -or $forwarding.ExitCode -ne 0) {
        throw 'URL forwarding process failed'
    }
    Wait-For 'a second tab opened through external URL forwarding' {
        $app.Refresh()
        $app.MainWindowTitle -like 'Vibe Smoke Fixture Two*'
    } | Out-Null
    # Invoke the same WM_COMMAND as the Quick Search menu item.
    [BrowserTest]::PostMessage($window, 0x0111, [IntPtr]107, [IntPtr]::Zero) | Out-Null
    $palette = Wait-For 'native Quick Search popup' {
        $found = [BrowserTest]::FindWindow('VibeBrowser.Palette', 'Quick Search')
        if ($found -ne [IntPtr]::Zero) { $found }
    }
    $edit = [BrowserTest]::FindWindowEx($palette, [IntPtr]::Zero, 'Edit', [IntPtr]::Zero)
    if ($edit -eq [IntPtr]::Zero) { throw 'Quick Search input is missing' }
    [BrowserTest]::SendMessage($edit, 0x000c, [IntPtr]::Zero, 'Vibe Smoke Fixture One') | Out-Null
    [BrowserTest]::PostMessage($edit, 0x0100, [IntPtr]13, [IntPtr]::Zero) | Out-Null
    Wait-For 'Quick Search switching to the existing tab' {
        $app.Refresh()
        $app.MainWindowTitle -like 'Vibe Smoke Fixture One*'
    } | Out-Null
    Wait-For 'Quick Search dismissal' {
        [BrowserTest]::FindWindow('VibeBrowser.Palette', 'Quick Search') -eq [IntPtr]::Zero
    } | Out-Null
    [BrowserTest]::PostMessage($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    if (!$app.WaitForExit(10000) -or $app.ExitCode -ne 0) { throw 'Browser did not exit cleanly' }
    Write-Host 'Browser launch, two local navigations, URL forwarding, Quick Search and clean exit passed.'
} finally {
    if ($app -and !$app.HasExited) { Stop-Process -Id $app.Id -Force }
    if ($server -and !$server.HasExited) { Stop-Process -Id $server.Id -Force }
}
