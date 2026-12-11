#include "autotest/self_test.hpp"

#include "core/logger.hpp"
#include "core/mem.hpp"
#include "game/managers.hpp"

#include <d3d11.h>
#include <dxgi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace AutoTest {
namespace {

constexpr size_t kMaxBots = 16;
constexpr size_t kMaxSamples = 24;
constexpr size_t kMaxAnomalies = 64;
constexpr ULONGLONG kSampleIntervalMs = 250ull;
constexpr ULONGLONG kAnomalyCooldownMs = 8000ull;

struct MotionSample {
    float     x = 0.0f;
    float     y = 0.0f;
    float     z = 0.0f;
    float     yawRad = 0.0f;
    ULONGLONG tMs = 0;
};

struct BotMotionTracker {
    bool      seen = false;
    uint8_t   team = 0;
    uint8_t   classId = 0;
    bool      everArmed = false;
    bool      kicked = false;
    bool      hasLastPos = false;
    float     lastPos[3]{};
    double    totalDistM = 0.0;
    uint32_t  shotsFired = 0;
    uint32_t  deaths = 0;
    uint32_t  respawns = 0;
    uint32_t  objInteractions = 0;
    uint32_t  spinCount = 0;
    uint32_t  stuckCount = 0;

    // Sliding window state (reset whenever bot stops moving or enters cover/interact/death)
    MotionSample ring[kMaxSamples]{};
    size_t    ringHead = 0;
    size_t    ringCount = 0;
    ULONGLONG moveWindowStartMs = 0;
    ULONGLONG lastSampleMs = 0;
    ULONGLONG lastAnomalyMs = 0;
    uint32_t  consecSpinHits = 0;
    bool      zeroInteractLogged = false;

    // Authoritative combat-posture & scoreboard A/B metrics
    uint8_t     policyId = 0;
    uint32_t    lastSbKills = 0;
    uint32_t    lastSbDeaths = 0;
    uint32_t    lastSbScore = 0;
    uint32_t    windowBaseSbKills = 0;
    uint32_t    windowBaseSbDeaths = 0;
    uint32_t    windowBaseSbScore = 0;
    bool        sbInitialized = false;
    FirePosture lastFirePosture = FirePosture::Unknown;
    ULONGLONG   lastFireMs = 0;
    float       lastFireDistM = 0.0f;
    bool        lastFireTargetLocal = false;
    ULONGLONG   lastThrowMs = 0;
    bool        lastAliveInCover = false;
    uint8_t     lastAliveTacState = 0;
    uint32_t    shotsCoverAds = 0;
    uint32_t    shotsCoverBlind = 0;
    uint32_t    shotsOpenStanding = 0;
    uint32_t    shotsOpenMoving = 0;
    uint32_t    throwsCount = 0;
    uint32_t    killsCoverAds = 0;
    uint32_t    killsCoverBlind = 0;
    uint32_t    killsOpenStanding = 0;
    uint32_t    killsOpenMoving = 0;
    uint32_t    killsThrowable = 0;
    uint32_t    killsOnLocalPlayer = 0;
    uint32_t    deathsInCover = 0;
    uint32_t    deathsInOpen = 0;
    double      coverCombatSec = 0.0;
    double      openCombatSec = 0.0;
    double      outOfCombatMoveSec = 0.0;
    double      outOfCombatCoverHoldSec = 0.0;
    uint32_t    aimlessPacingEvents = 0;
    ULONGLONG   lastPacingCheckMs = 0;
    // 5-Dimension Behavioral Self-Audit fields (windowed)
    double      offObjOutOfCombatSec = 0.0;
    double      offObjStraySec = 0.0;
    float       lastObjDistSample = -1.0f;
    ULONGLONG   lastObjProgressMs = 0ull;
    ULONGLONG   spawnAuditGraceUntilMs = 0ull;
    double      multiEnemySec = 0.0;
    double      multiEnemyBadPosSec = 0.0;
    double      betterTargetStreakSec = 0.0;
    double      ignoredBetterTargetSec = 0.0;
    uint32_t    ignoredBetterTargetEvents = 0u;
    ULONGLONG   lastIgnoredTargetEvMs = 0ull;
    double      safeRotateSec = 0.0;
    double      safeRotateSprintSec = 0.0;
    // Dims 6-8: Fire-Stall / Weapon Closed-Loop / Visual Aim-Bullet Alignment (windowed)
    double      visibleNoFireStreakSec = 0.0;
    double      fireStallSec = 0.0;
    uint32_t    fireStallEvents = 0u;
    ULONGLONG   lastFireStallEvMs = 0ull;
    uint32_t    fireStallReasonCounts[8]{};
    uint32_t    emptyDeadEndEvents = 0u;
    ULONGLONG   lastEmptyDeadEndMs = 0ull;
    uint32_t    aimAuditShots = 0u;
    uint32_t    aimMismatchEvents = 0u;
    double      maxAimYawErrDeg = 0.0;
    double      maxAimPitchErrDeg = 0.0;
    double      totalAliveSec = 0.0;
    double      totalCoverSec = 0.0;
    double      sumKillDistM = 0.0;
    uint32_t    killDistSamples = 0;

    // Class / variant / spatial replay tracking
    uint32_t    livesSpawned = 0;
    uint32_t    variantLives = 0;
    uint32_t    throwsVariant = 0;
    uint32_t    throwsNormal = 0;
    uint32_t    classKills[3]{};
    uint32_t    classDeaths[3]{};
    uint32_t    classShots[3]{};
    bool        curIsVariant = false;
    uint8_t     curThrowLeft = 1;
    uint32_t    curCoverId = 0xFFFFFFFFu;
    uint8_t     curCoverIsHigh = 0;
    float       curHp = 100.0f;
    float       curPos[3]{};
    bool        hasCurPos = false;
    ULONGLONG   lifeStartMs = 0;
    ULONGLONG   lastSpatialSampleMs = 0;
};

struct CoverCatalogEntry {
    uint32_t id = 0;
    float    pos[3]{};
    float    outNormal[2]{};
    uint8_t  isHigh = 0;
    uint32_t usedTicks = 0;
    uint32_t killsFrom = 0;
    uint32_t deathsNear = 0;
};

struct TrajSample {
    float     tMatchSec = 0.0f;
    uint8_t   slot = 0;
    uint8_t   team = 0;
    uint8_t   policy = 0;
    uint8_t   cls = 0;
    bool      isVariant = false;
    uint8_t   throwLeft = 0;
    uint8_t   tacState = 0;
    bool      inCover = false;
    uint32_t  coverId = 0xFFFFFFFFu;
    float     hp = 0.0f;
    float     pos[3]{};
};

struct ReplayKillEvent {
    float     tMatchSec = 0.0f;
    uint8_t   killerSlot = 0;
    uint8_t   killerTeam = 0;
    uint8_t   killerPolicy = 0;
    uint8_t   killerCls = 0;
    bool      killerVar = false;
    float     killerPos[3]{};
    uint8_t   killerPosture = 0;
    uint32_t  killerCoverId = 0xFFFFFFFFu;
    uint8_t   victimSlot = 0;
    uint8_t   victimTeam = 0;
    uint8_t   victimPolicy = 0;
    uint8_t   victimCls = 0;
    float     victimPos[3]{};
    bool      victimInCover = false;
    uint32_t  victimCoverId = 0xFFFFFFFFu;
    uint8_t   victimCoverIsHigh = 0u;
    float     attackAngleDeg = 0.0f;
    uint8_t   victimTac = 0;
    float     victimTimeAliveSec = 0.0f;
    float     victimNearestCoverM = 999.0f;
    float     distM = 0.0f;
    float     dz = 0.0f;
    float     distToObjM = 999.0f;
};

struct ReplayDamageEvent {
    float     tMatchSec = 0.0f;
    uint8_t   slot = 0;
    uint8_t   team = 0;
    uint8_t   policy = 0;
    float     dmg = 0.0f;
    float     hpAfter = 0.0f;
    bool      inCover = false;
    uint32_t  coverId = 0xFFFFFFFFu;
    uint8_t   tacState = 0;
    bool      retreated = false;
    float     pos[3]{};
};

struct ReplayObjEvent {
    float     tMatchSec = 0.0f;
    uint8_t   slot = 0;
    uint8_t   team = 0;
    uint8_t   policy = 0;
    char      kind[20]{};
    uint32_t  prog = 0;
    uint32_t  escortsNear = 0;
    float     pos[3]{};
};

struct ReplayThrowEvent {
    float     tMatchSec = 0.0f;
    uint8_t   slot = 0;
    uint8_t   team = 0;
    uint8_t   cls = 0;
    bool      isVariant = false;
    char      reason[20]{};
    float     fromPos[3]{};
    float     targetPos[3]{};
    float     distM = 0.0f;
};

constexpr size_t kMaxCoverCatalog = 512u;
constexpr size_t kMaxTrajSamples  = 4096u;
constexpr size_t kMaxKillEvents   = 256u;
constexpr size_t kMaxThrowEvents  = 256u;
constexpr size_t kMaxDamageEvents = 512u;
constexpr size_t kMaxObjEvents    = 128u;

struct AnomalyEvent {
    char      kind[24]{}; // "SPIN_LOOP", "STUCK_MOVE", "STUCK_MOVE_1S", "ZERO_INTERACTION"
    uint32_t  botSlot = 0;
    uint8_t   team = 0;
    uint8_t   gait = 0;
    uint8_t   tacState = 0;
    float     elapsedMatchSec = 0.0f;
    float     pos[3]{};
    float     goal[3]{};
    bool      hasGoal = false;
    float     pathLenM = 0.0f;
    float     netDispM = 0.0f;
    float     efficiency = 0.0f;
    float     radiusM = 0.0f;
    float     cumYawDeg = 0.0f;
};

std::atomic<bool>      g_enabled{ false };
std::atomic<bool>      g_nullRenderReq{ false };
std::atomic<bool>      g_nullRenderAttached{ false };
std::atomic<bool>      g_shuttingDown{ false };
std::atomic<bool>      g_finished{ false };
std::atomic<bool>      g_exitRequested{ false };
std::atomic<DWORD>     g_exitCode{ 0 };
std::atomic<bool>      g_finalWritten{ false };

Core::Config           g_cfg{};
std::wstring           g_reportPath;
std::wstring           g_liveStatePath;
std::wstring           g_keyCmdPath;
std::wstring           g_shotCmdPath;
std::wstring           g_liveCmdPath;
uintptr_t              g_exeBase = 0;

ULONGLONG              g_initMs = 0;
std::atomic<ULONGLONG> g_matchStartMs{ 0 };
std::atomic<ULONGLONG> g_windowStartMs{ 0 };
std::atomic<ULONGLONG> g_lastMainTickMs{ 0 };
std::atomic<bool>      g_sandboxMode{ false };
std::atomic<bool>      g_keepMatchAlive{ false };
std::atomic<uint32_t>  g_livePolicyT1{ 11u };
std::atomic<uint32_t>  g_livePolicyT2{ 11u };
std::atomic<bool>      g_brainReloadReq{ false };
std::atomic<uint32_t>  g_brainReloadCount{ 0u };
std::atomic<bool>      g_brainExternalDll{ false };
uint32_t               g_lastLiveCmdSeq = 0;
std::atomic<uintptr_t> g_aiBase{ 0 };
std::atomic<uint32_t>  g_rulesMgr{ 0 };
std::atomic<uint32_t>  g_matchState{ 0 };
std::atomic<uint32_t>  g_menuScreen{ 0xFFFFFFFFu };
std::atomic<uint32_t>  g_menuReason{ 0u };
std::atomic<uint32_t>  g_botCount{ 0 };
std::atomic<HWND>      g_hwnd{ nullptr };
std::atomic<bool>      g_minimizedOnce{ false };
std::atomic<bool>      g_inHostedLobby{ false };
std::atomic<bool>      g_everEnteredLobby{ false };
std::atomic<int>       g_lobbyBotsCur{ 0 };
std::atomic<int>       g_lobbyBotsPeak{ 0 };

std::atomic<uint32_t>  g_aiReloadCount{ 0 };
std::atomic<uint32_t>  g_sehCount{ 0 };
std::atomic<bool>      g_crashDetected{ false };
std::atomic<uint32_t>  g_crashCode{ 0 };
std::atomic<uintptr_t> g_crashRva{ 0 };
char                   g_crashModule[64]{};

std::atomic<bool>      g_stallDetected{ false };
std::atomic<bool>      g_timeoutDetected{ false };
std::atomic<uint32_t>  g_objScenario{ 0u };
std::atomic<bool>      g_firstHackDone{ false };
std::atomic<uint32_t>  g_firstHackTeam{ 0u };
std::atomic<uintptr_t> g_firstHackObjEnt{ 0u };
std::atomic<ULONGLONG> g_firstHackMs{ 0ull };
std::atomic<uint32_t>  g_hackCompleteCount{ 0u };
std::atomic<bool>      g_scenario2Flipped{ false };
std::atomic<uint32_t>  g_objHacksT1{ 0u };
std::atomic<uint32_t>  g_objHacksT2{ 0u };
std::atomic<uint32_t>  g_objWinnerTeam{ 0u };
std::atomic<int32_t>   g_objWinnerPolicy{ -1 };
std::atomic<uint32_t>  g_verticalShots{ 0u };
std::atomic<uint32_t>  g_proneShots{ 0u };
std::atomic<uint32_t>  g_coverVsCoverKills{ 0u };
std::atomic<uint32_t>  g_flankedCoverKills{ 0u };
std::atomic<uint32_t>  g_damageEventsTotal{ 0u };
std::atomic<uint32_t>  g_damageTuckBacks{ 0u };
std::atomic<uint32_t>  g_killLineAvoids{ 0u };
std::atomic<uint32_t>  g_flankBounds{ 0u };
std::atomic<uint32_t>  g_escortIntercepts{ 0u };
std::atomic<uint32_t>  g_hackStarts{ 0u };
std::atomic<uint32_t>  g_hackCompletes{ 0u };
std::atomic<uint32_t>  g_hackAbortsDmg{ 0u };
std::atomic<uint32_t>  g_hackAbortsThreat{ 0u };
std::atomic<uint32_t>  g_escortSamplesSum{ 0u };
std::atomic<uint32_t>  g_escortSamplesCnt{ 0u };
std::atomic<uint32_t>  g_antiCampRedirects{ 0u };
std::atomic<uint32_t>  g_counterPushTargets{ 0u };
std::atomic<uint32_t>  g_rallyWaveSpawns{ 0u };
std::atomic<uint32_t>  g_v11OverwatchHolds{ 0u };
std::atomic<uint32_t>  g_v11AudioSearches{ 0u };
std::atomic<uint32_t>  g_v11CqbFlankSwitches{ 0u };
std::atomic<uint32_t>  g_v11MacroGoalsReached{ 0u };
std::atomic<uint32_t>  g_proactiveReloads{ 0u };
std::atomic<uint32_t>  g_swapPriToSec{ 0u };
std::atomic<uint32_t>  g_swapSecToPri{ 0u };

struct TeamSpawnMetrics {
    uint32_t primarySpawns = 0u;
    uint32_t secondarySpawns = 0u;
    uint32_t antiCampRedirects = 0u;
    uint32_t totalDeathsSpatial = 0u;
    uint32_t earlyDeaths12s = 0u;
    uint32_t nearOwnSpawnDeaths25m = 0u;
    uint32_t nearPrimaryBaseDeaths32m = 0u;
    uint32_t counterPushDeaths = 0u;
};
TeamSpawnMetrics       g_teamSpawnStats[3]{};
double                 g_teamSafeObjOppSec[3]{};
double                 g_teamSafeObjActiveSec[3]{};
double                 g_teamSafeObjNeglectedSec[3]{};
std::vector<std::array<float, 3>> g_teamDeathCoords[3]{};
constexpr size_t       kMaxDeathCoordsPerTeam = 512u;

double                 g_objWinSec = 0.0;
uintptr_t              g_completedObjEnt = 0u;
float                  g_lastObjPos[3]{};
bool                   g_hasLastObjPos = false;
char                   g_verdict[16]{ "RUNNING" };
char                   g_verdictReason[256]{ "In progress" };

std::mutex             g_dataMu;
BotMotionTracker       g_bots[kMaxBots]{};
std::vector<AnomalyEvent> g_anomalies;
std::vector<CoverCatalogEntry> g_coverCatalog;
std::vector<TrajSample> g_trajSamples;
std::vector<ReplayKillEvent> g_killEvents;
std::vector<ReplayThrowEvent> g_throwEvents;
std::vector<ReplayDamageEvent> g_damageEvents;
std::vector<ReplayObjEvent> g_objEvents;

HANDLE                 g_watchdogStopEvent = nullptr;
HANDLE                 g_watchdogThread = nullptr;
LPTOP_LEVEL_EXCEPTION_FILTER g_prevUef = nullptr;

// Null-render D3D11 hook state
using DrawIndexedFn          = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawFn                 = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexedInstancedFn = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using DrawInstancedFn        = void(__stdcall*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using PresentFn              = HRESULT(__stdcall*)(IDXGISwapChain*, UINT, UINT);

void**                 g_ctxVtable = nullptr;
void**                 g_scVtable = nullptr;
DrawIndexedFn          g_origDrawIndexed = nullptr;
DrawFn                 g_origDraw = nullptr;
DrawIndexedInstancedFn g_origDrawIndexedInstanced = nullptr;
DrawInstancedFn        g_origDrawInstanced = nullptr;
PresentFn              g_origPresent = nullptr;

// DirectInput8 in-process keyboard injector state (AutoTest-only)
using DiCreateFn        = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, void*);
using DiCreateDeviceFn  = HRESULT(__stdcall*)(void*, const GUID*, void**, void*);
using ComReleaseFn      = ULONG(__stdcall*)(void*);
using DiGetStateFn      = HRESULT(__stdcall*)(void*, DWORD, LPVOID);
using DiGetDataFn       = HRESULT(__stdcall*)(void*, DWORD, LPVOID, LPDWORD, DWORD);

struct DiDeviceObjectData16 {
    DWORD dwOfs;
    DWORD dwData;
    DWORD dwTimeStamp;
    DWORD dwSequence;
};

struct DiVtableHook {
    void**       vtable = nullptr;
    DiGetStateFn origState = nullptr;
    DiGetDataFn  origData = nullptr;
};

std::atomic<bool>      g_diAttached{ false };
DiVtableHook           g_diHooks[2]{};
std::atomic<void*>     g_kbDevs[4]{ nullptr, nullptr, nullptr, nullptr };
std::atomic<uint32_t>  g_injectDik{ 0 };
std::atomic<ULONGLONG> g_injectUntilMs{ 0 };
std::atomic<bool>      g_keyHeldActive{ false };
std::atomic<bool>      g_pendingDownEvent{ false };
std::atomic<bool>      g_pendingUpEvent{ false };
std::atomic<uint32_t>  g_diSequence{ 1000 };
std::atomic<uint32_t>  g_diStateCalls{ 0 };
std::atomic<uint32_t>  g_diDataCalls{ 0 };
uint32_t               g_lastKeyCmdSeq = 0;
uint32_t               g_lastPostedVk = 0;
uint32_t               g_lastPostedScan = 0;

// D3D11 backbuffer snapshot request state
std::mutex             g_shotMu;
std::wstring           g_shotOutPath;
std::atomic<bool>      g_shotPending{ false };
uint32_t               g_lastShotCmdSeq = 0;

// AutoTest-only Bink intro splash skipper (IAT hook on exeBase -> binkw32.dll!_BinkOpen@8)
using BinkOpenFn = void* (__stdcall*)(const char* name, uint32_t flags);
using BinkGotoFn = void (__stdcall*)(void* hbink, uint32_t frame, int32_t flags);
void**                 g_binkOpenIatSlot = nullptr;
BinkOpenFn             g_origBinkOpen = nullptr;
BinkGotoFn             g_binkGotoFn = nullptr;
std::atomic<bool>      g_skipIntroBik{ true };

// AutoTest-only Focus spoof IAT hooks (exeBase -> user32.dll!GetForegroundWindow / GetActiveWindow)
using GetHwndNoArgFn = HWND (WINAPI*)();
void**                 g_fgWndIatSlot = nullptr;
GetHwndNoArgFn         g_origGetForegroundWindow = nullptr;
void**                 g_actWndIatSlot = nullptr;
GetHwndNoArgFn         g_origGetActiveWindow = nullptr;
std::atomic<bool>      g_spoofFocus{ false };

bool WritePtrSlot(void** slot, void* newVal, void** outOld) noexcept;

bool EqualsIgnoreCaseAscii(const char* a, const char* b) noexcept {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool IsSplashIntroBik(const char* path) noexcept {
    if (!path) return false;
    const char* base = path;
    for (const char* p = path; *p; ++p) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    return EqualsIgnoreCaseAscii(base, "SPL_ESRB_UBI_CLANCY.bik") ||
           EqualsIgnoreCaseAscii(base, "SPL_RSE_Logo_fade.bik") ||
           EqualsIgnoreCaseAscii(base, "SPL_Intro_Trailer.bik");
}

void* __stdcall HookedAutoTestBinkOpen(const char* name, uint32_t flags) {
    BinkOpenFn orig = g_origBinkOpen;
    void* movie = orig ? orig(name, flags) : nullptr;
    if (movie && name && (flags & 0x00800000u) == 0u &&
        g_enabled.load(std::memory_order_acquire)) {
        uint32_t frames = 0u;
        Core::SafeRead(reinterpret_cast<uintptr_t>(movie) + 8u, frames);
        const bool isIntro = IsSplashIntroBik(name);
        const bool doSkip = isIntro && g_skipIntroBik.load(std::memory_order_acquire);
        Core::Logger::Log("AUTOTEST", "BinkOpen '%s' flags=0x%08X frames=%u skip=%d",
                          name, flags, frames, doSkip ? 1 : 0);
        Core::Logger::Flush();
        if (doSkip) {
            if (!g_binkGotoFn) {
                HMODULE hBink = GetModuleHandleW(L"binkw32.dll");
                if (hBink) {
                    g_binkGotoFn = reinterpret_cast<BinkGotoFn>(GetProcAddress(hBink, "_BinkGoto@12"));
                }
            }
            if (g_binkGotoFn && frames > 1u) {
                g_binkGotoFn(movie, frames, 0);
                Core::Logger::Log("AUTOTEST", "Skipped intro video '%s' (frames=%u)", name, frames);
                Core::Logger::Flush();
            }
        }
    }
    return movie;
}

HWND WINAPI HookedGetForegroundWindow() {
    GetHwndNoArgFn orig = g_origGetForegroundWindow;
    HWND res = orig ? orig() : nullptr;
    if (res == nullptr && g_enabled.load(std::memory_order_acquire) && g_spoofFocus.load(std::memory_order_acquire)) {
        HWND gameHwnd = g_hwnd.load(std::memory_order_acquire);
        if (gameHwnd && IsWindow(gameHwnd)) {
            return gameHwnd;
        }
    }
    return res;
}

HWND WINAPI HookedGetActiveWindow() {
    GetHwndNoArgFn orig = g_origGetActiveWindow;
    HWND res = orig ? orig() : nullptr;
    if (res == nullptr && g_enabled.load(std::memory_order_acquire) && g_spoofFocus.load(std::memory_order_acquire)) {
        HWND gameHwnd = g_hwnd.load(std::memory_order_acquire);
        if (gameHwnd && IsWindow(gameHwnd)) {
            return gameHwnd;
        }
    }
    return res;
}

void InstallFocusSpoofHooks(uintptr_t exeBase) noexcept {
    if (!exeBase || !g_spoofFocus.load(std::memory_order_acquire)) return;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBase);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(exeBase + static_cast<uintptr_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE) return;
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (dir.VirtualAddress == 0u || dir.Size == 0u) return;

        const auto* imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(exeBase + dir.VirtualAddress);
        for (; imp->Name != 0u; ++imp) {
            const char* modName = reinterpret_cast<const char*>(exeBase + imp->Name);
            if (!EqualsIgnoreCaseAscii(modName, "user32.dll")) continue;
            if (imp->OriginalFirstThunk == 0u || imp->FirstThunk == 0u) continue;

            const auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA32*>(exeBase + imp->OriginalFirstThunk);
            auto* firstThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(exeBase + imp->FirstThunk);
            for (size_t idx = 0; origThunk[idx].u1.AddressOfData != 0u; ++idx) {
                if ((origThunk[idx].u1.Ordinal & IMAGE_ORDINAL_FLAG32) != 0u) continue;
                const auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(exeBase + origThunk[idx].u1.AddressOfData);
                const char* fnName = reinterpret_cast<const char*>(ibn->Name);
                void** slot = reinterpret_cast<void**>(&firstThunk[idx].u1.Function);
                if (!g_fgWndIatSlot && std::strcmp(fnName, "GetForegroundWindow") == 0) {
                    void* prev = nullptr;
                    if (WritePtrSlot(slot, reinterpret_cast<void*>(&HookedGetForegroundWindow), &prev)) {
                        g_fgWndIatSlot = slot;
                        g_origGetForegroundWindow = reinterpret_cast<GetHwndNoArgFn>(prev);
                    }
                } else if (!g_actWndIatSlot && std::strcmp(fnName, "GetActiveWindow") == 0) {
                    void* prev = nullptr;
                    if (WritePtrSlot(slot, reinterpret_cast<void*>(&HookedGetActiveWindow), &prev)) {
                        g_actWndIatSlot = slot;
                        g_origGetActiveWindow = reinterpret_cast<GetHwndNoArgFn>(prev);
                    }
                }
            }
        }
        Core::Logger::Log("AUTOTEST", "Focus IAT hook installed (fgSlot=0x%08X, actSlot=0x%08X)",
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_fgWndIatSlot)),
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_actWndIatSlot)));
        Core::Logger::Flush();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Core::Logger::Log("AUTOTEST", "Warning: exception while scanning IAT for user32 focus functions.");
    }
}

