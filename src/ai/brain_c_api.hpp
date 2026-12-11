#pragma once

#include "ai/objective_director.hpp"
#include "ai/tactical_brain.hpp"
#include "perception/threat_memory.hpp"

#include <cstdint>
#include <type_traits>

namespace Ai {

inline constexpr uint32_t kBrainAbiVersion = 2u;

static_assert(std::is_standard_layout_v<TeamDirectorInput>, "TeamDirectorInput must be standard-layout");
static_assert(std::is_standard_layout_v<RoleAssignment>, "RoleAssignment must be standard-layout");
static_assert(std::is_standard_layout_v<Perception::PerceptionInput>, "PerceptionInput must be standard-layout");
static_assert(std::is_standard_layout_v<Perception::ThreatEval>, "ThreatEval must be standard-layout");
static_assert(std::is_standard_layout_v<BotObservation>, "BotObservation must be standard-layout");
static_assert(std::is_standard_layout_v<BrainCommand>, "BrainCommand must be standard-layout");

struct BrainApiV1 {
    uint32_t abiVersion;

    void* (__cdecl* createContext)();
    void  (__cdecl* destroyContext)(void* ctx);

    void  (__cdecl* resetAll)(void* ctx);
    void  (__cdecl* resetBot)(void* ctx, uint32_t slotIdx, uint8_t classId);

    void  (__cdecl* recordDeath)(void* ctx, uint32_t team, const float pos[3], uint64_t nowMs);
    void  (__cdecl* recordDamage)(void* ctx, uint32_t team, const float pos[3], float dmg, uint64_t nowMs);
    void  (__cdecl* recordEnemySighting)(void* ctx, uint32_t observerTeam, const float enemyPos[3], uint64_t nowMs);

    void  (__cdecl* updateTeamDirector)(void* ctx, const TeamDirectorInput* in);
    void  (__cdecl* getRoleAssignment)(void* ctx, uint32_t team, uint32_t slotIdx, RoleAssignment* out);

    void  (__cdecl* evaluatePerception)(void* ctx, uint32_t slotIdx, const Perception::PerceptionInput* in, Perception::ThreatEval* out);
    void  (__cdecl* tickBotBrain)(void* ctx, uint32_t slotIdx, const BotObservation* obs, BrainCommand* out);
};

using GetBrainApiV1Fn = const BrainApiV1* (__cdecl*)();

const BrainApiV1* GetStaticBrainApiV1() noexcept;

} // namespace Ai
