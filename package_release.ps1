<#
  MacDock v4.0.0 一键干净编译、多资源打包、官方旗舰安装程序生成与本机无缝升级脚本
  用法：
    powershell -ExecutionPolicy Bypass -File .\package_release.ps1
    powershell -ExecutionPolicy Bypass -File .\package_release.ps1 -Version 4.0.0 -Clean -InstallLive
#>
param(
    [string]$Version = '4.0.2',
    [string]$ReleaseNotes = '',
    [string]$SignThumbprint = $env:MACDOCK_SIGN_THUMBPRINT,
    [switch]$Clean,
    [switch]$SkipWebsiteSync,
    [switch]$InstallLive
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$dist = Join-Path $root 'dist'
$webDl = Join-Path $root 'website\downloads'
New-Item -ItemType Directory -Force $dist | Out-Null
New-Item -ItemType Directory -Force $webDl | Out-Null

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$verParts = $Version.Split('.')
while ($verParts.Count -lt 3) { $verParts += '0' }
$rcVerComma = "$($verParts[0]),$($verParts[1]),$($verParts[2]),0"
$rcVerDot   = "$($verParts[0]).$($verParts[1]).$($verParts[2]).0"

function Sync-RegexInFile([string]$Path, [hashtable]$Replaces) {
    if (-not (Test-Path $Path)) { return }
    $orig = [System.IO.File]::ReadAllText($Path, [System.Text.Encoding]::UTF8)
    $next = $orig
    foreach ($k in $Replaces.Keys) {
        $next = [regex]::Replace($next, $k, $Replaces[$k])
    }
    if ($next -ne $orig) {
        [System.IO.File]::WriteAllText($Path, $next, $utf8NoBom)
    }
}

# 0. 自动对齐源码、资源表与安装器中的版本号与包名（防止手工漏改）
Sync-RegexInFile (Join-Path $root 'CMakeLists.txt') @{
    'project\(MacDock VERSION [0-9]+\.[0-9]+\.[0-9]+' = "project(MacDock VERSION $Version"
}
Sync-RegexInFile (Join-Path $root 'src\app\Config.h') @{
    'kMacDockVersionStr\[\]\s*=\s*L"[0-9]+\.[0-9]+\.[0-9]+"' = "kMacDockVersionStr[] = L`"$Version`""
}
Sync-RegexInFile (Join-Path $root 'src\shell\UpdateChecker.h') @{
    'currentVersion = L"[0-9]+\.[0-9]+\.[0-9]+"' = "currentVersion = L`"$Version`""
    'latestVersion = L"[0-9]+\.[0-9]+\.[0-9]+"'  = "latestVersion = L`"$Version`""
    '当前已是最新版本 v[0-9]+\.[0-9]+\.[0-9]+'    = "当前已是最新版本 v$Version"
}
Sync-RegexInFile (Join-Path $root 'res\MacDock.rc') @{
    'FILEVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+'        = "FILEVERSION $rcVerComma"
    'PRODUCTVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+'     = "PRODUCTVERSION $rcVerComma"
    'MacDock v[0-9]+\.[0-9]+\.[0-9]+'                = "MacDock v$Version"
    'VALUE "FileVersion", "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+"'    = "VALUE `"FileVersion`", `"$rcVerDot`""
    'VALUE "ProductVersion", "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+"' = "VALUE `"ProductVersion`", `"$rcVerDot`""
}
Sync-RegexInFile (Join-Path $root 'installer\setup.rc') @{
    'FILEVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+'        = "FILEVERSION $rcVerComma"
    'PRODUCTVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+'     = "PRODUCTVERSION $rcVerComma"
    'MacDock v[0-9]+\.[0-9]+\.[0-9]+'                = "MacDock v$Version"
    'MacDock-Setup-[0-9]+\.[0-9]+\.[0-9]+-x64\.exe'  = "MacDock-Setup-$Version-x64.exe"
    'VALUE "FileVersion", "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+"'    = "VALUE `"FileVersion`", `"$rcVerDot`""
    'VALUE "ProductVersion", "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+"' = "VALUE `"ProductVersion`", `"$rcVerDot`""
}
Sync-RegexInFile (Join-Path $root 'tools\DynamicIsland\island.rc') @{
    'FILEVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+'        = "FILEVERSION $rcVerComma"
    'PRODUCTVERSION [0-9]+,[0-9]+,[0-9]+,[0-9]+'     = "PRODUCTVERSION $rcVerComma"
    'MacDock v[0-9]+\.[0-9]+\.[0-9]+'                = "MacDock v$Version"
    'VALUE "FileVersion", "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+"'    = "VALUE `"FileVersion`", `"$rcVerDot`""
    'VALUE "ProductVersion", "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+"' = "VALUE `"ProductVersion`", `"$rcVerDot`""
}
Sync-RegexInFile (Join-Path $root 'installer\setup_main.cpp') @{
    'constexpr wchar_t kVersion\[\] = L"[0-9]+\.[0-9]+\.[0-9]+"' = "constexpr wchar_t kVersion[] = L`"$Version`""
}
Sync-RegexInFile (Join-Path $root 'installer\setup.manifest') @{
    '<assemblyIdentity version="[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+" processorArchitecture="amd64" name="Cc\.MacDock\.Setup"' = "<assemblyIdentity version=`"$rcVerDot`" processorArchitecture=`"amd64`" name=`"Cc.MacDock.Setup`""
    'MacDock v[0-9]+\.[0-9]+\.[0-9]+ Installer' = "MacDock v$Version Installer"
}
Sync-RegexInFile (Join-Path $root 'tests\LayoutTests.cpp') @{
    'std::wstring\(kMacDockVersionW\) == L"[0-9]+\.[0-9]+\.[0-9]+"' = "std::wstring(kMacDockVersionW) == L`"$Version`""
    'CompareSemver\(kMacDockVersionStr, L"[0-9]+\.[0-9]+\.[0-9]+"'  = "CompareSemver(kMacDockVersionStr, L`"$Version`""
}
Sync-RegexInFile (Join-Path $root 'README.md') @{
    'MacDock v[0-9]+\.[0-9]+\.[0-9]+'                        = "MacDock v$Version"
    'Version-v[0-9]+\.[0-9]+\.[0-9]+-0A84FF'                 = "Version-v$Version-0A84FF"
    'v[0-9]+\.[0-9]+\.[0-9]+ 开发者日志'                      = "v$Version 开发者日志"
    'CHANGELOG-v[0-9]+\.[0-9]+\.[0-9]+\.md'                  = "CHANGELOG-v$Version.md"
    'MacDock-Setup-[0-9]+\.[0-9]+\.[0-9]+-x64\.exe'          = "MacDock-Setup-$Version-x64.exe"
    '-Version [0-9]+\.[0-9]+\.[0-9]+'                        = "-Version $Version"
}

function Invoke-OptionalAuthenticodeSign([string]$BinaryPath) {
    if ([string]::IsNullOrWhiteSpace($SignThumbprint)) { return }
    $signtool = Get-Command 'signtool.exe' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
    if (-not $signtool) {
        $sdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
        if (Test-Path $sdkRoot) {
            $signtool = Get-ChildItem -Path $sdkRoot -Filter 'signtool.exe' -Recurse -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -match '\\x64\\' } |
                Sort-Object FullName -Descending |
                Select-Object -First 1 -ExpandProperty FullName
        }
    }
    if (-not $signtool) { throw "SignThumbprint provided, but signtool.exe was not found!" }
    & $signtool sign /sha1 $SignThumbprint /fd SHA256 /tr 'http://timestamp.digicert.com' /td SHA256 $BinaryPath
    if ($LASTEXITCODE -ne 0) { throw "Authenticode signing failed for $BinaryPath" }
}

# 1. 全量干净编译 MacDock.exe 并通过全部单元测试
$buildArgs = @('-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'build.ps1'))
if ($Clean) { $buildArgs += '-Clean' }
& powershell @buildArgs
if ($LASTEXITCODE -ne 0) { throw 'build.ps1 failed.' }

# 2. 组装完整发行目录（MacDock.exe + 内置 5 张壁纸 + iPhone 屏幕镜像引擎 + 独立开发者日志 + README）
$stageDir = Join-Path $root 'build\release_stage\MacDock'
if (Test-Path $stageDir) { Remove-Item $stageDir -Recurse -Force }
New-Item -ItemType Directory -Force $stageDir | Out-Null

Copy-Item (Join-Path $dist 'MacDock.exe') $stageDir -Force
Copy-Item (Join-Path $root 'README.md') $stageDir -Force
if (Test-Path (Join-Path $root 'LICENSE')) {
    Copy-Item (Join-Path $root 'LICENSE') $stageDir -Force
}
if (Test-Path (Join-Path $root 'THIRD_PARTY_NOTICES.md')) {
    Copy-Item (Join-Path $root 'THIRD_PARTY_NOTICES.md') $stageDir -Force
}

$wpStage = Join-Path $stageDir 'wallpapers\thumbs'
New-Item -ItemType Directory -Force $wpStage | Out-Null
Copy-Item (Join-Path $root 'res\wallpapers\thumbs\*') $wpStage -Force

# 仅随包分发当前版本开发者日志（CHANGELOG.md + changelogs/CHANGELOG-v<ver>.md），剔除 29 份历史旧日志冗余
$logStage = Join-Path $stageDir 'changelogs'
New-Item -ItemType Directory -Force $logStage | Out-Null
$curChangelog = Join-Path $root "changelogs\CHANGELOG-v$Version.md"
if (Test-Path $curChangelog) {
    Copy-Item $curChangelog $logStage -Force
    Copy-Item $curChangelog (Join-Path $stageDir 'CHANGELOG.md') -Force
}

$mirrorSrc = Join-Path $root 'res\tools\MirrorDock'
if (-not (Test-Path $mirrorSrc)) {
    throw "ERROR: Missing core component MirrorDock directory at $mirrorSrc"
}
$mirrorStage = Join-Path $stageDir 'tools\MirrorDock'
New-Item -ItemType Directory -Force $mirrorStage | Out-Null
Copy-Item (Join-Path $mirrorSrc '*') $mirrorStage -Recurse -Force

$androidSrc = Join-Path $root 'res\tools\AndroidMirror'
if (-not (Test-Path $androidSrc)) {
    throw "ERROR: Missing core component AndroidMirror directory at $androidSrc"
}
$androidStage = Join-Path $stageDir 'tools\AndroidMirror'
New-Item -ItemType Directory -Force $androidStage | Out-Null
Copy-Item (Join-Path $androidSrc '*') $androidStage -Recurse -Force

$islandSrc = Join-Path $dist 'tools\DynamicIsland\MacDockIsland.exe'
if (-not (Test-Path $islandSrc)) {
    throw "ERROR: Missing core component MacDockIsland.exe at $islandSrc"
}
$islandStage = Join-Path $stageDir 'tools\DynamicIsland'
New-Item -ItemType Directory -Force $islandStage | Out-Null
Copy-Item $islandSrc (Join-Path $islandStage 'MacDockIsland.exe') -Force

Invoke-OptionalAuthenticodeSign (Join-Path $stageDir 'MacDock.exe')
Invoke-OptionalAuthenticodeSign (Join-Path $islandStage 'MacDockIsland.exe')

# 3. 压缩生成 setup_payload.zip 与绿色便携压缩包，并编译自定义路径安装程序（try/finally 保证失败必清 setup_payload.zip）
$instDir = Join-Path $root 'installer'
$payloadZip = Join-Path $instDir 'setup_payload.zip'
$setupOut = Join-Path $dist "MacDock-Setup-$Version-x64.exe"

try {
    if (Test-Path $payloadZip) { Remove-Item $payloadZip -Force }
    Compress-Archive -Path (Join-Path $stageDir '*') -DestinationPath $payloadZip -CompressionLevel Optimal

    # 3.5 硬核版本一致性校验：确认 dist\MacDock.exe 与压缩包内 MacDock.exe 真实 FileVersion 均等于目标版本，杜绝打包错版！
    $distExeVer = (Get-Item (Join-Path $dist 'MacDock.exe')).VersionInfo.FileVersion
    $stageExeVer = (Get-Item (Join-Path $stageDir 'MacDock.exe')).VersionInfo.FileVersion
    if ($distExeVer -ne $rcVerDot -or $stageExeVer -ne $rcVerDot) {
        throw "ERROR: Built MacDock.exe FileVersion mismatch! dist=$distExeVer stage=$stageExeVer expected=$rcVerDot"
    }
    Write-Host "Payload Version Audit Passed: dist & staged MacDock.exe FileVersion == $rcVerDot" -ForegroundColor Green

    # 4. 导入 MSVC x64 工具链并编译自定义路径安装程序（带 setup.manifest，零序数 345 依赖）
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
    $envDump = cmd /s /c "`"$vcvars`" >nul 2>&1 && set"
    foreach ($line in $envDump) {
        if ($line -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
        }
    }
    [Environment]::SetEnvironmentVariable('VSLANG', '1033', 'Process')

    Push-Location $instDir
    try {
        rc.exe /nologo /fo setup.res setup.rc
        if ($LASTEXITCODE -ne 0) { throw 'rc.exe failed.' }
        cl.exe /nologo /O2 /MT /W4 /EHsc /utf-8 /std:c++20 /guard:cf setup_main.cpp setup.res `
            user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib taskschd.lib version.lib rstrtmgr.lib uuid.lib d2d1.lib dwrite.lib dwmapi.lib windowscodecs.lib `
            /link /SUBSYSTEM:WINDOWS /RELEASE /OPT:REF /OPT:ICF /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT /guard:cf /MANIFESTUAC:NO /MANIFEST:EMBED /MANIFESTINPUT:setup.manifest "/OUT:$setupOut"
        if ($LASTEXITCODE -ne 0) { throw 'cl.exe installer build failed.' }
        Invoke-OptionalAuthenticodeSign $setupOut
    } finally {
        Pop-Location
    }
} finally {
    Remove-Item (Join-Path $instDir 'setup.res'), (Join-Path $instDir 'setup_main.obj'), $payloadZip -Force -ErrorAction SilentlyContinue
}

# 5. 校验 PE 导入表、PE 校验和与反误杀静态特征（同步覆盖 MacDock.exe、MacDockIsland.exe 与 Setup.exe），并校验体积严格 < 25 MB
$mainExePath = Join-Path $dist 'MacDock.exe'
$islandExePath = Join-Path $dist 'tools\DynamicIsland\MacDockIsland.exe'
$mainImports = & dumpbin /IMPORTS $mainExePath 2>&1 | Out-String
$islandImports = & dumpbin /IMPORTS $islandExePath 2>&1 | Out-String
$imports = & dumpbin /IMPORTS $setupOut 2>&1 | Out-String
if ($imports -match 'Ordinal\s+345' -or $mainImports -match 'Ordinal\s+345' -or $islandImports -match 'Ordinal\s+345') {
    throw 'ERROR: Binary unexpectedly imports Ordinal 345!'
}
if ($imports -match 'CreateToolhelp32Snapshot|Process32First|Process32Next') {
    throw 'ERROR: Setup.exe still imports Toolhelp32 process-scanner heuristic trigger!'
}
$setupAscii = [System.Text.Encoding]::Unicode.GetString([System.IO.File]::ReadAllBytes($setupOut))
if ($setupAscii -match 'ExecutionPolicy') {
    throw 'ERROR: Setup.exe still contains PowerShell ExecutionPolicy Bypass heuristic string!'
}
$setupHeaders = & dumpbin /HEADERS $setupOut 2>&1 | Out-String
$mainHeaders = & dumpbin /HEADERS $mainExePath 2>&1 | Out-String
$islandHeaders = & dumpbin /HEADERS $islandExePath 2>&1 | Out-String
if ($setupHeaders -match '(?m)^\s*0\s+checksum' -or $mainHeaders -match '(?m)^\s*0\s+checksum' -or $islandHeaders -match '(?m)^\s*0\s+checksum') {
    throw 'ERROR: PE OptionalHeader CheckSum is 0 (missing /RELEASE)!'
}
if ($setupHeaders -notmatch 'Guard' -or $mainHeaders -notmatch 'Guard' -or $islandHeaders -notmatch 'Guard') {
    throw 'ERROR: Control Flow Guard (/guard:cf) missing from one or more PE binaries!'
}
Write-Host 'PE Import, CFG & Anti-Heuristic Audit Passed (MacDock.exe, MacDockIsland.exe & Setup.exe): /guard:cf Enabled, ZERO Ordinal 345, Valid PE CheckSum, Zero Dropper Heuristics.' -ForegroundColor Green

$setupInfo = Get-Item $setupOut
if ($setupInfo.Length -ge 25MB) {
    throw "ERROR: Official installer exceeds 25MB Cloudflare Pages limit! Setup=$($setupInfo.Length)"
}

$setupSha = (Get-FileHash $setupOut -Algorithm SHA256).Hash
$setupMb = "{0:N2} MB" -f ($setupInfo.Length / 1MB)

if (-not $SkipWebsiteSync) {
    # 6. 同步唯一官方旗舰安装包至 website/downloads 并刷新官网下载信息（不再分发裸 exe / 便携 zip）
    Get-ChildItem $webDl -File -ErrorAction SilentlyContinue | Remove-Item -Force
    Copy-Item $setupOut $webDl -Force
}
Get-ChildItem $dist -Filter 'MacDock-v*-win64-portable.zip' -ErrorAction SilentlyContinue | Remove-Item -Force

$htmlPath = Join-Path $root 'website\index.html'
$expectedSetupName = "MacDock-Setup-$Version-x64.exe"
if ((-not $SkipWebsiteSync) -and (Test-Path $htmlPath)) {
    $html = Get-Content $htmlPath -Raw -Encoding UTF8
    $html = [regex]::Replace($html, 'MacDock-Setup-[0-9]+\.[0-9]+\.[0-9]+-x64\.exe', $expectedSetupName)
    $html = [regex]::Replace($html, 'CHANGELOG-v[0-9]+\.[0-9]+\.[0-9]+\.md', "CHANGELOG-v$Version.md")
    $html = [regex]::Replace($html, '"softwareVersion":\s*"[0-9]+\.[0-9]+\.[0-9]+"', "`"softwareVersion`": `"$Version`"")
    $html = [regex]::Replace($html, 'MacDock [0-9]+\.[0-9]+\.[0-9]+', "MacDock $Version")
    $html = [regex]::Replace($html, 'MacDock v[0-9]+\.[0-9]+\.[0-9]+', "MacDock v$Version")
    $html = [regex]::Replace($html, '<span class="version-chip"([^>]*)>v[0-9]+\.[0-9]+\.[0-9]+</span>', "<span class=`"version-chip`"`$1>v$Version</span>")
    $html = [regex]::Replace($html, '<span class="intro-ver"([^>]*)>[0-9]+\.[0-9]+\.[0-9]+</span>', "<span class=`"intro-ver`"`$1>$Version</span>")
    $html = [regex]::Replace($html, '<span class="ver-pill"([^>]*)>v[0-9]+\.[0-9]+\.[0-9]+</span>', "<span class=`"ver-pill`"`$1>v$Version</span>")
    $html = [regex]::Replace($html, '>[0-9]+\.[0-9]+\.[0-9]+ 旗舰升级<', ">$Version 旗舰升级<")
    $html = [regex]::Replace($html, '立即下载 [0-9]+\.[0-9]+\.[0-9]+', "立即下载 $Version")
    $html = [regex]::Replace($html, '前往夸克网盘下载 v[0-9]+\.[0-9]+\.[0-9]+ 官方安装包', "前往夸克网盘下载 v$Version 官方安装包")
    $html = [regex]::Replace($html, '前往百度网盘下载 v[0-9]+\.[0-9]+\.[0-9]+ 官方安装包', "前往百度网盘下载 v$Version 官方安装包")
    $html = [regex]::Replace($html, '跳转夸克网盘获取 v[0-9]+\.[0-9]+\.[0-9]+', "跳转夸克网盘获取 v$Version")
    $html = [regex]::Replace($html, '跳转百度网盘获取 v[0-9]+\.[0-9]+\.[0-9]+', "跳转百度网盘获取 v$Version")
    $html = [regex]::Replace($html, 'id="heroSetupMeta">v[0-9]+\.[0-9]+\.[0-9]+', "id=`"heroSetupMeta`">v$Version")
    $html = [regex]::Replace($html, 'id="heroBaiduMeta">v[0-9]+\.[0-9]+\.[0-9]+', "id=`"heroBaiduMeta`">v$Version")
    $html = [regex]::Replace($html, 'id="heroZipMeta">v[0-9]+\.[0-9]+\.[0-9]+', "id=`"heroZipMeta`">v$Version")
    $html = [regex]::Replace($html, 'WHAT''S NEW IN [0-9]+\.[0-9]+\.[0-9]+', "WHAT'S NEW IN $Version")
    $html = [regex]::Replace($html, 'COMPLETE SUITE · V[0-9]+\.[0-9]+\.[0-9]+', "COMPLETE SUITE · V$Version")
    $html = [regex]::Replace($html, 'OFFICIAL KEYNOTE FILM · V[0-9]+\.[0-9]+\.[0-9]+', "OFFICIAL KEYNOTE FILM · V$Version")
    $html = [regex]::Replace($html, 'MAC DOCK [0-9]+\.[0-9]+\.[0-9]+ · FINAL FLAGSHIP', "MAC DOCK $Version · FINAL FLAGSHIP")
    $html = [regex]::Replace($html, '⚡ [0-9]+\.[0-9]+\.[0-9]+ 全部核心升级', "⚡ $Version 全部核心升级")
    $html = [regex]::Replace($html, '立即获取 [0-9]+\.[0-9]+\.[0-9]+ 安装包', "立即获取 $Version 安装包")
    $html = [regex]::Replace($html, 'NATIVE C\+\+20 ENGINE · V[0-9]+\.[0-9]+\.[0-9]+', "NATIVE C++20 ENGINE · V$Version")
    $html = [regex]::Replace($html, '<code id="shaSetup">[0-9A-F]+</code>', "<code id=`"shaSetup`">$setupSha</code>")
    $html = [regex]::Replace($html, '(<(?:span|div)[^>]*id="dlSetupSize"[^>]*>).*?(</(?:span|div)>)', "`$1大小：<strong>$setupMb</strong> ($("{0:N0}" -f $setupInfo.Length) 字节) · 旗舰图形向导 · 自动保留历史 Dock 固定栏`$2")
    $verCompact = $Version -replace '\.', ''
    $html = [regex]::Replace($html, '(/styles\.css\?v=)[A-Za-z0-9._-]+', "`${1}$verCompact")
    $html = [regex]::Replace($html, '(/app\.js\?v=)[A-Za-z0-9._-]+', "`${1}$verCompact")
    $html = [regex]::Replace($html, '(/assets/app-icon\.png\?v=)[A-Za-z0-9._-]+', "`${1}$verCompact")
    $html = [regex]::Replace($html, '(/favicon\.png\?v=)[A-Za-z0-9._-]+', "`${1}$verCompact")
    $html = [regex]::Replace($html, '(/apple-touch-icon\.png\?v=)[A-Za-z0-9._-]+', "`${1}$verCompact")
    [System.IO.File]::WriteAllText($htmlPath, $html, $utf8NoBom)
}

$appJsPath = Join-Path $root 'website\app.js'
if ((-not $SkipWebsiteSync) -and (Test-Path $appJsPath)) {
    Sync-RegexInFile $appJsPath @{
        'MacDock-Setup-[0-9]+\.[0-9]+\.[0-9]+-x64\.exe' = $expectedSetupName
        '/\* v[0-9]+\.[0-9]+\.[0-9]+-quark-sync \*/'     = "/* v$Version-quark-sync */"
    }
}

# 自动同步生成官网唯一更新源清单 website/version.json（优先从 changelogs\CHANGELOG-v<ver>.md 提取摘要，避免写死旧版本文案）
$effectiveNotes = $ReleaseNotes
if ([string]::IsNullOrWhiteSpace($effectiveNotes)) {
    $changelogPath = Join-Path $root "changelogs\CHANGELOG-v$Version.md"
    if (Test-Path $changelogPath) {
        $clLines = Get-Content $changelogPath -Encoding UTF8
        $items = @()
        foreach ($line in $clLines) {
            if ($line -match '^###\s+(?:\d+\.\s*)?(.+)$') {
                $items += $Matches[1].Trim()
            }
        }
        if ($items.Count -eq 0) {
            foreach ($line in $clLines) {
                if ($line -match '^-\s+(.+)$') {
                    $clean = ($Matches[1] -replace '\*\*|`', '').Trim()
                    if ($clean) { $items += $clean }
                    if ($items.Count -ge 4) { break }
                }
            }
        }
        if ($items.Count -gt 0) {
            $numbered = for ($i = 0; $i -lt $items.Count; $i++) { "$($i + 1)) $($items[$i])" }
            $effectiveNotes = "MacDock v$Version 正式更新：" + ($numbered -join '；') + '。'
        }
    }
    if ([string]::IsNullOrWhiteSpace($effectiveNotes)) {
        $effectiveNotes = "MacDock v$Version 正式发布，详见 CHANGELOG-v$Version.md。"
    }
}

if (-not $SkipWebsiteSync) {
$verJsonPath = Join-Path $root 'website\version.json'
$verPayload = [ordered]@{
    version           = $Version
    tag_name          = "v$Version"
    published_at      = (Get-Date).ToString('yyyy-MM-ddTHH:mm:sszzz')
    html_url          = 'https://macdock-win.pages.dev/#download'
    quark_url         = 'https://pan.quark.cn/s/5cda6f6ae11d'
    quark_code        = ''
    quark_token       = ''
    baidu_url         = 'https://pan.baidu.com/s/17rabgHIWMRt87PayMdm5WA?pwd=985q'
    baidu_code        = '985q'
    compat_rules_url  = 'https://macdock-win.pages.dev/compat_rules.json'
    download_url      = "https://macdock-win.pages.dev/downloads/$expectedSetupName"
    setupSizeBytes    = $setupInfo.Length
    sha256_setup      = $setupSha
    notes             = $effectiveNotes
    assets            = @(
        [ordered]@{
            name                  = $expectedSetupName
            size                  = $setupInfo.Length
            browser_download_url  = "https://macdock-win.pages.dev/downloads/$expectedSetupName"
        }
    )
} | ConvertTo-Json -Depth 5
[System.IO.File]::WriteAllText($verJsonPath, $verPayload, $utf8NoBom)

# 6.5 官网唯一官方旗舰安装包强一致性审计（严防旧版包名或便携包残留！）
if (-not (Test-Path (Join-Path $webDl $expectedSetupName))) {
    throw "ERROR: website/downloads missing expected $expectedSetupName!"
}
$dlFiles = Get-ChildItem $webDl -File
if ($dlFiles.Count -ne 1 -or $dlFiles[0].Name -ne $expectedSetupName) {
    throw "ERROR: website/downloads must contain ONLY $expectedSetupName, found: $($dlFiles.Name -join ', ')"
}
$verifyHtml = Get-Content $htmlPath -Raw -Encoding UTF8
$setupMatches = [regex]::Matches($verifyHtml, 'MacDock-Setup-[0-9]+\.[0-9]+\.[0-9]+-x64\.exe') | ForEach-Object { $_.Value } | Select-Object -Unique
$zipMatches   = [regex]::Matches($verifyHtml, 'MacDock-v[0-9]+\.[0-9]+\.[0-9]+-win64-portable\.zip') | ForEach-Object { $_.Value } | Select-Object -Unique
if (($setupMatches -join ',') -ne $expectedSetupName -or $zipMatches.Count -gt 0) {
    throw "ERROR: website/index.html package filename mismatch! setup=[$($setupMatches -join ',')] staleZip=[$($zipMatches -join ',')]"
}
Write-Host "Website Package Audit Passed: ONLY $expectedSetupName 100% unified across downloads/, index.html & version.json!" -ForegroundColor Green
} else {
    Write-Host "SkipWebsiteSync active: preserved existing website/ manifests while validating dist/ installer." -ForegroundColor DarkCyan
}

Write-Host "Official Installer : $setupOut ($setupMb, $($setupInfo.Length) bytes) | SHA256=$setupSha" -ForegroundColor Cyan

# 7. 若本机需要自动卸载老版本并安装运行新版本（保留个人配置并注册管理员零延迟开机自启计划任务）
if ($InstallLive) {
    Write-Host "Auto-uninstalling previous version & deploying MacDock v$Version live..." -ForegroundColor Yellow
    $proc = Start-Process -FilePath $setupOut -ArgumentList '/S /upgrade-notify' -Wait -PassThru
    if ($proc.ExitCode -ne 0) {
        throw "ERROR: Live installer exited with non-zero code $($proc.ExitCode)!"
    }
    $liveDir = (Get-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\MacDock' -ErrorAction SilentlyContinue).InstallLocation
    if (-not $liveDir) { $liveDir = "$env:LOCALAPPDATA\Programs\MacDock" }
    $liveExe = Join-Path $liveDir 'MacDock.exe'
    Start-Sleep -Milliseconds 1500
    if (-not (Get-Process MacDock -ErrorAction SilentlyContinue)) {
        Start-Process -FilePath $liveExe -ArgumentList '--upgrade-notify' -WorkingDirectory $liveDir
        Start-Sleep -Milliseconds 1200
    }
    $p = Get-Process MacDock -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($p) {
        Write-Host "Live MacDock upgraded -> PID=$($p.Id) Path=$($p.Path) Version=$((Get-Item $p.Path).VersionInfo.FileVersion)" -ForegroundColor Green
    }
}
