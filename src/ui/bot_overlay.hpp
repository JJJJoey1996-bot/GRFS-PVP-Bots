#pragma once

#include <cstdint>

namespace BotOverlay {

struct Snapshot {
    bool     inMatch                    = false;
    bool     inHostedLobby              = false;
    bool     isClientPassive            = false;
    bool     allowLobbyBotsInMultiplayer = true;
    uint8_t  lobbyKind                  = 0;
    uint8_t  lobbyMin            = 0;
    uint8_t  lobbyMax            = 0;
    int      lobbySessionCount   = 0;
    int      lobbyInjectedBots   = 0;
    uint32_t matchState          = 0;
    uint32_t localTeam           = 0;
    int      plannedEnemyCount   = 0;
    int      plannedAllyCount    = 0;
    int      liveEnemyAlive      = 0;
    int      liveEnemyTotal      = 0;
    int      liveAllyAlive       = 0;
    int      liveAllyTotal       = 0;
    int      queuedCount         = 0;
    bool     autoLowerLobbyMin           = true;
    bool     alwaysEnableSecondarySpawns = false;
    bool     aiEnabled                   = true;
    bool     allowFire           = true;
    bool     useCover            = true;
    bool     allowGrenades       = true;
    bool     coverRecEnabled     = false;
    int      skillPreset         = 1; // 0=Rookie, 1=Standard, 2=Veteran
    int      uiLanguage          = 0; // 0=English, 1=Chinese
};

struct UiBridge {
    void (*querySnapshot)(Snapshot* out) noexcept = nullptr;
    void (*onAddEnemy)() noexcept                 = nullptr;
    void (*onAddAlly)() noexcept                  = nullptr;
    void (*onFill6v6)() noexcept                  = nullptr;
    void (*onClearPlanned)() noexcept             = nullptr;
    void (*onToggleLobbyAutoStart)() noexcept     = nullptr;
    void (*onToggleSecondarySpawns)() noexcept    = nullptr;
    void (*onRespawnDead)() noexcept              = nullptr;
    void (*onToggleAi)() noexcept                 = nullptr;
    void (*onToggleFire)() noexcept               = nullptr;
    void (*onToggleCover)() noexcept              = nullptr;
    void (*onToggleGrenades)() noexcept           = nullptr;
    void (*onCycleSkill)(int delta) noexcept      = nullptr;
    void (*onToggleCoverRec)() noexcept           = nullptr;
    void (*onToggleLanguage)() noexcept           = nullptr;
};

void Init(const UiBridge& bridge) noexcept;
bool TryAttach(uintptr_t exeBase) noexcept;
void Shutdown() noexcept;

void ToggleMenu() noexcept;
void SetMenuOpen(bool open) noexcept;
bool IsMenuOpen() noexcept;
bool IsAttached() noexcept;

void ShowToast(const wchar_t* text, uint32_t durationMs = 3500u) noexcept;

} // namespace BotOverlay
