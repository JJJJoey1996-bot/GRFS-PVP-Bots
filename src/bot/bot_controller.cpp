#include "bot/bot_controller.hpp"
#include "core/logger.hpp"
#include "core/mem.hpp"
#include "game/managers.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace BotController {
namespace {

enum class CombatState : uint8_t {
    Idle = 0,
    Acquiring,
    BurstFire,
    BurstPause,
    Reloading
};

enum class TacticalState : uint8_t {
    Patrol = 0,
    EngageOpen,
    MoveToCover,
    InCoverHidden,
    CoverBlindFire,
    CoverAdsFire
};

enum class MoveGait : uint8_t {
    Idle = 0,
    Walk,
    Sprint
};

#pragma pack(push, 1)
struct NativeCoverInfo {
    uint8_t  valid0;      // +0x00 baked cover type bitmask ((valid0 & 0x04) != 0 = Low crouch cover; 0x01/0x02 = High stand wall)
    uint8_t  isHigh;      // +0x01 baked valid/enabled flag (1 for valid covers; do NOT treat as High/Low)
    uint8_t  edgeFlags;   // +0x02 corner/low edge bitmask (bit 0x01/0x02 = left/right edge, 0x03 = both, 0x04 = low)
    uint8_t  pad03;       // +0x03
    float    dir[3];      // +0x04..+0x0C
    uint32_t u10;         // +0x10
    uint32_t u14;         // +0x14
    float    pos[3];      // +0x18..+0x20
    uint8_t  b24;         // +0x24
    uint8_t  pad25[3];    // +0x25..+0x27
    uint32_t u28;         // +0x28
    uint32_t u2C;         // +0x2C
};
#pragma pack(pop)
static_assert(sizeof(NativeCoverInfo) == 0x30);

#pragma pack(push, 1)
struct NativeFireParams {
    uint8_t  b0;             // +0x00 = 0
    uint8_t  b1;             // +0x01 = 0
    uint8_t  pad02[2];       // +0x02 = 0
    uint32_t mode;           // +0x04 = *(u32*)(wpn + 0x184)
    float    spread;         // +0x08 = 0.0f
    float    muzzlePos[3];   // +0x0C..+0x14
    float    aimOrigin[3];   // +0x18..+0x20
    float    aimDir[3];      // +0x24..+0x2C (normalized)
    float    targetPos[3];   // +0x30..+0x38
    uint16_t targetHandle;   // +0x3C
    uint16_t pad3E;          // +0x3E = 0
    uint32_t targetBone;     // +0x40 = 0
    uint8_t  b44;            // +0x44 = 0
    uint8_t  b45;            // +0x45 = 1
    uint8_t  b46;            // +0x46 = 0
    uint8_t  pad47;          // +0x47 = 0
    uint32_t u48;            // +0x48 = 0
    uint32_t u4C;            // +0x4C = 0
    float    f50;            // +0x50 = *(float*)(wpn + 0x4E0)
    uint8_t  b54;            // +0x54 = *(uint8_t*)(wpn + 0x4E4)
    uint8_t  b55;            // +0x55 = 1
    uint8_t  b56;            // +0x56 = 1
    uint8_t  b57;            // +0x57 = 0
    uint8_t  zero58[0x10];   // +0x58..+0x67 = 0
};
#pragma pack(pop)
static_assert(sizeof(NativeFireParams) == 0x68);

#pragma pack(push, 1)
struct NavWaypoint28 {
    float    pos[3];    // +0x00
    uint32_t linkType;  // +0x0C (5 = crossing mid, 6..13 = crossing entry/exit)
    uint32_t meta[3];   // +0x10..+0x18
};
#pragma pack(pop)
static_assert(sizeof(NavWaypoint28) == 0x1Cu);

struct BotAiState {
    uintptr_t   boundEntity   = 0;
    ULONGLONG   armedAtMs     = 0;
    ULONGLONG   moveStartMs   = 0;
    ULONGLONG   lastDiagLogMs = 0;
    float       strafeTimerSec = 0.0f;
    float       strafeFlipSec  = 2.2f;
    int         strafeDir      = 1;
    CombatState combatState    = CombatState::Idle;
    float       stateTimerSec  = 0.0f;
    bool        triggerHeld    = false;
    uint32_t    shotsFired     = 0;
    uint32_t    bulletsSpawned = 0;
    uint32_t    reloadsDone    = 0;
    bool        loggedInitDiag = false;
    bool        loggedMoveDiag = false;
    bool        loggedLateMoveDiag = false;
    bool        loggedOutOfAmmo = false;
    bool        hasInitPos     = false;
    float       initPos[3]{};
    uint32_t    prngState      = 0x13572468u;
    bool        hasSmoothedAim = false;
    float       smoothAimDir[3]{ 1.0f, 0.0f, 0.0f };
    uint8_t     currentAimMode = 0;
    float       lastHp         = -1.0f;
    ULONGLONG   alertUntilMs   = 0;
    ULONGLONG   lastSeenTargetMs = 0;
    uintptr_t   lastTargetEnt  = 0;
    ULONGLONG   lastLosCheckMs = 0;
    bool        cachedLosClear = true;
    bool        cachedAimAtHead = false;
    uint32_t    losLogsLeft    = 6;
    uint32_t    burstShots     = 0;
    float       swayPhase      = 0.0f;
    bool        nativeReloadTriggered = false;
    bool        firstBurstAfterAcquire = true;
    bool        adsPostureActive       = false;
    bool        crouchPostureActive    = false;
    bool        rushPostureActive      = false;
    MoveGait    activeGait             = MoveGait::Idle;
    uint32_t    gaitDiagLogsLeft       = 10;
    bool        loggedPhysicsUnlock    = false;

    // Sensor grenade through-wall outline sync state
    bool        sensorSpotted          = false;
    uint16_t    sensorOwnerHandle      = 0;
    uint32_t    sensorDiagLogsLeft     = 10;

    // Navigation & obstacle avoidance state
    uintptr_t   pendingPathObj         = 0;
    ULONGLONG   lastNavReqMs           = 0;
    float       navGoalPos[3]{};
    bool        hasNavGoal             = false;
    NavWaypoint28 navWaypoints[64]{};
    uint32_t    navWaypointCount       = 0;
    uint32_t    navWaypointIdx         = 0;
    uint8_t     navFailCount           = 0;
    uint32_t    navDiagLogsLeft        = 6;
    bool        crossingActive         = false;
    bool        ladderActive           = false;
    uint8_t     ladderTargetRung       = 0;
    ULONGLONG   crossingStartMs        = 0;
    ULONGLONG   crossingCooldownUntilMs = 0;
    ULONGLONG   ladderWaitStartMs      = 0;
    uint32_t    crossingDiagLogsLeft   = 12;
    uint8_t     crossingFailCount      = 0;
    float       stuckRefPos[3]{};
    bool        hasStuckRef            = false;
    float       stuckTimerSec          = 0.0f;
    uint8_t     consecStuckCount       = 0;
    float       detourTimerSec         = 0.0f;
    float       detourSign             = 1.0f;
    ULONGLONG   lastFeelerMs           = 0;
    float       feelerBiasYaw          = 0.0f;
    float       detourWorldDir[2]{};
    ULONGLONG   yieldUntilMs           = 0;
    ULONGLONG   gaitHoldUntilMs        = 0;
    uint32_t    baseLeashLogsLeft      = 6;
    bool        hasLiveContact         = false;
    ULONGLONG   grenadeStartMs         = 0;
    ULONGLONG   grenadeCooldownUntilMs = 0;
    ULONGLONG   weaponSwapCooldownUntilMs = 0;
    ULONGLONG   lastSuppressLogMs      = 0;
    float       targetCampAnchor[3]{};
    float       targetCampSec          = 0.0f;
    bool        loggedGrenadeEmpty     = false;
    uint32_t    channelDiagLogsLeft    = 10;

    // Tactical cover & patrol state
    TacticalState tacState             = TacticalState::Patrol;
    float       tacTimerSec            = 0.0f;
    uint32_t    coverId                = 0xFFFFFFFFu;
    uint8_t     coverIsHigh            = 0;
    float       coverStandPos[3]{};
    float       coverPeekPos[3]{};
    float       coverNormal[2]{ 1.0f, 0.0f };
    bool        hasCover               = false;
    uint32_t    coverPeeksDone         = 0;
    ULONGLONG   lastCoverSearchMs      = 0;
    float       lastKnownTargetPos[3]{};
    bool        hasLastKnownTarget     = false;
    float       patrolGoalPos[3]{};
    bool        hasPatrolGoal          = false;
    uint32_t    coverDiagLogsLeft      = 8;

    // v0.16 / v0.17 / v0.18b: Native Cover & CoverTestMode state
    bool        inNativeCover          = false;
    uint8_t     coverTestPhase         = 0; // 0=Seek, 1=Walk/SwapToCover, 2=NativeIdle, 3=NativeSlide, 4=Leave, 5=NativeAdsPeek
    int8_t      coverSlideSign         = 1;
    uint8_t     coverSlideCycles       = 0;
    bool        coverSlideLoggedThisLeg= false;
    float       coverOutNormal[3]{ 1.0f, 0.0f, 0.0f };
    uint32_t    coverTestDiagLogsLeft  = 12;
    bool        loggedNoCoverTest      = false;
    float       coverApproachLastPos[3]{};
    bool        hasCoverApproachPos    = false;
    float       coverApproachStuckSec  = 0.0f;
    bool        coverAdsPeekDone       = false;
    bool        coverPreferLongTransfer= false;
    uint8_t     coverEdgeFlags         = 0;
    bool        coverSwapPostureActive = false;
    bool        coverSwapFallbackRush  = false;
    bool        inCoverTestSession     = false;
    bool        coverPeekPreferCorner  = false;
    uint8_t     coverActivePeekMode    = 0; // 0=Idle/Tucked, 1=LT ADS, 2=Blindfire
    ULONGLONG   coverPeekFireReadyMs   = 0;
    ULONGLONG   lastAutoVaultProbeMs   = 0;

    // v0.21 / v0.22 / v0.23: Conflict objective terminal interaction state
    bool        isInteractingObj       = false;
    uintptr_t   interactUsableEnt      = 0;
    uint16_t    interactUsableHandle   = 0;
    ULONGLONG   interactStartMs        = 0;
    ULONGLONG   lastInteractDiagMs     = 0;
    ULONGLONG   interactCooldownUntilMs = 0;
    float       peakInteractAnimProg   = 0.0f;
    bool        interactCompletedSent  = false;
    uint32_t    objDiagLogsLeft        = 16;

    void ResetForEntity(uintptr_t ent, uint32_t slotIdx) noexcept {
        boundEntity    = ent;
        armedAtMs      = 0;
        moveStartMs    = 0;
        lastDiagLogMs  = 0;
        strafeTimerSec = 0.0f;
        strafeFlipSec  = 2.6f + 0.40f * static_cast<float>(slotIdx % 4);
        strafeDir      = (slotIdx % 2 == 0) ? 1 : -1;
        combatState    = CombatState::Idle;
        stateTimerSec  = 0.0f;
        triggerHeld    = false;
        shotsFired     = 0;
        bulletsSpawned = 0;
        reloadsDone    = 0;
        loggedInitDiag = false;
        loggedMoveDiag = false;
        loggedLateMoveDiag = false;
        loggedOutOfAmmo = false;
        hasInitPos     = false;
        initPos[0] = initPos[1] = initPos[2] = 0.0f;
        prngState = 0x9E3779B9u ^ (slotIdx * 0x45D9F3Bu) ^ static_cast<uint32_t>(ent);
        if (prngState == 0) prngState = 0x12345678u;
        hasSmoothedAim = false;
        smoothAimDir[0] = 1.0f;
        smoothAimDir[1] = 0.0f;
        smoothAimDir[2] = 0.0f;
        currentAimMode = 0;
        lastHp         = -1.0f;
        alertUntilMs   = 0;
        lastSeenTargetMs = 0;
        lastTargetEnt  = 0;
        lastLosCheckMs = 0;
        cachedLosClear = true;
        cachedAimAtHead = false;
        losLogsLeft    = 6;
        burstShots     = 0;
        swayPhase      = 0.7f * static_cast<float>(slotIdx);
        nativeReloadTriggered = false;
        firstBurstAfterAcquire = true;
        adsPostureActive       = false;
        crouchPostureActive    = false;
        rushPostureActive      = false;
        activeGait             = MoveGait::Idle;
        gaitDiagLogsLeft       = 10;
        loggedPhysicsUnlock    = false;

        sensorSpotted          = false;
        sensorOwnerHandle      = 0;
        sensorDiagLogsLeft     = 10;

        pendingPathObj         = 0;
        lastNavReqMs           = 0;
        navGoalPos[0] = navGoalPos[1] = navGoalPos[2] = 0.0f;
        hasNavGoal             = false;
        std::memset(navWaypoints, 0, sizeof(navWaypoints));
        navWaypointCount       = 0;
        navWaypointIdx         = 0;
        navFailCount           = 0;
        navDiagLogsLeft        = 6;
        crossingActive         = false;
        ladderActive           = false;
        ladderTargetRung       = 0;
        crossingStartMs        = 0;
        crossingCooldownUntilMs = 0;
        ladderWaitStartMs      = 0;
        crossingDiagLogsLeft   = 12;
        crossingFailCount      = 0;
        stuckRefPos[0] = stuckRefPos[1] = stuckRefPos[2] = 0.0f;
        hasStuckRef            = false;
        stuckTimerSec          = 0.0f;
        consecStuckCount       = 0;
        detourTimerSec         = 0.0f;
        detourSign             = (slotIdx % 2 == 0) ? 1.0f : -1.0f;
        lastFeelerMs           = 0;
        feelerBiasYaw          = 0.0f;
        detourWorldDir[0]      = 0.0f;
        detourWorldDir[1]      = 0.0f;
        yieldUntilMs           = 0;
        gaitHoldUntilMs        = 0;
        baseLeashLogsLeft      = 6;
        hasLiveContact         = false;
        grenadeStartMs         = 0;
        grenadeCooldownUntilMs = 0;
        weaponSwapCooldownUntilMs = 0;
        lastSuppressLogMs      = 0;
        targetCampAnchor[0] = targetCampAnchor[1] = targetCampAnchor[2] = 0.0f;
        targetCampSec          = 0.0f;
        loggedGrenadeEmpty     = false;
        channelDiagLogsLeft    = 10;

        tacState               = TacticalState::Patrol;
        tacTimerSec            = 0.0f;
        coverId                = 0xFFFFFFFFu;
        coverIsHigh            = 0;
        coverStandPos[0] = coverStandPos[1] = coverStandPos[2] = 0.0f;
        coverPeekPos[0] = coverPeekPos[1] = coverPeekPos[2] = 0.0f;
        coverNormal[0] = 1.0f;
        coverNormal[1] = 0.0f;
        hasCover               = false;
        coverPeeksDone         = 0;
        lastCoverSearchMs      = 0;
        lastKnownTargetPos[0] = lastKnownTargetPos[1] = lastKnownTargetPos[2] = 0.0f;
        hasLastKnownTarget     = false;
        patrolGoalPos[0] = patrolGoalPos[1] = patrolGoalPos[2] = 0.0f;
        hasPatrolGoal          = false;
        coverDiagLogsLeft      = 8;

        inNativeCover          = false;
        coverTestPhase         = 0;
        coverSlideSign         = (slotIdx % 2 == 0) ? 1 : -1;
        coverSlideCycles       = 0;
        coverSlideLoggedThisLeg= false;
        coverOutNormal[0]      = 1.0f;
        coverOutNormal[1]      = 0.0f;
        coverOutNormal[2]      = 0.0f;
        coverTestDiagLogsLeft  = 12;
        loggedNoCoverTest      = false;
        coverApproachLastPos[0] = coverApproachLastPos[1] = coverApproachLastPos[2] = 0.0f;
        hasCoverApproachPos    = false;
        coverApproachStuckSec  = 0.0f;
        coverAdsPeekDone       = false;
        coverPreferLongTransfer= false;
        coverEdgeFlags         = 0;
        coverSwapPostureActive = false;
        coverSwapFallbackRush  = false;
        inCoverTestSession     = false;
        coverPeekPreferCorner  = false;
        coverActivePeekMode    = 0;
        coverPeekFireReadyMs   = 0;
        lastAutoVaultProbeMs   = 0;
        isInteractingObj       = false;
        interactUsableEnt      = 0;
        interactUsableHandle   = 0;
        interactStartMs        = 0;
        lastInteractDiagMs     = 0;
        interactCooldownUntilMs = 0;
        peakInteractAnimProg   = 0.0f;
        interactCompletedSent  = false;
        objDiagLogsLeft        = 16;
    }
};

using EntGetVecFn         = float*   (__thiscall*)(void* thisPtr, float* out3, uint32_t zero);
using EntGetBonePosFn     = void     (__thiscall*)(void* thisPtr, float* out3, uint32_t boneId);
using EntGetWeaponFn      = void*    (__thiscall*)(void* thisPtr);
using EntStopMoveFn       = void     (__thiscall*)(void* thisPtr);
using EntSetMoveDirFn     = void     (__thiscall*)(void* thisPtr, const float* dir3, float speed01, uint32_t bFlag);
using EntSetMoveParamsFn  = void     (__thiscall*)(void* thisPtr, float speed01, float yawRad, float f528, float f52c, uint32_t b530);
using EntSetAimPosFn      = uint8_t  (__thiscall*)(void* thisPtr, float x, float y, float z, float speed, uint32_t flags);
using EntSetAimModeFn     = void     (__thiscall*)(void* thisPtr, uint32_t aimMode);
using EntEnterCoverFn     = void     (__thiscall*)(void* thisPtr, const float* coverNormal3, uint32_t bFacingRight, uint32_t coverHeightEnum);
using EntLeaveCoverFn     = void     (__thiscall*)(void* thisPtr);
using EntSetCoverPostFn   = void     (__thiscall*)(void* thisPtr, uint32_t enable, uint32_t checkLocal);
using EntStartReloadFn    = void*    (__stdcall*)(void* entity);
using EntStartCoverAct87Fn= void*    (__stdcall*)(void* entity);
using EntUpdateLocoFn     = void     (__stdcall*)(void* entity);
using WeaponTriggerFn     = uint8_t  (__thiscall*)(void* wpn, uint32_t pullTrigger, const NativeFireParams* fp);
using WeaponSpawnBulletFn = void     (__thiscall*)(void* wpn);
using ApiAnimCheckFlagFn  = uint8_t  (__cdecl*)(void* pGao, uint32_t flagId);
using ApiAnimGetChannelFn = int32_t  (__cdecl*)(void* pGao, uint32_t chId);
using RayCastSubmitFn     = uint32_t*(__fastcall*)(const float* startPos, void* /*edx*/, uint32_t* outHandle,
                                                   const float* endPos, uint32_t f1, uint32_t f2,
                                                   void* const* ignores, uint32_t ignoreCnt,
                                                   float radius, uint32_t bFlag, uint32_t queueId);
using RayCastFlushFn      = void     (__cdecl*)(uint32_t queueId, uint32_t wait);
using RayCastIsReadyFn    = uint8_t  (__cdecl*)(uint32_t handle);
using RayCastGetHitsFn    = uint8_t  (__cdecl*)(uint32_t handle, void** outHits, uint32_t* outCount);
using ApiCoverFindNearestFn  = uint32_t (__cdecl*)(const float* pos3, float radius, uint32_t onlyHigh);
using ApiCoverIsValidFn      = uint8_t  (__cdecl*)(uint32_t coverId);
using ApiCoverGetInfoPrepFn  = uint32_t (__cdecl*)(uint32_t coverId);
using ApiCoverFindInCylFn    = uint32_t (__cdecl*)(const float* cyl5Floats, uint32_t maxCount, uint32_t arg2Zero, uint32_t arg3One);
using ApiCoverListCountFn    = uint32_t (__cdecl*)(uint32_t listHandle);
using ApiCoverListGetIdFn    = uint32_t (__cdecl*)(uint32_t listHandle, uint32_t idx);
using ApiCoverListValidFn    = uint8_t  (__cdecl*)(uint32_t listHandle);
using ApiCoverListReleaseFn  = void     (__cdecl*)(uint32_t listHandle);
using EngineGetCoverInfoFn   = const void* (__thiscall*)(void* engineApi);
using ApiNavPathRequestFn    = void*    (__cdecl*)(uint32_t navGraphZero, const float* start3, const float* end3,
                                                   const void* params5F0, uint32_t paramsSize5F0);
using ApiNavPathReleaseFn    = void     (__cdecl*)(void* pathObj);
using ApiGaoAnimProgressFn   = float    (__cdecl*)(void* pGao, uint32_t channel);
using EntStartUseObjAct46Fn  = void*    (__stdcall*)(void* ent);
using UsableObjSendCompFn    = void*    (__stdcall*)(void* usableObj);
using UsableObjFindObjFn     = void*    (__stdcall*)(void* usableObj, void* playerEnt);
using UsableObjCommitCompFn  = void     (__stdcall*)(void* usableObj, void* netPlayer);
using GameModeObjHackedFn    = void     (__stdcall*)(void* objEnt, void* netPlayer);
using EntStartVaultAct10Fn   = void*    (__stdcall*)(void* ent);
using EntStartCrossAct11Fn   = void*    (__stdcall*)(void* ent);
using ActSetVec3Fn           = void     (__thiscall*)(void* actPtr, float x, float y, float z);
using FindNearestLadderFn    = void*    (__cdecl*)(float x, float y, float z, uint32_t* outIsTop);
using LadderRefResolveFn     = void*    (__thiscall*)(void* ladderRef);
using EntStartLadderAct2DFn  = void*    (__stdcall*)(void* ent);
using ApiGaoGetDirFn         = void     (__cdecl*)(void* pGao, float* outDir3);
using ApiGaoGetKeyFn         = uint32_t (__cdecl*)(void* pGao);

std::atomic<bool>   g_enabled{true};
std::atomic<bool>   g_coverTestMode{false};
std::atomic<bool>   g_coverRecEnabled{true};
std::atomic<uint32_t> g_coverRecMarkReq{0};
std::atomic<bool>   g_coverRecResetReq{false};
std::atomic<bool>   g_resetRequested{false};
std::atomic<uintptr_t> g_lastAiBase{0};
BotAiState          g_states[kMaxBotSlots]{};
LARGE_INTEGER       g_qpcFreq{};
LARGE_INTEGER       g_qpcLast{};
bool                g_qpcInit = false;
uint32_t            g_losConsecFailures = 0;
bool                g_losDisabledByErr = false;
uint32_t            g_navConsecFailures = 0;
bool                g_navDisabledByErr = false;
uint32_t            g_coverConsecFailures = 0;
bool                g_coverDisabledByErr = false;

float NextRand01(uint32_t& state) noexcept {
    // xorshift32 -> [0.0f, +1.0f]
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x ? x : 0xA5A55A5Au;
    return static_cast<float>(state & 0xFFFFu) / 65535.0f;
}

float NextRandSigned(uint32_t& state) noexcept {
    return NextRand01(state) * 2.0f - 1.0f;
}

float ComputeDeltaSeconds() noexcept {
    if (!g_qpcInit) {
        QueryPerformanceFrequency(&g_qpcFreq);
        QueryPerformanceCounter(&g_qpcLast);
        g_qpcInit = true;
        return 0.016f;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const LONGLONG diff = now.QuadPart - g_qpcLast.QuadPart;
    g_qpcLast = now;
    if (g_qpcFreq.QuadPart <= 0 || diff <= 0) {
        return 0.0f;
    }
    double dt = static_cast<double>(diff) / static_cast<double>(g_qpcFreq.QuadPart);
    if (dt > 0.1) dt = 0.1;
    if (dt < 0.0) dt = 0.0;
    return static_cast<float>(dt);
}

// --- POD-only SEH helpers (no C++ destructors in scope) ---
LONG SehFilter(EXCEPTION_POINTERS* ep, uint32_t* outCode) noexcept {
    if (outCode && ep && ep->ExceptionRecord) {
        *outCode = ep->ExceptionRecord->ExceptionCode;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

bool ValidatePlayerEntity(uintptr_t ent, uintptr_t aiBase) noexcept {
    if (!ent || !aiBase) return false;
    uintptr_t vt = 0;
    if (!Core::SafeRead(ent + Game::EntityOff::kVtable, vt)) return false;
    return vt == (aiBase + Game::AiRva::kPlayerVtableRva);
}

bool IsEntityAlive(uintptr_t ent) noexcept {
    float hp = 0.0f;
    uint16_t hFlags = 0;
    if (!Core::SafeRead(ent + Game::PlayerOff::kHealth2, hp)) return false;
    if (!Core::SafeRead(ent + Game::PlayerOff::kHealthFlags, hFlags)) return false;
    return hp > 0.0f && (hFlags & 0x02u) != 0u;
}

bool SehReadEntityPos(uintptr_t ent, uintptr_t aiBase, float outPos[3]) noexcept {
    outPos[0] = outPos[1] = outPos[2] = 0.0f;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntGetVecFn>(vtable[Game::AiRva::kPlayerGetPosOff / 4]);
        fn(reinterpret_cast<void*>(ent), outPos, 0);
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
    return std::isfinite(outPos[0]) && std::isfinite(outPos[1]) && std::isfinite(outPos[2]);
}

bool SehReadEntityDir(uintptr_t ent, uintptr_t aiBase, float outDir[3]) noexcept {
    outDir[0] = 1.0f;
    outDir[1] = 0.0f;
    outDir[2] = 0.0f;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntGetVecFn>(vtable[Game::AiRva::kPlayerGetDirOff / 4]);
        fn(reinterpret_cast<void*>(ent), outDir, 0);
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
    return std::isfinite(outDir[0]) && std::isfinite(outDir[1]) && std::isfinite(outDir[2]);
}

bool SehGetBonePos(uintptr_t ent, uintptr_t aiBase, uint32_t boneId, float outPos[3]) noexcept {
    outPos[0] = outPos[1] = outPos[2] = 0.0f;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntGetBonePosFn>(vtable[Game::AiRva::kPlayerGetBonePosOff / 4]);
        fn(reinterpret_cast<void*>(ent), outPos, boneId);
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
    return std::isfinite(outPos[0]) && std::isfinite(outPos[1]) && std::isfinite(outPos[2]);
}

uintptr_t SehGetActiveWeapon(uintptr_t ent, uintptr_t aiBase) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return 0;
    uint32_t exc = 0;
    void* wpn = nullptr;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntGetWeaponFn>(vtable[Game::AiRva::kPlayerGetActiveWeaponOff / 4]);
        wpn = fn(reinterpret_cast<void*>(ent));
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return 0;
    }
    return reinterpret_cast<uintptr_t>(wpn);
}

bool SehSetAimPos(uintptr_t ent, uintptr_t aiBase, float x, float y, float z, float speed) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntSetAimPosFn>(vtable[Game::AiRva::kPlayerSetAimPosOff / 4]);
        fn(reinterpret_cast<void*>(ent), x, y, z, speed, 0u);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehSetMoveDir(uintptr_t ent, uintptr_t aiBase, const float dir[3], float speed01, uint32_t* outOldCapFlags) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uint32_t* pCap = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kMoveCapabilityFlags);
        const uint32_t oldFlags = *pCap;
        if (outOldCapFlags) *outOldCapFlags = oldFlags;
        if ((oldFlags & 0x00200000u) == 0u) {
            *pCap = oldFlags | 0x00200000u;
        }
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntSetMoveDirFn>(vtable[Game::AiRva::kPlayerSetMoveDirOff / 4]);
        fn(reinterpret_cast<void*>(ent), dir, speed01, 0u);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehStopMove(uintptr_t ent, uintptr_t aiBase) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntStopMoveFn>(vtable[Game::AiRva::kPlayerStopMoveOff / 4]);
        fn(reinterpret_cast<void*>(ent));
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehUpdateLocomotion(uintptr_t ent, uintptr_t aiBase, float fallbackDt) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uintptr_t loco = 0;
    if (!Core::SafeRead(ent + Game::PlayerOff::kLocomotionCtrlPtr, loco) || !loco) return false;

    uint8_t* pFlags = reinterpret_cast<uint8_t*>(ent + Game::EntityOff::kFlags);
    uint8_t savedFlags = 0;
    bool flagsChanged = false;
    uint32_t exc = 0;
    __try {
        float* pDt = reinterpret_cast<float*>(ent + Game::PlayerOff::kDeltaTime);
        if (*pDt <= 0.0f || *pDt > 0.1f) {
            *pDt = (fallbackDt > 0.004f && fallbackDt < 0.05f) ? fallbackDt : 0.016f;
        }
        // 0x10162510..0x1016252E passes (flags2C & 1) to cPlayerLocomotionCtrl::vt[+0x20],
        // where 0x102491EF skips locomotion updates when isLocal == 0.
        savedFlags = *pFlags;
        if ((savedFlags & 0x01u) == 0u) {
            *pFlags = static_cast<uint8_t>(savedFlags | 0x01u);
            flagsChanged = true;
        }
        auto fn = reinterpret_cast<EntUpdateLocoFn>(aiBase + Game::AiRva::kPlayerUpdateLocomotion);
        fn(reinterpret_cast<void*>(ent));
        if (flagsChanged) {
            *pFlags = savedFlags;
            flagsChanged = false;
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (flagsChanged) {
            *pFlags = savedFlags;
        }
        return false;
    }
}

bool SehUnlockBotPhysics(uintptr_t ent,
                         uintptr_t aiBase,
                         uint8_t* outOld229E,
                         uint8_t* outNew229E,
                         uint32_t* outOld384,
                         uint32_t* outNew384,
                         uint8_t* out23DB,
                         uint8_t* outLoco1FC) noexcept {
    if (outOld229E) *outOld229E = 0;
    if (outNew229E) *outNew229E = 0;
    if (outOld384)  *outOld384  = 0;
    if (outNew384)  *outNew384  = 0;
    if (out23DB)    *out23DB    = 0;
    if (outLoco1FC) *outLoco1FC = 0;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;

    uint32_t exc = 0;
    __try {
        auto* p229E = reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kRemotePhysicsGateByte);
        auto* p384  = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kCharCtrlFlags);
        const uint8_t old229E = *p229E;
        const uint32_t old384 = *p384;

        // Clear the remote CharacterController lock gate ([+0x229E] bit 0 only read at +0x154C58).
        const uint8_t new229E = static_cast<uint8_t>(old229E & ~0x01u);
        if (new229E != old229E) {
            *p229E = new229E;
        }

        const uintptr_t loco = *reinterpret_cast<uintptr_t*>(ent + Game::PlayerOff::kLocomotionCtrlPtr);
        const uint8_t loco1FC = loco ? *reinterpret_cast<uint8_t*>(loco + Game::LocoOff::kChannel23Active) : 0u;
        if (loco1FC == 0u) {
            if ((*p384 & 0x20u) != 0u) {
                *p384 &= ~0x20u;
            }
            *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kLocoRemoteFrozenFlag) = 0u;
        }

        // Only clear bit 0 directly once native unlock transition ([+0x23DB]) has drained.
        const uint8_t lock23DA = *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kMoveLockReq);
        const uint8_t lock23DB = *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kMoveLockApplied);
        if (lock23DB == 0u && lock23DA == 0u && (*p384 & 0x01u) != 0u) {
            *p384 &= ~0x01u;
        }

        const uint32_t new384 = *p384;
        if (outOld229E) *outOld229E = old229E;
        if (outNew229E) *outNew229E = *p229E;
        if (outOld384)  *outOld384  = old384;
        if (outNew384)  *outNew384  = new384;
        if (out23DB)    *out23DB    = lock23DB;
        if (outLoco1FC) *outLoco1FC = loco1FC;
        return ((old229E & 0x01u) != 0u) || (new384 != old384);
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

__declspec(noinline) void CallSyncPostureBitsRaw(uintptr_t fnAddr, uintptr_t ent) noexcept {
    __asm {
        push ecx
        push edx
        mov eax, ent
        mov ecx, fnAddr
        call ecx
        pop edx
        pop ecx
    }
}

__declspec(noinline) void CallUsercallEaxEdiPushU32Ret4(uintptr_t fnAddr, uintptr_t entInEax, uint32_t valInEdi, uint32_t stackArg) noexcept {
    __asm {
        push edi
        push ecx
        push edx
        push stackArg
        mov eax, entInEax
        mov edi, valInEdi
        mov ecx, fnAddr
        call ecx
        pop edx
        pop ecx
        pop edi
    }
}

bool SehSetAimMode(uintptr_t ent, uintptr_t aiBase, uint32_t aimMode) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fnAimMode = reinterpret_cast<EntSetAimModeFn>(vtable[Game::AiRva::kPlayerSetAimModeOff / 4]);
        fnAimMode(reinterpret_cast<void*>(ent), aimMode);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehSetMoveParams(uintptr_t ent, uintptr_t aiBase, float speed01, float yawRad, float f528, float f52c, uint32_t b530) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fn = reinterpret_cast<EntSetMoveParamsFn>(vtable[Game::AiRva::kPlayerSetMoveParamsOff / 4]);
        fn(reinterpret_cast<void*>(ent), speed01, yawRad, f528, f52c, b530);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehEnterNativeCover(uintptr_t aiBase,
                         uintptr_t ent,
                         const float outNormal3[3],
                         uint32_t bFacingRight,
                         uint32_t isHigh,
                         uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!outNormal3 || !ValidatePlayerEntity(ent, aiBase)) return false;
    // GRFS engine convention (verified via [COVER_REC]): coverHeightEnum 0 = High/Standing (+0x225C), 1 = Low/Crouched (+0x2260)
    const uint32_t coverHeightEnum = (isHigh != 0u) ? 0u : 1u;
    uint32_t exc = 0;
    __try {
        auto* pCap1     = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureCapMask);
        auto* pCap2     = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureCapMask2);
        auto* pCap3     = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureCapMask3);
        auto* pDesired1 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask);
        auto* pDesired2 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask2);
        auto* pDesired3 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask3);

        *pCap1 |= 0x00000001u;
        *pCap2 |= 0x00018831u; // High cover idle + lean + corner LT ADS
        *pCap3 |= 0x01A88341u; // Low cover idle + lean + over-top & corner LT ADS
        *pDesired1 = (*pDesired1 & ~(0x02u | 0x08u | 0x100u | 0x400u | 0x800u | 0x1000u | 0x4000u | 0x8000u)) | 0x01u;
        if (coverHeightEnum == 0u) {
            *pDesired3 = 0u;
        } else {
            *pDesired2 = 0u;
        }
        *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kPostureLockByte) = 0u;

        auto fnEnter = reinterpret_cast<EntEnterCoverFn>(aiBase + Game::AiRva::kHumanEnterCover);
        fnEnter(reinterpret_cast<void*>(ent), outNormal3, bFacingRight ? 1u : 0u, coverHeightEnum);

        CallUsercallEaxEdiPushU32Ret4(aiBase + Game::AiRva::kHumanSetCurrentCoverHt, ent, coverHeightEnum, bFacingRight ? 1u : 0u);
        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kHumanAlignToCoverNormal, ent);

        auto fnPosture = reinterpret_cast<EntSetCoverPostFn>(aiBase + Game::AiRva::kHumanSetCoverPosture);
        fnPosture(reinterpret_cast<void*>(ent), 1u, 0u);

        auto fnStart87 = reinterpret_cast<EntStartCoverAct87Fn>(aiBase + Game::AiRva::kPlayerStartCoverAction87);
        fnStart87(reinterpret_cast<void*>(ent));
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehUpdateNativeCoverSide(uintptr_t aiBase,
                              uintptr_t ent,
                              uint32_t bFacingRight,
                              uint32_t isHigh,
                              uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    const uint32_t coverHeightEnum = (isHigh != 0u) ? 0u : 1u;
    uint32_t exc = 0;
    __try {
        auto* pDesired2 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask2);
        auto* pDesired3 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask3);
        if (coverHeightEnum == 0u) {
            *pDesired3 = 0u;
        } else {
            *pDesired2 = 0u;
        }
        *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kPostureLockByte) = 0u;

        CallUsercallEaxEdiPushU32Ret4(aiBase + Game::AiRva::kHumanSetCurrentCoverHt, ent, coverHeightEnum, bFacingRight ? 1u : 0u);
        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kHumanAlignToCoverNormal, ent);

        auto fnPosture = reinterpret_cast<EntSetCoverPostFn>(aiBase + Game::AiRva::kHumanSetCoverPosture);
        fnPosture(reinterpret_cast<void*>(ent), 1u, 0u);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehSetCoverAdsPeek(uintptr_t aiBase,
                        uintptr_t ent,
                        uint32_t isHigh,
                        uint32_t bFacingRight,
                        bool preferCorner,
                        uint32_t enableAds,
                        uint32_t* outMask2,
                        uint32_t* outMask3,
                        uint32_t* outExcCode) noexcept {
    if (outMask2) *outMask2 = 0u;
    if (outMask3) *outMask3 = 0u;
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    const uint32_t coverHeightEnum = (isHigh != 0u) ? 0u : 1u;
    uint32_t exc = 0;
    __try {
        auto* pCap2     = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureCapMask2);
        auto* pCap3     = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureCapMask3);
        auto* pDesired2 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask2);
        auto* pDesired3 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask3);
        auto* p67C      = reinterpret_cast<uint16_t*>(ent + Game::PlayerOff::kCoverFlagsCurr);
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fnAimMode = reinterpret_cast<EntSetAimModeFn>(vtable[Game::AiRva::kPlayerSetAimModeOff / 4]);

        if (enableAds != 0u) {
            *pCap2 |= 0x0001A835u;
            *pCap3 |= 0x01AC8345u;
            if (enableAds == 2u) {
                // Native Cover Blindfire (live-recorded [COVER_REC] masks; aimMode=0)
                if (isHigh != 0u) {
                    *pDesired2 = bFacingRight ? 0x00000004u : 0x00002000u;
                    *pDesired3 = 0u;
                } else {
                    *pDesired3 = bFacingRight ? 0x00000004u : 0x00040000u;
                    *pDesired2 = 0u;
                }
                *p67C = static_cast<uint16_t>(*p67C & ~0x2660u);
                *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kPostureLockByte) = 0u;
                CallSyncPostureBitsRaw(aiBase + Game::AiRva::kPlayerSyncPostureBits, ent);
                fnAimMode(reinterpret_cast<void*>(ent), 0u);
            } else {
                if (isHigh != 0u) {
                    // High Standing Cover (coverHeightEnum=0, +0x225C): LT Corner ADS (0x20 R / 0x10000 L, 67C |= 0x0220)
                    *pDesired2 = bFacingRight ? 0x00000020u : 0x00010000u;
                    *pDesired3 = 0u;
                    *p67C = static_cast<uint16_t>((*p67C & ~0x2660u) | 0x0220u);
                } else if (preferCorner) {
                    // Low Crouched Cover (coverHeightEnum=1, +0x2260): LT Corner ADS (0x200 R / 0x1000000 L, 67C |= 0x0420)
                    *pDesired3 = bFacingRight ? 0x00000200u : 0x01000000u;
                    *pDesired2 = 0u;
                    *p67C = static_cast<uint16_t>((*p67C & ~0x2660u) | 0x0420u);
                } else {
                    // Low Crouched Cover (coverHeightEnum=1, +0x2260): LT Over-Top ADS (0x40 R / 0x200000 L, 67C |= 0x2440)
                    *pDesired3 = bFacingRight ? 0x00000040u : 0x00200000u;
                    *pDesired2 = 0u;
                    *p67C = static_cast<uint16_t>((*p67C & ~0x2660u) | 0x2440u);
                }
                *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kPostureLockByte) = 0u;
                CallSyncPostureBitsRaw(aiBase + Game::AiRva::kPlayerSyncPostureBits, ent);
                fnAimMode(reinterpret_cast<void*>(ent), 1u);
            }
        } else {
            fnAimMode(reinterpret_cast<void*>(ent), 0u);
            *p67C = static_cast<uint16_t>(*p67C & ~0x2660u);
            if (coverHeightEnum == 0u) {
                *pDesired3 = 0u;
            } else {
                *pDesired2 = 0u;
            }
            *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kPostureLockByte) = 0u;
            CallUsercallEaxEdiPushU32Ret4(aiBase + Game::AiRva::kHumanSetCurrentCoverHt, ent, coverHeightEnum, bFacingRight ? 1u : 0u);
            CallSyncPostureBitsRaw(aiBase + Game::AiRva::kHumanAlignToCoverNormal, ent);
            auto fnPosture = reinterpret_cast<EntSetCoverPostFn>(aiBase + Game::AiRva::kHumanSetCoverPosture);
            fnPosture(reinterpret_cast<void*>(ent), 1u, 0u);
        }

        if (outMask2) *outMask2 = *pDesired2;
        if (outMask3) *outMask3 = *pDesired3;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehAlignToCoverNormal(uintptr_t aiBase, uintptr_t ent, uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kHumanAlignToCoverNormal, ent);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehLeaveNativeCover(uintptr_t aiBase, uintptr_t ent, uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kPlayerStopCoverAction87, ent);
        auto fnPosture = reinterpret_cast<EntSetCoverPostFn>(aiBase + Game::AiRva::kHumanSetCoverPosture);
        fnPosture(reinterpret_cast<void*>(ent), 0u, 0u);
        auto fnLeave = reinterpret_cast<EntLeaveCoverFn>(aiBase + Game::AiRva::kHumanLeaveCover);
        fnLeave(reinterpret_cast<void*>(ent));
        *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kDesiredFacingEnable) = 0u;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

__declspec(noinline) void CallIntelHandleMsg5BRaw(uintptr_t fnAddr, uintptr_t intelElem, const uint8_t* msg7) noexcept {
    __asm {
        mov eax, intelElem
        mov edx, msg7
        mov ecx, fnAddr
        push ebx
        push esi
        push edi
        call ecx
        pop edi
        pop esi
        pop ebx
    }
}

struct ActiveSensorDetection {
    uint16_t intelHandle;
    uint16_t ownerHandle;
    uint8_t  viaMsg; // 0 = sensor spotted list, 1 = radius fallback
};

struct ActiveSensorGrenade {
    uintptr_t ent;
    uint16_t  ownerHandle;
    uint32_t  ownerTeam;
    float     pos[3];
    float     radius;
};

bool SehEnsureBotIntelTeamBits(uintptr_t ent, uintptr_t aiBase, uint32_t botTeam) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase) || botTeam == 0u) return false;
    uint32_t exc = 0;
    __try {
        const uint8_t valid = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kIntelElementValid);
        if (valid == 0u) return false;
        auto* pFlags = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kIntelElement + 0x04u);
        uint32_t f = *pFlags;
        if (botTeam == 2u) {
            f = (f & ~0x11u) | 0x02u;
        } else if (botTeam == 1u) {
            f = (f & ~0x12u) | 0x01u;
        }
        *pFlags = f;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehDispatchIntelMsg5B(uintptr_t aiBase,
                           uintptr_t ent,
                           uint16_t ownerHandle,
                           uint8_t spotType,
                           uint8_t isAdd,
                           uint32_t* outPreFlags,
                           uint32_t* outPostFlags,
                           uint32_t* outExcCode) noexcept {
    if (outPreFlags) *outPreFlags = 0u;
    if (outPostFlags) *outPostFlags = 0u;
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;

    uint32_t exc = 0;
    __try {
        const uint8_t valid = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kIntelElementValid);
        if (valid == 0u) return false;
        const uintptr_t intelElem = ent + Game::PlayerOff::kIntelElement;
        if (outPreFlags) {
            *outPreFlags = *reinterpret_cast<const uint32_t*>(intelElem + 0x04u);
        }
        const uint8_t msg7[7]{
            1u,
            7u,
            0x5Bu,
            static_cast<uint8_t>(ownerHandle & 0xFFu),
            static_cast<uint8_t>((ownerHandle >> 8) & 0xFFu),
            spotType,
            isAdd
        };
        CallIntelHandleMsg5BRaw(aiBase + Game::AiRva::kIntelHandleMsg5B, intelElem, msg7);
        if (outPostFlags) {
            *outPostFlags = *reinterpret_cast<const uint32_t*>(intelElem + 0x04u);
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

void SehCollectActiveSensors(uintptr_t aiBase,
                             ActiveSensorGrenade outSensors[8],
                             size_t* outSensorCount,
                             ActiveSensorDetection outDets[64],
                             size_t* outDetCount) noexcept {
    if (outSensorCount) *outSensorCount = 0;
    if (outDetCount) *outDetCount = 0;
    if (!aiBase || !outSensors || !outSensorCount || !outDets || !outDetCount) return;

    const uintptr_t sensorVt = aiBase + Game::AiRva::kSensorGrenadeVtableRva;
    uintptr_t entMgr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) return;

    uint32_t exc = 0;
    __try {
        size_t sCnt = 0;
        size_t dCnt = 0;

        auto inspectEntity = [&](uintptr_t candEnt) {
            if (!candEnt || sCnt >= 8u) return;
            const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(candEnt + Game::EntityOff::kVtable);
            if (vt != sensorVt) return;

            for (size_t k = 0; k < sCnt; ++k) {
                if (outSensors[k].ent == candEnt) return;
            }

            const uint16_t ownerH = *reinterpret_cast<const uint16_t*>(candEnt + Game::SensorOff::kOwnerHandle);
            const float radius = *reinterpret_cast<const float*>(candEnt + Game::SensorOff::kScanRadius);
            float pos[3]{};
            bool hasPos = false;
            const uintptr_t pGao = *reinterpret_cast<const uintptr_t*>(candEnt + Game::EntityOff::kGao);
            if (pGao) {
                const uintptr_t aabbPtr = *reinterpret_cast<const uintptr_t*>(pGao + 0x2Cu);
                if (aabbPtr) {
                    const float* aabb = reinterpret_cast<const float*>(aabbPtr);
                    const float sx = 0.5f * (aabb[0] + aabb[3]);
                    const float sy = 0.5f * (aabb[1] + aabb[4]);
                    const float sz = aabb[2];
                    if (std::isfinite(sx) && std::isfinite(sy) && std::isfinite(sz)) {
                        pos[0] = sx; pos[1] = sy; pos[2] = sz;
                        hasPos = true;
                    }
                }
            }

            uint32_t ownerTeam = 0u;
            if (ownerH != 0u) {
                const uint32_t hIdx = ownerH & 0x1FFu;
                const uintptr_t ownerEnt = *reinterpret_cast<const uintptr_t*>(
                    entMgr + Game::EntityMgrOff::kHandleSlots + hIdx * sizeof(uintptr_t));
                if (ownerEnt &&
                    *reinterpret_cast<const uint16_t*>(ownerEnt + Game::EntityOff::kHandle) == ownerH &&
                    *reinterpret_cast<const uintptr_t*>(ownerEnt + Game::EntityOff::kVtable) == (aiBase + Game::AiRva::kPlayerVtableRva)) {
                    ownerTeam = *reinterpret_cast<const uint32_t*>(ownerEnt + Game::PlayerOff::kTeam);
                }
            }

            ActiveSensorGrenade& sg = outSensors[sCnt++];
            sg.ent = candEnt;
            sg.ownerHandle = ownerH;
            sg.ownerTeam = ownerTeam;
            sg.pos[0] = hasPos ? pos[0] : 0.0f;
            sg.pos[1] = hasPos ? pos[1] : 0.0f;
            sg.pos[2] = hasPos ? pos[2] : 0.0f;
            sg.radius = (hasPos && std::isfinite(radius) && radius > 0.5f && radius < 100.0f) ? radius : 0.0f;

            const uint32_t spCnt = *reinterpret_cast<const uint32_t*>(candEnt + Game::SensorOff::kSpottedCount);
            const uintptr_t spData = *reinterpret_cast<const uintptr_t*>(candEnt + Game::SensorOff::kSpottedData);
            if (spData && spCnt > 0u) {
                const uint32_t take = (spCnt < 64u) ? spCnt : 64u;
                for (uint32_t j = 0; j < take && dCnt < 64u; ++j) {
                    const uint32_t hVal = *reinterpret_cast<const uint32_t*>(spData + j * sizeof(uint32_t));
                    const uint16_t ih = static_cast<uint16_t>(hVal & 0xFFFFu);
                    if (ih != 0u) {
                        outDets[dCnt].intelHandle = ih;
                        outDets[dCnt].ownerHandle = ownerH;
                        outDets[dCnt].viaMsg = 0u;
                        ++dCnt;
                    }
                }
            }
        };

        for (size_t s = 0; s < Game::EntityMgrOff::kHandleSlotCount && sCnt < 8u; ++s) {
            const uintptr_t cand = *reinterpret_cast<const uintptr_t*>(
                entMgr + Game::EntityMgrOff::kHandleSlots + s * sizeof(uintptr_t));
            if (cand) inspectEntity(cand);
        }

        const uint32_t actCnt = *reinterpret_cast<const uint32_t*>(entMgr + Game::EntityMgrOff::kActiveVecCount);
        const uintptr_t actData = *reinterpret_cast<const uintptr_t*>(entMgr + Game::EntityMgrOff::kActiveVecData);
        if (actData && actCnt > 0u && actCnt <= 4096u) {
            const uint32_t takeAct = (actCnt < 2048u) ? actCnt : 2048u;
            for (uint32_t k = 0; k < takeAct && sCnt < 8u; ++k) {
                const uintptr_t cand = *reinterpret_cast<const uintptr_t*>(actData + k * sizeof(uintptr_t));
                if (cand) inspectEntity(cand);
            }
        }

        *outSensorCount = sCnt;
        *outDetCount = dCnt;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
    }
}

bool SehReadQueuedMsg5BForBot(uintptr_t ent, uintptr_t aiBase, uint16_t* outOwnerHandle, uint8_t* outSpotType, uint8_t* outIsAdd) noexcept {
    if (outOwnerHandle) *outOwnerHandle = 0u;
    if (outSpotType) *outSpotType = 0u;
    if (outIsAdd) *outIsAdd = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;

    uint32_t exc = 0;
    __try {
        const uint32_t cnt = *reinterpret_cast<const uint32_t*>(ent + Game::EntityOff::kNetMsgVecCnt);
        const uintptr_t dataPtr = *reinterpret_cast<const uintptr_t*>(ent + Game::EntityOff::kNetMsgVecData);
        if (!dataPtr || cnt == 0u || cnt > 64u) return false;
        const uint32_t take = (cnt < 32u) ? cnt : 32u;
        bool foundAdd = false;
        for (uint32_t k = 0; k < take; ++k) {
            const uintptr_t msgPtr = *reinterpret_cast<const uintptr_t*>(dataPtr + k * sizeof(uintptr_t));
            if (!msgPtr) continue;
            const uint8_t* m = reinterpret_cast<const uint8_t*>(msgPtr);
            if (m[2] == 0x5Bu && m[1] >= 7u) {
                const uint16_t ownerH = static_cast<uint16_t>(m[3]) | (static_cast<uint16_t>(m[4]) << 8);
                if (m[6] != 0u) {
                    if (outOwnerHandle) *outOwnerHandle = ownerH;
                    if (outSpotType) *outSpotType = m[5];
                    if (outIsAdd) *outIsAdd = 1u;
                    foundAdd = true;
                }
            }
        }
        return foundAdd;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehSyncBotPosture(uintptr_t ent,
                       uintptr_t aiBase,
                       bool enableAds,
                       bool enableCrouch,
                       bool enableRush,
                       uint32_t* out2258,
                       uint32_t* outExcCode,
                       bool enableCoverSwap = false) noexcept {
    if (out2258) *out2258 = 0u;
    if (outExcCode) *outExcCode = 0;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;

    uint8_t* pFlags = reinterpret_cast<uint8_t*>(ent + Game::EntityOff::kFlags);
    uint8_t savedFlags = 0;
    bool flagsChanged = false;
    uint32_t exc = 0;
    __try {
        savedFlags = *pFlags;
        if ((savedFlags & 0x01u) == 0u) {
            *pFlags = static_cast<uint8_t>(savedFlags | 0x01u);
            flagsChanged = true;
        }

        auto* pCap      = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureCapMask);
        auto* pDesired  = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask);
        auto* pDesired2 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask2);
        auto* pDesired3 = reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask3);

        // Clear all managed & forbidden posture bits; NEVER set 0x8000 (CoverSwap), 0x800 (BlindFire),
        // 0x08 (SafeZoneJog), 0x1000 (Prone), or raw 225C/2260 cover-lean masks without cPlayerCover binding.
        uint32_t d1 = *pDesired & ~(0x01u | 0x02u | 0x08u | 0x100u | 0x400u | 0x800u | 0x1000u | 0x4000u | 0x8000u);

        if (enableCoverSwap && !enableAds && !enableCrouch) {
            // 0x8000 | 0x01 = cActionCoverSwap (Native Cover-to-Cover Sprint)
            *pCap |= (0x01u | 0x8000u);
            d1 |= (0x01u | 0x8000u);
        } else if (enableRush && !enableAds && !enableCrouch) {
            // 0x4000 | 0x01 = cActionPlayerRush (Hold-A Tactical Sprint / Roadie Run)
            *pCap |= (0x01u | 0x4000u);
            d1 |= (0x01u | 0x4000u);
        } else if (enableCrouch) {
            *pCap |= 0x02u;
            d1 |= 0x02u;
            if (enableAds) {
                *pCap |= (0x100u | 0x400u);
                d1 |= (0x100u | 0x400u);
            }
        } else {
            *pCap |= 0x01u;
            d1 |= 0x01u;
            if (enableAds) {
                *pCap |= 0x100u;
                d1 |= 0x100u;
            }
        }

        *pDesired  = d1;
        *pDesired2 = 0u;
        *pDesired3 = 0u;
        *reinterpret_cast<uint8_t*>(ent + Game::PlayerOff::kPostureLockByte) = 0u;

        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kPlayerSyncPostureBits, ent);

        const uint32_t aimMode = (!enableRush && !enableCoverSwap && enableAds) ? 1u : 0u;
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fnAimMode = reinterpret_cast<EntSetAimModeFn>(vtable[Game::AiRva::kPlayerSetAimModeOff / 4]);
        fnAimMode(reinterpret_cast<void*>(ent), aimMode);

        if (out2258) *out2258 = *pDesired;

        if (flagsChanged) {
            *pFlags = savedFlags;
            flagsChanged = false;
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (flagsChanged) {
            *pFlags = savedFlags;
        }
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

__declspec(noinline) void CallNavPathInitProfileRaw(uintptr_t fnAddr, void* params5F0, uint32_t profileId) noexcept {
    __asm {
        mov eax, params5F0
        mov ecx, profileId
        mov edx, fnAddr
        push ebx
        push esi
        push edi
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

bool SehInitNavPathProfile(uintptr_t aiBase, uint8_t outBuf[0x5F0], uint32_t profileId) noexcept {
    if (!aiBase || !outBuf) return false;
    uint32_t exc = 0;
    __try {
        CallNavPathInitProfileRaw(aiBase + Game::AiRva::kNavPathInitProfile, outBuf, profileId);
        *reinterpret_cast<uint32_t*>(outBuf + 0x5ECu) = 0xABCDABCDu;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

void BuildNavPathParams(uintptr_t aiBase, uint8_t outBuf[0x5F0]) noexcept {
    bool copied = false;
    uintptr_t coverMgr = 0;
    if (aiBase && Core::SafeRead(aiBase + Game::AiRva::kCoverManagerPtr, coverMgr) && coverMgr) {
        uint32_t sentinel = 0;
        if (Core::SafeRead(coverMgr + 0x8BCu + 0x5ECu, sentinel) && sentinel == 0xABCDABCDu) {
            if (Core::SafeReadBytes(coverMgr + 0x8BCu, outBuf, 0x5F0u)) {
                copied = true;
            }
        }
    }
    if (!copied) {
        std::memset(outBuf, 0, 0x5F0u);
        *reinterpret_cast<float*>(outBuf + 0x000u) = 1.0f;
        *reinterpret_cast<float*>(outBuf + 0x040u) = 1000.0f;
        *reinterpret_cast<float*>(outBuf + 0x1E4u) = 1000.0f;
        *reinterpret_cast<float*>(outBuf + 0x1E8u) = 1000.0f;
        *reinterpret_cast<uint32_t*>(outBuf + 0x5ECu) = 0xABCDABCDu;
    }
    // Apply Profile 2 (0x2B20E0) so both Crossing Outer steeple 0..7 AND Ladder NavMesh links are active.
    SehInitNavPathProfile(aiBase, outBuf, 2u);
}

struct ActiveObjectiveInfo {
    bool      valid = false;
    bool      usableLocked = false;
    uintptr_t objEnt = 0;
    uintptr_t usableEnt = 0;
    uint16_t  usableHandle = 0;
    uint16_t  currentUserHandle = 0;
    uint32_t  team = 0;
    uint32_t  progress = 0;
    float     pos[3]{};
};

bool TryReadGaoCenterPos(uintptr_t pGao, float outPos[3]) noexcept {
    if (!pGao || !outPos) return false;
    uintptr_t aabbPtr = 0;
    if (!Core::SafeRead(pGao + 0x2Cu, aabbPtr) || !aabbPtr) return false;
    float aabb[6]{};
    if (!Core::SafeReadBytes(aabbPtr, aabb, sizeof(aabb))) return false;
    const float x = 0.5f * (aabb[0] + aabb[3]);
    const float y = 0.5f * (aabb[1] + aabb[4]);
    const float z = aabb[2];
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    outPos[0] = x;
    outPos[1] = y;
    outPos[2] = z;
    return true;
}

bool SehFindActiveConflictObjective(uintptr_t aiBase, uint32_t forTeam, ActiveObjectiveInfo& out) noexcept {
    out = ActiveObjectiveInfo{};
    if (!aiBase || forTeam == 0u) return false;
    uintptr_t entMgr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) return false;

    const uintptr_t objVt = aiBase + Game::AiRva::kObjectiveBaseVtableRva;
    const uintptr_t usableVt = aiBase + Game::AiRva::kGameTypeObjVtableRva;

    struct UsableCand {
        uintptr_t ent = 0;
        uint16_t  handle = 0;
        uint16_t  userHandle = 0;
        uint32_t  state164 = 0;
        float     pos[3]{};
    };
    UsableCand usables[24]{};
    size_t usableCnt = 0u;

    {
        Game::EntityTypeVector uVec{};
        const uintptr_t uVecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                   (Game::EntityMgrOff::kGameTypeObjTypeId - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (Core::SafeRead(uVecAddr, uVec) && uVec.count > 0u && uVec.dataPtr) {
            const uint32_t take = std::min<uint32_t>(uVec.count, 32u);
            for (uint32_t k = 0; k < take && usableCnt < 24u; ++k) {
                uint32_t uEnt = 0u;
                if (!Core::SafeRead(uVec.dataPtr + k * 4u, uEnt) || !uEnt) continue;
                uint32_t vt = 0u, pGao = 0u;
                if (!Core::SafeRead(uEnt + Game::EntityOff::kVtable, vt) || vt != usableVt) continue;
                if (!Core::SafeRead(uEnt + Game::EntityOff::kGao, pGao) || !pGao) continue;
                float uPos[3]{};
                if (!TryReadGaoCenterPos(pGao, uPos)) continue;
                uint16_t uH = 0u, userH = 0u;
                uint32_t st164 = 0u;
                Core::SafeRead(uEnt + Game::EntityOff::kHandle, uH);
                Core::SafeRead(uEnt + Game::UsableObjOff::kUserHandle, userH);
                Core::SafeRead(uEnt + Game::UsableObjOff::kState, st164);
                if (uH == 0u) continue;
                usables[usableCnt++] = UsableCand{ uEnt, uH, userH, st164, { uPos[0], uPos[1], uPos[2] } };
            }
        }
    }

    float bestScore = -1e9f;
    const size_t objTypeIds[2]{
        Game::EntityMgrOff::kObjectiveTypeIdA,
        Game::EntityMgrOff::kObjectiveTypeIdB
    };
    for (size_t tIdx = 0; tIdx < 2u; ++tIdx) {
        const size_t tid = objTypeIds[tIdx];
        Game::EntityTypeVector oVec{};
        const uintptr_t oVecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                   (tid - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (!Core::SafeRead(oVecAddr, oVec) || oVec.count == 0u || !oVec.dataPtr) continue;
        const uint32_t take = std::min<uint32_t>(oVec.count, 32u);
        for (uint32_t k = 0; k < take; ++k) {
            uint32_t oEnt = 0u;
            if (!Core::SafeRead(oVec.dataPtr + k * 4u, oEnt) || !oEnt) continue;
            uint32_t vt = 0u, pGao = 0u, st120 = 0u, team = 0u, prog = 0u, hudPtr1D4 = 0u;
            float timer = 0.0f;
            if (!Core::SafeRead(oEnt + Game::EntityOff::kVtable, vt) || vt != objVt) continue;
            if (!Core::SafeRead(oEnt + Game::ObjectiveOff::kState, st120) || st120 != 0x101u) continue;
            if (!Core::SafeRead(oEnt + Game::ObjectiveOff::kTimerSec, timer) ||
                !std::isfinite(timer) || timer <= 0.5f || timer >= 3600.0f) {
                continue;
            }
            if (!Core::SafeRead(oEnt + Game::ObjectiveOff::kProgress, prog) || prog >= 100u) continue;
            if (!Core::SafeRead(oEnt + Game::EntityOff::kGao, pGao) || !pGao) continue;
            float oPos[3]{};
            if (!TryReadGaoCenterPos(pGao, oPos)) continue;
            Core::SafeRead(oEnt + Game::ObjectiveOff::kTeam, team);
            Core::SafeRead(oEnt + Game::ObjectiveOff::kHudProgressOwnerPtr, hudPtr1D4);

            // Find paired AI_UsableObject terminal within 2.5m XY & 2.5m Z
            int pairedIdx = -1;
            float bestUsableD2 = 2.5f * 2.5f;
            for (size_t u = 0; u < usableCnt; ++u) {
                const float dx = usables[u].pos[0] - oPos[0];
                const float dy = usables[u].pos[1] - oPos[1];
                const float dz = usables[u].pos[2] - oPos[2];
                if (std::fabs(dz) > 2.5f) continue;
                const float d2 = dx * dx + dy * dy;
                if (d2 <= bestUsableD2) {
                    bestUsableD2 = d2;
                    pairedIdx = static_cast<int>(u);
                }
            }

            float score = 0.0f;
            if (pairedIdx >= 0) score += 100.0f;
            if (hudPtr1D4 != 0u) score += 60.0f;
            if (team == forTeam) score += 40.0f;
            else if (team != 0u) score -= 20.0f;
            if (pairedIdx >= 0 && (usables[pairedIdx].state164 & 0x18u) != 0u) score -= 120.0f;
            if (pairedIdx >= 0 && usables[pairedIdx].userHandle == 0u) score += 5.0f;

            if (!out.valid || score > bestScore) {
                bestScore = score;
                out.valid = true;
                out.objEnt = oEnt;
                out.team = team;
                out.progress = prog;
                out.pos[0] = (pairedIdx >= 0) ? usables[pairedIdx].pos[0] : oPos[0];
                out.pos[1] = (pairedIdx >= 0) ? usables[pairedIdx].pos[1] : oPos[1];
                out.pos[2] = (pairedIdx >= 0) ? usables[pairedIdx].pos[2] : oPos[2];
                if (pairedIdx >= 0) {
                    out.usableEnt = usables[pairedIdx].ent;
                    out.usableHandle = usables[pairedIdx].handle;
                    out.currentUserHandle = usables[pairedIdx].userHandle;
                    out.usableLocked = (usables[pairedIdx].state164 & 0x18u) != 0u;
                } else {
                    out.usableEnt = 0;
                    out.usableHandle = 0;
                    out.currentUserHandle = 0;
                    out.usableLocked = false;
                }
            }
        }
    }
    return out.valid;
}

struct TeamBaseZone {
    bool     valid = false;
    uint32_t count = 0;
    float    minX  = 0.0f;
    float    maxX  = 0.0f;
    float    minY  = 0.0f;
    float    maxY  = 0.0f;
    float    center[3]{};
};

struct MatchBaseZones {
    uintptr_t    aiBase        = 0;
    ULONGLONG    lastRefreshMs = 0;
    TeamBaseZone team[3]{};
    bool         loggedOnce    = false;
};

MatchBaseZones g_baseZones{};

void RefreshTeamBaseZones(uintptr_t aiBase, ULONGLONG nowMs) noexcept {
    if (!aiBase) return;
    if (g_baseZones.aiBase == aiBase &&
        g_baseZones.team[1].valid &&
        g_baseZones.team[2].valid &&
        (nowMs - g_baseZones.lastRefreshMs) < 5000ull) {
        return;
    }

    uintptr_t mgrPtr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiSpawningPosManagerPtr, mgrPtr) || !mgrPtr) {
        return;
    }
    int32_t count = 0;
    uintptr_t dataPtr = 0;
    if (!Core::SafeRead(mgrPtr + Game::SpawnPosOff::kMgrCount, count) || count <= 0 || count > 256) {
        return;
    }
    if (!Core::SafeRead(mgrPtr + Game::SpawnPosOff::kMgrDataPtr, dataPtr) || !dataPtr) {
        return;
    }

    TeamBaseZone fresh[3]{};
    float sum[3][3]{};
    for (int32_t idx = 0; idx < count; ++idx) {
        uintptr_t spPtr = 0;
        if (!Core::SafeRead(dataPtr + static_cast<size_t>(idx) * 4u, spPtr) || !spPtr) continue;
        uint8_t enabled = 0;
        uint32_t team = 0;
        float pos[3]{};
        if (!Core::SafeRead(spPtr + Game::SpawnPosOff::kEnabled, enabled) || enabled == 0u) continue;
        if (!Core::SafeRead(spPtr + Game::SpawnPosOff::kTeam, team) || (team != 1u && team != 2u)) continue;
        if (!Core::SafeReadBytes(spPtr + Game::SpawnPosOff::kPos, pos, sizeof(pos))) continue;
        if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2])) continue;

        TeamBaseZone& z = fresh[team];
        if (!z.valid) {
            z.valid = true;
            z.minX = z.maxX = pos[0];
            z.minY = z.maxY = pos[1];
        } else {
            z.minX = (std::min)(z.minX, pos[0]);
            z.maxX = (std::max)(z.maxX, pos[0]);
            z.minY = (std::min)(z.minY, pos[1]);
            z.maxY = (std::max)(z.maxY, pos[1]);
        }
        sum[team][0] += pos[0];
        sum[team][1] += pos[1];
        sum[team][2] += pos[2];
        ++z.count;
    }

    for (uint32_t t = 1u; t <= 2u; ++t) {
        if (fresh[t].valid && fresh[t].count > 0u) {
            const float inv = 1.0f / static_cast<float>(fresh[t].count);
            fresh[t].center[0] = sum[t][0] * inv;
            fresh[t].center[1] = sum[t][1] * inv;
            fresh[t].center[2] = sum[t][2] * inv;
        }
    }

    if (g_baseZones.aiBase != aiBase) {
        g_baseZones.loggedOnce = false;
    }
    g_baseZones.aiBase = aiBase;
    g_baseZones.lastRefreshMs = nowMs;
    g_baseZones.team[1] = fresh[1];
    g_baseZones.team[2] = fresh[2];

    if (!g_baseZones.loggedOnce && fresh[1].valid && fresh[2].valid) {
        g_baseZones.loggedOnce = true;
        Core::Logger::Log(
            "BOT_AI",
            "BASE_ZONES T1(n=%u c=%.1f,%.1f box=[%.1f..%.1f,%.1f..%.1f]) T2(n=%u c=%.1f,%.1f box=[%.1f..%.1f,%.1f..%.1f])",
            fresh[1].count, fresh[1].center[0], fresh[1].center[1],
            fresh[1].minX, fresh[1].maxX, fresh[1].minY, fresh[1].maxY,
            fresh[2].count, fresh[2].center[0], fresh[2].center[1],
            fresh[2].minX, fresh[2].maxX, fresh[2].minY, fresh[2].maxY);
        Core::Logger::Flush();
    }
}

bool IsPosInEnemyBaseZone(uint32_t myTeam,
                          const float pos[3],
                          const ActiveObjectiveInfo* myObj,
                          float marginMeters = 11.0f) noexcept {
    const uint32_t enemyTeam = (myTeam == 1u) ? 2u : (myTeam == 2u ? 1u : 0u);
    if (enemyTeam == 0u || !g_baseZones.team[enemyTeam].valid) {
        return false;
    }
    if (myObj != nullptr && myObj->valid) {
        const float odx = pos[0] - myObj->pos[0];
        const float ody = pos[1] - myObj->pos[1];
        if ((odx * odx + ody * ody) <= (10.0f * 10.0f)) {
            return false; // never block an active Conflict objective perimeter
        }
    }
    const TeamBaseZone& ez = g_baseZones.team[enemyTeam];
    if (pos[0] < (ez.minX - marginMeters) || pos[0] > (ez.maxX + marginMeters) ||
        pos[1] < (ez.minY - marginMeters) || pos[1] > (ez.maxY + marginMeters)) {
        return false;
    }
    if (g_baseZones.team[myTeam].valid) {
        const TeamBaseZone& mz = g_baseZones.team[myTeam];
        const float edx = pos[0] - ez.center[0];
        const float edy = pos[1] - ez.center[1];
        const float mdx = pos[0] - mz.center[0];
        const float mdy = pos[1] - mz.center[1];
        if ((mdx * mdx + mdy * mdy) <= (edx * edx + edy * edy)) {
            return false;
        }
    }
    return true;
}

void GetMidfieldAnchor(uint32_t myTeam,
                       const ActiveObjectiveInfo& myObj,
                       const float fallbackPos[3],
                       float outAnchor[3]) noexcept {
    if (myObj.valid) {
        outAnchor[0] = myObj.pos[0];
        outAnchor[1] = myObj.pos[1];
        outAnchor[2] = myObj.pos[2];
        return;
    }
    if (g_baseZones.team[1].valid && g_baseZones.team[2].valid) {
        outAnchor[0] = 0.5f * (g_baseZones.team[1].center[0] + g_baseZones.team[2].center[0]);
        outAnchor[1] = 0.5f * (g_baseZones.team[1].center[1] + g_baseZones.team[2].center[1]);
        outAnchor[2] = 0.5f * (g_baseZones.team[1].center[2] + g_baseZones.team[2].center[2]);
        return;
    }
    if ((myTeam == 1u || myTeam == 2u) && g_baseZones.team[myTeam].valid) {
        outAnchor[0] = g_baseZones.team[myTeam].center[0];
        outAnchor[1] = g_baseZones.team[myTeam].center[1];
        outAnchor[2] = g_baseZones.team[myTeam].center[2];
        return;
    }
    outAnchor[0] = fallbackPos[0];
    outAnchor[1] = fallbackPos[1];
    outAnchor[2] = fallbackPos[2];
}

struct ActorAudioTrack {
    uintptr_t ent        = 0;
    uint32_t  team       = 0;
    uint32_t  activeSlot = 0;
    uint16_t  lastMag    = 0xFFFFu;
    ULONGLONG lastShotMs = 0;
    ULONGLONG lastSprintMs = 0;
    float     pos[3]{};
    bool      valid      = false;
};

struct ThrownHazardPos {
    float pos[3]{};
};

constexpr size_t kMaxAudioTracks = 16u;
constexpr size_t kMaxThrownHazards = 12u;
ActorAudioTrack g_actorAudio[kMaxAudioTracks]{};
ThrownHazardPos g_thrownHazards[kMaxThrownHazards]{};
size_t          g_thrownHazardCount = 0u;
ULONGLONG       g_teamGrenadeCooldownUntilMs[3]{};

void ResetWorldStimulusBus() noexcept {
    std::memset(g_actorAudio, 0, sizeof(g_actorAudio));
    for (auto& a : g_actorAudio) a.lastMag = 0xFFFFu;
    std::memset(g_thrownHazards, 0, sizeof(g_thrownHazards));
    g_thrownHazardCount = 0u;
    g_teamGrenadeCooldownUntilMs[0] = 0ull;
    g_teamGrenadeCooldownUntilMs[1] = 0ull;
    g_teamGrenadeCooldownUntilMs[2] = 0ull;
}

void UpdateWorldStimulusBus(uintptr_t aiBase,
                            const BotSlotView* bots,
                            size_t botCount,
                            uintptr_t localPlayerEnt,
                            uint32_t localTeam,
                            ULONGLONG nowMs) noexcept {
    if (!aiBase) return;

    struct LivingActor {
        uintptr_t ent;
        uint32_t  team;
        float     pos[3];
    };
    LivingActor actors[kMaxAudioTracks]{};
    size_t actorCount = 0u;

    auto pushActor = [&](uintptr_t ent, uint32_t team) {
        if (actorCount >= kMaxAudioTracks || !ent) return;
        if (!ValidatePlayerEntity(ent, aiBase) || !IsEntityAlive(ent)) return;
        float pos[3]{};
        if (!SehReadEntityPos(ent, aiBase, pos)) return;
        actors[actorCount++] = LivingActor{ ent, team, { pos[0], pos[1], pos[2] } };
    };

    if (bots) {
        const size_t n = std::min(botCount, kMaxBotSlots);
        for (size_t k = 0; k < n; ++k) {
            pushActor(bots[k].entity, bots[k].team);
        }
    }
    if (localPlayerEnt && (localTeam == 1u || localTeam == 2u)) {
        pushActor(localPlayerEnt, localTeam);
    }

    for (size_t a = 0; a < actorCount; ++a) {
        const uintptr_t ent = actors[a].ent;
        ActorAudioTrack* tr = nullptr;
        for (auto& slot : g_actorAudio) {
            if (slot.ent == ent) {
                tr = &slot;
                break;
            }
        }
        if (!tr) {
            for (auto& slot : g_actorAudio) {
                if (!slot.valid || slot.ent == 0u) {
                    tr = &slot;
                    tr->ent = ent;
                    tr->lastMag = 0xFFFFu;
                    tr->activeSlot = 0xFFFFFFFFu;
                    tr->lastShotMs = 0ull;
                    tr->lastSprintMs = 0ull;
                    break;
                }
            }
        }
        if (!tr) {
            // Reclaim dead/stale slot
            for (auto& slot : g_actorAudio) {
                bool aliveNow = false;
                for (size_t x = 0; x < actorCount; ++x) {
                    if (actors[x].ent == slot.ent) { aliveNow = true; break; }
                }
                if (!aliveNow) {
                    tr = &slot;
                    tr->ent = ent;
                    tr->lastMag = 0xFFFFu;
                    tr->activeSlot = 0xFFFFFFFFu;
                    tr->lastShotMs = 0ull;
                    tr->lastSprintMs = 0ull;
                    break;
                }
            }
        }
        if (!tr) continue;

        tr->valid = true;
        tr->team = actors[a].team;
        tr->pos[0] = actors[a].pos[0];
        tr->pos[1] = actors[a].pos[1];
        tr->pos[2] = actors[a].pos[2];

        uint32_t curSlot = 0u;
        Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, curSlot);
        const uintptr_t wpn = SehGetActiveWeapon(ent, aiBase);
        uint16_t curMag = 0u;
        if (wpn && Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, curMag)) {
            if (tr->activeSlot == curSlot && tr->lastMag != 0xFFFFu &&
                curMag < tr->lastMag && (tr->lastMag - curMag) <= 6u) {
                tr->lastShotMs = nowMs;
            }
            tr->lastMag = curMag;
            tr->activeSlot = curSlot;
        } else {
            tr->lastMag = 0xFFFFu;
            tr->activeSlot = curSlot;
        }

        uint32_t post226C = 0u;
        float spd520 = 0.0f;
        Core::SafeRead(ent + Game::PlayerOff::kPostureAppliedMask, post226C);
        Core::SafeRead(ent + Game::PlayerOff::kMoveSpeed01, spd520);
        if ((post226C & 0xC000u) != 0u || spd520 > 0.85f) {
            tr->lastSprintMs = nowMs;
        }
    }

    // Collect detached live thrown grenades / mines (filter out holstered grenades on player belts!)
    g_thrownHazardCount = 0u;
    uintptr_t entMgr = 0u;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) return;
    const uintptr_t thrownVt = aiBase + Game::AiRva::kThrownEntityVtableRva;
    const size_t typeIds[3]{ 16u, 17u, 26u };
    uintptr_t seenEnts[24]{};
    size_t seenCnt = 0u;
    for (size_t tidIdx = 0; tidIdx < 3u && g_thrownHazardCount < kMaxThrownHazards; ++tidIdx) {
        Game::EntityTypeVector tVec{};
        const uintptr_t tVecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                   (typeIds[tidIdx] - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (!Core::SafeRead(tVecAddr, tVec) || tVec.count == 0u || !tVec.dataPtr) continue;
        const uint32_t take = std::min<uint32_t>(tVec.count, 32u);
        for (uint32_t k = 0; k < take && g_thrownHazardCount < kMaxThrownHazards; ++k) {
            uint32_t tEnt = 0u;
            if (!Core::SafeRead(tVec.dataPtr + k * 4u, tEnt) || !tEnt) continue;
            bool dup = false;
            for (size_t s = 0; s < seenCnt; ++s) {
                if (seenEnts[s] == tEnt) { dup = true; break; }
            }
            if (dup) continue;
            if (seenCnt < 24u) seenEnts[seenCnt++] = tEnt;

            uint32_t vt = 0u, pGao = 0u;
            if (!Core::SafeRead(tEnt + Game::EntityOff::kVtable, vt) || vt != thrownVt) continue;
            if (!Core::SafeRead(tEnt + Game::EntityOff::kGao, pGao) || !pGao) continue;
            float tPos[3]{};
            if (!TryReadGaoCenterPos(pGao, tPos)) continue;

            // Ignore holstered grenades carried on any alive player's body
            bool attachedToActor = false;
            for (size_t a = 0; a < actorCount; ++a) {
                const float dx = tPos[0] - actors[a].pos[0];
                const float dy = tPos[1] - actors[a].pos[1];
                if ((dx * dx + dy * dy) <= (1.25f * 1.25f) && std::fabs(tPos[2] - actors[a].pos[2]) <= 2.2f) {
                    attachedToActor = true;
                    break;
                }
            }
            if (!attachedToActor) {
                g_thrownHazards[g_thrownHazardCount].pos[0] = tPos[0];
                g_thrownHazards[g_thrownHazardCount].pos[1] = tPos[1];
                g_thrownHazards[g_thrownHazardCount].pos[2] = tPos[2];
                ++g_thrownHazardCount;
            }
        }
    }
}

__declspec(noinline) void CallPlayerSetUsableObjRaw(uintptr_t fnAddr, uintptr_t ent, const uint16_t* pHandle) noexcept {
    __asm {
        mov eax, ent
        mov ecx, pHandle
        mov edx, fnAddr
        push ebx
        push esi
        push edi
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

__declspec(noinline) void CallNetVarU16SetRaw(uintptr_t fnAddr, uintptr_t netVarPtr, const uint16_t* pVal) noexcept {
    __asm {
        push ebx
        push esi
        push edi
        mov eax, netVarPtr
        mov edx, pVal
        mov ecx, fnAddr
        push edx
        call ecx
        pop edi
        pop esi
        pop ebx
    }
}

bool SehStartBotTerminalInteraction(uintptr_t aiBase,
                                    uintptr_t ent,
                                    uintptr_t usableEnt,
                                    uint16_t usableHandle,
                                    uintptr_t* outAct46Ptr,
                                    uint32_t* outExcCode) noexcept {
    if (outAct46Ptr) *outAct46Ptr = 0u;
    if (outExcCode) *outExcCode = 0u;
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return false;

    const uintptr_t usableVt = aiBase + Game::AiRva::kGameTypeObjVtableRva;
    uint32_t exc = 0;
    __try {
        const uint16_t botHandle = *reinterpret_cast<const uint16_t*>(ent + Game::EntityOff::kHandle);
        if (!usableEnt || usableHandle == 0u || botHandle == 0u) return false;
        const uintptr_t uVt = *reinterpret_cast<const uintptr_t*>(usableEnt + Game::EntityOff::kVtable);
        const uint16_t uH  = *reinterpret_cast<const uint16_t*>(usableEnt + Game::EntityOff::kHandle);
        if (uVt != usableVt || uH != usableHandle) return false;

        CallPlayerSetUsableObjRaw(aiBase + Game::AiRva::kPlayerSetUsableObjHandle, ent, &usableHandle);
        CallNetVarU16SetRaw(aiBase + Game::AiRva::kNetVarU16Set,
                            usableEnt + Game::UsableObjOff::kUserNetVar, &botHandle);

        auto fnStart46 = reinterpret_cast<EntStartUseObjAct46Fn>(aiBase + Game::AiRva::kPlayerStartUseObjAction46);
        void* act46 = fnStart46(reinterpret_cast<void*>(ent));
        if (act46) {
            const uintptr_t act46Addr = reinterpret_cast<uintptr_t>(act46);
            if (outAct46Ptr) *outAct46Ptr = act46Addr;
            CallPlayerSetUsableObjRaw(aiBase + Game::AiRva::kUseObjActionSetTarget, act46Addr, &usableHandle);
            *reinterpret_cast<uint8_t*>(act46Addr + 0x51u) = 0u;
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehStopBotTerminalInteraction(uintptr_t aiBase,
                                   uintptr_t ent,
                                   uintptr_t usableEnt,
                                   uint16_t /*usableHandle*/,
                                   uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return false;

    const uintptr_t usableVt = aiBase + Game::AiRva::kGameTypeObjVtableRva;
    uint32_t exc = 0;
    __try {
        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kPlayerStopUseObjAction46, ent);

        const uint16_t botHandle = *reinterpret_cast<const uint16_t*>(ent + Game::EntityOff::kHandle);
        const uint16_t zero = 0u;
        CallPlayerSetUsableObjRaw(aiBase + Game::AiRva::kPlayerSetUsableObjHandle, ent, &zero);
        if (usableEnt != 0u) {
            const uintptr_t uVt = *reinterpret_cast<const uintptr_t*>(usableEnt + Game::EntityOff::kVtable);
            if (uVt == usableVt) {
                const uint16_t curUser = *reinterpret_cast<const uint16_t*>(usableEnt + Game::UsableObjOff::kUserHandle);
                if (curUser == botHandle) {
                    CallNetVarU16SetRaw(aiBase + Game::AiRva::kNetVarU16Set,
                                        usableEnt + Game::UsableObjOff::kUserNetVar, &zero);
                }
            }
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehReadBotHackProgress(uintptr_t aiBase,
                            uintptr_t ent,
                            uint32_t* outAct46State,
                            float* outAnimProg) noexcept {
    if (outAct46State) *outAct46State = 0u;
    if (outAnimProg) *outAnimProg = 0.0f;
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return false;

    uintptr_t apiTable = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return false;
    uintptr_t fnAddr = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kGaoGetAnimChannelProgress, fnAddr) || !fnAddr) return false;

    uint32_t exc = 0;
    __try {
        if (outAct46State) {
            *outAct46State = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kUseObjActionObj + 0x0Cu);
        }
        const uintptr_t gao = *reinterpret_cast<const uintptr_t*>(ent + Game::EntityOff::kGao);
        float p = 0.0f;
        if (gao) {
            auto fn = reinterpret_cast<ApiGaoAnimProgressFn>(fnAddr);
            p = fn(reinterpret_cast<void*>(gao), 0x17u);
            if (!std::isfinite(p) || p < 0.0f || p > 1.05f) {
                p = 0.0f;
            }
        }
        if (outAnimProg) *outAnimProg = p;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehCompleteBotTerminalInteraction(uintptr_t aiBase,
                                       uintptr_t ent,
                                       uintptr_t usableEnt,
                                       bool* outObjFound,
                                       uint32_t* outExcCode) noexcept {
    if (outObjFound) *outObjFound = false;
    if (outExcCode) *outExcCode = 0u;
    if (!aiBase || !usableEnt || !ValidatePlayerEntity(ent, aiBase)) return false;

    const uintptr_t usableVt = aiBase + Game::AiRva::kGameTypeObjVtableRva;
    uint32_t exc = 0;
    __try {
        if (*reinterpret_cast<const uintptr_t*>(usableEnt + Game::EntityOff::kVtable) != usableVt) {
            return false;
        }
        void* netPlayer = *reinterpret_cast<void* const*>(ent + Game::PlayerOff::kNetPlayerPtr);
        if (!netPlayer) {
            return false;
        }
        auto fnCommitComp = reinterpret_cast<UsableObjCommitCompFn>(aiBase + Game::AiRva::kUsableObjCommitUseCompleted);
        fnCommitComp(reinterpret_cast<void*>(usableEnt), netPlayer);
        if (outObjFound) *outObjFound = true;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

void SehReleaseNavPath(uintptr_t aiBase, uintptr_t pathObj) noexcept {
    if (!aiBase || !pathObj || pathObj == static_cast<uintptr_t>(-1)) return;
    uintptr_t apiTable = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return;
    uintptr_t fnAddr = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kNavPathFindRelease, fnAddr) || !fnAddr) return;
    uint32_t exc = 0;
    __try {
        auto fn = reinterpret_cast<ApiNavPathReleaseFn>(fnAddr);
        fn(reinterpret_cast<void*>(pathObj));
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
    }
}

bool SehRequestNavPath(uintptr_t aiBase,
                       const float startPos[3],
                       const float endPos[3],
                       uintptr_t* outPathObj,
                       uint32_t* outExcCode) noexcept {
    if (outPathObj) *outPathObj = 0;
    if (outExcCode) *outExcCode = 0;
    if (!aiBase || !startPos || !endPos) return false;
    uintptr_t apiTable = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return false;
    uintptr_t fnAddr = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kNavPathFindRequest, fnAddr) || !fnAddr) return false;

    uint8_t params[0x5F0];
    BuildNavPathParams(aiBase, params);

    uint32_t exc = 0;
    __try {
        auto fn = reinterpret_cast<ApiNavPathRequestFn>(fnAddr);
        void* pathPtr = fn(0u, startPos, endPos, params, 0x5F0u);
        const uintptr_t pv = reinterpret_cast<uintptr_t>(pathPtr);
        if (pv == 0 || pv == static_cast<uintptr_t>(-1)) {
            return false;
        }
        if (outPathObj) *outPathObj = pv;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehPollNavPath(uintptr_t pathObj,
                    uint32_t* outStatus,
                    NavWaypoint28* outWps,
                    uint32_t maxWps,
                    uint32_t* outWpCount,
                    uint32_t* outExcCode) noexcept {
    if (outStatus) *outStatus = 0;
    if (outWpCount) *outWpCount = 0;
    if (outExcCode) *outExcCode = 0;
    if (!pathObj || pathObj == static_cast<uintptr_t>(-1)) return false;

    uint32_t exc = 0;
    __try {
        const uint32_t st = *reinterpret_cast<const uint32_t*>(pathObj + 0x00u);
        if (outStatus) *outStatus = st;
        if (st == 5u && outWps && maxWps > 0u) {
            const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(pathObj + 0x04u);
            const uint32_t cnt  = *reinterpret_cast<const uint32_t*>(pathObj + 0x08u);
            if (arr && cnt > 0u && cnt <= 256u) {
                const uint32_t take = (cnt < maxWps) ? cnt : maxWps;
                uint32_t written = 0;
                for (uint32_t k = 0; k < take; ++k) {
                    const uintptr_t wpAddr = arr + static_cast<uintptr_t>(k) * 0x1Cu;
                    const float* wpPos = reinterpret_cast<const float*>(wpAddr);
                    if (std::isfinite(wpPos[0]) && std::isfinite(wpPos[1]) && std::isfinite(wpPos[2])) {
                        std::memcpy(&outWps[written], reinterpret_cast<const void*>(wpAddr), 0x1Cu);
                        ++written;
                    }
                }
                if (outWpCount) *outWpCount = written;
            }
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

struct CrossingCallArgs {
    uintptr_t   ent;          // +0x00
    const void* wp0;          // +0x04
    const void* wp1;          // +0x08
    const void* wp2;          // +0x0C
    uint16_t*   outType;      // +0x10
    uint16_t*   outSteepleId; // +0x14
    uint16_t*   outSubAnim;   // +0x18
    float*      outEndPos3;   // +0x1C
    uintptr_t   fnAddr;       // +0x20
};
static_assert(offsetof(CrossingCallArgs, ent) == 0x00);
static_assert(offsetof(CrossingCallArgs, wp0) == 0x04);
static_assert(offsetof(CrossingCallArgs, wp1) == 0x08);
static_assert(offsetof(CrossingCallArgs, wp2) == 0x0C);
static_assert(offsetof(CrossingCallArgs, outType) == 0x10);
static_assert(offsetof(CrossingCallArgs, outSteepleId) == 0x14);
static_assert(offsetof(CrossingCallArgs, outSubAnim) == 0x18);
static_assert(offsetof(CrossingCallArgs, outEndPos3) == 0x1C);
static_assert(offsetof(CrossingCallArgs, fnAddr) == 0x20);

__declspec(noinline) void CallComputeCrossingRaw(const CrossingCallArgs* args) noexcept {
    __asm {
        push ebx
        push esi
        push edi

        mov edx, args
        mov eax, [edx + 18h]
        push eax

        sub esp, 1Ch
        mov edi, esp
        mov esi, [edx + 0Ch]
        mov ecx, 7
        cld
        rep movsd

        sub esp, 1Ch
        mov edi, esp
        mov esi, [edx + 08h]
        mov ecx, 7
        rep movsd

        sub esp, 1Ch
        mov edi, esp
        mov esi, [edx + 04h]
        mov ecx, 7
        rep movsd

        mov eax, [edx + 00h]
        push eax

        mov eax, [edx + 10h]
        mov edi, [edx + 14h]
        mov esi, [edx + 1Ch]
        mov ebx, [edx + 20h]
        call ebx
        add esp, 5Ch

        pop edi
        pop esi
        pop ebx
    }
}

__declspec(noinline) void CallActSetU16Raw(uintptr_t fnAddr, uintptr_t actPtr, uint16_t val) noexcept {
    __asm {
        mov eax, actPtr
        mov cx, val
        mov edx, fnAddr
        push ebx
        push esi
        push edi
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

bool SehIsBotTraversalActionActive(uintptr_t aiBase, uintptr_t ent) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    const uintptr_t vtCross  = aiBase + Game::AiRva::kActionCrossingVtableRva;
    const uintptr_t vtVault  = aiBase + Game::AiRva::kActionVaultVtableRva;
    const uintptr_t vtLadder = aiBase + Game::AiRva::kActionLadderVtableRva;
    uint32_t exc = 0;
    __try {
        const uint32_t cnt = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kActiveActionCount);
        const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(ent + Game::PlayerOff::kActiveActionVecData);
        if (!arr || cnt == 0u || cnt > 64u) return false;
        for (uint32_t k = 0; k < cnt; ++k) {
            const uintptr_t act = *reinterpret_cast<const uintptr_t*>(arr + static_cast<uintptr_t>(k) * sizeof(uintptr_t));
            if (!act) continue;
            const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(act);
            if (vt == vtCross || vt == vtVault || vt == vtLadder) {
                const uint32_t st = *reinterpret_cast<const uint32_t*>(act + 0x0Cu);
                if (st < 3u) return true;
            }
        }
        return false;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehTriggerNativeNavCrossing(uintptr_t aiBase,
                                 uintptr_t ent,
                                 const NavWaypoint28& wp0,
                                 const NavWaypoint28& wp1,
                                 const NavWaypoint28& wp2,
                                 uint16_t* outCrossType,
                                 uint16_t* outSteepleId,
                                 uint32_t* outExcCode) noexcept {
    if (outCrossType) *outCrossType = 0xFFFFu;
    if (outSteepleId) *outSteepleId = 0xFFFFu;
    if (outExcCode) *outExcCode = 0u;
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return false;

    uint32_t exc = 0;
    __try {
        uint16_t crossType = 0xFFFFu;
        uint16_t steepleId = 0xFFFFu;
        uint16_t subAnim   = 0xFFFFu;
        float endPos[3]{};

        CrossingCallArgs args{};
        args.ent          = ent;
        args.wp0          = &wp0;
        args.wp1          = &wp1;
        args.wp2          = &wp2;
        args.outType      = &crossType;
        args.outSteepleId = &steepleId;
        args.outSubAnim   = &subAnim;
        args.outEndPos3   = endPos;
        args.fnAddr       = aiBase + Game::AiRva::kComputeCrossingFromNav;

        CallComputeCrossingRaw(&args);
        if (outCrossType) *outCrossType = crossType;
        if (outSteepleId) *outSteepleId = steepleId;
        if (steepleId == 0xFFFFu) {
            return false;
        }

        const float anchorPos[3]{
            (crossType == 4u) ? wp1.pos[0] : wp0.pos[0],
            (crossType == 4u) ? wp1.pos[1] : wp0.pos[1],
            wp0.pos[2]
        };

        float dx = wp2.pos[0] - wp1.pos[0];
        float dy = wp2.pos[1] - wp1.pos[1];
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) {
            dx = endPos[0] - anchorPos[0];
            dy = endPos[1] - anchorPos[1];
            len = std::sqrt(dx * dx + dy * dy);
        }
        float crossDir[3]{ 1.0f, 0.0f, 0.0f };
        if (len >= 1e-4f) {
            crossDir[0] = dx / len;
            crossDir[1] = dy / len;
        }

        // Align move direction & stop speed (0x1037534F / 0x10375432)
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(ent);
        auto fnSetMove = reinterpret_cast<EntSetMoveDirFn>(vtable[Game::AiRva::kPlayerSetMoveDirOff / 4]);
        fnSetMove(reinterpret_cast<void*>(ent), crossDir, 0.0f, 1u);

        const bool isVault = (crossType == 1u || crossType == 2u);
        void* act = isVault
            ? reinterpret_cast<EntStartVaultAct10Fn>(aiBase + Game::AiRva::kPlayerStartVaultAct10)(reinterpret_cast<void*>(ent))
            : reinterpret_cast<EntStartCrossAct11Fn>(aiBase + Game::AiRva::kPlayerStartCrossAct11)(reinterpret_cast<void*>(ent));
        if (!act) {
            return false;
        }

        const uintptr_t actAddr = reinterpret_cast<uintptr_t>(act);
        CallActSetU16Raw(aiBase + Game::AiRva::kAct23SetCoverFlags, actAddr, steepleId);
        CallActSetU16Raw(aiBase + Game::AiRva::kActSetCrossSubAnim, actAddr, subAnim);

        auto fnEndPos = reinterpret_cast<ActSetVec3Fn>(aiBase + Game::AiRva::kActSetCrossEndPos);
        fnEndPos(act, endPos[0], endPos[1], endPos[2]);

        auto fnAnchor = reinterpret_cast<ActSetVec3Fn>(aiBase + (isVault ? Game::AiRva::kAct10SetAnchor : Game::AiRva::kAct11SetAnchor));
        fnAnchor(act, anchorPos[0], anchorPos[1], anchorPos[2]);

        auto fnDir = reinterpret_cast<ActSetVec3Fn>(aiBase + (isVault ? Game::AiRva::kAct10SetDir : Game::AiRva::kAct11SetDir));
        fnDir(act, crossDir[0], crossDir[1], crossDir[2]);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

__declspec(noinline) void CallLadderComputeStartPosRaw(uintptr_t fnAddr,
                                                       uintptr_t ladderPtr,
                                                       float* outPos3,
                                                       uint32_t isTop) noexcept {
    __asm {
        push ebx
        push esi
        push edi
        mov edi, ladderPtr
        mov esi, outPos3
        mov eax, isTop
        mov edx, fnAddr
        push eax
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

__declspec(noinline) void CallActSetU8Raw(uintptr_t fnAddr, uintptr_t actPtr, uint8_t val) noexcept {
    __asm {
        push ebx
        push esi
        push edi
        mov eax, actPtr
        mov cl, val
        mov edx, fnAddr
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

__declspec(noinline) void CallNetVarU32SetRaw(uintptr_t fnAddr, uintptr_t netVarPtr, const uint32_t* pKey) noexcept {
    __asm {
        push ebx
        push esi
        push edi
        mov ecx, netVarPtr
        mov eax, pKey
        mov edx, fnAddr
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

bool SehTriggerNativeNavLadder(uintptr_t aiBase,
                                uintptr_t ent,
                                const NavWaypoint28& wp0,
                                uint32_t* outIsTop,
                                uint8_t* outNumRungs,
                                uint8_t* outTargetRung,
                                uint32_t* outExcCode) noexcept {
    if (outIsTop) *outIsTop = 0u;
    if (outNumRungs) *outNumRungs = 0u;
    if (outTargetRung) *outTargetRung = 0u;
    if (outExcCode) *outExcCode = 0u;
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return false;

    uintptr_t apiTable = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return false;
    uintptr_t fnGetDir = 0, fnGetKey = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kGaoGetDir, fnGetDir) || !fnGetDir) return false;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kGaoGetKey, fnGetKey) || !fnGetKey) return false;

    uint32_t exc = 0;
    __try {
        uint32_t isTop = 0u;
        auto fnFindLadder = reinterpret_cast<FindNearestLadderFn>(aiBase + Game::AiRva::kFindNearestLadder);
        void* ladderRef = fnFindLadder(wp0.pos[0], wp0.pos[1], wp0.pos[2], &isTop);
        if (!ladderRef) {
            return false;
        }
        auto fnResolve = reinterpret_cast<LadderRefResolveFn>(aiBase + Game::AiRva::kLadderRefResolve);
        void* ladder = fnResolve(ladderRef);
        if (!ladder) {
            return false;
        }
        const uintptr_t ladderAddr = reinterpret_cast<uintptr_t>(ladder);
        void* pLadderGao = *reinterpret_cast<void**>(ladderAddr + 0x14u);
        const uint8_t numRungs = *reinterpret_cast<const uint8_t*>(ladderAddr + 0x28u);
        if (!pLadderGao || numRungs == 0u) {
            return false;
        }

        auto fnStart2D = reinterpret_cast<EntStartLadderAct2DFn>(aiBase + Game::AiRva::kPlayerStartLadderAct2D);
        void* act2D = fnStart2D(reinterpret_cast<void*>(ent));
        if (!act2D) {
            return false;
        }
        const uintptr_t actAddr = reinterpret_cast<uintptr_t>(act2D);

        // Claim ladder occupancy (cleared automatically by Action 0x2D OnExit via [ent+0x2084])
        *reinterpret_cast<uint8_t*>(ladderAddr + 0x18u) = 1u;

        const uint32_t gaoKey = reinterpret_cast<ApiGaoGetKeyFn>(fnGetKey)(pLadderGao);
        CallNetVarU32SetRaw(aiBase + Game::AiRva::kPlayerSetLadderGaoKey,
                            ent + Game::PlayerOff::kLadderGaoKeyNetVar,
                            &gaoKey);

        float ladderDir[3]{ 1.0f, 0.0f, 0.0f };
        reinterpret_cast<ApiGaoGetDirFn>(fnGetDir)(pLadderGao, ladderDir);
        reinterpret_cast<ActSetVec3Fn>(aiBase + Game::AiRva::kAct2DSetDir)(act2D, ladderDir[0], ladderDir[1], ladderDir[2]);

        float startPos[3]{ wp0.pos[0], wp0.pos[1], wp0.pos[2] };
        CallLadderComputeStartPosRaw(aiBase + Game::AiRva::kLadderComputeStartPos, ladderAddr, startPos, isTop);
        reinterpret_cast<ActSetVec3Fn>(aiBase + Game::AiRva::kAct2DSetStartPos)(act2D, startPos[0], startPos[1], startPos[2]);

        CallActSetU8Raw(aiBase + Game::AiRva::kAct2DSetNumRungs, actAddr, numRungs);
        CallActSetU16Raw(aiBase + Game::AiRva::kAct23SetCoverFlags, actAddr, (isTop != 0u) ? 1u : 0u);

        const uint8_t targetRung = (isTop == 0u)
            ? static_cast<uint8_t>(std::min<uint32_t>(static_cast<uint32_t>(numRungs) + 2u, 255u))
            : 0u;
        *reinterpret_cast<uint8_t*>(actAddr + 0x5Eu) = targetRung;
        *reinterpret_cast<float*>(actAddr + 0x58u) = 1.0f;

        if (outIsTop) *outIsTop = isTop;
        if (outNumRungs) *outNumRungs = numRungs;
        if (outTargetRung) *outTargetRung = targetRung;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehTickBotLadderClimb(uintptr_t aiBase, uintptr_t ent, uint8_t targetRung) noexcept {
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return false;
    const uintptr_t vtLadder = aiBase + Game::AiRva::kActionLadderVtableRva;
    uint32_t exc = 0;
    __try {
        const uintptr_t actAddr = ent + Game::PlayerOff::kLadderAction2DObj;
        if (*reinterpret_cast<const uintptr_t*>(actAddr) != vtLadder) {
            return false;
        }
        const uint32_t state = *reinterpret_cast<const uint32_t*>(actAddr + 0x0Cu);
        if (state >= 3u) {
            return false;
        }
        *reinterpret_cast<uint8_t*>(actAddr + 0x5Eu) = targetRung;
        if (*reinterpret_cast<const uint8_t*>(actAddr + 0x54u) == 3u) {
            *reinterpret_cast<float*>(actAddr + 0x58u) = 1.0f;
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehQueryCoverAtPos(uintptr_t aiBase,
                        const float searchPos[3],
                        float radius,
                        uint32_t* outCoverId,
                        NativeCoverInfo* outInfo,
                        uint32_t* outExcCode) noexcept {
    if (outCoverId) *outCoverId = 0xFFFFFFFFu;
    if (outInfo) std::memset(outInfo, 0, sizeof(*outInfo));
    if (outExcCode) *outExcCode = 0;
    if (!aiBase || !searchPos || !outInfo) return false;

    uintptr_t apiTable = 0, yetiEngine = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return false;
    if (!Core::SafeRead(aiBase + Game::AiRva::kYetiEnginePtr, yetiEngine) || !yetiEngine) return false;

    uintptr_t fnFind = 0, fnIsValid = 0, fnPrep = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kCoverFindNearest, fnFind) || !fnFind) return false;
    Core::SafeRead(apiTable + Game::ApiOff::kCoverIsValid, fnIsValid);
    if (!Core::SafeRead(apiTable + Game::ApiOff::kCoverGetInfoPrep, fnPrep) || !fnPrep) return false;

    uint32_t exc = 0;
    __try {
        auto findNearest = reinterpret_cast<ApiCoverFindNearestFn>(fnFind);
        const uint32_t covId = findNearest(searchPos, radius, 0u);
        if (covId == 0xFFFFFFFFu) {
            return false;
        }
        if (fnIsValid) {
            auto isValid = reinterpret_cast<ApiCoverIsValidFn>(fnIsValid);
            if (!isValid(covId)) {
                return false;
            }
        }
        auto prepInfo = reinterpret_cast<ApiCoverGetInfoPrepFn>(fnPrep);
        prepInfo(covId);

        uintptr_t* engVt = *reinterpret_cast<uintptr_t**>(yetiEngine);
        if (!engVt) return false;
        auto getInfoPtr = reinterpret_cast<EngineGetCoverInfoFn>(engVt[Game::EngineApiOff::kGetCoverInfoPtr / 4]);
        if (!getInfoPtr) return false;

        const void* pRaw = getInfoPtr(reinterpret_cast<void*>(yetiEngine));
        if (!pRaw) return false;

        const auto* pInfo = reinterpret_cast<const NativeCoverInfo*>(pRaw);
        if (!std::isfinite(pInfo->pos[0]) || !std::isfinite(pInfo->pos[1]) || !std::isfinite(pInfo->pos[2])) {
            return false;
        }
        std::memcpy(outInfo, pInfo, sizeof(NativeCoverInfo));
        if (outCoverId) *outCoverId = covId;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehQueryCoversInCylinder(uintptr_t aiBase,
                              const float centerPos[3],
                              float minRadius,
                              float maxRadius,
                              uint32_t maxOut,
                              uint32_t* outIds,
                              NativeCoverInfo* outInfos,
                              uint32_t* outCount,
                              uint32_t* outExcCode) noexcept {
    if (outCount) *outCount = 0u;
    if (outExcCode) *outExcCode = 0u;
    if (!aiBase || !centerPos || !outIds || !outInfos || maxOut == 0u) return false;

    uintptr_t apiTable = 0, yetiEngine = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return false;
    if (!Core::SafeRead(aiBase + Game::AiRva::kYetiEnginePtr, yetiEngine) || !yetiEngine) return false;

    uintptr_t fnFindCyl = 0, fnListCount = 0, fnListGetId = 0, fnListValid = 0, fnListRelease = 0;
    uintptr_t fnIsValid = 0, fnPrep = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kCoverFindInCylinder, fnFindCyl) || !fnFindCyl) return false;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kCoverListGetCount, fnListCount) || !fnListCount) return false;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kCoverListGetId, fnListGetId) || !fnListGetId) return false;
    Core::SafeRead(apiTable + Game::ApiOff::kCoverListIsValid, fnListValid);
    Core::SafeRead(apiTable + Game::ApiOff::kCoverListRelease, fnListRelease);
    Core::SafeRead(apiTable + Game::ApiOff::kCoverIsValid, fnIsValid);
    if (!Core::SafeRead(apiTable + Game::ApiOff::kCoverGetInfoPrep, fnPrep) || !fnPrep) return false;

    uint32_t exc = 0;
    __try {
        const float cyl5[5]{ centerPos[0], centerPos[1], centerPos[2], minRadius, maxRadius };
        auto findCyl = reinterpret_cast<ApiCoverFindInCylFn>(fnFindCyl);
        const uint32_t listH = findCyl(cyl5, maxOut, 0u, 1u);
        if (listH == 0u) return false;

        auto listCount = reinterpret_cast<ApiCoverListCountFn>(fnListCount);
        auto listGetId = reinterpret_cast<ApiCoverListGetIdFn>(fnListGetId);
        auto isValid = reinterpret_cast<ApiCoverIsValidFn>(fnIsValid);
        auto prepInfo = reinterpret_cast<ApiCoverGetInfoPrepFn>(fnPrep);
        uintptr_t* engVt = *reinterpret_cast<uintptr_t**>(yetiEngine);
        auto getInfoPtr = engVt
            ? reinterpret_cast<EngineGetCoverInfoFn>(engVt[Game::EngineApiOff::kGetCoverInfoPtr / 4])
            : nullptr;

        uint32_t written = 0u;
        if (getInfoPtr) {
            const uint32_t cnt = listCount(listH);
            const uint32_t cap = (cnt < maxOut) ? cnt : maxOut;
            for (uint32_t k = 0u; k < cap; ++k) {
                const uint32_t covId = listGetId(listH, k);
                if (covId == 0xFFFFFFFFu) continue;
                if (isValid && !isValid(covId)) continue;
                prepInfo(covId);
                const void* pRaw = getInfoPtr(reinterpret_cast<void*>(yetiEngine));
                if (!pRaw) continue;
                const auto* pInfo = reinterpret_cast<const NativeCoverInfo*>(pRaw);
                if (pInfo->valid0 == 0u ||
                    !std::isfinite(pInfo->pos[0]) || !std::isfinite(pInfo->pos[1]) || !std::isfinite(pInfo->pos[2])) {
                    continue;
                }
                outIds[written] = covId;
                std::memcpy(&outInfos[written], pInfo, sizeof(NativeCoverInfo));
                ++written;
            }
        }

        if (fnListValid && fnListRelease) {
            auto listValidFn = reinterpret_cast<ApiCoverListValidFn>(fnListValid);
            auto listReleaseFn = reinterpret_cast<ApiCoverListReleaseFn>(fnListRelease);
            if (listValidFn(listH)) {
                listReleaseFn(listH);
            }
        }
        if (outCount) *outCount = written;
        return written > 0u;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehStartReload(uintptr_t ent, uintptr_t aiBase) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    void* act = nullptr;
    __try {
        auto fn = reinterpret_cast<EntStartReloadFn>(aiBase + Game::AiRva::kPlayerStartReload);
        act = fn(reinterpret_cast<void*>(ent));
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
    return act != nullptr;
}

bool SehIsEmbeddedActionActive(uintptr_t ent, uintptr_t actOff) noexcept {
    if (!ent) return false;
    uint32_t st = 0u;
    if (!Core::SafeRead(ent + actOff + 0x0Cu, st)) return false;
    return (st == 1u || st == 2u);
}

using EntGetGrenadeHandleFn = uint16_t* (__thiscall*)(void* thisPtr, uint16_t* outHandle);

__declspec(noinline) uint32_t CallU32EaxRaw(uintptr_t fnAddr, uintptr_t entInEax) noexcept {
    uint32_t retVal = 0;
    __asm {
        push ebx
        push esi
        push edi
        mov eax, entInEax
        mov edx, fnAddr
        call edx
        mov retVal, eax
        pop edi
        pop esi
        pop ebx
    }
    return retVal;
}

__declspec(noinline) void CallConfigureThrow12Raw(uintptr_t fnAddr,
                                                  uintptr_t act12,
                                                  uint32_t grenType,
                                                  uint32_t grenHandle32) noexcept {
    __asm {
        push ebx
        push esi
        push edi
        push grenHandle32
        mov eax, act12
        mov ecx, grenType
        mov edx, fnAddr
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

__declspec(noinline) void CallWeaponSwapWrapperRaw(uintptr_t fnAddr, uintptr_t entInEax) noexcept {
    __asm {
        push ebx
        push esi
        push edi
        mov eax, entInEax
        mov edx, fnAddr
        push 0
        push 0
        push 0
        call edx
        pop edi
        pop esi
        pop ebx
    }
}

bool SehStartThrowGrenade(uintptr_t aiBase,
                          uintptr_t ent,
                          uint16_t* outGrenHandle,
                          uint32_t* outGrenType,
                          uint32_t* outExcCode) noexcept {
    if (outGrenHandle) *outGrenHandle = 0u;
    if (outGrenType) *outGrenType = 0u;
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    bool ok = false;
    __try {
        uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(ent + Game::EntityOff::kVtable);
        auto getGrenFn = *reinterpret_cast<EntGetGrenadeHandleFn*>(vtable + Game::AiRva::kPlayerGetGrenadeHandleOff);
        uint16_t grenH = 0u;
        getGrenFn(reinterpret_cast<void*>(ent), &grenH);
        if (outGrenHandle) *outGrenHandle = grenH;
        if (grenH != 0u) {
            auto startThrowFn = reinterpret_cast<EntStartReloadFn>(aiBase + Game::AiRva::kPlayerStartThrowGrenade12);
            void* act12 = startThrowFn(reinterpret_cast<void*>(ent));
            if (act12 != nullptr) {
                uint32_t gType = CallU32EaxRaw(aiBase + Game::AiRva::kPlayerGetThrowMode, ent);
                if (gType == 0xFFu || gType == 0u || gType >= 0x20u) {
                    uintptr_t wpnMgr = 0u;
                    uint32_t slot0Type = 0u;
                    if (Core::SafeRead(ent + 0x22F8u, wpnMgr) && wpnMgr != 0u &&
                        Core::SafeRead(wpnMgr + 0x24u, slot0Type) &&
                        slot0Type >= 0x0Au && slot0Type <= 0x18u) {
                        gType = slot0Type;
                    } else {
                        gType = 0x0Au; // Frag default matching SP_AI_GetGrenType (0x1059F130)
                    }
                }
                if (outGrenType) *outGrenType = gType;
                CallConfigureThrow12Raw(aiBase + Game::AiRva::kAct12ConfigureThrow,
                                        reinterpret_cast<uintptr_t>(act12), gType, static_cast<uint32_t>(grenH));
                // Clear cook-hold flag so Act12::vt[7] (0x104D2A60) marks Action 0x12 finished (state=4) on release.
                *reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(act12) + 0x77u) = 0u;
                CallU32EaxRaw(aiBase + Game::AiRva::kHumanStopConflictingActions, ent);
                ok = true;
            }
        }
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        ok = false;
    }
    return ok;
}

void SehForceCancelThrowGrenade12(uintptr_t aiBase, uintptr_t ent) noexcept {
    if (!aiBase || !ValidatePlayerEntity(ent, aiBase)) return;
    uint32_t exc = 0;
    __try {
        *reinterpret_cast<uint32_t*>(ent + Game::PlayerOff::kThrowGrenadeAction12Obj + 0x0Cu) = 4u;
        CallU32EaxRaw(aiBase + Game::AiRva::kHumanStopConflictingActions, ent);
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
    }
}

bool SehStartWeaponSwap(uintptr_t aiBase, uintptr_t ent, uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        CallWeaponSwapWrapperRaw(aiBase + Game::AiRva::kPlayerWeaponSwapWrapper, ent);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehStartMelee53(uintptr_t aiBase,
                     uintptr_t ent,
                     const float targetPos[3],
                     uint16_t targetHandle,
                     uintptr_t targetEnt,
                     uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0u;
    if (!ValidatePlayerEntity(ent, aiBase)) return false;
    uint32_t exc = 0;
    __try {
        auto fn = reinterpret_cast<EntStartReloadFn>(aiBase + Game::AiRva::kPlayerStartMelee53);
        void* act53 = fn(reinterpret_cast<void*>(ent));
        if (!act53) return false;
        uintptr_t p = reinterpret_cast<uintptr_t>(act53);
        if (targetPos) {
            *reinterpret_cast<float*>(p + 0x3Cu) = targetPos[0];
            *reinterpret_cast<float*>(p + 0x40u) = targetPos[1];
            *reinterpret_cast<float*>(p + 0x44u) = targetPos[2];
        }
        *reinterpret_cast<uint16_t*>(p + 0x48u) = targetHandle;
        *reinterpret_cast<uintptr_t*>(p + 0x4Cu) = targetEnt;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehQueryAnimDiag(uintptr_t aiBase, uintptr_t pGao, uint8_t* outFlag66, uint8_t* outFlag65,
                      int32_t* outCh0, int32_t* outCh8) noexcept {
    if (outFlag66) *outFlag66 = 0;
    if (outFlag65) *outFlag65 = 0;
    if (outCh0) *outCh0 = -1;
    if (outCh8) *outCh8 = -1;
    if (!aiBase || !pGao) return false;
    uintptr_t apiTable = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) return false;
    uintptr_t fnFlagAddr = 0, fnChAddr = 0;
    Core::SafeRead(apiTable + Game::ApiOff::kAnimCheckFlag14DC, fnFlagAddr);
    Core::SafeRead(apiTable + Game::ApiOff::kAnimGetChannel2160, fnChAddr);
    uint32_t exc = 0;
    __try {
        void* gao = reinterpret_cast<void*>(pGao);
        if (fnFlagAddr) {
            auto fnFlag = reinterpret_cast<ApiAnimCheckFlagFn>(fnFlagAddr);
            if (outFlag66) *outFlag66 = fnFlag(gao, 0x66u) & 1u;
            if (outFlag65) *outFlag65 = fnFlag(gao, 0x65u) & 1u;
        }
        if (fnChAddr) {
            auto fnCh = reinterpret_cast<ApiAnimGetChannelFn>(fnChAddr);
            if (outCh0) *outCh0 = fnCh(gao, 0u);
            if (outCh8) *outCh8 = fnCh(gao, 8u);
        }
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehCheckLosDx11(uintptr_t exeBase, const float startPos[3], const float endPos[3],
                     uintptr_t ignoreGao0, uintptr_t ignoreGao1,
                     bool* outClear, uint32_t* outHitCount, uint32_t* outHandle, uint32_t* outExcCode) noexcept {
    if (outClear) *outClear = true;
    if (outHitCount) *outHitCount = 0;
    if (outHandle) *outHandle = 0;
    if (outExcCode) *outExcCode = 0;
    if (!exeBase || !startPos || !endPos) return false;

    const uintptr_t delta = exeBase - Game::Dx11Va::kPreferredBase;
    auto fnSubmit   = reinterpret_cast<RayCastSubmitFn>(delta + Game::Dx11Va::kRayCastSubmit);
    auto fnFlush    = reinterpret_cast<RayCastFlushFn>(delta + Game::Dx11Va::kRayCastFlush);
    auto fnIsReady  = reinterpret_cast<RayCastIsReadyFn>(delta + Game::Dx11Va::kRayCastIsReady);
    auto fnGetHits  = reinterpret_cast<RayCastGetHitsFn>(delta + Game::Dx11Va::kRayCastGetHits);

    void* ignores[2]{};
    uint32_t ignoreCnt = 0;
    if (ignoreGao0) ignores[ignoreCnt++] = reinterpret_cast<void*>(ignoreGao0);
    if (ignoreGao1 && ignoreGao1 != ignoreGao0) ignores[ignoreCnt++] = reinterpret_cast<void*>(ignoreGao1);

    uint32_t exc = 0;
    __try {
        uint32_t handle = 0;
        fnSubmit(startPos, nullptr, &handle, endPos, 0u, 0x4u, ignores, ignoreCnt, 0.0f, 0u, 2u);
        if (outHandle) *outHandle = handle;
        if (handle == 0u) {
            return false;
        }
        fnFlush(2u, 1u);
        if (!fnIsReady(handle)) {
            return false;
        }
        void* hitsPtr = nullptr;
        uint32_t hitCount = 0;
        fnGetHits(handle, &hitsPtr, &hitCount);
        if (outHitCount) *outHitCount = hitCount;
        if (outClear) *outClear = (hitCount == 0u);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehWeaponTrigger(uintptr_t wpn, uintptr_t aiBase, uint32_t pullTrigger, const NativeFireParams* fp, uint8_t* outRes) noexcept {
    if (outRes) *outRes = 0;
    if (!wpn || !aiBase || !fp) return false;
    uintptr_t wpnVt = 0;
    if (!Core::SafeRead(wpn, wpnVt) || wpnVt <= aiBase) return false;

    uint32_t exc = 0;
    __try {
        uintptr_t* vtable = reinterpret_cast<uintptr_t*>(wpnVt);
        auto fn = reinterpret_cast<WeaponTriggerFn>(vtable[Game::AiRva::kWeaponTriggerOff / 4]);
        const uint8_t r = fn(reinterpret_cast<void*>(wpn), pullTrigger, fp);
        if (outRes) *outRes = r;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehWeaponSpawnBullet(uintptr_t wpn, uintptr_t botEnt, uintptr_t aiBase, const NativeFireParams* fp) noexcept {
    if (!wpn || !botEnt || !aiBase || !fp) return false;
    if (!ValidatePlayerEntity(botEnt, aiBase)) return false;
    uintptr_t wpnVt = 0;
    if (!Core::SafeRead(wpn, wpnVt) || wpnVt <= aiBase) return false;

    uint8_t* pFlags = reinterpret_cast<uint8_t*>(botEnt + Game::EntityOff::kFlags);
    uint8_t savedFlags = 0;
    bool flagsChanged = false;
    uint32_t exc = 0;
    __try {
        savedFlags = *pFlags;
        NativeFireParams saved{};
        auto* pSlot = reinterpret_cast<NativeFireParams*>(wpn + Game::WeaponOff::kFireParams);
        std::memcpy(&saved, pSlot, sizeof(NativeFireParams));
        std::memcpy(pSlot, fp, sizeof(NativeFireParams));

        // CreateProjectile (0x10045BF4..0x10045C03) sets [proj+0x6EE]=1 only if fp.b0!=0 && (shooter+0x2C)&1
        if ((savedFlags & 0x01u) == 0u) {
            *pFlags = static_cast<uint8_t>(savedFlags | 0x01u);
            flagsChanged = true;
        }

        uintptr_t* vtable = reinterpret_cast<uintptr_t*>(wpnVt);
        auto fn = reinterpret_cast<WeaponSpawnBulletFn>(vtable[Game::AiRva::kWeaponSpawnBulletOff / 4]);
        fn(reinterpret_cast<void*>(wpn));

        if (flagsChanged) {
            *pFlags = savedFlags;
            flagsChanged = false;
        }
        std::memcpy(pSlot, &saved, sizeof(NativeFireParams));
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        if (flagsChanged) {
            *pFlags = savedFlags;
        }
        return false;
    }
}

bool SehRefillWeaponMag(uintptr_t wpn, uint16_t* outMag, uint16_t* outRes) noexcept {
    if (outMag) *outMag = 0;
    if (outRes) *outRes = 0;
    if (!wpn) return false;
    uint32_t exc = 0;
    __try {
        uint32_t maxMag = *reinterpret_cast<uint32_t*>(wpn + Game::WeaponOff::kMaxMagCapacity);
        if (maxMag == 0 || maxMag > 200) {
            maxMag = 30;
        }
        uint16_t* pMag = reinterpret_cast<uint16_t*>(wpn + Game::WeaponOff::kMagAmmo);
        uint16_t* pRes = reinterpret_cast<uint16_t*>(wpn + Game::WeaponOff::kReserveAmmo);
        const uint32_t curMag = *pMag;
        const uint32_t curRes = *pRes;
        const uint32_t need = (maxMag > curMag) ? (maxMag - curMag) : 0u;
        const uint32_t take = (curRes < need) ? curRes : need;
        *pMag = static_cast<uint16_t>(curMag + take);
        *pRes = static_cast<uint16_t>(curRes - take);
        if (outMag) *outMag = *pMag;
        if (outRes) *outRes = *pRes;
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

void BuildFireParams(uintptr_t wpn,
                     const float muzzlePos[3],
                     const float aimOrigin[3],
                     const float aimDir[3],
                     const float targetPos[3],
                     uint16_t targetHandle,
                     NativeFireParams& fp) noexcept {
    std::memset(&fp, 0, sizeof(fp));
    uint32_t mode = 0;
    float f50 = 0.0f;
    uint8_t b54 = 0;
    Core::SafeRead(wpn + Game::WeaponOff::kFireParamMode, mode);
    Core::SafeRead(wpn + Game::WeaponOff::kFireParamF50, f50);
    Core::SafeRead(wpn + Game::WeaponOff::kFireParamB54, b54);

    fp.b0           = 1;
    fp.b1           = 0;
    fp.mode         = mode;
    fp.spread       = 0.0f;
    fp.muzzlePos[0] = muzzlePos[0];
    fp.muzzlePos[1] = muzzlePos[1];
    fp.muzzlePos[2] = muzzlePos[2];
    fp.aimOrigin[0] = aimOrigin[0];
    fp.aimOrigin[1] = aimOrigin[1];
    fp.aimOrigin[2] = aimOrigin[2];
    fp.aimDir[0]    = aimDir[0];
    fp.aimDir[1]    = aimDir[1];
    fp.aimDir[2]    = aimDir[2];
    fp.targetPos[0] = targetPos[0];
    fp.targetPos[1] = targetPos[1];
    fp.targetPos[2] = targetPos[2];
    fp.targetHandle = targetHandle;
    fp.targetBone   = 0;
    fp.b45          = 1;
    fp.f50          = f50;
    fp.b54          = b54;
    fp.b55          = 1;
    fp.b56          = 1;
}

void ReleaseTriggerForState(BotAiState& st, uintptr_t aiBase, uintptr_t ent) noexcept {
    if (!st.triggerHeld) return;
    st.triggerHeld = false;
    if (!ent || !ValidatePlayerEntity(ent, aiBase)) return;
    const uintptr_t wpn = SehGetActiveWeapon(ent, aiBase);
    if (!wpn) return;
    NativeFireParams fp{};
    const float zero3[3]{0.0f, 0.0f, 0.0f};
    const float fwd3[3]{1.0f, 0.0f, 0.0f};
    BuildFireParams(wpn, zero3, zero3, fwd3, zero3, 0, fp);
    uint8_t dummy = 0;
    SehWeaponTrigger(wpn, aiBase, 0u, &fp, &dummy);
}

uintptr_t SelectTargetEntity(uintptr_t aiBase,
                             const BotSlotView& selfBot,
                             const float selfPos[3],
                             const BotSlotView* bots,
                             size_t botCount,
                             uintptr_t localPlayerEnt,
                             float& outTargetDistSq) noexcept {
    uintptr_t bestTarget = 0;
    float bestDistSq = 1e30f;

    auto consider = [&](uintptr_t candEnt) {
        if (!candEnt || candEnt == selfBot.entity) return;
        if (!ValidatePlayerEntity(candEnt, aiBase) || !IsEntityAlive(candEnt)) return;
        uint32_t candTeam = 0;
        Core::SafeRead(candEnt + Game::PlayerOff::kTeam, candTeam);
        if (selfBot.team != 0 && candTeam != 0 && candTeam == selfBot.team) return;

        float candPos[3]{};
        if (!SehReadEntityPos(candEnt, aiBase, candPos)) return;
        const float dx = candPos[0] - selfPos[0];
        const float dy = candPos[1] - selfPos[1];
        const float dz = candPos[2] - selfPos[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            bestTarget = candEnt;
        }
    };

    consider(localPlayerEnt);
    for (size_t j = 0; j < botCount; ++j) {
        consider(bots[j].entity);
    }

    uintptr_t entMgr = 0;
    if (Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) && entMgr) {
        Game::EntityTypeVector playerVec{};
        const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                  (Game::EntityMgrOff::kPlayerTypeId - 1) * Game::EntityMgrOff::kTypeVecStride;
        if (Core::SafeRead(vecAddr, playerVec) && playerVec.count > 0 && playerVec.dataPtr) {
            const uint32_t maxP = std::min<uint32_t>(playerVec.count, 32u);
            for (uint32_t p = 0; p < maxP; ++p) {
                uintptr_t candEnt = 0;
                if (Core::SafeRead(playerVec.dataPtr + p * sizeof(uintptr_t), candEnt) && candEnt) {
                    consider(candEnt);
                }
            }
        }
    }

    outTargetDistSq = bestDistSq;
    return bestTarget;
}

void SlewDirection(const float curDir[3], const float desiredDir[3], float maxStepRad, float outDir[3]) noexcept {
    float dot = curDir[0] * desiredDir[0] + curDir[1] * desiredDir[1] + curDir[2] * desiredDir[2];
    if (dot > 1.0f) dot = 1.0f;
    if (dot < -1.0f) dot = -1.0f;
    const float angle = std::acos(dot);
    if (angle <= maxStepRad || angle < 1e-4f) {
        outDir[0] = desiredDir[0];
        outDir[1] = desiredDir[1];
        outDir[2] = desiredDir[2];
        return;
    }
    const float t = maxStepRad / angle;
    float x = curDir[0] + (desiredDir[0] - curDir[0]) * t;
    float y = curDir[1] + (desiredDir[1] - curDir[1]) * t;
    float z = curDir[2] + (desiredDir[2] - curDir[2]) * t;
    const float len = std::sqrt(x * x + y * y + z * z);
    if (len > 1e-4f) {
        outDir[0] = x / len;
        outDir[1] = y / len;
        outDir[2] = z / len;
    } else {
        outDir[0] = desiredDir[0];
        outDir[1] = desiredDir[1];
        outDir[2] = desiredDir[2];
    }
}

void ApplyAngularSpread(const float baseDir[3], float spreadDeg, uint32_t& prng, float outDir[3]) noexcept {
    if (spreadDeg <= 0.01f) {
        outDir[0] = baseDir[0];
        outDir[1] = baseDir[1];
        outDir[2] = baseDir[2];
        return;
    }
    const float maxRad = spreadDeg * 0.0174532925f;
    const float yawJit   = NextRandSigned(prng) * maxRad;
    const float pitchJit = NextRandSigned(prng) * (maxRad * 0.65f);

    const float cy = std::cos(yawJit);
    const float sy = std::sin(yawJit);
    float x = baseDir[0] * cy - baseDir[1] * sy;
    float y = baseDir[0] * sy + baseDir[1] * cy;
    float z = baseDir[2] + pitchJit;
    const float len = std::sqrt(x * x + y * y + z * z);
    if (len > 1e-4f) {
        outDir[0] = x / len;
        outDir[1] = y / len;
        outDir[2] = z / len;
    } else {
        outDir[0] = baseDir[0];
        outDir[1] = baseDir[1];
        outDir[2] = baseDir[2];
    }
}

void ApplyFriendlyAvoidanceAndYield(size_t selfIdx,
                                    uint32_t selfTeam,
                                    int selfPriority,
                                    uintptr_t aiBase,
                                    bool isDx11,
                                    uintptr_t exeBase,
                                    uintptr_t selfGao,
                                    const BotSlotView* bots,
                                    size_t botCount,
                                    const BotAiState* allStates,
                                    uintptr_t localPlayerEnt,
                                    uint32_t localPlayerTeam,
                                    const float selfPos[3],
                                    ULONGLONG nowMs,
                                    ULONGLONG& ioYieldUntilMs,
                                    float moveDir[3],
                                    float& ioSpeed01) noexcept {
    if (!bots || botCount == 0u || ioSpeed01 <= 0.01f) return;

    float steerX = 0.0f;
    float steerY = 0.0f;
    bool shouldYield = false;
    float closestHigherPriDist = 1e6f;

    auto accumulateAlly = [&](const float otherPos[3], int otherPriority, bool otherStationary, float fallbackAng) {
        if (std::fabs(otherPos[2] - selfPos[2]) >= 1.5f) return;
        const float toXraw = otherPos[0] - selfPos[0];
        const float toYraw = otherPos[1] - selfPos[1];
        const float d2 = toXraw * toXraw + toYraw * toYraw;
        const float avoidRange = otherStationary ? 2.35f : 2.15f;
        if (d2 >= (avoidRange * avoidRange)) return;

        float toX = 0.0f, toY = 0.0f, d = 0.0f;
        if (d2 > 1e-4f) {
            d = std::sqrt(d2);
            toX = toXraw / d;
            toY = toYraw / d;
        } else {
            d = 0.01f;
            toX = std::cos(fallbackAng);
            toY = std::sin(fallbackAng);
        }

        const float fwdDot = moveDir[0] * toX + moveDir[1] * toY;
        const float radDist = otherStationary ? 1.55f : 1.25f;
        if (d < radDist) {
            const float radW = ((radDist - d) / radDist) * (otherStationary ? 1.85f : 1.15f);
            steerX -= toX * radW;
            steerY -= toY * radW;
        }
        if (fwdDot > 0.10f) {
            // Right-hand (moveDir.y, -moveDir.x) vs Left-hand (-moveDir.y, moveDir.x) perpendiculars.
            // Around stationary allies (e.g., player crouched in cover), pick the open side via DX11 raycast
            // so bots step into the open lane instead of grinding into the cover fence beside them.
            const float rX =  moveDir[1];
            const float rY = -moveDir[0];
            float sideSign = 1.0f;
            if (otherStationary || otherPriority >= 100) {
                bool chosen = false;
                if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                    const float pStart[3]{ selfPos[0], selfPos[1], selfPos[2] + 0.75f };
                    const float eR[3]{ pStart[0] + rX * 1.85f, pStart[1] + rY * 1.85f, pStart[2] };
                    const float eL[3]{ pStart[0] - rX * 1.85f, pStart[1] - rY * 1.85f, pStart[2] };
                    bool clrR = true, clrL = true;
                    uint32_t hh = 0, rh = 0, ex = 0;
                    const bool okR = SehCheckLosDx11(exeBase, pStart, eR, selfGao, 0, &clrR, &hh, &rh, &ex);
                    const bool okL = SehCheckLosDx11(exeBase, pStart, eL, selfGao, 0, &clrL, &hh, &rh, &ex);
                    if (okR && okL && clrR != clrL) {
                        sideSign = clrR ? 1.0f : -1.0f;
                        chosen = true;
                    }
                }
                if (!chosen) {
                    const float cross = moveDir[0] * toY - moveDir[1] * toX; // >0 => ally is on left of forward
                    sideSign = (cross > 0.0f) ? -1.0f : 1.0f;
                }
            }
            const float tanW = ((avoidRange - d) / avoidRange) * ((otherStationary ? 0.90f : 0.55f) + 0.65f * fwdDot);
            steerX += (rX * sideSign) * tanW;
            steerY += (rY * sideSign) * tanW;
        }
        if (!otherStationary && d < 1.10f && fwdDot > 0.45f && otherPriority > selfPriority) {
            shouldYield = true;
            if (d < closestHigherPriDist) {
                closestHigherPriDist = d;
            }
            if (nowMs + 420ull > ioYieldUntilMs) {
                ioYieldUntilMs = nowMs + 420ull;
            }
        }
    };

    for (size_t k = 0; k < botCount; ++k) {
        if (k == selfIdx || bots[k].team != selfTeam) continue;
        const uintptr_t otherEnt = bots[k].entity;
        if (!otherEnt || !ValidatePlayerEntity(otherEnt, aiBase) || !IsEntityAlive(otherEnt)) continue;
        float otherPos[3]{};
        if (!SehReadEntityPos(otherEnt, aiBase, otherPos)) continue;
        int otherPri = 10 + (16 - static_cast<int>(k));
        bool otherStationary = false;
        if (allStates) {
            if (allStates[k].isInteractingObj) {
                otherPri = 60 + (16 - static_cast<int>(k));
            } else if (allStates[k].tacState != TacticalState::Patrol) {
                otherPri = 30 + (16 - static_cast<int>(k));
            }
            otherStationary = allStates[k].inNativeCover || allStates[k].isInteractingObj ||
                              (allStates[k].activeGait == MoveGait::Idle);
        }
        accumulateAlly(otherPos, otherPri, otherStationary, static_cast<float>((selfIdx + k) % 8u) * 0.785398f);
    }

    if (localPlayerEnt && localPlayerTeam == selfTeam &&
        ValidatePlayerEntity(localPlayerEnt, aiBase) && IsEntityAlive(localPlayerEnt)) {
        float playerPos[3]{};
        if (SehReadEntityPos(localPlayerEnt, aiBase, playerPos)) {
            uint16_t pCov67C = 0u;
            float pSpd520 = 0.0f;
            Core::SafeRead(localPlayerEnt + Game::PlayerOff::kCoverFlagsCurr, pCov67C);
            Core::SafeRead(localPlayerEnt + Game::PlayerOff::kMoveSpeed01, pSpd520);
            const bool playerStationary = ((pCov67C & 1u) != 0u) || (pSpd520 < 0.25f);
            accumulateAlly(playerPos, 100, playerStationary, static_cast<float>(selfIdx % 8u) * 0.785398f);
        }
    }

    const float steerLen = std::sqrt(steerX * steerX + steerY * steerY);
    if (steerLen > 1e-4f) {
        const float blend = (steerLen > 0.95f) ? 0.95f : steerLen;
        moveDir[0] += (steerX / steerLen) * blend;
        moveDir[1] += (steerY / steerLen) * blend;
        const float mlen = std::sqrt(moveDir[0] * moveDir[0] + moveDir[1] * moveDir[1]);
        if (mlen > 1e-4f) {
            moveDir[0] /= mlen;
            moveDir[1] /= mlen;
        }
    }

    if (shouldYield || nowMs < ioYieldUntilMs) {
        if (closestHigherPriDist < 1.25f) {
            ioSpeed01 = 0.0f;
        } else {
            ioSpeed01 *= 0.45f;
        }
    }
}

void ComputeSteeredMoveDir(size_t slotIdx,
                           BotAiState& st,
                           uintptr_t aiBase,
                           bool isDx11,
                           uintptr_t exeBase,
                           uintptr_t botGao,
                           const float botPos[3],
                           const float goalPos[3],
                           bool useNavMesh,
                           ULONGLONG nowMs,
                           float dt,
                           float outDir[3],
                           bool* outObstacleNear = nullptr) noexcept {
    if (outObstacleNear) *outObstacleNear = false;

    auto isTripleAt = [](const NavWaypoint28* wps, uint32_t cnt, uint32_t idx) -> bool {
        if (idx + 2u >= cnt) return false;
        const uint32_t t0 = wps[idx].linkType;
        const uint32_t t1 = wps[idx + 1u].linkType;
        const uint32_t t2 = wps[idx + 2u].linkType;
        const bool isCross = (t0 >= 6u && t0 <= 13u && t1 == 5u && t2 >= 6u && t2 <= 13u);
        const bool isLadder = ((t0 == 2u || t0 == 4u) && t1 == 3u && (t2 == 2u || t2 == 4u));
        return isCross || isLadder;
    };

    // 1. Poll any in-flight native NavMesh TaskPathFind handle
    if (st.pendingPathObj != 0 && !g_navDisabledByErr) {
        uint32_t pathStatus = 0, navExc = 0, wpCnt = 0;
        NavWaypoint28 polledWps[64]{};
        if (SehPollNavPath(st.pendingPathObj, &pathStatus, polledWps, 64u, &wpCnt, &navExc)) {
            g_navConsecFailures = 0;
            if (pathStatus == 5u) {
                if (wpCnt > 0u) {
                    std::memcpy(st.navWaypoints, polledWps, wpCnt * sizeof(NavWaypoint28));
                    st.navWaypointCount = wpCnt;
                    st.navWaypointIdx = (wpCnt > 1u && !isTripleAt(st.navWaypoints, wpCnt, 0u)) ? 1u : 0u;
                    st.navFailCount = 0u;
                    st.crossingFailCount = 0u;
                } else {
                    st.navWaypointCount = 0;
                    st.navWaypointIdx = 0;
                    if (st.navFailCount < 250u) ++st.navFailCount;
                }
                if (st.navDiagLogsLeft > 0u) {
                    --st.navDiagLogsLeft;
                    Core::Logger::Log(
                        "BOT_AI",
                        "Bot[%zu] NAV_PATH ready wps=%u goal=(%.1f,%.1f,%.1f)",
                        slotIdx + 1, wpCnt, goalPos[0], goalPos[1], goalPos[2]);
                    Core::Logger::Flush();
                }
                SehReleaseNavPath(aiBase, st.pendingPathObj);
                st.pendingPathObj = 0;
            } else if ((pathStatus == 0u || pathStatus == 1u) && (nowMs - st.lastNavReqMs) < 2000ull) {
                // Async pathfind still running; keep waiting until finished or 2s timeout.
            } else {
                // Failed (status >= 2 and != 5, or timed out > 2s): release immediately so it never deadlocks.
                if (st.navDiagLogsLeft > 0u) {
                    --st.navDiagLogsLeft;
                    Core::Logger::Log("BOT_AI", "Bot[%zu] NAV_PATH failed status=%u (fallback direct)", slotIdx + 1, pathStatus);
                    Core::Logger::Flush();
                }
                SehReleaseNavPath(aiBase, st.pendingPathObj);
                st.pendingPathObj = 0;
                st.navWaypointCount = 0;
                st.navWaypointIdx = 0;
                if (st.navFailCount < 250u) ++st.navFailCount;
            }
        } else {
            SehReleaseNavPath(aiBase, st.pendingPathObj);
            st.pendingPathObj = 0;
            if (st.navFailCount < 250u) ++st.navFailCount;
            if (navExc != 0u) {
                ++g_navConsecFailures;
                Core::Logger::Log("BOT_AI", "Bot[%zu] NAV_POLL exc=0x%08X (fail=%u)",
                                  slotIdx + 1, navExc, g_navConsecFailures);
                Core::Logger::Flush();
                if (g_navConsecFailures >= 3u) {
                    g_navDisabledByErr = true;
                    Core::Logger::Log("BOT_AI", "NavMesh pathfinding disabled after 3 exceptions.");
                    Core::Logger::Flush();
                }
            }
        }
    }

    // 2. Request a new NavMesh path only when needed (protect active crossing/ladder triples & prevent fork thrashing)
    const float gdx = goalPos[0] - st.navGoalPos[0];
    const float gdy = goalPos[1] - st.navGoalPos[1];
    const float goalShift = std::sqrt(gdx * gdx + gdy * gdy);
    const float directDx = goalPos[0] - botPos[0];
    const float directDy = goalPos[1] - botPos[1];
    const float directDist = std::sqrt(directDx * directDx + directDy * directDy);
    const bool approachingTriple = isTripleAt(st.navWaypoints, st.navWaypointCount, st.navWaypointIdx);

    if (useNavMesh && !g_navDisabledByErr && !st.crossingActive && directDist > 2.2f && st.pendingPathObj == 0) {
        const bool needRepath = !st.hasNavGoal ||
                                (st.navWaypointIdx >= st.navWaypointCount) ||
                                (!approachingTriple && (goalShift > 4.5f || (nowMs - st.lastNavReqMs >= 4200ull)));
        if (needRepath && (nowMs - st.lastNavReqMs >= 550ull)) {
            st.lastNavReqMs = nowMs;
            st.navGoalPos[0] = goalPos[0];
            st.navGoalPos[1] = goalPos[1];
            st.navGoalPos[2] = goalPos[2];
            st.hasNavGoal = true;

            uintptr_t newPathObj = 0;
            uint32_t navExc = 0;
            if (SehRequestNavPath(aiBase, botPos, goalPos, &newPathObj, &navExc)) {
                g_navConsecFailures = 0;
                st.pendingPathObj = newPathObj;
            } else {
                if (st.navFailCount < 250u) ++st.navFailCount;
                if (navExc != 0u) {
                    ++g_navConsecFailures;
                    Core::Logger::Log("BOT_AI", "Bot[%zu] NAV_REQ exc=0x%08X (fail=%u)",
                                      slotIdx + 1, navExc, g_navConsecFailures);
                    Core::Logger::Flush();
                    if (g_navConsecFailures >= 3u) {
                        g_navDisabledByErr = true;
                        Core::Logger::Log("BOT_AI", "NavMesh pathfinding disabled after 3 exceptions.");
                        Core::Logger::Flush();
                    }
                }
            }
        }
    }

    // 3. Pick active steering waypoint (preserving crossing/ladder triples & advancing past passed corners cleanly)
    float steerTarget[3]{ goalPos[0], goalPos[1], goalPos[2] };
    while (st.navWaypointIdx < st.navWaypointCount) {
        if (isTripleAt(st.navWaypoints, st.navWaypointCount, st.navWaypointIdx)) {
            break; // Hold crossing/ladder entry waypoint until TickMainThread executes native action
        }
        const float wdx = st.navWaypoints[st.navWaypointIdx].pos[0] - botPos[0];
        const float wdy = st.navWaypoints[st.navWaypointIdx].pos[1] - botPos[1];
        const float wpDistSq = wdx * wdx + wdy * wdy;
        bool passedPlane = false;
        if (wpDistSq < (1.80f * 1.80f) && st.navWaypointIdx + 1u < st.navWaypointCount) {
            const float ndx = st.navWaypoints[st.navWaypointIdx + 1u].pos[0] - st.navWaypoints[st.navWaypointIdx].pos[0];
            const float ndy = st.navWaypoints[st.navWaypointIdx + 1u].pos[1] - st.navWaypoints[st.navWaypointIdx].pos[1];
            const float nlen = std::sqrt(ndx * ndx + ndy * ndy);
            if (nlen > 0.2f && ((wdx * (ndx / nlen) + wdy * (ndy / nlen)) < -0.25f)) {
                passedPlane = true;
            }
        }
        if (wpDistSq < (0.85f * 0.85f) || passedPlane) {
            ++st.navWaypointIdx;
        } else {
            break;
        }
    }
    if (st.navWaypointIdx < st.navWaypointCount) {
        steerTarget[0] = st.navWaypoints[st.navWaypointIdx].pos[0];
        steerTarget[1] = st.navWaypoints[st.navWaypointIdx].pos[1];
        steerTarget[2] = st.navWaypoints[st.navWaypointIdx].pos[2];
    }

    float dirX = steerTarget[0] - botPos[0];
    float dirY = steerTarget[1] - botPos[1];
    float len = std::sqrt(dirX * dirX + dirY * dirY);
    if (len > 1e-4f) {
        dirX /= len;
        dirY /= len;
    } else {
        dirX = 1.0f;
        dirY = 0.0f;
    }

    const float segDz = steerTarget[2] - botPos[2];
    const bool onStairsOrSlope = (std::fabs(segDz) > 0.30f);

    // 4. Snappy stuck detector (0.55s) with raycast-guided escape side
    if (!st.hasStuckRef) {
        st.stuckRefPos[0] = botPos[0];
        st.stuckRefPos[1] = botPos[1];
        st.stuckRefPos[2] = botPos[2];
        st.hasStuckRef = true;
        st.stuckTimerSec = 0.0f;
    } else {
        st.stuckTimerSec += dt;
        if (st.stuckTimerSec >= 0.55f) {
            const float sdx = botPos[0] - st.stuckRefPos[0];
            const float sdy = botPos[1] - st.stuckRefPos[1];
            const float moved = std::sqrt(sdx * sdx + sdy * sdy);
            st.stuckRefPos[0] = botPos[0];
            st.stuckRefPos[1] = botPos[1];
            st.stuckRefPos[2] = botPos[2];
            st.stuckTimerSec = 0.0f;
            if (moved < 0.22f && directDist > 1.8f) {
                if (st.consecStuckCount < 250u) ++st.consecStuckCount;
                bool pickedEscape = false;
                const float s = (st.detourSign >= 0.0f) ? 1.0f : -1.0f;
                const float candAngles[7]{
                    1.0472f * s, -1.0472f * s,
                    1.8326f * s, -1.8326f * s,
                    2.5307f * s, -2.5307f * s,
                    3.1415926f
                };
                if (!onStairsOrSlope && isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                    const float passDist[2]{ 2.40f, 1.45f };
                    for (int pass = 0; pass < 2 && !pickedEscape; ++pass) {
                        const float probeLen = passDist[pass];
                        for (int aIdx = 0; aIdx < 7; ++aIdx) {
                            const float ang = candAngles[aIdx];
                            const float ca = std::cos(ang), sa = std::sin(ang);
                            const float cx = dirX * ca - dirY * sa;
                            const float cy = dirX * sa + dirY * ca;
                            const float sLow[3]{ botPos[0], botPos[1], botPos[2] + 0.62f };
                            const float eLow[3]{ sLow[0] + cx * probeLen, sLow[1] + cy * probeLen, sLow[2] };
                            const float sHigh[3]{ botPos[0], botPos[1], botPos[2] + 1.15f };
                            const float eHigh[3]{ sHigh[0] + cx * probeLen, sHigh[1] + cy * probeLen, sHigh[2] };
                            bool clrLow = false, clrHigh = false;
                            uint32_t h = 0, rh = 0, ex = 0;
                            if (SehCheckLosDx11(exeBase, sLow, eLow, botGao, 0, &clrLow, &h, &rh, &ex) && clrLow &&
                                SehCheckLosDx11(exeBase, sHigh, eHigh, botGao, 0, &clrHigh, &h, &rh, &ex) && clrHigh) {
                                st.detourWorldDir[0] = cx;
                                st.detourWorldDir[1] = cy;
                                st.detourSign = (ang >= 0.0f) ? 1.0f : -1.0f;
                                pickedEscape = true;
                                break;
                            }
                        }
                    }
                }
                if (!pickedEscape) {
                    if (st.consecStuckCount >= 2u) {
                        st.detourWorldDir[0] = -dirX;
                        st.detourWorldDir[1] = -dirY;
                    } else {
                        const float fallbackAng = s * 2.25f;
                        const float cf = std::cos(fallbackAng), sf = std::sin(fallbackAng);
                        st.detourWorldDir[0] = dirX * cf - dirY * sf;
                        st.detourWorldDir[1] = dirX * sf + dirY * cf;
                    }
                    st.detourSign = -st.detourSign;
                }
                st.detourTimerSec = (st.consecStuckCount >= 2u) ? 1.55f : 1.05f;
                if (st.consecStuckCount >= 2u) {
                    st.navWaypointCount = 0u;
                    st.navWaypointIdx = 0u;
                }
                st.hasNavGoal = false; // force fresh nav request
            } else if (moved >= 0.32f) {
                st.consecStuckCount = 0u;
                st.detourWorldDir[0] = 0.0f;
                st.detourWorldDir[1] = 0.0f;
            }
        }
    }

    // 5. Close-range whisker avoidance (skipped on stairs/slopes & crossing/ladder triples so NavMesh elevation changes stay smooth)
    const bool hasActiveNavPath = (st.navWaypointIdx < st.navWaypointCount);
    const bool stillApproachingTriple = isTripleAt(st.navWaypoints, st.navWaypointCount, st.navWaypointIdx);
    float biasRad = 0.0f;
    if (st.detourTimerSec > 0.0f) {
        const float dLenSq = st.detourWorldDir[0] * st.detourWorldDir[0] + st.detourWorldDir[1] * st.detourWorldDir[1];
        if (dLenSq > 0.01f) {
            dirX = st.detourWorldDir[0];
            dirY = st.detourWorldDir[1];
            biasRad = 0.0f;
        } else {
            biasRad = st.detourSign * ((st.consecStuckCount >= 2u) ? 1.35f : 0.95f);
        }
        if (outObstacleNear) *outObstacleNear = true;
        st.detourTimerSec -= dt;
        if (st.detourTimerSec <= 0.0f) {
            st.detourTimerSec = 0.0f;
            st.detourWorldDir[0] = 0.0f;
            st.detourWorldDir[1] = 0.0f;
            st.hasNavGoal = false;
        }
    } else if (onStairsOrSlope || stillApproachingTriple) {
        st.feelerBiasYaw = 0.0f;
        biasRad = 0.0f;
    } else if (directDist > 1.5f &&
               isDx11 && exeBase != 0 && !g_losDisabledByErr &&
               (st.lastFeelerMs == 0 || (nowMs - st.lastFeelerMs) >= 110ull)) {
        st.lastFeelerMs = nowMs;
        const float fwdLen = hasActiveNavPath ? 1.20f : 1.90f;
        const float startF[3]{ botPos[0], botPos[1], botPos[2] + 1.05f };
        const float endFwd[3]{ startF[0] + dirX * fwdLen, startF[1] + dirY * fwdLen, startF[2] };
        bool clearFwd = true;
        uint32_t hits = 0, handle = 0, rayExc = 0;
        bool rayOk = SehCheckLosDx11(exeBase, startF, endFwd, botGao, 0, &clearFwd, &hits, &handle, &rayExc);
        if (rayOk && clearFwd && !hasActiveNavPath) {
            const float lowStart[3]{ botPos[0], botPos[1], botPos[2] + 0.62f };
            const float lowEnd[3]{ lowStart[0] + dirX * 1.45f, lowStart[1] + dirY * 1.45f, lowStart[2] };
            bool clearLow = true;
            if (SehCheckLosDx11(exeBase, lowStart, lowEnd, botGao, 0, &clearLow, &hits, &handle, &rayExc) && !clearLow) {
                clearFwd = false;
            }
        }
        if (rayOk && !clearFwd) {
            if (outObstacleNear) *outObstacleNear = true;
            auto probeAngle = [&](float ang, float distM) -> bool {
                const float ca = std::cos(ang), sa = std::sin(ang);
                const float px = dirX * ca - dirY * sa;
                const float py = dirX * sa + dirY * ca;
                const float eP[3]{ startF[0] + px * distM, startF[1] + py * distM, startF[2] };
                bool clr = true;
                uint32_t hh = 0, hnd = 0, ex = 0;
                SehCheckLosDx11(exeBase, startF, eP, botGao, 0, &clr, &hh, &hnd, &ex);
                if (clr && !hasActiveNavPath) {
                    const float lowS[3]{ botPos[0], botPos[1], botPos[2] + 0.62f };
                    const float lowE[3]{ lowS[0] + px * distM, lowS[1] + py * distM, lowS[2] };
                    bool clrLow = true;
                    SehCheckLosDx11(exeBase, lowS, lowE, botGao, 0, &clrLow, &hh, &hnd, &ex);
                    if (!clrLow) clr = false;
                }
                return clr;
            };
            const bool cL40 = probeAngle(0.70f, 1.55f);
            const bool cR40 = probeAngle(-0.70f, 1.55f);
            if (cL40 && !cR40) {
                st.feelerBiasYaw = 0.68f;
            } else if (cR40 && !cL40) {
                st.feelerBiasYaw = -0.68f;
            } else {
                const bool cL75 = probeAngle(1.31f, 1.40f);
                const bool cR75 = probeAngle(-1.31f, 1.40f);
                if (cL75 && !cR75) {
                    st.feelerBiasYaw = 1.22f;
                } else if (cR75 && !cL75) {
                    st.feelerBiasYaw = -1.22f;
                } else {
                    st.feelerBiasYaw = st.detourSign * 1.35f;
                }
            }
        } else {
            st.feelerBiasYaw = 0.0f;
        }
        biasRad = st.feelerBiasYaw;
    } else {
        biasRad = st.feelerBiasYaw;
    }

    if (outObstacleNear && std::fabs(st.feelerBiasYaw) > 0.10f) {
        *outObstacleNear = true;
    }

    if (std::fabs(biasRad) > 0.01f) {
        const float cb = std::cos(biasRad);
        const float sb = std::sin(biasRad);
        const float rx = dirX * cb - dirY * sb;
        const float ry = dirX * sb + dirY * cb;
        dirX = rx;
        dirY = ry;
    }

    outDir[0] = dirX;
    outDir[1] = dirY;
    outDir[2] = 0.0f;
}

struct CoverPeekOptions {
    bool canOverTop     = false;
    bool canCornerRight = false;
    bool canCornerLeft  = false;
};

CoverPeekOptions EvaluateCoverPeekOptions(bool isDx11,
                                          uintptr_t exeBase,
                                          uintptr_t botGao,
                                          const float botPos[3],
                                          const float outNormal[2],
                                          bool isHigh) noexcept {
    CoverPeekOptions opts{};
    if (!isDx11 || exeBase == 0 || g_losDisabledByErr) {
        opts.canOverTop = !isHigh;
        opts.canCornerRight = true;
        opts.canCornerLeft = true;
        return opts;
    }

    uint32_t hits = 0, handle = 0, rayExc = 0;
    const float outNx = outNormal[0];
    const float outNy = outNormal[1];
    const float rightX = -outNy;
    const float rightY =  outNx;

    if (!isHigh) {
        const float sTop[3]{ botPos[0] + outNx * 0.08f, botPos[1] + outNy * 0.08f, botPos[2] + 1.48f };
        const float eTop[3]{ sTop[0] - outNx * 2.00f, sTop[1] - outNy * 2.00f, sTop[2] };
        bool topClear = false;
        if (SehCheckLosDx11(exeBase, sTop, eTop, botGao, 0, &topClear, &hits, &handle, &rayExc)) {
            opts.canOverTop = topClear;
        }
    }

    auto checkCorner = [&](float sign) -> bool {
        const float sx = rightX * sign;
        const float sy = rightY * sign;
        const float zWall = isHigh ? (botPos[2] + 1.40f) : (botPos[2] + 0.72f);
        const float zEye  = isHigh ? (botPos[2] + 1.45f) : (botPos[2] + 0.98f);

        // 1. No perpendicular wall blocking shoulder to that side
        const float s1[3]{ botPos[0] + outNx * 0.12f, botPos[1] + outNy * 0.12f, zWall };
        const float e1[3]{ s1[0] + sx * 0.90f, s1[1] + sy * 0.90f, zWall };
        bool clear1 = false;
        if (!SehCheckLosDx11(exeBase, s1, e1, botGao, 0, &clear1, &hits, &handle, &rayExc) || !clear1) {
            return false;
        }

        // 2. Cover wall must actually terminate before 0.85m to that side (rejects mid-wall corner peeks)
        const float s2[3]{ botPos[0] + sx * 0.85f + outNx * 0.12f, botPos[1] + sy * 0.85f + outNy * 0.12f, zWall };
        const float e2[3]{ botPos[0] + sx * 0.85f - outNx * 0.95f, botPos[1] + sy * 0.85f - outNy * 0.95f, zWall };
        bool clear2 = false;
        if (!SehCheckLosDx11(exeBase, s2, e2, botGao, 0, &clear2, &hits, &handle, &rayExc) || !clear2) {
            return false;
        }

        // 3. Forward firing lane must be unobstructed from peeked-out eye
        const float s3[3]{ botPos[0] + sx * 0.85f + outNx * 0.08f, botPos[1] + sy * 0.85f + outNy * 0.08f, zEye };
        const float e3[3]{ s3[0] - outNx * 2.20f, s3[1] - outNy * 2.20f, zEye };
        bool clear3 = false;
        if (!SehCheckLosDx11(exeBase, s3, e3, botGao, 0, &clear3, &hits, &handle, &rayExc) || !clear3) {
            return false;
        }
        return true;
    };

    opts.canCornerRight = checkCorner(1.0f);
    opts.canCornerLeft  = checkCorner(-1.0f);
    return opts;
}

bool SelectBestTacticalCover(size_t slotIdx,
                             uintptr_t aiBase,
                             bool isDx11,
                             uintptr_t exeBase,
                             uintptr_t botGao,
                             uintptr_t targetGao,
                             const float botPos[3],
                             const float targetPos[3],
                             const float targetEyePos[3],
                             uint32_t botTeam,
                             const ActiveObjectiveInfo* myObj,
                             uint32_t excludeCoverId,
                             const BotAiState* allStates,
                             size_t stateCount,
                             bool hasCurCover,
                             const float curOutNormal[2],
                             uint8_t curIsHigh,
                             uint8_t curEdgeFlags,
                             uint32_t& outCoverId,
                             uint8_t& outIsHigh,
                             uint8_t& outEdgeFlags,
                             int8_t& outPreferredSide,
                             bool& outPreferCorner,
                             float outStandPos[3],
                             float outPeekPos[3],
                             float outOutNormal[3],
                             const float* avoidAllyPos3 = nullptr) noexcept {
    if (g_coverDisabledByErr) return false;

    const float toEnemyX = targetPos[0] - botPos[0];
    const float toEnemyY = targetPos[1] - botPos[1];
    const float toEnemyLen = std::sqrt(toEnemyX * toEnemyX + toEnemyY * toEnemyY);
    if (toEnemyLen < 1.0f) return false;

    constexpr uint32_t kMaxCands = 64u;
    uint32_t candIds[kMaxCands]{};
    NativeCoverInfo candInfos[kMaxCands]{};
    uint32_t candCount = 0u;
    uint32_t covExc = 0u;

    SehQueryCoversInCylinder(aiBase, botPos, 0.0f, 22.0f, kMaxCands, candIds, candInfos, &candCount, &covExc);
    if (covExc != 0u) {
        ++g_coverConsecFailures;
        Core::Logger::Log("BOT_AI", "Bot[%zu] COVER_CYL_QUERY exc=0x%08X (fail=%u)",
                          slotIdx + 1, covExc, g_coverConsecFailures);
        Core::Logger::Flush();
        if (g_coverConsecFailures >= 3u) {
            g_coverDisabledByErr = true;
            Core::Logger::Log("BOT_AI", "Native cover query disabled after 3 exceptions.");
            Core::Logger::Flush();
            return false;
        }
    } else {
        g_coverConsecFailures = 0u;
    }

    if (candCount == 0u && covExc == 0u) {
        const float advX = (toEnemyX / toEnemyLen) * 6.5f;
        const float advY = (toEnemyY / toEnemyLen) * 6.5f;
        const float offsets[6][2]{
            {  0.0f,  0.0f },
            {  4.5f,  0.0f },
            { -4.5f,  0.0f },
            {  0.0f,  4.5f },
            {  0.0f, -4.5f },
            {  advX,  advY }
        };
        for (size_t s = 0; s < 6 && candCount < 6u; ++s) {
            const float probePos[3]{ botPos[0] + offsets[s][0], botPos[1] + offsets[s][1], botPos[2] };
            uint32_t covId = 0xFFFFFFFFu;
            NativeCoverInfo info{};
            uint32_t probeExc = 0u;
            if (!SehQueryCoverAtPos(aiBase, probePos, 12.5f, &covId, &info, &probeExc)) {
                if (probeExc != 0u) {
                    ++g_coverConsecFailures;
                    Core::Logger::Log("BOT_AI", "Bot[%zu] COVER_QUERY exc=0x%08X (fail=%u)",
                                      slotIdx + 1, probeExc, g_coverConsecFailures);
                    Core::Logger::Flush();
                    if (g_coverConsecFailures >= 3u) {
                        g_coverDisabledByErr = true;
                        Core::Logger::Log("BOT_AI", "Native cover query disabled after 3 exceptions.");
                        Core::Logger::Flush();
                        return false;
                    }
                }
                continue;
            }
            g_coverConsecFailures = 0u;
            candIds[candCount] = covId;
            candInfos[candCount] = info;
            ++candCount;
        }
    }

    uint32_t seenIds[kMaxCands]{};
    for (uint32_t k = 0; k < kMaxCands; ++k) seenIds[k] = 0xFFFFFFFFu;
    size_t seenCount = 0;

    bool foundBest = false;
    float bestScore = -1e9f;

    for (uint32_t c = 0; c < candCount; ++c) {
        const uint32_t covId = candIds[c];
        const NativeCoverInfo& info = candInfos[c];

        bool dup = false;
        for (size_t k = 0; k < seenCount; ++k) {
            if (seenIds[k] == covId) { dup = true; break; }
        }
        if (dup || covId == excludeCoverId) continue;
        seenIds[seenCount++] = covId;

        if (allStates && stateCount > 0) {
            bool reserved = false;
            for (size_t k = 0; k < stateCount; ++k) {
                if (k == slotIdx || allStates[k].boundEntity == 0u || !allStates[k].hasCover) continue;
                if (allStates[k].coverId == covId) {
                    reserved = true;
                    break;
                }
                const float rdx = info.pos[0] - allStates[k].coverStandPos[0];
                const float rdy = info.pos[1] - allStates[k].coverStandPos[1];
                if ((rdx * rdx + rdy * rdy) < (1.6f * 1.6f)) {
                    reserved = true;
                    break;
                }
            }
            if (reserved) continue;
        }

        if (avoidAllyPos3 != nullptr && std::fabs(info.pos[2] - avoidAllyPos3[2]) < 1.6f) {
            const float adx = info.pos[0] - avoidAllyPos3[0];
            const float ady = info.pos[1] - avoidAllyPos3[1];
            if ((adx * adx + ady * ady) < (2.4f * 2.4f)) {
                continue;
            }
        }

        if (IsPosInEnemyBaseZone(botTeam, info.pos, myObj)) {
            continue;
        }

        if (std::fabs(info.pos[2] - botPos[2]) > 2.4f) {
            continue;
        }
        const float bdx = info.pos[0] - botPos[0];
        const float bdy = info.pos[1] - botPos[1];
        const float distToBot = std::sqrt(bdx * bdx + bdy * bdy);
        if (distToBot > 20.0f) {
            continue;
        }
        if (excludeCoverId != 0xFFFFFFFFu && distToBot < 2.5f) {
            continue;
        }

        // Open-hemisphere & corner-edge exit check when transferring out of current cover
        if (hasCurCover && curOutNormal != nullptr && distToBot > 1e-4f) {
            const float toX = bdx / distToBot;
            const float toY = bdy / distToBot;
            const float dotOut = toX * curOutNormal[0] + toY * curOutNormal[1];
            if (curIsHigh != 0u) {
                if ((curEdgeFlags & 0x03u) == 0u) {
                    if (dotOut < 0.35f) continue;
                } else if (dotOut < -0.15f) {
                    continue;
                }
            } else if (dotOut < 0.15f) {
                continue;
            }
            if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                const float eStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                const float eEnd[3]{ eStart[0] + toX * 1.80f, eStart[1] + toY * 1.80f, eStart[2] };
                bool exitClear = true;
                uint32_t eHits = 0, eHandle = 0, eExc = 0;
                if (SehCheckLosDx11(exeBase, eStart, eEnd, botGao, 0, &exitClear, &eHits, &eHandle, &eExc) && !exitClear) {
                    continue;
                }
            }
        }

        const float edx = targetPos[0] - info.pos[0];
        const float edy = targetPos[1] - info.pos[1];
        const float distToEnemy = std::sqrt(edx * edx + edy * edy);
        if (distToEnemy < 4.2f) {
            continue;
        }

        const float dirLen = std::sqrt(info.dir[0] * info.dir[0] + info.dir[1] * info.dir[1]);
        if (dirLen < 0.10f) {
            continue;
        }
        float outNx = info.dir[0] / dirLen;
        float outNy = info.dir[1] / dirLen;

        // Exact snap position from cCoverNode (zero outward offset)
        const float standPos[3]{ info.pos[0], info.pos[1], info.pos[2] };
        const bool bakedLow = ((info.valid0 & 0x04u) != 0u);
        uint8_t physIsHigh = bakedLow ? 0u : 1u;

        uint32_t hits = 0, handle = 0, rayExc = 0;
        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
            const float zWaist = standPos[2] + 0.65f;
            const float wallStartA[3]{ standPos[0] + outNx * 0.15f, standPos[1] + outNy * 0.15f, zWaist };
            const float wallEndA[3]{ standPos[0] - outNx * 0.78f, standPos[1] - outNy * 0.78f, zWaist };
            bool wallClearA = true;
            SehCheckLosDx11(exeBase, wallStartA, wallEndA, botGao, 0, &wallClearA, &hits, &handle, &rayExc);
            if (wallClearA) {
                const float wallStartB[3]{ standPos[0] - outNx * 0.15f, standPos[1] - outNy * 0.15f, zWaist };
                const float wallEndB[3]{ standPos[0] + outNx * 0.78f, standPos[1] + outNy * 0.78f, zWaist };
                bool wallClearB = true;
                SehCheckLosDx11(exeBase, wallStartB, wallEndB, botGao, 0, &wallClearB, &hits, &handle, &rayExc);
                if (wallClearB) {
                    continue;
                }
                outNx = -outNx;
                outNy = -outNy;
            }

            if (!bakedLow) {
                const float chestStart[3]{ standPos[0] + outNx * 0.15f, standPos[1] + outNy * 0.15f, standPos[2] + 1.45f };
                const float chestEnd[3]{ standPos[0] - outNx * 0.68f, standPos[1] - outNy * 0.68f, standPos[2] + 1.45f };
                const float headStart[3]{ standPos[0] + outNx * 0.15f, standPos[1] + outNy * 0.15f, standPos[2] + 1.72f };
                const float headEnd[3]{ standPos[0] - outNx * 0.68f, standPos[1] - outNy * 0.68f, standPos[2] + 1.72f };
                bool chestClear = true, headClear = true;
                const bool chestOk = SehCheckLosDx11(exeBase, chestStart, chestEnd, botGao, 0, &chestClear, &hits, &handle, &rayExc);
                const bool headOk  = SehCheckLosDx11(exeBase, headStart, headEnd, botGao, 0, &headClear, &hits, &handle, &rayExc);
                if (chestOk && headOk) {
                    physIsHigh = (!chestClear && !headClear) ? 1u : 0u;
                }
            }
        }

        const float threatNx = -outNx;
        const float threatNy = -outNy;
        const float enemyUnitX = edx / distToEnemy;
        const float enemyUnitY = edy / distToEnemy;
        const float dotThreat = threatNx * enemyUnitX + threatNy * enemyUnitY;
        if (dotThreat < 0.40f) {
            continue; // wall normal does not shelter bot from enemy direction
        }

        const float rightX = -outNy;
        const float rightY =  outNx;
        const float rightDot = enemyUnitX * rightX + enemyUnitY * rightY;
        int8_t prefSide = (rightDot >= 0.0f) ? 1 : -1;
        bool preferCorner = false;
        float peekPos[3]{ standPos[0], standPos[1], standPos[2] };
        bool peekClear = false;

        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
            // 1. Tucked shelter check: wall must physically block tucked eye from enemy
            const float shelterEye[3]{
                standPos[0] + outNx * 0.08f,
                standPos[1] + outNy * 0.08f,
                standPos[2] + ((physIsHigh != 0u) ? 1.35f : 0.78f)
            };
            bool shelterClear = true;
            if (SehCheckLosDx11(exeBase, shelterEye, targetEyePos, botGao, targetGao, &shelterClear, &hits, &handle, &rayExc) &&
                shelterClear) {
                continue;
            }

            // 2. Physical 3-ray peek-option validation + firing LOS to enemy
            const float outN2[2]{ outNx, outNy };
            const CoverPeekOptions peekOpts =
                EvaluateCoverPeekOptions(isDx11, exeBase, botGao, standPos, outN2, physIsHigh != 0u);

            auto tryCornerSide = [&](int8_t side, float outPos[3]) -> bool {
                const bool open = (side > 0) ? peekOpts.canCornerRight : peekOpts.canCornerLeft;
                if (!open) return false;
                const float sf = static_cast<float>(side);
                const float cX = standPos[0] + rightX * sf * 0.85f + outNx * 0.08f;
                const float cY = standPos[1] + rightY * sf * 0.85f + outNy * 0.08f;
                const float cZ = standPos[2] + ((physIsHigh != 0u) ? 1.45f : 0.98f);
                const float cEye[3]{ cX, cY, cZ };
                bool lineClear = false;
                if (SehCheckLosDx11(exeBase, cEye, targetEyePos, botGao, targetGao, &lineClear, &hits, &handle, &rayExc) &&
                    lineClear) {
                    outPos[0] = standPos[0] + rightX * sf * 0.85f;
                    outPos[1] = standPos[1] + rightY * sf * 0.85f;
                    outPos[2] = standPos[2];
                    return true;
                }
                return false;
            };

            if (physIsHigh == 0u) {
                if (peekOpts.canOverTop) {
                    const float topEye[3]{ standPos[0] + outNx * 0.08f, standPos[1] + outNy * 0.08f, standPos[2] + 1.48f };
                    bool topClear = false;
                    if (SehCheckLosDx11(exeBase, topEye, targetEyePos, botGao, targetGao, &topClear, &hits, &handle, &rayExc) &&
                        topClear) {
                        peekClear = true;
                        preferCorner = false;
                        peekPos[0] = standPos[0];
                        peekPos[1] = standPos[1];
                        peekPos[2] = standPos[2];
                    }
                }
                if (!peekClear) {
                    const int8_t firstSide  = prefSide;
                    const int8_t secondSide = static_cast<int8_t>(-firstSide);
                    if (tryCornerSide(firstSide, peekPos)) {
                        peekClear = true;
                        preferCorner = true;
                        prefSide = firstSide;
                    } else if (tryCornerSide(secondSide, peekPos)) {
                        peekClear = true;
                        preferCorner = true;
                        prefSide = secondSide;
                    }
                }
            } else {
                const int8_t firstSide  = prefSide;
                const int8_t secondSide = static_cast<int8_t>(-firstSide);
                if (tryCornerSide(firstSide, peekPos)) {
                    peekClear = true;
                    preferCorner = true;
                    prefSide = firstSide;
                } else if (tryCornerSide(secondSide, peekPos)) {
                    peekClear = true;
                    preferCorner = true;
                    prefSide = secondSide;
                }
            }

            if (!peekClear) {
                continue; // reject dead-end walls the bot cannot peek over or around to engage
            }
        } else {
            peekClear = true;
            preferCorner = (physIsHigh != 0u);
        }

        float score = -1.8f * distToBot + 25.0f * dotThreat;
        if (distToEnemy >= 8.0f && distToEnemy <= 26.0f) score += 15.0f;
        if (physIsHigh == 0u) score += 8.0f;
        if (excludeCoverId != 0xFFFFFFFFu && distToBot >= 5.0f && distToBot <= 16.0f) score += 14.0f;

        if (!foundBest || score > bestScore) {
            foundBest = true;
            bestScore = score;
            outCoverId = covId;
            outIsHigh = physIsHigh;
            outEdgeFlags = info.edgeFlags;
            outPreferredSide = prefSide;
            outPreferCorner = preferCorner;
            outStandPos[0] = standPos[0];
            outStandPos[1] = standPos[1];
            outStandPos[2] = standPos[2];
            outPeekPos[0] = peekPos[0];
            outPeekPos[1] = peekPos[1];
            outPeekPos[2] = peekPos[2];
            outOutNormal[0] = outNx;
            outOutNormal[1] = outNy;
            outOutNormal[2] = 0.0f;
        }
    }

    return foundBest;
}

bool SelectVerifiedWallCoverForTest(size_t slotIdx,
                                    uintptr_t aiBase,
                                    bool isDx11,
                                    uintptr_t exeBase,
                                    uintptr_t botGao,
                                    const float botPos[3],
                                    uint32_t excludeCoverId,
                                    uint32_t& prngState,
                                    uint32_t& outCoverId,
                                    uint8_t& outIsHigh,
                                    float outStandPos[3],
                                    float outNormal3[3],
                                    uint8_t& outSlideSides,
                                    uint8_t& outEdgeFlags,
                                    uint32_t* outRawCands = nullptr,
                                    uint32_t* outDzRej = nullptr,
                                    uint32_t* outRayRej = nullptr,
                                    bool preferLongRange = false,
                                    const BotAiState* allStates = nullptr,
                                    size_t stateCount = 0,
                                    bool hasCurCover = false,
                                    const float curOutNormal[2] = nullptr,
                                    uint8_t curIsHigh = 0,
                                    uint8_t curEdgeFlags = 0) noexcept {
    outSlideSides = 0u;
    outEdgeFlags = 0u;
    if (outRawCands) *outRawCands = 0u;
    if (outDzRej) *outDzRej = 0u;
    if (outRayRej) *outRayRej = 0u;
    if (g_coverDisabledByErr) return false;

    constexpr uint32_t kMaxCands = 64u;
    uint32_t candIds[kMaxCands]{};
    NativeCoverInfo candInfos[kMaxCands]{};
    uint32_t candCount = 0u;
    uint32_t covExc = 0u;

    SehQueryCoversInCylinder(aiBase, botPos, 0.0f, 22.0f, kMaxCands, candIds, candInfos, &candCount, &covExc);
    if (covExc != 0u) {
        ++g_coverConsecFailures;
        Core::Logger::Log("COVER_TEST", "Bot[%zu] COVER_CYL_QUERY exc=0x%08X (fail=%u)",
                          slotIdx + 1, covExc, g_coverConsecFailures);
        Core::Logger::Flush();
        if (g_coverConsecFailures >= 3u) {
            g_coverDisabledByErr = true;
            return false;
        }
    } else {
        g_coverConsecFailures = 0u;
    }

    if (candCount == 0u && covExc == 0u) {
        const float randAng = NextRand01(prngState) * 6.2831853f;
        const float offsets[8][2]{
            {  0.0f,   0.0f },
            {  4.5f,   0.0f },
            { -4.5f,   0.0f },
            {  0.0f,   4.5f },
            {  0.0f,  -4.5f },
            {  4.2f,   4.2f },
            { -4.2f,  -4.2f },
            { std::cos(randAng) * 8.5f, std::sin(randAng) * 8.5f }
        };
        for (size_t s = 0; s < 8 && candCount < 8u; ++s) {
            const float probePos[3]{ botPos[0] + offsets[s][0], botPos[1] + offsets[s][1], botPos[2] };
            uint32_t covId = 0xFFFFFFFFu;
            NativeCoverInfo info{};
            uint32_t probeExc = 0u;
            if (!SehQueryCoverAtPos(aiBase, probePos, 14.0f, &covId, &info, &probeExc)) {
                if (probeExc != 0u) {
                    ++g_coverConsecFailures;
                    Core::Logger::Log("COVER_TEST", "Bot[%zu] COVER_QUERY exc=0x%08X (fail=%u)",
                                      slotIdx + 1, probeExc, g_coverConsecFailures);
                    Core::Logger::Flush();
                    if (g_coverConsecFailures >= 3u) {
                        g_coverDisabledByErr = true;
                        return false;
                    }
                }
                continue;
            }
            g_coverConsecFailures = 0u;
            candIds[candCount] = covId;
            candInfos[candCount] = info;
            ++candCount;
        }
    }

    if (outRawCands) *outRawCands = candCount;

    uint32_t seenIds[kMaxCands]{};
    for (uint32_t k = 0; k < kMaxCands; ++k) seenIds[k] = 0xFFFFFFFFu;
    size_t seenCount = 0;

    bool foundBest = false;
    float bestScore = -1e9f;

    for (uint32_t c = 0; c < candCount; ++c) {
        const uint32_t covId = candIds[c];
        const NativeCoverInfo& info = candInfos[c];

        bool dup = false;
        for (size_t k = 0; k < seenCount; ++k) {
            if (seenIds[k] == covId) { dup = true; break; }
        }
        if (dup || covId == excludeCoverId) continue;
        seenIds[seenCount++] = covId;

        if (allStates && stateCount > 0) {
            bool reserved = false;
            for (size_t k = 0; k < stateCount; ++k) {
                if (k == slotIdx || allStates[k].boundEntity == 0u || !allStates[k].hasCover) continue;
                if (allStates[k].coverId == covId) {
                    reserved = true;
                    break;
                }
                const float rdx = info.pos[0] - allStates[k].coverStandPos[0];
                const float rdy = info.pos[1] - allStates[k].coverStandPos[1];
                if ((rdx * rdx + rdy * rdy) < (1.6f * 1.6f)) {
                    reserved = true;
                    break;
                }
            }
            if (reserved) continue;
        }

        if (std::fabs(info.pos[2] - botPos[2]) > 2.2f) {
            if (outDzRej) ++(*outDzRej);
            continue;
        }
        const float bdx = info.pos[0] - botPos[0];
        const float bdy = info.pos[1] - botPos[1];
        const float distToBot = std::sqrt(bdx * bdx + bdy * bdy);
        if (distToBot < 0.25f || distToBot > 22.0f) {
            continue;
        }

        const float dirLen = std::sqrt(info.dir[0] * info.dir[0] + info.dir[1] * info.dir[1]);
        if (dirLen < 0.10f) {
            continue;
        }

        // Open-hemisphere & corner-edge exit check when transferring out of current cover
        if (hasCurCover && curOutNormal != nullptr && distToBot > 1e-4f) {
            const float toX = bdx / distToBot;
            const float toY = bdy / distToBot;
            const float dotOut = toX * curOutNormal[0] + toY * curOutNormal[1];
            if (curIsHigh != 0u) {
                if ((curEdgeFlags & 0x03u) == 0u) {
                    if (dotOut < 0.35f) continue;
                } else if (dotOut < -0.15f) {
                    continue;
                }
            } else if (dotOut < 0.15f) {
                continue;
            }
            if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                const float eStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                const float eEnd[3]{ eStart[0] + toX * 1.80f, eStart[1] + toY * 1.80f, eStart[2] };
                bool exitClear = true;
                uint32_t eHits = 0, eHandle = 0, eExc = 0;
                if (SehCheckLosDx11(exeBase, eStart, eEnd, botGao, 0, &exitClear, &eHits, &eHandle, &eExc) && !exitClear) {
                    continue;
                }
            }
        }

        float outNx = info.dir[0] / dirLen;
        float outNy = info.dir[1] / dirLen;
        const float standPos[3]{ info.pos[0], info.pos[1], info.pos[2] };
        const bool bakedLow = ((info.valid0 & 0x04u) != 0u);
        uint8_t physIsHigh = bakedLow ? 0u : 1u;
        uint8_t slideSides = 0u;

        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
            uint32_t hits = 0, handle = 0, rayExc = 0;
            const float zWaist = info.pos[2] + 0.65f;

            const float wallStartA[3]{ info.pos[0] + outNx * 0.15f, info.pos[1] + outNy * 0.15f, zWaist };
            const float wallEndA[3]{ info.pos[0] - outNx * 0.78f, info.pos[1] - outNy * 0.78f, zWaist };
            bool wallClearA = true;
            SehCheckLosDx11(exeBase, wallStartA, wallEndA, botGao, 0, &wallClearA, &hits, &handle, &rayExc);
            if (wallClearA) {
                const float wallStartB[3]{ info.pos[0] - outNx * 0.15f, info.pos[1] - outNy * 0.15f, zWaist };
                const float wallEndB[3]{ info.pos[0] + outNx * 0.78f, info.pos[1] + outNy * 0.78f, zWaist };
                bool wallClearB = true;
                SehCheckLosDx11(exeBase, wallStartB, wallEndB, botGao, 0, &wallClearB, &hits, &handle, &rayExc);
                if (wallClearB) {
                    if (outRayRej) ++(*outRayRej);
                    continue; // Neither side hits a waist-high solid surface within 0.78m
                }
                outNx = -outNx;
                outNy = -outNy;
            }

            // Never promote a baked-low cover to High; for baked-high, also require BOTH chest & head probes to hit solid within -0.68m
            if (!bakedLow) {
                const float chestStart[3]{ info.pos[0] + outNx * 0.15f, info.pos[1] + outNy * 0.15f, info.pos[2] + 1.45f };
                const float chestEnd[3]{ info.pos[0] - outNx * 0.68f, info.pos[1] - outNy * 0.68f, info.pos[2] + 1.45f };
                const float headStart[3]{ info.pos[0] + outNx * 0.15f, info.pos[1] + outNy * 0.15f, info.pos[2] + 1.72f };
                const float headEnd[3]{ info.pos[0] - outNx * 0.68f, info.pos[1] - outNy * 0.68f, info.pos[2] + 1.72f };
                bool chestClear = true, headClear = true;
                const bool chestOk = SehCheckLosDx11(exeBase, chestStart, chestEnd, botGao, 0, &chestClear, &hits, &handle, &rayExc);
                const bool headOk  = SehCheckLosDx11(exeBase, headStart, headEnd, botGao, 0, &headClear, &hits, &handle, &rayExc);
                if (chestOk && headOk) {
                    physIsHigh = (!chestClear && !headClear) ? 1u : 0u;
                }
            }

            // Check wall continuity along wall tangent (+tan / -tan) at +-0.90m within 0.78m depth
            const float tanX = -outNy;
            const float tanY =  outNx;
            const float sPosA[3]{ info.pos[0] + tanX * 0.90f + outNx * 0.15f, info.pos[1] + tanY * 0.90f + outNy * 0.15f, zWaist };
            const float ePosA[3]{ info.pos[0] + tanX * 0.90f - outNx * 0.78f, info.pos[1] + tanY * 0.90f - outNy * 0.78f, zWaist };
            const float sPosB[3]{ info.pos[0] - tanX * 0.90f + outNx * 0.15f, info.pos[1] - tanY * 0.90f + outNy * 0.15f, zWaist };
            const float ePosB[3]{ info.pos[0] - tanX * 0.90f - outNx * 0.78f, info.pos[1] - tanY * 0.90f - outNy * 0.78f, zWaist };
            bool clearSideA = true, clearSideB = true;
            if (SehCheckLosDx11(exeBase, sPosA, ePosA, botGao, 0, &clearSideA, &hits, &handle, &rayExc) && !clearSideA) {
                ++slideSides;
            }
            if (SehCheckLosDx11(exeBase, sPosB, ePosB, botGao, 0, &clearSideB, &hits, &handle, &rayExc) && !clearSideB) {
                ++slideSides;
            }
        } else {
            slideSides = 1u;
        }

        float score = static_cast<float>(slideSides) * 20.0f + NextRand01(prngState) * 4.0f;
        if (preferLongRange) {
            if (distToBot >= 6.0f && distToBot <= 18.0f) {
                score += 45.0f;
            } else if (distToBot < 4.0f) {
                score -= 30.0f;
            }
            score -= 0.4f * distToBot;
        } else {
            score -= 1.2f * distToBot;
            if (distToBot >= 2.0f && distToBot <= 14.0f) score += 15.0f;
        }

        if (!foundBest || score > bestScore) {
            foundBest = true;
            bestScore = score;
            outCoverId = covId;
            outIsHigh = physIsHigh;
            outStandPos[0] = standPos[0];
            outStandPos[1] = standPos[1];
            outStandPos[2] = standPos[2];
            outNormal3[0] = outNx;
            outNormal3[1] = outNy;
            outNormal3[2] = 0.0f;
            outSlideSides = slideSides;
            outEdgeFlags  = info.edgeFlags;
        }
    }

    return foundBest;
}

void LogMoveDiag(const char* tag,
                 size_t slotIdx,
                 const BotAiState& st,
                 uintptr_t ent,
                 uintptr_t aiBase,
                 const float initPos[3],
                 const float botPos[3],
                 bool locoOk) noexcept {
    float speed520 = 0.0f, yaw534 = 0.0f, dt74 = 0.0f;
    float aim450[4]{};
    uint8_t flags2C = 0;
    uint32_t actActive = 0;
    uintptr_t loco = 0;
    uintptr_t actVec = 0;
    float curDir[3]{};

    Core::SafeRead(ent + Game::PlayerOff::kMoveSpeed01, speed520);
    Core::SafeRead(ent + Game::PlayerOff::kMoveYawRad, yaw534);
    Core::SafeRead(ent + Game::PlayerOff::kDeltaTime, dt74);
    Core::SafeRead(ent + Game::EntityOff::kFlags, flags2C);
    Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0x0, aim450[0]);
    Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0x4, aim450[1]);
    Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0x8, aim450[2]);
    Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0xC, aim450[3]);
    Core::SafeRead(ent + Game::PlayerOff::kActiveActionCount, actActive);
    Core::SafeRead(ent + Game::PlayerOff::kActiveActionVecData, actVec);
    Core::SafeRead(ent + Game::PlayerOff::kLocomotionCtrlPtr, loco);
    SehReadEntityDir(ent, aiBase, curDir);

    uint32_t loco228 = 0;
    uint8_t loco1FC = 0, loco46D = 0, loco4DB = 0, loco4DD = 0, loco540 = 0;
    float loco3C4 = 0.0f, loco3C8 = 0.0f, loco3CC = 0.0f, loco3D0 = 0.0f;
    if (loco) {
        Core::SafeRead(loco + Game::LocoOff::kChannel23Active, loco1FC);
        Core::SafeRead(loco + Game::LocoOff::kFlags228, loco228);
        Core::SafeRead(loco + 0x3C4, loco3C4);
        Core::SafeRead(loco + 0x3C8, loco3C8);
        Core::SafeRead(loco + 0x3CC, loco3CC);
        Core::SafeRead(loco + 0x3D0, loco3D0);
        Core::SafeRead(loco + Game::LocoOff::kMoveMode, loco46D);
        Core::SafeRead(loco + Game::LocoOff::kPostureReadyA, loco4DB);
        Core::SafeRead(loco + Game::LocoOff::kPostureReadyC, loco4DD);
        Core::SafeRead(loco + Game::LocoOff::kAnimDirty, loco540);
    }

    uint32_t cc384 = 0, post2258 = 0, post225C = 0, post2260 = 0, post226C = 0;
    uint8_t ccSlot = 0, gate229E = 0, lock23DB = 0;
    uint8_t out46E4 = 0, det1C5 = 0, out33D9 = 0, intelValid = 0;
    uint16_t intelH = 0;
    uint32_t intelF = 0;
    float rm41C[3]{};
    Core::SafeRead(ent + Game::PlayerOff::kCharCtrlFlags, cc384);
    Core::SafeRead(ent + Game::PlayerOff::kCharCtrlSlot, ccSlot);
    Core::SafeRead(ent + Game::PlayerOff::kRemotePhysicsGateByte, gate229E);
    Core::SafeRead(ent + Game::PlayerOff::kMoveLockApplied, lock23DB);
    Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask, post2258);
    Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask2, post225C);
    Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask3, post2260);
    Core::SafeRead(ent + Game::PlayerOff::kPostureAppliedMask, post226C);
    Core::SafeRead(ent + Game::PlayerOff::kSensorOutlineActive, out46E4);
    Core::SafeRead(ent + Game::PlayerOff::kDetectedFlag, det1C5);
    Core::SafeRead(ent + Game::PlayerOff::kOutlineActiveFlag, out33D9);
    Core::SafeRead(ent + Game::PlayerOff::kIntelElementValid, intelValid);
    Core::SafeRead(ent + Game::PlayerOff::kIntelElement, intelH);
    Core::SafeRead(ent + Game::PlayerOff::kIntelElement + 0x04, intelF);
    Core::SafeRead(ent + Game::PlayerOff::kRootMotionWeight + 0x0, rm41C[0]);
    Core::SafeRead(ent + Game::PlayerOff::kRootMotionWeight + 0x4, rm41C[1]);
    Core::SafeRead(ent + Game::PlayerOff::kRootMotionWeight + 0x8, rm41C[2]);

    uintptr_t actVtRva[4]{};
    uint32_t actState[4]{};
    uint8_t actPrio[4]{};
    const uint32_t showAct = std::min<uint32_t>(actActive, 4u);
    if (actVec) {
        for (uint32_t a = 0; a < showAct; ++a) {
            uintptr_t actPtr = 0;
            if (!Core::SafeRead(actVec + a * sizeof(uintptr_t), actPtr) || !actPtr) continue;
            uintptr_t actVt = 0;
            Core::SafeRead(actPtr, actVt);
            actVtRva[a] = (actVt > aiBase) ? (actVt - aiBase) : actVt;
            Core::SafeRead(actPtr + 0x0C, actState[a]);
            Core::SafeRead(actPtr + 0x11, actPrio[a]);
        }
    }

    uint32_t gao40 = 0, gao4C = 0;
    uintptr_t pGao = 0;
    if (Core::SafeRead(ent + Game::EntityOff::kGao, pGao) && pGao) {
        Core::SafeRead(pGao + 0x40, gao40);
        Core::SafeRead(pGao + 0x4C, gao4C);
    }
    uint8_t aimMode = 0, animFlag66 = 0, animFlag65 = 0;
    int32_t animCh0 = -1, animCh8 = -1;
    Core::SafeRead(ent + Game::PlayerOff::kAimMode, aimMode);
    SehQueryAnimDiag(aiBase, pGao, &animFlag66, &animFlag65, &animCh0, &animCh8);

    const float mdx = botPos[0] - initPos[0];
    const float mdy = botPos[1] - initPos[1];
    const float mdz = botPos[2] - initPos[2];
    const float moved = std::sqrt(mdx * mdx + mdy * mdy + mdz * mdz);

    Core::Logger::Log(
        "BOT_AI",
        "Bot[%zu] %s moved=%.2fm locoOk=%u speed520=%.2f yaw534=%.2f dt74=%.4f flags2C=0x%02X aimMode=%u "
        "cc(384=0x%04X slot=%u 229E=0x%02X 23DB=0x%02X) post(2258=0x%X 225C=0x%X 2260=0x%X 226C=0x%X) "
        "rm41C=(%.1f,%.1f,%.1f) intel(v=%u h=0x%04X f=0x%08X 46E4=%u 1C5=%u 33D9=%u) tac=%u cov=0x%X high=%u navWps=%u/%u "
        "anim(f66=%u f65=%u ch0=%d ch8=%d) "
        "aim450=(%.2f,%.2f,%.2f,%.2f) dir=(%.2f,%.2f,%.2f) pos=(%.2f,%.2f,%.2f) "
        "loco(0x%08X 1FC=%u 46D=%u 228=0x%X 4DB=%u 4DD=%u 540=%u 3C4=%.2f 3C8=%.2f 3CC=%.2f 3D0=%.2f) gao(40=0x%08X 4C=0x%08X) act=%u",
        slotIdx + 1, tag, moved, locoOk ? 1u : 0u, speed520, yaw534, dt74,
        static_cast<uint32_t>(flags2C), static_cast<uint32_t>(aimMode),
        cc384, static_cast<uint32_t>(ccSlot), static_cast<uint32_t>(gate229E), static_cast<uint32_t>(lock23DB),
        post2258, post225C, post2260, post226C,
        rm41C[0], rm41C[1], rm41C[2],
        static_cast<uint32_t>(intelValid), static_cast<uint32_t>(intelH), intelF,
        static_cast<uint32_t>(out46E4), static_cast<uint32_t>(det1C5), static_cast<uint32_t>(out33D9),
        static_cast<uint32_t>(st.tacState), st.coverId, static_cast<uint32_t>(st.coverIsHigh),
        st.navWaypointIdx, st.navWaypointCount,
        static_cast<uint32_t>(animFlag66), static_cast<uint32_t>(animFlag65), animCh0, animCh8,
        aim450[0], aim450[1], aim450[2], aim450[3],
        curDir[0], curDir[1], curDir[2],
        botPos[0], botPos[1], botPos[2],
        static_cast<uint32_t>(loco), static_cast<uint32_t>(loco1FC), static_cast<uint32_t>(loco46D), loco228,
        static_cast<uint32_t>(loco4DB), static_cast<uint32_t>(loco4DD), static_cast<uint32_t>(loco540),
        loco3C4, loco3C8, loco3CC, loco3D0, gao40, gao4C, actActive);
    if (showAct > 0) {
        Core::Logger::Log(
            "BOT_AI",
            "Bot[%zu] %s_ACT [0](vt=+0x%06X st=%u p=%u) [1](vt=+0x%06X st=%u p=%u) [2](vt=+0x%06X st=%u p=%u) [3](vt=+0x%06X st=%u p=%u)",
            slotIdx + 1, tag,
            static_cast<uint32_t>(actVtRva[0]), actState[0], static_cast<uint32_t>(actPrio[0]),
            static_cast<uint32_t>(actVtRva[1]), actState[1], static_cast<uint32_t>(actPrio[1]),
            static_cast<uint32_t>(actVtRva[2]), actState[2], static_cast<uint32_t>(actPrio[2]),
            static_cast<uint32_t>(actVtRva[3]), actState[3], static_cast<uint32_t>(actPrio[3]));
    }
    Core::Logger::Flush();
}

} // namespace

void SetEnabled(bool enabled) noexcept {
    g_enabled.store(enabled, std::memory_order_release);
}

bool IsEnabled() noexcept {
    return g_enabled.load(std::memory_order_acquire);
}

void SetCoverTestMode(bool enabled) noexcept {
    g_coverTestMode.store(enabled, std::memory_order_release);
}

bool IsCoverTestMode() noexcept {
    return g_coverTestMode.load(std::memory_order_acquire);
}

void SetCoverRecEnabled(bool enabled) noexcept {
    g_coverRecEnabled.store(enabled, std::memory_order_release);
}

bool IsCoverRecEnabled() noexcept {
    return g_coverRecEnabled.load(std::memory_order_acquire);
}

void RequestCoverRecMark() noexcept {
    g_coverRecMarkReq.fetch_add(1u, std::memory_order_acq_rel);
}

void ResetCoverRecorder() noexcept {
    g_coverRecResetReq.store(true, std::memory_order_release);
}

namespace {

struct RecActionEntry {
    uint32_t vtRva;
    int32_t  entOff;
    uint32_t d08;
    uint32_t state0C;
};

struct LocalCoverRecSnap {
    uintptr_t       ent;
    uintptr_t       pGao;
    float           pos[3];
    float           norm69C[3];
    float           speed520;
    float           yaw534;
    float           yaw440;
    uint8_t         en444;
    uint8_t         mode392;
    uint8_t         b2280;
    uint8_t         b2281;
    uint8_t         b2299;
    uint8_t         b229C;
    uint8_t         aim2328;
    uint8_t         locoMode;
    uint16_t        f67C;
    uint16_t        f68C;
    uint32_t        des1;
    uint32_t        des2;
    uint32_t        des3;
    uint32_t        app1;
    uint32_t        app2;
    uint32_t        app3;
    uint32_t        u3298;
    uint32_t        anim54C;
    uint32_t        anim554;
    int32_t         deref3298;
    int32_t         ch0;
    int32_t         ch8;
    uint32_t        actCount;
    RecActionEntry  acts[8];
    bool            hasCov;
    uint32_t        covId;
    NativeCoverInfo covInfo;
    float           covDistXY;
    float           covDz;
};

bool SehCaptureLocalCoverSnap(uintptr_t aiBase, uintptr_t ent, LocalCoverRecSnap* out) noexcept {
    if (!out) return false;
    std::memset(out, 0, sizeof(*out));
    out->deref3298 = -1;
    out->ch0 = -1;
    out->ch8 = -1;
    out->covId = 0xFFFFFFFFu;
    if (!ValidatePlayerEntity(ent, aiBase) || !IsEntityAlive(ent)) {
        return false;
    }

    out->ent = ent;
    if (!SehReadEntityPos(ent, aiBase, out->pos)) {
        return false;
    }

    uint32_t exc = 0;
    bool ok = false;
    __try {
        out->pGao     = *reinterpret_cast<const uintptr_t*>(ent + Game::EntityOff::kGao);
        out->speed520 = *reinterpret_cast<const float*>(ent + Game::PlayerOff::kMoveSpeed01);
        out->yaw534   = *reinterpret_cast<const float*>(ent + Game::PlayerOff::kMoveYawRad);
        out->yaw440   = *reinterpret_cast<const float*>(ent + Game::PlayerOff::kDesiredFacingYaw);
        out->en444    = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kDesiredFacingEnable);
        out->mode392  = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kCoverLocoModeByte);
        out->f67C     = *reinterpret_cast<const uint16_t*>(ent + Game::PlayerOff::kCoverFlagsCurr);
        out->f68C     = *reinterpret_cast<const uint16_t*>(ent + Game::PlayerOff::kCoverFlagsTarget);
        std::memcpy(out->norm69C, reinterpret_cast<const void*>(ent + Game::PlayerOff::kCoverNormalVec), sizeof(out->norm69C));

        out->des1     = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask);
        out->des2     = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask2);
        out->des3     = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kPostureDesiredMask3);
        out->app1     = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kPostureAppliedMask);
        out->app2     = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kPostureAppliedMask2);
        out->app3     = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kPostureAppliedMask3);
        out->b2280    = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kPostureState2280);
        out->b2281    = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kPostureLockByte);
        out->b2299    = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kCoverHeightByte2299);
        out->b229C    = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kCoverSubByte229C);
        out->aim2328  = *reinterpret_cast<const uint8_t*>(ent + Game::PlayerOff::kAimMode);
        out->u3298    = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kCoverFlag3298);

        const uintptr_t loco = *reinterpret_cast<const uintptr_t*>(ent + Game::PlayerOff::kLocomotionCtrlPtr);
        if (loco) {
            out->locoMode = *reinterpret_cast<const uint8_t*>(loco + Game::LocoOff::kMoveMode);
            out->anim54C  = *reinterpret_cast<const uint32_t*>(loco + Game::LocoOff::kAnimId54C);
            out->anim554  = *reinterpret_cast<const uint32_t*>(loco + Game::LocoOff::kAnimId554);
        }

        const uint32_t actCnt = *reinterpret_cast<const uint32_t*>(ent + Game::PlayerOff::kActiveActionCount);
        const uintptr_t actArr = *reinterpret_cast<const uintptr_t*>(ent + Game::PlayerOff::kActiveActionVecData);
        const uint32_t capped = (actArr && actCnt <= 32u) ? ((actCnt < 8u) ? actCnt : 8u) : 0u;
        uint32_t written = 0;
        for (uint32_t k = 0; k < capped; ++k) {
            const uintptr_t actPtr = *reinterpret_cast<const uintptr_t*>(actArr + k * sizeof(uintptr_t));
            if (!actPtr) continue;
            const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(actPtr);
            RecActionEntry& e = out->acts[written++];
            e.vtRva = (vt >= aiBase && vt < aiBase + 0x900000u)
                ? static_cast<uint32_t>(vt - aiBase)
                : static_cast<uint32_t>(vt);
            e.entOff = (actPtr >= ent && actPtr < ent + 0x8000u)
                ? static_cast<int32_t>(actPtr - ent)
                : -1;
            e.d08     = *reinterpret_cast<const uint32_t*>(actPtr + 0x08u);
            e.state0C = *reinterpret_cast<const uint32_t*>(actPtr + 0x0Cu);
        }
        out->actCount = written;
        ok = true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        ok = false;
    }

    if (!ok) {
        return false;
    }

    if (out->u3298 > 0x10000u && out->u3298 < 0x7FFF0000u) {
        uint8_t tmpByte = 0;
        if (Core::SafeRead(static_cast<uintptr_t>(out->u3298), tmpByte)) {
            out->deref3298 = static_cast<int32_t>(tmpByte);
        }
    }
    if (out->pGao != 0u) {
        SehQueryAnimDiag(aiBase, out->pGao, nullptr, nullptr, &out->ch0, &out->ch8);
    }
    return true;
}

LocalCoverRecSnap g_recPrev{};
bool              g_recHasPrev = false;
ULONGLONG         g_recStartMs = 0;
ULONGLONG         g_recLastLogMs = 0;
ULONGLONG         g_recLastCovQueryMs = 0;
ULONGLONG         g_recLastFlushMs = 0;
uint32_t          g_recMarkSeq = 0;
uint32_t          g_recCachedCovId = 0xFFFFFFFFu;
int               g_recCachedRay145 = -1;
int               g_recCachedRay172 = -1;
uint32_t          g_recLastNodeLoggedId = 0xFFFFFFFFu;

void ResetCoverRecState() noexcept {
    g_recHasPrev = false;
    g_recCachedCovId = 0xFFFFFFFFu;
    g_recCachedRay145 = -1;
    g_recCachedRay172 = -1;
    g_recLastNodeLoggedId = 0xFFFFFFFFu;
}

} // namespace

void TickCoverRecorderMainThread(uintptr_t aiBase,
                                 bool isDx11,
                                 uintptr_t exeBase,
                                 uintptr_t localPlayerEnt,
                                 const Core::Config& cfg) noexcept {
    (void)cfg;
    if (g_coverRecResetReq.exchange(false, std::memory_order_acq_rel)) {
        ResetCoverRecState();
    }
    if (!aiBase || !localPlayerEnt || !IsCoverRecEnabled()) {
        if (!localPlayerEnt) {
            ResetCoverRecState();
        }
        return;
    }
    if (g_recHasPrev && localPlayerEnt != g_recPrev.ent) {
        ResetCoverRecState();
    }

    const bool markPressed = (g_coverRecMarkReq.exchange(0u, std::memory_order_acq_rel) > 0u);

    LocalCoverRecSnap cur{};
    if (!SehCaptureLocalCoverSnap(aiBase, localPlayerEnt, &cur)) {
        return;
    }

    bool coreChanged = !g_recHasPrev;
    bool minorChanged = false;
    if (g_recHasPrev) {
        if (cur.mode392 != g_recPrev.mode392 ||
            cur.f67C    != g_recPrev.f67C    ||
            cur.f68C    != g_recPrev.f68C    ||
            cur.b2299   != g_recPrev.b2299   ||
            cur.b229C   != g_recPrev.b229C   ||
            cur.b2280   != g_recPrev.b2280   ||
            cur.aim2328 != g_recPrev.aim2328 ||
            cur.u3298   != g_recPrev.u3298   ||
            cur.des1    != g_recPrev.des1    ||
            cur.des2    != g_recPrev.des2    ||
            cur.des3    != g_recPrev.des3    ||
            cur.app1    != g_recPrev.app1    ||
            cur.app2    != g_recPrev.app2    ||
            cur.app3    != g_recPrev.app3    ||
            cur.actCount != g_recPrev.actCount) {
            coreChanged = true;
        } else {
            for (uint32_t k = 0; k < cur.actCount; ++k) {
                if (cur.acts[k].vtRva   != g_recPrev.acts[k].vtRva ||
                    cur.acts[k].state0C != g_recPrev.acts[k].state0C) {
                    coreChanged = true;
                    break;
                }
            }
        }
        if (cur.locoMode != g_recPrev.locoMode ||
            cur.anim54C  != g_recPrev.anim54C  ||
            cur.anim554  != g_recPrev.anim554  ||
            cur.ch0      != g_recPrev.ch0      ||
            cur.ch8      != g_recPrev.ch8) {
            minorChanged = true;
        }
    }

    const ULONGLONG nowMs = GetTickCount64();
    if (!g_recHasPrev || markPressed || coreChanged || (nowMs - g_recLastCovQueryMs >= 200ull)) {
        g_recLastCovQueryMs = nowMs;
        uint32_t covId = 0xFFFFFFFFu;
        NativeCoverInfo covInfo{};
        if (SehQueryCoverAtPos(aiBase, cur.pos, 3.5f, &covId, &covInfo, nullptr) && covId != 0xFFFFFFFFu) {
            cur.hasCov = true;
            cur.covId = covId;
            cur.covInfo = covInfo;
        }
    } else if (g_recPrev.hasCov) {
        cur.hasCov = true;
        cur.covId = g_recPrev.covId;
        cur.covInfo = g_recPrev.covInfo;
    }

    if (cur.hasCov) {
        const float dx = cur.pos[0] - cur.covInfo.pos[0];
        const float dy = cur.pos[1] - cur.covInfo.pos[1];
        cur.covDistXY = std::sqrt(dx * dx + dy * dy);
        cur.covDz = cur.pos[2] - cur.covInfo.pos[2];
    }

    const bool covChangedInCover = g_recHasPrev && cur.hasCov &&
                                   (cur.covId != g_recPrev.covId) &&
                                   (cur.mode392 != 1u || cur.f67C != 0u);

    const bool shouldEmit = !g_recHasPrev || markPressed || coreChanged || covChangedInCover ||
                            (minorChanged && (nowMs - g_recLastLogMs >= 60ull));
    if (!shouldEmit) {
        return;
    }

    if (!g_recHasPrev) {
        g_recStartMs = nowMs;
        g_recMarkSeq = 0;
        Core::Logger::Log("COVER_REC", "=== RECORDING STARTED (F2 toggle, F1=MARKER) local=0x%08X ===",
                          static_cast<uint32_t>(localPlayerEnt));
    }

    const double elapsedSec = static_cast<double>(nowMs - g_recStartMs) * 0.001;
    if (markPressed) {
        ++g_recMarkSeq;
        Core::Logger::Log("COVER_REC", "==================== USER MARK #%u (+%.2fs) ====================",
                          g_recMarkSeq, elapsedSec);
    }

    char actsBuf[256]{};
    int pos = 0;
    for (uint32_t k = 0; k < cur.actCount; ++k) {
        const auto& a = cur.acts[k];
        int wrote = 0;
        if (a.entOff >= 0) {
            wrote = std::snprintf(actsBuf + pos, sizeof(actsBuf) - static_cast<size_t>(pos),
                                  "%s+0x%06X(off=0x%X,st=%u,d8=0x%X)",
                                  (k > 0u) ? "," : "",
                                  a.vtRva, static_cast<uint32_t>(a.entOff), a.state0C, a.d08);
        } else {
            wrote = std::snprintf(actsBuf + pos, sizeof(actsBuf) - static_cast<size_t>(pos),
                                  "%s+0x%06X(st=%u,d8=0x%X)",
                                  (k > 0u) ? "," : "",
                                  a.vtRva, a.state0C, a.d08);
        }
        if (wrote <= 0 || static_cast<size_t>(pos + wrote) >= sizeof(actsBuf)) {
            break;
        }
        pos += wrote;
    }
    if (cur.actCount == 0u) {
        std::snprintf(actsBuf, sizeof(actsBuf), "none");
    }

    Core::Logger::Log(
        "COVER_REC",
        "+%6.2fs 392=0x%02X 67C=0x%04X 68C=0x%04X ht2299=%u 229C=%u 2280=%u aim=%u 3298=0x%X(d=%d) "
        "des=(0x%X,0x%X,0x%X) app=(0x%X,0x%X,0x%X) loco(m=%u,a54C=0x%X,a554=0x%X) spd=%.2f ch=(%d,%d) acts=[%s]",
        elapsedSec,
        static_cast<uint32_t>(cur.mode392),
        static_cast<uint32_t>(cur.f67C),
        static_cast<uint32_t>(cur.f68C),
        static_cast<uint32_t>(cur.b2299),
        static_cast<uint32_t>(cur.b229C),
        static_cast<uint32_t>(cur.b2280),
        static_cast<uint32_t>(cur.aim2328),
        cur.u3298, cur.deref3298,
        cur.des1, cur.des2, cur.des3,
        cur.app1, cur.app2, cur.app3,
        static_cast<uint32_t>(cur.locoMode), cur.anim54C, cur.anim554,
        cur.speed520, cur.ch0, cur.ch8, actsBuf);

    if (cur.hasCov && (!g_recHasPrev || markPressed || coreChanged || cur.covId != g_recLastNodeLoggedId)) {
        if (cur.covId != g_recCachedCovId || markPressed) {
            g_recCachedCovId = cur.covId;
            g_recCachedRay145 = -1;
            g_recCachedRay172 = -1;
            if (isDx11 && exeBase != 0u && !g_losDisabledByErr) {
                const float dLen = std::sqrt(cur.covInfo.dir[0] * cur.covInfo.dir[0] +
                                             cur.covInfo.dir[1] * cur.covInfo.dir[1]);
                if (dLen > 0.10f) {
                    const float nx = cur.covInfo.dir[0] / dLen;
                    const float ny = cur.covInfo.dir[1] / dLen;
                    const float s145[3]{ cur.covInfo.pos[0], cur.covInfo.pos[1], cur.covInfo.pos[2] + 1.45f };
                    const float e145[3]{ cur.covInfo.pos[0] - nx * 0.68f, cur.covInfo.pos[1] - ny * 0.68f, cur.covInfo.pos[2] + 1.45f };
                    const float s172[3]{ cur.covInfo.pos[0], cur.covInfo.pos[1], cur.covInfo.pos[2] + 1.72f };
                    const float e172[3]{ cur.covInfo.pos[0] - nx * 0.68f, cur.covInfo.pos[1] - ny * 0.68f, cur.covInfo.pos[2] + 1.72f };
                    bool clear145 = true, clear172 = true;
                    uint32_t hits = 0, h = 0, rExc = 0;
                    if (SehCheckLosDx11(exeBase, s145, e145, cur.pGao, 0u, &clear145, &hits, &h, &rExc)) {
                        g_recCachedRay145 = clear145 ? 0 : 1;
                    }
                    if (SehCheckLosDx11(exeBase, s172, e172, cur.pGao, 0u, &clear172, &hits, &h, &rExc)) {
                        g_recCachedRay172 = clear172 ? 0 : 1;
                    }
                }
            }
        }
        Core::Logger::Log(
            "COVER_REC",
            "  NODE id=0x%X dXY=%.2fm dZ=%.2fm v0=0x%02X hi=%u edge=0x%02X p03=0x%02X b24=0x%02X "
            "u10=0x%X u14=0x%X u28=0x%X u2C=0x%X dir=(%.2f,%.2f) n69C=(%.2f,%.2f) ray=(145:%d,172:%d)",
            cur.covId, cur.covDistXY, cur.covDz,
            static_cast<uint32_t>(cur.covInfo.valid0),
            static_cast<uint32_t>(cur.covInfo.isHigh),
            static_cast<uint32_t>(cur.covInfo.edgeFlags),
            static_cast<uint32_t>(cur.covInfo.pad03),
            static_cast<uint32_t>(cur.covInfo.b24),
            cur.covInfo.u10, cur.covInfo.u14, cur.covInfo.u28, cur.covInfo.u2C,
            cur.covInfo.dir[0], cur.covInfo.dir[1],
            cur.norm69C[0], cur.norm69C[1],
            g_recCachedRay145, g_recCachedRay172);
        g_recLastNodeLoggedId = cur.covId;
    }

    g_recPrev = cur;
    g_recHasPrev = true;
    g_recLastLogMs = nowMs;
    if (markPressed || coreChanged || (nowMs - g_recLastFlushMs >= 500ull)) {
        g_recLastFlushMs = nowMs;
        Core::Logger::Flush();
    }
}

void ResetAll() noexcept {
    g_resetRequested.store(true, std::memory_order_release);
}

void TickMainThread(uintptr_t aiBase,
                    bool isDx11,
                    uintptr_t exeBase,
                    const BotSlotView* bots,
                    size_t botCount,
                    uintptr_t localPlayerEnt,
                    const Core::Config& cfg) noexcept {
    if (aiBase) {
        g_lastAiBase.store(aiBase, std::memory_order_release);
    }

    if (g_resetRequested.exchange(false, std::memory_order_acq_rel)) {
        const uintptr_t relAi = aiBase ? aiBase : g_lastAiBase.load(std::memory_order_acquire);
        for (size_t i = 0; i < kMaxBotSlots; ++i) {
            if (g_states[i].pendingPathObj) {
                SehReleaseNavPath(relAi, g_states[i].pendingPathObj);
            }
            g_states[i].ResetForEntity(0, static_cast<uint32_t>(i));
        }
        g_qpcInit = false;
        g_losConsecFailures = 0;
        g_losDisabledByErr = false;
        g_navConsecFailures = 0;
        g_navDisabledByErr = false;
        g_coverConsecFailures = 0;
        g_coverDisabledByErr = false;
        g_baseZones = MatchBaseZones{};
        ResetWorldStimulusBus();
    }

    if (!aiBase || !bots || botCount == 0) {
        return;
    }

    const size_t clampedCount = std::min(botCount, kMaxBotSlots);
    const float dt = ComputeDeltaSeconds();
    const ULONGLONG nowMs = GetTickCount64();

    if (!IsEnabled()) {
        for (size_t i = 0; i < clampedCount; ++i) {
            BotAiState& st = g_states[i];
            const uintptr_t ent = bots[i].entity;
            if (st.pendingPathObj) {
                SehReleaseNavPath(aiBase, st.pendingPathObj);
                st.pendingPathObj = 0;
            }
            if (st.triggerHeld) {
                ReleaseTriggerForState(st, aiBase, ent);
            }
            if (st.isInteractingObj) {
                if (ent && ValidatePlayerEntity(ent, aiBase)) {
                    SehStopBotTerminalInteraction(aiBase, ent, st.interactUsableEnt, st.interactUsableHandle, nullptr);
                }
                st.isInteractingObj = false;
                st.interactUsableEnt = 0;
                st.interactUsableHandle = 0;
                st.interactStartMs = 0;
                st.lastInteractDiagMs = 0;
                st.interactCooldownUntilMs = 0;
                st.peakInteractAnimProg = 0.0f;
                st.interactCompletedSent = false;
            }
            st.interactCooldownUntilMs = 0;
            st.grenadeStartMs = 0;
            st.crossingActive = false;
            st.ladderActive = false;
            st.ladderTargetRung = 0;
            st.crossingStartMs = 0;
            st.crossingCooldownUntilMs = 0;
            st.ladderWaitStartMs = 0;
            if (st.inNativeCover && ent && ValidatePlayerEntity(ent, aiBase)) {
                uint32_t exc = 0;
                SehLeaveNativeCover(aiBase, ent, &exc);
                st.inNativeCover = false;
                st.coverTestPhase = 0;
            }
            if (st.moveStartMs != 0 && ent && ValidatePlayerEntity(ent, aiBase)) {
                SehStopMove(ent, aiBase);
                st.moveStartMs = 0;
            }
            if (st.adsPostureActive || st.crouchPostureActive || st.rushPostureActive || st.coverSwapPostureActive || st.currentAimMode != 0u) {
                if (ent && ValidatePlayerEntity(ent, aiBase)) {
                    uint32_t exc = 0;
                    SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, &exc);
                }
                st.adsPostureActive = false;
                st.crouchPostureActive = false;
                st.rushPostureActive = false;
                st.coverSwapPostureActive = false;
                st.activeGait = MoveGait::Idle;
                st.currentAimMode = 0u;
            }
            if (st.combatState == CombatState::BurstFire || st.combatState == CombatState::Acquiring) {
                st.combatState = CombatState::Idle;
                st.stateTimerSec = 0.0f;
            }
            st.tacState = TacticalState::Patrol;
        }
        return;
    }

    ActiveSensorGrenade activeSensors[8]{};
    size_t activeSensorCnt = 0;
    ActiveSensorDetection activeDets[64]{};
    size_t activeDetCnt = 0;
    SehCollectActiveSensors(aiBase, activeSensors, &activeSensorCnt, activeDets, &activeDetCnt);

    // v0.21: Active Conflict Objective discovery & per-team designated hacker role assignment
    // v0.27: Spawn-based enemy base forbidden zone refresh + hoisted localTeam
    RefreshTeamBaseZones(aiBase, nowMs);
    ActiveObjectiveInfo teamObj[3]{};
    int designatedHackerSlot[3]{ -1, -1, -1 };
    uint16_t localHandle = 0u;
    uint32_t localTeam = 0u;
    bool hasLocalPlayerPos = false;
    float localPlayerPos[3]{};
    if (localPlayerEnt && ValidatePlayerEntity(localPlayerEnt, aiBase)) {
        Core::SafeRead(localPlayerEnt + Game::EntityOff::kHandle, localHandle);
        Core::SafeRead(localPlayerEnt + Game::PlayerOff::kTeam, localTeam);
        if (IsEntityAlive(localPlayerEnt)) {
            hasLocalPlayerPos = SehReadEntityPos(localPlayerEnt, aiBase, localPlayerPos);
        }
    }
    UpdateWorldStimulusBus(aiBase, bots, clampedCount, localPlayerEnt, localTeam, nowMs);
    if (!IsCoverTestMode()) {
        SehFindActiveConflictObjective(aiBase, 1u, teamObj[1]);
        SehFindActiveConflictObjective(aiBase, 2u, teamObj[2]);

        for (uint32_t t = 1u; t <= 2u; ++t) {
            if (!teamObj[t].valid || teamObj[t].usableEnt == 0u || teamObj[t].usableLocked) continue;
            if (localTeam == t && localHandle != 0u && teamObj[t].currentUserHandle == localHandle) {
                designatedHackerSlot[t] = -1; // human player owns the terminal; bots escort & defend
                continue;
            }
            float bestPickScore = 1e9f;
            for (size_t k = 0; k < clampedCount; ++k) {
                if (bots[k].team != t || !bots[k].entity) continue;
                const uintptr_t bEnt = bots[k].entity;
                if (!ValidatePlayerEntity(bEnt, aiBase) || !IsEntityAlive(bEnt)) continue;
                uint32_t bFsm = 0u;
                Core::SafeRead(bEnt + Game::PlayerOff::kWeaponFsmState, bFsm);
                if (bFsm != 7u) continue;
                float bPos[3]{};
                if (!SehReadEntityPos(bEnt, aiBase, bPos)) continue;
                const float dxO = teamObj[t].pos[0] - bPos[0];
                const float dyO = teamObj[t].pos[1] - bPos[1];
                const float distO = std::sqrt(dxO * dxO + dyO * dyO);
                float score = distO;
                if (bots[k].classId == 2u) score -= 8.0f; // Engineer class preference
                if (g_states[k].isInteractingObj) score -= 10.0f;
                if (score < bestPickScore) {
                    bestPickScore = score;
                    designatedHackerSlot[t] = static_cast<int>(k);
                }
            }
        }
    }

    for (size_t i = 0; i < clampedCount; ++i) {
        const BotSlotView& bot = bots[i];
        BotAiState& st = g_states[i];
        const uintptr_t ent = bot.entity;

        if (ent != st.boundEntity) {
            if (st.pendingPathObj) {
                SehReleaseNavPath(aiBase, st.pendingPathObj);
                st.pendingPathObj = 0;
            }
            if (st.triggerHeld) {
                ReleaseTriggerForState(st, aiBase, st.boundEntity);
            }
            if (st.isInteractingObj && st.boundEntity && ValidatePlayerEntity(st.boundEntity, aiBase)) {
                SehStopBotTerminalInteraction(aiBase, st.boundEntity, st.interactUsableEnt, st.interactUsableHandle, nullptr);
            }
            st.ResetForEntity(ent, static_cast<uint32_t>(i));
        }

        if (!ent || !ValidatePlayerEntity(ent, aiBase)) {
            continue;
        }

        if (!IsEntityAlive(ent)) {
            if (st.pendingPathObj) {
                SehReleaseNavPath(aiBase, st.pendingPathObj);
                st.pendingPathObj = 0;
            }
            if (st.triggerHeld) {
                ReleaseTriggerForState(st, aiBase, ent);
            }
            if (st.isInteractingObj) {
                SehStopBotTerminalInteraction(aiBase, ent, st.interactUsableEnt, st.interactUsableHandle, nullptr);
                st.isInteractingObj = false;
                st.interactUsableEnt = 0;
                st.interactUsableHandle = 0;
                st.interactStartMs = 0;
                st.lastInteractDiagMs = 0;
                st.interactCooldownUntilMs = 0;
                st.peakInteractAnimProg = 0.0f;
                st.interactCompletedSent = false;
            }
            st.interactCooldownUntilMs = 0;
            st.grenadeStartMs = 0;
            st.crossingActive = false;
            st.ladderActive = false;
            st.ladderTargetRung = 0;
            st.crossingStartMs = 0;
            st.crossingCooldownUntilMs = 0;
            st.ladderWaitStartMs = 0;
            if (st.inNativeCover) {
                uint32_t exc = 0;
                SehLeaveNativeCover(aiBase, ent, &exc);
                st.inNativeCover = false;
            }
            st.coverActivePeekMode = 0;
            if (st.adsPostureActive || st.crouchPostureActive || st.rushPostureActive || st.coverSwapPostureActive || st.currentAimMode != 0u) {
                uint32_t exc = 0;
                SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, &exc);
                st.adsPostureActive = false;
                st.crouchPostureActive = false;
                st.rushPostureActive = false;
                st.coverSwapPostureActive = false;
                st.activeGait = MoveGait::Idle;
                st.currentAimMode = 0u;
            }
            st.sensorSpotted = false;
            st.sensorOwnerHandle = 0;
            st.combatState = CombatState::Idle;
            st.tacState = TacticalState::Patrol;
            st.coverTestPhase = 0;
            st.hasCover = false;
            st.hasPatrolGoal = false;
            st.hasSmoothedAim = false;
            continue;
        }

        uint32_t fsm = 0;
        Core::SafeRead(ent + Game::PlayerOff::kWeaponFsmState, fsm);
        if (fsm != 7u) {
            continue;
        }

        const uintptr_t wpn = SehGetActiveWeapon(ent, aiBase);
        if (!wpn) {
            continue;
        }

        // Keep Bot CharacterController unlocked for real walking/stepping translation
        {
            uint8_t old229E = 0, new229E = 0, lock23DB = 0, loco1FC = 0;
            uint32_t old384 = 0, new384 = 0;
            const bool unlockedNow = SehUnlockBotPhysics(
                ent, aiBase, &old229E, &new229E, &old384, &new384, &lock23DB, &loco1FC);
            if (unlockedNow && !st.loggedPhysicsUnlock) {
                st.loggedPhysicsUnlock = true;
                Core::Logger::Log(
                    "BOT_AI",
                    "Bot[%zu] UNLOCK_PHYS 229E=0x%02X->0x%02X 384=0x%04X->0x%04X 23DB=0x%02X loco1FC=%u",
                    i + 1,
                    static_cast<uint32_t>(old229E), static_cast<uint32_t>(new229E),
                    old384, new384,
                    static_cast<uint32_t>(lock23DB), static_cast<uint32_t>(loco1FC));
                Core::Logger::Flush();
            }
        }

        if (st.armedAtMs == 0) {
            st.armedAtMs = nowMs;
            st.combatState = CombatState::Idle;
            st.stateTimerSec = 0.0f;
            if (nowMs > 3000ull) {
                st.lastLosCheckMs = nowMs - (static_cast<ULONGLONG>(i % 7ull) * 14ull);
                st.lastCoverSearchMs = nowMs - (static_cast<ULONGLONG>(i % 6ull) * 350ull);
            }
        }

        // Class-tailored engagement profile (0=Rifleman, 1=Scout, 2=Engineer)
        float classEngageMult = 1.00f;
        float classSpreadMult = 1.00f;
        float classPrefMinDist = 8.0f;
        float classBurstPauseMult = 1.00f;
        if (bot.classId == 1u) {
            classEngageMult = 1.20f;
            classSpreadMult = 0.78f;
            classPrefMinDist = 16.0f;
            classBurstPauseMult = 1.15f;
        } else if (bot.classId == 2u) {
            classEngageMult = 0.82f;
            classSpreadMult = 1.05f;
            classPrefMinDist = 5.0f;
            classBurstPauseMult = 0.85f;
        }
        const float effectiveEngageRange = std::min(120.0f, cfg.botEngageRangeMeters * classEngageMult);

        // Track incoming damage so Bot becomes alerted when shot from behind/flank
        float curHp = 0.0f;
        if (Core::SafeRead(ent + Game::PlayerOff::kHealth2, curHp)) {
            if (st.lastHp > 0.0f && curHp < st.lastHp - 0.5f) {
                st.alertUntilMs = nowMs + 6000ull;
            }
            st.lastHp = curHp;
        }

        float botPos[3]{};
        if (!SehReadEntityPos(ent, aiBase, botPos)) {
            continue;
        }

        if (!st.hasInitPos) {
            st.initPos[0] = botPos[0];
            st.initPos[1] = botPos[1];
            st.initPos[2] = botPos[2];
            st.hasInitPos = true;
        }

        // Ensure inline IntelElement has the Bot's opposing team bitmask so Sensor Grenades detect it
        SehEnsureBotIntelTeamBits(ent, aiBase, bot.team);

        if (!st.loggedInitDiag) {
            st.loggedInitDiag = true;
            uint32_t capFlags = 0, actPool = 0, actActive = 0, maxMag = 0;
            uint32_t pCap1 = 0, pCap2 = 0, pCap3 = 0, intelF = 0;
            uint16_t magAmmo = 0, resAmmo = 0, intelH = 0;
            uint8_t intelValid = 0;
            Core::SafeRead(ent + Game::PlayerOff::kMoveCapabilityFlags, capFlags);
            Core::SafeRead(ent + Game::PlayerOff::kPostureCapMask, pCap1);
            Core::SafeRead(ent + Game::PlayerOff::kPostureCapMask2, pCap2);
            Core::SafeRead(ent + Game::PlayerOff::kPostureCapMask3, pCap3);
            Core::SafeRead(ent + Game::PlayerOff::kIntelElementValid, intelValid);
            Core::SafeRead(ent + Game::PlayerOff::kIntelElement, intelH);
            Core::SafeRead(ent + Game::PlayerOff::kIntelElement + 0x04, intelF);
            Core::SafeRead(ent + Game::PlayerOff::kActionPoolCount, actPool);
            Core::SafeRead(ent + Game::PlayerOff::kActiveActionCount, actActive);
            Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, magAmmo);
            Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, resAmmo);
            Core::SafeRead(wpn + Game::WeaponOff::kMaxMagCapacity, maxMag);
            Core::Logger::Log(
                "BOT_AI",
                "Bot[%zu] ARMED_INIT ent=0x%08X wpn=0x%08X pos=(%.2f,%.2f,%.2f) capFlags=0x%08X caps=(0x%X,0x%X,0x%X) intel(v=%u h=0x%04X f=0x%08X) actPool=%u actActive=%u ammo=%u/%u(res=%u)",
                i + 1, static_cast<uint32_t>(ent), static_cast<uint32_t>(wpn),
                botPos[0], botPos[1], botPos[2],
                capFlags, pCap1, pCap2, pCap3,
                static_cast<uint32_t>(intelValid), static_cast<uint32_t>(intelH), intelF,
                actPool, actActive,
                static_cast<uint32_t>(magAmmo), maxMag, static_cast<uint32_t>(resAmmo));
            Core::Logger::Flush();
        }

        // --- Sensor Grenade Red Outline Sync (route Synapse msg 0x5B locally to Bot's IntelElement) ---
        {
            uint8_t intelValid = 0;
            uint16_t intelH = 0;
            uint32_t intelF = 0;
            Core::SafeRead(ent + Game::PlayerOff::kIntelElementValid, intelValid);
            Core::SafeRead(ent + Game::PlayerOff::kIntelElement, intelH);
            Core::SafeRead(ent + Game::PlayerOff::kIntelElement + 0x04, intelF);

            if (intelValid != 0u && intelH != 0u) {
                bool detectedNow = false;
                uint16_t detOwnerH = st.sensorOwnerHandle;
                const char* viaStr = "none";

                for (size_t k = 0; k < activeDetCnt; ++k) {
                    if (activeDets[k].intelHandle == intelH) {
                        detectedNow = true;
                        detOwnerH = activeDets[k].ownerHandle;
                        viaStr = "list";
                        break;
                    }
                }
                if (!detectedNow) {
                    uint16_t msgOwnerH = 0;
                    uint8_t msgSpotType = 0, msgIsAdd = 0;
                    if (SehReadQueuedMsg5BForBot(ent, aiBase, &msgOwnerH, &msgSpotType, &msgIsAdd) && msgIsAdd != 0u) {
                        detectedNow = true;
                        detOwnerH = msgOwnerH;
                        viaStr = "msg5B";
                    }
                }
                if (!detectedNow) {
                    for (size_t s = 0; s < activeSensorCnt; ++s) {
                        const ActiveSensorGrenade& sg = activeSensors[s];
                        if (sg.radius <= 0.5f) continue;
                        if (sg.ownerTeam != 0u && bot.team != 0u && sg.ownerTeam == bot.team) continue;
                        const float sdx = botPos[0] - sg.pos[0];
                        const float sdy = botPos[1] - sg.pos[1];
                        const float sdz = botPos[2] - sg.pos[2];
                        if ((sdx * sdx + sdy * sdy + sdz * sdz) <= (sg.radius * sg.radius)) {
                            detectedNow = true;
                            detOwnerH = sg.ownerHandle;
                            viaStr = "radius";
                            break;
                        }
                    }
                }

                if (detectedNow && !st.sensorSpotted) {
                    uint32_t preF = 0, postF = 0, exc = 0;
                    const bool ok = SehDispatchIntelMsg5B(aiBase, ent, detOwnerH, 0u, 1u, &preF, &postF, &exc);
                    st.sensorSpotted = true;
                    st.sensorOwnerHandle = detOwnerH;
                    if (st.sensorDiagLogsLeft > 0u) {
                        --st.sensorDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] SENSOR_SPOT ON via=%s ok=%u h=0x%04X owner=0x%04X flags=0x%08X->0x%08X exc=0x%X",
                            i + 1, viaStr, ok ? 1u : 0u,
                            static_cast<uint32_t>(intelH), static_cast<uint32_t>(detOwnerH),
                            preF, postF, exc);
                        Core::Logger::Flush();
                    }
                } else if (!detectedNow && st.sensorSpotted) {
                    uint32_t preF = 0, postF = 0, exc = 0;
                    const bool ok = SehDispatchIntelMsg5B(aiBase, ent, st.sensorOwnerHandle, 0u, 0u, &preF, &postF, &exc);
                    st.sensorSpotted = false;
                    if (st.sensorDiagLogsLeft > 0u) {
                        --st.sensorDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] SENSOR_SPOT OFF ok=%u h=0x%04X owner=0x%04X flags=0x%08X->0x%08X exc=0x%X",
                            i + 1, ok ? 1u : 0u,
                            static_cast<uint32_t>(intelH), static_cast<uint32_t>(st.sensorOwnerHandle),
                            preF, postF, exc);
                        Core::Logger::Flush();
                    }
                } else if (detectedNow && st.sensorSpotted && (intelF & 0x80000u) == 0u) {
                    uint32_t preF = 0, postF = 0, exc = 0;
                    const bool ok = SehDispatchIntelMsg5B(aiBase, ent, detOwnerH, 0u, 1u, &preF, &postF, &exc);
                    st.sensorOwnerHandle = detOwnerH;
                    if (st.sensorDiagLogsLeft > 0u) {
                        --st.sensorDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] SENSOR_SPOT RESYNC via=%s ok=%u h=0x%04X flags=0x%08X->0x%08X exc=0x%X",
                            i + 1, viaStr, ok ? 1u : 0u, static_cast<uint32_t>(intelH), preF, postF, exc);
                        Core::Logger::Flush();
                    }
                }
            }
        }

        uintptr_t botGao = bot.pGao;
        Core::SafeRead(ent + Game::EntityOff::kGao, botGao);
        if (!botGao) botGao = bot.pGao;

        const bool coverTestActive = IsCoverTestMode();
        if (st.inCoverTestSession != coverTestActive) {
            if (st.isInteractingObj) {
                SehStopBotTerminalInteraction(aiBase, ent, st.interactUsableEnt, st.interactUsableHandle, nullptr);
                st.isInteractingObj = false;
                st.interactUsableEnt = 0;
                st.interactUsableHandle = 0;
                st.interactStartMs = 0;
                st.lastInteractDiagMs = 0;
                st.interactCooldownUntilMs = 0;
                st.peakInteractAnimProg = 0.0f;
                st.interactCompletedSent = false;
            }
            st.interactCooldownUntilMs = 0;
            st.grenadeStartMs = 0;
            st.crossingActive = false;
            st.ladderActive = false;
            st.ladderTargetRung = 0;
            st.crossingStartMs = 0;
            st.crossingCooldownUntilMs = 0;
            st.ladderWaitStartMs = 0;
            if (st.inNativeCover) {
                uint32_t exc = 0;
                SehLeaveNativeCover(aiBase, ent, &exc);
                st.inNativeCover = false;
            }
            st.coverActivePeekMode = 0;
            st.hasCover = false;
            st.coverTestPhase = 0;
            st.coverActivePeekMode = 0;
            st.currentAimMode = 0;
            st.adsPostureActive = false;
            st.crouchPostureActive = false;
            st.rushPostureActive = false;
            st.coverSwapPostureActive = false;
            st.activeGait = MoveGait::Idle;
            st.tacState = TacticalState::Patrol;
            st.inCoverTestSession = coverTestActive;
        }

        if (coverTestActive) {
            // === Dedicated Native Cover Diagnostic Test Mode (NO Firing; Tight Snap + Strict High/Low + Cover ADS Peek + Long Cover Transfer) ===
            ReleaseTriggerForState(st, aiBase, ent);
            st.combatState = CombatState::Idle;
            st.tacTimerSec -= dt;
            const ULONGLONG sinceArmedMsTest = nowMs - st.armedAtMs;
            if (sinceArmedMsTest < 900ull) {
                SehUpdateLocomotion(ent, aiBase, dt);
                continue;
            }

            if (st.coverTestPhase == 0u) {
                // Phase 0: Seek physically verified wall cover (with reservation & optional long-range transfer)
                if (st.currentAimMode != 0u) {
                    SehSetAimMode(ent, aiBase, 0u);
                    st.currentAimMode = 0u;
                }
                if (st.inNativeCover) {
                    uint32_t exc = 0;
                    SehLeaveNativeCover(aiBase, ent, &exc);
                    st.inNativeCover = false;
                }
                if (st.rushPostureActive || st.coverSwapPostureActive || st.adsPostureActive || st.crouchPostureActive) {
                    uint32_t exc = 0;
                    SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, &exc);
                    st.rushPostureActive = false;
                    st.coverSwapPostureActive = false;
                    st.adsPostureActive = false;
                    st.crouchPostureActive = false;
                    st.activeGait = MoveGait::Walk;
                }

                bool picked = false;
                if (cfg.botUseCover && !g_coverDisabledByErr &&
                    (st.lastCoverSearchMs == 0 || (nowMs >= st.lastCoverSearchMs && (nowMs - st.lastCoverSearchMs) >= 800ull))) {
                    st.lastCoverSearchMs = nowMs;
                    uint32_t newCovId = 0xFFFFFFFFu, rawCands = 0u, dzRej = 0u, rayRej = 0u;
                    uint8_t newHigh = 0, slideSides = 0, newEdgeFlags = 0;
                    float newStand[3]{}, newOutN[3]{};
                    const float prevOutN[2]{ st.coverOutNormal[0], st.coverOutNormal[1] };
                    const bool havePrevCovCtx = st.coverPreferLongTransfer && (st.coverId != 0xFFFFFFFFu);
                    if (SelectVerifiedWallCoverForTest(i, aiBase, isDx11, exeBase, botGao,
                                                       botPos, st.coverId, st.prngState,
                                                       newCovId, newHigh, newStand, newOutN, slideSides, newEdgeFlags,
                                                       &rawCands, &dzRej, &rayRej,
                                                       st.coverPreferLongTransfer, g_states, kMaxBotSlots,
                                                       havePrevCovCtx, havePrevCovCtx ? prevOutN : nullptr,
                                                       st.coverIsHigh, st.coverEdgeFlags)) {
                        st.coverId = newCovId;
                        st.coverIsHigh = newHigh;
                        st.coverEdgeFlags = newEdgeFlags;
                        st.coverStandPos[0] = newStand[0];
                        st.coverStandPos[1] = newStand[1];
                        st.coverStandPos[2] = newStand[2];
                        st.coverOutNormal[0] = newOutN[0];
                        st.coverOutNormal[1] = newOutN[1];
                        st.coverOutNormal[2] = 0.0f;
                        st.hasCover = true;
                        st.coverTestPhase = 1u;
                        st.tacTimerSec = 11.0f;
                        st.hasNavGoal = false;
                        st.hasPatrolGoal = false;
                        st.hasCoverApproachPos = false;
                        st.coverApproachStuckSec = 0.0f;
                        st.coverSwapFallbackRush = false;
                        st.coverAdsPeekDone = false;
                        st.stuckTimerSec = 0.0f;
                        st.loggedNoCoverTest = false;
                        picked = true;
                        if (st.coverTestDiagLogsLeft > 0u) {
                            --st.coverTestDiagLogsLeft;
                            Core::Logger::Log(
                                "COVER_TEST",
                                "Bot[%zu] PICK id=0x%X high=%u edge=0x%02X slides=%u raw=%u transfer=%u outN=(%.2f,%.2f) stand=(%.1f,%.1f,%.1f)",
                                i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                                static_cast<uint32_t>(st.coverEdgeFlags),
                                static_cast<uint32_t>(slideSides), rawCands,
                                st.coverPreferLongTransfer ? 1u : 0u,
                                st.coverOutNormal[0], st.coverOutNormal[1],
                                st.coverStandPos[0], st.coverStandPos[1], st.coverStandPos[2]);
                            Core::Logger::Flush();
                        }
                    } else {
                        st.hasCover = false;
                        if (!st.loggedNoCoverTest && st.coverTestDiagLogsLeft > 0u) {
                            st.loggedNoCoverTest = true;
                            --st.coverTestDiagLogsLeft;
                            Core::Logger::Log("COVER_TEST",
                                              "Bot[%zu] NO_COVER pos=(%.1f,%.1f,%.1f) raw=%u dzRej=%u rayRej=%u",
                                              i + 1, botPos[0], botPos[1], botPos[2], rawCands, dzRej, rayRej);
                            Core::Logger::Flush();
                        }
                    }
                }

                if (!picked) {
                    // Gently walk toward an unobstructed nearby point while waiting to retry cover search
                    if (!st.hasPatrolGoal || st.tacTimerSec <= 0.0f || st.stuckTimerSec >= 1.2f) {
                        for (int attempt = 0; attempt < 4; ++attempt) {
                            const float ang = NextRandSigned(st.prngState) * 3.1415926f;
                            const float candX = std::cos(ang);
                            const float candY = std::sin(ang);
                            bool clear = true;
                            if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                                const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                const float rEnd[3]{ rStart[0] + candX * 4.0f, rStart[1] + candY * 4.0f, rStart[2] };
                                uint32_t hits = 0, handle = 0, rayExc = 0;
                                SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clear, &hits, &handle, &rayExc);
                            }
                            if (clear || attempt == 3) {
                                const float step = 7.5f;
                                st.patrolGoalPos[0] = botPos[0] + candX * step;
                                st.patrolGoalPos[1] = botPos[1] + candY * step;
                                st.patrolGoalPos[2] = botPos[2];
                                st.hasPatrolGoal = true;
                                st.tacTimerSec = 2.0f;
                                break;
                            }
                        }
                    }
                    float moveDir[3]{};
                    ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                          botPos, st.patrolGoalPos, cfg.botUseNavMesh, nowMs, dt, moveDir);
                    uint32_t oldCap = 0;
                    SehSetMoveDir(ent, aiBase, moveDir, 0.72f, &oldCap);
                    SehSetAimPos(ent, aiBase, moveDir[0], moveDir[1], 0.0f, 6.0f);
                    SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                    st.moveStartMs = nowMs;
                    SehUpdateLocomotion(ent, aiBase, dt);
                }
            } else if (st.coverTestPhase == 1u) {
                // Phase 1: Native Cover-Swap Sprint (0x8001 with Rush fallback) -> flush <=0.28m Action 0x87 entry (NO deadlocking Action 0x23)
                if (st.currentAimMode != 0u) {
                    SehSetAimMode(ent, aiBase, 0u);
                    st.currentAimMode = 0u;
                }
                if (!st.hasCoverApproachPos) {
                    st.coverApproachLastPos[0] = botPos[0];
                    st.coverApproachLastPos[1] = botPos[1];
                    st.coverApproachLastPos[2] = botPos[2];
                    st.hasCoverApproachPos = true;
                    st.coverApproachStuckSec = 0.0f;
                } else {
                    const float adx = botPos[0] - st.coverApproachLastPos[0];
                    const float ady = botPos[1] - st.coverApproachLastPos[1];
                    if ((adx * adx + ady * ady) >= (0.10f * 0.10f)) {
                        st.coverApproachLastPos[0] = botPos[0];
                        st.coverApproachLastPos[1] = botPos[1];
                        st.coverApproachLastPos[2] = botPos[2];
                        st.coverApproachStuckSec = 0.0f;
                    } else {
                        st.coverApproachStuckSec += dt;
                    }
                }

                const float cdx = st.coverStandPos[0] - botPos[0];
                const float cdy = st.coverStandPos[1] - botPos[1];
                const float coverDist = std::sqrt(cdx * cdx + cdy * cdy);
                const float outNx = st.coverOutNormal[0];
                const float outNy = st.coverOutNormal[1];
                const float tanX  = -outNy;
                const float tanY  =  outNx;
                const float offX  = botPos[0] - st.coverStandPos[0];
                const float offY  = botPos[1] - st.coverStandPos[1];
                const float perpGap = offX * outNx + offY * outNy;
                const float tanDist = std::fabs(offX * tanX + offY * tanY);
                const bool arrived =
                    (std::fabs(perpGap) <= 0.07f && tanDist <= 0.22f) ||
                    (std::fabs(perpGap) <= 0.11f && coverDist <= 0.26f && st.coverApproachStuckSec >= 0.45f);

                if (arrived) {
                    if (st.rushPostureActive || st.coverSwapPostureActive) {
                        SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                        st.rushPostureActive = false;
                        st.coverSwapPostureActive = false;
                        st.activeGait = MoveGait::Walk;
                    }
                    SehStopMove(ent, aiBase);
                    st.moveStartMs = 0;
                    uint32_t covExc = 0;
                    SehEnterNativeCover(aiBase, ent, st.coverOutNormal, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, &covExc);
                    st.inNativeCover = true;
                    st.coverTestPhase = 2u;
                    st.coverSlideCycles = 0u;
                    st.coverAdsPeekDone = false;
                    st.coverSlideLoggedThisLeg = false;
                    st.tacTimerSec = 1.5f;

                    uint16_t fl67C = 0;
                    uint8_t mode392 = 0, ht2299 = 0;
                    uint32_t m2258 = 0, m225C = 0, m2260 = 0;
                    uint32_t actCnt = 0, act87St = 0xFFu;
                    float yaw440 = 0.0f;
                    Core::SafeRead(ent + Game::PlayerOff::kCoverFlagsCurr, fl67C);
                    Core::SafeRead(ent + Game::PlayerOff::kCoverLocoModeByte, mode392);
                    Core::SafeRead(ent + Game::PlayerOff::kCoverHeightByte2299, ht2299);
                    Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask, m2258);
                    Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask2, m225C);
                    Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask3, m2260);
                    Core::SafeRead(ent + Game::PlayerOff::kDesiredFacingYaw, yaw440);
                    Core::SafeRead(ent + Game::PlayerOff::kActiveActionCount, actCnt);
                    Core::SafeRead(ent + Game::PlayerOff::kCoverAction87Obj + 0x0Cu, act87St);
                    Core::Logger::Log(
                        "COVER_TEST",
                        "Bot[%zu] ENTER_NATIVE id=0x%X high=%u ht2299=%u edge=0x%02X side=%d dist=%.2fm perp=%.2fm transfer=%u exc=0x%08X 392=0x%02X 67C=0x%04X post=(0x%X,0x%X,0x%X) yaw440=%.2f acts=%u a87=%u",
                        i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                        static_cast<uint32_t>(ht2299), static_cast<uint32_t>(st.coverEdgeFlags),
                        static_cast<int>(st.coverSlideSign), coverDist, perpGap,
                        st.coverPreferLongTransfer ? 1u : 0u, covExc,
                        static_cast<uint32_t>(mode392), static_cast<uint32_t>(fl67C),
                        m2258, m225C, m2260, yaw440, actCnt, act87St);
                    Core::Logger::Flush();
                } else if (st.tacTimerSec <= 0.0f || st.coverApproachStuckSec >= 2.0f) {
                    if (st.rushPostureActive || st.coverSwapPostureActive) {
                        SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                        st.rushPostureActive = false;
                        st.coverSwapPostureActive = false;
                        st.activeGait = MoveGait::Walk;
                    }
                    if (st.coverTestDiagLogsLeft > 0u) {
                        --st.coverTestDiagLogsLeft;
                        Core::Logger::Log("COVER_TEST", "Bot[%zu] WALK_ABORT id=0x%X dist=%.2fm stuck=%.2fs; picking next.",
                                          i + 1, st.coverId, coverDist, st.coverApproachStuckSec);
                        Core::Logger::Flush();
                    }
                    st.hasCover = false;
                    st.coverTestPhase = 0u;
                    st.coverPreferLongTransfer = false;
                    st.lastCoverSearchMs = 0;
                } else {
                    float moveDir[3]{};
                    float moveSpeed = 0.78f;
                    bool useRush = false;
                    bool useCoverSwap = false;
                    if (coverDist <= 0.85f) {
                        const float seatX = st.coverStandPos[0] - outNx * 0.06f;
                        const float seatY = st.coverStandPos[1] - outNy * 0.06f;
                        const float sdx = seatX - botPos[0];
                        const float sdy = seatY - botPos[1];
                        const float sDist = std::sqrt(sdx * sdx + sdy * sdy);
                        if (sDist > 1e-4f) {
                            moveDir[0] = sdx / sDist;
                            moveDir[1] = sdy / sDist;
                        } else {
                            moveDir[0] = -outNx;
                            moveDir[1] = -outNy;
                        }
                        moveDir[2] = 0.0f;
                        moveSpeed = std::clamp(coverDist * 0.72f, 0.42f, 0.85f);
                    } else if (coverDist <= 1.6f && coverDist > 1e-4f) {
                        moveDir[0] = cdx / coverDist;
                        moveDir[1] = cdy / coverDist;
                        moveDir[2] = 0.0f;
                        moveSpeed = std::clamp(coverDist * 0.70f, 0.52f, 0.92f);
                    } else {
                        ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                              botPos, st.coverStandPos, cfg.botUseNavMesh, nowMs, dt, moveDir);
                        if (coverDist > 1.6f && st.coverPreferLongTransfer) {
                            bool fwdClear = true;
                            if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                                const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                const float rEnd[3]{ rStart[0] + moveDir[0] * 2.8f, rStart[1] + moveDir[1] * 2.8f, rStart[2] };
                                uint32_t hits = 0, handle = 0, rayExc = 0;
                                SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &fwdClear, &hits, &handle, &rayExc);
                            }
                            if (fwdClear) {
                                if (!st.coverSwapFallbackRush && st.coverApproachStuckSec >= 0.35f) {
                                    st.coverSwapFallbackRush = true;
                                    if (st.coverTestDiagLogsLeft > 0u) {
                                        --st.coverTestDiagLogsLeft;
                                        Core::Logger::Log("COVER_TEST", "Bot[%zu] SWAP_FALLBACK_RUSH id=0x%X dist=%.2fm",
                                                          i + 1, st.coverId, coverDist);
                                        Core::Logger::Flush();
                                    }
                                }
                                if (st.coverSwapFallbackRush) {
                                    useRush = true;
                                    moveSpeed = 1.0f;
                                } else {
                                    useCoverSwap = true;
                                    moveSpeed = 1.0f;
                                }
                            }
                        }
                    }
                    uint32_t oldCap = 0;
                    SehSetMoveDir(ent, aiBase, moveDir, moveSpeed, &oldCap);
                    SehSetAimPos(ent, aiBase, moveDir[0], moveDir[1], 0.0f, 6.0f);
                    SehSyncBotPosture(ent, aiBase, false, false, useRush, nullptr, nullptr, useCoverSwap);
                    st.rushPostureActive = useRush;
                    st.coverSwapPostureActive = useCoverSwap;
                    st.activeGait = (useRush || useCoverSwap) ? MoveGait::Sprint : MoveGait::Walk;
                    st.moveStartMs = nowMs;
                }
                SehUpdateLocomotion(ent, aiBase, dt);
            } else if (st.coverTestPhase == 2u) {
                // Phase 2: Native Cover Idle (locked to wall normal), then LT Cover ADS Aim -> Slide -> Long Transfer
                SehStopMove(ent, aiBase);
                uint32_t exc = 0;
                SehAlignToCoverNormal(aiBase, ent, &exc);
                SehUpdateLocomotion(ent, aiBase, dt);
                if (st.tacTimerSec <= 0.0f) {
                    if (!st.coverAdsPeekDone) {
                        const CoverPeekOptions peekOpts =
                            EvaluateCoverPeekOptions(isDx11, exeBase, botGao, botPos, st.coverOutNormal, st.coverIsHigh != 0u);
                        bool curOpen = (st.coverSlideSign > 0) ? peekOpts.canCornerRight : peekOpts.canCornerLeft;
                        const bool oppOpen = (st.coverSlideSign > 0) ? peekOpts.canCornerLeft : peekOpts.canCornerRight;

                        bool canPeekNow = false;
                        bool preferCorner = false;
                        if (st.coverIsHigh != 0u) {
                            if (!curOpen && oppOpen) {
                                st.coverSlideSign = static_cast<int8_t>(-st.coverSlideSign);
                                SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, nullptr);
                                curOpen = true;
                            }
                            if (curOpen) {
                                canPeekNow = true;
                                preferCorner = true;
                            }
                        } else {
                            if (peekOpts.canOverTop) {
                                canPeekNow = true;
                                preferCorner = false;
                            } else if (curOpen || oppOpen) {
                                if (!curOpen && oppOpen) {
                                    st.coverSlideSign = static_cast<int8_t>(-st.coverSlideSign);
                                    SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, nullptr);
                                }
                                canPeekNow = true;
                                preferCorner = true;
                            }
                        }

                        if (canPeekNow) {
                            st.coverAdsPeekDone = true;
                            st.coverTestPhase = 5u;
                            st.tacTimerSec = 1.7f;
                            uint32_t m2 = 0, m3 = 0, peekExc = 0;
                            const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                            ++st.coverPeeksDone;
                            SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, preferCorner, 1u, &m2, &m3, &peekExc);
                            st.currentAimMode = 1u;
                            if (st.coverTestDiagLogsLeft > 0u) {
                                --st.coverTestDiagLogsLeft;
                                uint16_t fl67C = 0;
                                uint8_t aim2328 = 0;
                                Core::SafeRead(ent + Game::PlayerOff::kCoverFlagsCurr, fl67C);
                                Core::SafeRead(ent + Game::PlayerOff::kAimMode, aim2328);
                                Core::Logger::Log(
                                    "COVER_TEST",
                                    "Bot[%zu] COVER_ADS_PEEK id=0x%X high=%u corner=%u side=%d 67C=0x%04X aim=%u mask=(0x%X,0x%X) opts=(T%u,R%u,L%u) exc=0x%08X",
                                    i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                                    preferCorner ? 1u : 0u, static_cast<int>(st.coverSlideSign),
                                    static_cast<uint32_t>(fl67C), static_cast<uint32_t>(aim2328),
                                    m2, m3,
                                    peekOpts.canOverTop ? 1u : 0u,
                                    peekOpts.canCornerRight ? 1u : 0u,
                                    peekOpts.canCornerLeft ? 1u : 0u,
                                    peekExc);
                                Core::Logger::Flush();
                            }
                        } else {
                            if (st.coverTestDiagLogsLeft > 0u) {
                                --st.coverTestDiagLogsLeft;
                                Core::Logger::Log(
                                    "COVER_TEST",
                                    "Bot[%zu] PEEK_SKIPPED id=0x%X high=%u opts=(T%u,R%u,L%u) cycles=%u",
                                    i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                                    peekOpts.canOverTop ? 1u : 0u,
                                    peekOpts.canCornerRight ? 1u : 0u,
                                    peekOpts.canCornerLeft ? 1u : 0u,
                                    static_cast<uint32_t>(st.coverSlideCycles));
                                Core::Logger::Flush();
                            }
                            if (st.coverSlideCycles >= 2u) {
                                st.coverTestPhase = 4u;
                            } else {
                                st.coverTestPhase = 3u;
                                st.coverSlideLoggedThisLeg = false;
                                st.tacTimerSec = 1.5f;
                            }
                        }
                    } else if (st.coverSlideCycles >= 2u) {
                        st.coverTestPhase = 4u;
                    } else {
                        st.coverTestPhase = 3u;
                        st.coverSlideLoggedThisLeg = false;
                        st.tacTimerSec = 1.5f;
                    }
                }
            } else if (st.coverTestPhase == 5u) {
                // Phase 5: Native LT Cover ADS Aim (aim forward over/around cover wall along -coverOutNormal, then tuck back)
                SehStopMove(ent, aiBase);
                SehSetAimPos(ent, aiBase, -st.coverOutNormal[0], -st.coverOutNormal[1], 0.0f, 10.0f);
                SehUpdateLocomotion(ent, aiBase, dt);
                if (st.tacTimerSec <= 0.0f) {
                    uint32_t peekExc = 0;
                    const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                    SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, false, 0u, nullptr, nullptr, &peekExc);
                    st.currentAimMode = 0u;
                    st.coverTestPhase = 2u;
                    st.tacTimerSec = 1.0f;
                }
            } else if (st.coverTestPhase == 3u) {
                // Phase 3: Native Cover Slide left/right along wall tangent
                const float tanX = -st.coverOutNormal[1];
                const float tanY =  st.coverOutNormal[0];
                auto checkSlideDir = [&](int8_t sign) -> bool {
                    if (!isDx11 || exeBase == 0 || g_losDisabledByErr) return true;
                    const float sx = tanX * static_cast<float>(sign);
                    const float sy = tanY * static_cast<float>(sign);
                    const float fwdStart[3]{ botPos[0], botPos[1], botPos[2] + 0.65f };
                    const float fwdEnd[3]{ fwdStart[0] + sx * 0.85f, fwdStart[1] + sy * 0.85f, fwdStart[2] };
                    bool pathClear = true, wallClear = true;
                    uint32_t hits = 0, handle = 0, rayExc = 0;
                    SehCheckLosDx11(exeBase, fwdStart, fwdEnd, botGao, 0, &pathClear, &hits, &handle, &rayExc);
                    if (!pathClear) return false;
                    const float wallStart[3]{
                        botPos[0] + sx * 0.85f + st.coverOutNormal[0] * 0.15f,
                        botPos[1] + sy * 0.85f + st.coverOutNormal[1] * 0.15f,
                        botPos[2] + 0.65f
                    };
                    const float wallEnd[3]{
                        botPos[0] + sx * 0.85f - st.coverOutNormal[0] * 0.78f,
                        botPos[1] + sy * 0.85f - st.coverOutNormal[1] * 0.78f,
                        botPos[2] + 0.65f
                    };
                    SehCheckLosDx11(exeBase, wallStart, wallEnd, botGao, 0, &wallClear, &hits, &handle, &rayExc);
                    return !wallClear;
                };

                bool canSlide = checkSlideDir(st.coverSlideSign);
                if (!canSlide) {
                    const int8_t flipped = static_cast<int8_t>(-st.coverSlideSign);
                    if (checkSlideDir(flipped)) {
                        st.coverSlideSign = flipped;
                        canSlide = true;
                    }
                }

                if (!canSlide) {
                    SehStopMove(ent, aiBase);
                    if (st.tacTimerSec > 0.20f) st.tacTimerSec = 0.20f;
                } else {
                    const float slidePerpGap =
                        (botPos[0] - st.coverStandPos[0]) * st.coverOutNormal[0] +
                        (botPos[1] - st.coverStandPos[1]) * st.coverOutNormal[1];
                    const float hug = (slidePerpGap > 0.06f)
                        ? std::min(0.32f, (slidePerpGap - 0.04f) * 1.4f)
                        : 0.0f;
                    float sx = tanX * static_cast<float>(st.coverSlideSign) - st.coverOutNormal[0] * hug;
                    float sy = tanY * static_cast<float>(st.coverSlideSign) - st.coverOutNormal[1] * hug;
                    const float sLen = std::sqrt(sx * sx + sy * sy);
                    if (sLen > 1e-4f) {
                        sx /= sLen;
                        sy /= sLen;
                    }
                    const float slideYaw = std::atan2(sy, sx);
                    uint32_t covExc = 0;
                    SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, &covExc);
                    SehSetMoveParams(ent, aiBase, 0.65f, slideYaw, 0.0f, 0.0f, 1u);
                    SehAlignToCoverNormal(aiBase, ent, &covExc);

                    if (!st.coverSlideLoggedThisLeg && st.coverTestDiagLogsLeft > 0u) {
                        st.coverSlideLoggedThisLeg = true;
                        --st.coverTestDiagLogsLeft;
                        uint16_t fl67C = 0;
                        uint32_t m225C = 0, m2260 = 0;
                        Core::SafeRead(ent + Game::PlayerOff::kCoverFlagsCurr, fl67C);
                        Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask2, m225C);
                        Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask3, m2260);
                        Core::Logger::Log(
                            "COVER_TEST",
                            "Bot[%zu] SLIDE id=0x%X sign=%d high=%u 67C=0x%04X 225C=0x%X 2260=0x%X",
                            i + 1, st.coverId, static_cast<int>(st.coverSlideSign),
                            static_cast<uint32_t>(st.coverIsHigh),
                            static_cast<uint32_t>(fl67C), m225C, m2260);
                        Core::Logger::Flush();
                    }
                }
                SehUpdateLocomotion(ent, aiBase, dt);

                if (st.tacTimerSec <= 0.0f) {
                    SehStopMove(ent, aiBase);
                    ++st.coverSlideCycles;
                    st.coverSlideSign = static_cast<int8_t>(-st.coverSlideSign);
                    st.coverTestPhase = 2u;
                    st.tacTimerSec = 1.2f;
                }
            } else {
                // Phase 4: Leave Native Cover cleanly (refresh edge flags first for open-hemisphere/corner check), then transfer
                uint32_t nearCovId = 0xFFFFFFFFu;
                NativeCoverInfo nearCovInfo{};
                if (SehQueryCoverAtPos(aiBase, botPos, 1.5f, &nearCovId, &nearCovInfo, nullptr) && nearCovId != 0xFFFFFFFFu) {
                    st.coverEdgeFlags = nearCovInfo.edgeFlags;
                }
                uint32_t exc = 0;
                SehStopMove(ent, aiBase);
                SehLeaveNativeCover(aiBase, ent, &exc);
                st.inNativeCover = false;
                st.hasCover = false;
                st.coverTestPhase = 0u;
                st.coverPreferLongTransfer = true;
                st.lastCoverSearchMs = 0;
                SehUpdateLocomotion(ent, aiBase, dt);
                Core::Logger::Log("COVER_TEST", "Bot[%zu] LEAVE_NATIVE id=0x%X edge=0x%02X exc=0x%08X",
                                  i + 1, st.coverId, static_cast<uint32_t>(st.coverEdgeFlags), exc);
                Core::Logger::Flush();
            }
            continue;
        }

        auto leaveNativeCoverIfActive = [&](const char* reason) {
            if (!st.inNativeCover) return;
            SehStopMove(ent, aiBase);
            if (st.coverActivePeekMode != 0u) {
                SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, (st.coverSlideSign > 0) ? 1u : 0u,
                                   st.coverPeekPreferCorner, 0u, nullptr, nullptr, nullptr);
            }
            uint32_t leaveExc = 0;
            SehLeaveNativeCover(aiBase, ent, &leaveExc);
            st.inNativeCover = false;
            st.coverActivePeekMode = 0u;
            st.currentAimMode = 0u;
            st.adsPostureActive = false;
            st.crouchPostureActive = false;
            st.rushPostureActive = false;
            st.coverSwapPostureActive = false;
            st.activeGait = MoveGait::Idle;
            if (st.coverDiagLogsLeft > 0u) {
                --st.coverDiagLogsLeft;
                Core::Logger::Log("BOT_AI", "Bot[%zu] COVER_LEAVE(%s) id=0x%X exc=0x%08X",
                                  i + 1, reason ? reason : "-", st.coverId, leaveExc);
                Core::Logger::Flush();
            }
        };

        auto stopTerminalInteraction = [&](const char* reason) {
            if (!st.isInteractingObj) return;
            uint32_t stopExc = 0;
            SehStopBotTerminalInteraction(aiBase, ent, st.interactUsableEnt, st.interactUsableHandle, &stopExc);
            if (st.objDiagLogsLeft > 0u) {
                --st.objDiagLogsLeft;
                Core::Logger::Log("BOT_AI", "Bot[%zu] OBJ_HACK_STOP(%s) usable=0x%08X h=0x%04X exc=0x%08X",
                                  i + 1, reason ? reason : "-",
                                  static_cast<uint32_t>(st.interactUsableEnt),
                                  static_cast<uint32_t>(st.interactUsableHandle), stopExc);
                Core::Logger::Flush();
            }
            st.isInteractingObj = false;
            st.interactUsableEnt = 0;
            st.interactUsableHandle = 0;
            st.interactStartMs = 0;
            st.lastInteractDiagMs = 0;
            st.peakInteractAnimProg = 0.0f;
            st.interactCompletedSent = false;
        };

        const ActiveObjectiveInfo& myObj = (bot.team == 1u || bot.team == 2u) ? teamObj[bot.team] : teamObj[0];
        const bool isDesignatedHacker = (bot.team == 1u || bot.team == 2u) &&
                                        (designatedHackerSlot[bot.team] == static_cast<int>(i));
        uint16_t botHandle = 0u;
        Core::SafeRead(ent + Game::EntityOff::kHandle, botHandle);
        float distToObj2d = 1e6f;
        float dzToObj = 0.0f;
        if (myObj.valid) {
            const float odx = myObj.pos[0] - botPos[0];
            const float ody = myObj.pos[1] - botPos[1];
            distToObj2d = std::sqrt(odx * odx + ody * ody);
            dzToObj = std::fabs(botPos[2] - myObj.pos[2]);
        }

        float distSq = 0.0f;
        const uintptr_t targetEnt = SelectTargetEntity(aiBase, bot, botPos, bots, clampedCount, localPlayerEnt, distSq);
        if (targetEnt != st.lastTargetEnt) {
            st.lastTargetEnt = targetEnt;
            st.lastLosCheckMs = 0;
            st.cachedLosClear = true;
            st.cachedAimAtHead = false;
            if (!targetEnt) {
                st.lastSeenTargetMs = 0;
            }
        }

        bool hasTargetPos = false;
        bool targetIsProne = false;
        float targetBasePos[3]{};
        float targetTorsoPos[3]{};
        float targetHeadPos[3]{};
        float targetEyePos[3]{};
        float botEyePos[3]{};
        float baseAimDir[3]{ 1.0f, 0.0f, 0.0f };
        float dx = 0.0f, dy = 0.0f, dist2d = 0.0f, dist3d = 1e6f;
        float botFacing[3]{};
        const bool hasFacing = SehReadEntityDir(ent, aiBase, botFacing);
        float facingDot = 1.0f;

        if (!SehGetBonePos(ent, aiBase, 7u, botEyePos)) {
            botEyePos[0] = botPos[0];
            botEyePos[1] = botPos[1];
            botEyePos[2] = botPos[2] + 1.48f;
        } else {
            botEyePos[2] -= 0.06f;
        }

        uintptr_t targetGao = 0;
        if (targetEnt && SehReadEntityPos(targetEnt, aiBase, targetBasePos)) {
            hasTargetPos = true;
            Core::SafeRead(targetEnt + Game::EntityOff::kGao, targetGao);
            uint32_t tgtDes2258 = 0u;
            Core::SafeRead(targetEnt + Game::PlayerOff::kPostureDesiredMask, tgtDes2258);
            targetIsProne = (tgtDes2258 & 0x800u) != 0u;
            targetTorsoPos[0] = targetBasePos[0];
            targetTorsoPos[1] = targetBasePos[1];
            targetTorsoPos[2] = targetBasePos[2] + (targetIsProne ? 0.26f : 1.10f);
            targetHeadPos[0]  = targetBasePos[0];
            targetHeadPos[1]  = targetBasePos[1];
            targetHeadPos[2]  = targetBasePos[2] + (targetIsProne ? 0.34f : 1.48f);
            targetEyePos[0]   = targetBasePos[0];
            targetEyePos[1]   = targetBasePos[1];
            targetEyePos[2]   = targetBasePos[2] + (targetIsProne ? 0.34f : 1.48f);

            float bone7Pos[3]{};
            if (SehGetBonePos(targetEnt, aiBase, 7u, bone7Pos)) {
                if ((bone7Pos[2] - targetBasePos[2]) < 0.72f) {
                    targetIsProne = true;
                }
                targetTorsoPos[0] = bone7Pos[0];
                targetTorsoPos[1] = bone7Pos[1];
                if (targetIsProne) {
                    float torsoZ = bone7Pos[2] - 0.08f;
                    if (torsoZ > targetBasePos[2] + 0.44f) torsoZ = targetBasePos[2] + 0.44f;
                    if (torsoZ < targetBasePos[2] + 0.14f) torsoZ = targetBasePos[2] + 0.14f;
                    targetTorsoPos[2] = torsoZ;
                    targetHeadPos[0] = bone7Pos[0];
                    targetHeadPos[1] = bone7Pos[1];
                    targetHeadPos[2] = bone7Pos[2] - 0.03f;
                } else {
                    float torsoZ = bone7Pos[2] - 0.26f;
                    if (torsoZ > targetBasePos[2] + 1.26f) torsoZ = targetBasePos[2] + 1.26f;
                    if (torsoZ < targetBasePos[2] + 0.45f) torsoZ = targetBasePos[2] + 0.45f;
                    targetTorsoPos[2] = torsoZ;
                    targetHeadPos[0] = bone7Pos[0];
                    targetHeadPos[1] = bone7Pos[1];
                    targetHeadPos[2] = bone7Pos[2] - 0.04f;
                }
                targetEyePos[0] = bone7Pos[0];
                targetEyePos[1] = bone7Pos[1];
                targetEyePos[2] = bone7Pos[2] - 0.06f;
            }

            dx = targetTorsoPos[0] - botPos[0];
            dy = targetTorsoPos[1] - botPos[1];
            dist2d = std::sqrt(dx * dx + dy * dy);
            dist3d = std::sqrt(distSq);

            const float* initialAimPt = st.cachedAimAtHead ? targetHeadPos : targetTorsoPos;
            const float adx = initialAimPt[0] - botEyePos[0];
            const float ady = initialAimPt[1] - botEyePos[1];
            const float adz = initialAimPt[2] - botEyePos[2];
            const float alen = std::sqrt(adx * adx + ady * ady + adz * adz);
            if (alen > 1e-3f) {
                baseAimDir[0] = adx / alen;
                baseAimDir[1] = ady / alen;
                baseAimDir[2] = adz / alen;
            }

            if (hasFacing && dist2d > 0.05f) {
                const float fLen2d = std::sqrt(botFacing[0] * botFacing[0] + botFacing[1] * botFacing[1]);
                if (fLen2d > 1e-4f) {
                    facingDot = (botFacing[0] / fLen2d) * (dx / dist2d) +
                                (botFacing[1] / fLen2d) * (dy / dist2d);
                }
            }
        }

        bool targetInCoverNow = false;
        if (targetEnt) {
            uint16_t tgtCov67C = 0u;
            Core::SafeRead(targetEnt + Game::PlayerOff::kCoverFlagsCurr, tgtCov67C);
            targetInCoverNow = (tgtCov67C & 1u) != 0u;
        }

        const float toEnemyDot = (st.hasCover && hasTargetPos && dist2d > 0.2f)
            ? ((dx / dist2d) * st.coverNormal[0] + (dy / dist2d) * st.coverNormal[1])
            : 1.0f;
        const bool flankedInCover = st.hasCover && hasTargetPos && (toEnemyDot < -0.15f);

        // --- M3.1a: Native DX11 Physics LOS Raycast (10Hz dual-bone torso + head peek probe) ---
        const bool inCoverFirePose =
            (st.tacState == TacticalState::CoverBlindFire || st.tacState == TacticalState::CoverAdsFire);
        float losCheckOrigin[3]{ botEyePos[0], botEyePos[1], botEyePos[2] };
        if (inCoverFirePose && hasTargetPos) {
            if (st.coverPeekPreferCorner) {
                const float rightX = -st.coverOutNormal[1];
                const float rightY =  st.coverOutNormal[0];
                const float sideF  = static_cast<float>(st.coverSlideSign);
                losCheckOrigin[0] = botPos[0] + rightX * sideF * 0.72f - st.coverOutNormal[0] * 0.15f;
                losCheckOrigin[1] = botPos[1] + rightY * sideF * 0.72f - st.coverOutNormal[1] * 0.15f;
                losCheckOrigin[2] = botPos[2] + ((st.coverIsHigh != 0u) ? 1.45f : 1.05f);
            } else {
                losCheckOrigin[0] = botPos[0] - st.coverOutNormal[0] * 0.15f;
                losCheckOrigin[1] = botPos[1] - st.coverOutNormal[1] * 0.15f;
                losCheckOrigin[2] = (std::max)(botEyePos[2], botPos[2] + 1.48f);
            }
        }

        if (hasTargetPos && cfg.botUseLosRaycast && isDx11 && exeBase != 0 && !g_losDisabledByErr &&
            dist3d <= effectiveEngageRange) {
            if (st.lastLosCheckMs == 0 || (nowMs >= st.lastLosCheckMs && (nowMs - st.lastLosCheckMs) >= 100ull)) {
                st.lastLosCheckMs = nowMs;
                bool losClear = st.cachedLosClear;
                bool aimAtHead = false;
                uint32_t hitCount = 0, rayHandle = 0, rayExc = 0;
                const bool rayOk = SehCheckLosDx11(
                    exeBase, losCheckOrigin, targetTorsoPos,
                    botGao, targetGao,
                    &losClear, &hitCount, &rayHandle, &rayExc);
                if (rayOk) {
                    g_losConsecFailures = 0;
                    if (!losClear) {
                        bool headClear = false;
                        uint32_t hCnt2 = 0, rH2 = 0, rEx2 = 0;
                        if (SehCheckLosDx11(exeBase, losCheckOrigin, targetHeadPos, botGao, targetGao,
                                            &headClear, &hCnt2, &rH2, &rEx2) && headClear) {
                            losClear = true;
                            aimAtHead = true;
                        }
                    } else if (targetInCoverNow && dist3d <= 16.0f) {
                        aimAtHead = true;
                    }
                    const bool changed = (losClear != st.cachedLosClear);
                    st.cachedLosClear = losClear;
                    st.cachedAimAtHead = losClear ? aimAtHead : false;
                    if ((changed || st.losLogsLeft > 0u) && st.losLogsLeft > 0u) {
                        --st.losLogsLeft;
                        Core::Logger::Log("BOT_AI",
                                          "Bot[%zu] LOS_DIAG clear=%u head=%u hits=%u dist=%.1fm handle=0x%X",
                                          i + 1, losClear ? 1u : 0u, aimAtHead ? 1u : 0u, hitCount, dist3d, rayHandle);
                        Core::Logger::Flush();
                    }
                } else {
                    if (rayExc != 0) {
                        ++g_losConsecFailures;
                        Core::Logger::Log("BOT_AI", "Bot[%zu] LOS raycast exc=0x%08X (fail=%u)",
                                          i + 1, rayExc, g_losConsecFailures);
                        Core::Logger::Flush();
                        if (g_losConsecFailures >= 3u) {
                            g_losDisabledByErr = true;
                            Core::Logger::Log("BOT_AI", "LOS raycast disabled after 3 exceptions (failing open).");
                            Core::Logger::Flush();
                        }
                    }
                    st.cachedLosClear = true;
                    st.cachedAimAtHead = targetInCoverNow && (dist3d <= 16.0f);
                }
            }
        } else {
            st.cachedLosClear = hasTargetPos;
            st.cachedAimAtHead = hasTargetPos && targetInCoverNow && (dist3d <= 16.0f);
        }

        if (hasTargetPos && st.cachedLosClear) {
            const float* aimPt = st.cachedAimAtHead ? targetHeadPos : targetTorsoPos;
            const float adx = aimPt[0] - botEyePos[0];
            const float ady = aimPt[1] - botEyePos[1];
            const float adz = aimPt[2] - botEyePos[2];
            const float alen = std::sqrt(adx * adx + ady * ady + adz * adz);
            if (alen > 1e-3f) {
                baseAimDir[0] = adx / alen;
                baseAimDir[1] = ady / alen;
                baseAimDir[2] = adz / alen;
            }
        }

        // --- M3.1b + v0.28: SP-Style Max-Alert Vision Cone, Multi-Source Auditory Stimuli & Ally Callout ---
        const float halfFovCos = std::cos((cfg.botVisionFovDeg * 0.5f) * 0.0174532925f);
        const bool inCoverFront = st.inNativeCover && hasTargetPos && (toEnemyDot >= 0.10f);
        const bool inFov = (!hasFacing) || (facingDot >= halfFovCos) || inCoverFront;
        const bool heardClose = hasTargetPos && (dist3d <= cfg.botCloseSenseMeters);
        bool heardThreat = false;
        float threatAudioPos[3]{};

        // 1. Live gunfire & sprint/cover-slam auditory stimuli from opposing team
        for (const auto& tr : g_actorAudio) {
            if (!tr.valid || tr.team == bot.team || tr.team == 0u) continue;
            const float adx = tr.pos[0] - botPos[0];
            const float ady = tr.pos[1] - botPos[1];
            const float adz = tr.pos[2] - botPos[2];
            const float aDist = std::sqrt(adx * adx + ady * ady + adz * adz);
            const bool shotRecent = (tr.lastShotMs != 0ull) && (nowMs >= tr.lastShotMs) && ((nowMs - tr.lastShotMs) <= 650ull);
            const bool sprintRecent = (tr.lastSprintMs != 0ull) && (nowMs >= tr.lastSprintMs) && ((nowMs - tr.lastSprintMs) <= 450ull);
            if ((shotRecent && aDist <= cfg.botHearGunshotMeters) ||
                (sprintRecent && aDist <= cfg.botHearSprintMeters)) {
                heardThreat = true;
                threatAudioPos[0] = tr.pos[0];
                threatAudioPos[1] = tr.pos[1];
                threatAudioPos[2] = tr.pos[2];
                if (nowMs + 4500ull > st.alertUntilMs) {
                    st.alertUntilMs = nowMs + 4500ull;
                }
                break;
            }
        }

        // 2. Ally combat shout propagation + explosion danger alert
        if (!heardThreat && cfg.botAllyShoutMeters > 0.0f) {
            for (size_t k = 0; k < clampedCount; ++k) {
                if (k == i || bots[k].team != bot.team || !g_states[k].hasLiveContact) continue;
                if (!bots[k].entity || !ValidatePlayerEntity(bots[k].entity, aiBase)) continue;
                float allyPos[3]{};
                if (!SehReadEntityPos(bots[k].entity, aiBase, allyPos)) continue;
                const float dxA = allyPos[0] - botPos[0];
                const float dyA = allyPos[1] - botPos[1];
                if ((dxA * dxA + dyA * dyA) <= (cfg.botAllyShoutMeters * cfg.botAllyShoutMeters)) {
                    heardThreat = true;
                    if (g_states[k].hasLastKnownTarget) {
                        threatAudioPos[0] = g_states[k].lastKnownTargetPos[0];
                        threatAudioPos[1] = g_states[k].lastKnownTargetPos[1];
                        threatAudioPos[2] = g_states[k].lastKnownTargetPos[2];
                    } else {
                        threatAudioPos[0] = allyPos[0];
                        threatAudioPos[1] = allyPos[1];
                        threatAudioPos[2] = allyPos[2];
                    }
                    if (nowMs + 3500ull > st.alertUntilMs) {
                        st.alertUntilMs = nowMs + 3500ull;
                    }
                    break;
                }
            }
        }
        int nearestHazardIdx = -1;
        float nearestHazardDistSq = 1e9f;
        for (size_t hIdx = 0; hIdx < g_thrownHazardCount; ++hIdx) {
            const float hdx = g_thrownHazards[hIdx].pos[0] - botPos[0];
            const float hdy = g_thrownHazards[hIdx].pos[1] - botPos[1];
            const float hdz = g_thrownHazards[hIdx].pos[2] - botPos[2];
            const float hd2 = hdx * hdx + hdy * hdy + hdz * hdz;
            if (hd2 < nearestHazardDistSq) {
                nearestHazardDistSq = hd2;
                nearestHazardIdx = static_cast<int>(hIdx);
            }
            if (!heardThreat && hd2 <= (cfg.botHearExploMeters * cfg.botHearExploMeters)) {
                heardThreat = true;
                if (nowMs + 4000ull > st.alertUntilMs) {
                    st.alertUntilMs = nowMs + 4000ull;
                }
            }
        }

        const bool isAlerted = (nowMs < st.alertUntilMs);
        const bool canPerceiveNow =
            hasTargetPos &&
            st.cachedLosClear &&
            (dist3d <= effectiveEngageRange) &&
            (inFov || heardClose || isAlerted || heardThreat);

        if (canPerceiveNow) {
            st.lastSeenTargetMs = nowMs;
            st.lastKnownTargetPos[0] = targetBasePos[0];
            st.lastKnownTargetPos[1] = targetBasePos[1];
            st.lastKnownTargetPos[2] = targetBasePos[2];
            st.hasLastKnownTarget = true;
            if (nowMs + 4500ull > st.alertUntilMs) {
                st.alertUntilMs = nowMs + 4500ull;
            }
        } else if (heardThreat && (threatAudioPos[0] != 0.0f || threatAudioPos[1] != 0.0f) && !st.hasLastKnownTarget) {
            st.lastKnownTargetPos[0] = threatAudioPos[0];
            st.lastKnownTargetPos[1] = threatAudioPos[1];
            st.lastKnownTargetPos[2] = threatAudioPos[2];
            st.hasLastKnownTarget = true;
        }
        st.hasLiveContact = canPerceiveNow;
        const bool hasRecentTarget =
            hasTargetPos && (st.lastSeenTargetMs != 0 && (nowMs - st.lastSeenTargetMs) <= 4000ull);
        const bool inCombatAwareness = canPerceiveNow || hasRecentTarget;

        // Track how long target camps behind/in cover (decoupled from 4s shoot-memory window so grenades actually trigger!)
        const bool targetKnownWithin14s =
            hasTargetPos && ((st.lastSeenTargetMs != 0 && (nowMs - st.lastSeenTargetMs) <= 14000ull) || isAlerted);
        if (targetKnownWithin14s && (!canPerceiveNow || targetInCoverNow) && st.hasLastKnownTarget) {
            const float* trackPos = canPerceiveNow ? targetBasePos : st.lastKnownTargetPos;
            const float cdx = trackPos[0] - st.targetCampAnchor[0];
            const float cdy = trackPos[1] - st.targetCampAnchor[1];
            if ((cdx * cdx + cdy * cdy) <= (4.0f * 4.0f)) {
                st.targetCampSec += dt;
            } else {
                st.targetCampAnchor[0] = trackPos[0];
                st.targetCampAnchor[1] = trackPos[1];
                st.targetCampAnchor[2] = trackPos[2];
                st.targetCampSec = dt;
            }
        } else {
            st.targetCampSec = 0.0f;
            if (hasTargetPos) {
                st.targetCampAnchor[0] = targetBasePos[0];
                st.targetCampAnchor[1] = targetBasePos[1];
                st.targetCampAnchor[2] = targetBasePos[2];
            }
        }

        const ULONGLONG sinceArmedMs = nowMs - st.armedAtMs;
        st.tacTimerSec -= dt;

        // --- Native NavMesh Crossing & Ladder Lifecycle (Action 0x10 Vault / Action 0x11 JumpDown / Action 0x2D Ladder) ---
        if (st.crossingActive) {
            if (st.ladderActive) {
                SehTickBotLadderClimb(aiBase, ent, st.ladderTargetRung);
            }
            const ULONGLONG crossElapsed = nowMs - st.crossingStartMs;
            const ULONGLONG maxCrossMs = st.ladderActive ? 8000ull : 2800ull;
            const bool stillCrossing = SehIsBotTraversalActionActive(aiBase, ent);
            if (crossElapsed > maxCrossMs || (crossElapsed >= 250ull && !stillCrossing)) {
                st.crossingActive = false;
                st.ladderActive = false;
                st.ladderTargetRung = 0u;
                st.crossingCooldownUntilMs = nowMs + 450ull;
            }
        }
        bool crossingInFlight = st.crossingActive || SehIsBotTraversalActionActive(aiBase, ent);
        bool onLadderTripleNow = false;
        if (!crossingInFlight &&
            cfg.botAllowMove &&
            cfg.botUseNavMesh &&
            sinceArmedMs >= 900ull &&
            nowMs >= st.crossingCooldownUntilMs &&
            !st.inNativeCover &&
            !st.isInteractingObj &&
            st.navWaypointIdx + 2u < st.navWaypointCount) {
            const NavWaypoint28& wp0 = st.navWaypoints[st.navWaypointIdx];
            const NavWaypoint28& wp1 = st.navWaypoints[st.navWaypointIdx + 1u];
            const NavWaypoint28& wp2 = st.navWaypoints[st.navWaypointIdx + 2u];
            const bool isCrossTriple = (wp0.linkType >= 6u && wp0.linkType <= 13u &&
                                        wp1.linkType == 5u &&
                                        wp2.linkType >= 6u && wp2.linkType <= 13u);
            const bool isLadderTriple = ((wp0.linkType == 2u || wp0.linkType == 4u) &&
                                         wp1.linkType == 3u &&
                                         (wp2.linkType == 2u || wp2.linkType == 4u));
            onLadderTripleNow = isLadderTriple;
            if (isCrossTriple) {
                const float dx0 = wp0.pos[0] - botPos[0];
                const float dy0 = wp0.pos[1] - botPos[1];
                const float dx1 = wp1.pos[0] - botPos[0];
                const float dy1 = wp1.pos[1] - botPos[1];
                const float d2_0 = dx0 * dx0 + dy0 * dy0;
                const float d2_1 = dx1 * dx1 + dy1 * dy1;
                const float dz0  = std::fabs(wp0.pos[2] - botPos[2]);
                if ((d2_0 <= (1.05f * 1.05f) || d2_1 <= (1.15f * 1.15f)) && dz0 <= 1.25f) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    if (st.adsPostureActive || st.rushPostureActive || st.coverSwapPostureActive || st.crouchPostureActive) {
                        SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                        st.adsPostureActive = false;
                        st.crouchPostureActive = false;
                        st.rushPostureActive = false;
                        st.coverSwapPostureActive = false;
                    }
                    uint16_t crossType = 0xFFFFu;
                    uint16_t steepleId = 0xFFFFu;
                    uint32_t crossExc  = 0u;
                    const bool ok = SehTriggerNativeNavCrossing(aiBase, ent, wp0, wp1, wp2, &crossType, &steepleId, &crossExc);
                    if (ok || st.crossingFailCount == 0u || st.crossingFailCount >= 2u) {
                        if (st.crossingDiagLogsLeft > 0u) {
                            --st.crossingDiagLogsLeft;
                            Core::Logger::Log(
                                "BOT_AI",
                                "Bot[%zu] NAV_CROSS %s idx=%u/%u type=%u steeple=%u exc=0x%08X dz=%.2f wp0=(%.2f,%.2f,%.2f)->wp2=(%.2f,%.2f,%.2f)",
                                i + 1, ok ? "START" : "RETRY_SKIP",
                                st.navWaypointIdx, st.navWaypointCount,
                                static_cast<uint32_t>(crossType), static_cast<uint32_t>(steepleId), crossExc,
                                wp2.pos[2] - wp0.pos[2],
                                wp0.pos[0], wp0.pos[1], wp0.pos[2],
                                wp2.pos[0], wp2.pos[1], wp2.pos[2]);
                            Core::Logger::Flush();
                        }
                    }
                    if (ok) {
                        st.navWaypointIdx = std::min<uint32_t>(st.navWaypointIdx + 2u, st.navWaypointCount);
                        st.crossingFailCount = 0u;
                        st.crossingActive = true;
                        st.ladderActive = false;
                        st.ladderTargetRung = 0u;
                        st.crossingStartMs = nowMs;
                        st.moveStartMs = 0;
                        crossingInFlight = true;
                    } else {
                        ++st.crossingFailCount;
                        if (st.crossingFailCount >= 3u) {
                            st.navWaypointIdx = std::min<uint32_t>(st.navWaypointIdx + 2u, st.navWaypointCount);
                            st.crossingFailCount = 0u;
                            st.hasNavGoal = false;
                            st.crossingCooldownUntilMs = nowMs + 600ull;
                        } else {
                            // Keep holding triple so bot retries jump/vault as it steps closer to the edge
                            st.crossingCooldownUntilMs = nowMs + 300ull;
                        }
                    }
                }
            } else if (isLadderTriple) {
                const float dx0 = wp0.pos[0] - botPos[0];
                const float dy0 = wp0.pos[1] - botPos[1];
                const float dx1 = wp1.pos[0] - botPos[0];
                const float dy1 = wp1.pos[1] - botPos[1];
                const float d2_0 = dx0 * dx0 + dy0 * dy0;
                const float d2_1 = dx1 * dx1 + dy1 * dy1;
                const float dz0  = std::fabs(wp0.pos[2] - botPos[2]);
                if ((d2_0 <= (1.25f * 1.25f) || d2_1 <= (1.25f * 1.25f)) && dz0 <= 1.35f) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    if (st.adsPostureActive || st.rushPostureActive || st.coverSwapPostureActive || st.crouchPostureActive) {
                        SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                        st.adsPostureActive = false;
                        st.crouchPostureActive = false;
                        st.rushPostureActive = false;
                        st.coverSwapPostureActive = false;
                    }
                    uint32_t isTop = 0u;
                    uint8_t numRungs = 0u;
                    uint8_t targetRung = 0u;
                    uint32_t ladderExc = 0u;
                    const bool ok = SehTriggerNativeNavLadder(aiBase, ent, wp0, &isTop, &numRungs, &targetRung, &ladderExc);
                    if (ok) {
                        if (st.crossingDiagLogsLeft > 0u) {
                            --st.crossingDiagLogsLeft;
                            Core::Logger::Log(
                                "BOT_AI",
                                "Bot[%zu] NAV_LADDER START idx=%u/%u isTop=%u rungs=%u target=%u exc=0x%08X dz=%.2f wp0=(%.2f,%.2f,%.2f)->wp2=(%.2f,%.2f,%.2f)",
                                i + 1, st.navWaypointIdx, st.navWaypointCount,
                                isTop, static_cast<uint32_t>(numRungs), static_cast<uint32_t>(targetRung), ladderExc,
                                wp2.pos[2] - wp0.pos[2],
                                wp0.pos[0], wp0.pos[1], wp0.pos[2],
                                wp2.pos[0], wp2.pos[1], wp2.pos[2]);
                            Core::Logger::Flush();
                        }
                        st.navWaypointIdx = std::min<uint32_t>(st.navWaypointIdx + 2u, st.navWaypointCount);
                        st.crossingActive = true;
                        st.ladderActive = true;
                        st.ladderTargetRung = targetRung;
                        st.crossingStartMs = nowMs;
                        st.ladderWaitStartMs = 0ull;
                        st.moveStartMs = 0;
                        crossingInFlight = true;
                    } else {
                        if (st.ladderWaitStartMs == 0ull) {
                            st.ladderWaitStartMs = nowMs;
                            st.crossingCooldownUntilMs = nowMs + 500ull;
                        } else if ((nowMs - st.ladderWaitStartMs) > 4500ull) {
                            if (st.crossingDiagLogsLeft > 0u) {
                                --st.crossingDiagLogsLeft;
                                Core::Logger::Log(
                                    "BOT_AI",
                                    "Bot[%zu] NAV_LADDER SKIP idx=%u/%u exc=0x%08X dz=%.2f wp0=(%.2f,%.2f,%.2f)->wp2=(%.2f,%.2f,%.2f)",
                                    i + 1, st.navWaypointIdx, st.navWaypointCount, ladderExc,
                                    wp2.pos[2] - wp0.pos[2],
                                    wp0.pos[0], wp0.pos[1], wp0.pos[2],
                                    wp2.pos[0], wp2.pos[1], wp2.pos[2]);
                                Core::Logger::Flush();
                            }
                            st.navWaypointIdx = std::min<uint32_t>(st.navWaypointIdx + 2u, st.navWaypointCount);
                            st.ladderWaitStartMs = 0ull;
                            st.crossingCooldownUntilMs = nowMs + 800ull;
                            st.hasNavGoal = false;
                        } else {
                            st.crossingCooldownUntilMs = nowMs + 500ull;
                        }
                    }
                }
            }
        }
        if (!onLadderTripleNow && nowMs >= st.crossingCooldownUntilMs) {
            st.ladderWaitStartMs = 0ull;
        }
        const bool waitingForBusyLadder = (!crossingInFlight && st.ladderWaitStartMs != 0ull);

        // --- Conflict Objective Terminal Interaction Check ---
        const bool immediateThreat = canPerceiveNow && (dist3d < 11.5f);
        const bool recentlyDamaged = (nowMs < st.alertUntilMs) && ((st.alertUntilMs - nowMs) > 4500ull);
        const float termMaxDist2d = st.isInteractingObj ? 2.15f : 1.35f;
        const bool atTerminal = isDesignatedHacker && myObj.valid && myObj.usableEnt != 0u && !myObj.usableLocked &&
                                (distToObj2d <= termMaxDist2d) && (dzToObj <= 1.8f) &&
                                (myObj.currentUserHandle == 0u || myObj.currentUserHandle == botHandle);
        const bool wantInteractNow = !crossingInFlight && atTerminal && !immediateThreat && !recentlyDamaged &&
                                     (curHp <= 0.0f || curHp >= 35.0f) &&
                                     (sinceArmedMs >= 1200ull) &&
                                     (st.isInteractingObj || nowMs >= st.interactCooldownUntilMs);

        if (wantInteractNow) {
            ReleaseTriggerForState(st, aiBase, ent);
            leaveNativeCoverIfActive("obj_hack");
            if (st.moveStartMs != 0) {
                SehStopMove(ent, aiBase);
                st.moveStartMs = 0;
            }
            if (st.adsPostureActive || st.rushPostureActive || st.coverSwapPostureActive || st.crouchPostureActive) {
                SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                st.adsPostureActive = false;
                st.crouchPostureActive = false;
                st.rushPostureActive = false;
                st.coverSwapPostureActive = false;
                st.activeGait = MoveGait::Idle;
                st.currentAimMode = 0u;
            }
            st.tacState = TacticalState::Patrol;
            st.hasCover = false;
            st.coverId = 0xFFFFFFFFu;
            st.hasPatrolGoal = false;
            st.tacTimerSec = 0.0f;

            if (!st.isInteractingObj || st.interactUsableEnt != myObj.usableEnt) {
                if (st.isInteractingObj) {
                    stopTerminalInteraction("switch_usable");
                }
                uintptr_t act46Ptr = 0;
                uint32_t hackExc = 0;
                if (SehStartBotTerminalInteraction(aiBase, ent, myObj.usableEnt, myObj.usableHandle, &act46Ptr, &hackExc)) {
                    st.isInteractingObj = true;
                    st.interactUsableEnt = myObj.usableEnt;
                    st.interactUsableHandle = myObj.usableHandle;
                    st.interactStartMs = nowMs;
                    st.lastInteractDiagMs = nowMs;
                    st.peakInteractAnimProg = 0.0f;
                    st.interactCompletedSent = false;
                    if (st.objDiagLogsLeft > 0u) {
                        --st.objDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] OBJ_HACK_START act46=0x%08X usable=0x%08X h=0x%04X prog=%u%% dist=%.2fm exc=0x%08X",
                            i + 1, static_cast<uint32_t>(act46Ptr),
                            static_cast<uint32_t>(myObj.usableEnt),
                            static_cast<uint32_t>(myObj.usableHandle),
                            myObj.progress, distToObj2d, hackExc);
                        Core::Logger::Flush();
                    }
                }
            } else {
                uint32_t act46St = 0;
                float animProg = 0.0f;
                SehReadBotHackProgress(aiBase, ent, &act46St, &animProg);
                if (animProg > st.peakInteractAnimProg) {
                    st.peakInteractAnimProg = animProg;
                }
                const ULONGLONG elapsedMs = (st.interactStartMs != 0 && nowMs >= st.interactStartMs)
                    ? (nowMs - st.interactStartMs) : 0ull;
                if (st.objDiagLogsLeft > 0u && (nowMs - st.lastInteractDiagMs) >= 1500ull) {
                    st.lastInteractDiagMs = nowMs;
                    --st.objDiagLogsLeft;
                    Core::Logger::Log(
                        "BOT_AI",
                        "Bot[%zu] OBJ_HACK_TICK st=%u anim=%.2f prog=%u%% elapsed=%.1fs",
                        i + 1, act46St, animProg, myObj.progress,
                        static_cast<double>(elapsedMs) / 1000.0);
                    Core::Logger::Flush();
                }
                if (!st.interactCompletedSent && elapsedMs >= 2000ull &&
                    (myObj.progress >= 100u || animProg >= 0.995f ||
                     (st.peakInteractAnimProg >= 0.88f && (act46St >= 3u || animProg <= 0.05f)))) {
                    bool objFound = false;
                    uint32_t compExc = 0;
                    SehCompleteBotTerminalInteraction(aiBase, ent, st.interactUsableEnt, &objFound, &compExc);
                    st.interactCompletedSent = true;
                    st.interactCooldownUntilMs = nowMs + 4000ull;
                    st.hasPatrolGoal = false;
                    st.hasNavGoal = false;
                    if (st.objDiagLogsLeft > 0u) {
                        --st.objDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] OBJ_HACK_COMPLETE usable=0x%08X objFound=%u prog=%u%% anim=%.2f exc=0x%08X",
                            i + 1, static_cast<uint32_t>(st.interactUsableEnt),
                            objFound ? 1u : 0u, myObj.progress, animProg, compExc);
                        Core::Logger::Flush();
                    }
                    stopTerminalInteraction("completed");
                } else if (act46St >= 3u && st.peakInteractAnimProg < 0.50f && elapsedMs >= 400ull) {
                    if (st.objDiagLogsLeft > 0u) {
                        --st.objDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] OBJ_HACK_ENDED_EARLY st=%u peakAnim=%.2f elapsed=%.1fs",
                            i + 1, act46St, st.peakInteractAnimProg,
                            static_cast<double>(elapsedMs) / 1000.0);
                        Core::Logger::Flush();
                    }
                    stopTerminalInteraction("ended_early");
                }
            }
        } else {
            if (st.isInteractingObj) {
                stopTerminalInteraction(immediateThreat ? "threat" : (recentlyDamaged ? "damaged" : "done_or_moved"));
            }

            // --- Tactical FSM State Transitions (Patrol / EngageOpen / MoveToCover / InCoverHidden / CoverBlindFire / CoverAdsFire) ---
            const bool keepCoverInPatrol =
                !inCombatAwareness &&
                st.hasCover &&
                hasTargetPos &&
                dist3d <= 32.0f &&
                (st.tacState == TacticalState::MoveToCover ||
                 st.tacState == TacticalState::InCoverHidden ||
                 st.tacState == TacticalState::CoverAdsFire ||
                 st.tacState == TacticalState::CoverBlindFire);

            if (!inCombatAwareness && !keepCoverInPatrol) {
                if (st.tacState != TacticalState::Patrol) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    leaveNativeCoverIfActive("to_patrol");
                    st.tacState = TacticalState::Patrol;
                    st.hasCover = false;
                    st.coverId = 0xFFFFFFFFu;
                    st.hasPatrolGoal = false;
                    st.tacTimerSec = 0.0f;
                }
                // Proactive cover bounding while advancing down open routes (skip for designated hacker rushing final 14m to terminal)
                const bool skipBoundForTerminalRush =
                    isDesignatedHacker && myObj.valid && (distToObj2d <= 14.0f) && (!hasTargetPos || dist3d > 12.0f);
                const bool wantPatrolCoverBound =
                    !skipBoundForTerminalRush &&
                    cfg.botUseCover && cfg.botAllowMove && !g_coverDisabledByErr &&
                    hasTargetPos && dist3d >= 9.0f && dist3d <= 30.0f &&
                    (nowMs >= st.lastCoverSearchMs && (nowMs - st.lastCoverSearchMs) >= 2200ull);
                if (wantPatrolCoverBound) {
                    st.lastCoverSearchMs = nowMs;
                    uint32_t newCovId = 0xFFFFFFFFu;
                    uint8_t newIsHigh = 0, newEdgeFlags = 0;
                    int8_t newPrefSide = 1;
                    bool newPreferCorner = false;
                    float newStand[3]{}, newPeek[3]{}, newOutN[3]{ 1.0f, 0.0f, 0.0f };
                    const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                    if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                                botPos, targetBasePos, targetEyePos,
                                                bot.team, &myObj,
                                                0xFFFFFFFFu, g_states, kMaxBotSlots,
                                                false, nullptr, 0u, 0u,
                                                newCovId, newIsHigh, newEdgeFlags, newPrefSide, newPreferCorner,
                                                newStand, newPeek, newOutN, avoidPlayerPos)) {
                        const float mdx = newStand[0] - botPos[0];
                        const float mdy = newStand[1] - botPos[1];
                        const float moveDist = std::sqrt(mdx * mdx + mdy * mdy);
                        const float ntdx = targetBasePos[0] - newStand[0];
                        const float ntdy = targetBasePos[1] - newStand[1];
                        const float newTargetDist = std::sqrt(ntdx * ntdx + ntdy * ntdy);
                        bool objBoundOk = true;
                        if (!isDesignatedHacker && myObj.valid && distToObj2d > 16.0f) {
                            const float ndxO = myObj.pos[0] - newStand[0];
                            const float ndyO = myObj.pos[1] - newStand[1];
                            const float newDistToObj = std::sqrt(ndxO * ndxO + ndyO * ndyO);
                            objBoundOk = (newDistToObj <= distToObj2d + 2.0f);
                        }
                        if (objBoundOk && moveDist >= 2.0f && newTargetDist <= (dist2d + 4.0f)) {
                            st.coverId = newCovId;
                            st.coverIsHigh = newIsHigh;
                            st.coverEdgeFlags = newEdgeFlags;
                            st.coverSlideSign = newPrefSide;
                            st.coverPeekPreferCorner = newPreferCorner;
                            st.coverStandPos[0] = newStand[0];
                            st.coverStandPos[1] = newStand[1];
                            st.coverStandPos[2] = newStand[2];
                            st.coverPeekPos[0] = newPeek[0];
                            st.coverPeekPos[1] = newPeek[1];
                            st.coverPeekPos[2] = newPeek[2];
                            st.coverOutNormal[0] = newOutN[0];
                            st.coverOutNormal[1] = newOutN[1];
                            st.coverOutNormal[2] = 0.0f;
                            st.coverNormal[0] = -newOutN[0];
                            st.coverNormal[1] = -newOutN[1];
                            st.hasCover = true;
                            st.coverPeeksDone = 0;
                            st.coverActivePeekMode = 0u;
                            st.hasCoverApproachPos = false;
                            st.coverApproachStuckSec = 0.0f;
                            st.coverSwapFallbackRush = false;
                            st.coverPreferLongTransfer = false;
                            st.tacState = TacticalState::MoveToCover;
                            st.tacTimerSec = 9.0f;
                            st.hasPatrolGoal = false;
                            st.hasNavGoal = false;
                            if (st.coverDiagLogsLeft > 0u) {
                                --st.coverDiagLogsLeft;
                                Core::Logger::Log(
                                    "BOT_AI",
                                    "Bot[%zu] COVER_PICK(PatrolBound) id=0x%X high=%u corner=%u side=%d outN=(%.2f,%.2f) moveDist=%.1fm enemyDist=%.1fm",
                                    i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                                    st.coverPeekPreferCorner ? 1u : 0u, static_cast<int>(st.coverSlideSign),
                                    st.coverOutNormal[0], st.coverOutNormal[1], moveDist, dist3d);
                                Core::Logger::Flush();
                            }
                        }
                    }
                }
            } else {
            if (st.tacState == TacticalState::Patrol) {
                st.tacState = TacticalState::EngageOpen;
                st.hasPatrolGoal = false;
            }

            // Should we seek nearby native map cover?
            const bool hurtOrAlerted = (nowMs < st.alertUntilMs) && (curHp > 0.0f && curHp < 88.0f);
            const bool wantSeekCover =
                cfg.botUseCover && cfg.botAllowMove && !g_coverDisabledByErr &&
                hasTargetPos && dist3d >= 4.2f &&
                st.tacState == TacticalState::EngageOpen &&
                (nowMs >= st.lastCoverSearchMs && (nowMs - st.lastCoverSearchMs) >= 900ull) &&
                (canPerceiveNow || isAlerted || hasRecentTarget || hurtOrAlerted || st.combatState == CombatState::Reloading);

            if (wantSeekCover) {
                st.lastCoverSearchMs = nowMs;
                uint32_t newCovId = 0xFFFFFFFFu;
                uint8_t newIsHigh = 0, newEdgeFlags = 0;
                int8_t newPrefSide = 1;
                bool newPreferCorner = false;
                float newStand[3]{}, newPeek[3]{}, newOutN[3]{ 1.0f, 0.0f, 0.0f };
                const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                            botPos, targetBasePos, targetEyePos,
                                            bot.team, &myObj,
                                            0xFFFFFFFFu, g_states, kMaxBotSlots,
                                            false, nullptr, 0u, 0u,
                                            newCovId, newIsHigh, newEdgeFlags, newPrefSide, newPreferCorner,
                                            newStand, newPeek, newOutN, avoidPlayerPos)) {
                    st.coverId = newCovId;
                    st.coverIsHigh = newIsHigh;
                    st.coverEdgeFlags = newEdgeFlags;
                    st.coverSlideSign = newPrefSide;
                    st.coverPeekPreferCorner = newPreferCorner;
                    st.coverStandPos[0] = newStand[0];
                    st.coverStandPos[1] = newStand[1];
                    st.coverStandPos[2] = newStand[2];
                    st.coverPeekPos[0] = newPeek[0];
                    st.coverPeekPos[1] = newPeek[1];
                    st.coverPeekPos[2] = newPeek[2];
                    st.coverOutNormal[0] = newOutN[0];
                    st.coverOutNormal[1] = newOutN[1];
                    st.coverOutNormal[2] = 0.0f;
                    st.coverNormal[0] = -newOutN[0];
                    st.coverNormal[1] = -newOutN[1];
                    st.hasCover = true;
                    st.coverPeeksDone = 0;
                    st.coverActivePeekMode = 0u;
                    st.hasCoverApproachPos = false;
                    st.coverApproachStuckSec = 0.0f;
                    st.coverSwapFallbackRush = false;
                    st.coverPreferLongTransfer = false;
                    st.tacState = TacticalState::MoveToCover;
                    st.tacTimerSec = 9.0f;
                    st.hasNavGoal = false;
                    if (st.coverDiagLogsLeft > 0u) {
                        --st.coverDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] COVER_PICK id=0x%X high=%u corner=%u side=%d outN=(%.2f,%.2f) stand=(%.1f,%.1f,%.1f) enemyDist=%.1fm",
                            i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                            st.coverPeekPreferCorner ? 1u : 0u, static_cast<int>(st.coverSlideSign),
                            st.coverOutNormal[0], st.coverOutNormal[1],
                            st.coverStandPos[0], st.coverStandPos[1], st.coverStandPos[2], dist3d);
                        Core::Logger::Flush();
                    }
                }
            }

            auto tryCoverToCoverBound = [&]() -> bool {
                if (!cfg.botUseCover || !cfg.botAllowMove || g_coverDisabledByErr || !hasTargetPos || dist3d < 4.2f) {
                    return false;
                }
                if (st.inNativeCover) {
                    uint32_t nearCovId = 0xFFFFFFFFu;
                    NativeCoverInfo nearCovInfo{};
                    if (SehQueryCoverAtPos(aiBase, botPos, 1.5f, &nearCovId, &nearCovInfo, nullptr) && nearCovId != 0xFFFFFFFFu) {
                        st.coverEdgeFlags = nearCovInfo.edgeFlags;
                    }
                }
                const uint32_t prevCovId = st.coverId;
                const float curOutN2[2]{ st.coverOutNormal[0], st.coverOutNormal[1] };
                uint32_t nextCovId = 0xFFFFFFFFu;
                uint8_t nextIsHigh = 0, nextEdgeFlags = 0;
                int8_t nextPrefSide = 1;
                bool nextPreferCorner = false;
                float nextStand[3]{}, nextPeek[3]{}, nextOutN[3]{ 1.0f, 0.0f, 0.0f };
                const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                            botPos, targetBasePos, targetEyePos,
                                            bot.team, &myObj,
                                            prevCovId, g_states, kMaxBotSlots,
                                            st.inNativeCover, st.inNativeCover ? curOutN2 : nullptr,
                                            st.coverIsHigh, st.coverEdgeFlags,
                                            nextCovId, nextIsHigh, nextEdgeFlags, nextPrefSide, nextPreferCorner,
                                            nextStand, nextPeek, nextOutN, avoidPlayerPos)) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    leaveNativeCoverIfActive("cover_bound");
                    const float mdx = nextStand[0] - botPos[0];
                    const float mdy = nextStand[1] - botPos[1];
                    const float moveDist = std::sqrt(mdx * mdx + mdy * mdy);
                    st.coverId = nextCovId;
                    st.coverIsHigh = nextIsHigh;
                    st.coverEdgeFlags = nextEdgeFlags;
                    st.coverSlideSign = nextPrefSide;
                    st.coverPeekPreferCorner = nextPreferCorner;
                    st.coverStandPos[0] = nextStand[0];
                    st.coverStandPos[1] = nextStand[1];
                    st.coverStandPos[2] = nextStand[2];
                    st.coverPeekPos[0] = nextPeek[0];
                    st.coverPeekPos[1] = nextPeek[1];
                    st.coverPeekPos[2] = nextPeek[2];
                    st.coverOutNormal[0] = nextOutN[0];
                    st.coverOutNormal[1] = nextOutN[1];
                    st.coverOutNormal[2] = 0.0f;
                    st.coverNormal[0] = -nextOutN[0];
                    st.coverNormal[1] = -nextOutN[1];
                    st.hasCover = true;
                    st.coverPeeksDone = 0;
                    st.coverActivePeekMode = 0u;
                    st.hasCoverApproachPos = false;
                    st.coverApproachStuckSec = 0.0f;
                    st.coverSwapFallbackRush = false;
                    st.coverPreferLongTransfer = false;
                    st.tacState = TacticalState::MoveToCover;
                    st.tacTimerSec = 9.5f;
                    st.hasNavGoal = false;
                    st.lastCoverSearchMs = nowMs;
                    if (st.coverDiagLogsLeft > 0u) {
                        --st.coverDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] COVER_BOUND -> MoveToCover(swap=%u) old=0x%X new=0x%X high=%u dist=%.1fm",
                            i + 1, st.coverPreferLongTransfer ? 1u : 0u, prevCovId, st.coverId,
                            static_cast<uint32_t>(st.coverIsHigh), moveDist);
                        Core::Logger::Flush();
                    }
                    return true;
                }
                return false;
            };

            // Native cover combat cycle: flush approach -> Action 0x87 InCoverHidden -> raycast-gated LT ADS / Blindfire -> CoverSwap bound
            if (st.tacState == TacticalState::MoveToCover) {
                if (!st.hasCoverApproachPos) {
                    st.coverApproachLastPos[0] = botPos[0];
                    st.coverApproachLastPos[1] = botPos[1];
                    st.coverApproachLastPos[2] = botPos[2];
                    st.hasCoverApproachPos = true;
                    st.coverApproachStuckSec = 0.0f;
                } else {
                    const float adx = botPos[0] - st.coverApproachLastPos[0];
                    const float ady = botPos[1] - st.coverApproachLastPos[1];
                    if ((adx * adx + ady * ady) >= (0.10f * 0.10f)) {
                        st.coverApproachLastPos[0] = botPos[0];
                        st.coverApproachLastPos[1] = botPos[1];
                        st.coverApproachLastPos[2] = botPos[2];
                        st.coverApproachStuckSec = 0.0f;
                    } else {
                        st.coverApproachStuckSec += dt;
                    }
                }

                const float cdx = st.coverStandPos[0] - botPos[0];
                const float cdy = st.coverStandPos[1] - botPos[1];
                const float coverDist = std::sqrt(cdx * cdx + cdy * cdy);
                const float outNx = st.coverOutNormal[0];
                const float outNy = st.coverOutNormal[1];
                const float tanX  = -outNy;
                const float tanY  =  outNx;
                const float offX  = botPos[0] - st.coverStandPos[0];
                const float offY  = botPos[1] - st.coverStandPos[1];
                const float perpGap = offX * outNx + offY * outNy;
                const float tanDist = std::fabs(offX * tanX + offY * tanY);
                const bool arrived =
                    (std::fabs(perpGap) <= 0.07f && tanDist <= 0.22f) ||
                    (std::fabs(perpGap) <= 0.11f && coverDist <= 0.28f && st.coverApproachStuckSec >= 0.45f);

                bool coverOccupiedByPlayer = false;
                if (hasLocalPlayerPos && localTeam == bot.team && st.hasCover) {
                    const float ldx = st.coverStandPos[0] - localPlayerPos[0];
                    const float ldy = st.coverStandPos[1] - localPlayerPos[1];
                    const float ldz = std::fabs(st.coverStandPos[2] - localPlayerPos[2]);
                    coverOccupiedByPlayer = (ldz < 1.6f) && ((ldx * ldx + ldy * ldy) < (1.65f * 1.65f));
                }
                if (!st.hasCover || coverOccupiedByPlayer || dist3d < 3.8f || flankedInCover || st.tacTimerSec <= 0.0f ||
                    st.coverApproachStuckSec >= 1.35f || st.navFailCount >= 2u || st.consecStuckCount >= 2u) {
                    leaveNativeCoverIfActive("approach_abort");
                    st.hasCover = false;
                    st.coverId = 0xFFFFFFFFu;
                    st.navFailCount = 0u;
                    st.consecStuckCount = 0u;
                    st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                    st.lastCoverSearchMs = nowMs;
                } else if (arrived) {
                    if (st.rushPostureActive || st.coverSwapPostureActive) {
                        SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                        st.rushPostureActive = false;
                        st.coverSwapPostureActive = false;
                        st.activeGait = MoveGait::Idle;
                    }
                    SehStopMove(ent, aiBase);
                    st.moveStartMs = 0;
                    uint32_t covExc = 0;
                    SehEnterNativeCover(aiBase, ent, st.coverOutNormal, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, &covExc);
                    st.inNativeCover = true;
                    st.coverActivePeekMode = 0u;
                    st.currentAimMode = 0u;
                    st.adsPostureActive = false;
                    st.crouchPostureActive = false;
                    st.tacState = TacticalState::InCoverHidden;
                    st.tacTimerSec = 0.65f + 0.50f * NextRand01(st.prngState);
                    if (st.coverDiagLogsLeft > 0u) {
                        --st.coverDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] COVER_ENTER -> Action87 InCoverHidden (id=0x%X high=%u side=%d dist=%.2fm perp=%.2fm exc=0x%08X)",
                            i + 1, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                            static_cast<int>(st.coverSlideSign), coverDist, perpGap, covExc);
                        Core::Logger::Flush();
                    }
                }
            } else if (st.tacState == TacticalState::InCoverHidden) {
                // Safe tactical reload while tucked behind native cover
                if (st.inNativeCover && st.combatState != CombatState::Reloading) {
                    uint16_t covMag = 0, covRes = 0;
                    uint32_t covMaxMag = 0;
                    Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, covMag);
                    Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, covRes);
                    Core::SafeRead(wpn + Game::WeaponOff::kMaxMagCapacity, covMaxMag);
                    if (covRes > 0u && (covMag == 0u || (covMaxMag > 0u && covMag * 3u <= covMaxMag))) {
                        ReleaseTriggerForState(st, aiBase, ent);
                        st.nativeReloadTriggered = SehStartReload(ent, aiBase);
                        st.combatState = CombatState::Reloading;
                        st.stateTimerSec = cfg.botReloadSec;
                    }
                }
                if (st.combatState == CombatState::Reloading || (curHp > 0.0f && curHp < 40.0f)) {
                    if (st.tacTimerSec < 0.55f) st.tacTimerSec = 0.55f;
                }
                if (!st.hasCover || !st.inNativeCover || dist3d < 3.8f || flankedInCover) {
                    if (!tryCoverToCoverBound()) {
                        leaveNativeCoverIfActive("hidden_exit");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                        st.lastCoverSearchMs = nowMs;
                    }
                } else if (st.tacTimerSec <= 0.0f && st.combatState != CombatState::Reloading) {
                    if (isDesignatedHacker && myObj.valid && myObj.usableEnt != 0u &&
                        !immediateThreat && !recentlyDamaged && distToObj2d > 1.85f && distToObj2d <= 20.0f) {
                        leaveNativeCoverIfActive("push_terminal");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.lastCoverSearchMs = nowMs;
                    } else if (!inCombatAwareness) {
                        if (!(dist3d >= 9.0f && tryCoverToCoverBound())) {
                            leaveNativeCoverIfActive("patrol_resume");
                            st.hasCover = false;
                            st.coverId = 0xFFFFFFFFu;
                            st.tacState = TacticalState::Patrol;
                            st.hasPatrolGoal = false;
                            st.lastCoverSearchMs = nowMs;
                        }
                    } else {
                        const CoverPeekOptions peekOpts =
                            EvaluateCoverPeekOptions(isDx11, exeBase, botGao, botPos, st.coverOutNormal, st.coverIsHigh != 0u);
                        bool curOpen = (st.coverSlideSign > 0) ? peekOpts.canCornerRight : peekOpts.canCornerLeft;
                        const bool oppOpen = (st.coverSlideSign > 0) ? peekOpts.canCornerLeft : peekOpts.canCornerRight;

                        bool canPeekNow = false;
                        bool preferCorner = false;
                        if (st.coverIsHigh != 0u) {
                            if (!curOpen && oppOpen) {
                                st.coverSlideSign = static_cast<int8_t>(-st.coverSlideSign);
                                SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, nullptr);
                                curOpen = true;
                            }
                            if (curOpen) {
                                canPeekNow = true;
                                preferCorner = true;
                            }
                        } else {
                            if (peekOpts.canOverTop) {
                                canPeekNow = true;
                                preferCorner = false;
                            } else if (curOpen || oppOpen) {
                                if (!curOpen && oppOpen) {
                                    st.coverSlideSign = static_cast<int8_t>(-st.coverSlideSign);
                                    SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, nullptr);
                                }
                                canPeekNow = true;
                                preferCorner = true;
                            }
                        }

                        if (!canPeekNow) {
                            if (!tryCoverToCoverBound()) {
                                leaveNativeCoverIfActive(st.coverIsHigh ? "high_no_corner" : "low_blocked");
                                st.hasCover = false;
                                st.coverId = 0xFFFFFFFFu;
                                st.tacState = TacticalState::EngageOpen;
                                st.lastCoverSearchMs = nowMs;
                            }
                        } else {
                            const bool allowBlindMode = (!preferCorner || st.coverIsHigh != 0u);
                            const bool wantBlind = allowBlindMode &&
                                ((dist3d < 9.5f && NextRand01(st.prngState) < 0.40f) ||
                                 (curHp > 0.0f && curHp < 48.0f && NextRand01(st.prngState) < 0.65f));
                            const uint32_t peekMode = wantBlind ? 2u : 1u;
                            uint32_t m2 = 0, m3 = 0, peekExc = 0;
                            const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                            SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, preferCorner, peekMode, &m2, &m3, &peekExc);
                            st.coverPeekPreferCorner = preferCorner;
                            st.coverActivePeekMode = static_cast<uint8_t>(peekMode);
                            st.coverPeekFireReadyMs = nowMs + 280ull;
                            st.currentAimMode = wantBlind ? 0u : 1u;
                            st.tacState = wantBlind ? TacticalState::CoverBlindFire : TacticalState::CoverAdsFire;
                            st.tacTimerSec = 1.65f + 0.70f * NextRand01(st.prngState);
                            ++st.coverPeeksDone;
                            st.lastLosCheckMs = 0;
                            if (st.coverDiagLogsLeft > 0u) {
                                --st.coverDiagLogsLeft;
                                Core::Logger::Log(
                                    "BOT_AI",
                                    "Bot[%zu] COVER_STATE -> %s (#%u id=0x%X high=%u corner=%u side=%d mask=(0x%X,0x%X) dur=%.2fs)",
                                    i + 1, wantBlind ? "CoverBlindFire" : "CoverAdsFire",
                                    st.coverPeeksDone, st.coverId, static_cast<uint32_t>(st.coverIsHigh),
                                    preferCorner ? 1u : 0u, static_cast<int>(st.coverSlideSign),
                                    m2, m3, st.tacTimerSec);
                                Core::Logger::Flush();
                            }
                        }
                    }
                }
            } else if (st.tacState == TacticalState::CoverBlindFire || st.tacState == TacticalState::CoverAdsFire) {
                const bool steepCoverAngle = (st.inNativeCover && hasTargetPos && toEnemyDot < 0.42f);
                if (!st.hasCover || !st.inNativeCover || dist3d < 3.8f || flankedInCover || steepCoverAngle) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    if (!tryCoverToCoverBound()) {
                        leaveNativeCoverIfActive("flanked_peek");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                        st.lastCoverSearchMs = nowMs;
                    }
                } else if (!inCombatAwareness || st.tacTimerSec <= 0.0f || st.combatState == CombatState::Reloading) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    const ULONGLONG sinceSeen = st.lastSeenTargetMs ? (nowMs - st.lastSeenTargetMs) : 9999ull;
                    if (st.combatState != CombatState::Reloading && (st.coverPeeksDone >= 3u || sinceSeen > 4500ull)) {
                        if (!tryCoverToCoverBound()) {
                            leaveNativeCoverIfActive("reposition");
                            st.hasCover = false;
                            st.coverId = 0xFFFFFFFFu;
                            st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                            st.lastCoverSearchMs = nowMs;
                        }
                    } else {
                        const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                        SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, st.coverPeekPreferCorner, 0u, nullptr, nullptr, nullptr);
                        st.coverActivePeekMode = 0u;
                        st.currentAimMode = 0u;
                        st.tacState = TacticalState::InCoverHidden;
                        st.tacTimerSec = 0.75f + 0.50f * NextRand01(st.prngState);
                    }
                }
            }
        }
        } // end if (!wantInteractNow)

        // --- Movement Goal, 4-Gait Selection (Walk / Sprint / CoverSwap / NativeCover) & Native NavMesh Steering ---
        float moveDir[3]{ 0.0f, 0.0f, 0.0f };
        float speed01 = 0.0f;
        MoveGait wantGait = MoveGait::Idle;
        bool wantCoverSwap = false;
        bool isMoving = false;
        bool obstacleNear = false;
        bool grenadeInFlight = SehIsEmbeddedActionActive(ent, Game::PlayerOff::kThrowGrenadeAction12Obj);
        if (grenadeInFlight) {
            if (st.grenadeStartMs == 0ull) {
                st.grenadeStartMs = nowMs;
            } else if ((nowMs - st.grenadeStartMs) >= 1800ull) {
                SehForceCancelThrowGrenade12(aiBase, ent);
                st.grenadeStartMs = 0ull;
                grenadeInFlight = false;
                Core::Logger::Log("BOT_AI", "Bot[%zu] GRENADE_TIMEOUT force-cancelled act=0x12 after 1800ms", i + 1);
                Core::Logger::Flush();
            }
        } else {
            st.grenadeStartMs = 0ull;
        }
        const bool swapInFlight = SehIsEmbeddedActionActive(ent, Game::PlayerOff::kWeaponSwapAction0BObj);
        const bool targetInEnemyBase = hasTargetPos && IsPosInEnemyBaseZone(bot.team, targetBasePos, &myObj);
        const bool botInEnemyBase = IsPosInEnemyBaseZone(bot.team, botPos, &myObj, 10.0f);

        // Cover Suppression Fire when target recently broke LOS into cover (dist >= 5m)
        bool canSuppressCoverNow = false;
        float suppressAimDir[3]{ baseAimDir[0], baseAimDir[1], baseAimDir[2] };
        if (!canPerceiveNow &&
            !crossingInFlight && !wantInteractNow && !grenadeInFlight && !swapInFlight &&
            cfg.botCoverSuppressSec > 0.0f &&
            hasTargetPos && st.hasLastKnownTarget && st.lastSeenTargetMs != 0ull &&
            (nowMs - st.lastSeenTargetMs) <= static_cast<ULONGLONG>(cfg.botCoverSuppressSec * 1000.0f) &&
            dist3d >= 5.0f && dist3d <= effectiveEngageRange &&
            !targetInEnemyBase &&
            (st.tacState != TacticalState::InCoverHidden)) {
            const float supPos[3]{
                st.lastKnownTargetPos[0],
                st.lastKnownTargetPos[1],
                st.lastKnownTargetPos[2] + 1.42f
            };
            const float sdx = supPos[0] - botEyePos[0];
            const float sdy = supPos[1] - botEyePos[1];
            const float sdz = supPos[2] - botEyePos[2];
            const float slen = std::sqrt(sdx * sdx + sdy * sdy + sdz * sdz);
            if (slen > 1.0f) {
                bool muzClear = true;
                if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                    const float probeEnd[3]{
                        botEyePos[0] + sdx * 0.70f,
                        botEyePos[1] + sdy * 0.70f,
                        botEyePos[2] + sdz * 0.70f
                    };
                    uint32_t hits = 0, handle = 0, rayExc = 0;
                    SehCheckLosDx11(exeBase, botEyePos, probeEnd, botGao, 0, &muzClear, &hits, &handle, &rayExc);
                }
                if (muzClear) {
                    canSuppressCoverNow = true;
                    suppressAimDir[0] = sdx / slen;
                    suppressAimDir[1] = sdy / slen;
                    suppressAimDir[2] = sdz / slen;
                    if (st.channelDiagLogsLeft > 0u && (nowMs - st.lastSuppressLogMs) >= 4000ull) {
                        --st.channelDiagLogsLeft;
                        st.lastSuppressLogMs = nowMs;
                        Core::Logger::Log("BOT_AI",
                                          "Bot[%zu] SUPPRESS_COVER dist=%.1fm target=(%.1f,%.1f,%.1f)",
                                          i + 1, dist3d, supPos[0], supPos[1], supPos[2]);
                        Core::Logger::Flush();
                    }
                }
            }
        }
        if (canSuppressCoverNow) {
            baseAimDir[0] = suppressAimDir[0];
            baseAimDir[1] = suppressAimDir[1];
            baseAimDir[2] = suppressAimDir[2];
        }

        // Flush-out Frag Grenade Trigger (Action 0x12) when enemy holds stationary behind cover
        bool justStartedGrenade = false;
        float grenadeAimDir[3]{ baseAimDir[0], baseAimDir[1], baseAimDir[2] };
        if (cfg.botAllowGrenades &&
            !isDesignatedHacker &&
            !grenadeInFlight && !swapInFlight && !crossingInFlight && !wantInteractNow && !waitingForBusyLadder &&
            !st.inNativeCover && !botInEnemyBase && !targetInEnemyBase &&
            (st.combatState != CombatState::Reloading) &&
            sinceArmedMs >= 5000ull &&
            (bot.team == 1u || bot.team == 2u) &&
            nowMs >= st.grenadeCooldownUntilMs &&
            nowMs >= g_teamGrenadeCooldownUntilMs[bot.team] &&
            hasTargetPos && (!canPerceiveNow || targetInCoverNow) && st.hasLastKnownTarget &&
            st.targetCampSec >= cfg.botGrenadeFlushSec &&
            dist3d >= 8.0f && dist3d <= 30.0f) {
            bool friendlyNearBlast = false;
            for (size_t k = 0; k < clampedCount; ++k) {
                if (bots[k].team != bot.team || !bots[k].entity) continue;
                float aPos[3]{};
                if (!SehReadEntityPos(bots[k].entity, aiBase, aPos)) continue;
                const float fdx = aPos[0] - st.lastKnownTargetPos[0];
                const float fdy = aPos[1] - st.lastKnownTargetPos[1];
                if ((fdx * fdx + fdy * fdy) <= (6.5f * 6.5f)) {
                    friendlyNearBlast = true;
                    break;
                }
            }
            if (!friendlyNearBlast && localPlayerEnt && localTeam == bot.team && ValidatePlayerEntity(localPlayerEnt, aiBase)) {
                float pPos[3]{};
                if (SehReadEntityPos(localPlayerEnt, aiBase, pPos)) {
                    const float pdx = pPos[0] - st.lastKnownTargetPos[0];
                    const float pdy = pPos[1] - st.lastKnownTargetPos[1];
                    if ((pdx * pdx + pdy * pdy) <= (6.5f * 6.5f)) {
                        friendlyNearBlast = true;
                    }
                }
            }
            if (!friendlyNearBlast) {
                ReleaseTriggerForState(st, aiBase, ent);
                st.grenadeCooldownUntilMs = nowMs + static_cast<ULONGLONG>(cfg.botGrenadeCooldownSec * 1000.0f);
                uint16_t gH = 0u;
                uint32_t gType = 0u, gExc = 0u;
                if (SehStartThrowGrenade(aiBase, ent, &gH, &gType, &gExc)) {
                    const float campVal = st.targetCampSec;
                    st.grenadeStartMs = nowMs;
                    g_teamGrenadeCooldownUntilMs[bot.team] = nowMs + 10000ull;
                    st.targetCampSec = 0.0f;
                    justStartedGrenade = true;
                    const float gdx = st.lastKnownTargetPos[0] - botPos[0];
                    const float gdy = st.lastKnownTargetPos[1] - botPos[1];
                    const float g2d = std::sqrt(gdx * gdx + gdy * gdy);
                    if (g2d > 0.1f) {
                        const float arcZ = 0.22f + std::clamp((g2d - 10.0f) * 0.015f, 0.0f, 0.28f);
                        const float normLen = std::sqrt(1.0f + arcZ * arcZ);
                        grenadeAimDir[0] = (gdx / g2d) / normLen;
                        grenadeAimDir[1] = (gdy / g2d) / normLen;
                        grenadeAimDir[2] = arcZ / normLen;
                    }
                    if (st.channelDiagLogsLeft > 0u) {
                        --st.channelDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] GRENADE_THROW act=0x12 h=0x%04X type=%u dist=%.1fm campSec=%.1f exc=0x%08X",
                            i + 1, static_cast<uint32_t>(gH), gType, dist3d, campVal, gExc);
                        Core::Logger::Flush();
                    }
                } else {
                    if (gH == 0u && !st.loggedGrenadeEmpty) {
                        st.loggedGrenadeEmpty = true;
                        st.grenadeCooldownUntilMs = nowMs + 30000ull;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] GRENADE_EMPTY vt298 returned h=0 (no grenade handle in loadout)",
                            i + 1);
                        Core::Logger::Flush();
                    }
                }
            }
        }

        const bool canEngageOrSuppressNow = canPerceiveNow || canSuppressCoverNow;
        bool allowFireThisTick = !crossingInFlight && !wantInteractNow && !grenadeInFlight && !justStartedGrenade && !swapInFlight &&
                                 canEngageOrSuppressNow && (st.tacState != TacticalState::InCoverHidden);

        const bool needGrenadeEvade =
            (nearestHazardIdx >= 0) && (nearestHazardDistSq < (5.5f * 5.5f)) &&
            !crossingInFlight && !wantInteractNow && !waitingForBusyLadder;

        if (crossingInFlight || wantInteractNow || waitingForBusyLadder || grenadeInFlight || justStartedGrenade) {
            wantGait = MoveGait::Idle;
            speed01 = 0.0f;
        } else if (needGrenadeEvade && cfg.botAllowMove && sinceArmedMs >= 900ull) {
            leaveNativeCoverIfActive("grenade_evade");
            st.hasCover = false;
            st.coverId = 0xFFFFFFFFu;
            const float edx = botPos[0] - g_thrownHazards[nearestHazardIdx].pos[0];
            const float edy = botPos[1] - g_thrownHazards[nearestHazardIdx].pos[1];
            const float elen = std::sqrt(edx * edx + edy * edy);
            if (elen > 0.05f) {
                moveDir[0] = edx / elen;
                moveDir[1] = edy / elen;
            } else {
                moveDir[0] = 1.0f;
                moveDir[1] = 0.0f;
            }
            wantGait = cfg.botAllowSprint ? MoveGait::Sprint : MoveGait::Walk;
            speed01 = 1.0f;
        } else if (botInEnemyBase && cfg.botAllowMove && sinceArmedMs >= 900ull) {
            // Forced retreat out of enemy home base No-Go Zone toward midfield/objective
            leaveNativeCoverIfActive("enemy_base_leash");
            st.hasCover = false;
            st.coverId = 0xFFFFFFFFu;
            st.hasPatrolGoal = false;
            if (st.tacState == TacticalState::InCoverHidden ||
                st.tacState == TacticalState::CoverBlindFire ||
                st.tacState == TacticalState::CoverAdsFire ||
                st.tacState == TacticalState::MoveToCover) {
                st.tacState = TacticalState::EngageOpen;
            }
            float retreatGoal[3]{};
            GetMidfieldAnchor(bot.team, myObj, st.initPos, retreatGoal);
            ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                  botPos, retreatGoal, cfg.botUseNavMesh, nowMs, dt, moveDir);
            if (cfg.botAllowSprint && st.combatState != CombatState::Reloading) {
                wantGait = MoveGait::Sprint;
                speed01 = 1.0f;
            } else {
                wantGait = MoveGait::Walk;
                speed01 = 0.85f;
            }
            if (st.baseLeashLogsLeft > 0u) {
                --st.baseLeashLogsLeft;
                Core::Logger::Log(
                    "BOT_AI",
                    "Bot[%zu] BASE_LEASH retreat from (%.1f,%.1f) -> (%.1f,%.1f)",
                    i + 1, botPos[0], botPos[1], retreatGoal[0], retreatGoal[1]);
                Core::Logger::Flush();
            }
        } else if (cfg.botAllowMove && sinceArmedMs >= 900ull) {
            if (st.tacState == TacticalState::Patrol) {
                if (cfg.botAllowPatrol) {
                    if (myObj.valid) {
                        const bool shouldHoldForHack =
                            isDesignatedHacker && !myObj.usableLocked &&
                            (nowMs >= st.interactCooldownUntilMs) &&
                            (myObj.currentUserHandle == 0u || myObj.currentUserHandle == botHandle);
                        if (shouldHoldForHack) {
                            st.patrolGoalPos[0] = myObj.pos[0];
                            st.patrolGoalPos[1] = myObj.pos[1];
                            st.patrolGoalPos[2] = myObj.pos[2];
                            st.hasPatrolGoal = true;
                        } else {
                            bool needObjPerim = !st.hasPatrolGoal || (st.tacTimerSec <= 0.0f) || (st.stuckTimerSec >= 1.2f) ||
                                                (st.consecStuckCount >= 2u) || (st.navFailCount >= 1u);
                            if (st.hasPatrolGoal) {
                                const float odgX = st.patrolGoalPos[0] - myObj.pos[0];
                                const float odgY = st.patrolGoalPos[1] - myObj.pos[1];
                                const float goalOffObj = std::sqrt(odgX * odgX + odgY * odgY);
                                if (goalOffObj > 15.0f || IsPosInEnemyBaseZone(bot.team, st.patrolGoalPos, &myObj)) {
                                    needObjPerim = true;
                                } else {
                                    const float pdx = st.patrolGoalPos[0] - botPos[0];
                                    const float pdy = st.patrolGoalPos[1] - botPos[1];
                                    if ((pdx * pdx + pdy * pdy) < (2.0f * 2.0f)) {
                                        needObjPerim = true;
                                    }
                                }
                            }
                            if (needObjPerim) {
                                if (st.navFailCount >= 1u) {
                                    // Ring point landed off-NavMesh: snap back to guaranteed-walkable objective anchor
                                    const float ang = static_cast<float>(i) * 1.15f;
                                    st.patrolGoalPos[0] = myObj.pos[0] + std::cos(ang) * 1.5f;
                                    st.patrolGoalPos[1] = myObj.pos[1] + std::sin(ang) * 1.5f;
                                    st.patrolGoalPos[2] = myObj.pos[2];
                                    st.navFailCount = 0u;
                                    st.consecStuckCount = 0u;
                                    st.hasNavGoal = false;
                                } else {
                                    const float stuckRot = (st.consecStuckCount >= 2u) ? 2.15f : 0.0f;
                                    if (st.consecStuckCount >= 2u) {
                                        st.consecStuckCount = 0u;
                                        st.hasNavGoal = false;
                                    }
                                    const float ang = static_cast<float>(i) * 1.15f + stuckRot + NextRandSigned(st.prngState) * 0.45f;
                                    const float ring = 6.5f + static_cast<float>(i % 4u) * 1.8f;
                                    st.patrolGoalPos[0] = myObj.pos[0] + std::cos(ang) * ring;
                                    st.patrolGoalPos[1] = myObj.pos[1] + std::sin(ang) * ring;
                                    st.patrolGoalPos[2] = myObj.pos[2];
                                }
                                if (IsPosInEnemyBaseZone(bot.team, st.patrolGoalPos, &myObj)) {
                                    st.patrolGoalPos[0] = myObj.pos[0];
                                    st.patrolGoalPos[1] = myObj.pos[1];
                                    st.patrolGoalPos[2] = myObj.pos[2];
                                }
                                st.hasPatrolGoal = true;
                                st.tacTimerSec = 5.5f;
                            }
                        }

                        const float pgdx = st.patrolGoalPos[0] - botPos[0];
                        const float pgdy = st.patrolGoalPos[1] - botPos[1];
                        const float patrolGoalDist = std::sqrt(pgdx * pgdx + pgdy * pgdy);
                        if (shouldHoldForHack && patrolGoalDist <= 0.75f) {
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                        } else {
                            ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                                  botPos, st.patrolGoalPos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                            if (cfg.botAllowSprint && !obstacleNear && patrolGoalDist > 4.5f && st.combatState != CombatState::Reloading) {
                                wantGait = MoveGait::Sprint;
                                speed01 = 1.0f;
                            } else {
                                wantGait = MoveGait::Walk;
                                speed01 = shouldHoldForHack ? std::clamp(patrolGoalDist * 0.55f, 0.45f, 0.80f) : 0.78f;
                            }
                        }
                    } else {
                        if (st.hasLastKnownTarget && IsPosInEnemyBaseZone(bot.team, st.lastKnownTargetPos, &myObj)) {
                            st.hasLastKnownTarget = false;
                        }
                        if (st.hasLastKnownTarget && (nowMs - st.lastSeenTargetMs) <= 10000ull) {
                            st.patrolGoalPos[0] = st.lastKnownTargetPos[0];
                            st.patrolGoalPos[1] = st.lastKnownTargetPos[1];
                            st.patrolGoalPos[2] = st.lastKnownTargetPos[2];
                            st.hasPatrolGoal = true;
                            const float ldx = st.lastKnownTargetPos[0] - botPos[0];
                            const float ldy = st.lastKnownTargetPos[1] - botPos[1];
                            if ((ldx * ldx + ldy * ldy) < (2.0f * 2.0f)) {
                                st.hasLastKnownTarget = false;
                                st.hasPatrolGoal = false;
                            }
                        }

                        bool needNewPatrol = !st.hasPatrolGoal || (st.tacTimerSec <= 0.0f) ||
                                             (st.navFailCount >= 1u) || (st.consecStuckCount >= 2u) ||
                                             (st.detourTimerSec > 0.0f && st.navWaypointCount == 0u) ||
                                             (st.hasPatrolGoal && IsPosInEnemyBaseZone(bot.team, st.patrolGoalPos, &myObj));
                        if (st.hasPatrolGoal) {
                            const float pdx = st.patrolGoalPos[0] - botPos[0];
                            const float pdy = st.patrolGoalPos[1] - botPos[1];
                            if ((pdx * pdx + pdy * pdy) < (2.0f * 2.0f)) {
                                needNewPatrol = true;
                            }
                        }
                        if (needNewPatrol) {
                            const bool recoveredFromNavFail = (st.navFailCount >= 1u || st.consecStuckCount >= 2u);
                            st.navFailCount = 0u;
                            st.consecStuckCount = 0u;
                            float chosenAngle = NextRandSigned(st.prngState) * 3.1415926f;
                            float stepDist = 14.0f + 6.0f * NextRand01(st.prngState);
                            if (!recoveredFromNavFail && hasTargetPos && !targetInEnemyBase && dist2d > 8.0f) {
                                const float toEnemyYaw = std::atan2(dy, dx);
                                chosenAngle = toEnemyYaw + NextRandSigned(st.prngState) * 0.610865f; // +-35 deg flank/converge
                                stepDist = std::min(24.0f, std::max(12.0f, dist2d * 0.70f));
                            } else {
                                float midAnchor[3]{};
                                GetMidfieldAnchor(bot.team, myObj, botPos, midAnchor);
                                const float mdx = midAnchor[0] - botPos[0];
                                const float mdy = midAnchor[1] - botPos[1];
                                if ((mdx * mdx + mdy * mdy) > (8.0f * 8.0f)) {
                                    chosenAngle = std::atan2(mdy, mdx) + NextRandSigned(st.prngState) * 0.55f;
                                }
                            }
                            if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                                for (int attempt = 0; attempt < 4; ++attempt) {
                                    const float testAng = (attempt == 0)
                                        ? chosenAngle
                                        : (chosenAngle + static_cast<float>(attempt) * 1.15f);
                                    const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                    const float rEnd[3]{
                                        rStart[0] + std::cos(testAng) * 3.5f,
                                        rStart[1] + std::sin(testAng) * 3.5f,
                                        rStart[2]
                                    };
                                    bool clearFwd = true;
                                    uint32_t hits = 0, handle = 0, rayExc = 0;
                                    if (SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clearFwd, &hits, &handle, &rayExc) && clearFwd) {
                                        chosenAngle = testAng;
                                        break;
                                    }
                                }
                            }
                            float candGoal[3]{
                                botPos[0] + std::cos(chosenAngle) * stepDist,
                                botPos[1] + std::sin(chosenAngle) * stepDist,
                                botPos[2]
                            };
                            if (IsPosInEnemyBaseZone(bot.team, candGoal, &myObj)) {
                                GetMidfieldAnchor(bot.team, myObj, botPos, candGoal);
                            }
                            st.patrolGoalPos[0] = candGoal[0];
                            st.patrolGoalPos[1] = candGoal[1];
                            st.patrolGoalPos[2] = candGoal[2];
                            st.hasPatrolGoal = true;
                            st.tacTimerSec = 6.0f;
                        }

                        const float pgdx = st.patrolGoalPos[0] - botPos[0];
                        const float pgdy = st.patrolGoalPos[1] - botPos[1];
                        const float patrolGoalDist = std::sqrt(pgdx * pgdx + pgdy * pgdy);

                        ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                              botPos, st.patrolGoalPos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                        if (cfg.botAllowSprint && !obstacleNear && st.navWaypointCount > 0u && patrolGoalDist > 4.5f && st.combatState != CombatState::Reloading) {
                            wantGait = MoveGait::Sprint;
                            speed01 = 1.0f;
                        } else {
                            wantGait = MoveGait::Walk;
                            speed01 = 0.78f;
                        }
                    }
                }
            } else if (st.tacState == TacticalState::MoveToCover) {
                const float cdx = st.coverStandPos[0] - botPos[0];
                const float cdy = st.coverStandPos[1] - botPos[1];
                const float coverDist = std::sqrt(cdx * cdx + cdy * cdy);
                if (coverDist <= 0.85f) {
                    const float seatX = st.coverStandPos[0] - st.coverOutNormal[0] * 0.06f;
                    const float seatY = st.coverStandPos[1] - st.coverOutNormal[1] * 0.06f;
                    const float sdx = seatX - botPos[0];
                    const float sdy = seatY - botPos[1];
                    const float sDist = std::sqrt(sdx * sdx + sdy * sdy);
                    if (sDist > 1e-4f) {
                        moveDir[0] = sdx / sDist;
                        moveDir[1] = sdy / sDist;
                    } else {
                        moveDir[0] = -st.coverOutNormal[0];
                        moveDir[1] = -st.coverOutNormal[1];
                    }
                    moveDir[2] = 0.0f;
                    wantGait = MoveGait::Walk;
                    speed01 = std::clamp(coverDist * 0.72f, 0.42f, 0.85f);
                } else if (coverDist <= 1.60f && coverDist > 1e-4f) {
                    moveDir[0] = cdx / coverDist;
                    moveDir[1] = cdy / coverDist;
                    moveDir[2] = 0.0f;
                    wantGait = MoveGait::Walk;
                    speed01 = std::clamp(coverDist * 0.70f, 0.52f, 0.92f);
                } else {
                    ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                          botPos, st.coverStandPos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                    if (cfg.botAllowSprint && !obstacleNear && st.combatState != CombatState::Reloading && coverDist > 2.2f) {
                        wantGait = MoveGait::Sprint;
                        speed01 = 1.0f;
                    } else {
                        wantGait = MoveGait::Walk;
                        speed01 = 0.85f;
                    }
                }
            } else if (st.tacState == TacticalState::InCoverHidden ||
                       st.tacState == TacticalState::CoverBlindFire ||
                       st.tacState == TacticalState::CoverAdsFire) {
                // Action 0x87 owns native cover seating/lean; never walk out of cover
                wantGait = MoveGait::Idle;
                speed01 = 0.0f;
            } else {
                // EngageOpen
                if (hasTargetPos && dist2d > 0.05f) {
                    st.strafeTimerSec += dt;
                    if (st.strafeTimerSec >= st.strafeFlipSec) {
                        st.strafeTimerSec = 0.0f;
                        st.strafeDir = -st.strafeDir;
                        st.strafeFlipSec = 2.6f + 1.6f * NextRand01(st.prngState);
                    }
                    const float fx = dx / dist2d;
                    const float fy = dy / dist2d;
                    const float rx = -fy * static_cast<float>(st.strafeDir);
                    const float ry =  fx * static_cast<float>(st.strafeDir);
                    const float cqbHoldDist = (std::max)(classPrefMinDist * 0.65f, 7.0f);

                    if (targetInEnemyBase) {
                        // Do not rush/chase inside enemy base spawn perimeter; hold outside and engage from range
                        if (canPerceiveNow) {
                            const float stepCheck[3]{ botPos[0] + rx * 2.5f, botPos[1] + ry * 2.5f, botPos[2] };
                            if (!IsPosInEnemyBaseZone(bot.team, stepCheck, &myObj)) {
                                moveDir[0] = rx;
                                moveDir[1] = ry;
                                wantGait = MoveGait::Walk;
                                speed01 = 0.48f;
                            } else {
                                wantGait = MoveGait::Idle;
                                speed01 = 0.0f;
                            }
                        } else {
                            st.tacState = TacticalState::Patrol;
                            st.hasPatrolGoal = false;
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                        }
                    } else if (dist3d < 2.8f) {
                        // Point-blank CQB anti-circling: backpedal + lateral offset (never walk forward into chest-to-chest spin)
                        float bx = -fx * 0.85f + rx * 0.52f;
                        float by = -fy * 0.85f + ry * 0.52f;
                        const float blen = std::sqrt(bx * bx + by * by);
                        if (blen > 1e-4f) {
                            bx /= blen;
                            by /= blen;
                        }
                        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                            auto dirClear = [&](float cx, float cy) -> bool {
                                const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                const float rEnd[3]{ rStart[0] + cx * 1.8f, rStart[1] + cy * 1.8f, rStart[2] };
                                bool clearRay = true;
                                uint32_t hits = 0, handle = 0, rayExc = 0;
                                return !(SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clearRay, &hits, &handle, &rayExc) && !clearRay);
                            };
                            if (!dirClear(bx, by)) {
                                if (dirClear(rx, ry)) {
                                    bx = rx;
                                    by = ry;
                                } else {
                                    st.strafeDir = -st.strafeDir;
                                    bx = -rx;
                                    by = -ry;
                                }
                            }
                        }
                        moveDir[0] = bx;
                        moveDir[1] = by;
                        wantGait = MoveGait::Walk;
                        speed01 = 0.78f;
                    } else if (dist3d < cqbHoldDist) {
                        // Near-mid spacing: hold distance or slightly widen instead of spiraling inward
                        if (st.stuckTimerSec >= 0.45f) {
                            st.strafeDir = -st.strafeDir;
                            st.stuckTimerSec = 0.0f;
                        }
                        const float rx2 = -fy * static_cast<float>(st.strafeDir);
                        const float ry2 =  fx * static_cast<float>(st.strafeDir);
                        if (dist3d < 4.5f) {
                            moveDir[0] = -fx * 0.25f + rx2 * 0.96f;
                            moveDir[1] = -fy * 0.25f + ry2 * 0.96f;
                            speed01 = 0.72f;
                        } else {
                            moveDir[0] = rx2;
                            moveDir[1] = ry2;
                            speed01 = 0.68f;
                        }
                        const float mlen = std::sqrt(moveDir[0] * moveDir[0] + moveDir[1] * moveDir[1]);
                        if (mlen > 1e-4f) {
                            moveDir[0] /= mlen;
                            moveDir[1] /= mlen;
                        }
                        wantGait = MoveGait::Walk;
                    } else {
                        const bool shouldSprintCloseIn =
                            cfg.botAllowSprint &&
                            st.combatState != CombatState::BurstFire &&
                            st.combatState != CombatState::Reloading &&
                            (!canPerceiveNow || dist3d > (classPrefMinDist + 6.0f));
                        if (shouldSprintCloseIn) {
                            ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                                  botPos, targetBasePos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                            if (obstacleNear) {
                                wantGait = MoveGait::Walk;
                                speed01 = 0.78f;
                            } else {
                                wantGait = MoveGait::Sprint;
                                speed01 = 1.0f;
                            }
                        } else if (!canPerceiveNow || dist3d > (classPrefMinDist + 1.5f)) {
                            ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                                  botPos, targetBasePos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                            wantGait = MoveGait::Walk;
                            speed01 = 0.88f;
                        } else {
                            moveDir[0] = fx * 0.55f + rx * 0.83f;
                            moveDir[1] = fy * 0.55f + ry * 0.83f;
                            const float mlen = std::sqrt(moveDir[0] * moveDir[0] + moveDir[1] * moveDir[1]);
                            if (mlen > 1e-4f) {
                                moveDir[0] /= mlen;
                                moveDir[1] /= mlen;
                            }
                            wantGait = MoveGait::Walk;
                            speed01 = 0.78f;
                        }
                    }
                }
            }
        }

        // Smooth gait hysteresis: prevent 11ms Sprint <-> Walk thrashing that causes root-motion rubberband snaps
        if (!wantCoverSwap && wantGait == MoveGait::Sprint && st.activeGait == MoveGait::Walk && nowMs < st.gaitHoldUntilMs) {
            wantGait = MoveGait::Walk;
            if (speed01 > 0.82f) speed01 = 0.82f;
        }
        if ((wantGait == MoveGait::Sprint || wantGait == MoveGait::Walk) && wantGait != st.activeGait) {
            st.gaitHoldUntilMs = nowMs + 380ull;
        }

        const bool wantFreeRush = !wantCoverSwap && (wantGait == MoveGait::Sprint) && (speed01 > 0.50f);
        if (wantFreeRush || wantCoverSwap) {
            // Cannot fire or ADS while sprinting — drop out of rush first when closing into firing range
            allowFireThisTick = false;
        }

        if (speed01 > 0.01f) {
            bool skipSepForCoverSeat = false;
            if (st.tacState == TacticalState::MoveToCover && st.hasCover) {
                const float scdx = st.coverStandPos[0] - botPos[0];
                const float scdy = st.coverStandPos[1] - botPos[1];
                skipSepForCoverSeat = (scdx * scdx + scdy * scdy) <= (1.0f * 1.0f);
                if (skipSepForCoverSeat && hasLocalPlayerPos && localTeam == bot.team) {
                    const float pcdx = botPos[0] - localPlayerPos[0];
                    const float pcdy = botPos[1] - localPlayerPos[1];
                    if ((pcdx * pcdx + pcdy * pcdy) < (2.5f * 2.5f)) {
                        skipSepForCoverSeat = false;
                    }
                }
            }
            if (!wantInteractNow && !st.inNativeCover && !wantCoverSwap && !skipSepForCoverSeat) {
                const int selfPri =
                    (st.isInteractingObj ? 60 : (st.tacState != TacticalState::Patrol ? 30 : 10)) +
                    (16 - static_cast<int>(i));
                ApplyFriendlyAvoidanceAndYield(i, bot.team, selfPri, aiBase, isDx11, exeBase, botGao, bots, clampedCount, g_states,
                                               localPlayerEnt, localTeam, botPos, nowMs, st.yieldUntilMs,
                                               moveDir, speed01);
            }
        }
        if (speed01 > 0.25f && cfg.botAllowMove && !crossingInFlight && !wantInteractNow &&
            !st.inNativeCover && !waitingForBusyLadder && !grenadeInFlight && !justStartedGrenade &&
            isDx11 && exeBase != 0 && !g_losDisabledByErr &&
            (st.consecStuckCount >= 1u || st.stuckTimerSec >= 0.45f) &&
            nowMs >= st.crossingCooldownUntilMs &&
            (st.lastAutoVaultProbeMs == 0 || (nowMs - st.lastAutoVaultProbeMs) >= 350ull)) {
            st.lastAutoVaultProbeMs = nowMs;

            bool onStairsOrSlope = false;
            if (st.navWaypointCount > 0u && st.navWaypointIdx < st.navWaypointCount) {
                if (std::fabs(st.navWaypoints[st.navWaypointIdx].pos[2] - botPos[2]) > 0.32f) {
                    onStairsOrSlope = true;
                } else if (st.navWaypointIdx + 1u < st.navWaypointCount &&
                           std::fabs(st.navWaypoints[st.navWaypointIdx + 1u].pos[2] - botPos[2]) > 0.40f) {
                    onStairsOrSlope = true;
                } else if (st.navWaypointIdx > 0u &&
                           std::fabs(st.navWaypoints[st.navWaypointIdx].pos[2] -
                                     st.navWaypoints[st.navWaypointIdx - 1u].pos[2]) > 0.30f) {
                    onStairsOrSlope = true;
                }
            }
            if (!onStairsOrSlope && st.hasStuckRef &&
                std::fabs(botPos[2] - st.stuckRefPos[2]) > 0.16f) {
                onStairsOrSlope = true;
            }

            const float mvLen = std::sqrt(moveDir[0] * moveDir[0] + moveDir[1] * moveDir[1]);
            if (!onStairsOrSlope && mvLen > 0.10f) {
                const float vx = moveDir[0] / mvLen;
                const float vy = moveDir[1] / mvLen;
                const float rLowS[3]{ botPos[0], botPos[1], botPos[2] + 0.58f };
                const float rLowE[3]{ botPos[0] + vx * 1.25f, botPos[1] + vy * 1.25f, botPos[2] + 0.58f };
                const float rHiS[3]{ botPos[0], botPos[1], botPos[2] + 1.42f };
                const float rHiE[3]{ botPos[0] + vx * 1.75f, botPos[1] + vy * 1.75f, botPos[2] + 1.42f };
                const float rMidS[3]{ botPos[0] + vx * 0.65f, botPos[1] + vy * 0.65f, botPos[2] + 1.40f };
                const float rMidE[3]{ botPos[0] + vx * 0.65f, botPos[1] + vy * 0.65f, botPos[2] + 0.30f };
                const float rAirS[3]{ botPos[0] + vx * 1.55f, botPos[1] + vy * 1.55f, botPos[2] + 1.40f };
                const float rAirE[3]{ botPos[0] + vx * 1.55f, botPos[1] + vy * 1.55f, botPos[2] + 0.38f };
                const float rFlrS[3]{ botPos[0] + vx * 1.55f, botPos[1] + vy * 1.55f, botPos[2] + 0.38f };
                const float rFlrE[3]{ botPos[0] + vx * 1.55f, botPos[1] + vy * 1.55f, botPos[2] - 0.85f };
                bool clrLow = true, clrHigh = false, clrMidTop = true, clrFarAir = false, clrFloor = true;
                uint32_t h1 = 0, h2 = 0, h3 = 0, h4 = 0, h5 = 0, rh = 0, ex = 0;
                const bool ok1 = SehCheckLosDx11(exeBase, rLowS, rLowE, botGao, 0, &clrLow, &h1, &rh, &ex);
                const bool ok2 = (ok1 && !clrLow) ? SehCheckLosDx11(exeBase, rHiS, rHiE, botGao, 0, &clrHigh, &h2, &rh, &ex) : false;
                const bool ok3 = (ok2 && clrHigh) ? SehCheckLosDx11(exeBase, rMidS, rMidE, botGao, 0, &clrMidTop, &h3, &rh, &ex) : false;
                const bool ok4 = (ok3 && !clrMidTop) ? SehCheckLosDx11(exeBase, rAirS, rAirE, botGao, 0, &clrFarAir, &h4, &rh, &ex) : false;
                const bool ok5 = (ok4 && clrFarAir) ? SehCheckLosDx11(exeBase, rFlrS, rFlrE, botGao, 0, &clrFloor, &h5, &rh, &ex) : false;
                if (ok5 && !clrFloor) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    if (st.adsPostureActive || st.rushPostureActive || st.coverSwapPostureActive || st.crouchPostureActive) {
                        SehSyncBotPosture(ent, aiBase, false, false, false, nullptr, nullptr);
                        st.adsPostureActive = false;
                        st.crouchPostureActive = false;
                        st.rushPostureActive = false;
                        st.coverSwapPostureActive = false;
                        st.activeGait = MoveGait::Idle;
                    }
                    NavWaypoint28 wp0{};
                    wp0.pos[0] = botPos[0];
                    wp0.pos[1] = botPos[1];
                    wp0.pos[2] = botPos[2];
                    wp0.linkType = 7u;
                    NavWaypoint28 wp1{};
                    wp1.pos[0] = botPos[0] + vx * 0.65f;
                    wp1.pos[1] = botPos[1] + vy * 0.65f;
                    wp1.pos[2] = botPos[2];
                    wp1.linkType = 5u;
                    NavWaypoint28 wp2{};
                    wp2.pos[0] = botPos[0] + vx * 1.65f;
                    wp2.pos[1] = botPos[1] + vy * 1.65f;
                    wp2.pos[2] = botPos[2];
                    wp2.linkType = 7u;
                    uint16_t crossType = 0xFFFFu;
                    uint16_t steepleId = 0xFFFFu;
                    uint32_t vaultExc = 0u;
                    if (SehTriggerNativeNavCrossing(aiBase, ent, wp0, wp1, wp2, &crossType, &steepleId, &vaultExc)) {
                        st.crossingActive = true;
                        st.ladderActive = false;
                        st.crossingStartMs = nowMs;
                        st.crossingCooldownUntilMs = nowMs + 2200ull;
                        st.moveStartMs = 0;
                        st.detourTimerSec = 0.0f;
                        st.hasNavGoal = false;
                        crossingInFlight = true;
                        speed01 = 0.0f;
                        wantGait = MoveGait::Idle;
                        if (st.crossingDiagLogsLeft > 0u) {
                            --st.crossingDiagLogsLeft;
                            Core::Logger::Log(
                                "BOT_AI",
                                "Bot[%zu] AUTO_VAULT(native) type=%u steeple=%u pos=(%.2f,%.2f,%.2f) dir=(%.2f,%.2f) exc=0x%08X",
                                i + 1, static_cast<uint32_t>(crossType), static_cast<uint32_t>(steepleId),
                                botPos[0], botPos[1], botPos[2], vx, vy, vaultExc);
                            Core::Logger::Flush();
                        }
                    } else {
                        st.crossingCooldownUntilMs = nowMs + 1200ull;
                    }
                }
            }
        }
        if (speed01 > 0.01f) {
            uint32_t oldCapFlags = 0;
            SehSetMoveDir(ent, aiBase, moveDir, speed01, &oldCapFlags);
            isMoving = (speed01 > 0.20f);
            if (st.moveStartMs == 0) {
                st.moveStartMs = nowMs;
            }
        } else if (!crossingInFlight && st.moveStartMs != 0) {
            SehStopMove(ent, aiBase);
            st.moveStartMs = 0;
        }

        // --- Aiming Vector (align forward when sprinting/patrolling, look toward threat in Combat/Cover; leave untouched in InCoverHidden/Crossing) ---
        if (crossingInFlight) {
            // Crossing/Vault/Landing actions own body yaw and posture while traversing.
        } else if (grenadeInFlight || justStartedGrenade) {
            SehSetAimPos(ent, aiBase, grenadeAimDir[0], grenadeAimDir[1], grenadeAimDir[2], 12.0f);
        } else if (st.inNativeCover && st.tacState == TacticalState::InCoverHidden) {
            SehAlignToCoverNormal(aiBase, ent, nullptr);
        } else {
            float aimTargetDir[3]{ 1.0f, 0.0f, 0.0f };
            if (wantInteractNow && myObj.valid) {
                const float hdx = myObj.pos[0] - botPos[0];
                const float hdy = myObj.pos[1] - botPos[1];
                const float hlen = std::sqrt(hdx * hdx + hdy * hdy);
                if (hlen > 0.05f) {
                    aimTargetDir[0] = hdx / hlen;
                    aimTargetDir[1] = hdy / hlen;
                    aimTargetDir[2] = -0.15f;
                } else if (hasFacing) {
                    aimTargetDir[0] = botFacing[0];
                    aimTargetDir[1] = botFacing[1];
                    aimTargetDir[2] = botFacing[2];
                }
            } else if ((wantFreeRush || wantCoverSwap || (!allowFireThisTick && st.tacState == TacticalState::Patrol)) && speed01 > 0.01f) {
                aimTargetDir[0] = moveDir[0];
                aimTargetDir[1] = moveDir[1];
                aimTargetDir[2] = 0.0f;
            } else if (hasTargetPos) {
                st.swayPhase += dt;
                const float swayYawRad   = 0.010f * std::sin(st.swayPhase * 1.9f);
                const float swayPitchRad = 0.007f * std::cos(st.swayPhase * 2.7f);
                const float cyS = std::cos(swayYawRad);
                const float syS = std::sin(swayYawRad);
                aimTargetDir[0] = baseAimDir[0] * cyS - baseAimDir[1] * syS;
                aimTargetDir[1] = baseAimDir[0] * syS + baseAimDir[1] * cyS;
                aimTargetDir[2] = baseAimDir[2] + swayPitchRad;
                const float dlen = std::sqrt(aimTargetDir[0] * aimTargetDir[0] + aimTargetDir[1] * aimTargetDir[1] + aimTargetDir[2] * aimTargetDir[2]);
                if (dlen > 1e-4f) {
                    aimTargetDir[0] /= dlen;
                    aimTargetDir[1] /= dlen;
                    aimTargetDir[2] /= dlen;
                }
            } else if (hasFacing) {
                aimTargetDir[0] = botFacing[0];
                aimTargetDir[1] = botFacing[1];
                aimTargetDir[2] = botFacing[2];
            }

            if (!st.hasSmoothedAim) {
                if (hasFacing) {
                    const float fLen = std::sqrt(botFacing[0] * botFacing[0] + botFacing[1] * botFacing[1] + botFacing[2] * botFacing[2]);
                    if (fLen > 1e-4f) {
                        st.smoothAimDir[0] = botFacing[0] / fLen;
                        st.smoothAimDir[1] = botFacing[1] / fLen;
                        st.smoothAimDir[2] = botFacing[2] / fLen;
                    } else {
                        st.smoothAimDir[0] = aimTargetDir[0];
                        st.smoothAimDir[1] = aimTargetDir[1];
                        st.smoothAimDir[2] = aimTargetDir[2];
                    }
                } else {
                    st.smoothAimDir[0] = aimTargetDir[0];
                    st.smoothAimDir[1] = aimTargetDir[1];
                    st.smoothAimDir[2] = aimTargetDir[2];
                }
                st.hasSmoothedAim = true;
            } else {
                const float effectiveTurnDeg = (hasTargetPos && canPerceiveNow && dist3d <= 12.0f)
                    ? (std::max)(cfg.botAimTurnRateDegSec, 480.0f)
                    : cfg.botAimTurnRateDegSec;
                const float maxStepRad = (effectiveTurnDeg * 0.0174532925f) * dt;
                float nextDir[3]{};
                SlewDirection(st.smoothAimDir, aimTargetDir, maxStepRad, nextDir);
                st.smoothAimDir[0] = nextDir[0];
                st.smoothAimDir[1] = nextDir[1];
                st.smoothAimDir[2] = nextDir[2];
            }

            SehSetAimPos(ent, aiBase, st.smoothAimDir[0], st.smoothAimDir[1], st.smoothAimDir[2],
                         st.inNativeCover ? 10.0f : 6.0f);
        }

        // --- Posture Sync (Free-Stance Only when NOT in Native Action 0x87 Cover, Action 0x46 Terminal Hack, or Action 0x10/0x11 Crossing) ---
        if (!crossingInFlight && !st.inNativeCover && !st.isInteractingObj) {
            const bool wantCrouch = wantInteractNow;
            const bool wantAds =
                !wantInteractNow && !wantFreeRush && !wantCoverSwap && !wantCrouch &&
                (allowFireThisTick && (st.tacState == TacticalState::EngageOpen)) &&
                (st.combatState != CombatState::Reloading);

            uint32_t cur2258 = 0, cur225C = 0, cur2260 = 0;
            Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask, cur2258);
            Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask2, cur225C);
            Core::SafeRead(ent + Game::PlayerOff::kPostureDesiredMask3, cur2260);
            const bool wantBaseStandBit = !wantCrouch;
            const bool hasAdsBit        = (cur2258 & 0x100u) != 0u;
            const bool hasCrouchBit     = (cur2258 & 0x02u) != 0u;
            const bool hasFreeRushBit   = (cur2258 & 0x4000u) != 0u;
            const bool hasCoverSwapBit  = (cur2258 & 0x8000u) != 0u;
            const bool hasBaseStandBit  = (cur2258 & 0x01u) != 0u;
            const uint32_t forbiddenMask = wantCoverSwap ? (0x08u | 0x800u | 0x1000u) : (0x08u | 0x800u | 0x1000u | 0x8000u);
            const bool hasForbiddenBit  =
                ((cur2258 & forbiddenMask) != 0u) ||
                (cur225C != 0u) || (cur2260 != 0u);

            if (wantAds != st.adsPostureActive || wantAds != hasAdsBit ||
                wantCrouch != st.crouchPostureActive || wantCrouch != hasCrouchBit ||
                wantFreeRush != st.rushPostureActive || wantFreeRush != hasFreeRushBit ||
                wantCoverSwap != st.coverSwapPostureActive || wantCoverSwap != hasCoverSwapBit ||
                wantBaseStandBit != hasBaseStandBit || hasForbiddenBit ||
                wantGait != st.activeGait) {
                uint32_t out2258 = 0, postExc = 0;
                if (SehSyncBotPosture(ent, aiBase, wantAds, wantCrouch, wantFreeRush, &out2258, &postExc, wantCoverSwap)) {
                    const bool postureChanged =
                        (wantAds != st.adsPostureActive || wantCrouch != st.crouchPostureActive || wantCoverSwap != st.coverSwapPostureActive);
                    const bool gaitChanged = (wantGait != st.activeGait);
                    st.adsPostureActive = wantAds;
                    st.crouchPostureActive = wantCrouch;
                    st.rushPostureActive = wantFreeRush;
                    st.coverSwapPostureActive = wantCoverSwap;
                    st.activeGait = wantGait;
                    st.currentAimMode = (!wantFreeRush && !wantCoverSwap && wantAds) ? 1u : 0u;
                    if (gaitChanged && st.gaitDiagLogsLeft > 0u && wantGait != MoveGait::Idle) {
                        --st.gaitDiagLogsLeft;
                        const char* gaitName = wantCoverSwap ? "COVER_SWAP" : ((wantGait == MoveGait::Sprint) ? "SPRINT" : "WALK");
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] GAIT -> %s (cls=%u spd=%.2f 2258=0x%X tac=%u)",
                            i + 1, gaitName, static_cast<uint32_t>(bot.classId), speed01,
                            out2258, static_cast<uint32_t>(st.tacState));
                        Core::Logger::Flush();
                    }
                    if (postureChanged && st.tacState != TacticalState::EngageOpen && st.tacState != TacticalState::Patrol &&
                        st.coverDiagLogsLeft > 0u) {
                        --st.coverDiagLogsLeft;
                        Core::Logger::Log(
                            "BOT_AI",
                            "Bot[%zu] POSTURE_SYNC tac=%u high=%u crouch=%u ads=%u swap=%u aimMode=%u 2258=0x%X",
                            i + 1, static_cast<uint32_t>(st.tacState), static_cast<uint32_t>(st.coverIsHigh),
                            wantCrouch ? 1u : 0u, wantAds ? 1u : 0u, wantCoverSwap ? 1u : 0u,
                            static_cast<uint32_t>(st.currentAimMode), out2258);
                        Core::Logger::Flush();
                    }
                } else if (postExc != 0u) {
                    Core::Logger::Log("BOT_AI", "Bot[%zu] SehSyncBotPosture(ads=%u crouch=%u rush=%u swap=%u) exc=0x%08X",
                                      i + 1, wantAds ? 1u : 0u, wantCrouch ? 1u : 0u,
                                      wantFreeRush ? 1u : 0u, wantCoverSwap ? 1u : 0u, postExc);
                    Core::Logger::Flush();
                }
            }
        }

        // HookPlayerVf19 -> AI_EntityHuman::UpdateLocal (0x10150FB0) already ticks cPlayerLocomotionCtrl
        // and kPlayerUpdateLocomotion (0x10162410) once per frame; do not double-tick here at 2x speed.
        const bool locoOk = true;

        if (st.moveStartMs != 0) {
            const ULONGLONG moveElapsed = nowMs - st.moveStartMs;
            if (!st.loggedMoveDiag && moveElapsed >= 2000ull) {
                st.loggedMoveDiag = true;
                LogMoveDiag("MOVE_DIAG", i, st, ent, aiBase, st.initPos, botPos, locoOk);
            } else if (!st.loggedLateMoveDiag && moveElapsed >= 5000ull) {
                st.loggedLateMoveDiag = true;
                const float mdx = botPos[0] - st.initPos[0];
                const float mdy = botPos[1] - st.initPos[1];
                const float mdz = botPos[2] - st.initPos[2];
                const float moved = std::sqrt(mdx * mdx + mdy * mdy + mdz * mdz);
                if (moved < 0.20f) {
                    LogMoveDiag("MOVE_DIAG_5S", i, st, ent, aiBase, st.initPos, botPos, locoOk);
                }
            }
        }

        float fireOrigin[3]{ botEyePos[0], botEyePos[1], botEyePos[2] };
        if (inCoverFirePose) {
            if (st.coverPeekPreferCorner) {
                const float rightX = -st.coverOutNormal[1];
                const float rightY =  st.coverOutNormal[0];
                const float sideF  = static_cast<float>(st.coverSlideSign);
                fireOrigin[0] = botPos[0] + rightX * sideF * 0.72f - st.coverOutNormal[0] * 0.15f;
                fireOrigin[1] = botPos[1] + rightY * sideF * 0.72f - st.coverOutNormal[1] * 0.15f;
                fireOrigin[2] = botPos[2] + ((st.coverIsHigh != 0u) ? 1.45f : 1.05f);
            } else {
                fireOrigin[0] = botPos[0] - st.coverOutNormal[0] * 0.15f;
                fireOrigin[1] = botPos[1] - st.coverOutNormal[1] * 0.15f;
                fireOrigin[2] = (std::max)(botEyePos[2], botPos[2] + 1.48f);
            }
        }
        const float muzzleFwd = (hasTargetPos && dist3d < 3.5f)
            ? (std::min)(0.50f, (std::max)(0.12f, dist3d * 0.20f))
            : 0.50f;
        const float muzzlePos[3]{
            fireOrigin[0] + st.smoothAimDir[0] * muzzleFwd,
            fireOrigin[1] + st.smoothAimDir[1] * muzzleFwd,
            fireOrigin[2] + st.smoothAimDir[2] * muzzleFwd
        };

        // --- M2.2 & M3.1: Combat Acquiring / Burst Fire / Native Reload ---
        st.stateTimerSec -= dt;

        if (!allowFireThisTick || !cfg.botAllowFire || sinceArmedMs < 1800ull || dist3d > effectiveEngageRange) {
            if (st.triggerHeld) {
                ReleaseTriggerForState(st, aiBase, ent);
            }
            if (st.combatState == CombatState::Reloading && st.stateTimerSec <= 0.0f) {
                uint16_t postMag = 0, postRes = 0;
                Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, postMag);
                Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, postRes);
                if (postMag == 0u) {
                    if (SehRefillWeaponMag(wpn, &postMag, &postRes)) {
                        ++st.reloadsDone;
                        Core::Logger::Log("BOT_AI", "Bot[%zu] reload complete #%u (cover/patrol fallback mag=%u res=%u).",
                                          i + 1, st.reloadsDone,
                                          static_cast<uint32_t>(postMag), static_cast<uint32_t>(postRes));
                        Core::Logger::Flush();
                    }
                } else {
                    ++st.reloadsDone;
                    Core::Logger::Log("BOT_AI", "Bot[%zu] reload complete #%u (cover/patrol anim mag=%u res=%u).",
                                      i + 1, st.reloadsDone,
                                      static_cast<uint32_t>(postMag), static_cast<uint32_t>(postRes));
                    Core::Logger::Flush();
                }
                st.combatState = CombatState::BurstPause;
                st.stateTimerSec = 0.25f;
                st.firstBurstAfterAcquire = true;
            } else if (!inCombatAwareness && st.combatState != CombatState::Reloading) {
                st.combatState = CombatState::Idle;
                st.firstBurstAfterAcquire = true;
                if (cfg.botAllowWeaponSwap && !swapInFlight && !grenadeInFlight && !crossingInFlight &&
                    !st.inNativeCover && !wantInteractNow && sinceArmedMs >= 3000ull &&
                    nowMs >= st.weaponSwapCooldownUntilMs) {
                    uint32_t curSlot = 0u;
                    if (Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, curSlot) && curSlot == 1u) {
                        uint32_t swExc = 0u;
                        st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                        if (SehStartWeaponSwap(aiBase, ent, &swExc) && st.channelDiagLogsLeft > 0u) {
                            --st.channelDiagLogsLeft;
                            Core::Logger::Log("BOT_AI", "Bot[%zu] WPN_SWAP secondary->primary exc=0x%08X",
                                              i + 1, swExc);
                            Core::Logger::Flush();
                        }
                    }
                }
            }
            continue;
        }

        uint16_t magAmmo = 0;
        Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, magAmmo);

        if (magAmmo == 0u && st.combatState != CombatState::Reloading) {
            if (st.triggerHeld) {
                ReleaseTriggerForState(st, aiBase, ent);
            }
            uint16_t resAmmo = 0;
            Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, resAmmo);
            uint32_t curSlot = 0u;
            Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, curSlot);
            bool swappedToSecondary = false;
            if (cfg.botAllowWeaponSwap && curSlot == 0u && canPerceiveNow && dist3d < 14.0f &&
                !st.inNativeCover && !swapInFlight && nowMs >= st.weaponSwapCooldownUntilMs) {
                uint32_t swExc = 0u;
                st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                if (SehStartWeaponSwap(aiBase, ent, &swExc)) {
                    swappedToSecondary = true;
                    st.combatState = CombatState::BurstPause;
                    st.stateTimerSec = 1.05f;
                    st.firstBurstAfterAcquire = true;
                    if (st.channelDiagLogsLeft > 0u) {
                        --st.channelDiagLogsLeft;
                        Core::Logger::Log("BOT_AI",
                                          "Bot[%zu] WPN_SWAP primary->secondary (empty CQB dist=%.1fm exc=0x%08X)",
                                          i + 1, dist3d, swExc);
                        Core::Logger::Flush();
                    }
                }
            }
            if (!swappedToSecondary) {
                if (resAmmo == 0u) {
                    st.combatState = CombatState::Idle;
                    if (!st.loggedOutOfAmmo) {
                        st.loggedOutOfAmmo = true;
                        Core::Logger::Log("BOT_AI", "Bot[%zu] out of ammo (mag=0 res=0).", i + 1);
                        Core::Logger::Flush();
                    }
                    continue;
                }
                if (st.inNativeCover) {
                    if (st.coverActivePeekMode != 0u) {
                        const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                        SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, st.coverPeekPreferCorner, 0u, nullptr, nullptr, nullptr);
                        st.coverActivePeekMode = 0u;
                        st.currentAimMode = 0u;
                        st.tacState = TacticalState::InCoverHidden;
                        st.tacTimerSec = cfg.botReloadSec;
                    }
                } else if (st.adsPostureActive || st.currentAimMode != 0u) {
                    uint32_t exc = 0;
                    const bool reloadCrouch = (st.tacState == TacticalState::InCoverHidden);
                    if (SehSyncBotPosture(ent, aiBase, false, reloadCrouch, false, nullptr, &exc)) {
                        st.adsPostureActive = false;
                        st.crouchPostureActive = reloadCrouch;
                        st.rushPostureActive = false;
                        st.currentAimMode = 0u;
                    }
                }
                st.nativeReloadTriggered = SehStartReload(ent, aiBase);
                st.combatState = CombatState::Reloading;
                st.stateTimerSec = cfg.botReloadSec;
                Core::Logger::Log("BOT_AI", "Bot[%zu] mag=0 res=%u -> reloading (%.2fs nativeReload=%u)...",
                                  i + 1, static_cast<uint32_t>(resAmmo), cfg.botReloadSec,
                                  st.nativeReloadTriggered ? 1u : 0u);
                Core::Logger::Flush();
            }
        }

        uint16_t targetHandle = 0;
        Core::SafeRead(targetEnt + Game::EntityOff::kHandle, targetHandle);

        switch (st.combatState) {
            case CombatState::Idle:
                if (canEngageOrSuppressNow) {
                    const float cqbReact = (dist3d <= 10.0f) ? (std::min)(cfg.botReactionSec, 0.06f) : cfg.botReactionSec;
                    st.combatState = CombatState::Acquiring;
                    st.stateTimerSec = recentlyDamaged ? 0.05f : cqbReact;
                    st.firstBurstAfterAcquire = true;
                }
                break;

            case CombatState::Acquiring:
                if (st.triggerHeld) {
                    ReleaseTriggerForState(st, aiBase, ent);
                }
                if (!canEngageOrSuppressNow) {
                    if (!hasRecentTarget) {
                        st.combatState = CombatState::Idle;
                    }
                    break;
                }
                if (st.stateTimerSec <= 0.0f) {
                    const float effectiveBurstSec = (dist3d <= 10.0f) ? (std::max)(cfg.botBurstSec, 0.85f) : cfg.botBurstSec;
                    st.combatState = CombatState::BurstFire;
                    st.stateTimerSec = effectiveBurstSec;
                    st.burstShots = 0;
                }
                break;

            case CombatState::Reloading:
                if (st.stateTimerSec <= 0.0f) {
                    uint16_t postMag = 0, postRes = 0;
                    Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, postMag);
                    Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, postRes);
                    if (postMag == 0u) {
                        if (SehRefillWeaponMag(wpn, &postMag, &postRes)) {
                            ++st.reloadsDone;
                            Core::Logger::Log("BOT_AI", "Bot[%zu] reload complete #%u (fallback refill mag=%u res=%u).",
                                              i + 1, st.reloadsDone,
                                              static_cast<uint32_t>(postMag), static_cast<uint32_t>(postRes));
                            Core::Logger::Flush();
                        }
                    } else {
                        ++st.reloadsDone;
                        Core::Logger::Log("BOT_AI", "Bot[%zu] reload complete #%u (native anim mag=%u res=%u).",
                                          i + 1, st.reloadsDone,
                                          static_cast<uint32_t>(postMag), static_cast<uint32_t>(postRes));
                        Core::Logger::Flush();
                    }
                    st.combatState = CombatState::BurstPause;
                    st.stateTimerSec = 0.25f;
                    st.firstBurstAfterAcquire = true;
                }
                break;

            case CombatState::BurstPause:
                if (st.triggerHeld) {
                    ReleaseTriggerForState(st, aiBase, ent);
                }
                if (st.stateTimerSec <= 0.0f) {
                    if (canEngageOrSuppressNow) {
                        const float effectiveBurstSec = (dist3d <= 10.0f) ? (std::max)(cfg.botBurstSec, 0.85f) : cfg.botBurstSec;
                        st.combatState = CombatState::BurstFire;
                        st.stateTimerSec = effectiveBurstSec;
                        st.burstShots = 0;
                    } else {
                        st.stateTimerSec = 0.15f;
                    }
                }
                break;

            case CombatState::BurstFire: {
                if (!canEngageOrSuppressNow) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    st.combatState = CombatState::BurstPause;
                    st.stateTimerSec = 0.22f;
                    break;
                }
                if (st.stateTimerSec <= 0.0f) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    st.firstBurstAfterAcquire = false;
                    st.combatState = CombatState::BurstPause;
                    const float effectivePauseSec = (dist3d <= 10.0f)
                        ? (std::min)(cfg.botBurstPauseSec * classBurstPauseMult, 0.18f)
                        : (cfg.botBurstPauseSec * classBurstPauseMult);
                    st.stateTimerSec = effectivePauseSec;
                    break;
                }

                const float aimAlignDot =
                    st.smoothAimDir[0] * baseAimDir[0] +
                    st.smoothAimDir[1] * baseAimDir[1] +
                    st.smoothAimDir[2] * baseAimDir[2];
                const float minFacingDot = (dist3d <= 6.0f) ? 0.78f : 0.86f;
                const float minAlignDot  = 0.965f;
                const bool coverNotReady = inCoverFirePose && (nowMs < st.coverPeekFireReadyMs);
                const bool facingBlocked = inCoverFirePose
                    ? (coverNotReady || (toEnemyDot < 0.42f) || (hasFacing && facingDot < 0.72f))
                    : (hasFacing && facingDot < minFacingDot);
                if (facingBlocked || aimAlignDot < minAlignDot) {
                    if (st.triggerHeld) {
                        ReleaseTriggerForState(st, aiBase, ent);
                    }
                    break;
                }

                float distSpreadMult = 1.0f;
                if (dist3d <= 8.0f) {
                    distSpreadMult = 0.45f;
                } else if (dist3d <= 18.0f) {
                    distSpreadMult = 0.45f + (dist3d - 8.0f) * (0.40f / 10.0f);
                } else if (dist3d <= 35.0f) {
                    distSpreadMult = 0.85f + (dist3d - 18.0f) * (0.30f / 17.0f);
                } else {
                    distSpreadMult = 1.20f;
                }

                const float burstRecoilDeg = (std::min)(static_cast<float>(st.burstShots) * 0.12f, 0.90f);
                const float movePenaltyDeg = isMoving ? ((dist3d <= 10.0f) ? 0.25f : 0.55f) : 0.0f;
                const float acquirePenaltyDeg = st.firstBurstAfterAcquire ? ((dist3d <= 10.0f) ? 0.20f : 0.45f) : 0.0f;
                const float suppressPenaltyDeg = canSuppressCoverNow ? 1.10f : 0.0f;
                const float blindSpreadMult = (st.tacState == TacticalState::CoverBlindFire) ? 1.85f : 1.0f;
                const float headPeekTightMult = (st.cachedAimAtHead && dist3d <= 16.0f) ? 0.70f : 1.0f;
                const float proneTightMult = (targetIsProne && dist3d <= 18.0f) ? 0.80f : 1.0f;
                const float totalSpreadDeg =
                    (cfg.botAimSpreadDeg * classSpreadMult * distSpreadMult + acquirePenaltyDeg + burstRecoilDeg + movePenaltyDeg + suppressPenaltyDeg) *
                    blindSpreadMult * headPeekTightMult * proneTightMult;

                float spreadAimDir[3]{};
                ApplyAngularSpread(st.smoothAimDir, totalSpreadDeg, st.prngState, spreadAimDir);
                const float rayDist = (dist3d > 30.0f) ? dist3d : 30.0f;
                const float spreadTargetPos[3]{
                    muzzlePos[0] + spreadAimDir[0] * rayDist,
                    muzzlePos[1] + spreadAimDir[1] * rayDist,
                    muzzlePos[2] + spreadAimDir[2] * rayDist
                };
                NativeFireParams fp{};
                BuildFireParams(wpn, muzzlePos, fireOrigin, spreadAimDir, spreadTargetPos, targetHandle, fp);

                uint8_t fired = 0;
                if (SehWeaponTrigger(wpn, aiBase, 1u, &fp, &fired)) {
                    st.triggerHeld = true;
                    if (fired) {
                        ++st.shotsFired;
                        ++st.burstShots;
                        const bool spawned = SehWeaponSpawnBullet(wpn, ent, aiBase, &fp);
                        if (spawned) {
                            ++st.bulletsSpawned;
                        }
                        if (st.shotsFired == 1u || (st.shotsFired % 5u) == 0u) {
                            float targetHp = 0.0f;
                            Core::SafeRead(targetEnt + Game::PlayerOff::kHealth2, targetHp);
                            Core::Logger::Log(
                                "BOT_AI",
                                "Bot[%zu] FIRE shots=%u spawned=%u totalBullets=%u dist=%.1fm mag=%u dot=%.2f align=%.3f spread=%.1f aimMode=%u tac=%u target=0x%08X targetHP=%.1f",
                                i + 1, st.shotsFired, spawned ? 1u : 0u, st.bulletsSpawned,
                                dist3d, static_cast<uint32_t>(magAmmo), facingDot, aimAlignDot,
                                totalSpreadDeg, static_cast<uint32_t>(st.currentAimMode),
                                static_cast<uint32_t>(st.tacState),
                                static_cast<uint32_t>(targetEnt), targetHp);
                            Core::Logger::Flush();
                        }
                    }
                }
                break;
            }
        }
    }
}

bool ProbeWorldRayClearDx11(uintptr_t exeBase,
                            const float startPos[3],
                            const float endPos[3],
                            bool* outClear) noexcept {
    if (!exeBase || g_losDisabledByErr || !startPos || !endPos || !outClear) {
        return false;
    }
    uint32_t hits = 0, handle = 0, exc = 0;
    return SehCheckLosDx11(exeBase, startPos, endPos, 0, 0, outClear, &hits, &handle, &exc);
}

} // namespace BotController
