#include "perception/threat_memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Perception {
namespace {

constexpr float kDegToRad = 0.0174532925f;

float HashToUnitSigned(uint32_t x) noexcept {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    const float u = static_cast<float>(x & 0xFFFFu) / 65535.0f;
    return u * 2.0f - 1.0f;
}

} // namespace

void BotThreatMemory::Reset() noexcept {
    std::memset(m_records, 0, sizeof(m_records));
    m_hasAudioStimulus = false;
    m_audioOriginPos[0] = m_audioOriginPos[1] = m_audioOriginPos[2] = 0.0f;
    m_audioBlurPos[0] = m_audioBlurPos[1] = m_audioBlurPos[2] = 0.0f;
    m_audioBlurRadiusM = 2.5f;
    m_audioUrgency = 0.0f;
    m_audioStimulusMs = 0ull;
    m_audioExpireMs = 0ull;
    m_noiseSeq = 0u;
}

const EnemyRecord* BotThreatMemory::FindRecord(uintptr_t ent) const noexcept {
    if (!ent) return nullptr;
    for (const auto& r : m_records) {
        if (r.valid && r.entity == ent) return &r;
    }
    return nullptr;
}

void BotThreatMemory::UpdateStimulus(const float srcPos[3],
                                     float distM,
                                     float urgency,
                                     uint64_t ttlMs,
                                     uint64_t nowMs,
                                     uint32_t botSeed) noexcept {
    if (!srcPos) return;
    const bool expired = !m_hasAudioStimulus || (nowMs >= m_audioExpireMs);
    const bool rateLimited = !expired && (urgency < 0.99f) && (nowMs >= m_audioStimulusMs) && ((nowMs - m_audioStimulusMs) < 4000ull);
    const bool stronger = urgency >= (m_audioUrgency - 0.10f);
    if (rateLimited || (!expired && !stronger)) return;

    const float blurR = std::clamp(distM * 0.14f, 1.2f, 6.5f);
    ++m_noiseSeq;
    const uint32_t h0 = botSeed * 2654435761u + m_noiseSeq * 747796405u;
    const uint32_t h1 = h0 ^ 0x9E3779B9u;
    const float ang = HashToUnitSigned(h0) * 3.1415926f;
    const float mag = (0.35f + 0.65f * std::fabs(HashToUnitSigned(h1))) * blurR;

    m_hasAudioStimulus = true;
    m_audioOriginPos[0] = srcPos[0];
    m_audioOriginPos[1] = srcPos[1];
    m_audioOriginPos[2] = srcPos[2];
    m_audioBlurPos[0] = srcPos[0] + std::cos(ang) * mag;
    m_audioBlurPos[1] = srcPos[1] + std::sin(ang) * mag;
    m_audioBlurPos[2] = srcPos[2];
    m_audioBlurRadiusM = blurR;
    m_audioUrgency = urgency;
    m_audioStimulusMs = nowMs;
    m_audioExpireMs = nowMs + ttlMs;
}

