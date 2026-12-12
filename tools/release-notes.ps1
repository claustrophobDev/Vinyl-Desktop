# Описание выпуска для страницы загрузок. Источник один — раздел версии в CHANGELOG.md:
# вводный абзац идёт в анонс, пункты — в список изменений. Ниже добавляем, какой архив
# брать и как его проверить, с хешами прямо в тексте.
#
# Вводный абзац обязателен. Сайт FOVRIN берёт анонс из первого абзаца, который не список,
# и без него анонсом стало бы «распакуйте всю папку».
param(
    [string]$Root = '',
    [string]$Version = '',
    [Parameter(Mandatory = $true)][string]$Sums,
    [Parameter(Mandatory = $true)][string]$Out,
    # Сборка без подписи (нет сертификата под рукой): так и пишем, а не обещаем подпись.
    [switch]$Unsigned
)
$ErrorActionPreference = 'Stop'
# в продвинутом скрипте PowerShell 5.1 не даёт $PSScriptRoot в значениях по умолчанию
if ([string]::IsNullOrWhiteSpace($Root)) { $Root = Split-Path -Parent $PSScriptRoot }

function Read-Utf8([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Нет файла: $Path" }
    return [IO.File]::ReadAllText($Path, [Text.Encoding]::UTF8)
}

if ([string]::IsNullOrWhiteSpace($Version)) {
    $header = Read-Utf8 (Join-Path $Root 'src\app\Install.h')
    if ($header -notmatch 'kVersion\s*=\s*"([^"]+)"') { throw 'Не нашёл kVersion в src\app\Install.h' }
    $Version = $Matches[1]
}

# --- раздел версии ---
$changelog = (Read-Utf8 (Join-Path $Root 'CHANGELOG.md')) -replace "`r", ''
$escaped = [regex]::Escape($Version)
$heading = [regex]::Matches($changelog, '(?m)^##[ \t]+(?:' + $escaped + '|\[' + $escaped + '\])(?:[ \t]+[^\n]*)?$')
if ($heading.Count -ne 1) { throw "CHANGELOG.md: нужен ровно один раздел ## $Version" }
$section = $changelog.Substring($heading[0].Index + $heading[0].Length)
$next = [regex]::Match($section, '(?m)^##[ \t]+')
if ($next.Success) { $section = $section.Substring(0, $next.Index) }

# Пункт списка может переноситься на следующие строки с отступом. Склеиваем его в одну
# строку: на GitHub это выглядит так же, а читатели, которые берут у пункта первую строку,
# получают его целиком, а не обрывок.
$lead = New-Object System.Collections.Generic.List[string]
$tail = New-Object System.Collections.Generic.List[string]
$items = New-Object System.Collections.Generic.List[string]
$paragraph = ''
$item = ''
function Close-Paragraph {
    if ($script:paragraph) {
        if ($script:items.Count -eq 0 -and -not $script:item) { $script:lead.Add($script:paragraph) } else { $script:tail.Add($script:paragraph) }
        $script:paragraph = ''
    }
}
function Close-Item {
    if ($script:item) { $script:items.Add($script:item); $script:item = '' }
}
foreach ($line in $section.Split("`n")) {
    if ($line -match '^\s*$') { Close-Item; Close-Paragraph; continue }
    if ($line -match '^[-*]\s+(.+)$') { Close-Paragraph; Close-Item; $item = $Matches[1].Trim(); continue }
    if ($item -and $line -match '^\s+(.+)$') { $item += ' ' + $Matches[1].Trim(); continue }
    Close-Item
    $paragraph = if ($paragraph) { $paragraph + ' ' + $line.Trim() } else { $line.Trim() }
}
Close-Item
Close-Paragraph

if ($lead.Count -eq 0) {
    throw "CHANGELOG.md: у раздела $Version нет вводного абзаца. Одной-двумя фразами над списком: что в выпуске главное и кому стоит обновиться"
}
if ($items.Count -eq 0) { throw "CHANGELOG.md: в разделе $Version нет ни одного пункта" }

# --- контрольные суммы ---
$main = "Vinyl-$Version.zip"
$arm = "Vinyl-$Version-arm64.zip"
$sumLines = @((Read-Utf8 $Sums) -replace "`r", '' -split "`n" | Where-Object { $_.Trim() })
$known = @{}
foreach ($line in $sumLines) {
    if ($line -notmatch '^([a-f0-9]{64})  (\S+)$') { throw "SHA256SUMS: строка не в формате «хеш  имя»: $line" }
    if ($Matches[2] -ne $main -and $Matches[2] -ne $arm) { throw "SHA256SUMS: чужой файл $($Matches[2]) в выпуске $Version" }
    $known[$Matches[2]] = $Matches[1]
}
if (-not $known.ContainsKey($main)) { throw "SHA256SUMS: нет строки для $main" }
$hasArm = $known.ContainsKey($arm)

# --- текст ---
$text = New-Object System.Text.StringBuilder
foreach ($p in $lead) { [void]$text.AppendLine($p).AppendLine() }
[void]$text.AppendLine('## Что изменилось').AppendLine()
foreach ($i in $items) { [void]$text.AppendLine("- $i") }
[void]$text.AppendLine()
foreach ($p in $tail) { [void]$text.AppendLine($p).AppendLine() }

[void]$text.AppendLine('## Скачать').AppendLine()
[void]$text.AppendLine('| Ваша Windows | Архив |')
[void]$text.AppendLine('|---|---|')
[void]$text.AppendLine("| x64, Intel или AMD | ``$main`` |")
if ($hasArm) { [void]$text.AppendLine("| ARM64 | ``$arm`` |") }
[void]$text.AppendLine()
if (-not $hasArm) { [void]$text.AppendLine('Сборки под ARM64 в этом выпуске нет.').AppendLine() }
[void]$text.AppendLine('С версии 1.12 Vinyl обновляется сам: кнопка «Обновить» в настройках скачает архив,')
if ($Unsigned) {
    [void]$text.AppendLine('сверит его сумму с опубликованной и перезапустит программу. Серверы и настройки останутся на месте.').AppendLine()
} else {
    [void]$text.AppendLine('сверит его сумму и подпись и перезапустит программу. Серверы и настройки останутся на месте.').AppendLine()
}
[void]$text.AppendLine('Вручную: распакуйте всю папку, не только exe — рядом лежат ядро, драйвер и списки, без них')
[void]$text.AppendLine('программа не подключится. При обновлении с 1.11 и раньше перенесите в новую папку свою')
[void]$text.AppendLine('`data` — там серверы и настройки.').AppendLine()

[void]$text.AppendLine('## Проверить').AppendLine()
[void]$text.AppendLine('```')
foreach ($name in @($main, $arm)) { if ($known.ContainsKey($name)) { [void]$text.AppendLine("$($known[$name])  $name") } }
[void]$text.AppendLine('```').AppendLine()
[void]$text.AppendLine('```powershell')
[void]$text.AppendLine("Get-FileHash -Algorithm SHA256 .\$main")
[void]$text.AppendLine('```').AppendLine()
if ($Unsigned) {
    [void]$text.AppendLine('Те же суммы лежат в `SHA256SUMS.txt` рядом с архивом. `vinyl.exe` и `uninstall.exe`')
    [void]$text.AppendLine('в этом выпуске без подписи, и SmartScreen при первом запуске предупредит. Сверяйте хеш.').AppendLine()
} else {
    [void]$text.AppendLine('Те же суммы лежат в `SHA256SUMS.txt` рядом с архивом. `vinyl.exe` и `uninstall.exe`')
    [void]$text.AppendLine('подписаны самоподписанным сертификатом: Windows его не знает, и SmartScreen при первом')
    [void]$text.AppendLine('запуске предупредит. Сверяйте хеш, он надёжнее.').AppendLine()
}
[void]$text.AppendLine('Файлы «Source code» GitHub прикладывает сам — это не исходники программы, там только')
[void]$text.AppendLine('содержимое страницы загрузок.')

[IO.File]::WriteAllText($Out, $text.ToString(), (New-Object Text.UTF8Encoding $false))
Write-Host "Описание $Version готово: $Out"
