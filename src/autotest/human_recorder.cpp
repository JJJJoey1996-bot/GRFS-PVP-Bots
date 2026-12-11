#include "autotest/human_recorder.hpp"
#include "core/logger.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace HumanRecorder {
namespace {

constexpr size_t kRingFrames = 16u; // 4.0 seconds @ 4Hz
constexpr float  kRadToDeg   = 57.2957795f;

struct RingFrame {
    bool      valid = false;
    double    tSec = 0.0;
    float     botPos[3]{};
    float     botFacing[3]{};
    float     botHp = 0.0f;
    bool      botInCover = false;
    uint8_t   tacState = 0u;
    uint8_t   combatState = 0u;
    uint8_t   v11Task = 0u;
    uint8_t   v11Role = 0u;
    bool      targetIsHuman = false;
    bool      botLos = false;
    bool      canPerceive = false;
    bool      heardClose = false;
    float     distToHuman = 0.0f;
    float     angleToHumanDeg = 0.0f;
    uint16_t  magAmmo = 0u;
    uint16_t  resAmmo = 0u;
    uint32_t  activeSlot = 0u;
    float     humanPos[3]{};
    float     humanSpeed = 0.0f;
    bool      humanCrouch = false;
    bool      humanProne = false;
    bool      humanSprint = false;
    bool      humanCover = false;
};

struct BotTrack {
    bool      wasAlive = false;
    uint32_t  lastTeam = 0u;
    uint8_t   lastClassId = 0u;
    uint8_t   lastPolicy = 0u;
    BotSample lastAliveSnap{};

    ULONGLONG firstHumanHitMs = 0ull;
    ULONGLONG lastHumanHitMs = 0ull;
    float     humanDmgAccum = 0.0f;
    uint32_t  humanHitsCount = 0u;

    static constexpr size_t kShotHistCap = 32u;
    ULONGLONG shotsAtHumanMs[kShotHistCap]{};
    size_t    shotHistHead = 0u;

