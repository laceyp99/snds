<#
.SYNOPSIS
    Builds the Release app and packages it as build\SNDS-<version>-windows-x64.zip.
.DESCRIPTION
    The zip holds SNDS.exe, the worker project (without its environment or tests), the scripts
    that set the worker up, and the license notices. A user unzips it, runs
    scripts\bootstrap.ps1, and opens SNDS.exe; the app finds the worker folder next to it.
#>
param()

. "$PSScriptRoot\common.ps1"
trap { Write-Host "package failed: $($_.Exception.Message)" -ForegroundColor Red; exit 1 }

& "$PSScriptRoot\build.ps1" -Config Release -AppOnly
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$cmakeLists = Get-Content -Raw -LiteralPath (Join-Path $SndsRepoRoot 'CMakeLists.txt')
if ($cmakeLists -notmatch 'project\(SNDS VERSION (\d+\.\d+\.\d+)') {
    throw 'Could not read the version from CMakeLists.txt.'
}
$name = "SNDS-$($Matches[1])-windows-x64"
$stage = Join-Path $SndsBuildDir "package\$name"
$zip = Join-Path $SndsBuildDir "$name.zip"

Write-Step "Staging $name"
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
$null = New-Item -ItemType Directory -Path (Join-Path $stage 'scripts'), (Join-Path $stage 'worker')

Copy-Item -LiteralPath (Get-AppExecutable 'Release') -Destination $stage

# The app links the Visual C++ runtime as DLLs, which a fresh Windows install may not have.
# Microsoft allows shipping them next to the app, from the compiler's redistributable folder.
$runtime = Get-ChildItem -Path (Join-Path (Get-VisualStudioPath) 'VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT') -Directory |
    Where-Object { $_.Parent.Parent.Name -match '^\d+\.\d+\.\d+$' } |
    Sort-Object { [version]$_.Parent.Parent.Name } | Select-Object -Last 1
if (-not $runtime) {
    throw 'The Visual C++ redistributable files were not found in the Visual Studio installation.'
}
foreach ($dll in @('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
    Copy-Item -LiteralPath (Join-Path $runtime.FullName $dll) -Destination $stage
}
foreach ($file in @('LICENSE', 'THIRD_PARTY_NOTICES.md')) {
    Copy-Item -LiteralPath (Join-Path $SndsRepoRoot $file) -Destination $stage
}
foreach ($file in @('bootstrap.ps1', 'common.ps1')) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination (Join-Path $stage 'scripts')
}
foreach ($file in @('pyproject.toml', 'uv.lock')) {
    Copy-Item -LiteralPath (Join-Path $SndsWorkerRoot $file) -Destination (Join-Path $stage 'worker')
}
Copy-Item -LiteralPath (Join-Path $SndsWorkerRoot 'src') -Destination (Join-Path $stage 'worker') -Recurse
Get-ChildItem -LiteralPath (Join-Path $stage 'worker') -Recurse -Directory -Filter '__pycache__' |
    Remove-Item -Recurse -Force

Set-Content -LiteralPath (Join-Path $stage 'README.txt') -Encoding ASCII -Value @"
SNDS $($Matches[1]) for Windows 11 x64

1. Install uv: https://docs.astral.sh/uv/getting-started/installation/
2. In PowerShell, in this folder, run:
     powershell -ExecutionPolicy Bypass -File scripts\bootstrap.ps1
   This sets up the Python worker and downloads the separation model (a few minutes).
   It picks the GPU build of PyTorch when a compatible NVIDIA GPU is present.
3. Open SNDS.exe.

If something goes wrong, use Export diagnostics... in the app and review the zip before sharing it.

Windows may warn that the app is from an unknown publisher, because it is not code-signed.
Choose More info, then Run anyway.
"@

Write-Step "Writing $zip"
if (Test-Path -LiteralPath $zip) {
    Remove-Item -LiteralPath $zip -Force
}
Compress-Archive -LiteralPath $stage -DestinationPath $zip
Write-Host "Packaged $zip" -ForegroundColor Green
exit 0
