# Только чтение. Скрипт не запускает ядро, не меняет маршруты, proxy или WFP.
# В JSON нет имён компьютера/пользователя, путей, адресов IP/MAC/DNS, PAC URL,
# содержимого подписок, командных строк процессов или значений ProxyServer.
[CmdletBinding()]
param(
    [string]$Build = 'build-release',
    [string]$CorePath = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$issues = [System.Collections.Generic.List[string]]::new()
if (-not [IO.Path]::IsPathRooted($Build)) { $Build = Join-Path $root $Build }
if ([string]::IsNullOrWhiteSpace($CorePath)) { $CorePath = Join-Path $Build 'core\sing-box.exe' }
$CorePath = [IO.Path]::GetFullPath($CorePath)

function Get-PeArchitecture([string]$Path) {
    $stream = $null
    $reader = $null
    try {
        $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        $reader = [IO.BinaryReader]::new($stream)
        if ($stream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5A4D) { return 'InvalidPE' }
        $stream.Position = 0x3C
        $offset = $reader.ReadInt32()
        if ($offset -lt 64 -or $offset -gt ($stream.Length - 6)) { return 'InvalidPE' }
        $stream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550) { return 'InvalidPE' }
        switch ($reader.ReadUInt16()) {
            0x8664 { return 'x64' }
            0xAA64 { return 'arm64' }
            0x014C { return 'x86' }
            0xA641 { return 'arm64ec' }
            default { return 'OtherPE' }
        }
    } catch { return 'Unreadable' }
    finally {
        if ($null -ne $reader) { $reader.Dispose() }
        elseif ($null -ne $stream) { $stream.Dispose() }
    }
}

function Get-NumericVersion([string]$Path) {
    try {
        $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
        return '{0}.{1}.{2}.{3}' -f $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart
    } catch { return $null }
}

function Get-ToolInfo([string]$Name) {
    $command = Get-Command -Name $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($null -eq $command) { return [ordered]@{ Available = $false } }
    return [ordered]@{ Available = $true; FileVersion = Get-NumericVersion $command.Source; PE = Get-PeArchitecture $command.Source }
}

function Normalize-Architecture([string]$Value) {
    switch ($Value.ToUpperInvariant()) {
        'AMD64' { return 'x64' }
        'ARM64' { return 'arm64' }
        'X86' { return 'x86' }
        default { return 'Unknown' }
    }
}

$os = [ordered]@{ Available = $false }
try {
    $system = Get-CimInstance -ClassName Win32_OperatingSystem
    $version = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    $os = [ordered]@{
        Available = $true
        Caption = $system.Caption
        Version = $system.Version
        Build = $system.BuildNumber
        Revision = $version.UBR
        DisplayVersion = $version.DisplayVersion
        InstallationType = $version.InstallationType
    }
} catch { $issues.Add('OS metadata unavailable') }

$nativeArchitecture = 'Unknown'
try {
    $machineEnvironment = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
    $nativeArchitecture = Normalize-Architecture $machineEnvironment.PROCESSOR_ARCHITECTURE
} catch { $issues.Add('Native architecture unavailable') }
$processArchitecture = Normalize-Architecture $env:PROCESSOR_ARCHITECTURE
$admin = $false
try {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    try { $admin = ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) }
    finally { $identity.Dispose() }
} catch { $issues.Add('Elevation state unavailable') }

$visualStudio = @()
try {
    $programFilesX86 = [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFilesX86)
    $vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        # Штатный read-only поиск установок. Полные пути остаются внутри скрипта.
        $found = @(& $vswhere -all -products '*' -format json -utf8 | ConvertFrom-Json)
        foreach ($installation in $found) {
            $toolsets = @()
            $msvc = Join-Path $installation.installationPath 'VC\Tools\MSVC'
            if (Test-Path -LiteralPath $msvc -PathType Container) {
                foreach ($toolset in Get-ChildItem -LiteralPath $msvc -Directory) {
                    if ($toolset.Name -notmatch '^\d+\.\d+\.\d+$') { continue }
                    $toolsets += [ordered]@{
                        Version = $toolset.Name
                        HostX64TargetX64 = Test-Path -LiteralPath (Join-Path $toolset.FullName 'bin\Hostx64\x64\cl.exe') -PathType Leaf
                        HostX64TargetArm64 = Test-Path -LiteralPath (Join-Path $toolset.FullName 'bin\Hostx64\arm64\cl.exe') -PathType Leaf
                        HostArm64TargetArm64 = Test-Path -LiteralPath (Join-Path $toolset.FullName 'bin\Hostarm64\arm64\cl.exe') -PathType Leaf
                    }
                }
            }
            $visualStudio += [ordered]@{ Version = $installation.installationVersion; Toolsets = @($toolsets) }
        }
    }
} catch { $issues.Add('Visual Studio inventory unavailable') }

$sdkVersions = @()
try {
    $kits = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots'
    if ($kits.KitsRoot10) {
        $include = Join-Path $kits.KitsRoot10 'Include'
        if (Test-Path -LiteralPath $include -PathType Container) {
            $sdkVersions = @(Get-ChildItem -LiteralPath $include -Directory | Where-Object { $_.Name -match '^10\.\d+\.\d+\.\d+$' } | ForEach-Object { $_.Name })
        }
    }
} catch { $issues.Add('Windows SDK inventory unavailable') }

$core = [ordered]@{ Present = Test-Path -LiteralPath $CorePath -PathType Leaf }
if ($core.Present) {
    $core.PE = Get-PeArchitecture $CorePath
    $core.FileVersion = Get-NumericVersion $CorePath
    try { $core.SHA256 = (Get-FileHash -LiteralPath $CorePath -Algorithm SHA256).Hash }
    catch { $issues.Add('Core hash unavailable') }
}

