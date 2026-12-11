#include "ai/objective_director.hpp"
#include "ai/personality.hpp"
#include "ai/tactical_brain.hpp"
#include "ai/task_stack.hpp"
#include "nav/danger_grid.hpp"
#include "perception/threat_memory.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool cond, const char* expr, const char* testName, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] %s (line %d): %s\n", testName, line, expr);
        ++g_failures;
    }
}

#define EXPECT_TRUE(cond) Check((cond), #cond, __func__, __LINE__)

float Dist2D(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    return std::sqrt(dx * dx + dy * dy);
}

void TestTaskStack() {
    Ai::TaskStack stack;
    EXPECT_TRUE(stack.Empty());

    Ai::TaskEntry macro{};
    macro.kind = Ai::TaskKind::AdvanceToMacroGoal;
    macro.priority = Ai::DefaultPriorityForTask(Ai::TaskKind::AdvanceToMacroGoal);
    macro.goalPos[0] = 20.0f;
    EXPECT_TRUE(stack.PushOrUpdate(macro));
    EXPECT_TRUE(stack.Top() != nullptr && stack.Top()->kind == Ai::TaskKind::AdvanceToMacroGoal);

    // Higher-priority combat task preempts macro task
    Ai::TaskEntry combat{};
    combat.kind = Ai::TaskKind::CombatEngage;
    combat.priority = Ai::DefaultPriorityForTask(Ai::TaskKind::CombatEngage);
    combat.expireMs = 2000ull;
    EXPECT_TRUE(stack.PushOrUpdate(combat));
    EXPECT_TRUE(stack.Top() != nullptr && stack.Top()->kind == Ai::TaskKind::CombatEngage);

    // Emergency defense preempts combat
    Ai::TaskEntry emerg{};
    emerg.kind = Ai::TaskKind::EmergencyCloseDefense;
    emerg.priority = Ai::DefaultPriorityForTask(Ai::TaskKind::EmergencyCloseDefense);
    emerg.expireMs = 1500ull;
    EXPECT_TRUE(stack.PushOrUpdate(emerg));
    EXPECT_TRUE(stack.Top() != nullptr && stack.Top()->kind == Ai::TaskKind::EmergencyCloseDefense);

    // Popping emergency returns to combat; expiring combat returns to macro goal
    EXPECT_TRUE(stack.Pop());
    EXPECT_TRUE(stack.Top() != nullptr && stack.Top()->kind == Ai::TaskKind::CombatEngage);
    stack.PruneExpired(2500ull);
    EXPECT_TRUE(stack.Top() != nullptr && stack.Top()->kind == Ai::TaskKind::AdvanceToMacroGoal);
}

void TestCqbPasserbyOverride() {
    Perception::BotThreatMemory mem;
    mem.Reset();

    const float selfPos[3]{ 0.0f, 0.0f, 0.0f };
    const float selfFacing[3]{ 1.0f, 0.0f, 0.0f };
    const float coverThreatDir[2]{ 1.0f, 0.0f }; // cover protects +X

    Perception::EnemySample enemies[2]{};
    // Enemy A: 25m straight ahead, visible, sticky current target
    enemies[0].entity = 0x1001u;
    enemies[0].pos[0] = 25.0f;
    enemies[0].pos[1] = 0.0f;
    enemies[0].pos[2] = 0.0f;
    enemies[0].losClear = true;
    enemies[0].isObjectiveUser = true;

    // Enemy B: walking past at 4.0m behind/beside (-X/-Y)
    enemies[1].entity = 0x2002u;
    enemies[1].pos[0] = -2.8f;
    enemies[1].pos[1] = -2.8f; // ~3.96m away
    enemies[1].pos[2] = 0.0f;
    enemies[1].vel[0] = 2.0f;
    enemies[1].vel[1] = 0.0f;
    enemies[1].losClear = true;

    Perception::PerceptionInput in{};
    in.selfPos = selfPos;
    in.selfFacing = selfFacing;
    in.inNativeCover = true;
    in.coverThreatDir = coverThreatDir;
    in.visionFovDeg = 125.0f;
    in.engageRangeM = 85.0f;
    in.closeSenseMaxM = 7.0f;
    in.hearGunshotM = 65.0f;
    in.hearSprintM = 18.0f;
    in.currentTargetEnt = 0x1001u;
    in.enemies = enemies;
    in.enemyCount = 2u;
    in.dtSec = 0.12f;

    Perception::ThreatEval eval{};
    for (int step = 0; step < 4; ++step) {
        in.nowMs = static_cast<uint64_t>((step + 1) * 120);
        eval = mem.Evaluate(in);
    }

    EXPECT_TRUE(eval.bestTargetEnt == 0x2002u);
    EXPECT_TRUE(eval.bestTargetCloseAware);
    EXPECT_TRUE(eval.cqbFlankEmergency);
    EXPECT_TRUE(eval.emergencyBreakCover);
    EXPECT_TRUE(eval.switchedForCqbFlank);
}

