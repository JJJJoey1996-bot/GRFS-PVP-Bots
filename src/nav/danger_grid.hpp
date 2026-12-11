#pragma once

#include <cstddef>
#include <cstdint>

namespace Nav {

class DangerGrid {
public:
    static constexpr float kCellSizeM = 4.0f;
    static constexpr size_t kTableSize = 256u;
    static constexpr uint32_t kTeamSlots = 3u; // index 1 = Ghost, 2 = Bodark

    DangerGrid() noexcept;

    void Reset() noexcept;

    void RecordDeath(uint32_t team, const float pos[3], uint64_t nowMs) noexcept;
    void RecordDamage(uint32_t team, const float pos[3], float dmg, uint64_t nowMs) noexcept;
    void RecordEnemySighting(uint32_t observerTeam, const float enemyPos[3], uint64_t nowMs) noexcept;

    float SampleDanger(uint32_t team, const float pos[3], uint64_t nowMs) const noexcept;
    float SampleCorridorDanger(uint32_t team,
                               const float fromPos[3],
                               const float toPos[3],
                               uint64_t nowMs) const noexcept;
    float SampleCorridorDangerWide(uint32_t team,
                                   const float fromPos[3],
                                   const float toPos[3],
                                   uint64_t nowMs) const noexcept;

private:
    struct Cell {
        bool     occupied = false;
        int32_t  gx = 0;
        int32_t  gy = 0;
        int32_t  gz = 0;
        float    deathHeat = 0.0f;
        float    damageHeat = 0.0f;
        float    presenceHeat = 0.0f;
        uint64_t deathUpdatedMs = 0ull;
        uint64_t damageUpdatedMs = 0ull;
        uint64_t presenceUpdatedMs = 0ull;
    };

    Cell m_cells[kTeamSlots][kTableSize]{};

    static void PosToGrid(const float pos[3], int32_t& outGx, int32_t& outGy, int32_t& outGz) noexcept;
    static uint32_t HashCell(int32_t gx, int32_t gy, int32_t gz) noexcept;
    static float DecayHalfLife(float val, uint64_t ageMs, float halfLifeSec) noexcept;

    Cell* FindOrAllocCell(uint32_t team, int32_t gx, int32_t gy, int32_t gz, uint64_t nowMs) noexcept;
    const Cell* FindCell(uint32_t team, int32_t gx, int32_t gy, int32_t gz) const noexcept;
    float EvaluateCellDanger(const Cell& c, uint64_t nowMs) const noexcept;
};

void ComputeFlankAnchor(uint32_t team,
                        const float origin[3],
                        const float target[3],
                        float lateralDistM,
                        int sideSign,
                        const DangerGrid& grid,
                        uint64_t nowMs,
                        float outAnchor[3]) noexcept;

// Computes a wide egress/approach transit waypoint (LEFT=-1, CENTER=0, RIGHT=+1)
// balancing death/camper corridor heat against teammate lane crowding and respawn salt.
int8_t ComputeSafeLaneWaypoint(uint32_t team,
                               const float origin[3],
                               const float dest[3],
                               uint32_t botSlot,
                               uint32_t laneSalt,
                               int8_t preferredLane,
                               const uint32_t usedLaneCounts[3],
                               bool hasCamperPos,
                               const float camperPos[3],
                               const DangerGrid& grid,
                               uint64_t nowMs,
                               float outWaypoint[3]) noexcept;

} // namespace Nav
