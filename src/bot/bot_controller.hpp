#pragma once

#include "core/config.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace BotController {

inline constexpr size_t kMaxBotSlots = 16;

struct BotSlotView {
    uint32_t  userId  = 0;
    uint32_t  team    = 0;
    uint8_t   classId = 0; // 0=Rifleman, 1=Scout, 2=Engineer
    uintptr_t entity  = 0;
    uintptr_t pGao    = 0;
};

struct SpawnDangerEval {
    float     deathHeat = 0.0f;         // weighted recent team deaths near this spawn candidate
    float     earlyDeathHeat = 0.0f;    // recent quick deaths (<=14s after spawn) near this candidate
    bool      groupOnHotCooldown = false;
    bool      primaryBaseCamped = false;
    bool      teamDisadvantaged = false;
    bool      wavePressureActive = false;
    uintptr_t rallySecondaryGrp = 0;    // non-zero in V10 when rally window is active
};

SpawnDangerEval EvaluateSpawnCandidate(uint32_t team,
                                       uint8_t botPolicy,
                                       uintptr_t grp,
                                       bool isSecondary,
                                       const float candPos[3],
                                       uint64_t nowMs) noexcept;

uintptr_t TryLatchRallySecondaryGroup(uint32_t team,
                                      uint8_t botPolicy,
                                      uintptr_t bestSafeSecGrp,
                                      uint64_t nowMs) noexcept;

void NotifyBotSpawnedAtGroup(int botSlot,
                             uint32_t team,
                             uint8_t botPolicy,
                             uintptr_t grp,
                             bool isSecondary,
                             bool antiCampRedirect,
                             const float spawnPos[3],
                             uint64_t nowMs) noexcept;

bool IsTeamSpawnPressured(uint32_t team, uint64_t nowMs) noexcept;
bool IsPosInEnemyBaseZoneSafe(uint32_t myTeam, const float pos[3]) noexcept;
bool IsPosInNonMissionKillZoneSafe(uintptr_t aiBase, const float pos[3], uint32_t team) noexcept;
bool IsPosOutsideMapEnvelopeSafe(const float pos[3]) noexcept;
bool IsBotSafeForSquadSpawn(size_t slotIdx, uint64_t nowMs) noexcept;

void SetEnabled(bool enabled) noexcept;
bool IsEnabled() noexcept;
void SetPluginsDirectory(const std::wstring& pluginsDir) noexcept;
void ShutdownBrainHost() noexcept;
void SetCoverTestMode(bool enabled) noexcept;
bool IsCoverTestMode() noexcept;
void SetCoverRecEnabled(bool enabled) noexcept;
bool IsCoverRecEnabled() noexcept;
void RequestCoverRecMark() noexcept;
void RequestDiagMarkDump() noexcept;
void ResetCoverRecorder() noexcept;
void ResetAll() noexcept;
void PrepareBotRemoval(size_t slotIdx, uintptr_t aiBase) noexcept;

bool ProbeWorldRayClearDx11(uintptr_t exeBase,
                            const float startPos[3],
                            const float endPos[3],
                            bool* outClear) noexcept;

void TickCoverRecorderMainThread(uintptr_t aiBase,
                                 bool isDx11,
                                 uintptr_t exeBase,
                                 uintptr_t localPlayerEnt,
                                 const Core::Config& cfg) noexcept;

void TickMainThread(uintptr_t aiBase,
                    bool isDx11,
                    uintptr_t exeBase,
                    const BotSlotView* bots,
                    size_t botCount,
                    uintptr_t localPlayerEnt,
                    const Core::Config& cfg) noexcept;

} // namespace BotController
