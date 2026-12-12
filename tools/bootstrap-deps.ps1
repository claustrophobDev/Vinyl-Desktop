# Версии фиксированы, архивы берём у авторов и проверяем до распаковки.
# Уже установленное ядро другой архитектуры и его каталог не меняем.
param(
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64',
    [string]$Deps = 'E:\dev\deps',
    [switch]$HeadersOnly
)

$ErrorActionPreference = 'Stop'
$Architecture = $Architecture.ToLowerInvariant()
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$Deps = [IO.Path]::GetFullPath($Deps)
New-Item -ItemType Directory -Path $Deps -Force | Out-Null
$cache = Join-Path $Deps '.downloads'
New-Item -ItemType Directory -Path $cache -Force | Out-Null

function Get-VerifiedFile([string]$Url, [string]$Path, [string]$Sha256) {
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ine $Sha256) {
            throw "SHA-256 не совпал: $Path. Существующий файл не изменён; проверьте его или выберите другой -Deps."
        }
        return
    }
    New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force | Out-Null
    $partial = "$Path.$([Guid]::NewGuid().ToString('N')).partial"
    try {
        Write-Host "Скачивание: $Url"
        Invoke-WebRequest -Uri $Url -OutFile $partial -UseBasicParsing -TimeoutSec 120
        if ((Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash -ine $Sha256) {
            throw "SHA-256 загрузки не совпал: $Url"
        }
        [IO.File]::Move($partial, $Path)
    } finally {
        if (Test-Path -LiteralPath $partial -PathType Leaf) { Remove-Item -LiteralPath $partial -Force }
    }
}

# Контрольная сумма опубликована в release notes nlohmann/json v3.11.3.
Get-VerifiedFile 'https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp' `
    (Join-Path $Deps 'nlohmann-json\json.hpp') `
    '9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6'
