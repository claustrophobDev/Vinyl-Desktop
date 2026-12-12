param(
    [string]$Wdk = (Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Windows Kits\10'),
    [ValidatePattern('^\d+\.\d+\.\d+\.\d+$')][string]$SdkVersion
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'driver\deck'
$headers = Join-Path $root 'src'
$output = Join-Path $root 'build-release\deck'
$Wdk = (Resolve-Path -LiteralPath $Wdk).Path

$programFilesX86 = [Environment]::GetFolderPath('ProgramFilesX86')
$vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
$vcvars = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Auxiliary\Build\vcvarsall.bat' | Select-Object -First 1
if (-not $vcvars) { throw 'Не найден MSVC x64.' }

$kitArgument = if ($SdkVersion) { " $SdkVersion" } else { '' }
$variables = & $env:ComSpec /d /s /c ('"' + $vcvars + '" x64' + $kitArgument + ' >nul && set')
if ($LASTEXITCODE -ne 0) { throw 'Не удалось настроить MSVC x64.' }

$saved = @{}
try {
    foreach ($line in $variables) {
        if ($line -notmatch '^([^=]+)=(.*)$') { continue }
        $name = $Matches[1]
        $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $Matches[2], 'Process')
    }

    $version = $env:WindowsSDKVersion.TrimEnd('\')
    $km = Join-Path $Wdk "Include\$version\km"
    $libs = Join-Path $Wdk "Lib\$version\km\x64"
    if (-not (Test-Path -LiteralPath (Join-Path $km 'ntddk.h') -PathType Leaf)) {
        throw "Нет заголовков WDK $version в $km."
    }
    New-Item -ItemType Directory -Force -Path $output | Out-Null

    $driverObject = Join-Path $output 'Deck.obj'
    $driver = Join-Path $output 'VinylDeck.sys'
    $compile = @(
        '/nologo', '/c', '/TC', '/kernel', '/std:c17', '/O2', '/GS', '/Zl', '/W4', '/WX', '/utf-8',
        '/D_AMD64_', '/DAMD64', '/D_WIN64', '/D_WIN32_WINNT=0x0A00', '/DNTDDI_VERSION=0x0A000000',
        "/I$km", "/I$headers", "/Fo$driverObject", (Join-Path $source 'Deck.c')
    )
    & cl.exe @compile
    if ($LASTEXITCODE -ne 0) { throw 'Не удалось скомпилировать Vinyl Deck.' }

    $resource = Join-Path $output 'Deck.res'
    & rc.exe /nologo "/fo$resource" (Join-Path $source 'Deck.rc')
    if ($LASTEXITCODE -ne 0) { throw 'Не удалось собрать ресурс версии Vinyl Deck.' }

    $link = @(
        '/nologo', '/driver', '/subsystem:native', '/entry:GsDriverEntry', '/machine:x64',
        '/nodefaultlib', '/incremental:no', '/manifest:no', "/out:$driver", $driverObject, $resource,
        (Join-Path $libs 'ntoskrnl.lib'), (Join-Path $libs 'wdmsec.lib'),
        (Join-Path $libs 'bufferoverflowfastfailk.lib')
    )
    & link.exe @link
    if ($LASTEXITCODE -ne 0) { throw 'Не удалось скомпоновать Vinyl Deck.' }

    $probe = Join-Path $output 'VinylDeckProbe.exe'
    $probeObject = Join-Path $output 'DeckProbe.obj'
    & cl.exe /nologo /std:c++20 /W4 /WX /O2 /MT /utf-8 "/I$headers" "/Fo$probeObject" "/Fe$probe" (Join-Path $source 'DeckProbe.cpp') /link /incremental:no
    if ($LASTEXITCODE -ne 0) { throw 'Не удалось собрать VinylDeckProbe.' }

    Write-Host $driver
    Write-Host $probe
} finally {
    foreach ($name in $saved.Keys) {
        [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process')
    }
}
