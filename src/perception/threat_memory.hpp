#pragma once

#include <cstddef>
#include <cstdint>

namespace Perception {

inline constexpr size_t kMaxTrackedEnemies = 12u;

struct EnemySample {
    uintptr_t entity = 0;
    float     pos[3]{};
    float     vel[3]{};
    float     hp = 100.0f;
    bool      losClear = false;
    bool      isCrouched = false;
    bool      isProne = false;
    bool      inCover = false;
    bool      shotRecent = false;
    bool      sprintRecent = false;
    bool      isObjectiveUser = false;
    bool      nearObjective = false;
    bool      allyTargeting = false;
    bool      isCamper = false;
};

struct EnemyRecord {
    bool      valid = false;
    uintptr_t entity = 0;
    float     pos[3]{};
    float     vel[3]{};
    float     dist3d = 1e6f;
    float     hp = 100.0f;
    bool      losClear = false;
    bool      inPrimaryFov = false;
    bool      inPeriphFov = false;
    bool      closeAware = false;
    bool      isCrouched = false;
    bool      isProne = false;
    bool      inCover = false;
    bool      isFlankingCover = false;
    uint64_t  lastSeenMs = 0ull;
    uint64_t  lastHeardMs = 0ull;
    uint64_t  lastDamagedMeMs = 0ull;
    float     periphDwellSec = 0.0f;
    float     closeSenseSec = 0.0f;
    float     threatScore = -1e9f;
};

struct PerceptionInput {
    const float*       selfPos = nullptr;       // float[3]
    const float*       selfFacing = nullptr;    // float[3], nullable
    bool               inNativeCover = false;
    const float*       coverOutNormal = nullptr;// float[2], points FROM wall TOWARD bot/safe side (or wait: check convention!)
    const float*       coverThreatDir = nullptr;// float[2], unit dir FROM bot TOWARD cover's protected threat direction
    float              visionFovDeg = 125.0f;
    float              engageRangeM = 85.0f;
    float              closeSenseMaxM = 7.0f;
    float              hearGunshotM = 65.0f;
    float              hearSprintM = 18.0f;
    bool               justTookDamage = false;
    const float*       lastAttackerPos = nullptr; // float[3], nullable
    bool               hasAllyCallout = false;
    const float*       allyCalloutPos = nullptr;  // float[3], nullable
    bool               hasExplosionStimulus = false;
    const float*       explosionPos = nullptr;    // float[3], nullable
    uintptr_t          currentTargetEnt = 0;
    const EnemySample* enemies = nullptr;
    size_t             enemyCount = 0u;
    float              dtSec = 0.033f;
    uint64_t           nowMs = 0ull;
    uint32_t           botSeed = 1u;
};

struct ThreatEval {
    uintptr_t bestTargetEnt = 0;
    float     bestTargetDist3d = 1e6f;
    bool      bestTargetVisible = false;
    bool      bestTargetCloseAware = false;
    bool      cqbFlankEmergency = false;
    bool      emergencyBreakCover = false;
    bool      switchedForCqbFlank = false;
    bool      hasSearchStimulus = false;
    float     searchPos[3]{};
    float     searchRadiusM = 3.0f;
    float     stimulusUrgency = 0.0f; // 0..1
    uint64_t  stimulusTimestampMs = 0ull;
};

class BotThreatMemory {
public:
    void Reset() noexcept;

    ThreatEval Evaluate(const PerceptionInput& in) noexcept;

    const EnemyRecord* Records() const noexcept { return m_records; }
    size_t RecordCount() const noexcept { return kMaxTrackedEnemies; }
    const EnemyRecord* FindRecord(uintptr_t ent) const noexcept;

private:
    EnemyRecord m_records[kMaxTrackedEnemies]{};
    bool        m_hasAudioStimulus = false;
    float       m_audioOriginPos[3]{};
    float       m_audioBlurPos[3]{};
    float       m_audioBlurRadiusM = 2.5f;
    float       m_audioUrgency = 0.0f;
    uint64_t    m_audioStimulusMs = 0ull;
    uint64_t    m_audioExpireMs = 0ull;
    uint32_t    m_noiseSeq = 0u;

    void UpdateStimulus(const float srcPos[3],
                        float distM,
                        float urgency,
                        uint64_t ttlMs,
                        uint64_t nowMs,
                        uint32_t botSeed) noexcept;
};

} // namespace Perception
