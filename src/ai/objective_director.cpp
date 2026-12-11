#include "ai/objective_director.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Ai {
namespace {

float Dist2D(const float a[3], const float b[3]) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    return std::sqrt(dx * dx + dy * dy);
}

void CopyPos(float dst[3], const float src[3]) noexcept {
    dst[0] = src[0];
    dst[1] = src[1];
    dst[2] = src[2];
}

void ComputeNormalized2D(const float from[3], const float to[3], float outDir[2]) noexcept {
    const float dx = to[0] - from[0];
    const float dy = to[1] - from[1];
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1e-4f) {
        outDir[0] = dx / len;
        outDir[1] = dy / len;
    } else {
        outDir[0] = 1.0f;
        outDir[1] = 0.0f;
    }
}

void ComputeMidfieldCenter(const TeamDirectorInput& in, const float fallback[3], float outMid[3]) noexcept {
    if (in.obj.myObjValid && (!in.obj.myObjNearOwnSpawn || in.obj.myObjHasTerminal)) {
        CopyPos(outMid, in.obj.myObjPos);
        return;
    }
    if (in.ownBaseValid && in.enemyBaseValid) {
        outMid[0] = 0.5f * (in.ownBaseCenter[0] + in.enemyBaseCenter[0]);
        outMid[1] = 0.5f * (in.ownBaseCenter[1] + in.enemyBaseCenter[1]);
        outMid[2] = 0.5f * (in.ownBaseCenter[2] + in.enemyBaseCenter[2]);
        return;
    }
    CopyPos(outMid, fallback);
}

uint64_t HashObjectiveState(const TeamDirectorInput& in) noexcept {
    uint64_t h = static_cast<uint64_t>(in.obj.mode) ^
                 (static_cast<uint64_t>(in.obj.myObjValid ? 1u : 0u) << 3) ^
                 (static_cast<uint64_t>(in.obj.myObjLocked ? 1u : 0u) << 4) ^
                 (static_cast<uint64_t>(in.obj.myObjHasTerminal ? 1u : 0u) << 5) ^
                 (static_cast<uint64_t>(in.obj.humanOwnsTerminal ? 1u : 0u) << 6) ^
                 (static_cast<uint64_t>(in.teamUnderPressure ? 1u : 0u) << 7);
    if (in.obj.myObjValid) {
        const int32_t qx = static_cast<int32_t>(std::floor(in.obj.myObjPos[0] * 0.5f));
        const int32_t qy = static_cast<int32_t>(std::floor(in.obj.myObjPos[1] * 0.5f));
        h ^= (static_cast<uint64_t>(static_cast<uint32_t>(qx)) << 16);
        h ^= (static_cast<uint64_t>(static_cast<uint32_t>(qy)) << 36);
    }
    return h;
}

} // namespace

const char* SquadRoleName(SquadRole role) noexcept {
    switch (role) {
        case SquadRole::ObjectiveBreacher: return "Breacher";
        case SquadRole::ObjectiveEscort:   return "Escort";
        case SquadRole::FlankInterceptor:  return "Flank";
        case SquadRole::MidfieldOverwatch: return "Overwatch";
        case SquadRole::CounterPush:       return "CounterPush";
        default:                           return "Unknown";
    }
}

void TeamObjectiveDirector::Reset() noexcept {
    std::memset(m_assignments, 0, sizeof(m_assignments));
    for (auto& a : m_assignments) {
        a.leaderSlot = -1;
    }
    m_lastPlanMs = 0ull;
    m_lastAliveMask = 0u;
    m_lastObjSig = 0ull;
    m_breacherSlot = -1;
    m_goalRevision = 1u;
    std::memset(m_slotLifeSalt, 0, sizeof(m_slotLifeSalt));
    std::memset(m_slotLastLane, 0, sizeof(m_slotLastLane));
}

const RoleAssignment& TeamObjectiveDirector::GetAssignment(size_t slotIdx) const noexcept {
    static const RoleAssignment kEmpty{};
    if (slotIdx >= kMaxDirectorSlots) return kEmpty;
    return m_assignments[slotIdx];
}

