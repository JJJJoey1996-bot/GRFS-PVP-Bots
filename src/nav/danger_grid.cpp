#include "nav/danger_grid.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Nav {
namespace {

constexpr float kDeathHalfLifeSec = 45.0f;
constexpr float kDamageHalfLifeSec = 25.0f;
constexpr float kPresenceHalfLifeSec = 15.0f;

constexpr float kDeathWeight = 2.40f;
constexpr float kDamageWeight = 0.75f;
constexpr float kPresenceWeight = 0.85f;

float Dist2DPointToSegment(const float pt[3], const float a[3], const float b[3]) noexcept {
    const float abx = b[0] - a[0];
    const float aby = b[1] - a[1];
    const float ab2 = abx * abx + aby * aby;
    if (ab2 < 1e-4f) {
        const float dx = pt[0] - a[0];
        const float dy = pt[1] - a[1];
        return std::sqrt(dx * dx + dy * dy);
    }
    const float apx = pt[0] - a[0];
    const float apy = pt[1] - a[1];
    const float t = std::clamp((apx * abx + apy * aby) / ab2, 0.0f, 1.0f);
    const float cx = a[0] + abx * t;
    const float cy = a[1] + aby * t;
    const float dx = pt[0] - cx;
    const float dy = pt[1] - cy;
    return std::sqrt(dx * dx + dy * dy);
}

} // namespace

DangerGrid::DangerGrid() noexcept {
    Reset();
}

void DangerGrid::Reset() noexcept {
    std::memset(m_cells, 0, sizeof(m_cells));
}

void DangerGrid::PosToGrid(const float pos[3], int32_t& outGx, int32_t& outGy, int32_t& outGz) noexcept {
    outGx = static_cast<int32_t>(std::floor(pos[0] / kCellSizeM));
    outGy = static_cast<int32_t>(std::floor(pos[1] / kCellSizeM));
    outGz = static_cast<int32_t>(std::floor(pos[2] / 3.5f));
}

uint32_t DangerGrid::HashCell(int32_t gx, int32_t gy, int32_t gz) noexcept {
    uint32_t h = static_cast<uint32_t>(gx) * 73856093u;
    h ^= static_cast<uint32_t>(gy) * 19349663u;
    h ^= static_cast<uint32_t>(gz) * 83492791u;
    return h % static_cast<uint32_t>(kTableSize);
}

float DangerGrid::DecayHalfLife(float val, uint64_t ageMs, float halfLifeSec) noexcept {
    if (val <= 0.0001f || halfLifeSec <= 0.01f) return 0.0f;
    const float ageSec = static_cast<float>(ageMs) * 0.001f;
    if (ageSec <= 0.0f) return val;
    if (ageSec > halfLifeSec * 6.0f) return 0.0f;
    return val * std::pow(0.5f, ageSec / halfLifeSec);
}

float DangerGrid::EvaluateCellDanger(const Cell& c, uint64_t nowMs) const noexcept {
    if (!c.occupied) return 0.0f;
    const uint64_t deathAge = (nowMs >= c.deathUpdatedMs) ? (nowMs - c.deathUpdatedMs) : 0ull;
    const uint64_t dmgAge = (nowMs >= c.damageUpdatedMs) ? (nowMs - c.damageUpdatedMs) : 0ull;
    const uint64_t presAge = (nowMs >= c.presenceUpdatedMs) ? (nowMs - c.presenceUpdatedMs) : 0ull;

    const float dHeat = DecayHalfLife(c.deathHeat, deathAge, kDeathHalfLifeSec);
    const float gHeat = DecayHalfLife(c.damageHeat, dmgAge, kDamageHalfLifeSec);
    const float pHeat = DecayHalfLife(c.presenceHeat, presAge, kPresenceHalfLifeSec);
    return dHeat * kDeathWeight + gHeat * kDamageWeight + pHeat * kPresenceWeight;
}

