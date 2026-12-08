#pragma once

#include "core/config.hpp"

#include <cstddef>
#include <cstdint>

namespace BotController {

inline constexpr size_t kMaxBotSlots = 16;

struct BotSlotView {
    uint32_t  userId  = 0;
    uint32_t  team    = 0;
    uint8_t   classId = 0; // 0=Rifleman, 1=Scout, 2=Engineer
    uintptr_t entity  = 0;
    uintptr_t pGao    = 0;
};

void SetEnabled(bool enabled) noexcept;
bool IsEnabled() noexcept;
void SetCoverTestMode(bool enabled) noexcept;
bool IsCoverTestMode() noexcept;
void SetCoverRecEnabled(bool enabled) noexcept;
bool IsCoverRecEnabled() noexcept;
void RequestCoverRecMark() noexcept;
void ResetCoverRecorder() noexcept;
void ResetAll() noexcept;

bool ProbeWorldRayClearDx11(uintptr_t exeBase,
                            const float startPos[3],
                            const float endPos[3],
                            bool* outClear) noexcept;

void TickCoverRecorderMainThread(uintptr_t aiBase,
                                 bool isDx11,
                                 uintptr_t exeBase,
                                 uintptr_t localPlayerEnt,
                                 const Core::Config& cfg) noexcept;

void TickMainThread(uintptr_t aiBase,
                    bool isDx11,
                    uintptr_t exeBase,
                    const BotSlotView* bots,
                    size_t botCount,
                    uintptr_t localPlayerEnt,
                    const Core::Config& cfg) noexcept;

} // namespace BotController