void RemoveFocusSpoofHooks() noexcept {
    if (g_fgWndIatSlot && g_origGetForegroundWindow) {
        WritePtrSlot(g_fgWndIatSlot, reinterpret_cast<void*>(g_origGetForegroundWindow), nullptr);
    }
    if (g_actWndIatSlot && g_origGetActiveWindow) {
        WritePtrSlot(g_actWndIatSlot, reinterpret_cast<void*>(g_origGetActiveWindow), nullptr);
    }
    g_fgWndIatSlot = nullptr;
    g_origGetForegroundWindow = nullptr;
    g_actWndIatSlot = nullptr;
    g_origGetActiveWindow = nullptr;
}

void InstallBinkIntroSkipHook(uintptr_t exeBase) noexcept {
    if (!exeBase || g_binkOpenIatSlot) return;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBase);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(exeBase + static_cast<uintptr_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE) return;
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (dir.VirtualAddress == 0u || dir.Size == 0u) return;

        const auto* imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(exeBase + dir.VirtualAddress);
        for (; imp->Name != 0u; ++imp) {
            const char* modName = reinterpret_cast<const char*>(exeBase + imp->Name);
            if (!EqualsIgnoreCaseAscii(modName, "binkw32.dll")) continue;
            if (imp->OriginalFirstThunk == 0u || imp->FirstThunk == 0u) continue;

            const auto* origThunk = reinterpret_cast<const IMAGE_THUNK_DATA32*>(exeBase + imp->OriginalFirstThunk);
            auto* firstThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(exeBase + imp->FirstThunk);
            for (size_t idx = 0; origThunk[idx].u1.AddressOfData != 0u; ++idx) {
                if ((origThunk[idx].u1.Ordinal & IMAGE_ORDINAL_FLAG32) != 0u) continue;
                const auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(exeBase + origThunk[idx].u1.AddressOfData);
                const char* fnName = reinterpret_cast<const char*>(ibn->Name);
                if (std::strcmp(fnName, "_BinkOpen@8") == 0) {
                    void** slot = reinterpret_cast<void**>(&firstThunk[idx].u1.Function);
                    void* prev = nullptr;
                    if (WritePtrSlot(slot, reinterpret_cast<void*>(&HookedAutoTestBinkOpen), &prev)) {
                        g_binkOpenIatSlot = slot;
                        g_origBinkOpen = reinterpret_cast<BinkOpenFn>(prev);
                        HMODULE hBink = GetModuleHandleW(L"binkw32.dll");
                        if (hBink) {
                            g_binkGotoFn = reinterpret_cast<BinkGotoFn>(GetProcAddress(hBink, "_BinkGoto@12"));
                        }
                        Core::Logger::Log("AUTOTEST", "BinkOpen IAT hook installed (slot=0x%08X, orig=0x%08X)",
                                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(slot)),
                                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(prev)));
                        Core::Logger::Flush();
                    }
                    return;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Core::Logger::Log("AUTOTEST", "Warning: exception while scanning IAT for _BinkOpen@8.");
    }
}

void RemoveBinkIntroSkipHook() noexcept {
    if (g_binkOpenIatSlot && g_origBinkOpen) {
        WritePtrSlot(g_binkOpenIatSlot, reinterpret_cast<void*>(g_origBinkOpen), nullptr);
    }
    g_binkOpenIatSlot = nullptr;
    g_origBinkOpen = nullptr;
    g_binkGotoFn = nullptr;
}

void RegisterKeyboardDevice(void* dev) noexcept {
    if (!dev) return;
    for (size_t i = 0; i < 4; ++i) {
        void* cur = g_kbDevs[i].load(std::memory_order_relaxed);
        if (cur == dev) return;
        if (cur == nullptr) {
            void* expected = nullptr;
            if (g_kbDevs[i].compare_exchange_strong(expected, dev, std::memory_order_release)) {
                return;
            }
        }
    }
}

bool IsKnownKeyboardDevice(void* dev) noexcept {
    if (!dev) return false;
    for (size_t i = 0; i < 4; ++i) {
        if (g_kbDevs[i].load(std::memory_order_acquire) == dev) {
            return true;
        }
    }
    return false;
}

template <size_t Slot>
HRESULT __stdcall HookedDiGetDeviceState(void* dev, DWORD cbData, LPVOID lpvData) {
    DiGetStateFn orig = g_diHooks[Slot].origState;
    HRESULT hr = orig ? orig(dev, cbData, lpvData) : E_FAIL;
    if (cbData == 256u && lpvData) {
        RegisterKeyboardDevice(dev);
        g_diStateCalls.fetch_add(1u, std::memory_order_relaxed);
        if (g_enabled.load(std::memory_order_relaxed)) {
            const ULONGLONG nowMs = GetTickCount64();
            const ULONGLONG untilMs = g_injectUntilMs.load(std::memory_order_acquire);
            const uint32_t dik = g_injectDik.load(std::memory_order_acquire);
            if (dik > 0u && dik < 256u && nowMs < untilMs) {
                if (FAILED(hr)) {
                    std::memset(lpvData, 0, 256u);
                    hr = S_OK;
                }
                static_cast<uint8_t*>(lpvData)[dik] |= 0x80u;
            }
        }
    }
    return hr;
}

template <size_t Slot>
HRESULT __stdcall HookedDiGetDeviceData(void* dev, DWORD cbObjectData, LPVOID rgdod, LPDWORD pdwInOut, DWORD dwFlags) {
    const DWORD cap = pdwInOut ? *pdwInOut : 0u;
    DiGetDataFn orig = g_diHooks[Slot].origData;
    HRESULT hr = orig ? orig(dev, cbObjectData, rgdod, pdwInOut, dwFlags) : E_FAIL;
    if (!g_enabled.load(std::memory_order_relaxed) || dwFlags != 0u || !pdwInOut || !rgdod || cbObjectData < 16u) {
        return hr;
    }
    if (!IsKnownKeyboardDevice(dev)) {
        return hr;
    }
    g_diDataCalls.fetch_add(1u, std::memory_order_relaxed);

    bool emitDown = false;
    bool emitUp = false;
    if (g_pendingDownEvent.exchange(false, std::memory_order_acq_rel)) {
        emitDown = true;
    } else if (g_pendingUpEvent.exchange(false, std::memory_order_acq_rel)) {
        emitUp = true;
    }
    if (!emitDown && !emitUp) {
        return hr;
    }

    const uint32_t dik = g_injectDik.load(std::memory_order_acquire);
    if (dik == 0u || dik >= 256u) {
        return hr;
    }

    if (FAILED(hr)) {
        *pdwInOut = 0u;
        hr = S_OK;
    }
    if (cap > 0u && *pdwInOut < cap) {
        // Note: on input *pdwInOut holds buffer capacity; on output orig sets count <= cap.
        // Safely append only if there is room assuming at least 1 slot was available (cap >= 1 when non-zero).
        const DWORD outIdx = *pdwInOut;
        uint8_t* dst = static_cast<uint8_t*>(rgdod) + static_cast<size_t>(outIdx) * cbObjectData;
        std::memset(dst, 0, cbObjectData);
        auto* ev = reinterpret_cast<DiDeviceObjectData16*>(dst);
        ev->dwOfs = dik;
        ev->dwData = emitDown ? 0x80u : 0x00u;
        ev->dwTimeStamp = GetTickCount();
        ev->dwSequence = g_diSequence.fetch_add(1u, std::memory_order_relaxed);
        *pdwInOut = outIdx + 1u;
    }
    return hr;
}

void PollKeyCommandFile(ULONGLONG nowMs) noexcept {
    if (g_keyHeldActive.load(std::memory_order_relaxed) &&
        nowMs >= g_injectUntilMs.load(std::memory_order_acquire)) {
        g_keyHeldActive.store(false, std::memory_order_release);
        g_pendingUpEvent.store(true, std::memory_order_release);
        const HWND hwnd = g_hwnd.load(std::memory_order_relaxed);
        if (hwnd && g_lastPostedVk != 0u) {
            const LPARAM lUp = static_cast<LPARAM>(1u | (g_lastPostedScan << 16) | (1u << 30) | (1u << 31));
            PostMessageW(hwnd, WM_KEYUP, static_cast<WPARAM>(g_lastPostedVk), lUp);
            g_lastPostedVk = 0u;
        }
    }
    if (g_keyCmdPath.empty()) return;

    HANDLE h = CreateFileW(g_keyCmdPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    char buf[128]{};
    DWORD nRead = 0;
    const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1u, &nRead, nullptr);
    CloseHandle(h);
    if (!ok || nRead == 0) return;
    buf[nRead] = '\0';

    unsigned long seq = 0;
    unsigned long dik = 0;
    unsigned long holdMs = 140;
    char* p1 = buf;
    char* end1 = nullptr;
    seq = std::strtoul(p1, &end1, 0);
    if (end1 == p1 || seq == 0 || seq <= g_lastKeyCmdSeq) return;
    while (*end1 == ',' || *end1 == ' ' || *end1 == '\t') ++end1;
    char* end2 = nullptr;
    dik = std::strtoul(end1, &end2, 0);
    if (end2 == end1 || dik == 0 || dik >= 256u) return;
    while (*end2 == ',' || *end2 == ' ' || *end2 == '\t') ++end2;
    if (*end2 != '\0') {
        char* end3 = nullptr;
        unsigned long hVal = std::strtoul(end2, &end3, 0);
        if (end3 != end2 && hVal >= 40u && hVal <= 2000u) {
            holdMs = hVal;
        }
    }

    g_lastKeyCmdSeq = static_cast<uint32_t>(seq);
    g_injectDik.store(static_cast<uint32_t>(dik), std::memory_order_release);
    g_injectUntilMs.store(nowMs + static_cast<ULONGLONG>(holdMs), std::memory_order_release);
    g_keyHeldActive.store(true, std::memory_order_release);
    g_pendingUpEvent.store(false, std::memory_order_release);
    g_pendingDownEvent.store(true, std::memory_order_release);

    const HWND hwnd = g_hwnd.load(std::memory_order_relaxed);
    if (hwnd) {
        const UINT vk = MapVirtualKeyW(static_cast<UINT>(dik & 0x7Fu), MAPVK_VSC_TO_VK);
        if (vk != 0u) {
            g_lastPostedVk = vk;
            g_lastPostedScan = static_cast<uint32_t>(dik & 0x7Fu);
            const LPARAM lDown = static_cast<LPARAM>(1u | (g_lastPostedScan << 16));
            PostMessageW(hwnd, WM_KEYDOWN, static_cast<WPARAM>(vk), lDown);
        }
    }

    Core::Logger::Log("AUTOTEST", "KeyCmd seq=%lu dik=0x%02lX hold=%lums", seq, dik, holdMs);
    Core::Logger::Flush();
}

void ResetBotWindow(BotMotionTracker& b) noexcept;

void ResetRollingWindowMetrics(ULONGLONG nowMs) noexcept {
    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        for (size_t i = 0; i < kMaxBots; ++i) {
            BotMotionTracker& b = g_bots[i];
            b.shotsFired = 0;
            b.deaths = 0;
            b.respawns = 0;
            b.objInteractions = 0;
            b.spinCount = 0;
            b.stuckCount = 0;
            b.consecSpinHits = 0;
            b.windowBaseSbKills = b.lastSbKills;
            b.windowBaseSbDeaths = b.lastSbDeaths;
            b.windowBaseSbScore = b.lastSbScore;
            b.shotsCoverAds = 0;
            b.shotsCoverBlind = 0;
            b.shotsOpenStanding = 0;
            b.shotsOpenMoving = 0;
            b.throwsCount = 0;
            b.killsCoverAds = 0;
            b.killsCoverBlind = 0;
            b.killsOpenStanding = 0;
            b.killsOpenMoving = 0;
            b.killsThrowable = 0;
            b.killsOnLocalPlayer = 0;
            b.deathsInCover = 0;
            b.deathsInOpen = 0;
            b.coverCombatSec = 0.0;
            b.openCombatSec = 0.0;
            b.outOfCombatMoveSec = 0.0;
            b.outOfCombatCoverHoldSec = 0.0;
            b.aimlessPacingEvents = 0;
            b.lastPacingCheckMs = 0;
            b.offObjOutOfCombatSec = 0.0;
            b.offObjStraySec = 0.0;
            b.lastObjDistSample = -1.0f;
            b.lastObjProgressMs = 0ull;
            b.spawnAuditGraceUntilMs = nowMs + 8000ull;
            b.multiEnemySec = 0.0;
            b.multiEnemyBadPosSec = 0.0;
            b.betterTargetStreakSec = 0.0;
            b.ignoredBetterTargetSec = 0.0;
            b.ignoredBetterTargetEvents = 0u;
            b.lastIgnoredTargetEvMs = 0ull;
            b.safeRotateSec = 0.0;
            b.safeRotateSprintSec = 0.0;
            b.visibleNoFireStreakSec = 0.0;
            b.fireStallSec = 0.0;
            b.fireStallEvents = 0u;
            b.lastFireStallEvMs = 0ull;
            std::memset(b.fireStallReasonCounts, 0, sizeof(b.fireStallReasonCounts));
            b.emptyDeadEndEvents = 0u;
            b.lastEmptyDeadEndMs = 0ull;
            b.aimAuditShots = 0u;
            b.aimMismatchEvents = 0u;
            b.maxAimYawErrDeg = 0.0;
            b.maxAimPitchErrDeg = 0.0;
            b.totalAliveSec = 0.0;
            b.totalCoverSec = 0.0;
            b.sumKillDistM = 0.0;
            b.killDistSamples = 0;
            b.livesSpawned = 0;
            b.variantLives = 0;
            b.throwsVariant = 0;
            b.throwsNormal = 0;
            ResetBotWindow(b);
        }
        g_anomalies.clear();
        std::memset(g_teamSpawnStats, 0, sizeof(g_teamSpawnStats));
        std::memset(g_teamSafeObjOppSec, 0, sizeof(g_teamSafeObjOppSec));
        std::memset(g_teamSafeObjActiveSec, 0, sizeof(g_teamSafeObjActiveSec));
        std::memset(g_teamSafeObjNeglectedSec, 0, sizeof(g_teamSafeObjNeglectedSec));
    }
    g_v11OverwatchHolds.store(0u, std::memory_order_release);
    g_v11AudioSearches.store(0u, std::memory_order_release);
    g_v11CqbFlankSwitches.store(0u, std::memory_order_release);
    g_v11MacroGoalsReached.store(0u, std::memory_order_release);
    g_proactiveReloads.store(0u, std::memory_order_release);
    g_swapPriToSec.store(0u, std::memory_order_release);
    g_swapSecToPri.store(0u, std::memory_order_release);
    g_windowStartMs.store(nowMs, std::memory_order_release);
    Core::Logger::Log("AUTOTEST", "LIVE_CMD RESET_WINDOW applied at tMatch=%.1fs",
                      (g_matchStartMs.load(std::memory_order_relaxed) > 0 && nowMs >= g_matchStartMs.load(std::memory_order_relaxed))
                          ? static_cast<double>(nowMs - g_matchStartMs.load(std::memory_order_relaxed)) * 0.001
                          : 0.0);
    Core::Logger::Flush();
}

void WriteFinalReportInternal(ULONGLONG nowMs) noexcept;
void WriteLiveStateSnapshot(ULONGLONG nowMs) noexcept;

void PollLiveCommandFile(ULONGLONG nowMs) noexcept {
    if (g_liveCmdPath.empty()) return;
    HANDLE h = CreateFileW(g_liveCmdPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    char buf[256]{};
    DWORD nRead = 0;
    const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1u, &nRead, nullptr);
    CloseHandle(h);
    if (!ok || nRead == 0) return;
    buf[nRead] = '\0';

    char* end1 = nullptr;
    unsigned long seq = std::strtoul(buf, &end1, 0);
    if (end1 == buf || seq == 0 || seq <= g_lastLiveCmdSeq) return;
    while (*end1 == ',' || *end1 == ' ' || *end1 == '\t') ++end1;

    char cmd[64]{};
    uint32_t arg1 = 0u, arg2 = 0u;
    int scanned = std::sscanf(end1, "%63s %u %u", cmd, &arg1, &arg2);
    if (scanned < 1) return;

    g_lastLiveCmdSeq = static_cast<uint32_t>(seq);
    if (std::strcmp(cmd, "RELOAD_BRAIN") == 0) {
        g_brainReloadReq.store(true, std::memory_order_release);
        Core::Logger::Log("AUTOTEST", "LIVE_CMD seq=%lu RELOAD_BRAIN queued", seq);
        Core::Logger::Flush();
    } else if (std::strcmp(cmd, "RESET_WINDOW") == 0) {
        ResetRollingWindowMetrics(nowMs);
    } else if (std::strcmp(cmd, "SET_POLICIES") == 0 && scanned >= 3) {
        const uint32_t p1 = std::min<uint32_t>(arg1, 11u);
        const uint32_t p2 = std::min<uint32_t>(arg2, 11u);
        g_livePolicyT1.store(p1, std::memory_order_release);
        g_livePolicyT2.store(p2, std::memory_order_release);
        Core::Logger::Log("AUTOTEST", "LIVE_CMD seq=%lu SET_POLICIES T1=P%u T2=P%u", seq, p1, p2);
        Core::Logger::Flush();
    } else if (std::strcmp(cmd, "DUMP_REPORT") == 0) {
        WriteFinalReportInternal(nowMs);
        Core::Logger::Log("AUTOTEST", "LIVE_CMD seq=%lu DUMP_REPORT written", seq);
        Core::Logger::Flush();
    } else if (std::strcmp(cmd, "KEEP_MATCH_ALIVE") == 0) {
        const bool enable = (scanned >= 2) ? (arg1 != 0u) : true;
        g_keepMatchAlive.store(enable, std::memory_order_release);
        Core::Logger::Log("AUTOTEST", "LIVE_CMD seq=%lu KEEP_MATCH_ALIVE=%d", seq, enable ? 1 : 0);
        Core::Logger::Flush();
    } else if (std::strcmp(cmd, "EXIT") == 0) {
        Core::Logger::Log("AUTOTEST", "LIVE_CMD seq=%lu EXIT requested", seq);
        Core::Logger::Flush();
        g_finished.store(true, std::memory_order_release);
        WriteFinalReportInternal(nowMs);
        WriteLiveStateSnapshot(nowMs);
        g_exitRequested.store(true, std::memory_order_release);
    }
}

void PollShotCommandFile() noexcept {
    if (g_shotCmdPath.empty()) return;
    HANDLE h = CreateFileW(g_shotCmdPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    char buf[512]{};
    DWORD nRead = 0;
    const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1u, &nRead, nullptr);
    CloseHandle(h);
    if (!ok || nRead == 0) return;
    buf[nRead] = '\0';

    char* end1 = nullptr;
    unsigned long seq = std::strtoul(buf, &end1, 0);
    if (end1 == buf || seq == 0 || seq <= g_lastShotCmdSeq) return;
    while (*end1 == ',' || *end1 == ' ' || *end1 == '\t') ++end1;
    std::string pathUtf8(end1);
    while (!pathUtf8.empty() && (pathUtf8.back() == '\r' || pathUtf8.back() == '\n' || pathUtf8.back() == ' ')) {
        pathUtf8.pop_back();
    }
    if (pathUtf8.empty()) return;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), -1, nullptr, 0);
    if (wlen <= 1) return;
    std::wstring wpath(static_cast<size_t>(wlen - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), -1, wpath.data(), wlen);

    g_lastShotCmdSeq = static_cast<uint32_t>(seq);
    {
        std::lock_guard<std::mutex> lock(g_shotMu);
        g_shotOutPath = std::move(wpath);
    }
    g_shotPending.store(true, std::memory_order_release);
}

bool WritePtrSlot(void** slot, void* newVal, void** outOld) noexcept {
    if (!slot) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    void* prev = *slot;
    *slot = newVal;
    if (outOld) *outOld = prev;
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    return true;
}

bool IsLikelyCodePtr(const void* p) noexcept {
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(p, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    constexpr DWORD kExecFlags =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & kExecFlags) != 0;
}

bool SafeWriteFloat(uintptr_t addr, float value) noexcept {
    __try {
        *reinterpret_cast<float*>(addr) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWriteByte(uintptr_t addr, uint8_t value) noexcept {
    __try {
        *reinterpret_cast<uint8_t*>(addr) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __stdcall HookedDrawIndexed(ID3D11DeviceContext*, UINT, UINT, INT) {}
void __stdcall HookedDraw(ID3D11DeviceContext*, UINT, UINT) {}
void __stdcall HookedDrawIndexedInstanced(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT) {}
void __stdcall HookedDrawInstanced(ID3D11DeviceContext*, UINT, UINT, UINT, UINT) {}

HRESULT __stdcall HookedNullRenderPresent(IDXGISwapChain* sc, UINT /*syncInterval*/, UINT flags) {
    OnPresent(sc);
    Sleep(g_matchState.load(std::memory_order_relaxed) >= 7u ? 16u : 1u);
    if (g_origPresent) {
        return g_origPresent(sc, 0u, flags);
    }
    return S_OK;
}

std::wstring ResolveOutputPath(const std::wstring& gameRoot, const std::wstring& fileOrPath) {
    if (fileOrPath.empty()) return gameRoot + L"GRFS_AutoTest_Report.json";
    if ((fileOrPath.size() >= 2 && fileOrPath[1] == L':') ||
        (fileOrPath.size() >= 2 && fileOrPath[0] == L'\\' && fileOrPath[1] == L'\\')) {
        return fileOrPath;
    }
    return gameRoot + fileOrPath;
}

bool WriteTextFileAtomic(const std::wstring& path, const std::string& content) noexcept {
    if (path.empty()) return false;
    const std::wstring tmpPath = path + L".tmp";
    HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != static_cast<DWORD>(content.size())) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    return true;
}

float WrapAngleDeltaRad(float d) noexcept {
    constexpr float kPi = 3.14159265358979323846f;
    while (d > kPi)  d -= 2.0f * kPi;
    while (d < -kPi) d += 2.0f * kPi;
    return d;
}

void ResetBotWindow(BotMotionTracker& b) noexcept {
    b.ringHead = 0;
    b.ringCount = 0;
    b.moveWindowStartMs = 0;
    b.lastSampleMs = 0;
    b.consecSpinHits = 0;
}

void EvaluateVerdictLocked(ULONGLONG nowMs,
                           std::string& outVerdict,
                           std::string& outReason,
                           DWORD& outExitCode,
                           uint32_t& outArmedBots,
                           uint32_t& outSpinTotal,
                           uint32_t& outStuckTotal,
                           uint32_t& outStationaryBots,
                           uint32_t& outZeroInteractBots,
                           double& outMinDist,
                           double& outMeanDist,
                           uint32_t& outTotalShots,
                           uint32_t& outTotalDeaths,
                           uint32_t& outTotalRespawns) noexcept {
    outArmedBots = 0;
    outSpinTotal = 0;
    outStuckTotal = 0;
    outStationaryBots = 0;
    outZeroInteractBots = 0;
    outTotalShots = 0;
    outTotalDeaths = 0;
    outTotalRespawns = 0;

    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_acquire);
    const double matchSec = (mStart > 0 && nowMs >= mStart) ? static_cast<double>(nowMs - mStart) * 0.001 : 0.0;

    uint32_t seenBots = 0;
    double sumDist = 0.0;
    double minDist = 1e9;
    for (size_t i = 0; i < kMaxBots; ++i) {
        const BotMotionTracker& b = g_bots[i];
        if (!b.seen) continue;
        ++seenBots;
        if (b.everArmed) ++outArmedBots;
        outSpinTotal += b.spinCount;
        outStuckTotal += b.stuckCount;
        outTotalShots += b.shotsFired;
        outTotalDeaths += b.deaths;
        outTotalRespawns += b.respawns;
        sumDist += b.totalDistM;
        if (b.totalDistM < minDist) minDist = b.totalDistM;
        if (b.totalDistM < 2.0 && !b.kicked) ++outStationaryBots;

        if (matchSec >= 30.0 && !b.kicked && b.shotsFired == 0u && b.deaths == 0u && b.throwsCount == 0u && b.objInteractions == 0u) {
            ++outZeroInteractBots;
            const uint32_t slotNum = static_cast<uint32_t>(i + 1u);
            if (!g_bots[i].zeroInteractLogged) {
                g_bots[i].zeroInteractLogged = true;
                AnomalyEvent ev{};
                std::snprintf(ev.kind, sizeof(ev.kind), "ZERO_INTERACTION");
                ev.botSlot = slotNum;
                ev.team = b.team;
                ev.elapsedMatchSec = static_cast<float>(matchSec);
                if (b.hasLastPos) {
                    ev.pos[0] = b.lastPos[0];
                    ev.pos[1] = b.lastPos[1];
                    ev.pos[2] = b.lastPos[2];
                }
                ev.netDispM = static_cast<float>(b.totalDistM);
                if (g_anomalies.size() < kMaxAnomalies) {
                    g_anomalies.push_back(ev);
                }
                Core::Logger::Log(
                    "AUTOTEST",
                    "ZERO_INTERACTION Bot[%u] pos=(%.2f,%.2f,%.2f) shots=0 deaths=0 dist=%.2fm (possible out-of-world/isolated)",
                    slotNum, ev.pos[0], ev.pos[1], ev.pos[2], b.totalDistM);
                Core::Logger::Flush();
            }
        }
    }
    outMinDist = (seenBots > 0) ? minDist : 0.0;
    outMeanDist = (seenBots > 0) ? (sumDist / static_cast<double>(seenBots)) : 0.0;

    const uint32_t sehCount = g_sehCount.load(std::memory_order_relaxed);
    const uint32_t deployedBots = std::max(seenBots, g_botCount.load(std::memory_order_relaxed));

    if (g_crashDetected.load(std::memory_order_acquire)) {
        outVerdict = "CRASH";
        char buf[256]{};
        std::snprintf(buf, sizeof(buf), "Unhandled fatal exception 0x%08X at %s+0x%08X",
                      g_crashCode.load(std::memory_order_relaxed),
                      g_crashModule[0] ? g_crashModule : "unknown",
                      static_cast<uint32_t>(g_crashRva.load(std::memory_order_relaxed)));
        outReason = buf;
        outExitCode = 2u;
        return;
    }
    if (g_stallDetected.load(std::memory_order_acquire)) {
        outVerdict = "STALL";
        outReason = "Main-thread AI_NetworkManager tick stalled beyond watchdog threshold";
        outExitCode = 2u;
        return;
    }
    if (g_timeoutDetected.load(std::memory_order_acquire)) {
        outVerdict = "TIMEOUT";
        outReason = "Did not enter active match (matchState == 7) before startup timeout";
        outExitCode = 2u;
        return;
    }
    if (deployedBots == 0u || seenBots == 0u) {
        outVerdict = "FAIL";
        outReason = "No bots were deployed or observed during match";
        outExitCode = 2u;
        return;
    }
    if (outArmedBots < seenBots) {
        outVerdict = "FAIL";
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "Only %u/%u bots became armed (weaponFsmState==7)", outArmedBots, seenBots);
        outReason = buf;
        outExitCode = 2u;
        return;
    }
    if (sehCount > 0u) {
        outVerdict = "FAIL";
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "Observed %u unexpected SEH exceptions during AI execution", sehCount);
        outReason = buf;
        outExitCode = 2u;
        return;
    }
    if (outSpinTotal > 3u || outStuckTotal > 5u) {
        outVerdict = "FAIL";
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "Excessive locomotion anomalies: spinLoops=%u stuckMoves=%u",
                      outSpinTotal, outStuckTotal);
        outReason = buf;
        outExitCode = 2u;
        return;
    }
    if (matchSec >= 45.0 && outStationaryBots >= 2u) {
        outVerdict = "FAIL";
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "%u bots moved < 2.0m over %.1fs match", outStationaryBots, matchSec);
        outReason = buf;
        outExitCode = 2u;
        return;
    }
    if (matchSec >= 30.0 && outZeroInteractBots > 0u) {
        outVerdict = "FAIL";
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "%u bot(s) had zero shots & zero deaths over %.1fs (possible out-of-world/isolated)", outZeroInteractBots, matchSec);
        outReason = buf;
        outExitCode = 2u;
        return;
    }
    if (outSpinTotal > 0u || outStuckTotal > 0u || (matchSec >= 45.0 && outStationaryBots > 0u)) {
        outVerdict = "WARN";
        char buf[192]{};
        std::snprintf(buf, sizeof(buf), "Minor locomotion issues: spinLoops=%u stuckMoves=%u stationary=%u",
                      outSpinTotal, outStuckTotal, outStationaryBots);
        outReason = buf;
        outExitCode = 0u;
        return;
    }

    outVerdict = "PASS";
    outReason = "Zero crashes/stalls/SEH errors, 100% armed bots, zero spin loops or stuck moves";
    outExitCode = 0u;
}

