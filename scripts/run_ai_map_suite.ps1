param(
    [string]$GameRoot = "",
    [string]$MapCatalogFile = "",
    [int]$RunsPerMap = 3,
    [int]$DurationSec = 120,
    [int]$StartupTimeoutSec = 240,
    [int]$EnemyBots = 6,
    [int]$AllyBots = 5,
    [int]$StartMapIndex = 0,
    [int]$EndMapIndex = -1,
    [string]$MapFilter = "",
    [bool]$StopOnFail = $true,
    [switch]$SkipBuild,
    [switch]$NullRender,
    [string]$OutputDir = ""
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

if ([string]::IsNullOrWhiteSpace($MapCatalogFile)) {
    $MapCatalogFile = Join-Path $RepoRoot "configs\autotest_conflict_maps.json"
}
if (-not (Test-Path -LiteralPath $MapCatalogFile)) {
    Write-Error "[MapSuite] MapCatalogFile not found: $MapCatalogFile"
    exit 1
}

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $stamp = Get-Date -Format "yyyyMMdd_HHmmss"
    $OutputDir = Join-Path $RepoRoot ("selftest_reports\suite_" + $stamp)
}
if (-not (Test-Path -LiteralPath $OutputDir)) {
    New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
}

$catalog = Get-Content -LiteralPath $MapCatalogFile -Raw -Encoding UTF8 | ConvertFrom-Json
$allMaps = @($catalog.maps)
if ($allMaps.Count -eq 0) {
    Write-Error "[MapSuite] No maps defined in $MapCatalogFile"
    exit 1
}

if ($EndMapIndex -lt 0) {
    $EndMapIndex = ($allMaps | Measure-Object -Property index -Maximum).Maximum
}

$filterTokens = @()
if (-not [string]::IsNullOrWhiteSpace($MapFilter)) {
    $filterTokens = @($MapFilter.Split(',') | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
}

$selectedMaps = New-Object System.Collections.ArrayList
foreach ($m in $allMaps) {
    $idx = [int]$m.index
    if ($idx -lt $StartMapIndex -or $idx -gt $EndMapIndex) { continue }
    if ($filterTokens.Count -gt 0) {
        $matched = $false
        foreach ($tok in $filterTokens) {
            if ($tok -match '^\d+$' -and [int]$tok -eq $idx) {
                $matched = $true; break
            }
            if ($m.name.Equals($tok, [System.StringComparison]::OrdinalIgnoreCase)) {
                $matched = $true; break
            }
        }
        if (-not $matched) { continue }
    }
    [void]$selectedMaps.Add($m)
}

if ($selectedMaps.Count -eq 0) {
    Write-Error "[MapSuite] No maps matched StartMapIndex=$StartMapIndex EndMapIndex=$EndMapIndex MapFilter='$MapFilter'"
    exit 1
}

if (-not $SkipBuild) {
    $buildScript = Join-Path $PSScriptRoot "build_and_deploy.ps1"
    Write-Host "[MapSuite] Building and deploying GRFS_PvpBots.asi once before suite..." -ForegroundColor Cyan
    & $buildScript -GameRoot $GameRoot
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[MapSuite] Build failed with exit code $LASTEXITCODE"
        exit 1
    }
}

$selfTestScript = Join-Path $PSScriptRoot "run_ai_selftest.ps1"
$suiteStartedAt = Get-Date
$expectedTotalBots = $EnemyBots + $AllyBots
$summaryJsonPath = Join-Path $OutputDir "suite_summary.json"
$summaryMdPath   = Join-Path $OutputDir "suite_summary.md"

function Get-SafeSlug {
    param([string]$Name)
    $s = $Name -replace '[^A-Za-z0-9]+', '_'
    return $s.Trim('_')
}

