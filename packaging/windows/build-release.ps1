param(
    [string] $QtBin = 'C:\Qt\6.8.3\msvc2022_64\bin',
    [string] $MakeNsis = 'C:\Program Files (x86)\NSIS\makensis.exe',
    [string] $Exe = 'build\SteamCdnRedirector.exe',
    [string] $Version = '1.0.1',
    [string] $OutDir = 'dist'
)

$ErrorActionPreference = 'Stop'
$root = (Get-Location).Path
if (-not [System.IO.Path]::IsPathRooted($Exe)) { $Exe = Join-Path $root $Exe }
if (-not [System.IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $root $OutDir }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$staging = Join-Path $OutDir 'SteamCdnRedirector'
if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
New-Item -ItemType Directory -Force -Path $staging | Out-Null
Copy-Item -LiteralPath $Exe -Destination (Join-Path $staging 'SteamCdnRedirector.exe')
Copy-Item -LiteralPath (Join-Path $root 'README.md') -Destination (Join-Path $staging 'README.md')

& (Join-Path $QtBin 'windeployqt.exe') --release --compiler-runtime --no-translations (Join-Path $staging 'SteamCdnRedirector.exe')
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed: $LASTEXITCODE" }

$portable = Join-Path $OutDir "SteamCdnRedirector-$Version-win-x64-portable.zip"
if (Test-Path -LiteralPath $portable) { Remove-Item -LiteralPath $portable -Force }
Compress-Archive -Path $staging -DestinationPath $portable -CompressionLevel Fastest

$payload = Join-Path $OutDir 'payload'
if (Test-Path -LiteralPath $payload) { Remove-Item -LiteralPath $payload -Recurse -Force }
Copy-Item -LiteralPath $staging -Destination $payload -Recurse

$setup = Join-Path $OutDir "SteamCdnRedirector-$Version-win-x64-setup.exe"
& $MakeNsis `
    "/DAPP_VERSION=$Version" `
    "/DPAYLOAD_DIR=$payload" `
    "/DOUTFILE=$setup" `
    (Join-Path $PSScriptRoot 'SteamCdnRedirector.nsi')
if ($LASTEXITCODE -ne 0) { throw "makensis failed: $LASTEXITCODE" }

Write-Host "Portable: $portable"
Write-Host "Setup:    $setup"