void WriteLiveStateSnapshot(ULONGLONG nowMs) noexcept {
    if (g_liveStatePath.empty()) return;

    uint32_t armedBots = 0;
    uint32_t spinTotal = 0;
    uint32_t stuckTotal = 0;
    uint32_t seenBots = 0;
    uint32_t t1K = 0, t1D = 0, t2K = 0, t2D = 0;
    uint32_t t1Pac = 0, t2Pac = 0;
    double t1Hold = 0.0, t2Hold = 0.0;
    double t1OocSec = 0.0, t1StraySec = 0.0, t2OocSec = 0.0, t2StraySec = 0.0;
    double t1MultiSec = 0.0, t1MultiBad = 0.0, t2MultiSec = 0.0, t2MultiBad = 0.0;
    uint32_t t1IgnTgt = 0u, t2IgnTgt = 0u;
    double t1RotSec = 0.0, t1SprintSec = 0.0, t2RotSec = 0.0, t2SprintSec = 0.0;
    double t1ObjOpp = 0.0, t1ObjAct = 0.0, t2ObjOpp = 0.0, t2ObjAct = 0.0;
    uint32_t t1Stall = 0u, t2Stall = 0u, t1Dry = 0u, t2Dry = 0u, t1AimMis = 0u, t2AimMis = 0u;
    double maxPitchErr = 0.0;
    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        for (size_t i = 0; i < kMaxBots; ++i) {
            const auto& b = g_bots[i];
            if (!b.seen) continue;
            ++seenBots;
            if (b.everArmed) ++armedBots;
            spinTotal += b.spinCount;
            stuckTotal += b.stuckCount;
            if (b.maxAimPitchErrDeg > maxPitchErr) maxPitchErr = b.maxAimPitchErrDeg;
            const uint32_t wk = (b.lastSbKills >= b.windowBaseSbKills) ? (b.lastSbKills - b.windowBaseSbKills) : b.lastSbKills;
            const uint32_t wd = (b.lastSbDeaths >= b.windowBaseSbDeaths) ? (b.lastSbDeaths - b.windowBaseSbDeaths) : b.lastSbDeaths;
            if (b.team == 1u) {
                t1K += wk; t1D += wd; t1Hold += b.outOfCombatCoverHoldSec; t1Pac += b.aimlessPacingEvents;
                t1OocSec += b.offObjOutOfCombatSec; t1StraySec += b.offObjStraySec;
                t1MultiSec += b.multiEnemySec; t1MultiBad += b.multiEnemyBadPosSec;
                t1IgnTgt += b.ignoredBetterTargetEvents;
                t1RotSec += b.safeRotateSec; t1SprintSec += b.safeRotateSprintSec;
                t1Stall += b.fireStallEvents; t1Dry += b.emptyDeadEndEvents; t1AimMis += b.aimMismatchEvents;
            } else if (b.team == 2u) {
                t2K += wk; t2D += wd; t2Hold += b.outOfCombatCoverHoldSec; t2Pac += b.aimlessPacingEvents;
                t2OocSec += b.offObjOutOfCombatSec; t2StraySec += b.offObjStraySec;
                t2MultiSec += b.multiEnemySec; t2MultiBad += b.multiEnemyBadPosSec;
                t2IgnTgt += b.ignoredBetterTargetEvents;
                t2RotSec += b.safeRotateSec; t2SprintSec += b.safeRotateSprintSec;
                t2Stall += b.fireStallEvents; t2Dry += b.emptyDeadEndEvents; t2AimMis += b.aimMismatchEvents;
            }
        }
        t1ObjOpp = g_teamSafeObjOppSec[1]; t1ObjAct = g_teamSafeObjActiveSec[1];
        t2ObjOpp = g_teamSafeObjOppSec[2]; t2ObjAct = g_teamSafeObjActiveSec[2];
    }
    const double t1StrayR = (t1OocSec > 1e-3) ? (t1StraySec / t1OocSec) : 0.0;
    const double t2StrayR = (t2OocSec > 1e-3) ? (t2StraySec / t2OocSec) : 0.0;
    const double t1MultiR = (t1MultiSec > 1e-3) ? (t1MultiBad / t1MultiSec) : 0.0;
    const double t2MultiR = (t2MultiSec > 1e-3) ? (t2MultiBad / t2MultiSec) : 0.0;
    const double t1SprR   = (t1RotSec > 1e-3) ? (t1SprintSec / t1RotSec) : 1.0;
    const double t2SprR   = (t2RotSec > 1e-3) ? (t2SprintSec / t2RotSec) : 1.0;
    const double t1ObjR   = (t1ObjOpp > 1e-3) ? (t1ObjAct / t1ObjOpp) : 1.0;
    const double t2ObjR   = (t2ObjOpp > 1e-3) ? (t2ObjAct / t2ObjOpp) : 1.0;

    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_acquire);
    const ULONGLONG wStart = g_windowStartMs.load(std::memory_order_acquire);
    const double initSec = (nowMs >= g_initMs) ? static_cast<double>(nowMs - g_initMs) * 0.001 : 0.0;
    const double matchSec = (mStart > 0 && nowMs >= mStart) ? static_cast<double>(nowMs - mStart) * 0.001 : 0.0;
    const double winSec = (wStart > 0 && nowMs >= wStart) ? static_cast<double>(nowMs - wStart) * 0.001 : matchSec;
    const HWND hwnd = g_hwnd.load(std::memory_order_relaxed);

    char json[4096]{};
    std::snprintf(
        json, sizeof(json),
        "{\n"
        "  \"pid\": %lu,\n"
        "  \"hwnd\": \"0x%08X\",\n"
        "  \"aiLoaded\": %s,\n"
        "  \"menuScreen\": %u,\n"
        "  \"menuReason\": %u,\n"
        "  \"inHostedLobby\": %s,\n"
        "  \"everEnteredLobby\": %s,\n"
        "  \"lobbyBotsCur\": %d,\n"
        "  \"lobbyBotsPeak\": %d,\n"
        "  \"matchState\": %u,\n"
        "  \"rulesMgr\": \"0x%08X\",\n"
        "  \"botCount\": %u,\n"
        "  \"seenBots\": %u,\n"
        "  \"armedBots\": %u,\n"
        "  \"elapsedInitSec\": %.2f,\n"
        "  \"elapsedMatchSec\": %.2f,\n"
        "  \"windowSec\": %.2f,\n"
        "  \"sandboxMode\": %s,\n"
        "  \"brainReloadCount\": %u,\n"
        "  \"brainExternalDll\": %s,\n"
        "  \"lastLiveCmdSeq\": %u,\n"
        "  \"t1Policy\": %u,\n"
        "  \"t2Policy\": %u,\n"
        "  \"t1Kills\": %u,\n"
        "  \"t1Deaths\": %u,\n"
        "  \"t2Kills\": %u,\n"
        "  \"t2Deaths\": %u,\n"
        "  \"t1OocHoldSec\": %.1f,\n"
        "  \"t2OocHoldSec\": %.1f,\n"
        "  \"t1Pacing\": %u,\n"
        "  \"t2Pacing\": %u,\n"
        "  \"t1Stray\": %.4f,\n"
        "  \"t2Stray\": %.4f,\n"
        "  \"t1MultiBad\": %.4f,\n"
        "  \"t2MultiBad\": %.4f,\n"
        "  \"t1IgnTgt\": %u,\n"
        "  \"t2IgnTgt\": %u,\n"
        "  \"t1Sprint\": %.4f,\n"
        "  \"t2Sprint\": %.4f,\n"
        "  \"t1ObjConv\": %.4f,\n"
        "  \"t2ObjConv\": %.4f,\n"
        "  \"t1Stall\": %u,\n"
        "  \"t2Stall\": %u,\n"
        "  \"t1Dry\": %u,\n"
        "  \"t2Dry\": %u,\n"
        "  \"t1AimMis\": %u,\n"
        "  \"t2AimMis\": %u,\n"
        "  \"maxPitchErr\": %.2f,\n"
        "  \"v11OverwatchHolds\": %u,\n"
        "  \"v11AudioSearches\": %u,\n"
        "  \"v11CqbFlankSwitches\": %u,\n"
        "  \"v11MacroGoals\": %u,\n"
        "  \"spinLoopCount\": %u,\n"
        "  \"stuckMoveCount\": %u,\n"
        "  \"sehExceptionCount\": %u,\n"
        "  \"diStateCalls\": %u,\n"
        "  \"diDataCalls\": %u,\n"
        "  \"lastKeyCmdSeq\": %u,\n"
        "  \"nullRenderAttached\": %s,\n"
        "  \"finished\": %s,\n"
        "  \"verdict\": \"%s\"\n"
        "}\n",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)),
        g_aiBase.load(std::memory_order_relaxed) ? "true" : "false",
        g_menuScreen.load(std::memory_order_relaxed),
        g_menuReason.load(std::memory_order_relaxed),
        g_inHostedLobby.load(std::memory_order_relaxed) ? "true" : "false",
        g_everEnteredLobby.load(std::memory_order_relaxed) ? "true" : "false",
        g_lobbyBotsCur.load(std::memory_order_relaxed),
        g_lobbyBotsPeak.load(std::memory_order_relaxed),
        g_matchState.load(std::memory_order_relaxed),
        g_rulesMgr.load(std::memory_order_relaxed),
        g_botCount.load(std::memory_order_relaxed),
        seenBots,
        armedBots,
        initSec,
        matchSec,
        winSec,
        g_sandboxMode.load(std::memory_order_relaxed) ? "true" : "false",
        g_brainReloadCount.load(std::memory_order_relaxed),
        g_brainExternalDll.load(std::memory_order_relaxed) ? "true" : "false",
        g_lastLiveCmdSeq,
        g_livePolicyT1.load(std::memory_order_relaxed),
        g_livePolicyT2.load(std::memory_order_relaxed),
        t1K, t1D, t2K, t2D,
        t1Hold, t2Hold,
        t1Pac, t2Pac,
        t1StrayR, t2StrayR,
        t1MultiR, t2MultiR,
        t1IgnTgt, t2IgnTgt,
        t1SprR, t2SprR,
        t1ObjR, t2ObjR,
        t1Stall, t2Stall,
        t1Dry, t2Dry,
        t1AimMis, t2AimMis,
        maxPitchErr,
        g_v11OverwatchHolds.load(std::memory_order_relaxed),
        g_v11AudioSearches.load(std::memory_order_relaxed),
        g_v11CqbFlankSwitches.load(std::memory_order_relaxed),
        g_v11MacroGoalsReached.load(std::memory_order_relaxed),
        spinTotal,
        stuckTotal,
        g_sehCount.load(std::memory_order_relaxed),
        g_diStateCalls.load(std::memory_order_relaxed),
        g_diDataCalls.load(std::memory_order_relaxed),
        g_lastKeyCmdSeq,
        g_nullRenderAttached.load(std::memory_order_relaxed) ? "true" : "false",
        g_finished.load(std::memory_order_acquire) ? "true" : "false",
        g_verdict);

    WriteTextFileAtomic(g_liveStatePath, json);
}