DangerGrid::Cell* DangerGrid::FindOrAllocCell(uint32_t team, int32_t gx, int32_t gy, int32_t gz, uint64_t nowMs) noexcept {
    if (team >= kTeamSlots) return nullptr;
    const uint32_t startIdx = HashCell(gx, gy, gz);

    size_t staleSlot = kTableSize;
    float lowestDanger = 1e9f;
    size_t coldestSlot = startIdx;

    for (size_t probe = 0u; probe < kTableSize; ++probe) {
        const size_t idx = (startIdx + probe) % kTableSize;
        Cell& c = m_cells[team][idx];
        if (!c.occupied) {
            c.occupied = true;
            c.gx = gx;
            c.gy = gy;
            c.gz = gz;
            c.deathHeat = 0.0f;
            c.damageHeat = 0.0f;
            c.presenceHeat = 0.0f;
            c.deathUpdatedMs = nowMs;
            c.damageUpdatedMs = nowMs;
            c.presenceUpdatedMs = nowMs;
            return &c;
        }
        if (c.gx == gx && c.gy == gy && c.gz == gz) {
            return &c;
        }
        const float d = EvaluateCellDanger(c, nowMs);
        if (d <= 0.005f && staleSlot == kTableSize) {
            staleSlot = idx;
        }
        if (d < lowestDanger) {
            lowestDanger = d;
            coldestSlot = idx;
        }
    }

    const size_t evictIdx = (staleSlot != kTableSize) ? staleSlot : coldestSlot;
    Cell& evict = m_cells[team][evictIdx];
    evict.occupied = true;
    evict.gx = gx;
    evict.gy = gy;
    evict.gz = gz;
    evict.deathHeat = 0.0f;
    evict.damageHeat = 0.0f;
    evict.presenceHeat = 0.0f;
    evict.deathUpdatedMs = nowMs;
    evict.damageUpdatedMs = nowMs;
    evict.presenceUpdatedMs = nowMs;
    return &evict;
}

const DangerGrid::Cell* DangerGrid::FindCell(uint32_t team, int32_t gx, int32_t gy, int32_t gz) const noexcept {
    if (team >= kTeamSlots) return nullptr;
    const uint32_t startIdx = HashCell(gx, gy, gz);
    for (size_t probe = 0u; probe < 24u; ++probe) {
        const size_t idx = (startIdx + probe) % kTableSize;
        const Cell& c = m_cells[team][idx];
        if (!c.occupied) return nullptr;
        if (c.gx == gx && c.gy == gy && c.gz == gz) return &c;
    }
    return nullptr;
}

void DangerGrid::RecordDeath(uint32_t team, const float pos[3], uint64_t nowMs) noexcept {
    if (!pos || (team != 1u && team != 2u)) return;
    int32_t gx = 0, gy = 0, gz = 0;
    PosToGrid(pos, gx, gy, gz);
    if (Cell* c = FindOrAllocCell(team, gx, gy, gz, nowMs)) {
        const uint64_t age = (nowMs >= c->deathUpdatedMs) ? (nowMs - c->deathUpdatedMs) : 0ull;
        c->deathHeat = std::min(6.0f, DecayHalfLife(c->deathHeat, age, kDeathHalfLifeSec) + 1.0f);
        c->deathUpdatedMs = nowMs;
    }
}

void DangerGrid::RecordDamage(uint32_t team, const float pos[3], float dmg, uint64_t nowMs) noexcept {
    if (!pos || (team != 1u && team != 2u) || dmg <= 0.0f) return;
    int32_t gx = 0, gy = 0, gz = 0;
    PosToGrid(pos, gx, gy, gz);
    if (Cell* c = FindOrAllocCell(team, gx, gy, gz, nowMs)) {
        const uint64_t age = (nowMs >= c->damageUpdatedMs) ? (nowMs - c->damageUpdatedMs) : 0ull;
        const float add = std::clamp(dmg / 50.0f, 0.15f, 1.5f);
        c->damageHeat = std::min(5.0f, DecayHalfLife(c->damageHeat, age, kDamageHalfLifeSec) + add);
        c->damageUpdatedMs = nowMs;
    }
}

void DangerGrid::RecordEnemySighting(uint32_t observerTeam, const float enemyPos[3], uint64_t nowMs) noexcept {
    if (!enemyPos || (observerTeam != 1u && observerTeam != 2u)) return;
    int32_t gx = 0, gy = 0, gz = 0;
    PosToGrid(enemyPos, gx, gy, gz);
    if (Cell* c = FindOrAllocCell(observerTeam, gx, gy, gz, nowMs)) {
        const uint64_t age = (nowMs >= c->presenceUpdatedMs) ? (nowMs - c->presenceUpdatedMs) : 0ull;
        if (age < 400ull && c->presenceHeat > 0.25f) return; // rate-limit per-tick sighting bumps
        c->presenceHeat = std::min(3.0f, DecayHalfLife(c->presenceHeat, age, kPresenceHalfLifeSec) + 0.45f);
        c->presenceUpdatedMs = nowMs;
    }
}

