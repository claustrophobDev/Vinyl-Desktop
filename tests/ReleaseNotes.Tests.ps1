# Описание выпуска и проверки перед публикацией. Всё во временной папке: настоящий
# CHANGELOG и сеть не трогаем. publish.ps1 проверяем только до первого обращения к gh.
param([string]$Root = '')
$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($Root)) { $Root = Split-Path -Parent $PSScriptRoot }
$notesTool = Join-Path $Root 'tools\release-notes.ps1'
$publishTool = Join-Path $Root 'tools\publish.ps1'
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('Vinyl-notes-tests-' + [Guid]::NewGuid().ToString('N'))
$checks = 0

$hashMain = 'a' * 64
$hashArm = 'b' * 64
$goodLog = @"
# Изменения

## 2.0.0

Главное в выпуске: быстрее подключается.
Обновляться стоит всем.

- первый пункт, который
  переносится на вторую строку
- второй пункт

## 1.9.0

Старый выпуск.

- старое
"@

function Write-Fixture([string]$Log, [string]$Sums) {
    [IO.File]::WriteAllText((Join-Path $fixture 'CHANGELOG.md'), $Log, (New-Object Text.UTF8Encoding $false))
    [IO.File]::WriteAllText((Join-Path $fixture 'SHA256SUMS.txt'), $Sums, (New-Object Text.UTF8Encoding $false))
}

# Скрипты зовём в этом же процессе: через дочерний powershell кириллица в сообщениях
# превращается в вопросы, и сверять пришлось бы только латинские обрывки.
function Invoke-Tool([scriptblock]$Call) {
    try {
        & $Call | Out-Null
        return ''
    } catch {
        $message = $_.Exception.Message
        if (-not $message) { $message = 'упал без сообщения' }
        return $message
    }
}

function Invoke-Notes([string]$Name, [string]$ExpectedError = '', [switch]$Unsigned) {
    $out = Join-Path $fixture 'notes.md'
    if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out }
    $sums = Join-Path $fixture 'SHA256SUMS.txt'
    $error_ = Invoke-Tool { & $notesTool -Root $fixture -Version '2.0.0' -Sums $sums -Out $out -Unsigned:$Unsigned }
    if ($ExpectedError) {
        if (-not $error_.Contains($ExpectedError)) { throw "${Name}: ожидался отказ '$ExpectedError', получено '$error_'" }
    } elseif ($error_) {
        throw "${Name}: неожиданный отказ '$error_'"
    }
    $script:checks++
    if (-not $ExpectedError) { return [IO.File]::ReadAllText($out, [Text.Encoding]::UTF8) }
}

function Assert-True([string]$Name, [bool]$Condition) {
    if (-not $Condition) { throw "ПРОВАЛ: $Name" }
    $script:checks++
}

# Проверки публикации обязаны отказать до сети. Настоящий gh подменяем функцией,
# которая падает с узнаваемым текстом: дошли до него — значит, проверка дырявая.
function gh { throw 'тест дошёл до gh' }