void TeamObjectiveDirector::Update(const TeamDirectorInput& in) noexcept {
    if (!in.members || in.memberCount == 0u) return;

    uint32_t aliveMask = 0u;
    size_t aliveIndices[kMaxDirectorSlots]{};
    size_t aliveCount = 0u;

    for (size_t i = 0u; i < in.memberCount && i < kMaxDirectorSlots; ++i) {
        const auto& m = in.members[i];
        if (!m.valid || !m.alive || m.slotIdx >= kMaxDirectorSlots) continue;
        aliveMask |= (1u << m.slotIdx);
        aliveIndices[aliveCount++] = i;
    }

    const uint64_t objSig = HashObjectiveState(in);
    const bool rosterChanged = (aliveMask != m_lastAliveMask);
    const bool objChanged = (objSig != m_lastObjSig);
    const bool intervalElapsed = (m_lastPlanMs == 0ull) || (in.nowMs >= m_lastPlanMs && (in.nowMs - m_lastPlanMs) >= 350ull);

    if (!rosterChanged && !objChanged && !intervalElapsed) {
        return;
    }

    const uint32_t prevAliveMask = m_lastAliveMask;
    RoleAssignment prevAssignments[kMaxDirectorSlots]{};
    std::memcpy(prevAssignments, m_assignments, sizeof(prevAssignments));

    m_lastPlanMs = in.nowMs;
    m_lastAliveMask = aliveMask;
    m_lastObjSig = objSig;
    if (objChanged) {
        ++m_goalRevision;
    }

    for (size_t s = 0u; s < kMaxDirectorSlots; ++s) {
        const uint32_t bit = (1u << s);
        if ((aliveMask & bit) != 0u && (prevAliveMask & bit) == 0u) {
            ++m_slotLifeSalt[s];
            m_slotLastLane[s] = 0;
        }
        if ((aliveMask & bit) == 0u) {
            m_assignments[s] = RoleAssignment{};
            m_assignments[s].leaderSlot = -1;
        }
    }
    if (aliveCount == 0u) {
        m_breacherSlot = -1;
        return;
    }

    // Determine primary tactical focal point and enemy threat vector
    float midfield[3]{};
    ComputeMidfieldCenter(in, in.members[aliveIndices[0]].pos, midfield);

    float threatOrigin[3]{ midfield[0], midfield[1], midfield[2] };
    if (in.hasCamperPos) {
        CopyPos(threatOrigin, in.camperPos);
    } else if (in.enemyBaseValid) {
        CopyPos(threatOrigin, in.enemyBaseCenter);
    } else if (in.obj.enemyObjValid) {
        CopyPos(threatOrigin, in.obj.enemyObjPos);
    }

    float ownOrigin[3]{ midfield[0], midfield[1], midfield[2] };
    if (in.ownBaseValid) {
        CopyPos(ownOrigin, in.ownBaseCenter);
    } else {
        CopyPos(ownOrigin, in.members[aliveIndices[0]].pos);
    }

    float toThreatDir[2]{};
    ComputeNormalized2D(midfield, threatOrigin, toThreatDir);
    const float perpRight[2]{ -toThreatDir[1], toThreatDir[0] };

    // 1. Breacher assignment (Questing Bots single-slot cap with hysteresis)
    const bool needBreacher =
        in.obj.myObjValid && in.obj.myObjHasTerminal && !in.obj.myObjLocked && !in.obj.humanOwnsTerminal;

    int chosenBreacher = -1;
    if (needBreacher) {
        if (in.preferredHackerSlot >= 0 &&
            static_cast<uint32_t>(in.preferredHackerSlot) < kMaxDirectorSlots &&
            (aliveMask & (1u << static_cast<uint32_t>(in.preferredHackerSlot))) != 0u) {
            chosenBreacher = in.preferredHackerSlot;
        } else {
            float bestScore = 1e9f;
            for (size_t k = 0u; k < aliveCount; ++k) {
                const auto& m = in.members[aliveIndices[k]];
                const float dObj = Dist2D(m.pos, in.obj.myObjPos);
                float sc = dObj;
                if (dObj < 7.5f) {
                    sc -= 14.0f; // strong proximity handoff when standing right next to free terminal
                    if (m.classId == 2u) sc -= 4.0f;
                } else if (m.classId == 2u) {
                    sc -= 8.0f;
                }
                if (m.isInteracting) sc -= 18.0f;
                if (static_cast<int>(m.slotIdx) == m_breacherSlot) sc -= 4.0f; // gentle hysteresis
                if (sc < bestScore) {
                    bestScore = sc;
                    chosenBreacher = static_cast<int>(m.slotIdx);
                }
            }
        }
    }
    m_breacherSlot = chosenBreacher;

    auto findMemberPos = [&](uint32_t slotIdx, float outPos[3]) {
        for (size_t k = 0u; k < aliveCount; ++k) {
            if (in.members[aliveIndices[k]].slotIdx == slotIdx) {
                CopyPos(outPos, in.members[aliveIndices[k]].pos);
                return;
            }
        }
        CopyPos(outPos, midfield);
    };

    uint32_t usedLaneCounts[3]{};
    auto assignTransitForRole = [&](uint32_t slot, const float botPos[3], RoleAssignment& ra) {
        ra.hasTransitWaypoint = false;
        ra.assignedLane = 0;
        ra.transitWaypointPos[0] = ra.transitWaypointPos[1] = ra.transitWaypointPos[2] = 0.0f;

        if (!in.dangerGrid || Dist2D(botPos, ra.macroGoalPos) <= 34.0f) {
            return;
        }

        float newWp[3]{};
        const int8_t newLane = Nav::ComputeSafeLaneWaypoint(
            in.team, botPos, ra.macroGoalPos, slot, m_slotLifeSalt[slot], m_slotLastLane[slot],
            usedLaneCounts, in.hasCamperPos, in.camperPos, *in.dangerGrid, in.nowMs, newWp);

        const RoleAssignment& prevRa = prevAssignments[slot];
        const bool keepCandidate =
            prevRa.valid && prevRa.hasTransitWaypoint && !objChanged &&
            (prevRa.goalRevision == ra.goalRevision) &&
            (Dist2D(botPos, prevRa.transitWaypointPos) < 28.0f);

        bool usePrev = false;
        if (keepCandidate) {
            const float prevDanger =
                in.dangerGrid->SampleCorridorDangerWide(in.team, botPos, prevRa.transitWaypointPos, in.nowMs) +
                in.dangerGrid->SampleCorridorDangerWide(in.team, prevRa.transitWaypointPos, ra.macroGoalPos, in.nowMs);
            const float newDanger =
                in.dangerGrid->SampleCorridorDangerWide(in.team, botPos, newWp, in.nowMs) +
                in.dangerGrid->SampleCorridorDangerWide(in.team, newWp, ra.macroGoalPos, in.nowMs);
            if (prevDanger <= newDanger + 1.4f) {
                usePrev = true;
            }
        }

        if (usePrev) {
            ra.hasTransitWaypoint = true;
            ra.assignedLane = prevRa.assignedLane;
            CopyPos(ra.transitWaypointPos, prevRa.transitWaypointPos);
        } else {
            ra.hasTransitWaypoint = true;
            ra.assignedLane = newLane;
            CopyPos(ra.transitWaypointPos, newWp);
        }

        const int laneBucket = std::clamp(static_cast<int>(ra.assignedLane) + 1, 0, 2);
        ++usedLaneCounts[laneBucket];
        m_slotLastLane[slot] = ra.assignedLane;
    };

    // Collect non-breacher slots
    uint32_t freeSlots[kMaxDirectorSlots]{};
    size_t freeCount = 0u;
    for (size_t k = 0u; k < aliveCount; ++k) {
        const auto& m = in.members[aliveIndices[k]];
        if (static_cast<int>(m.slotIdx) == chosenBreacher) {
            RoleAssignment& ra = m_assignments[m.slotIdx];
            ra.valid = true;
            ra.role = SquadRole::ObjectiveBreacher;
            ra.leaderSlot = -1;
            CopyPos(ra.macroGoalPos, in.obj.myObjPos);
            // Secondary goal if objective is temporarily hot: nearby forward cover perimeter
            ra.secondaryGoalPos[0] = in.obj.myObjPos[0] - toThreatDir[0] * 5.5f + perpRight[0] * 4.0f;
            ra.secondaryGoalPos[1] = in.obj.myObjPos[1] - toThreatDir[1] * 5.5f + perpRight[1] * 4.0f;
            ra.secondaryGoalPos[2] = in.obj.myObjPos[2];
            CopyPos(ra.expectedThreatAnchor, threatOrigin);
            ra.goalRevision = m_goalRevision;
            assignTransitForRole(m.slotIdx, m.pos, ra);
        } else {
            freeSlots[freeCount++] = m.slotIdx;
        }
    }

    if (freeCount == 0u) return;

    // Role budget caps (adapts seamlessly to 3v3 [2-3 bots] and 6v6 [5-6 bots])
    const bool useObjectiveRoles = in.obj.myObjValid && (!in.obj.myObjNearOwnSpawn || in.obj.myObjHasTerminal);
    const size_t maxEscorts = useObjectiveRoles
        ? ((freeCount >= 4u) ? 2u : 1u)
        : 0u;

    size_t escortsAssigned = 0u;
    int primaryFlankLeaderSlot = -1;
    int counterLeaderSlot = -1;
    size_t flankIdx = 0u;
    size_t overwatchIdx = 0u;

    for (size_t f = 0u; f < freeCount; ++f) {
        const uint32_t slot = freeSlots[f];
        float botPos[3]{};
        findMemberPos(slot, botPos);

        RoleAssignment& ra = m_assignments[slot];
        ra.valid = true;
        ra.leaderSlot = -1;
        ra.goalRevision = m_goalRevision;
        CopyPos(ra.expectedThreatAnchor, threatOrigin);

        // CounterPush overrides idle midfield roles when team is getting spawn-camped
        if (in.teamUnderPressure && (f >= maxEscorts || !useObjectiveRoles)) {
            ra.role = SquadRole::CounterPush;
            const float targetPt[3]{
                in.hasCamperPos ? in.camperPos[0] : midfield[0],
                in.hasCamperPos ? in.camperPos[1] : midfield[1],
                in.hasCamperPos ? in.camperPos[2] : midfield[2]
            };
            const int sideSign = ((f & 1u) == 0u) ? 1 : -1;
            const float* pushOrigin = (in.ownBaseValid && Dist2D(botPos, in.ownBaseCenter) < 35.0f)
                ? in.ownBaseCenter : botPos;
            if (in.dangerGrid) {
                Nav::ComputeFlankAnchor(in.team, pushOrigin, targetPt, 24.0f, sideSign, *in.dangerGrid, in.nowMs, ra.macroGoalPos);
            } else {
                ra.macroGoalPos[0] = targetPt[0] + perpRight[0] * static_cast<float>(sideSign) * 18.0f;
                ra.macroGoalPos[1] = targetPt[1] + perpRight[1] * static_cast<float>(sideSign) * 18.0f;
                ra.macroGoalPos[2] = targetPt[2];
            }
            CopyPos(ra.secondaryGoalPos, targetPt);
            CopyPos(ra.expectedThreatAnchor, targetPt);

            if (counterLeaderSlot < 0) {
                counterLeaderSlot = static_cast<int>(slot);
            } else if (freeCount >= 3u) {
                ra.leaderSlot = counterLeaderSlot;
            }
            assignTransitForRole(slot, botPos, ra);
            continue;
        }

        if (escortsAssigned < maxEscorts) {
            ra.role = SquadRole::ObjectiveEscort;
            const float sideSign = (escortsAssigned == 0u) ? 1.0f : -1.0f;
            const float forwardOffset = in.obj.myObjLocked ? 7.5f : 5.5f;
            const float lateralOffset = (maxEscorts == 1u) ? 4.5f : 6.5f;

            ra.macroGoalPos[0] = in.obj.myObjPos[0] + toThreatDir[0] * forwardOffset + perpRight[0] * sideSign * lateralOffset;
            ra.macroGoalPos[1] = in.obj.myObjPos[1] + toThreatDir[1] * forwardOffset + perpRight[1] * sideSign * lateralOffset;
            ra.macroGoalPos[2] = in.obj.myObjPos[2];

            // Secondary patrol sector: hold deeper along the same flank instead of crossing back and forth
            ra.secondaryGoalPos[0] = in.obj.myObjPos[0] + toThreatDir[0] * (forwardOffset + 3.5f) + perpRight[0] * sideSign * (lateralOffset + 2.0f);
            ra.secondaryGoalPos[1] = in.obj.myObjPos[1] + toThreatDir[1] * (forwardOffset + 3.5f) + perpRight[1] * sideSign * (lateralOffset + 2.0f);
            ra.secondaryGoalPos[2] = in.obj.myObjPos[2];

            ++escortsAssigned;
            assignTransitForRole(slot, botPos, ra);
            continue;
        }

        // Remaining bots split cleanly between FlankInterceptor (with Leader+Wingman pairing) and MidfieldOverwatch
        const bool assignFlank = ((flankIdx <= overwatchIdx) || !useObjectiveRoles);
        if (assignFlank) {
            ra.role = SquadRole::FlankInterceptor;
            const int sideSign = ((flankIdx % 2u) == 0u) ? 1 : -1;
            const float flankTarget[3]{
                useObjectiveRoles
                    ? ((in.obj.enemyObjValid && in.obj.splitObjectives) ? in.obj.enemyObjPos[0] : in.obj.myObjPos[0])
                    : midfield[0],
                useObjectiveRoles
                    ? ((in.obj.enemyObjValid && in.obj.splitObjectives) ? in.obj.enemyObjPos[1] : in.obj.myObjPos[1])
                    : midfield[1],
                useObjectiveRoles
                    ? ((in.obj.enemyObjValid && in.obj.splitObjectives) ? in.obj.enemyObjPos[2] : in.obj.myObjPos[2])
                    : midfield[2]
            };
            const float lat = useObjectiveRoles ? 8.5f : 9.5f;

            if (in.dangerGrid) {
                Nav::ComputeFlankAnchor(in.team, ownOrigin, flankTarget, lat, sideSign, *in.dangerGrid, in.nowMs, ra.macroGoalPos);
            } else {
                ra.macroGoalPos[0] = flankTarget[0] + perpRight[0] * static_cast<float>(sideSign) * lat;
                ra.macroGoalPos[1] = flankTarget[1] + perpRight[1] * static_cast<float>(sideSign) * lat;
                ra.macroGoalPos[2] = flankTarget[2];
            }
            // Phase 2 of flank: press closer toward enemy approach / threat flank without straying far from objective
            ra.secondaryGoalPos[0] = flankTarget[0] + toThreatDir[0] * 7.0f + perpRight[0] * static_cast<float>(sideSign) * 6.5f;
            ra.secondaryGoalPos[1] = flankTarget[1] + toThreatDir[1] * 7.0f + perpRight[1] * static_cast<float>(sideSign) * 6.5f;
            ra.secondaryGoalPos[2] = flankTarget[2];

            if (primaryFlankLeaderSlot < 0) {
                primaryFlankLeaderSlot = static_cast<int>(slot);
            } else if (freeCount >= 4u && flankIdx == 1u) {
                // In 5v5/6v6, pair a wingman with the primary flanker; in 3v3 keep them independent lane controllers
                ra.leaderSlot = primaryFlankLeaderSlot;
            }
            ++flankIdx;
            assignTransitForRole(slot, botPos, ra);
        } else {
            ra.role = SquadRole::MidfieldOverwatch;
            const float sideSign = ((overwatchIdx % 2u) == 0u) ? -1.0f : 1.0f;
            const float* anchorBase = useObjectiveRoles ? in.obj.myObjPos : midfield;
            ra.macroGoalPos[0] = anchorBase[0] - toThreatDir[0] * 6.5f + perpRight[0] * sideSign * 6.5f;
            ra.macroGoalPos[1] = anchorBase[1] - toThreatDir[1] * 6.5f + perpRight[1] * sideSign * 6.5f;
            ra.macroGoalPos[2] = anchorBase[2];

            ra.secondaryGoalPos[0] = anchorBase[0] + toThreatDir[0] * 4.0f - perpRight[0] * sideSign * 5.5f;
            ra.secondaryGoalPos[1] = anchorBase[1] + toThreatDir[1] * 4.0f - perpRight[1] * sideSign * 5.5f;
            ra.secondaryGoalPos[2] = anchorBase[2];
            ++overwatchIdx;
            assignTransitForRole(slot, botPos, ra);
        }
    }
}

} // namespace Ai
