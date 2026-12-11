#pragma once

#include "ai/objective_director.hpp"
#include "ai/personality.hpp"
#include "ai/task_stack.hpp"
#include "perception/threat_memory.hpp"

#include <cstdint>

namespace Ai {

struct BotObservation {
    uint32_t              botSlot = 0u;
    uint8_t               classId = 0u;
    float                 botPos[3]{};
    float                 hp = 100.0f;
    bool                  inNativeCover = false;
    bool                  isInteracting = false;
    bool                  inCombatAwareness = false;
    bool                  hasHazardNearby = false;
    float                 hazardPos[3]{};
    bool                  hasLeader = false;
    float                 leaderPos[3]{};
    bool                  leaderInCover = false;
    bool                  navFailedOrBlacklisted = false;
    bool                  coverUnavailable = false;
    RoleAssignment        assignment{};
    Perception::ThreatEval threat{};
    float                 dtSec = 0.033f;
    uint64_t              nowMs = 0ull;
};

struct BrainCommand {
    TaskKind  activeTask = TaskKind::None;
    SquadRole role = SquadRole::MidfieldOverwatch;
    bool      hasMoveGoal = false;
    float     moveGoal[3]{};
    bool      wantSprint = false;
    bool      wantHoldCover = false;
    float     coverThreatAnchor[3]{};
    float     holdDurationSec = 6.0f;
    bool      hasLookDir = false;
    float     lookDir[3]{};
    bool      emergencyBreakCover = false;
    uintptr_t overrideTargetEnt = 0;

    bool      overwatchEvent = false;
    bool      audioSearchEvent = false;
    bool      macroGoalReachedEvent = false;
    bool      cqbFlankEvent = false;
};

struct BotBrainState {
    bool               initialized = false;
    PersonalityProfile personality{};
    TaskStack          tasks{};
    uint8_t            phaseIndex = 0u;
    uint32_t           lastGoalRevision = 0u;
    TaskKind           lastActiveTask = TaskKind::None;
    uint64_t           overwatchUntilMs = 0ull;
    uint64_t           lastStimulusTimestampMs = 0ull;
    uint64_t           audioSearchCooldownUntilMs = 0ull;
    uint64_t           phaseAdvanceCooldownUntilMs = 0ull;
    uint8_t            coverFailedCount = 0u;
    bool               hadArrivedForPhase = false;
    bool               transitReached = false;
    uint8_t            transitFailCount = 0u;

    void Reset(uint32_t botSlot = 0u, uint8_t classId = 0u) noexcept;
};

BrainCommand TickBotBrain(BotBrainState& state, const BotObservation& obs) noexcept;

} // namespace Ai