New-Item -ItemType Directory -Path $fixture | Out-Null
try {
    # --- обычный выпуск ---
    Write-Fixture $goodLog "$hashMain  Vinyl-2.0.0.zip`n"
    $notes = Invoke-Notes 'обычный выпуск'
    $lines = $notes -split "`r?`n"
    # анонс — первый абзац, склеенный в одну строку: FOVRIN берёт его целиком
    Assert-True 'анонс первым' ($lines[0] -eq 'Главное в выпуске: быстрее подключается. Обновляться стоит всем.')
    # многострочный пункт склеен, иначе сайт покажет обрывок
    Assert-True 'пункт склеен' ($lines -contains '- первый пункт, который переносится на вторую строку')
    Assert-True 'второй пункт' ($lines -contains '- второй пункт')
    # соседний выпуск в описание не утекает
    Assert-True 'чужой раздел не попал' (-not $notes.Contains('старое'))
    Assert-True 'хеш в тексте' ($notes.Contains("$hashMain  Vinyl-2.0.0.zip"))
    Assert-True 'без arm64 так и сказано' ($notes.Contains('Сборки под ARM64 в этом выпуске нет'))
    Assert-True 'строки arm64 в таблице нет' (-not $notes.Contains('| ARM64 |'))
    # пункты списков во всём тексте только из CHANGELOG: сайт считает их изменениями
    Assert-True 'других пунктов нет' ((@($lines | Where-Object { $_ -match '^\s*[-*]\s' })).Count -eq 2)
    Assert-True 'подписанный выпуск называет подпись' ($notes.Contains('подписаны самоподписанным сертификатом'))

    # --- без подписи: подпись не обещаем ни в тексте, ни в обновлении ---
    $notes = Invoke-Notes 'без подписи' -Unsigned
    Assert-True 'без подписи так и сказано' ($notes.Contains('в этом выпуске без подписи'))
    Assert-True 'подпись не обещана' (-not $notes.Contains('подписаны самоподписанным') -and -not $notes.Contains('сумму и подпись'))

    # --- с arm64 ---
    Write-Fixture $goodLog "$hashMain  Vinyl-2.0.0.zip`n$hashArm  Vinyl-2.0.0-arm64.zip`n"
    $notes = Invoke-Notes 'с arm64'
    Assert-True 'arm64 в таблице' ($notes.Contains('| ARM64 | `Vinyl-2.0.0-arm64.zip` |'))
    Assert-True 'оба хеша' ($notes.Contains("$hashArm  Vinyl-2.0.0-arm64.zip"))
    Assert-True 'без оговорки про arm64' (-not $notes.Contains('Сборки под ARM64 в этом выпуске нет'))

    # --- отказы ---
    $noLead = $goodLog -replace "Главное в выпуске: быстрее подключается.`r?`nОбновляться стоит всем.`r?`n`r?`n", ''
    Write-Fixture $noLead "$hashMain  Vinyl-2.0.0.zip`n"
    Invoke-Notes 'без вводного абзаца' 'нет вводного абзаца' | Out-Null

    Write-Fixture ($goodLog -replace '## 2\.0\.0', '## 2.0.1') "$hashMain  Vinyl-2.0.0.zip`n"
    Invoke-Notes 'нет раздела версии' 'нужен ровно один раздел' | Out-Null

    Write-Fixture $goodLog "$hashArm  Vinyl-2.0.0-arm64.zip`n"
    Invoke-Notes 'нет основного архива' 'нет строки для Vinyl-2.0.0.zip' | Out-Null

    Write-Fixture $goodLog "$hashMain  Vinyl-2.0.0.zip`n$hashArm  Vinyl-1.9.0.zip`n"
    Invoke-Notes 'хеш прошлой версии' 'чужой файл Vinyl-1.9.0.zip' | Out-Null

    Write-Fixture $goodLog "$hashMain Vinyl-2.0.0.zip`n"
    Invoke-Notes 'кривая строка сумм' 'не в формате' | Out-Null

    # --- publish.ps1 не идёт в сеть, если суммы не сходятся с файлами ---
    $zip = Join-Path $fixture 'Vinyl-2.0.0.zip'
    [IO.File]::WriteAllText($zip, 'архив')
    $real = (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash.ToLowerInvariant()
    $notesFile = Join-Path $fixture 'notes.md'
    [IO.File]::WriteAllText($notesFile, 'описание')
    foreach ($case in @(
        @{ Name = 'чужой хеш'; Sums = "$hashMain  Vinyl-2.0.0.zip`n"; Message = 'не сходится с файлом Vinyl-2.0.0.zip' },
        @{ Name = 'лишний файл в суммах'; Sums = "$real  Vinyl-2.0.0.zip`n$hashArm  Vinyl-2.0.0-arm64.zip`n"; Message = 'но такого файла не выкладываем' },
        @{ Name = 'версия с v'; Sums = "$real  Vinyl-2.0.0.zip`n"; Message = 'без v'; Version = 'v2.0.0' }
    )) {
        [IO.File]::WriteAllText((Join-Path $fixture 'SHA256SUMS.txt'), $case.Sums)
        $version = if ($case.Version) { $case.Version } else { '2.0.0' }
        $sums = Join-Path $fixture 'SHA256SUMS.txt'
        $error_ = Invoke-Tool { & $publishTool -Root $fixture -Version $version -Notes $notesFile -Sums $sums -Files $zip }
        if (-not $error_.Contains($case.Message)) {
            throw "publish, $($case.Name): ожидался отказ '$($case.Message)', получено '$error_'"
        }
        $checks++
    }

    Write-Host "Описание и публикация выпуска: $checks проверок"
    exit 0
} catch {
    Write-Host $_.Exception.Message
    exit 1
} finally {
    Remove-Item -LiteralPath $fixture -Recurse -Force -ErrorAction SilentlyContinue
}
