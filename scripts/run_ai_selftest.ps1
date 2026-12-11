param(
    [string]$GameRoot = "",
    [switch]$SkipBuild,
    [switch]$NullRender,
    [int]$DurationSec = 120,
    [int]$StartupTimeoutSec = 240,
    [int]$EnemyBots = 6,
    [int]$AllyBots = 5,
    [string]$MenuMacroFile = "",
    [switch]$AnalyzeOnly,
    [string]$ReportPath = "",
    [string]$MapLabel = "",
    [string]$SaveLogPath = "",
    [int]$MacroPollMs = 350,
    [int]$Team1Policy = 0,
    [int]$Team2Policy = 0,
    [switch]$StopOnObjWin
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

if ([string]::IsNullOrWhiteSpace($ReportPath)) {
    $ReportPath = Join-Path $GameRoot "GRFS_AutoTest_Report.json"
}
$LiveStatePath = Join-Path $GameRoot "GRFS_AutoTest_LiveState.json"
$KeyCmdPath    = Join-Path $GameRoot "GRFS_AutoTest_KeyCmd.txt"
$ShotCmdPath   = Join-Path $GameRoot "GRFS_AutoTest_ShotCmd.txt"
$LogPath       = Join-Path $GameRoot "GRFS_PvpBots.log"

function Show-GateReport {
    param(
        [string]$RepFile,
        [string]$BotLogFile,
        [string]$Label = ""
    )

    if (-not (Test-Path -LiteralPath $RepFile)) {
        Write-Host ""
        Write-Host "============================================================" -ForegroundColor Red
        Write-Host " [GATE FAIL - REPORT MISSING]" -ForegroundColor Red
        Write-Host " Report not found: $RepFile" -ForegroundColor Red
        Write-Host "============================================================" -ForegroundColor Red
        return 1
    }

    $raw = Get-Content -LiteralPath $RepFile -Raw -Encoding UTF8
    $rep = $raw | ConvertFrom-Json

    $verdictColor = "Green"
    if ($rep.verdict -eq "WARN") {
        $verdictColor = "Yellow"
    } elseif ($rep.verdict -ne "PASS") {
        $verdictColor = "Red"
    }

    Write-Host ""
    Write-Host "==================== AI SELF-TEST REPORT ====================" -ForegroundColor Cyan
    if (-not [string]::IsNullOrWhiteSpace($Label)) {
        Write-Host (" Map / Target : {0}" -f $Label) -ForegroundColor Cyan
    }
    Write-Host (" Verdict      : {0}" -f $rep.verdict) -ForegroundColor $verdictColor
    Write-Host (" Reason       : {0}" -f $rep.reason)
    Write-Host (" NullRender   : {0}" -f $rep.nullRenderAttached)
    if ($null -ne $rep.everEnteredLobby) {
        Write-Host (" Lobby Inject : entered={0}  peakLobbyBots={1}" -f $rep.everEnteredLobby, $rep.lobbyBotsPeak)
    }
    Write-Host (" Init / Match : {0:N1}s / {1:N1}s (matchState={2})" -f [double]$rep.elapsedInitSec, [double]$rep.elapsedMatchSec, $rep.matchState)
    Write-Host (" Bots Armed   : {0} / {1}" -f $rep.armedBots, $rep.botCount)
    Write-Host (" Distance (m) : mean={0:N2}  min={1:N2}  stationary={2}" -f [double]$rep.meanDistM, [double]$rep.minDistM, $rep.stationaryBots)
    if ($null -ne $rep.zeroInteractionBots) {
        Write-Host (" ZeroInteract : {0}" -f $rep.zeroInteractionBots)
    }
    Write-Host (" Combat       : shots={0}  deaths={1}  respawns={2}" -f $rep.totalShots, $rep.totalDeaths, $rep.totalRespawns)
    Write-Host (" Health       : spinLoops={0}  stuckMoves={1}  sehExc={2}  aiReloads={3}" -f $rep.spinLoopCount, $rep.stuckMoveCount, $rep.sehExceptionCount, $rep.aiReloadCount)
    if ($null -ne $rep.objectiveMetrics) {
        $om = $rep.objectiveMetrics
        Write-Host (" ObjectiveWin : winTeam={0}  winPolicy=P{1}  winSec={2:N1}s  hacks=(T1:{3}, T2:{4})" -f `
            $om.winnerTeam, $om.winnerPolicy, [double]$om.winTimeSec, $om.hacksT1, $om.hacksT2) -ForegroundColor Cyan
    }
    if ($null -ne $rep.combatMetrics) {
        $cm = $rep.combatMetrics
        Write-Host ""
        Write-Host "--- Combat Posture & A/B Metrics ---" -ForegroundColor Cyan
        foreach ($row in @(
            @{ Name = "Overall"; Data = $cm.overall },
            @{ Name = "Team 1 "; Data = $cm.team1 },
            @{ Name = "Team 2 "; Data = $cm.team2 }
        )) {
            $d = $row.Data
            if ($null -eq $d) { continue }
            Write-Host ("  {0} (P{1}) : K={2} D={3} KD={4:N2} | CoverK={5} (ADS={6},Blind={7}) OpenK={8} (Stand={9},Move={10}) | CoverShare={11:P1} Throw={12}(V:{13}) | Lives={14}(Var:{15}) | CoverTime={16:P1} OpenDeath={17:P1} | OocHold={18:N1}s Pacing={19} | Spin={20} Stuck={21}" -f `
                $row.Name, $d.policy, $d.scoreboardKills, $d.scoreboardDeaths, [double]$d.kdRatio, `
                $d.coverGunKills, $d.coverAdsKills, $d.coverBlindKills, `
                $d.openGunKills, $d.openStandingKills, $d.openMovingKills, `
                [double]$d.coverKillShare, $d.throws, $d.throwsVariant, `
                $d.livesSpawned, $d.variantLives, `
                [double]$d.coverTimeShare, [double]$d.openDeathShare, [double]$d.outOfCombatCoverHoldSec, $d.aimlessPacingEvents, $d.spinLoops, $d.stuckMoves)
        }
    }
    if ($null -ne $rep.tacticalMetrics) {
        $tm = $rep.tacticalMetrics
        Write-Host (" V11 Tactical : overwatchHolds={0}  audioSearches={1}  cqbFlankSwitches={2}  macroGoals={3}" -f `
            $tm.v11OverwatchHolds, $tm.v11AudioSearches, $tm.v11CqbFlankSwitches, $tm.v11MacroGoalsReached) -ForegroundColor Cyan
    }

    if ($rep.anomalies -and $rep.anomalies.Count -gt 0) {
        Write-Host ""
        Write-Host "--- Locomotion Anomalies (3D Coordinates & Goals) ---" -ForegroundColor Yellow
        foreach ($a in $rep.anomalies) {
            $posStr = "({0:N2}, {1:N2}, {2:N2})" -f [double]$a.pos[0], [double]$a.pos[1], [double]$a.pos[2]
            $goalStr = "none"
            if ($a.hasGoal) {
                $goalStr = "({0:N2}, {1:N2}, {2:N2})" -f [double]$a.goal[0], [double]$a.goal[1], [double]$a.goal[2]
            }
            Write-Host ("  [{0}] Bot[{1}] t={2:N1}s gait={3} tac={4} pos={5} goal={6} L={7:N2}m D={8:N2}m eff={9:N2} R={10:N2}m yaw={11:N0}deg" -f `
                $a.kind, $a.botSlot, [double]$a.tMatchSec, $a.gait, $a.tacState, $posStr, $goalStr, `
                [double]$a.pathLenM, [double]$a.netDispM, [double]$a.efficiency, [double]$a.radiusM, [double]$a.cumYawDeg)
        }
    }

    if (Test-Path -LiteralPath $BotLogFile) {
        $errLines = Select-String -LiteralPath $BotLogFile -Pattern "\[ERR\]|exc=0x(?!00000000\b)|FATAL CRASH|STALL detected" -CaseSensitive:$false | Select-Object -Last 10
        if ($errLines) {
            Write-Host ""
            Write-Host "--- Recent Log Errors / Exceptions ---" -ForegroundColor Yellow
            foreach ($el in $errLines) {
                Write-Host ("  L{0}: {1}" -f $el.LineNumber, $el.Line)
            }
        }
    }

    $gatePassed = ($rep.verdict -eq "PASS") -or ($rep.verdict -eq "WARN")
    Write-Host ""
    if ($gatePassed) {
        Write-Host " [GATE PASS - READY FOR PLAYER RE-TEST]" -ForegroundColor Green
        Write-Host "============================================================" -ForegroundColor Cyan
        return 0
    } else {
        Write-Host " [GATE FAIL - AI MUST FIX BEFORE PLAYER RE-TEST]" -ForegroundColor Red
        Write-Host "============================================================" -ForegroundColor Cyan
        return 1
    }
}

if ($AnalyzeOnly) {
    $rc = Show-GateReport -RepFile $ReportPath -BotLogFile $LogPath -Label $MapLabel
    exit $rc
}

if (-not $SkipBuild) {
    $buildScript = Join-Path $PSScriptRoot "build_and_deploy.ps1"
    Write-Host "[SelfTest] Building and deploying GRFS_PvpBots.asi..." -ForegroundColor Cyan
    & $buildScript -GameRoot $GameRoot
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[SelfTest] Build failed with exit code $LASTEXITCODE"
        exit 1
    }
}

