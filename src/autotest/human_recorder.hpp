#pragma once

#include "core/config.hpp"

#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace HumanRecorder {

inline constexpr size_t kMaxRecordedBots = 12u;

struct HumanSample {
    bool     valid = false;
    bool     alive = false;
    uint32_t team = 0u;
    float    hp = 0.0f;
    float    pos[3]{};
    float    facing[3]{ 1.0f, 0.0f, 0.0f };
    float    speed = 0.0f;
    bool     inCover = false;
    bool     isCrouched = false;
    bool     isProne = false;
    bool     isSprinting = false;
    bool     shotRecent = false;
    uint16_t magAmmo = 0u;
    uint32_t activeSlot = 0u;
};

struct BotSample {
    bool     valid = false;
    uint32_t slot = 0u;
    uint32_t team = 0u;
    uint8_t  classId = 0u;
    uint8_t  policy = 0u;
    bool     alive = false;
    float    hp = 0.0f;
    float    pos[3]{};
    float    facing[3]{ 1.0f, 0.0f, 0.0f };
    bool     inCover = false;
    uint8_t  tacState = 0u;
    uint8_t  combatState = 0u;
    uint8_t  v11Task = 0u;
    uint8_t  v11Role = 0u;
    bool     targetIsHuman = false;
    float    distToHuman = 0.0f;
    float    dzToHuman = 0.0f;
    float    angleBotToHumanDeg = 0.0f;
    bool     botLosToHuman = false;
    bool     canPerceiveHuman = false;
    bool     heardClose = false;
    uint16_t magAmmo = 0u;
    uint16_t resAmmo = 0u;
    uint32_t activeSlot = 0u;
    uint32_t shotsFired = 0u;
    float    aimYawErrDeg = 0.0f;
    float    aimPitchErrDeg = 0.0f;
};

void Init(const Core::Config& cfg, const std::wstring& gameRoot) noexcept;
void Shutdown() noexcept;
bool IsActive() noexcept;

void OnTick(const HumanSample& human,
            const BotSample* bots,
            size_t botCount,
            ULONGLONG nowMs) noexcept;

void OnBotDamaged(uint32_t botSlot,
                  float dmg,
                  float hpAfter,
                  const BotSample& snap,
                  const HumanSample& human,
                  ULONGLONG nowMs) noexcept;

void OnBotFiredAtHuman(uint32_t botSlot, ULONGLONG nowMs) noexcept;

void OnHumanDamaged(float dmg,
                    float hpAfter,
                    const HumanSample& human,
                    const BotSample* bots,
                    size_t botCount,
                    ULONGLONG nowMs) noexcept;

void OnBotSpawned(uint32_t team,
                  bool isSecondary,
                  bool isSquadSpawn,
                  bool antiCampRedirect,
                  const float pos[3],
                  ULONGLONG nowMs) noexcept;

} // namespace HumanRecorder
