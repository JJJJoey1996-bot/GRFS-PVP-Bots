#pragma once

#include "core/config.hpp"

#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace AutoTest {

bool IsEnabled() noexcept;
bool IsNullRenderRequested() noexcept;
bool IsSandboxKeepAliveActive() noexcept;
uint8_t GetEffectiveTeamPolicy(uint32_t team, uint8_t fallbackPolicy) noexcept;
bool ConsumeBrainReloadRequest() noexcept;
void SetBrainReloadStatus(uint32_t reloadCount, bool externalDllLoaded) noexcept;

void Init(const Core::Config& cfg, const std::wstring& gameRoot, uintptr_t exeBase) noexcept;
void Shutdown() noexcept;

bool TryAttachNullRender(uintptr_t exeBase) noexcept;
bool TryAttachDirectInputInjector() noexcept;
void OnPresent(void* pSwapChain) noexcept;

void OnWorkerState(uintptr_t aiBase,
                   uint32_t rulesMgr,
                   uint32_t matchState,
                   uint32_t botCount,
                   HWND hwnd) noexcept;

void OnLobbyState(bool inHostedLobby, int lobbyInjectedBots) noexcept;

void OnMainTick(uint32_t matchState, uint32_t rulesMgr, uint32_t botCount) noexcept;
void OnAiClassReload() noexcept;
void OnSehException(const char* tag, uint32_t excCode, uintptr_t excAddr) noexcept;

enum class FirePosture : uint8_t {
    Unknown      = 0,
    CoverAds     = 1,
    CoverBlind   = 2,
    OpenStanding = 3,
    OpenMoving   = 4,
    Throwable    = 5
};

struct CoverNodeSample {
    uint32_t id = 0;
    float    pos[3]{};
    float    outNormal[2]{};
    uint8_t  isHigh = 0;
};

void OnBotFired(size_t botSlot) noexcept;
void OnBotFiredDetailed(size_t botSlot,
                        uint8_t team,
                        FirePosture posture,
                        float coneDeg,
                        float targetDistM,
                        bool targetIsLocalPlayer,
                        ULONGLONG nowMs,
                        float targetDzM = 0.0f,
                        bool targetIsProne = false) noexcept;
void OnBotThrewGadget(size_t botSlot, uint8_t team, ULONGLONG nowMs) noexcept;
void OnBotThrewGadgetDetailed(size_t botSlot,
                              uint8_t team,
                              uint8_t classId,
                              bool isVariant,
                              const char* reason,
                              const float fromPos[3],
                              const float targetPos[3],
                              float distM,
                              ULONGLONG nowMs) noexcept;
void OnBotLifeSpawned(size_t botSlot,
                      uint8_t team,
                      uint8_t classId,
                      bool isVariant,
                      ULONGLONG nowMs) noexcept;
void RecordDiscoveredCovers(const CoverNodeSample* nodes, size_t count) noexcept;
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
                            ULONGLONG nowMs) noexcept;
void ObserveObjectiveState(uint32_t activeObjTeam,
                           const float objPos[3],
                           bool hasObjPos,
                           uint32_t completedWinTeam,
                           uintptr_t completedObjEnt,
                           ULONGLONG nowMs) noexcept;
void ObserveCombatPostureTick(size_t botSlot,
                              uint8_t team,
                              uint8_t policyId,
                              bool isAlive,
                              bool inCover,
                              uint8_t tacState,
                              bool inCombat,
                              float dtSec,
                              ULONGLONG nowMs) noexcept;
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
                              ULONGLONG nowMs) noexcept;
void ObserveTeamObjectiveAuditTick(uint32_t team,
                                   uint8_t policyId,
                                   bool objUnlockedAndFree,
                                   bool humanOwnsTerminal,
                                   float minEnemyDistToObj,
                                   float minAllyDistToObj,
                                   bool anyAllyHackingOrRushing,
                                   float dtSec) noexcept;
// reason: 0=Other, 1=Reloading, 2=OutOfAmmo, 3=MoveToCoverOrPatrol, 4=FacingOrAlignGate, 5=CoverHiddenOrNotReady, 6=BusyAction, 7=TriggerNoBullet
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
                              ULONGLONG nowMs) noexcept;
void OnBotAimFireAudit(size_t botSlot,
                       uint8_t team,
                       float yawErrDeg,
                       float pitchErrDeg,
                       float dzM) noexcept;
void OnWeaponLoopEvent(uint8_t kind) noexcept; // 0=proactiveReload, 1=swapPrimaryToSecondary, 2=swapSecondaryToPrimary
void ObserveScoreboardMetrics(uintptr_t aiBase,
                              const uint32_t* botUserIds,
                              const uint8_t* botTeams,
                              const uint8_t* botPolicies,
                              size_t botCount,
                              ULONGLONG nowMs) noexcept;
void OnBotDeath(size_t botSlot) noexcept;
void OnBotRespawn(size_t botSlot) noexcept;
void OnBotKicked(size_t botSlot) noexcept;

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
                          ULONGLONG nowMs) noexcept;
void OnObjectiveActionEvent(size_t botSlot,
                            uint8_t team,
                            uint8_t policyId,
                            const char* kind,
                            uint32_t prog,
                            uint32_t escortsNear,
                            const float pos[3],
                            ULONGLONG nowMs) noexcept;
void OnTacticalDecision(uint8_t kind) noexcept; // 0=kill_line_avoid, 1=damage_tuck, 2=flank_bound, 3=escort_intercept, 4=anti_camp_redirect, 5=counter_push_target, 6=rally_wave_spawn, 7=v11_overwatch_hold, 8=v11_audio_search, 9=v11_cqb_flank_switch, 10=v11_macro_goal_reached

void OnBotSpawnSelected(int botSlot,
                        uint8_t team,
                        uint8_t policyId,
                        bool isSecondary,
                        bool antiCampRedirect,
                        const float pos[3],
                        ULONGLONG nowMs) noexcept;
void OnBotDeathSpatial(size_t botSlot,
                       uint8_t team,
                       uint8_t policyId,
                       const float deadPos[3],
                       const float spawnPos[3],
                       bool hasSpawnPos,
                       const float primaryBasePos[3],
                       bool hasPrimaryBase,
                       float lifeSec,
                       bool wasSecondarySpawn,
                       bool inCounterPush,
                       ULONGLONG nowMs) noexcept;

uint32_t GetObjectiveScenario() noexcept;
void OnObjectiveHackComplete(uint32_t team, uintptr_t objEnt, uint32_t prog) noexcept;
bool ShouldTriggerScenario2Flip(uint32_t teamA) noexcept;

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
                      ULONGLONG nowMs) noexcept;

bool ShouldExitProcess(DWORD* outExitCode) noexcept;
void WriteFinalReport() noexcept;

} // namespace AutoTest
