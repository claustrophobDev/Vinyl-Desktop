# Выкладывает выпуск на страницу загрузок: архивы, SHA256SUMS.txt и описание.
#
# Выпущенная версия неизменна. Если архив с тем же именем уже лежит и хеш у него другой,
# отказываемся: люди под одной версией скачивали бы разные файлы, а сохранённые у них
# хеши перестали бы сходиться. Такой же файл пропускаем, недостающий догружаем —
# поэтому скрипт можно запускать повторно, например чтобы дослать забытые суммы.
#
# Авторизация — как у gh: локально его собственный вход, в CI переменная GH_TOKEN.
param(
    [string]$Root = '',
    [string]$Repo = 'claustrophobDev/Vinyl-Releases',
    [string]$Version = '',
    [Parameter(Mandatory = $true)][string]$Notes,
    [Parameter(Mandatory = $true)][string]$Sums,
    [Parameter(Mandatory = $true)][string[]]$Files,
    # заменить уже выложенный файл другим; только осознанно, это ломает чужие хеши
    [switch]$Replace
)
$ErrorActionPreference = 'Stop'
# в продвинутом скрипте PowerShell 5.1 не даёт $PSScriptRoot в значениях по умолчанию
if ([string]::IsNullOrWhiteSpace($Root)) { $Root = Split-Path -Parent $PSScriptRoot }
[Console]::OutputEncoding = [Text.Encoding]::UTF8

# В PowerShell 5.1 при Stop любая строка gh в stderr стала бы исключением, даже при
# успехе. Решаем по коду возврата, а не по тому, что gh решил написать.
function Invoke-Gh {
    $ErrorActionPreference = 'Continue'
    $output = & gh @args 2>&1
    if ($LASTEXITCODE -ne 0) { throw "gh $($args -join ' '): $output" }
    return $output
}

function Get-Sha([string]$Path) { return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant() }

if ([string]::IsNullOrWhiteSpace($Version)) {
    $header = [IO.File]::ReadAllText((Join-Path $Root 'src\app\Install.h'), [Text.Encoding]::UTF8)
    if ($header -notmatch 'kVersion\s*=\s*"([^"]+)"') { throw 'Не нашёл kVersion в src\app\Install.h' }
    $Version = $Matches[1]
}
if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "Версия должна быть вида 1.2.3, без v: $Version" }
$tag = $Version

# --- что выкладываем: архивы должны совпадать с суммами, суммы — ровно с архивами ---
$local = [ordered]@{}
foreach ($file in $Files) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Нет файла: $file" }
    $local[(Split-Path $file -Leaf)] = [pscustomobject]@{ Path = (Resolve-Path -LiteralPath $file).ProviderPath; Sha = (Get-Sha $file) }
}
$listed = @{}
foreach ($line in ([IO.File]::ReadAllText($Sums) -split "`r?`n" | Where-Object { $_.Trim() })) {
    if ($line -notmatch '^([a-f0-9]{64})  (\S+)$') { throw "SHA256SUMS: строка не в формате «хеш  имя»: $line" }
    $listed[$Matches[2]] = $Matches[1]
}
foreach ($name in $local.Keys) {
    if ($listed[$name] -ne $local[$name].Sha) { throw "SHA256SUMS не сходится с файлом $name" }
}
foreach ($name in $listed.Keys) {
    if (-not $local.Contains($name)) { throw "SHA256SUMS упоминает $name, но такого файла не выкладываем" }
}
$local['SHA256SUMS.txt'] = [pscustomobject]@{ Path = (Resolve-Path -LiteralPath $Sums).ProviderPath; Sha = (Get-Sha $Sums) }

# Хеш выложенного файла. GitHub сам считает digest; если его вдруг нет, скачиваем и считаем.
function Get-RemoteSha($asset) {
    if ($asset.digest -and $asset.digest -match '^sha256:([a-f0-9]{64})$') { return $Matches[1] }
    $temp = Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $temp | Out-Null
    try {
        Invoke-Gh release download $tag --repo $Repo --pattern $asset.name --dir $temp | Out-Null
        return Get-Sha (Join-Path $temp $asset.name)
    } finally {
        Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# Нового выпуска ещё нет, и gh честно пишет 404 в stderr — это ответ, а не сбой.
function Get-Release {
    $ErrorActionPreference = 'Continue'
    $json = & gh api "repos/$Repo/releases/tags/$tag" 2>$null
    if ($LASTEXITCODE -ne 0) { return $null }
    return ($json -join "`n") | ConvertFrom-Json
}

# --- выкладываем ---
$release = Get-Release
if ($null -eq $release) {
    Write-Host "Создаём выпуск $tag в $Repo"
    $paths = @($local.Values | ForEach-Object { $_.Path })
    Invoke-Gh release create $tag --repo $Repo --title "Vinyl $Version" --notes-file $Notes --target main @paths | Out-Null
} else {
    if ($release.draft) { throw "Выпуск $tag в $Repo — черновик; довести его руками или удалить" }
    foreach ($name in $local.Keys) {
        $asset = $release.assets | Where-Object { $_.name -eq $name } | Select-Object -First 1
        if ($null -eq $asset) {
            Write-Host "Догружаем $name"
            Invoke-Gh release upload $tag $local[$name].Path --repo $Repo | Out-Null
            continue
        }
        if ((Get-RemoteSha $asset) -eq $local[$name].Sha) {
            Write-Host "Уже выложен такой же $name"
            continue
        }
        if (-not $Replace) {
            throw "В выпуске $tag уже лежит другой $name. Выпущенное не заменяем: поднимите версию. Если заменить нужно осознанно — -Replace"
        }
        Write-Host "Заменяем $name по -Replace"
        Invoke-Gh release upload $tag $local[$name].Path --repo $Repo --clobber | Out-Null
    }
    Invoke-Gh release edit $tag --repo $Repo --title "Vinyl $Version" --notes-file $Notes | Out-Null
}

# --- сверяем то, что увидят люди ---
$release = $null
for ($i = 0; $i -lt 10 -and $null -eq $release; $i++) {
    $release = Get-Release
    if ($null -eq $release) { Start-Sleep -Seconds 2 }
}
if ($null -eq $release) { throw "Выпуск $tag не виден через API после публикации" }
foreach ($name in $local.Keys) {
    $asset = $release.assets | Where-Object { $_.name -eq $name } | Select-Object -First 1
    if ($null -eq $asset -or $asset.state -ne 'uploaded') { throw "После публикации нет файла $name" }
    if ($asset.size -ne (Get-Item -LiteralPath $local[$name].Path).Length) { throw "Размер $name на GitHub не совпал с нашим" }
    if ((Get-RemoteSha $asset) -ne $local[$name].Sha) { throw "Хеш $name на GitHub не совпал с нашим" }
}
if ([string]::IsNullOrWhiteSpace($release.body) -or $release.body.Length -lt 200) { throw "Описание выпуска $tag не легло" }
Write-Host "Выпуск $tag на месте: $($release.html_url)"