void TestStealthCrouchRespected() {
    Perception::BotThreatMemory mem;
    mem.Reset();

    const float selfPos[3]{ 0.0f, 0.0f, 0.0f };
    const float selfFacing[3]{ 1.0f, 0.0f, 0.0f };

    Perception::EnemySample enemy{};
    enemy.entity = 0x3003u;
    enemy.pos[0] = -5.5f; // directly behind
    enemy.pos[1] = 0.0f;
    enemy.pos[2] = 0.0f;
    enemy.vel[0] = 0.5f; // crouched slow walk
    enemy.isCrouched = true;
    enemy.losClear = true;

    Perception::PerceptionInput in{};
    in.selfPos = selfPos;
    in.selfFacing = selfFacing;
    in.visionFovDeg = 125.0f;
    in.engageRangeM = 85.0f;
    in.closeSenseMaxM = 7.0f;
    in.enemies = &enemy;
    in.enemyCount = 1u;
    in.dtSec = 0.15f;

    Perception::ThreatEval eval{};
    for (int step = 0; step < 6; ++step) {
        in.nowMs = static_cast<uint64_t>((step + 1) * 150);
        eval = mem.Evaluate(in);
    }

    EXPECT_TRUE(!eval.bestTargetCloseAware);
    EXPECT_TRUE(!eval.bestTargetVisible);
    EXPECT_TRUE(!eval.cqbFlankEmergency);
}

void TestOverwatchHoldNoPacing() {
    Ai::BotBrainState state;
    state.Reset(1u, 0u); // slot 1, Rifleman -> BalancedTactical (hold 5.5..8.5s)

    Ai::RoleAssignment role{};
    role.valid = true;
    role.role = Ai::SquadRole::ObjectiveEscort;
    role.leaderSlot = -1;
    role.macroGoalPos[0] = 30.0f; role.macroGoalPos[1] = 10.0f; role.macroGoalPos[2] = 0.0f;
    role.secondaryGoalPos[0] = 30.0f; role.secondaryGoalPos[1] = -10.0f; role.secondaryGoalPos[2] = 0.0f;
    role.expectedThreatAnchor[0] = 60.0f; role.expectedThreatAnchor[1] = 10.0f; role.expectedThreatAnchor[2] = 0.0f;
    role.goalRevision = 1u;

    Ai::BotObservation obs{};
    obs.botSlot = 1u;
    obs.classId = 0u;
    obs.botPos[0] = 28.0f; obs.botPos[1] = 10.0f; obs.botPos[2] = 0.0f; // within 5m of macroGoalPos
    obs.assignment = role;
    obs.dtSec = 0.25f;
    obs.nowMs = 1000ull;

    Ai::BrainCommand cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::OverwatchHoldCover);
    EXPECT_TRUE(cmd.wantHoldCover);
    EXPECT_TRUE(!cmd.hasMoveGoal);
    EXPECT_TRUE(cmd.macroGoalReachedEvent);
    EXPECT_TRUE(cmd.overwatchEvent);

    // Stay steady during hold window (e.g. +3000ms)
    obs.nowMs = 4000ull;
    obs.inNativeCover = true;
    cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::OverwatchHoldCover);
    EXPECT_TRUE(cmd.wantHoldCover);
    EXPECT_TRUE(!cmd.hasMoveGoal);

    // Once hold duration expires (+10s), cleanly advance to next phase (secondaryGoalPos)
    obs.nowMs = 12000ull;
    obs.inNativeCover = false;
    cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::AdvanceToMacroGoal);
    EXPECT_TRUE(cmd.hasMoveGoal);
    EXPECT_TRUE(Dist2D(cmd.moveGoal, role.secondaryGoalPos) < 0.5f);
}