ThreatEval BotThreatMemory::Evaluate(const PerceptionInput& in) noexcept {
    ThreatEval out{};
    if (!in.selfPos) return out;

    const float dt = std::clamp(in.dtSec, 0.001f, 0.25f);
    const float clampedFov = std::clamp(in.visionFovDeg, 70.0f, 145.0f);
    const float primaryHalfCos = std::cos((clampedFov * 0.5f) * kDegToRad);
    const float periphHalfCos = std::cos(82.0f * kDegToRad);
    const float effCloseMax = std::clamp(in.closeSenseMaxM, 3.5f, 10.0f);

    bool hasFacing2d = false;
    float f2x = 1.0f, f2y = 0.0f;
    if (in.selfFacing) {
        const float fl = std::sqrt(in.selfFacing[0] * in.selfFacing[0] + in.selfFacing[1] * in.selfFacing[1]);
        if (fl > 1e-4f) {
            f2x = in.selfFacing[0] / fl;
            f2y = in.selfFacing[1] / fl;
            hasFacing2d = true;
        }
    }

    bool hasCoverThreatDir = false;
    float ctdx = 1.0f, ctdy = 0.0f;
    if (in.inNativeCover && in.coverThreatDir) {
        const float cl = std::sqrt(in.coverThreatDir[0] * in.coverThreatDir[0] + in.coverThreatDir[1] * in.coverThreatDir[1]);
        if (cl > 1e-4f) {
            ctdx = in.coverThreatDir[0] / cl;
            ctdy = in.coverThreatDir[1] / cl;
            hasCoverThreatDir = true;
        }
    }

    const size_t nEnemies = std::min(in.enemyCount, kMaxTrackedEnemies);

    // Mark stale records if enemy vanished from current sample list
    for (auto& rec : m_records) {
        if (!rec.valid) continue;
        bool stillPresent = false;
        for (size_t e = 0; e < nEnemies; ++e) {
            if (in.enemies[e].entity == rec.entity && in.enemies[e].entity != 0) {
                stillPresent = true;
                break;
            }
        }
        if (!stillPresent) {
            rec.valid = false;
        }
    }

    uintptr_t likelyAttackerEnt = 0;
    if (in.justTookDamage) {
        if (in.lastAttackerPos != nullptr) {
            float bestAtkDistSq = 6.5f * 6.5f;
            for (size_t e = 0; e < nEnemies; ++e) {
                const EnemySample& s = in.enemies[e];
                if (!s.entity) continue;
                const float adx = s.pos[0] - in.lastAttackerPos[0];
                const float ady = s.pos[1] - in.lastAttackerPos[1];
                const float adz = s.pos[2] - in.lastAttackerPos[2];
                const float ad2 = adx * adx + ady * ady + adz * adz;
                if (ad2 <= bestAtkDistSq) {
                    bestAtkDistSq = ad2;
                    likelyAttackerEnt = s.entity;
                }
            }
        }
        if (likelyAttackerEnt == 0) {
            float bestShotDistSq = 1e12f;
            for (size_t e = 0; e < nEnemies; ++e) {
                const EnemySample& s = in.enemies[e];
                if (!s.entity || !s.losClear || !s.shotRecent) continue;
                const float adx = s.pos[0] - in.selfPos[0];
                const float ady = s.pos[1] - in.selfPos[1];
                const float adz = s.pos[2] - in.selfPos[2];
                const float ad2 = adx * adx + ady * ady + adz * adz;
                if (ad2 < bestShotDistSq) {
                    bestShotDistSq = ad2;
                    likelyAttackerEnt = s.entity;
                }
            }
        }
    }

    bool anyVisiblePrimary = false;
    float strongestAudioDist = 1e6f;
    float strongestAudioUrgency = 0.0f;
    const float* strongestAudioPos = nullptr;

    for (size_t e = 0; e < nEnemies; ++e) {
        const EnemySample& s = in.enemies[e];
        if (!s.entity) continue;

        // Find or allocate slot in m_records
        EnemyRecord* rec = nullptr;
        size_t freeIdx = kMaxTrackedEnemies;
        for (size_t r = 0; r < kMaxTrackedEnemies; ++r) {
            if (m_records[r].valid && m_records[r].entity == s.entity) {
                rec = &m_records[r];
                break;
            }
            if (!m_records[r].valid && freeIdx == kMaxTrackedEnemies) {
                freeIdx = r;
            }
        }
        if (!rec) {
            if (freeIdx == kMaxTrackedEnemies) freeIdx = 0u;
            rec = &m_records[freeIdx];
            std::memset(rec, 0, sizeof(*rec));
            rec->valid = true;
            rec->entity = s.entity;
        }

        rec->pos[0] = s.pos[0];
        rec->pos[1] = s.pos[1];
        rec->pos[2] = s.pos[2];
        rec->vel[0] = s.vel[0];
        rec->vel[1] = s.vel[1];
        rec->vel[2] = s.vel[2];
        rec->hp = s.hp;
        rec->losClear = s.losClear;
        rec->isCrouched = s.isCrouched;
        rec->isProne = s.isProne;
        rec->inCover = s.inCover;

        const float dx = s.pos[0] - in.selfPos[0];
        const float dy = s.pos[1] - in.selfPos[1];
        const float dz = s.pos[2] - in.selfPos[2];
        const float dist2d = std::sqrt(dx * dx + dy * dy);
        const float dist3d = std::sqrt(dx * dx + dy * dy + dz * dz);
        rec->dist3d = dist3d;

        const float speed = std::sqrt(s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1] + s.vel[2] * s.vel[2]);
        float facingDot = 1.0f;
        if (hasFacing2d && dist2d > 0.05f) {
            facingDot = f2x * (dx / dist2d) + f2y * (dy / dist2d);
        }

        const bool inCoverFront = hasCoverThreatDir && dist2d > 0.2f &&
                                  ((ctdx * (dx / dist2d) + ctdy * (dy / dist2d)) >= 0.02f);
        rec->inPrimaryFov = (!hasFacing2d) || (facingDot >= primaryHalfCos) || inCoverFront;

        const bool inPeriphZone = hasFacing2d && !rec->inPrimaryFov && (facingDot >= periphHalfCos);
        if (inPeriphZone && s.losClear && (speed > 1.4f || dist3d <= 14.0f)) {
            rec->periphDwellSec += dt;
        } else {
            rec->periphDwellSec = std::max(0.0f, rec->periphDwellSec - dt * 1.5f);
        }
        rec->inPeriphFov = (rec->periphDwellSec >= 0.35f);

        // Close-range 360-deg proximity / footstep awareness (solves "passerby ignored in combat" while respecting stealth)
        const bool isStealthSlow = (s.isCrouched || s.isProne) && (speed < 1.15f) && !s.shotRecent;
        bool closeAccumulate = false;
        float closeThresholdSec = 0.25f;

        if (dist3d <= 3.5f && (!isStealthSlow || dist3d <= 2.3f || s.losClear)) {
            closeAccumulate = true;
            closeThresholdSec = 0.10f;
        } else if (dist3d <= effCloseMax) {
            if (s.sprintRecent || speed >= 3.0f) {
                closeAccumulate = true;
                closeThresholdSec = 0.12f;
            } else if (!isStealthSlow && (speed >= 1.15f || (s.losClear && dist3d <= 6.2f))) {
                closeAccumulate = true;
                closeThresholdSec = 0.28f;
            }
        }

        if (closeAccumulate) {
            rec->closeSenseSec += dt;
        } else {
            rec->closeSenseSec = std::max(0.0f, rec->closeSenseSec - dt * 2.0f);
        }
        rec->closeAware = (rec->closeSenseSec >= closeThresholdSec) ||
                          (dist3d <= 2.5f && !isStealthSlow);

        // Acoustic detection
        const bool heardShot = s.shotRecent && dist3d <= in.hearGunshotM;
        const bool heardSprint = (s.sprintRecent || speed >= 3.4f) && dist3d <= in.hearSprintM;
        if (heardShot || heardSprint || (rec->closeAware && !rec->inPrimaryFov)) {
            rec->lastHeardMs = in.nowMs;
            const float urg = heardShot ? std::clamp(1.0f - dist3d / std::max(10.0f, in.hearGunshotM), 0.35f, 0.95f)
                                        : (rec->closeAware ? 0.90f : 0.72f);
            if (urg > strongestAudioUrgency || (urg == strongestAudioUrgency && dist3d < strongestAudioDist)) {
                strongestAudioUrgency = urg;
                strongestAudioDist = dist3d;
                strongestAudioPos = s.pos;
            }
        }

        if (s.entity == likelyAttackerEnt && likelyAttackerEnt != 0) {
            rec->lastDamagedMeMs = in.nowMs;
        }
        const bool recentlyDamagedMe =
            (rec->lastDamagedMeMs != 0ull && in.nowMs >= rec->lastDamagedMeMs && (in.nowMs - rec->lastDamagedMeMs) <= 2600ull);

        if (s.losClear && dist3d <= in.engageRangeM &&
            (rec->inPrimaryFov || rec->inPeriphFov || rec->closeAware || recentlyDamagedMe)) {
            rec->lastSeenMs = in.nowMs;
            anyVisiblePrimary = true;
        }

        // Cover flanking detection (close bypass OR active mid-range flank/crossfire fire hitting us in cover)
        rec->isFlankingCover = false;
        if (hasCoverThreatDir && dist2d > 0.2f) {
            const float covDot = ctdx * (dx / dist2d) + ctdy * (dy / dist2d);
            if (dist3d <= 12.0f && std::fabs(dz) <= 5.0f && covDot < -0.10f &&
                (s.losClear || rec->closeAware || heardShot || heardSprint)) {
                rec->isFlankingCover = true;
            } else if (in.inNativeCover && recentlyDamagedMe && s.losClear &&
                       dist3d <= 45.0f && std::fabs(dz) <= 6.0f && covDot < 0.30f) {
                rec->isFlankingCover = true;
            }
        }

        // Threat scoring: base tactical score + active retaliation + decisive CQB / flank override
        const float maxScoreDist = std::clamp(in.engageRangeM, 90.0f, 350.0f);
        float score = 90.0f - std::clamp(dist3d, 0.0f, maxScoreDist) * (90.0f / maxScoreDist);
        const bool canEngage = s.losClear && dist3d <= in.engageRangeM &&
                               (rec->inPrimaryFov || rec->inPeriphFov || rec->closeAware || recentlyDamagedMe);
        if (canEngage) {
            score += 150.0f;
            if (recentlyDamagedMe) score += 240.0f;
            if (inCoverFront) score += 22.0f;
            if (!s.inCover) score += 32.0f;
            if (!s.inCover && dist3d <= 18.0f) {
                score += 85.0f + (18.0f - dist3d) * 6.5f;
            } else if (s.inCover && dist3d > 14.0f && !recentlyDamagedMe) {
                score -= 28.0f;
            }
            if (!s.inCover && s.hp > 0.0f && s.hp < 45.0f && dist3d <= 26.0f) {
                score += 65.0f;
            }
            if (s.hp > 0.0f && s.hp < 45.0f) score += 40.0f;
            else if (s.hp > 0.0f && s.hp < 70.0f) score += 18.0f;
            if (s.isObjectiveUser) score += 105.0f;
            else if (s.nearObjective) score += 25.0f;
            if (s.allyTargeting) score += 20.0f;
            if (s.isCamper) score += 35.0f;
        } else if (rec->closeAware) {
            score += 135.0f;
        }

        // CQB emergency bonus so a close flanker/passerby decisively beats a distant frontal enemy
        if (dist3d <= 9.0f && s.losClear && (rec->inPrimaryFov || rec->inPeriphFov || rec->closeAware || heardShot || heardSprint)) {
            score += 220.0f + (9.0f - dist3d) * 28.0f;
        } else if (dist3d <= 4.5f && (rec->closeAware || rec->isFlankingCover)) {
            score += 110.0f + (4.5f - dist3d) * 20.0f;
        }
        if (rec->isFlankingCover) {
            score += 180.0f;
        }

        if (s.entity == in.currentTargetEnt) {
            // Sticky hysteresis only applies if this target isn't eclipsed by a CQB threat
            score += 15.0f;
        }
        if (hasFacing2d && facingDot >= primaryHalfCos) {
            score += 22.0f;
        }

        rec->threatScore = score;
    }

    // Update SAIN-style fuzzy audio stimulus
    if (in.justTookDamage && in.lastAttackerPos) {
        const float adx = in.lastAttackerPos[0] - in.selfPos[0];
        const float ady = in.lastAttackerPos[1] - in.selfPos[1];
        const float aDist = std::sqrt(adx * adx + ady * ady);
        UpdateStimulus(in.lastAttackerPos, aDist, 1.0f, 7000ull, in.nowMs, in.botSeed);
    } else if (strongestAudioPos) {
        UpdateStimulus(strongestAudioPos, strongestAudioDist, strongestAudioUrgency, 6000ull, in.nowMs, in.botSeed);
    } else if (in.hasExplosionStimulus && in.explosionPos) {
        const float edx = in.explosionPos[0] - in.selfPos[0];
        const float edy = in.explosionPos[1] - in.selfPos[1];
        const float eDist = std::sqrt(edx * edx + edy * edy);
        UpdateStimulus(in.explosionPos, eDist, 0.78f, 5500ull, in.nowMs, in.botSeed);
    } else if (in.hasAllyCallout && in.allyCalloutPos) {
        const float cdx = in.allyCalloutPos[0] - in.selfPos[0];
        const float cdy = in.allyCalloutPos[1] - in.selfPos[1];
        const float cDist = std::sqrt(cdx * cdx + cdy * cdy);
        UpdateStimulus(in.allyCalloutPos, cDist, 0.55f, 5000ull, in.nowMs, in.botSeed);
    }

    if (anyVisiblePrimary && m_hasAudioStimulus && (in.nowMs - m_audioStimulusMs) > 800ull) {
        // Clear old unengaged audio search once we have clear direct sight
        m_hasAudioStimulus = false;
    }

    // Pick highest scoring threat
    const EnemyRecord* best = nullptr;
    for (const auto& rec : m_records) {
        if (!rec.valid) continue;
        if (!best || rec.threatScore > best->threatScore) {
            best = &rec;
        }
    }

    if (best) {
        const bool bestRecentlyDamaged =
            (best->lastDamagedMeMs != 0ull && in.nowMs >= best->lastDamagedMeMs && (in.nowMs - best->lastDamagedMeMs) <= 2600ull);
        out.bestTargetEnt = best->entity;
        out.bestTargetDist3d = best->dist3d;
        out.bestTargetVisible = best->losClear &&
                                (best->inPrimaryFov || best->inPeriphFov || best->closeAware || bestRecentlyDamaged) &&
                                (best->dist3d <= in.engageRangeM);
        out.bestTargetCloseAware = best->closeAware;

        const bool closeEmergency = (best->dist3d <= 9.0f) &&
                                    (best->closeAware || best->isFlankingCover ||
                                     (best->losClear && (best->inPrimaryFov || best->inPeriphFov)));
        if (closeEmergency || best->isFlankingCover) {
            out.cqbFlankEmergency = true;
            if (in.inNativeCover && (best->isFlankingCover || (best->dist3d <= 3.2f && best->losClear))) {
                out.emergencyBreakCover = true;
            }
            if (in.currentTargetEnt != 0 && best->entity != in.currentTargetEnt) {
                out.switchedForCqbFlank = true;
            }
        }
    }

    if (m_hasAudioStimulus && in.nowMs < m_audioExpireMs) {
        out.hasSearchStimulus = true;
        out.searchPos[0] = m_audioBlurPos[0];
        out.searchPos[1] = m_audioBlurPos[1];
        out.searchPos[2] = m_audioBlurPos[2];
        out.searchRadiusM = m_audioBlurRadiusM;
        out.stimulusUrgency = m_audioUrgency;
        out.stimulusTimestampMs = m_audioStimulusMs;
    }

    return out;
}

} // namespace Perception
