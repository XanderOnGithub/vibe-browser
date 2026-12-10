param([string]$Executable = 'build/x64/Release/VibeBrowser.exe', [string]$PaletteCapture)
$ErrorActionPreference = 'Stop'
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class BrowserTest {
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int left, top, right, bottom; }
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out Rect bounds);
    [DllImport("user32.dll")]
    public static extern uint GetDpiForWindow(IntPtr window);
    [DllImport("user32.dll")]
    public static extern int GetSystemMetrics(int metric);
    [DllImport("user32.dll")]
    public static extern bool IsZoomed(IntPtr window);
    [DllImport("user32.dll")]
    public static extern bool IsIconic(IntPtr window);
    [DllImport("dwmapi.dll")]
    public static extern int DwmGetWindowAttribute(IntPtr window, int attribute, out Rect bounds, int size);
    [DllImport("user32.dll")]
    public static extern bool SetWindowPos(IntPtr window, IntPtr insertAfter, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string title);
    public static IntPtr MainWindow() { return FindWindow("VibeBrowser.Window", null); }
    public static IntPtr OverflowMenu() { return FindWindow("#32768", null); }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string className, IntPtr title);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, string text);
    [DllImport("user32.dll", EntryPoint = "SendMessageW", CharSet = CharSet.Unicode, ExactSpelling = true)]
    public static extern IntPtr ReadListItem(IntPtr window, uint message, IntPtr index, StringBuilder text);
    [DllImport("user32.dll", EntryPoint = "SendMessageW")]
    public static extern IntPtr SendCommand(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr window, int id);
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

function Get-Bounds([IntPtr]$Handle, [switch]$VisibleFrame) {
    $rect = [BrowserTest+Rect]::new()
    if ($VisibleFrame -and [BrowserTest]::DwmGetWindowAttribute($Handle, 9, [ref]$rect, 16) -eq 0) { return $rect }
    if (![BrowserTest]::GetWindowRect($Handle, [ref]$rect)) { throw "Window bounds unavailable" }
    $rect
}

function Get-Hit([IntPtr]$Window, [int]$X, [int]$Y) {
    $position = (($Y -band 0xffff) -shl 16) -bor ($X -band 0xffff)
    [int][BrowserTest]::SendCommand($Window, 0x0084, [IntPtr]::Zero, [IntPtr]$position)
}

function Save-Capture($Bounds, [string]$Path, [int]$Height = 0) {
    Add-Type -AssemblyName System.Drawing
    Start-Sleep -Milliseconds 180
    if (!$Height) { $Height = $Bounds.bottom - $Bounds.top }
    $image = [Drawing.Bitmap]::new($Bounds.right - $Bounds.left, $Height)
    try {
        $graphics = [Drawing.Graphics]::FromImage($image)
        try { $graphics.CopyFromScreen($Bounds.left, $Bounds.top, 0, 0, $image.Size) }
        finally { $graphics.Dispose() }
        $image.Save($Path, [Drawing.Imaging.ImageFormat]::Png)
    } finally { $image.Dispose() }
}