float DangerGrid::SampleDanger(uint32_t team, const float pos[3], uint64_t nowMs) const noexcept {
    if (!pos || (team != 1u && team != 2u)) return 0.0f;
    int32_t cx = 0, cy = 0, cz = 0;
    PosToGrid(pos, cx, cy, cz);

    // Sample 3x3 horizontal neighborhood (4m center + 0.45m orthogonal neighbors)
    float total = 0.0f;
    for (int32_t ox = -1; ox <= 1; ++ox) {
        for (int32_t oy = -1; oy <= 1; ++oy) {
            const Cell* c = FindCell(team, cx + ox, cy + oy, cz);
            if (!c) continue;
            const float weight = (ox == 0 && oy == 0) ? 1.0f : ((ox == 0 || oy == 0) ? 0.45f : 0.25f);
            total += EvaluateCellDanger(*c, nowMs) * weight;
        }
    }
    return total;
}

float DangerGrid::SampleCorridorDanger(uint32_t team,
                                       const float fromPos[3],
                                       const float toPos[3],
                                       uint64_t nowMs) const noexcept {
    if (!fromPos || !toPos || (team != 1u && team != 2u)) return 0.0f;
    float sum = 0.0f;
    constexpr int kSamples = 5;
    for (int s = 1; s <= kSamples; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(kSamples);
        const float pt[3]{
            fromPos[0] + (toPos[0] - fromPos[0]) * t,
            fromPos[1] + (toPos[1] - fromPos[1]) * t,
            fromPos[2] + (toPos[2] - fromPos[2]) * t
        };
        sum += SampleDanger(team, pt, nowMs);
    }
    return sum / static_cast<float>(kSamples);
}

float DangerGrid::SampleCorridorDangerWide(uint32_t team,
                                           const float fromPos[3],
                                           const float toPos[3],
                                           uint64_t nowMs) const noexcept {
    if (!fromPos || !toPos || (team != 1u && team != 2u)) return 0.0f;
    const float dx = toPos[0] - fromPos[0];
    const float dy = toPos[1] - fromPos[1];
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float rightX = (dist > 0.1f) ? (-dy / dist) : 1.0f;
    const float rightY = (dist > 0.1f) ? (dx / dist) : 0.0f;
    constexpr float kLateralWidthM = 5.5f;
    constexpr int kSamples = 7;

    float sum = 0.0f;
    float peak = 0.0f;
    for (int s = 1; s <= kSamples; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(kSamples);
        const float cx = fromPos[0] + dx * t;
        const float cy = fromPos[1] + dy * t;
        const float cz = fromPos[2] + (toPos[2] - fromPos[2]) * t;
        const float centerPt[3]{ cx, cy, cz };
        const float leftPt[3]{ cx - rightX * kLateralWidthM, cy - rightY * kLateralWidthM, cz };
        const float rightPt[3]{ cx + rightX * kLateralWidthM, cy + rightY * kLateralWidthM, cz };

        const float centerDanger = SampleDanger(team, centerPt, nowMs);
        const float sideDanger = (std::max)(SampleDanger(team, leftPt, nowMs),
                                            SampleDanger(team, rightPt, nowMs));
        const float sampleVal = centerDanger + sideDanger * 0.5f;
        sum += sampleVal;
        if (sampleVal > peak) peak = sampleVal;
    }
    return (sum / static_cast<float>(kSamples)) + peak * 0.65f;
}