$jsonLicense = Join-Path $Deps 'licenses\nlohmann-json-LICENSE.txt'
if (-not (Test-Path -LiteralPath $jsonLicense -PathType Leaf)) {
    # Для текста лицензии закреплён хеш файла из тега, отдельной суммы автор не публикует.
    Get-VerifiedFile 'https://raw.githubusercontent.com/nlohmann/json/v3.11.3/LICENSE.MIT' $jsonLicense `
        '86b998c792894ccb911a1cb7994f7a9652894e7a094c0b5e45be2f553f45cf14'
}
if ($HeadersOnly) {
    Write-Host "Заголовки для сборки готовы: $Deps"
    exit 0
}

$coreArchitecture = if ($Architecture -eq 'arm64') { 'arm64' } else { 'amd64' }
$coreName = "sing-box-1.14.0-windows-$coreArchitecture"
$coreDirectory = Join-Path $Deps $coreName
if (-not (Test-Path -LiteralPath (Join-Path $coreDirectory 'sing-box.exe') -PathType Leaf)) {
    if (Test-Path -LiteralPath $coreDirectory) {
        throw "Неполный каталог $coreDirectory. Используйте отдельный -Deps, чтобы не перезаписать существующие файлы."
    }
    # Суммы опубликованы GitHub API в digest официальных assets релиза SagerNet v1.14.0.
    $coreHash = if ($Architecture -eq 'arm64') {
        'f58dff882b2feb022da8de41943804b38681ecab5e1f490f23602fc37e9d5dd4'
    } else {
        '3ffb56267da14e287be48bd10cf7e6505260125bad940b75101fbb4d5d58e5d6'
    }
    $archive = Join-Path $cache "$coreName.zip"
    Get-VerifiedFile "https://github.com/SagerNet/sing-box/releases/download/v1.14.0/$coreName.zip" $archive $coreHash
    Expand-Archive -LiteralPath $archive -DestinationPath $Deps
}

# Xray рядом с sing-box: для серверов REALITY, XHTTP, mKCP и VLESS Encryption. REALITY с
# Xray-core 26.9.8+ на сервере проходит только у клиента с гибридным ключом X25519MLKEM768,
# который sing-box вырезает, поэтому версия свежая: v26.10.21 (21.10.2026, она же закрывает
# слабые корневые сертификаты из 26.10.10 и 26.10.17).
# Суммы — SHA2-256 из официальных .dgst релиза XTLS/Xray-core v26.10.21.
$xrayVersion = '26.10.21'
$xrayAsset = if ($Architecture -eq 'arm64') { 'Xray-windows-arm64-v8a.zip' } else { 'Xray-windows-64.zip' }
$xrayHash = if ($Architecture -eq 'arm64') {
    'bb44af3380c9975f951ce7645c04d56ab600040e68f23974a2806e08e0a3f872'
} else {
    'fc58c39ee2f2717b4c54d28d374362389e5319b20ae44aea76ea45a5243ec827'
}
$xrayDirectory = Join-Path $Deps "xray-$xrayVersion-windows-$coreArchitecture"
if (-not (Test-Path -LiteralPath (Join-Path $xrayDirectory 'xray.exe') -PathType Leaf)) {
    if (Test-Path -LiteralPath $xrayDirectory) {
        throw "Неполный каталог $xrayDirectory. Используйте отдельный -Deps, чтобы не перезаписать существующие файлы."
    }
    $archive = Join-Path $cache "xray-$xrayVersion-$xrayAsset"
    Get-VerifiedFile "https://github.com/XTLS/Xray-core/releases/download/v$xrayVersion/$xrayAsset" $archive $xrayHash
    $extracted = Join-Path $cache ('xray-' + [Guid]::NewGuid().ToString('N'))
    Expand-Archive -LiteralPath $archive -DestinationPath $extracted
    # Берём только сам exe и лицензию: geoip/geosite Xray не нужны, маршрутизирует sing-box.
    New-Item -ItemType Directory -Path $xrayDirectory -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $extracted 'xray.exe') -Destination $xrayDirectory
    Copy-Item -LiteralPath (Join-Path $extracted 'LICENSE') -Destination (Join-Path $xrayDirectory 'LICENSE')
    Remove-Item -LiteralPath $extracted -Recurse -Force
}

$driver = Join-Path $Deps "wintun\bin\$coreArchitecture\wintun.dll"
$driverLicense = Join-Path $Deps 'wintun\LICENSE.txt'
if (-not (Test-Path -LiteralPath $driver -PathType Leaf) -or
    -not (Test-Path -LiteralPath $driverLicense -PathType Leaf)) {
    $archive = Join-Path $cache 'wintun-0.14.1.zip'
    # Сумма опубликована на https://www.wintun.net/.
    Get-VerifiedFile 'https://www.wintun.net/builds/wintun-0.14.1.zip' $archive `
        '07c256185d6ee3652e09fa55c0b673e2624b565e02c4b9091c79ca7d2f24ef51'
    $extracted = Join-Path $cache ('wintun-0.14.1-' + [Guid]::NewGuid().ToString('N'))
    Expand-Archive -LiteralPath $archive -DestinationPath $extracted
    # Копируем только недостающее: существующий amd64-драйвер при ARM64-загрузке не трогаем.
    if (-not (Test-Path -LiteralPath $driver -PathType Leaf)) {
        New-Item -ItemType Directory -Path (Split-Path -Parent $driver) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $extracted "wintun\bin\$coreArchitecture\wintun.dll") -Destination $driver
    }
    if (-not (Test-Path -LiteralPath $driverLicense -PathType Leaf)) {
        Copy-Item -LiteralPath (Join-Path $extracted 'wintun\LICENSE.txt') -Destination $driverLicense
    }
}

Write-Host "Зависимости $Architecture готовы: $Deps"
Write-Host 'Visual Studio и Windows SDK этот скрипт не устанавливает.'