void TestAudioSearchPushAndClear() {
    Perception::BotThreatMemory mem;
    mem.Reset();

    const float selfPos[3]{ 0.0f, 0.0f, 0.0f };
    const float selfFacing[3]{ 1.0f, 0.0f, 0.0f };

    Perception::EnemySample shooter{};
    shooter.entity = 0x4004u;
    shooter.pos[0] = -18.0f;
    shooter.pos[1] = 10.0f; // ~20.6m behind-left
    shooter.pos[2] = 0.0f;
    shooter.shotRecent = true;
    shooter.losClear = false;

    Perception::PerceptionInput pin{};
    pin.selfPos = selfPos;
    pin.selfFacing = selfFacing;
    pin.visionFovDeg = 125.0f;
    pin.engageRangeM = 85.0f;
    pin.hearGunshotM = 65.0f;
    pin.enemies = &shooter;
    pin.enemyCount = 1u;
    pin.dtSec = 0.1f;
    pin.nowMs = 1000ull;
    pin.botSeed = 7u;

    const Perception::ThreatEval te = mem.Evaluate(pin);
    EXPECT_TRUE(te.hasSearchStimulus);
    EXPECT_TRUE(Dist2D(te.searchPos, shooter.pos) <= 6.6f);

    Ai::BotBrainState state;
    state.Reset(0u, 0u); // Rusher: investigateMaxDistM = 38m
    Ai::RoleAssignment role{};
    role.valid = true;
    role.role = Ai::SquadRole::MidfieldOverwatch;
    role.macroGoalPos[0] = -12.0f; role.macroGoalPos[1] = 5.0f; role.macroGoalPos[2] = 0.0f;
    role.expectedThreatAnchor[0] = -25.0f; role.expectedThreatAnchor[1] = 10.0f; role.expectedThreatAnchor[2] = 0.0f;
    role.goalRevision = 1u;

    Ai::BotObservation obs{};
    obs.botSlot = 0u;
    obs.botPos[0] = 0.0f; obs.botPos[1] = 0.0f; obs.botPos[2] = 0.0f;
    obs.assignment = role;
    obs.threat = te;
    obs.nowMs = 1000ull;

    Ai::BrainCommand cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::InvestigateStimulus);
    EXPECT_TRUE(cmd.audioSearchEvent);
    EXPECT_TRUE(cmd.hasMoveGoal);
    EXPECT_TRUE(cmd.wantSprint); // >11m distant audio approach sprints fast

    // Once within 8m perimeter, switches to cautious walk before corner overwatch
    obs.botPos[0] = cmd.moveGoal[0] - 6.0f;
    obs.botPos[1] = cmd.moveGoal[1];
    obs.nowMs = 2200ull;
    cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::InvestigateStimulus);
    EXPECT_TRUE(!cmd.wantSprint);

    // Move within 5.5m of fuzzy search goal -> transitions into corner OverwatchHoldCover
    obs.botPos[0] = cmd.moveGoal[0] - 2.0f;
    obs.botPos[1] = cmd.moveGoal[1];
    obs.nowMs = 3500ull;
    cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::OverwatchHoldCover);
    EXPECT_TRUE(cmd.wantHoldCover);
}