void ComputeFlankAnchor(uint32_t team,
                        const float origin[3],
                        const float target[3],
                        float lateralDistM,
                        int sideSign,
                        const DangerGrid& grid,
                        uint64_t nowMs,
                        float outAnchor[3]) noexcept {
    const float dx = target[0] - origin[0];
    const float dy = target[1] - origin[1];
    const float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 1.0f) {
        outAnchor[0] = target[0];
        outAnchor[1] = target[1];
        outAnchor[2] = target[2];
        return;
    }

    const float fwdX = dx / dist;
    const float fwdY = dy / dist;
    const float rightX = -fwdY;
    const float rightY = fwdX;
    const float advanceFrac = (sideSign != 0) ? 0.65f : 0.60f;
    const float basePt[3]{
        origin[0] + dx * advanceFrac,
        origin[1] + dy * advanceFrac,
        origin[2] + (target[2] - origin[2]) * advanceFrac
    };

    const float lat = std::max(2.0f, lateralDistM);
    const float candPos[2][3]{
        { basePt[0] + rightX * lat, basePt[1] + rightY * lat, basePt[2] },
        { basePt[0] - rightX * lat, basePt[1] - rightY * lat, basePt[2] }
    };

    int chosen = (sideSign < 0) ? 1 : 0;
    if (sideSign == 0) {
        const float d0 = grid.SampleCorridorDanger(team, origin, candPos[0], nowMs);
        const float d1 = grid.SampleCorridorDanger(team, origin, candPos[1], nowMs);
        chosen = (d1 + 0.05f < d0) ? 1 : 0;
    } else {
        const int alt = 1 - chosen;
        const float dPref = grid.SampleCorridorDanger(team, origin, candPos[chosen], nowMs);
        const float dAlt = grid.SampleCorridorDanger(team, origin, candPos[alt], nowMs);
        if (dPref > dAlt + 1.25f) {
            chosen = alt;
        }
    }

    outAnchor[0] = candPos[chosen][0];
    outAnchor[1] = candPos[chosen][1];
    outAnchor[2] = candPos[chosen][2];
}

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
                               float outWaypoint[3]) noexcept {
    if (!origin || !dest || !outWaypoint) return 0;
    const float dx = dest[0] - origin[0];
    const float dy = dest[1] - origin[1];
    const float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 4.0f || (team != 1u && team != 2u)) {
        outWaypoint[0] = dest[0];
        outWaypoint[1] = dest[1];
        outWaypoint[2] = dest[2];
        return 0;
    }

    const float fwdX = dx / dist;
    const float fwdY = dy / dist;
    const float rightX = -fwdY;
    const float rightY = fwdX;

    const float fwdDist = (dist >= 55.0f)
        ? std::clamp(dist * 0.40f, 22.0f, 44.0f)
        : (dist * 0.45f);
    const float fwdFrac = std::clamp(fwdDist / dist, 0.20f, 0.65f);
    const float basePt[3]{
        origin[0] + fwdX * fwdDist,
        origin[1] + fwdY * fwdDist,
        origin[2] + (dest[2] - origin[2]) * fwdFrac
    };
    const float lat = std::clamp(dist * 0.34f, 16.0f, 32.0f);

    static constexpr int8_t kLaneSigns[3]{ -1, 0, 1 };
    const uint32_t seedLaneIdx = (botSlot + laneSalt) % 3u;

    int bestLaneIdx = 1;
    float bestCost = 1e9f;
    float bestWp[3]{ basePt[0], basePt[1], basePt[2] };

    for (int laneIdx = 0; laneIdx < 3; ++laneIdx) {
        const float side = static_cast<float>(kLaneSigns[laneIdx]);
        const float wp[3]{
            basePt[0] + rightX * lat * side,
            basePt[1] + rightY * lat * side,
            basePt[2]
        };

        const float d1 = grid.SampleCorridorDangerWide(team, origin, wp, nowMs);
        const float d2 = grid.SampleCorridorDangerWide(team, wp, dest, nowMs);
        const float corridorDanger = d1 * 1.60f + d2 * 0.85f;
        const float crowding = usedLaneCounts ? (static_cast<float>(usedLaneCounts[laneIdx]) * 0.45f) : 0.0f;

        float camperPenalty = 0.0f;
        if (hasCamperPos && camperPos) {
            const float seg1Dist = Dist2DPointToSegment(camperPos, origin, wp);
            const float wpDx = camperPos[0] - wp[0];
            const float wpDy = camperPos[1] - wp[1];
            const float wpDist = std::sqrt(wpDx * wpDx + wpDy * wpDy);
            const float minEgressCamperDist = (std::min)(seg1Dist, wpDist);
            if (minEgressCamperDist < 26.0f) {
                camperPenalty = (26.0f - minEgressCamperDist) * 0.35f + 3.0f;
            }
        }

        float diversityBias = 0.0f;
        if (static_cast<uint32_t>(laneIdx) == seedLaneIdx) {
            diversityBias -= 0.35f;
        }
        if ((preferredLane == -1 || preferredLane == 0 || preferredLane == 1) &&
            kLaneSigns[laneIdx] == preferredLane && corridorDanger < 0.8f) {
            diversityBias -= 0.25f;
        }

        const float cost = corridorDanger + crowding + camperPenalty + diversityBias;
        if (cost < bestCost) {
            bestCost = cost;
            bestLaneIdx = laneIdx;
            bestWp[0] = wp[0];
            bestWp[1] = wp[1];
            bestWp[2] = wp[2];
        }
    }

    outWaypoint[0] = bestWp[0];
    outWaypoint[1] = bestWp[1];
    outWaypoint[2] = bestWp[2];
    return kLaneSigns[bestLaneIdx];
}

} // namespace Nav
