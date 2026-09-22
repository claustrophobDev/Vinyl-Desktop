# Сторож слоёв. Проверяет, что никто не тянет заголовки снизу вверх:
# логика не знает про окно, сеть не знает про модель приложения и так далее.
# Запускается тестом layers в ctest, отдельно можно так:
#
#   powershell -ExecutionPolicy Bypass -File tools\check-layers.ps1

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# кому что можно включать. main.cpp лежит в корне src и видит всё
$allowed = @{
    "core" = @("core", "data")
    "data" = @("core", "data")
    "net"  = @("core", "data", "net")
    "vpn"  = @("core", "data", "net", "vpn")
    "app"  = @("core", "data", "net", "vpn", "app")
    "ui"   = @("core", "data", "net", "vpn", "app", "ui")
    "."    = @("core", "data", "net", "vpn", "app", "ui")
}

# сквозные мелочи: путь рядом с exe и журнал нужны всем, это не нарушение слоёв
$crossCutting = @("app/Paths.h", "app/Log.h")

$bad = 0
$checked = 0
Get-ChildItem -Path "src" -Recurse -Include *.h, *.cpp | ForEach-Object {
    $rel = $_.FullName.Substring((Resolve-Path "src").Path.Length + 1) -replace '\\', '/'
    $layer = if ($rel -match '/') { $rel.Split('/')[0] } else { "." }
    if (-not $allowed.ContainsKey($layer)) { return }
    $checked++

    Select-String -Path $_.FullName -Pattern '^\s*#include\s+"([^"]+)"' -AllMatches | ForEach-Object {
        foreach ($m in $_.Matches) {
            $inc = $m.Groups[1].Value
            if ($crossCutting -contains $inc) { continue }
            if (-not ($inc -match '/')) { continue }
            $target = $inc.Split('/')[0]
            if ($allowed[$layer] -notcontains $target) {
                Write-Host "нарушение: $rel -> $inc   ($layer не должен знать про $target)"
                $bad++
            }
        }
    }
}

if ($bad -gt 0) {
    Write-Host ""
    Write-Host "слои нарушены в $bad местах"
    exit 1
}
Write-Host "слои в порядке, проверено файлов: $checked"
exit 0