void WriteFinalReportInternal(ULONGLONG nowMs) noexcept {
    if (g_reportPath.empty()) return;

    std::string verdict;
    std::string reason;
    DWORD exitCode = 0;
    uint32_t armedBots = 0;
    uint32_t spinTotal = 0;
    uint32_t stuckTotal = 0;
    uint32_t stationaryBots = 0;
    uint32_t zeroInteractBots = 0;
    double minDist = 0.0;
    double meanDist = 0.0;
    uint32_t totalShots = 0;
    uint32_t totalDeaths = 0;
    uint32_t totalRespawns = 0;

    std::vector<AnomalyEvent> anomaliesCopy;
    BotMotionTracker botsCopy[kMaxBots]{};
    std::vector<CoverCatalogEntry> coversCopy;
    std::vector<TrajSample> trajsCopy;
    std::vector<ReplayKillEvent> killsCopy;
    std::vector<ReplayThrowEvent> throwsCopy;
    std::vector<ReplayDamageEvent> damagesCopy;
    std::vector<ReplayObjEvent> objEventsCopy;
    float objPosCopy[3]{};
    bool hasObjPosCopy = false;
    double objWinSecCopy = 0.0;
    uintptr_t compObjCopy = 0u;
    TeamSpawnMetrics spawnStatsCopy[3]{};
    double safeObjOppCopy[3]{};
    double safeObjActCopy[3]{};
    double safeObjNegCopy[3]{};
    std::vector<std::array<float, 3>> deathCoordsCopy[3]{};
    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        EvaluateVerdictLocked(
            nowMs, verdict, reason, exitCode,
            armedBots, spinTotal, stuckTotal, stationaryBots, zeroInteractBots,
            minDist, meanDist, totalShots, totalDeaths, totalRespawns);
        std::snprintf(g_verdict, sizeof(g_verdict), "%s", verdict.c_str());
        std::snprintf(g_verdictReason, sizeof(g_verdictReason), "%s", reason.c_str());
        anomaliesCopy = g_anomalies;
        std::memcpy(botsCopy, g_bots, sizeof(botsCopy));
        coversCopy = g_coverCatalog;
        trajsCopy = g_trajSamples;
        killsCopy = g_killEvents;
        throwsCopy = g_throwEvents;
        damagesCopy = g_damageEvents;
        objEventsCopy = g_objEvents;
        std::memcpy(objPosCopy, g_lastObjPos, sizeof(objPosCopy));
        hasObjPosCopy = g_hasLastObjPos;
        objWinSecCopy = g_objWinSec;
        compObjCopy = g_completedObjEnt;
        std::memcpy(spawnStatsCopy, g_teamSpawnStats, sizeof(spawnStatsCopy));
        std::memcpy(safeObjOppCopy, g_teamSafeObjOppSec, sizeof(safeObjOppCopy));
        std::memcpy(safeObjActCopy, g_teamSafeObjActiveSec, sizeof(safeObjActCopy));
        std::memcpy(safeObjNegCopy, g_teamSafeObjNeglectedSec, sizeof(safeObjNegCopy));
        deathCoordsCopy[1] = g_teamDeathCoords[1];
        deathCoordsCopy[2] = g_teamDeathCoords[2];
    }

    g_exitCode.store(exitCode, std::memory_order_release);
    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_acquire);
    const double initSec = (nowMs >= g_initMs) ? static_cast<double>(nowMs - g_initMs) * 0.001 : 0.0;
    const double matchSec = (mStart > 0 && nowMs >= mStart) ? static_cast<double>(nowMs - mStart) * 0.001 : 0.0;

    std::string out;
    out.reserve(8192);
    char line[2048]{};

    std::snprintf(
        line, sizeof(line),
        "{\n"
        "  \"verdict\": \"%s\",\n"
        "  \"reason\": \"%s\",\n"
        "  \"exitCode\": %lu,\n"
        "  \"nullRenderAttached\": %s,\n"
        "  \"everEnteredLobby\": %s,\n"
        "  \"lobbyBotsPeak\": %d,\n"
        "  \"elapsedInitSec\": %.2f,\n"
        "  \"elapsedMatchSec\": %.2f,\n"
        "  \"matchState\": %u,\n"
        "  \"botCount\": %u,\n"
        "  \"armedBots\": %u,\n"
        "  \"meanDistM\": %.2f,\n"
        "  \"minDistM\": %.2f,\n"
        "  \"stationaryBots\": %u,\n"
        "  \"zeroInteractionBots\": %u,\n"
        "  \"totalShots\": %u,\n"
        "  \"totalDeaths\": %u,\n"
        "  \"totalRespawns\": %u,\n"
        "  \"spinLoopCount\": %u,\n"
        "  \"stuckMoveCount\": %u,\n"
        "  \"sehExceptionCount\": %u,\n"
        "  \"aiReloadCount\": %u,\n",
        verdict.c_str(),
        reason.c_str(),
        static_cast<unsigned long>(exitCode),
        g_nullRenderAttached.load(std::memory_order_relaxed) ? "true" : "false",
        g_everEnteredLobby.load(std::memory_order_relaxed) ? "true" : "false",
        g_lobbyBotsPeak.load(std::memory_order_relaxed),
        initSec,
        matchSec,
        g_matchState.load(std::memory_order_relaxed),
        g_botCount.load(std::memory_order_relaxed),
        armedBots,
        meanDist,
        minDist,
        stationaryBots,
        zeroInteractBots,
        totalShots,
        totalDeaths,
        totalRespawns,
        spinTotal,
        stuckTotal,
        g_sehCount.load(std::memory_order_relaxed),
        g_aiReloadCount.load(std::memory_order_relaxed));
    out += line;

    out += "  \"bots\": [\n";
    bool firstBot = true;
    for (size_t i = 0; i < kMaxBots; ++i) {
        const BotMotionTracker& b = botsCopy[i];
        if (!b.seen) continue;
        if (!firstBot) out += ",\n";
        firstBot = false;
        const bool botZeroInteract = (matchSec >= 30.0 && b.shotsFired == 0u && b.deaths == 0u && b.throwsCount == 0u && b.objInteractions == 0u);
        std::snprintf(
            line, sizeof(line),
            "    { \"slot\": %zu, \"team\": %u, \"policy\": %u, \"classId\": %u, \"armed\": %s, \"distM\": %.2f, \"shots\": %u, \"sbKills\": %u, \"sbDeaths\": %u, \"deaths\": %u, \"respawns\": %u, \"spinLoops\": %u, \"stuckMoves\": %u, \"zeroInteraction\": %s }",
            i + 1, b.team, static_cast<uint32_t>(b.policyId), b.classId, b.everArmed ? "true" : "false",
            b.totalDistM, b.shotsFired, b.lastSbKills, b.lastSbDeaths, b.deaths, b.respawns, b.spinCount, b.stuckCount,
            botZeroInteract ? "true" : "false");
        out += line;
    }
    out += "\n  ],\n";

    auto appendCombatAgg = [&](const char* keyName, uint8_t filterTeam, bool addComma) {
        uint32_t botCnt = 0;
        int32_t policyFound = -1;
        bool mixedPolicy = false;
        uint32_t sbKills = 0, sbDeaths = 0, sbScore = 0;
        uint32_t cAdsK = 0, cBlindK = 0, oStandK = 0, oMoveK = 0, thrK = 0, localK = 0;
        uint32_t cAdsS = 0, cBlindS = 0, oStandS = 0, oMoveS = 0, thrCnt = 0;
        uint32_t dCov = 0, dOpen = 0;
        uint32_t spLoops = 0, stMoves = 0, pacingEv = 0;
        uint32_t livesSp = 0, varLives = 0, thrVar = 0, thrNorm = 0;
        double covCombSec = 0.0, openCombSec = 0.0, aliveSec = 0.0, covSec = 0.0;
        double oocMoveSec = 0.0, oocCovHoldSec = 0.0;
        double killDistSum = 0.0;
        uint32_t killDistN = 0;

        for (size_t i = 0; i < kMaxBots; ++i) {
            const BotMotionTracker& b = botsCopy[i];
            if (!b.seen) continue;
            if (filterTeam != 0u && b.team != filterTeam) continue;
            ++botCnt;
            if (policyFound < 0) policyFound = static_cast<int32_t>(b.policyId);
            else if (policyFound != static_cast<int32_t>(b.policyId)) mixedPolicy = true;
            sbKills += (b.lastSbKills >= b.windowBaseSbKills) ? (b.lastSbKills - b.windowBaseSbKills) : b.lastSbKills;
            sbDeaths += (b.lastSbDeaths >= b.windowBaseSbDeaths) ? (b.lastSbDeaths - b.windowBaseSbDeaths) : b.lastSbDeaths;
            sbScore += (b.lastSbScore >= b.windowBaseSbScore) ? (b.lastSbScore - b.windowBaseSbScore) : b.lastSbScore;
            cAdsK += b.killsCoverAds;
            cBlindK += b.killsCoverBlind;
            oStandK += b.killsOpenStanding;
            oMoveK += b.killsOpenMoving;
            thrK += b.killsThrowable;
            localK += b.killsOnLocalPlayer;
            cAdsS += b.shotsCoverAds;
            cBlindS += b.shotsCoverBlind;
            oStandS += b.shotsOpenStanding;
            oMoveS += b.shotsOpenMoving;
            thrCnt += b.throwsCount;
            dCov += b.deathsInCover;
            dOpen += b.deathsInOpen;
            spLoops += b.spinCount;
            stMoves += b.stuckCount;
            pacingEv += b.aimlessPacingEvents;
            livesSp += b.livesSpawned;
            varLives += b.variantLives;
            thrVar += b.throwsVariant;
            thrNorm += b.throwsNormal;
            covCombSec += b.coverCombatSec;
            openCombSec += b.openCombatSec;
            oocMoveSec += b.outOfCombatMoveSec;
            oocCovHoldSec += b.outOfCombatCoverHoldSec;
            aliveSec += b.totalAliveSec;
            covSec += b.totalCoverSec;
            killDistSum += b.sumKillDistM;
            killDistN += b.killDistSamples;
        }
        if (filterTeam == 0u) {
            policyFound = mixedPolicy ? -1 : policyFound;
        } else if (filterTeam < 0 || policyFound < 0) {
            policyFound = static_cast<int32_t>((filterTeam == 1u) ? g_livePolicyT1.load(std::memory_order_relaxed) : g_livePolicyT2.load(std::memory_order_relaxed));
        }
        const uint32_t coverGunK = cAdsK + cBlindK;
        const uint32_t openGunK = oStandK + oMoveK;
        const uint32_t totalGunK = coverGunK + openGunK;
        const uint32_t coverShots = cAdsS + cBlindS;
        const uint32_t openShots = oStandS + oMoveS;
        const uint32_t totalDeathAttr = dCov + dOpen;
        const double kdRatio = (sbDeaths > 0u) ? (static_cast<double>(sbKills) / static_cast<double>(sbDeaths)) : static_cast<double>(sbKills);
        const double coverKillShare = (totalGunK > 0u) ? (static_cast<double>(coverGunK) / static_cast<double>(totalGunK)) : 0.0;
        const double coverToOpenRatio = (openGunK > 0u) ? (static_cast<double>(coverGunK) / static_cast<double>(openGunK)) : static_cast<double>(coverGunK);
        const double covKPer100 = (coverShots > 0u) ? (static_cast<double>(coverGunK) * 100.0 / static_cast<double>(coverShots)) : 0.0;
        const double openKPer100 = (openShots > 0u) ? (static_cast<double>(openGunK) * 100.0 / static_cast<double>(openShots)) : 0.0;
        const double openDeathShare = (totalDeathAttr > 0u) ? (static_cast<double>(dOpen) / static_cast<double>(totalDeathAttr)) : 0.0;
        const double coverTimeShare = (aliveSec > 0.01) ? (covSec / aliveSec) : 0.0;
        const double coverCombatShare = ((covCombSec + openCombSec) > 0.01) ? (covCombSec / (covCombSec + openCombSec)) : 0.0;
        const double avgKillDist = (killDistN > 0u) ? (killDistSum / static_cast<double>(killDistN)) : 0.0;

        char block[1850]{};
        std::snprintf(
            block, sizeof(block),
            "    \"%s\": {\n"
            "      \"policy\": %d,\n"
            "      \"bots\": %u,\n"
            "      \"scoreboardKills\": %u,\n"
            "      \"scoreboardDeaths\": %u,\n"
            "      \"scoreboardScore\": %u,\n"
            "      \"kdRatio\": %.3f,\n"
            "      \"coverAdsKills\": %u,\n"
            "      \"coverBlindKills\": %u,\n"
            "      \"coverGunKills\": %u,\n"
            "      \"openStandingKills\": %u,\n"
            "      \"openMovingKills\": %u,\n"
            "      \"openGunKills\": %u,\n"
            "      \"totalGunKills\": %u,\n"
            "      \"throwableKills\": %u,\n"
            "      \"killsOnLocalPlayer\": %u,\n"
            "      \"coverKillShare\": %.4f,\n"
            "      \"coverToOpenKillRatio\": %.3f,\n"
            "      \"shotsCoverAds\": %u,\n"
            "      \"shotsCoverBlind\": %u,\n"
            "      \"shotsOpenStanding\": %u,\n"
            "      \"shotsOpenMoving\": %u,\n"
            "      \"throws\": %u,\n"
            "      \"throwsVariant\": %u,\n"
            "      \"throwsNormal\": %u,\n"
            "      \"livesSpawned\": %u,\n"
            "      \"variantLives\": %u,\n"
            "      \"coverKillsPer100Shots\": %.3f,\n"
            "      \"openKillsPer100Shots\": %.3f,\n"
            "      \"deathsInCover\": %u,\n"
            "      \"deathsInOpen\": %u,\n"
            "      \"openDeathShare\": %.4f,\n"
            "      \"coverTimeShare\": %.4f,\n"
            "      \"coverCombatShare\": %.4f,\n"
            "      \"outOfCombatMoveSec\": %.1f,\n"
            "      \"outOfCombatCoverHoldSec\": %.1f,\n"
            "      \"aimlessPacingEvents\": %u,\n"
            "      \"avgKillDistM\": %.2f,\n"
            "      \"spinLoops\": %u,\n"
            "      \"stuckMoves\": %u\n"
            "    }%s\n",
            keyName, policyFound, botCnt, sbKills, sbDeaths, sbScore, kdRatio,
            cAdsK, cBlindK, coverGunK, oStandK, oMoveK, openGunK, totalGunK, thrK, localK,
            coverKillShare, coverToOpenRatio,
            cAdsS, cBlindS, oStandS, oMoveS, thrCnt, thrVar, thrNorm, livesSp, varLives,
            covKPer100, openKPer100,
            dCov, dOpen, openDeathShare, coverTimeShare, coverCombatShare,
            oocMoveSec, oocCovHoldSec, pacingEv, avgKillDist,
            spLoops, stMoves,
            addComma ? "," : "");
        out += block;
    };

    out += "  \"objectiveMetrics\": {\n";
    std::snprintf(
        line, sizeof(line),
        "    \"winnerTeam\": %u,\n"
        "    \"winnerPolicy\": %d,\n"
        "    \"winTimeSec\": %.2f,\n"
        "    \"hacksT1\": %u,\n"
        "    \"hacksT2\": %u,\n"
        "    \"completedObjEnt\": \"0x%08X\",\n"
        "    \"hasObjPos\": %s,\n"
        "    \"lastObjPos\": [%.2f, %.2f, %.2f]\n",
        g_objWinnerTeam.load(std::memory_order_relaxed),
        g_objWinnerPolicy.load(std::memory_order_relaxed),
        objWinSecCopy,
        g_objHacksT1.load(std::memory_order_relaxed),
        g_objHacksT2.load(std::memory_order_relaxed),
        static_cast<uint32_t>(compObjCopy),
        hasObjPosCopy ? "true" : "false",
        objPosCopy[0], objPosCopy[1], objPosCopy[2]);
    out += line;
    out += "  },\n";

    out += "  \"classStats\": [\n";
    for (uint32_t cls = 0; cls < 3u; ++cls) {
        uint32_t ck = 0, cd = 0, cs = 0;
        for (size_t i = 0; i < kMaxBots; ++i) {
            if (!botsCopy[i].seen) continue;
            ck += botsCopy[i].classKills[cls];
            cd += botsCopy[i].classDeaths[cls];
            cs += botsCopy[i].classShots[cls];
        }
        const double ckd = (cd > 0u) ? (static_cast<double>(ck) / static_cast<double>(cd)) : static_cast<double>(ck);
        std::snprintf(
            line, sizeof(line),
            "    { \"classId\": %u, \"kills\": %u, \"deaths\": %u, \"shots\": %u, \"kd\": %.3f }%s\n",
            cls, ck, cd, cs, ckd, (cls < 2u) ? "," : "");
        out += line;
    }
    out += "  ],\n";

    out += "  \"combatMetrics\": {\n";
    appendCombatAgg("overall", 0u, true);
    appendCombatAgg("team1", 1u, true);
    appendCombatAgg("team2", 2u, false);
    out += "  },\n";

    auto appendBehaviorAudit = [&](const char* keyName, uint32_t teamFilter, bool addComma) {
        int policyFound = -1;
        uint32_t botCnt = 0u;
        double auditOocSec = 0.0, straySec = 0.0;
        double multiSec = 0.0, multiBadSec = 0.0;
        double ignTgtSec = 0.0;
        uint32_t ignTgtEv = 0u;
        double rotSec = 0.0, rotSprintSec = 0.0;
        double fireStallSec = 0.0;
        uint32_t fireStallEv = 0u, fireReason[8]{};
        uint32_t emptyDryEv = 0u, aimShots = 0u, aimMisEv = 0u;
        double maxYawErr = 0.0, maxPitchErr = 0.0;
        for (size_t i = 0; i < kMaxBots; ++i) {
            const auto& b = botsCopy[i];
            if (!b.seen) continue;
            if (teamFilter != 0u && b.team != teamFilter) continue;
            ++botCnt;
            if (policyFound < 0) policyFound = static_cast<int>(b.policyId);
            else if (policyFound != static_cast<int>(b.policyId)) policyFound = -1;
            auditOocSec += b.offObjOutOfCombatSec;
            straySec += b.offObjStraySec;
            multiSec += b.multiEnemySec;
            multiBadSec += b.multiEnemyBadPosSec;
            ignTgtSec += b.ignoredBetterTargetSec;
            ignTgtEv += b.ignoredBetterTargetEvents;
            rotSec += b.safeRotateSec;
            rotSprintSec += b.safeRotateSprintSec;
            fireStallSec += b.fireStallSec;
            fireStallEv += b.fireStallEvents;
            for (size_t r = 0; r < 8; ++r) fireReason[r] += b.fireStallReasonCounts[r];
            emptyDryEv += b.emptyDeadEndEvents;
            aimShots += b.aimAuditShots;
            aimMisEv += b.aimMismatchEvents;
            if (b.maxAimYawErrDeg > maxYawErr) maxYawErr = b.maxAimYawErrDeg;
            if (b.maxAimPitchErrDeg > maxPitchErr) maxPitchErr = b.maxAimPitchErrDeg;
        }
        const double strayShare = (auditOocSec > 1e-3) ? (straySec / auditOocSec) : 0.0;
        const double multiBadShare = (multiSec > 1e-3) ? (multiBadSec / multiSec) : 0.0;
        const double sprintRatio = (rotSec > 1e-3) ? (rotSprintSec / rotSec) : 1.0;

        double objOpp = 0.0, objAct = 0.0, objNeg = 0.0;
        if (teamFilter == 0u) {
            objOpp = safeObjOppCopy[1] + safeObjOppCopy[2];
            objAct = safeObjActCopy[1] + safeObjActCopy[2];
            objNeg = safeObjNegCopy[1] + safeObjNegCopy[2];
        } else if (teamFilter == 1u || teamFilter == 2u) {
            objOpp = safeObjOppCopy[teamFilter];
            objAct = safeObjActCopy[teamFilter];
            objNeg = safeObjNegCopy[teamFilter];
        }
        const double objConvRatio = (objOpp > 1e-3) ? (objAct / objOpp) : 1.0;

        const char* gStray  = (auditOocSec < 2.0) ? "PASS" : ((strayShare <= 0.12) ? "PASS" : ((strayShare <= 0.25) ? "WARN" : "FAIL"));
        const char* gMulti  = (multiSec < 2.0) ? "PASS" : ((multiBadShare <= 0.40) ? "PASS" : ((multiBadShare <= 0.58) ? "WARN" : "FAIL"));
        const char* gIgn    = (ignTgtEv <= 2u) ? "PASS" : ((ignTgtEv <= 6u) ? "WARN" : "FAIL");
        const char* gSpr    = (rotSec < 3.0) ? "PASS" : ((sprintRatio >= 0.70) ? "PASS" : ((sprintRatio >= 0.50) ? "WARN" : "FAIL"));
        const char* gObj    = (objOpp < 2.0) ? "PASS" : ((objConvRatio >= 0.75) ? "PASS" : ((objConvRatio >= 0.50) ? "WARN" : "FAIL"));
        const char* gStall  = (fireStallEv <= 2u) ? "PASS" : ((fireStallEv <= 6u) ? "WARN" : "FAIL");
        const char* gWeapon = (emptyDryEv == 0u) ? "PASS" : "FAIL";
        const char* gAim    = (aimMisEv == 0u) ? "PASS" : ((aimMisEv <= 5u) ? "WARN" : "FAIL");

        int worstRank = 0;
        for (const char* g : { gStray, gMulti, gIgn, gSpr, gObj, gStall, gWeapon, gAim }) {
            if (std::strcmp(g, "FAIL") == 0) worstRank = (std::max)(worstRank, 2);
            else if (std::strcmp(g, "WARN") == 0) worstRank = (std::max)(worstRank, 1);
        }
        const char* worstGrade = (worstRank == 2) ? "FAIL" : ((worstRank == 1) ? "WARN" : "PASS");

        char block[2560]{};
        std::snprintf(
            block, sizeof(block),
            "    \"%s\": {\n"
            "      \"policy\": %d,\n"
            "      \"bots\": %u,\n"
            "      \"worstGrade\": \"%s\",\n"
            "      \"offObjOutOfCombatSec\": %.1f,\n"
            "      \"offObjStraySec\": %.1f,\n"
            "      \"offObjStrayShare\": %.4f,\n"
            "      \"offObjStrayGrade\": \"%s\",\n"
            "      \"multiEnemySec\": %.1f,\n"
            "      \"multiEnemyBadPosSec\": %.1f,\n"
            "      \"multiEnemyBadPosShare\": %.4f,\n"
            "      \"multiEnemyPosGrade\": \"%s\",\n"
            "      \"ignoredBetterTargetSec\": %.1f,\n"
            "      \"ignoredBetterTargetEvents\": %u,\n"
            "      \"ignoredBetterTargetGrade\": \"%s\",\n"
            "      \"safeRotateSec\": %.1f,\n"
            "      \"safeRotateSprintSec\": %.1f,\n"
            "      \"safeRotateSprintRatio\": %.4f,\n"
            "      \"safeRotateSprintGrade\": \"%s\",\n"
            "      \"safeObjOppSec\": %.1f,\n"
            "      \"safeObjActiveSec\": %.1f,\n"
            "      \"safeObjNeglectedSec\": %.1f,\n"
            "      \"safeObjInteractRatio\": %.4f,\n"
            "      \"safeObjInteractGrade\": \"%s\",\n"
            "      \"fireStallSec\": %.1f,\n"
            "      \"fireStallEvents\": %u,\n"
            "      \"fireStallGrade\": \"%s\",\n"
            "      \"fireStallByReason\": [%u, %u, %u, %u, %u, %u, %u, %u],\n"
            "      \"emptyDeadEndEvents\": %u,\n"
            "      \"weaponLoopGrade\": \"%s\",\n"
            "      \"proactiveReloads\": %u,\n"
            "      \"swapPriToSec\": %u,\n"
            "      \"swapSecToPri\": %u,\n"
            "      \"aimAuditShots\": %u,\n"
            "      \"aimMismatchEvents\": %u,\n"
            "      \"maxAimYawErrDeg\": %.2f,\n"
            "      \"maxAimPitchErrDeg\": %.2f,\n"
            "      \"aimVisualSyncGrade\": \"%s\"\n"
            "    }%s\n",
            keyName, policyFound, botCnt, worstGrade,
            auditOocSec, straySec, strayShare, gStray,
            multiSec, multiBadSec, multiBadShare, gMulti,
            ignTgtSec, ignTgtEv, gIgn,
            rotSec, rotSprintSec, sprintRatio, gSpr,
            objOpp, objAct, objNeg, objConvRatio, gObj,
            fireStallSec, fireStallEv, gStall,
            fireReason[0], fireReason[1], fireReason[2], fireReason[3],
            fireReason[4], fireReason[5], fireReason[6], fireReason[7],
            emptyDryEv, gWeapon,
            g_proactiveReloads.load(std::memory_order_relaxed),
            g_swapPriToSec.load(std::memory_order_relaxed),
            g_swapSecToPri.load(std::memory_order_relaxed),
            aimShots, aimMisEv, maxYawErr, maxPitchErr, gAim,
            addComma ? "," : "");
        out += block;
    };

    out += "  \"behaviorAudit\": {\n";
    appendBehaviorAudit("overall", 0u, true);
    appendBehaviorAudit("team1", 1u, true);
    appendBehaviorAudit("team2", 2u, false);
    out += "  },\n";

    std::snprintf(
        line, sizeof(line),
        "  \"edgeCaseMetrics\": {\n    \"verticalShots\": %u,\n    \"proneShots\": %u\n  },\n",
        g_verticalShots.load(std::memory_order_relaxed),
        g_proneShots.load(std::memory_order_relaxed));
    out += line;

    {
        const uint32_t escCnt = g_escortSamplesCnt.load(std::memory_order_relaxed);
        const uint32_t escSum = g_escortSamplesSum.load(std::memory_order_relaxed);
        const double avgEsc = (escCnt > 0u) ? (static_cast<double>(escSum) / static_cast<double>(escCnt)) : 0.0;
        std::snprintf(
            line, sizeof(line),
            "  \"tacticalMetrics\": {\n"
            "    \"coverVsCoverKills\": %u,\n"
            "    \"flankedCoverKills\": %u,\n"
            "    \"damageEvents\": %u,\n"
            "    \"damageTuckBacks\": %u,\n"
            "    \"killLineAvoids\": %u,\n"
            "    \"flankBounds\": %u,\n"
            "    \"escortIntercepts\": %u,\n"
            "    \"hackStarts\": %u,\n"
            "    \"hackCompletes\": %u,\n"
            "    \"hackAbortsDmg\": %u,\n"
            "    \"hackAbortsThreat\": %u,\n"
            "    \"avgEscortsNearHacker\": %.2f,\n"
            "    \"antiCampRedirects\": %u,\n"
            "    \"counterPushTargets\": %u,\n"
            "    \"rallyWaveSpawns\": %u,\n"
            "    \"v11OverwatchHolds\": %u,\n"
            "    \"v11AudioSearches\": %u,\n"
            "    \"v11CqbFlankSwitches\": %u,\n"
            "    \"v11MacroGoalsReached\": %u\n"
            "  },\n",
            g_coverVsCoverKills.load(std::memory_order_relaxed),
            g_flankedCoverKills.load(std::memory_order_relaxed),
            g_damageEventsTotal.load(std::memory_order_relaxed),
            g_damageTuckBacks.load(std::memory_order_relaxed),
            g_killLineAvoids.load(std::memory_order_relaxed),
            g_flankBounds.load(std::memory_order_relaxed),
            g_escortIntercepts.load(std::memory_order_relaxed),
            g_hackStarts.load(std::memory_order_relaxed),
            g_hackCompletes.load(std::memory_order_relaxed),
            g_hackAbortsDmg.load(std::memory_order_relaxed),
            g_hackAbortsThreat.load(std::memory_order_relaxed),
            avgEsc,
            g_antiCampRedirects.load(std::memory_order_relaxed),
            g_counterPushTargets.load(std::memory_order_relaxed),
            g_rallyWaveSpawns.load(std::memory_order_relaxed),
            g_v11OverwatchHolds.load(std::memory_order_relaxed),
            g_v11AudioSearches.load(std::memory_order_relaxed),
            g_v11CqbFlankSwitches.load(std::memory_order_relaxed),
            g_v11MacroGoalsReached.load(std::memory_order_relaxed));
        out += line;
    }

    {
        auto computeCluster18m = [&](const std::vector<std::array<float, 3>>& coords) -> uint32_t {
            if (coords.empty()) return 0u;
            uint32_t best = 0u;
            for (size_t a = 0; a < coords.size(); ++a) {
                uint32_t cnt = 0u;
                for (size_t b = 0; b < coords.size(); ++b) {
                    const float dx = coords[a][0] - coords[b][0];
                    const float dy = coords[a][1] - coords[b][1];
                    if ((dx * dx + dy * dy) <= (18.0f * 18.0f)) ++cnt;
                }
                if (cnt > best) best = cnt;
            }
            return best;
        };
        const uint32_t cl1 = computeCluster18m(deathCoordsCopy[1]);
        const uint32_t cl2 = computeCluster18m(deathCoordsCopy[2]);
        auto appendSpawnTeam = [&](const char* keyName, uint32_t tIdx, uint32_t maxCl, bool addComma) {
            const TeamSpawnMetrics& sm = spawnStatsCopy[tIdx];
            const uint32_t totSp = sm.primarySpawns + sm.secondarySpawns;
            const double secShare = (totSp > 0u) ? (static_cast<double>(sm.secondarySpawns) / static_cast<double>(totSp)) : 0.0;
            const double clRatio = (sm.totalDeathsSpatial > 0u) ? (static_cast<double>(maxCl) / static_cast<double>(sm.totalDeathsSpatial)) : 0.0;
            const double baseRatio = (sm.totalDeathsSpatial > 0u) ? (static_cast<double>(sm.nearPrimaryBaseDeaths32m) / static_cast<double>(sm.totalDeathsSpatial)) : 0.0;
            std::snprintf(
                line, sizeof(line),
                "    \"%s\": {\n"
                "      \"primarySpawns\": %u,\n"
                "      \"secondarySpawns\": %u,\n"
                "      \"secondarySpawnShare\": %.4f,\n"
                "      \"antiCampRedirects\": %u,\n"
                "      \"totalDeathsSpatial\": %u,\n"
                "      \"earlyDeaths12s\": %u,\n"
                "      \"nearOwnSpawnDeaths25m\": %u,\n"
                "      \"nearPrimaryBaseDeaths32m\": %u,\n"
                "      \"nearPrimaryBaseRatio\": %.4f,\n"
                "      \"maxDeathCluster18m\": %u,\n"
                "      \"deathClusterRatio\": %.4f\n"
                "    }%s\n",
                keyName,
                sm.primarySpawns, sm.secondarySpawns, secShare, sm.antiCampRedirects,
                sm.totalDeathsSpatial, sm.earlyDeaths12s, sm.nearOwnSpawnDeaths25m,
                sm.nearPrimaryBaseDeaths32m, baseRatio, maxCl, clRatio,
                addComma ? "," : "");
            out += line;
        };
        out += "  \"spawnMetrics\": {\n";
        appendSpawnTeam("team1", 1u, cl1, true);
        appendSpawnTeam("team2", 2u, cl2, false);
        out += "  },\n";
        Core::Logger::Log(
            "AUTOTEST",
            "SPAWN_SUMMARY T1(pri=%u sec=%u antiCamp=%u dTot=%u early12=%u nearBase32=%u cl18=%u) "
            "T2(pri=%u sec=%u antiCamp=%u dTot=%u early12=%u nearBase32=%u cl18=%u)",
            spawnStatsCopy[1].primarySpawns, spawnStatsCopy[1].secondarySpawns, spawnStatsCopy[1].antiCampRedirects,
            spawnStatsCopy[1].totalDeathsSpatial, spawnStatsCopy[1].earlyDeaths12s, spawnStatsCopy[1].nearPrimaryBaseDeaths32m, cl1,
            spawnStatsCopy[2].primarySpawns, spawnStatsCopy[2].secondarySpawns, spawnStatsCopy[2].antiCampRedirects,
            spawnStatsCopy[2].totalDeathsSpatial, spawnStatsCopy[2].earlyDeaths12s, spawnStatsCopy[2].nearPrimaryBaseDeaths32m, cl2);
    }

    out += "  \"anomalies\": [\n";
    for (size_t i = 0; i < anomaliesCopy.size(); ++i) {
        const AnomalyEvent& a = anomaliesCopy[i];
        std::snprintf(
            line, sizeof(line),
            "    { \"kind\": \"%s\", \"botSlot\": %u, \"team\": %u, \"gait\": %u, \"tacState\": %u, \"tMatchSec\": %.2f, \"pos\": [%.2f, %.2f, %.2f], \"hasGoal\": %s, \"goal\": [%.2f, %.2f, %.2f], \"pathLenM\": %.2f, \"netDispM\": %.2f, \"efficiency\": %.3f, \"radiusM\": %.2f, \"cumYawDeg\": %.1f }%s\n",
            a.kind, a.botSlot, a.team, a.gait, a.tacState, a.elapsedMatchSec,
            a.pos[0], a.pos[1], a.pos[2],
            a.hasGoal ? "true" : "false",
            a.goal[0], a.goal[1], a.goal[2],
            a.pathLenM, a.netDispM, a.efficiency, a.radiusM, a.cumYawDeg,
            (i + 1 < anomaliesCopy.size()) ? "," : "");
        out += line;
    }
    out += "  ]\n}\n";

    WriteTextFileAtomic(g_reportPath, out);
    g_finalWritten.store(true, std::memory_order_release);

    // Emit companion spatial replay JSON (<report>_replay.json) for LLM self-evolution analysis
    std::wstring replayPath = g_reportPath;
    const size_t extPos = replayPath.rfind(L".json");
    if (extPos != std::wstring::npos && extPos + 5u == replayPath.size()) {
        replayPath.replace(extPos, 5u, L"_replay.json");
    } else {
        replayPath += L"_replay.json";
    }

    float minX = 1e6f, maxX = -1e6f, minY = 1e6f, maxY = -1e6f, minZ = 1e6f, maxZ = -1e6f;
    bool haveBounds = false;
    auto expandBounds = [&](const float p[3]) {
        if (!haveBounds) {
            minX = maxX = p[0]; minY = maxY = p[1]; minZ = maxZ = p[2];
            haveBounds = true;
        } else {
            if (p[0] < minX) minX = p[0];
            if (p[0] > maxX) maxX = p[0];
            if (p[1] < minY) minY = p[1];
            if (p[1] > maxY) maxY = p[1];
            if (p[2] < minZ) minZ = p[2];
            if (p[2] > maxZ) maxZ = p[2];
        }
    };
    uint32_t highCovCnt = 0u, lowCovCnt = 0u;
    for (const auto& c : coversCopy) {
        expandBounds(c.pos);
        if (c.isHigh != 0u) ++highCovCnt;
        else                ++lowCovCnt;
    }
    for (const auto& t : trajsCopy) {
        expandBounds(t.pos);
    }
    if (!haveBounds) {
        minX = maxX = minY = maxY = minZ = maxZ = 0.0f;
    }

    struct HotspotBin {
        int gx = 0;
        int gy = 0;
        uint32_t deaths = 0;
        uint32_t deathsT1 = 0;
        uint32_t deathsT2 = 0;
        uint32_t openDeaths = 0;
        uint32_t coverDeaths = 0;
        double sumX = 0.0, sumY = 0.0, sumZ = 0.0;
        uint32_t nearbyCovers = 0;
        float distToObjM = 999.0f;
    };
    std::vector<HotspotBin> bins;
    for (const auto& ke : killsCopy) {
        if (ke.victimSlot == 0u) continue;
        const int gx = static_cast<int>(std::floor(ke.victimPos[0] / 8.0f));
        const int gy = static_cast<int>(std::floor(ke.victimPos[1] / 8.0f));
        HotspotBin* targetBin = nullptr;
        for (auto& hb : bins) {
            if (hb.gx == gx && hb.gy == gy) {
                targetBin = &hb;
                break;
            }
        }
        if (!targetBin) {
            bins.push_back(HotspotBin{ gx, gy });
            targetBin = &bins.back();
        }
        targetBin->deaths++;
        if (ke.victimTeam == 1u) targetBin->deathsT1++;
        else if (ke.victimTeam == 2u) targetBin->deathsT2++;
        if (ke.victimInCover) targetBin->coverDeaths++;
        else                  targetBin->openDeaths++;
        targetBin->sumX += ke.victimPos[0];
        targetBin->sumY += ke.victimPos[1];
        targetBin->sumZ += ke.victimPos[2];
    }
    for (auto& hb : bins) {
        const float cx = static_cast<float>(hb.sumX / static_cast<double>(hb.deaths));
        const float cy = static_cast<float>(hb.sumY / static_cast<double>(hb.deaths));
        uint32_t nearC = 0u;
        for (const auto& c : coversCopy) {
            const float dx = c.pos[0] - cx;
            const float dy = c.pos[1] - cy;
            if ((dx * dx + dy * dy) <= (10.0f * 10.0f)) ++nearC;
        }
        hb.nearbyCovers = nearC;
        if (hasObjPosCopy) {
            const float odx = objPosCopy[0] - cx;
            const float ody = objPosCopy[1] - cy;
            hb.distToObjM = std::sqrt(odx * odx + ody * ody);
        }
    }
    std::sort(bins.begin(), bins.end(), [](const HotspotBin& a, const HotspotBin& b) {
        return a.deaths > b.deaths;
    });
    if (bins.size() > 24u) bins.resize(24u);

    std::string rOut;
    rOut.reserve(65536);
    std::snprintf(
        line, sizeof(line),
        "{\n"
        "  \"terrainSummary\": {\n"
        "    \"bounds\": { \"minX\": %.2f, \"maxX\": %.2f, \"minY\": %.2f, \"maxY\": %.2f, \"minZ\": %.2f, \"maxZ\": %.2f },\n"
        "    \"coverNodeCount\": %zu,\n"
        "    \"highCoverCount\": %u,\n"
        "    \"lowCoverCount\": %u,\n"
        "    \"hasObjPos\": %s,\n"
        "    \"objPos\": [%.2f, %.2f, %.2f]\n"
        "  },\n",
        minX, maxX, minY, maxY, minZ, maxZ,
        coversCopy.size(), highCovCnt, lowCovCnt,
        hasObjPosCopy ? "true" : "false", objPosCopy[0], objPosCopy[1], objPosCopy[2]);
    rOut += line;

    rOut += "  \"deathHotspots\": [\n";
    for (size_t h = 0; h < bins.size(); ++h) {
        const auto& hb = bins[h];
        const float cx = static_cast<float>(hb.sumX / static_cast<double>(hb.deaths));
        const float cy = static_cast<float>(hb.sumY / static_cast<double>(hb.deaths));
        const float cz = static_cast<float>(hb.sumZ / static_cast<double>(hb.deaths));
        std::snprintf(
            line, sizeof(line),
            "    { \"center\": [%.2f, %.2f, %.2f], \"deaths\": %u, \"deathsT1\": %u, \"deathsT2\": %u, \"openDeaths\": %u, \"coverDeaths\": %u, \"nearbyCovers10m\": %u, \"distToObjM\": %.1f }%s\n",
            cx, cy, cz, hb.deaths, hb.deathsT1, hb.deathsT2, hb.openDeaths, hb.coverDeaths,
            hb.nearbyCovers, hb.distToObjM, (h + 1 < bins.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ],\n";

    rOut += "  \"coverNodes\": [\n";
    for (size_t c = 0; c < coversCopy.size(); ++c) {
        const auto& cn = coversCopy[c];
        std::snprintf(
            line, sizeof(line),
            "    { \"id\": %u, \"pos\": [%.2f, %.2f, %.2f], \"outN\": [%.2f, %.2f], \"isHigh\": %u, \"usedTicks\": %u, \"killsFrom\": %u, \"deathsNear\": %u }%s\n",
            cn.id, cn.pos[0], cn.pos[1], cn.pos[2], cn.outNormal[0], cn.outNormal[1],
            static_cast<uint32_t>(cn.isHigh), cn.usedTicks, cn.killsFrom, cn.deathsNear,
            (c + 1 < coversCopy.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ],\n";

    rOut += "  \"killEvents\": [\n";
    for (size_t k = 0; k < killsCopy.size(); ++k) {
        const auto& ke = killsCopy[k];
        std::snprintf(
            line, sizeof(line),
            "    { \"t\": %.1f, \"kSlot\": %u, \"kTeam\": %u, \"kPol\": %u, \"kCls\": %u, \"kVar\": %s, \"kPos\": [%.1f, %.1f, %.1f], \"kPost\": %u, \"kCov\": %u, \"vSlot\": %u, \"vTeam\": %u, \"vPol\": %u, \"vCls\": %u, \"vPos\": [%.1f, %.1f, %.1f], \"vInCov\": %s, \"vCov\": %u, \"vCovH\": %u, \"atkAng\": %.1f, \"vTac\": %u, \"vAliveS\": %.1f, \"vNearCovM\": %.1f, \"distM\": %.1f, \"dz\": %.1f, \"distObjM\": %.1f }%s\n",
            ke.tMatchSec, ke.killerSlot, ke.killerTeam, ke.killerPolicy, ke.killerCls,
            ke.killerVar ? "true" : "false",
            ke.killerPos[0], ke.killerPos[1], ke.killerPos[2], ke.killerPosture, ke.killerCoverId,
            ke.victimSlot, ke.victimTeam, ke.victimPolicy, ke.victimCls,
            ke.victimPos[0], ke.victimPos[1], ke.victimPos[2],
            ke.victimInCover ? "true" : "false", ke.victimCoverId,
            static_cast<uint32_t>(ke.victimCoverIsHigh), ke.attackAngleDeg,
            ke.victimTac, ke.victimTimeAliveSec,
            ke.victimNearestCoverM, ke.distM, ke.dz, ke.distToObjM,
            (k + 1 < killsCopy.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ],\n";

    rOut += "  \"throwEvents\": [\n";
    for (size_t th = 0; th < throwsCopy.size(); ++th) {
        const auto& te = throwsCopy[th];
        std::snprintf(
            line, sizeof(line),
            "    { \"t\": %.1f, \"slot\": %u, \"team\": %u, \"cls\": %u, \"var\": %s, \"reason\": \"%s\", \"from\": [%.1f, %.1f, %.1f], \"target\": [%.1f, %.1f, %.1f], \"distM\": %.1f }%s\n",
            te.tMatchSec, te.slot, te.team, te.cls, te.isVariant ? "true" : "false", te.reason,
            te.fromPos[0], te.fromPos[1], te.fromPos[2],
            te.targetPos[0], te.targetPos[1], te.targetPos[2], te.distM,
            (th + 1 < throwsCopy.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ],\n";

    rOut += "  \"trajectories\": [\n";
    for (size_t tr = 0; tr < trajsCopy.size(); ++tr) {
        const auto& s = trajsCopy[tr];
        std::snprintf(
            line, sizeof(line),
            "    { \"t\": %.1f, \"slot\": %u, \"team\": %u, \"pol\": %u, \"cls\": %u, \"var\": %s, \"thr\": %u, \"tac\": %u, \"cov\": %s, \"covId\": %u, \"hp\": %.0f, \"pos\": [%.1f, %.1f, %.1f] }%s\n",
            s.tMatchSec, s.slot, s.team, s.policy, s.cls, s.isVariant ? "true" : "false",
            s.throwLeft, s.tacState, s.inCover ? "true" : "false", s.coverId, s.hp,
            s.pos[0], s.pos[1], s.pos[2], (tr + 1 < trajsCopy.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ],\n";

    rOut += "  \"damageEvents\": [\n";
    for (size_t di = 0; di < damagesCopy.size(); ++di) {
        const auto& de = damagesCopy[di];
        std::snprintf(
            line, sizeof(line),
            "    { \"t\": %.1f, \"slot\": %u, \"team\": %u, \"pol\": %u, \"dmg\": %.1f, \"hp\": %.1f, \"inCov\": %s, \"covId\": %u, \"tac\": %u, \"tuck\": %s, \"pos\": [%.1f, %.1f, %.1f] }%s\n",
            de.tMatchSec, de.slot, de.team, de.policy, de.dmg, de.hpAfter,
            de.inCover ? "true" : "false", de.coverId, de.tacState,
            de.retreated ? "true" : "false", de.pos[0], de.pos[1], de.pos[2],
            (di + 1 < damagesCopy.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ],\n";

    rOut += "  \"objectiveEvents\": [\n";
    for (size_t oi = 0; oi < objEventsCopy.size(); ++oi) {
        const auto& oe = objEventsCopy[oi];
        std::snprintf(
            line, sizeof(line),
            "    { \"t\": %.1f, \"slot\": %u, \"team\": %u, \"pol\": %u, \"kind\": \"%s\", \"prog\": %u, \"escorts\": %u, \"pos\": [%.1f, %.1f, %.1f] }%s\n",
            oe.tMatchSec, oe.slot, oe.team, oe.policy, oe.kind, oe.prog, oe.escortsNear,
            oe.pos[0], oe.pos[1], oe.pos[2],
            (oi + 1 < objEventsCopy.size()) ? "," : "");
        rOut += line;
    }
    rOut += "  ]\n}\n";

    WriteTextFileAtomic(replayPath, rOut);
}

LONG WINAPI FatalExceptionFilter(EXCEPTION_POINTERS* ep) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || g_crashDetected.exchange(true, std::memory_order_acq_rel)) {
        return g_prevUef ? g_prevUef(ep) : EXCEPTION_CONTINUE_SEARCH;
    }

    const uint32_t code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0u;
    const uintptr_t addr = (ep && ep->ExceptionRecord)
        ? reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress)
        : 0u;
    g_crashCode.store(code, std::memory_order_relaxed);

    HMODULE mod = nullptr;
    if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(addr), &mod) && mod) {
        wchar_t modPath[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(mod, modPath, MAX_PATH);
        const wchar_t* baseName = modPath;
        for (DWORD k = 0; k < len; ++k) {
            if (modPath[k] == L'\\' || modPath[k] == L'/') baseName = &modPath[k + 1];
        }
        std::snprintf(g_crashModule, sizeof(g_crashModule), "%ls", baseName);
        g_crashRva.store(addr - reinterpret_cast<uintptr_t>(mod), std::memory_order_relaxed);
    } else {
        std::snprintf(g_crashModule, sizeof(g_crashModule), "unknown");
        g_crashRva.store(addr, std::memory_order_relaxed);
    }

    Core::Logger::Log("AUTOTEST", "FATAL CRASH exc=0x%08X at %s+0x%08X",
                      code, g_crashModule, static_cast<uint32_t>(g_crashRva.load(std::memory_order_relaxed)));
    Core::Logger::Flush();
    g_finished.store(true, std::memory_order_release);
    WriteFinalReportInternal(GetTickCount64());
    WriteLiveStateSnapshot(GetTickCount64());

    if (g_cfg.autoTestExitOnFinish) {
        TerminateProcess(GetCurrentProcess(), 2u);
    }
    return g_prevUef ? g_prevUef(ep) : EXCEPTION_CONTINUE_SEARCH;
}

DWORD WINAPI WatchdogProc(LPVOID) {
    uint32_t tickDiv = 0;
    while (!g_shuttingDown.load(std::memory_order_acquire)) {
        if (WaitForSingleObject(g_watchdogStopEvent, 50) == WAIT_OBJECT_0) {
            break;
        }
        const ULONGLONG nowMs = GetTickCount64();
        PollKeyCommandFile(nowMs);
        PollShotCommandFile();
        PollLiveCommandFile(nowMs);

        if ((tickDiv++ % 10u) != 0u) {
            continue;
        }

        const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_acquire);
        const uint32_t mState = g_matchState.load(std::memory_order_relaxed);
        static ULONGLONG s_leftActiveMatchSinceMs = 0ull;
        if (mStart == 0 || mState == 7u) {
            s_leftActiveMatchSinceMs = 0ull;
        } else if (s_leftActiveMatchSinceMs == 0ull) {
            s_leftActiveMatchSinceMs = nowMs;
        }

        if (!g_finished.load(std::memory_order_acquire)) {
            if (mStart > 0 && mState != 7u && (nowMs - mStart) >= 20000ull &&
                s_leftActiveMatchSinceMs != 0ull && (nowMs - s_leftActiveMatchSinceMs) >= 2500ull) {
                g_finished.store(true, std::memory_order_release);
                WriteFinalReportInternal(nowMs);
                Core::Logger::Log("AUTOTEST", "Match ended naturally (matchState=%u at t=%.1fs) -> verdict=%s (%s)",
                                  mState, static_cast<double>(nowMs - mStart) * 0.001, g_verdict, g_verdictReason);
                Core::Logger::Flush();
                if (g_cfg.autoTestExitOnFinish) {
                    g_exitRequested.store(true, std::memory_order_release);
                }
            } else if (mStart > 0 && mState == 7u) {
                const ULONGLONG lastTick = g_lastMainTickMs.load(std::memory_order_acquire);
                if (lastTick > 0 && nowMs >= lastTick && (nowMs - lastTick) >= g_cfg.autoTestWatchdogStallMs) {
                    g_stallDetected.store(true, std::memory_order_release);
                    g_finished.store(true, std::memory_order_release);
                    Core::Logger::Log("AUTOTEST", "STALL detected: no AI_NetworkManager tick for %llu ms",
                                      nowMs - lastTick);
                    Core::Logger::Flush();
                    WriteFinalReportInternal(nowMs);
                    if (g_cfg.autoTestExitOnFinish) {
                        g_exitRequested.store(true, std::memory_order_release);
                    }
                } else if (!g_sandboxMode.load(std::memory_order_relaxed) &&
                           (nowMs - mStart) >= static_cast<ULONGLONG>(g_cfg.autoTestDurationSec) * 1000ull) {
                    g_finished.store(true, std::memory_order_release);
                    WriteFinalReportInternal(nowMs);
                    Core::Logger::Log("AUTOTEST", "Test duration %us complete -> verdict=%s (%s)",
                                      g_cfg.autoTestDurationSec, g_verdict, g_verdictReason);
                    Core::Logger::Flush();
                    if (g_cfg.autoTestExitOnFinish) {
                        g_exitRequested.store(true, std::memory_order_release);
                    }
                }
            } else if (mStart == 0 && (nowMs - g_initMs) >= static_cast<ULONGLONG>(g_cfg.autoTestStartupTimeoutSec) * 1000ull) {
                g_timeoutDetected.store(true, std::memory_order_release);
                g_finished.store(true, std::memory_order_release);
                Core::Logger::Log("AUTOTEST", "Startup TIMEOUT after %us (last matchState=%u)",
                                  g_cfg.autoTestStartupTimeoutSec, mState);
                Core::Logger::Flush();
                WriteFinalReportInternal(nowMs);
                if (g_cfg.autoTestExitOnFinish) {
                    g_exitRequested.store(true, std::memory_order_release);
                }
            }
        }

        WriteLiveStateSnapshot(nowMs);
    }
    return 0;
}

} // namespace

bool IsEnabled() noexcept {
    return g_enabled.load(std::memory_order_acquire);
}

bool IsNullRenderRequested() noexcept {
    return g_enabled.load(std::memory_order_acquire) &&
           g_nullRenderReq.load(std::memory_order_acquire);
}

bool IsSandboxKeepAliveActive() noexcept {
    return g_enabled.load(std::memory_order_acquire) &&
           g_keepMatchAlive.load(std::memory_order_acquire);
}

uint8_t GetEffectiveTeamPolicy(uint32_t team, uint8_t fallbackPolicy) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return fallbackPolicy;
    if (team == 1u) return static_cast<uint8_t>(g_livePolicyT1.load(std::memory_order_relaxed));
    if (team == 2u) return static_cast<uint8_t>(g_livePolicyT2.load(std::memory_order_relaxed));
    return fallbackPolicy;
}

bool ConsumeBrainReloadRequest() noexcept {
    return g_brainReloadReq.exchange(false, std::memory_order_acq_rel);
}

void SetBrainReloadStatus(uint32_t reloadCount, bool externalDllLoaded) noexcept {
    g_brainReloadCount.store(reloadCount, std::memory_order_release);
    g_brainExternalDll.store(externalDllLoaded, std::memory_order_release);
}

void Init(const Core::Config& cfg, const std::wstring& gameRoot, uintptr_t exeBase) noexcept {
    g_cfg = cfg;
    g_exeBase = exeBase;
    g_nullRenderReq.store(cfg.autoTestNullRender, std::memory_order_release);
    if (!cfg.autoTestEnabled) {
        g_enabled.store(false, std::memory_order_release);
        return;
    }

    g_shuttingDown.store(false, std::memory_order_release);
    g_finished.store(false, std::memory_order_release);
    g_exitRequested.store(false, std::memory_order_release);
    g_finalWritten.store(false, std::memory_order_release);
    g_crashDetected.store(false, std::memory_order_release);
    g_stallDetected.store(false, std::memory_order_release);
    g_timeoutDetected.store(false, std::memory_order_release);
    g_matchStartMs.store(0, std::memory_order_release);
    g_windowStartMs.store(0, std::memory_order_release);
    g_lastMainTickMs.store(0, std::memory_order_release);
    g_sandboxMode.store(cfg.autoTestSandbox, std::memory_order_release);
    g_keepMatchAlive.store(cfg.autoTestSandbox, std::memory_order_release);
    g_proactiveReloads.store(0u, std::memory_order_release);
    g_swapPriToSec.store(0u, std::memory_order_release);
    g_swapSecToPri.store(0u, std::memory_order_release);
    g_livePolicyT1.store(cfg.autoTestTeam1Policy, std::memory_order_release);
    g_livePolicyT2.store(cfg.autoTestTeam2Policy, std::memory_order_release);
    g_brainReloadReq.store(false, std::memory_order_release);
    g_brainReloadCount.store(0u, std::memory_order_release);
    g_brainExternalDll.store(false, std::memory_order_release);
    g_lastLiveCmdSeq = 0;
    g_inHostedLobby.store(false, std::memory_order_release);
    g_everEnteredLobby.store(false, std::memory_order_release);
    g_lobbyBotsCur.store(0, std::memory_order_release);
    g_lobbyBotsPeak.store(0, std::memory_order_release);
    g_initMs = GetTickCount64();

    g_reportPath = ResolveOutputPath(gameRoot, cfg.autoTestReportFile);
    g_liveStatePath = ResolveOutputPath(gameRoot, cfg.autoTestLiveStateFile);
    g_keyCmdPath = gameRoot + L"GRFS_AutoTest_KeyCmd.txt";
    g_shotCmdPath = gameRoot + L"GRFS_AutoTest_ShotCmd.txt";
    g_liveCmdPath = gameRoot + L"GRFS_AutoTest_LiveCmd.txt";
    g_lastKeyCmdSeq = 0;
    g_lastShotCmdSeq = 0;
    g_shotPending.store(false, std::memory_order_release);
    g_menuScreen.store(0xFFFFFFFFu, std::memory_order_release);
    g_menuReason.store(0u, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        std::memset(g_bots, 0, sizeof(g_bots));
        g_anomalies.clear();
        g_coverCatalog.clear();
        g_trajSamples.clear();
        g_killEvents.clear();
        g_throwEvents.clear();
        g_damageEvents.clear();
        g_objEvents.clear();
        g_lastObjPos[0] = g_lastObjPos[1] = g_lastObjPos[2] = 0.0f;
        g_hasLastObjPos = false;
        g_objWinSec = 0.0;
        g_completedObjEnt = 0u;
        std::memset(g_teamSpawnStats, 0, sizeof(g_teamSpawnStats));
        std::memset(g_teamSafeObjOppSec, 0, sizeof(g_teamSafeObjOppSec));
        std::memset(g_teamSafeObjActiveSec, 0, sizeof(g_teamSafeObjActiveSec));
        std::memset(g_teamSafeObjNeglectedSec, 0, sizeof(g_teamSafeObjNeglectedSec));
        g_teamDeathCoords[0].clear();
        g_teamDeathCoords[1].clear();
        g_teamDeathCoords[2].clear();
        std::snprintf(g_verdict, sizeof(g_verdict), "RUNNING");
        std::snprintf(g_verdictReason, sizeof(g_verdictReason), "Waiting for matchState==7");
    }
    g_objHacksT1.store(0u, std::memory_order_release);
    g_objHacksT2.store(0u, std::memory_order_release);
    g_objWinnerTeam.store(0u, std::memory_order_release);
    g_objWinnerPolicy.store(-1, std::memory_order_release);
    g_verticalShots.store(0u, std::memory_order_release);
    g_proneShots.store(0u, std::memory_order_release);
    g_coverVsCoverKills.store(0u, std::memory_order_release);
    g_flankedCoverKills.store(0u, std::memory_order_release);
    g_damageEventsTotal.store(0u, std::memory_order_release);
    g_damageTuckBacks.store(0u, std::memory_order_release);
    g_killLineAvoids.store(0u, std::memory_order_release);
    g_flankBounds.store(0u, std::memory_order_release);
    g_escortIntercepts.store(0u, std::memory_order_release);
    g_hackStarts.store(0u, std::memory_order_release);
    g_hackCompletes.store(0u, std::memory_order_release);
    g_hackAbortsDmg.store(0u, std::memory_order_release);
    g_hackAbortsThreat.store(0u, std::memory_order_release);
    g_escortSamplesSum.store(0u, std::memory_order_release);
    g_escortSamplesCnt.store(0u, std::memory_order_release);
    g_antiCampRedirects.store(0u, std::memory_order_release);
    g_counterPushTargets.store(0u, std::memory_order_release);
    g_rallyWaveSpawns.store(0u, std::memory_order_release);
    g_v11OverwatchHolds.store(0u, std::memory_order_release);
    g_v11AudioSearches.store(0u, std::memory_order_release);
    g_v11CqbFlankSwitches.store(0u, std::memory_order_release);
    g_v11MacroGoalsReached.store(0u, std::memory_order_release);
    g_proactiveReloads.store(0u, std::memory_order_release);
    g_swapPriToSec.store(0u, std::memory_order_release);
    g_swapSecToPri.store(0u, std::memory_order_release);

    auto readEnvBool = [](const wchar_t* name, bool defaultVal) noexcept -> bool {
        wchar_t val[32]{};
        const DWORD n = GetEnvironmentVariableW(name, val, static_cast<DWORD>(sizeof(val) / sizeof(val[0])));
        if (n == 0u || n >= 32u) return defaultVal;
        if (val[0] == L'0' || val[0] == L'f' || val[0] == L'F' || val[0] == L'n' || val[0] == L'N') return false;
        if (val[0] == L'1' || val[0] == L't' || val[0] == L'T' || val[0] == L'y' || val[0] == L'Y') return true;
        return defaultVal;
    };
    g_skipIntroBik.store(readEnvBool(L"GRFS_AUTOTEST_SKIP_INTRO", true), std::memory_order_release);
    g_spoofFocus.store(readEnvBool(L"GRFS_AUTOTEST_SPOOF_FOCUS", false), std::memory_order_release);
    {
        uint32_t scen = 0u;
        wchar_t val[32]{};
        const DWORD n = GetEnvironmentVariableW(L"GRFS_AUTOTEST_OBJ_SCENARIO", val, 32u);
        if (n > 0u && n < 32u) {
            scen = static_cast<uint32_t>(std::wcstoul(val, nullptr, 10));
        }
        g_objScenario.store(scen, std::memory_order_release);
    }
    g_firstHackDone.store(false, std::memory_order_release);
    g_firstHackTeam.store(0u, std::memory_order_release);
    g_firstHackObjEnt.store(0u, std::memory_order_release);
    g_firstHackMs.store(0ull, std::memory_order_release);
    g_hackCompleteCount.store(0u, std::memory_order_release);
    g_scenario2Flipped.store(false, std::memory_order_release);

    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    g_prevUef = SetUnhandledExceptionFilter(&FatalExceptionFilter);
    InstallBinkIntroSkipHook(exeBase);
    InstallFocusSpoofHooks(exeBase);
    g_enabled.store(true, std::memory_order_release);

    g_watchdogStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_watchdogStopEvent) {
        g_watchdogThread = CreateThread(nullptr, 0, &WatchdogProc, nullptr, 0, nullptr);
    }

    Core::Logger::Log("AUTOTEST",
                      "Initialized (nullRender=%d autoDeploy=%d exit=%d bots=%u+%u dur=%us startupTimeout=%us)",
                      cfg.autoTestNullRender ? 1 : 0,
                      cfg.autoTestAutoDeploy ? 1 : 0,
                      cfg.autoTestExitOnFinish ? 1 : 0,
                      cfg.autoTestEnemyBots,
                      cfg.autoTestAllyBots,
                      cfg.autoTestDurationSec,
                      cfg.autoTestStartupTimeoutSec);
    Core::Logger::Flush();
    WriteLiveStateSnapshot(g_initMs);
}

void Shutdown() noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) {
        return;
    }

    g_shuttingDown.store(true, std::memory_order_release);
    if (g_watchdogStopEvent) {
        SetEvent(g_watchdogStopEvent);
    }
    if (g_watchdogThread) {
        WaitForSingleObject(g_watchdogThread, 2000);
        CloseHandle(g_watchdogThread);
        g_watchdogThread = nullptr;
    }
    if (g_watchdogStopEvent) {
        CloseHandle(g_watchdogStopEvent);
        g_watchdogStopEvent = nullptr;
    }

    if (g_ctxVtable) {
        if (g_origDrawIndexed)          WritePtrSlot(&g_ctxVtable[12], reinterpret_cast<void*>(g_origDrawIndexed), nullptr);
        if (g_origDraw)                 WritePtrSlot(&g_ctxVtable[13], reinterpret_cast<void*>(g_origDraw), nullptr);
        if (g_origDrawIndexedInstanced) WritePtrSlot(&g_ctxVtable[20], reinterpret_cast<void*>(g_origDrawIndexedInstanced), nullptr);
        if (g_origDrawInstanced)        WritePtrSlot(&g_ctxVtable[21], reinterpret_cast<void*>(g_origDrawInstanced), nullptr);
        g_ctxVtable = nullptr;
    }
    if (g_scVtable && g_origPresent) {
        WritePtrSlot(&g_scVtable[8], reinterpret_cast<void*>(g_origPresent), nullptr);
        g_scVtable = nullptr;
    }
    g_nullRenderAttached.store(false, std::memory_order_release);

    for (size_t i = 0; i < 2; ++i) {
        if (g_diHooks[i].vtable) {
            if (g_diHooks[i].origState) WritePtrSlot(&g_diHooks[i].vtable[9], reinterpret_cast<void*>(g_diHooks[i].origState), nullptr);
            if (g_diHooks[i].origData)  WritePtrSlot(&g_diHooks[i].vtable[10], reinterpret_cast<void*>(g_diHooks[i].origData), nullptr);
            g_diHooks[i] = DiVtableHook{};
        }
    }
    g_diAttached.store(false, std::memory_order_release);
    RemoveFocusSpoofHooks();
    RemoveBinkIntroSkipHook();

    if (!g_finalWritten.load(std::memory_order_acquire)) {
        WriteFinalReportInternal(GetTickCount64());
    }
    if (g_prevUef) {
        SetUnhandledExceptionFilter(g_prevUef);
        g_prevUef = nullptr;
    }
    g_enabled.store(false, std::memory_order_release);
}

bool TryAttachNullRender(uintptr_t exeBase) noexcept {
    if (!IsNullRenderRequested() || g_nullRenderAttached.load(std::memory_order_acquire)) {
        return g_nullRenderAttached.load(std::memory_order_acquire);
    }
    if (!exeBase) return false;

    const uintptr_t dxutPtrAddr =
        (exeBase - Game::Dx11Va::kPreferredBase) + Game::Dx11Va::kDxutStatePtr;
    uintptr_t dxutState = 0;
    if (!Core::SafeRead(dxutPtrAddr, dxutState) || !dxutState) {
        return false;
    }

    uintptr_t ctxAddr = 0;
    uintptr_t scAddr = 0;
    if (!Core::SafeRead(dxutState + Game::DxutOff::kD3D11Context, ctxAddr) || !ctxAddr ||
        !Core::SafeRead(dxutState + Game::DxutOff::kDXGISwapChain, scAddr) || !scAddr) {
        return false;
    }

    uintptr_t ctxVtAddr = 0;
    uintptr_t scVtAddr = 0;
    if (!Core::SafeRead(ctxAddr, ctxVtAddr) || !ctxVtAddr ||
        !Core::SafeRead(scAddr, scVtAddr) || !scVtAddr) {
        return false;
    }

    void** ctxVt = reinterpret_cast<void**>(ctxVtAddr);
    void** scVt = reinterpret_cast<void**>(scVtAddr);

    void* pDrawIdx = nullptr;
    void* pDraw = nullptr;
    void* pDrawIdxInst = nullptr;
    void* pDrawInst = nullptr;
    void* pPresent = nullptr;
    if (!Core::SafeRead(reinterpret_cast<uintptr_t>(&ctxVt[12]), pDrawIdx) ||
        !Core::SafeRead(reinterpret_cast<uintptr_t>(&ctxVt[13]), pDraw) ||
        !Core::SafeRead(reinterpret_cast<uintptr_t>(&ctxVt[20]), pDrawIdxInst) ||
        !Core::SafeRead(reinterpret_cast<uintptr_t>(&ctxVt[21]), pDrawInst) ||
        !Core::SafeRead(reinterpret_cast<uintptr_t>(&scVt[8]), pPresent)) {
        return false;
    }
    if (!IsLikelyCodePtr(pDrawIdx) || !IsLikelyCodePtr(pDraw) || !IsLikelyCodePtr(pPresent)) {
        return false;
    }

    void* oldDrawIdx = nullptr;
    void* oldDraw = nullptr;
    void* oldDrawIdxInst = nullptr;
    void* oldDrawInst = nullptr;
    void* oldPresent = nullptr;
    if (!WritePtrSlot(&ctxVt[12], reinterpret_cast<void*>(&HookedDrawIndexed), &oldDrawIdx) ||
        !WritePtrSlot(&ctxVt[13], reinterpret_cast<void*>(&HookedDraw), &oldDraw) ||
        !WritePtrSlot(&ctxVt[20], reinterpret_cast<void*>(&HookedDrawIndexedInstanced), &oldDrawIdxInst) ||
        !WritePtrSlot(&ctxVt[21], reinterpret_cast<void*>(&HookedDrawInstanced), &oldDrawInst) ||
        !WritePtrSlot(&scVt[8],  reinterpret_cast<void*>(&HookedNullRenderPresent), &oldPresent)) {
        return false;
    }

    g_ctxVtable = ctxVt;
    g_scVtable = scVt;
    g_origDrawIndexed = reinterpret_cast<DrawIndexedFn>(oldDrawIdx);
    g_origDraw = reinterpret_cast<DrawFn>(oldDraw);
    g_origDrawIndexedInstanced = reinterpret_cast<DrawIndexedInstancedFn>(oldDrawIdxInst);
    g_origDrawInstanced = reinterpret_cast<DrawInstancedFn>(oldDrawInst);
    g_origPresent = reinterpret_cast<PresentFn>(oldPresent);
    g_nullRenderAttached.store(true, std::memory_order_release);

    HWND hwnd = nullptr;
    if (Core::SafeRead(dxutState + Game::DxutOff::kHwndFocus, hwnd) && hwnd) {
        g_hwnd.store(hwnd, std::memory_order_relaxed);
        if (!g_minimizedOnce.exchange(true, std::memory_order_acq_rel)) {
            ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        }
    }

    Core::Logger::Log("AUTOTEST", "NullRender attached (D3D11 Draw* stubbed + Present throttled, hwnd=0x%08X)",
                      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)));
    Core::Logger::Flush();
    return true;
}

