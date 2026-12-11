#include "core/config.hpp"

#include <cwctype>

namespace Core {
namespace {

bool ReadIniBool(const wchar_t* section, const wchar_t* key, bool defVal, const wchar_t* path) {
    wchar_t buf[64]{};
    GetPrivateProfileStringW(section, key, defVal ? L"true" : L"false", buf, 64, path);
    for (wchar_t& c : buf) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    if (std::wcscmp(buf, L"1") == 0 || std::wcscmp(buf, L"true") == 0 || std::wcscmp(buf, L"yes") == 0) {
        return true;
    }
    if (std::wcscmp(buf, L"0") == 0 || std::wcscmp(buf, L"false") == 0 || std::wcscmp(buf, L"no") == 0) {
        return false;
    }
    return defVal;
}

uint32_t ReadIniU32(const wchar_t* section, const wchar_t* key, uint32_t defVal, const wchar_t* path) {
    wchar_t buf[64]{};
    GetPrivateProfileStringW(section, key, L"", buf, 64, path);
    if (buf[0] == L'\0') {
        return defVal;
    }
    wchar_t* endPtr = nullptr;
    unsigned long v = std::wcstoul(buf, &endPtr, 0);
    if (endPtr == buf) {
        return defVal;
    }
    return static_cast<uint32_t>(v);
}

float ReadIniFloat(const wchar_t* section, const wchar_t* key, float defVal, float minVal, float maxVal, const wchar_t* path) {
    wchar_t buf[64]{};
    GetPrivateProfileStringW(section, key, L"", buf, 64, path);
    if (buf[0] == L'\0') {
        return defVal;
    }
    wchar_t* endPtr = nullptr;
    float v = std::wcstof(buf, &endPtr);
    if (endPtr == buf) {
        return defVal;
    }
    if (v < minVal) v = minVal;
    if (v > maxVal) v = maxVal;
    return v;
}

bool TryGetEnvW(const wchar_t* name, std::wstring& outVal) {
    wchar_t buf[512]{};
    DWORD n = GetEnvironmentVariableW(name, buf, 512);
    if (n == 0 || n >= 512) {
        return false;
    }
    outVal.assign(buf, n);
    return true;
}

bool ReadEnvBool(const wchar_t* name, bool curVal) {
    std::wstring s;
    if (!TryGetEnvW(name, s)) return curVal;
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    if (s == L"1" || s == L"true" || s == L"yes") return true;
    if (s == L"0" || s == L"false" || s == L"no") return false;
    return curVal;
}

uint32_t ReadEnvU32(const wchar_t* name, uint32_t curVal, uint32_t minVal, uint32_t maxVal) {
    std::wstring s;
    if (!TryGetEnvW(name, s) || s.empty()) return curVal;
    wchar_t* endPtr = nullptr;
    unsigned long v = std::wcstoul(s.c_str(), &endPtr, 0);
    if (endPtr == s.c_str()) return curVal;
    uint32_t u = static_cast<uint32_t>(v);
    if (u < minVal) u = minVal;
    if (u > maxVal) u = maxVal;
    return u;
}

} // namespace

std::wstring GetModuleDirectory(HMODULE mod) {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return L".\\";
    }
    std::wstring s(buf, len);
    size_t pos = s.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return L".\\";
    }
    return s.substr(0, pos + 1);
}

std::wstring ResolveGameRoot(HMODULE selfMod) {
    std::wstring dir = GetModuleDirectory(selfMod);
    std::wstring trimmed = dir;
    while (!trimmed.empty() && (trimmed.back() == L'\\' || trimmed.back() == L'/')) {
        trimmed.pop_back();
    }
    size_t pos = trimmed.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        std::wstring tail = trimmed.substr(pos + 1);
        for (wchar_t& c : tail) {
            c = static_cast<wchar_t>(std::towlower(c));
        }
        if (tail == L"plugins") {
            return trimmed.substr(0, pos + 1);
        }
    }
    return dir;
}

