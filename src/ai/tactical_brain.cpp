#include "ai/tactical_brain.hpp"

#include <algorithm>
#include <cmath>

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

void ComputeSectorLookDir(const float from[3],
                          const float threatAnchor[3],
                          uint64_t nowMs,
                          uint32_t botSlot,
                          float outDir[3]) noexcept {
    const float dx = threatAnchor[0] - from[0];
    const float dy = threatAnchor[1] - from[1];
    const float dz = threatAnchor[2] - from[2];
    const float len2d = std::sqrt(dx * dx + dy * dy);
    if (len2d < 0.25f) {
        outDir[0] = 1.0f;
        outDir[1] = 0.0f;
        outDir[2] = 0.0f;
        return;
    }

    // Gentle +-22 deg sector scan around expected threat direction
    const float phase = static_cast<float>(nowMs) * 0.00095f + static_cast<float>(botSlot) * 1.37f;
    const float sweepRad = std::sin(phase) * 0.384f;
    const float baseYaw = std::atan2(dy, dx) + sweepRad;
    const float pitch = std::clamp(dz / std::max(len2d, 4.0f), -0.35f, 0.35f);
    const float horiz = std::sqrt(std::max(0.1f, 1.0f - pitch * pitch));
    outDir[0] = std::cos(baseYaw) * horiz;
    outDir[1] = std::sin(baseYaw) * horiz;
    outDir[2] = pitch;
}

} // namespace

void BotBrainState::Reset(uint32_t botSlot, uint8_t classId) noexcept {
    initialized = true;
    personality = BuildPersonalityProfile(botSlot, classId);
    tasks.Clear();
    phaseIndex = 0u;
    lastGoalRevision = 0u;
    lastActiveTask = TaskKind::None;
    overwatchUntilMs = 0ull;
    lastStimulusTimestampMs = 0ull;
    audioSearchCooldownUntilMs = 0ull;
    phaseAdvanceCooldownUntilMs = 0ull;
    coverFailedCount = 0u;
    hadArrivedForPhase = false;
    transitReached = false;
    transitFailCount = 0u;
}