    RingFrame ring[kRingFrames]{};
    size_t    ringHead = 0u;
    size_t    ringCount = 0u;
};

struct SuspectSummaryCounts {
    uint32_t noReactionClose = 0u;
    uint32_t noTurnAfterHit = 0u;
    uint32_t ignoredVisibleHuman = 0u;
    uint32_t openExposureLongRange = 0u;
    uint32_t zeroReturnFireFrontal = 0u;
    uint32_t emptyAmmoDeath = 0u;
};

struct TeamSpawnRecStats {
    uint32_t primary = 0u;
    uint32_t secondary = 0u;
    uint32_t squadSpawn = 0u;
    uint32_t antiCampRedirect = 0u;
};

struct KillForensicSummary {
    double   tSec = 0.0;
    uint32_t botSlot = 0u;
    uint32_t botTeam = 0u;
    uint8_t  botClass = 0u;
    uint8_t  botPolicy = 0u;
    float    killDistM = 0.0f;
    float    dzM = 0.0f;
    char     approachSector[8]{};
    char     humanPosture[16]{};
    bool     everPerceivedHuman4s = false;
    bool     everTargetedHuman4s = false;
    bool     everHadLos4s = false;
    float    minAngleToHuman4sDeg = 180.0f;
    uint32_t botShotsAtHuman4s = 0u;
    float    timeSinceFirstHitSec = 0.0f;
    bool     botWasInCover = false;
    uint8_t  botTacState = 0u;
    uint8_t  botV11Task = 0u;
    uint16_t botMag = 0u;
    uint16_t botRes = 0u;
    bool     flagNoReactionClose = false;
    bool     flagNoTurnAfterHit = false;
    bool     flagIgnoredVisibleHuman = false;
    bool     flagOpenExposureLongRange = false;
    bool     flagZeroReturnFireFrontal = false;
    bool     flagEmptyAmmoDeath = false;
    float    botPos[3]{};
    float    humanPos[3]{};
};

struct BotKillHumanSummary {
    double   tSec = 0.0;
    uint32_t killerSlot = 0u;
    uint32_t killerTeam = 0u;
    uint8_t  killerClass = 0u;
    float    distM = 0.0f;
    float    dzM = 0.0f;
    char     humanPosture[16]{};
    float    humanPos[3]{};
};

std::atomic<bool> g_active{ false };
std::mutex        g_mu;
std::wstring      g_replayPath;
std::wstring      g_summaryPath;
HANDLE            g_replayFile = INVALID_HANDLE_VALUE;
ULONGLONG         g_startMs = 0ull;
ULONGLONG         g_lastSampleMs = 0ull;
ULONGLONG         g_lastFlushMs = 0ull;
ULONGLONG         g_lastSummaryMs = 0ull;

BotTrack          g_bots[kMaxRecordedBots]{};
bool              g_prevHumanAlive = false;
HumanSample       g_lastHumanSnap{};
uint32_t          g_lastAttackerBotSlot = 0u;
ULONGLONG         g_lastAttackerBotMs = 0ull;

uint32_t          g_totalTicks = 0u;
uint32_t          g_humanKillsBot = 0u;
uint32_t          g_botKillsHuman = 0u;
uint32_t          g_otherBotDeaths = 0u;
SuspectSummaryCounts g_suspectTotals{};
TeamSpawnRecStats g_spawnStats[3]{};
std::vector<KillForensicSummary> g_humanKills;
std::vector<BotKillHumanSummary> g_botKills;

const char* ClassifyHumanPosture(const HumanSample& h) noexcept {
    if (h.isProne)     return "PRONE";
    if (h.inCover)     return "COVER";
    if (h.isSprinting) return "SPRINT";
    if (h.isCrouched)  return "CROUCH";
    return "STAND";
}

const char* ClassifyApproachSector(float angleBotToHumanDeg) noexcept {
    if (angleBotToHumanDeg <= 55.0f)  return "FRONT";
    if (angleBotToHumanDeg <= 125.0f) return "SIDE";
    return "REAR";
}

float ComputeAngleDeg(const float facing[3], const float from[3], const float to[3]) noexcept {
    const float dx = to[0] - from[0];
    const float dy = to[1] - from[1];
    const float d2 = std::sqrt(dx * dx + dy * dy);
    const float f2 = std::sqrt(facing[0] * facing[0] + facing[1] * facing[1]);
    if (d2 < 0.05f || f2 < 1e-4f) return 0.0f;
    const float dot = std::clamp((facing[0] / f2) * (dx / d2) + (facing[1] / f2) * (dy / d2), -1.0f, 1.0f);
    return std::acos(dot) * kRadToDeg;
}

uint32_t CountRecentShotsAtHuman(const BotTrack& bt, ULONGLONG nowMs, ULONGLONG windowMs) noexcept {
    uint32_t cnt = 0u;
    for (ULONGLONG ts : bt.shotsAtHumanMs) {
        if (ts != 0ull && nowMs >= ts && (nowMs - ts) <= windowMs) {
            ++cnt;
        }
    }
    return cnt;
}

void AppendJsonLineLocked(const std::string& line) noexcept {
    if (g_replayFile == INVALID_HANDLE_VALUE || line.empty()) return;
    DWORD written = 0u;
    WriteFile(g_replayFile, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

void WriteSummaryAtomicLocked(ULONGLONG nowMs) noexcept {
    if (g_summaryPath.empty()) return;
    const double elapsedSec = (g_startMs > 0ull && nowMs >= g_startMs)
        ? static_cast<double>(nowMs - g_startMs) * 0.001 : 0.0;

    std::string out;
    out.reserve(8192);
    char buf[1024]{};
    std::snprintf(
        buf, sizeof(buf),
        "{\n"
        "  \"sessionDurationSec\": %.2f,\n"
        "  \"ticksRecorded\": %u,\n"
        "  \"humanKillsBot\": %u,\n"
        "  \"botKillsHuman\": %u,\n"
        "  \"otherBotDeaths\": %u,\n"
        "  \"suspectTotals\": {\n"
        "    \"NO_REACTION_CLOSE\": %u,\n"
        "    \"NO_TURN_AFTER_HIT\": %u,\n"
        "    \"IGNORED_VISIBLE_HUMAN\": %u,\n"
        "    \"OPEN_EXPOSURE_LONG_RANGE\": %u,\n"
        "    \"ZERO_RETURN_FIRE_FRONTAL\": %u,\n"
        "    \"EMPTY_AMMO_DEATH\": %u\n"
        "  },\n"
        "  \"spawnStats\": {\n"
        "    \"team1\": { \"primary\": %u, \"secondary\": %u, \"squadSpawn\": %u, \"antiCampRedirect\": %u },\n"
        "    \"team2\": { \"primary\": %u, \"secondary\": %u, \"squadSpawn\": %u, \"antiCampRedirect\": %u }\n"
        "  },\n"
        "  \"humanKills\": [\n",
        elapsedSec,
        g_totalTicks,
        g_humanKillsBot,
        g_botKillsHuman,
        g_otherBotDeaths,
        g_suspectTotals.noReactionClose,
        g_suspectTotals.noTurnAfterHit,
        g_suspectTotals.ignoredVisibleHuman,
        g_suspectTotals.openExposureLongRange,
        g_suspectTotals.zeroReturnFireFrontal,
        g_suspectTotals.emptyAmmoDeath,
        g_spawnStats[1].primary, g_spawnStats[1].secondary, g_spawnStats[1].squadSpawn, g_spawnStats[1].antiCampRedirect,
        g_spawnStats[2].primary, g_spawnStats[2].secondary, g_spawnStats[2].squadSpawn, g_spawnStats[2].antiCampRedirect);
    out += buf;

    for (size_t k = 0u; k < g_humanKills.size(); ++k) {
        const auto& f = g_humanKills[k];
        std::string flags;
        auto addFlag = [&](bool cond, const char* name) {
            if (!cond) return;
            if (!flags.empty()) flags += ", ";
            flags += "\"";
            flags += name;
            flags += "\"";
        };
        addFlag(f.flagNoReactionClose, "NO_REACTION_CLOSE");
        addFlag(f.flagNoTurnAfterHit, "NO_TURN_AFTER_HIT");
        addFlag(f.flagIgnoredVisibleHuman, "IGNORED_VISIBLE_HUMAN");
        addFlag(f.flagOpenExposureLongRange, "OPEN_EXPOSURE_LONG_RANGE");
        addFlag(f.flagZeroReturnFireFrontal, "ZERO_RETURN_FIRE_FRONTAL");
        addFlag(f.flagEmptyAmmoDeath, "EMPTY_AMMO_DEATH");

        std::snprintf(
            buf, sizeof(buf),
            "    {\n"
            "      \"tSec\": %.2f, \"botSlot\": %u, \"team\": %u, \"classId\": %u, \"policy\": %u,\n"
            "      \"killDistM\": %.2f, \"dzM\": %.2f, \"approachSector\": \"%s\", \"humanPosture\": \"%s\",\n"
            "      \"everPerceivedHuman4s\": %s, \"everTargetedHuman4s\": %s, \"everHadLos4s\": %s,\n"
            "      \"minAngleToHuman4sDeg\": %.1f, \"botShotsAtHuman4s\": %u, \"timeSinceFirstHumanHitSec\": %.2f,\n"
            "      \"botWasInCover\": %s, \"botTacState\": %u, \"botV11Task\": %u, \"botMag\": %u, \"botRes\": %u,\n"
            "      \"botPos\": [%.2f, %.2f, %.2f], \"humanPos\": [%.2f, %.2f, %.2f],\n"
            "      \"suspectFlags\": [%s]\n"
            "    }%s\n",
            f.tSec, f.botSlot, f.botTeam, static_cast<uint32_t>(f.botClass), static_cast<uint32_t>(f.botPolicy),
            f.killDistM, f.dzM, f.approachSector, f.humanPosture,
            f.everPerceivedHuman4s ? "true" : "false",
            f.everTargetedHuman4s ? "true" : "false",
            f.everHadLos4s ? "true" : "false",
            f.minAngleToHuman4sDeg, f.botShotsAtHuman4s, f.timeSinceFirstHitSec,
            f.botWasInCover ? "true" : "false",
            static_cast<uint32_t>(f.botTacState),
            static_cast<uint32_t>(f.botV11Task),
            static_cast<uint32_t>(f.botMag),
            static_cast<uint32_t>(f.botRes),
            f.botPos[0], f.botPos[1], f.botPos[2],
            f.humanPos[0], f.humanPos[1], f.humanPos[2],
            flags.c_str(),
            (k + 1u < g_humanKills.size()) ? "," : "");
        out += buf;
    }

    out += "  ],\n  \"botKillsHumanEvents\": [\n";
    for (size_t k = 0u; k < g_botKills.size(); ++k) {
        const auto& bk = g_botKills[k];
        std::snprintf(
            buf, sizeof(buf),
            "    { \"tSec\": %.2f, \"killerSlot\": %u, \"team\": %u, \"classId\": %u, \"distM\": %.2f, \"dzM\": %.2f, \"humanPosture\": \"%s\", \"humanPos\": [%.2f, %.2f, %.2f] }%s\n",
            bk.tSec, bk.killerSlot, bk.killerTeam, static_cast<uint32_t>(bk.killerClass),
            bk.distM, bk.dzM, bk.humanPosture,
            bk.humanPos[0], bk.humanPos[1], bk.humanPos[2],
            (k + 1u < g_botKills.size()) ? "," : "");
        out += buf;
    }
    out += "  ]\n}\n";

    const std::wstring tmpPath = g_summaryPath + L".tmp";
    HANDLE h = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0u;
        WriteFile(h, out.data(), static_cast<DWORD>(out.size()), &w, nullptr);
        CloseHandle(h);
        MoveFileExW(tmpPath.c_str(), g_summaryPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }
}

void EmitHumanKillBotLocked(const BotTrack& bt,
                            const BotSample& deadSnap,
                            const HumanSample& human,
                            ULONGLONG nowMs) noexcept {
    const double tSec = (g_startMs > 0ull && nowMs >= g_startMs)
        ? static_cast<double>(nowMs - g_startMs) * 0.001 : 0.0;
    const BotSample& aliveRef = bt.lastAliveSnap.valid ? bt.lastAliveSnap : deadSnap;
    const bool hasDeadPos = (deadSnap.pos[0] != 0.0f || deadSnap.pos[1] != 0.0f || deadSnap.pos[2] != 0.0f);
    const float* finalBotPos = hasDeadPos ? deadSnap.pos : aliveRef.pos;

    const float dx = human.pos[0] - finalBotPos[0];
    const float dy = human.pos[1] - finalBotPos[1];
    const float dz = human.pos[2] - finalBotPos[2];
    const float killDistM = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float endAngleDeg = ComputeAngleDeg(aliveRef.facing, finalBotPos, human.pos);
    const char* sector = ClassifyApproachSector(endAngleDeg);
    const char* hPosture = ClassifyHumanPosture(human);

    bool everPerceived = aliveRef.canPerceiveHuman;
    bool everTargeted = aliveRef.targetIsHuman;
    bool everLos = aliveRef.botLosToHuman;
    float minAngle4s = endAngleDeg;

    for (size_t f = 0u; f < bt.ringCount; ++f) {
        const size_t idx = (bt.ringCount == kRingFrames) ? ((bt.ringHead + f) % kRingFrames) : f;
        const RingFrame& rf = bt.ring[idx];
        if (!rf.valid) continue;
        if (rf.canPerceive) everPerceived = true;
        if (rf.targetIsHuman) everTargeted = true;
        if (rf.botLos) everLos = true;
        if (rf.angleToHumanDeg < minAngle4s) minAngle4s = rf.angleToHumanDeg;
    }

    const uint32_t shotsAtHuman4s = CountRecentShotsAtHuman(bt, nowMs, 4000ull);
    const float sinceFirstHitSec = (bt.firstHumanHitMs > 0ull && nowMs >= bt.firstHumanHitMs)
        ? static_cast<float>(nowMs - bt.firstHumanHitMs) * 0.001f : 0.0f;

    KillForensicSummary sum{};
    sum.tSec = tSec;
    sum.botSlot = aliveRef.slot + 1u;
    sum.botTeam = aliveRef.team;
    sum.botClass = aliveRef.classId;
    sum.botPolicy = aliveRef.policy;
    sum.killDistM = killDistM;
    sum.dzM = dz;
    std::snprintf(sum.approachSector, sizeof(sum.approachSector), "%s", sector);
    std::snprintf(sum.humanPosture, sizeof(sum.humanPosture), "%s", hPosture);
    sum.everPerceivedHuman4s = everPerceived;
    sum.everTargetedHuman4s = everTargeted;
    sum.everHadLos4s = everLos;
    sum.minAngleToHuman4sDeg = minAngle4s;
    sum.botShotsAtHuman4s = shotsAtHuman4s;
    sum.timeSinceFirstHitSec = sinceFirstHitSec;
    sum.botWasInCover = aliveRef.inCover;
    sum.botTacState = aliveRef.tacState;
    sum.botV11Task = aliveRef.v11Task;
    sum.botMag = aliveRef.magAmmo;
    sum.botRes = aliveRef.resAmmo;
    sum.botPos[0] = finalBotPos[0]; sum.botPos[1] = finalBotPos[1]; sum.botPos[2] = finalBotPos[2];
    sum.humanPos[0] = human.pos[0]; sum.humanPos[1] = human.pos[1]; sum.humanPos[2] = human.pos[2];

    sum.flagNoReactionClose      = (killDistM <= 14.0f && !everPerceived && shotsAtHuman4s == 0u);
    sum.flagNoTurnAfterHit       = (sinceFirstHitSec >= 0.85f && minAngle4s > 45.0f);
    sum.flagIgnoredVisibleHuman  = (everLos && minAngle4s <= 60.0f && !everTargeted);
    sum.flagOpenExposureLongRange = (killDistM >= 40.0f && !aliveRef.inCover && everLos);
    sum.flagZeroReturnFireFrontal = (std::strcmp(sector, "FRONT") == 0 && everLos && shotsAtHuman4s == 0u);
    sum.flagEmptyAmmoDeath       = (aliveRef.magAmmo == 0u);

    ++g_humanKillsBot;
    if (sum.flagNoReactionClose)       ++g_suspectTotals.noReactionClose;
    if (sum.flagNoTurnAfterHit)        ++g_suspectTotals.noTurnAfterHit;
    if (sum.flagIgnoredVisibleHuman)   ++g_suspectTotals.ignoredVisibleHuman;
    if (sum.flagOpenExposureLongRange) ++g_suspectTotals.openExposureLongRange;
    if (sum.flagZeroReturnFireFrontal) ++g_suspectTotals.zeroReturnFireFrontal;
    if (sum.flagEmptyAmmoDeath)        ++g_suspectTotals.emptyAmmoDeath;

    if (g_humanKills.size() < 512u) {
        g_humanKills.push_back(sum);
    }

    std::string line;
    line.reserve(4096);
    char hdr[1024]{};
    std::snprintf(
        hdr, sizeof(hdr),
        "{\"type\":\"human_kill_bot\",\"tSec\":%.2f,\"botSlot\":%u,\"team\":%u,\"classId\":%u,\"policy\":%u,"
        "\"killDistM\":%.2f,\"dzM\":%.2f,\"approachSector\":\"%s\",\"humanPosture\":\"%s\","
        "\"everPerceived4s\":%s,\"everTargeted4s\":%s,\"everLos4s\":%s,\"minAngle4sDeg\":%.1f,"
        "\"shotsAtHuman4s\":%u,\"timeSinceFirstHitSec\":%.2f,\"botInCover\":%s,\"tacState\":%u,\"v11Task\":%u,"
        "\"mag\":%u,\"res\":%u,\"preDeathTimeline\":[",
        sum.tSec, sum.botSlot, sum.botTeam, static_cast<uint32_t>(sum.botClass), static_cast<uint32_t>(sum.botPolicy),
        sum.killDistM, sum.dzM, sum.approachSector, sum.humanPosture,
        everPerceived ? "true" : "false", everTargeted ? "true" : "false", everLos ? "true" : "false",
        minAngle4s, shotsAtHuman4s, sinceFirstHitSec,
        aliveRef.inCover ? "true" : "false", static_cast<uint32_t>(aliveRef.tacState), static_cast<uint32_t>(aliveRef.v11Task),
        static_cast<uint32_t>(aliveRef.magAmmo), static_cast<uint32_t>(aliveRef.resAmmo));
    line += hdr;

    for (size_t f = 0u; f < bt.ringCount; ++f) {
        const size_t idx = (bt.ringCount == kRingFrames) ? ((bt.ringHead + f) % kRingFrames) : f;
        const RingFrame& rf = bt.ring[idx];
        if (!rf.valid) continue;
        char fbuf[384]{};
        std::snprintf(
            fbuf, sizeof(fbuf),
            "%s{\"t\":%.2f,\"d\":%.1f,\"ang\":%.0f,\"los\":%u,\"perc\":%u,\"tgtH\":%u,\"cov\":%u,\"tac\":%u,\"task\":%u,\"hp\":%.0f,\"hSpd\":%.1f}",
            (f > 0u) ? "," : "",
            rf.tSec, rf.distToHuman, rf.angleToHumanDeg,
            rf.botLos ? 1u : 0u, rf.canPerceive ? 1u : 0u, rf.targetIsHuman ? 1u : 0u,
            rf.botInCover ? 1u : 0u, static_cast<uint32_t>(rf.tacState), static_cast<uint32_t>(rf.v11Task),
            rf.botHp, rf.humanSpeed);
        line += fbuf;
    }
    line += "]}\n";
    AppendJsonLineLocked(line);
    FlushFileBuffers(g_replayFile);
    WriteSummaryAtomicLocked(nowMs);
}

} // namespace

void Init(const Core::Config& cfg, const std::wstring& gameRoot) noexcept {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_replayFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_replayFile);
        g_replayFile = INVALID_HANDLE_VALUE;
    }
    std::memset(g_bots, 0, sizeof(g_bots));
    g_prevHumanAlive = false;
    g_lastHumanSnap = HumanSample{};
    g_lastAttackerBotSlot = 0u;
    g_lastAttackerBotMs = 0ull;
    g_totalTicks = 0u;
    g_humanKillsBot = 0u;
    g_botKillsHuman = 0u;
    g_otherBotDeaths = 0u;
    g_suspectTotals = SuspectSummaryCounts{};
    std::memset(g_spawnStats, 0, sizeof(g_spawnStats));
    g_humanKills.clear();
    g_botKills.clear();

