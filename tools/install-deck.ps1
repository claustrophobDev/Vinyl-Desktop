[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$DriverPath,
    [switch]$CheckOnly
)

$ErrorActionPreference = 'Stop'
$name = 'VinylDeck'
$source = Get-Item -LiteralPath $DriverPath
if ($source.PSIsContainer -or $source.VersionInfo.OriginalFilename -ne 'VinylDeck.sys') {
    throw 'Укажите собранный VinylDeck.sys.'
}
$sourceHash = (Get-FileHash -LiteralPath $source.FullName).Hash
$signature = Get-AuthenticodeSignature -LiteralPath $source.FullName
if ($signature.Status -ne 'Valid') {
    throw "Windows не подтвердила подпись VinylDeck.sys ($($signature.Status)). Нужен релизный драйвер."
}
if ($CheckOnly) {
    Write-Host "Подпись файла Vinyl Deck $($source.VersionInfo.FileVersion) действительна."
    return
}

$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Для регистрации службы нужен PowerShell с правами администратора.'
}

if (-not [Environment]::Is64BitProcess) {
    throw 'Запустите 64-разрядный PowerShell для установки драйвера x64.'
}

$system = [Environment]::GetFolderPath('System')
$target = Join-Path $system 'drivers\VinylDeck.sys'
$image = '\SystemRoot\System32\drivers\VinylDeck.sys'
$key = "HKLM:\SYSTEM\CurrentControlSet\Services\$name"
$existing = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
$servicePaths = @($image, 'System32\drivers\VinylDeck.sys', $target)
if ($existing -and ($existing.Type -ne 1 -or $existing.ImagePath -notin $servicePaths)) {
    throw "Имя $name занято другой службой."
}
if (-not (Test-Path -LiteralPath $target -PathType Leaf)) {
    [IO.File]::Copy($source.FullName, $target)
}
if ((Get-FileHash -LiteralPath $target).Hash -ne $sourceHash) {
    throw 'VinylDeck.sys в системной папке отличается от файла, который проверили.'
}

$sc = Join-Path $system 'sc.exe'
if (-not $existing) {
    & $sc create $name 'type=' 'kernel' 'start=' 'demand' 'error=' 'normal' 'binPath=' $image 'DisplayName=' 'Vinyl Deck'
    if ($LASTEXITCODE -ne 0) { throw "SCM не зарегистрировал $name." }
}

# Автозапуск включаем после загрузки: последнее слово о подписи остаётся за ядром.
& $sc start $name
if ($LASTEXITCODE -notin @(0, 1056)) {
    if (-not $existing) { & $sc delete $name }
    throw "Windows не загрузила $name. Автозапуск не настроен."
}

& $sc config $name 'start=' 'auto'
if ($LASTEXITCODE -ne 0) { throw "$name загружен, но SCM не включил автозапуск." }
Write-Host "Служба $name запущена. Автозапуск включён."