BrainCommand TickBotBrain(BotBrainState& state, const BotObservation& obs) noexcept {
    if (!state.initialized) {
        state.Reset(obs.botSlot, obs.classId);
    }

    BrainCommand cmd{};
    cmd.role = obs.assignment.valid ? obs.assignment.role : SquadRole::MidfieldOverwatch;

    if (obs.assignment.valid && obs.assignment.goalRevision != state.lastGoalRevision) {
        state.lastGoalRevision = obs.assignment.goalRevision;
        state.phaseIndex = 0u;
        state.hadArrivedForPhase = false;
        state.coverFailedCount = 0u;
        state.transitReached = false;
        state.transitFailCount = 0u;
        state.tasks.RemoveKind(TaskKind::OverwatchHoldCover);
    }

    state.tasks.PruneExpired(obs.nowMs);

    // --- 1. Self & Hazard Layer ---
    if (obs.hasHazardNearby) {
        TaskEntry ev{};
        ev.kind = TaskKind::EvadeHazard;
        ev.priority = DefaultPriorityForTask(TaskKind::EvadeHazard);
        const float edx = obs.botPos[0] - obs.hazardPos[0];
        const float edy = obs.botPos[1] - obs.hazardPos[1];
        const float elen = std::sqrt(edx * edx + edy * edy);
        const float ex = (elen > 0.05f) ? (edx / elen) : 1.0f;
        const float ey = (elen > 0.05f) ? (edy / elen) : 0.0f;
        ev.goalPos[0] = obs.botPos[0] + ex * 7.0f;
        ev.goalPos[1] = obs.botPos[1] + ey * 7.0f;
        ev.goalPos[2] = obs.botPos[2];
        CopyPos(ev.lookAnchor, obs.hazardPos);
        ev.createdMs = obs.nowMs;
        ev.expireMs = obs.nowMs + 1500ull;
        state.tasks.PushOrUpdate(ev);
    } else {
        state.tasks.RemoveKind(TaskKind::EvadeHazard);
    }

    // --- 2. Combat & CQB Flank Override Layer ---
    if (obs.threat.cqbFlankEmergency && obs.threat.bestTargetEnt != 0) {
        TaskEntry em{};
        em.kind = TaskKind::EmergencyCloseDefense;
        em.priority = DefaultPriorityForTask(TaskKind::EmergencyCloseDefense);
        CopyPos(em.goalPos, obs.botPos);
        em.createdMs = obs.nowMs;
        em.expireMs = obs.nowMs + 1400ull;
        state.tasks.PushOrUpdate(em);

        cmd.overrideTargetEnt = obs.threat.bestTargetEnt;
        cmd.emergencyBreakCover = obs.threat.emergencyBreakCover;
        if (obs.threat.switchedForCqbFlank) {
            cmd.cqbFlankEvent = true;
        }
    } else {
        state.tasks.RemoveKind(TaskKind::EmergencyCloseDefense);
    }

    if (obs.inCombatAwareness) {
        TaskEntry cb{};
        cb.kind = TaskKind::CombatEngage;
        cb.priority = DefaultPriorityForTask(TaskKind::CombatEngage);
        CopyPos(cb.goalPos, obs.assignment.valid ? obs.assignment.macroGoalPos : obs.botPos);
        CopyPos(cb.lookAnchor, obs.assignment.valid ? obs.assignment.expectedThreatAnchor : obs.botPos);
        cb.createdMs = obs.nowMs;
        cb.expireMs = obs.nowMs + 1200ull;
        state.tasks.PushOrUpdate(cb);

        if (obs.threat.bestTargetVisible) {
            state.tasks.RemoveKind(TaskKind::OverwatchHoldCover);
            state.tasks.RemoveKind(TaskKind::InvestigateStimulus);
        }
    } else {
        state.tasks.RemoveKind(TaskKind::CombatEngage);
    }

    // --- 3. Macro Objective, Audio Search, and Overwatch Layer ---
    const bool isBreacher = obs.assignment.valid && (obs.assignment.role == SquadRole::ObjectiveBreacher);
    const bool isEscort   = obs.assignment.valid && (obs.assignment.role == SquadRole::ObjectiveEscort);

    if (isBreacher) {
        state.tasks.RemoveKind(TaskKind::OverwatchHoldCover);
        state.tasks.RemoveKind(TaskKind::InvestigateStimulus);
        float breacherGoal[3]{
            obs.assignment.macroGoalPos[0],
            obs.assignment.macroGoalPos[1],
            obs.assignment.macroGoalPos[2]
        };
        if (!obs.isInteracting && obs.assignment.hasTransitWaypoint && !state.transitReached) {
            const float dTransit = Dist2D(obs.botPos, obs.assignment.transitWaypointPos);
            const float dDirect = Dist2D(obs.botPos, obs.assignment.macroGoalPos);
            const float dTransitToMacro = Dist2D(obs.assignment.transitWaypointPos, obs.assignment.macroGoalPos);
            if (obs.navFailedOrBlacklisted) {
                ++state.transitFailCount;
            }
            if (dTransit <= 9.5f || (dDirect + 6.0f < dTransitToMacro) || state.transitFailCount >= 1u) {
                state.transitReached = true;
            } else {
                CopyPos(breacherGoal, obs.assignment.transitWaypointPos);
            }
        }
        TaskEntry objTask{};
        objTask.kind = obs.isInteracting ? TaskKind::ObjectiveInteract : TaskKind::AdvanceToMacroGoal;
        objTask.priority = DefaultPriorityForTask(objTask.kind);
        CopyPos(objTask.goalPos, obs.isInteracting ? obs.assignment.macroGoalPos : breacherGoal);
        CopyPos(objTask.lookAnchor, obs.assignment.expectedThreatAnchor);
        objTask.createdMs = obs.nowMs;
        state.tasks.PushOrUpdate(objTask);
        if (!obs.isInteracting) {
            state.tasks.RemoveKind(TaskKind::ObjectiveInteract);
        }
    } else {
        state.tasks.RemoveKind(TaskKind::ObjectiveInteract);

        // SAIN-style fuzzy audio stimulus pushes a real InvestigateStimulus movement task (rate-limited to avoid ping-ponging)
        if (!obs.inCombatAwareness && !obs.hasHazardNearby && obs.threat.hasSearchStimulus) {
            const float stimDist = Dist2D(obs.botPos, obs.threat.searchPos);
            const bool newStim = (obs.threat.stimulusTimestampMs != state.lastStimulusTimestampMs);
            const bool inOverwatch = (state.tasks.Find(TaskKind::OverwatchHoldCover) != nullptr);
            const bool urgentEnoughForOverwatch = !inOverwatch || (stimDist <= 14.0f) || (obs.threat.stimulusUrgency >= 0.90f);
            const bool roleAllowsDetour = !isEscort || (stimDist <= 18.0f);
            const bool macroLeashOk = !obs.assignment.valid || (Dist2D(obs.threat.searchPos, obs.assignment.macroGoalPos) <= 22.0f);
            const bool cooldownReady = (obs.nowMs >= state.audioSearchCooldownUntilMs) || (obs.threat.stimulusUrgency >= 0.99f);
            if (newStim && cooldownReady && urgentEnoughForOverwatch && roleAllowsDetour && macroLeashOk &&
                stimDist <= state.personality.investigateMaxDistM && stimDist > 3.5f) {
                state.lastStimulusTimestampMs = obs.threat.stimulusTimestampMs;
                state.audioSearchCooldownUntilMs = obs.nowMs + 12000ull;
                TaskEntry inv{};
                inv.kind = TaskKind::InvestigateStimulus;
                inv.priority = DefaultPriorityForTask(TaskKind::InvestigateStimulus);
                CopyPos(inv.goalPos, obs.threat.searchPos);
                CopyPos(inv.lookAnchor, obs.threat.searchPos);
                inv.createdMs = obs.nowMs;
                inv.expireMs = obs.nowMs + 7500ull;
                state.tasks.PushOrUpdate(inv);
                state.tasks.RemoveKind(TaskKind::OverwatchHoldCover);
                state.overwatchUntilMs = 0ull;
                cmd.audioSearchEvent = true;
            }
        }

        // Check arrival at active InvestigateStimulus -> transition cleanly into corner OverwatchHoldCover
        if (TaskEntry* inv = state.tasks.FindMutable(TaskKind::InvestigateStimulus)) {
            const float dInv = Dist2D(obs.botPos, inv->goalPos);
            if (dInv <= 5.5f || obs.navFailedOrBlacklisted) {
                float lookPt[3]{ inv->lookAnchor[0], inv->lookAnchor[1], inv->lookAnchor[2] };
                state.tasks.RemoveKind(TaskKind::InvestigateStimulus);
                if (dInv <= 5.5f && !obs.inCombatAwareness) {
                    TaskEntry hold{};
                    hold.kind = TaskKind::OverwatchHoldCover;
                    hold.priority = DefaultPriorityForTask(TaskKind::OverwatchHoldCover);
                    CopyPos(hold.goalPos, obs.botPos);
                    CopyPos(hold.lookAnchor, lookPt);
                    hold.createdMs = obs.nowMs;
                    hold.holdDurationSec = 4.5f;
                    hold.expireMs = 0ull; // expiration handled explicitly below for clean phase transition
                    state.overwatchUntilMs = obs.nowMs + 4500ull;
                    state.tasks.PushOrUpdate(hold);
                    cmd.overwatchEvent = true;
                }
            }
        }

        // Handle active OverwatchHoldCover expiration/abandonment BEFORE computing activeGoal for this tick
        if (!obs.inCombatAwareness && !obs.hasHazardNearby) {
            if (TaskEntry* activeHold = state.tasks.FindMutable(TaskKind::OverwatchHoldCover)) {
                if (obs.coverUnavailable) {
                    ++state.coverFailedCount;
                }
                const bool holdExpired = (obs.nowMs >= state.overwatchUntilMs);
                const bool leaderMovedFar =
                    obs.hasLeader && obs.assignment.valid && obs.assignment.leaderSlot >= 0 &&
                    (Dist2D(obs.botPos, obs.leaderPos) > 15.0f) &&
                    (obs.nowMs >= activeHold->createdMs + 2500ull);
                if (holdExpired || leaderMovedFar) {
                    state.tasks.RemoveKind(TaskKind::OverwatchHoldCover);
                    state.overwatchUntilMs = 0ull;
                    state.phaseIndex = static_cast<uint8_t>((state.phaseIndex + 1u) & 1u);
                    state.hadArrivedForPhase = false;
                    state.coverFailedCount = 0u;
                    state.phaseAdvanceCooldownUntilMs = obs.nowMs + 1500ull;
                }
            }
        }

        // Determine current macro goal (Wingman follow vs Phase 0/1 lane anchor)
        float activeGoal[3]{ obs.botPos[0], obs.botPos[1], obs.botPos[2] };
        float activeThreatAnchor[3]{ obs.botPos[0], obs.botPos[1], obs.botPos[2] };
        bool usingTransitWaypoint = false;
        if (obs.assignment.valid) {
            CopyPos(activeThreatAnchor, obs.assignment.expectedThreatAnchor);
            if ((state.phaseIndex & 1u) == 0u) {
                CopyPos(activeGoal, obs.assignment.macroGoalPos);
                if (obs.assignment.hasTransitWaypoint && !state.transitReached) {
                    const float dTransit = Dist2D(obs.botPos, obs.assignment.transitWaypointPos);
                    const float dDirect = Dist2D(obs.botPos, obs.assignment.macroGoalPos);
                    const float dTransitToMacro = Dist2D(obs.assignment.transitWaypointPos, obs.assignment.macroGoalPos);
                    if (obs.navFailedOrBlacklisted) {
                        ++state.transitFailCount;
                    }
                    if (dTransit <= 9.5f || (dDirect + 6.0f < dTransitToMacro) || state.transitFailCount >= 1u) {
                        state.transitReached = true;
                    } else {
                        CopyPos(activeGoal, obs.assignment.transitWaypointPos);
                        usingTransitWaypoint = true;
                    }
                }
            } else {
                CopyPos(activeGoal, obs.assignment.secondaryGoalPos);
            }
        }

        if (obs.hasLeader && obs.assignment.valid && obs.assignment.leaderSlot >= 0) {
            const float distLeader = Dist2D(obs.botPos, obs.leaderPos);
            if (distLeader > 9.5f) {
                // Trail behind/beside leader instead of wandering alone
                float toThreatX = activeThreatAnchor[0] - obs.leaderPos[0];
                float toThreatY = activeThreatAnchor[1] - obs.leaderPos[1];
                const float tl = std::sqrt(toThreatX * toThreatX + toThreatY * toThreatY);
                if (tl > 0.25f) {
                    toThreatX /= tl;
                    toThreatY /= tl;
                } else {
                    toThreatX = 1.0f;
                    toThreatY = 0.0f;
                }
                const float side = ((obs.botSlot & 1u) != 0u) ? 1.0f : -1.0f;
                const float rightX = -toThreatY;
                const float rightY = toThreatX;
                activeGoal[0] = obs.leaderPos[0] - toThreatX * 4.5f + rightX * side * 3.5f;
                activeGoal[1] = obs.leaderPos[1] - toThreatY * 4.5f + rightY * side * 3.5f;
                activeGoal[2] = obs.leaderPos[2];
                usingTransitWaypoint = false;
            }
        }

        TaskEntry adv{};
        adv.kind = TaskKind::AdvanceToMacroGoal;
        adv.priority = DefaultPriorityForTask(TaskKind::AdvanceToMacroGoal);
        CopyPos(adv.goalPos, activeGoal);
        CopyPos(adv.lookAnchor, activeThreatAnchor);
        adv.createdMs = obs.nowMs;
        adv.phaseIndex = state.phaseIndex;
        state.tasks.PushOrUpdate(adv);

        // Handle nav failures & arrival into OverwatchHoldCover
        if (!obs.inCombatAwareness && !obs.hasHazardNearby) {
            if (!state.tasks.Find(TaskKind::OverwatchHoldCover) &&
                !state.tasks.Find(TaskKind::InvestigateStimulus)) {
                const float dGoal = Dist2D(obs.botPos, activeGoal);
                if (!usingTransitWaypoint && obs.navFailedOrBlacklisted && obs.nowMs >= state.phaseAdvanceCooldownUntilMs) {
                    state.phaseIndex = static_cast<uint8_t>((state.phaseIndex + 1u) & 1u);
                    state.hadArrivedForPhase = false;
                    state.coverFailedCount = 0u;
                    state.phaseAdvanceCooldownUntilMs = obs.nowMs + 2500ull;
                } else if (!usingTransitWaypoint && (dGoal <= 5.0f || (obs.hasLeader && obs.leaderInCover && Dist2D(obs.botPos, obs.leaderPos) <= 9.0f))) {
                    if (!state.hadArrivedForPhase) {
                        state.hadArrivedForPhase = true;
                        cmd.macroGoalReachedEvent = true;
                    }
                    const float jitter = static_cast<float>((obs.botSlot * 37u) % 100u) * 0.01f;
                    const float holdSec = state.personality.holdCoverMinSec +
                                          (state.personality.holdCoverMaxSec - state.personality.holdCoverMinSec) * jitter;
                    TaskEntry hold{};
                    hold.kind = TaskKind::OverwatchHoldCover;
                    hold.priority = DefaultPriorityForTask(TaskKind::OverwatchHoldCover);
                    CopyPos(hold.goalPos, obs.botPos);
                    CopyPos(hold.lookAnchor, activeThreatAnchor);
                    hold.createdMs = obs.nowMs;
                    hold.holdDurationSec = holdSec;
                    hold.expireMs = 0ull; // expiration handled explicitly above for clean phase transition
                    state.overwatchUntilMs = obs.nowMs + static_cast<uint64_t>(holdSec * 1000.0f);
                    state.coverFailedCount = 0u;
                    state.tasks.PushOrUpdate(hold);
                    cmd.overwatchEvent = true;
                }
            }
        }
    }

    // --- 4. Emit Command from Top Active Task ---
    const TaskEntry* top = state.tasks.Top();
    if (!top) {
        cmd.activeTask = TaskKind::None;
        return cmd;
    }
    cmd.activeTask = top->kind;
    state.lastActiveTask = top->kind;

    switch (top->kind) {
        case TaskKind::EvadeHazard:
            cmd.hasMoveGoal = true;
            CopyPos(cmd.moveGoal, top->goalPos);
            cmd.wantSprint = true;
            cmd.wantHoldCover = false;
            break;

        case TaskKind::EmergencyCloseDefense:
            cmd.hasMoveGoal = false;
            cmd.wantSprint = false;
            cmd.wantHoldCover = false;
            break;

        case TaskKind::CombatEngage:
            cmd.hasMoveGoal = true;
            CopyPos(cmd.moveGoal, top->goalPos);
            cmd.wantSprint = false;
            cmd.wantHoldCover = false;
            break;

        case TaskKind::ObjectiveInteract:
            cmd.hasMoveGoal = true;
            CopyPos(cmd.moveGoal, top->goalPos);
            cmd.wantSprint = false;
            cmd.wantHoldCover = false;
            break;

        case TaskKind::InvestigateStimulus:
            cmd.hasMoveGoal = true;
            CopyPos(cmd.moveGoal, top->goalPos);
            cmd.wantSprint = (Dist2D(obs.botPos, top->goalPos) > 8.0f); // fast close to perimeter, cautious walk near origin
            cmd.wantHoldCover = false;
            cmd.hasLookDir = true;
            ComputeSectorLookDir(obs.botPos, top->lookAnchor, obs.nowMs, obs.botSlot, cmd.lookDir);
            break;

        case TaskKind::OverwatchHoldCover:
            cmd.hasMoveGoal = false; // stay put in cover / overwatch — zero aimless pacing
            cmd.wantSprint = false;
            cmd.wantHoldCover = true;
            CopyPos(cmd.coverThreatAnchor, top->lookAnchor);
            cmd.holdDurationSec = top->holdDurationSec;
            cmd.hasLookDir = true;
            ComputeSectorLookDir(obs.botPos, top->lookAnchor, obs.nowMs, obs.botSlot, cmd.lookDir);
            break;

        case TaskKind::AdvanceToMacroGoal:
        case TaskKind::FollowFireteamLeader:
            cmd.hasMoveGoal = true;
            CopyPos(cmd.moveGoal, top->goalPos);
            cmd.wantSprint = isBreacher || (Dist2D(obs.botPos, top->goalPos) > 5.5f);
            cmd.wantHoldCover = false;
            cmd.hasLookDir = true;
            ComputeSectorLookDir(obs.botPos, top->lookAnchor, obs.nowMs, obs.botSlot, cmd.lookDir);
            break;

        case TaskKind::None:
        default:
            break;
    }

    return cmd;
}

} // namespace Ai
