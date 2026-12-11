#include "ai/task_stack.hpp"

#include <cstring>

namespace Ai {

uint8_t DefaultPriorityForTask(TaskKind kind) noexcept {
    switch (kind) {
        case TaskKind::EvadeHazard:           return 100u;
        case TaskKind::EmergencyCloseDefense: return 90u;
        case TaskKind::CombatEngage:          return 80u;
        case TaskKind::ObjectiveInteract:     return 70u;
        case TaskKind::InvestigateStimulus:   return 60u;
        case TaskKind::OverwatchHoldCover:    return 50u;
        case TaskKind::AdvanceToMacroGoal:    return 40u;
        case TaskKind::FollowFireteamLeader:  return 25u;
        case TaskKind::None:
        default:                              return 0u;
    }
}

const char* TaskKindName(TaskKind kind) noexcept {
    switch (kind) {
        case TaskKind::EvadeHazard:           return "EvadeHazard";
        case TaskKind::EmergencyCloseDefense: return "EmergencyCloseDefense";
        case TaskKind::CombatEngage:          return "CombatEngage";
        case TaskKind::ObjectiveInteract:     return "ObjectiveInteract";
        case TaskKind::InvestigateStimulus:   return "InvestigateStimulus";
        case TaskKind::OverwatchHoldCover:    return "OverwatchHoldCover";
        case TaskKind::AdvanceToMacroGoal:    return "AdvanceToMacroGoal";
        case TaskKind::FollowFireteamLeader:  return "FollowFireteamLeader";
        case TaskKind::None:
        default:                              return "None";
    }
}

void TaskStack::Clear() noexcept {
    std::memset(m_entries, 0, sizeof(m_entries));
    m_count = 0u;
}

void TaskStack::SortByPriority() noexcept {
    // Insertion sort keeping highest priority at index m_count - 1 (top of stack)
    for (size_t i = 1u; i < m_count; ++i) {
        const TaskEntry key = m_entries[i];
        size_t j = i;
        while (j > 0u && m_entries[j - 1u].priority > key.priority) {
            m_entries[j] = m_entries[j - 1u];
            --j;
        }
        m_entries[j] = key;
    }
}

bool TaskStack::PushOrUpdate(const TaskEntry& entry) noexcept {
    if (entry.kind == TaskKind::None) return false;
    TaskEntry normalized = entry;
    if (normalized.priority == 0u) {
        normalized.priority = DefaultPriorityForTask(normalized.kind);
    }

    for (size_t i = 0u; i < m_count; ++i) {
        if (m_entries[i].kind == normalized.kind) {
            m_entries[i] = normalized;
            SortByPriority();
            return true;
        }
    }

    if (m_count < kMaxTasks) {
        m_entries[m_count++] = normalized;
        SortByPriority();
        return true;
    }

    // Replace lowest-priority entry if new entry has higher or equal priority
    if (normalized.priority >= m_entries[0].priority) {
        m_entries[0] = normalized;
        SortByPriority();
        return true;
    }
    return false;
}

bool TaskStack::Pop() noexcept {
    if (m_count == 0u) return false;
    --m_count;
    m_entries[m_count] = TaskEntry{};
    return true;
}

bool TaskStack::RemoveKind(TaskKind kind) noexcept {
    bool removed = false;
    for (size_t i = 0u; i < m_count;) {
        if (m_entries[i].kind == kind) {
            for (size_t j = i + 1u; j < m_count; ++j) {
                m_entries[j - 1u] = m_entries[j];
            }
            --m_count;
            m_entries[m_count] = TaskEntry{};
            removed = true;
        } else {
            ++i;
        }
    }
    return removed;
}

void TaskStack::ClearAtOrAbove(uint8_t minPriority) noexcept {
    while (m_count > 0u && m_entries[m_count - 1u].priority >= minPriority) {
        --m_count;
        m_entries[m_count] = TaskEntry{};
    }
}

void TaskStack::PruneExpired(uint64_t nowMs) noexcept {
    for (size_t i = 0u; i < m_count;) {
        if (m_entries[i].expireMs != 0ull && nowMs >= m_entries[i].expireMs) {
            for (size_t j = i + 1u; j < m_count; ++j) {
                m_entries[j - 1u] = m_entries[j];
            }
            --m_count;
            m_entries[m_count] = TaskEntry{};
        } else {
            ++i;
        }
    }
}

const TaskEntry* TaskStack::Top() const noexcept {
    return (m_count > 0u) ? &m_entries[m_count - 1u] : nullptr;
}

TaskEntry* TaskStack::TopMutable() noexcept {
    return (m_count > 0u) ? &m_entries[m_count - 1u] : nullptr;
}

const TaskEntry* TaskStack::Find(TaskKind kind) const noexcept {
    for (size_t i = 0u; i < m_count; ++i) {
        if (m_entries[i].kind == kind) return &m_entries[i];
    }
    return nullptr;
}

TaskEntry* TaskStack::FindMutable(TaskKind kind) noexcept {
    for (size_t i = 0u; i < m_count; ++i) {
        if (m_entries[i].kind == kind) return &m_entries[i];
    }
    return nullptr;
}

} // namespace Ai