function Build-MapMacroFile {
    param(
        [object]$Nav,
        [object]$MapEntry,
        [string]$DestPath
    )

    $steps = New-Object System.Collections.ArrayList
    foreach ($s in $Nav.baseToLobby) {
        [void]$steps.Add([ordered]@{
            whenAiLoaded   = [bool]$s.whenAiLoaded
            whenMenuScreen = [int]$s.whenMenuScreen
            delayMs        = [int]$s.delayMs
            dik            = [string]$s.dik
            holdMs         = [int]$s.holdMs
            comment        = [string]$s.comment
        })
    }

    $mIdx = [int]$MapEntry.index
    $mName = [string]$MapEntry.name
    if ($mIdx -gt 0) {
        $openDiks = @($Nav.openMapSelectDiks)
        for ($k = 0; $k -lt $openDiks.Count; $k++) {
            $d = [string]$openDiks[$k]
            $stepObj = [ordered]@{
                whenAiLoaded   = $true
                whenMenuScreen = 8
                whenInLobby    = $true
                delayMs        = $(if ($k -eq 0) { 2500 } else { 450 })
                dik            = $d
                holdMs         = 140
                comment        = "Lobby scr=8 open SELECT MAP step $($k + 1)/$($openDiks.Count)"
            }
            [void]$steps.Add($stepObj)
        }
        for ($r = 0; $r -lt $mIdx; $r++) {
            [void]$steps.Add([ordered]@{
                whenAiLoaded   = $true
                whenMenuScreen = 8
                whenInLobby    = $true
                delayMs        = $(if ($r -eq 0) { 700 } else { 260 })
                dik            = [string]$Nav.stepRightDik
                holdMs         = 110
                comment        = "SELECT MAP move right $($r + 1)/$mIdx toward $mName"
            })
        }
        [void]$steps.Add([ordered]@{
            whenAiLoaded   = $true
            whenMenuScreen = 8
            whenInLobby    = $true
            delayMs        = 450
            dik            = [string]$Nav.confirmMapDik
            holdMs         = 160
            comment        = "Confirm map [$mIdx] $mName (returns focus to LAUNCH)"
        })
        if ($Nav.returnToLaunchDiks) {
            foreach ($upDik in @($Nav.returnToLaunchDiks)) {
                [void]$steps.Add([ordered]@{
                    whenAiLoaded   = $true
                    whenMenuScreen = 8
                    whenInLobby    = $true
                    delayMs        = 350
                    dik            = [string]$upDik
                    holdMs         = 140
                    comment        = "Return focus to LAUNCH"
                })
            }
        }
        [void]$steps.Add([ordered]@{
            whenAiLoaded   = $true
            whenMenuScreen = 8
            whenInLobby    = $true
            delayMs        = 800
            dik            = [string]$Nav.launchDik
            holdMs         = 180
            comment        = "Click LAUNCH on [$mIdx] $mName"
        })
    } else {
        [void]$steps.Add([ordered]@{
            whenAiLoaded   = $true
            whenMenuScreen = 8
            whenInLobby    = $true
            delayMs        = 2500
            dik            = [string]$Nav.launchDik
            holdMs         = 180
            comment        = "Click LAUNCH on default map [0] $mName"
        })
    }

    $jsonOut = $steps | ConvertTo-Json -Depth 5
    [System.IO.File]::WriteAllText($DestPath, $jsonOut, [System.Text.UTF8Encoding]::new($false))
}

function Save-SuiteSummary {
    param(
        [object[]]$Results,
        [string]$JsonOut,
        [string]$MdOut,
        [string]$ModeName,
        [int]$RunsTarget,
        [int]$DurSec,
        [datetime]$StartedAt
    )

    $summaryObj = [ordered]@{
        mode       = $ModeName
        startedAt  = $StartedAt.ToString("yyyy-MM-dd HH:mm:ss")
        updatedAt  = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")
        runsPerMap = $RunsTarget
        durationSec = $DurSec
        maps       = $Results
    }
    $summaryObj | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $JsonOut -Encoding UTF8

    $sb = New-Object System.Text.StringBuilder
    [void]$sb.AppendLine("# GRFS-PVP-Bots AutoTest Map Suite Report ($ModeName)")
    [void]$sb.AppendLine("")
    [void]$sb.AppendLine("- Started: $($StartedAt.ToString('yyyy-MM-dd HH:mm:ss'))")
    [void]$sb.AppendLine("- Updated: $((Get-Date).ToString('yyyy-MM-dd HH:mm:ss'))")
    [void]$sb.AppendLine("- Policy: **$RunsTarget consecutive PASS runs per map**, **${DurSec}s** per match, Bots=${EnemyBots}v${AllyBots}")
    [void]$sb.AppendLine("")
    [void]$sb.AppendLine("| # | Map | Status | Passed Runs | Shots | Deaths/Resp | Stuck | Spin | SEH | Spawn Sample |")
    [void]$sb.AppendLine("| :-: | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |")
    foreach ($mr in $Results) {
        $runsList = @($mr.runs)
        $shotsStr = ($runsList | ForEach-Object { $_.totalShots }) -join "/"
        $drStr    = ($runsList | ForEach-Object { "$($_.totalDeaths)/$($_.totalRespawns)" }) -join ", "
        $stuckStr = ($runsList | ForEach-Object { $_.stuckMoveCount }) -join "/"
        $spinStr  = ($runsList | ForEach-Object { $_.spinLoopCount }) -join "/"
        $sehStr   = ($runsList | ForEach-Object { $_.sehExceptionCount }) -join "/"
        $spawnStr = if ($runsList.Count -gt 0 -and $runsList[0].firstSpawnPos) { $runsList[0].firstSpawnPos } else { "-" }
        [void]$sb.AppendLine("| $($mr.index) | $($mr.name) | $($mr.status) | $($mr.passedRuns)/$RunsTarget | $shotsStr | $drStr | $stuckStr | $spinStr | $sehStr | ``$spawnStr`` |")
    }
    [System.IO.File]::WriteAllText($MdOut, $sb.ToString(), [System.Text.UTF8Encoding]::new($false))
}

