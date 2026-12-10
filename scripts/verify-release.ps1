param([string]$Directory = 'dist')

$ErrorActionPreference = 'Stop'
$folder = (Resolve-Path -LiteralPath $Directory).Path
$expected = @{}
Get-Content (Join-Path $folder 'SHA256SUMS.txt') | ForEach-Object {
    if ($_ -notmatch '^([0-9a-f]{64})  ([A-Za-z0-9_.-]+)$') { throw 'Invalid release checksum entry' }
    $expected[$Matches[2]] = $Matches[1]
}
$files = 'Veylune.exe', 'Veylune-Setup-x64.exe', 'Veylune-x64.zip'
function Assert-ReleaseHashes {
    foreach ($name in $files) {
        $path = Join-Path $folder $name
        if (!$expected.ContainsKey($name) -or (Get-FileHash -LiteralPath $path).Hash -ne $expected[$name]) {
            throw "Hash verification failed for $name"
        }
    }
}
Assert-ReleaseHashes

$app = Join-Path $folder 'Veylune.exe'
$bytes = [IO.File]::ReadAllBytes($app)
$peOffset = [BitConverter]::ToInt32($bytes, 0x3c)
if ([BitConverter]::ToUInt32($bytes, $peOffset) -ne 0x00004550) { throw 'Expected a PE executable' }
$flags = [BitConverter]::ToUInt16($bytes, $peOffset + 24 + 70)
$required = 0x4160 # CFG, NX, ASLR and high-entropy ASLR
if (($flags -band $required) -ne $required) { throw "Unexpected PE hardening flags: $flags" }
Write-Host ('Verified the published EXE has CFG, DEP/ASLR compatibility and high-entropy ASLR (0x{0:X4}).' -f $flags)

$status = Get-MpComputerStatus
if (!$status.AntivirusEnabled -or $status.AMRunningMode -ne 'Normal') {
    throw 'Microsoft Defender is unavailable for the release scan.'
}
$status | Format-List AntivirusSignatureVersion, AntivirusSignatureLastUpdated, RealTimeProtectionEnabled, IoavProtectionEnabled
Get-MpPreference | Format-List MAPSReporting

$started = Get-Date
try {
    Start-MpScan -ScanType CustomScan -ScanPath $folder
} finally {
    $deadline = (Get-Date).AddSeconds(60)
    $events = @()
    do {
        $events = @(Get-WinEvent -FilterHashtable @{
            LogName = 'Microsoft-Windows-Windows Defender/Operational'
            Id = 1001, 1002, 1005, 1116, 1117
            StartTime = $started
        } -ErrorAction SilentlyContinue)
        if ($events | Where-Object Id -in 1001,1002,1005) { break }
        Start-Sleep -Seconds 1
    } while ((Get-Date) -lt $deadline)
    $failure = $events | Where-Object { $_.Id -in 1002,1005 -or
        ($_.Id -in 1116,1117 -and $_.Message -match 'Veylune') }
    if ($failure) {
        $failure | Format-List TimeCreated, Id, Message
        throw 'Defender reported a failed scan or a Veylune detection.'
    }
    if (!($events | Where-Object Id -eq 1001)) { throw 'Defender scan completion was not observed.' }
}
Assert-ReleaseHashes
Write-Host 'Defender finished scanning the package directory without a Veylune detection. The release hashes still match.'
