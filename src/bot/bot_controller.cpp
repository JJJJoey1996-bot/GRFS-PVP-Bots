#include "bot/bot_controller.hpp"
#include "ai/brain_host.hpp"
#include "autotest/self_test.hpp"
#include "autotest/human_recorder.hpp"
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
    uint8_t     dryWeaponSlotMask = 0u;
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
    float       coneBloomDeg           = 0.0f;
    float       acquireErrorDeg        = 0.0f;
    ULONGLONG   lastFlinchMs           = 0;
    bool        hasLastTargetVelPos    = false;
    float       lastTargetVelPos[3]{};
    float       targetVelSmoothed[3]{};
    bool        nativeReloadTriggered = false;
    bool        firstBurstAfterAcquire = true;
    ULONGLONG   targetAcquireTimeMs    = 0;
    uint32_t    shotsOnCurrentAcquire  = 0;
    float       convergenceProgress    = 0.0f;
    float       convergenceAnchor[3]{};
    bool        hasConvergenceAnchor   = false;
    float       targetStationarySec    = 0.0f;
    bool        cachedHeadOnlyExposed  = false;
    ULONGLONG   lastLosClearMs         = 0;
    ULONGLONG   investigateUntilMs     = 0;
    ULONGLONG   investigateReadyMs     = 0;
    float       investigatePos[3]{};
    bool        hasInvestigatePos      = false;
    bool        acquiredFromRear       = false;
    float       peripheralDwellSec     = 0.0f;
    float       outOfAreaTimerSec      = 0.0f;
    bool        inOutOfAreaZone        = false;
    float       lastSafePos[3]{};
    bool        hasLastSafePos         = false;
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
    static constexpr uint32_t kOrbitRingCap = 16u;
    float       orbitRingX[kOrbitRingCap]{};
    float       orbitRingY[kOrbitRingCap]{};
    uint32_t    orbitRingHead          = 0u;
    uint32_t    orbitRingCount         = 0u;
    ULONGLONG   orbitLastSampleMs      = 0ull;
    float       trapAnchorPos[2]{};
    bool        hasTrapAnchor          = false;
    uint8_t     failedDirMask          = 0u;
    uint8_t     lastOrbitEscOct        = 0xFFu;
    float       lastGoodMoveDir[2]{};
    bool        hasLastGoodMoveDir     = false;
    float       badGoalPos[4][3]{};
    ULONGLONG   badGoalExpireMs[4]{};
    uint8_t     badGoalNextSlot        = 0;
    ULONGLONG   objAvoidUntilMs        = 0;
    float       detourTimerSec         = 0.0f;
    float       detourSign             = 1.0f;
    ULONGLONG   lastFeelerMs           = 0;
    float       feelerBiasYaw          = 0.0f;
    float       detourWorldDir[2]{};
    ULONGLONG   yieldUntilMs           = 0;
    ULONGLONG   yieldStartMs           = 0;
    ULONGLONG   yieldIgnoreUntilMs     = 0;
    float       tangleAnchorPos[2]{};
    bool        hasTangleAnchor        = false;
    float       tangleSec              = 0.0f;
    float       strafeBlockedSec       = 0.0f;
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
    uintptr_t   lastVisibleTargetEnt   = 0;
    float       lastVisibleTargetPos[3]{};
    ULONGLONG   lastVisibleTargetMs    = 0;
    bool        hadSightLastTick       = false;
    bool        lastVisibleTargetInCover = false;
    bool        lostSightThrowPending  = false;
    ULONGLONG   lostSightThrowAtMs     = 0;
    ULONGLONG   lostSightThrowExpireMs = 0;
    float       lostSightThrowPos[3]{};
    uintptr_t   lostSightTargetEnt     = 0;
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
    float       inCoverHiddenSec       = 0.0f;
    float       inCoverTotalSec        = 0.0f;
    uint32_t    lastAbortedCoverId     = 0xFFFFFFFFu;
    ULONGLONG   lastAbortedCoverUntilMs = 0;
    float       lastAbortedFromPos[2]{};
    ULONGLONG   lastAutoVaultProbeMs   = 0;

    // V1/V3 multi-target LOS cache
    uintptr_t   v1CandEnt[6]{};
    bool        v1CandLos[6]{};
    ULONGLONG   v1LastMultiLosMs       = 0;

    // Class variant & per-life 1-throwable state
    bool        isGrenadeFirstVariant  = false;
    uint8_t     throwableAmmoLeft      = 1u;
    bool        variantRolledThisLife  = false;
    ULONGLONG   lifeStartMs            = 0;

    // V7 per-bot incoming damage window & fair attacker attribution
    float       recentDmgAccum         = 0.0f;
    ULONGLONG   lastDmgMs              = 0;
    float       lastAttackerPos[3]{};
    bool        hasLastAttackerPos     = false;
    uint32_t    lastAttackerCoverId    = 0xFFFFFFFFu;
    float       voidFallSec            = 0.0f;

    // v0.21 / v0.22 / v0.23: Conflict objective terminal interaction state
    bool        isInteractingObj       = false;
    uintptr_t   interactUsableEnt      = 0;
    uint16_t    interactUsableHandle   = 0;
    ULONGLONG   interactStartMs        = 0;
    ULONGLONG   lastInteractDiagMs     = 0;
    ULONGLONG   interactCooldownUntilMs = 0;
    ULONGLONG   interactExitUntilMs    = 0;
    float       peakInteractAnimProg   = 0.0f;
    bool        interactCompletedSent  = false;
    uint32_t    objDiagLogsLeft        = 16;

    // V11 modular brain bridge state
    bool        v11CoverMiss           = false;
    ULONGLONG   v11LastCoverMissMs     = 0;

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
        dryWeaponSlotMask = 0u;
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
        coneBloomDeg           = 0.0f;
        acquireErrorDeg        = 0.0f;
        lastFlinchMs           = 0;
        hasLastTargetVelPos    = false;
        lastTargetVelPos[0] = lastTargetVelPos[1] = lastTargetVelPos[2] = 0.0f;
        targetVelSmoothed[0] = targetVelSmoothed[1] = targetVelSmoothed[2] = 0.0f;
        nativeReloadTriggered = false;
        firstBurstAfterAcquire = true;
        targetAcquireTimeMs    = 0;
        shotsOnCurrentAcquire  = 0;
        convergenceProgress    = 0.0f;
        convergenceAnchor[0] = convergenceAnchor[1] = convergenceAnchor[2] = 0.0f;
        hasConvergenceAnchor   = false;
        targetStationarySec    = 0.0f;
        cachedHeadOnlyExposed  = false;
        lastLosClearMs         = 0;
        investigateUntilMs     = 0;
        investigateReadyMs     = 0;
        investigatePos[0] = investigatePos[1] = investigatePos[2] = 0.0f;
        hasInvestigatePos      = false;
        acquiredFromRear       = false;
        peripheralDwellSec     = 0.0f;
        outOfAreaTimerSec      = 0.0f;
        inOutOfAreaZone        = false;
        lastSafePos[0] = lastSafePos[1] = lastSafePos[2] = 0.0f;
        hasLastSafePos         = false;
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
        std::memset(orbitRingX, 0, sizeof(orbitRingX));
        std::memset(orbitRingY, 0, sizeof(orbitRingY));
        orbitRingHead          = 0u;
        orbitRingCount         = 0u;
        orbitLastSampleMs      = 0ull;
        trapAnchorPos[0]       = 0.0f;
        trapAnchorPos[1]       = 0.0f;
        hasTrapAnchor          = false;
        failedDirMask          = 0u;
        lastOrbitEscOct        = 0xFFu;
        lastGoodMoveDir[0]     = 0.0f;
        lastGoodMoveDir[1]     = 0.0f;
        hasLastGoodMoveDir     = false;
        std::memset(badGoalPos, 0, sizeof(badGoalPos));
        std::memset(badGoalExpireMs, 0, sizeof(badGoalExpireMs));
        badGoalNextSlot        = 0;
        objAvoidUntilMs        = 0;
        detourTimerSec         = 0.0f;
        detourSign             = (slotIdx % 2 == 0) ? 1.0f : -1.0f;
        lastFeelerMs           = 0;
        feelerBiasYaw          = 0.0f;
        detourWorldDir[0]      = 0.0f;
        detourWorldDir[1]      = 0.0f;
        yieldUntilMs           = 0;
        yieldStartMs           = 0;
        yieldIgnoreUntilMs     = 0;
        tangleAnchorPos[0] = tangleAnchorPos[1] = 0.0f;
        hasTangleAnchor        = false;
        tangleSec              = 0.0f;
        strafeBlockedSec       = 0.0f;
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
        lastVisibleTargetEnt   = 0;
        lastVisibleTargetPos[0] = lastVisibleTargetPos[1] = lastVisibleTargetPos[2] = 0.0f;
        lastVisibleTargetMs    = 0;
        hadSightLastTick       = false;
        lastVisibleTargetInCover = false;
        lostSightThrowPending  = false;
        lostSightThrowAtMs     = 0;
        lostSightThrowExpireMs = 0;
        lostSightThrowPos[0] = lostSightThrowPos[1] = lostSightThrowPos[2] = 0.0f;
        lostSightTargetEnt     = 0;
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
        inCoverHiddenSec       = 0.0f;
        inCoverTotalSec        = 0.0f;
        lastAbortedCoverId     = 0xFFFFFFFFu;
        lastAbortedCoverUntilMs = 0;
        lastAbortedFromPos[0] = lastAbortedFromPos[1] = 0.0f;
        lastAutoVaultProbeMs   = 0;
        std::memset(v1CandEnt, 0, sizeof(v1CandEnt));
        std::memset(v1CandLos, 0, sizeof(v1CandLos));
        v1LastMultiLosMs       = 0;
        isGrenadeFirstVariant  = false;
        throwableAmmoLeft      = 1u;
        variantRolledThisLife  = false;
        lifeStartMs            = 0;
        recentDmgAccum         = 0.0f;
        lastDmgMs              = 0;
        lastAttackerPos[0] = lastAttackerPos[1] = lastAttackerPos[2] = 0.0f;
        hasLastAttackerPos     = false;
        lastAttackerCoverId    = 0xFFFFFFFFu;
        voidFallSec            = 0.0f;
        isInteractingObj       = false;
        interactUsableEnt      = 0;
        interactUsableHandle   = 0;
        interactStartMs        = 0;
        lastInteractDiagMs     = 0;
        interactCooldownUntilMs = 0;
        interactExitUntilMs    = 0;
        peakInteractAnimProg   = 0.0f;
        interactCompletedSent  = false;
        objDiagLogsLeft        = 16;
        v11CoverMiss           = false;
        v11LastCoverMissMs     = 0;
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
std::atomic<uint32_t> g_diagMarkDumpReq{0};
uint32_t              g_diagMarkSeq = 0;
std::atomic<bool>   g_coverRecResetReq{false};
std::atomic<bool>   g_resetRequested{false};
std::atomic<uintptr_t> g_lastAiBase{0};
BotAiState          g_states[kMaxBotSlots]{};
Ai::BrainHost       g_brainHost{};
LARGE_INTEGER       g_qpcFreq{};
LARGE_INTEGER       g_qpcLast{};
bool                g_qpcInit = false;
uint32_t            g_losConsecFailures = 0;
bool                g_losDisabledByErr = false;
uint32_t            g_navConsecFailures = 0;
bool                g_navDisabledByErr = false;
uint32_t            g_coverConsecFailures = 0;
bool                g_coverDisabledByErr = false;
uintptr_t           g_tickAiBase = 0;

static constexpr size_t kMaxAccuracyTokensPerTarget = 2u;
static constexpr size_t kMaxAttackTokenSlots = kMaxBotSlots * 2u;
struct AttackTokenSlot {
    uintptr_t targetEnt = 0;
    size_t    botIdx = 0;
    float     lastDist3d = 1e6f;
    ULONGLONG holdUntilMs = 0;
    bool      active = false;
};
AttackTokenSlot g_attackTokens[kMaxAttackTokenSlots]{};

void ResetAttackTokens() noexcept {
    for (size_t t = 0; t < kMaxAttackTokenSlots; ++t) {
        g_attackTokens[t] = AttackTokenSlot{};
    }
}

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

void PruneAttackTokens(const BotSlotView* bots, size_t clampedCount, ULONGLONG nowMs) noexcept {
    for (size_t t = 0; t < kMaxAttackTokenSlots; ++t) {
        AttackTokenSlot& s = g_attackTokens[t];
        if (!s.active) continue;
        if (s.botIdx >= clampedCount || !bots || s.targetEnt == 0 || nowMs > s.holdUntilMs) {
            s.active = false;
            continue;
        }
        const uintptr_t ent = bots[s.botIdx].entity;
        const BotAiState& st = g_states[s.botIdx];
        if (!ent || ent != st.boundEntity || !IsEntityAlive(ent) ||
            !st.hasLiveContact || st.lastTargetEnt != s.targetEnt ||
            st.combatState == CombatState::Reloading) {
            s.active = false;
        }
    }
}

bool ClaimOrCheckAccuracyToken(size_t botIdx, uintptr_t targetEnt, float dist3d, ULONGLONG nowMs) noexcept {
    if (!targetEnt) return false;
    size_t activeForTarget = 0u;
    int freeIdx = -1;
    int farthestIdx = -1;
    float farthestDist = -1.0f;
    for (size_t t = 0; t < kMaxAttackTokenSlots; ++t) {
        AttackTokenSlot& s = g_attackTokens[t];
        if (!s.active) {
            if (freeIdx < 0) freeIdx = static_cast<int>(t);
            continue;
        }
        if (s.targetEnt == targetEnt) {
            if (s.botIdx == botIdx) {
                s.lastDist3d = dist3d;
                s.holdUntilMs = nowMs + 1600ull;
                return true;
            }
            ++activeForTarget;
            if (s.lastDist3d > farthestDist) {
                farthestDist = s.lastDist3d;
                farthestIdx = static_cast<int>(t);
            }
        }
    }
    if (activeForTarget < kMaxAccuracyTokensPerTarget && freeIdx >= 0) {
        AttackTokenSlot& ns = g_attackTokens[freeIdx];
        ns.targetEnt = targetEnt;
        ns.botIdx = botIdx;
        ns.lastDist3d = dist3d;
        ns.holdUntilMs = nowMs + 1600ull;
        ns.active = true;
        return true;
    }
    if (farthestIdx >= 0 && farthestDist > dist3d + 12.0f) {
        AttackTokenSlot& rep = g_attackTokens[farthestIdx];
        if (rep.botIdx < kMaxBotSlots && g_states[rep.botIdx].combatState != CombatState::BurstFire) {
            rep.botIdx = botIdx;
            rep.lastDist3d = dist3d;
            rep.holdUntilMs = nowMs + 1600ull;
            return true;
        }
    }
    return false;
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

__declspec(noinline) uint8_t CallIsPosInNonMissionKillZoneRaw(uintptr_t fnAddr, const float* pos3, uint32_t team) noexcept {
    uint8_t retVal = 0;
    __asm {
        push ebx
        push ecx
        push edx
        mov ebx, pos3
        push team
        mov eax, fnAddr
        call eax
        add esp, 4
        mov retVal, al
        pop edx
        pop ecx
        pop ebx
    }
    return retVal;
}

__declspec(noinline) void CallHealthTakeDamageRaw(uintptr_t fnAddr, uintptr_t healthComp, float dmg) noexcept {
    __asm {
        push esi
        push ecx
        push edx
        mov esi, healthComp
        push dmg
        mov eax, fnAddr
        call eax
        pop edx
        pop ecx
        pop esi
    }
}

bool SehIsPosInNonMissionKillZone(uintptr_t aiBase, const float pos[3], uint32_t team) noexcept {
    if (!aiBase || !pos || team == 0u) return false;
    uint32_t trigCount = 0u;
    if (!Core::SafeRead(aiBase + Game::AiRva::kNonMissionTriggerCount, trigCount) || trigCount == 0u) {
        return false;
    }
    uint32_t exc = 0;
    __try {
        return CallIsPosInNonMissionKillZoneRaw(aiBase + Game::AiRva::kIsPosInNonMissionKillZone, pos, team) != 0u;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
    }
}

bool SehForceKillBotOutOfArea(uintptr_t aiBase, uintptr_t ent) noexcept {
    if (!ValidatePlayerEntity(ent, aiBase) || !IsEntityAlive(ent)) return false;
    uint32_t exc = 0;
    __try {
        CallSyncPostureBitsRaw(aiBase + Game::AiRva::kQueueEvent0xB2OutOfArea, ent);
        CallHealthTakeDamageRaw(aiBase + Game::AiRva::kHealthCompTakeDamage, ent + Game::PlayerOff::kHealthCompOffset, -1.0f);
        return true;
    } __except (SehFilter(GetExceptionInformation(), &exc)) {
        return false;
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
        uint32_t  flags1D8 = 0;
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
                uint32_t st164 = 0u, f1D8 = 0u;
                Core::SafeRead(uEnt + Game::EntityOff::kHandle, uH);
                Core::SafeRead(uEnt + Game::UsableObjOff::kUserHandle, userH);
                Core::SafeRead(uEnt + Game::UsableObjOff::kState, st164);
                Core::SafeRead(uEnt + Game::UsableObjOff::kFlags1D8, f1D8);
                if (uH == 0u) continue;
                usables[usableCnt++] = UsableCand{ uEnt, uH, userH, st164, f1D8, { uPos[0], uPos[1], uPos[2] } };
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

            const bool usableActive = (pairedIdx >= 0) &&
                ((usables[pairedIdx].flags1D8 & 0x01u) != 0u) &&
                ((usables[pairedIdx].state164 & 0x01u) != 0u);
            const bool teamCanUse = (pairedIdx >= 0) && (
                (forTeam == 1u) ? ((usables[pairedIdx].state164 & 0x02u) != 0u) :
                (forTeam == 2u) ? ((usables[pairedIdx].state164 & 0x04u) != 0u) :
                                  ((usables[pairedIdx].state164 & 0x06u) != 0u));
            const bool canHackNow = usableActive && teamCanUse;

            float score = 0.0f;
            if (pairedIdx >= 0) {
                if (canHackNow)        score += 140.0f;
                else if (usableActive) score += 90.0f;
                else                   score -= 60.0f;
            }
            if (team == forTeam) score += 80.0f;
            else if (team != 0u) score -= 40.0f;
            if (hudPtr1D4 != 0u) score += 20.0f;
            if (pairedIdx >= 0 && canHackNow && usables[pairedIdx].userHandle == 0u) score += 5.0f;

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
                    out.usableLocked = !canHackNow;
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

static void LogAutoTestObjectiveSnapshot(uintptr_t aiBase,
                                         const ActiveObjectiveInfo teamObj[3],
                                         const int designatedHackerSlot[3],
                                         ULONGLONG nowMs) noexcept {
    if (!AutoTest::IsEnabled() || !aiBase) return;
    static ULONGLONG s_lastScanMs = 0ull;
    static ULONGLONG s_lastEmitMs = 0ull;
    static uint64_t  s_lastSig    = 0ull;
    if (s_lastScanMs != 0ull && nowMs >= s_lastScanMs && (nowMs - s_lastScanMs) < 1000ull) {
        return;
    }
    s_lastScanMs = nowMs;

    uintptr_t entMgr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) return;

    struct ObjRow {
        size_t    tid = 0;
        uint32_t  ent = 0;
        uint32_t  vtRva = 0;
        uint32_t  st120 = 0;
        uint32_t  team = 0;
        uint32_t  prog = 0;
        float     timer = 0.0f;
        uint32_t  hudPtr = 0;
        float     pos[3]{};
    };
    struct UsableRow {
        uint32_t  ent = 0;
        uint32_t  vtRva = 0;
        uint16_t  handle = 0;
        uint32_t  st164 = 0;
        uint32_t  f1D8 = 0;
        uint16_t  userH = 0;
        float     pos[3]{};
    };

    ObjRow oRows[24]{};
    size_t oCnt = 0u;
    UsableRow uRows[16]{};
    size_t uCnt = 0u;

    uint64_t sig = 0x9E3779B97F4A7C15ull;
    auto mixSig = [&](uint64_t v) noexcept {
        sig ^= v + 0x9E3779B97F4A7C15ull + (sig << 6) + (sig >> 2);
    };

    for (uint32_t t = 1u; t <= 2u; ++t) {
        mixSig(static_cast<uint64_t>(teamObj[t].objEnt));
        mixSig(static_cast<uint64_t>(teamObj[t].team));
        mixSig(static_cast<uint64_t>(teamObj[t].progress));
        mixSig(static_cast<uint64_t>(teamObj[t].usableEnt));
        mixSig(teamObj[t].usableLocked ? 1ull : 0ull);
        mixSig(static_cast<uint64_t>(designatedHackerSlot[t] + 2));
    }

    const size_t objTypeIds[2]{
        Game::EntityMgrOff::kObjectiveTypeIdA,
        Game::EntityMgrOff::kObjectiveTypeIdB
    };
    for (size_t ti = 0; ti < 2u; ++ti) {
        const size_t tid = objTypeIds[ti];
        Game::EntityTypeVector oVec{};
        const uintptr_t oVecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                   (tid - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (!Core::SafeRead(oVecAddr, oVec) || oVec.count == 0u || !oVec.dataPtr) continue;
        const uint32_t take = std::min<uint32_t>(oVec.count, 32u);
        for (uint32_t k = 0; k < take && oCnt < 24u; ++k) {
            uint32_t oEnt = 0u;
            if (!Core::SafeRead(oVec.dataPtr + k * 4u, oEnt) || !oEnt) continue;
            uint32_t vt = 0u, pGao = 0u, st120 = 0u, team = 0u, prog = 0u, hud1D4 = 0u;
            float timer = 0.0f;
            if (!Core::SafeRead(oEnt + Game::EntityOff::kVtable, vt) || vt == 0u) continue;
            Core::SafeRead(oEnt + Game::ObjectiveOff::kState, st120);
            Core::SafeRead(oEnt + Game::ObjectiveOff::kTimerSec, timer);
            Core::SafeRead(oEnt + Game::ObjectiveOff::kProgress, prog);
            Core::SafeRead(oEnt + Game::ObjectiveOff::kTeam, team);
            Core::SafeRead(oEnt + Game::ObjectiveOff::kHudProgressOwnerPtr, hud1D4);
            float pos[3]{};
            if (Core::SafeRead(oEnt + Game::EntityOff::kGao, pGao) && pGao) {
                TryReadGaoCenterPos(pGao, pos);
            }
            const uint32_t vtRva = (vt >= static_cast<uint32_t>(aiBase)) ? (vt - static_cast<uint32_t>(aiBase)) : vt;
            const bool timerOn = std::isfinite(timer) && timer > 0.0f && timer < 3600.0f;
            mixSig(static_cast<uint64_t>(oEnt));
            mixSig(static_cast<uint64_t>(st120));
            mixSig(static_cast<uint64_t>(team));
            mixSig(static_cast<uint64_t>(prog));
            mixSig(timerOn ? 1ull : 0ull);
            mixSig(hud1D4 ? 1ull : 0ull);
            oRows[oCnt++] = ObjRow{ tid, oEnt, vtRva, st120, team, prog, timer, hud1D4, { pos[0], pos[1], pos[2] } };
        }
    }

    {
        Game::EntityTypeVector uVec{};
        const uintptr_t uVecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                   (Game::EntityMgrOff::kGameTypeObjTypeId - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (Core::SafeRead(uVecAddr, uVec) && uVec.count > 0u && uVec.dataPtr) {
            const uint32_t take = std::min<uint32_t>(uVec.count, 32u);
            for (uint32_t k = 0; k < take && uCnt < 16u; ++k) {
                uint32_t uEnt = 0u;
                if (!Core::SafeRead(uVec.dataPtr + k * 4u, uEnt) || !uEnt) continue;
                uint32_t vt = 0u, pGao = 0u, st164 = 0u, f1D8 = 0u;
                uint16_t uH = 0u, userH = 0u;
                if (!Core::SafeRead(uEnt + Game::EntityOff::kVtable, vt) || vt == 0u) continue;
                Core::SafeRead(uEnt + Game::EntityOff::kHandle, uH);
                Core::SafeRead(uEnt + Game::UsableObjOff::kState, st164);
                Core::SafeRead(uEnt + Game::UsableObjOff::kFlags1D8, f1D8);
                Core::SafeRead(uEnt + Game::UsableObjOff::kUserHandle, userH);
                float pos[3]{};
                if (Core::SafeRead(uEnt + Game::EntityOff::kGao, pGao) && pGao) {
                    TryReadGaoCenterPos(pGao, pos);
                }
                const uint32_t vtRva = (vt >= static_cast<uint32_t>(aiBase)) ? (vt - static_cast<uint32_t>(aiBase)) : vt;
                mixSig(static_cast<uint64_t>(uEnt));
                mixSig(static_cast<uint64_t>(st164));
                mixSig(static_cast<uint64_t>(f1D8));
                mixSig(static_cast<uint64_t>(userH));
                uRows[uCnt++] = UsableRow{ uEnt, vtRva, uH, st164, f1D8, userH, { pos[0], pos[1], pos[2] } };
            }
        }
    }

    if (sig != s_lastSig || s_lastEmitMs == 0ull || (nowMs >= s_lastEmitMs && (nowMs - s_lastEmitMs) >= 15000ull)) {
        s_lastSig = sig;
        s_lastEmitMs = nowMs;
        Core::Logger::Log(
            "OBJ_DIAG",
            "t1Obj=0x%08X(t=%u p=%u%% u=0x%08X lck=%u usr=0x%04X d=%d) t2Obj=0x%08X(t=%u p=%u%% u=0x%08X lck=%u usr=0x%04X d=%d) oCnt=%zu uCnt=%zu",
            static_cast<uint32_t>(teamObj[1].objEnt), teamObj[1].team, teamObj[1].progress,
            static_cast<uint32_t>(teamObj[1].usableEnt), teamObj[1].usableLocked ? 1u : 0u,
            static_cast<uint32_t>(teamObj[1].currentUserHandle), designatedHackerSlot[1] + 1,
            static_cast<uint32_t>(teamObj[2].objEnt), teamObj[2].team, teamObj[2].progress,
            static_cast<uint32_t>(teamObj[2].usableEnt), teamObj[2].usableLocked ? 1u : 0u,
            static_cast<uint32_t>(teamObj[2].currentUserHandle), designatedHackerSlot[2] + 1,
            oCnt, uCnt);
        for (size_t k = 0; k < oCnt; ++k) {
            const ObjRow& r = oRows[k];
            Core::Logger::Log(
                "OBJ_DIAG_E",
                "tid=%zu ent=0x%08X vt=+0x%06X st120=0x%X team=%u prog=%u%% tmr=%.1f hud=0x%08X pos=(%.1f,%.1f,%.1f)",
                r.tid, r.ent, r.vtRva, r.st120, r.team, r.prog,
                std::isfinite(r.timer) ? r.timer : -99.0f, r.hudPtr,
                r.pos[0], r.pos[1], r.pos[2]);
        }
        for (size_t k = 0; k < uCnt; ++k) {
            const UsableRow& r = uRows[k];
            Core::Logger::Log(
                "OBJ_DIAG_U",
                "uEnt=0x%08X vt=+0x%06X h=0x%04X st164=0x%X f1D8=0x%X usr=0x%04X pos=(%.1f,%.1f,%.1f)",
                r.ent, r.vtRva, static_cast<uint32_t>(r.handle), r.st164, r.f1D8,
                static_cast<uint32_t>(r.userH), r.pos[0], r.pos[1], r.pos[2]);
        }
        Core::Logger::Flush();
    }
}

static void PollAutoTestObjectiveCompletion(uintptr_t aiBase,
                                           const ActiveObjectiveInfo teamObj[3],
                                           ULONGLONG nowMs) noexcept {
    if (!AutoTest::IsEnabled() || !aiBase) return;
    static ULONGLONG s_lastPollMs = 0ull;
    if (s_lastPollMs != 0ull && nowMs >= s_lastPollMs && (nowMs - s_lastPollMs) < 250ull) {
        return;
    }
    s_lastPollMs = nowMs;

    static uintptr_t s_lastAiBase = 0u;
    static uint32_t  s_seenActiveEnts[32]{};
    static size_t    s_seenActiveCnt = 0u;
    if (s_lastAiBase != aiBase) {
        s_lastAiBase = aiBase;
        s_seenActiveCnt = 0u;
        std::memset(s_seenActiveEnts, 0, sizeof(s_seenActiveEnts));
    }

    uint32_t activeTeam = 0u;
    float activePos[3]{};
    bool hasActivePos = false;
    for (uint32_t t = 1u; t <= 2u; ++t) {
        if (teamObj[t].valid) {
            activeTeam = teamObj[t].team;
            activePos[0] = teamObj[t].pos[0];
            activePos[1] = teamObj[t].pos[1];
            activePos[2] = teamObj[t].pos[2];
            hasActivePos = true;
            break;
        }
    }

    uintptr_t entMgr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) {
        AutoTest::ObserveObjectiveState(activeTeam, activePos, hasActivePos, 0u, 0u, nowMs);
        return;
    }

    const uintptr_t objVt = aiBase + Game::AiRva::kObjectiveBaseVtableRva;
    uint32_t winTeam = 0u;
    uintptr_t winEnt = 0u;

    const size_t objTypeIds[2]{
        Game::EntityMgrOff::kObjectiveTypeIdA,
        Game::EntityMgrOff::kObjectiveTypeIdB
    };
    for (size_t ti = 0; ti < 2u; ++ti) {
        const size_t tid = objTypeIds[ti];
        Game::EntityTypeVector oVec{};
        const uintptr_t oVecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                   (tid - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (!Core::SafeRead(oVecAddr, oVec) || oVec.count == 0u || !oVec.dataPtr) continue;
        const uint32_t take = std::min<uint32_t>(oVec.count, 32u);
        for (uint32_t k = 0; k < take; ++k) {
            uint32_t oEnt = 0u;
            if (!Core::SafeRead(oVec.dataPtr + k * 4u, oEnt) || !oEnt) continue;
            uint32_t vt = 0u, st120 = 0u, oTeam = 0u;
            if (!Core::SafeRead(oEnt + Game::EntityOff::kVtable, vt) || vt != objVt) continue;
            Core::SafeRead(oEnt + Game::ObjectiveOff::kState, st120);
            Core::SafeRead(oEnt + Game::ObjectiveOff::kTeam, oTeam);
            if (st120 == 0x101u) {
                bool known = false;
                for (size_t m = 0; m < s_seenActiveCnt; ++m) {
                    if (s_seenActiveEnts[m] == oEnt) { known = true; break; }
                }
                if (!known && s_seenActiveCnt < 32u) {
                    s_seenActiveEnts[s_seenActiveCnt++] = oEnt;
                }
            } else if (st120 == 0x202u && (oTeam == 1u || oTeam == 2u)) {
                bool wasActive = false;
                for (size_t m = 0; m < s_seenActiveCnt; ++m) {
                    if (s_seenActiveEnts[m] == oEnt) { wasActive = true; break; }
                }
                if (wasActive && winTeam == 0u) {
                    winTeam = oTeam;
                    winEnt = oEnt;
                    uint32_t pGao = 0u;
                    float oPos[3]{};
                    if (Core::SafeRead(oEnt + Game::EntityOff::kGao, pGao) && pGao && TryReadGaoCenterPos(pGao, oPos)) {
                        activePos[0] = oPos[0];
                        activePos[1] = oPos[1];
                        activePos[2] = oPos[2];
                        hasActivePos = true;
                    }
                }
            }
        }
    }

    AutoTest::ObserveObjectiveState(activeTeam, activePos, hasActivePos, winTeam, winEnt, nowMs);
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

    // Collect Primary Home Base child GAOs (Default Active != 0) so Secondary Deployment Locations never inflate enemy-base No-Go Zones
    uintptr_t primGaos[3][256]{};
    size_t primCnt[3]{};
    auto addPrimGao = [&](uint32_t t, uintptr_t gao) {
        if ((t != 1u && t != 2u) || gao == 0u) return;
        for (size_t k = 0; k < primCnt[t]; ++k) {
            if (primGaos[t][k] == gao) return;
        }
        if (primCnt[t] < 256u) {
            primGaos[t][primCnt[t]++] = gao;
        }
    };
    uintptr_t entMgr = 0;
    if (Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) && entMgr != 0u) {
        uint32_t grpCount = 0;
        uintptr_t grpDataPtr = 0;
        if (Core::SafeRead(entMgr + Game::EntityMgrOff::kSpawnPosGroupCount, grpCount) &&
            Core::SafeRead(entMgr + Game::EntityMgrOff::kSpawnPosGroupData, grpDataPtr) &&
            grpCount > 0u && grpDataPtr != 0u) {
            const uint32_t clampedGrps = (std::min)(grpCount, 64u);
            auto addGroupChildren = [&](uintptr_t grpPtr, uint32_t t) {
                for (uint32_t s = 0; s < 20u; ++s) {
                    uintptr_t childGao = 0;
                    if (!Core::SafeRead(grpPtr + Game::SpawnGroupOff::kSpawningPosList + s * 4u, childGao) || childGao == 0u) continue;
                    addPrimGao(t, childGao);
                    for (uint32_t g2 = 0; g2 < clampedGrps; ++g2) {
                        uintptr_t subGrp = 0;
                        uintptr_t subGao = 0;
                        if (Core::SafeRead(grpDataPtr + g2 * 4u, subGrp) && subGrp != 0u && subGrp != grpPtr &&
                            Core::SafeRead(subGrp + Game::EntityOff::kGao, subGao) && subGao == childGao) {
                            for (uint32_t s2 = 0; s2 < 20u; ++s2) {
                                uintptr_t subChildGao = 0;
                                if (Core::SafeRead(subGrp + Game::SpawnGroupOff::kSpawningPosList + s2 * 4u, subChildGao) && subChildGao != 0u) {
                                    addPrimGao(t, subChildGao);
                                }
                            }
                        }
                    }
                }
            };
            for (uint32_t g = 0; g < clampedGrps; ++g) {
                uintptr_t grp = 0;
                if (!Core::SafeRead(grpDataPtr + g * 4u, grp) || !grp) continue;
                uint8_t grpFlags = 0u, defActive = 0u;
                uint32_t grpTeam = 0u;
                if (!Core::SafeRead(grp + Game::EntityOff::kFlags, grpFlags) ||
                    !Core::SafeRead(grp + Game::SpawnGroupOff::kDefaultActive, defActive) ||
                    !Core::SafeRead(grp + Game::SpawnGroupOff::kTeamId, grpTeam)) {
                    continue;
                }
                if ((grpFlags & 0x08u) != 0u && defActive != 0u && (grpTeam == 1u || grpTeam == 2u)) {
                    addGroupChildren(grp, grpTeam);
                }
            }
        }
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
        if (primCnt[team] > 0u) {
            uintptr_t spGao = 0;
            if (!Core::SafeRead(spPtr + Game::EntityOff::kGao, spGao) || spGao == 0u) continue;
            bool inPrimary = false;
            for (size_t k = 0; k < primCnt[team]; ++k) {
                if (primGaos[team][k] == spGao) {
                    inPrimary = true;
                    break;
                }
            }
            if (!inPrimary) continue;
        }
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
    if (g_tickAiBase != 0 && myTeam != 0u && SehIsPosInNonMissionKillZone(g_tickAiBase, pos, myTeam)) {
        return true;
    }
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
    float     vel[3]{};
    ULONGLONG lastVelMs  = 0;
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

struct BotSpawnMeta {
    bool      valid = false;
    uint32_t  team = 0u;
    uintptr_t spawnGrp = 0u;
    float     spawnPos[3]{};
    ULONGLONG spawnTimeMs = 0ull;
    bool      isSecondary = false;
    bool      antiCampRedirect = false;
    ULONGLONG counterPushUntilMs = 0ull;
};
BotSpawnMeta g_botSpawnMeta[kMaxBotSlots]{};
constexpr size_t kMaxPendingSpawnMeta = 12u;
BotSpawnMeta g_pendingSpawnMeta[kMaxPendingSpawnMeta]{};
size_t       g_pendingSpawnMetaCursor = 0u;

struct HotSpawnEntry {
    uintptr_t grp = 0u;
    ULONGLONG untilMs = 0ull;
};
struct TeamTacticalPressure {
    float         lastCamperPos[3]{};
    bool          hasLastCamper = false;
    ULONGLONG     lastCamperMs = 0ull;
    HotSpawnEntry hotGroups[16]{};
    uintptr_t     rallyGrp = 0u;
    ULONGLONG     rallyUntilMs = 0ull;
    ULONGLONG     recentWaveDeathMs[6]{};
    size_t        recentWaveHead = 0u;
};
TeamTacticalPressure g_teamPressure[3]{};
bool g_teamUnderObjDisadv[3]{};

struct TeamDeathEntry {
    float     pos[3]{};
    ULONGLONG timeMs = 0ull;
    uintptr_t spawnGrp = 0u;
    float     lifeSec = 99.0f;
    bool      nearPrimaryBase = false;
    float     attackerPos[3]{};
    bool      hasAttackerPos = false;
};
constexpr size_t kMaxTeamDeathEntries = 16u;
struct TeamDeathMemory {
    TeamDeathEntry entries[kMaxTeamDeathEntries]{};
    size_t         head = 0u;
    size_t         count = 0u;
};
TeamDeathMemory g_teamDeathMem[3]{};

struct TeamKillLineEntry {
    uint32_t  victimCoverId = 0xFFFFFFFFu;
    float     victimPos[3]{};
    float     killerPos[3]{};
    uint32_t  killerCoverId = 0xFFFFFFFFu;
    ULONGLONG timeMs = 0ull;
};
constexpr size_t kMaxTeamKillLines = 24u;
struct TeamKillLineMemory {
    TeamKillLineEntry entries[kMaxTeamKillLines]{};
    size_t            head = 0u;
    size_t            count = 0u;
};
TeamKillLineMemory g_teamKillLines[3]{};

void RecordTeamKillLine(uint32_t team,
                        uint32_t victimCoverId,
                        const float victimPos[3],
                        const float killerPos[3],
                        uint32_t killerCoverId,
                        ULONGLONG nowMs) noexcept {
    if ((team != 1u && team != 2u) || !victimPos || !killerPos) return;
    auto& mem = g_teamKillLines[team];
    auto& e = mem.entries[mem.head];
    e.victimCoverId = victimCoverId;
    e.victimPos[0] = victimPos[0]; e.victimPos[1] = victimPos[1]; e.victimPos[2] = victimPos[2];
    e.killerPos[0] = killerPos[0]; e.killerPos[1] = killerPos[1]; e.killerPos[2] = killerPos[2];
    e.killerCoverId = killerCoverId;
    e.timeMs = nowMs;
    mem.head = (mem.head + 1u) % kMaxTeamKillLines;
    if (mem.count < kMaxTeamKillLines) ++mem.count;
}

float ComputeCoverCounterRisk(uint32_t team,
                              uint32_t candCoverId,
                              const float candPos[3],
                              const float (*enemyPositions)[3],
                              size_t enemyCount,
                              ULONGLONG nowMs,
                              bool* outActiveThreat) noexcept {
    if (outActiveThreat) *outActiveThreat = false;
    if ((team != 1u && team != 2u) || !candPos || nowMs == 0ull) return 0.0f;
    constexpr ULONGLONG kKillLineTtlMs = 60000ull;
    const auto& mem = g_teamKillLines[team];
    float totalRisk = 0.0f;
    for (size_t k = 0; k < mem.count; ++k) {
        const auto& e = mem.entries[k];
        if (e.timeMs == 0ull || nowMs < e.timeMs || (nowMs - e.timeMs) > kKillLineTtlMs) continue;
        bool matchesVictimLoc = (candCoverId != 0xFFFFFFFFu && e.victimCoverId == candCoverId);
        if (!matchesVictimLoc) {
            const float dx = candPos[0] - e.victimPos[0];
            const float dy = candPos[1] - e.victimPos[1];
            const float dz = std::fabs(candPos[2] - e.victimPos[2]);
            if (dz <= 2.5f && (dx * dx + dy * dy) <= (4.5f * 4.5f)) {
                matchesVictimLoc = true;
            }
        }
        if (!matchesVictimLoc) continue;

        bool enemyNearAngle = false;
        if (enemyPositions != nullptr && enemyCount > 0u) {
            for (size_t en = 0; en < enemyCount; ++en) {
                const float ex = enemyPositions[en][0] - e.killerPos[0];
                const float ey = enemyPositions[en][1] - e.killerPos[1];
                const float ez = std::fabs(enemyPositions[en][2] - e.killerPos[2]);
                if (ez <= 3.5f && (ex * ex + ey * ey) <= (11.0f * 11.0f)) {
                    enemyNearAngle = true;
                    break;
                }
            }
        }
        const float decay = 1.0f - (static_cast<float>(nowMs - e.timeMs) / static_cast<float>(kKillLineTtlMs));
        if (enemyNearAngle) {
            if (outActiveThreat) *outActiveThreat = true;
            totalRisk += 1.0f * decay;
        } else {
            totalRisk += 0.25f * decay;
        }
    }
    return (std::min)(totalRisk, 2.0f);
}

void RecordTeamDeathZone(uint32_t team,
                         const float pos[3],
                         ULONGLONG nowMs,
                         uintptr_t spawnGrp = 0u,
                         float lifeSec = 99.0f,
                         bool nearPrimaryBase = false,
                         const float* attackerPos = nullptr,
                         bool nearOwnSpawn = false) noexcept {
    if (team != 1u && team != 2u) return;
    auto& mem = g_teamDeathMem[team];
    auto& e = mem.entries[mem.head];
    e.pos[0] = pos[0];
    e.pos[1] = pos[1];
    e.pos[2] = pos[2];
    e.timeMs = nowMs;
    e.spawnGrp = spawnGrp;
    e.lifeSec = lifeSec;
    e.nearPrimaryBase = nearPrimaryBase;
    if (attackerPos != nullptr) {
        e.attackerPos[0] = attackerPos[0];
        e.attackerPos[1] = attackerPos[1];
        e.attackerPos[2] = attackerPos[2];
        e.hasAttackerPos = true;
    } else {
        e.attackerPos[0] = e.attackerPos[1] = e.attackerPos[2] = 0.0f;
        e.hasAttackerPos = false;
    }
    mem.head = (mem.head + 1u) % kMaxTeamDeathEntries;
    if (mem.count < kMaxTeamDeathEntries) ++mem.count;

    auto& tp = g_teamPressure[team];
    tp.recentWaveDeathMs[tp.recentWaveHead] = nowMs;
    tp.recentWaveHead = (tp.recentWaveHead + 1u) % 6u;
    if ((nearPrimaryBase || lifeSec <= 28.0f || nearOwnSpawn) && attackerPos != nullptr) {
        tp.lastCamperPos[0] = attackerPos[0];
        tp.lastCamperPos[1] = attackerPos[1];
        tp.lastCamperPos[2] = attackerPos[2];
        tp.hasLastCamper = true;
        tp.lastCamperMs = nowMs;
    }
    if (spawnGrp != 0u && (lifeSec <= 28.0f || nearOwnSpawn)) {
        const ULONGLONG hotUntil = nowMs + 35000ull;
        int replaceIdx = -1;
        ULONGLONG oldestUntil = hotUntil;
        for (int h = 0; h < 16; ++h) {
            if (tp.hotGroups[h].grp == spawnGrp) {
                replaceIdx = h;
                break;
            }
            if (tp.hotGroups[h].grp == 0u || tp.hotGroups[h].untilMs <= nowMs) {
                replaceIdx = h;
                break;
            }
            if (tp.hotGroups[h].untilMs < oldestUntil) {
                oldestUntil = tp.hotGroups[h].untilMs;
                replaceIdx = h;
            }
        }
        if (replaceIdx >= 0) {
            tp.hotGroups[replaceIdx].grp = spawnGrp;
            tp.hotGroups[replaceIdx].untilMs = hotUntil;
        }
        if (tp.rallyGrp == spawnGrp) {
            tp.rallyGrp = 0u;
            tp.rallyUntilMs = 0ull;
        }
    }
}

bool IsTeamUnderSpawnPressure(uint32_t team,
                              ULONGLONG nowMs,
                              float* outCamperPos = nullptr,
                              bool* outHasCamper = nullptr,
                              bool* outPrimaryCamped = nullptr,
                              bool strictPrimaryOnly = false) noexcept {
    if (outHasCamper) *outHasCamper = false;
    if (outPrimaryCamped) *outPrimaryCamped = false;
    if (team != 1u && team != 2u) return false;

    const uint32_t enemyTeam = (team == 1u) ? 2u : 1u;
    uint32_t teamDeaths45s = 0u, teamDeaths60s = 0u, enemyDeaths60s = 0u;
    uint32_t primaryDeaths45s = 0u, earlyDeaths45s = 0u;

    const auto& myMem = g_teamDeathMem[team];
    for (size_t k = 0; k < myMem.count; ++k) {
        const auto& e = myMem.entries[k];
        if (e.timeMs == 0ull || nowMs < e.timeMs) continue;
        const ULONGLONG age = nowMs - e.timeMs;
        if (age <= 60000ull) ++teamDeaths60s;
        if (age <= 45000ull) {
            ++teamDeaths45s;
            if (e.nearPrimaryBase) ++primaryDeaths45s;
            if (e.lifeSec <= 26.0f) ++earlyDeaths45s;
        }
    }
    const auto& enMem = g_teamDeathMem[enemyTeam];
    for (size_t k = 0; k < enMem.count; ++k) {
        const auto& e = enMem.entries[k];
        if (e.timeMs != 0ull && nowMs >= e.timeMs && (nowMs - e.timeMs) <= 60000ull) {
            ++enemyDeaths60s;
        }
    }

    const auto& tp = g_teamPressure[team];
    if (tp.hasLastCamper && nowMs >= tp.lastCamperMs && (nowMs - tp.lastCamperMs) <= 28000ull) {
        if (outCamperPos) {
            outCamperPos[0] = tp.lastCamperPos[0];
            outCamperPos[1] = tp.lastCamperPos[1];
            outCamperPos[2] = tp.lastCamperPos[2];
        }
        if (outHasCamper) *outHasCamper = true;
    }

    const bool primaryCamped = strictPrimaryOnly ? (primaryDeaths45s >= 1u) : ((primaryDeaths45s >= 1u) || (earlyDeaths45s >= 1u));
    if (outPrimaryCamped) *outPrimaryCamped = primaryCamped;

    const bool deathDeficit = (teamDeaths60s >= enemyDeaths60s + 2u) && (teamDeaths60s >= 3u);
    const bool objPressure = g_teamUnderObjDisadv[team] && (teamDeaths45s >= 2u);
    return primaryCamped || deathDeficit || objPressure;
}

float ComputeTeamDeathHeat(uint32_t team, const float pos[3], float radiusM, ULONGLONG nowMs) noexcept {
    if (team != 1u && team != 2u) return 0.0f;
    constexpr ULONGLONG kTtlMs = 45000ull;
    const float rSq = radiusM * radiusM;
    const auto& mem = g_teamDeathMem[team];
    float heat = 0.0f;
    for (size_t k = 0; k < mem.count; ++k) {
        const auto& e = mem.entries[k];
        if (e.timeMs == 0ull || nowMs < e.timeMs || (nowMs - e.timeMs) > kTtlMs) continue;
        const float dx = pos[0] - e.pos[0];
        const float dy = pos[1] - e.pos[1];
        const float dz = pos[2] - e.pos[2];
        if ((dx * dx + dy * dy) <= rSq && std::fabs(dz) <= 3.5f) {
            const float decay = 1.0f - (static_cast<float>(nowMs - e.timeMs) / static_cast<float>(kTtlMs));
            heat += decay;
        }
    }
    return (std::min)(heat, 3.0f);
}

float ComputeCorridorDeathHeat(uint32_t team, const float fromPos[3], const float toPos[3], float radiusM, ULONGLONG nowMs) noexcept {
    float maxHeat = 0.0f;
    static constexpr float kFracs[3]{ 0.35f, 0.70f, 1.00f };
    for (float f : kFracs) {
        const float sample[3]{
            fromPos[0] + (toPos[0] - fromPos[0]) * f,
            fromPos[1] + (toPos[1] - fromPos[1]) * f,
            fromPos[2] + (toPos[2] - fromPos[2]) * f
        };
        const float h = ComputeTeamDeathHeat(team, sample, radiusM, nowMs);
        if (h > maxHeat) maxHeat = h;
    }
    return maxHeat;
}

void ResetWorldStimulusBus() noexcept {
    std::memset(g_actorAudio, 0, sizeof(g_actorAudio));
    for (auto& a : g_actorAudio) a.lastMag = 0xFFFFu;
    std::memset(g_thrownHazards, 0, sizeof(g_thrownHazards));
    g_thrownHazardCount = 0u;
    g_teamGrenadeCooldownUntilMs[0] = 0ull;
    g_teamGrenadeCooldownUntilMs[1] = 0ull;
    g_teamGrenadeCooldownUntilMs[2] = 0ull;
    std::memset(g_teamDeathMem, 0, sizeof(g_teamDeathMem));
    std::memset(g_teamKillLines, 0, sizeof(g_teamKillLines));
    std::memset(g_teamPressure, 0, sizeof(g_teamPressure));
    std::memset(g_teamUnderObjDisadv, 0, sizeof(g_teamUnderObjDisadv));
    const ULONGLONG keepAfterMs = GetTickCount64();
    for (auto& m : g_botSpawnMeta) {
        if (!m.valid || m.spawnTimeMs == 0ull || (keepAfterMs > m.spawnTimeMs && (keepAfterMs - m.spawnTimeMs) > 3000ull)) {
            m = BotSpawnMeta{};
        }
    }
    for (auto& p : g_pendingSpawnMeta) {
        if (!p.valid || p.spawnTimeMs == 0ull || (keepAfterMs > p.spawnTimeMs && (keepAfterMs - p.spawnTimeMs) > 3000ull)) {
            p = BotSpawnMeta{};
        }
    }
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
                    tr->vel[0] = tr->vel[1] = tr->vel[2] = 0.0f;
                    tr->lastVelMs = 0ull;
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
                    tr->vel[0] = tr->vel[1] = tr->vel[2] = 0.0f;
                    tr->lastVelMs = 0ull;
                    break;
                }
            }
        }
        if (!tr) continue;

        if (tr->valid && tr->lastVelMs != 0ull && nowMs > tr->lastVelMs) {
            const float vdt = static_cast<float>(nowMs - tr->lastVelMs) * 0.001f;
            if (vdt > 0.005f && vdt < 0.50f) {
                const float vx = (actors[a].pos[0] - tr->pos[0]) / vdt;
                const float vy = (actors[a].pos[1] - tr->pos[1]) / vdt;
                const float vz = (actors[a].pos[2] - tr->pos[2]) / vdt;
                const float sp = std::sqrt(vx * vx + vy * vy + vz * vz);
                if (sp <= 15.0f) {
                    tr->vel[0] = tr->vel[0] * 0.5f + vx * 0.5f;
                    tr->vel[1] = tr->vel[1] * 0.5f + vy * 0.5f;
                    tr->vel[2] = tr->vel[2] * 0.5f + vz * 0.5f;
                }
            }
        } else {
            tr->vel[0] = tr->vel[1] = tr->vel[2] = 0.0f;
        }
        tr->lastVelMs = nowMs;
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
                    uint32_t foundType = 0u;
                    if (Core::SafeRead(ent + 0x22F8u, wpnMgr) && wpnMgr != 0u) {
                        for (uint32_t slot = 0u; slot < 4u; ++slot) {
                            uint32_t candType = 0u;
                            if (Core::SafeRead(wpnMgr + 0x24u + slot * 4u, candType) &&
                                candType >= 0x0Au && candType <= 0x18u) {
                                foundType = candType;
                                break;
                            }
                        }
                    }
                    gType = (foundType != 0u) ? foundType : 0x0Au; // Fallback Frag matching SP_AI_GetGrenType (0x1059F130)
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

uintptr_t SelectTargetEntityV1(uintptr_t aiBase,
                               bool isDx11,
                               uintptr_t exeBase,
                               const Core::Config& cfg,
                               const BotSlotView& selfBot,
                               BotAiState& st,
                               const float selfPos[3],
                               const BotSlotView* bots,
                               size_t botCount,
                               uintptr_t localPlayerEnt,
                               ULONGLONG nowMs,
                               float& outTargetDistSq,
                               uint8_t botPolicy = 1u,
                               const ActiveObjectiveInfo* myObj = nullptr,
                               const BotAiState* allStates = nullptr,
                               size_t stateCount = 0u,
                               bool allyHackingNow = false) noexcept {
    struct EnemyCand {
        uintptr_t ent = 0;
        uintptr_t gao = 0;
        float pos[3]{};
        float distSq = 1e30f;
        float dist3d = 1e6f;
        bool losClear = false;
        bool isEscortTarget = false;
    };
    constexpr size_t kMaxCands = 12u;
    EnemyCand cands[kMaxCands]{};
    size_t candCount = 0u;

    auto addCand = [&](uintptr_t candEnt) {
        if (!candEnt || candEnt == selfBot.entity || candCount >= kMaxCands) return;
        for (size_t k = 0; k < candCount; ++k) {
            if (cands[k].ent == candEnt) return;
        }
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
        uintptr_t candGao = 0;
        Core::SafeRead(candEnt + Game::EntityOff::kGao, candGao);
        EnemyCand& c = cands[candCount++];
        c.ent = candEnt;
        c.gao = candGao;
        c.pos[0] = candPos[0];
        c.pos[1] = candPos[1];
        c.pos[2] = candPos[2];
        c.distSq = d2;
        c.dist3d = std::sqrt(d2);
    };

    addCand(localPlayerEnt);
    for (size_t j = 0; j < botCount; ++j) {
        addCand(bots[j].entity);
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
                    addCand(candEnt);
                }
            }
        }
    }

    if (candCount == 0u) {
        outTargetDistSq = 1e30f;
        return 0u;
    }

    std::sort(cands, cands + candCount, [](const EnemyCand& a, const EnemyCand& b) {
        return a.distSq < b.distSq;
    });

    const size_t maxLosCands = (botPolicy >= 3u) ? 6u : 4u;
    const size_t losN = std::min<size_t>(candCount, maxLosCands);
    const ULONGLONG losRefreshMs = (botPolicy >= 11u) ? 150ull : 220ull;
    bool needRefreshLos = (st.v1LastMultiLosMs == 0ull) ||
                          (nowMs >= st.v1LastMultiLosMs && (nowMs - st.v1LastMultiLosMs) >= losRefreshMs) ||
                          (st.lastTargetEnt == 0u);
    if (!needRefreshLos) {
        for (size_t k = 0; k < losN; ++k) {
            bool foundCached = false;
            for (size_t m = 0; m < maxLosCands; ++m) {
                if (st.v1CandEnt[m] == cands[k].ent) {
                    foundCached = true;
                    break;
                }
            }
            if (!foundCached) {
                needRefreshLos = true;
                break;
            }
        }
    }

    if (needRefreshLos && cfg.botUseLosRaycast && isDx11 && exeBase != 0 && !g_losDisabledByErr) {
        st.v1LastMultiLosMs = nowMs;
        std::memset(st.v1CandEnt, 0, sizeof(st.v1CandEnt));
        std::memset(st.v1CandLos, 0, sizeof(st.v1CandLos));
        for (size_t k = 0; k < losN; ++k) {
            float eyeOrigin[3]{ selfPos[0], selfPos[1], selfPos[2] + 1.45f };
            if (st.inNativeCover) {
                if (st.coverIsHigh != 0u) {
                    const float rightX = -st.coverOutNormal[1];
                    const float rightY =  st.coverOutNormal[0];
                    const float sideDot = (cands[k].pos[0] - selfPos[0]) * rightX +
                                          (cands[k].pos[1] - selfPos[1]) * rightY;
                    const float sideF = (sideDot >= 0.0f) ? 1.0f : -1.0f;
                    eyeOrigin[0] = selfPos[0] + rightX * sideF * 0.72f - st.coverOutNormal[0] * 0.15f;
                    eyeOrigin[1] = selfPos[1] + rightY * sideF * 0.72f - st.coverOutNormal[1] * 0.15f;
                    eyeOrigin[2] = selfPos[2] + 1.45f;
                } else {
                    eyeOrigin[0] = selfPos[0] - st.coverOutNormal[0] * 0.15f;
                    eyeOrigin[1] = selfPos[1] - st.coverOutNormal[1] * 0.15f;
                    eyeOrigin[2] = selfPos[2] + 1.42f;
                }
            }
            float candHead[3]{ cands[k].pos[0], cands[k].pos[1], cands[k].pos[2] + 1.48f };
            bool candIsProne = false;
            float bone7[3]{};
            if (SehGetBonePos(cands[k].ent, aiBase, 7u, bone7)) {
                candHead[0] = bone7[0];
                candHead[1] = bone7[1];
                candHead[2] = bone7[2] - 0.04f;
                if ((bone7[2] - cands[k].pos[2]) < 0.72f) {
                    candIsProne = true;
                }
            } else {
                uint32_t cDes = 0u;
                Core::SafeRead(cands[k].ent + Game::PlayerOff::kPostureDesiredMask, cDes);
                if ((cDes & (0x1000u | 0x800u)) != 0u) {
                    candIsProne = true;
                    candHead[2] = cands[k].pos[2] + 0.30f;
                }
            }
            bool clear = false;
            uint32_t hits = 0, handle = 0, rayExc = 0;
            if (candIsProne) {
                if (!SehCheckLosDx11(exeBase, eyeOrigin, candHead, selfBot.pGao, cands[k].gao, &clear, &hits, &handle, &rayExc)) {
                    clear = false;
                }
            } else {
                const float tgtTorso[3]{ candHead[0], candHead[1], (std::max)(cands[k].pos[2] + 0.50f, candHead[2] - 0.32f) };
                if (!SehCheckLosDx11(exeBase, eyeOrigin, tgtTorso, selfBot.pGao, cands[k].gao, &clear, &hits, &handle, &rayExc)) {
                    clear = false;
                }
                if (!clear) {
                    bool headClear = false;
                    if (SehCheckLosDx11(exeBase, eyeOrigin, candHead, selfBot.pGao, cands[k].gao, &headClear, &hits, &handle, &rayExc) && headClear) {
                        clear = true;
                    }
                }
            }
            cands[k].losClear = clear;
            st.v1CandEnt[k] = cands[k].ent;
            st.v1CandLos[k] = clear;
        }
    } else {
        for (size_t k = 0; k < losN; ++k) {
            if (!cfg.botUseLosRaycast) {
                cands[k].losClear = true;
                continue;
            }
            for (size_t m = 0; m < maxLosCands; ++m) {
                if (st.v1CandEnt[m] == cands[k].ent) {
                    cands[k].losClear = st.v1CandLos[m];
                    break;
                }
            }
        }
    }

    float botFacing[3]{};
    const bool hasFacing = SehReadEntityDir(selfBot.entity, aiBase, botFacing);
    const float clampedFovDeg = std::clamp(cfg.botVisionFovDeg, 70.0f, 125.0f);
    const float primaryHalfCos = std::cos((clampedFovDeg * 0.5f) * 0.0174532925f);

    const float maxScoreDist = (std::max)(120.0f, cfg.botEngageRangeMeters);
    size_t bestIdx = 0u;
    float bestScore = -1e9f;
    for (size_t k = 0; k < candCount; ++k) {
        const EnemyCand& c = cands[k];
        const float dx = c.pos[0] - selfPos[0];
        const float dy = c.pos[1] - selfPos[1];
        const float d2d = std::sqrt(dx * dx + dy * dy);
        float score = 90.0f - std::clamp(c.dist3d, 0.0f, maxScoreDist) * (90.0f / maxScoreDist);
        if (c.losClear) {
            score += 150.0f;
            if (c.dist3d <= 12.0f) {
                score += 95.0f;
            } else if (c.dist3d <= 15.0f) {
                score += 75.0f;
            }
            if (st.inNativeCover && d2d > 0.2f) {
                const float covDot = (dx / d2d) * st.coverNormal[0] + (dy / d2d) * st.coverNormal[1];
                if (covDot >= 0.05f) {
                    score += 55.0f;
                }
            }
            uint16_t candCov = 0u;
            Core::SafeRead(c.ent + Game::PlayerOff::kCoverFlagsCurr, candCov);
            if ((candCov & 1u) == 0u) {
                score += (botPolicy >= 3u) ? 38.0f : 20.0f;
            }
            if (botPolicy >= 3u) {
                float candHp = 100.0f;
                Core::SafeRead(c.ent + Game::PlayerOff::kHealth2, candHp);
                if (candHp > 0.0f && candHp < 45.0f) {
                    score += 45.0f;
                } else if (candHp > 0.0f && candHp < 70.0f) {
                    score += 22.0f;
                }
                if (myObj != nullptr && myObj->valid) {
                    uint16_t candHandle = 0u;
                    Core::SafeRead(c.ent + Game::EntityOff::kHandle, candHandle);
                    if (myObj->currentUserHandle != 0u && candHandle == myObj->currentUserHandle) {
                        score += 120.0f;
                    }
                    const float odx = c.pos[0] - myObj->pos[0];
                    const float ody = c.pos[1] - myObj->pos[1];
                    const float objDistSq = odx * odx + ody * ody;
                    const float sodx = selfPos[0] - myObj->pos[0];
                    const float sody = selfPos[1] - myObj->pos[1];
                    const float selfDistToObjSq = sodx * sodx + sody * sody;
                    if (objDistSq <= (15.0f * 15.0f)) {
                        score += 40.0f;
                    }
                    if (botPolicy >= 5u && myObj->usableLocked &&
                        objDistSq <= (20.0f * 20.0f) &&
                        c.dist3d <= 25.0f &&
                        selfDistToObjSq <= (28.0f * 28.0f)) {
                        score += 65.0f;
                    }
                    if (botPolicy >= 6u && !myObj->usableLocked &&
                        objDistSq <= (18.0f * 18.0f) &&
                        c.dist3d <= 26.0f &&
                        selfDistToObjSq <= (30.0f * 30.0f)) {
                        score += 55.0f;
                    }
                    if (botPolicy >= 8u && allyHackingNow &&
                        objDistSq <= (22.0f * 22.0f) &&
                        c.dist3d <= 35.0f) {
                        score += 110.0f;
                        cands[k].isEscortTarget = true;
                    }
                    if (botPolicy >= 8u && myObj->usableLocked && myObj->progress >= 60u &&
                        objDistSq <= (16.0f * 16.0f) &&
                        c.dist3d <= 30.0f) {
                        score += 30.0f;
                    }
                }
                if (allStates != nullptr && stateCount > 0u) {
                    const size_t teamN = (std::min)(botCount, stateCount);
                    for (size_t m = 0; m < teamN; ++m) {
                        if (bots[m].team == selfBot.team && bots[m].entity &&
                            bots[m].entity != selfBot.entity &&
                            allStates[m].lastTargetEnt == c.ent) {
                            score += 28.0f;
                            break;
                        }
                    }
                }
                if (botPolicy >= 9u && (selfBot.team == 1u || selfBot.team == 2u)) {
                    if (g_baseZones.team[selfBot.team].valid) {
                        const float hbdx = c.pos[0] - g_baseZones.team[selfBot.team].center[0];
                        const float hbdy = c.pos[1] - g_baseZones.team[selfBot.team].center[1];
                        if ((hbdx * hbdx + hbdy * hbdy) <= (38.0f * 38.0f)) {
                            score += 48.0f;
                        }
                    }
                    if (botPolicy >= 10u) {
                        const auto& tp = g_teamPressure[selfBot.team];
                        if (tp.hasLastCamper && nowMs >= tp.lastCamperMs && (nowMs - tp.lastCamperMs) <= 28000ull) {
                            const float cdx = c.pos[0] - tp.lastCamperPos[0];
                            const float cdy = c.pos[1] - tp.lastCamperPos[1];
                            if ((cdx * cdx + cdy * cdy) <= (22.0f * 22.0f)) {
                                score += 42.0f;
                            }
                        }
                    }
                }
            }
            if (c.ent == st.lastTargetEnt) {
                score += 15.0f;
            }
        }
        if (hasFacing && d2d > 0.2f) {
            const float fDot = (dx / d2d) * botFacing[0] + (dy / d2d) * botFacing[1];
            if (fDot >= primaryHalfCos) {
                score += 25.0f;
            }
        }
        if (score > bestScore) {
            bestScore = score;
            bestIdx = k;
        }
    }

    if (cands[bestIdx].isEscortTarget && cands[bestIdx].ent != st.lastTargetEnt) {
        AutoTest::OnTacticalDecision(3u);
    }
    outTargetDistSq = cands[bestIdx].distSq;
    return cands[bestIdx].ent;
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

void SampleSpatialConeDir(const float baseDir[3],
                          float coneHalfAngleDeg,
                          float recoilClimbDeg,
                          bool outerWarningRing,
                          uint32_t& prng,
                          float outDir[3]) noexcept {
    const float bLen = std::sqrt(baseDir[0] * baseDir[0] + baseDir[1] * baseDir[1] + baseDir[2] * baseDir[2]);
    if (bLen <= 1e-4f) {
        outDir[0] = 1.0f;
        outDir[1] = 0.0f;
        outDir[2] = 0.0f;
        return;
    }
    const float fx = baseDir[0] / bLen;
    const float fy = baseDir[1] / bLen;
    const float fz = baseDir[2] / bLen;
    if (coneHalfAngleDeg <= 0.01f && std::fabs(recoilClimbDeg) <= 0.01f) {
        outDir[0] = fx;
        outDir[1] = fy;
        outDir[2] = fz;
        return;
    }

    // Orthonormal tangent basis (right, up, forward) invariant to vertical aim pitch
    const float refX = (std::fabs(fz) < 0.95f) ? 0.0f : 1.0f;
    const float refY = 0.0f;
    const float refZ = (std::fabs(fz) < 0.95f) ? 1.0f : 0.0f;
    float rx = fy * refZ - fz * refY;
    float ry = fz * refX - fx * refZ;
    float rz = fx * refY - fy * refX;
    const float rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
    if (rLen <= 1e-4f) {
        outDir[0] = fx;
        outDir[1] = fy;
        outDir[2] = fz;
        return;
    }
    rx /= rLen;
    ry /= rLen;
    rz /= rLen;

    float ux = ry * fz - rz * fy;
    float uy = rz * fx - rx * fz;
    float uz = rx * fy - ry * fx;

    // Subtle upward recoil climb along local up vector
    const float climbRad = recoilClimbDeg * 0.0174532925f;
    float ax = fx + ux * std::tan(climbRad);
    float ay = fy + uy * std::tan(climbRad);
    float az = fz + uz * std::tan(climbRad);
    const float aLen = std::sqrt(ax * ax + ay * ay + az * az);
    if (aLen > 1e-4f) {
        ax /= aLen;
        ay /= aLen;
        az /= aLen;
        ux = ry * az - rz * ay;
        uy = rz * ax - rx * az;
        uz = rx * ay - ry * ax;
    } else {
        ax = fx;
        ay = fy;
        az = fz;
    }

    const float coneRad = coneHalfAngleDeg * 0.0174532925f;
    const float u1 = (std::max)(NextRand01(prng), 1e-5f);
    const float phi = NextRand01(prng) * 6.283185307f;
    const float radialFrac = outerWarningRing
        ? (0.62f + 0.38f * std::sqrt(u1))
        : (std::min)(1.0f, std::sqrt(-2.0f * std::log(u1)) * 0.46f);
    const float theta = radialFrac * coneRad;
    const float sinT = std::sin(theta);
    const float cosT = std::cos(theta);
    const float cosP = std::cos(phi);
    const float sinP = std::sin(phi);

    const float ox = ax * cosT + (rx * cosP + ux * sinP) * sinT;
    const float oy = ay * cosT + (ry * cosP + uy * sinP) * sinT;
    const float oz = az * cosT + (rz * cosP + uz * sinP) * sinT;
    const float oLen = std::sqrt(ox * ox + oy * oy + oz * oz);
    if (oLen > 1e-4f) {
        outDir[0] = ox / oLen;
        outDir[1] = oy / oLen;
        outDir[2] = oz / oLen;
    } else {
        outDir[0] = ax;
        outDir[1] = ay;
        outDir[2] = az;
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
                                    ULONGLONG& ioYieldStartMs,
                                    ULONGLONG& ioYieldIgnoreUntilMs,
                                    float moveDir[3],
                                    float& ioSpeed01,
                                    bool closeDisentangleOnly = false) noexcept {
    if (!bots || botCount == 0u || ioSpeed01 <= 0.01f) return;

    float steerX = 0.0f;
    float steerY = 0.0f;
    bool shouldYield = false;
    float closestHigherPriDist = 1e6f;
    float closestEntangleDist = 10.0f;
    float entangleToX = 1.0f;
    float entangleToY = 0.0f;
    size_t entangleOtherIdx = kMaxBotSlots + 99u;

    auto accumulateAlly = [&](size_t otherIdx, const float otherPos[3], int otherPriority, bool otherStationary, float fallbackAng) {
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

        const float entangleThresh = (otherIdx < kMaxBotSlots) ? 0.92f : 0.78f;
        if (d < entangleThresh && d < closestEntangleDist) {
            closestEntangleDist = d;
            entangleToX = toX;
            entangleToY = toY;
            entangleOtherIdx = otherIdx;
        }
        if (closeDisentangleOnly) {
            return;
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
            bool chosen = false;
            if ((otherStationary || otherPriority >= 100) && isDx11 && exeBase != 0 && !g_losDisabledByErr) {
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
                const float cross = moveDir[0] * toY - moveDir[1] * toX; // >0 => ally is on left of forward; +r points right (away)
                if (std::fabs(cross) > 0.12f) {
                    sideSign = (cross > 0.0f) ? 1.0f : -1.0f;
                } else {
                    // Collinear head-on / single-file: break symmetry with opposite world-space perpendiculars
                    const float wPerpX = -toY;
                    const float wPerpY =  toX;
                    sideSign = ((rX * wPerpX + rY * wPerpY) >= 0.0f) ? 1.0f : -1.0f;
                }
            }
            const float tanW = ((avoidRange - d) / avoidRange) * ((otherStationary ? 0.90f : 0.65f) + 0.65f * fwdDot);
            steerX += (rX * sideSign) * tanW;
            steerY += (rY * sideSign) * tanW;
        }
        if (!otherStationary && d >= 0.82f && d < 1.10f && fwdDot > 0.45f &&
            otherPriority > selfPriority && nowMs >= ioYieldIgnoreUntilMs) {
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
        accumulateAlly(k, otherPos, otherPri, otherStationary, static_cast<float>((selfIdx + k) % 8u) * 0.785398f);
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
            accumulateAlly(kMaxBotSlots + 99u, playerPos, 100, playerStationary, static_cast<float>(selfIdx % 8u) * 0.785398f);
        }
    }

    // Hard close-range capsule separation: never yield or silently drop separation when models are already overlapping
    if (closestEntangleDist < 0.95f) {
        const float parity = (selfIdx < entangleOtherIdx) ? 1.0f : -1.0f;
        float sepX = -entangleToX + (-entangleToY * parity) * 0.55f;
        float sepY = -entangleToY + ( entangleToX * parity) * 0.55f;
        const float sepLen = std::sqrt(sepX * sepX + sepY * sepY);
        if (sepLen > 1e-4f) {
            sepX /= sepLen;
            sepY /= sepLen;
        } else {
            sepX = -entangleToX;
            sepY = -entangleToY;
        }
        float chosenX = sepX;
        float chosenY = sepY;
        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
            static constexpr float kSepProbeAng[7]{ 0.0f, 0.785398f, -0.785398f, 1.570796f, -1.570796f, 2.356194f, -2.356194f };
            const float rStart[3]{ selfPos[0], selfPos[1], selfPos[2] + 0.68f };
            for (int a = 0; a < 7; ++a) {
                const float ang = kSepProbeAng[a] * parity;
                const float ca = std::cos(ang), sa = std::sin(ang);
                const float cx = sepX * ca - sepY * sa;
                const float cy = sepX * sa + sepY * ca;
                const float rEnd[3]{ rStart[0] + cx * 1.05f, rStart[1] + cy * 1.05f, rStart[2] };
                bool clr = true;
                uint32_t hh = 0, rh = 0, ex = 0;
                if (!SehCheckLosDx11(exeBase, rStart, rEnd, selfGao, 0, &clr, &hh, &rh, &ex) || clr) {
                    chosenX = cx;
                    chosenY = cy;
                    break;
                }
            }
        }
        moveDir[0] = chosenX;
        moveDir[1] = chosenY;
        ioSpeed01 = (std::max)(ioSpeed01, 0.72f);
        ioYieldUntilMs = 0ull;
        ioYieldStartMs = 0ull;
        return;
    }

    if (closeDisentangleOnly) {
        return;
    }

    const float steerLen = std::sqrt(steerX * steerX + steerY * steerY);
    if (steerLen > 1e-4f) {
        const float blend = (steerLen > 0.95f) ? 0.95f : steerLen;
        float candX = moveDir[0] + (steerX / steerLen) * blend;
        float candY = moveDir[1] + (steerY / steerLen) * blend;
        const float mlen = std::sqrt(candX * candX + candY * candY);
        if (mlen > 1e-4f) {
            candX /= mlen;
            candY /= mlen;
            auto isRayClear = [&](float cx, float cy) -> bool {
                if (!isDx11 || exeBase == 0 || g_losDisabledByErr) return true;
                const float rStart[3]{ selfPos[0], selfPos[1], selfPos[2] + 0.68f };
                const float rEnd[3]{ rStart[0] + cx * 1.20f, rStart[1] + cy * 1.20f, rStart[2] };
                bool clr = true;
                uint32_t hh = 0, rh = 0, ex = 0;
                if (!SehCheckLosDx11(exeBase, rStart, rEnd, selfGao, 0, &clr, &hh, &rh, &ex)) return true;
                return clr;
            };
            if (isRayClear(candX, candY)) {
                moveDir[0] = candX;
                moveDir[1] = candY;
            } else {
                const float slen = std::sqrt(steerX * steerX + steerY * steerY);
                const float sx = steerX / slen;
                const float sy = steerY / slen;
                const float pLeftX = -sy, pLeftY = sx;
                const float pRightX = sy, pRightY = -sx;
                if (isRayClear(pLeftX, pLeftY)) {
                    moveDir[0] = pLeftX;
                    moveDir[1] = pLeftY;
                } else if (isRayClear(pRightX, pRightY)) {
                    moveDir[0] = pRightX;
                    moveDir[1] = pRightY;
                } else if (isRayClear(-sx, -sy)) {
                    // Wall blocks preferred steer side; reverse away rather than ramming teammate
                    moveDir[0] = sx;
                    moveDir[1] = sy;
                }
            }
        }
    }

    if (nowMs < ioYieldIgnoreUntilMs) {
        ioYieldUntilMs = 0ull;
        ioYieldStartMs = 0ull;
    } else if (shouldYield || nowMs < ioYieldUntilMs) {
        if (ioYieldStartMs == 0ull) {
            ioYieldStartMs = nowMs;
        }
        if ((nowMs - ioYieldStartMs) >= 850ull) {
            ioYieldUntilMs = 0ull;
            ioYieldStartMs = 0ull;
            ioYieldIgnoreUntilMs = nowMs + 1800ull;
        } else if (closestHigherPriDist < 1.25f) {
            ioSpeed01 = 0.0f;
        } else {
            ioSpeed01 *= 0.45f;
        }
    } else {
        ioYieldStartMs = 0ull;
    }
}

static bool IsGoalBlacklisted(const BotAiState& st, const float pos[3], ULONGLONG nowMs) noexcept {
    for (uint32_t k = 0u; k < 4u; ++k) {
        if (st.badGoalExpireMs[k] > nowMs) {
            const float dx = pos[0] - st.badGoalPos[k][0];
            const float dy = pos[1] - st.badGoalPos[k][1];
            if ((dx * dx + dy * dy) < (3.8f * 3.8f)) {
                return true;
            }
        }
    }
    return false;
}

static void BlacklistGoal(BotAiState& st, const float pos[3], ULONGLONG nowMs, ULONGLONG durationMs = 20000ull) noexcept {
    const uint8_t slot = st.badGoalNextSlot & 3u;
    st.badGoalPos[slot][0] = pos[0];
    st.badGoalPos[slot][1] = pos[1];
    st.badGoalPos[slot][2] = pos[2];
    st.badGoalExpireMs[slot] = nowMs + durationMs;
    st.badGoalNextSlot = static_cast<uint8_t>((slot + 1u) & 3u);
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
                    uint32_t startIdx = (wpCnt > 1u && !isTripleAt(st.navWaypoints, wpCnt, 0u)) ? 1u : 0u;
                    while (startIdx + 1u < wpCnt && !isTripleAt(st.navWaypoints, wpCnt, startIdx)) {
                        const float wdx = st.navWaypoints[startIdx].pos[0] - botPos[0];
                        const float wdy = st.navWaypoints[startIdx].pos[1] - botPos[1];
                        const float wDistSq = wdx * wdx + wdy * wdy;
                        const float ndx = st.navWaypoints[startIdx + 1u].pos[0] - st.navWaypoints[startIdx].pos[0];
                        const float ndy = st.navWaypoints[startIdx + 1u].pos[1] - st.navWaypoints[startIdx].pos[1];
                        const float nlen = std::sqrt(ndx * ndx + ndy * ndy);
                        const bool behindSegment =
                            (wDistSq < (4.5f * 4.5f)) &&
                            (nlen > 0.25f) &&
                            ((wdx * (ndx / nlen) + wdy * (ndy / nlen)) < 0.0f);
                        if (wDistSq < (1.65f * 1.65f) || behindSegment) {
                            ++startIdx;
                        } else {
                            break;
                        }
                    }
                    st.navWaypointIdx = startIdx;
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

    if (useNavMesh && !g_navDisabledByErr && !st.crossingActive && directDist > 2.2f && st.pendingPathObj == 0 && st.detourTimerSec <= 0.0f) {
        const bool needRepath = !st.hasNavGoal ||
                                (st.navWaypointIdx >= st.navWaypointCount) ||
                                (!approachingTriple && (goalShift > 4.5f || (nowMs - st.lastNavReqMs >= 7500ull)));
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

    const bool hasActiveNavPath = (st.navWaypointIdx < st.navWaypointCount);
    const float segDz = steerTarget[2] - botPos[2];
    const float absSegDz = std::fabs(segDz);
    const bool onStairsOrSlope =
        hasActiveNavPath &&
        (len > 0.15f && len < 6.0f) &&
        (absSegDz > 0.35f) &&
        ((absSegDz / len) > 0.16f);

    auto DirToOctant = [](float vx, float vy) -> uint8_t {
        float ang = std::atan2(vy, vx);
        if (ang < 0.0f) ang += 6.2831853f;
        return static_cast<uint8_t>(static_cast<int>(ang / 0.78539816f + 0.5f) & 7);
    };
    if (st.hasTrapAnchor) {
        const float tdx = botPos[0] - st.trapAnchorPos[0];
        const float tdy = botPos[1] - st.trapAnchorPos[1];
        if ((tdx * tdx + tdy * tdy) >= (4.5f * 4.5f)) {
            st.hasTrapAnchor = false;
            st.failedDirMask = 0u;
            st.lastOrbitEscOct = 0xFFu;
        }
    }

    // 4. Snappy stuck detector (0.24s) with physical backtrack, failed-octant memory & raycast-guided escape side
    if (!st.hasStuckRef) {
        st.stuckRefPos[0] = botPos[0];
        st.stuckRefPos[1] = botPos[1];
        st.stuckRefPos[2] = botPos[2];
        st.hasStuckRef = true;
        st.stuckTimerSec = 0.0f;
    } else {
        st.stuckTimerSec += dt;
        if (st.stuckTimerSec >= 0.24f) {
            const float sdx = botPos[0] - st.stuckRefPos[0];
            const float sdy = botPos[1] - st.stuckRefPos[1];
            const float moved = std::sqrt(sdx * sdx + sdy * sdy);
            st.stuckRefPos[0] = botPos[0];
            st.stuckRefPos[1] = botPos[1];
            st.stuckRefPos[2] = botPos[2];
            st.stuckTimerSec = 0.0f;
            if (moved < 0.14f && directDist > 0.35f) {
                if (st.consecStuckCount < 250u) ++st.consecStuckCount;
                if (!st.hasTrapAnchor) {
                    st.trapAnchorPos[0] = botPos[0];
                    st.trapAnchorPos[1] = botPos[1];
                    st.hasTrapAnchor = true;
                }
                const bool hadActiveDetour = (st.detourTimerSec > 0.0f) &&
                    ((st.detourWorldDir[0] * st.detourWorldDir[0] + st.detourWorldDir[1] * st.detourWorldDir[1]) > 0.01f);
                const float prevDetX = st.detourWorldDir[0];
                const float prevDetY = st.detourWorldDir[1];
                const float baseX = hadActiveDetour ? prevDetX : dirX;
                const float baseY = hadActiveDetour ? prevDetY : dirY;
                const uint8_t blkOct = DirToOctant(baseX, baseY);
                st.failedDirMask |= static_cast<uint8_t>(1u << blkOct);
                if (st.failedDirMask == 0xFFu) {
                    st.failedDirMask = static_cast<uint8_t>(1u << blkOct);
                }

                bool pickedEscape = false;
                if (st.consecStuckCount >= 2u && st.hasLastGoodMoveDir) {
                    const float btX = -st.lastGoodMoveDir[0];
                    const float btY = -st.lastGoodMoveDir[1];
                    if ((st.failedDirMask & static_cast<uint8_t>(1u << DirToOctant(btX, btY))) == 0u) {
                        st.detourWorldDir[0] = btX;
                        st.detourWorldDir[1] = btY;
                        pickedEscape = true;
                    }
                }
                const float s = (st.detourSign >= 0.0f) ? 1.0f : -1.0f;
                const float candRear[7]{
                    3.1415926f,
                    2.3562f * s, -2.3562f * s,
                    1.5708f * s, -1.5708f * s,
                    0.7854f * s, -0.7854f * s
                };
                const float candFwd[7]{
                    1.5708f * s, -1.5708f * s,
                    2.0944f * s, -2.0944f * s,
                    2.6180f * s, -2.6180f * s,
                    3.1415926f
                };
                const float* candAngles = (st.consecStuckCount >= 2u) ? candRear : candFwd;
                if (!pickedEscape && isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                    const float passDist[2]{ 2.40f, 1.45f };
                    for (int pass = 0; pass < 2 && !pickedEscape; ++pass) {
                        const float probeLen = passDist[pass];
                        for (int aIdx = 0; aIdx < 7; ++aIdx) {
                            const float ang = candAngles[aIdx];
                            const float ca = std::cos(ang), sa = std::sin(ang);
                            const float cx = baseX * ca - baseY * sa;
                            const float cy = baseX * sa + baseY * ca;
                            if (hadActiveDetour && ((cx * prevDetX + cy * prevDetY) > 0.64f)) {
                                continue;
                            }
                            if ((st.failedDirMask & static_cast<uint8_t>(1u << DirToOctant(cx, cy))) != 0u) {
                                continue;
                            }
                            const float sKnee[3]{ botPos[0], botPos[1], botPos[2] + 0.36f };
                            const float eKnee[3]{ sKnee[0] + cx * probeLen, sKnee[1] + cy * probeLen, sKnee[2] };
                            const float sLow[3]{ botPos[0], botPos[1], botPos[2] + 0.68f };
                            const float eLow[3]{ sLow[0] + cx * probeLen, sLow[1] + cy * probeLen, sLow[2] };
                            const float sHigh[3]{ botPos[0], botPos[1], botPos[2] + 1.15f };
                            const float eHigh[3]{ sHigh[0] + cx * probeLen, sHigh[1] + cy * probeLen, sHigh[2] };
                            bool clrKnee = false, clrLow = false, clrHigh = false;
                            uint32_t h = 0, rh = 0, ex = 0;
                            if (SehCheckLosDx11(exeBase, sKnee, eKnee, botGao, 0, &clrKnee, &h, &rh, &ex) && clrKnee &&
                                SehCheckLosDx11(exeBase, sLow, eLow, botGao, 0, &clrLow, &h, &rh, &ex) && clrLow &&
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
                    static constexpr int kFallbackOffs[7]{ 4, 3, 5, 2, 6, 1, 7 };
                    uint8_t escOct = static_cast<uint8_t>((blkOct + 4u) & 7u);
                    for (int offIdx = 0; offIdx < 7; ++offIdx) {
                        const uint8_t candOct = static_cast<uint8_t>((blkOct + static_cast<uint8_t>(kFallbackOffs[offIdx])) & 7u);
                        if ((st.failedDirMask & static_cast<uint8_t>(1u << candOct)) == 0u) {
                            escOct = candOct;
                            break;
                        }
                    }
                    const float fbAng = static_cast<float>(escOct) * 0.78539816f;
                    st.detourWorldDir[0] = std::cos(fbAng);
                    st.detourWorldDir[1] = std::sin(fbAng);
                    st.detourSign = -st.detourSign;
                }
                st.detourTimerSec = (st.consecStuckCount >= 2u) ? 1.55f : 1.05f;
                if (st.consecStuckCount >= 2u) {
                    st.navWaypointCount = 0u;
                    st.navWaypointIdx = 0u;
                    st.objAvoidUntilMs = nowMs + 25000ull;
                    BlacklistGoal(st, goalPos, nowMs, 20000ull);
                    if (st.hasPatrolGoal) {
                        const float pgdx = st.patrolGoalPos[0] - goalPos[0];
                        const float pgdy = st.patrolGoalPos[1] - goalPos[1];
                        if ((pgdx * pgdx + pgdy * pgdy) < (2.0f * 2.0f)) {
                            st.hasPatrolGoal = false;
                            st.tacTimerSec = 0.0f;
                        }
                    }
                }
                st.hasNavGoal = false; // force fresh nav request
            } else if (moved >= 0.20f) {
                st.consecStuckCount = 0u;
                st.lastGoodMoveDir[0] = sdx / moved;
                st.lastGoodMoveDir[1] = sdy / moved;
                st.hasLastGoodMoveDir = true;
                if (st.detourTimerSec <= 0.0f) {
                    st.detourWorldDir[0] = 0.0f;
                    st.detourWorldDir[1] = 0.0f;
                }
            }
        }
    }

    // 4b. 250ms x 16 sliding-window Orbit / Spin-Loop & stalled-progress detector + 20s bad-goal blacklisting
    if (st.orbitLastSampleMs == 0ull || nowMs >= st.orbitLastSampleMs + 250ull) {
        if (st.orbitRingCount > 0u) {
            const uint32_t prevIdx = (st.orbitRingHead + BotAiState::kOrbitRingCap - 1u) % BotAiState::kOrbitRingCap;
            const float sdx = botPos[0] - st.orbitRingX[prevIdx];
            const float sdy = botPos[1] - st.orbitRingY[prevIdx];
            if ((sdx * sdx + sdy * sdy) > 36.0f) {
                st.orbitRingHead = 0u;
                st.orbitRingCount = 0u;
            }
        }
        st.orbitRingX[st.orbitRingHead] = botPos[0];
        st.orbitRingY[st.orbitRingHead] = botPos[1];
        st.orbitRingHead = (st.orbitRingHead + 1u) % BotAiState::kOrbitRingCap;
        if (st.orbitRingCount < BotAiState::kOrbitRingCap) {
            ++st.orbitRingCount;
        }
        st.orbitLastSampleMs = nowMs;

        if (st.orbitRingCount >= 4u && directDist > 0.35f) {
            const uint32_t idxNew = (st.orbitRingHead + BotAiState::kOrbitRingCap - 1u) % BotAiState::kOrbitRingCap;
            const uint32_t idxOld = (st.orbitRingHead + BotAiState::kOrbitRingCap - 4u) % BotAiState::kOrbitRingCap;
            const float rdx = st.orbitRingX[idxNew] - st.orbitRingX[idxOld];
            const float rdy = st.orbitRingY[idxNew] - st.orbitRingY[idxOld];
            const float net075 = std::sqrt(rdx * rdx + rdy * rdy);
            if (net075 <= 0.25f) {
                float maxDisp075Sq = rdx * rdx + rdy * rdy;
                for (uint32_t k = 1u; k < 4u; ++k) {
                    const uint32_t ik = (idxOld + k) % BotAiState::kOrbitRingCap;
                    const float mx = st.orbitRingX[ik] - st.orbitRingX[idxOld];
                    const float my = st.orbitRingY[ik] - st.orbitRingY[idxOld];
                    const float dSq = mx * mx + my * my;
                    if (dSq > maxDisp075Sq) maxDisp075Sq = dSq;
                }
                if (maxDisp075Sq <= (0.30f * 0.30f)) {
                    if (!st.hasTrapAnchor) {
                        st.trapAnchorPos[0] = botPos[0];
                        st.trapAnchorPos[1] = botPos[1];
                        st.hasTrapAnchor = true;
                    }
                    const bool hadDet = (st.detourTimerSec > 0.0f) &&
                        ((st.detourWorldDir[0] * st.detourWorldDir[0] + st.detourWorldDir[1] * st.detourWorldDir[1]) > 0.01f);
                    const float actX = hadDet ? st.detourWorldDir[0] : dirX;
                    const float actY = hadDet ? st.detourWorldDir[1] : dirY;
                    const uint8_t blkOct = DirToOctant(actX, actY);
                    st.failedDirMask |= static_cast<uint8_t>(1u << blkOct);
                    if (st.failedDirMask == 0xFFu) {
                        st.failedDirMask = static_cast<uint8_t>(1u << blkOct);
                    }
                    static constexpr int kCreepOffs[7]{ 4, 3, 5, 2, 6, 1, 7 };
                    uint8_t escOct = static_cast<uint8_t>((blkOct + 4u) & 7u);
                    bool pickedCreep = false;
                    for (int oi = 0; oi < 7; ++oi) {
                        const uint8_t candOct = static_cast<uint8_t>((blkOct + static_cast<uint8_t>(kCreepOffs[oi])) & 7u);
                        if ((st.failedDirMask & static_cast<uint8_t>(1u << candOct)) != 0u) continue;
                        if (!pickedCreep) {
                            escOct = candOct;
                            pickedCreep = true;
                        }
                        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                            const float ang = static_cast<float>(candOct) * 0.78539816f;
                            const float cx = std::cos(ang), cy = std::sin(ang);
                            const float sKnee[3]{ botPos[0], botPos[1], botPos[2] + 0.36f };
                            const float eKnee[3]{ sKnee[0] + cx * 2.0f, sKnee[1] + cy * 2.0f, sKnee[2] };
                            const float sHigh[3]{ botPos[0], botPos[1], botPos[2] + 1.15f };
                            const float eHigh[3]{ sHigh[0] + cx * 2.0f, sHigh[1] + cy * 2.0f, sHigh[2] };
                            bool clrK = false, clrH = false;
                            uint32_t hh = 0, rh = 0, ex = 0;
                            if (SehCheckLosDx11(exeBase, sKnee, eKnee, botGao, 0, &clrK, &hh, &rh, &ex) && clrK &&
                                SehCheckLosDx11(exeBase, sHigh, eHigh, botGao, 0, &clrH, &hh, &rh, &ex) && clrH) {
                                escOct = candOct;
                                break;
                            }
                        } else {
                            break;
                        }
                    }
                    const float escAng = static_cast<float>(escOct) * 0.78539816f;
                    st.detourWorldDir[0] = std::cos(escAng);
                    st.detourWorldDir[1] = std::sin(escAng);
                    st.detourSign = -st.detourSign;
                    st.detourTimerSec = 1.25f;
                    st.hasNavGoal = false;
                    st.navWaypointCount = 0u;
                    st.navWaypointIdx = 0u;
                }
            }
        }

        if (st.orbitRingCount >= 6u) {
            const uint32_t startIdx = (st.orbitRingCount == BotAiState::kOrbitRingCap) ? st.orbitRingHead : 0u;
            float sumX = 0.0f;
            float sumY = 0.0f;
            float pathLen = 0.0f;
            float prevX = st.orbitRingX[startIdx];
            float prevY = st.orbitRingY[startIdx];
            sumX += prevX;
            sumY += prevY;
            for (uint32_t i = 1u; i < st.orbitRingCount; ++i) {
                const uint32_t idx = (startIdx + i) % BotAiState::kOrbitRingCap;
                const float x = st.orbitRingX[idx];
                const float y = st.orbitRingY[idx];
                sumX += x;
                sumY += y;
                const float segDx = x - prevX;
                const float segDy = y - prevY;
                pathLen += std::sqrt(segDx * segDx + segDy * segDy);
                prevX = x;
                prevY = y;
            }
            const float invCount = 1.0f / static_cast<float>(st.orbitRingCount);
            const float centX = sumX * invCount;
            const float centY = sumY * invCount;
            const float firstX = st.orbitRingX[startIdx];
            const float firstY = st.orbitRingY[startIdx];
            const float ndx = prevX - firstX;
            const float ndy = prevY - firstY;
            const float netDisp = std::sqrt(ndx * ndx + ndy * ndy);

            float maxRadiusSq = 0.0f;
            for (uint32_t i = 0u; i < st.orbitRingCount; ++i) {
                const uint32_t idx = (startIdx + i) % BotAiState::kOrbitRingCap;
                const float rdx = st.orbitRingX[idx] - centX;
                const float rdy = st.orbitRingY[idx] - centY;
                const float rSq = rdx * rdx + rdy * rdy;
                if (rSq > maxRadiusSq) {
                    maxRadiusSq = rSq;
                }
            }
            const float maxRadius = std::sqrt(maxRadiusSq);
            const bool orbiting = (st.orbitRingCount >= 6u &&
                                   pathLen >= 3.0f &&
                                   netDisp <= 1.9f &&
                                   (netDisp / pathLen) <= 0.34f &&
                                   maxRadius <= 2.9f);
            const bool stalledProgress = (pathLen >= 1.2f &&
                                          netDisp <= 0.90f &&
                                          directDist > 0.90f);
            if (orbiting || stalledProgress) {
                BlacklistGoal(st, goalPos, nowMs, 20000ull);
                st.objAvoidUntilMs = nowMs + 25000ull;
                st.hasPatrolGoal = false;
                st.hasNavGoal = false;
                st.navWaypointCount = 0u;
                st.navWaypointIdx = 0u;
                st.tacTimerSec = 0.0f;
                st.orbitRingHead = 0u;
                st.orbitRingCount = 0u;
                st.orbitLastSampleMs = nowMs;
                st.consecStuckCount = 0u;
                if (!st.hasTrapAnchor) {
                    st.trapAnchorPos[0] = botPos[0];
                    st.trapAnchorPos[1] = botPos[1];
                    st.hasTrapAnchor = true;
                }
                const uint8_t curDirOct = DirToOctant(dirX, dirY);
                st.failedDirMask |= static_cast<uint8_t>(1u << curDirOct);
                if (st.lastOrbitEscOct < 8u) {
                    st.failedDirMask |= static_cast<uint8_t>(1u << st.lastOrbitEscOct);
                }
                if (st.failedDirMask == 0xFFu) {
                    st.failedDirMask = static_cast<uint8_t>(1u << curDirOct);
                }

                static constexpr int kOrbFbOffs[7]{ 4, 3, 5, 2, 6, 1, 7 };
                uint8_t fbOrbOct = static_cast<uint8_t>((curDirOct + 4u) & 7u);
                for (int offIdx = 0; offIdx < 7; ++offIdx) {
                    const uint8_t candOct = static_cast<uint8_t>((curDirOct + static_cast<uint8_t>(kOrbFbOffs[offIdx])) & 7u);
                    if ((st.failedDirMask & static_cast<uint8_t>(1u << candOct)) == 0u) {
                        fbOrbOct = candOct;
                        break;
                    }
                }
                const float fbOrbAng = static_cast<float>(fbOrbOct) * 0.78539816f;
                float escX = std::cos(fbOrbAng);
                float escY = std::sin(fbOrbAng);
                if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                    float awayCentX = botPos[0] - centX;
                    float awayCentY = botPos[1] - centY;
                    const float awayCentLen = std::sqrt(awayCentX * awayCentX + awayCentY * awayCentY);
                    if (awayCentLen > 0.05f) {
                        awayCentX /= awayCentLen;
                        awayCentY /= awayCentLen;
                    } else {
                        awayCentX = 0.0f;
                        awayCentY = 0.0f;
                    }

                    bool foundCorridor = false;
                    float bestScore = -1e9f;
                    for (int k = 0; k < 8; ++k) {
                        const float ang = static_cast<float>(k) * 0.78539816f;
                        const float cx = std::cos(ang);
                        const float cy = std::sin(ang);
                        auto checkCorridor = [&](float distM) -> bool {
                            const float sKnee[3]{ botPos[0], botPos[1], botPos[2] + 0.36f };
                            const float eKnee[3]{ sKnee[0] + cx * distM, sKnee[1] + cy * distM, sKnee[2] };
                            const float sLow[3]{ botPos[0], botPos[1], botPos[2] + 0.68f };
                            const float eLow[3]{ sLow[0] + cx * distM, sLow[1] + cy * distM, sLow[2] };
                            const float sHigh[3]{ botPos[0], botPos[1], botPos[2] + 1.15f };
                            const float eHigh[3]{ sHigh[0] + cx * distM, sHigh[1] + cy * distM, sHigh[2] };
                            bool clrKnee = false, clrLow = false, clrHigh = false;
                            uint32_t h = 0, rh = 0, ex = 0;
                            return SehCheckLosDx11(exeBase, sKnee, eKnee, botGao, 0, &clrKnee, &h, &rh, &ex) && clrKnee &&
                                   SehCheckLosDx11(exeBase, sLow, eLow, botGao, 0, &clrLow, &h, &rh, &ex) && clrLow &&
                                   SehCheckLosDx11(exeBase, sHigh, eHigh, botGao, 0, &clrHigh, &h, &rh, &ex) && clrHigh;
                        };

                        float tierBonus = -1.0f;
                        if (checkCorridor(4.5f)) {
                            tierBonus = 2.0f;
                        } else if (checkCorridor(2.2f)) {
                            tierBonus = 0.0f;
                        }
                        if (tierBonus >= 0.0f) {
                            const float failPenalty = ((st.failedDirMask & static_cast<uint8_t>(1u << k)) != 0u) ? -6.0f : 0.0f;
                            const float awayDirDot = -(cx * dirX + cy * dirY);
                            const float awayCentDot = cx * awayCentX + cy * awayCentY;
                            const float slotTie = ((slotIdx & 1u) != 0u)
                                ? ((k < 4) ? 0.25f : -0.25f)
                                : ((k >= 4) ? 0.25f : -0.25f);
                            const float score = tierBonus + failPenalty + awayDirDot + 0.8f * awayCentDot + slotTie + 0.15f * NextRandSigned(st.prngState);
                            if (!foundCorridor || score > bestScore) {
                                foundCorridor = true;
                                bestScore = score;
                                escX = cx;
                                escY = cy;
                            }
                        }
                    }
                }

                st.lastOrbitEscOct = DirToOctant(escX, escY);
                st.detourWorldDir[0] = escX;
                st.detourWorldDir[1] = escY;
                st.detourSign = -st.detourSign;
                st.detourTimerSec = 2.20f;
                st.hasStuckRef = false;
                st.stuckTimerSec = 0.0f;
                if (st.tacState == TacticalState::MoveToCover || st.tacState == TacticalState::EngageOpen) {
                    st.hasCover = false;
                    st.coverId = 0xFFFFFFFFu;
                    st.tacState = TacticalState::Patrol;
                    st.lastCoverSearchMs = nowMs + 3500ull;
                }
                st.hasPatrolGoal = false;
                st.tacTimerSec = 0.0f;
                if (st.navFailCount == 0u) st.navFailCount = 1u;
                if (AutoTest::IsEnabled()) {
                    Core::Logger::Log(
                        "BOT_AI",
                        "Bot[%zu] ORBIT_BREAK (%s) pos=(%.1f,%.1f) L=%.1fm D=%.1fm R=%.1fm -> esc=(%.2f,%.2f)",
                        slotIdx + 1, orbiting ? "orbit" : "stall",
                        botPos[0], botPos[1], pathLen, netDisp, maxRadius, escX, escY);
                    Core::Logger::Flush();
                }
            }
        }
    }

    // 5. Close-range whisker avoidance (skipped on stairs/slopes & crossing/ladder triples so NavMesh elevation changes stay smooth)
    const bool stillApproachingTriple = isTripleAt(st.navWaypoints, st.navWaypointCount, st.navWaypointIdx);
    float biasRad = 0.0f;
    if (st.detourTimerSec > 0.0f) {
        const float dLenSq = st.detourWorldDir[0] * st.detourWorldDir[0] + st.detourWorldDir[1] * st.detourWorldDir[1];
        if (dLenSq <= 0.01f) {
            const float ang = st.detourSign * ((st.consecStuckCount >= 2u) ? 1.35f : 0.95f);
            const float ca = std::cos(ang), sa = std::sin(ang);
            st.detourWorldDir[0] = dirX * ca - dirY * sa;
            st.detourWorldDir[1] = dirX * sa + dirY * ca;
        }
        dirX = st.detourWorldDir[0];
        dirY = st.detourWorldDir[1];
        biasRad = 0.0f;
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
                             const float* avoidAllyPos3 = nullptr,
                             uint8_t botPolicy = 0u,
                             uint8_t botClass = 0u,
                             bool isDesignatedHacker = false,
                             bool allowShelterFallback = false,
                             const float (*enemyPositions)[3] = nullptr,
                             size_t enemyCount = 0u,
                             ULONGLONG coverNowMs = 0ull,
                             bool allyHackingNow = false,
                             bool isBackupHacker = false) noexcept {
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

    if (AutoTest::IsEnabled() && candCount > 0u) {
        AutoTest::CoverNodeSample covSamples[kMaxCands]{};
        for (uint32_t sc = 0; sc < candCount; ++sc) {
            covSamples[sc].id = candIds[sc];
            covSamples[sc].pos[0] = candInfos[sc].pos[0];
            covSamples[sc].pos[1] = candInfos[sc].pos[1];
            covSamples[sc].pos[2] = candInfos[sc].pos[2];
            covSamples[sc].outNormal[0] = candInfos[sc].dir[0];
            covSamples[sc].outNormal[1] = candInfos[sc].dir[1];
            covSamples[sc].isHigh = ((candInfos[sc].valid0 & 0x04u) != 0u) ? 0u : 1u;
        }
        AutoTest::RecordDiscoveredCovers(covSamples, candCount);
    }

    uint32_t seenIds[kMaxCands]{};
    for (uint32_t k = 0; k < kMaxCands; ++k) seenIds[k] = 0xFFFFFFFFu;
    size_t seenCount = 0;

    bool foundBest = false;
    float bestScore = -1e9f;
    bool v7LoggedKillLineAvoid = false;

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
                if (k == slotIdx || allStates[k].boundEntity == 0u) continue;
                if (allStates[k].lastAbortedCoverId == covId && coverNowMs != 0ull && coverNowMs < allStates[k].lastAbortedCoverUntilMs) {
                    const float abDx = botPos[0] - allStates[k].lastAbortedFromPos[0];
                    const float abDy = botPos[1] - allStates[k].lastAbortedFromPos[1];
                    if ((abDx * abDx + abDy * abDy) < (4.5f * 4.5f)) {
                        reserved = true;
                        break;
                    }
                }
                if (!allStates[k].hasCover) continue;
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
        const float minDotThreat = (botPolicy >= 2u && allowShelterFallback) ? 0.25f : 0.40f;
        if (dotThreat < minDotThreat) {
            continue; // wall normal does not shelter bot from enemy direction
        }

        const float rightX = -outNy;
        const float rightY =  outNx;
        const float rightDot = enemyUnitX * rightX + enemyUnitY * rightY;
        int8_t prefSide = (rightDot >= 0.0f) ? 1 : -1;
        bool preferCorner = false;
        float peekPos[3]{ standPos[0], standPos[1], standPos[2] };
        bool peekClear = false;

        const float enemyElevation = targetPos[2] - standPos[2];
        bool isTier2Shelter = false;
        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
            // 1. Tucked shelter check: wall must physically block tucked eye from enemy (raise probe for high-ground threats)
            const float lowTuckedZ = (enemyElevation > 1.5f) ? 0.98f : 0.78f;
            const float shelterEye[3]{
                standPos[0] + outNx * 0.08f,
                standPos[1] + outNy * 0.08f,
                standPos[2] + ((physIsHigh != 0u) ? 1.35f : lowTuckedZ)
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

            if (!peekClear || dotThreat < 0.38f) {
                const float maxTier2Dist = (botPolicy >= 3u) ? 12.0f : 10.0f;
                if (botPolicy >= 2u && allowShelterFallback && distToBot <= maxTier2Dist && dotThreat >= 0.25f) {
                    isTier2Shelter = true;
                    preferCorner = (physIsHigh != 0u);
                    peekPos[0] = standPos[0];
                    peekPos[1] = standPos[1];
                    peekPos[2] = standPos[2];
                } else {
                    continue; // reject dead-end walls the bot cannot peek over or around to engage
                }
            }
        } else {
            peekClear = true;
            preferCorner = (physIsHigh != 0u);
        }

        float score = -1.8f * distToBot + 25.0f * dotThreat;
        if (enemyElevation > 1.5f) {
            if (physIsHigh != 0u) score += 12.0f;
        } else if (physIsHigh == 0u) {
            score += 8.0f;
        }
        if (allowShelterFallback && distToBot > 7.5f) {
            score -= 1.2f * (distToBot - 7.5f);
        }
        if (excludeCoverId != 0xFFFFFFFFu && distToBot >= 5.0f && distToBot <= 16.0f) score += 14.0f;

        if (botPolicy < 2u) {
            if (distToEnemy >= 8.0f && distToEnemy <= 26.0f) score += 15.0f;
        } else {
            // Tier 2 defensive shelter fallback only wins if no Tier 1 firing cover exists
            if (isTier2Shelter) {
                score -= 45.0f;
            }

            // Pillar 3: Class-role spatial positioning (Scout overwatch+high ground, Engineer objective CQB, Rifleman mid-range)
            const float dzAboveTarget = info.pos[2] - targetPos[2];
            if (botPolicy >= 4u) {
                if (dzAboveTarget >= 0.45f) score += (std::min)(18.0f, dzAboveTarget * 7.5f);
                else if (dzAboveTarget <= -0.80f) score -= 8.0f;

                if (botClass == 1u) { // V4 Scout / Sniper
                    if (distToEnemy >= 16.0f && distToEnemy <= 48.0f) {
                        score += 24.0f;
                    } else if (distToEnemy < 13.0f) {
                        if (distToEnemy < toEnemyLen) score -= 18.0f;
                        else if (distToBot <= 8.5f && distToEnemy > toEnemyLen + 1.5f) score += 14.0f;
                    }
                } else if (botClass == 2u) { // V4 Engineer
                    if (distToEnemy >= 9.0f && distToEnemy <= 26.0f) score += 16.0f;
                    if (distToBot <= 8.0f) score += 10.0f;
                } else { // V4 Rifleman
                    if (distToEnemy >= 9.0f && distToEnemy <= 28.0f) score += 16.0f;
                }
            } else {
                if (botClass == 1u) { // Scout / Sniper
                    if (distToEnemy >= 16.0f && distToEnemy <= 42.0f) score += 22.0f;
                    else if (distToEnemy < 11.0f) score -= 22.0f;
                    if (dzAboveTarget >= 0.45f) score += (std::min)(16.0f, dzAboveTarget * 6.0f);
                } else if (botClass == 2u) { // Engineer
                    if (distToEnemy >= 7.0f && distToEnemy <= 22.0f) score += 14.0f;
                } else { // Rifleman
                    if (distToEnemy >= 9.0f && distToEnemy <= 28.0f) score += 16.0f;
                    if (dzAboveTarget >= 0.50f) score += 4.0f;
                }
            }

            // Pillar 2: Objective-centric cover gravity (assault contested terminal / fortify owned terminal)
            if (myObj != nullptr && myObj->valid) {
                const float cdox = myObj->pos[0] - info.pos[0];
                const float cdoy = myObj->pos[1] - info.pos[1];
                const float covDistObj = std::sqrt(cdox * cdox + cdoy * cdoy);
                const float bdox = myObj->pos[0] - botPos[0];
                const float bdoy = myObj->pos[1] - botPos[1];
                const float botDistObj = std::sqrt(bdox * bdox + bdoy * bdoy);
                const float progressToObj = std::clamp(botDistObj - covDistObj, -12.0f, 12.0f);
                score += 1.25f * progressToObj;
                if (myObj->usableLocked) {
                    // Team owns objective -> hold tight defense perimeter around terminal (V6 splits core + forward interdictors; V8 endgame >=60% locks down)
                    if (botPolicy >= 8u && myObj->progress >= 60u) {
                        if (covDistObj >= 6.0f && covDistObj <= 17.0f) score += 26.0f;
                        else if (covDistObj < 6.0f) score += 16.0f;
                        else if (covDistObj > 20.0f) score -= 22.0f;
                    } else if (botPolicy >= 6u && (slotIdx % 3u) == 0u) {
                        if (covDistObj >= 13.0f && covDistObj <= 24.0f) score += 16.0f;
                        else if (covDistObj <= 13.0f) score += 10.0f;
                        else if (covDistObj > 26.0f) score -= 14.0f;
                    } else {
                        if (covDistObj <= 16.0f) score += (botPolicy >= 6u) ? 24.0f : 22.0f;
                        else if (covDistObj > 24.0f) score -= 18.0f;
                    }
                } else {
                    // Neutral or enemy-owned -> assault & support hacker
                    if (covDistObj <= 18.0f) score += 14.0f;
                    if (isDesignatedHacker && covDistObj <= 12.0f) score += 10.0f;
                    if (botPolicy >= 8u && isBackupHacker && covDistObj >= 5.5f && covDistObj <= 12.0f) {
                        score += 22.0f;
                    }
                    if (botPolicy >= 5u) {
                        score += 0.45f * progressToObj;
                        if (covDistObj <= 15.0f) score += 6.0f;
                    }
                }
                if (botClass == 2u && covDistObj <= 14.0f) score += 10.0f;
                if (botPolicy >= 4u && !myObj->usableLocked && myObj->currentUserHandle != 0u && covDistObj <= 16.0f) {
                    score += 14.0f;
                }
            }

            if (botPolicy >= 3u) {
                // V3 Pillar 1: Team death-zone avoidance (avoid repeatedly feeding kill-corridors)
                if (coverNowMs > 0ull) {
                    const float deathHeat = ComputeTeamDeathHeat(botTeam, info.pos, 8.5f, coverNowMs);
                    if (deathHeat > 0.01f) {
                        score -= (std::min)(28.0f, 12.0f * deathHeat);
                    }
                }

                // V3 Pillar 2: Multi-enemy crossfire tiebreaker (prefer multi-angle shelter without emptying cover)
                if (!isTier2Shelter && enemyPositions != nullptr && enemyCount > 0u) {
                    float crossfirePen = 0.0f;
                    for (size_t e = 0; e < enemyCount; ++e) {
                        const float tdx = enemyPositions[e][0] - targetPos[0];
                        const float tdy = enemyPositions[e][1] - targetPos[1];
                        if ((tdx * tdx + tdy * tdy) < (1.5f * 1.5f)) continue;
                        const float oex = enemyPositions[e][0] - info.pos[0];
                        const float oey = enemyPositions[e][1] - info.pos[1];
                        const float oez = std::fabs(enemyPositions[e][2] - info.pos[2]);
                        if (oez > 10.0f) continue;
                        const float oeDist = std::sqrt(oex * oex + oey * oey);
                        if (oeDist < 1.0f || oeDist > 16.0f) continue;
                        const float oDot = threatNx * (oex / oeDist) + threatNy * (oey / oeDist);
                        if (oDot < -0.15f) {
                            crossfirePen += 10.0f;
                        } else if (oDot < 0.10f) {
                            crossfirePen += 5.0f;
                        }
                    }
                    score -= (std::min)(crossfirePen, 15.0f);
                }
                if (botPolicy >= 11u && !isTier2Shelter && enemyPositions != nullptr && enemyCount >= 2u) {
                    int flankCnt = 0;
                    int protCnt = 0;
                    for (size_t e = 0; e < enemyCount; ++e) {
                        const float oex = enemyPositions[e][0] - info.pos[0];
                        const float oey = enemyPositions[e][1] - info.pos[1];
                        const float oez = std::fabs(enemyPositions[e][2] - info.pos[2]);
                        if (oez > 6.0f) continue;
                        const float oeDist = std::sqrt(oex * oex + oey * oey);
                        if (oeDist < 0.8f || oeDist > 32.0f) continue;
                        const float oDot = threatNx * (oex / oeDist) + threatNy * (oey / oeDist);
                        if (oDot < -0.10f) ++flankCnt;
                        else if (oDot >= 0.15f) ++protCnt;
                    }
                    if (flankCnt > 0) {
                        score -= 32.0f * static_cast<float>(flankCnt);
                    } else if (protCnt >= 2) {
                        score += 18.0f;
                    }
                }

                // V3 Pillar 3: Fast snap to close firing cover + safe approach & Engineer survivability
                if (!isTier2Shelter && distToBot <= 6.5f) {
                    score += 6.0f;
                }
                if (distToBot > 4.5f && distToEnemy < 22.0f && toEnemyLen > 1e-3f) {
                    const float appDot = (bdx / distToBot) * (toEnemyX / toEnemyLen) +
                                         (bdy / distToBot) * (toEnemyY / toEnemyLen);
                    if (appDot > 0.65f) {
                        score -= 12.0f;
                    }
                }
                if (allowShelterFallback && distToBot <= 7.0f) {
                    score += 10.0f;
                }
                if (botClass == 2u && distToBot <= 9.0f) {
                    score += 8.0f;
                }
            }

            if (botPolicy >= 4u) {
                // V4 Pillar 1: Corridor transit protection & short-bound snapping
                if (!isTier2Shelter && distToBot <= 7.5f) {
                    score += 12.0f;
                }
                if (distToBot > 8.0f && distToEnemy < 28.0f) {
                    score -= (std::min)(24.0f, 2.4f * (distToBot - 8.0f));
                }
                if (coverNowMs > 0ull) {
                    const float corrHeat = ComputeCorridorDeathHeat(botTeam, botPos, info.pos, 9.0f, coverNowMs);
                    if (corrHeat > 0.25f) {
                        score -= (std::min)(26.0f, 16.0f * corrHeat);
                    }
                }

                // V4 Pillar 2: Squad anti-stacking spacing (avoid clustering in same blast/crossfire arc)
                if (allStates != nullptr && stateCount > 0u) {
                    for (size_t k = 0; k < stateCount; ++k) {
                        if (k == slotIdx || !allStates[k].hasCover) continue;
                        const float sdx = allStates[k].coverStandPos[0] - info.pos[0];
                        const float sdy = allStates[k].coverStandPos[1] - info.pos[1];
                        const float sdz = std::fabs(allStates[k].coverStandPos[2] - info.pos[2]);
                        if (sdz < 2.0f && (sdx * sdx + sdy * sdy) < (4.5f * 4.5f)) {
                            score -= 14.0f;
                            break;
                        }
                    }
                }
            }

            if (botPolicy >= 5u) {
                // V5 Pillar 1: High cover vs elevated platforms (avoid waist-high walls under balcony shooters)
                if ((targetPos[2] - info.pos[2]) >= 2.0f) {
                    score += (physIsHigh != 0u) ? 18.0f : -10.0f;
                }
                // V5 Pillar 2: Live bodyguard cover ring around allied hacker at terminal
                if (myObj != nullptr && myObj->valid && !isDesignatedHacker && allyHackingNow) {
                    const float hox = myObj->pos[0] - info.pos[0];
                    const float hoy = myObj->pos[1] - info.pos[1];
                    if ((hox * hox + hoy * hoy) <= (12.0f * 12.0f)) {
                        score += 18.0f;
                    }
                }
            }
            if (botPolicy >= 6u) {
                // V6 Pillar 1: Off-axis flanking cover-swap (>=25 deg lateral shift around target)
                if (excludeCoverId != 0xFFFFFFFFu && distToBot <= 14.0f && toEnemyLen > 2.0f && distToEnemy > 2.0f) {
                    const float btx = botPos[0] - targetPos[0];
                    const float bty = botPos[1] - targetPos[1];
                    const float itx = info.pos[0] - targetPos[0];
                    const float ity = info.pos[1] - targetPos[1];
                    const float flankCos = (btx * itx + bty * ity) / (toEnemyLen * distToEnemy);
                    if (flankCos <= 0.90f) {
                        score += 14.0f;
                    }
                    if (botPolicy >= 7u && flankCos <= 0.82f) {
                        score += 10.0f;
                    }
                }
                // V6 Pillar 3: Multi-level vertical advantage & under-fire short-snap discipline
                if (std::fabs(targetPos[2] - botPos[2]) >= 1.8f) {
                    if (dzAboveTarget >= 0.5f) {
                        score += 12.0f;
                    } else if (dzAboveTarget <= -1.8f && physIsHigh == 0u) {
                        score -= 8.0f;
                    }
                }
                if (allowShelterFallback && distToBot > 6.0f) {
                    score -= (std::min)(18.0f, 3.0f * (distToBot - 6.0f));
                }
            }
            if (botPolicy >= 7u) {
                // V7 Pillar 1: Directed cover kill-line risk avoidance when shooter angle is actively manned
                if (coverNowMs > 0ull && !(allowShelterFallback && distToBot <= 5.0f)) {
                    bool activeThreat = false;
                    const float risk = ComputeCoverCounterRisk(
                        botTeam, covId, info.pos, enemyPositions, enemyCount, coverNowMs, &activeThreat);
                    if (activeThreat) {
                        score -= (std::min)(24.0f, 20.0f * risk);
                        if (!v7LoggedKillLineAvoid) {
                            v7LoggedKillLineAvoid = true;
                            AutoTest::OnTacticalDecision(0u);
                        }
                    } else if (risk > 0.05f) {
                        score -= (std::min)(10.0f, 8.0f * risk);
                    }
                }
                if (allowShelterFallback && distToBot <= 8.0f) {
                    score += 20.0f;
                }
            }
            if (botPolicy >= 8u) {
                // V8 Pillar 1: Sectored 360-deg bodyguard ring facing outward when an ally is hacking
                if (allyHackingNow && !isDesignatedHacker && myObj != nullptr && myObj->valid) {
                    const float rx = info.pos[0] - myObj->pos[0];
                    const float ry = info.pos[1] - myObj->pos[1];
                    const float rLen = std::sqrt(rx * rx + ry * ry);
                    if (rLen >= 4.0f && rLen <= 14.0f) {
                        // -outN points outward from standPos into the wall/toward approach
                        const float outFaceDot = (-outNx) * (rx / rLen) + (-outNy) * (ry / rLen);
                        if (outFaceDot > 0.0f) {
                            score += 24.0f;
                            if (allStates != nullptr && stateCount > 0u) {
                                bool farFromAllies = true;
                                for (size_t k = 0; k < stateCount; ++k) {
                                    if (k == slotIdx || !allStates[k].hasCover) continue;
                                    const float adx = allStates[k].coverStandPos[0] - info.pos[0];
                                    const float ady = allStates[k].coverStandPos[1] - info.pos[1];
                                    if ((adx * adx + ady * ady) < (5.0f * 5.0f)) {
                                        farFromAllies = false;
                                        break;
                                    }
                                }
                                if (farFromAllies) score += 10.0f;
                            }
                        }
                    }
                }
            }
            if (botPolicy >= 9u && coverNowMs > 0ull && (botTeam == 1u || botTeam == 2u)) {
                const bool slotCounterPush = (slotIdx < kMaxBotSlots && coverNowMs < g_botSpawnMeta[slotIdx].counterPushUntilMs);
                float camperPos[3]{};
                bool hasCamper = false;
                const bool underPressure = IsTeamUnderSpawnPressure(botTeam, coverNowMs, camperPos, &hasCamper, nullptr, botPolicy >= 10u);
                if (slotCounterPush || underPressure) {
                    const float extraCorrHeat = ComputeCorridorDeathHeat(botTeam, botPos, info.pos, 9.5f, coverNowMs);
                    if (extraCorrHeat > 0.20f) {
                        score -= (std::min)(16.0f, 9.0f * extraCorrHeat);
                    }
                    if (hasCamper && g_baseZones.team[botTeam].valid) {
                        const float bcx = camperPos[0] - g_baseZones.team[botTeam].center[0];
                        const float bcy = camperPos[1] - g_baseZones.team[botTeam].center[1];
                        const float cix = info.pos[0] - camperPos[0];
                        const float ciy = info.pos[1] - camperPos[1];
                        const float bcLen = std::sqrt(bcx * bcx + bcy * bcy);
                        const float ciLen = std::sqrt(cix * cix + ciy * ciy);
                        if (bcLen > 2.0f && ciLen >= 9.0f && ciLen <= 34.0f) {
                            const float flankDot = (bcx / bcLen) * (cix / ciLen) + (bcy / bcLen) * (ciy / ciLen);
                            if (flankDot <= 0.64f) { // > ~50 deg off direct base->camper attack axis (side or behind camper)
                                score += 22.0f;
                            }
                        }
                    }
                    if (botPolicy >= 10u && slotCounterPush && !isTier2Shelter && distToBot <= 8.5f) {
                        score += 10.0f;
                    }
                }
                if (botPolicy >= 10u) {
                    // V10 Death-Centroid Repulsion: avoid recently clustered death zones; favor flanking off-axis covers
                    const auto& dmem = g_teamDeathMem[botTeam];
                    float sumX = 0.0f, sumY = 0.0f;
                    uint32_t dCnt45 = 0u;
                    for (size_t dk = 0; dk < dmem.count; ++dk) {
                        const auto& de = dmem.entries[dk];
                        if (de.timeMs != 0ull && coverNowMs >= de.timeMs && (coverNowMs - de.timeMs) <= 45000ull) {
                            sumX += de.pos[0];
                            sumY += de.pos[1];
                            ++dCnt45;
                        }
                    }
                    if (dCnt45 >= 3u) {
                        const float cx = sumX / static_cast<float>(dCnt45);
                        const float cy = sumY / static_cast<float>(dCnt45);
                        float spreadSum = 0.0f;
                        for (size_t dk = 0; dk < dmem.count; ++dk) {
                            const auto& de = dmem.entries[dk];
                            if (de.timeMs != 0ull && coverNowMs >= de.timeMs && (coverNowMs - de.timeMs) <= 45000ull) {
                                const float sdx = de.pos[0] - cx;
                                const float sdy = de.pos[1] - cy;
                                spreadSum += std::sqrt(sdx * sdx + sdy * sdy);
                            }
                        }
                        if ((spreadSum / static_cast<float>(dCnt45)) <= 20.0f) {
                            const float cdx = info.pos[0] - cx;
                            const float cdy = info.pos[1] - cy;
                            const float covDistCent = std::sqrt(cdx * cdx + cdy * cdy);
                            if (covDistCent <= 14.0f) {
                                score -= 20.0f;
                            } else if (covDistCent >= 18.0f && covDistCent <= 35.0f) {
                                score += 16.0f;
                            }
                        }
                    }
                }
            }
        }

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

void SetPluginsDirectory(const std::wstring& pluginsDir) noexcept {
    g_brainHost.SetPluginsDirectory(pluginsDir);
}

void ShutdownBrainHost() noexcept {
    g_brainHost.Shutdown();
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

void RequestDiagMarkDump() noexcept {
    g_diagMarkDumpReq.fetch_add(1u, std::memory_order_acq_rel);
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

SpawnDangerEval EvaluateSpawnCandidate(uint32_t team,
                                       uint8_t botPolicy,
                                       uintptr_t grp,
                                       bool /*isSecondary*/,
                                       const float candPos[3],
                                       uint64_t nowMs) noexcept {
    SpawnDangerEval eval{};
    if ((team != 1u && team != 2u) || !candPos) return eval;

    bool primaryCamped = false;
    const bool disadv = IsTeamUnderSpawnPressure(team, nowMs, nullptr, nullptr, &primaryCamped, botPolicy >= 10u);
    eval.primaryBaseCamped = primaryCamped;
    eval.teamDisadvantaged = disadv;

    if (botPolicy >= 10u) {
        const auto& tp = g_teamPressure[team];
        uint32_t waveCnt = 0u;
        for (ULONGLONG tms : tp.recentWaveDeathMs) {
            if (tms != 0ull && nowMs >= tms && (nowMs - tms) <= 16000ull) {
                ++waveCnt;
            }
        }
        eval.wavePressureActive = (waveCnt >= 2u);
    }

    constexpr ULONGLONG kSpawnDeathTtlMs = 60000ull;
    const auto& mem = g_teamDeathMem[team];
    for (size_t k = 0; k < mem.count; ++k) {
        const auto& e = mem.entries[k];
        if (e.timeMs == 0ull || nowMs < e.timeMs || (nowMs - e.timeMs) > kSpawnDeathTtlMs) continue;
        const float decay = 1.0f - (static_cast<float>(nowMs - e.timeMs) / static_cast<float>(kSpawnDeathTtlMs));
        const float dx = candPos[0] - e.pos[0];
        const float dy = candPos[1] - e.pos[1];
        const float dz = std::fabs(candPos[2] - e.pos[2]);
        const float distSq = dx * dx + dy * dy;
        const bool sameGrp = (grp != 0u && e.spawnGrp == grp);
        if ((distSq <= (26.0f * 26.0f) && dz <= 5.0f) || sameGrp) {
            const float distW = sameGrp ? 1.0f : (1.0f - std::sqrt(distSq) / 28.0f);
            const float w = decay * std::clamp(distW, 0.25f, 1.0f);
            eval.deathHeat += w;
            if (e.lifeSec <= 26.0f || sameGrp) {
                eval.earlyDeathHeat += w * (e.lifeSec <= 26.0f ? 1.5f : 0.75f);
            }
        }
    }
    eval.deathHeat = (std::min)(eval.deathHeat, 4.0f);
    eval.earlyDeathHeat = (std::min)(eval.earlyDeathHeat, 4.0f);

    if (botPolicy >= 10u) {
        const auto& tp = g_teamPressure[team];
        if (grp != 0u) {
            for (const auto& hg : tp.hotGroups) {
                if (hg.grp == grp && hg.untilMs > nowMs) {
                    eval.groupOnHotCooldown = true;
                    break;
                }
            }
        }
        if (tp.rallyGrp != 0u && tp.rallyUntilMs > nowMs) {
            eval.rallySecondaryGrp = tp.rallyGrp;
        }
    }
    return eval;
}

void NotifyBotSpawnedAtGroup(int botSlot,
                             uint32_t team,
                             uint8_t botPolicy,
                             uintptr_t grp,
                             bool isSecondary,
                             bool antiCampRedirect,
                             const float spawnPos[3],
                             uint64_t nowMs) noexcept {
    if ((team != 1u && team != 2u) || !spawnPos) return;
    BotSpawnMeta meta{};
    meta.valid = true;
    meta.team = team;
    meta.spawnGrp = grp;
    meta.spawnPos[0] = spawnPos[0];
    meta.spawnPos[1] = spawnPos[1];
    meta.spawnPos[2] = spawnPos[2];
    meta.spawnTimeMs = nowMs;
    meta.isSecondary = isSecondary;
    meta.antiCampRedirect = antiCampRedirect;
    if (botPolicy >= 9u) {
        bool primaryCamped = false;
        const bool disadv = IsTeamUnderSpawnPressure(team, nowMs, nullptr, nullptr, &primaryCamped);
        if (antiCampRedirect || (isSecondary && (disadv || primaryCamped))) {
            meta.counterPushUntilMs = nowMs + 18000ull;
        }
    }
    if (botSlot >= 0 && static_cast<size_t>(botSlot) < kMaxBotSlots) {
        g_botSpawnMeta[botSlot] = meta;
    } else {
        g_pendingSpawnMeta[g_pendingSpawnMetaCursor % kMaxPendingSpawnMeta] = meta;
        ++g_pendingSpawnMetaCursor;
    }
}

uintptr_t TryLatchRallySecondaryGroup(uint32_t team,
                                      uint8_t botPolicy,
                                      uintptr_t bestSafeSecGrp,
                                      uint64_t nowMs) noexcept {
    if (botPolicy < 10u || (team != 1u && team != 2u)) return 0u;
    auto& tp = g_teamPressure[team];
    if (tp.rallyGrp != 0u && tp.rallyUntilMs > nowMs) {
        bool hot = false;
        for (const auto& hg : tp.hotGroups) {
            if (hg.grp == tp.rallyGrp && hg.untilMs > nowMs) {
                hot = true;
                break;
            }
        }
        if (!hot) return tp.rallyGrp;
        tp.rallyGrp = 0u;
        tp.rallyUntilMs = 0ull;
    }
    if (bestSafeSecGrp == 0u) return 0u;
    uint32_t waveCnt = 0u;
    for (ULONGLONG tms : tp.recentWaveDeathMs) {
        if (tms != 0ull && nowMs >= tms && (nowMs - tms) <= 16000ull) {
            ++waveCnt;
        }
    }
    const bool disadv = IsTeamUnderSpawnPressure(team, nowMs, nullptr, nullptr, nullptr, true);
    if (waveCnt >= 2u || disadv) {
        tp.rallyGrp = bestSafeSecGrp;
        tp.rallyUntilMs = nowMs + 5500ull;
        return tp.rallyGrp;
    }
    return 0u;
}

bool IsTeamSpawnPressured(uint32_t team, uint64_t nowMs) noexcept {
    return IsTeamUnderSpawnPressure(team, nowMs, nullptr, nullptr, nullptr, false);
}

bool IsPosInEnemyBaseZoneSafe(uint32_t myTeam, const float pos[3]) noexcept {
    return IsPosInEnemyBaseZone(myTeam, pos, nullptr);
}

bool IsPosInNonMissionKillZoneSafe(uintptr_t aiBase, const float pos[3], uint32_t team) noexcept {
    const uintptr_t effAi = aiBase ? aiBase : g_lastAiBase.load(std::memory_order_acquire);
    if (!effAi || !pos || (team != 1u && team != 2u)) return false;
    return SehIsPosInNonMissionKillZone(effAi, pos, team);
}

bool IsPosOutsideMapEnvelopeSafe(const float pos[3]) noexcept {
    if (!pos) return false;
    if (!g_baseZones.team[1].valid || !g_baseZones.team[2].valid) return false;
    const TeamBaseZone& z1 = g_baseZones.team[1];
    const TeamBaseZone& z2 = g_baseZones.team[2];
    const float envMinX = (std::min)(z1.minX, z2.minX) - 95.0f;
    const float envMaxX = (std::max)(z1.maxX, z2.maxX) + 95.0f;
    const float envMinY = (std::min)(z1.minY, z2.minY) - 95.0f;
    const float envMaxY = (std::max)(z1.maxY, z2.maxY) + 95.0f;
    const float envMinZ = (std::min)(z1.center[2], z2.center[2]) - 28.0f;
    const float envMaxZ = (std::max)(z1.center[2], z2.center[2]) + 28.0f;
    return (pos[0] < envMinX || pos[0] > envMaxX ||
            pos[1] < envMinY || pos[1] > envMaxY ||
            pos[2] < envMinZ || pos[2] > envMaxZ);
}

bool IsBotSafeForSquadSpawn(size_t slotIdx, uint64_t nowMs) noexcept {
    if (slotIdx >= kMaxBotSlots) return false;
    const BotAiState& st = g_states[slotIdx];
    if (st.boundEntity == 0u) return false;
    if (st.hasLiveContact || st.triggerHeld || st.isInteractingObj || st.inOutOfAreaZone) return false;
    if (st.lastDmgMs != 0ull && nowMs >= st.lastDmgMs && (nowMs - st.lastDmgMs) < 4500ull) return false;
    if (st.lastSeenTargetMs != 0ull && nowMs >= st.lastSeenTargetMs && (nowMs - st.lastSeenTargetMs) < 4000ull) return false;
    return true;
}

void PrepareBotRemoval(size_t slotIdx, uintptr_t aiBase) noexcept {
    if (slotIdx >= kMaxBotSlots) return;
    BotAiState& st = g_states[slotIdx];
    const uintptr_t relAi = aiBase ? aiBase : g_lastAiBase.load(std::memory_order_acquire);
    if (st.pendingPathObj && relAi) {
        SehReleaseNavPath(relAi, st.pendingPathObj);
        st.pendingPathObj = 0;
    }
    const uintptr_t ent = st.boundEntity;
    if (ent && relAi && ValidatePlayerEntity(ent, relAi)) {
        if (st.triggerHeld) {
            ReleaseTriggerForState(st, relAi, ent);
        }
        if (st.isInteractingObj) {
            SehStopBotTerminalInteraction(relAi, ent, st.interactUsableEnt, st.interactUsableHandle, nullptr);
        }
        if (st.inNativeCover) {
            uint32_t exc = 0;
            SehLeaveNativeCover(relAi, ent, &exc);
        }
        SehStopMove(ent, relAi);
    }
    st.ResetForEntity(0, static_cast<uint32_t>(slotIdx));
}

size_t CollectV11EnemySamples(uintptr_t aiBase,
                              const BotSlotView& selfBot,
                              const BotAiState& st,
                              const BotSlotView* bots,
                              size_t botCount,
                              uintptr_t localPlayerEnt,
                              const ActiveObjectiveInfo* myObj,
                              const BotAiState* allStates,
                              size_t stateCount,
                              ULONGLONG nowMs,
                              Perception::EnemySample outSamples[Perception::kMaxTrackedEnemies]) noexcept {
    size_t count = 0u;
    auto addSample = [&](uintptr_t candEnt) {
        if (!candEnt || candEnt == selfBot.entity || count >= Perception::kMaxTrackedEnemies) return;
        for (size_t k = 0u; k < count; ++k) {
            if (outSamples[k].entity == candEnt) return;
        }
        if (!ValidatePlayerEntity(candEnt, aiBase) || !IsEntityAlive(candEnt)) return;
        uint32_t candTeam = 0u;
        Core::SafeRead(candEnt + Game::PlayerOff::kTeam, candTeam);
        if (selfBot.team != 0u && candTeam != 0u && candTeam == selfBot.team) return;

        float candPos[3]{};
        if (!SehReadEntityPos(candEnt, aiBase, candPos)) return;

        Perception::EnemySample s{};
        s.entity = candEnt;
        s.pos[0] = candPos[0];
        s.pos[1] = candPos[1];
        s.pos[2] = candPos[2];
        Core::SafeRead(candEnt + Game::PlayerOff::kHealth2, s.hp);

        uint32_t tgtDes2258 = 0u;
        Core::SafeRead(candEnt + Game::PlayerOff::kPostureDesiredMask, tgtDes2258);
        s.isProne = (tgtDes2258 & (0x1000u | 0x800u)) != 0u;
        s.isCrouched = (tgtDes2258 & 0x02u) != 0u;

        uint16_t candCov = 0u;
        Core::SafeRead(candEnt + Game::PlayerOff::kCoverFlagsCurr, candCov);
        s.inCover = (candCov & 1u) != 0u;

        // Pull multi-LOS cache from SelectTargetEntityV1 (zero extra raycasts)
        for (size_t m = 0u; m < 6u; ++m) {
            if (st.v1CandEnt[m] == candEnt) {
                s.losClear = st.v1CandLos[m];
                break;
            }
        }
        if (!s.losClear && candEnt == st.lastTargetEnt) {
            s.losClear = st.cachedLosClear;
        }

        // Pull velocity & acoustic flags from g_actorAudio
        for (const auto& tr : g_actorAudio) {
            if (tr.valid && tr.ent == candEnt) {
                s.vel[0] = tr.vel[0];
                s.vel[1] = tr.vel[1];
                s.vel[2] = tr.vel[2];
                s.shotRecent = (tr.lastShotMs != 0ull && nowMs >= tr.lastShotMs && (nowMs - tr.lastShotMs) <= 650ull);
                s.sprintRecent = (tr.lastSprintMs != 0ull && nowMs >= tr.lastSprintMs && (nowMs - tr.lastSprintMs) <= 450ull);
                break;
            }
        }

        if (myObj && myObj->valid) {
            uint16_t candHandle = 0u;
            Core::SafeRead(candEnt + Game::EntityOff::kHandle, candHandle);
            if (myObj->currentUserHandle != 0u && candHandle == myObj->currentUserHandle) {
                s.isObjectiveUser = true;
            }
            const float odx = candPos[0] - myObj->pos[0];
            const float ody = candPos[1] - myObj->pos[1];
            if ((odx * odx + ody * ody) <= (16.0f * 16.0f)) {
                s.nearObjective = true;
            }
        }

        if (allStates && bots && stateCount > 0u) {
            const size_t n = (std::min)(botCount, stateCount);
            for (size_t m = 0u; m < n; ++m) {
                if (bots[m].team == selfBot.team && bots[m].entity != selfBot.entity &&
                    allStates[m].lastTargetEnt == candEnt) {
                    s.allyTargeting = true;
                    break;
                }
            }
        }

        if (selfBot.team == 1u || selfBot.team == 2u) {
            const auto& tp = g_teamPressure[selfBot.team];
            if (tp.hasLastCamper && nowMs >= tp.lastCamperMs && (nowMs - tp.lastCamperMs) <= 28000ull) {
                const float cdx = candPos[0] - tp.lastCamperPos[0];
                const float cdy = candPos[1] - tp.lastCamperPos[1];
                if ((cdx * cdx + cdy * cdy) <= (22.0f * 22.0f)) {
                    s.isCamper = true;
                }
            }
        }

        outSamples[count++] = s;
    };

    addSample(localPlayerEnt);
    if (bots) {
        for (size_t j = 0u; j < botCount; ++j) {
            addSample(bots[j].entity);
        }
    }
    uintptr_t entMgr = 0;
    if (Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) && entMgr) {
        Game::EntityTypeVector playerVec{};
        const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                  (Game::EntityMgrOff::kPlayerTypeId - 1u) * Game::EntityMgrOff::kTypeVecStride;
        if (Core::SafeRead(vecAddr, playerVec) && playerVec.count > 0 && playerVec.dataPtr) {
            const uint32_t maxP = std::min<uint32_t>(playerVec.count, 32u);
            for (uint32_t p = 0; p < maxP; ++p) {
                uintptr_t candEnt = 0;
                if (Core::SafeRead(playerVec.dataPtr + p * sizeof(uintptr_t), candEnt) && candEnt) {
                    addSample(candEnt);
                }
            }
        }
    }
    return count;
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
    g_tickAiBase = aiBase;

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
        g_brainHost.ResetAll();
        ResetAttackTokens();
        ResetWorldStimulusBus();
    }

    if (!aiBase || !bots || botCount == 0) {
        return;
    }

    const size_t clampedCount = std::min(botCount, kMaxBotSlots);
    const float dt = ComputeDeltaSeconds();
    const ULONGLONG nowMs = GetTickCount64();
    if (AutoTest::IsEnabled()) {
        const bool forceReload = AutoTest::ConsumeBrainReloadRequest();
        g_brainHost.PollHotReload(forceReload, nowMs);
        AutoTest::SetBrainReloadStatus(g_brainHost.ReloadCount(), g_brainHost.IsExternalDllLoaded());
    }
    PruneAttackTokens(bots, clampedCount, nowMs);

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
            st.yieldUntilMs = 0;
            st.yieldStartMs = 0;
            st.yieldIgnoreUntilMs = 0;
            st.hasTangleAnchor = false;
            st.tangleSec = 0.0f;
            st.strafeBlockedSec = 0.0f;
            st.inCoverHiddenSec = 0.0f;
            st.inCoverTotalSec = 0.0f;
            st.lastAbortedCoverId = 0xFFFFFFFFu;
            st.lastAbortedCoverUntilMs = 0ull;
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
    int backupHackerSlot[3]{ -1, -1, -1 };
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
    HumanRecorder::HumanSample recHuman{};
    HumanRecorder::BotSample   recBots[kMaxBotSlots]{};
    float                      recHumanDmgDelta = 0.0f;
    static float               s_prevHumanHp = -1.0f;
    if (HumanRecorder::IsActive()) {
        if (localPlayerEnt && ValidatePlayerEntity(localPlayerEnt, aiBase)) {
            recHuman.valid = true;
            recHuman.alive = IsEntityAlive(localPlayerEnt);
            recHuman.team = localTeam;
            Core::SafeRead(localPlayerEnt + Game::PlayerOff::kHealth2, recHuman.hp);
            if (!recHuman.alive) recHuman.hp = 0.0f;
            if (recHuman.alive && hasLocalPlayerPos) {
                recHuman.pos[0] = localPlayerPos[0];
                recHuman.pos[1] = localPlayerPos[1];
                recHuman.pos[2] = localPlayerPos[2];
                SehReadEntityDir(localPlayerEnt, aiBase, recHuman.facing);
                uint16_t hCov = 0u;
                uint32_t hDes2258 = 0u;
                Core::SafeRead(localPlayerEnt + Game::PlayerOff::kCoverFlagsCurr, hCov);
                Core::SafeRead(localPlayerEnt + Game::PlayerOff::kPostureDesiredMask, hDes2258);
                recHuman.inCover = (hCov & 1u) != 0u;
                recHuman.isProne = (hDes2258 & (0x1000u | 0x800u)) != 0u;
                recHuman.isCrouched = (hDes2258 & 0x02u) != 0u;
                recHuman.isSprinting = (hDes2258 & 0x4000u) != 0u;
                Core::SafeRead(localPlayerEnt + Game::PlayerOff::kActiveWeaponSlot, recHuman.activeSlot);
                if (const uintptr_t hWpn = SehGetActiveWeapon(localPlayerEnt, aiBase)) {
                    Core::SafeRead(hWpn + Game::WeaponOff::kMagAmmo, recHuman.magAmmo);
                }
                for (const auto& tr : g_actorAudio) {
                    if (tr.valid && tr.ent == localPlayerEnt) {
                        recHuman.speed = std::sqrt(tr.vel[0] * tr.vel[0] + tr.vel[1] * tr.vel[1] + tr.vel[2] * tr.vel[2]);
                        recHuman.shotRecent = (tr.lastShotMs != 0ull && nowMs >= tr.lastShotMs && (nowMs - tr.lastShotMs) <= 650ull);
                        break;
                    }
                }
                if (s_prevHumanHp > 0.0f && recHuman.hp < s_prevHumanHp - 0.5f) {
                    recHumanDmgDelta = s_prevHumanHp - recHuman.hp;
                }
                s_prevHumanHp = recHuman.hp;
            } else {
                s_prevHumanHp = recHuman.alive ? recHuman.hp : -1.0f;
            }
        } else {
            s_prevHumanHp = -1.0f;
        }
    }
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
            float secondPickScore = 1e9f;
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
                if (distO <= 7.5f) {
                    score -= 16.0f;
                    if (bots[k].classId == 2u) score -= 3.5f;
                } else if (bots[k].classId == 2u) {
                    score -= (distO <= 16.0f) ? 8.0f : 3.5f; // Engineer class preference when nearby
                }
                if (distO > 12.0f && g_states[k].tacState == TacticalState::CoverAdsFire) {
                    score += 12.0f;
                }
                if (g_states[k].isInteractingObj) score -= 10.0f;
                if (score < bestPickScore) {
                    secondPickScore = bestPickScore;
                    backupHackerSlot[t] = designatedHackerSlot[t];
                    bestPickScore = score;
                    designatedHackerSlot[t] = static_cast<int>(k);
                } else if (score < secondPickScore) {
                    secondPickScore = score;
                    backupHackerSlot[t] = static_cast<int>(k);
                }
            }
        }
        LogAutoTestObjectiveSnapshot(aiBase, teamObj, designatedHackerSlot, nowMs);
        PollAutoTestObjectiveCompletion(aiBase, teamObj, nowMs);
        g_teamUnderObjDisadv[1] = (teamObj[2].valid && teamObj[2].team == 2u && teamObj[2].progress >= 25u && !teamObj[1].usableLocked);
        g_teamUnderObjDisadv[2] = (teamObj[1].valid && teamObj[1].team == 1u && teamObj[1].progress >= 25u && !teamObj[2].usableLocked);
    }

    uint32_t sbUserIds[kMaxBotSlots]{};
    uint8_t  sbTeams[kMaxBotSlots]{};
    uint8_t  sbPolicies[kMaxBotSlots]{};

    constexpr size_t kMaxEnemySnap = 12u;
    float teamEnemyPos[3][kMaxEnemySnap][3]{};
    size_t teamEnemyCount[3]{};
    for (size_t k = 0; k < clampedCount; ++k) {
        if (!bots[k].entity || (bots[k].team != 1u && bots[k].team != 2u)) continue;
        if (!ValidatePlayerEntity(bots[k].entity, aiBase) || !IsEntityAlive(bots[k].entity)) continue;
        float ePos[3]{};
        if (!SehReadEntityPos(bots[k].entity, aiBase, ePos)) continue;
        const uint32_t oppTeam = (bots[k].team == 1u) ? 2u : 1u;
        if (teamEnemyCount[oppTeam] < kMaxEnemySnap) {
            const size_t idx = teamEnemyCount[oppTeam]++;
            teamEnemyPos[oppTeam][idx][0] = ePos[0];
            teamEnemyPos[oppTeam][idx][1] = ePos[1];
            teamEnemyPos[oppTeam][idx][2] = ePos[2];
        }
    }
    if (hasLocalPlayerPos && (localTeam == 1u || localTeam == 2u) && localPlayerEnt && IsEntityAlive(localPlayerEnt)) {
        const uint32_t oppTeam = (localTeam == 1u) ? 2u : 1u;
        if (teamEnemyCount[oppTeam] < kMaxEnemySnap) {
            const size_t idx = teamEnemyCount[oppTeam]++;
            teamEnemyPos[oppTeam][idx][0] = localPlayerPos[0];
            teamEnemyPos[oppTeam][idx][1] = localPlayerPos[1];
            teamEnemyPos[oppTeam][idx][2] = localPlayerPos[2];
        }
    }

    if (!IsCoverTestMode()) {
        for (uint32_t t = 1u; t <= 2u; ++t) {
            const uint32_t opp = (t == 1u) ? 2u : 1u;
            Ai::DirectorBotMember teamMembers[kMaxBotSlots]{};
            size_t teamMemberCnt = 0u;
            bool anyTeamBotV11 = false;
            bool allyHackingTeam = false;
            for (size_t k = 0u; k < clampedCount; ++k) {
                if (bots[k].team != t) continue;
                const uint8_t pol = AutoTest::IsEnabled()
                    ? AutoTest::GetEffectiveTeamPolicy(bots[k].team, static_cast<uint8_t>(cfg.botAiPolicy))
                    : static_cast<uint8_t>(cfg.botAiPolicy);
                if (pol >= 11u) anyTeamBotV11 = true;
                Ai::DirectorBotMember& dm = teamMembers[teamMemberCnt++];
                dm.valid = true;
                dm.slotIdx = static_cast<uint32_t>(k);
                dm.classId = bots[k].classId;
                dm.isInteracting = g_states[k].isInteractingObj;
                if (dm.isInteracting) allyHackingTeam = true;
                dm.inCounterPush = g_botSpawnMeta[k].valid && (nowMs < g_botSpawnMeta[k].counterPushUntilMs);
                dm.alive = bots[k].entity && ValidatePlayerEntity(bots[k].entity, aiBase) &&
                           IsEntityAlive(bots[k].entity) && SehReadEntityPos(bots[k].entity, aiBase, dm.pos);
            }
            if (AutoTest::IsEnabled() && teamMemberCnt > 0u) {
                const uint8_t auditPol = AutoTest::GetEffectiveTeamPolicy(t, static_cast<uint8_t>(cfg.botAiPolicy));
                const bool objUnlockedFree = teamObj[t].valid && (teamObj[t].usableEnt != 0u) && !teamObj[t].usableLocked &&
                                             (teamObj[t].currentUserHandle == 0u);
                const bool humanOwns = (localTeam == t && localHandle != 0u && teamObj[t].valid &&
                                        teamObj[t].currentUserHandle == localHandle);
                float minEnemyObj = 1e6f;
                for (size_t e = 0u; e < teamEnemyCount[t]; ++e) {
                    const float edx = teamEnemyPos[t][e][0] - teamObj[t].pos[0];
                    const float edy = teamEnemyPos[t][e][1] - teamObj[t].pos[1];
                    const float d = std::sqrt(edx * edx + edy * edy);
                    if (d < minEnemyObj) minEnemyObj = d;
                }
                float minAllyObj = 1e6f;
                bool hackerMovingOrActive = allyHackingTeam;
                for (size_t m = 0u; m < teamMemberCnt; ++m) {
                    if (!teamMembers[m].alive) continue;
                    const float adx = teamMembers[m].pos[0] - teamObj[t].pos[0];
                    const float ady = teamMembers[m].pos[1] - teamObj[t].pos[1];
                    const float d = std::sqrt(adx * adx + ady * ady);
                    if (d < minAllyObj) minAllyObj = d;
                    if (!hackerMovingOrActive && static_cast<int>(teamMembers[m].slotIdx) == designatedHackerSlot[t]) {
                        const auto& hSt = g_states[teamMembers[m].slotIdx];
                        if (hSt.isInteractingObj) {
                            hackerMovingOrActive = true;
                        } else if (d <= 14.0f && hSt.tacState == TacticalState::Patrol && hSt.hasPatrolGoal) {
                            const float gdx = hSt.patrolGoalPos[0] - teamObj[t].pos[0];
                            const float gdy = hSt.patrolGoalPos[1] - teamObj[t].pos[1];
                            if ((gdx * gdx + gdy * gdy) <= (3.0f * 3.0f)) {
                                hackerMovingOrActive = true;
                            }
                        }
                    }
                }
                AutoTest::ObserveTeamObjectiveAuditTick(
                    t, auditPol, objUnlockedFree, humanOwns, minEnemyObj, minAllyObj, hackerMovingOrActive, dt);
            }
            if (anyTeamBotV11 && teamMemberCnt > 0u) {
                Ai::TeamDirectorInput din{};
                din.team = t;
                din.obj.mode = Ai::GameModeKind::Conflict;
                din.obj.myObjValid = teamObj[t].valid;
                din.obj.myObjHasTerminal = (teamObj[t].usableEnt != 0u);
                din.obj.myObjLocked = teamObj[t].usableLocked;
                din.obj.myObjProgress = teamObj[t].progress;
                din.obj.myObjPos[0] = teamObj[t].pos[0];
                din.obj.myObjPos[1] = teamObj[t].pos[1];
                din.obj.myObjPos[2] = teamObj[t].pos[2];
                if (teamObj[t].valid && g_baseZones.team[t].valid) {
                    const float odx = teamObj[t].pos[0] - g_baseZones.team[t].center[0];
                    const float ody = teamObj[t].pos[1] - g_baseZones.team[t].center[1];
                    din.obj.myObjNearOwnSpawn = (odx * odx + ody * ody) < (32.0f * 32.0f);
                }
                din.obj.enemyObjValid = teamObj[opp].valid;
                din.obj.enemyObjPos[0] = teamObj[opp].pos[0];
                din.obj.enemyObjPos[1] = teamObj[opp].pos[1];
                din.obj.enemyObjPos[2] = teamObj[opp].pos[2];
                if (teamObj[1].valid && teamObj[2].valid) {
                    const float sdx = teamObj[1].pos[0] - teamObj[2].pos[0];
                    const float sdy = teamObj[1].pos[1] - teamObj[2].pos[1];
                    din.obj.splitObjectives = (sdx * sdx + sdy * sdy) > (25.0f * 25.0f);
                }
                din.obj.humanOwnsTerminal = (localTeam == t && localHandle != 0u && teamObj[t].valid &&
                                             teamObj[t].currentUserHandle == localHandle);
                din.obj.allyHackingNow = allyHackingTeam || din.obj.humanOwnsTerminal;
                din.ownBaseValid = g_baseZones.team[t].valid;
                din.ownBaseCenter[0] = g_baseZones.team[t].center[0];
                din.ownBaseCenter[1] = g_baseZones.team[t].center[1];
                din.ownBaseCenter[2] = g_baseZones.team[t].center[2];
                din.enemyBaseValid = g_baseZones.team[opp].valid;
                din.enemyBaseCenter[0] = g_baseZones.team[opp].center[0];
                din.enemyBaseCenter[1] = g_baseZones.team[opp].center[1];
                din.enemyBaseCenter[2] = g_baseZones.team[opp].center[2];
                din.teamUnderPressure = IsTeamUnderSpawnPressure(t, nowMs, din.camperPos, &din.hasCamperPos, nullptr, true);
                din.preferredHackerSlot = designatedHackerSlot[t];
                din.members = teamMembers;
                din.memberCount = teamMemberCnt;
                din.dangerGrid = nullptr; // BrainHost injects its own DangerGrid instance
                din.nowMs = nowMs;
                g_brainHost.UpdateTeamDirector(din);
            }
        }
    }

    if (g_diagMarkDumpReq.exchange(0u, std::memory_order_acq_rel) > 0u) {
        ++g_diagMarkSeq;
        Core::Logger::Log(
            "USER_MARK",
            "=== USER_MARK #%u localTeam=%u localPos=(%.2f,%.2f,%.2f) ===",
            g_diagMarkSeq, localTeam,
            hasLocalPlayerPos ? localPlayerPos[0] : 0.0f,
            hasLocalPlayerPos ? localPlayerPos[1] : 0.0f,
            hasLocalPlayerPos ? localPlayerPos[2] : 0.0f);
        for (size_t k = 0; k < clampedCount; ++k) {
            const uintptr_t bEnt = bots[k].entity;
            if (!bEnt || !ValidatePlayerEntity(bEnt, aiBase) || !IsEntityAlive(bEnt)) continue;
            float bPos[3]{};
            if (!SehReadEntityPos(bEnt, aiBase, bPos)) continue;
            float bHp = 0.0f;
            Core::SafeRead(bEnt + Game::PlayerOff::kHealth2, bHp);
            float distP = 999.0f;
            if (hasLocalPlayerPos) {
                const float pdx = bPos[0] - localPlayerPos[0];
                const float pdy = bPos[1] - localPlayerPos[1];
                const float pdz = bPos[2] - localPlayerPos[2];
                distP = std::sqrt(pdx * pdx + pdy * pdy + pdz * pdz);
            }
            float nearAlly = 99.0f;
            for (size_t m = 0; m < clampedCount; ++m) {
                if (m == k || bots[m].team != bots[k].team || !bots[m].entity) continue;
                if (!ValidatePlayerEntity(bots[m].entity, aiBase) || !IsEntityAlive(bots[m].entity)) continue;
                float aPos[3]{};
                if (!SehReadEntityPos(bots[m].entity, aiBase, aPos)) continue;
                const float adx = aPos[0] - bPos[0];
                const float ady = aPos[1] - bPos[1];
                const float ad = std::sqrt(adx * adx + ady * ady);
                if (ad < nearAlly) nearAlly = ad;
            }
            const BotAiState& bst = g_states[k];
            Core::Logger::Log(
                "USER_MARK",
                "Bot[%zu] T%u cls=%u hp=%.0f pos=(%.2f,%.2f,%.2f) distP=%.1fm tac=%u gait=%u cov=0x%X(in=%u) hidden=%.1fs covTot=%.1fs det=%.1fs stk=%u tng=%.1fs ladW=%u wps=%u/%u nearAlly=%.2fm",
                k + 1, bots[k].team, static_cast<uint32_t>(bots[k].classId), bHp,
                bPos[0], bPos[1], bPos[2], distP,
                static_cast<uint32_t>(bst.tacState), static_cast<uint32_t>(bst.activeGait),
                bst.coverId, bst.inNativeCover ? 1u : 0u,
                bst.inCoverHiddenSec, bst.inCoverTotalSec, bst.detourTimerSec,
                static_cast<uint32_t>(bst.consecStuckCount), bst.tangleSec,
                (bst.ladderWaitStartMs != 0ull) ? 1u : 0u,
                bst.navWaypointIdx, bst.navWaypointCount, nearAlly);
        }
        Core::Logger::Flush();
    }

    for (size_t i = 0; i < clampedCount; ++i) {
        const BotSlotView& bot = bots[i];
        BotAiState& st = g_states[i];
        const uintptr_t ent = bot.entity;
        const uint8_t botPolicy = AutoTest::IsEnabled()
            ? AutoTest::GetEffectiveTeamPolicy(bot.team, static_cast<uint8_t>(cfg.botAiPolicy))
            : static_cast<uint8_t>(cfg.botAiPolicy);
        sbUserIds[i] = bot.userId;
        if (sbUserIds[i] == 0u && ent) {
            Core::SafeRead(ent + Game::PlayerOff::kUserId, sbUserIds[i]);
        }
        sbTeams[i] = static_cast<uint8_t>(bot.team);
        sbPolicies[i] = botPolicy;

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
            g_brainHost.ResetBot(static_cast<uint32_t>(i), bot.classId);
        }

        if (!ent || !ValidatePlayerEntity(ent, aiBase)) {
            continue;
        }

        if (!IsEntityAlive(ent)) {
            if (st.lastHp > 0.0f && (bot.team == 1u || bot.team == 2u)) {
                float deadPos[3]{};
                bool haveDeadPos = SehReadEntityPos(ent, aiBase, deadPos);
                if (!haveDeadPos && st.hasLastSafePos) {
                    deadPos[0] = st.lastSafePos[0];
                    deadPos[1] = st.lastSafePos[1];
                    deadPos[2] = st.lastSafePos[2];
                    haveDeadPos = true;
                }
                if (haveDeadPos) {
                    const BotSpawnMeta& sm = g_botSpawnMeta[i];
                    const float lifeSec = (st.lifeStartMs > 0ull && nowMs >= st.lifeStartMs)
                        ? (static_cast<float>(nowMs - st.lifeStartMs) * 0.001f)
                        : ((sm.valid && sm.spawnTimeMs > 0ull && nowMs >= sm.spawnTimeMs)
                            ? (static_cast<float>(nowMs - sm.spawnTimeMs) * 0.001f)
                            : 99.0f);
                    bool nearPrimaryBase = false;
                    const bool hasBaseZone = g_baseZones.team[bot.team].valid;
                    if (hasBaseZone) {
                        const float bdx = deadPos[0] - g_baseZones.team[bot.team].center[0];
                        const float bdy = deadPos[1] - g_baseZones.team[bot.team].center[1];
                        const float primaryCampR = (lifeSec <= 28.0f) ? 68.0f : 32.0f;
                        if ((bdx * bdx + bdy * bdy) <= (primaryCampR * primaryCampR)) {
                            nearPrimaryBase = true;
                        }
                    }
                    bool nearOwnSpawn = false;
                    if (sm.valid) {
                        const float sdx = deadPos[0] - sm.spawnPos[0];
                        const float sdy = deadPos[1] - sm.spawnPos[1];
                        if ((sdx * sdx + sdy * sdy) <= (25.0f * 25.0f)) {
                            nearOwnSpawn = true;
                        }
                    }
                    const float* atkPos = st.hasLastAttackerPos
                        ? st.lastAttackerPos
                        : (st.hasLastKnownTarget ? st.lastKnownTargetPos : nullptr);
                    RecordTeamDeathZone(bot.team, deadPos, nowMs,
                                        sm.valid ? sm.spawnGrp : 0u,
                                        lifeSec, nearPrimaryBase, atkPos, nearOwnSpawn);
                    g_brainHost.RecordDeath(bot.team, deadPos, nowMs);
                    if (st.hasLastAttackerPos) {
                        RecordTeamKillLine(bot.team, st.coverId, deadPos, st.lastAttackerPos, st.lastAttackerCoverId, nowMs);
                    } else if (st.hasLastKnownTarget) {
                        RecordTeamKillLine(bot.team, st.coverId, deadPos, st.lastKnownTargetPos, 0xFFFFFFFFu, nowMs);
                    }
                    if (AutoTest::IsEnabled()) {
                        AutoTest::OnBotDeathSpatial(
                            i, static_cast<uint8_t>(bot.team), botPolicy,
                            deadPos, sm.spawnPos, sm.valid,
                            hasBaseZone ? g_baseZones.team[bot.team].center : nullptr, hasBaseZone,
                            lifeSec, sm.valid && sm.isSecondary,
                            (sm.valid && nowMs < sm.counterPushUntilMs), nowMs);
                    }
                }
            }
            if (st.pendingPathObj) {
                SehReleaseNavPath(aiBase, st.pendingPathObj);
                st.pendingPathObj = 0;
            }
            if (st.triggerHeld) {
                ReleaseTriggerForState(st, aiBase, ent);
            }
            if (st.isInteractingObj) {
                uint32_t escortsDead = 0u;
                if (st.hasLastSafePos) {
                    for (size_t k = 0; k < clampedCount; ++k) {
                        if (k == i || bots[k].team != bot.team || !bots[k].entity) continue;
                        if (!ValidatePlayerEntity(bots[k].entity, aiBase) || !IsEntityAlive(bots[k].entity)) continue;
                        float aPos[3]{};
                        if (SehReadEntityPos(bots[k].entity, aiBase, aPos)) {
                            const float edx = aPos[0] - st.lastSafePos[0];
                            const float edy = aPos[1] - st.lastSafePos[1];
                            if ((edx * edx + edy * edy) <= (15.0f * 15.0f)) ++escortsDead;
                        }
                    }
                }
                AutoTest::OnObjectiveActionEvent(
                    i, static_cast<uint8_t>(bot.team), botPolicy, "abort_death", 0u, escortsDead,
                    st.hasLastSafePos ? st.lastSafePos : nullptr, nowMs);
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
            st.yieldUntilMs = 0;
            st.yieldStartMs = 0;
            st.yieldIgnoreUntilMs = 0;
            st.hasTangleAnchor = false;
            st.tangleSec = 0.0f;
            st.strafeBlockedSec = 0.0f;
            st.inCoverHiddenSec = 0.0f;
            st.inCoverTotalSec = 0.0f;
            st.lastAbortedCoverId = 0xFFFFFFFFu;
            st.lastAbortedCoverUntilMs = 0ull;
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
            st.outOfAreaTimerSec = 0.0f;
            st.inOutOfAreaZone = false;
            st.hasLastSafePos = false;
            st.hasInvestigatePos = false;
            st.acquiredFromRear = false;
            st.targetAcquireTimeMs = 0;
            st.shotsOnCurrentAcquire = 0u;
            st.convergenceProgress = 0.0f;
            st.targetStationarySec = 0.0f;
            st.lastHp = -1.0f;
            st.lastVisibleTargetEnt = 0;
            st.lastVisibleTargetMs = 0;
            st.hadSightLastTick = false;
            st.lastVisibleTargetInCover = false;
            st.lostSightThrowPending = false;
            st.lostSightTargetEnt = 0;
            st.variantRolledThisLife = false;
            st.isGrenadeFirstVariant = false;
            st.throwableAmmoLeft = 1u;
            st.lifeStartMs = 0ull;
            g_brainHost.ResetBot(static_cast<uint32_t>(i), bot.classId);
            if (AutoTest::IsEnabled()) {
                AutoTest::ObserveBotMotion(
                    i, static_cast<uint8_t>(bot.team), bot.classId,
                    0u, 0u, false, false, false, false,
                    nullptr, nullptr, nullptr, false, nowMs);
                AutoTest::ObserveCombatPostureTick(
                    i, static_cast<uint8_t>(bot.team), botPolicy,
                    false, false, 0u, false, dt, nowMs);
            }
            if (HumanRecorder::IsActive()) {
                auto& rb = recBots[i];
                rb.valid = true;
                rb.slot = static_cast<uint32_t>(i);
                rb.team = bot.team;
                rb.classId = bot.classId;
                rb.policy = botPolicy;
                rb.alive = false;
                rb.hp = 0.0f;
                SehReadEntityPos(ent, aiBase, rb.pos);
            }
            continue;
        }

        uint32_t fsm = 0;
        Core::SafeRead(ent + Game::PlayerOff::kWeaponFsmState, fsm);
        if (fsm != 7u) {
            if (AutoTest::IsEnabled()) {
                AutoTest::ObserveBotMotion(
                    i, static_cast<uint8_t>(bot.team), bot.classId,
                    0u, 0u, false, false, true, false,
                    nullptr, nullptr, nullptr, false, nowMs);
            }
            continue;
        }

        const uintptr_t wpn = SehGetActiveWeapon(ent, aiBase);
        if (!wpn) {
            if (AutoTest::IsEnabled()) {
                AutoTest::ObserveBotMotion(
                    i, static_cast<uint8_t>(bot.team), bot.classId,
                    0u, 0u, false, false, true, false,
                    nullptr, nullptr, nullptr, false, nowMs);
            }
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

        if (!st.variantRolledThisLife) {
            st.variantRolledThisLife = true;
            st.throwableAmmoLeft = 1u;
            st.lifeStartMs = nowMs;
            st.isGrenadeFirstVariant = (NextRand01(st.prngState) < 0.50f);
            if (AutoTest::IsEnabled()) {
                AutoTest::OnBotLifeSpawned(i, static_cast<uint8_t>(bot.team), bot.classId, st.isGrenadeFirstVariant, nowMs);
            }
            Core::Logger::Log("BOT_AI", "Bot[%zu] LIFE_ROLL cls=%u variant=%s throwAmmo=1",
                              i + 1, static_cast<uint32_t>(bot.classId),
                              st.isGrenadeFirstVariant ? "GrenadeFirst" : "Standard");
            Core::Logger::Flush();
        }

        // Class-tailored engagement & 3A dynamic spatial cone profile (0=Rifleman, 1=Scout/Sniper, 2=Engineer)
        // LOCKED across all AI action policies so accuracy stays strictly constant across self-evolution iterations.
        float classEngageMult = 1.00f;
        float classBaseConeDeg = 1.65f;
        float classBloomPerShotDeg = 0.24f;
        float classMaxBloomDeg = 2.60f;
        float classInitAcquireDeg = 3.30f;
        float classPrefMinDist = 9.0f;
        float classBurstPauseMult = 1.00f;
        if (bot.classId == 1u) {
            classEngageMult = 1.45f;
            classBaseConeDeg = 0.85f;
            classBloomPerShotDeg = 0.22f;
            classMaxBloomDeg = 1.65f;
            classInitAcquireDeg = 2.00f;
            classPrefMinDist = 20.0f;
            classBurstPauseMult = 1.20f;
        } else if (bot.classId == 2u) {
            classEngageMult = 0.85f;
            classBaseConeDeg = 1.90f;
            classBloomPerShotDeg = 0.28f;
            classMaxBloomDeg = 2.95f;
            classInitAcquireDeg = 3.70f;
            classPrefMinDist = 6.0f;
            classBurstPauseMult = 0.85f;
        }
        const float coneSkillScale = (cfg.botAimSpreadDeg <= 0.01f) ? 0.0f : std::clamp(cfg.botAimSpreadDeg / 1.35f, 0.50f, 2.50f);
        const float effectiveEngageRange = (std::min)(500.0f, (cfg.botEngageRangeMeters >= 200.0f) ? cfg.botEngageRangeMeters : (cfg.botEngageRangeMeters * classEngageMult));

        // Track incoming damage so Bot suffers aim flinch, resets convergence, and can react to flank damage
        if (st.recentDmgAccum > 0.0f) {
            st.recentDmgAccum = (std::max)(0.0f, st.recentDmgAccum - dt * 18.0f);
        }
        float curHp = 0.0f;
        float dmgDeltaThisTick = 0.0f;
        bool justTookDamage = false;
        if (Core::SafeRead(ent + Game::PlayerOff::kHealth2, curHp)) {
            if (st.lastHp < 0.0f || curHp > st.lastHp + 5.0f) {
                st.recentDmgAccum = 0.0f;
                st.hasLastAttackerPos = false;
                st.lastAttackerCoverId = 0xFFFFFFFFu;
            } else if (st.lastHp > 0.0f && curHp < st.lastHp - 0.5f) {
                justTookDamage = true;
                dmgDeltaThisTick = st.lastHp - curHp;
                st.recentDmgAccum += dmgDeltaThisTick;
                st.lastDmgMs = nowMs;
                st.alertUntilMs = nowMs + 6000ull;
                st.convergenceProgress = 0.0f;
                if (st.lastFlinchMs == 0 || (nowMs >= st.lastFlinchMs && (nowMs - st.lastFlinchMs) >= 250ull)) {
                    st.lastFlinchMs = nowMs;
                    st.acquireErrorDeg = (std::min)(3.20f * coneSkillScale, st.acquireErrorDeg + 0.95f * coneSkillScale);
                }
            }
            st.lastHp = curHp;
        }

        float botPos[3]{};
        if (!SehReadEntityPos(ent, aiBase, botPos)) {
            continue;
        }
        if (justTookDamage && (bot.team == 1u || bot.team == 2u)) {
            g_brainHost.RecordDamage(bot.team, botPos, dmgDeltaThisTick, nowMs);
        }

        // Native enemy spawn-protection / non-mission OutOfAreaKillTimer enforcement
        const bool inNativeKillZone = SehIsPosInNonMissionKillZone(aiBase, botPos, bot.team);
        if (!inNativeKillZone) {
            if (st.inOutOfAreaZone) {
                st.inOutOfAreaZone = false;
                Core::Logger::Log("BOT_AI", "Bot[%zu] OUT_OF_AREA EXIT after %.1fs", i + 1, st.outOfAreaTimerSec);
                Core::Logger::Flush();
            }
            st.outOfAreaTimerSec = 0.0f;
            if (st.hasLastSafePos) {
                float minRefZ = st.hasInitPos ? st.initPos[2] : 0.0f;
                if (g_baseZones.team[1].valid && g_baseZones.team[1].center[2] < minRefZ) minRefZ = g_baseZones.team[1].center[2];
                if (g_baseZones.team[2].valid && g_baseZones.team[2].center[2] < minRefZ) minRefZ = g_baseZones.team[2].center[2];
                if ((bot.team == 1u || bot.team == 2u) && teamObj[bot.team].valid && teamObj[bot.team].pos[2] < minRefZ) {
                    minRefZ = teamObj[bot.team].pos[2];
                }
                const float hdx = botPos[0] - st.lastSafePos[0];
                const float hdy = botPos[1] - st.lastSafePos[1];
                if (botPos[2] < minRefZ - 8.5f && botPos[2] < -5.5f && (hdx * hdx + hdy * hdy) < (0.08f * 0.08f)) {
                    st.voidFallSec += dt;
                    if (st.voidFallSec >= 4.0f) {
                        Core::Logger::Log("BOT_AI", "Bot[%zu] VOID_FALL_KILL pos=(%.2f,%.2f,%.2f) minRefZ=%.2f after %.1fs",
                                          i + 1, botPos[0], botPos[1], botPos[2], minRefZ, st.voidFallSec);
                        Core::Logger::Flush();
                        ReleaseTriggerForState(st, aiBase, ent);
                        SehForceKillBotOutOfArea(aiBase, ent);
                        st.voidFallSec = 0.0f;
                        continue;
                    }
                } else {
                    st.voidFallSec = 0.0f;
                }
            }
            st.lastSafePos[0] = botPos[0];
            st.lastSafePos[1] = botPos[1];
            st.lastSafePos[2] = botPos[2];
            st.hasLastSafePos = true;
        } else {
            float killLimit = 10.0f;
            Core::SafeRead(aiBase + Game::AiRva::kOutOfAreaKillTimerFloat, killLimit);
            if (!std::isfinite(killLimit) || killLimit < 3.0f || killLimit > 30.0f) {
                killLimit = 10.0f;
            }
            if (!st.inOutOfAreaZone) {
                st.inOutOfAreaZone = true;
                st.outOfAreaTimerSec = 0.0f;
                Core::Logger::Log("BOT_AI", "Bot[%zu] OUT_OF_AREA ENTER pos=(%.1f,%.1f,%.1f) limit=%.1fs",
                                  i + 1, botPos[0], botPos[1], botPos[2], killLimit);
                Core::Logger::Flush();
            }
            st.outOfAreaTimerSec += dt;
            if (st.outOfAreaTimerSec >= killLimit) {
                Core::Logger::Log("BOT_AI", "Bot[%zu] OUT_OF_AREA KILL (%.1fs >= %.1fs in enemy spawn protection)",
                                  i + 1, st.outOfAreaTimerSec, killLimit);
                Core::Logger::Flush();
                ReleaseTriggerForState(st, aiBase, ent);
                SehForceKillBotOutOfArea(aiBase, ent);
                st.outOfAreaTimerSec = 0.0f;
                st.inOutOfAreaZone = false;
                continue;
            }
        }

        if (!st.hasInitPos) {
            st.initPos[0] = botPos[0];
            st.initPos[1] = botPos[1];
            st.initPos[2] = botPos[2];
            st.hasInitPos = true;
            if (!g_botSpawnMeta[i].valid ||
                (nowMs >= g_botSpawnMeta[i].spawnTimeMs && (nowMs - g_botSpawnMeta[i].spawnTimeMs) > 25000ull)) {
                int bestPend = -1;
                float bestPendD2 = 25.0f;
                for (size_t pk = 0; pk < kMaxPendingSpawnMeta; ++pk) {
                    const auto& pm = g_pendingSpawnMeta[pk];
                    if (!pm.valid || pm.team != bot.team) continue;
                    if (nowMs < pm.spawnTimeMs || (nowMs - pm.spawnTimeMs) > 20000ull) continue;
                    const float pdx = botPos[0] - pm.spawnPos[0];
                    const float pdy = botPos[1] - pm.spawnPos[1];
                    const float d2 = pdx * pdx + pdy * pdy;
                    if (d2 <= bestPendD2) {
                        bestPendD2 = d2;
                        bestPend = static_cast<int>(pk);
                    }
                }
                if (bestPend >= 0) {
                    g_botSpawnMeta[i] = g_pendingSpawnMeta[bestPend];
                    g_pendingSpawnMeta[bestPend].valid = false;
                } else {
                    g_botSpawnMeta[i] = BotSpawnMeta{};
                    g_botSpawnMeta[i].valid = true;
                    g_botSpawnMeta[i].team = bot.team;
                    g_botSpawnMeta[i].spawnPos[0] = botPos[0];
                    g_botSpawnMeta[i].spawnPos[1] = botPos[1];
                    g_botSpawnMeta[i].spawnPos[2] = botPos[2];
                    g_botSpawnMeta[i].spawnTimeMs = nowMs;
                }
            }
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
            st.yieldUntilMs = 0;
            st.yieldStartMs = 0;
            st.yieldIgnoreUntilMs = 0;
            st.hasTangleAnchor = false;
            st.tangleSec = 0.0f;
            st.strafeBlockedSec = 0.0f;
            st.inCoverHiddenSec = 0.0f;
            st.inCoverTotalSec = 0.0f;
            st.lastAbortedCoverId = 0xFFFFFFFFu;
            st.lastAbortedCoverUntilMs = 0ull;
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
                    SehSetAimPos(ent, aiBase, moveDir[0], moveDir[1], 0.0f, 0.0f);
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
                    if ((adx * adx + ady * ady) >= (0.22f * 0.22f)) {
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
                    SehSetAimPos(ent, aiBase, moveDir[0], moveDir[1], 0.0f, 0.0f);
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
                SehSetAimPos(ent, aiBase, -st.coverOutNormal[0], -st.coverOutNormal[1], 0.0f, 0.0f);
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
            st.interactExitUntilMs = nowMs + 650ull;
            st.peakInteractAnimProg = 0.0f;
            st.interactCompletedSent = false;
            st.hasStuckRef = false;
            st.stuckTimerSec = 0.0f;
            st.orbitRingHead = 0u;
            st.orbitRingCount = 0u;
            st.orbitLastSampleMs = 0ull;
        };

        const ActiveObjectiveInfo& myObj = (bot.team == 1u || bot.team == 2u) ? teamObj[bot.team] : teamObj[0];
        const ActiveObjectiveInfo& enemyObj = (bot.team == 1u) ? teamObj[2] : ((bot.team == 2u) ? teamObj[1] : teamObj[0]);
        const bool enemyOwnsObj = enemyObj.valid && enemyObj.usableLocked;
        const bool isDesignatedHacker = (bot.team == 1u || bot.team == 2u) &&
                                        (designatedHackerSlot[bot.team] == static_cast<int>(i));
        const bool isBackupHacker = (bot.team == 1u || bot.team == 2u) &&
                                    (backupHackerSlot[bot.team] == static_cast<int>(i));
        uint16_t botHandle = 0u;
        Core::SafeRead(ent + Game::EntityOff::kHandle, botHandle);
        bool allyHackingNow = false;
        if (myObj.valid && !myObj.usableLocked && myObj.currentUserHandle != 0u && myObj.currentUserHandle != botHandle) {
            if (localTeam == bot.team && localHandle != 0u && myObj.currentUserHandle == localHandle) {
                allyHackingNow = true;
            } else {
                for (size_t k = 0; k < clampedCount; ++k) {
                    if (k != i && bots[k].team == bot.team && g_states[k].isInteractingObj) {
                        allyHackingNow = true;
                        break;
                    }
                }
            }
        }
        if (st.tacState == TacticalState::InCoverHidden) {
            st.inCoverHiddenSec += dt;
        } else {
            st.inCoverHiddenSec = 0.0f;
        }
        if (st.tacState == TacticalState::InCoverHidden ||
            st.tacState == TacticalState::CoverAdsFire ||
            st.tacState == TacticalState::CoverBlindFire) {
            st.inCoverTotalSec += dt;
        } else {
            st.inCoverTotalSec = 0.0f;
        }
        if (st.tacState != TacticalState::EngageOpen) {
            st.strafeBlockedSec = 0.0f;
        }
        float distToObj2d = 1e6f;
        float dzToObj = 0.0f;
        if (myObj.valid) {
            const float odx = myObj.pos[0] - botPos[0];
            const float ody = myObj.pos[1] - botPos[1];
            distToObj2d = std::sqrt(odx * odx + ody * ody);
            dzToObj = std::fabs(botPos[2] - myObj.pos[2]);
        }

        const bool isV1Plus = (botPolicy >= 1u);
        const bool isV2Plus = (botPolicy >= 2u);
        const bool isV3Plus = (botPolicy >= 3u);
        const bool isV4Plus = (botPolicy >= 4u);
        const bool isV5Plus = (botPolicy >= 5u);
        const bool isV6Plus = (botPolicy >= 6u);
        const bool isV7Plus = (botPolicy >= 7u);
        const bool isV8Plus = (botPolicy >= 8u);
        const bool isV9Plus = (botPolicy >= 9u);
        const bool isV10Plus = (botPolicy >= 10u);
        const bool isV11Plus = (botPolicy >= 11u);
        const bool inCounterPush = isV9Plus && g_botSpawnMeta[i].valid && (nowMs < g_botSpawnMeta[i].counterPushUntilMs);
        float teamCamperPos[3]{};
        bool hasTeamCamperPos = false;
        const bool teamUnderPressure = isV9Plus && IsTeamUnderSpawnPressure(bot.team, nowMs, teamCamperPos, &hasTeamCamperPos, nullptr, isV10Plus);
        const bool endgameHold = isV8Plus && myObj.valid && myObj.usableLocked && (myObj.progress >= 60u);
        float distSq = 0.0f;
        uintptr_t targetEnt = isV1Plus
            ? SelectTargetEntityV1(aiBase, isDx11, exeBase, cfg, bot, st, botPos, bots, clampedCount, localPlayerEnt, nowMs, distSq,
                                   botPolicy, &myObj, g_states, clampedCount, allyHackingNow)
            : SelectTargetEntity(aiBase, bot, botPos, bots, clampedCount, localPlayerEnt, distSq);

        Perception::ThreatEval v11Threat{};
        if (isV11Plus) {
            Perception::EnemySample v11Enemies[Perception::kMaxTrackedEnemies]{};
            const size_t v11EnemyCnt = CollectV11EnemySamples(
                aiBase, bot, st, bots, clampedCount, localPlayerEnt, &myObj, g_states, clampedCount, nowMs, v11Enemies);
            float preFacing[3]{};
            const bool hasPreFacing = SehReadEntityDir(ent, aiBase, preFacing);

            bool hasAllyCall = false;
            float allyCallPos[3]{};
            if (cfg.botAllyShoutMeters > 0.0f) {
                for (size_t k = 0; k < clampedCount; ++k) {
                    if (k == i || bots[k].team != bot.team || !g_states[k].hasLiveContact) continue;
                    if (!bots[k].entity || !ValidatePlayerEntity(bots[k].entity, aiBase)) continue;
                    float aPos[3]{};
                    if (!SehReadEntityPos(bots[k].entity, aiBase, aPos)) continue;
                    const float dxA = aPos[0] - botPos[0];
                    const float dyA = aPos[1] - botPos[1];
                    if ((dxA * dxA + dyA * dyA) <= (cfg.botAllyShoutMeters * cfg.botAllyShoutMeters)) {
                        hasAllyCall = true;
                        if (g_states[k].hasLastKnownTarget) {
                            allyCallPos[0] = g_states[k].lastKnownTargetPos[0];
                            allyCallPos[1] = g_states[k].lastKnownTargetPos[1];
                            allyCallPos[2] = g_states[k].lastKnownTargetPos[2];
                        } else {
                            allyCallPos[0] = aPos[0];
                            allyCallPos[1] = aPos[1];
                            allyCallPos[2] = aPos[2];
                        }
                        break;
                    }
                }
            }

            bool hasExploStim = false;
            float exploStimPos[3]{};
            for (size_t hIdx = 0; hIdx < g_thrownHazardCount; ++hIdx) {
                const float hdx = g_thrownHazards[hIdx].pos[0] - botPos[0];
                const float hdy = g_thrownHazards[hIdx].pos[1] - botPos[1];
                const float hdz = g_thrownHazards[hIdx].pos[2] - botPos[2];
                if ((hdx * hdx + hdy * hdy + hdz * hdz) <= (cfg.botHearExploMeters * cfg.botHearExploMeters)) {
                    hasExploStim = true;
                    exploStimPos[0] = g_thrownHazards[hIdx].pos[0];
                    exploStimPos[1] = g_thrownHazards[hIdx].pos[1];
                    exploStimPos[2] = g_thrownHazards[hIdx].pos[2];
                    break;
                }
            }

            Perception::PerceptionInput pIn{};
            pIn.selfPos = botPos;
            pIn.selfFacing = hasPreFacing ? preFacing : nullptr;
            pIn.inNativeCover = st.inNativeCover;
            pIn.coverOutNormal = st.hasCover ? st.coverOutNormal : nullptr;
            pIn.coverThreatDir = st.hasCover ? st.coverNormal : nullptr;
            pIn.visionFovDeg = cfg.botVisionFovDeg;
            pIn.engageRangeM = effectiveEngageRange;
            pIn.closeSenseMaxM = cfg.botCloseSenseMeters;
            pIn.hearGunshotM = cfg.botHearGunshotMeters;
            pIn.hearSprintM = cfg.botHearSprintMeters;
            pIn.justTookDamage = justTookDamage;
            pIn.lastAttackerPos = st.hasLastAttackerPos ? st.lastAttackerPos : nullptr;
            pIn.hasAllyCallout = hasAllyCall;
            pIn.allyCalloutPos = hasAllyCall ? allyCallPos : nullptr;
            pIn.hasExplosionStimulus = hasExploStim;
            pIn.explosionPos = hasExploStim ? exploStimPos : nullptr;
            pIn.currentTargetEnt = st.lastTargetEnt;
            pIn.enemies = v11Enemies;
            pIn.enemyCount = v11EnemyCnt;
            pIn.dtSec = dt;
            pIn.nowMs = nowMs;
            pIn.botSeed = static_cast<uint32_t>(i) + 1u;

            v11Threat = g_brainHost.EvaluatePerception(static_cast<uint32_t>(i), pIn);
            if (v11Threat.bestTargetEnt != 0 &&
                (v11Threat.bestTargetVisible || v11Threat.cqbFlankEmergency || targetEnt == 0)) {
                targetEnt = v11Threat.bestTargetEnt;
                distSq = v11Threat.bestTargetDist3d * v11Threat.bestTargetDist3d;
            }
            if (v11Threat.switchedForCqbFlank) {
                AutoTest::OnTacticalDecision(9u);
            }
        }
        if (targetEnt != st.lastTargetEnt) {
            if (inCounterPush && targetEnt != 0 && (bot.team == 1u || bot.team == 2u)) {
                float newTgtPos[3]{};
                if (SehReadEntityPos(targetEnt, aiBase, newTgtPos)) {
                    bool isCounterTgt = false;
                    if (g_baseZones.team[bot.team].valid) {
                        const float hbdx = newTgtPos[0] - g_baseZones.team[bot.team].center[0];
                        const float hbdy = newTgtPos[1] - g_baseZones.team[bot.team].center[1];
                        if ((hbdx * hbdx + hbdy * hbdy) <= (38.0f * 38.0f)) isCounterTgt = true;
                    }
                    if (!isCounterTgt && isV10Plus && hasTeamCamperPos) {
                        const float cdx = newTgtPos[0] - teamCamperPos[0];
                        const float cdy = newTgtPos[1] - teamCamperPos[1];
                        if ((cdx * cdx + cdy * cdy) <= (22.0f * 22.0f)) isCounterTgt = true;
                    }
                    if (!isCounterTgt && isV10Plus && myObj.valid) {
                        const float odx = newTgtPos[0] - myObj.pos[0];
                        const float ody = newTgtPos[1] - myObj.pos[1];
                        if ((odx * odx + ody * ody) <= (18.0f * 18.0f)) isCounterTgt = true;
                    }
                    if (isCounterTgt) {
                        AutoTest::OnTacticalDecision(5u);
                    }
                }
            }
            if (targetEnt != 0 && (st.combatState == CombatState::BurstFire || st.combatState == CombatState::BurstPause)) {
                ReleaseTriggerForState(st, aiBase, ent);
                st.combatState = CombatState::Idle;
                st.firstBurstAfterAcquire = true;
            }
            st.lastTargetEnt = targetEnt;
            st.lastLosCheckMs = 0;
            st.cachedLosClear = true;
            st.cachedAimAtHead = false;
            st.cachedHeadOnlyExposed = false;
            st.hasLastTargetVelPos = false;
            st.targetVelSmoothed[0] = st.targetVelSmoothed[1] = st.targetVelSmoothed[2] = 0.0f;
            st.acquireErrorDeg = classInitAcquireDeg * coneSkillScale;
            st.targetAcquireTimeMs = nowMs;
            st.shotsOnCurrentAcquire = 0u;
            st.convergenceProgress = 0.0f;
            st.hasConvergenceAnchor = false;
            st.targetStationarySec = 0.0f;
            st.peripheralDwellSec = 0.0f;
            if (!targetEnt) {
                st.lastSeenTargetMs = 0;
            }
        }

        bool hasTargetPos = false;
        bool targetIsProne = false;
        bool targetIsCrouched = false;
        bool targetInCoverNow = false;
        float targetHp = 100.0f;
        bool targetIsDbno = false;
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

        if (targetEnt) {
            uint16_t tgtCov67C = 0u;
            Core::SafeRead(targetEnt + Game::PlayerOff::kCoverFlagsCurr, tgtCov67C);
            targetInCoverNow = (tgtCov67C & 1u) != 0u;
            Core::SafeRead(targetEnt + Game::PlayerOff::kHealth2, targetHp);
        }

        uintptr_t targetGao = 0;
        if (targetEnt && SehReadEntityPos(targetEnt, aiBase, targetBasePos)) {
            hasTargetPos = true;
            targetIsDbno = (targetHp > 0.0f && targetHp <= 3.0f);
            if (st.hasLastTargetVelPos && dt > 1e-4f) {
                const float rvx = (targetBasePos[0] - st.lastTargetVelPos[0]) / dt;
                const float rvy = (targetBasePos[1] - st.lastTargetVelPos[1]) / dt;
                const float rvz = (targetBasePos[2] - st.lastTargetVelPos[2]) / dt;
                const float rawSpeed = std::sqrt(rvx * rvx + rvy * rvy + rvz * rvz);
                if (rawSpeed <= 12.0f) {
                    const float alpha = std::clamp(dt * 8.0f, 0.05f, 0.50f);
                    st.targetVelSmoothed[0] += (rvx - st.targetVelSmoothed[0]) * alpha;
                    st.targetVelSmoothed[1] += (rvy - st.targetVelSmoothed[1]) * alpha;
                    st.targetVelSmoothed[2] += (rvz - st.targetVelSmoothed[2]) * alpha;
                } else {
                    st.targetVelSmoothed[0] = st.targetVelSmoothed[1] = st.targetVelSmoothed[2] = 0.0f;
                }
            }
            st.lastTargetVelPos[0] = targetBasePos[0];
            st.lastTargetVelPos[1] = targetBasePos[1];
            st.lastTargetVelPos[2] = targetBasePos[2];
            st.hasLastTargetVelPos = true;
            Core::SafeRead(targetEnt + Game::EntityOff::kGao, targetGao);
            uint32_t tgtDes2258 = 0u;
            Core::SafeRead(targetEnt + Game::PlayerOff::kPostureDesiredMask, tgtDes2258);
            targetIsProne = targetIsDbno || ((tgtDes2258 & (0x1000u | 0x800u)) != 0u);
            targetIsCrouched = !targetIsDbno && ((tgtDes2258 & 0x02u) != 0u);
            targetTorsoPos[0] = targetBasePos[0];
            targetTorsoPos[1] = targetBasePos[1];
            targetTorsoPos[2] = targetBasePos[2] + (targetIsDbno ? 0.34f : (targetIsProne ? 0.26f : 1.10f));
            targetHeadPos[0]  = targetBasePos[0];
            targetHeadPos[1]  = targetBasePos[1];
            targetHeadPos[2]  = targetBasePos[2] + (targetIsDbno ? 0.46f : (targetIsProne ? 0.34f : 1.48f));
            targetEyePos[0]   = targetBasePos[0];
            targetEyePos[1]   = targetBasePos[1];
            targetEyePos[2]   = targetBasePos[2] + (targetIsDbno ? 0.44f : (targetIsProne ? 0.34f : 1.48f));

            float bone7Pos[3]{};
            if (SehGetBonePos(targetEnt, aiBase, 7u, bone7Pos)) {
                if ((bone7Pos[2] - targetBasePos[2]) < 0.72f) {
                    targetIsProne = true;
                }
                targetTorsoPos[0] = bone7Pos[0];
                targetTorsoPos[1] = bone7Pos[1];
                if (targetIsDbno) {
                    const float dbnoTorsoZ = std::clamp(bone7Pos[2] - 0.14f, targetBasePos[2] + 0.20f, targetBasePos[2] + 0.44f);
                    const float dbnoHeadZ  = std::clamp(bone7Pos[2] - 0.04f, targetBasePos[2] + 0.26f, targetBasePos[2] + 0.54f);
                    targetTorsoPos[2] = dbnoTorsoZ;
                    targetHeadPos[0]  = bone7Pos[0];
                    targetHeadPos[1]  = bone7Pos[1];
                    targetHeadPos[2]  = dbnoHeadZ;
                    targetEyePos[0]   = bone7Pos[0];
                    targetEyePos[1]   = bone7Pos[1];
                    targetEyePos[2]   = dbnoHeadZ - 0.02f;
                } else if (targetIsProne) {
                    float torsoZ = bone7Pos[2] - 0.08f;
                    if (torsoZ > targetBasePos[2] + 0.44f) torsoZ = targetBasePos[2] + 0.44f;
                    if (torsoZ < targetBasePos[2] + 0.14f) torsoZ = targetBasePos[2] + 0.14f;
                    targetTorsoPos[2] = torsoZ;
                    targetHeadPos[0] = bone7Pos[0];
                    targetHeadPos[1] = bone7Pos[1];
                    targetHeadPos[2] = bone7Pos[2] - 0.03f;
                    targetEyePos[0] = bone7Pos[0];
                    targetEyePos[1] = bone7Pos[1];
                    targetEyePos[2] = bone7Pos[2] - 0.06f;
                } else {
                    float torsoZ = bone7Pos[2] - 0.26f;
                    if (torsoZ > targetBasePos[2] + 1.26f) torsoZ = targetBasePos[2] + 1.26f;
                    if (torsoZ < targetBasePos[2] + 0.45f) torsoZ = targetBasePos[2] + 0.45f;
                    targetTorsoPos[2] = torsoZ;
                    targetHeadPos[0] = bone7Pos[0];
                    targetHeadPos[1] = bone7Pos[1];
                    targetHeadPos[2] = bone7Pos[2] - 0.04f;
                    targetEyePos[0] = bone7Pos[0];
                    targetEyePos[1] = bone7Pos[1];
                    targetEyePos[2] = bone7Pos[2] - 0.06f;
                }
            }

            dx = targetTorsoPos[0] - botPos[0];
            dy = targetTorsoPos[1] - botPos[1];
            dist2d = std::sqrt(dx * dx + dy * dy);
            dist3d = std::sqrt(distSq);

            const float* initialAimPt = targetTorsoPos;
            float neckBlendPt[3]{};
            if (st.cachedHeadOnlyExposed) {
                if (targetIsProne) {
                    initialAimPt = targetHeadPos;
                } else {
                    neckBlendPt[0] = targetHeadPos[0] * 0.55f + targetTorsoPos[0] * 0.45f;
                    neckBlendPt[1] = targetHeadPos[1] * 0.55f + targetTorsoPos[1] * 0.45f;
                    neckBlendPt[2] = targetHeadPos[2] * 0.55f + targetTorsoPos[2] * 0.45f;
                    initialAimPt = neckBlendPt;
                }
            } else if (st.cachedAimAtHead) {
                initialAimPt = targetHeadPos;
            }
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

        if (justTookDamage && (bot.team == 1u || bot.team == 2u)) {
            if (hasTargetPos && st.cachedLosClear) {
                st.lastAttackerPos[0] = targetBasePos[0];
                st.lastAttackerPos[1] = targetBasePos[1];
                st.lastAttackerPos[2] = targetBasePos[2];
                st.hasLastAttackerPos = true;
                st.lastAttackerCoverId = 0xFFFFFFFFu;
                for (size_t k = 0; k < clampedCount; ++k) {
                    if (bots[k].entity == targetEnt) {
                        st.lastAttackerCoverId = g_states[k].coverId;
                        break;
                    }
                }
            } else {
                ULONGLONG bestShotAge = 1601ull;
                for (const auto& a : g_actorAudio) {
                    if (!a.valid || a.team == 0u || a.team == bot.team || a.lastShotMs == 0ull || nowMs < a.lastShotMs) continue;
                    const ULONGLONG age = nowMs - a.lastShotMs;
                    if (age < bestShotAge) {
                        bestShotAge = age;
                        st.lastAttackerPos[0] = a.pos[0];
                        st.lastAttackerPos[1] = a.pos[1];
                        st.lastAttackerPos[2] = a.pos[2];
                        st.hasLastAttackerPos = true;
                        st.lastAttackerCoverId = 0xFFFFFFFFu;
                    }
                }
                if (!st.hasLastAttackerPos && st.hasLastKnownTarget) {
                    st.lastAttackerPos[0] = st.lastKnownTargetPos[0];
                    st.lastAttackerPos[1] = st.lastKnownTargetPos[1];
                    st.lastAttackerPos[2] = st.lastKnownTargetPos[2];
                    st.hasLastAttackerPos = true;
                    st.lastAttackerCoverId = 0xFFFFFFFFu;
                }
            }
            if (dmgDeltaThisTick >= 28.0f && st.inNativeCover && st.hasLastAttackerPos) {
                RecordTeamKillLine(bot.team, st.coverId, botPos, st.lastAttackerPos, st.lastAttackerCoverId, nowMs);
            }
        }
        bool v7TuckedFromDmgThisTick = false;
        auto countObjEscortsNear = [&]() noexcept -> uint32_t {
            if (!myObj.valid) return 0u;
            uint32_t cnt = 0u;
            for (size_t k = 0; k < clampedCount; ++k) {
                if (k == i || bots[k].team != bot.team || !bots[k].entity) continue;
                if (!ValidatePlayerEntity(bots[k].entity, aiBase) || !IsEntityAlive(bots[k].entity)) continue;
                float aPos[3]{};
                if (SehReadEntityPos(bots[k].entity, aiBase, aPos)) {
                    const float edx = aPos[0] - myObj.pos[0];
                    const float edy = aPos[1] - myObj.pos[1];
                    if ((edx * edx + edy * edy) <= (15.0f * 15.0f)) ++cnt;
                }
            }
            if (hasLocalPlayerPos && localTeam == bot.team) {
                const float ldx = localPlayerPos[0] - myObj.pos[0];
                const float ldy = localPlayerPos[1] - myObj.pos[1];
                if ((ldx * ldx + ldy * ldy) <= (15.0f * 15.0f)) ++cnt;
            }
            return cnt;
        };

        const float toEnemyDot = (st.hasCover && hasTargetPos && dist2d > 0.2f)
            ? ((dx / dist2d) * st.coverNormal[0] + (dy / dist2d) * st.coverNormal[1])
            : 1.0f;
        bool multiEnemyFlanked = false;
        if (isV3Plus && st.hasCover && (bot.team == 1u || bot.team == 2u)) {
            if (isV5Plus && st.inNativeCover && st.tacState == TacticalState::InCoverHidden &&
                st.inCoverHiddenSec >= 0.55f && justTookDamage &&
                (!hasTargetPos || !st.cachedLosClear || curHp < 52.0f || (targetBasePos[2] - botPos[2]) >= 2.2f)) {
                multiEnemyFlanked = true;
            } else if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                const float cThreatNx = -st.coverOutNormal[0];
                const float cThreatNy = -st.coverOutNormal[1];
                for (size_t e = 0; e < teamEnemyCount[bot.team]; ++e) {
                    const float ex = teamEnemyPos[bot.team][e][0] - botPos[0];
                    const float ey = teamEnemyPos[bot.team][e][1] - botPos[1];
                    const float ez = std::fabs(teamEnemyPos[bot.team][e][2] - botPos[2]);
                    if (ez > 10.0f) continue;
                    const float eDist = std::sqrt(ex * ex + ey * ey);
                    if (eDist < 0.8f || eDist > 10.0f) continue;
                    const float eDot = cThreatNx * (ex / eDist) + cThreatNy * (ey / eDist);
                    if (eDot < -0.35f) {
                        const float otherEye[3]{
                            teamEnemyPos[bot.team][e][0],
                            teamEnemyPos[bot.team][e][1],
                            teamEnemyPos[bot.team][e][2] + 1.45f
                        };
                        bool flankLosClear = false;
                        uint32_t fHits = 0, fHandle = 0, fExc = 0;
                        if (SehCheckLosDx11(exeBase, botEyePos, otherEye, botGao, 0, &flankLosClear, &fHits, &fHandle, &fExc) &&
                            flankLosClear) {
                            multiEnemyFlanked = true;
                            break;
                        }
                    }
                }
            }
        }
        const bool flankedInCover = (st.hasCover && hasTargetPos && (toEnemyDot < -0.15f)) || multiEnemyFlanked;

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
                uint32_t hitCount = 0, rayHandle = 0, rayExc = 0;
                const bool rayOk = SehCheckLosDx11(
                    exeBase, losCheckOrigin, targetTorsoPos,
                    botGao, targetGao,
                    &losClear, &hitCount, &rayHandle, &rayExc);
                if (rayOk) {
                    g_losConsecFailures = 0;
                    const bool torsoClear = losClear;
                    bool headOnlyExposed = false;
                    if (!losClear) {
                        bool headClear = false;
                        uint32_t hCnt2 = 0, rH2 = 0, rEx2 = 0;
                        if (SehCheckLosDx11(exeBase, losCheckOrigin, targetHeadPos, botGao, targetGao,
                                            &headClear, &hCnt2, &rH2, &rEx2) && headClear) {
                            losClear = true;
                            headOnlyExposed = true;
                        }
                    }
                    if (!torsoClear && !headOnlyExposed) {
                        // Track continuous LOS break to reset sustained-fire convergence behind cover/smoke
                        if (st.lastLosClearMs != 0ull && nowMs >= st.lastLosClearMs && (nowMs - st.lastLosClearMs) > 550ull) {
                            st.convergenceProgress = 0.0f;
                        }
                    } else {
                        st.lastLosClearMs = nowMs;
                    }
                    const bool changed = (losClear != st.cachedLosClear);
                    st.cachedLosClear = losClear;
                    st.cachedHeadOnlyExposed = losClear ? headOnlyExposed : false;
                    st.cachedAimAtHead = false;
                    if ((changed || st.losLogsLeft > 0u) && st.losLogsLeft > 0u) {
                        --st.losLogsLeft;
                        Core::Logger::Log("BOT_AI",
                                          "Bot[%zu] LOS_DIAG clear=%u headOnly=%u hits=%u dist=%.1fm handle=0x%X",
                                          i + 1, losClear ? 1u : 0u, headOnlyExposed ? 1u : 0u, hitCount, dist3d, rayHandle);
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
                    st.cachedHeadOnlyExposed = false;
                    st.cachedAimAtHead = false;
                }
            }
        } else {
            st.cachedLosClear = hasTargetPos;
            st.cachedHeadOnlyExposed = false;
            st.cachedAimAtHead = false;
        }

        // Update smoothed target speed & stationary exposure duration (>2s lets Sniper/Scout line up head; >1.5s narrows cone)
        const float targetSpeed3d = hasTargetPos
            ? std::sqrt(st.targetVelSmoothed[0] * st.targetVelSmoothed[0] +
                        st.targetVelSmoothed[1] * st.targetVelSmoothed[1] +
                        st.targetVelSmoothed[2] * st.targetVelSmoothed[2])
            : 0.0f;
        const bool sniperStationaryHead =
            (bot.classId == 1u) && hasTargetPos && st.cachedLosClear &&
            (st.targetStationarySec >= 2.0f) && (st.shotsOnCurrentAcquire >= 2u);
        st.cachedAimAtHead = sniperStationaryHead;

        if (hasTargetPos && st.cachedLosClear) {
            float neckBlendPt[3]{};
            const float* aimPt = targetTorsoPos;
            if (st.cachedHeadOnlyExposed) {
                if (targetIsProne) {
                    aimPt = targetHeadPos;
                } else {
                    neckBlendPt[0] = targetHeadPos[0] * 0.55f + targetTorsoPos[0] * 0.45f;
                    neckBlendPt[1] = targetHeadPos[1] * 0.55f + targetTorsoPos[1] * 0.45f;
                    neckBlendPt[2] = targetHeadPos[2] * 0.55f + targetTorsoPos[2] * 0.45f;
                    aimPt = neckBlendPt;
                }
            } else if (st.cachedAimAtHead) {
                aimPt = targetHeadPos;
            }
            const float* aimOriginPt = inCoverFirePose ? losCheckOrigin : botEyePos;
            const float adx = aimPt[0] - aimOriginPt[0];
            const float ady = aimPt[1] - aimOriginPt[1];
            const float adz = aimPt[2] - aimOriginPt[2];
            const float alen = std::sqrt(adx * adx + ady * ady + adz * adz);
            if (alen > 1e-3f) {
                baseAimDir[0] = adx / alen;
                baseAimDir[1] = ady / alen;
                baseAimDir[2] = adz / alen;
            }
        }

        // --- Directional Vision Cone, Acoustic Threat Investigation (no 360 instant-snap) ---
        const float clampedFovDeg = std::clamp(cfg.botVisionFovDeg, 70.0f, 125.0f);
        const float primaryHalfCos = std::cos((clampedFovDeg * 0.5f) * 0.0174532925f);
        const float periphHalfCos = std::cos(78.0f * 0.0174532925f);
        const bool inCoverFront = st.inNativeCover && hasTargetPos && (toEnemyDot >= (isV1Plus ? 0.02f : 0.10f));
        const bool inPrimaryFov = (!hasFacing) || (facingDot >= primaryHalfCos) || inCoverFront;
        const bool targetInPeriphZone = hasTargetPos && hasFacing && !inPrimaryFov && (facingDot >= periphHalfCos);
        if (targetInPeriphZone && st.cachedLosClear && (targetSpeed3d > 1.8f || dist3d <= 12.0f)) {
            st.peripheralDwellSec += dt;
        } else {
            st.peripheralDwellSec = 0.0f;
        }
        const bool inPeriphFov = (st.peripheralDwellSec >= 0.45f);
        const float closeSenseCap = isV11Plus
            ? std::clamp(cfg.botCloseSenseMeters, 3.5f, 10.0f)
            : (std::min)(cfg.botCloseSenseMeters, 2.0f);
        const bool heardClose = (isV11Plus && v11Threat.bestTargetCloseAware) ||
                                (hasTargetPos && (dist3d <= closeSenseCap) &&
                                 (inPrimaryFov || (!targetIsCrouched && !targetIsProne && targetSpeed3d > 1.0f)));
        bool heardThreat = false;
        bool heardDirectAudio = false;
        float threatAudioPos[3]{};

        // 1. Live gunfire & sprint/cover-slam auditory stimuli from opposing team
        const float effSprintHear = (std::min)(cfg.botHearSprintMeters, 12.0f);
        for (const auto& tr : g_actorAudio) {
            if (!tr.valid || tr.team == bot.team || tr.team == 0u) continue;
            const float adx = tr.pos[0] - botPos[0];
            const float ady = tr.pos[1] - botPos[1];
            const float adz = tr.pos[2] - botPos[2];
            const float aDist = std::sqrt(adx * adx + ady * ady + adz * adz);
            const bool shotRecent = (tr.lastShotMs != 0ull) && (nowMs >= tr.lastShotMs) && ((nowMs - tr.lastShotMs) <= 650ull);
            const bool sprintRecent = (tr.lastSprintMs != 0ull) && (nowMs >= tr.lastSprintMs) && ((nowMs - tr.lastSprintMs) <= 450ull);
            if ((shotRecent && aDist <= cfg.botHearGunshotMeters) ||
                (sprintRecent && aDist <= effSprintHear)) {
                heardThreat = true;
                heardDirectAudio = true;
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
        // Rear threat stimuli queue a delayed turn-to-investigate instead of instant 180-deg lock/fire
        if (st.hasInvestigatePos && nowMs >= st.investigateUntilMs) {
            st.hasInvestigatePos = false;
        }
        const bool rearStimulus =
            !inPrimaryFov && !inPeriphFov &&
            (justTookDamage || heardClose ||
             (isV11Plus && (v11Threat.cqbFlankEmergency || (v11Threat.bestTargetVisible && isAlerted))));
        if (rearStimulus) {
            if (!st.hasInvestigatePos || nowMs >= st.investigateUntilMs) {
                st.investigateReadyMs = nowMs + 220ull + (static_cast<ULONGLONG>(i % 3u) * 50ull);
                st.investigateUntilMs = nowMs + 3500ull;
            }
            if (hasTargetPos) {
                st.investigatePos[0] = targetBasePos[0];
                st.investigatePos[1] = targetBasePos[1];
                st.investigatePos[2] = targetBasePos[2];
            } else if (hasFacing) {
                st.investigatePos[0] = botPos[0] - botFacing[0] * 10.0f;
                st.investigatePos[1] = botPos[1] - botFacing[1] * 10.0f;
                st.investigatePos[2] = botPos[2];
            }
            st.hasInvestigatePos = true;
            st.acquiredFromRear = true;
        } else if (!st.hasLiveContact && heardDirectAudio && !st.hasInvestigatePos) {
            st.investigateReadyMs = nowMs + 480ull + (static_cast<ULONGLONG>(i % 3u) * 110ull);
            st.investigateUntilMs = nowMs + 3500ull;
            st.investigatePos[0] = threatAudioPos[0];
            st.investigatePos[1] = threatAudioPos[1];
            st.investigatePos[2] = threatAudioPos[2];
            st.hasInvestigatePos = true;
            st.acquiredFromRear = true;
        }

        const bool rearTurnReady = !st.hasInvestigatePos || (nowMs >= st.investigateReadyMs);
        // Never allow non-FOV stimuli to acquire instantaneously; wait for startle delay + turn alignment
        const bool canPerceiveNow =
            hasTargetPos &&
            st.cachedLosClear &&
            (dist3d <= effectiveEngageRange) &&
            (inPrimaryFov || inPeriphFov ||
             (rearTurnReady && (heardClose || (isV11Plus && v11Threat.bestTargetVisible && isAlerted))));

        // Continuous dynamic spatial cone recovery & 3A acquisition / convergence tracking
        {
            const float bloomTau = (st.tacState == TacticalState::CoverAdsFire)
                ? 0.24f
                : ((st.inNativeCover || st.crouchPostureActive) ? 0.36f : 0.58f);
            st.coneBloomDeg *= std::exp(-dt / bloomTau);
            if (st.coneBloomDeg < 0.005f) st.coneBloomDeg = 0.0f;
        }
        const ULONGLONG prevLastSeenMs = st.lastSeenTargetMs;
        if (canPerceiveNow) {
            const bool freshAcquire = (prevLastSeenMs == 0ull) ||
                                      (nowMs >= prevLastSeenMs && (nowMs - prevLastSeenMs) > 1500ull);
            if (freshAcquire) {
                st.targetAcquireTimeMs = nowMs;
                st.shotsOnCurrentAcquire = 0u;
                st.convergenceProgress = 0.0f;
                st.hasConvergenceAnchor = true;
                st.convergenceAnchor[0] = targetBasePos[0];
                st.convergenceAnchor[1] = targetBasePos[1];
                st.convergenceAnchor[2] = targetBasePos[2];
                if (!inPrimaryFov) {
                    st.acquiredFromRear = true;
                }
                const float cqbScale = (dist3d <= 10.0f) ? 0.85f : 1.0f;
                st.acquireErrorDeg = (std::max)(st.acquireErrorDeg, classInitAcquireDeg * cqbScale * coneSkillScale);
            }
            if (st.hasConvergenceAnchor) {
                const float cdx = targetBasePos[0] - st.convergenceAnchor[0];
                const float cdy = targetBasePos[1] - st.convergenceAnchor[1];
                const float cdz = targetBasePos[2] - st.convergenceAnchor[2];
                if ((cdx * cdx + cdy * cdy + cdz * cdz) > (2.5f * 2.5f)) {
                    st.convergenceProgress = 0.0f;
                    st.convergenceAnchor[0] = targetBasePos[0];
                    st.convergenceAnchor[1] = targetBasePos[1];
                    st.convergenceAnchor[2] = targetBasePos[2];
                }
            }
            if (targetSpeed3d < 0.55f) {
                st.targetStationarySec += dt;
            } else {
                st.targetStationarySec = 0.0f;
            }
            if (inPrimaryFov || inPeriphFov) {
                st.hasInvestigatePos = false;
            }
            const float acqTau = (st.tacState == TacticalState::CoverAdsFire) ? 0.40f : (!st.inNativeCover ? 1.15f : 0.85f);
            st.acquireErrorDeg *= std::exp(-dt / acqTau);
            st.lastSeenTargetMs = nowMs;
            st.lastKnownTargetPos[0] = targetBasePos[0];
            st.lastKnownTargetPos[1] = targetBasePos[1];
            st.lastKnownTargetPos[2] = targetBasePos[2];
            st.hasLastKnownTarget = true;
            if (isV11Plus && (bot.team == 1u || bot.team == 2u)) {
                g_brainHost.RecordEnemySighting(bot.team, targetBasePos, nowMs);
            }
            if (nowMs + 4500ull > st.alertUntilMs) {
                st.alertUntilMs = nowMs + 4500ull;
            }
        } else {
            st.targetStationarySec = 0.0f;
            if (prevLastSeenMs != 0ull && nowMs >= prevLastSeenMs && (nowMs - prevLastSeenMs) > 900ull) {
                st.convergenceProgress = 0.0f;
            }
            const float targetAcq = classInitAcquireDeg * 0.85f * coneSkillScale;
            st.acquireErrorDeg += (targetAcq - st.acquireErrorDeg) * (1.0f - std::exp(-dt / 1.40f));
            if (heardThreat && (threatAudioPos[0] != 0.0f || threatAudioPos[1] != 0.0f) && !st.hasLastKnownTarget) {
                st.lastKnownTargetPos[0] = threatAudioPos[0];
                st.lastKnownTargetPos[1] = threatAudioPos[1];
                st.lastKnownTargetPos[2] = threatAudioPos[2];
                st.hasLastKnownTarget = true;
            }
        }
        st.hasLiveContact = canPerceiveNow;
        if (canPerceiveNow && targetEnt != 0 && IsEntityAlive(targetEnt)) {
            st.lastVisibleTargetEnt = targetEnt;
            st.lastVisibleTargetPos[0] = targetBasePos[0];
            st.lastVisibleTargetPos[1] = targetBasePos[1];
            st.lastVisibleTargetPos[2] = targetBasePos[2];
            st.lastVisibleTargetMs = nowMs;
            st.lastVisibleTargetInCover = targetInCoverNow;
            st.hadSightLastTick = true;
            if (st.lostSightThrowPending && st.lostSightTargetEnt == targetEnt) {
                st.lostSightThrowPending = false;
                st.lostSightTargetEnt = 0;
            }
        } else if (st.hadSightLastTick) {
            st.hadSightLastTick = false;
            const bool vanishedAlive = (st.lastVisibleTargetEnt != 0) &&
                                       ValidatePlayerEntity(st.lastVisibleTargetEnt, aiBase) &&
                                       IsEntityAlive(st.lastVisibleTargetEnt);
            if (vanishedAlive && cfg.botAllowGrenades && !st.loggedGrenadeEmpty && !isDesignatedHacker &&
                !IsPosInEnemyBaseZone(bot.team, st.lastVisibleTargetPos, &myObj)) {
                const float ldx = st.lastVisibleTargetPos[0] - botPos[0];
                const float ldy = st.lastVisibleTargetPos[1] - botPos[1];
                const float ldz = st.lastVisibleTargetPos[2] - botPos[2];
                const float lostDist = std::sqrt(ldx * ldx + ldy * ldy + ldz * ldz);
                if (lostDist >= 5.5f && lostDist <= 34.0f) {
                    const float throwChance = st.lastVisibleTargetInCover ? 0.88f : 0.78f;
                    if (NextRand01(st.prngState) < throwChance) {
                        st.lostSightThrowPending = true;
                        st.lostSightTargetEnt = st.lastVisibleTargetEnt;
                        st.lostSightThrowPos[0] = st.lastVisibleTargetPos[0];
                        st.lostSightThrowPos[1] = st.lastVisibleTargetPos[1];
                        st.lostSightThrowPos[2] = st.lastVisibleTargetPos[2];
                        st.lostSightThrowAtMs = nowMs + 320ull + static_cast<ULONGLONG>(NextRand01(st.prngState) * 430.0f);
                        st.lostSightThrowExpireMs = nowMs + 4200ull;
                    }
                }
            }
        }
        if (st.lostSightThrowPending) {
            if (nowMs > st.lostSightThrowExpireMs ||
                st.lostSightTargetEnt == 0 ||
                !ValidatePlayerEntity(st.lostSightTargetEnt, aiBase) ||
                !IsEntityAlive(st.lostSightTargetEnt)) {
                st.lostSightThrowPending = false;
                st.lostSightTargetEnt = 0;
            }
        }
        const bool hasRecentTarget =
            hasTargetPos && (st.lastSeenTargetMs != 0 && (nowMs - st.lastSeenTargetMs) <= 4000ull);
        const bool inCombatAwareness = canPerceiveNow || hasRecentTarget;

        Ai::BrainCommand v11Cmd{};
        if (isV11Plus) {
            Ai::BotObservation obs{};
            obs.botSlot = static_cast<uint32_t>(i);
            obs.classId = bot.classId;
            obs.botPos[0] = botPos[0];
            obs.botPos[1] = botPos[1];
            obs.botPos[2] = botPos[2];
            obs.hp = curHp;
            obs.inNativeCover = st.inNativeCover;
            obs.isInteracting = st.isInteractingObj;
            obs.inCombatAwareness = inCombatAwareness;
            if (nearestHazardIdx >= 0 && nearestHazardDistSq < (5.5f * 5.5f)) {
                obs.hasHazardNearby = true;
                obs.hazardPos[0] = g_thrownHazards[nearestHazardIdx].pos[0];
                obs.hazardPos[1] = g_thrownHazards[nearestHazardIdx].pos[1];
                obs.hazardPos[2] = g_thrownHazards[nearestHazardIdx].pos[2];
            }
            if (bot.team == 1u || bot.team == 2u) {
                obs.assignment = g_brainHost.GetRoleAssignment(bot.team, static_cast<uint32_t>(i));
                if (obs.assignment.valid && obs.assignment.leaderSlot >= 0 &&
                    static_cast<size_t>(obs.assignment.leaderSlot) < clampedCount) {
                    const size_t lSlot = static_cast<size_t>(obs.assignment.leaderSlot);
                    const uintptr_t lEnt = bots[lSlot].entity;
                    if (lEnt && ValidatePlayerEntity(lEnt, aiBase) && IsEntityAlive(lEnt) &&
                        SehReadEntityPos(lEnt, aiBase, obs.leaderPos)) {
                        obs.hasLeader = true;
                        obs.leaderInCover = g_states[lSlot].inNativeCover;
                    }
                }
            }
            obs.navFailedOrBlacklisted = (st.navFailCount >= 2u) || (st.consecStuckCount >= 2u) ||
                                         (st.hasPatrolGoal && IsGoalBlacklisted(st, st.patrolGoalPos, nowMs));
            if (st.navFailCount >= 2u && st.hasPatrolGoal) {
                BlacklistGoal(st, st.patrolGoalPos, nowMs, 15000ull);
            }
            obs.coverUnavailable = st.v11CoverMiss;
            st.v11CoverMiss = false;
            obs.threat = v11Threat;
            obs.dtSec = dt;
            obs.nowMs = nowMs;

            v11Cmd = g_brainHost.TickBot(static_cast<uint32_t>(i), obs);
            if (v11Cmd.overwatchEvent) AutoTest::OnTacticalDecision(7u);
            if (v11Cmd.audioSearchEvent) AutoTest::OnTacticalDecision(8u);
            if (v11Cmd.macroGoalReachedEvent) AutoTest::OnTacticalDecision(10u);
        }

        // Track how long target camps behind/in cover or on elevated high ground (decoupled from 4s shoot-memory window)
        const bool targetKnownWithin14s =
            hasTargetPos && ((st.lastSeenTargetMs != 0 && (nowMs - st.lastSeenTargetMs) <= 14000ull) || isAlerted);
        const bool targetElevated = hasTargetPos && ((targetBasePos[2] - botPos[2]) >= 1.8f);
        if (targetKnownWithin14s && (!canPerceiveNow || targetInCoverNow || targetElevated) && st.hasLastKnownTarget) {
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
            const ULONGLONG minCrossMs = st.ladderActive ? 900ull : 250ull;
            const ULONGLONG maxCrossMs = st.ladderActive ? 8000ull : 2800ull;
            const bool stillCrossing = SehIsBotTraversalActionActive(aiBase, ent);
            if (crossElapsed > maxCrossMs || (crossElapsed >= minCrossMs && !stillCrossing)) {
                st.crossingActive = false;
                st.ladderActive = false;
                st.ladderTargetRung = 0u;
                st.crossingCooldownUntilMs = nowMs + 450ull;
                st.hasStuckRef = false;
                st.stuckTimerSec = 0.0f;
                st.orbitRingHead = 0u;
                st.orbitRingCount = 0u;
                st.orbitLastSampleMs = 0ull;
                if (st.navWaypointIdx >= st.navWaypointCount) {
                    st.hasNavGoal = false;
                }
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
                        } else if ((nowMs - st.ladderWaitStartMs) > 2600ull) {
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
                            if (st.hasNavGoal && (!isDesignatedHacker || distToObj2d > 4.0f)) {
                                BlacklistGoal(st, st.navGoalPos, nowMs, 10000ull);
                            }
                            float backX = botPos[0] - wp0.pos[0];
                            float backY = botPos[1] - wp0.pos[1];
                            const float backLen = std::sqrt(backX * backX + backY * backY);
                            if (backLen > 0.10f) {
                                st.detourWorldDir[0] = backX / backLen;
                                st.detourWorldDir[1] = backY / backLen;
                            } else {
                                const float ang = static_cast<float>(i) * 1.15f;
                                st.detourWorldDir[0] = std::cos(ang);
                                st.detourWorldDir[1] = std::sin(ang);
                            }
                            st.detourTimerSec = 1.15f;
                            st.navWaypointCount = 0u;
                            st.navWaypointIdx = 0u;
                            st.ladderWaitStartMs = 0ull;
                            st.crossingCooldownUntilMs = nowMs + 2800ull;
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
        const bool immediateThreat = canPerceiveNow && (dist3d < ((isV8Plus && st.isInteractingObj) ? 9.5f : 11.5f));
        const bool recentlyDamaged = (nowMs < st.alertUntilMs) && ((st.alertUntilMs - nowMs) > 4500ull);
        const float termMaxDist2d = st.isInteractingObj ? 2.25f : (isV11Plus ? 1.90f : 1.35f);
        const bool opportunisticTerminal = isV11Plus && !allyHackingNow &&
                                           myObj.valid && myObj.usableEnt != 0u && !myObj.usableLocked &&
                                           (myObj.currentUserHandle == 0u) &&
                                           (distToObj2d <= 2.10f) && (dzToObj <= 1.8f);
        const bool atTerminal = (isDesignatedHacker || opportunisticTerminal) && myObj.valid && myObj.usableEnt != 0u && !myObj.usableLocked &&
                                (distToObj2d <= termMaxDist2d) && (dzToObj <= 1.8f) &&
                                (myObj.currentUserHandle == 0u || myObj.currentUserHandle == botHandle);
        const bool v8KeepHacking = isV8Plus && st.isInteractingObj && !immediateThreat && (curHp <= 0.0f || curHp >= 45.0f);
        const bool wantInteractNow = !crossingInFlight && atTerminal && !immediateThreat &&
                                     (v8KeepHacking || !recentlyDamaged) &&
                                     (curHp <= 0.0f || curHp >= ((isV8Plus && st.isInteractingObj) ? 45.0f : 35.0f)) &&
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
                    AutoTest::OnObjectiveActionEvent(
                        i, static_cast<uint8_t>(bot.team), botPolicy, "start", myObj.progress,
                        countObjEscortsNear(), botPos, nowMs);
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
                    AutoTest::OnObjectiveHackComplete(bot.team, myObj.objEnt, myObj.progress);
                    AutoTest::OnObjectiveActionEvent(
                        i, static_cast<uint8_t>(bot.team), botPolicy, "complete", myObj.progress,
                        countObjEscortsNear(), botPos, nowMs);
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
                const char* abortReason = immediateThreat ? "threat" : (recentlyDamaged ? "damaged" : "done_or_moved");
                if (immediateThreat || recentlyDamaged) {
                    AutoTest::OnObjectiveActionEvent(
                        i, static_cast<uint8_t>(bot.team), botPolicy,
                        immediateThreat ? "abort_threat" : "abort_dmg",
                        myObj.progress, countObjEscortsNear(), botPos, nowMs);
                }
                stopTerminalInteraction(abortReason);
            }

            // --- Tactical FSM State Transitions (Patrol / EngageOpen / MoveToCover / InCoverHidden / CoverBlindFire / CoverAdsFire) ---
            if (isV11Plus && v11Cmd.emergencyBreakCover && st.inNativeCover) {
                ReleaseTriggerForState(st, aiBase, ent);
                leaveNativeCoverIfActive("v11_cqb_flank");
                st.hasCover = false;
                st.coverId = 0xFFFFFFFFu;
                st.tacState = TacticalState::EngageOpen;
                st.lastCoverSearchMs = nowMs + 900ull;
            }
            const bool keepCoverInPatrol =
                !inCombatAwareness &&
                (
                    (isV11Plus && v11Cmd.wantHoldCover && st.hasCover &&
                     (st.tacState == TacticalState::MoveToCover || st.tacState == TacticalState::InCoverHidden)) ||
                    (st.hasCover && hasTargetPos && dist3d <= 32.0f &&
                     (st.tacState == TacticalState::MoveToCover ||
                      st.tacState == TacticalState::InCoverHidden ||
                      st.tacState == TacticalState::CoverAdsFire ||
                      st.tacState == TacticalState::CoverBlindFire))
                );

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
                if (isV2Plus && justTookDamage && (st.tacState == TacticalState::Patrol || st.tacState == TacticalState::EngageOpen)) {
                    st.lastCoverSearchMs = 0ull;
                }
                // Proactive cover bounding while advancing down open routes (skip for designated hacker rushing final 14m to terminal)
                const bool skipBoundForTerminalRush = isV11Plus
                    ? (isDesignatedHacker && myObj.valid && !myObj.usableLocked && !immediateThreat && !recentlyDamaged &&
                       (distToObj2d <= 28.0f) && (!canPerceiveNow || dist3d > 14.0f || distToObj2d <= 9.0f))
                    : (isV5Plus
                        ? (isDesignatedHacker && myObj.valid && !myObj.usableLocked && !recentlyDamaged &&
                           (distToObj2d <= 20.0f) && (!hasTargetPos || dist3d > 13.0f || distToObj2d <= 8.0f))
                        : (isV3Plus
                            ? (isDesignatedHacker && myObj.valid && !myObj.usableLocked && !recentlyDamaged &&
                               (distToObj2d <= 18.0f) && (!hasTargetPos || dist3d > 14.0f || distToObj2d <= 7.0f))
                            : (isDesignatedHacker && myObj.valid && !myObj.usableLocked &&
                               (distToObj2d <= (isV2Plus ? 18.0f : 14.0f)) &&
                               (!hasTargetPos || dist3d > (isV2Plus ? 9.5f : 12.0f)))));
                const ULONGLONG patrolCovCdMs = isV11Plus ? 750ull : ((isV10Plus && inCounterPush) ? 220ull : (isV1Plus ? 600ull : 2200ull));
                const float patrolCovMinDist = isV1Plus ? 4.0f : 9.0f;
                const float patrolCovMaxDist = (isV2Plus && bot.classId == 1u) ? 52.0f : (isV1Plus ? 36.0f : 30.0f);
                const bool wantV11OverwatchCover =
                    isV11Plus && v11Cmd.wantHoldCover &&
                    cfg.botUseCover && cfg.botAllowMove && !g_coverDisabledByErr &&
                    (nowMs >= st.lastCoverSearchMs && (nowMs - st.lastCoverSearchMs) >= patrolCovCdMs);
                const bool v11AllowPatrolBound = !isV11Plus || canPerceiveNow || recentlyDamaged || (hasTargetPos && dist3d <= 24.0f);
                const bool wantPatrolCoverBound =
                    v11AllowPatrolBound &&
                    !skipBoundForTerminalRush &&
                    cfg.botUseCover && cfg.botAllowMove && !g_coverDisabledByErr &&
                    hasTargetPos && dist3d >= patrolCovMinDist && dist3d <= patrolCovMaxDist &&
                    (nowMs >= st.lastCoverSearchMs && (nowMs - st.lastCoverSearchMs) >= patrolCovCdMs);
                if (wantV11OverwatchCover) {
                    st.lastCoverSearchMs = nowMs;
                    uint32_t newCovId = 0xFFFFFFFFu;
                    uint8_t newIsHigh = 0, newEdgeFlags = 0;
                    int8_t newPrefSide = 1;
                    bool newPreferCorner = false;
                    float newStand[3]{}, newPeek[3]{}, newOutN[3]{ 1.0f, 0.0f, 0.0f };
                    const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                    const float (*v3Enemies)[3] = (bot.team == 1u || bot.team == 2u) ? teamEnemyPos[bot.team] : nullptr;
                    const size_t v3EnemyCnt = (bot.team == 1u || bot.team == 2u) ? teamEnemyCount[bot.team] : 0u;
                    const float threatRefPos[3]{
                        v11Cmd.coverThreatAnchor[0],
                        v11Cmd.coverThreatAnchor[1],
                        v11Cmd.coverThreatAnchor[2]
                    };
                    const float threatRefEye[3]{
                        threatRefPos[0],
                        threatRefPos[1],
                        threatRefPos[2] + 1.45f
                    };
                    bool pickedOverwatchCover = false;
                    if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, 0u,
                                                botPos, threatRefPos, threatRefEye,
                                                bot.team, &myObj,
                                                0xFFFFFFFFu, g_states, kMaxBotSlots,
                                                false, nullptr, 0u, 0u,
                                                newCovId, newIsHigh, newEdgeFlags, newPrefSide, newPreferCorner,
                                                newStand, newPeek, newOutN, avoidPlayerPos,
                                                botPolicy, bot.classId, isDesignatedHacker, true,
                                                v3Enemies, v3EnemyCnt, nowMs, allyHackingNow, isBackupHacker) &&
                        !IsGoalBlacklisted(st, newStand, nowMs)) {
                        const float mdx = newStand[0] - botPos[0];
                        const float mdy = newStand[1] - botPos[1];
                        const float moveDist = std::sqrt(mdx * mdx + mdy * mdy);
                        if (moveDist <= 12.5f && !IsPosInEnemyBaseZone(bot.team, newStand, &myObj)) {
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
                            st.tacTimerSec = 7.5f;
                            st.hasPatrolGoal = false;
                            st.hasNavGoal = false;
                            pickedOverwatchCover = true;
                        }
                    }
                    if (!pickedOverwatchCover) {
                        st.v11CoverMiss = true;
                        st.v11LastCoverMissMs = nowMs;
                    }
                } else if (wantPatrolCoverBound) {
                    st.lastCoverSearchMs = nowMs;
                    uint32_t newCovId = 0xFFFFFFFFu;
                    uint8_t newIsHigh = 0, newEdgeFlags = 0;
                    int8_t newPrefSide = 1;
                    bool newPreferCorner = false;
                    float newStand[3]{}, newPeek[3]{}, newOutN[3]{ 1.0f, 0.0f, 0.0f };
                    const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                    const bool patrolShelterFallback = isV2Plus && (justTookDamage || curHp < 80.0f);
                    const float (*v3Enemies)[3] = (isV3Plus && (bot.team == 1u || bot.team == 2u)) ? teamEnemyPos[bot.team] : nullptr;
                    const size_t v3EnemyCnt = (isV3Plus && (bot.team == 1u || bot.team == 2u)) ? teamEnemyCount[bot.team] : 0u;
                    if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                                botPos, targetBasePos, targetEyePos,
                                                bot.team, &myObj,
                                                0xFFFFFFFFu, g_states, kMaxBotSlots,
                                                false, nullptr, 0u, 0u,
                                                newCovId, newIsHigh, newEdgeFlags, newPrefSide, newPreferCorner,
                                                newStand, newPeek, newOutN, avoidPlayerPos,
                                                botPolicy, bot.classId, isDesignatedHacker, patrolShelterFallback,
                                                v3Enemies, v3EnemyCnt, nowMs, allyHackingNow, isBackupHacker)) {
                        const float mdx = newStand[0] - botPos[0];
                        const float mdy = newStand[1] - botPos[1];
                        const float moveDist = std::sqrt(mdx * mdx + mdy * mdy);
                        const float ntdx = targetBasePos[0] - newStand[0];
                        const float ntdy = targetBasePos[1] - newStand[1];
                        const float newTargetDist = std::sqrt(ntdx * ntdx + ntdy * ntdy);
                        bool objBoundOk = true;
                        if (!isDesignatedHacker && myObj.valid) {
                            const float ndxO = myObj.pos[0] - newStand[0];
                            const float ndyO = myObj.pos[1] - newStand[1];
                            const float newDistToObj = std::sqrt(ndxO * ndxO + ndyO * ndyO);
                            if (distToObj2d > 16.0f) {
                                objBoundOk = (newDistToObj <= distToObj2d + 2.0f);
                            } else if (isV2Plus && myObj.usableLocked) {
                                objBoundOk = (newDistToObj <= 20.0f);
                            }
                        }
                        if (objBoundOk && moveDist >= 2.0f && newTargetDist <= (dist2d + (isV1Plus ? 8.0f : 4.0f))) {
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
            if (st.tacState == TacticalState::Patrol &&
                (st.detourTimerSec <= 0.0f || (canPerceiveNow && (dist3d <= 22.0f || targetIsDbno)))) {
                st.tacState = TacticalState::EngageOpen;
                st.hasPatrolGoal = false;
                if (canPerceiveNow && (dist3d <= 22.0f || targetIsDbno)) {
                    st.detourTimerSec = 0.0f;
                }
            }

            if (isV2Plus && justTookDamage && st.tacState == TacticalState::EngageOpen) {
                st.lastCoverSearchMs = 0ull;
            }
            // Should we seek nearby native map cover?
            const bool hurtOrAlerted = (nowMs < st.alertUntilMs) && (curHp > 0.0f && curHp < 88.0f);
            const ULONGLONG openCovCdMs = isV1Plus ? 250ull : 900ull;
            const float openCovMinDist = isV1Plus ? 2.8f : 4.2f;
            const bool skipCoverForDbnoFinish = targetIsDbno && curHp >= 45.0f && dist3d <= 14.0f;
            const bool wantSeekCover =
                cfg.botUseCover && cfg.botAllowMove && !g_coverDisabledByErr &&
                hasTargetPos && dist3d >= openCovMinDist &&
                !skipCoverForDbnoFinish &&
                st.tacState == TacticalState::EngageOpen &&
                st.detourTimerSec <= 0.0f &&
                (nowMs >= st.lastCoverSearchMs && (nowMs - st.lastCoverSearchMs) >= openCovCdMs) &&
                (canPerceiveNow || isAlerted || hasRecentTarget || hurtOrAlerted || st.combatState == CombatState::Reloading);

            if (wantSeekCover) {
                st.lastCoverSearchMs = nowMs;
                uint32_t newCovId = 0xFFFFFFFFu;
                uint8_t newIsHigh = 0, newEdgeFlags = 0;
                int8_t newPrefSide = 1;
                bool newPreferCorner = false;
                float newStand[3]{}, newPeek[3]{}, newOutN[3]{ 1.0f, 0.0f, 0.0f };
                const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                const bool openShelterFallback =
                    isV2Plus && (justTookDamage || recentlyDamaged || curHp < 78.0f || st.combatState == CombatState::Reloading);
                const float (*v3Enemies)[3] = (isV3Plus && (bot.team == 1u || bot.team == 2u)) ? teamEnemyPos[bot.team] : nullptr;
                const size_t v3EnemyCnt = (isV3Plus && (bot.team == 1u || bot.team == 2u)) ? teamEnemyCount[bot.team] : 0u;
                if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                            botPos, targetBasePos, targetEyePos,
                                            bot.team, &myObj,
                                            0xFFFFFFFFu, g_states, kMaxBotSlots,
                                            false, nullptr, 0u, 0u,
                                            newCovId, newIsHigh, newEdgeFlags, newPrefSide, newPreferCorner,
                                            newStand, newPeek, newOutN, avoidPlayerPos,
                                            botPolicy, bot.classId, isDesignatedHacker, openShelterFallback,
                                            v3Enemies, v3EnemyCnt, nowMs, allyHackingNow, isBackupHacker) &&
                    !IsGoalBlacklisted(st, newStand, nowMs)) {
                    const float mdx = newStand[0] - botPos[0];
                    const float mdy = newStand[1] - botPos[1];
                    const float covMoveDist = std::sqrt(mdx * mdx + mdy * mdy);
                    float toCovDotEnemy = 1.0f;
                    if (covMoveDist > 0.1f && dist2d > 0.1f) {
                        toCovDotEnemy = (mdx / covMoveDist) * (dx / dist2d) + (mdy / covMoveDist) * (dy / dist2d);
                    }
                    const bool cqbBadExpose =
                        canPerceiveNow && (st.combatState != CombatState::Reloading) && (dist3d <= 9.5f) &&
                        ((covMoveDist > 5.0f) ||
                         (covMoveDist > 3.5f && toCovDotEnemy < -0.35f && curHp >= 45.0f));
                    if (!cqbBadExpose) {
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
            }

            auto tryCoverToCoverBound = [&]() -> bool {
                if (!cfg.botUseCover || !cfg.botAllowMove || g_coverDisabledByErr || !hasTargetPos || dist3d < (isV1Plus ? 2.8f : 4.2f)) {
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
                const float (*v3Enemies)[3] = (isV3Plus && (bot.team == 1u || bot.team == 2u)) ? teamEnemyPos[bot.team] : nullptr;
                const size_t v3EnemyCnt = (isV3Plus && (bot.team == 1u || bot.team == 2u)) ? teamEnemyCount[bot.team] : 0u;
                if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                            botPos, targetBasePos, targetEyePos,
                                            bot.team, &myObj,
                                            prevCovId, g_states, kMaxBotSlots,
                                            st.inNativeCover, st.inNativeCover ? curOutN2 : nullptr,
                                            st.coverIsHigh, st.coverEdgeFlags,
                                            nextCovId, nextIsHigh, nextEdgeFlags, nextPrefSide, nextPreferCorner,
                                            nextStand, nextPeek, nextOutN, avoidPlayerPos,
                                            botPolicy, bot.classId, isDesignatedHacker, false,
                                            v3Enemies, v3EnemyCnt, nowMs, allyHackingNow, isBackupHacker)) {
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
                    if ((adx * adx + ady * ady) >= (0.22f * 0.22f)) {
                        st.coverApproachLastPos[0] = botPos[0];
                        st.coverApproachLastPos[1] = botPos[1];
                        st.coverApproachLastPos[2] = botPos[2];
                        st.coverApproachStuckSec = 0.0f;
                    } else if (nowMs >= st.yieldUntilMs && st.combatState != CombatState::Reloading) {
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
                    (std::fabs(perpGap) <= 0.11f && tanDist <= 0.26f) ||
                    (std::fabs(perpGap) <= 0.15f && coverDist <= 0.32f && st.coverApproachStuckSec >= 0.35f);

                bool coverOccupiedByPlayer = false;
                if (hasLocalPlayerPos && localTeam == bot.team && st.hasCover) {
                    const float ldx = st.coverStandPos[0] - localPlayerPos[0];
                    const float ldy = st.coverStandPos[1] - localPlayerPos[1];
                    const float ldz = std::fabs(st.coverStandPos[2] - localPlayerPos[2]);
                    coverOccupiedByPlayer = (ldz < 1.6f) && ((ldx * ldx + ldy * ldy) < (1.65f * 1.65f));
                }
                if (!st.hasCover || coverOccupiedByPlayer || dist3d < (isV2Plus ? 2.8f : 3.8f) || flankedInCover || st.tacTimerSec <= 0.0f ||
                    st.coverApproachStuckSec >= 0.72f || st.navFailCount >= 2u || st.consecStuckCount >= 2u) {
                    const bool stuckCoverAbort = st.hasCover &&
                        (st.coverApproachStuckSec >= 0.72f || st.navFailCount >= 2u || st.consecStuckCount >= 2u);
                    if (stuckCoverAbort) {
                        st.lastAbortedCoverId = st.coverId;
                        st.lastAbortedCoverUntilMs = nowMs + 5000ull;
                        st.lastAbortedFromPos[0] = botPos[0];
                        st.lastAbortedFromPos[1] = botPos[1];
                        BlacklistGoal(st, st.coverStandPos, nowMs, 20000ull);
                    }
                    leaveNativeCoverIfActive("approach_abort");
                    st.hasCover = false;
                    st.coverId = 0xFFFFFFFFu;
                    st.navFailCount = 0u;
                    st.consecStuckCount = 0u;
                    st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                    st.lastCoverSearchMs = stuckCoverAbort ? (nowMs + 3500ull) : nowMs;
                } else if (isV5Plus && coverDist > 7.5f && justTookDamage && canPerceiveNow && dist3d <= 22.0f) {
                    bool switchedCloser = false;
                    if (!g_coverDisabledByErr && cfg.botUseCover && cfg.botAllowMove) {
                        uint32_t closeCovId = 0xFFFFFFFFu;
                        uint8_t closeIsHigh = 0, closeEdgeFlags = 0;
                        int8_t closePrefSide = 1;
                        bool closePreferCorner = false;
                        float closeStand[3]{}, closePeek[3]{}, closeOutN[3]{ 1.0f, 0.0f, 0.0f };
                        const float* avoidPlayerPos = (hasLocalPlayerPos && localTeam == bot.team) ? localPlayerPos : nullptr;
                        const float (*v5Enemies)[3] = (bot.team == 1u || bot.team == 2u) ? teamEnemyPos[bot.team] : nullptr;
                        const size_t v5EnemyCnt = (bot.team == 1u || bot.team == 2u) ? teamEnemyCount[bot.team] : 0u;
                        if (SelectBestTacticalCover(i, aiBase, isDx11, exeBase, botGao, targetGao,
                                                    botPos, targetBasePos, targetEyePos,
                                                    bot.team, &myObj,
                                                    0xFFFFFFFFu, g_states, kMaxBotSlots,
                                                    false, nullptr, 0u, 0u,
                                                    closeCovId, closeIsHigh, closeEdgeFlags, closePrefSide, closePreferCorner,
                                                    closeStand, closePeek, closeOutN, avoidPlayerPos,
                                                    botPolicy, bot.classId, isDesignatedHacker, true,
                                                    v5Enemies, v5EnemyCnt, nowMs, allyHackingNow, isBackupHacker)) {
                            const float ncdx = closeStand[0] - botPos[0];
                            const float ncdy = closeStand[1] - botPos[1];
                            const float newMoveDist = std::sqrt(ncdx * ncdx + ncdy * ncdy);
                            if (newMoveDist <= 7.5f && newMoveDist < (coverDist - 2.0f) && !IsGoalBlacklisted(st, closeStand, nowMs)) {
                                st.coverId = closeCovId;
                                st.coverIsHigh = closeIsHigh;
                                st.coverEdgeFlags = closeEdgeFlags;
                                st.coverSlideSign = closePrefSide;
                                st.coverPeekPreferCorner = closePreferCorner;
                                st.coverStandPos[0] = closeStand[0];
                                st.coverStandPos[1] = closeStand[1];
                                st.coverStandPos[2] = closeStand[2];
                                st.coverPeekPos[0] = closePeek[0];
                                st.coverPeekPos[1] = closePeek[1];
                                st.coverPeekPos[2] = closePeek[2];
                                st.coverOutNormal[0] = closeOutN[0];
                                st.coverOutNormal[1] = closeOutN[1];
                                st.coverOutNormal[2] = 0.0f;
                                st.coverNormal[0] = -closeOutN[0];
                                st.coverNormal[1] = -closeOutN[1];
                                st.hasCoverApproachPos = false;
                                st.coverApproachStuckSec = 0.0f;
                                st.tacTimerSec = 6.5f;
                                st.hasNavGoal = false;
                                st.lastCoverSearchMs = nowMs;
                                switchedCloser = true;
                            }
                        }
                    }
                    (void)switchedCloser;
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
                    st.tacTimerSec = (curHp >= 65.0f && inCombatAwareness)
                        ? (0.42f + 0.32f * NextRand01(st.prngState))
                        : (0.65f + 0.50f * NextRand01(st.prngState));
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
                if (st.combatState == CombatState::Reloading ||
                    (curHp > 0.0f && curHp < 40.0f && st.inCoverHiddenSec < 2.2f)) {
                    if (st.tacTimerSec < 0.55f) st.tacTimerSec = 0.55f;
                }
                if (isV4Plus && st.combatState != CombatState::Reloading && !flankedInCover &&
                    curHp >= 65.0f && hasTargetPos && !targetInCoverNow && dist3d <= 28.0f) {
                    if (st.tacTimerSec > 0.38f) st.tacTimerSec = 0.38f;
                }
                const float v11HoldLimit = (isV11Plus && !inCombatAwareness && v11Cmd.wantHoldCover)
                    ? std::clamp(v11Cmd.holdDurationSec, 3.5f, 12.5f)
                    : 0.0f;
                const float maxCoverTotalSec = (v11HoldLimit > 0.0f)
                    ? (v11HoldLimit + 2.0f)
                    : ((endgameHold && distToObj2d <= 18.0f) ? 26.0f : 18.0f);
                const bool coverTimedOut =
                    (st.inCoverHiddenSec >= (v11HoldLimit > 0.0f ? v11HoldLimit : 5.5f) && st.combatState != CombatState::Reloading) ||
                    (st.inCoverTotalSec >= maxCoverTotalSec);
                const bool elevatedFromAction =
                    (myObj.valid && std::fabs(botPos[2] - myObj.pos[2]) > 2.2f) ||
                    (hasTargetPos && std::fabs(botPos[2] - targetBasePos[2]) > 2.2f);
                if (!st.hasCover || !st.inNativeCover || dist3d < (isV1Plus ? 2.8f : 3.8f) || flankedInCover) {
                    if (!tryCoverToCoverBound()) {
                        leaveNativeCoverIfActive("hidden_exit");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                        st.lastCoverSearchMs = nowMs;
                    }
                } else if (coverTimedOut && st.combatState != CombatState::Reloading) {
                    if (elevatedFromAction) {
                        BlacklistGoal(st, st.coverStandPos, nowMs, 15000ull);
                        leaveNativeCoverIfActive("cover_timeout_redeploy");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.hasNavGoal = false;
                        st.lastCoverSearchMs = nowMs + 5500ull;
                    } else if (!tryCoverToCoverBound()) {
                        leaveNativeCoverIfActive("cover_timeout_redeploy");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.hasNavGoal = false;
                        st.lastCoverSearchMs = nowMs + 2500ull;
                    }
                } else {
                    bool v7CompromisedBound = false;
                    if (isV7Plus && hasTargetPos && curHp < 78.0f && (bot.team == 1u || bot.team == 2u)) {
                        bool curCoverThreat = false;
                        ComputeCoverCounterRisk(
                            bot.team, st.coverId, botPos, teamEnemyPos[bot.team], teamEnemyCount[bot.team], nowMs, &curCoverThreat);
                        if (curCoverThreat && st.tacTimerSec <= 0.25f) {
                            if (tryCoverToCoverBound()) {
                                AutoTest::OnTacticalDecision(2u);
                                v7CompromisedBound = true;
                            } else {
                                st.tacTimerSec = 0.65f;
                            }
                        }
                    }
                    if (!v7CompromisedBound && st.tacTimerSec <= 0.0f && st.combatState != CombatState::Reloading) {
                    if (isV2Plus && isDesignatedHacker && myObj.valid && myObj.usableEnt != 0u && !myObj.usableLocked &&
                        curHp >= 55.0f && !immediateThreat && !recentlyDamaged && distToObj2d > 1.85f &&
                        distToObj2d <= (isV11Plus ? 28.0f : 22.0f)) {
                        leaveNativeCoverIfActive("push_terminal");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.lastCoverSearchMs = nowMs;
                    } else if (isV1Plus && isDesignatedHacker && myObj.valid && myObj.usableEnt != 0u &&
                        !immediateThreat && !recentlyDamaged && distToObj2d > 1.85f && distToObj2d <= 20.0f) {
                        leaveNativeCoverIfActive("push_terminal");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.lastCoverSearchMs = nowMs;
                    } else if (!isV1Plus && isDesignatedHacker && myObj.valid && myObj.usableEnt != 0u &&
                        !immediateThreat && !recentlyDamaged && distToObj2d > 1.85f && distToObj2d <= 20.0f) {
                        leaveNativeCoverIfActive("push_terminal");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.lastCoverSearchMs = nowMs;
                    } else if (!inCombatAwareness) {
                        if (isV11Plus && v11Cmd.wantHoldCover && st.inCoverHiddenSec < v11HoldLimit) {
                            st.tacTimerSec = 0.40f;
                        } else if (isV11Plus) {
                            if (!(hasTargetPos && dist3d >= 9.0f && tryCoverToCoverBound())) {
                                leaveNativeCoverIfActive("v11_overwatch_done");
                                st.hasCover = false;
                                st.coverId = 0xFFFFFFFFu;
                                st.tacState = TacticalState::Patrol;
                                st.hasPatrolGoal = false;
                                st.lastCoverSearchMs = nowMs;
                            }
                        } else if (isV5Plus && myObj.valid && myObj.usableLocked && distToObj2d <= 18.0f &&
                            !isDesignatedHacker && st.inCoverHiddenSec < 2.4f) {
                            st.tacTimerSec = 0.45f;
                        } else if (!(dist3d >= 9.0f && tryCoverToCoverBound())) {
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
                        if (isV1Plus && hasTargetPos) {
                            const float rightX = -st.coverOutNormal[1];
                            const float rightY =  st.coverOutNormal[0];
                            const float rightDot = dx * rightX + dy * rightY;
                            if (std::fabs(rightDot) > 0.35f) {
                                const int8_t wantSign = (rightDot >= 0.0f) ? 1 : -1;
                                const bool wantSideOpen = (wantSign > 0) ? peekOpts.canCornerRight : peekOpts.canCornerLeft;
                                if (wantSign != st.coverSlideSign && wantSideOpen) {
                                    st.coverSlideSign = wantSign;
                                    SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, nullptr);
                                }
                            }
                        }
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
                            const bool wantBlind = isV1Plus
                                ? (allowBlindMode && curHp > 0.0f && curHp < 32.0f && dist3d < 8.5f && NextRand01(st.prngState) < 0.30f)
                                : (allowBlindMode &&
                                   ((dist3d < 9.5f && NextRand01(st.prngState) < 0.40f) ||
                                    (curHp > 0.0f && curHp < 48.0f && NextRand01(st.prngState) < 0.65f)));
                            const uint32_t peekMode = wantBlind ? 2u : 1u;
                            uint32_t m2 = 0, m3 = 0, peekExc = 0;
                            const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                            SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, preferCorner, peekMode, &m2, &m3, &peekExc);
                            st.coverPeekPreferCorner = preferCorner;
                            st.coverActivePeekMode = static_cast<uint8_t>(peekMode);
                            st.coverPeekFireReadyMs = nowMs + 280ull;
                            st.currentAimMode = wantBlind ? 0u : 1u;
                            st.tacState = wantBlind ? TacticalState::CoverBlindFire : TacticalState::CoverAdsFire;
                            st.tacTimerSec = isV1Plus
                                ? (2.15f + 0.85f * NextRand01(st.prngState))
                                : (1.65f + 0.70f * NextRand01(st.prngState));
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
                }
            } else if (st.tacState == TacticalState::CoverBlindFire || st.tacState == TacticalState::CoverAdsFire) {
                if (isV1Plus && st.inNativeCover && hasTargetPos && toEnemyDot >= 0.02f) {
                    const float rightX = -st.coverOutNormal[1];
                    const float rightY =  st.coverOutNormal[0];
                    const float rightDot = dx * rightX + dy * rightY;
                    if (std::fabs(rightDot) > 0.35f) {
                        const int8_t wantSign = (rightDot >= 0.0f) ? 1 : -1;
                        if (wantSign != st.coverSlideSign) {
                            const CoverPeekOptions peekOpts =
                                EvaluateCoverPeekOptions(isDx11, exeBase, botGao, botPos, st.coverOutNormal, st.coverIsHigh != 0u);
                            const bool wantSideOpen = (wantSign > 0) ? peekOpts.canCornerRight : peekOpts.canCornerLeft;
                            if (wantSideOpen || st.coverIsHigh == 0u) {
                                st.coverSlideSign = wantSign;
                                const uint32_t bRightNew = (st.coverSlideSign > 0) ? 1u : 0u;
                                SehUpdateNativeCoverSide(aiBase, ent, bRightNew, st.coverIsHigh, nullptr);
                                SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRightNew, st.coverPeekPreferCorner,
                                                   static_cast<uint32_t>(st.coverActivePeekMode), nullptr, nullptr, nullptr);
                            }
                        }
                    }
                }
                const bool steepCoverAngle = (st.inNativeCover && hasTargetPos && toEnemyDot < (isV1Plus ? 0.02f : 0.42f));
                if (!st.hasCover || !st.inNativeCover || dist3d < (isV1Plus ? 2.8f : 3.8f) || flankedInCover || steepCoverAngle) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    if (!tryCoverToCoverBound()) {
                        leaveNativeCoverIfActive("flanked_peek");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol;
                        st.lastCoverSearchMs = nowMs;
                    }
                } else if (isV3Plus && justTookDamage && curHp > 0.0f && curHp < 28.0f) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                    SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, st.coverPeekPreferCorner, 0u, nullptr, nullptr, nullptr);
                    st.coverActivePeekMode = 0u;
                    st.currentAimMode = 0u;
                    st.tacState = TacticalState::InCoverHidden;
                    st.tacTimerSec = 1.65f;
                    v7TuckedFromDmgThisTick = true;
                } else if (isV7Plus &&
                           ((justTookDamage && curHp > 0.0f && curHp < 72.0f) ||
                            (st.recentDmgAccum >= 22.0f && curHp > 0.0f && curHp < 82.0f)) &&
                           targetHp > 30.0f) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    const CoverPeekOptions peekOptsV7 =
                        EvaluateCoverPeekOptions(isDx11, exeBase, botGao, botPos, st.coverOutNormal, st.coverIsHigh != 0u);
                    const bool oppOpenV7 = (st.coverSlideSign > 0) ? peekOptsV7.canCornerLeft : peekOptsV7.canCornerRight;
                    if (oppOpenV7) {
                        st.coverSlideSign = static_cast<int8_t>(-st.coverSlideSign);
                        SehUpdateNativeCoverSide(aiBase, ent, (st.coverSlideSign > 0) ? 1u : 0u, st.coverIsHigh, nullptr);
                    }
                    const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                    SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, st.coverPeekPreferCorner, 0u, nullptr, nullptr, nullptr);
                    st.coverActivePeekMode = 0u;
                    st.currentAimMode = 0u;
                    st.tacState = TacticalState::InCoverHidden;
                    st.tacTimerSec = 0.95f + 0.40f * NextRand01(st.prngState);
                    st.recentDmgAccum = 0.0f;
                    v7TuckedFromDmgThisTick = true;
                    AutoTest::OnTacticalDecision(1u);
                } else if (!inCombatAwareness || st.tacTimerSec <= 0.0f || st.combatState == CombatState::Reloading) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    const ULONGLONG sinceSeen = st.lastSeenTargetMs ? (nowMs - st.lastSeenTargetMs) : 9999ull;
                    const uint32_t maxPeeksBeforeBound =
                        (endgameHold && distToObj2d <= 18.0f)
                            ? 10u
                            : ((isV2Plus && myObj.valid && myObj.usableLocked && distToObj2d <= 18.0f) ? 8u : (isV1Plus ? 5u : 3u));
                    const bool v6StalemateFlank =
                        isV6Plus && !(endgameHold && distToObj2d <= 18.0f) &&
                        targetInCoverNow && st.coverPeeksDone >= 2u && !justTookDamage && !recentlyDamaged &&
                        curHp >= 65.0f && distToObj2d > 10.0f &&
                        !(myObj.valid && myObj.usableLocked && distToObj2d <= 16.0f);
                    const bool maxTotalReached =
                        st.inCoverTotalSec >= ((endgameHold && distToObj2d <= 18.0f) ? 26.0f : 18.0f);
                    const bool elevatedFromAction =
                        (myObj.valid && std::fabs(botPos[2] - myObj.pos[2]) > 2.2f) ||
                        (hasTargetPos && std::fabs(botPos[2] - targetBasePos[2]) > 2.2f);
                    if (st.combatState != CombatState::Reloading && maxTotalReached && elevatedFromAction) {
                        BlacklistGoal(st, st.coverStandPos, nowMs, 15000ull);
                        leaveNativeCoverIfActive("cover_timeout_redeploy");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::Patrol;
                        st.hasPatrolGoal = false;
                        st.hasNavGoal = false;
                        st.lastCoverSearchMs = nowMs + 5500ull;
                    } else if (st.combatState != CombatState::Reloading &&
                        (st.coverPeeksDone >= maxPeeksBeforeBound || v6StalemateFlank || sinceSeen > 4500ull || maxTotalReached)) {
                        if (!tryCoverToCoverBound()) {
                            leaveNativeCoverIfActive("reposition");
                            st.hasCover = false;
                            st.coverId = 0xFFFFFFFFu;
                            st.tacState = maxTotalReached ? TacticalState::Patrol : (inCombatAwareness ? TacticalState::EngageOpen : TacticalState::Patrol);
                            st.hasPatrolGoal = false;
                            st.lastCoverSearchMs = maxTotalReached ? (nowMs + 2500ull) : nowMs;
                        }
                    } else {
                        const uint32_t bRight = (st.coverSlideSign > 0) ? 1u : 0u;
                        SehSetCoverAdsPeek(aiBase, ent, st.coverIsHigh, bRight, st.coverPeekPreferCorner, 0u, nullptr, nullptr, nullptr);
                        st.coverActivePeekMode = 0u;
                        st.currentAimMode = 0u;
                        st.tacState = TacticalState::InCoverHidden;
                        st.tacTimerSec = isV1Plus
                            ? (0.55f + 0.40f * NextRand01(st.prngState))
                            : (0.75f + 0.50f * NextRand01(st.prngState));
                    }
                }
            }
        }
        } // end if (!wantInteractNow)

        if (dmgDeltaThisTick > 0.1f) {
            AutoTest::OnBotDamagedDetailed(
                i, static_cast<uint8_t>(bot.team), botPolicy,
                dmgDeltaThisTick, curHp, st.inNativeCover, st.coverId,
                static_cast<uint8_t>(st.tacState),
                (v7TuckedFromDmgThisTick || st.inNativeCover), botPos, nowMs);
        }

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
        const bool useObjExitInFlight = (!st.isInteractingObj && SehIsEmbeddedActionActive(ent, Game::PlayerOff::kUseObjActionObj)) ||
                                        (nowMs < st.interactExitUntilMs);
        const bool targetInEnemyBase = hasTargetPos && IsPosInEnemyBaseZone(bot.team, targetBasePos, &myObj);
        const bool botInEnemyBase = inNativeKillZone || IsPosInEnemyBaseZone(bot.team, botPos, &myObj, 10.0f);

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
                st.lastKnownTargetPos[2] + (targetIsDbno ? 0.36f : 1.42f)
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

        // Flush-out / Sight-Loss / 50% Variant Throwable Trigger (Action 0x12, strict 1 throwable per life)
        bool justStartedGrenade = false;
        float grenadeAimDir[3]{ baseAimDir[0], baseAimDir[1], baseAimDir[2] };
        bool v8TargetNearObj = false;
        if (hasTargetPos && myObj.valid) {
            const float todx = targetBasePos[0] - myObj.pos[0];
            const float tody = targetBasePos[1] - myObj.pos[1];
            v8TargetNearObj = ((todx * todx + tody * tody) <= (15.0f * 15.0f));
        }
        bool v10TargetNearCamper = false;
        if (isV10Plus && hasTargetPos && hasTeamCamperPos) {
            const float cdx = targetBasePos[0] - teamCamperPos[0];
            const float cdy = targetBasePos[1] - teamCamperPos[1];
            v10TargetNearCamper = ((cdx * cdx + cdy * cdy) <= (20.0f * 20.0f));
        }
        const float baseFlushSec = (std::min)(cfg.botGrenadeFlushSec, 2.0f);
        const float effFlushSec = (isV10Plus && inCounterPush && !isDesignatedHacker && (v8TargetNearObj || v10TargetNearCamper) && dist3d >= 8.0f && dist3d <= 32.0f)
            ? (std::min)(baseFlushSec, 0.95f)
            : ((isV8Plus && enemyOwnsObj && !isDesignatedHacker && v8TargetNearObj && dist3d >= 8.0f && dist3d <= 32.0f)
                ? (std::min)(baseFlushSec, 1.15f)
                : ((isV6Plus && (targetInCoverNow || targetElevated) && dist3d >= 7.5f && dist3d <= 32.0f)
                    ? (std::min)(baseFlushSec, 1.15f)
                    : baseFlushSec));
        const float effBotCdSec = (std::min)(cfg.botGrenadeCooldownSec, 7.5f);
        const bool triggerByVariantSpot =
            st.isGrenadeFirstVariant && (st.throwableAmmoLeft > 0u) &&
            hasTargetPos && canPerceiveNow &&
            (st.inNativeCover || dist3d >= 16.5f) &&
            (dist3d >= 11.0f && dist3d <= 34.0f) && !targetInEnemyBase;
        const bool triggerBySightLost = st.lostSightThrowPending && (nowMs >= st.lostSightThrowAtMs) && !canPerceiveNow;
        const bool triggerByCoverFlush = hasTargetPos && (!canPerceiveNow || targetInCoverNow || targetElevated) && st.hasLastKnownTarget &&
                                         (st.inNativeCover || !canPerceiveNow || dist3d >= 14.0f) &&
                                         (st.targetCampSec >= effFlushSec);
        const ULONGLONG reqArmedMs = triggerByVariantSpot ? 1600ull : 2500ull;
        const bool teamGrenadeCdOk = triggerByVariantSpot ? true : (nowMs >= g_teamGrenadeCooldownUntilMs[bot.team]);
        if (cfg.botAllowGrenades &&
            st.throwableAmmoLeft > 0u &&
            !st.loggedGrenadeEmpty &&
            !isDesignatedHacker &&
            !justTookDamage && !recentlyDamaged &&
            !grenadeInFlight && !swapInFlight && !crossingInFlight && !wantInteractNow && !useObjExitInFlight && !waitingForBusyLadder &&
            !botInEnemyBase &&
            (st.combatState != CombatState::Reloading) &&
            sinceArmedMs >= reqArmedMs &&
            (bot.team == 1u || bot.team == 2u) &&
            nowMs >= st.grenadeCooldownUntilMs &&
            teamGrenadeCdOk &&
            (triggerByVariantSpot || triggerBySightLost || triggerByCoverFlush)) {
            const float throwTargetPos[3]{
                triggerByVariantSpot ? targetBasePos[0] : (triggerBySightLost ? st.lostSightThrowPos[0] : st.lastKnownTargetPos[0]),
                triggerByVariantSpot ? targetBasePos[1] : (triggerBySightLost ? st.lostSightThrowPos[1] : st.lastKnownTargetPos[1]),
                triggerByVariantSpot ? targetBasePos[2] : (triggerBySightLost ? st.lostSightThrowPos[2] : st.lastKnownTargetPos[2])
            };
            const float tdx = throwTargetPos[0] - botPos[0];
            const float tdy = throwTargetPos[1] - botPos[1];
            const float tdz = throwTargetPos[2] - botPos[2];
            const float throwDist = std::sqrt(tdx * tdx + tdy * tdy + tdz * tdz);
            const float minThrowDist = triggerByVariantSpot ? 11.0f : 5.5f;
            if (throwDist >= minThrowDist && throwDist <= 34.0f && !IsPosInEnemyBaseZone(bot.team, throwTargetPos, &myObj)) {
                bool friendlyNearBlast = false;
                for (size_t k = 0; k < clampedCount; ++k) {
                    if (bots[k].team != bot.team || !bots[k].entity) continue;
                    float aPos[3]{};
                    if (!SehReadEntityPos(bots[k].entity, aiBase, aPos)) continue;
                    const float fdx = aPos[0] - throwTargetPos[0];
                    const float fdy = aPos[1] - throwTargetPos[1];
                    if ((fdx * fdx + fdy * fdy) <= (4.5f * 4.5f)) {
                        friendlyNearBlast = true;
                        break;
                    }
                }
                if (!friendlyNearBlast && localPlayerEnt && localTeam == bot.team && ValidatePlayerEntity(localPlayerEnt, aiBase)) {
                    float pPos[3]{};
                    if (SehReadEntityPos(localPlayerEnt, aiBase, pPos)) {
                        const float pdx = pPos[0] - throwTargetPos[0];
                        const float pdy = pPos[1] - throwTargetPos[1];
                        if ((pdx * pdx + pdy * pdy) <= (4.5f * 4.5f)) {
                            friendlyNearBlast = true;
                        }
                    }
                }
                if (!friendlyNearBlast) {
                    ReleaseTriggerForState(st, aiBase, ent);
                    if (st.inNativeCover) {
                        leaveNativeCoverIfActive("grenade_throw");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::EngageOpen;
                        st.lastCoverSearchMs = 0ull;
                    }
                    st.grenadeCooldownUntilMs = nowMs + static_cast<ULONGLONG>(effBotCdSec * 1000.0f);
                    uint16_t gH = 0u;
                    uint32_t gType = 0u, gExc = 0u;
                    if (SehStartThrowGrenade(aiBase, ent, &gH, &gType, &gExc)) {
                        const float campVal = st.targetCampSec;
                        const char* reasonTag = triggerByVariantSpot ? "variant_spot" : (triggerBySightLost ? "sight_lost" : "cover_flush");
                        st.grenadeStartMs = nowMs;
                        st.throwableAmmoLeft = 0u; // Strictly 1 throwable per life; resume normal shooting afterward
                        g_teamGrenadeCooldownUntilMs[bot.team] = nowMs + (triggerByVariantSpot ? 600ull : 2500ull);
                        AutoTest::OnBotThrewGadgetDetailed(
                            i, static_cast<uint8_t>(bot.team), bot.classId, st.isGrenadeFirstVariant,
                            reasonTag, botPos, throwTargetPos, throwDist, nowMs);
                        st.targetCampSec = 0.0f;
                        st.lostSightThrowPending = false;
                        st.lostSightTargetEnt = 0;
                        justStartedGrenade = true;
                        const float g2d = std::sqrt(tdx * tdx + tdy * tdy);
                        if (g2d > 0.1f) {
                            const float arcZ = 0.22f + std::clamp((g2d - 10.0f) * 0.015f, 0.0f, 0.24f) +
                                               std::clamp((tdz - 0.8f) * 0.065f, 0.0f, 0.26f);
                            const float normLen = std::sqrt(1.0f + arcZ * arcZ);
                            grenadeAimDir[0] = (tdx / g2d) / normLen;
                            grenadeAimDir[1] = (tdy / g2d) / normLen;
                            grenadeAimDir[2] = arcZ / normLen;
                        }
                        if (st.channelDiagLogsLeft > 0u) {
                            --st.channelDiagLogsLeft;
                            Core::Logger::Log(
                                "BOT_AI",
                                "Bot[%zu] GRENADE_THROW reason=%s cls=%u act=0x12 h=0x%04X type=%u dist=%.1fm campSec=%.1f exc=0x%08X",
                                i + 1, reasonTag, static_cast<uint32_t>(bot.classId),
                                static_cast<uint32_t>(gH), gType, throwDist, campVal, gExc);
                            Core::Logger::Flush();
                        }
                    } else {
                        st.lostSightThrowPending = false;
                        st.lostSightTargetEnt = 0;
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
        }

        const bool canEngageOrSuppressNow = canPerceiveNow || canSuppressCoverNow;
        float covDistNow = 999.0f;
        if (st.tacState == TacticalState::MoveToCover && st.hasCover) {
            const float cdx = st.coverStandPos[0] - botPos[0];
            const float cdy = st.coverStandPos[1] - botPos[1];
            covDistNow = std::sqrt(cdx * cdx + cdy * cdy);
        }
        const bool cqbBreakCoverFire = (st.tacState == TacticalState::MoveToCover) && canPerceiveNow &&
                                       (((st.tacTimerSec < 8.5f) && dist3d <= 9.5f && covDistNow > 3.5f) ||
                                        (targetIsDbno && dist3d <= 10.0f && covDistNow > 2.5f));
        bool allowFireThisTick = !crossingInFlight && !wantInteractNow && !grenadeInFlight && !justStartedGrenade && !swapInFlight &&
                                 canEngageOrSuppressNow &&
                                 ((st.tacState != TacticalState::InCoverHidden) || cqbBreakCoverFire);
        if (cqbBreakCoverFire) {
            st.tacState = TacticalState::EngageOpen;
            st.hasCover = false;
            st.coverId = 0xFFFFFFFFu;
        }

        const bool needGrenadeEvade =
            (nearestHazardIdx >= 0) && (nearestHazardDistSq < (5.5f * 5.5f)) &&
            !crossingInFlight && !wantInteractNow && !useObjExitInFlight && !waitingForBusyLadder;

        if (crossingInFlight || wantInteractNow || useObjExitInFlight || waitingForBusyLadder || grenadeInFlight || justStartedGrenade) {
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
            if (inNativeKillZone && st.hasLastSafePos) {
                retreatGoal[0] = st.lastSafePos[0];
                retreatGoal[1] = st.lastSafePos[1];
                retreatGoal[2] = st.lastSafePos[2];
            } else {
                GetMidfieldAnchor(bot.team, myObj, st.initPos, retreatGoal);
            }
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
                    if (isV11Plus) {
                        const bool v11SafeTerminalRush =
                            myObj.valid && myObj.usableEnt != 0u && !myObj.usableLocked &&
                            !allyHackingNow && (myObj.currentUserHandle == 0u) && !immediateThreat &&
                            distToObj2d <= 12.0f && (isDesignatedHacker || distToObj2d <= 9.0f);
                        if (!v11Cmd.hasMoveGoal && !v11SafeTerminalRush) {
                            st.hasPatrolGoal = false;
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                        } else {
                            float v11Goal[3]{
                                v11SafeTerminalRush ? myObj.pos[0] : v11Cmd.moveGoal[0],
                                v11SafeTerminalRush ? myObj.pos[1] : v11Cmd.moveGoal[1],
                                v11SafeTerminalRush ? myObj.pos[2] : v11Cmd.moveGoal[2]
                            };
                            if (!v11SafeTerminalRush &&
                                (IsPosInEnemyBaseZone(bot.team, v11Goal, &myObj) || IsGoalBlacklisted(st, v11Goal, nowMs))) {
                                GetMidfieldAnchor(bot.team, myObj, botPos, v11Goal);
                            }
                            if (!v11SafeTerminalRush &&
                                (st.navFailCount >= 2u || st.consecStuckCount >= 2u || st.detourTimerSec > 0.0f)) {
                                if (st.navFailCount >= 2u || IsGoalBlacklisted(st, v11Goal, nowMs) || std::fabs(v11Goal[2] - botPos[2]) > 1.5f) {
                                    GetMidfieldAnchor(bot.team, myObj, botPos, v11Goal);
                                }
                                if (st.navFailCount >= 2u) st.navFailCount = 0u;
                                if (st.consecStuckCount >= 2u) st.consecStuckCount = 0u;
                            }
                            st.patrolGoalPos[0] = v11Goal[0];
                            st.patrolGoalPos[1] = v11Goal[1];
                            st.patrolGoalPos[2] = v11Goal[2];
                            st.hasPatrolGoal = true;

                            const float pgdx = st.patrolGoalPos[0] - botPos[0];
                            const float pgdy = st.patrolGoalPos[1] - botPos[1];
                            const float patrolGoalDist = std::sqrt(pgdx * pgdx + pgdy * pgdy);
                            const bool isTerminalHackHold =
                                (v11SafeTerminalRush || v11Cmd.role == Ai::SquadRole::ObjectiveBreacher) &&
                                myObj.valid && !myObj.usableLocked &&
                                (patrolGoalDist <= 0.75f);

                            if (isTerminalHackHold) {
                                wantGait = MoveGait::Idle;
                                speed01 = 0.0f;
                            } else {
                                ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                                      botPos, st.patrolGoalPos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                                const bool wantRushNow = v11SafeTerminalRush ? (patrolGoalDist > 3.5f) : v11Cmd.wantSprint;
                                const bool clearOrLongNav = (!obstacleNear || (st.navWaypointCount > 0u && patrolGoalDist > 7.0f));
                                if (cfg.botAllowSprint && wantRushNow && clearOrLongNav &&
                                    !(canPerceiveNow && dist3d <= 25.0f) &&
                                    patrolGoalDist > 4.5f && st.combatState != CombatState::Reloading) {
                                    wantGait = MoveGait::Sprint;
                                    speed01 = 1.0f;
                                } else {
                                    wantGait = MoveGait::Walk;
                                    speed01 = ((v11SafeTerminalRush || v11Cmd.role == Ai::SquadRole::ObjectiveBreacher) && patrolGoalDist < 3.0f)
                                        ? std::clamp(patrolGoalDist * 0.55f, 0.45f, 0.80f)
                                        : 0.78f;
                                }
                            }
                        }
                    } else {
                    bool splitTeamObj = false;
                    if (teamObj[1].valid && teamObj[2].valid) {
                        const float sdox = teamObj[1].pos[0] - teamObj[2].pos[0];
                        const float sdoy = teamObj[1].pos[1] - teamObj[2].pos[1];
                        splitTeamObj = (sdox * sdox + sdoy * sdoy) > (25.0f * 25.0f);
                    }
                    bool objNearOwnSpawn = false;
                    if (myObj.valid && (bot.team == 1u || bot.team == 2u) && g_baseZones.team[bot.team].valid) {
                        const float bdx = myObj.pos[0] - g_baseZones.team[bot.team].center[0];
                        const float bdy = myObj.pos[1] - g_baseZones.team[bot.team].center[1];
                        objNearOwnSpawn = (bdx * bdx + bdy * bdy) < (32.0f * 32.0f);
                    }
                    bool useObjPatrol = myObj.valid && (nowMs >= st.objAvoidUntilMs);
                    if (useObjPatrol && !isDesignatedHacker) {
                        if (myObj.usableEnt == 0u && objNearOwnSpawn) {
                            useObjPatrol = false; // never camp own spawn on a non-terminal objective
                        } else if (splitTeamObj) {
                            useObjPatrol = ((i % 4u) == 0u); // at most 1 defender near own-side split objective; rest push/engage
                        } else if (isV3Plus) {
                            useObjPatrol = myObj.usableLocked ? ((i % 5u) != 4u) : ((i % 6u) != 5u);
                        } else if (isV2Plus) {
                            useObjPatrol = myObj.usableLocked ? ((i % 5u) != 4u) : ((i % 4u) != 3u);
                        } else {
                            useObjPatrol = ((i % 2u) == 0u); // half squad guards contested objective, half flanks/pushes enemies
                        }
                    }

                    if (useObjPatrol) {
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
                                                (st.consecStuckCount >= 2u) || (st.navFailCount >= 1u) ||
                                                (st.hasPatrolGoal && IsGoalBlacklisted(st, st.patrolGoalPos, nowMs)) ||
                                                (st.navFailCount >= 2u && st.hasPatrolGoal && std::fabs(st.patrolGoalPos[2] - botPos[2]) > 0.45f);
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
                                const bool hadNavFail = (st.navFailCount >= 1u);
                                const float stuckRot = (st.consecStuckCount >= 2u) ? 2.15f : 0.0f;
                                if (hadNavFail && std::fabs(myObj.pos[2] - botPos[2]) > 0.45f) {
                                    st.objAvoidUntilMs = nowMs + 20000ull;
                                    st.hasPatrolGoal = false;
                                    st.hasNavGoal = false;
                                    st.navFailCount = 0u;
                                } else {
                                if (hadNavFail || st.consecStuckCount >= 2u) {
                                    st.navFailCount = 0u;
                                    st.consecStuckCount = 0u;
                                    st.hasNavGoal = false;
                                }
                                float chosenCand[3]{ myObj.pos[0], myObj.pos[1], myObj.pos[2] };
                                bool pickedObjCand = false;
                                if (hadNavFail && !IsGoalBlacklisted(st, myObj.pos, nowMs)) {
                                    const float ang = static_cast<float>(i) * 1.15f;
                                    float cand[3]{
                                        myObj.pos[0] + std::cos(ang) * 1.5f,
                                        myObj.pos[1] + std::sin(ang) * 1.5f,
                                        myObj.pos[2]
                                    };
                                    if (!IsGoalBlacklisted(st, cand, nowMs) && !IsPosInEnemyBaseZone(bot.team, cand, &myObj)) {
                                        chosenCand[0] = cand[0];
                                        chosenCand[1] = cand[1];
                                        chosenCand[2] = cand[2];
                                        pickedObjCand = true;
                                    }
                                }
                                if (!pickedObjCand) {
                                    const float baseAng = static_cast<float>(i) * 1.15f + stuckRot + NextRandSigned(st.prngState) * 0.45f;
                                    const float ring = (isV4Plus && bot.classId == 1u && !isDesignatedHacker)
                                        ? (10.5f + static_cast<float>(i % 4u) * 1.6f)
                                        : ((isV6Plus && myObj.usableLocked && !isDesignatedHacker && (i % 3u == 0u))
                                            ? (11.5f + static_cast<float>(i % 3u) * 1.8f)
                                            : ((isV2Plus && myObj.usableLocked)
                                                ? (5.0f + static_cast<float>(i % 4u) * 1.6f)
                                                : (6.5f + static_cast<float>(i % 4u) * 1.8f)));
                                    float bestHeat = 1e9f;
                                    for (int attempt = 0; attempt < 6; ++attempt) {
                                        const float testAng = baseAng + static_cast<float>(attempt) * 1.0472f;
                                        float cand[3]{
                                            myObj.pos[0] + std::cos(testAng) * ring,
                                            myObj.pos[1] + std::sin(testAng) * ring,
                                            myObj.pos[2]
                                        };
                                        if (!IsPosInEnemyBaseZone(bot.team, cand, &myObj) &&
                                            !IsGoalBlacklisted(st, cand, nowMs)) {
                                            if (!isV3Plus) {
                                                chosenCand[0] = cand[0];
                                                chosenCand[1] = cand[1];
                                                chosenCand[2] = cand[2];
                                                pickedObjCand = true;
                                                break;
                                            }
                                            const float h = isV4Plus
                                                ? ComputeCorridorDeathHeat(bot.team, botPos, cand, 11.0f, nowMs)
                                                : ComputeTeamDeathHeat(bot.team, cand, 12.0f, nowMs);
                                            if (!pickedObjCand || h < bestHeat - 0.05f) {
                                                bestHeat = h;
                                                chosenCand[0] = cand[0];
                                                chosenCand[1] = cand[1];
                                                chosenCand[2] = cand[2];
                                                pickedObjCand = true;
                                            }
                                        }
                                    }
                                }
                                if (!pickedObjCand && (IsGoalBlacklisted(st, chosenCand, nowMs) || IsPosInEnemyBaseZone(bot.team, chosenCand, &myObj))) {
                                    const float fallbackBaseYaw = NextRandSigned(st.prngState) * 3.1415926f;
                                    float fallbackAng = fallbackBaseYaw;
                                    if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                                        for (int attempt = 0; attempt < 6; ++attempt) {
                                            const float testAng = fallbackBaseYaw + static_cast<float>(attempt) * 1.0472f;
                                            const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                            const float rEnd[3]{
                                                rStart[0] + std::cos(testAng) * 4.0f,
                                                rStart[1] + std::sin(testAng) * 4.0f,
                                                rStart[2]
                                            };
                                            bool clearFwd = true;
                                            uint32_t hits = 0, handle = 0, rayExc = 0;
                                            if (SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clearFwd, &hits, &handle, &rayExc) && clearFwd) {
                                                float testCand[3]{
                                                    botPos[0] + std::cos(testAng) * 10.0f,
                                                    botPos[1] + std::sin(testAng) * 10.0f,
                                                    botPos[2]
                                                };
                                                if (!IsGoalBlacklisted(st, testCand, nowMs) && !IsPosInEnemyBaseZone(bot.team, testCand, &myObj)) {
                                                    fallbackAng = testAng;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    chosenCand[0] = botPos[0] + std::cos(fallbackAng) * 10.0f;
                                    chosenCand[1] = botPos[1] + std::sin(fallbackAng) * 10.0f;
                                    chosenCand[2] = botPos[2];
                                }
                                st.patrolGoalPos[0] = chosenCand[0];
                                st.patrolGoalPos[1] = chosenCand[1];
                                st.patrolGoalPos[2] = chosenCand[2];
                                st.hasPatrolGoal = true;
                                st.tacTimerSec = 5.5f;
                                }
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
                            if (cfg.botAllowSprint && !obstacleNear &&
                                !(canPerceiveNow && dist3d <= 25.0f) &&
                                patrolGoalDist > 4.5f && st.combatState != CombatState::Reloading) {
                                wantGait = MoveGait::Sprint;
                                speed01 = 1.0f;
                            } else {
                                wantGait = MoveGait::Walk;
                                speed01 = shouldHoldForHack ? std::clamp(patrolGoalDist * 0.55f, 0.45f, 0.80f) : 0.78f;
                            }
                        }
                    } else {
                        if (st.hasLastKnownTarget &&
                            (IsPosInEnemyBaseZone(bot.team, st.lastKnownTargetPos, &myObj) ||
                             IsGoalBlacklisted(st, st.lastKnownTargetPos, nowMs))) {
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

                        bool needNewPatrol = !st.hasPatrolGoal ||
                                             (st.detourTimerSec <= 0.0f && (
                                                 (st.tacTimerSec <= 0.0f) ||
                                                 (st.navFailCount >= 1u) || (st.consecStuckCount >= 2u) ||
                                                 (st.hasPatrolGoal && IsPosInEnemyBaseZone(bot.team, st.patrolGoalPos, &myObj)) ||
                                                 (st.hasPatrolGoal && IsGoalBlacklisted(st, st.patrolGoalPos, nowMs)) ||
                                                 (st.navFailCount >= 2u && st.hasPatrolGoal && std::fabs(st.patrolGoalPos[2] - botPos[2]) > 0.45f)));
                        if (st.hasPatrolGoal) {
                            const float pdx = st.patrolGoalPos[0] - botPos[0];
                            const float pdy = st.patrolGoalPos[1] - botPos[1];
                            if ((pdx * pdx + pdy * pdy) < (2.0f * 2.0f)) {
                                needNewPatrol = true;
                            }
                        }
                        if (needNewPatrol) {
                            const bool recoveredFromNavFail = (st.navFailCount >= 1u || st.consecStuckCount >= 2u);
                            const bool elevatedFromAction =
                                (myObj.valid && std::fabs(botPos[2] - myObj.pos[2]) > 2.5f) ||
                                (hasTargetPos && std::fabs(botPos[2] - targetBasePos[2]) > 2.5f);
                            st.navFailCount = 0u;
                            st.consecStuckCount = 0u;

                            float candGoal[3]{ botPos[0], botPos[1], botPos[2] };
                            bool pickedReal3dAnchor = false;
                            if (recoveredFromNavFail || elevatedFromAction) {
                                if (hasTargetPos && !targetInEnemyBase && !IsGoalBlacklisted(st, targetBasePos, nowMs)) {
                                    candGoal[0] = targetBasePos[0];
                                    candGoal[1] = targetBasePos[1];
                                    candGoal[2] = targetBasePos[2];
                                    pickedReal3dAnchor = true;
                                } else if (myObj.valid && (!objNearOwnSpawn || myObj.usableEnt != 0u) && !IsGoalBlacklisted(st, myObj.pos, nowMs)) {
                                    candGoal[0] = myObj.pos[0];
                                    candGoal[1] = myObj.pos[1];
                                    candGoal[2] = myObj.pos[2];
                                    pickedReal3dAnchor = true;
                                } else if (enemyObj.valid && !IsPosInEnemyBaseZone(bot.team, enemyObj.pos, &enemyObj) && !IsGoalBlacklisted(st, enemyObj.pos, nowMs)) {
                                    candGoal[0] = enemyObj.pos[0];
                                    candGoal[1] = enemyObj.pos[1];
                                    candGoal[2] = enemyObj.pos[2];
                                    pickedReal3dAnchor = true;
                                } else if (myObj.valid || (g_baseZones.team[1].valid && g_baseZones.team[2].valid)) {
                                    float midPos[3]{};
                                    GetMidfieldAnchor(bot.team, myObj, botPos, midPos);
                                    if (!IsGoalBlacklisted(st, midPos, nowMs)) {
                                        candGoal[0] = midPos[0];
                                        candGoal[1] = midPos[1];
                                        candGoal[2] = midPos[2];
                                        pickedReal3dAnchor = true;
                                    }
                                }
                            }

                            if (!pickedReal3dAnchor) {
                                float chosenAngle = NextRandSigned(st.prngState) * 3.1415926f;
                                float stepDist = 14.0f + 6.0f * NextRand01(st.prngState);
                                if (!recoveredFromNavFail && hasTargetPos && !targetInEnemyBase && dist2d > 8.0f) {
                                    const float toEnemyYaw = std::atan2(dy, dx);
                                    chosenAngle = toEnemyYaw + NextRandSigned(st.prngState) * 0.610865f; // +-35 deg flank/converge
                                    stepDist = std::min(24.0f, std::max(12.0f, dist2d * 0.70f));
                                } else if (!recoveredFromNavFail && splitTeamObj && enemyObj.valid &&
                                           ((i % 2u) == 1u) &&
                                           !IsPosInEnemyBaseZone(bot.team, enemyObj.pos, &enemyObj)) {
                                    const float eox = enemyObj.pos[0] - botPos[0];
                                    const float eoy = enemyObj.pos[1] - botPos[1];
                                    const float eoDist = std::sqrt(eox * eox + eoy * eoy);
                                    if (eoDist > 6.0f) {
                                        chosenAngle = std::atan2(eoy, eox) + NextRandSigned(st.prngState) * 0.55f;
                                        stepDist = std::min(24.0f, std::max(12.0f, eoDist * 0.65f));
                                    }
                                } else {
                                    float midAnchor[3]{};
                                    GetMidfieldAnchor(bot.team, myObj, botPos, midAnchor);
                                    const float mdx = midAnchor[0] - botPos[0];
                                    const float mdy = midAnchor[1] - botPos[1];
                                    if ((mdx * mdx + mdy * mdy) > (8.0f * 8.0f)) {
                                        chosenAngle = std::atan2(mdy, mdx) + NextRandSigned(st.prngState) * 0.55f;
                                    }
                                }
                                if (isV9Plus && (inCounterPush || teamUnderPressure)) {
                                    const float straightTry[3]{
                                        botPos[0] + std::cos(chosenAngle) * stepDist,
                                        botPos[1] + std::sin(chosenAngle) * stepDist,
                                        botPos[2]
                                    };
                                    if (ComputeCorridorDeathHeat(bot.team, botPos, straightTry, 11.0f, nowMs) > 0.35f) {
                                        chosenAngle += ((i & 1u) != 0u) ? 0.62f : -0.62f;
                                    }
                                }
                                candGoal[0] = botPos[0] + std::cos(chosenAngle) * stepDist;
                                candGoal[1] = botPos[1] + std::sin(chosenAngle) * stepDist;
                                candGoal[2] = botPos[2];
                                bool pickedClearCand = false;
                                bool bestCandWasClear = false;
                                float bestFlankHeat = 1e9f;
                                const int maxPatrolAttempts = (isV9Plus && (inCounterPush || teamUnderPressure)) ? 8 : 6;
                                const float attemptStepRad = (maxPatrolAttempts == 8) ? 0.785398f : 1.0472f;
                                for (int attempt = 0; attempt < maxPatrolAttempts; ++attempt) {
                                    const float testAng = (attempt == 0)
                                        ? chosenAngle
                                        : (chosenAngle + static_cast<float>(attempt) * attemptStepRad);
                                    float tryGoal[3]{
                                        botPos[0] + std::cos(testAng) * stepDist,
                                        botPos[1] + std::sin(testAng) * stepDist,
                                        botPos[2]
                                    };
                                    if (IsPosInEnemyBaseZone(bot.team, tryGoal, &myObj) ||
                                        IsGoalBlacklisted(st, tryGoal, nowMs)) {
                                        continue;
                                    }
                                    bool clearFwd = true;
                                    if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                                        const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                        const float rEnd[3]{
                                            rStart[0] + std::cos(testAng) * 3.5f,
                                            rStart[1] + std::sin(testAng) * 3.5f,
                                            rStart[2]
                                        };
                                        uint32_t hits = 0, handle = 0, rayExc = 0;
                                        if (!SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clearFwd, &hits, &handle, &rayExc)) {
                                            clearFwd = true;
                                        }
                                    }
                                    if (!isV3Plus) {
                                        if (clearFwd || !pickedClearCand) {
                                            candGoal[0] = tryGoal[0];
                                            candGoal[1] = tryGoal[1];
                                            candGoal[2] = tryGoal[2];
                                            pickedClearCand = true;
                                            if (clearFwd) {
                                                chosenAngle = testAng;
                                                break;
                                            }
                                        }
                                    } else {
                                        const float h = isV4Plus
                                            ? ComputeCorridorDeathHeat(bot.team, botPos, tryGoal, 11.0f, nowMs)
                                            : ComputeTeamDeathHeat(bot.team, tryGoal, 12.0f, nowMs);
                                        const bool better = !pickedClearCand ||
                                            (clearFwd && !bestCandWasClear) ||
                                            (clearFwd == bestCandWasClear && h < bestFlankHeat - 0.05f);
                                        if (better) {
                                            candGoal[0] = tryGoal[0];
                                            candGoal[1] = tryGoal[1];
                                            candGoal[2] = tryGoal[2];
                                            pickedClearCand = true;
                                            bestCandWasClear = clearFwd;
                                            bestFlankHeat = h;
                                            chosenAngle = testAng;
                                        }
                                    }
                                }
                                if (!pickedClearCand ||
                                    IsPosInEnemyBaseZone(bot.team, candGoal, &myObj) ||
                                    IsGoalBlacklisted(st, candGoal, nowMs)) {
                                    GetMidfieldAnchor(bot.team, myObj, botPos, candGoal);
                                }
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
                        if (cfg.botAllowSprint && !obstacleNear &&
                            !(canPerceiveNow && dist3d <= 25.0f) &&
                            st.navWaypointCount > 0u && patrolGoalDist > 4.5f && st.combatState != CombatState::Reloading) {
                            wantGait = MoveGait::Sprint;
                            speed01 = 1.0f;
                        } else {
                            wantGait = MoveGait::Walk;
                            speed01 = 0.78f;
                        }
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
                    speed01 = std::clamp(coverDist * 0.60f, 0.35f, 0.68f);
                } else {
                    ComputeSteeredMoveDir(i, st, aiBase, isDx11, exeBase, botGao,
                                          botPos, st.coverStandPos, cfg.botUseNavMesh, nowMs, dt, moveDir, &obstacleNear);
                    const bool emergencyCoverDive =
                        (justTookDamage || curHp < 65.0f) && (dist3d > 9.5f) &&
                        (coverDist > 1.3f && coverDist <= 5.5f) && !obstacleNear;
                    const bool underThreatMovingToCover =
                        !emergencyCoverDive && canPerceiveNow && (dist3d <= 30.0f);
                    if (!underThreatMovingToCover && cfg.botAllowSprint && !obstacleNear &&
                        st.combatState != CombatState::Reloading &&
                        coverDist > (isV4Plus ? 1.6f : 2.2f)) {
                        wantGait = MoveGait::Sprint;
                        speed01 = 1.0f;
                    } else {
                        wantGait = MoveGait::Walk;
                        speed01 = (coverDist <= 1.60f) ? std::clamp(coverDist * 0.60f, 0.50f, 0.85f) : 0.85f;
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
                    if (isV11Plus && (bot.team == 1u || bot.team == 2u) && teamEnemyCount[bot.team] >= 2u) {
                        uint32_t near28 = 0u;
                        float secDistSq = 1e9f;
                        float secVec[2]{};
                        for (size_t e = 0u; e < teamEnemyCount[bot.team]; ++e) {
                            const float edx = teamEnemyPos[bot.team][e][0] - botPos[0];
                            const float edy = teamEnemyPos[bot.team][e][1] - botPos[1];
                            const float edz = std::fabs(teamEnemyPos[bot.team][e][2] - botPos[2]);
                            if (edz > 5.5f) continue;
                            const float ed2 = edx * edx + edy * edy;
                            if (ed2 <= (28.0f * 28.0f)) ++near28;
                            const float tdx = teamEnemyPos[bot.team][e][0] - targetBasePos[0];
                            const float tdy = teamEnemyPos[bot.team][e][1] - targetBasePos[1];
                            if ((tdx * tdx + tdy * tdy) <= (2.5f * 2.5f)) continue;
                            if (ed2 < secDistSq && ed2 > 0.25f) {
                                secDistSq = ed2;
                                secVec[0] = edx;
                                secVec[1] = edy;
                            }
                        }
                        if (near28 >= 2u && nowMs > st.lastCoverSearchMs + 400ull) {
                            st.lastCoverSearchMs = 0ull; // accelerate cover snap when facing multiple threats
                        }
                        if (secDistSq < (32.0f * 32.0f)) {
                            const float baseRx = -fy;
                            const float baseRy = fx;
                            const float dotSec = baseRx * secVec[0] + baseRy * secVec[1];
                            st.strafeDir = (dotSec > 0.0f) ? -1 : 1; // slice the pie away from secondary enemy
                        }
                    }
                    const float rx = -fy * static_cast<float>(st.strafeDir);
                    const float ry =  fx * static_cast<float>(st.strafeDir);
                    const float cqbHoldDist = (std::max)(classPrefMinDist * 0.65f, 7.0f);

                    auto finalizeCombatStrafe = [&](float mx, float my, float spd) {
                        const float mlen = std::sqrt(mx * mx + my * my);
                        if (mlen > 1e-4f) {
                            mx /= mlen;
                            my /= mlen;
                        } else {
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                            return;
                        }
                        if (!st.hasStuckRef) {
                            st.stuckRefPos[0] = botPos[0];
                            st.stuckRefPos[1] = botPos[1];
                            st.stuckRefPos[2] = botPos[2];
                            st.hasStuckRef = true;
                            st.stuckTimerSec = 0.0f;
                        } else {
                            st.stuckTimerSec += dt;
                            if (st.stuckTimerSec >= 0.35f) {
                                const float sdx = botPos[0] - st.stuckRefPos[0];
                                const float sdy = botPos[1] - st.stuckRefPos[1];
                                const float moved = std::sqrt(sdx * sdx + sdy * sdy);
                                st.stuckRefPos[0] = botPos[0];
                                st.stuckRefPos[1] = botPos[1];
                                st.stuckRefPos[2] = botPos[2];
                                st.stuckTimerSec = 0.0f;
                                if (moved < 0.14f) {
                                    st.strafeDir = -st.strafeDir;
                                    mx = -mx;
                                    my = -my;
                                }
                            }
                        }
                        bool clearMove = true;
                        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                            auto strafeDirClear = [&](float cx, float cy) -> bool {
                                const float sLow[3]{ botPos[0], botPos[1], botPos[2] + 0.50f };
                                const float eLow[3]{ sLow[0] + cx * 1.45f, sLow[1] + cy * 1.45f, sLow[2] };
                                const float sHigh[3]{ botPos[0], botPos[1], botPos[2] + 1.05f };
                                const float eHigh[3]{ sHigh[0] + cx * 1.45f, sHigh[1] + cy * 1.45f, sHigh[2] };
                                bool clrL = true, clrH = true;
                                uint32_t h = 0, rh = 0, ex = 0;
                                const bool okL = SehCheckLosDx11(exeBase, sLow, eLow, botGao, 0, &clrL, &h, &rh, &ex);
                                const bool okH = SehCheckLosDx11(exeBase, sHigh, eHigh, botGao, 0, &clrH, &h, &rh, &ex);
                                if (okL && !clrL) return false;
                                if (okH && !clrH) return false;
                                return true;
                            };
                            if (!strafeDirClear(mx, my)) {
                                if (strafeDirClear(-mx, -my)) {
                                    st.strafeDir = -st.strafeDir;
                                    mx = -mx;
                                    my = -my;
                                } else if (strafeDirClear(-fx, -fy)) {
                                    mx = -fx;
                                    my = -fy;
                                } else {
                                    clearMove = false;
                                }
                            }
                        }
                        if (!clearMove) {
                            st.strafeBlockedSec += dt;
                            if (st.strafeBlockedSec >= 1.35f && st.combatState != CombatState::BurstFire) {
                                st.strafeBlockedSec = 0.0f;
                                st.tacState = TacticalState::Patrol;
                                st.hasPatrolGoal = false;
                                st.hasNavGoal = false;
                                st.lastCoverSearchMs = nowMs + 2000ull;
                            }
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                            return;
                        }
                        st.strafeBlockedSec = 0.0f;
                        moveDir[0] = mx;
                        moveDir[1] = my;
                        wantGait = MoveGait::Walk;
                        speed01 = spd;
                    };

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
                    } else if (isV1Plus && canPerceiveNow && targetIsDbno && dist3d < 6.0f) {
                        // Hold steady to finish a DBNO target unless literally colliding (< 1.25m)
                        if (dist3d >= 1.25f) {
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                        } else {
                            moveDir[0] = -fx;
                            moveDir[1] = -fy;
                            wantGait = MoveGait::Walk;
                            speed01 = 0.45f;
                        }
                    } else if (isV1Plus && canPerceiveNow && dist3d < 6.0f) {
                        // V1 CQB anti-circling: clean backpedal instead of circling around target
                        float bx = -fx;
                        float by = -fy;
                        if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                            auto dirClear = [&](float cx, float cy) -> bool {
                                const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.90f };
                                const float rEnd[3]{ rStart[0] + cx * 1.6f, rStart[1] + cy * 1.6f, rStart[2] };
                                bool clearRay = true;
                                uint32_t hits = 0, handle = 0, rayExc = 0;
                                return !(SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clearRay, &hits, &handle, &rayExc) && !clearRay);
                            };
                            if (dirClear(bx, by)) {
                                moveDir[0] = bx;
                                moveDir[1] = by;
                                wantGait = MoveGait::Walk;
                                speed01 = 0.78f;
                            } else {
                                wantGait = MoveGait::Idle;
                                speed01 = 0.0f;
                            }
                        } else {
                            moveDir[0] = bx;
                            moveDir[1] = by;
                            wantGait = MoveGait::Walk;
                            speed01 = 0.78f;
                        }
                    } else if (isV1Plus && canPerceiveNow &&
                               (st.combatState == CombatState::BurstFire || st.combatState == CombatState::Acquiring)) {
                        // V1 open-ground discipline: stop & crouch while healthy, evade laterally & grab cover when hit
                        if (!justTookDamage && !recentlyDamaged && curHp >= 72.0f) {
                            wantGait = MoveGait::Idle;
                            speed01 = 0.0f;
                        } else {
                            finalizeCombatStrafe(rx, ry, 0.80f);
                            if (nowMs > st.lastCoverSearchMs + 150ull) {
                                st.lastCoverSearchMs = 0ull;
                            }
                        }
                    } else if (!isV1Plus && canPerceiveNow && dist3d < 2.8f) {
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
                    } else if (canPerceiveNow && dist3d < cqbHoldDist) {
                        // Near-mid spacing: hold distance or slightly widen instead of spiraling inward
                        const float rx2 = -fy * static_cast<float>(st.strafeDir);
                        const float ry2 =  fx * static_cast<float>(st.strafeDir);
                        if (dist3d < 4.5f) {
                            finalizeCombatStrafe(-fx * 0.25f + rx2 * 0.96f, -fy * 0.25f + ry2 * 0.96f, 0.72f);
                        } else {
                            finalizeCombatStrafe(rx2, ry2, 0.68f);
                        }
                    } else {
                        const bool shouldSprintCloseIn =
                            cfg.botAllowSprint &&
                            !canPerceiveNow &&
                            st.combatState != CombatState::BurstFire &&
                            st.combatState != CombatState::Reloading;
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
                            finalizeCombatStrafe(fx * 0.55f + rx * 0.83f, fy * 0.55f + ry * 0.83f, 0.78f);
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

        // Bot-Bot entanglement watchdog: detect prolonged capsule-level proximity without net displacement
        if (cfg.botAllowMove && sinceArmedMs >= 900ull &&
            !crossingInFlight && !wantInteractNow && !useObjExitInFlight && !waitingForBusyLadder &&
            !grenadeInFlight && !justStartedGrenade && !st.inNativeCover &&
            st.tacState != TacticalState::InCoverHidden &&
            st.tacState != TacticalState::CoverAdsFire &&
            st.tacState != TacticalState::CoverBlindFire) {
            size_t closeAllyIdx = kMaxBotSlots;
            float closeAllyDist = 10.0f;
            float closeAllyPos[3]{};
            for (size_t k = 0; k < clampedCount; ++k) {
                if (k == i || bots[k].team != bot.team || !bots[k].entity) continue;
                if (!ValidatePlayerEntity(bots[k].entity, aiBase) || !IsEntityAlive(bots[k].entity)) continue;
                float aPos[3]{};
                if (!SehReadEntityPos(bots[k].entity, aiBase, aPos)) continue;
                if (std::fabs(aPos[2] - botPos[2]) >= 1.5f) continue;
                const float adx = aPos[0] - botPos[0];
                const float ady = aPos[1] - botPos[1];
                const float ad = std::sqrt(adx * adx + ady * ady);
                if (ad < 1.35f && ad < closeAllyDist) {
                    closeAllyDist = ad;
                    closeAllyIdx = k;
                    closeAllyPos[0] = aPos[0];
                    closeAllyPos[1] = aPos[1];
                    closeAllyPos[2] = aPos[2];
                }
            }
            if (closeAllyIdx < kMaxBotSlots) {
                if (!st.hasTangleAnchor) {
                    st.tangleAnchorPos[0] = botPos[0];
                    st.tangleAnchorPos[1] = botPos[1];
                    st.hasTangleAnchor = true;
                    st.tangleSec = 0.0f;
                } else {
                    const float tdx = botPos[0] - st.tangleAnchorPos[0];
                    const float tdy = botPos[1] - st.tangleAnchorPos[1];
                    if ((tdx * tdx + tdy * tdy) >= (1.35f * 1.35f)) {
                        st.tangleAnchorPos[0] = botPos[0];
                        st.tangleAnchorPos[1] = botPos[1];
                        st.tangleSec = 0.0f;
                    } else {
                        st.tangleSec += dt;
                    }
                }
                if (st.tangleSec >= 1.80f) {
                    float awayX = botPos[0] - closeAllyPos[0];
                    float awayY = botPos[1] - closeAllyPos[1];
                    const float awayLen = std::sqrt(awayX * awayX + awayY * awayY);
                    if (awayLen > 0.05f) {
                        awayX /= awayLen;
                        awayY /= awayLen;
                    } else {
                        const float fallbackAng = (i < closeAllyIdx) ? 0.5f : 3.64f;
                        awayX = std::cos(fallbackAng);
                        awayY = std::sin(fallbackAng);
                    }
                    const float biasAng = (i < closeAllyIdx) ? 0.65f : -0.65f;
                    const float cb = std::cos(biasAng), sb = std::sin(biasAng);
                    float escX = awayX * cb - awayY * sb;
                    float escY = awayX * sb + awayY * cb;
                    if (isDx11 && exeBase != 0 && !g_losDisabledByErr) {
                        float bestSc = -1e9f;
                        for (int k = 0; k < 8; ++k) {
                            const float ang = static_cast<float>(k) * 0.78539816f;
                            const float cx = std::cos(ang), cy = std::sin(ang);
                            const float rStart[3]{ botPos[0], botPos[1], botPos[2] + 0.68f };
                            const float rEnd[3]{ rStart[0] + cx * 1.80f, rStart[1] + cy * 1.80f, rStart[2] };
                            bool clr = true;
                            uint32_t hh = 0, rh = 0, ex = 0;
                            if (SehCheckLosDx11(exeBase, rStart, rEnd, botGao, 0, &clr, &hh, &rh, &ex) && !clr) {
                                continue;
                            }
                            const float awayDot = cx * awayX + cy * awayY;
                            const float prefBias = ((i < closeAllyIdx && k < 4) || (i > closeAllyIdx && k >= 4)) ? 0.25f : 0.0f;
                            const float sc = awayDot + prefBias;
                            if (sc > bestSc) {
                                bestSc = sc;
                                escX = cx;
                                escY = cy;
                            }
                        }
                    }
                    st.detourWorldDir[0] = escX;
                    st.detourWorldDir[1] = escY;
                    st.detourTimerSec = (i < closeAllyIdx) ? 1.40f : 1.90f;
                    st.tacState = TacticalState::Patrol;
                    st.hasPatrolGoal = false;
                    st.hasCover = false;
                    st.coverId = 0xFFFFFFFFu;
                    st.hasNavGoal = false;
                    if (st.navFailCount == 0u) st.navFailCount = 1u;
                    st.lastCoverSearchMs = nowMs + 3500ull;
                    st.tangleSec = 0.0f;
                    st.hasTangleAnchor = false;
                    st.tacTimerSec = 0.0f;
                    moveDir[0] = escX;
                    moveDir[1] = escY;
                    wantGait = MoveGait::Walk;
                    speed01 = 0.85f;
                    Core::Logger::Log(
                        "BOT_AI",
                        "Bot[%zu] TANGLE_BREAK ally=Bot[%zu] d=%.2fm -> esc=(%.2f,%.2f)",
                        i + 1, closeAllyIdx + 1, closeAllyDist, escX, escY);
                    Core::Logger::Flush();
                }
            } else {
                st.tangleSec = 0.0f;
                st.hasTangleAnchor = false;
            }
        } else {
            st.tangleSec = 0.0f;
            st.hasTangleAnchor = false;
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
                const bool closeOnly = (st.detourTimerSec > 0.0f || st.consecStuckCount > 0u);
                const int selfPri =
                    (st.isInteractingObj ? 60 : (st.tacState != TacticalState::Patrol ? 30 : 10)) +
                    (16 - static_cast<int>(i));
                ApplyFriendlyAvoidanceAndYield(i, bot.team, selfPri, aiBase, isDx11, exeBase, botGao, bots, clampedCount, g_states,
                                               localPlayerEnt, localTeam, botPos, nowMs,
                                               st.yieldUntilMs, st.yieldStartMs, st.yieldIgnoreUntilMs,
                                               moveDir, speed01, closeOnly);
            }
        }
        if (speed01 <= 0.01f && !wantCoverSwap) {
            wantGait = MoveGait::Idle;
        }
        const bool wantFreeRush = !wantCoverSwap && (wantGait == MoveGait::Sprint) && (speed01 > 0.50f);
        if (wantFreeRush || wantCoverSwap) {
            // Cannot fire or ADS while sprinting — drop out of rush first when closing into firing range
            allowFireThisTick = false;
        }
        if (speed01 > 0.25f && cfg.botAllowMove && !crossingInFlight && !wantInteractNow && !useObjExitInFlight &&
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
            SehSetAimPos(ent, aiBase, grenadeAimDir[0], grenadeAimDir[1], grenadeAimDir[2], 0.0f);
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
            } else if (!canPerceiveNow && st.hasInvestigatePos &&
                       nowMs >= st.investigateReadyMs && nowMs < st.investigateUntilMs) {
                const float idx = st.investigatePos[0] - botEyePos[0];
                const float idy = st.investigatePos[1] - botEyePos[1];
                const float idz = (st.investigatePos[2] + 1.15f) - botEyePos[2];
                const float ilen = std::sqrt(idx * idx + idy * idy + idz * idz);
                if (ilen > 0.2f) {
                    aimTargetDir[0] = idx / ilen;
                    aimTargetDir[1] = idy / ilen;
                    aimTargetDir[2] = idz / ilen;
                } else if (hasFacing) {
                    aimTargetDir[0] = botFacing[0];
                    aimTargetDir[1] = botFacing[1];
                    aimTargetDir[2] = botFacing[2];
                }
            } else if (isV11Plus && !canPerceiveNow && !canSuppressCoverNow && !hasRecentTarget &&
                       v11Cmd.hasLookDir && !v11Cmd.wantSprint && !wantFreeRush && !wantCoverSwap) {
                aimTargetDir[0] = v11Cmd.lookDir[0];
                aimTargetDir[1] = v11Cmd.lookDir[1];
                aimTargetDir[2] = v11Cmd.lookDir[2];
            } else if ((wantFreeRush || wantCoverSwap || (!allowFireThisTick && st.tacState == TacticalState::Patrol)) && speed01 > 0.01f) {
                aimTargetDir[0] = moveDir[0];
                aimTargetDir[1] = moveDir[1];
                aimTargetDir[2] = 0.0f;
            } else if (hasTargetPos && (canPerceiveNow || canSuppressCoverNow || hasRecentTarget)) {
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
                const bool turningOnRear = (!canPerceiveNow && st.hasInvestigatePos && nowMs >= st.investigateReadyMs) || st.acquiredFromRear;
                const float effectiveTurnDeg = (isV11Plus && v11Threat.cqbFlankEmergency)
                    ? 185.0f
                    : (turningOnRear
                        ? 160.0f
                        : (std::min)(cfg.botAimTurnRateDegSec, 210.0f));
                const float maxStepRad = (effectiveTurnDeg * 0.0174532925f) * dt;
                float nextDir[3]{};
                SlewDirection(st.smoothAimDir, aimTargetDir, maxStepRad, nextDir);
                st.smoothAimDir[0] = nextDir[0];
                st.smoothAimDir[1] = nextDir[1];
                st.smoothAimDir[2] = nextDir[2];
            }

            SehSetAimPos(ent, aiBase, st.smoothAimDir[0], st.smoothAimDir[1], st.smoothAimDir[2], 0.0f);
        }

        // --- Posture Sync (Free-Stance Only when NOT in Native Action 0x87 Cover, Action 0x46 Terminal Hack, or Action 0x10/0x11 Crossing) ---
        if (!crossingInFlight && !st.inNativeCover && !st.isInteractingObj) {
            const bool v1OpenCrouchHold =
                isV1Plus && (st.tacState == TacticalState::EngageOpen) && canPerceiveNow &&
                !wantFreeRush && !wantCoverSwap && (speed01 <= 0.01f);
            const bool wantCrouch = wantInteractNow || v1OpenCrouchHold;
            const bool wantAds =
                !wantInteractNow && !wantFreeRush && !wantCoverSwap &&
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
                    AutoTest::OnSehException("SehSyncBotPosture", postExc, 0u);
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

        if (crossingInFlight || st.inNativeCover || st.isInteractingObj || useObjExitInFlight) {
            st.orbitRingHead = 0u;
            st.orbitRingCount = 0u;
            st.orbitLastSampleMs = 0ull;
        }

        if (AutoTest::IsEnabled()) {
            const bool inTraversal = crossingInFlight || (nowMs < st.crossingCooldownUntilMs);
            const uint8_t reportedGait = (inTraversal || useObjExitInFlight) ? 0u : static_cast<uint8_t>(st.activeGait);
            AutoTest::ObserveBotMotion(
                i,
                static_cast<uint8_t>(bot.team),
                bot.classId,
                reportedGait,
                static_cast<uint8_t>(st.tacState),
                st.inNativeCover,
                st.isInteractingObj || useObjExitInFlight || inTraversal,
                true,
                true,
                botPos,
                st.smoothAimDir,
                st.navGoalPos,
                st.hasNavGoal,
                nowMs);
            AutoTest::ObserveCombatPostureTick(
                i,
                static_cast<uint8_t>(bot.team),
                botPolicy,
                true,
                st.inNativeCover,
                static_cast<uint8_t>(st.tacState),
                inCombatAwareness,
                dt,
                nowMs);
            AutoTest::ObserveSpatialSnapshot(
                i,
                static_cast<uint8_t>(bot.team),
                botPolicy,
                bot.classId,
                st.isGrenadeFirstVariant,
                st.throwableAmmoLeft,
                st.inNativeCover,
                st.coverId,
                st.coverIsHigh,
                static_cast<uint8_t>(st.tacState),
                curHp,
                botPos,
                nowMs);

            // 8-Dimension Behavioral Self-Audit (Dims 1-4)
            uint32_t multiEnemyCnt = 0u;
            uint32_t visibleLosCnt = 0u;
            bool hasBetterTgtInFront = false;
            for (size_t m = 0u; m < 6u; ++m) {
                const uintptr_t cEnt = st.v1CandEnt[m];
                if (!cEnt || !st.v1CandLos[m]) continue;
                ++visibleLosCnt;
                if (cEnt == targetEnt || !ValidatePlayerEntity(cEnt, aiBase) || !IsEntityAlive(cEnt)) continue;
                float cPos[3]{};
                if (!SehReadEntityPos(cEnt, aiBase, cPos)) continue;
                const float cdx = cPos[0] - botPos[0];
                const float cdy = cPos[1] - botPos[1];
                const float cdz = cPos[2] - botPos[2];
                const float cDist = std::sqrt(cdx * cdx + cdy * cdy + cdz * cdz);
                float cDot = 1.0f;
                if (hasFacing && cDist > 0.25f) {
                    const float c2d = std::sqrt(cdx * cdx + cdy * cdy);
                    const float f2l = std::sqrt(botFacing[0] * botFacing[0] + botFacing[1] * botFacing[1]);
                    if (c2d > 0.1f && f2l > 1e-4f) {
                        cDot = (botFacing[0] / f2l) * (cdx / c2d) + (botFacing[1] / f2l) * (cdy / c2d);
                    }
                }
                if (cDot < primaryHalfCos) continue;
                uint16_t cCov = 0u;
                float cHp = 100.0f;
                Core::SafeRead(cEnt + Game::PlayerOff::kCoverFlagsCurr, cCov);
                Core::SafeRead(cEnt + Game::PlayerOff::kHealth2, cHp);
                const bool cInCov = (cCov & 1u) != 0u;
                if ((!st.cachedLosClear && cDist <= 28.0f) ||
                    ((dist3d > 18.0f || targetInCoverNow) && !cInCov &&
                     (cDist <= 14.0f || cDist + 8.0f < dist3d || (cHp > 0.0f && cHp < 45.0f && cDist <= 18.0f)))) {
                    hasBetterTgtInFront = true;
                }
            }
            if (bot.team == 1u || bot.team == 2u) {
                for (size_t e = 0u; e < teamEnemyCount[bot.team]; ++e) {
                    const float edx = teamEnemyPos[bot.team][e][0] - botPos[0];
                    const float edy = teamEnemyPos[bot.team][e][1] - botPos[1];
                    const float edz = std::fabs(teamEnemyPos[bot.team][e][2] - botPos[2]);
                    if (edz <= 5.0f && (edx * edx + edy * edy) <= (22.0f * 22.0f)) {
                        ++multiEnemyCnt;
                    }
                }
            }
            if (visibleLosCnt > multiEnemyCnt) multiEnemyCnt = visibleLosCnt;
            const bool multiExposedOpen = (!st.inNativeCover && visibleLosCnt >= 2u);
            const float* gPtr = st.hasPatrolGoal ? st.patrolGoalPos : st.navGoalPos;
            const bool hasAnyGoal = st.hasPatrolGoal || st.hasNavGoal;
            float distGoal2d = 0.0f;
            if (hasAnyGoal) {
                const float gdx = gPtr[0] - botPos[0];
                const float gdy = gPtr[1] - botPos[1];
                distGoal2d = std::sqrt(gdx * gdx + gdy * gdy);
            }
            AutoTest::ObserveBehaviorAuditTick(
                i,
                static_cast<uint8_t>(bot.team),
                botPolicy,
                true,
                true,
                inCombatAwareness,
                st.inNativeCover,
                flankedInCover,
                st.isInteractingObj || useObjExitInFlight,
                (st.combatState == CombatState::Reloading),
                inCounterPush,
                myObj.valid,
                distToObj2d,
                distGoal2d,
                hasAnyGoal,
                (wantGait == MoveGait::Sprint || wantCoverSwap),
                multiEnemyCnt,
                multiExposedOpen,
                hasBetterTgtInFront,
                dt,
                nowMs);
        }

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
            ? ((dist3d < 2.2f) ? (std::min)(0.08f, dist3d * 0.10f)
                               : (std::min)(0.50f, (std::max)(0.12f, dist3d * 0.20f)))
            : 0.50f;
        const float muzzlePos[3]{
            fireOrigin[0] + st.smoothAimDir[0] * muzzleFwd,
            fireOrigin[1] + st.smoothAimDir[1] * muzzleFwd,
            fireOrigin[2] + st.smoothAimDir[2] * muzzleFwd
        };

        // --- M2.2 & M3.1: Combat Acquiring / Burst Fire / Native Reload ---
        st.stateTimerSec -= dt;

        if (HumanRecorder::IsActive()) {
            auto& rb = recBots[i];
            rb.valid = true;
            rb.slot = static_cast<uint32_t>(i);
            rb.team = bot.team;
            rb.classId = bot.classId;
            rb.policy = botPolicy;
            rb.alive = true;
            rb.hp = curHp;
            rb.pos[0] = botPos[0]; rb.pos[1] = botPos[1]; rb.pos[2] = botPos[2];
            if (hasFacing) {
                rb.facing[0] = botFacing[0]; rb.facing[1] = botFacing[1]; rb.facing[2] = botFacing[2];
            }
            rb.inCover = st.inNativeCover;
            rb.tacState = static_cast<uint8_t>(st.tacState);
            rb.combatState = static_cast<uint8_t>(st.combatState);
            rb.v11Task = static_cast<uint8_t>(v11Cmd.activeTask);
            rb.v11Role = static_cast<uint8_t>(v11Cmd.role);
            rb.targetIsHuman = (targetEnt != 0u && targetEnt == localPlayerEnt);
            Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, rb.magAmmo);
            Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, rb.resAmmo);
            Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, rb.activeSlot);
            rb.shotsFired = st.shotsFired;
            if (recHuman.valid && recHuman.alive) {
                const float hdx = recHuman.pos[0] - botPos[0];
                const float hdy = recHuman.pos[1] - botPos[1];
                const float hdz = recHuman.pos[2] - botPos[2];
                rb.distToHuman = std::sqrt(hdx * hdx + hdy * hdy + hdz * hdz);
                rb.dzToHuman = hdz;
                const float h2d = std::sqrt(hdx * hdx + hdy * hdy);
                if (hasFacing && h2d > 0.05f) {
                    const float f2 = std::sqrt(botFacing[0] * botFacing[0] + botFacing[1] * botFacing[1]);
                    if (f2 > 1e-4f) {
                        const float dot = std::clamp((botFacing[0] / f2) * (hdx / h2d) + (botFacing[1] / f2) * (hdy / h2d), -1.0f, 1.0f);
                        rb.angleBotToHumanDeg = std::acos(dot) * 57.2957795f;
                    }
                }
                if (targetEnt == localPlayerEnt) {
                    rb.botLosToHuman = st.cachedLosClear;
                    rb.canPerceiveHuman = canPerceiveNow;
                    rb.heardClose = heardClose;
                } else {
                    for (size_t m = 0u; m < 6u; ++m) {
                        if (st.v1CandEnt[m] == localPlayerEnt) {
                            rb.botLosToHuman = st.v1CandLos[m];
                            break;
                        }
                    }
                    const float effClose = isV11Plus ? std::clamp(cfg.botCloseSenseMeters, 3.5f, 10.0f) : (std::min)(cfg.botCloseSenseMeters, 2.0f);
                    rb.heardClose = (rb.distToHuman <= effClose);
                    rb.canPerceiveHuman = rb.botLosToHuman && (rb.distToHuman <= effectiveEngageRange) &&
                                          ((rb.angleBotToHumanDeg <= std::clamp(cfg.botVisionFovDeg, 70.0f, 125.0f) * 0.5f) || rb.heardClose);
                }
            }
            if (dmgDeltaThisTick > 0.5f) {
                HumanRecorder::OnBotDamaged(static_cast<uint32_t>(i), dmgDeltaThisTick, curHp, rb, recHuman, nowMs);
            }
        }

        auto emitCombatAnomaly = [&](bool firedNow, uint8_t nfReason, uint16_t curMag, uint16_t curRes, uint32_t curSlotVal, bool dryEnd) {
            if (AutoTest::IsEnabled()) {
                AutoTest::ObserveCombatAnomalyTick(
                    i, static_cast<uint8_t>(bot.team), botPolicy,
                    true, sinceArmedMs >= 1800ull, canPerceiveNow, firedNow, nfReason,
                    curMag, curRes, curSlotVal, dryEnd, dt, nowMs);
            }
        };

        if (!allowFireThisTick || !cfg.botAllowFire || sinceArmedMs < 1800ull || dist3d > effectiveEngageRange) {
            uint16_t curMagSnap = 0u, curResSnap = 0u;
            uint32_t curSlotSnap = 0u;
            Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, curMagSnap);
            Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, curResSnap);
            Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, curSlotSnap);
            uint8_t blkReason = 0u;
            if (st.combatState == CombatState::Reloading) blkReason = 1u;
            else if (crossingInFlight || wantInteractNow || grenadeInFlight || justStartedGrenade || swapInFlight || useObjExitInFlight || waitingForBusyLadder) blkReason = 6u;
            else if (st.tacState == TacticalState::InCoverHidden) blkReason = 5u;
            else if (st.tacState == TacticalState::MoveToCover || st.tacState == TacticalState::Patrol) blkReason = 3u;
            emitCombatAnomaly(false, blkReason, curMagSnap, curResSnap, curSlotSnap, false);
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
                        uint32_t relSlot = 0u;
                        if (Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, relSlot)) {
                            st.dryWeaponSlotMask &= static_cast<uint8_t>(~(1u << (relSlot & 1u)));
                        }
                        Core::Logger::Log("BOT_AI", "Bot[%zu] reload complete #%u (cover/patrol fallback mag=%u res=%u).",
                                          i + 1, st.reloadsDone,
                                          static_cast<uint32_t>(postMag), static_cast<uint32_t>(postRes));
                        Core::Logger::Flush();
                    }
                } else {
                    ++st.reloadsDone;
                    uint32_t relSlot = 0u;
                    if (Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, relSlot)) {
                        st.dryWeaponSlotMask &= static_cast<uint8_t>(~(1u << (relSlot & 1u)));
                    }
                    Core::Logger::Log("BOT_AI", "Bot[%zu] reload complete #%u (cover/patrol anim mag=%u res=%u).",
                                      i + 1, st.reloadsDone,
                                      static_cast<uint32_t>(postMag), static_cast<uint32_t>(postRes));
                    Core::Logger::Flush();
                }
                st.combatState = CombatState::BurstPause;
                st.stateTimerSec = 0.25f;
                st.firstBurstAfterAcquire = true;
            } else if ((!inCombatAwareness || st.tacState == TacticalState::InCoverHidden) &&
                       st.combatState != CombatState::Reloading &&
                       !wantInteractNow && !crossingInFlight && !grenadeInFlight && !swapInFlight &&
                       sinceArmedMs >= 2500ull) {
                if (!inCombatAwareness) {
                    st.combatState = CombatState::Idle;
                    st.firstBurstAfterAcquire = true;
                }
                uint32_t curSlot = 0u;
                Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, curSlot);
                const uint8_t curBit = static_cast<uint8_t>(1u << (curSlot & 1u));
                const uint8_t otherBit = static_cast<uint8_t>(1u << ((curSlot ^ 1u) & 1u));
                uint16_t curMag = 0u, curRes = 0u;
                uint32_t maxMag = 0u;
                Core::SafeRead(wpn + Game::WeaponOff::kMagAmmo, curMag);
                Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, curRes);
                Core::SafeRead(wpn + Game::WeaponOff::kMaxMagCapacity, maxMag);

                if (curSlot == 1u && (st.dryWeaponSlotMask & 1u) == 0u &&
                    cfg.botAllowWeaponSwap && !st.inNativeCover && nowMs >= st.weaponSwapCooldownUntilMs) {
                    uint32_t swExc = 0u;
                    st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                    if (SehStartWeaponSwap(aiBase, ent, &swExc)) {
                        AutoTest::OnWeaponLoopEvent(2u);
                        if (st.channelDiagLogsLeft > 0u) {
                            --st.channelDiagLogsLeft;
                            Core::Logger::Log("BOT_AI", "Bot[%zu] WPN_SWAP secondary->primary exc=0x%08X",
                                              i + 1, swExc);
                            Core::Logger::Flush();
                        }
                    }
                } else if (curRes > 0u && (curMag == 0u || (maxMag >= 6u && static_cast<uint32_t>(curMag) * 3u <= maxMag))) {
                    st.nativeReloadTriggered = SehStartReload(ent, aiBase);
                    st.combatState = CombatState::Reloading;
                    st.stateTimerSec = cfg.botReloadSec;
                    AutoTest::OnWeaponLoopEvent(0u);
                    if (st.channelDiagLogsLeft > 0u) {
                        --st.channelDiagLogsLeft;
                        Core::Logger::Log("BOT_AI", "Bot[%zu] PROACTIVE_RELOAD slot=%u mag=%u/%u res=%u",
                                          i + 1, curSlot, static_cast<uint32_t>(curMag), maxMag, static_cast<uint32_t>(curRes));
                        Core::Logger::Flush();
                    }
                } else if (curMag == 0u && curRes == 0u) {
                    st.dryWeaponSlotMask |= curBit;
                    if ((st.dryWeaponSlotMask & otherBit) == 0u && cfg.botAllowWeaponSwap &&
                        !st.inNativeCover && nowMs >= st.weaponSwapCooldownUntilMs) {
                        uint32_t swExc = 0u;
                        st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                        if (SehStartWeaponSwap(aiBase, ent, &swExc)) {
                            AutoTest::OnWeaponLoopEvent(curSlot == 0u ? 1u : 2u);
                        }
                    }
                }
            } else if (!inCombatAwareness && st.combatState != CombatState::Reloading) {
                st.combatState = CombatState::Idle;
                st.firstBurstAfterAcquire = true;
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
            const uint8_t curBit = static_cast<uint8_t>(1u << (curSlot & 1u));
            const uint8_t otherBit = static_cast<uint8_t>(1u << ((curSlot ^ 1u) & 1u));
            bool swappedWeapon = false;

            if (resAmmo == 0u) {
                st.dryWeaponSlotMask |= curBit;
                if ((st.dryWeaponSlotMask & otherBit) == 0u && cfg.botAllowWeaponSwap &&
                    !swapInFlight && nowMs >= st.weaponSwapCooldownUntilMs) {
                    if (st.inNativeCover) {
                        leaveNativeCoverIfActive("ammo_swap");
                        st.hasCover = false;
                        st.coverId = 0xFFFFFFFFu;
                        st.tacState = TacticalState::EngageOpen;
                    }
                    uint32_t swExc = 0u;
                    st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                    if (SehStartWeaponSwap(aiBase, ent, &swExc)) {
                        swappedWeapon = true;
                        st.combatState = CombatState::BurstPause;
                        st.stateTimerSec = 1.05f;
                        st.firstBurstAfterAcquire = true;
                        AutoTest::OnWeaponLoopEvent(curSlot == 0u ? 1u : 2u);
                        Core::Logger::Log("BOT_AI",
                                          "Bot[%zu] WPN_SWAP slot %u->%u (dry mag=0 res=0 exc=0x%08X)",
                                          i + 1, curSlot, curSlot ^ 1u, swExc);
                        Core::Logger::Flush();
                    }
                }
            } else if (curSlot == 1u && (st.dryWeaponSlotMask & 1u) == 0u &&
                       cfg.botAllowWeaponSwap && !st.inNativeCover && !swapInFlight &&
                       nowMs >= st.weaponSwapCooldownUntilMs && dist3d >= 12.0f) {
                uint32_t swExc = 0u;
                st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                if (SehStartWeaponSwap(aiBase, ent, &swExc)) {
                    swappedWeapon = true;
                    st.combatState = CombatState::BurstPause;
                    st.stateTimerSec = 1.05f;
                    st.firstBurstAfterAcquire = true;
                    AutoTest::OnWeaponLoopEvent(2u);
                }
            } else if (cfg.botAllowWeaponSwap && curSlot == 0u && (st.dryWeaponSlotMask & 2u) == 0u &&
                       canPerceiveNow && dist3d < 12.0f &&
                       !st.inNativeCover && !swapInFlight && nowMs >= st.weaponSwapCooldownUntilMs) {
                uint32_t swExc = 0u;
                st.weaponSwapCooldownUntilMs = nowMs + 4000ull;
                if (SehStartWeaponSwap(aiBase, ent, &swExc)) {
                    swappedWeapon = true;
                    st.combatState = CombatState::BurstPause;
                    st.stateTimerSec = 1.05f;
                    st.firstBurstAfterAcquire = true;
                    AutoTest::OnWeaponLoopEvent(1u);
                    if (st.channelDiagLogsLeft > 0u) {
                        --st.channelDiagLogsLeft;
                        Core::Logger::Log("BOT_AI",
                                          "Bot[%zu] WPN_SWAP primary->secondary (empty CQB dist=%.1fm exc=0x%08X)",
                                          i + 1, dist3d, swExc);
                        Core::Logger::Flush();
                    }
                }
            }
            if (!swappedWeapon) {
                if (resAmmo == 0u) {
                    st.combatState = CombatState::Idle;
                    if (!st.loggedOutOfAmmo) {
                        st.loggedOutOfAmmo = true;
                        Core::Logger::Log("BOT_AI", "Bot[%zu] out of ammo (mag=0 res=0).", i + 1);
                        Core::Logger::Flush();
                    }
                    emitCombatAnomaly(false, 2u, 0u, 0u, curSlot, true);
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
        bool firedThisTickAudit = false;
        uint8_t noFireReasonAudit = 0u;
        if (st.combatState == CombatState::Reloading) {
            noFireReasonAudit = 1u;
        } else if (magAmmo == 0u) {
            noFireReasonAudit = 2u;
        } else if (st.tacState == TacticalState::MoveToCover || st.tacState == TacticalState::Patrol) {
            noFireReasonAudit = 3u;
        } else if (st.tacState == TacticalState::InCoverHidden) {
            noFireReasonAudit = 5u;
        }

        const float aimAlignDot =
            st.smoothAimDir[0] * baseAimDir[0] +
            st.smoothAimDir[1] * baseAimDir[1] +
            st.smoothAimDir[2] * baseAimDir[2];
        const bool steepVerticalTarget = hasTargetPos &&
            ((std::fabs(targetBasePos[2] - botPos[2]) >= 1.5f) || (targetIsDbno && dist2d <= 2.5f));
        const float frontalAimReadyMin = (aimAlignDot >= 0.965f && !st.acquiredFromRear) ? 0.62f : ((dist3d <= 6.0f) ? 0.88f : 0.90f);
        const float minFacingDot = steepVerticalTarget ? 0.50f : frontalAimReadyMin;
        const float minAlignDot  = 0.965f;
        const bool coverNotReady = inCoverFirePose && (nowMs < st.coverPeekFireReadyMs);
        const float minCoverFireDot = isV1Plus ? 0.02f : 0.42f;
        const float minCoverFacingDot = isV1Plus ? 0.35f : 0.72f;
        const bool coverFacingBypass = (aimAlignDot >= 0.94f) && (toEnemyDot >= minCoverFireDot);
        const bool facingBlocked = inCoverFirePose
            ? (coverNotReady || (toEnemyDot < minCoverFireDot) || (!coverFacingBypass && hasFacing && facingDot < minCoverFacingDot))
            : (hasFacing && facingDot < minFacingDot);

        switch (st.combatState) {
            case CombatState::Idle:
                if (canEngageOrSuppressNow) {
                    const float reactSec = (st.acquiredFromRear || facingBlocked)
                        ? (0.28f + 0.05f * static_cast<float>(i % 3u))
                        : ((dist3d <= 12.0f) ? (std::min)(cfg.botReactionSec, 0.18f) : cfg.botReactionSec);
                    st.combatState = CombatState::Acquiring;
                    st.stateTimerSec = reactSec;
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
                if (facingBlocked || aimAlignDot < 0.955f) {
                    const float postTurnLockSec = st.acquiredFromRear ? 0.26f : 0.08f;
                    if (st.stateTimerSec < postTurnLockSec) {
                        st.stateTimerSec = postTurnLockSec;
                    }
                    noFireReasonAudit = coverNotReady ? 5u : 4u;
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
                    uint32_t relSlot = 0u;
                    if (Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, relSlot)) {
                        st.dryWeaponSlotMask &= static_cast<uint8_t>(~(1u << (relSlot & 1u)));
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

                if (facingBlocked || aimAlignDot < minAlignDot) {
                    if (st.triggerHeld) {
                        ReleaseTriggerForState(st, aiBase, ent);
                    }
                    noFireReasonAudit = coverNotReady ? 5u : 4u;
                    break;
                }

                float distConeMult = 1.0f;
                if (dist3d > 25.0f && dist3d <= 50.0f) {
                    distConeMult = 1.00f + (dist3d - 25.0f) * (0.12f / 25.0f);
                } else if (dist3d > 50.0f) {
                    distConeMult = 1.12f;
                }

                // Target lateral angular velocity penalty (evasive sprinting/strafing widens the cone sharply)
                const float vRad =
                    st.targetVelSmoothed[0] * baseAimDir[0] +
                    st.targetVelSmoothed[1] * baseAimDir[1] +
                    st.targetVelSmoothed[2] * baseAimDir[2];
                const float vLatX = st.targetVelSmoothed[0] - baseAimDir[0] * vRad;
                const float vLatY = st.targetVelSmoothed[1] - baseAimDir[1] * vRad;
                const float vLatZ = st.targetVelSmoothed[2] - baseAimDir[2] * vRad;
                const float vLat = std::sqrt(vLatX * vLatX + vLatY * vLatY + vLatZ * vLatZ);
                const float angVelDegSec = (vLat / (std::max)(dist3d, 2.5f)) * 57.2957795f;
                const float angVelMult = 1.0f + std::clamp((angVelDegSec - 4.0f) * 0.055f, 0.0f, 1.85f);
                const float stationaryMult = (st.targetStationarySec > 1.5f)
                    ? std::clamp(1.0f - (st.targetStationarySec - 1.5f) * 0.16f, 0.68f, 1.0f)
                    : 1.0f;

                // First-Shot Grace Period (0.72-1.05s or first 2-3 bullets after acquiring target)
                const float graceDurSec = st.acquiredFromRear
                    ? 1.05f
                    : (0.72f + 0.12f * static_cast<float>(i % 3u));
                const uint32_t graceShots = st.acquiredFromRear ? 3u : 2u;
                const float sinceAcquireSec = (st.targetAcquireTimeMs != 0ull && nowMs >= st.targetAcquireTimeMs)
                    ? static_cast<float>(nowMs - st.targetAcquireTimeMs) * 0.001f
                    : 0.0f;
                const bool inGracePeriod = (sinceAcquireSec < graceDurSec) || (st.shotsOnCurrentAcquire < graceShots);
                const bool dbnoCleanFinish = targetIsDbno && dist3d <= 18.0f && (!st.acquiredFromRear || facingDot >= 0.88f);
                const bool effGrace = inGracePeriod && (!dbnoCleanFinish || st.shotsOnCurrentAcquire == 0u);
                if (canPerceiveNow && !inGracePeriod) {
                    const float convTau = (st.tacState == TacticalState::CoverAdsFire) ? 1.35f : 3.40f;
                    st.convergenceProgress = (std::min)(1.0f, st.convergenceProgress + dt / convTau);
                    st.acquiredFromRear = false;
                }
                const float convergenceMult = 1.65f - 0.65f * st.convergenceProgress;

                // Global Attack Token Director: max 2 accurate shooters per target; extras get 3.0x suppressive cone
                const bool hasAccToken = ClaimOrCheckAccuracyToken(i, targetEnt, dist3d, nowMs);
                const float tokenMult = (hasAccToken || dbnoCleanFinish) ? 1.0f : 3.0f;

                const float movePenaltyDeg = (!st.inNativeCover && isMoving)
                    ? (((dist3d <= 10.0f) ? 2.40f : 3.60f) * coneSkillScale)
                    : 0.0f;
                const float suppressPenaltyDeg = canSuppressCoverNow ? (1.45f * coneSkillScale) : 0.0f;
                const float coverAdsTightMult = (st.tacState == TacticalState::CoverAdsFire) ? 0.28f : 1.0f;
                const float openPostureMult = !st.inNativeCover
                    ? (isMoving ? 1.65f : (st.crouchPostureActive ? 1.15f : 1.35f))
                    : 1.0f;
                const float blindSpreadMult = (st.tacState == TacticalState::CoverBlindFire) ? 2.25f : 1.0f;
                const float proneTightMult = (targetIsProne && dist3d <= 18.0f) ? 0.88f : 1.0f;

                float dynamicConeDeg =
                    ((classBaseConeDeg * convergenceMult +
                      st.acquireErrorDeg +
                      st.coneBloomDeg +
                      movePenaltyDeg +
                      suppressPenaltyDeg) * coneSkillScale) *
                    distConeMult * angVelMult * stationaryMult *
                    coverAdsTightMult * openPostureMult * blindSpreadMult * proneTightMult;
                if (effGrace) {
                    if (st.tacState == TacticalState::CoverAdsFire) {
                        dynamicConeDeg = (std::max)(dynamicConeDeg * 1.45f, 1.55f * coneSkillScale);
                    } else if (st.acquiredFromRear) {
                        dynamicConeDeg = (std::max)(dynamicConeDeg * 1.85f, 4.20f * coneSkillScale);
                    } else {
                        dynamicConeDeg = (std::max)(dynamicConeDeg * 1.45f, 2.80f * coneSkillScale);
                    }
                }
                if (dbnoCleanFinish) {
                    dynamicConeDeg *= 0.45f;
                }
                dynamicConeDeg *= tokenMult;
                const float minConeFloor = (st.tacState == TacticalState::CoverAdsFire)
                    ? 0.38f
                    : (dbnoCleanFinish ? 0.45f : 1.05f);
                const float maxConeCap = (targetIsDbno && dist3d <= 12.0f && !st.acquiredFromRear) ? 3.20f : 14.50f;
                const float coneHalfAngleDeg = (cfg.botAimSpreadDeg <= 0.01f)
                    ? 0.0f
                    : std::clamp(dynamicConeDeg, minConeFloor, maxConeCap);

                const float recoilClimbDeg = (cfg.botAimSpreadDeg <= 0.01f) ? 0.0f : (std::min)(st.coneBloomDeg * 0.22f, 0.45f);
                const bool outerWarningRing =
                    (cfg.botAimSpreadDeg > 0.01f) &&
                    !dbnoCleanFinish &&
                    (effGrace || !hasAccToken || canSuppressCoverNow);

                float spreadAimDir[3]{};
                SampleSpatialConeDir(st.smoothAimDir, coneHalfAngleDeg, recoilClimbDeg, outerWarningRing, st.prngState, spreadAimDir);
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
                        firedThisTickAudit = true;
                        float yawErrDeg = 0.0f, pitchErrDeg = 0.0f;
                        if (AutoTest::IsEnabled() || HumanRecorder::IsActive()) {
                            float apCurYaw = 0.0f, apCurPitch = 0.0f, apTgtYaw = 0.0f, apTgtPitch = 0.0f;
                            Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0x0, apCurYaw);
                            Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0x4, apCurPitch);
                            Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0x8, apTgtYaw);
                            Core::SafeRead(ent + Game::PlayerOff::kAimParamsBase + 0xC, apTgtPitch);
                            auto wrapPiAbs = [](float a) -> float {
                                constexpr float kPi = 3.14159265f;
                                while (a > kPi) a -= 2.0f * kPi;
                                while (a < -kPi) a += 2.0f * kPi;
                                return std::fabs(a);
                            };
                            yawErrDeg = wrapPiAbs(apCurYaw - apTgtYaw) * 57.29578f;
                            pitchErrDeg = std::fabs(apCurPitch - apTgtPitch) * 57.29578f;
                        }
                        if (AutoTest::IsEnabled()) {
                            AutoTest::OnBotAimFireAudit(
                                i, static_cast<uint8_t>(bot.team), yawErrDeg, pitchErrDeg,
                                hasTargetPos ? (targetBasePos[2] - botPos[2]) : 0.0f);
                        }
                        if (HumanRecorder::IsActive()) {
                            recBots[i].aimYawErrDeg = yawErrDeg;
                            recBots[i].aimPitchErrDeg = pitchErrDeg;
                            if (targetEnt != 0u && targetEnt == localPlayerEnt) {
                                HumanRecorder::OnBotFiredAtHuman(static_cast<uint32_t>(i), nowMs);
                            }
                        }
                        ++st.shotsFired;
                        ++st.burstShots;
                        const float bloomAddMult = (st.tacState == TacticalState::CoverAdsFire)
                            ? 0.45f
                            : (st.inNativeCover ? 0.85f : 1.45f);
                        const float bloomCap = classMaxBloomDeg * coneSkillScale * (st.inNativeCover ? 0.75f : 1.35f);
                        st.coneBloomDeg = (std::min)(bloomCap,
                                                     st.coneBloomDeg + classBloomPerShotDeg * coneSkillScale * bloomAddMult);
                        AutoTest::FirePosture fPosture = AutoTest::FirePosture::OpenStanding;
                        if (st.tacState == TacticalState::CoverAdsFire) {
                            fPosture = AutoTest::FirePosture::CoverAds;
                        } else if (st.tacState == TacticalState::CoverBlindFire) {
                            fPosture = AutoTest::FirePosture::CoverBlind;
                        } else if (!st.inNativeCover && isMoving) {
                            fPosture = AutoTest::FirePosture::OpenMoving;
                        }
                        AutoTest::OnBotFiredDetailed(
                            i,
                            static_cast<uint8_t>(bot.team),
                            fPosture,
                            coneHalfAngleDeg,
                            dist3d,
                            (targetEnt != 0u && targetEnt == localPlayerEnt),
                            nowMs,
                            hasTargetPos ? (targetBasePos[2] - botPos[2]) : 0.0f,
                            targetIsProne);
                        const bool spawned = SehWeaponSpawnBullet(wpn, ent, aiBase, &fp);
                        if (spawned) {
                            ++st.bulletsSpawned;
                            ++st.shotsOnCurrentAcquire;
                        }
                        if (st.shotsFired == 1u || (st.shotsFired % 5u) == 0u) {
                            float fireTargetHp = 0.0f;
                            Core::SafeRead(targetEnt + Game::PlayerOff::kHealth2, fireTargetHp);
                            Core::Logger::Log(
                                "BOT_AI",
                                "Bot[%zu] FIRE shots=%u spawned=%u totalBullets=%u dist=%.1fm mag=%u dot=%.2f align=%.3f cone=%.2f(blm=%.2f acq=%.2f conv=%.2f angM=%.2f tok=%u grace=%u) aimMode=%u tac=%u target=0x%08X targetHP=%.1f",
                                i + 1, st.shotsFired, spawned ? 1u : 0u, st.bulletsSpawned,
                                dist3d, static_cast<uint32_t>(magAmmo), facingDot, aimAlignDot,
                                coneHalfAngleDeg, st.coneBloomDeg, st.acquireErrorDeg, convergenceMult, angVelMult,
                                hasAccToken ? 1u : 0u, inGracePeriod ? 1u : 0u,
                                static_cast<uint32_t>(st.currentAimMode),
                                static_cast<uint32_t>(st.tacState),
                                static_cast<uint32_t>(targetEnt), fireTargetHp);
                            Core::Logger::Flush();
                        }
                    } else {
                        noFireReasonAudit = 7u;
                    }
                }
                break;
            }
        }
        {
            uint16_t resSnap = 0u;
            uint32_t slotSnap = 0u;
            Core::SafeRead(wpn + Game::WeaponOff::kReserveAmmo, resSnap);
            Core::SafeRead(ent + Game::PlayerOff::kActiveWeaponSlot, slotSnap);
            emitCombatAnomaly(firedThisTickAudit, noFireReasonAudit, magAmmo, resSnap, slotSnap, (magAmmo == 0u && resSnap == 0u));
        }
    }

    if (AutoTest::IsEnabled()) {
        AutoTest::ObserveScoreboardMetrics(aiBase, sbUserIds, sbTeams, sbPolicies, clampedCount, nowMs);
    }
    if (HumanRecorder::IsActive()) {
        if (recHumanDmgDelta > 0.5f) {
            HumanRecorder::OnHumanDamaged(recHumanDmgDelta, recHuman.hp, recHuman, recBots, clampedCount, nowMs);
        }
        HumanRecorder::OnTick(recHuman, recBots, clampedCount, nowMs);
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