    if (!cfg.humanMatchRecord || cfg.autoTestEnabled) {
        g_active.store(false, std::memory_order_release);
        return;
    }

    g_replayPath = gameRoot + L"GRFS_HumanMatch_Replay.jsonl";
    g_summaryPath = gameRoot + L"GRFS_HumanMatch_Summary.json";
    g_replayFile = CreateFileW(
        g_replayPath.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (g_replayFile == INVALID_HANDLE_VALUE) {
        g_active.store(false, std::memory_order_release);
        return;
    }

    const ULONGLONG nowMs = GetTickCount64();
    g_startMs = nowMs;
    g_lastSampleMs = 0ull;
    g_lastFlushMs = nowMs;
    g_lastSummaryMs = nowMs;

    char startLine[256]{};
    std::snprintf(
        startLine, sizeof(startLine),
        "{\"type\":\"session_start\",\"engageRangeM\":%.1f,\"visionFovDeg\":%.1f,\"closeSenseM\":%.1f,\"aiPolicy\":%u}\n",
        cfg.botEngageRangeMeters, cfg.botVisionFovDeg, cfg.botCloseSenseMeters, cfg.botAiPolicy);
    AppendJsonLineLocked(startLine);
    FlushFileBuffers(g_replayFile);
    WriteSummaryAtomicLocked(nowMs);
    g_active.store(true, std::memory_order_release);

    Core::Logger::Log("RECORDER", "HumanMatchRecorder active -> %S", g_replayPath.c_str());
    Core::Logger::Flush();
}

void Shutdown() noexcept {
    if (!g_active.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    const ULONGLONG nowMs = GetTickCount64();
    WriteSummaryAtomicLocked(nowMs);
    if (g_replayFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_replayFile);
        CloseHandle(g_replayFile);
        g_replayFile = INVALID_HANDLE_VALUE;
    }
}

bool IsActive() noexcept {
    return g_active.load(std::memory_order_acquire);
}

void OnBotDamaged(uint32_t botSlot,
                  float dmg,
                  float /*hpAfter*/,
                  const BotSample& snap,
                  const HumanSample& human,
                  ULONGLONG nowMs) noexcept {
    if (!g_active.load(std::memory_order_acquire) || botSlot >= kMaxRecordedBots || dmg <= 0.5f) return;
    if (!human.valid || !human.alive || human.team == 0u || human.team == snap.team) return;

    const float angHumanToBot = ComputeAngleDeg(human.facing, human.pos, snap.pos);
    const float dx = snap.pos[0] - human.pos[0];
    const float dy = snap.pos[1] - human.pos[1];
    const float dz = snap.pos[2] - human.pos[2];
    const float distM = std::sqrt(dx * dx + dy * dy + dz * dz);

    const bool hitByHuman =
        (human.shotRecent && angHumanToBot <= 28.0f) ||
        (human.shotRecent && distM <= 12.0f) ||
        (distM <= 3.2f && angHumanToBot <= 60.0f);
    if (!hitByHuman) return;

    std::lock_guard<std::mutex> lock(g_mu);
    BotTrack& bt = g_bots[botSlot];
    if (bt.lastHumanHitMs == 0ull || (nowMs >= bt.lastHumanHitMs && (nowMs - bt.lastHumanHitMs) > 6000ull)) {
        bt.firstHumanHitMs = nowMs;
        bt.humanDmgAccum = 0.0f;
        bt.humanHitsCount = 0u;
    }
    bt.lastHumanHitMs = nowMs;
    bt.humanDmgAccum += dmg;
    ++bt.humanHitsCount;
}

void OnBotFiredAtHuman(uint32_t botSlot, ULONGLONG nowMs) noexcept {
    if (!g_active.load(std::memory_order_acquire) || botSlot >= kMaxRecordedBots) return;
    std::lock_guard<std::mutex> lock(g_mu);
    BotTrack& bt = g_bots[botSlot];
    bt.shotsAtHumanMs[bt.shotHistHead] = nowMs;
    bt.shotHistHead = (bt.shotHistHead + 1u) % BotTrack::kShotHistCap;
    g_lastAttackerBotSlot = botSlot;
    g_lastAttackerBotMs = nowMs;
}

void OnHumanDamaged(float dmg,
                    float /*hpAfter*/,
                    const HumanSample& human,
                    const BotSample* bots,
                    size_t botCount,
                    ULONGLONG nowMs) noexcept {
    if (!g_active.load(std::memory_order_acquire) || dmg <= 0.5f || !human.valid) return;
    std::lock_guard<std::mutex> lock(g_mu);

    // Find enemy bot most likely responsible (preferring recent shooter at human, then targeting-human enemy)
    uint32_t bestSlot = g_lastAttackerBotSlot;
    bool found = (g_lastAttackerBotMs != 0ull && nowMs >= g_lastAttackerBotMs && (nowMs - g_lastAttackerBotMs) <= 1500ull);
    if (!found && bots && botCount > 0u) {
        float bestD = 1e9f;
        const size_t n = (std::min)(botCount, kMaxRecordedBots);
        for (size_t k = 0u; k < n; ++k) {
            const auto& b = bots[k];
            if (!b.valid || !b.alive || b.team == human.team) continue;
            if (b.targetIsHuman && b.distToHuman < bestD) {
                bestD = b.distToHuman;
                bestSlot = b.slot;
                found = true;
            }
        }
    }
    if (found) {
        g_lastAttackerBotSlot = bestSlot;
        g_lastAttackerBotMs = nowMs;
    }
}

void OnTick(const HumanSample& human,
            const BotSample* bots,
            size_t botCount,
            ULONGLONG nowMs) noexcept {
    if (!g_active.load(std::memory_order_acquire)) return;

    std::lock_guard<std::mutex> lock(g_mu);
    const double tSec = (g_startMs > 0ull && nowMs >= g_startMs)
        ? static_cast<double>(nowMs - g_startMs) * 0.001 : 0.0;
    const size_t n = (bots && botCount > 0u) ? (std::min)(botCount, kMaxRecordedBots) : 0u;

    // 1. Check Bot deaths immediately on every tick so we never miss a death frame
    for (size_t k = 0u; k < n; ++k) {
        const BotSample& s = bots[k];
        if (!s.valid || s.slot >= kMaxRecordedBots) continue;
        BotTrack& bt = g_bots[s.slot];

        if (bt.wasAlive && !s.alive) {
            const bool killedByHuman = human.valid && (human.team != 0u) && (human.team != bt.lastTeam) &&
                                       (bt.lastHumanHitMs != 0ull && nowMs >= bt.lastHumanHitMs && (nowMs - bt.lastHumanHitMs) <= 5000ull);
            if (killedByHuman) {
                EmitHumanKillBotLocked(bt, s, human, nowMs);
            } else {
                ++g_otherBotDeaths;
            }
            bt.firstHumanHitMs = 0ull;
            bt.lastHumanHitMs = 0ull;
            bt.humanDmgAccum = 0.0f;
            bt.humanHitsCount = 0u;
            bt.ringHead = 0u;
            bt.ringCount = 0u;
        }
        bt.wasAlive = s.alive;
        if (s.alive) {
            bt.lastTeam = s.team;
            bt.lastClassId = s.classId;
            bt.lastPolicy = s.policy;
            bt.lastAliveSnap = s;
        }
    }

    // 2. Check Human death
    if (g_prevHumanAlive && human.valid && !human.alive) {
        const HumanSample& hRef = (human.pos[0] != 0.0f || human.pos[1] != 0.0f) ? human : g_lastHumanSnap;
        BotKillHumanSummary bk{};
        bk.tSec = tSec;
        std::snprintf(bk.humanPosture, sizeof(bk.humanPosture), "%s", ClassifyHumanPosture(hRef));
        bk.humanPos[0] = hRef.pos[0];
        bk.humanPos[1] = hRef.pos[1];
        bk.humanPos[2] = hRef.pos[2];

        bool picked = false;
        if (g_lastAttackerBotMs != 0ull && nowMs >= g_lastAttackerBotMs && (nowMs - g_lastAttackerBotMs) <= 3500ull &&
            g_lastAttackerBotSlot < kMaxRecordedBots) {
            const BotSample& kb = g_bots[g_lastAttackerBotSlot].lastAliveSnap;
            if (kb.valid) {
                const float kdx = hRef.pos[0] - kb.pos[0];
                const float kdy = hRef.pos[1] - kb.pos[1];
                const float kdz = hRef.pos[2] - kb.pos[2];
                bk.killerSlot = kb.slot + 1u;
                bk.killerTeam = kb.team;
                bk.killerClass = kb.classId;
                bk.distM = std::sqrt(kdx * kdx + kdy * kdy + kdz * kdz);
                bk.dzM = kdz;
                picked = true;
            }
        }
        if (!picked) {
            float bestD = 1e9f;
            for (size_t k = 0u; k < n; ++k) {
                const auto& b = bots[k];
                if (!b.valid || !b.alive || b.team == hRef.team) continue;
                const float kdx = hRef.pos[0] - b.pos[0];
                const float kdy = hRef.pos[1] - b.pos[1];
                const float kdz = hRef.pos[2] - b.pos[2];
                const float d3 = std::sqrt(kdx * kdx + kdy * kdy + kdz * kdz);
                if (d3 < bestD) {
                    bestD = d3;
                    bk.killerSlot = b.slot + 1u;
                    bk.killerTeam = b.team;
                    bk.killerClass = b.classId;
                    bk.distM = d3;
                    bk.dzM = kdz;
                }
            }
        }
        ++g_botKillsHuman;
        if (g_botKills.size() < 512u) {
            g_botKills.push_back(bk);
        }
        char line[384]{};
        std::snprintf(
            line, sizeof(line),
            "{\"type\":\"bot_kill_human\",\"tSec\":%.2f,\"killerSlot\":%u,\"team\":%u,\"classId\":%u,\"distM\":%.2f,\"dzM\":%.2f,\"humanPosture\":\"%s\"}\n",
            bk.tSec, bk.killerSlot, bk.killerTeam, static_cast<uint32_t>(bk.killerClass), bk.distM, bk.dzM, bk.humanPosture);
        AppendJsonLineLocked(line);
        FlushFileBuffers(g_replayFile);
        WriteSummaryAtomicLocked(nowMs);
    }
    if (human.valid) {
        g_prevHumanAlive = human.alive;
        if (human.alive) g_lastHumanSnap = human;
    }

    // 3. 4Hz (250ms) state sample + ring-buffer push + stream line
    if (g_lastSampleMs == 0ull || (nowMs >= g_lastSampleMs && (nowMs - g_lastSampleMs) >= 250ull)) {
        g_lastSampleMs = nowMs;
        ++g_totalTicks;

        std::string tickLine;
        tickLine.reserve(2048);
        char hbuf[384]{};
        std::snprintf(
            hbuf, sizeof(hbuf),
            "{\"type\":\"tick\",\"t\":%.2f,\"h\":{\"ok\":%u,\"al\":%u,\"tm\":%u,\"hp\":%.0f,\"pos\":[%.1f,%.1f,%.1f],\"spd\":%.1f,\"post\":\"%s\",\"shot\":%u,\"mag\":%u},\"bots\":[",
            tSec, human.valid ? 1u : 0u, human.alive ? 1u : 0u, human.team, human.hp,
            human.pos[0], human.pos[1], human.pos[2], human.speed,
            ClassifyHumanPosture(human), human.shotRecent ? 1u : 0u, static_cast<uint32_t>(human.magAmmo));
        tickLine += hbuf;

        bool firstBotOut = true;
        for (size_t k = 0u; k < n; ++k) {
            const BotSample& s = bots[k];
            if (!s.valid || s.slot >= kMaxRecordedBots) continue;
            BotTrack& bt = g_bots[s.slot];

            if (s.alive) {
                RingFrame rf{};
                rf.valid = true;
                rf.tSec = tSec;
                rf.botPos[0] = s.pos[0]; rf.botPos[1] = s.pos[1]; rf.botPos[2] = s.pos[2];
                rf.botFacing[0] = s.facing[0]; rf.botFacing[1] = s.facing[1]; rf.botFacing[2] = s.facing[2];
                rf.botHp = s.hp;
                rf.botInCover = s.inCover;
                rf.tacState = s.tacState;
                rf.combatState = s.combatState;
                rf.v11Task = s.v11Task;
                rf.v11Role = s.v11Role;
                rf.targetIsHuman = s.targetIsHuman;
                rf.botLos = s.botLosToHuman;
                rf.canPerceive = s.canPerceiveHuman;
                rf.heardClose = s.heardClose;
                rf.distToHuman = s.distToHuman;
                rf.angleToHumanDeg = s.angleBotToHumanDeg;
                rf.magAmmo = s.magAmmo;
                rf.resAmmo = s.resAmmo;
                rf.activeSlot = s.activeSlot;
                rf.humanPos[0] = human.pos[0]; rf.humanPos[1] = human.pos[1]; rf.humanPos[2] = human.pos[2];
                rf.humanSpeed = human.speed;
                rf.humanCrouch = human.isCrouched;
                rf.humanProne = human.isProne;
                rf.humanSprint = human.isSprinting;
                rf.humanCover = human.inCover;

                bt.ring[bt.ringHead] = rf;
                bt.ringHead = (bt.ringHead + 1u) % kRingFrames;
                if (bt.ringCount < kRingFrames) ++bt.ringCount;
            }

            char bbuf[256]{};
            std::snprintf(
                bbuf, sizeof(bbuf),
                "%s{\"s\":%u,\"tm\":%u,\"c\":%u,\"p\":%u,\"al\":%u,\"hp\":%.0f,\"pos\":[%.1f,%.1f,%.1f],\"cov\":%u,\"tac\":%u,\"tsk\":%u,\"dH\":%.1f,\"angH\":%.0f,\"losH\":%u,\"percH\":%u,\"tgtH\":%u,\"mag\":%u}",
                firstBotOut ? "" : ",",
                s.slot + 1u, s.team, static_cast<uint32_t>(s.classId), static_cast<uint32_t>(s.policy),
                s.alive ? 1u : 0u, s.hp,
                s.pos[0], s.pos[1], s.pos[2],
                s.inCover ? 1u : 0u, static_cast<uint32_t>(s.tacState), static_cast<uint32_t>(s.v11Task),
                s.distToHuman, s.angleBotToHumanDeg,
                s.botLosToHuman ? 1u : 0u, s.canPerceiveHuman ? 1u : 0u, s.targetIsHuman ? 1u : 0u,
                static_cast<uint32_t>(s.magAmmo));
            tickLine += bbuf;
            firstBotOut = false;
        }
        tickLine += "]}\n";
        AppendJsonLineLocked(tickLine);
    }

    if (nowMs >= g_lastFlushMs && (nowMs - g_lastFlushMs) >= 5000ull) {
        g_lastFlushMs = nowMs;
        if (g_replayFile != INVALID_HANDLE_VALUE) {
            FlushFileBuffers(g_replayFile);
        }
    }
    if (nowMs >= g_lastSummaryMs && (nowMs - g_lastSummaryMs) >= 15000ull) {
        g_lastSummaryMs = nowMs;
        WriteSummaryAtomicLocked(nowMs);
    }
}

void OnBotSpawned(uint32_t team,
                  bool isSecondary,
                  bool isSquadSpawn,
                  bool antiCampRedirect,
                  const float pos[3],
                  ULONGLONG nowMs) noexcept {
    if (!g_active.load(std::memory_order_acquire) || (team != 1u && team != 2u) || !pos) return;
    std::lock_guard<std::mutex> lock(g_mu);
    TeamSpawnRecStats& st = g_spawnStats[team];
    if (isSquadSpawn) {
        ++st.squadSpawn;
    } else if (isSecondary) {
        ++st.secondary;
    } else {
        ++st.primary;
    }
    if (antiCampRedirect) {
        ++st.antiCampRedirect;
    }
    const double tSec = (g_startMs > 0ull && nowMs >= g_startMs)
        ? static_cast<double>(nowMs - g_startMs) * 0.001 : 0.0;
    const char* srcStr = isSquadSpawn ? "squad" : (isSecondary ? "secondary" : "primary");
    char line[256]{};
    std::snprintf(
        line, sizeof(line),
        "{\"type\":\"bot_spawn\",\"tSec\":%.2f,\"team\":%u,\"src\":\"%s\",\"antiCamp\":%s,\"pos\":[%.1f,%.1f,%.1f]}\n",
        tSec, team, srcStr, antiCampRedirect ? "true" : "false", pos[0], pos[1], pos[2]);
    AppendJsonLineLocked(line);
}

} // namespace HumanRecorder
