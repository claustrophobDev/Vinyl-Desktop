# Одни и те же команды для чистой машины, упаковщика и CI. Не устанавливаем Visual
# Studio за пользователя и не подменяем отсутствующий ARM64-компилятор сборкой x64.
param(
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64',
    [string]$Build = '',
    [string]$Deps = 'E:\dev\deps',
    [switch]$ConfigureOnly
)

$ErrorActionPreference = 'Stop'
$Architecture = $Architecture.ToLowerInvariant()
$root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($Build)) {
    $Build = if ($Architecture -eq 'arm64') { 'build-arm64' } else { 'build-release' }
}
if (-not [IO.Path]::IsPathRooted($Build)) { $Build = Join-Path $root $Build }
$Build = [IO.Path]::GetFullPath($Build)
$Deps = [IO.Path]::GetFullPath($Deps)
if (-not (Test-Path -LiteralPath (Join-Path $Deps 'nlohmann-json\json.hpp') -PathType Leaf)) {
    throw "Нет json.hpp. Выполните tools/bootstrap-deps.ps1 -Deps `"$Deps`" -HeadersOnly"
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Не найден Visual Studio Installer/vswhere. Нужны Visual Studio Build Tools с C++ и Windows SDK.'
}
$installations = @(& $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)
$vcvars = $null
foreach ($installation in $installations) {
    $versionFile = Join-Path $installation 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt'
    if (-not (Test-Path -LiteralPath $versionFile)) { continue }
    $toolsVersion = (Get-Content -LiteralPath $versionFile -Raw).Trim()
    $compiler = Join-Path $installation "VC\Tools\MSVC\$toolsVersion\bin\Hostx64\$Architecture\cl.exe"
    if (Test-Path -LiteralPath $compiler -PathType Leaf) {
        $vcvars = Join-Path $installation 'VC\Auxiliary\Build\vcvarsall.bat'
        break
    }
}
if (-not $vcvars -or -not (Test-Path -LiteralPath $vcvars -PathType Leaf)) {
    if ($Architecture -eq 'arm64') {
        throw 'Не установлен MSVC ARM64: нужен компонент C++ ARM64 build tools (Microsoft.VisualStudio.Component.VC.Tools.ARM64) и Windows SDK. Установите его через Visual Studio Installer; эта команда ничего не устанавливает.'
    }
    throw 'Не найден MSVC x64: установите C++ x64/x86 build tools и Windows SDK через Visual Studio Installer.'
}

$cachePath = Join-Path $Build 'CMakeCache.txt'
if (Test-Path -LiteralPath $cachePath) {
    $cache = Get-Content -LiteralPath $cachePath -Raw
    if ($cache -notmatch '(?m)^CMAKE_GENERATOR:INTERNAL=NMake Makefiles\r?$') {
        throw "В $Build другой генератор. Укажите новую папку через -Build; существующую сборку не удаляем."
    }
    if ($cache -match '(?m)^VINYL_TARGET_ARCH:STRING=([^\r\n]+)' -and $Matches[1] -ne $Architecture) {
        throw "В $Build уже настроена архитектура $($Matches[1]). Укажите отдельную папку через -Build."
    }
}

$vcvarsTarget = if ($Architecture -eq 'arm64') { 'x64_arm64' } else { 'x64' }
Write-Host "MSVC $Architecture ($vcvarsTarget), сборка: $Build"
# Через cmd запускаем только штатный vcvarsall. Пути CMake передаём отдельными
# аргументами PowerShell, чтобы пробелы и символы оболочки не меняли команду.
$environmentLines = & $env:ComSpec /d /s /c "`"$vcvars`" $vcvarsTarget >nul && set"
if ($LASTEXITCODE -ne 0) { throw "vcvarsall $vcvarsTarget завершился с ошибкой $LASTEXITCODE" }
$savedEnvironment = @{}
try {
    foreach ($line in $environmentLines) {
        if ($line -notmatch '^([^=]+)=(.*)$') { continue }
        $name = $Matches[1]
        $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $Matches[2], 'Process')
    }
    $cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
    & $cmake -S $root -B $Build -G 'NMake Makefiles' '-DCMAKE_BUILD_TYPE=Release' `
        '-DVINYL_REQUIRE_ADMIN=OFF' "-DVINYL_TARGET_ARCH=$Architecture" "-DVINYL_DEPS_DIR=$Deps"
    if ($LASTEXITCODE -ne 0) { throw "Настройка CMake завершилась с ошибкой $LASTEXITCODE" }
    if (-not $ConfigureOnly) {
        & $cmake --build $Build
        if ($LASTEXITCODE -ne 0) { throw "Сборка CMake завершилась с ошибкой $LASTEXITCODE" }
    }
} finally {
    foreach ($name in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
}
