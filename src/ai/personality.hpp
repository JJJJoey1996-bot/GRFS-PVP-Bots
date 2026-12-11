#pragma once

#include <cstdint>

namespace Ai {

enum class PersonalityKind : uint8_t {
    AggressiveRusher = 0,
    BalancedTactical = 1,
    CarefulOverwatch = 2
};

struct PersonalityProfile {
    PersonalityKind kind = PersonalityKind::BalancedTactical;
    float dangerWeight = 0.85f;
    float holdCoverMinSec = 5.5f;
    float holdCoverMaxSec = 8.5f;
    float searchAggression = 0.65f;
    float flankPreference = 0.55f;
    float cqbBreakCoverDistM = 8.5f;
    float investigateMaxDistM = 28.0f;
};

inline PersonalityProfile BuildPersonalityProfile(uint32_t botSlot, uint8_t classId) noexcept {
    PersonalityKind kind = PersonalityKind::BalancedTactical;
    if (classId == 1u) {
        // Scout: CarefulOverwatch or Flanking Specialist
        kind = ((botSlot % 3u) == 0u) ? PersonalityKind::BalancedTactical : PersonalityKind::CarefulOverwatch;
    } else if (classId == 2u) {
        // Engineer: Objective-focused Balanced/Rusher
        kind = ((botSlot % 3u) == 1u) ? PersonalityKind::AggressiveRusher : PersonalityKind::BalancedTactical;
    } else {
        // Rifleman: Balanced mix with aggressive pushers
        const uint32_t m = botSlot % 3u;
        if (m == 0u) kind = PersonalityKind::AggressiveRusher;
        else if (m == 1u) kind = PersonalityKind::BalancedTactical;
        else kind = PersonalityKind::CarefulOverwatch;
    }

    PersonalityProfile p{};
    p.kind = kind;
    switch (kind) {
        case PersonalityKind::AggressiveRusher:
            p.dangerWeight = 0.35f;
            p.holdCoverMinSec = 3.5f;
            p.holdCoverMaxSec = 5.5f;
            p.searchAggression = 0.90f;
            p.flankPreference = 0.75f;
            p.cqbBreakCoverDistM = 10.0f;
            p.investigateMaxDistM = 38.0f;
            break;
        case PersonalityKind::CarefulOverwatch:
            p.dangerWeight = 1.50f;
            p.holdCoverMinSec = 8.0f;
            p.holdCoverMaxSec = 12.0f;
            p.searchAggression = 0.40f;
            p.flankPreference = 0.35f;
            p.cqbBreakCoverDistM = 7.0f;
            p.investigateMaxDistM = 20.0f;
            break;
        case PersonalityKind::BalancedTactical:
        default:
            p.dangerWeight = 0.85f;
            p.holdCoverMinSec = 5.5f;
            p.holdCoverMaxSec = 8.5f;
            p.searchAggression = 0.65f;
            p.flankPreference = 0.55f;
            p.cqbBreakCoverDistM = 8.5f;
            p.investigateMaxDistM = 28.0f;
            break;
    }
    return p;
}

} // namespace Ai
