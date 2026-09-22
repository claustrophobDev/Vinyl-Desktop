# Собирает готовую к раздаче папку: outputs\Vinyl-<версия>\ и архив рядом.
# Внутри уже все что нужно - exe, удалялка и ядро. Распаковал и запустил.
#
#   powershell -ExecutionPolicy Bypass -File tools\pack.ps1
#
# Версию берем из src\app\Install.h, чтобы она была в одном месте.

param(
    [string]$Build = "build-release",
    [string]$Deps = "E:\dev\deps",
    [switch]$NoBuild,   # не пересобирать, взять что уже лежит
    [switch]$NoZip,
    [switch]$NoSign,    # собрать без подписи
    # Отпечаток сертификата в хранилище Windows. Ключ берём оттуда, а не из pfx:
    # пароль от pfx иначе пришлось бы держать в скрипте, а оттуда он уезжает в историю
    # команд, в список процессов и однажды в гит.
    [string]$Thumbprint = "63576EB46A12746F343CF1DA37B2C08979F5274C"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# --- версия ---
$header = Get-Content "src\app\Install.h" -Raw
if ($header -match 'kVersion\s*=\s*"([^"]+)"') {
    $version = $Matches[1]
} else {
    Write-Host "не нашел версию в src\app\Install.h"
    exit 1
}
Write-Host "версия $version"

# --- сборка ---
# манифест обычный: права программа просит сама, только когда включают туннель
if (-not $NoBuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) {
        Write-Host "не нашел vswhere, запусти из Developer PowerShell или собери сам"
        exit 1
    }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    if (-not (Test-Path $vcvars)) {
        Write-Host "не нашел vcvars64.bat"
        exit 1
    }

    # генератор задаем явно: по умолчанию берется Visual Studio, а он раскладывает exe
    # по подпапкам конфигурации и лезет со своим манифестом
    if (Test-Path "$Build\CMakeCache.txt") {
        $cache = Get-Content "$Build\CMakeCache.txt" -Raw
        if ($cache -notmatch 'CMAKE_GENERATOR:INTERNAL=NMake Makefiles') {
            Remove-Item $Build -Recurse -Force
        }
    }

    $cmd = "call `"$vcvars`" >nul 2>&1 && cmake -S . -B $Build -G `"NMake Makefiles`" -DCMAKE_BUILD_TYPE=Release -DVINYL_REQUIRE_ADMIN=OFF -DVINYL_DEPS_DIR=`"$($Deps -replace '\\','/')`" && cmake --build $Build"
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) {
        Write-Host "сборка упала"
        exit 1
    }
}

$exe = Join-Path $Build "vinyl.exe"
$uninstall = Join-Path $Build "uninstall.exe"
foreach ($file in @($exe, $uninstall)) {
    if (-not (Test-Path $file)) {
        Write-Host "нет файла: $file"
        exit 1
    }
}

# --- раскладываем папку ---
$out = "outputs\Vinyl-$version"
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force -Path $out | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $out "core") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $out "data") | Out-Null

Copy-Item $exe $out
Copy-Item $uninstall $out

$singbox = Join-Path $Deps "sing-box-1.14.0-windows-amd64\sing-box.exe"
$wintun = Join-Path $Deps "wintun\bin\amd64\wintun.dll"
foreach ($file in @($singbox, $wintun)) {
    if (-not (Test-Path $file)) {
        Write-Host "нет зависимости: $file"
        exit 1
    }
    Copy-Item $file (Join-Path $out "core")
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
# Своя лицензия и тексты чужих. sing-box под GPL-3.0, wintun под своей лицензией:
# их тексты обязаны ехать вместе с бинарниками.
$licOut = Join-Path $out "licenses"
New-Item -ItemType Directory -Force -Path $licOut | Out-Null
Copy-Item "LICENSE" (Join-Path $out "LICENSE.txt") -Force
Copy-Item "THIRD-PARTY-NOTICES.md" $out -Force

$licSources = @(
    @{ name = "sing-box-LICENSE.txt";       path = Join-Path $Deps "sing-box-1.14.0-windows-amd64\LICENSE" },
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
4. Нажмите на пластинку на главной, чтобы подключиться.

Всё лежит в этой же папке:
  data\        настройки, список серверов и логи
  core\        ядро sing-box и драйвер сетевого адаптера
  geo\         списки российских сайтов и подсетей
  licenses\    лицензии компонентов других авторов
  uninstall.exe убирает Vinyl из списка программ и меню пуск

Программа ничего не устанавливает в систему. Чтобы удалить полностью,
запустите uninstall.exe и удалите эту папку.

Developer claustrophobDev
"@
# UTF8 тут пишет метку в начале файла, иначе блокнот покажет кракозябры вместо русского
Set-Content -Path (Join-Path $out "Как пользоваться.txt") -Value $readme -Encoding UTF8

# --- подпись ---
# Подписываем только своё: vinyl.exe и uninstall.exe. Ядро sing-box чужое, ставить на
# него свою подпись — выдавать чужую работу за свою.
#
# Обязателен /tr: без метки времени подпись умирает вместе с сертификатом, и старые
# сборки в один день становятся "испорченными". С меткой она живёт дальше.
if (-not $NoSign) {
    $signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -like "*\x64\*" } | Sort-Object FullName -Descending | Select-Object -First 1
    $cert = Get-ChildItem Cert:\CurrentUser\My -ErrorAction SilentlyContinue | Where-Object { $_.Thumbprint -eq $Thumbprint }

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
if (-not $NoZip) {
    $zip = "outputs\Vinyl-$version.zip"
    if (Test-Path $zip) { Remove-Item $zip -Force }
    Compress-Archive -Path $out -DestinationPath $zip
}

$size = (Get-ChildItem $out -Recurse -File | Measure-Object -Property Length -Sum).Sum / 1MB
Write-Host ""
Write-Host ("готово: {0}  ({1:N0} МБ)" -f $out, $size)
Get-ChildItem $out -Recurse -File | ForEach-Object {
    "  " + $_.FullName.Substring((Resolve-Path $out).Path.Length + 1)
}
if (-not $NoZip) {
    $zipSize = (Get-Item "outputs\Vinyl-$version.zip").Length / 1MB
    Write-Host ""
    Write-Host ("архив: outputs\Vinyl-$version.zip  ({0:N0} МБ)" -f $zipSize)
}