$proxy = [ordered]@{ Available = $false; Scope = 'CurrentUserInternetSettingsRegistry' }
try {
    $settings = Get-ItemProperty -LiteralPath 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings'
    $endpoints = @(([string]$settings.ProxyServer).Split(';') | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    $serverClass = 'NotConfigured'
    if ($endpoints.Count -gt 0) {
        $localOnly = $true
        foreach ($endpoint in $endpoints) {
            $value = ($endpoint -replace '^\s*[^=]+=\s*', '').Trim()
            if ($value -notmatch '^(?:http://)?(?:127\.0\.0\.1|localhost|\[::1\]):[0-9]+$') { $localOnly = $false }
        }
        $serverClass = if ($localOnly) { 'LoopbackOnly' } else { 'OtherOrMixed' }
    }
    $autoDetect = $null
    if ($settings.PSObject.Properties.Name -contains 'AutoDetect') { $autoDetect = [bool]$settings.AutoDetect }
    $proxy = [ordered]@{
        Available = $true
        Scope = 'CurrentUserInternetSettingsRegistry'
        Enabled = [bool]$settings.ProxyEnable
        ServerClass = $serverClass
        BypassListConfigured = -not [string]::IsNullOrWhiteSpace([string]$settings.ProxyOverride)
        PacConfigured = -not [string]::IsNullOrWhiteSpace([string]$settings.AutoConfigURL)
        AutoDetectRegistryValue = $autoDetect
    }
} catch { $issues.Add('Current-user proxy registry unavailable') }

$adapters = @()
try {
    $addresses = @(Get-NetIPAddress -ErrorAction Stop)
    $defaults4 = @(Get-NetRoute -AddressFamily IPv4 -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue)
    $defaults6 = @(Get-NetRoute -AddressFamily IPv6 -DestinationPrefix '::/0' -ErrorAction SilentlyContinue)
    foreach ($adapter in Get-NetAdapter -IncludeHidden -ErrorAction Stop) {
        $category = if ($adapter.InterfaceDescription -match 'Wintun') { 'Wintun' }
                    elseif ($adapter.InterfaceDescription -match 'Hyper-V' -or $adapter.Name -match '^vEthernet') { 'HyperV' }
                    elseif ($adapter.InterfaceDescription -match 'Loopback') { 'Loopback' }
                    elseif ($adapter.HardwareInterface) { 'Physical' }
                    elseif ($adapter.Virtual) { 'Virtual' }
                    else { 'Other' }
        $assigned = @($addresses | Where-Object { $_.InterfaceIndex -eq $adapter.ifIndex })
        $global6 = @($assigned | Where-Object {
            if ($_.AddressFamily -ne 'IPv6') { return $false }
            $bytes = ([Net.IPAddress]::Parse($_.IPAddress)).GetAddressBytes()
            return ($bytes[0] -band 0xE0) -eq 0x20
        })
        $adapters += [ordered]@{
            Index = $adapter.ifIndex
            Category = $category
            Status = [string]$adapter.Status
            IPv4AddressCount = @($assigned | Where-Object { $_.AddressFamily -eq 'IPv4' }).Count
            IPv6GlobalAddressCount = $global6.Count
            HasIPv4DefaultRoute = @($defaults4 | Where-Object { $_.InterfaceIndex -eq $adapter.ifIndex }).Count -gt 0
            HasIPv6DefaultRoute = @($defaults6 | Where-Object { $_.InterfaceIndex -eq $adapter.ifIndex }).Count -gt 0
        }
    }
} catch { $issues.Add('Adapter inventory incomplete or unavailable') }

$coreProcesses = @()
foreach ($process in @(Get-Process -Name 'sing-box' -ErrorAction SilentlyContinue)) {
    $selectedCore = $null
    try { if ($process.Path) { $selectedCore = [string]::Equals($process.Path, $CorePath, [StringComparison]::OrdinalIgnoreCase) } }
    catch { }
    $coreProcesses += [ordered]@{ PID = $process.Id; MatchesSelectedCore = $selectedCore }
}
$services = @()
foreach ($serviceName in @('BFE', 'mpssvc')) {
    try {
        $service = Get-Service -Name $serviceName
        $services += [ordered]@{ Name = $serviceName; Status = [string]$service.Status }
    } catch { $services += [ordered]@{ Name = $serviceName; Status = 'Unavailable' } }
}

[ordered]@{
    Schema = 1
    CollectedAtUtc = [DateTime]::UtcNow.ToString('o')
    CollectionMode = 'ReadOnlyNoNetworkChanges'
    OS = $os
    NativeArchitecture = $nativeArchitecture
    ShellArchitecture = $processArchitecture
    ShellEmulated = ($nativeArchitecture -ne 'Unknown' -and $processArchitecture -ne 'Unknown' -and $nativeArchitecture -ne $processArchitecture)
    Elevated = $admin
    PowerShell = $PSVersionTable.PSVersion.ToString()
    Toolchain = [ordered]@{
        CMake = Get-ToolInfo 'cmake.exe'
        MSVCOnPath = Get-ToolInfo 'cl.exe'
        NMake = Get-ToolInfo 'nmake.exe'
        Ninja = Get-ToolInfo 'ninja.exe'
        VisualStudio = @($visualStudio)
        WindowsSdk = @($sdkVersions)
    }
    Core = $core
    Proxy = $proxy
    Adapters = @($adapters)
    CoreProcesses = @($coreProcesses)
    Services = @($services)
    CollectionIssues = @($issues.ToArray())
} | ConvertTo-Json -Depth 8
