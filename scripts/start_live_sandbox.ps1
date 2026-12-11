param(
    [string]$GameRoot = "",
    [switch]$NullRender = $true,
    [int]$EnemyBots = 3,
    [int]$AllyBots = 3,
    [int]$Team1Policy = 11,
    [int]$Team2Policy = 11,
    [int]$StartupTimeoutSec = 240,
    [string]$MenuMacroFile = "",
    [switch]$KeepAlive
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
if ([string]::IsNullOrWhiteSpace($MenuMacroFile)) {
    $MenuMacroFile = Join-Path $RepoRoot "configs\autotest_menu_default_map.json"
}

$ExePath       = Join-Path $GameRoot "Future Soldier DX11.exe"
$PluginsDir    = Join-Path $GameRoot "plugins"
$ReportPath    = Join-Path $GameRoot "GRFS_AutoTest_Report.json"
$LiveStatePath = Join-Path $GameRoot "GRFS_AutoTest_LiveState.json"
$KeyCmdPath    = Join-Path $GameRoot "GRFS_AutoTest_KeyCmd.txt"
$ShotCmdPath   = Join-Path $GameRoot "GRFS_AutoTest_ShotCmd.txt"
$LiveCmdPath   = Join-Path $GameRoot "GRFS_AutoTest_LiveCmd.txt"

if (-not (Test-Path -LiteralPath $ExePath)) {
    Write-Error "[Sandbox] Game executable not found: $ExePath"
    exit 1
}

$staleGame = Get-Process -Name "Future Soldier DX11" -ErrorAction SilentlyContinue
if ($staleGame) {
    Write-Host "[Sandbox] Stopping existing Future Soldier DX11.exe..." -ForegroundColor Yellow
    $staleGame | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2
}

foreach ($f in @($ReportPath, $LiveStatePath, $KeyCmdPath, $ShotCmdPath, $LiveCmdPath)) {
    if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue }
}
foreach ($dllPattern in @("GRFS_AiBrain_slot0.dll", "GRFS_AiBrain_slot1.dll", "GRFS_AiBrain_live.dll")) {
    $p = Join-Path $PluginsDir $dllPattern
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue }
}

$BuiltBrainDll = Join-Path $RepoRoot "build_x86\Release\GRFS_AiBrain.dll"
if (Test-Path -LiteralPath $BuiltBrainDll) {
    Copy-Item -LiteralPath $BuiltBrainDll -Destination (Join-Path $PluginsDir "GRFS_AiBrain_live.dll") -Force
}

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class Win32SandboxHelper {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern bool PostMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    public static void DismissErrorDialogs(uint gamePid, HashSet<uint> werPids) {
        EnumWindows((hWnd, lParam) => {
            if (!IsWindowVisible(hWnd)) return true;
            uint pid = 0;
            GetWindowThreadProcessId(hWnd, out pid);
            if (pid != gamePid && !werPids.Contains(pid)) return true;
            var cls = new StringBuilder(64);
            GetClassNameW(hWnd, cls, cls.Capacity);
            if (cls.ToString() != "#32770") return true;
            PostMessageW(hWnd, 0x0010, IntPtr.Zero, IntPtr.Zero);
            return true;
        }, IntPtr.Zero);
    }
}
"@

