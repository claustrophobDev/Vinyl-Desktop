# Проверяем защиту упаковщика на искусственных PE-файлах. Их не запускаем.
param([string]$Root = (Split-Path -Parent $PSScriptRoot))

$ErrorActionPreference = 'Stop'
$temporaryRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/')
$fixture = Join-Path $temporaryRoot ('Vinyl build tools ' + [Guid]::NewGuid().ToString('N'))
$tokens = $null
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $Root 'tools\pack.ps1'), [ref]$tokens, [ref]$errors)
if ($errors.Count -ne 0) { throw 'pack.ps1 не разбирается PowerShell' }
$guard = $ast.Find({ param($node)
    $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Assert-BinaryArchitecture'
}, $true)
if ($null -eq $guard) { throw 'Нет проверки архитектуры бинарников в pack.ps1' }
$definition = [scriptblock]::Create($guard.Extent.Text)
$checks = 0

function Assert-Pe([string]$Architecture, [string]$Path, [bool]$Allowed) {
    $accepted = $false
    try {
        & { param($Architecture, $Path, $Definition)
            . $Definition
            Assert-BinaryArchitecture $Path
        } $Architecture $Path $definition
        $accepted = $true
    } catch { }
    if ($accepted -ne $Allowed) { throw "Неверный результат PE-проверки: $Architecture, $Path" }
    $script:checks++
}

function Write-Pe([string]$Path, [uint16]$Machine) {
    $bytes = New-Object byte[] 128
    [BitConverter]::GetBytes([uint16]0x5A4D).CopyTo($bytes, 0)
    [BitConverter]::GetBytes([uint32]64).CopyTo($bytes, 0x3C)
    [BitConverter]::GetBytes([uint32]0x4550).CopyTo($bytes, 64)
    [BitConverter]::GetBytes($Machine).CopyTo($bytes, 68)
    [IO.File]::WriteAllBytes($Path, $bytes)
}

try {
    New-Item -ItemType Directory -Path $fixture | Out-Null
    $x64 = Join-Path $fixture 'x64.exe'
    $arm64 = Join-Path $fixture 'arm64.dll'
    $invalid = Join-Path $fixture 'invalid.exe'
    Write-Pe $x64 0x8664
    Write-Pe $arm64 0xAA64
    Assert-Pe 'x64' $x64 $true
    Assert-Pe 'arm64' $arm64 $true
    Assert-Pe 'arm64' $x64 $false
    Assert-Pe 'x64' $arm64 $false
    Assert-Pe 'x64' (Join-Path $fixture 'missing.exe') $false
    [IO.File]::WriteAllBytes($invalid, (New-Object byte[] 10))
    Assert-Pe 'x64' $invalid $false
    Write-Pe $invalid 0x014C
    Assert-Pe 'x64' $invalid $false
    $bytes = [IO.File]::ReadAllBytes($invalid)
    [BitConverter]::GetBytes([uint32]4096).CopyTo($bytes, 0x3C)
    [IO.File]::WriteAllBytes($invalid, $bytes)
    Assert-Pe 'x64' $invalid $false
    Write-Host "Архитектура файлов упаковки: $checks проверок пройдено"
} finally {
    if (Test-Path -LiteralPath $fixture) {
        $resolved = (Resolve-Path -LiteralPath $fixture).ProviderPath
        if ($resolved -cne [IO.Path]::GetFullPath($fixture) -or
            -not $resolved.StartsWith($temporaryRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
            ((Get-Item -LiteralPath $resolved).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Небезопасный путь удаления тестовых файлов: $resolved"
        }
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