void TestObjectiveDirector3v3And6v6() {
    Ai::TeamObjectiveDirector dir;
    dir.Reset();
    Nav::DangerGrid grid;
    grid.Reset();

    Ai::DirectorBotMember members3v3[3]{};
    for (uint32_t k = 0; k < 3u; ++k) {
        members3v3[k].valid = true;
        members3v3[k].alive = true;
        members3v3[k].slotIdx = k;
        members3v3[k].classId = static_cast<uint8_t>(k);
        members3v3[k].pos[0] = 5.0f;
        members3v3[k].pos[1] = static_cast<float>(k) * 2.0f;
    }

    Ai::TeamDirectorInput in{};
    in.team = 1u;
    in.obj.mode = Ai::GameModeKind::Conflict;
    in.obj.myObjValid = true;
    in.obj.myObjHasTerminal = true;
    in.obj.myObjLocked = false;
    in.obj.myObjPos[0] = 40.0f; in.obj.myObjPos[1] = 0.0f; in.obj.myObjPos[2] = 0.0f;
    in.ownBaseValid = true;
    in.ownBaseCenter[0] = 0.0f; in.ownBaseCenter[1] = 0.0f;
    in.enemyBaseValid = true;
    in.enemyBaseCenter[0] = 80.0f; in.enemyBaseCenter[1] = 0.0f;
    in.members = members3v3;
    in.memberCount = 3u;
    in.dangerGrid = &grid;
    in.nowMs = 1000ull;

    dir.Update(in);
    int breachers = 0, escorts = 0, others = 0;
    for (size_t k = 0; k < 3u; ++k) {
        const auto& a = dir.GetAssignment(k);
        EXPECT_TRUE(a.valid);
        if (a.role == Ai::SquadRole::ObjectiveBreacher) ++breachers;
        else if (a.role == Ai::SquadRole::ObjectiveEscort) ++escorts;
        else ++others;
    }
    EXPECT_TRUE(breachers == 1);
    EXPECT_TRUE(escorts == 1);
    EXPECT_TRUE(others == 1);

    // Verify 6v6 under pressure promotes CounterPush & assigns leader/wingman pairing
    Ai::DirectorBotMember members6v6[6]{};
    for (uint32_t k = 0; k < 6u; ++k) {
        members6v6[k].valid = true;
        members6v6[k].alive = true;
        members6v6[k].slotIdx = k;
        members6v6[k].classId = static_cast<uint8_t>(k % 3u);
        members6v6[k].pos[0] = 5.0f;
        members6v6[k].pos[1] = static_cast<float>(k) * 2.0f;
    }
    in.members = members6v6;
    in.memberCount = 6u;
    in.teamUnderPressure = true;
    in.hasCamperPos = true;
    in.camperPos[0] = 22.0f; in.camperPos[1] = 4.0f; in.camperPos[2] = 0.0f;
    in.nowMs = 2000ull;
    dir.Update(in);

    int counterPushCnt = 0;
    int wingmenCnt = 0;
    for (size_t k = 0; k < 6u; ++k) {
        const auto& a = dir.GetAssignment(k);
        EXPECT_TRUE(a.valid);
        if (a.role == Ai::SquadRole::CounterPush) ++counterPushCnt;
        if (a.leaderSlot >= 0) ++wingmenCnt;
    }
    EXPECT_TRUE(counterPushCnt >= 3);
    EXPECT_TRUE(wingmenCnt >= 1);
}

void TestDangerGridDecayAndFlank() {
    Nav::DangerGrid grid;
    grid.Reset();

    const float origin[3]{ 0.0f, 0.0f, 0.0f };
    const float target[3]{ 40.0f, 0.0f, 0.0f };
    // Record heavy deaths on the +Y right flank lane (0, +12) -> (26, +12)
    const float hotPt[3]{ 26.0f, 12.0f, 0.0f };
    grid.RecordDeath(1u, hotPt, 1000ull);
    grid.RecordDeath(1u, hotPt, 1100ull);
    const float dEarly = grid.SampleDanger(1u, hotPt, 1200ull);
    const float dDecayed = grid.SampleDanger(1u, hotPt, 46200ull); // +45s half-life
    EXPECT_TRUE(dEarly > 2.0f);
    EXPECT_TRUE(dDecayed < dEarly * 0.6f);

    float flankAnchor[3]{};
    Nav::ComputeFlankAnchor(1u, origin, target, 12.0f, 0, grid, 1500ull, flankAnchor);
    EXPECT_TRUE(flankAnchor[1] < 0.0f); // Should pick the safer -Y lane!
}

