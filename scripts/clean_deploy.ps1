param(
    [string]$GameRoot = ""
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($GameRoot)) {
    if (-not [string]::IsNullOrWhiteSpace($env:GRFS_GAME_ROOT)) {
        $GameRoot = $env:GRFS_GAME_ROOT
    } else {
        $GameRoot = Join-Path (Split-Path -Parent $RepoRoot) "Tom Clancy's Ghost Recon Future Soldier"
    }
}
$PluginsDir = Join-Path $GameRoot "plugins"

foreach ($name in @("GRFS_PvpBots.asi", "GRFS_PvpBots.ini")) {
    $target = Join-Path $PluginsDir $name
    if (Test-Path -LiteralPath $target) {
        Remove-Item -LiteralPath $target -Force
        Write-Host "[GRFS-PVP-Bots] Removed $target"
    } else {
        Write-Host "[GRFS-PVP-Bots] Not present: $target"
    }
}