bool TryAttachDirectInputInjector() noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || g_diAttached.load(std::memory_order_acquire)) {
        return g_diAttached.load(std::memory_order_acquire);
    }

    HMODULE hDi = GetModuleHandleW(L"dinput8.dll");
    if (!hDi) {
        hDi = LoadLibraryW(L"dinput8.dll");
    }
    if (!hDi) return false;

    auto pCreate = reinterpret_cast<DiCreateFn>(GetProcAddress(hDi, "DirectInput8Create"));
    if (!pCreate) return false;

    static constexpr GUID kSysKeyboard = { 0x6F1D2B61u, 0xD5A0u, 0x11CFu, { 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00 } };
    static constexpr GUID kIidDi8W     = { 0xBF798031u, 0x483Au, 0x4DA2u, { 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00 } };
    static constexpr GUID kIidDi8A     = { 0xBF798030u, 0x483Au, 0x4DA2u, { 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00 } };

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    size_t hookCount = 0;

    auto hookForIid = [&](const GUID& iid) {
        if (hookCount >= 2u) return;
        void* pDi = nullptr;
        if (FAILED(pCreate(hInst, 0x0800u, iid, &pDi, nullptr)) || !pDi) {
            return;
        }
        void** diVt = *reinterpret_cast<void***>(pDi);
        auto createDev = reinterpret_cast<DiCreateDeviceFn>(diVt[3]);
        auto relDi = reinterpret_cast<ComReleaseFn>(diVt[2]);

        void* pDev = nullptr;
        if (createDev && SUCCEEDED(createDev(pDi, &kSysKeyboard, &pDev, nullptr)) && pDev) {
            void** devVt = *reinterpret_cast<void***>(pDev);
            auto relDev = reinterpret_cast<ComReleaseFn>(devVt[2]);
            bool dup = false;
            for (size_t k = 0; k < hookCount; ++k) {
                if (g_diHooks[k].vtable == devVt) {
                    dup = true;
                    break;
                }
            }
            if (!dup && IsLikelyCodePtr(devVt[9]) && IsLikelyCodePtr(devVt[10])) {
                void* origS = nullptr;
                void* origD = nullptr;
                void* hookS = (hookCount == 0u) ? reinterpret_cast<void*>(&HookedDiGetDeviceState<0>)
                                                : reinterpret_cast<void*>(&HookedDiGetDeviceState<1>);
                void* hookD = (hookCount == 0u) ? reinterpret_cast<void*>(&HookedDiGetDeviceData<0>)
                                                : reinterpret_cast<void*>(&HookedDiGetDeviceData<1>);
                if (WritePtrSlot(&devVt[9], hookS, &origS) &&
                    WritePtrSlot(&devVt[10], hookD, &origD)) {
                    g_diHooks[hookCount].vtable = devVt;
                    g_diHooks[hookCount].origState = reinterpret_cast<DiGetStateFn>(origS);
                    g_diHooks[hookCount].origData = reinterpret_cast<DiGetDataFn>(origD);
                    ++hookCount;
                } else if (origS) {
                    WritePtrSlot(&devVt[9], origS, nullptr);
                }
            }
            if (relDev) relDev(pDev);
        }
        if (relDi) relDi(pDi);
    };

    hookForIid(kIidDi8W);
    hookForIid(kIidDi8A);

    if (hookCount > 0u) {
        g_diAttached.store(true, std::memory_order_release);
        Core::Logger::Log("AUTOTEST", "DirectInput injector attached (%zu unique keyboard vtable(s) hooked)", hookCount);
        Core::Logger::Flush();
    }
    return g_diAttached.load(std::memory_order_acquire);
}

