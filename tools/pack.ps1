# Собирает готовую к раздаче папку: outputs\Vinyl-<версия>\ и архив рядом.
# Внутри уже все что нужно - exe, удалялка и ядро. Распаковал и запустил.
#
#   powershell -ExecutionPolicy Bypass -File tools\pack.ps1
#
# Версию берем из src\app\Install.h, чтобы она была в одном месте.

param(
    [string]$Build = "",
    [string]$Deps = "E:\dev\deps",
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64',
    [switch]$NoBuild,   # не пересобирать, взять что уже лежит
    [switch]$NoZip,
    [string]$DeckDriver = "",
    [switch]$NoSign,    # собрать без подписи
    # Для выпуска: без подписи не собираем вовсе. Дома сборка без сертификата — это
    # нормально, а выложенный неподписанный архив после подписанных сбивает с толку.
    [switch]$RequireSign,
    # Отпечаток сертификата в хранилище Windows. Ключ берём оттуда, а не из pfx:
    # пароль от pfx иначе пришлось бы держать в скрипте, а оттуда он уезжает в историю
    # команд, в список процессов и однажды в гит.
    [string]$Thumbprint = "63576EB46A12746F343CF1DA37B2C08979F5274C"
)

$ErrorActionPreference = "Stop"
$Architecture = $Architecture.ToLowerInvariant()
$root = Split-Path -Parent $PSScriptRoot

# Отказываемся от упаковки до сборки, удаления старого архива и любых записей.
& (Join-Path $PSScriptRoot "check-release.ps1") -Root $root
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Set-Location $root
if ([string]::IsNullOrWhiteSpace($Build)) {
    $Build = if ($Architecture -eq 'arm64') { 'build-arm64' } else { 'build-release' }
}
$coreArchitecture = if ($Architecture -eq 'arm64') { 'arm64' } else { 'amd64' }

