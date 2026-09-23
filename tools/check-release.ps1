# Не даём упаковать архив, у которого окно, ресурсы Windows и журнал изменений
# называют разные версии. Скрипт только читает файлы, поэтому его можно запускать в CI.
param([string]$Root = (Split-Path -Parent $PSScriptRoot))

$ErrorActionPreference = "Stop"

function Read-ReleaseFile([string]$RelativePath) {
    $path = Join-Path $Root $RelativePath
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Нет обязательного файла: $RelativePath"
    }
    return Get-Content -LiteralPath $path -Raw -Encoding UTF8
}

function Read-OneVersion([string]$Content, [string]$Pattern, [string]$Label) {
    $found = [regex]::Matches($Content, $Pattern)
    if ($found.Count -ne 1) {
        throw "$Label должен быть указан ровно один раз; найдено: $($found.Count)"
    }
    return $found[0].Groups['version'].Value
}

function Assert-Version([string]$Actual, [string]$Expected, [string]$Label) {
    if ($Actual -cne $Expected) {
        throw "${Label}: версия $Actual не совпадает с $Expected из kVersion"
    }
}

try {
    $header = Read-ReleaseFile "src\app\Install.h"
    $version = Read-OneVersion $header `
        '(?m)^[ \t]*(?:inline[ \t]+)?const[ \t]+char[ \t]*\*[ \t]*kVersion[ \t]*=[ \t]*"(?<version>[^"]+)"[ \t]*;' `
        'src/app/Install.h: kVersion'
    if ($version -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') {
        throw "kVersion должен иметь вид MAJOR.MINOR.PATCH: $version"
    }
    foreach ($part in $version.Split('.')) {
        $number = 0
        if (-not [int]::TryParse($part, [ref]$number) -or $number -gt 65535) {
            throw "Часть версии не помещается в ресурс Windows (0..65535): $part"
        }
    }
    $windowsVersion = "$version.0"
    $resource = Read-ReleaseFile "res\app.rc"
    foreach ($field in @('FILEVERSION', 'PRODUCTVERSION')) {
        $pattern = '(?m)^[ \t]*' + $field + '[ \t]+(?<version>[0-9]+(?:[ \t]*,[ \t]*[0-9]+){3})[ \t]*\r?$'
        $actual = Read-OneVersion $resource $pattern "res/app.rc: $field"
        $actual = ($actual -replace '[ \t]', '') -replace ',', '.'
        Assert-Version $actual $windowsVersion "res/app.rc: $field"
    }
    foreach ($field in @('FileVersion', 'ProductVersion')) {
        $pattern = '(?m)^[ \t]*VALUE[ \t]+"' + $field + '"[ \t]*,[ \t]*"(?<version>[^"]+)"[ \t]*\r?$'
        $actual = Read-OneVersion $resource $pattern "res/app.rc: $field"
        Assert-Version $actual $windowsVersion "res/app.rc: $field"
    }

    # У Common-Controls тоже есть assemblyIdentity: её версию с версией Vinyl не смешиваем.
    $manifest = New-Object System.Xml.XmlDocument
    $manifest.XmlResolver = $null
    $manifest.LoadXml((Read-ReleaseFile "res\app.manifest.in"))
    $identity = $manifest.SelectNodes("/*[local-name()='assembly']/*[local-name()='assemblyIdentity']")
    if ($identity.Count -ne 1) {
        throw "res/app.manifest.in: нужна одна корневая assemblyIdentity"
    }
    Assert-Version $identity[0].GetAttribute('version') $windowsVersion 'res/app.manifest.in: assemblyIdentity'

    $changelog = Read-ReleaseFile "CHANGELOG.md"
    $escapedVersion = [regex]::Escape($version)
    $heading = [regex]::Matches($changelog,
        '(?m)^##[ \t]+(?:' + $escapedVersion + '|\[' + $escapedVersion + '\])(?:[ \t]+[^\r\n]*)?\r?$')
    if ($heading.Count -ne 1) {
        throw "CHANGELOG.md: нужен ровно один раздел ## $version"
    }
    $notes = $changelog.Substring($heading[0].Index + $heading[0].Length)
    $nextHeading = [regex]::Match($notes, '(?m)^##[ \t]+')
    if ($nextHeading.Success) { $notes = $notes.Substring(0, $nextHeading.Index) }
    if ([string]::IsNullOrWhiteSpace($notes)) {
        throw "CHANGELOG.md: раздел $version пуст, добавьте описание релиза"
    }
    Write-Host "Релизные метаданные согласованы: $version"
    exit 0
} catch {
    Write-Host "Проверка релиза не пройдена: $($_.Exception.Message)"
    exit 1
}