Config LoadConfig(const std::wstring& iniPath) {
    Config cfg{};
    const wchar_t* p = iniPath.c_str();
    cfg.enabled = ReadIniBool(L"General", L"Enabled", true, p);
    cfg.disablePunkBuster = ReadIniBool(L"General", L"DisablePunkBuster", true, p);

    wchar_t logBuf[MAX_PATH]{};
    GetPrivateProfileStringW(L"General", L"LogFile", L"GRFS_PvpBots.log", logBuf, MAX_PATH, p);
    if (logBuf[0] != L'\0') {
        cfg.logFile = logBuf;
    }

    cfg.spawnHookKey = static_cast<int>(ReadIniU32(L"Probe", L"SpawnHookKey", VK_F8, p));
    cfg.snapshotKey = static_cast<int>(ReadIniU32(L"Probe", L"SnapshotKey", VK_F9, p));
    cfg.liveMonitorKey = static_cast<int>(ReadIniU32(L"Probe", L"LiveMonitorKey", VK_F10, p));
    cfg.deepDumpKey = static_cast<int>(ReadIniU32(L"Probe", L"DeepDumpKey", VK_F11, p));
    uint32_t recMarkKey = ReadIniU32(L"Probe", L"CoverRecMarkKey", VK_F1, p);
    if (recMarkKey == 0 || recMarkKey == VK_F5) {
        recMarkKey = VK_F1;
    }
    cfg.coverRecMarkKey = static_cast<int>(recMarkKey);
    uint32_t recKey = ReadIniU32(L"Probe", L"CoverRecKey", VK_F2, p);
    if (recKey == 0 || recKey == VK_F5) {
        recKey = VK_F2;
    }
    cfg.coverRecToggleKey = static_cast<int>(recKey);
    cfg.coverRecAutoStart = ReadIniBool(L"Probe", L"CoverRecAutoStart", false, p);
    cfg.debugHotkeysEnabled = ReadIniBool(L"Hotkeys", L"DebugHotkeysEnabled",
                                          ReadIniBool(L"Probe", L"DebugHotkeysEnabled", false, p), p);
    cfg.monitorIntervalMs = ReadIniU32(L"Probe", L"MonitorIntervalMs", 250, p);
    if (cfg.monitorIntervalMs < 50) cfg.monitorIntervalMs = 50;
    if (cfg.monitorIntervalMs > 5000) cfg.monitorIntervalMs = 5000;

    cfg.deepDumpBytes = ReadIniU32(L"Probe", L"DeepDumpBytes", 512, p);
    if (cfg.deepDumpBytes < 64) cfg.deepDumpBytes = 64;
    if (cfg.deepDumpBytes > 4096) cfg.deepDumpBytes = 4096;

    cfg.spawnBodyKey = static_cast<int>(ReadIniU32(L"Experiment", L"SpawnBodyKey", VK_F6, p));
    cfg.joinFakePeerKey = static_cast<int>(ReadIniU32(L"Experiment", L"JoinFakePeerKey", VK_F7, p));
    uint32_t fillKey = ReadIniU32(L"Experiment", L"Fill6v6Key", VK_F12, p);
    if (fillKey == 0 || fillKey == VK_F5) {
        fillKey = VK_F12;
    }
    cfg.fill6v6Key = static_cast<int>(fillKey);
    cfg.testBankIdx = ReadIniU32(L"Experiment", L"TestBankIdx", 0x37, p);
    cfg.testElemIdx = ReadIniU32(L"Experiment", L"TestElemIdx", 0x64, p);
    cfg.testOwnerPeerId = ReadIniU32(L"Experiment", L"TestOwnerPeerId", 0xFF, p);

    cfg.spawnForwardMeters = ReadIniFloat(L"Experiment", L"SpawnForwardMeters", 4.0f, 0.5f, 50.0f, p);

    cfg.matchEnemyBots = ReadIniU32(L"Match", L"EnemyBots", 6, p);
    if (cfg.matchEnemyBots > 12) cfg.matchEnemyBots = 12;
    cfg.matchAllyBots = ReadIniU32(L"Match", L"AllyBots", 5, p);
    if (cfg.matchAllyBots > 11) cfg.matchAllyBots = 11;
    cfg.useMapSpawnPoints = ReadIniBool(L"Match", L"UseMapSpawnPoints", true, p);
    cfg.alwaysEnableSecondarySpawns = ReadIniBool(L"Match", L"AlwaysEnableSecondarySpawns", false, p);
    cfg.botAutoRespawn = ReadIniBool(L"Match", L"AutoRespawn", true, p);
    cfg.botAutoRespawnDelaySec = ReadIniFloat(L"Match", L"AutoRespawnDelaySec", 6.0f, 1.5f, 30.0f, p);
    cfg.disableWeaponDrops = ReadIniBool(L"Match", L"DisableWeaponDrops", false, p);

    uint32_t toggleKey = ReadIniU32(L"BotAI", L"ToggleKey", VK_F4, p);
    if (toggleKey == 0 || toggleKey == VK_F5) {
        // F5 is reserved by FutureSoldierFix Overlay
        toggleKey = VK_F4;
    }
    cfg.botAiToggleKey = static_cast<int>(toggleKey);
    uint32_t coverTestKey = ReadIniU32(L"BotAI", L"CoverTestToggleKey", VK_F3, p);
    if (coverTestKey == 0 || coverTestKey == VK_F5) {
        coverTestKey = VK_F3;
    }
    cfg.coverTestToggleKey = static_cast<int>(coverTestKey);
    cfg.botAiAutoStart = ReadIniBool(L"BotAI", L"AutoStart", true, p);
    cfg.botCoverTestMode = ReadIniBool(L"BotAI", L"CoverTestMode", false, p);
    cfg.botAllowFire = ReadIniBool(L"BotAI", L"AllowFire", true, p);
    cfg.botAllowMove = ReadIniBool(L"BotAI", L"AllowMove", true, p);
    cfg.botAllowSprint = ReadIniBool(L"BotAI", L"AllowSprint", true, p);
    cfg.botDiverseWeapons = ReadIniBool(L"BotAI", L"DiverseWeapons", true, p);
    cfg.botEngageRangeMeters = ReadIniFloat(L"BotAI", L"EngageRangeMeters", 300.0f, 5.0f, 500.0f, p);
    cfg.botBurstSec = ReadIniFloat(L"BotAI", L"BurstSec", 0.55f, 0.05f, 3.0f, p);
    cfg.botBurstPauseSec = ReadIniFloat(L"BotAI", L"BurstPauseSec", 0.42f, 0.10f, 5.0f, p);
    cfg.botReloadSec = ReadIniFloat(L"BotAI", L"ReloadSec", 2.20f, 0.5f, 6.0f, p);
    cfg.botAimSpreadDeg = ReadIniFloat(L"BotAI", L"AimSpreadDeg", 1.35f, 0.0f, 15.0f, p);
    cfg.botUseLosRaycast = ReadIniBool(L"BotAI", L"UseLosRaycast", true, p);
    cfg.botVisionFovDeg = ReadIniFloat(L"BotAI", L"VisionFovDeg", 155.0f, 40.0f, 360.0f, p);
    cfg.botReactionSec = ReadIniFloat(L"BotAI", L"ReactionSec", 0.15f, 0.02f, 2.0f, p);
    cfg.botAimTurnRateDegSec = ReadIniFloat(L"BotAI", L"AimTurnRateDegSec", 320.0f, 30.0f, 720.0f, p);
    cfg.botCloseSenseMeters = ReadIniFloat(L"BotAI", L"CloseSenseMeters", 7.0f, 1.0f, 20.0f, p);
    cfg.botHearGunshotMeters = ReadIniFloat(L"BotAI", L"HearGunshotMeters", 65.0f, 0.0f, 120.0f, p);
    cfg.botHearSprintMeters = ReadIniFloat(L"BotAI", L"HearSprintMeters", 18.0f, 0.0f, 50.0f, p);
    cfg.botHearExploMeters = ReadIniFloat(L"BotAI", L"HearExploMeters", 75.0f, 0.0f, 120.0f, p);
    cfg.botAllyShoutMeters = ReadIniFloat(L"BotAI", L"AllyShoutMeters", 35.0f, 0.0f, 80.0f, p);
    cfg.botCoverSuppressSec = ReadIniFloat(L"BotAI", L"CoverSuppressSec", 4.0f, 0.0f, 12.0f, p);
    cfg.botAllowGrenades = ReadIniBool(L"BotAI", L"AllowGrenades", true, p);
    cfg.botGrenadeFlushSec = ReadIniFloat(L"BotAI", L"GrenadeFlushSec", 4.5f, 2.0f, 30.0f, p);
    cfg.botGrenadeCooldownSec = ReadIniFloat(L"BotAI", L"GrenadeCooldownSec", 16.0f, 5.0f, 90.0f, p);
    cfg.botAllowWeaponSwap = ReadIniBool(L"BotAI", L"AllowWeaponSwap", true, p);
    cfg.botUseNavMesh = ReadIniBool(L"BotAI", L"UseNavMesh", true, p);
    cfg.botUseCover = ReadIniBool(L"BotAI", L"UseCover", true, p);
    cfg.botAllowPatrol = ReadIniBool(L"BotAI", L"AllowPatrol", true, p);
    cfg.botAiPolicy = ReadIniU32(L"BotAI", L"AiPolicy", 11, p);
    if (cfg.botAiPolicy > 11) cfg.botAiPolicy = 11;
    uint32_t uiMenu = ReadIniU32(L"BotAI", L"MenuToggleKey", VK_F8, p);
    if (uiMenu == 0u || uiMenu == VK_F5) {
        uiMenu = VK_F8;
    }
    cfg.uiMenuKey = static_cast<int>(uiMenu);
    cfg.uiOverlayEnabled = ReadIniBool(L"BotAI", L"OverlayEnabled", true, p);
    cfg.autoLowerLobbyMinPlayers = ReadIniBool(L"BotAI", L"AutoLowerLobbyMinPlayers", false, p);
    cfg.allowLobbyBotsInMultiplayer = ReadIniBool(L"BotAI", L"AllowLobbyBotsInMultiplayer", true, p);
    cfg.pinMatchHostToLobbyHost = ReadIniBool(L"BotAI", L"PinMatchHostToLobbyHost", true, p);

    wchar_t langBuf[32]{};
    GetPrivateProfileStringW(L"BotAI", L"UiLanguage", L"", langBuf, 32, p);
    if (langBuf[0] == L'\0') {
        GetPrivateProfileStringW(L"UI", L"Language", L"en", langBuf, 32, p);
    }
    for (wchar_t& c : langBuf) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    if (std::wcscmp(langBuf, L"zh") == 0 || std::wcscmp(langBuf, L"cn") == 0 ||
        std::wcscmp(langBuf, L"chinese") == 0 || std::wcscmp(langBuf, L"zh-cn") == 0 ||
        std::wcscmp(langBuf, L"1") == 0) {
        cfg.uiLanguage = 1;
    } else {
        cfg.uiLanguage = 0;
    }

    // [AutoTest] (always defaults to OFF so player testing is completely unaffected)
    cfg.autoTestEnabled = ReadIniBool(L"AutoTest", L"Enabled", false, p);
    cfg.autoTestNullRender = ReadIniBool(L"AutoTest", L"NullRender", false, p);
    cfg.autoTestAutoDeploy = ReadIniBool(L"AutoTest", L"AutoDeploy", true, p);
    cfg.autoTestExitOnFinish = ReadIniBool(L"AutoTest", L"ExitOnFinish", false, p);
    cfg.autoTestEnemyBots = ReadIniU32(L"AutoTest", L"EnemyBots", 6, p);
    if (cfg.autoTestEnemyBots > 12) cfg.autoTestEnemyBots = 12;
    cfg.autoTestAllyBots = ReadIniU32(L"AutoTest", L"AllyBots", 5, p);
    if (cfg.autoTestAllyBots > 11) cfg.autoTestAllyBots = 11;
    cfg.autoTestDurationSec = ReadIniU32(L"AutoTest", L"DurationSec", 90, p);
    if (cfg.autoTestDurationSec < 10) cfg.autoTestDurationSec = 10;
    if (cfg.autoTestDurationSec > 3600) cfg.autoTestDurationSec = 3600;
    cfg.autoTestStartupTimeoutSec = ReadIniU32(L"AutoTest", L"StartupTimeoutSec", 180, p);
    if (cfg.autoTestStartupTimeoutSec < 15) cfg.autoTestStartupTimeoutSec = 15;
    if (cfg.autoTestStartupTimeoutSec > 1800) cfg.autoTestStartupTimeoutSec = 1800;
    cfg.autoTestWatchdogStallMs = ReadIniU32(L"AutoTest", L"WatchdogStallMs", 8000, p);
    if (cfg.autoTestWatchdogStallMs < 2000) cfg.autoTestWatchdogStallMs = 2000;
    if (cfg.autoTestWatchdogStallMs > 60000) cfg.autoTestWatchdogStallMs = 60000;

    cfg.autoTestSpinWindowSec = ReadIniFloat(L"AutoTest", L"SpinWindowSec", 5.0f, 2.0f, 15.0f, p);
    cfg.autoTestSpinMinPathM = ReadIniFloat(L"AutoTest", L"SpinMinPathM", 5.0f, 1.0f, 50.0f, p);
    cfg.autoTestSpinMaxNetM = ReadIniFloat(L"AutoTest", L"SpinMaxNetM", 1.6f, 0.2f, 10.0f, p);
    cfg.autoTestSpinMaxEff = ReadIniFloat(L"AutoTest", L"SpinMaxEff", 0.22f, 0.05f, 0.8f, p);
    cfg.autoTestSpinMaxRadiusM = ReadIniFloat(L"AutoTest", L"SpinMaxRadiusM", 2.5f, 0.5f, 15.0f, p);
    cfg.autoTestStuckMinMoveSec = ReadIniFloat(L"AutoTest", L"StuckMinMoveSec", 4.5f, 1.5f, 20.0f, p);
    cfg.autoTestStuckMaxPathM = ReadIniFloat(L"AutoTest", L"StuckMaxPathM", 0.85f, 0.05f, 5.0f, p);

    wchar_t repBuf[MAX_PATH]{};
    GetPrivateProfileStringW(L"AutoTest", L"ReportFile", L"GRFS_AutoTest_Report.json", repBuf, MAX_PATH, p);
    if (repBuf[0] != L'\0') cfg.autoTestReportFile = repBuf;

    wchar_t liveBuf[MAX_PATH]{};
    GetPrivateProfileStringW(L"AutoTest", L"LiveStateFile", L"GRFS_AutoTest_LiveState.json", liveBuf, MAX_PATH, p);
    if (liveBuf[0] != L'\0') cfg.autoTestLiveStateFile = liveBuf;

    // Environment-variable overrides (allows AI orchestrator to run blind tests without altering player INI)
    cfg.autoTestEnabled = ReadEnvBool(L"GRFS_AUTOTEST", cfg.autoTestEnabled);
    cfg.autoTestNullRender = ReadEnvBool(L"GRFS_AUTOTEST_NULLRENDER", cfg.autoTestNullRender);
    cfg.autoTestAutoDeploy = ReadEnvBool(L"GRFS_AUTOTEST_AUTODEPLOY", cfg.autoTestAutoDeploy);
    cfg.autoTestExitOnFinish = ReadEnvBool(L"GRFS_AUTOTEST_EXIT", cfg.autoTestExitOnFinish);
    cfg.autoTestEnemyBots = ReadEnvU32(L"GRFS_AUTOTEST_ENEMY_BOTS", cfg.autoTestEnemyBots, 0, 12);
    cfg.autoTestAllyBots = ReadEnvU32(L"GRFS_AUTOTEST_ALLY_BOTS", cfg.autoTestAllyBots, 0, 11);
    cfg.autoTestDurationSec = ReadEnvU32(L"GRFS_AUTOTEST_DURATION_SEC", cfg.autoTestDurationSec, 10, 3600);
    cfg.autoTestStartupTimeoutSec = ReadEnvU32(L"GRFS_AUTOTEST_STARTUP_TIMEOUT_SEC", cfg.autoTestStartupTimeoutSec, 15, 1800);
    std::wstring envStr;
    if (TryGetEnvW(L"GRFS_AUTOTEST_REPORT", envStr) && !envStr.empty()) {
        cfg.autoTestReportFile = envStr;
    }
    if (TryGetEnvW(L"GRFS_AUTOTEST_LIVESTATE", envStr) && !envStr.empty()) {
        cfg.autoTestLiveStateFile = envStr;
    }
    cfg.autoTestTeam1Policy = ReadEnvU32(L"GRFS_AUTOTEST_TEAM1_POLICY", cfg.botAiPolicy, 0, 11);
    cfg.autoTestTeam2Policy = ReadEnvU32(L"GRFS_AUTOTEST_TEAM2_POLICY", cfg.botAiPolicy, 0, 11);
    cfg.autoTestStopOnObjWin = ReadEnvBool(L"GRFS_AUTOTEST_STOP_ON_OBJ_WIN", cfg.autoTestStopOnObjWin);
    cfg.autoTestSandbox = ReadEnvBool(L"GRFS_AUTOTEST_SANDBOX", cfg.autoTestSandbox);
    cfg.humanMatchRecord = ReadIniBool(L"MatchRecorder", L"Enabled", true, p);

    return cfg;
}

} // namespace Core
