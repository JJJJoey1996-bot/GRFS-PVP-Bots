#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

namespace Core {

struct Config {
    bool enabled = true;
    bool disablePunkBuster = true;
    std::wstring logFile = L"GRFS_PvpBots.log";
    int spawnHookKey = VK_F8;
    int snapshotKey = VK_F9;
    int liveMonitorKey = VK_F10;
    int deepDumpKey = VK_F11;
    int coverRecMarkKey = VK_F1;
    int coverRecToggleKey = VK_F2;
    bool coverRecAutoStart = false;
    bool debugHotkeysEnabled = false;
    uint32_t monitorIntervalMs = 250;
    uint32_t deepDumpBytes = 512;

    int spawnBodyKey = VK_F6;
    int joinFakePeerKey = VK_F7;
    int fill6v6Key = VK_F12;
    uint32_t testBankIdx = 0x37;
    uint32_t testElemIdx = 0x64;
    uint32_t testOwnerPeerId = 0xFF;
    float spawnForwardMeters = 4.0f;

    // 6v6 Match settings
    uint32_t matchEnemyBots = 6;
    uint32_t matchAllyBots = 5;
    bool useMapSpawnPoints = true;
    bool alwaysEnableSecondarySpawns = false;
    bool botAutoRespawn = true;
    float botAutoRespawnDelaySec = 6.0f;
    bool disableWeaponDrops = false;

    // Bot AI settings (never bind VK_F5; reserved by FutureSoldierFix Overlay)
    int botAiToggleKey = VK_F4;
    int coverTestToggleKey = VK_F3;
    bool botAiAutoStart = true;
    bool botCoverTestMode = false;
    bool botAllowFire = true;
    bool botAllowMove = true;
    bool botAllowSprint = true;
    bool botDiverseWeapons = true;
    float botEngageRangeMeters = 300.0f;
    float botBurstSec = 0.55f;
    float botBurstPauseSec = 0.42f;
    float botReloadSec = 2.20f;
    float botAimSpreadDeg = 1.35f;
    bool botUseLosRaycast = true;
    float botVisionFovDeg = 125.0f;
    float botReactionSec = 0.28f;
    float botAimTurnRateDegSec = 210.0f;
    float botCloseSenseMeters = 2.0f;
    float botHearGunshotMeters = 65.0f;
    float botHearSprintMeters = 18.0f;
    float botHearExploMeters = 75.0f;
    float botAllyShoutMeters = 35.0f;
    float botCoverSuppressSec = 4.0f;
    bool botAllowGrenades = true;
    float botGrenadeFlushSec = 2.0f;
    float botGrenadeCooldownSec = 7.5f;
    bool botAllowWeaponSwap = true;
    bool botUseNavMesh = true;
    bool botUseCover = true;
    bool botAllowPatrol = true;
    uint32_t botAiPolicy = 11; // 0 = V0_Baseline, ..., 10 = V10_CounterWaveRally, 11 = V11_ModularTaskBrain

    // Standalone DX11 Bot UI overlay (never bind VK_F5; reserved by FutureSoldierFix)
    int uiMenuKey = VK_F8;
    bool uiOverlayEnabled = true;
    bool autoLowerLobbyMinPlayers = false;
    bool allowLobbyBotsInMultiplayer = true;
    bool pinMatchHostToLobbyHost = true;
    int uiLanguage = 0; // 0 = English (default), 1 = Simplified Chinese

    // Automated headless / AI self-testing (OFF by default; activated via env vars or [AutoTest] INI)
    bool autoTestEnabled = false;
    bool autoTestNullRender = false;
    bool autoTestAutoDeploy = true;
    bool autoTestExitOnFinish = false;
    uint32_t autoTestEnemyBots = 6;
    uint32_t autoTestAllyBots = 5;
    uint32_t autoTestDurationSec = 90;
    uint32_t autoTestStartupTimeoutSec = 180;
    uint32_t autoTestWatchdogStallMs = 8000;
    float autoTestSpinWindowSec = 5.0f;
    float autoTestSpinMinPathM = 5.0f;
    float autoTestSpinMaxNetM = 1.6f;
    float autoTestSpinMaxEff = 0.22f;
    float autoTestSpinMaxRadiusM = 2.5f;
    float autoTestStuckMinMoveSec = 4.5f;
    float autoTestStuckMaxPathM = 0.85f;
    std::wstring autoTestReportFile = L"GRFS_AutoTest_Report.json";
    std::wstring autoTestLiveStateFile = L"GRFS_AutoTest_LiveState.json";
    uint32_t autoTestTeam1Policy = 0;
    uint32_t autoTestTeam2Policy = 0;
    bool autoTestStopOnObjWin = false;
    bool autoTestSandbox = false;
    bool humanMatchRecord = true;
};

Config LoadConfig(const std::wstring& iniPath);

/// Returns directory containing the given module (with trailing backslash).
std::wstring GetModuleDirectory(HMODULE mod);

/// Resolves game root (if module is in plugins\, returns parent directory).
std::wstring ResolveGameRoot(HMODULE selfMod);

} // namespace Core
