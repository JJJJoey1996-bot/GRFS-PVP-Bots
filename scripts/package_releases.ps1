param(
    [string]$Version = "v0.38.0",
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

$BuildAsi = Join-Path $RepoRoot "build_x86\Release\GRFS_PvpBots.asi"
$SrcIni   = Join-Path $RepoRoot "configs\GRFS_PvpBots.ini"
$WinmmSrc = Join-Path $GameRoot "winmm.dll"
$DistDir  = Join-Path $RepoRoot "dist"

if (-not (Test-Path -LiteralPath $BuildAsi)) {
    Write-Host "[package] Built ASI not found; running build_and_deploy.ps1 first..."
    & (Join-Path $PSScriptRoot "build_and_deploy.ps1") -GameRoot $GameRoot
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if (-not (Test-Path -LiteralPath $SrcIni)) {
    throw "Missing config template: $SrcIni"
}
if (-not (Test-Path -LiteralPath $WinmmSrc)) {
    throw "Missing Ultimate ASI Loader winmm.dll at: $WinmmSrc"
}

$winmmInfo = (Get-Item -LiteralPath $WinmmSrc).VersionInfo
if ($winmmInfo.ProductName -notmatch "Ultimate-ASI-Loader") {
    throw "winmm.dll at $WinmmSrc is not Ultimate-ASI-Loader (ProductName=$($winmmInfo.ProductName))"
}

if (-not (Test-Path -LiteralPath $DistDir)) {
    New-Item -ItemType Directory -Path $DistDir -Force | Out-Null
}

$StageRoot = Join-Path $DistDir "_stage"
if (Test-Path -LiteralPath $StageRoot) {
    Remove-Item -LiteralPath $StageRoot -Recurse -Force
}

$MinimalStage = Join-Path $StageRoot "minimal"
$ModPackStage = Join-Path $StageRoot "modpack"
New-Item -ItemType Directory -Path (Join-Path $MinimalStage "plugins") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $ModPackStage "plugins") -Force | Out-Null

# 1. Minimal Package for JDevWebb/cross-com-enhanced (loader + ASI + INI + docs)
Copy-Item -LiteralPath $WinmmSrc -Destination (Join-Path $MinimalStage "winmm.dll") -Force
Copy-Item -LiteralPath $BuildAsi -Destination (Join-Path $MinimalStage "plugins\GRFS_PvpBots.asi") -Force
Copy-Item -LiteralPath $SrcIni   -Destination (Join-Path $MinimalStage "plugins\GRFS_PvpBots.ini") -Force

@"
Ultimate ASI Loader (winmm.dll v$($winmmInfo.FileVersion))
Copyright (C) ThirteenAG
Licensed under the MIT License
Upstream: https://github.com/ThirteenAG/Ultimate-ASI-Loader
"@ | Set-Content -LiteralPath (Join-Path $MinimalStage "LICENSE_UltimateASILoader.txt") -Encoding UTF8

@"
GRFS PvP AI Bots ($Version) — Minimal Package for JDevWebb/cross-com-enhanced
================================================================================

WARNING: ALPHA RELEASE / 2-PC HOST-CLIENT VERIFIED
- Requires Tom Clancy's Ghost Recon: Future Soldier PC v1.8 (Future Soldier DX11.exe).
- Host-only install required; unpatched remote human clients receive replicated bots, animations,
  weapon/head appearance, scoreboard sync, and optional Secondary Deployment Locations (when toggled ON in F8).
- DX9 is NOT supported. 4GB LAA patch on Future Soldier DX11.exe is strongly recommended.

Installation:
1. Install Cross-Com Enhanced (https://github.com/JDevWebb/cross-com-enhanced) first.
2. Copy everything in this ZIP into your game root folder (next to Future Soldier DX11.exe):
   - winmm.dll (Ultimate ASI Loader; skip if you already use dinput8.dll or winmm.dll)
   - plugins\GRFS_PvpBots.asi
   - plugins\GRFS_PvpBots.ini
3. Launch Future Soldier DX11.exe.

Key Highlights & Settings ($Version):
- Default AI Policy = V11 Modular Task Brain (Bot Warfare Task Stack + YaPB Danger Heatmap + SAIN Vision/Hearing/Cover Scoring + Questing Bots Squad Objective Director; DBNO finishing & multi-DLC verified)
- Secondary Deployment Locations: optional F8 host toggle ([ Default ] stock rules by default / [ ON ] always active; [Match] AlwaysEnableSecondarySpawns = false)
- 3A Dynamic Spatial Spread Cone + Max-2 Global Attack Token Director + Class Personas (RIF/SCT/ENG)
- Anti-Cheat (PunkBuster): Automatically disabled by GRFS_PvpBots.asi ([General] DisablePunkBuster = true).
- Multi-Core CPU Deadlock: If Yeti freezes on startup on high-core CPUs, limit game CPU affinity to 4 cores.
- Controls:
  * F8  = Open/Close Bot Console UI (defaults to English; EN/ZH toggle inside menu)
  * F6  = +1 Enemy Bot | F7 = +1 Ally Bot | Shift+F7 = Respawn Dead Bots | F12 = Fill 6v6
  * F1  = Write player + bot 3D diagnostic snapshot to GRFS_PvpBots.log (always enabled)
- See README.md & docs/DEVELOPER_HANDOFF.md in the repository for full technical notes.
"@ | Set-Content -LiteralPath (Join-Path $MinimalStage "INSTALL_MINIMAL_CROSSCOM.txt") -Encoding UTF8

# 2. Mod Pack for JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix
Copy-Item -LiteralPath $BuildAsi -Destination (Join-Path $ModPackStage "plugins\GRFS_PvpBots.asi") -Force
Copy-Item -LiteralPath $SrcIni   -Destination (Join-Path $ModPackStage "plugins\GRFS_PvpBots.ini") -Force

@"
GRFS PvP AI Bots ($Version) — Mod Pack for Ghost-Recon-Future-Soldier-Multiplayer-Fix
======================================================================================

WARNING: ALPHA RELEASE / 2-PC HOST-CLIENT VERIFIED
- Designed to drop cleanly into JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix
  alongside FutureSoldierFix.asi (never overwrites F5 overlay or existing loader DLLs).
- Host-only install required; unpatched remote human clients receive replicated bots & optional Secondary Spawns (when toggled ON in F8).

Installation:
1. Extract into your game root folder (next to Future Soldier DX11.exe).
   This adds:
   - plugins\GRFS_PvpBots.asi
   - plugins\GRFS_PvpBots.ini
2. Launch Future Soldier DX11.exe.

Key Highlights ($Version):
- Default AI Policy = V11 Modular Task Brain (Bot Warfare Task Stack + YaPB Danger Heatmap + SAIN Vision/Hearing/Cover Scoring + Questing Bots Squad Objective Director; DBNO finishing & multi-DLC verified)
- Secondary Deployment Locations: optional F8 host toggle ([ Default ] stock rules by default / [ ON ] always active; [Match] AlwaysEnableSecondarySpawns = false)
- 3A Dynamic Spatial Spread Cone + Max-2 Global Attack Token Director + Class Personas (RIF/SCT/ENG)

Recommended Settings in plugins\FutureSoldierFix.ini (already defaults in patch):
- [PunkBuster] Disable = true
- [System] MaxCpuCores = 4
- [Borderless] Enabled = true / PauseOnFocusLoss = false

Controls:
- F8  = Open/Close Bot Console UI (separate from F5 Cross-Com Console; EN/ZH toggle inside)
- F6  = +1 Enemy Bot | F7 = +1 Ally Bot | Shift+F7 = Respawn Dead Bots | F12 = Fill 6v6
- F1  = Write player + bot 3D diagnostic snapshot to GRFS_PvpBots.log (always enabled)
"@ | Set-Content -LiteralPath (Join-Path $ModPackStage "INSTALL_MULTIPLAYER_FIX.txt") -Encoding UTF8

$MinimalZip = Join-Path $DistDir "GRFS-PvP-Bots-$Version-Minimal-For-CrossComEnhanced.zip"
$ModPackZip = Join-Path $DistDir "GRFS-PvP-Bots-$Version-ModPack-For-MultiplayerFix.zip"

if (Test-Path -LiteralPath $MinimalZip) { Remove-Item -LiteralPath $MinimalZip -Force }
if (Test-Path -LiteralPath $ModPackZip) { Remove-Item -LiteralPath $ModPackZip -Force }

Compress-Archive -Path (Join-Path $MinimalStage "*") -DestinationPath $MinimalZip -CompressionLevel Optimal -Force
Compress-Archive -Path (Join-Path $ModPackStage "*") -DestinationPath $ModPackZip -CompressionLevel Optimal -Force

Remove-Item -LiteralPath $StageRoot -Recurse -Force

Write-Host "[package] Created: $MinimalZip ($( (Get-Item -LiteralPath $MinimalZip).Length ) bytes)"
Write-Host "[package] Created: $ModPackZip ($( (Get-Item -LiteralPath $ModPackZip).Length ) bytes)"
