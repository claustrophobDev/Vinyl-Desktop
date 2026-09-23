# Фикстуры лежат в отдельной временной папке: версии настоящего проекта не меняем.
param([string]$Root = (Split-Path -Parent $PSScriptRoot))

$ErrorActionPreference = "Stop"
$checker = Join-Path $Root "tools\check-release.ps1"
$engine = (Get-Command powershell.exe -ErrorAction Stop).Source
$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\', '/')
$fixture = Join-Path $tempRoot ("Vinyl-release-tests-" + [Guid]::NewGuid().ToString('N'))
$checks = 0

$baseHeader = 'inline const char* kVersion = "1.10.0";'
$baseResource = @'
FILEVERSION 1,10,0,0
PRODUCTVERSION 1,10,0,0
VALUE "FileVersion", "1.10.0.0"
VALUE "ProductVersion", "1.10.0.0"
'@
$baseManifest = @'
<assembly xmlns="urn:schemas-microsoft-com:asm.v1">
  <assemblyIdentity name="Vinyl" version="1.10.0.0"/>
  <dependency><dependentAssembly><assemblyIdentity name="Common-Controls" version="6.0.0.0"/></dependentAssembly></dependency>
</assembly>
'@
$baseNotes = "# Changes`n`n## 1.10.0`n`n- Fixed connection startup.`n`n## 1.9.0`n`n- Previous release.`n"

function Set-Fixture([string]$Header = $baseHeader, [string]$Resource = $baseResource,
                     [string]$Manifest = $baseManifest, [string]$Notes = $baseNotes) {
    Set-Content -LiteralPath (Join-Path $fixture "src\app\Install.h") -Value $Header -Encoding UTF8
    Set-Content -LiteralPath (Join-Path $fixture "res\app.rc") -Value $Resource -Encoding UTF8
    Set-Content -LiteralPath (Join-Path $fixture "res\app.manifest.in") -Value $Manifest -Encoding UTF8
    Set-Content -LiteralPath (Join-Path $fixture "CHANGELOG.md") -Value $Notes -Encoding UTF8
}

function Assert-Release([string]$Name, [int]$ExpectedExit, [string]$ExpectedMessage = '') {
    $output = (& $engine -NoProfile -ExecutionPolicy Bypass -File $checker -Root $fixture 2>&1 | Out-String)
    $actualExit = $LASTEXITCODE
    if ($actualExit -ne $ExpectedExit -or ($ExpectedMessage -and -not $output.Contains($ExpectedMessage))) {
        throw "${Name}: ожидался код $ExpectedExit и сообщение '$ExpectedMessage', получен $actualExit. $output"
    }
    $script:checks++
    Write-Host "OK: $Name"
}

