<#
  MacDock build script
  Usage:
    .\build.ps1                 # Release build -> dist\MacDock.exe
    .\build.ps1 -Config Debug   # Debug build
    .\build.ps1 -Clean -Run     # clean rebuild, then launch
#>
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Config = 'Release',
    [switch]$Clean,
    [switch]$Run
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

# 1. Locate Visual Studio (Build Tools) with the x64 MSVC toolset
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) {
    throw 'vswhere.exe not found. Install Visual Studio 2022 Build Tools (see README.md).'
}
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw 'No Visual Studio installation with the MSVC x64 toolset was found.'
}
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
Write-Host "Using MSVC from: $vsPath" -ForegroundColor Cyan

# 2. Import the vcvars64 environment into this PowerShell session
$envDump = cmd /s /c "`"$vcvars`" >nul 2>&1 && set"
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}
# Force English/ASCII compiler output so Ninja's msvc_deps_prefix matches /showIncludes under /utf-8
[Environment]::SetEnvironmentVariable('VSLANG', '1033', 'Process')
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw 'cmake not found in the VS environment. Add the "C++ CMake tools for Windows" component.'
}

# 3. Configure + build (Ninja)
$buildDir = Join-Path $root "build\$Config"
if ($Clean -and (Test-Path $buildDir)) { Remove-Item -Recurse -Force $buildDir }

$pchSrc = Join-Path $root 'src\pch.h'
$pchOut = Join-Path $buildDir 'CMakeFiles\MacDock.dir\cmake_pch.cxx.pch'
if ((Test-Path $pchOut) -and ((Get-Item $pchSrc).LastWriteTimeUtc -gt (Get-Item $pchOut).LastWriteTimeUtc)) {
    Remove-Item (Join-Path $buildDir 'CMakeFiles\MacDock.dir\cmake_pch*') -Force -ErrorAction SilentlyContinue
}

cmake -S $root -B $buildDir -G Ninja "-DCMAKE_BUILD_TYPE=$Config"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }

cmake --build $buildDir
if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }

ctest --test-dir $buildDir --output-on-failure
if ($LASTEXITCODE -ne 0) { throw 'Unit tests failed.' }

# 4. Copy output
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $dist | Out-Null
$exe = Join-Path $buildDir 'MacDock.exe'
Copy-Item $exe $dist -Force
$size = [math]::Round((Get-Item (Join-Path $dist 'MacDock.exe')).Length / 1KB)
Write-Host "Done: $dist\MacDock.exe ($size KB)" -ForegroundColor Green

if ($Run) {
    Get-Process MacDock -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Process (Join-Path $dist 'MacDock.exe')
}
