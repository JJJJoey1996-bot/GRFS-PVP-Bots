param(
    [string]$GameRoot = "",
    [switch]$ResetWindow,
    [int]$Team1Policy = -1,
    [int]$Team2Policy = -1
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

$PluginsDir    = Join-Path $GameRoot "plugins"
$BuiltBrainDll = Join-Path $BuildDir "Release\GRFS_AiBrain.dll"
$BuiltTestsExe = Join-Path $BuildDir "Release\GRFS_AiBrainTests.exe"
$LiveBrainDll  = Join-Path $PluginsDir "GRFS_AiBrain_live.dll"
$LiveStatePath = Join-Path $GameRoot "GRFS_AutoTest_LiveState.json"
$LiveCmdScript = Join-Path $PSScriptRoot "live_cmd.ps1"

Write-Host "[HotReload] Building GRFS_AiBrain + GRFS_AiBrainTests..." -ForegroundColor Cyan
cmake --build $BuildDir --config Release --target GRFS_AiBrain GRFS_AiBrainTests
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[HotReload] Running offline unit tests..." -ForegroundColor Cyan
& $BuiltTestsExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not (Test-Path -LiteralPath $PluginsDir)) {
    New-Item -ItemType Directory -Path $PluginsDir -Force | Out-Null
}

$prevReloadCount = 0
if (Test-Path -LiteralPath $LiveStatePath) {
    try {
        $curSt = (Get-Content -LiteralPath $LiveStatePath -Raw -Encoding UTF8) | ConvertFrom-Json
        if ($curSt -and $null -ne $curSt.brainReloadCount) {
            $prevReloadCount = [int]$curSt.brainReloadCount
        }
    } catch {}
}

$tmpDll = $LiveBrainDll + ".tmp"
Copy-Item -LiteralPath $BuiltBrainDll -Destination $tmpDll -Force
Move-Item -LiteralPath $tmpDll -Destination $LiveBrainDll -Force
Write-Host "[HotReload] Deployed $LiveBrainDll" -ForegroundColor Green

$gameProc = Get-Process -Name "Future Soldier DX11" -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $gameProc) {
    Write-Host "[HotReload] Game not running; DLL staged for next launch/sandbox." -ForegroundColor Yellow
    exit 0
}

& $LiveCmdScript -GameRoot $GameRoot -Command "RELOAD_BRAIN"
$deadline = (Get-Date).AddSeconds(5)
$reloaded = $false
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 150
    try {
        $st = (Get-Content -LiteralPath $LiveStatePath -Raw -Encoding UTF8) | ConvertFrom-Json
        if ($st -and [int]$st.brainReloadCount -gt $prevReloadCount) {
            Write-Host ("[HotReload] Active in live game! brainReloadCount={0} ext={1}" -f $st.brainReloadCount, $st.brainExternalDll) -ForegroundColor Green
            $reloaded = $true
            break
        }
    } catch {}
}
if (-not $reloaded) {
    Write-Host "[HotReload] Warning: reloadCount did not increment within 5s (check GRFS_PvpBots.log)." -ForegroundColor Yellow
}

if ($Team1Policy -ge 0 -and $Team2Policy -ge 0) {
    & $LiveCmdScript -GameRoot $GameRoot -Command "SET_POLICIES $Team1Policy $Team2Policy"
}
if ($ResetWindow) {
    & $LiveCmdScript -GameRoot $GameRoot -Command "RESET_WINDOW"
}
& $LiveCmdScript -GameRoot $GameRoot -Status
