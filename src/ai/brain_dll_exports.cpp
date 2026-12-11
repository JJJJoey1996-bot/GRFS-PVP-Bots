#include "ai/brain_c_api.hpp"
#include "nav/danger_grid.hpp"

#include <new>

namespace Ai {
namespace {

inline constexpr size_t kBrainSlots = 16u;

struct BrainContext {
    Nav::DangerGrid             dangerGrid{};
    TeamObjectiveDirector       directors[3]{};
    Perception::BotThreatMemory threatMems[kBrainSlots]{};
    BotBrainState               brains[kBrainSlots]{};
};

void* __cdecl ApiCreateContext() {
    auto* ctx = new (std::nothrow) BrainContext{};
    if (!ctx) return nullptr;
    ctx->dangerGrid.Reset();
    for (auto& d : ctx->directors) d.Reset();
    for (uint32_t i = 0u; i < kBrainSlots; ++i) {
        ctx->threatMems[i].Reset();
        ctx->brains[i].Reset(i, 0u);
    }
    return ctx;
}

void __cdecl ApiDestroyContext(void* p) {
    delete static_cast<BrainContext*>(p);
}

void __cdecl ApiResetAll(void* p) {
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx) return;
    ctx->dangerGrid.Reset();
    for (auto& d : ctx->directors) d.Reset();
    for (uint32_t i = 0u; i < kBrainSlots; ++i) {
        ctx->threatMems[i].Reset();
        ctx->brains[i].Reset(i, 0u);
    }
}

void __cdecl ApiResetBot(void* p, uint32_t slotIdx, uint8_t classId) {
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || slotIdx >= kBrainSlots) return;
    ctx->threatMems[slotIdx].Reset();
    ctx->brains[slotIdx].Reset(slotIdx, classId);
}

void __cdecl ApiRecordDeath(void* p, uint32_t team, const float pos[3], uint64_t nowMs) {
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || !pos) return;
    ctx->dangerGrid.RecordDeath(team, pos, nowMs);
}

void __cdecl ApiRecordDamage(void* p, uint32_t team, const float pos[3], float dmg, uint64_t nowMs) {
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || !pos) return;
    ctx->dangerGrid.RecordDamage(team, pos, dmg, nowMs);
}

void __cdecl ApiRecordEnemySighting(void* p, uint32_t observerTeam, const float enemyPos[3], uint64_t nowMs) {
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || !enemyPos) return;
    ctx->dangerGrid.RecordEnemySighting(observerTeam, enemyPos, nowMs);
}

void __cdecl ApiUpdateTeamDirector(void* p, const TeamDirectorInput* in) {
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || !in || in->team < 1u || in->team > 2u) return;
    TeamDirectorInput localIn = *in;
    localIn.dangerGrid = &ctx->dangerGrid;
    ctx->directors[in->team].Update(localIn);
}

void __cdecl ApiGetRoleAssignment(void* p, uint32_t team, uint32_t slotIdx, RoleAssignment* out) {
    if (!out) return;
    *out = RoleAssignment{};
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || team < 1u || team > 2u || slotIdx >= kBrainSlots) return;
    *out = ctx->directors[team].GetAssignment(slotIdx);
}

void __cdecl ApiEvaluatePerception(void* p,
                                   uint32_t slotIdx,
                                   const Perception::PerceptionInput* in,
                                   Perception::ThreatEval* out) {
    if (!out) return;
    *out = Perception::ThreatEval{};
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || !in || slotIdx >= kBrainSlots) return;
    *out = ctx->threatMems[slotIdx].Evaluate(*in);
}

void __cdecl ApiTickBotBrain(void* p, uint32_t slotIdx, const BotObservation* obs, BrainCommand* out) {
    if (!out) return;
    *out = BrainCommand{};
    auto* ctx = static_cast<BrainContext*>(p);
    if (!ctx || !obs || slotIdx >= kBrainSlots) return;
    *out = TickBotBrain(ctx->brains[slotIdx], *obs);
}

const BrainApiV1 kBrainApiTable{
    kBrainAbiVersion,
    &ApiCreateContext,
    &ApiDestroyContext,
    &ApiResetAll,
    &ApiResetBot,
    &ApiRecordDeath,
    &ApiRecordDamage,
    &ApiRecordEnemySighting,
    &ApiUpdateTeamDirector,
    &ApiGetRoleAssignment,
    &ApiEvaluatePerception,
    &ApiTickBotBrain
};

} // namespace

const BrainApiV1* GetStaticBrainApiV1() noexcept {
    return &kBrainApiTable;
}

} // namespace Ai

#ifdef GRFS_AI_BRAIN_EXPORTS
extern "C" __declspec(dllexport) const Ai::BrainApiV1* __cdecl GetBrainApiV1() {
    return Ai::GetStaticBrainApiV1();
}
#endif