$ExePath = Join-Path $GameRoot "Future Soldier DX11.exe"
if (-not (Test-Path -LiteralPath $ExePath)) {
    Write-Error "[SelfTest] Game executable not found: $ExePath"
    exit 1
}

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class Win32AutoTestHelper {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowTextW(IntPtr hWnd, StringBuilder lpString, int nMaxCount);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool PostMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint MapVirtualKeyW(uint uCode, uint uMapType);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);

    [StructLayout(LayoutKind.Sequential)]
    public struct INPUT {
        public uint type;
        public INPUTUNION u;
    }

    [StructLayout(LayoutKind.Explicit)]
    public struct INPUTUNION {
        [FieldOffset(0)] public MOUSEINPUT mi;
        [FieldOffset(0)] public KEYBDINPUT ki;
        [FieldOffset(0)] public HARDWAREINPUT hi;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MOUSEINPUT {
        public int dx;
        public int dy;
        public uint mouseData;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct HARDWAREINPUT {
        public uint uMsg;
        public ushort wParamL;
        public ushort wParamH;
    }

    public static void SendKeyTap(IntPtr hWnd, ushort vk, bool usePostMessageOnly) {
        ushort scan = (ushort)MapVirtualKeyW(vk, 0);
        if (usePostMessageOnly) {
            IntPtr lDown = new IntPtr(1 | (scan << 16));
            IntPtr lUp   = new IntPtr(1 | (scan << 16) | (1 << 30) | (1 << 31));
            PostMessageW(hWnd, 0x0100, new IntPtr(vk), lDown);
            System.Threading.Thread.Sleep(60);
            PostMessageW(hWnd, 0x0101, new IntPtr(vk), lUp);
            return;
        }
        SetForegroundWindow(hWnd);
        System.Threading.Thread.Sleep(40);
        var inputs = new INPUT[2];
        inputs[0].type = 1; // INPUT_KEYBOARD
        inputs[0].u.ki.wVk = vk;
        inputs[0].u.ki.wScan = scan;
        inputs[0].u.ki.dwFlags = 0x0008; // KEYEVENTF_SCANCODE
        inputs[1].type = 1;
        inputs[1].u.ki.wVk = vk;
        inputs[1].u.ki.wScan = scan;
        inputs[1].u.ki.dwFlags = 0x0008 | 0x0002; // KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP
        if (scan == 0) {
            inputs[0].u.ki.dwFlags = 0;
            inputs[1].u.ki.dwFlags = 0x0002;
        }
        SendInput(1, new INPUT[] { inputs[0] }, Marshal.SizeOf(typeof(INPUT)));
        System.Threading.Thread.Sleep(70);
        SendInput(1, new INPUT[] { inputs[1] }, Marshal.SizeOf(typeof(INPUT)));
    }

    public static List<string> DismissErrorDialogs(uint gamePid, HashSet<uint> werPids) {
        var dismissed = new List<string>();
        EnumWindows((hWnd, lParam) => {
            if (!IsWindowVisible(hWnd)) return true;
            uint pid = 0;
            GetWindowThreadProcessId(hWnd, out pid);
            if (pid != gamePid && !werPids.Contains(pid)) return true;

            var cls = new StringBuilder(64);
            GetClassNameW(hWnd, cls, cls.Capacity);
            if (cls.ToString() != "#32770") return true;

            var title = new StringBuilder(256);
            GetWindowTextW(hWnd, title, title.Capacity);
            dismissed.Add(string.Format("pid={0} title='{1}'", pid, title.ToString()));
            PostMessageW(hWnd, 0x0010, IntPtr.Zero, IntPtr.Zero); // WM_CLOSE
            return true;
        }, IntPtr.Zero);
        return dismissed;
    }
}
"@

$macros = @()
if (-not [string]::IsNullOrWhiteSpace($MenuMacroFile)) {
    if (-not (Test-Path -LiteralPath $MenuMacroFile)) {
        Write-Error "[SelfTest] MenuMacroFile not found: $MenuMacroFile"
        exit 1
    }
    $parsedMacro = (Get-Content -LiteralPath $MenuMacroFile -Raw -Encoding UTF8) | ConvertFrom-Json
    if ($parsedMacro) {
        $macros = @($parsedMacro)
    }
}

if (Test-Path -LiteralPath $ReportPath) {
    Remove-Item -LiteralPath $ReportPath -Force
}
if (Test-Path -LiteralPath $LiveStatePath) {
    Remove-Item -LiteralPath $LiveStatePath -Force
}
if (Test-Path -LiteralPath $KeyCmdPath) {
    Remove-Item -LiteralPath $KeyCmdPath -Force
}
if (Test-Path -LiteralPath $ShotCmdPath) {
    Remove-Item -LiteralPath $ShotCmdPath -Force
}

$staleGame = Get-Process -Name "Future Soldier DX11" -ErrorAction SilentlyContinue
if ($staleGame) {
    Write-Host "[SelfTest] Cleaning up stale Future Soldier DX11.exe process(es)..." -ForegroundColor Yellow
    $staleGame | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2
}

$crossComExe = Join-Path (Join-Path $GameRoot "GRFSFIX_Server") "crosscom-server.exe"
$crossComProc = Get-Process -Name "crosscom-server" -ErrorAction SilentlyContinue
if ((Test-Path -LiteralPath $crossComExe) -and (-not $crossComProc)) {
    Write-Host "[SelfTest][Info] crosscom-server.exe not currently running (FutureSoldierFix auto-starts it on game launch)." -ForegroundColor DarkGray
}

$psi = New-Object System.Diagnostics.ProcessStartInfo
$psi.FileName = $ExePath
$psi.WorkingDirectory = $GameRoot
$psi.UseShellExecute = $false
$psi.EnvironmentVariables["GRFS_AUTOTEST"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_EXIT"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_AUTODEPLOY"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_SKIP_INTRO"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_SPOOF_FOCUS"] = "1"
$psi.EnvironmentVariables["GRFS_AUTOTEST_NULLRENDER"] = $(if ($NullRender) { "1" } else { "0" })
$psi.EnvironmentVariables["GRFS_AUTOTEST_DURATION_SEC"] = "$DurationSec"
$psi.EnvironmentVariables["GRFS_AUTOTEST_STARTUP_TIMEOUT_SEC"] = "$StartupTimeoutSec"
$psi.EnvironmentVariables["GRFS_AUTOTEST_ENEMY_BOTS"] = "$EnemyBots"
$psi.EnvironmentVariables["GRFS_AUTOTEST_ALLY_BOTS"] = "$AllyBots"
$psi.EnvironmentVariables["GRFS_AUTOTEST_REPORT"] = $ReportPath
$psi.EnvironmentVariables["GRFS_AUTOTEST_LIVESTATE"] = $LiveStatePath
$psi.EnvironmentVariables["GRFS_AUTOTEST_TEAM1_POLICY"] = "$Team1Policy"
$psi.EnvironmentVariables["GRFS_AUTOTEST_TEAM2_POLICY"] = "$Team2Policy"
$psi.EnvironmentVariables["GRFS_AUTOTEST_STOP_ON_OBJ_WIN"] = $(if ($StopOnObjWin) { "1" } else { "0" })

$mapTag = if ([string]::IsNullOrWhiteSpace($MapLabel)) { "default" } else { $MapLabel }
Write-Host "[SelfTest] Launching Future Soldier DX11.exe (Map=$mapTag, NullRender=$NullRender, Duration=${DurationSec}s, StopOnObjWin=$StopOnObjWin, Bots=${EnemyBots}v${AllyBots}, T1=P${Team1Policy}, T2=P${Team2Policy})..." -ForegroundColor Cyan
$proc = [System.Diagnostics.Process]::Start($psi)

$outerDeadline = (Get-Date).AddSeconds($StartupTimeoutSec + $DurationSec + 60)
$relaunchGraceDeadline = (Get-Date).AddSeconds(20)
$macroIdx = 0
$macroStageEnteredAt = $null
$trackedPid = [int]$proc.Id
$lastLoggedLive = ""
$keyCmdSeq = 0
$activatedHwnd = [IntPtr]::Zero

while ($true) {
    $pollMs = if ($macroIdx -lt $macros.Count) { [Math]::Max(150, $MacroPollMs) } else { 1000 }
    Start-Sleep -Milliseconds $pollMs

    # Track relaunched child PID (Future Soldier DX11.exe restarts itself once on launch)
    $liveObj = $null
    if (Test-Path -LiteralPath $LiveStatePath) {
        try {
            $liveRaw = Get-Content -LiteralPath $LiveStatePath -Raw -Encoding UTF8 -ErrorAction Stop
            $liveObj = $liveRaw | ConvertFrom-Json
            if ($liveObj -and $liveObj.pid -and [int]$liveObj.pid -gt 0) {
                $trackedPid = [int]$liveObj.pid
            }
        } catch {}
    }

    # Dismiss any modal Windows crash / memory error popups (#32770) or WerFault.exe
    try {
        $werSet = New-Object 'System.Collections.Generic.HashSet[uint32]'
        $werProcs = Get-Process -Name "WerFault" -ErrorAction SilentlyContinue
        foreach ($wp in $werProcs) {
            [void]$werSet.Add([uint32]$wp.Id)
        }
        $closedDialogs = [Win32AutoTestHelper]::DismissErrorDialogs([uint32]$trackedPid, $werSet)
        foreach ($d in $closedDialogs) {
            Write-Host ""
            Write-Host "[SelfTest][POPUP_DISMISSED] $d" -ForegroundColor Yellow
        }
        foreach ($wp in $werProcs) {
            try {
                Stop-Process -Id $wp.Id -Force -ErrorAction SilentlyContinue
                Write-Host ""
                Write-Host "[SelfTest][POPUP_DISMISSED] Killed WerFault pid=$($wp.Id)" -ForegroundColor Yellow
            } catch {}
        }
    } catch {}

    $aliveProc = Get-Process -Id $trackedPid -ErrorAction SilentlyContinue
    if (-not $aliveProc) {
        $anyGame = Get-Process -Name "Future Soldier DX11" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($anyGame) {
            $trackedPid = [int]$anyGame.Id
            $aliveProc = $anyGame
        } elseif ((Get-Date) -gt $relaunchGraceDeadline) {
            Write-Host ""
            Write-Host "[SelfTest] Tracked game process (pid=$trackedPid) has exited." -ForegroundColor Cyan
            break
        }
    }

    if ((Get-Date) -gt $outerDeadline) {
        Write-Host ""
        Write-Host "[SelfTest] Outer watchdog timeout reached; terminating game process..." -ForegroundColor Red
        try { if ($aliveProc) { Stop-Process -Id $aliveProc.Id -Force -ErrorAction SilentlyContinue } } catch {}
        break
    }

    if ($liveObj) {
        $live = $liveObj
        $scrStr = if ($null -ne $live.menuScreen) { "$($live.menuScreen)" } else { "?" }
        $statusLine = "[Live] pid=$trackedPid ai=$($live.aiLoaded) scr=$scrStr lobby=$($live.inHostedLobby)($($live.lobbyBotsCur)/$($live.lobbyBotsPeak)) state=$($live.matchState) bots=$($live.armedBots)/$($live.botCount) tMatch=$([double]$live.elapsedMatchSec) spin=$($live.spinLoopCount) stuck=$($live.stuckMoveCount) seh=$($live.sehExceptionCount) fin=$($live.finished)"
        if ($statusLine -ne $lastLoggedLive) {
            Write-Host $statusLine
            $lastLoggedLive = $statusLine
        }

        if ($live.finished -and (Test-Path -LiteralPath $ReportPath)) {
            Start-Sleep -Seconds 2
            break
        }

        if ($live.hwnd -and $live.hwnd -ne "0x00000000") {
            try {
                $curHwnd = [IntPtr]([Convert]::ToInt64("$($live.hwnd)".Replace("0x", ""), 16))
                if ($curHwnd -ne [IntPtr]::Zero -and $curHwnd -ne $activatedHwnd) {
                    [Win32AutoTestHelper]::PostMessageW($curHwnd, 0x001C, [IntPtr]1, [IntPtr]0) | Out-Null
                    [Win32AutoTestHelper]::PostMessageW($curHwnd, 0x0006, [IntPtr]1, [IntPtr]0) | Out-Null
                    [Win32AutoTestHelper]::PostMessageW($curHwnd, 0x0007, [IntPtr]0, [IntPtr]0) | Out-Null
                    $activatedHwnd = $curHwnd
                }
            } catch {}
        }

        if ($macroIdx -lt $macros.Count -and $live.hwnd -and $live.hwnd -ne "0x00000000") {
            $step = $macros[$macroIdx]
            $condAi = $true
            if ($null -ne $step.whenAiLoaded) {
                $condAi = ([bool]$live.aiLoaded -eq [bool]$step.whenAiLoaded)
            }
            $condScreen = $true
            if ($null -ne $step.whenMenuScreen -and [int64]$step.whenMenuScreen -ge 0) {
                $curScr = if ($null -ne $live.menuScreen) { [int64]$live.menuScreen } else { -1 }
                $condScreen = ($curScr -eq [int64]$step.whenMenuScreen)
            }
            $condLobby = $true
            if ($null -ne $step.whenInLobby) {
                $condLobby = ([bool]$live.inHostedLobby -eq [bool]$step.whenInLobby)
            }
            $condState = $true
            if ($null -ne $step.whenMatchState -and [int]$step.whenMatchState -ge 0) {
                $condState = ([int]$live.matchState -eq [int]$step.whenMatchState)
            }
            if ($condAi -and $condScreen -and $condLobby -and $condState) {
                if ($null -eq $macroStageEnteredAt) {
                    $macroStageEnteredAt = Get-Date
                }
                $delayMs = if ($null -ne $step.delayMs) { [int]$step.delayMs } else { 500 }
                if (((Get-Date) - $macroStageEnteredAt).TotalMilliseconds -ge $delayMs) {
                    $dikVal = 0
                    if ($null -ne $step.dik) {
                        $ds = "$($step.dik)".Trim()
                        if ($ds.StartsWith("0x", [System.StringComparison]::OrdinalIgnoreCase)) {
                            $dikVal = [Convert]::ToInt32($ds.Substring(2), 16)
                        } else {
                            $dikVal = [int]$ds
                        }
                    } elseif ($null -ne $step.vk) {
                        $dikVal = [int][Win32AutoTestHelper]::MapVirtualKeyW([uint16]$step.vk, 0)
                    }
                    $holdMs = if ($null -ne $step.holdMs) { [int]$step.holdMs } else { 150 }
                    if ($dikVal -gt 0 -and $dikVal -lt 256) {
                        $keyCmdSeq++
                        $tmpCmd = $KeyCmdPath + ".tmp"
                        [System.IO.File]::WriteAllText($tmpCmd, "$keyCmdSeq,$dikVal,$holdMs")
                        Move-Item -LiteralPath $tmpCmd -Destination $KeyCmdPath -Force
                        Write-Host ("[Macro] Injected DIK step {0} seq={1} dik=0x{2:X2} hold={3}ms ({4})" -f $macroIdx, $keyCmdSeq, $dikVal, $holdMs, $step.comment) -ForegroundColor DarkCyan
                    }
                    $macroIdx++
                    $macroStageEnteredAt = $null
                }
            } else {
                $macroStageEnteredAt = $null
            }
        }
    }
}

Write-Host ""
Start-Sleep -Seconds 1
$stillAlive = Get-Process -Id $trackedPid -ErrorAction SilentlyContinue
if ($stillAlive) {
    $stillAlive.WaitForExit(5000) | Out-Null
}

if (-not [string]::IsNullOrWhiteSpace($SaveLogPath) -and (Test-Path -LiteralPath $LogPath)) {
    $saveDir = Split-Path -Parent $SaveLogPath
    if (-not [string]::IsNullOrWhiteSpace($saveDir) -and -not (Test-Path -LiteralPath $saveDir)) {
        New-Item -ItemType Directory -Path $saveDir -Force | Out-Null
    }
    Copy-Item -LiteralPath $LogPath -Destination $SaveLogPath -Force
}

$rc = Show-GateReport -RepFile $ReportPath -BotLogFile $LogPath -Label $MapLabel
exit $rc