$listener = [net.sockets.TcpListener]::new([net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()
$app = $null
$server = $null
$trace = Join-Path $env:TEMP "vibe-startup-$PID.txt"
$priorTrace = $env:VIBE_STARTUP_TRACE
$httpLog = Join-Path $env:TEMP "vibe-http-$PID.log"
try {
    $env:VIBE_STARTUP_TRACE = $trace
    $server = Start-Process -PassThru -WindowStyle Hidden python -ArgumentList '-u','tests/fixture_server.py',$port `
        -RedirectStandardError $httpLog
    $baseUrl = "http://127.0.0.1:$port"
    Wait-For 'the loopback HTTP test server' {
        try {
            (Invoke-WebRequest "$baseUrl/index.html" -TimeoutSec 2).StatusCode -eq 200
        } catch { $false }
    } | Out-Null
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $app = Start-Process -PassThru (Resolve-Path $Executable) -ArgumentList "$baseUrl/index.html"
    $window = Wait-For 'the Veylune window' {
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
    if ($PaletteCapture) {
        # Explicit Light mode exercises app colors independent of the Windows preference.
        [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]131, [IntPtr]::Zero) | Out-Null
        $address = [BrowserTest]::GetDlgItem($window, 103)
        $refresh = [BrowserTest]::GetDlgItem($window, 102)
        $menu = [BrowserTest]::GetDlgItem($window, 104)
        $dpiScale = [BrowserTest]::GetDpiForWindow($window) / 96
        $wide = [Math]::Min(1050, [int](([BrowserTest]::GetSystemMetrics(0) - 50) / $dpiScale))
        foreach ($width in 460, $wide) {
            $pixels = [int]($width * $dpiScale)
            if (![BrowserTest]::SetWindowPos($window, [IntPtr]::Zero, 30, 30, $pixels, 470, 0x14)) {
                throw "Could not resize the Veylune window"
            }
            $w = Get-Bounds $window
            $editBounds = Get-Bounds $address
            $backGroup = Get-Bounds $refresh
            $moreBounds = Get-Bounds $menu
            if ($editBounds.left -le $backGroup.right -or $editBounds.right -ge $moreBounds.left) {
                throw "Navigation controls overlap the address field at $width DIP"
            }
            $editWidth = ($editBounds.right - $editBounds.left) / $dpiScale
            if ($editWidth -lt 100 -or $editWidth -gt 640) { throw "Invalid address width $editWidth DIP" }
            # HTTP shows a badge to the left of the editable text, so allow its center offset.
            if ($width -eq $wide -and [Math]::Abs(($editBounds.left + $editBounds.right - $w.left - $w.right) / 2) -gt 45 * $dpiScale) {
                throw 'The wide address field is not centered'
            }
        }
        try { Save-Capture (Get-Bounds $window -VisibleFrame) (Join-Path (Split-Path $PaletteCapture) 'toolbar.png') ([int](125 * $dpiScale)) }
        catch { Write-Warning "Toolbar capture unavailable: $_" }
        $newTab = Get-Bounds ([BrowserTest]::GetDlgItem($window, 105))
        $closeTab = Get-Bounds ([BrowserTest]::GetDlgItem($window, 1200))
        $menuBounds = Get-Bounds $menu
        if (($newTab.right - $newTab.left) -lt 33 * $dpiScale -or
            ($closeTab.right - $closeTab.left) -lt 25 * $dpiScale -or
            ($menuBounds.bottom - $menuBounds.top) -lt 39 * $dpiScale) {
            throw 'The tab and toolbar controls lost their padded hit areas'
        }
        $caption = Get-Bounds ([BrowserTest]::GetDlgItem($window, 300))
        $captionY = [int](($caption.top + $caption.bottom) / 2)
        $drag = Get-Hit $window ($caption.left - [int](18 * $dpiScale)) $captionY
        if ($drag -ne 2) { throw "Title bar drag region hit test returned $drag" }
        foreach ($index in 0..2) {
            $button = Get-Bounds ([BrowserTest]::GetDlgItem($window, 300 + $index))
            $hit = Get-Hit $window ([int](($button.left + $button.right) / 2)) $captionY
            $expected = @(8, 9, 20)[$index]
            if ($hit -ne $expected) { throw "Caption button $index expected hit $expected, got $hit" }
        }
        [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]301, [IntPtr]::Zero) | Out-Null
        if (![BrowserTest]::IsZoomed($window)) { throw 'The maximize button did not maximize the window' }
        try {
            $captureDir = Split-Path $PaletteCapture
            $cropHeight = [int](105 * $dpiScale)
            Save-Capture (Get-Bounds $window -VisibleFrame) (Join-Path $captureDir 'toolbar-maximized.png') $cropHeight
            [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]132, [IntPtr]::Zero) | Out-Null
            Save-Capture (Get-Bounds $window -VisibleFrame) (Join-Path $captureDir 'toolbar-dark.png') $cropHeight
        } catch { Write-Warning "Maximized toolbar capture unavailable: $_" }
        finally { [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]131, [IntPtr]::Zero) | Out-Null }
        [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]301, [IntPtr]::Zero) | Out-Null
        if ([BrowserTest]::IsZoomed($window)) { throw 'The restore button did not restore the window' }
        [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]300, [IntPtr]::Zero) | Out-Null
        if (![BrowserTest]::IsIconic($window)) { throw 'The minimize button did not minimize the window' }
        [BrowserTest]::SendCommand($window, 0x0112, [IntPtr]0xf120, [IntPtr]::Zero) | Out-Null

        [BrowserTest]::PostMessage($window, 0x0111, [IntPtr]104, [IntPtr]::Zero) | Out-Null
        try {
            $overflow = Wait-For 'native overflow popup' {
                $found = [BrowserTest]::OverflowMenu()
                if ($found -ne [IntPtr]::Zero) { $found }
            } 5
            try { Save-Capture (Get-Bounds $overflow -VisibleFrame) (Join-Path (Split-Path $PaletteCapture) 'overflow.png') }
            catch { Write-Warning "Overflow capture unavailable: $_" }
        } finally {
            [BrowserTest]::SendCommand($window, 0x001f, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        }
        Write-Host 'Native caption controls, title bar dragging, minimize, maximize and restore, and the overflow popup passed.'
        Write-Host 'Centered address layout and narrow toolbar spacing passed.'
    }
    # Invoke the same WM_COMMAND as the Quick Search menu item.
    [BrowserTest]::PostMessage($window, 0x0111, [IntPtr]107, [IntPtr]::Zero) | Out-Null
    $palette = Wait-For 'native Quick Search popup' {
        $found = [BrowserTest]::FindWindow('VibeBrowser.Palette', 'Quick Search')
        if ($found -ne [IntPtr]::Zero) { $found }
    }
    $edit = [BrowserTest]::FindWindowEx($palette, [IntPtr]::Zero, 'Edit', [IntPtr]::Zero)
    if ($edit -eq [IntPtr]::Zero) { throw 'Quick Search input is missing' }
    [BrowserTest]::SendMessage($edit, 0x000c, [IntPtr]::Zero, 'Vibe Smoke Fixture One') | Out-Null
    if ($PaletteCapture) {
        try { Save-Capture (Get-Bounds $palette -VisibleFrame) $PaletteCapture }
        catch { Write-Warning "Palette capture unavailable: $_" }
    }
    [BrowserTest]::PostMessage($edit, 0x0100, [IntPtr]13, [IntPtr]::Zero) | Out-Null
    Wait-For 'Quick Search switching to the existing tab' {
        $app.Refresh()
        $app.MainWindowTitle -like 'Vibe Smoke Fixture One*'
    } | Out-Null
    Wait-For 'Quick Search dismissal' {
        [BrowserTest]::FindWindow('VibeBrowser.Palette', 'Quick Search') -eq [IntPtr]::Zero
    } | Out-Null
    [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]129, [IntPtr]::Zero) | Out-Null
    $address = [BrowserTest]::GetDlgItem($window, 103)
    [BrowserTest]::SendMessage($address, 0x000c, [IntPtr]::Zero, 'Vibe Smoke Fixture Two') | Out-Null
    Wait-For 'the address suggestion dropdown' {
        [BrowserTest]::FindWindow('VibeBrowser.Palette', 'Address suggestions') -ne [IntPtr]::Zero
    } | Out-Null
    [BrowserTest]::PostMessage($address, 0x0100, [IntPtr]40, [IntPtr]::Zero) | Out-Null
    [BrowserTest]::PostMessage($address, 0x0100, [IntPtr]13, [IntPtr]::Zero) | Out-Null
    Wait-For 'address suggestions switching tabs' {
        $app.Refresh()
        $app.MainWindowTitle -like 'Vibe Smoke Fixture Two*'
    } | Out-Null

    [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]129, [IntPtr]::Zero) | Out-Null
    [BrowserTest]::SendMessage($address, 0x000c, [IntPtr]::Zero, "$baseUrl/third.html") | Out-Null
    [BrowserTest]::PostMessage($address, 0x0100, [IntPtr]13, [IntPtr]::Zero) | Out-Null
    Wait-For 'the second tab navigating before being moved' {
        $app.Refresh()
        $app.MainWindowTitle -like 'Vibe Smoke Fixture Three*'
    } | Out-Null
    [BrowserTest]::PostMessage($window, 0x0111, [IntPtr]142, [IntPtr]::Zero) | Out-Null
    $moved = Wait-For 'a separate native window for the moved tab' {
        $candidate = [BrowserTest]::FindWindow('VibeBrowser.Window', 'Vibe Smoke Fixture Three')
        if ($candidate -ne [IntPtr]::Zero -and $candidate -ne $window) { $candidate }
    }
    [BrowserTest]::PostMessage($moved, 0x0111, [IntPtr]100, [IntPtr]::Zero) | Out-Null
    Wait-For 'the moved tab retaining its back history' {
        [BrowserTest]::FindWindow('VibeBrowser.Window', 'Vibe Smoke Fixture Two') -eq $moved
    } | Out-Null
    [BrowserTest]::PostMessage($moved, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null

    $requestCount = @(Select-String -Path $httpLog -SimpleMatch 'GET /index.html').Count
    $engine = Get-CimInstance Win32_Process -Filter "Name='msedgewebview2.exe' AND ParentProcessId=$($app.Id)" |
        Select-Object -First 1
    if (!$engine) { throw 'Could not locate the test browser WebView2 process' }
    Stop-Process -Id $engine.ProcessId -Force
    Wait-For 'the active tab reloading after WebView2 exits' {
        @(Select-String -Path $httpLog -SimpleMatch 'GET /index.html').Count -gt $requestCount
    } 35 | Out-Null
    Write-Host 'WebView2 browser-process recovery passed.'

    # The fixture uses a per-run filename. Clean up only this test file.
    $downloads = (New-Object -ComObject Shell.Application).NameSpace('shell:Downloads').Self.Path
    $downloadFile = Join-Path $downloads "vibe-smoke-$port.txt"
    [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]129, [IntPtr]::Zero) | Out-Null
    [BrowserTest]::SendMessage($address, 0x000c, [IntPtr]::Zero, "$baseUrl/download") | Out-Null
    [BrowserTest]::PostMessage($address, 0x0100, [IntPtr]13, [IntPtr]::Zero) | Out-Null
    Wait-For 'the downloaded fixture bytes' {
        (Test-Path $downloadFile) -and (Get-Content $downloadFile -Raw) -eq "Vibe Browser smoke fixture"
    } | Out-Null
    [BrowserTest]::SendCommand($window, 0x0111, [IntPtr]113, [IntPtr]::Zero) | Out-Null
    $downloadsPopup = Wait-For 'native Downloads popup' {
        $found = [BrowserTest]::FindWindow('VibeBrowser.Palette', 'Downloads')
        if ($found -ne [IntPtr]::Zero) { $found }
    }
    $downloadList = [BrowserTest]::FindWindowEx($downloadsPopup, [IntPtr]::Zero, 'ListBox', [IntPtr]::Zero)
    Wait-For 'the runtime reporting the download complete' {
        $name = [Text.StringBuilder]::new(1024)
        [BrowserTest]::ReadListItem($downloadList, 0x0189, [IntPtr]::Zero, $name) | Out-Null
        $name.ToString() -like "vibe-smoke-$port.txt*Complete"
    } | Out-Null
    [BrowserTest]::SendCommand($downloadsPopup, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    Write-Host 'Native WebView2 download passed.'

    Wait-For 'startup stage trace' { Test-Path $trace } | Out-Null
    Get-Content $trace | ForEach-Object { Write-Host "First launch: $_ ms" }
    [BrowserTest]::PostMessage($window, 0x0111, [IntPtr]302, [IntPtr]::Zero) | Out-Null
    if (!$app.WaitForExit(10000) -or $app.ExitCode -ne 0) { throw 'Browser did not exit cleanly' }
    if (Test-Path $downloadFile) { Remove-Item $downloadFile }
    Write-Host 'Browser launch, local navigation, URL forwarding, Quick Search, address suggestions, tab move and clean exit passed.'
} finally {
    $env:VIBE_STARTUP_TRACE = $priorTrace
    if ($app -and !$app.HasExited) { Stop-Process -Id $app.Id -Force }
    if ($server -and !$server.HasExited) { Stop-Process -Id $server.Id -Force }
    Remove-Item $trace, $httpLog -ErrorAction SilentlyContinue
}
