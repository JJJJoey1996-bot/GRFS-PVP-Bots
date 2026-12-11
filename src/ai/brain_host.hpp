#pragma once

#include "ai/brain_c_api.hpp"

#include <windows.h>
#include <cstdint>
#include <string>

namespace Ai {

class BrainHost {
public:
    ~BrainHost() noexcept;

    void SetPluginsDirectory(const std::wstring& pluginsDir) noexcept;
    void EnsureInitialized() noexcept;
    void Shutdown() noexcept;

    bool PollHotReload(bool forceReload, uint64_t nowMs) noexcept;

    uint32_t ReloadCount() const noexcept { return m_reloadCount; }
    bool IsExternalDllLoaded() const noexcept { return m_extModule != nullptr; }

    void ResetAll() noexcept;
    void ResetBot(uint32_t slotIdx, uint8_t classId) noexcept;
    void RecordDeath(uint32_t team, const float pos[3], uint64_t nowMs) noexcept;
    void RecordDamage(uint32_t team, const float pos[3], float dmg, uint64_t nowMs) noexcept;
    void RecordEnemySighting(uint32_t observerTeam, const float enemyPos[3], uint64_t nowMs) noexcept;
    void UpdateTeamDirector(const TeamDirectorInput& in) noexcept;
    RoleAssignment GetRoleAssignment(uint32_t team, uint32_t slotIdx) const noexcept;
    Perception::ThreatEval EvaluatePerception(uint32_t slotIdx, const Perception::PerceptionInput& in) noexcept;
    BrainCommand TickBot(uint32_t slotIdx, const BotObservation& obs) noexcept;

private:
    const BrainApiV1* m_api = nullptr;
    void*             m_ctx = nullptr;
    HMODULE           m_extModule = nullptr;
    uint32_t          m_slotToggle = 0u;
    uint32_t          m_reloadCount = 0u;
    FILETIME          m_lastLiveWriteTime{};
    bool              m_hasLastWriteTime = false;
    uint64_t          m_lastPollMs = 0ull;
    std::wstring      m_pluginsDir{};

    bool TryLoadFromLiveDll(const FILETIME& liveFt) noexcept;
};

} // namespace Ai
