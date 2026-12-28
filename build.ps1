# Standalone Windows GUI Release Build Script for Euphony (written in Blood)
# Compiles an optimized release binary and converts it to SUBSYSTEM:WINDOWS (zero CMD/PowerShell window).
$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot
$env:Path = "$env:LOCALAPPDATA\Programs\Blood\bin;C:\Program Files\LLVM\bin;" + $env:Path

Write-Host "[1/3] Typechecking & running unit tests..." -ForegroundColor Cyan
blood check
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
blood test
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[2/3] Building optimized release executable (euphony.exe)..." -ForegroundColor Cyan
blood build --release --opt 3 --lto thin innertune.main -o euphony.exe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[3/3] Converting to standalone Windows GUI app (removing CMD console)..." -ForegroundColor Cyan
$editbin = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\editbin.exe"
if (-not (Test-Path $editbin)) {
    $found = Get-ChildItem "C:\Program Files*\Microsoft Visual Studio" -Recurse -Filter "editbin.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { $editbin = $found.FullName }
}
if (Test-Path $editbin) {
    & $editbin /NOLOGO /SUBSYSTEM:WINDOWS euphony.exe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Copy-Item -Force "euphony.exe" "innertune.exe" -ErrorAction SilentlyContinue
    Write-Host "Done! Standalone GUI binary ready at: $PSScriptRoot\euphony.exe" -ForegroundColor Green
} else {
    Write-Warning "editbin.exe not found; binary remains console subsystem."
}
