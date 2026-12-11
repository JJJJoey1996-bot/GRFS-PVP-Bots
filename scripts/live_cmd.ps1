param(
    [string]$GameRoot = "",
    [string]$Command = "",
    [switch]$Status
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

$LiveStatePath = Join-Path $GameRoot "GRFS_AutoTest_LiveState.json"
$LiveCmdPath   = Join-Path $GameRoot "GRFS_AutoTest_LiveCmd.txt"

function Read-LiveState {
    if (-not (Test-Path -LiteralPath $LiveStatePath)) { return $null }
    try {
        return (Get-Content -LiteralPath $LiveStatePath -Raw -Encoding UTF8 -ErrorAction Stop) | ConvertFrom-Json
    } catch {
        return $null
    }
}

if (-not [string]::IsNullOrWhiteSpace($Command)) {
    $cur = Read-LiveState
    $nextSeq = 1
    if ($cur -and $null -ne $cur.lastLiveCmdSeq) {
        $nextSeq = [int]$cur.lastLiveCmdSeq + 1
    }
    if (Test-Path -LiteralPath $LiveCmdPath) {
        try {
            $raw = (Get-Content -LiteralPath $LiveCmdPath -Raw -ErrorAction Stop).Trim()
            if ($raw -match '^(\d+)\s+') {
                $fileSeq = [int]$Matches[1]
                if ($fileSeq -ge $nextSeq) { $nextSeq = $fileSeq + 1 }
            }
        } catch {}
    }

    $tmp = $LiveCmdPath + ".tmp"
    [System.IO.File]::WriteAllText($tmp, "$nextSeq $Command")
    Move-Item -LiteralPath $tmp -Destination $LiveCmdPath -Force
    Write-Host "[LiveCmd] Sent seq=$nextSeq cmd='$Command'" -ForegroundColor Cyan

    $deadline = (Get-Date).AddSeconds(5)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 150
        $s = Read-LiveState
        if ($s -and $null -ne $s.lastLiveCmdSeq -and [int]$s.lastLiveCmdSeq -ge $nextSeq) {
            break
        }
    }
}

$st = Read-LiveState
if ($Status -or [string]::IsNullOrWhiteSpace($Command)) {
    if (-not $st) {
        Write-Host "[LiveCmd] LiveState not found: $LiveStatePath" -ForegroundColor Yellow
        exit 0
    }
    Write-Host ("[LiveState] pid={0} state={1} armed={2}/{3} tMatch={4:N1}s win={5:N1}s reload={6}(ext={7}) T1(P{8})={9}/{10} hold={11:N1}s pac={12} | T2(P{13})={14}/{15} hold={16:N1}s pac={17} | V11(hold={18} audio={19} flank={20} macro={21}) spin={22} stuck={23} seh={24}" -f `
        $st.pid, $st.matchState, $st.armedBots, $st.botCount, [double]$st.elapsedMatchSec, [double]$st.windowSec, `
        $st.brainReloadCount, $st.brainExternalDll, `
        $st.t1Policy, $st.t1Kills, $st.t1Deaths, [double]$st.t1OocHoldSec, $st.t1Pacing, `
        $st.t2Policy, $st.t2Kills, $st.t2Deaths, [double]$st.t2OocHoldSec, $st.t2Pacing, `
        $st.v11OverwatchHolds, $st.v11AudioSearches, $st.v11CqbFlankSwitches, $st.v11MacroGoals, `
        $st.spinLoopCount, $st.stuckMoveCount, $st.sehExceptionCount) -ForegroundColor Green
    if ($null -ne $st.t1Stray) {
        Write-Host ("[Audit] T1(P{0}): stray={1:P1} multiBad={2:P1} ignTgt={3} sprint={4:P1} objConv={5:P1} stall={6} dry={7} aimMis={8} | T2(P{9}): stray={10:P1} multiBad={11:P1} ignTgt={12} sprint={13:P1} objConv={14:P1} stall={15} dry={16} aimMis={17} | maxPitchErr={18:N1}deg" -f `
            $st.t1Policy, [double]$st.t1Stray, [double]$st.t1MultiBad, $st.t1IgnTgt, [double]$st.t1Sprint, [double]$st.t1ObjConv, $st.t1Stall, $st.t1Dry, $st.t1AimMis, `
            $st.t2Policy, [double]$st.t2Stray, [double]$st.t2MultiBad, $st.t2IgnTgt, [double]$st.t2Sprint, [double]$st.t2ObjConv, $st.t2Stall, $st.t2Dry, $st.t2AimMis, [double]$st.maxPitchErr) -ForegroundColor Yellow
    }
}