try {
    New-Item -ItemType Directory -Path (Join-Path $fixture "src\app") -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $fixture "res") -Force | Out-Null
    Set-Fixture
    Assert-Release 'Согласованные версии и отдельная версия Common-Controls' 0

    foreach ($field in @('FILEVERSION', 'PRODUCTVERSION')) {
        Set-Fixture -Resource ($baseResource.Replace("$field 1,10,0,0", "$field 1,9,0,0"))
        Assert-Release "Расхождение $field" 1 "res/app.rc: $field"
    }
    foreach ($field in @('FileVersion', 'ProductVersion')) {
        Set-Fixture -Resource ($baseResource.Replace(('"' + $field + '", "1.10.0.0"'), ('"' + $field + '", "1.9.0.0"')))
        Assert-Release "Расхождение $field" 1 "res/app.rc: $field"
    }
    Set-Fixture -Manifest ($baseManifest.Replace('version="1.10.0.0"', 'version="1.9.0.0"'))
    Assert-Release 'Расхождение манифеста' 1 'res/app.manifest.in: assemblyIdentity'
    Set-Fixture -Header ($baseHeader.Replace('1.10.0', '1.11.0'))
    Assert-Release 'Расхождение kVersion' 1 'kVersion'
    Set-Fixture -Header ($baseHeader.Replace('1.10.0', '1.10'))
    Assert-Release 'Некорректная версия' 1 'MAJOR.MINOR.PATCH'
    Set-Fixture -Resource ($baseResource + "`nFILEVERSION 1,10,0,0")
    Assert-Release 'Дублирующее поле версии' 1 'FILEVERSION'

    Set-Fixture -Notes ($baseNotes.Replace('## 1.10.0', '## 1.10.1'))
    Assert-Release 'Нет раздела текущей версии' 1 'CHANGELOG.md'
    Set-Fixture -Notes "# Changes`n`n## 1.10.0`n`n## 1.9.0`n`n- Previous release.`n"
    Assert-Release 'Пустое описание релиза' 1 'CHANGELOG.md'
    Set-Fixture
    Remove-Item -LiteralPath (Join-Path $fixture "CHANGELOG.md")
    Assert-Release 'Нет журнала изменений' 1 'CHANGELOG.md'
    Set-Fixture -Notes ($baseNotes.Replace('## 1.10.0', '## [1.10.0] - 2026-09-23'))
    Assert-Release 'Раздел со скобками и датой' 0

    # Проверяем сам вход в упаковку, не собирая и не подписывая реальные бинарники.
    $fixtureTools = Join-Path $fixture "tools"
    New-Item -ItemType Directory -Path $fixtureTools | Out-Null
    Copy-Item -LiteralPath $checker -Destination $fixtureTools
    $packPath = Join-Path $Root "tools\pack.ps1"
    Copy-Item -LiteralPath $packPath -Destination $fixtureTools
    Set-Fixture -Notes '# Нет описания текущего релиза'
    $packOutput = (& $engine -NoProfile -ExecutionPolicy Bypass -File (Join-Path $fixtureTools "pack.ps1") `
        -NoBuild -NoZip -NoSign 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 1 -or -not $packOutput.Contains('CHANGELOG.md') -or
        (Test-Path -LiteralPath (Join-Path $fixture "outputs"))) {
        throw "Упаковка не остановилась на проверке метаданных: $packOutput"
    }
    $checks++
    Write-Host 'OK: Упаковка проверяет метаданные до работы с файлами'

    # Берём только функцию проверки пути: её результат проверяем, ничего не удаляя.
    $parseTokens = $null
    $parseErrors = $null
    $packAst = [Management.Automation.Language.Parser]::ParseFile($packPath, [ref]$parseTokens, [ref]$parseErrors)
    if ($parseErrors.Count -ne 0) { throw 'Не удалось разобрать pack.ps1' }
    $guardAst = $packAst.Find({ param($node)
        $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Resolve-RemovalDirectory'
    }, $true)
    if ($null -eq $guardAst) { throw 'Нет защиты пути удаления в pack.ps1' }
    $guardDefinition = [scriptblock]::Create($guardAst.Extent.Text)
    $guardProbe = {
        param($Workspace, $Definition, $Target)
        $root = $Workspace
        . $Definition
        Resolve-RemovalDirectory $Target
    }
    $buildFixture = Join-Path $fixture "build"
    New-Item -ItemType Directory -Path $buildFixture | Out-Null
    $allowed = & $guardProbe $fixture $guardDefinition $buildFixture
    if ($allowed -ne $buildFixture) { throw "Неверный разрешённый путь: $allowed" }
    $checks++
    Write-Host 'OK: Подпапка сборки разрешена'
    foreach ($unsafe in @($fixture, $tempRoot, (Join-Path $buildFixture '..\..'))) {
        $rejected = $false
        try { $null = & $guardProbe $fixture $guardDefinition $unsafe } catch { $rejected = $true }
        if (-not $rejected) { throw "Разрешён опасный путь удаления: $unsafe" }
        $checks++
    }
    Write-Host 'OK: Корень проекта, внешняя папка и выход через .. отклонены'
    Write-Host "Релизные метаданные: $checks проверок пройдено"
} finally {
    # Имя уникально и создано нами; всё равно сверяем конечный путь перед удалением.
    if (Test-Path -LiteralPath $fixture) {
        $resolvedFixture = (Resolve-Path -LiteralPath $fixture).ProviderPath
        $expectedFixture = [IO.Path]::GetFullPath($fixture)
        if ($resolvedFixture -cne $expectedFixture -or
            -not $resolvedFixture.StartsWith($tempRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
            (Get-Item -LiteralPath $resolvedFixture).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Небезопасный путь временной папки: $resolvedFixture"
        }
        Remove-Item -LiteralPath $resolvedFixture -Recurse -Force
    }
}