void OnPresent(void* pSwapChain) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || !pSwapChain) return;
    if (!g_shotPending.exchange(false, std::memory_order_acq_rel)) return;

    std::wstring outPath;
    {
        std::lock_guard<std::mutex> lock(g_shotMu);
        outPath = g_shotOutPath;
    }
    if (outPath.empty()) return;

    auto* sc = static_cast<IDXGISwapChain*>(pSwapChain);
    ID3D11Texture2D* backBuf = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&backBuf))) || !backBuf) {
        return;
    }

    D3D11_TEXTURE2D_DESC desc{};
    backBuf->GetDesc(&desc);

    ID3D11Device* dev = nullptr;
    backBuf->GetDevice(&dev);
    if (!dev) {
        backBuf->Release();
        return;
    }
    ID3D11DeviceContext* ctx = nullptr;
    dev->GetImmediateContext(&ctx);
    if (!ctx) {
        dev->Release();
        backBuf->Release();
        return;
    }

    ID3D11Texture2D* srcTex = backBuf;
    ID3D11Texture2D* resolved = nullptr;
    if (desc.SampleDesc.Count > 1u) {
        D3D11_TEXTURE2D_DESC rDesc = desc;
        rDesc.SampleDesc.Count = 1u;
        rDesc.SampleDesc.Quality = 0u;
        rDesc.Usage = D3D11_USAGE_DEFAULT;
        rDesc.BindFlags = 0u;
        rDesc.CPUAccessFlags = 0u;
        rDesc.MiscFlags = 0u;
        if (SUCCEEDED(dev->CreateTexture2D(&rDesc, nullptr, &resolved)) && resolved) {
            ctx->ResolveSubresource(resolved, 0u, backBuf, 0u, desc.Format);
            srcTex = resolved;
        }
    }

    D3D11_TEXTURE2D_DESC stgDesc = desc;
    stgDesc.MipLevels = 1u;
    stgDesc.ArraySize = 1u;
    stgDesc.SampleDesc.Count = 1u;
    stgDesc.SampleDesc.Quality = 0u;
    stgDesc.Usage = D3D11_USAGE_STAGING;
    stgDesc.BindFlags = 0u;
    stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stgDesc.MiscFlags = 0u;

    ID3D11Texture2D* staging = nullptr;
    if (SUCCEEDED(dev->CreateTexture2D(&stgDesc, nullptr, &staging)) && staging) {
        ctx->CopyResource(staging, srcTex);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped)) && mapped.pData) {
            const uint32_t scale = (desc.Width >= 1280u) ? 4u : ((desc.Width >= 640u) ? 2u : 1u);
            const uint32_t outW = std::max<uint32_t>(1u, desc.Width / scale);
            const uint32_t outH = std::max<uint32_t>(1u, desc.Height / scale);
            const uint32_t rowStride = (outW * 3u + 3u) & ~3u;
            const uint32_t imgSize = rowStride * outH;
            const uint32_t fileSize = 54u + imgSize;

            const bool isBgra =
                (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                 desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                 desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM ||
                 desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);

            std::vector<uint8_t> bmp(fileSize, 0u);
            // BITMAPFILEHEADER (14 bytes)
            bmp[0] = 'B'; bmp[1] = 'M';
            std::memcpy(&bmp[2], &fileSize, 4);
            const uint32_t pixOff = 54u;
            std::memcpy(&bmp[10], &pixOff, 4);
            // BITMAPINFOHEADER (40 bytes)
            const uint32_t bihSize = 40u;
            const int32_t bw = static_cast<int32_t>(outW);
            const int32_t bh = static_cast<int32_t>(outH);
            const uint16_t planes = 1u;
            const uint16_t bpp = 24u;
            std::memcpy(&bmp[14], &bihSize, 4);
            std::memcpy(&bmp[18], &bw, 4);
            std::memcpy(&bmp[22], &bh, 4);
            std::memcpy(&bmp[26], &planes, 2);
            std::memcpy(&bmp[28], &bpp, 2);
            std::memcpy(&bmp[34], &imgSize, 4);

            const uint8_t* srcBytes = static_cast<const uint8_t*>(mapped.pData);
            for (uint32_t y = 0; y < outH; ++y) {
                const uint32_t sy = y * scale;
                const uint8_t* srcRow = srcBytes + static_cast<size_t>(sy) * mapped.RowPitch;
                // Bottom-up BMP row
                uint8_t* dstRow = bmp.data() + 54u + static_cast<size_t>(outH - 1u - y) * rowStride;
                for (uint32_t x = 0; x < outW; ++x) {
                    const uint32_t sx = x * scale;
                    const uint8_t* px = srcRow + static_cast<size_t>(sx) * 4u;
                    if (isBgra) {
                        dstRow[x * 3u + 0u] = px[0]; // B
                        dstRow[x * 3u + 1u] = px[1]; // G
                        dstRow[x * 3u + 2u] = px[2]; // R
                    } else {
                        dstRow[x * 3u + 0u] = px[2]; // B
                        dstRow[x * 3u + 1u] = px[1]; // G
                        dstRow[x * 3u + 2u] = px[0]; // R
                    }
                }
            }

            HANDLE hf = CreateFileW(outPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hf != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                WriteFile(hf, bmp.data(), static_cast<DWORD>(bmp.size()), &written, nullptr);
                CloseHandle(hf);
                Core::Logger::Log("AUTOTEST", "Saved D3D11 snapshot %ux%u fmt=%u",
                                  outW, outH, static_cast<uint32_t>(desc.Format));
                Core::Logger::Flush();
            }
            ctx->Unmap(staging, 0u);
        }
        staging->Release();
    }

    if (resolved) resolved->Release();
    ctx->Release();
    dev->Release();
    backBuf->Release();
}

void OnWorkerState(uintptr_t aiBase,
                   uint32_t rulesMgr,
                   uint32_t matchState,
                   uint32_t botCount,
                   HWND hwnd) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    g_aiBase.store(aiBase, std::memory_order_relaxed);
    g_rulesMgr.store(rulesMgr, std::memory_order_relaxed);
    g_matchState.store(matchState, std::memory_order_relaxed);
    g_botCount.store(botCount, std::memory_order_relaxed);

    uint32_t menusObj = 0u;
    uint32_t mScreen = 0xFFFFFFFFu;
    uint32_t mReason = 0u;
    if (aiBase != 0) {
        if (Core::SafeRead(aiBase + Game::AiRva::kMenusSingletonPtr, menusObj) && menusObj != 0u) {
            const uintptr_t stateObj = static_cast<uintptr_t>(menusObj) + Game::MenusOff::kStateObj;
            Core::SafeRead(stateObj + Game::MenusOff::kScreen, mScreen);
            Core::SafeRead(stateObj + Game::MenusOff::kReason, mReason);
        }
    }
    if (aiBase != 0) {
        uint32_t introObj = 0u;
        uint32_t introState = 0u;
        uint8_t b50 = 0u, b51 = 0u, b53 = 0u;
        Core::SafeRead(aiBase + 0x7712B8u, introObj);
        if (introObj != 0u) {
            Core::SafeRead(static_cast<uintptr_t>(introObj) + 0x60u, introState);
            Core::SafeRead(static_cast<uintptr_t>(introObj) + 0x50u, b50);
            Core::SafeRead(static_cast<uintptr_t>(introObj) + 0x51u, b51);
            Core::SafeRead(static_cast<uintptr_t>(introObj) + 0x53u, b53);
            if (g_skipIntroBik.load(std::memory_order_acquire) &&
                introState == 9u && b53 == 0u) {
                SafeWriteByte(static_cast<uintptr_t>(introObj) + 0x53u, 1u);
            }
        }

        const uintptr_t exeDelta = (g_exeBase >= 0x00400000u) ? (g_exeBase - 0x00400000u) : 0u;
        const bool isLoading = (introObj != 0u && b50 == 1u && b51 == 0u) || (mScreen == 0xFFFFFFFFu);
        if (g_exeBase != 0) {
            static bool     s_budgetBoosted = false;
            static float    s_origB1 = 0.0f;
            static float    s_origB2 = 0.0f;
            static uint32_t s_boostedBudgetObj = 0u;

            uint32_t streamer = 0u;
            uint32_t budgetObj = 0u;
            if (Core::SafeRead(0x00FE9304u + exeDelta, streamer) && streamer != 0u) {
                Core::SafeRead(static_cast<uintptr_t>(streamer) + 0x1342C0u, budgetObj);
            }
            if (isLoading && budgetObj != 0u) {
                float b1 = 0.0f, b2 = 0.0f;
                const bool ok1 = Core::SafeRead(static_cast<uintptr_t>(budgetObj) + 0x1Cu, b1);
                const bool ok2 = Core::SafeRead(static_cast<uintptr_t>(budgetObj) + 0x20u, b2);
                if (ok1 && ok2) {
                    if (!s_budgetBoosted || s_boostedBudgetObj != budgetObj) {
                        if (b1 > 0.00001f && b1 < 0.25f && b2 > 0.00001f && b2 < 0.25f) {
                            s_origB1 = b1;
                            s_origB2 = b2;
                            s_boostedBudgetObj = budgetObj;
                            s_budgetBoosted = true;
                            Core::Logger::Log("AUTOTEST",
                                              "StreamerBudget boosted: obj=0x%08X orig=(%.4f,%.4f) -> (0.50,0.50)",
                                              budgetObj, b1, b2);
                            Core::Logger::Flush();
                        }
                    }
                    if (s_budgetBoosted && s_boostedBudgetObj == budgetObj && (b1 < 0.45f || b2 < 0.45f)) {
                        SafeWriteFloat(static_cast<uintptr_t>(budgetObj) + 0x1Cu, 0.50f);
                        SafeWriteFloat(static_cast<uintptr_t>(budgetObj) + 0x20u, 0.50f);
                    }
                }
            } else if (mScreen != 0xFFFFFFFFu && (introObj == 0u || b51 != 0u)) {
                if (s_budgetBoosted && budgetObj == s_boostedBudgetObj && budgetObj != 0u) {
                    SafeWriteFloat(static_cast<uintptr_t>(budgetObj) + 0x1Cu, s_origB1);
                    SafeWriteFloat(static_cast<uintptr_t>(budgetObj) + 0x20u, s_origB2);
                    s_budgetBoosted = false;
                }
            }
        }

        if (matchState == 7u && g_cfg.autoTestAutoDeploy) {
            uint32_t menuRespawn = 0u;
            if (Core::SafeRead(aiBase + 0x771314u, menuRespawn) && menuRespawn != 0u) {
                uint8_t menuActive = 0u;
                uint8_t wantsRespawn = 0u;
                if (Core::SafeRead(static_cast<uintptr_t>(menuRespawn) + 0x0Cu, menuActive) &&
                    Core::SafeRead(static_cast<uintptr_t>(menuRespawn) + 0x92Fu, wantsRespawn) &&
                    menuActive != 0u && wantsRespawn == 0u) {
                    if (SafeWriteByte(static_cast<uintptr_t>(menuRespawn) + 0x92Fu, 1u)) {
                        Core::Logger::Log("AUTOTEST", "Auto-confirmed cMenuRespawn spawn (obj=0x%08X)", menuRespawn);
                        Core::Logger::Flush();
                    }
                }
            }
        }
    }
    g_menuScreen.store(mScreen, std::memory_order_relaxed);
    g_menuReason.store(mReason, std::memory_order_relaxed);
    if (hwnd) {
        g_hwnd.store(hwnd, std::memory_order_relaxed);
        if (g_nullRenderReq.load(std::memory_order_relaxed) &&
            g_nullRenderAttached.load(std::memory_order_relaxed) &&
            !g_minimizedOnce.exchange(true, std::memory_order_acq_rel)) {
            ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        }
    }
    if (matchState == 7u && g_matchStartMs.load(std::memory_order_acquire) == 0) {
        const ULONGLONG now = GetTickCount64();
        g_matchStartMs.store(now, std::memory_order_release);
        g_lastMainTickMs.store(now, std::memory_order_release);
        Core::Logger::Log("AUTOTEST", "Match active (matchState == 7), watchdog timer started (%us).",
                          g_cfg.autoTestDurationSec);
        Core::Logger::Flush();
    }
}

void OnLobbyState(bool inHostedLobby, int lobbyInjectedBots) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    g_inHostedLobby.store(inHostedLobby, std::memory_order_relaxed);
    if (inHostedLobby) {
        g_everEnteredLobby.store(true, std::memory_order_relaxed);
    }
    g_lobbyBotsCur.store(lobbyInjectedBots, std::memory_order_relaxed);
    int peak = g_lobbyBotsPeak.load(std::memory_order_relaxed);
    while (lobbyInjectedBots > peak &&
           !g_lobbyBotsPeak.compare_exchange_weak(peak, lobbyInjectedBots, std::memory_order_relaxed)) {
    }
}

bool SafeWriteFloatSeH(uintptr_t addr, float val) noexcept {
    if (!addr) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if ((mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0) {
        return false;
    }
    __try {
        *reinterpret_cast<volatile float*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void OnMainTick(uint32_t matchState, uint32_t rulesMgr, uint32_t botCount) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    const ULONGLONG now = GetTickCount64();
    g_lastMainTickMs.store(now, std::memory_order_release);
    g_matchState.store(matchState, std::memory_order_relaxed);
    g_rulesMgr.store(rulesMgr, std::memory_order_relaxed);
    g_botCount.store(botCount, std::memory_order_relaxed);
    if (matchState == 7u && g_matchStartMs.load(std::memory_order_acquire) == 0) {
        g_matchStartMs.store(now, std::memory_order_release);
        g_windowStartMs.store(now, std::memory_order_release);
    }
    if (matchState == 7u && rulesMgr != 0u && g_keepMatchAlive.load(std::memory_order_relaxed)) {
        float matchTime = 0.0f;
        if (Core::SafeRead(static_cast<uintptr_t>(rulesMgr) + Game::NetRulesOff::kMatchTime, matchTime) &&
            std::isfinite(matchTime) && matchTime > 120.0f && matchTime < 3600.0f) {
            SafeWriteFloatSeH(static_cast<uintptr_t>(rulesMgr) + Game::NetRulesOff::kMatchTime, 60.0f);
        }
    }
}

void OnAiClassReload() noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    g_aiReloadCount.fetch_add(1u, std::memory_order_relaxed);
}

void OnSehException(const char* tag, uint32_t excCode, uintptr_t excAddr) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    g_sehCount.fetch_add(1u, std::memory_order_relaxed);
    Core::Logger::Log("AUTOTEST", "SEH exception [%s] code=0x%08X addr=0x%08X",
                      tag ? tag : "?", excCode, static_cast<uint32_t>(excAddr));
}

void OnBotFired(size_t botSlot) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    g_bots[botSlot].shotsFired++;
}

void OnBotFiredDetailed(size_t botSlot,
                        uint8_t team,
                        FirePosture posture,
                        float /*coneDeg*/,
                        float targetDistM,
                        bool targetIsLocalPlayer,
                        ULONGLONG nowMs,
                        float targetDzM,
                        bool targetIsProne) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    if (std::fabs(targetDzM) >= 1.5f) {
        g_verticalShots.fetch_add(1u, std::memory_order_relaxed);
    }
    if (targetIsProne) {
        g_proneShots.fetch_add(1u, std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.shotsFired++;
    b.classShots[std::min<uint8_t>(b.classId, 2u)]++;
    b.lastFirePosture = posture;
    b.lastFireMs = nowMs;
    b.lastFireDistM = targetDistM;
    b.lastFireTargetLocal = targetIsLocalPlayer;
    switch (posture) {
        case FirePosture::CoverAds:     b.shotsCoverAds++; break;
        case FirePosture::CoverBlind:   b.shotsCoverBlind++; break;
        case FirePosture::OpenStanding: b.shotsOpenStanding++; break;
        case FirePosture::OpenMoving:   b.shotsOpenMoving++; break;
        default: break;
    }
}

void OnBotThrewGadget(size_t botSlot, uint8_t team, ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.throwsCount++;
    b.lastThrowMs = nowMs;
}

void OnBotThrewGadgetDetailed(size_t botSlot,
                              uint8_t team,
                              uint8_t classId,
                              bool isVariant,
                              const char* reason,
                              const float fromPos[3],
                              const float targetPos[3],
                              float distM,
                              ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
    const float tSec = (mStart > 0 && nowMs >= mStart) ? static_cast<float>(nowMs - mStart) * 0.001f : 0.0f;
    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.classId = classId;
    b.throwsCount++;
    if (isVariant) b.throwsVariant++;
    else           b.throwsNormal++;
    b.lastThrowMs = nowMs;
    b.curThrowLeft = 0u;
    if (g_throwEvents.size() < kMaxThrowEvents) {
        ReplayThrowEvent ev{};
        ev.tMatchSec = tSec;
        ev.slot = static_cast<uint8_t>(botSlot + 1u);
        ev.team = b.team;
        ev.cls = classId;
        ev.isVariant = isVariant;
        std::snprintf(ev.reason, sizeof(ev.reason), "%s", reason ? reason : "throw");
        if (fromPos) { ev.fromPos[0] = fromPos[0]; ev.fromPos[1] = fromPos[1]; ev.fromPos[2] = fromPos[2]; }
        if (targetPos) { ev.targetPos[0] = targetPos[0]; ev.targetPos[1] = targetPos[1]; ev.targetPos[2] = targetPos[2]; }
        ev.distM = distM;
        g_throwEvents.push_back(ev);
    }
}

void OnBotLifeSpawned(size_t botSlot,
                      uint8_t team,
                      uint8_t classId,
                      bool isVariant,
                      ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.classId = classId;
    b.curIsVariant = isVariant;
    b.curThrowLeft = 1u;
    b.lifeStartMs = nowMs;
    b.livesSpawned++;
    if (isVariant) b.variantLives++;
}

void RecordDiscoveredCovers(const CoverNodeSample* nodes, size_t count) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || !nodes || count == 0u) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    for (size_t i = 0; i < count && g_coverCatalog.size() < kMaxCoverCatalog; ++i) {
        const CoverNodeSample& n = nodes[i];
        if (n.id == 0xFFFFFFFFu) continue;
        bool exists = false;
        for (const auto& c : g_coverCatalog) {
            if (c.id == n.id) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            CoverCatalogEntry ce{};
            ce.id = n.id;
            ce.pos[0] = n.pos[0];
            ce.pos[1] = n.pos[1];
            ce.pos[2] = n.pos[2];
            ce.outNormal[0] = n.outNormal[0];
            ce.outNormal[1] = n.outNormal[1];
            ce.isHigh = n.isHigh;
            g_coverCatalog.push_back(ce);
        }
    }
}

