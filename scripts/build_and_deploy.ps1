param(
    [switch]$ForceConfig,
    [string]$GameRoot = ""
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build_x86"
if ([string]::IsNullOrWhiteSpace($GameRoot)) {
    if (-not [string]::IsNullOrWhiteSpace($env:GRFS_GAME_ROOT)) {
        $GameRoot = $env:GRFS_GAME_ROOT
    } else {
        $GameRoot = Join-Path (Split-Path -Parent $RepoRoot) "Tom Clancy's Ghost Recon Future Soldier"
    }
}
$PluginsDir = Join-Path $GameRoot "plugins"

Write-Host "[GRFS-PVP-Bots] Configuring CMake (Win32 / VS 2022)..."
cmake -S $RepoRoot -B $BuildDir -G "Visual Studio 17 2022" -A Win32
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[GRFS-PVP-Bots] Building Release..."
cmake --build $BuildDir --config Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$BuiltAsi = Join-Path $BuildDir "Release\GRFS_PvpBots.asi"
if (-not (Test-Path $BuiltAsi)) {
    Write-Error "Build output not found: $BuiltAsi"
    exit 1
}

if (-not (Test-Path $PluginsDir)) {
    New-Item -ItemType Directory -Path $PluginsDir -Force | Out-Null
}

$DstAsi = Join-Path $PluginsDir "GRFS_PvpBots.asi"
Copy-Item -LiteralPath $BuiltAsi -Destination $DstAsi -Force

$SrcIni = Join-Path $RepoRoot "configs\GRFS_PvpBots.ini"
$DstIni = Join-Path $PluginsDir "GRFS_PvpBots.ini"
if ($ForceConfig -or -not (Test-Path $DstIni)) {
    Copy-Item -LiteralPath $SrcIni -Destination $DstIni -Force
    Write-Host "[GRFS-PVP-Bots] Deployed INI: $DstIni"
} else {
    Write-Host "[GRFS-PVP-Bots] Kept existing INI: $DstIni (pass -ForceConfig to overwrite)"
}

$asiInfo = Get-Item -LiteralPath $DstAsi
Write-Host "[GRFS-PVP-Bots] Deployed ASI: $($asiInfo.FullName) ($($asiInfo.Length) bytes)"
