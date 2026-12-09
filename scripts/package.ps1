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
Copy-Item $app dist/VibeBrowser.exe
Compress-Archive -Force -Path $app, README.md, THIRD_PARTY_NOTICES.md -DestinationPath dist/VibeBrowser-x64.zip
$iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
if (!$iscc) { $iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" }
if (!(Test-Path $iscc)) { throw 'Inno Setup 6 is required to create the installer.' }
& $iscc installer/vibe.iss
if ($LASTEXITCODE) { throw "Inno Setup returned $LASTEXITCODE" }
Sign-Release dist/VibeBrowser-Setup-x64.exe
Get-ChildItem dist -File | Select-Object Name, Length