void TestEasyKillTargetOverride() {
    Perception::BotThreatMemory mem;
    mem.Reset();

    const float selfPos[3]{ 0.0f, 0.0f, 0.0f };
    const float selfFacing[3]{ 1.0f, 0.0f, 0.0f };

    Perception::EnemySample enemies[2]{};
    // Enemy A: 24m ahead in native cover (sticky current target)
    enemies[0].entity = 0x5001u;
    enemies[0].pos[0] = 24.0f;
    enemies[0].pos[1] = 0.0f;
    enemies[0].losClear = true;
    enemies[0].inCover = true;
    enemies[0].nearObjective = true;

    // Enemy B: 13m ahead, exposed in open with clear LOS
    enemies[1].entity = 0x5002u;
    enemies[1].pos[0] = 12.5f;
    enemies[1].pos[1] = 3.5f;
    enemies[1].losClear = true;
    enemies[1].inCover = false;
    enemies[1].hp = 70.0f;

    Perception::PerceptionInput in{};
    in.selfPos = selfPos;
    in.selfFacing = selfFacing;
    in.visionFovDeg = 125.0f;
    in.engageRangeM = 85.0f;
    in.closeSenseMaxM = 7.0f;
    in.currentTargetEnt = 0x5001u;
    in.enemies = enemies;
    in.enemyCount = 2u;
    in.dtSec = 0.1f;
    in.nowMs = 1000ull;

    const Perception::ThreatEval eval = mem.Evaluate(in);
    EXPECT_TRUE(eval.bestTargetEnt == 0x5002u);
    EXPECT_TRUE(eval.bestTargetVisible);
}

void TestObjectiveLeashAndSprint() {
    Ai::BotBrainState state;
    state.Reset(0u, 0u); // Rusher

    Ai::RoleAssignment role{};
    role.valid = true;
    role.role = Ai::SquadRole::FlankInterceptor;
    role.leaderSlot = -1;
    role.macroGoalPos[0] = 40.0f; role.macroGoalPos[1] = 0.0f; role.macroGoalPos[2] = 0.0f;
    role.secondaryGoalPos[0] = 45.0f; role.secondaryGoalPos[1] = 5.0f; role.secondaryGoalPos[2] = 0.0f;
    role.expectedThreatAnchor[0] = 70.0f; role.expectedThreatAnchor[1] = 0.0f; role.expectedThreatAnchor[2] = 0.0f;
    role.goalRevision = 1u;

    Ai::BotObservation obs{};
    obs.botSlot = 0u;
    obs.classId = 0u;
    obs.botPos[0] = 28.0f; obs.botPos[1] = 0.0f; obs.botPos[2] = 0.0f; // 12m from macroGoalPos
    obs.assignment = role;
    obs.threat.hasSearchStimulus = true;
    // Gunfire 35m away from objective macroGoalPos (0,0) -> outside 22m macro leash!
    obs.threat.searchPos[0] = 5.0f; obs.threat.searchPos[1] = 0.0f; obs.threat.searchPos[2] = 0.0f;
    obs.threat.stimulusTimestampMs = 1000ull;
    obs.threat.stimulusUrgency = 0.90f;
    obs.nowMs = 1000ull;

    const Ai::BrainCommand cmd = Ai::TickBotBrain(state, obs);
    EXPECT_TRUE(cmd.activeTask == Ai::TaskKind::AdvanceToMacroGoal);
    EXPECT_TRUE(!cmd.audioSearchEvent);
    EXPECT_TRUE(cmd.wantSprint); // >5.5m away from macro goal -> sprints cleanly
}

void TestSafeTerminalHandoff() {
    Ai::TeamObjectiveDirector dir;
    dir.Reset();
    Nav::DangerGrid grid;
    grid.Reset();

    Ai::DirectorBotMember members[3]{};
    // Bot 0 is Engineer 20m away from terminal at (40,0)
    members[0].valid = true; members[0].alive = true; members[0].slotIdx = 0u; members[0].classId = 2u;
    members[0].pos[0] = 20.0f; members[0].pos[1] = 0.0f;
    // Bot 1 is Rifleman 3.5m right next to unlocked free terminal
    members[1].valid = true; members[1].alive = true; members[1].slotIdx = 1u; members[1].classId = 0u;
    members[1].pos[0] = 36.5f; members[1].pos[1] = 0.0f;
    // Bot 2 is Scout 25m away
    members[2].valid = true; members[2].alive = true; members[2].slotIdx = 2u; members[2].classId = 1u;
    members[2].pos[0] = 15.0f; members[2].pos[1] = 5.0f;

    Ai::TeamDirectorInput in{};
    in.team = 1u;
    in.obj.mode = Ai::GameModeKind::Conflict;
    in.obj.myObjValid = true;
    in.obj.myObjHasTerminal = true;
    in.obj.myObjLocked = false;
    in.obj.myObjPos[0] = 40.0f; in.obj.myObjPos[1] = 0.0f; in.obj.myObjPos[2] = 0.0f;
    in.members = members;
    in.memberCount = 3u;
    in.dangerGrid = &grid;
    in.preferredHackerSlot = -1;
    in.nowMs = 1000ull;

    dir.Update(in);
    EXPECT_TRUE(dir.GetAssignment(1u).role == Ai::SquadRole::ObjectiveBreacher);
}