$parsedMacro = (Get-Content -LiteralPath $MenuMacroFile -Raw -Encoding UTF8) | ConvertFrom-Json
$macros = @($parsedMacro)
if ($macros.Count -eq 1 -and $macros[0] -is [System.Array]) {
    $macros = $macros[0]
}

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $ExePath
$psi.WorkingDirectory = $GameRoot
$psi.UseShellExecute = $false
$psi.EnvironmentVariables["GRFS_AUTOTEST"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_SANDBOX"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_EXIT"] = "0"
$psi.EnvironmentVariables["GRFS_AUTOTEST_AUTODEPLOY"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_SKIP_INTRO"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_SPOOF_FOCUS"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_NULLRENDER"] = $(if ($NullRender) { "1" } else { "0" })
$psi.EnvironmentVariables["GRFS_AUTOTEST_STARTUP_TIMEOUT_SEC"] = "$StartupTimeoutSec"
$psi.EnvironmentVariables["GRFS_AUTOTEST_ENEMY_BOTS"] = "$EnemyBots"
$psi.EnvironmentVariables["GRFS_AUTOTEST_ALLY_BOTS"] = "$AllyBots"
$psi.EnvironmentVariables["GRFS_AUTOTEST_REPORT"] = $ReportPath
$psi.EnvironmentVariables["GRFS_AUTOTEST_LIVESTATE"] = $LiveStatePath
$psi.EnvironmentVariables["GRFS_AUTOTEST_TEAM1_POLICY"] = "$Team1Policy"
$psi.EnvironmentVariables["GRFS_AUTOTEST_TEAM2_POLICY"] = "$Team2Policy"

Write-Host "[Sandbox] Launching persistent live match (${EnemyBots}v${AllyBots}, T1=P$Team1Policy, T2=P$Team2Policy, NullRender=$NullRender)..." -ForegroundColor Cyan
$proc = [System.Diagnostics.Process]::Start($psi)

$deadline = (Get-Date).AddSeconds($StartupTimeoutSec)
$relaunchGrace = (Get-Date).AddSeconds(20)
$trackedPid = [int]$proc.Id
$macroIdx = 0
$macroStageEnteredAt = $null
$keyCmdSeq = 0
$activatedHwnd = [IntPtr]::Zero
$expectedBots = $EnemyBots + $AllyBots
$lastStatus = ""

while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds $(if ($macroIdx -lt $macros.Count) { 300 } else { 800 })

    $live = $null
    if (Test-Path -LiteralPath $LiveStatePath) {
        try {
            $live = (Get-Content -LiteralPath $LiveStatePath -Raw -Encoding UTF8 -ErrorAction Stop) | ConvertFrom-Json
            if ($live -and $live.pid -and [int]$live.pid -gt 0) { $trackedPid = [int]$live.pid }
        } catch {}
    }

    try {
        $werSet = New-Object 'System.Collections.Generic.HashSet[uint32]'
        foreach ($wp in (Get-Process -Name "WerFault" -ErrorAction SilentlyContinue)) {
            [void]$werSet.Add([uint32]$wp.Id)
            Stop-Process -Id $wp.Id -Force -ErrorAction SilentlyContinue
        }
        [Win32SandboxHelper]::DismissErrorDialogs([uint32]$trackedPid, $werSet)
    } catch {}

    $alive = Get-Process -Id $trackedPid -ErrorAction SilentlyContinue
    if (-not $alive) {
        $anyGame = Get-Process -Name "Future Soldier DX11" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($anyGame) {
            $trackedPid = [int]$anyGame.Id
        } elseif ((Get-Date) -gt $relaunchGrace) {
            Write-Error "[Sandbox] Game exited unexpectedly during startup."
            exit 1
        }
    }

    if ($live) {
        $status = "[Sandbox] pid=$trackedPid scr=$($live.menuScreen) lobby=$($live.inHostedLobby)($($live.lobbyBotsCur)) state=$($live.matchState) armed=$($live.armedBots)/$expectedBots"
        if ($status -ne $lastStatus) {
            Write-Host $status
            $lastStatus = $status
        }

        if ($live.hwnd -and $live.hwnd -ne "0x00000000") {
            try {
                $curHwnd = [IntPtr]([Convert]::ToInt64("$($live.hwnd)".Replace("0x", ""), 16))
                if ($curHwnd -ne [IntPtr]::Zero -and $curHwnd -ne $activatedHwnd) {
                    [Win32SandboxHelper]::PostMessageW($curHwnd, 0x001C, [IntPtr]1, [IntPtr]0) | Out-Null
                    [Win32SandboxHelper]::PostMessageW($curHwnd, 0x0006, [IntPtr]1, [IntPtr]0) | Out-Null
                    [Win32SandboxHelper]::PostMessageW($curHwnd, 0x0007, [IntPtr]0, [IntPtr]0) | Out-Null
                    $activatedHwnd = $curHwnd
                }
            } catch {}
        }

        if ($macroIdx -lt $macros.Count -and $live.hwnd -and $live.hwnd -ne "0x00000000") {
            $step = $macros[$macroIdx]
            $condAi = ($null -eq $step.whenAiLoaded) -or ([bool]$live.aiLoaded -eq [bool]$step.whenAiLoaded)
            $condScreen = ($null -eq $step.whenMenuScreen -or [int64]$step.whenMenuScreen -lt 0) -or ([int64]$live.menuScreen -eq [int64]$step.whenMenuScreen)
            $condLobby = ($null -eq $step.whenInLobby) -or ([bool]$live.inHostedLobby -eq [bool]$step.whenInLobby)
            if ($condAi -and $condScreen -and $condLobby) {
                if ($null -eq $macroStageEnteredAt) { $macroStageEnteredAt = Get-Date }
                $delayMs = if ($null -ne $step.delayMs) { [int]$step.delayMs } else { 500 }
                if (((Get-Date) - $macroStageEnteredAt).TotalMilliseconds -ge $delayMs) {
                    $ds = "$($step.dik)".Trim()
                    $dikVal = [Convert]::ToInt32($ds.Substring(2), 16)
                    $holdMs = if ($null -ne $step.holdMs) { [int]$step.holdMs } else { 150 }
                    $keyCmdSeq++
                    $tmpCmd = $KeyCmdPath + ".tmp"
                    [System.IO.File]::WriteAllText($tmpCmd, "$keyCmdSeq,$dikVal,$holdMs")
                    Move-Item -LiteralPath $tmpCmd -Destination $KeyCmdPath -Force
                    Write-Host ("[Macro] Step {0}: dik=0x{1:X2} ({2})" -f $macroIdx, $dikVal, $step.comment) -ForegroundColor DarkCyan
                    $macroIdx++
                    $macroStageEnteredAt = $null
                }
            } else {
                $macroStageEnteredAt = $null
            }
        }

        if ([int]$live.matchState -eq 7 -and [int]$live.armedBots -ge $expectedBots) {
            Write-Host "[Sandbox] LIVE MATCH READY! Game remains running in background for hot-reload iterations." -ForegroundColor Green
            if (-not $KeepAlive) {
                exit 0
            }
            break
        }
    }
}

if (-not $KeepAlive) {
    Write-Error "[Sandbox] Timed out waiting for live match to arm."
    exit 1
}

while ($true) {
    Start-Sleep -Seconds 1
    $alive = Get-Process -Id $trackedPid -ErrorAction SilentlyContinue
    if (-not $alive) {
        $anyGame = Get-Process -Name "Future Soldier DX11" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($anyGame) {
            $trackedPid = [int]$anyGame.Id
        } else {
            Write-Host "[Sandbox] Game process exited cleanly." -ForegroundColor Cyan
            exit 0
        }
    }
    try {
        $werSet = New-Object 'System.Collections.Generic.HashSet[uint32]'
        foreach ($wp in (Get-Process -Name "WerFault" -ErrorAction SilentlyContinue)) {
            [void]$werSet.Add([uint32]$wp.Id)
            Stop-Process -Id $wp.Id -Force -ErrorAction SilentlyContinue
        }
        [Win32SandboxHelper]::DismissErrorDialogs([uint32]$trackedPid, $werSet)
    } catch {}
}
