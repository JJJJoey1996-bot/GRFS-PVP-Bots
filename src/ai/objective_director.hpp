#pragma once

#include "nav/danger_grid.hpp"

#include <cstddef>
#include <cstdint>

namespace Ai {

inline constexpr size_t kMaxDirectorSlots = 16u;

enum class GameModeKind : uint8_t {
    Conflict = 0,
    Saboteur = 1,
    Decoy = 2,
    Siege = 3,
    TeamDeathmatch = 4
};

enum class SquadRole : uint8_t {
    ObjectiveBreacher = 0,
    ObjectiveEscort = 1,
    FlankInterceptor = 2,
    MidfieldOverwatch = 3,
    CounterPush = 4
};

struct ModeObjectiveSnapshot {
    GameModeKind mode = GameModeKind::Conflict;
    bool         myObjValid = false;
    bool         myObjHasTerminal = false;
    bool         myObjLocked = false;
    bool         myObjNearOwnSpawn = false;
    uint32_t     myObjProgress = 0u;
    float        myObjPos[3]{};

    bool         enemyObjValid = false;
    float        enemyObjPos[3]{};

    bool         splitObjectives = false;
    bool         humanOwnsTerminal = false;
    bool         allyHackingNow = false;
};

struct DirectorBotMember {
    bool     valid = false;
    bool     alive = false;
    uint32_t slotIdx = 0u;
    uint8_t  classId = 0u;
    bool     isInteracting = false;
    bool     inCounterPush = false;
    float    pos[3]{};
};

struct TeamDirectorInput {
    uint32_t              team = 1u;
    ModeObjectiveSnapshot obj{};
    bool                  ownBaseValid = false;
    float                 ownBaseCenter[3]{};
    bool                  enemyBaseValid = false;
    float                 enemyBaseCenter[3]{};
    bool                  teamUnderPressure = false;
    bool                  hasCamperPos = false;
    float                 camperPos[3]{};
    int                   preferredHackerSlot = -1;
    const DirectorBotMember* members = nullptr;
    size_t                memberCount = 0u;
    const Nav::DangerGrid* dangerGrid = nullptr;
    uint64_t              nowMs = 0ull;
};

struct RoleAssignment {
    bool      valid = false;
    SquadRole role = SquadRole::MidfieldOverwatch;
    int       leaderSlot = -1; // >= 0 if wingman following a fireteam leader
    bool      hasTransitWaypoint = false;
    int8_t    assignedLane = 0; // -1=LEFT, 0=CENTER, +1=RIGHT
    float     macroGoalPos[3]{};
    float     secondaryGoalPos[3]{};
    float     expectedThreatAnchor[3]{};
    float     transitWaypointPos[3]{};
    uint32_t  goalRevision = 0u;
};

class TeamObjectiveDirector {
public:
    void Reset() noexcept;
    void Update(const TeamDirectorInput& in) noexcept;

    const RoleAssignment& GetAssignment(size_t slotIdx) const noexcept;
    int GetBreacherSlot() const noexcept { return m_breacherSlot; }

private:
    RoleAssignment m_assignments[kMaxDirectorSlots]{};
    uint64_t       m_lastPlanMs = 0ull;
    uint32_t       m_lastAliveMask = 0u;
    uint64_t       m_lastObjSig = 0ull;
    int            m_breacherSlot = -1;
    uint32_t       m_goalRevision = 1u;
    uint32_t       m_slotLifeSalt[kMaxDirectorSlots]{};
    int8_t         m_slotLastLane[kMaxDirectorSlots]{};
};

const char* SquadRoleName(SquadRole role) noexcept;

} // namespace Ai