$mapResults = New-Object System.Collections.ArrayList
$overallFailed = $false

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host (" [MapSuite] Mode={0}  Maps={1}  RunsPerMap={2}  Duration={3}s  StopOnFail={4}" -f $catalog.mode, $selectedMaps.Count, $RunsPerMap, $DurationSec, $StopOnFail) -ForegroundColor Cyan
Write-Host (" [MapSuite] OutputDir={0}" -f $OutputDir) -ForegroundColor Cyan
Write-Host "============================================================" -ForegroundColor Cyan

foreach ($m in $selectedMaps) {
    $mIdx  = [int]$m.index
    $mName = [string]$m.name
    $slug  = Get-SafeSlug -Name $mName
    $macroPath = Join-Path $OutputDir ("macro_{0:D2}_{1}.json" -f $mIdx, $slug)
    Build-MapMacroFile -Nav $catalog.nav -MapEntry $m -DestPath $macroPath

    $mapRec = [ordered]@{
        index      = $mIdx
        uiSlot     = [int]$m.uiSlot
        name       = $mName
        status     = "RUNNING"
        passedRuns = 0
        runs       = New-Object System.Collections.ArrayList
    }
    [void]$mapResults.Add($mapRec)

    Write-Host ""
    Write-Host ("--- [Map {0:D2}: {1}] Starting {2} consecutive runs ---" -f $mIdx, $mName, $RunsPerMap) -ForegroundColor Yellow

    $mapFailed = $false
    for ($run = 1; $run -le $RunsPerMap; $run++) {
        $repOut = Join-Path $OutputDir ("map_{0:D2}_{1}_run{2}.json" -f $mIdx, $slug, $run)
        $logOut = Join-Path $OutputDir ("map_{0:D2}_{1}_run{2}.log" -f $mIdx, $slug, $run)
        $label  = ("[{0:D2}] {1} (Run {2}/{3})" -f $mIdx, $mName, $run, $RunsPerMap)

        Write-Host ("[MapSuite] Launching $label ...") -ForegroundColor Cyan
        $nullRenderArgs = @()
        if ($NullRender) { $nullRenderArgs += "-NullRender" }
        & $selfTestScript `
            -GameRoot $GameRoot `
            -SkipBuild `
            @nullRenderArgs `
            -DurationSec $DurationSec `
            -StartupTimeoutSec $StartupTimeoutSec `
            -EnemyBots $EnemyBots `
            -AllyBots $AllyBots `
            -MenuMacroFile $macroPath `
            -ReportPath $repOut `
            -MapLabel $label `
            -SaveLogPath $logOut

        $rc = $LASTEXITCODE
        $runStrictPass = $false
        $failReasons = New-Object System.Collections.ArrayList
        $rep = $null

        if (Test-Path -LiteralPath $repOut) {
            try {
                $rep = (Get-Content -LiteralPath $repOut -Raw -Encoding UTF8) | ConvertFrom-Json
            } catch {
                [void]$failReasons.Add("InvalidReportJson")
            }
        } else {
            [void]$failReasons.Add("MissingReport")
        }

        if ($rc -ne 0) {
            [void]$failReasons.Add("ExitCode=$rc")
        }
        if ($rep) {
            if (-not $rep.everEnteredLobby) { [void]$failReasons.Add("NeverEnteredLobby") }
            if ([int]$rep.lobbyBotsPeak -lt $expectedTotalBots) { [void]$failReasons.Add("LobbyBots=$($rep.lobbyBotsPeak)<$expectedTotalBots") }
            if ([int]$rep.armedBots -lt $expectedTotalBots) { [void]$failReasons.Add("ArmedBots=$($rep.armedBots)<$expectedTotalBots") }
            if ([int]$rep.zeroInteractionBots -gt 0) { [void]$failReasons.Add("ZeroInteract=$($rep.zeroInteractionBots)") }
            if ([int]$rep.stuckMoveCount -gt 0) { [void]$failReasons.Add("StuckMoves=$($rep.stuckMoveCount)") }
            if ([int]$rep.sehExceptionCount -gt 0) { [void]$failReasons.Add("SehExc=$($rep.sehExceptionCount)") }
            if ($failReasons.Count -eq 0 -and ($rep.verdict -eq "PASS" -or $rep.verdict -eq "WARN")) {
                $runStrictPass = $true
            } elseif ($failReasons.Count -eq 0) {
                [void]$failReasons.Add("Verdict=$($rep.verdict)")
            }
        }

        $firstSpawn = ""
        if (Test-Path -LiteralPath $logOut) {
            $mSpawn = Select-String -LiteralPath $logOut -Pattern '\[EXP_F6\] SpawnBody .*? pos=\(([^)]+)\)' | Select-Object -First 1
            if ($mSpawn -and $mSpawn.Matches.Count -gt 0) {
                $firstSpawn = $mSpawn.Matches[0].Groups[1].Value
            }
        }

        $runEntry = [ordered]@{
            run                 = $run
            strictPass          = $runStrictPass
            verdict             = $(if ($rep) { $rep.verdict } else { "MISSING" })
            reason              = $(if ($rep) { $rep.reason } else { "MissingReport" })
            failReasons         = @($failReasons)
            elapsedInitSec      = $(if ($rep) { [double]$rep.elapsedInitSec } else { 0.0 })
            elapsedMatchSec     = $(if ($rep) { [double]$rep.elapsedMatchSec } else { 0.0 })
            lobbyBotsPeak       = $(if ($rep) { [int]$rep.lobbyBotsPeak } else { 0 })
            armedBots           = $(if ($rep) { [int]$rep.armedBots } else { 0 })
            zeroInteractionBots = $(if ($rep) { [int]$rep.zeroInteractionBots } else { -1 })
            totalShots          = $(if ($rep) { [int]$rep.totalShots } else { 0 })
            totalDeaths         = $(if ($rep) { [int]$rep.totalDeaths } else { 0 })
            totalRespawns       = $(if ($rep) { [int]$rep.totalRespawns } else { 0 })
            stuckMoveCount      = $(if ($rep) { [int]$rep.stuckMoveCount } else { -1 })
            spinLoopCount       = $(if ($rep) { [int]$rep.spinLoopCount } else { -1 })
            sehExceptionCount   = $(if ($rep) { [int]$rep.sehExceptionCount } else { -1 })
            firstSpawnPos       = $firstSpawn
            reportFile          = $repOut
            logFile             = $logOut
        }
        [void]$mapRec.runs.Add($runEntry)
        if ($runStrictPass) {
            $mapRec.passedRuns++
        } else {
            $mapFailed = $true
            $mapRec.status = "FAIL"
        }

        Save-SuiteSummary -Results @($mapResults) -JsonOut $summaryJsonPath -MdOut $summaryMdPath `
            -ModeName $catalog.mode -RunsTarget $RunsPerMap -DurSec $DurationSec -StartedAt $suiteStartedAt

        if (-not $runStrictPass) {
            Write-Host ("[MapSuite][FAIL] {0} failed checks: {1}" -f $label, ($failReasons -join ", ")) -ForegroundColor Red
            Write-Host ("[MapSuite] Report : {0}" -f $repOut) -ForegroundColor Yellow
            Write-Host ("[MapSuite] Log    : {0}" -f $logOut) -ForegroundColor Yellow
            $overallFailed = $true
            if ($StopOnFail) {
                Write-Host ""
                Write-Host ("[MapSuite] Halting immediately (`$StopOnFail=true) for AI bug fix.") -ForegroundColor Red
                Write-Host ("[MapSuite] Resume after fix with: powershell -NoProfile -ExecutionPolicy Bypass -File `"{0}`" -StartMapIndex {1} -RunsPerMap {2} -DurationSec {3}" -f $PSCommandPath, $mIdx, $RunsPerMap, $DurationSec) -ForegroundColor Cyan
                exit 1
            }
            break
        }
    }

    if (-not $mapFailed) {
        $mapRec.status = "PASS"
        Save-SuiteSummary -Results @($mapResults) -JsonOut $summaryJsonPath -MdOut $summaryMdPath `
            -ModeName $catalog.mode -RunsTarget $RunsPerMap -DurSec $DurationSec -StartedAt $suiteStartedAt
        Write-Host ("[MAP PASS {0}/{1}] [{2:D2}] {3} -> advancing to next map!" -f $mapRec.passedRuns, $RunsPerMap, $mIdx, $mName) -ForegroundColor Green
    }
}

Write-Host ""
Write-Host "============================================================" -ForegroundColor Cyan
Write-Host (" [MapSuite] Finished! Summary: {0}" -f $summaryMdPath) -ForegroundColor Cyan
Write-Host "============================================================" -ForegroundColor Cyan
if ($overallFailed) { exit 1 } else { exit 0 }