void ObserveSpatialSnapshot(size_t botSlot,
                            uint8_t team,
                            uint8_t policyId,
                            uint8_t classId,
                            bool isVariant,
                            uint8_t throwLeft,
                            bool inCover,
                            uint32_t coverId,
                            uint8_t coverIsHigh,
                            uint8_t tacState,
                            float hp,
                            const float pos[3],
                            ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots || !pos) return;
    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
    const float tSec = (mStart > 0 && nowMs >= mStart) ? static_cast<float>(nowMs - mStart) * 0.001f : 0.0f;
    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.policyId = policyId;
    b.classId = classId;
    b.curIsVariant = isVariant;
    b.curThrowLeft = throwLeft;
    b.curCoverId = coverId;
    b.curCoverIsHigh = coverIsHigh;
    b.curHp = hp;
    b.curPos[0] = pos[0];
    b.curPos[1] = pos[1];
    b.curPos[2] = pos[2];
    b.hasCurPos = true;

    if (b.lastSpatialSampleMs != 0ull && nowMs >= b.lastSpatialSampleMs && (nowMs - b.lastSpatialSampleMs) < 1500ull) {
        return;
    }
    b.lastSpatialSampleMs = nowMs;

    if (inCover && coverId != 0xFFFFFFFFu) {
        for (auto& c : g_coverCatalog) {
            if (c.id == coverId) {
                c.usedTicks++;
                break;
            }
        }
    }
    if (g_trajSamples.size() < kMaxTrajSamples) {
        TrajSample ts{};
        ts.tMatchSec = tSec;
        ts.slot = static_cast<uint8_t>(botSlot + 1u);
        ts.team = b.team;
        ts.policy = policyId;
        ts.cls = classId;
        ts.isVariant = isVariant;
        ts.throwLeft = throwLeft;
        ts.tacState = tacState;
        ts.inCover = inCover;
        ts.coverId = coverId;
        ts.hp = hp;
        ts.pos[0] = pos[0];
        ts.pos[1] = pos[1];
        ts.pos[2] = pos[2];
        g_trajSamples.push_back(ts);
    }
}

void ObserveObjectiveState(uint32_t activeObjTeam,
                           const float objPos[3],
                           bool hasObjPos,
                           uint32_t completedWinTeam,
                           uintptr_t completedObjEnt,
                           ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
    const double matchSec = (mStart > 0 && nowMs >= mStart) ? static_cast<double>(nowMs - mStart) * 0.001 : 0.0;
    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        if (hasObjPos && objPos) {
            g_lastObjPos[0] = objPos[0];
            g_lastObjPos[1] = objPos[1];
            g_lastObjPos[2] = objPos[2];
            g_hasLastObjPos = true;
        }
        (void)activeObjTeam;
        if (completedWinTeam != 0u && (completedWinTeam == 1u || completedWinTeam == 2u) &&
            matchSec >= 10.0 && g_objWinnerTeam.load(std::memory_order_relaxed) == 0u) {
            g_objWinSec = matchSec;
            g_completedObjEnt = completedObjEnt;
        }
    }
    if (completedWinTeam != 0u && (completedWinTeam == 1u || completedWinTeam == 2u) && matchSec >= 10.0) {
        uint32_t expected = 0u;
        if (g_objWinnerTeam.compare_exchange_strong(expected, completedWinTeam, std::memory_order_acq_rel)) {
            const int32_t winPol = static_cast<int32_t>(
                (completedWinTeam == 1u) ? g_cfg.autoTestTeam1Policy : g_cfg.autoTestTeam2Policy);
            g_objWinnerPolicy.store(winPol, std::memory_order_release);
            Core::Logger::Log("AUTOTEST",
                              "OBJ_100_WIN team=%u policy=%d obj=0x%08X tMatch=%.1fs (stopOnWin=%d)",
                              completedWinTeam, winPol, static_cast<uint32_t>(completedObjEnt),
                              matchSec, g_cfg.autoTestStopOnObjWin ? 1 : 0);
            Core::Logger::Flush();
            if (g_cfg.autoTestStopOnObjWin && !g_finished.exchange(true, std::memory_order_acq_rel)) {
                WriteFinalReportInternal(nowMs);
                WriteLiveStateSnapshot(nowMs);
                if (g_cfg.autoTestExitOnFinish) {
                    g_exitRequested.store(true, std::memory_order_release);
                }
            }
        }
    }
}

void ObserveCombatPostureTick(size_t botSlot,
                              uint8_t team,
                              uint8_t policyId,
                              bool isAlive,
                              bool inCover,
                              uint8_t tacState,
                              bool inCombat,
                              float dtSec,
                              ULONGLONG /*nowMs*/) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.policyId = policyId;
    if (!isAlive) return;
    b.lastAliveInCover = inCover;
    b.lastAliveTacState = tacState;
    const double dt = (dtSec > 0.0f && dtSec < 0.5f) ? static_cast<double>(dtSec) : 0.0;
    b.totalAliveSec += dt;
    if (inCover) {
        b.totalCoverSec += dt;
    }
    if (inCombat) {
        if (inCover) b.coverCombatSec += dt;
        else         b.openCombatSec += dt;
    } else {
        if (inCover) b.outOfCombatCoverHoldSec += dt;
        else if (tacState == 0u) b.outOfCombatMoveSec += dt;
    }
}

void ObserveBehaviorAuditTick(size_t botSlot,
                              uint8_t team,
                              uint8_t policyId,
                              bool isAlive,
                              bool weaponArmed,
                              bool inCombat,
                              bool inCover,
                              bool flankedInCover,
                              bool isInteracting,
                              bool isReloading,
                              bool inCounterPush,
                              bool hasObj,
                              float distToObj2d,
                              float distToGoal2d,
                              bool hasMoveGoal,
                              bool isSprintingOrSwap,
                              uint32_t multiEnemyCount,
                              bool multiEnemyExposedOpen,
                              bool hasBetterTargetInFront,
                              float dtSec,
                              ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    const double dt = (dtSec > 0.0f && dtSec < 0.5f) ? static_cast<double>(dtSec) : 0.0;
    if (dt <= 0.0) return;

    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    if (team != 0u) b.team = team;
    b.policyId = policyId;
    if (b.spawnAuditGraceUntilMs == 0ull) {
        b.spawnAuditGraceUntilMs = nowMs + 8000ull;
    }
    if (!isAlive || !weaponArmed) {
        b.betterTargetStreakSec = 0.0;
        b.lastObjDistSample = -1.0f;
        return;
    }

    // Dim 1: Off-objective straying without progress
    if (hasObj && !inCombat && !inCounterPush && nowMs >= b.spawnAuditGraceUntilMs) {
        b.offObjOutOfCombatSec += dt;
        bool stalledOffObj = false;
        if (distToObj2d > 34.0f) {
            if (b.lastObjDistSample >= 0.0f && (b.lastObjDistSample - distToObj2d) < 0.8f) {
                stalledOffObj = true;
            }
            if (b.lastObjProgressMs == 0ull || (nowMs >= b.lastObjProgressMs && (nowMs - b.lastObjProgressMs) >= 1500ull)) {
                b.lastObjDistSample = distToObj2d;
                b.lastObjProgressMs = nowMs;
            }
        } else {
            b.lastObjDistSample = distToObj2d;
            b.lastObjProgressMs = nowMs;
        }
        if (stalledOffObj) {
            b.offObjStraySec += dt;
        }
    } else {
        b.lastObjDistSample = -1.0f;
        b.lastObjProgressMs = nowMs;
    }

    // Dim 2: Multi-enemy bad positioning (exposed in open to >=2 enemies or flanked in cover)
    if (multiEnemyCount >= 2u) {
        b.multiEnemySec += dt;
        if (multiEnemyExposedOpen || (inCover && flankedInCover)) {
            b.multiEnemyBadPosSec += dt;
        }
    }

    // Dim 3: Ignoring closer/exposed better visible target in front (>0.7s streak)
    if (inCombat && hasBetterTargetInFront) {
        b.betterTargetStreakSec += dt;
        if (b.betterTargetStreakSec >= 0.70) {
            b.ignoredBetterTargetSec += dt;
            if (b.lastIgnoredTargetEvMs == 0ull || (nowMs >= b.lastIgnoredTargetEvMs && (nowMs - b.lastIgnoredTargetEvMs) >= 3000ull)) {
                b.lastIgnoredTargetEvMs = nowMs;
                b.ignoredBetterTargetEvents++;
            }
        }
    } else {
        b.betterTargetStreakSec = 0.0;
    }

    // Dim 4: Fast sprint discipline during safe long rotations (>8.5m out of combat)
    if (!inCombat && !inCover && !isInteracting && !isReloading && hasMoveGoal && distToGoal2d > 8.5f) {
        b.safeRotateSec += dt;
        if (isSprintingOrSwap) {
            b.safeRotateSprintSec += dt;
        }
    }
}

void ObserveTeamObjectiveAuditTick(uint32_t team,
                                   uint8_t policyId,
                                   bool objUnlockedAndFree,
                                   bool humanOwnsTerminal,
                                   float minEnemyDistToObj,
                                   float minAllyDistToObj,
                                   bool anyAllyHackingOrRushing,
                                   float dtSec) noexcept {
    (void)policyId;
    if (!g_enabled.load(std::memory_order_acquire) || (team != 1u && team != 2u)) return;
    if (!objUnlockedAndFree || humanOwnsTerminal) return;
    if (minEnemyDistToObj < 16.0f || minAllyDistToObj > 14.0f) return;
    const double dt = (dtSec > 0.0f && dtSec < 0.5f) ? static_cast<double>(dtSec) : 0.0;
    if (dt <= 0.0) return;

    std::lock_guard<std::mutex> lock(g_dataMu);
    g_teamSafeObjOppSec[team] += dt;
    if (anyAllyHackingOrRushing) {
        g_teamSafeObjActiveSec[team] += dt;
    } else {
        g_teamSafeObjNeglectedSec[team] += dt;
    }
}

void ObserveCombatAnomalyTick(size_t botSlot,
                              uint8_t team,
                              uint8_t policyId,
                              bool isAlive,
                              bool weaponArmed,
                              bool canPerceiveNow,
                              bool firedThisTick,
                              uint8_t noFireReason,
                              uint16_t magAmmo,
                              uint16_t resAmmo,
                              uint32_t activeSlot,
                              bool emptyDeadEndThisTick,
                              float dtSec,
                              ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    const double dt = (dtSec > 0.0f && dtSec < 0.5f) ? static_cast<double>(dtSec) : 0.0;
    if (dt <= 0.0) return;

    bool logStall = false;
    double loggedStreak = 0.0;
    bool logDry = false;
    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        BotMotionTracker& b = g_bots[botSlot];
        b.seen = true;
        if (team != 0u) b.team = team;
        b.policyId = policyId;
        if (!isAlive || !weaponArmed) {
            b.visibleNoFireStreakSec = 0.0;
            return;
        }
        if (canPerceiveNow && !firedThisTick) {
            b.visibleNoFireStreakSec += dt;
            if (b.visibleNoFireStreakSec >= 2.5) {
                b.fireStallSec += dt;
                if (b.lastFireStallEvMs == 0ull || (nowMs >= b.lastFireStallEvMs && (nowMs - b.lastFireStallEvMs) >= 3500ull)) {
                    b.lastFireStallEvMs = nowMs;
                    b.fireStallEvents++;
                    b.fireStallReasonCounts[noFireReason & 7u]++;
                    logStall = true;
                    loggedStreak = b.visibleNoFireStreakSec;
                }
            }
        } else {
            b.visibleNoFireStreakSec = 0.0;
        }
        if (emptyDeadEndThisTick) {
            if (b.lastEmptyDeadEndMs == 0ull || (nowMs >= b.lastEmptyDeadEndMs && (nowMs - b.lastEmptyDeadEndMs) >= 4000ull)) {
                b.lastEmptyDeadEndMs = nowMs;
                b.emptyDeadEndEvents++;
                logDry = true;
            }
        }
    }
    if (logStall) {
        Core::Logger::Log(
            "AUTOTEST",
            "FIRE_STALL Bot[%zu] T%u P%u streak=%.2fs reason=%u mag=%u res=%u slot=%u",
            botSlot + 1u, static_cast<uint32_t>(team), static_cast<uint32_t>(policyId),
            loggedStreak, static_cast<uint32_t>(noFireReason),
            static_cast<uint32_t>(magAmmo), static_cast<uint32_t>(resAmmo), activeSlot);
        Core::Logger::Flush();
    }
    if (logDry) {
        Core::Logger::Log(
            "AUTOTEST",
            "EMPTY_DEAD_END Bot[%zu] T%u P%u slot=%u mag=%u res=%u",
            botSlot + 1u, static_cast<uint32_t>(team), static_cast<uint32_t>(policyId),
            activeSlot, static_cast<uint32_t>(magAmmo), static_cast<uint32_t>(resAmmo));
        Core::Logger::Flush();
    }
}

void OnBotAimFireAudit(size_t botSlot,
                       uint8_t team,
                       float yawErrDeg,
                       float pitchErrDeg,
                       float dzM) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    bool logMismatch = false;
    {
        std::lock_guard<std::mutex> lock(g_dataMu);
        BotMotionTracker& b = g_bots[botSlot];
        b.seen = true;
        if (team != 0u) b.team = team;
        b.aimAuditShots++;
        if (yawErrDeg > b.maxAimYawErrDeg) b.maxAimYawErrDeg = yawErrDeg;
        if (pitchErrDeg > b.maxAimPitchErrDeg) b.maxAimPitchErrDeg = pitchErrDeg;
        if (yawErrDeg > 12.0f || pitchErrDeg > 10.0f) {
            b.aimMismatchEvents++;
            if (b.aimMismatchEvents <= 5u) logMismatch = true;
        }
    }
    if (logMismatch) {
        Core::Logger::Log(
            "AUTOTEST",
            "AIM_VISUAL_MISMATCH Bot[%zu] T%u yawErr=%.1fdeg pitchErr=%.1fdeg dz=%.2fm",
            botSlot + 1u, static_cast<uint32_t>(team), yawErrDeg, pitchErrDeg, dzM);
        Core::Logger::Flush();
    }
}

void OnWeaponLoopEvent(uint8_t kind) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    switch (kind) {
        case 0u: g_proactiveReloads.fetch_add(1u, std::memory_order_relaxed); break;
        case 1u: g_swapPriToSec.fetch_add(1u, std::memory_order_relaxed); break;
        case 2u: g_swapSecToPri.fetch_add(1u, std::memory_order_relaxed); break;
        default: break;
    }
}

void ObserveScoreboardMetrics(uintptr_t aiBase,
                              const uint32_t* botUserIds,
                              const uint8_t* botTeams,
                              const uint8_t* botPolicies,
                              size_t botCount,
                              ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || !aiBase || !botUserIds || botCount == 0u) return;
    static ULONGLONG s_lastSbPollMs = 0ull;
    if (s_lastSbPollMs != 0ull && nowMs >= s_lastSbPollMs && (nowMs - s_lastSbPollMs) < 100ull) {
        return;
    }
    s_lastSbPollMs = nowMs;

    uint32_t scoreMgr = 0u;
    if (!Core::SafeRead(aiBase + Game::AiRva::kScoreboardManagerPtr, scoreMgr) || !scoreMgr) {
        return;
    }

    struct SbSlotSnap {
        uint32_t userId = 0xFFFFFFFFu;
        uint32_t score = 0;
        uint32_t kills = 0;
        uint32_t deaths = 0;
    };
    SbSlotSnap sb[Game::ScoreboardOff::kSlotCount]{};
    for (size_t s = 0; s < Game::ScoreboardOff::kSlotCount; ++s) {
        const uintptr_t slotAddr = static_cast<uintptr_t>(scoreMgr) +
                                   Game::ScoreboardOff::kSlotsBase +
                                   s * Game::ScoreboardOff::kSlotStride;
        uint32_t dwords[Game::ScoreboardOff::kSlotStride / 4]{};
        if (!Core::SafeReadBytes(slotAddr, dwords, sizeof(dwords))) continue;
        sb[s].userId = dwords[0];
        sb[s].score  = dwords[3]; // +0x0C
        sb[s].kills  = dwords[9]; // +0x24
        sb[s].deaths = dwords[10]; // +0x28
    }

    const size_t n = std::min<size_t>(botCount, kMaxBots);
    const auto postureName = [](FirePosture p) noexcept -> const char* {
        switch (p) {
            case FirePosture::CoverAds:     return "CoverAds";
            case FirePosture::CoverBlind:   return "CoverBlind";
            case FirePosture::OpenStanding: return "OpenStand";
            case FirePosture::OpenMoving:   return "OpenMove";
            case FirePosture::Throwable:    return "Throw";
            default:                        return "Unknown";
        }
    };

    struct KillerRec {
        size_t slot = 0;
        uint8_t team = 0;
        uint8_t policy = 0;
        uint8_t cls = 0;
        bool isVar = false;
        float pos[3]{};
        FirePosture posture = FirePosture::Unknown;
        uint32_t covId = 0xFFFFFFFFu;
        float distM = 0.0f;
        bool targetLocal = false;
    };
    struct VictimRec {
        size_t slot = 0;
        uint8_t team = 0;
        uint8_t policy = 0;
        uint8_t cls = 0;
        float pos[3]{};
        bool inCov = false;
        uint32_t covId = 0xFFFFFFFFu;
        uint8_t covIsHigh = 0;
        uint8_t tac = 0;
        float aliveSec = 0.0f;
        bool paired = false;
    };
    KillerRec killers[kMaxBots]{};
    size_t killerCnt = 0u;
    VictimRec victims[kMaxBots]{};
    size_t victimCnt = 0u;

    const ULONGLONG mStartForK = g_matchStartMs.load(std::memory_order_relaxed);
    const float matchSecForK = (mStartForK > 0 && nowMs >= mStartForK)
        ? static_cast<float>(nowMs - mStartForK) * 0.001f
        : 0.0f;

    std::lock_guard<std::mutex> lock(g_dataMu);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t uid = botUserIds[i];
        if (uid == 0u || uid == 0xFFFFFFFFu) continue;
        int found = -1;
        for (size_t s = 0; s < Game::ScoreboardOff::kSlotCount; ++s) {
            if (sb[s].userId == uid) {
                found = static_cast<int>(s);
                break;
            }
        }
        if (found < 0) continue;

        BotMotionTracker& b = g_bots[i];
        b.seen = true;
        if (botTeams && botTeams[i] != 0u) b.team = botTeams[i];
        if (botPolicies) b.policyId = botPolicies[i];

        const uint32_t curK = sb[found].kills;
        const uint32_t curD = sb[found].deaths;
        const uint32_t curS = sb[found].score;

        if (!b.sbInitialized) {
            b.sbInitialized = true;
            // If match already started < 25s ago and scoreboard has kills before first poll, keep 0 baseline so early kills count
            const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
            const bool earlyMatch = (mStart != 0ull && nowMs >= mStart && (nowMs - mStart) <= 25000ull);
            if (!earlyMatch) {
                b.lastSbKills = curK;
                b.lastSbDeaths = curD;
                b.lastSbScore = curS;
                continue;
            }
        }
        if (curK > b.lastSbKills) {
            const uint32_t deltaK = curK - b.lastSbKills;
            b.classKills[std::min<uint8_t>(b.classId, 2u)] += deltaK;
            FirePosture attrPosture = FirePosture::OpenStanding;
            if (b.lastThrowMs != 0ull && nowMs >= b.lastThrowMs && (nowMs - b.lastThrowMs) <= 5500ull &&
                (b.lastFireMs == 0ull || b.lastFireMs < b.lastThrowMs || (nowMs - b.lastFireMs) > 750ull)) {
                attrPosture = FirePosture::Throwable;
                b.killsThrowable += deltaK;
            } else if (b.lastFireMs != 0ull && nowMs >= b.lastFireMs && (nowMs - b.lastFireMs) <= 1800ull) {
                attrPosture = b.lastFirePosture;
            } else {
                attrPosture = b.lastAliveInCover ? FirePosture::CoverAds : FirePosture::OpenStanding;
            }

            switch (attrPosture) {
                case FirePosture::CoverAds:     b.killsCoverAds += deltaK; break;
                case FirePosture::CoverBlind:   b.killsCoverBlind += deltaK; break;
                case FirePosture::OpenMoving:   b.killsOpenMoving += deltaK; break;
                case FirePosture::OpenStanding: b.killsOpenStanding += deltaK; break;
                default: break;
            }
            if (attrPosture != FirePosture::Throwable && b.lastFireDistM > 0.1f) {
                b.sumKillDistM += static_cast<double>(b.lastFireDistM) * static_cast<double>(deltaK);
                b.killDistSamples += deltaK;
            }
            if (b.lastFireTargetLocal) {
                b.killsOnLocalPlayer += deltaK;
            }
            if (attrPosture == FirePosture::CoverAds && b.curCoverId != 0xFFFFFFFFu) {
                for (auto& cn : g_coverCatalog) {
                    if (cn.id == b.curCoverId) {
                        cn.killsFrom += deltaK;
                        break;
                    }
                }
            }
            for (uint32_t dk = 0; dk < deltaK && killerCnt < kMaxBots; ++dk) {
                KillerRec& kr = killers[killerCnt++];
                kr.slot = i + 1u;
                kr.team = b.team;
                kr.policy = b.policyId;
                kr.cls = b.classId;
                kr.isVar = b.curIsVariant;
                kr.pos[0] = b.curPos[0]; kr.pos[1] = b.curPos[1]; kr.pos[2] = b.curPos[2];
                kr.posture = attrPosture;
                kr.covId = b.curCoverId;
                kr.distM = b.lastFireDistM;
                kr.targetLocal = b.lastFireTargetLocal;
            }
            Core::Logger::Log("AUTOTEST",
                              "KILL Bot[%zu] T%u P%u C%u V%u posture=%s dist=%.1fm local=%u totK=%u",
                              i + 1, b.team, static_cast<uint32_t>(b.policyId),
                              static_cast<uint32_t>(b.classId), b.curIsVariant ? 1u : 0u,
                              postureName(attrPosture), b.lastFireDistM,
                              b.lastFireTargetLocal ? 1u : 0u, curK);
            Core::Logger::Flush();
        }
        if (curD > b.lastSbDeaths) {
            const uint32_t deltaD = curD - b.lastSbDeaths;
            b.classDeaths[std::min<uint8_t>(b.classId, 2u)] += deltaD;
            if (b.lastAliveInCover) b.deathsInCover += deltaD;
            else                    b.deathsInOpen += deltaD;
            const float aliveDur = (b.lifeStartMs != 0ull && nowMs >= b.lifeStartMs)
                ? static_cast<float>(nowMs - b.lifeStartMs) * 0.001f
                : 0.0f;
            if (b.hasCurPos) {
                for (auto& cn : g_coverCatalog) {
                    const float cdx = cn.pos[0] - b.curPos[0];
                    const float cdy = cn.pos[1] - b.curPos[1];
                    if (std::fabs(cn.pos[2] - b.curPos[2]) <= 3.0f && (cdx * cdx + cdy * cdy) <= (4.0f * 4.0f)) {
                        cn.deathsNear += deltaD;
                    }
                }
            }
            for (uint32_t dd = 0; dd < deltaD && victimCnt < kMaxBots; ++dd) {
                VictimRec& vr = victims[victimCnt++];
                vr.slot = i + 1u;
                vr.team = b.team;
                vr.policy = b.policyId;
                vr.cls = b.classId;
                vr.pos[0] = b.curPos[0]; vr.pos[1] = b.curPos[1]; vr.pos[2] = b.curPos[2];
                vr.inCov = b.lastAliveInCover;
                vr.covId = b.curCoverId;
                vr.covIsHigh = b.curCoverIsHigh;
                vr.tac = b.lastAliveTacState;
                vr.aliveSec = aliveDur;
                vr.paired = false;
            }
        }
        b.lastSbKills = curK;
        b.lastSbDeaths = curD;
        b.lastSbScore = curS;
    }

    // Pair killers and victims for spatial replay analysis
    for (size_t kIdx = 0; kIdx < killerCnt && g_killEvents.size() < kMaxKillEvents; ++kIdx) {
        const KillerRec& kr = killers[kIdx];
        int matchV = -1;
        for (size_t vIdx = 0; vIdx < victimCnt; ++vIdx) {
            if (!victims[vIdx].paired && victims[vIdx].team != 0u && victims[vIdx].team != kr.team) {
                matchV = static_cast<int>(vIdx);
                break;
            }
        }
        ReplayKillEvent ke{};
        ke.tMatchSec = matchSecForK;
        ke.killerSlot = static_cast<uint8_t>(kr.slot);
        ke.killerTeam = kr.team;
        ke.killerPolicy = kr.policy;
        ke.killerCls = kr.cls;
        ke.killerVar = kr.isVar;
        ke.killerPos[0] = kr.pos[0]; ke.killerPos[1] = kr.pos[1]; ke.killerPos[2] = kr.pos[2];
        ke.killerPosture = static_cast<uint8_t>(kr.posture);
        ke.killerCoverId = kr.covId;
        ke.distM = kr.distM;
        if (matchV >= 0) {
            victims[matchV].paired = true;
            const VictimRec& vr = victims[matchV];
            ke.victimSlot = static_cast<uint8_t>(vr.slot);
            ke.victimTeam = vr.team;
            ke.victimPolicy = vr.policy;
            ke.victimCls = vr.cls;
            ke.victimPos[0] = vr.pos[0]; ke.victimPos[1] = vr.pos[1]; ke.victimPos[2] = vr.pos[2];
            ke.victimInCover = vr.inCov;
            ke.victimCoverId = vr.covId;
            ke.victimCoverIsHigh = vr.covIsHigh;
            ke.victimTac = vr.tac;
            ke.victimTimeAliveSec = vr.aliveSec;
            if (ke.killerCoverId != 0xFFFFFFFFu && vr.inCov && vr.covId != 0xFFFFFFFFu) {
                g_coverVsCoverKills.fetch_add(1u, std::memory_order_relaxed);
            }
            if (vr.inCov && vr.covId != 0xFFFFFFFFu) {
                const float vx = kr.pos[0] - vr.pos[0];
                const float vy = kr.pos[1] - vr.pos[1];
                const float vLen = std::sqrt(vx * vx + vy * vy);
                if (vLen > 0.2f) {
                    for (const auto& cn : g_coverCatalog) {
                        if (cn.id == vr.covId) {
                            const float dot = (-cn.outNormal[0]) * (vx / vLen) + (-cn.outNormal[1]) * (vy / vLen);
                            const float cDot = std::clamp(dot, -1.0f, 1.0f);
                            ke.attackAngleDeg = std::acos(cDot) * 57.2957795f;
                            if (ke.attackAngleDeg >= 100.0f) {
                                g_flankedCoverKills.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                    }
                }
            }
            ke.dz = kr.pos[2] - vr.pos[2];
            const float dx = kr.pos[0] - vr.pos[0];
            const float dy = kr.pos[1] - vr.pos[1];
            const float dz = kr.pos[2] - vr.pos[2];
            const float realDist = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (realDist > 0.1f && realDist < 200.0f) ke.distM = realDist;
            float bestCovD2 = 1e12f;
            for (const auto& cn : g_coverCatalog) {
                if (std::fabs(cn.pos[2] - vr.pos[2]) > 3.0f) continue;
                const float cdx = cn.pos[0] - vr.pos[0];
                const float cdy = cn.pos[1] - vr.pos[1];
                const float d2 = cdx * cdx + cdy * cdy;
                if (d2 < bestCovD2) bestCovD2 = d2;
            }
            if (bestCovD2 < 1e11f) ke.victimNearestCoverM = std::sqrt(bestCovD2);
            if (g_hasLastObjPos) {
                const float odx = g_lastObjPos[0] - vr.pos[0];
                const float ody = g_lastObjPos[1] - vr.pos[1];
                ke.distToObjM = std::sqrt(odx * odx + ody * ody);
            }
        }
        g_killEvents.push_back(ke);
    }
}

void OnBotDeath(size_t botSlot) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    g_bots[botSlot].deaths++;
    ResetBotWindow(g_bots[botSlot]);
}