void TestMultiLaneEgressSpreadAndAntiCampDetour() {
    Ai::TeamObjectiveDirector dir;
    dir.Reset();
    Nav::DangerGrid grid;
    grid.Reset();

    Ai::DirectorBotMember members[6]{};
    for (uint32_t k = 0; k < 6u; ++k) {
        members[k].valid = true;
        members[k].alive = true;
        members[k].slotIdx = k;
        members[k].classId = static_cast<uint8_t>(k % 3u);
        members[k].pos[0] = 17.0f + static_cast<float>(k) * 0.5f;
        members[k].pos[1] = -100.0f;
        members[k].pos[2] = 2.2f;
    }

    Ai::TeamDirectorInput in{};
    in.team = 2u;
    in.obj.mode = Ai::GameModeKind::Conflict;
    in.obj.myObjValid = true;
    in.obj.myObjHasTerminal = true;
    in.obj.myObjLocked = false;
    in.obj.myObjPos[0] = 10.0f; in.obj.myObjPos[1] = 10.0f; in.obj.myObjPos[2] = 0.0f;
    in.ownBaseValid = true;
    in.ownBaseCenter[0] = 17.0f; in.ownBaseCenter[1] = -100.0f; in.ownBaseCenter[2] = 2.2f;
    in.enemyBaseValid = true;
    in.enemyBaseCenter[0] = -27.0f; in.enemyBaseCenter[1] = 96.0f; in.enemyBaseCenter[2] = 2.6f;
    in.members = members;
    in.memberCount = 6u;
    in.dangerGrid = &grid;
    in.nowMs = 1000ull;

    dir.Update(in);
    bool seenLeft = false, seenCenter = false, seenRight = false;
    float rightLanePt[3]{};
    bool hasRightLanePt = false;
    for (size_t k = 0; k < 6u; ++k) {
        const auto& a = dir.GetAssignment(k);
        EXPECT_TRUE(a.valid);
        EXPECT_TRUE(a.hasTransitWaypoint);
        if (a.assignedLane == -1) seenLeft = true;
        else if (a.assignedLane == 0) seenCenter = true;
        else if (a.assignedLane == 1) {
            seenRight = true;
            rightLanePt[0] = a.transitWaypointPos[0];
            rightLanePt[1] = a.transitWaypointPos[1];
            rightLanePt[2] = a.transitWaypointPos[2];
            hasRightLanePt = true;
        }
    }
    EXPECT_TRUE(seenLeft && seenCenter && seenRight);
    EXPECT_TRUE(hasRightLanePt);

    // Record heavy spawn-camp deaths along lane +1 transit corridor -> entire squad must detour off lane +1
    grid.RecordDeath(2u, rightLanePt, 2000ull);
    grid.RecordDeath(2u, rightLanePt, 2100ull);
    grid.RecordDeath(2u, rightLanePt, 2200ull);
    in.teamUnderPressure = true;
    in.hasCamperPos = true;
    in.camperPos[0] = rightLanePt[0];
    in.camperPos[1] = rightLanePt[1];
    in.camperPos[2] = rightLanePt[2];
    in.nowMs = 3000ull;

    dir.Update(in);
    for (size_t k = 0; k < 6u; ++k) {
        const auto& a = dir.GetAssignment(k);
        if (a.hasTransitWaypoint) {
            EXPECT_TRUE(Dist2D(a.transitWaypointPos, rightLanePt) > 12.0f);
            if (a.role != Ai::SquadRole::CounterPush) {
                EXPECT_TRUE(a.assignedLane != 1);
            }
        }
    }
}