function Resolve-RemovalDirectory([string]$Path) {
    $workspace = (Resolve-Path -LiteralPath $root).ProviderPath.TrimEnd('\', '/')
    $target = (Resolve-Path -LiteralPath $Path).ProviderPath.TrimEnd('\', '/')
    if (-not $target.StartsWith($workspace + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Удаление разрешено только для подпапки проекта: $target"
    }
    # Resolve-Path нормализует .., но не раскрывает junction. Проверяем весь путь,
    # чтобы build-ссылка или ссылка в её родителе не уводила удаление из проекта.
    $ancestor = Get-Item -LiteralPath $target -Force
    # Каталог определяем по атрибуту, а не по PSIsContainer: это свойство навешивает
    # Get-Item, и у DirectoryInfo.Parent его уже нет — проверка срывалась на втором шаге.
    while ($ancestor.FullName.TrimEnd('\', '/') -ne $workspace) {
        if (-not ($ancestor.Attributes -band [IO.FileAttributes]::Directory) -or $ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Нельзя рекурсивно удалять путь через ссылку: $($ancestor.FullName)"
        }
        $ancestor = $ancestor.Parent
        if ($null -eq $ancestor) { throw "Не удалось проверить путь удаления: $target" }
    }
    return $target
}

function Assert-BinaryArchitecture([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Нет файла: $Path" }
    $stream = [IO.File]::OpenRead($Path)
    $reader = New-Object IO.BinaryReader($stream)
    try {
        if ($stream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5A4D) { throw "Не PE-файл: $Path" }
        $stream.Position = 0x3C
        $offset = $reader.ReadUInt32()
        if ($offset -gt $stream.Length - 6) { throw "Повреждён PE-заголовок: $Path" }
        $stream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550) { throw "Не найден PE-заголовок: $Path" }
        $machine = $reader.ReadUInt16()
        $expected = if ($Architecture -eq 'arm64') { 0xAA64 } else { 0x8664 }
        if ($machine -ne $expected) {
            throw ("Архитектура файла {0} (0x{1:X4}) не совпадает с {2}. Упаковка остановлена." -f $Path, $machine, $Architecture)
        }
    } finally {
        $reader.Dispose()
    }
}

# --- версия ---
$header = Get-Content "src\app\Install.h" -Raw
if ($header -match 'kVersion\s*=\s*"([^"]+)"') {
    $version = $Matches[1]
} else {
    Write-Host "не нашел версию в src\app\Install.h"
    exit 1
}
Write-Host "версия $version, архитектура $Architecture"

# --- сборка ---
# манифест обычный: права программа просит сама, только когда включают туннель
if (-not $NoBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Architecture $Architecture -Build $Build -Deps $Deps
}

$exe = Join-Path $Build "vinyl.exe"
$uninstall = Join-Path $Build "uninstall.exe"
$coreDirectory = Join-Path $Deps "sing-box-1.14.0-windows-$coreArchitecture"
$singbox = Join-Path $coreDirectory 'sing-box.exe'
$wintun = Join-Path $Deps "wintun\bin\$coreArchitecture\wintun.dll"
# Xray рядом с sing-box: для серверов REALITY, XHTTP, mKCP и VLESS Encryption.
$xrayDirectory = Join-Path $Deps "xray-26.10.21-windows-$coreArchitecture"
$xray = Join-Path $xrayDirectory 'xray.exe'
# Даже с -NoBuild нельзя выдать x64-бинарник за ARM64 или положить к нему чужой драйвер.
foreach ($file in @($exe, $uninstall, $singbox, $wintun, $xray)) {
    Assert-BinaryArchitecture $file
}

$deck = $null
if ($DeckDriver) {
    $deck = Get-Item -LiteralPath $DeckDriver
    Assert-BinaryArchitecture $deck.FullName
    & (Join-Path $PSScriptRoot 'install-deck.ps1') -DriverPath $deck.FullName -CheckOnly
}

# --- раскладываем папку ---
$packageName = "Vinyl-$version"
if ($Architecture -eq 'arm64') { $packageName += '-arm64' }
$out = Join-Path 'outputs' $packageName
if (Test-Path -LiteralPath 'outputs') { $null = Resolve-RemovalDirectory 'outputs' }
if (Test-Path -LiteralPath $out) {
    $outputToRemove = Resolve-RemovalDirectory $out
    Remove-Item -LiteralPath $outputToRemove -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $out | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $out "core") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $out "data") | Out-Null

Copy-Item $exe $out
Copy-Item $uninstall $out

foreach ($file in @($singbox, $wintun, $xray)) {
    Copy-Item $file (Join-Path $out "core")
}
if ($deck) {
    Copy-Item -LiteralPath $deck.FullName -Destination (Join-Path $out "core\VinylDeck.sys")
}

# --- наборы правил ---
# Кладем рядом с программой. Ядро читает их на старте, и без локальной копии оно
# отказывается запускаться, если не смогло скачать наборы: человек остается без VPN.
$geoOut = Join-Path $out "geo"
New-Item -ItemType Directory -Force -Path $geoOut | Out-Null
$geoCache = Join-Path $Deps "geo"
New-Item -ItemType Directory -Force -Path $geoCache | Out-Null

$geoBase = "https://raw.githubusercontent.com/SagerNet"
$geoFiles = @(
    @{ name = "geosite-category-ru.srs";      url = "$geoBase/sing-geosite/rule-set/geosite-category-ru.srs" },
    @{ name = "geosite-category-bank-ru.srs"; url = "$geoBase/sing-geosite/rule-set/geosite-category-bank-ru.srs" },
    @{ name = "geosite-category-gov-ru.srs";  url = "$geoBase/sing-geosite/rule-set/geosite-category-gov-ru.srs" },
    @{ name = "geoip-ru.srs";                 url = "$geoBase/sing-geoip/rule-set/geoip-ru.srs" }
)

$geoReady = 0
foreach ($item in $geoFiles) {
    $cached = Join-Path $geoCache $item.name
    if (-not (Test-Path $cached)) {
        try {
            Invoke-WebRequest -Uri $item.url -OutFile $cached -UseBasicParsing -TimeoutSec 40
        } catch {
            Write-Host "не скачался набор $($item.name): $_"
        }
    }
    if (Test-Path $cached) {
        Copy-Item $cached $geoOut -Force
        $geoReady++
    }
}
if ($geoReady -ne $geoFiles.Count) {
    Write-Host ""
    Write-Host "ВНИМАНИЕ: наборов в сборке $geoReady из $($geoFiles.Count)."
    Write-Host "Без них маршруты по спискам просто не включатся, подключение при этом работает."
}

# --- лицензии ---
# Своя лицензия и тексты чужих. sing-box под GPL-3.0, Xray под MPL-2.0, wintun под
# своей лицензией: их тексты обязаны ехать вместе с бинарниками.
$licOut = Join-Path $out "licenses"
New-Item -ItemType Directory -Force -Path $licOut | Out-Null
Copy-Item "LICENSE" (Join-Path $out "LICENSE.txt") -Force
Copy-Item "THIRD-PARTY-NOTICES.md" $out -Force

$licSources = @(
    @{ name = "sing-box-LICENSE.txt";       path = Join-Path $coreDirectory "LICENSE" },
    @{ name = "xray-LICENSE.txt";           path = Join-Path $xrayDirectory "LICENSE" },
    @{ name = "wintun-LICENSE.txt";         path = Join-Path $Deps "wintun\LICENSE.txt" },
    @{ name = "nlohmann-json-LICENSE.txt";  path = Join-Path $Deps "licenses\nlohmann-json-LICENSE.txt" }
)
foreach ($item in $licSources) {
    if (Test-Path $item.path) {
        Copy-Item $item.path (Join-Path $licOut $item.name) -Force
    } else {
        Write-Host "нет текста лицензии: $($item.path)"
    }
}

# короткая инструкция для того кто распакует
$readme = @"
Vinyl $version

Как пользоваться:
1. Распакуйте всю папку куда угодно, хоть на флешку.
2. Запустите vinyl.exe. Права администратора Windows спросит только при первом
   подключении: без них не создать сетевой адаптер. Если прав нет совсем,
   в настройках переключитесь на режим "Системный прокси".
3. Скопируйте ссылку на подписку или ключ (vless://, trojan://, ss:// и другие)
   и нажмите "Вставить из буфера" на вкладке "Серверы".
4. Нажмите «Подключить» на главном экране.
5. Когда выйдет новая версия, Vinyl скажет об этом сам. Кнопка «Обновить» в настройках
   скачает и поставит её, серверы и настройки останутся на месте.
6. Если связь пропадает, во вкладке «Диагностика» запустите минутный замер.
7. «Мини-режим» или Ctrl+M открывает мини-плеер. «Запуск с VPN» открывает выбранную
   программу после проверки связи. Действуют текущие правила маршрутов.
8. Ctrl+K открывает поиск по Vinyl. Тему можно выбрать в настройках оформления.
   Сети Wi-Fi и режим стрима находятся во вкладке «Инструменты».

Всё лежит в этой же папке:
  data\        настройки, список серверов и логи
  core\        ядро sing-box, драйвер сетевого адаптера и Xray для REALITY, XHTTP и mKCP
  geo\         списки российских сайтов и подсетей
  licenses\    лицензии компонентов других авторов
  uninstall.exe убирает Vinyl из списка программ и меню пуск

Программа ничего не устанавливает в систему. Чтобы удалить полностью,
запустите uninstall.exe и удалите эту папку.

Developer claustrophobDev
"@
# UTF8 тут пишет метку в начале файла, иначе блокнот покажет кракозябры вместо русского
Set-Content -Path (Join-Path $out "Как пользоваться.txt") -Value $readme -Encoding UTF8

$whatsNew = Join-Path $root "docs\whats-new-$version.txt"
if (Test-Path -LiteralPath $whatsNew -PathType Leaf) {
    $notes = [IO.File]::ReadAllText($whatsNew, [Text.Encoding]::UTF8)
    Set-Content -LiteralPath (Join-Path $out "Что нового.txt") -Value $notes -Encoding UTF8
}

# --- подпись ---
# Подписываем только своё: vinyl.exe и uninstall.exe. Ядра sing-box и Xray чужие, ставить
# на них свою подпись — выдавать чужую работу за свою.
#
# Обязателен /tr: без метки времени подпись умирает вместе с сертификатом, и старые
# сборки в один день становятся "испорченными". С меткой она живёт дальше.
if ($NoSign -and $RequireSign) { throw "-NoSign и -RequireSign вместе не бывают" }
if (-not $NoSign) {
    $signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -like "*\x64\*" } | Sort-Object FullName -Descending | Select-Object -First 1
    $cert = Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue | Where-Object { $_.Thumbprint -eq $Thumbprint }

    if ($RequireSign -and ($null -eq $signtool -or $null -eq $cert)) {
        throw "Выпуск без подписи не собираем: " + $(if ($null -eq $signtool) { "нет signtool.exe" } else { "нет сертификата $Thumbprint в Cert:\CurrentUser\My" })
    }
    if ($null -eq $signtool) {
        Write-Host "ВНИМАНИЕ: не нашёл signtool.exe, сборка осталась без подписи"
    } elseif ($null -eq $cert) {
        Write-Host "ВНИМАНИЕ: сертификата $Thumbprint нет в хранилище, сборка осталась без подписи"
        Write-Host "          импортировать: Import-PfxCertificate -FilePath <pfx> -CertStoreLocation Cert:\CurrentUser\My"
    } else {
        $left = ($cert.NotAfter - (Get-Date)).Days
        if ($left -lt 45) { Write-Host "ВНИМАНИЕ: сертификат истекает через $left дн. ($($cert.NotAfter.ToString('dd.MM.yyyy')))" }

        $targets = @((Join-Path $out "vinyl.exe"), (Join-Path $out "uninstall.exe"))
        & $signtool.FullName sign /fd SHA256 /sha1 $Thumbprint `
            /tr http://timestamp.digicert.com /td SHA256 /d "Vinyl" $targets | Out-Null
        if ($LASTEXITCODE -ne 0) {
            Write-Host "подпись не легла, код $LASTEXITCODE"
            exit 1
        }
        # Проверяем ровно так, как это сделает windows у скачавшего.
        & $signtool.FullName verify /pa $targets | Out-Null
        if ($LASTEXITCODE -ne 0) {
            Write-Host "подпись легла, но не проверяется — дальше так нельзя"
            exit 1
        }
        Write-Host "подписано: $($cert.Subject), до $($cert.NotAfter.ToString('dd.MM.yyyy'))"
        if ($cert.Subject -eq $cert.Issuer) {
            Write-Host "  сертификат самоподписанный: на чужом компьютере windows такой подписи не верит"
        }
    }
}

# --- архив ---
# Рядом кладём контрольную сумму: подпись самоподписанная и чужому компьютеру ничего
# не доказывает, так что сверить хеш — единственный способ убедиться, что скачалось то.
if (-not $NoZip) {
    $zip = "$out.zip"
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
    Compress-Archive -Path $out -DestinationPath $zip

    $name = Split-Path $zip -Leaf
    $sums = Join-Path "outputs" "SHA256SUMS.txt"
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash.ToLower()
    # Файл общий на выпуск: у ARM64 своя строка, поэтому запись про этот же архив
    # заменяем, соседнюю архитектуру оставляем, а строки прошлых версий выкидываем —
    # иначе к новому выпуску поедет хеш старого.
    $lines = @()
    if (Test-Path -LiteralPath $sums) {
        # точное имя, а не префикс: иначе 1.11.1 совпала бы с 1.11.10
        $current = '  Vinyl-' + [regex]::Escape($version) + '(-arm64)?\.zip$'
        $lines = @(Get-Content -LiteralPath $sums | Where-Object {
            $_ -match $current -and $_ -notmatch ('  ' + [regex]::Escape($name) + '$')
        })
    }
    $lines += "$hash  $name"
    Set-Content -LiteralPath $sums -Value ($lines | Sort-Object) -Encoding ascii
}

$size = (Get-ChildItem $out -Recurse -File | Measure-Object -Property Length -Sum).Sum / 1MB
Write-Host ""
Write-Host ("готово: {0}  ({1:N0} МБ)" -f $out, $size)
Get-ChildItem $out -Recurse -File | ForEach-Object {
    "  " + $_.FullName.Substring((Resolve-Path $out).Path.Length + 1)
}
if (-not $NoZip) {
    $zipSize = (Get-Item -LiteralPath $zip).Length / 1MB
    Write-Host ""
    Write-Host ("архив: $zip  ({0:N0} МБ)" -f $zipSize)
}