void OnBotRespawn(size_t botSlot) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    const ULONGLONG nowMs = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_dataMu);
    g_bots[botSlot].respawns++;
    g_bots[botSlot].hasLastPos = false;
    g_bots[botSlot].lastObjDistSample = -1.0f;
    g_bots[botSlot].spawnAuditGraceUntilMs = nowMs + 8000ull;
    ResetBotWindow(g_bots[botSlot]);
}

void OnBotKicked(size_t botSlot) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    g_bots[botSlot].kicked = true;
    ResetBotWindow(g_bots[botSlot]);
}

void OnBotDamagedDetailed(size_t botSlot,
                          uint8_t team,
                          uint8_t policyId,
                          float dmg,
                          float hpAfter,
                          bool inCover,
                          uint32_t coverId,
                          uint8_t tacState,
                          bool retreatedToCover,
                          const float pos[3],
                          ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots || dmg <= 0.1f) return;
    g_damageEventsTotal.fetch_add(1u, std::memory_order_relaxed);
    if (retreatedToCover) {
        g_damageTuckBacks.fetch_add(1u, std::memory_order_relaxed);
    }
    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
    const float tSec = (mStart > 0 && nowMs >= mStart) ? static_cast<float>(nowMs - mStart) * 0.001f : 0.0f;
    std::lock_guard<std::mutex> lock(g_dataMu);
    if (g_damageEvents.size() < kMaxDamageEvents) {
        ReplayDamageEvent ev{};
        ev.tMatchSec = tSec;
        ev.slot = static_cast<uint8_t>(botSlot + 1u);
        ev.team = team;
        ev.policy = policyId;
        ev.dmg = dmg;
        ev.hpAfter = hpAfter;
        ev.inCover = inCover;
        ev.coverId = coverId;
        ev.tacState = tacState;
        ev.retreated = retreatedToCover;
        if (pos) { ev.pos[0] = pos[0]; ev.pos[1] = pos[1]; ev.pos[2] = pos[2]; }
        g_damageEvents.push_back(ev);
    }
}

void OnObjectiveActionEvent(size_t botSlot,
                            uint8_t team,
                            uint8_t policyId,
                            const char* kind,
                            uint32_t prog,
                            uint32_t escortsNear,
                            const float pos[3],
                            ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots || !kind) return;
    if (std::strcmp(kind, "start") == 0) {
        g_hackStarts.fetch_add(1u, std::memory_order_relaxed);
    } else if (std::strcmp(kind, "complete") == 0) {
        g_hackCompletes.fetch_add(1u, std::memory_order_relaxed);
    } else if (std::strcmp(kind, "abort_dmg") == 0) {
        g_hackAbortsDmg.fetch_add(1u, std::memory_order_relaxed);
    } else if (std::strcmp(kind, "abort_threat") == 0) {
        g_hackAbortsThreat.fetch_add(1u, std::memory_order_relaxed);
    }
    g_escortSamplesSum.fetch_add(escortsNear, std::memory_order_relaxed);
    g_escortSamplesCnt.fetch_add(1u, std::memory_order_relaxed);

    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
    const float tSec = (mStart > 0 && nowMs >= mStart) ? static_cast<float>(nowMs - mStart) * 0.001f : 0.0f;
    std::lock_guard<std::mutex> lock(g_dataMu);
    if (std::strcmp(kind, "start") == 0 || std::strcmp(kind, "complete") == 0) {
        g_bots[botSlot].objInteractions++;
    }
    if (g_objEvents.size() < kMaxObjEvents) {
        ReplayObjEvent ev{};
        ev.tMatchSec = tSec;
        ev.slot = static_cast<uint8_t>(botSlot + 1u);
        ev.team = team;
        ev.policy = policyId;
        std::snprintf(ev.kind, sizeof(ev.kind), "%s", kind);
        ev.prog = prog;
        ev.escortsNear = escortsNear;
        if (pos) { ev.pos[0] = pos[0]; ev.pos[1] = pos[1]; ev.pos[2] = pos[2]; }
        g_objEvents.push_back(ev);
    }
}

void OnTacticalDecision(uint8_t kind) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    switch (kind) {
        case 0u: g_killLineAvoids.fetch_add(1u, std::memory_order_relaxed); break;
        case 1u: g_damageTuckBacks.fetch_add(1u, std::memory_order_relaxed); break;
        case 2u: g_flankBounds.fetch_add(1u, std::memory_order_relaxed); break;
        case 3u: g_escortIntercepts.fetch_add(1u, std::memory_order_relaxed); break;
        case 4u: g_antiCampRedirects.fetch_add(1u, std::memory_order_relaxed); break;
        case 5u: g_counterPushTargets.fetch_add(1u, std::memory_order_relaxed); break;
        case 6u: g_rallyWaveSpawns.fetch_add(1u, std::memory_order_relaxed); break;
        case 7u: g_v11OverwatchHolds.fetch_add(1u, std::memory_order_relaxed); break;
        case 8u: g_v11AudioSearches.fetch_add(1u, std::memory_order_relaxed); break;
        case 9u: g_v11CqbFlankSwitches.fetch_add(1u, std::memory_order_relaxed); break;
        case 10u: g_v11MacroGoalsReached.fetch_add(1u, std::memory_order_relaxed); break;
        default: break;
    }
}

void OnBotSpawnSelected(int /*botSlot*/,
                        uint8_t team,
                        uint8_t /*policyId*/,
                        bool isSecondary,
                        bool antiCampRedirect,
                        const float /*pos*/[3],
                        ULONGLONG /*nowMs*/) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    if (team != 1u && team != 2u) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    auto& sm = g_teamSpawnStats[team];
    if (isSecondary) ++sm.secondarySpawns;
    else             ++sm.primarySpawns;
    if (antiCampRedirect) ++sm.antiCampRedirects;
}

void OnBotDeathSpatial(size_t /*botSlot*/,
                       uint8_t team,
                       uint8_t /*policyId*/,
                       const float deadPos[3],
                       const float spawnPos[3],
                       bool hasSpawnPos,
                       const float primaryBasePos[3],
                       bool hasPrimaryBase,
                       float lifeSec,
                       bool /*wasSecondarySpawn*/,
                       bool inCounterPush,
                       ULONGLONG /*nowMs*/) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    if ((team != 1u && team != 2u) || !deadPos) return;
    std::lock_guard<std::mutex> lock(g_dataMu);
    auto& sm = g_teamSpawnStats[team];
    ++sm.totalDeathsSpatial;
    if (lifeSec > 0.0f && lifeSec <= 12.0f) {
        ++sm.earlyDeaths12s;
    }
    if (hasSpawnPos && spawnPos) {
        const float dx = deadPos[0] - spawnPos[0];
        const float dy = deadPos[1] - spawnPos[1];
        if ((dx * dx + dy * dy) <= (25.0f * 25.0f)) {
            ++sm.nearOwnSpawnDeaths25m;
        }
    }
    if (hasPrimaryBase && primaryBasePos) {
        const float dx = deadPos[0] - primaryBasePos[0];
        const float dy = deadPos[1] - primaryBasePos[1];
        if ((dx * dx + dy * dy) <= (32.0f * 32.0f)) {
            ++sm.nearPrimaryBaseDeaths32m;
        }
    }
    if (inCounterPush) {
        ++sm.counterPushDeaths;
    }
    auto& vec = g_teamDeathCoords[team];
    if (vec.size() < kMaxDeathCoordsPerTeam) {
        vec.push_back({ deadPos[0], deadPos[1], deadPos[2] });
    }
}

uint32_t GetObjectiveScenario() noexcept {
    return g_objScenario.load(std::memory_order_acquire);
}

void OnObjectiveHackComplete(uint32_t team, uintptr_t objEnt, uint32_t prog) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    if (team == 1u)      g_objHacksT1.fetch_add(1u, std::memory_order_relaxed);
    else if (team == 2u) g_objHacksT2.fetch_add(1u, std::memory_order_relaxed);
    const uint32_t cnt = g_hackCompleteCount.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    const ULONGLONG now = GetTickCount64();
    if (!g_firstHackDone.exchange(true, std::memory_order_acq_rel)) {
        g_firstHackTeam.store(team, std::memory_order_release);
        g_firstHackObjEnt.store(objEnt, std::memory_order_release);
        g_firstHackMs.store(now, std::memory_order_release);
    }
    Core::Logger::Log("AUTOTEST",
                      "OBJ_HACK_EVENT #%u team=%u obj=0x%08X prog=%u",
                      cnt, team, static_cast<uint32_t>(objEnt), prog);
    Core::Logger::Flush();
}

bool ShouldTriggerScenario2Flip(uint32_t teamA) noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return false;
    if (g_objScenario.load(std::memory_order_acquire) != 2u) return false;
    if (!g_firstHackDone.load(std::memory_order_acquire)) return false;
    if (g_firstHackTeam.load(std::memory_order_acquire) != teamA) return false;
    const ULONGLONG hMs = g_firstHackMs.load(std::memory_order_acquire);
    const ULONGLONG now = GetTickCount64();
    if (hMs == 0ull || now < hMs + 3000ull) return false;
    return !g_scenario2Flipped.exchange(true, std::memory_order_acq_rel);
}

void ObserveBotMotion(size_t botSlot,
                      uint8_t team,
                      uint8_t classId,
                      uint8_t gait,
                      uint8_t tacState,
                      bool inCover,
                      bool isInteracting,
                      bool isAlive,
                      bool weaponArmed,
                      const float pos[3],
                      const float aimDir[3],
                      const float navGoal[3],
                      bool hasNavGoal,
                      ULONGLONG nowMs) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || botSlot >= kMaxBots) return;

    std::lock_guard<std::mutex> lock(g_dataMu);
    BotMotionTracker& b = g_bots[botSlot];
    b.seen = true;
    b.team = team;
    b.classId = classId;
    if (weaponArmed) {
        b.everArmed = true;
    }

    if (pos) {
        b.curPos[0] = pos[0];
        b.curPos[1] = pos[1];
        b.curPos[2] = pos[2];
        b.hasCurPos = true;
    }
    if (!isAlive || !weaponArmed || !pos) {
        b.hasLastPos = false;
        ResetBotWindow(b);
        return;
    }

    if (b.hasLastPos) {
        const float dx = pos[0] - b.lastPos[0];
        const float dy = pos[1] - b.lastPos[1];
        const float dz = pos[2] - b.lastPos[2];
        const float step3d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (step3d > 12.0f) {
            // Teleport / respawn jump: do not pollute travel distance or sliding window
            ResetBotWindow(b);
        } else {
            b.totalDistM += static_cast<double>(step3d);
        }
    }
    b.lastPos[0] = pos[0];
    b.lastPos[1] = pos[1];
    b.lastPos[2] = pos[2];
    b.hasLastPos = true;

    const bool activeMoveGait = (gait == 1u || gait == 2u); // Walk or Sprint
    if (!activeMoveGait || inCover || isInteracting) {
        ResetBotWindow(b);
        return;
    }

    if (b.moveWindowStartMs == 0) {
        b.moveWindowStartMs = nowMs;
    }
    if (b.lastSampleMs != 0 && nowMs >= b.lastSampleMs && (nowMs - b.lastSampleMs) < kSampleIntervalMs) {
        return;
    }
    b.lastSampleMs = nowMs;

    float yawRad = 0.0f;
    if (aimDir) {
        yawRad = std::atan2(aimDir[1], aimDir[0]);
    }
    const MotionSample smp{ pos[0], pos[1], pos[2], yawRad, nowMs };
    if (b.ringCount < kMaxSamples) {
        const size_t idx = (b.ringHead + b.ringCount) % kMaxSamples;
        b.ring[idx] = smp;
        ++b.ringCount;
    } else {
        b.ring[b.ringHead] = smp;
        b.ringHead = (b.ringHead + 1u) % kMaxSamples;
    }

    const bool cooldownOk = (b.lastAnomalyMs == 0 || (nowMs - b.lastAnomalyMs) >= kAnomalyCooldownMs);
    const ULONGLONG mStart = g_matchStartMs.load(std::memory_order_relaxed);
    const float matchSec = (mStart > 0 && nowMs >= mStart) ? static_cast<float>(nowMs - mStart) * 0.001f : 0.0f;

    // 1.0s moving-in-place detector: continuous walk/sprint >= 1.0s while 3D coordinates remain unchanged
    if (b.ringCount >= 4u && nowMs >= b.moveWindowStartMs && (nowMs - b.moveWindowStartMs) >= 1000ull) {
        const MotionSample& newest1s = b.ring[(b.ringHead + b.ringCount - 1u) % kMaxSamples];
        size_t refIdx = 0u;
        bool haveRef1s = false;
        for (size_t k = b.ringCount; k > 0u; --k) {
            const size_t posIdx = k - 1u;
            const MotionSample& cand = b.ring[(b.ringHead + posIdx) % kMaxSamples];
            if (newest1s.tMs >= cand.tMs && (newest1s.tMs - cand.tMs) >= 900ull) {
                refIdx = posIdx;
                haveRef1s = true;
                break;
            }
        }
        if (haveRef1s) {
            const MotionSample& ref1s = b.ring[(b.ringHead + refIdx) % kMaxSamples];
            const float dx3 = newest1s.x - ref1s.x;
            const float dy3 = newest1s.y - ref1s.y;
            const float dz3 = newest1s.z - ref1s.z;
            const float d3 = std::sqrt(dx3 * dx3 + dy3 * dy3 + dz3 * dz3);
            if (d3 <= 0.15f && cooldownOk) {
                float path1s = 0.0f;
                float maxDisp1s = d3;
                for (size_t k = refIdx + 1u; k < b.ringCount; ++k) {
                    const MotionSample& cur = b.ring[(b.ringHead + k) % kMaxSamples];
                    const MotionSample& prev = b.ring[(b.ringHead + k - 1u) % kMaxSamples];
                    const float sx = cur.x - prev.x;
                    const float sy = cur.y - prev.y;
                    const float sz = cur.z - prev.z;
                    path1s += std::sqrt(sx * sx + sy * sy + sz * sz);
                    const float rx = cur.x - ref1s.x;
                    const float ry = cur.y - ref1s.y;
                    const float rz = cur.z - ref1s.z;
                    const float distRef = std::sqrt(rx * rx + ry * ry + rz * rz);
                    if (distRef > maxDisp1s) {
                        maxDisp1s = distRef;
                    }
                }
                if (maxDisp1s <= 0.20f && path1s <= 0.30f) {
                    const float span1s = static_cast<float>(newest1s.tMs - ref1s.tMs) * 0.001f;
                    b.lastAnomalyMs = nowMs;
                    b.stuckCount++;

                    AnomalyEvent ev{};
                    std::snprintf(ev.kind, sizeof(ev.kind), "STUCK_MOVE_1S");
                    ev.botSlot = static_cast<uint32_t>(botSlot + 1u);
                    ev.team = team;
                    ev.gait = gait;
                    ev.tacState = tacState;
                    ev.elapsedMatchSec = matchSec;
                    ev.pos[0] = pos[0]; ev.pos[1] = pos[1]; ev.pos[2] = pos[2];
                    ev.hasGoal = hasNavGoal;
                    if (hasNavGoal && navGoal) {
                        ev.goal[0] = navGoal[0]; ev.goal[1] = navGoal[1]; ev.goal[2] = navGoal[2];
                    }
                    ev.pathLenM = path1s;
                    ev.netDispM = d3;
                    if (g_anomalies.size() < kMaxAnomalies) {
                        g_anomalies.push_back(ev);
                    }
                    Core::Logger::Log(
                        "AUTOTEST",
                        "STUCK_MOVE_1S Bot[%zu] pos=(%.2f,%.2f,%.2f) goal=(%.2f,%.2f,%.2f) gait=%u tac=%u span=%.2fs L=%.2fm D3=%.2fm",
                        botSlot + 1u, pos[0], pos[1], pos[2],
                        ev.goal[0], ev.goal[1], ev.goal[2],
                        gait, tacState, span1s, path1s, d3);
                    Core::Logger::Flush();
                    return;
                }
            }
        }
    }

    const ULONGLONG windowTargetMs = static_cast<ULONGLONG>(g_cfg.autoTestSpinWindowSec * 1000.0f);
    if (b.ringCount < 6u || nowMs < b.moveWindowStartMs || (nowMs - b.moveWindowStartMs) < windowTargetMs) {
        return;
    }

    const MotionSample& oldest = b.ring[b.ringHead];
    const MotionSample& newest = b.ring[(b.ringHead + b.ringCount - 1u) % kMaxSamples];
    if (newest.tMs <= oldest.tMs) return;
    const double spanMs = static_cast<double>(newest.tMs - oldest.tMs);
    if (spanMs < static_cast<double>(windowTargetMs) * 0.85) {
        return;
    }

    float pathLenM = 0.0f;
    float cx = 0.0f;
    float cy = 0.0f;
    float cumYawRad = 0.0f;
    for (size_t k = 0; k < b.ringCount; ++k) {
        const MotionSample& cur = b.ring[(b.ringHead + k) % kMaxSamples];
        cx += cur.x;
        cy += cur.y;
        if (k > 0) {
            const MotionSample& prev = b.ring[(b.ringHead + k - 1u) % kMaxSamples];
            const float dx = cur.x - prev.x;
            const float dy = cur.y - prev.y;
            pathLenM += std::sqrt(dx * dx + dy * dy);
            cumYawRad += std::fabs(WrapAngleDeltaRad(cur.yawRad - prev.yawRad));
        }
    }
    cx /= static_cast<float>(b.ringCount);
    cy /= static_cast<float>(b.ringCount);

    float maxRadiusM = 0.0f;
    for (size_t k = 0; k < b.ringCount; ++k) {
        const MotionSample& cur = b.ring[(b.ringHead + k) % kMaxSamples];
        const float dx = cur.x - cx;
        const float dy = cur.y - cy;
        const float r = std::sqrt(dx * dx + dy * dy);
        if (r > maxRadiusM) maxRadiusM = r;
    }

    const float ndx = newest.x - oldest.x;
    const float ndy = newest.y - oldest.y;
    const float netDispM = std::sqrt(ndx * ndx + ndy * ndy);
    const float efficiency = (pathLenM > 0.01f) ? (netDispM / pathLenM) : 0.0f;
    constexpr float kRadToDeg = 57.2957795f;
    const float cumYawDeg = cumYawRad * kRadToDeg;

    const bool spinCond =
        (pathLenM >= g_cfg.autoTestSpinMinPathM) &&
        (netDispM <= g_cfg.autoTestSpinMaxNetM) &&
        (efficiency <= g_cfg.autoTestSpinMaxEff) &&
        (maxRadiusM <= g_cfg.autoTestSpinMaxRadiusM);

    // Out-of-combat pacing oscillation detector (tacState==0 walking >= 4.0m with low net progress <= 2.2m)
    if (tacState == 0u && !inCover && !isInteracting &&
        pathLenM >= 4.0f && netDispM <= 2.2f &&
        (b.lastPacingCheckMs == 0ull || (nowMs >= b.lastPacingCheckMs && (nowMs - b.lastPacingCheckMs) >= 4500ull))) {
        b.lastPacingCheckMs = nowMs;
        b.aimlessPacingEvents++;
    }

    if (spinCond) {
        b.consecSpinHits++;
        if (cooldownOk && (b.consecSpinHits >= 2u || cumYawDeg >= 270.0f)) {
            b.lastAnomalyMs = nowMs;
            b.spinCount++;
            b.consecSpinHits = 0;

            AnomalyEvent ev{};
            std::snprintf(ev.kind, sizeof(ev.kind), "SPIN_LOOP");
            ev.botSlot = static_cast<uint32_t>(botSlot + 1u);
            ev.team = team;
            ev.gait = gait;
            ev.tacState = tacState;
            ev.elapsedMatchSec = matchSec;
            ev.pos[0] = pos[0]; ev.pos[1] = pos[1]; ev.pos[2] = pos[2];
            ev.hasGoal = hasNavGoal;
            if (hasNavGoal && navGoal) {
                ev.goal[0] = navGoal[0]; ev.goal[1] = navGoal[1]; ev.goal[2] = navGoal[2];
            }
            ev.pathLenM = pathLenM;
            ev.netDispM = netDispM;
            ev.efficiency = efficiency;
            ev.radiusM = maxRadiusM;
            ev.cumYawDeg = cumYawDeg;
            if (g_anomalies.size() < kMaxAnomalies) {
                g_anomalies.push_back(ev);
            }

            Core::Logger::Log(
                "AUTOTEST",
                "SPIN_LOOP Bot[%zu] pos=(%.2f,%.2f,%.2f) goal=(%.2f,%.2f,%.2f) gait=%u tac=%u L=%.2fm D=%.2fm eff=%.2f R=%.2fm yaw=%.0fdeg",
                botSlot + 1u, pos[0], pos[1], pos[2],
                ev.goal[0], ev.goal[1], ev.goal[2],
                gait, tacState, pathLenM, netDispM, efficiency, maxRadiusM, cumYawDeg);
            Core::Logger::Flush();
        }
        return;
    }
    b.consecSpinHits = 0;

    const ULONGLONG stuckTargetMs = static_cast<ULONGLONG>(g_cfg.autoTestStuckMinMoveSec * 1000.0f);
    const bool stuckCond =
        ((nowMs - b.moveWindowStartMs) >= stuckTargetMs) &&
        (pathLenM <= g_cfg.autoTestStuckMaxPathM) &&
        (netDispM <= 0.65f);

    if (stuckCond && cooldownOk) {
        b.lastAnomalyMs = nowMs;
        b.stuckCount++;

        AnomalyEvent ev{};
        std::snprintf(ev.kind, sizeof(ev.kind), "STUCK_MOVE");
        ev.botSlot = static_cast<uint32_t>(botSlot + 1u);
        ev.team = team;
        ev.gait = gait;
        ev.tacState = tacState;
        ev.elapsedMatchSec = matchSec;
        ev.pos[0] = pos[0]; ev.pos[1] = pos[1]; ev.pos[2] = pos[2];
        ev.hasGoal = hasNavGoal;
        if (hasNavGoal && navGoal) {
            ev.goal[0] = navGoal[0]; ev.goal[1] = navGoal[1]; ev.goal[2] = navGoal[2];
        }
        ev.pathLenM = pathLenM;
        ev.netDispM = netDispM;
        ev.efficiency = efficiency;
        ev.radiusM = maxRadiusM;
        ev.cumYawDeg = cumYawDeg;
        if (g_anomalies.size() < kMaxAnomalies) {
            g_anomalies.push_back(ev);
        }

        Core::Logger::Log(
            "AUTOTEST",
            "STUCK_MOVE Bot[%zu] pos=(%.2f,%.2f,%.2f) goal=(%.2f,%.2f,%.2f) gait=%u tac=%u L=%.2fm D=%.2fm",
            botSlot + 1u, pos[0], pos[1], pos[2],
            ev.goal[0], ev.goal[1], ev.goal[2],
            gait, tacState, pathLenM, netDispM);
        Core::Logger::Flush();
    }
}

bool ShouldExitProcess(DWORD* outExitCode) noexcept {
    if (!g_enabled.load(std::memory_order_acquire) || !g_exitRequested.load(std::memory_order_acquire)) {
        return false;
    }
    if (outExitCode) {
        *outExitCode = g_exitCode.load(std::memory_order_acquire);
    }
    return true;
}

void WriteFinalReport() noexcept {
    if (!g_enabled.load(std::memory_order_acquire)) return;
    WriteFinalReportInternal(GetTickCount64());
    WriteLiveStateSnapshot(GetTickCount64());
}

} // namespace AutoTest
