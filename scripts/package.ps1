param([string]$SigningThumbprint)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
New-Item -ItemType Directory -Force dist | Out-Null
$app = 'build/x64/Release/VibeBrowser.exe'
function Sign-Release([string]$Path) {
    if (!$SigningThumbprint) { return }
    $cert = Get-Item "Cert:\CurrentUser\My\$SigningThumbprint"
    $result = Set-AuthenticodeSignature -FilePath $Path -Certificate $cert -HashAlgorithm SHA256
    if ($result.Status -ne 'Valid') { throw "Signing failed for $Path" }
}
Sign-Release $app
Copy-Item $app dist/Veylune.exe
Compress-Archive -Force -Path dist/Veylune.exe, README.md, DESIGN.md, VERIFICATION.md, THIRD_PARTY_NOTICES.md -DestinationPath dist/Veylune-x64.zip
$iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
if (!$iscc) { $iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" }
if (!(Test-Path $iscc)) { throw 'Inno Setup 6 is required to create the installer.' }
& $iscc installer/vibe.iss
if ($LASTEXITCODE) { throw "Inno Setup returned $LASTEXITCODE" }
Sign-Release dist/Veylune-Setup-x64.exe
$files = Get-ChildItem dist -File | Where-Object { $_.Extension -in '.exe', '.zip' }
$files | ForEach-Object {
    $hash = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $($_.Name)"
} | Set-Content dist/SHA256SUMS.txt -Encoding ascii
$files | Select-Object Name, Length
