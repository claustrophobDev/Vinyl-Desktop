# ctest целиком, и пропуск считается провалом. Тесты ядра без sing-box рядом пропускаются
# с кодом 2, а ctest при этом остаётся зелёным — на чистой машине так легко получить
# галочку, не проверив ни запуска, ни остановки ядра.
param([string]$Build = 'build-release')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not [IO.Path]::IsPathRooted($Build)) { $Build = Join-Path $root $Build }

# stderr тестов не должен обрывать скрипт: провал решает код возврата ctest
$ErrorActionPreference = 'Continue'
$output = & ctest --test-dir $Build --output-on-failure 2>&1
$code = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
$output | ForEach-Object { Write-Host $_ }
if ($code -ne 0) { exit $code }

$skipped = @($output | Where-Object { $_ -match '\*\*\*Skipped|Not Run' })
if ($skipped.Count -gt 0) {
    Write-Host 'Часть тестов не запускалась — это не зелёный результат:'
    $skipped | ForEach-Object { Write-Host "  $_" }
    exit 1
}
