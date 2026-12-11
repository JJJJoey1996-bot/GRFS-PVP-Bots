#pragma once

#include <cstddef>
#include <cstdint>

namespace Ai {

enum class TaskKind : uint8_t {
    None = 0,
    EvadeHazard = 1,
    EmergencyCloseDefense = 2,
    CombatEngage = 3,
    ObjectiveInteract = 4,
    InvestigateStimulus = 5,
    OverwatchHoldCover = 6,
    AdvanceToMacroGoal = 7,
    FollowFireteamLeader = 8
};

struct TaskEntry {
    TaskKind kind = TaskKind::None;
    uint8_t  priority = 0u;
    float    goalPos[3]{};
    float    lookAnchor[3]{};
    uint64_t createdMs = 0ull;
    uint64_t expireMs = 0ull;   // 0 = no time expiry
    float    holdDurationSec = 6.0f;
    uint8_t  phaseIndex = 0u;
    bool     arrivedAtGoal = false;
    uint8_t  coverRetries = 0u;
};

class TaskStack {
public:
    static constexpr size_t kMaxTasks = 6u;

    void Clear() noexcept;
    bool PushOrUpdate(const TaskEntry& entry) noexcept;
    bool Pop() noexcept;
    bool RemoveKind(TaskKind kind) noexcept;
    void ClearAtOrAbove(uint8_t minPriority) noexcept;
    void PruneExpired(uint64_t nowMs) noexcept;

    const TaskEntry* Top() const noexcept;
    TaskEntry* TopMutable() noexcept;
    const TaskEntry* Find(TaskKind kind) const noexcept;
    TaskEntry* FindMutable(TaskKind kind) noexcept;
    size_t Size() const noexcept { return m_count; }
    bool Empty() const noexcept { return m_count == 0u; }

private:
    TaskEntry m_entries[kMaxTasks]{};
    size_t    m_count = 0u;

    void SortByPriority() noexcept;
};

uint8_t DefaultPriorityForTask(TaskKind kind) noexcept;
const char* TaskKindName(TaskKind kind) noexcept;

} // namespace Ai
