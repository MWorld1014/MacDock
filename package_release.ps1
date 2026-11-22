<#
  MacDock 一键编译、打包与自动卸载旧版升级脚本
  用法：
    powershell -ExecutionPolicy Bypass -File .\package_release.ps1
    powershell -ExecutionPolicy Bypass -File .\package_release.ps1 -Version 3.1.0 -InstallLive
#>
param(
    [string]$Version = '3.2.0',
    [switch]$Clean,
    [switch]$InstallLive
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$dist = Join-Path $root 'dist'
$webDl = Join-Path $root 'website\downloads'
New-Item -ItemType Directory -Force $dist | Out-Null
New-Item -ItemType Directory -Force $webDl | Out-Null

# 1. 全量干净编译 MacDock.exe 并通过全部单元测试（杜绝中文 MSVC /showIncludes 头文件依赖漏编导致 ABI 错位！）
$buildArgs = @('-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'build.ps1'), '-Clean')
& powershell @buildArgs
if ($LASTEXITCODE -ne 0) { throw 'build.ps1 failed.' }

# 2. 导入 MSVC x64 工具链
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
$envDump = cmd /s /c "`"$vcvars`" >nul 2>&1 && set"
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}

# 3. 编译单文件标准安装程序（必须带 /MANIFEST:EMBED，且零序数 345 依赖）
$instDir = Join-Path $root 'installer'
$setupOut = Join-Path $dist "MacDock-Setup-$Version-x64.exe"
Push-Location $instDir
rc.exe /nologo /fo setup.res setup.rc
if ($LASTEXITCODE -ne 0) { throw 'rc.exe failed.' }
cl.exe /nologo /O2 /MT /W4 /EHsc /utf-8 /std:c++20 setup_main.cpp setup.res `
    user32.lib shell32.lib ole32.lib advapi32.lib comctl32.lib version.lib `
    /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/OUT:$setupOut"
if ($LASTEXITCODE -ne 0) { throw 'cl.exe installer build failed.' }
Remove-Item setup.res, setup_main.obj -Force -ErrorAction SilentlyContinue
Pop-Location

# 4. 校验 PE 导入表：严禁存在 COMCTL32 序数 345 导入
$imports = & dumpbin /IMPORTS $setupOut 2>&1 | Out-String
if ($imports -match 'Ordinal\s+345') {
    throw 'ERROR: Installer unexpectedly imports Ordinal 345!'
}
Write-Host 'PE Import Audit Passed: ZERO Ordinal 345 dependency.' -ForegroundColor Green

# 5. 生成绿色便携压缩包
$zipOut = Join-Path $dist "MacDock-v$Version-win64-portable.zip"
if (Test-Path $zipOut) { Remove-Item $zipOut -Force }
Compress-Archive -Path (Join-Path $dist 'MacDock.exe'), (Join-Path $root 'README.md') -DestinationPath $zipOut -CompressionLevel Optimal

# 6. 同步至 website/downloads 并自动刷新 website/index.html 中的体积与 SHA-256
Get-ChildItem $webDl -File -ErrorAction SilentlyContinue | Remove-Item -Force
Copy-Item $setupOut $webDl -Force
Copy-Item $zipOut $webDl -Force

$setupInfo = Get-Item $setupOut
$zipInfo = Get-Item $zipOut
$setupSha = (Get-FileHash $setupOut -Algorithm SHA256).Hash
$zipSha = (Get-FileHash $zipOut -Algorithm SHA256).Hash
$setupMb = "{0:N2} MB" -f ($setupInfo.Length / 1MB)
$zipKb = "{0:N0} KB" -f ($zipInfo.Length / 1KB)

$htmlPath = Join-Path $root 'website\index.html'
if (Test-Path $htmlPath) {
    $html = Get-Content $htmlPath -Raw -Encoding UTF8
    $html = [regex]::Replace($html, '<code id="shaSetup">[0-9A-F]+</code>', "<code id=`"shaSetup`">$setupSha</code>")
    $html = [regex]::Replace($html, '<code id="shaZip">[0-9A-F]+</code>', "<code id=`"shaZip`">$zipSha</code>")
    $html = [regex]::Replace($html, '<span id="dlSetupSize">.*?</span>', "<span id=`"dlSetupSize`">大小：<strong>$setupMb</strong> ($("{0:N0}" -f $setupInfo.Length) 字节)</span>")
    $html = [regex]::Replace($html, '<span id="dlZipSize">.*?</span>', "<span id=`"dlZipSize`">大小：<strong>$zipKb</strong> ($("{0:N0}" -f $zipInfo.Length) 字节)</span>")
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($htmlPath, $html, $utf8NoBom)
}

Write-Host "Setup : $setupOut ($setupMb, $($setupInfo.Length) bytes) | SHA256=$setupSha" -ForegroundColor Cyan
Write-Host "Zip   : $zipOut ($zipKb, $($zipInfo.Length) bytes) | SHA256=$zipSha" -ForegroundColor Cyan

# 7. 若本机需要自动卸载老版本并安装运行新版本（并提示用户）
if ($InstallLive) {
    Write-Host 'Auto-uninstalling previous version & deploying latest MacDock...' -ForegroundColor Yellow
    Start-Process -FilePath $setupOut -ArgumentList '/S /nolaunch /upgrade-notify' -Wait
    # 通过 Explorer 独立会话启动常驻桌面进程，避免随脚本会话退出
    & explorer.exe "$env:LOCALAPPDATA\Programs\MacDock\MacDock.exe"
    Start-Sleep -Milliseconds 1500
    $p = Get-Process MacDock -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($p) {
        Write-Host "Live MacDock upgraded -> PID=$($p.Id) Version=$((Get-Item $p.Path).VersionInfo.FileVersion)" -ForegroundColor Green
    }
}