void TestActiveAttackerRetaliationOverOpenEnemy() {
    Perception::BotThreatMemory mem;
    mem.Reset();

    const float selfPos[3]{ 0.0f, 0.0f, 0.0f };
    const float selfFacing[3]{ 1.0f, 0.0f, 0.0f };

    Perception::EnemySample enemies[2]{};
    // Enemy A: 19.2m ahead, behind cover, actively shooting & damaging bot
    enemies[0].entity = 0x6001u;
    enemies[0].pos[0] = 19.0f;
    enemies[0].pos[1] = 3.0f;
    enemies[0].inCover = true;
    enemies[0].losClear = true;
    enemies[0].shotRecent = true;

    // Enemy B: 14m ahead in open (normally beats covered Enemy A)
    enemies[1].entity = 0x6002u;
    enemies[1].pos[0] = 14.0f;
    enemies[1].pos[1] = 0.0f;
    enemies[1].inCover = false;
    enemies[1].losClear = true;

    Perception::PerceptionInput in{};
    in.selfPos = selfPos;
    in.selfFacing = selfFacing;
    in.visionFovDeg = 125.0f;
    in.engageRangeM = 300.0f;
    in.closeSenseMaxM = 7.0f;
    in.justTookDamage = true;
    in.lastAttackerPos = enemies[0].pos;
    in.currentTargetEnt = 0x6002u;
    in.enemies = enemies;
    in.enemyCount = 2u;
    in.dtSec = 0.1f;
    in.nowMs = 1000ull;

    const Perception::ThreatEval eval = mem.Evaluate(in);
    EXPECT_TRUE(eval.bestTargetEnt == 0x6001u);
    EXPECT_TRUE(eval.bestTargetVisible);
}

void TestMidRangeCompromisedCoverBreak() {
    Perception::BotThreatMemory mem;
    mem.Reset();

    const float selfPos[3]{ 0.0f, 0.0f, 0.0f };
    const float selfFacing[3]{ 1.0f, 0.0f, 0.0f };
    const float coverThreatDir[2]{ 1.0f, 0.0f }; // cover protects +X

    Perception::EnemySample enemy{};
    // Enemy flanking cover at 24m (~85 deg lateral, covDot ~ 0.083 < 0.30) and actively damaging bot
    enemy.entity = 0x7001u;
    enemy.pos[0] = 2.0f;
    enemy.pos[1] = 23.9f;
    enemy.pos[2] = 0.0f;
    enemy.losClear = true;
    enemy.shotRecent = true;

    Perception::PerceptionInput in{};
    in.selfPos = selfPos;
    in.selfFacing = selfFacing;
    in.inNativeCover = true;
    in.coverThreatDir = coverThreatDir;
    in.visionFovDeg = 125.0f;
    in.engageRangeM = 300.0f;
    in.closeSenseMaxM = 7.0f;
    in.justTookDamage = true;
    in.lastAttackerPos = enemy.pos;
    in.enemies = &enemy;
    in.enemyCount = 1u;
    in.dtSec = 0.1f;
    in.nowMs = 1000ull;

    const Perception::ThreatEval eval = mem.Evaluate(in);
    EXPECT_TRUE(eval.bestTargetEnt == 0x7001u);
    EXPECT_TRUE(eval.cqbFlankEmergency);
    EXPECT_TRUE(eval.emergencyBreakCover);
}

} // namespace

int main() {
    TestTaskStack();
    TestCqbPasserbyOverride();
    TestStealthCrouchRespected();
    TestOverwatchHoldNoPacing();
    TestAudioSearchPushAndClear();
    TestObjectiveDirector3v3And6v6();
    TestDangerGridDecayAndFlank();
    TestEasyKillTargetOverride();
    TestObjectiveLeashAndSprint();
    TestSafeTerminalHandoff();
    TestMultiLaneEgressSpreadAndAntiCampDetour();
    TestActiveAttackerRetaliationOverOpenEnemy();
    TestMidRangeCompromisedCoverBreak();

    if (g_failures == 0) {
        std::printf("[PASS] All 13 GRFS V11 AI Brain unit tests passed.\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d assertion(s) failed.\n", g_failures);
    return 1;
}
