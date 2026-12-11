#include "probe/pvp_probe.hpp"
#include "autotest/self_test.hpp"
#include "autotest/human_recorder.hpp"
#include "bot/bot_controller.hpp"
#include "core/config.hpp"
#include "core/logger.hpp"
#include "core/mem.hpp"
#include "game/managers.hpp"
#include "ui/bot_overlay.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <intrin.h>
#include <mutex>
#include <string>
#include <vector>

namespace PvpBots {
namespace {

HANDLE g_stopEvent = nullptr;
HANDLE g_workerThread = nullptr;
Core::Config g_cfg{};
bool g_isDx11 = false;
uintptr_t g_exeBase = 0;

struct SlotSnapshot {
    uint32_t entPtr = 0;
    uint32_t vtable = 0;
    uint16_t handle = 0;
    uint8_t  flags  = 0;
};

struct HpTrackEntry {
    uint32_t entPtr = 0;
    float    hp1    = 0.0f;
};

struct MonitorState {
    bool active = false;
    bool initialized = false;
    uint32_t netRulesPtr = 0;
    uint32_t matchState = 0;
    uint16_t netFlags = 0;
    std::array<SlotSnapshot, Game::EntityMgrOff::kHandleSlotCount> slots{};
    std::array<HpTrackEntry, 16> hpTrack{};
    size_t hpTrackCount = 0;
};

MonitorState g_mon{};

// --- Function pointer types ---
using SpawnRepFn = void* (__cdecl*)(uint32_t bankIdx, uint32_t elemIdx, uint32_t ownerPeerId,
                                    const float* pMatrix, void* parentGao, uint32_t flags);
using SpawnLocFn = void* (__cdecl*)(uint32_t bankIdx, uint32_t elemIdx, const float* pMatrix,
                                    void* parentGao, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t flags);
using AiNetTickFn = void (__thiscall*)(void* thisPtr);
using OnPlayerJoinedFn = void (__thiscall*)(void* netRulesMgr, uint32_t peerId);
using PlayerVf18Fn = void (__thiscall*)(void* thisPtr);
using PlayerLoadoutFn = uint8_t (__thiscall*)(void* thisPtr);
using NetPlayerVf18Fn = void (__thiscall*)(void* thisPtr);
using DamageOnHitFn = void (__thiscall*)(void* thisPtr, void* dmgEvent, void* arg2);
using ScoreboardSyncFn = void (__stdcall*)(void* scoreMgr, uint32_t peerId);
using EngineFreeWStrFn = void (__thiscall*)(void* engineApi, void* ptr);
using OnlineModeUpdateFn = void (__thiscall*)(void* thisPtr);
using OnlineModeElectHostFn = void (__thiscall*)(void* thisPtr);
using OnlineModeIsLocalSlotFn = uint32_t (__thiscall*)(void* thisPtr, uint32_t slotIdx);
using OnlineModeGetSlotsByPeerFn = uint32_t (__thiscall*)(void* thisPtr, uint32_t peerId, int32_t* outSlots, uint32_t isSessionPeerId);
using SessionRemoveSlotFn = void (__stdcall*)(void* modeObj, uint32_t slotIdx);
using RsServerSendToConnFn = uint8_t (__thiscall*)(void* rsServer, uint32_t channel, uint32_t msgType, const void* data, uint32_t len, uint32_t connIdx);

using ApiGetSessionIdxByUidFn  = int32_t (__cdecl*)(uint32_t userId);
using ApiGetSessionCountFn     = int32_t (__cdecl*)();
using ApiGetUserIdByIdxFn      = uint32_t (__cdecl*)(int32_t idx);
using ApiGetPlayerNameFn       = const wchar_t* (__cdecl*)(int32_t idx);
using ApiGetPlayerInfo3CFn     = void (__cdecl*)(int32_t idx, void* outBuf, uint32_t sz);
using ApiGetPlayerInfo2E80Fn   = void (__cdecl*)(int32_t idx, void* outBuf, uint32_t sz);
using ApiGetPlayerFlag1Fn      = uint8_t (__cdecl*)(int32_t idx);
using ApiGetPlayerFlag2Fn      = uint8_t (__cdecl*)(int32_t idx, uint32_t arg);
using ApiGetLocalPlayerCountFn = uint32_t (__cdecl*)();
using ApiGetSlotsByPeerFn      = uint32_t (__cdecl*)(uint32_t peerId, int32_t* outSlots, uint32_t flag);

// --- F8 ApiTable SpawnObserver state ---
std::atomic<bool>      g_spawnHookActive{false};
std::atomic<uintptr_t> g_hookedApiTable{0};
std::atomic<uintptr_t> g_origSpawnRep{0};
std::atomic<uintptr_t> g_origSpawnLoc{0};
std::atomic<uintptr_t> g_lastPlayerParentGao{0};

// --- Main-thread AI_NetworkManager::vf[14] Tick hook state (for M1.4 F6/F7 experiments) ---
std::atomic<bool>      g_tickHookActive{false};
std::atomic<uintptr_t> g_tickVtableSlot{0};
std::atomic<uintptr_t> g_origAiNetTick{0};
// 3 = Auto-spawn body after NetPlayer Step 1
std::atomic<int>       g_pendingCmd{0};
std::atomic<uint32_t>  g_pendingAddEnemyCount{0};
std::atomic<uint32_t>  g_pendingAddAllyCount{0};
std::atomic<bool>      g_pendingRespawnAllReq{false};
std::atomic<bool>      g_pendingFill6v6Req{false};
std::atomic<int>       g_plannedEnemyBots{0};
std::atomic<int>       g_plannedAllyBots{0};
std::atomic<int>       g_skillPreset{1};
std::atomic<int>       g_uiLanguage{0};
uint32_t               g_autoDeployedForRulesMgr = 0;
ULONGLONG              g_matchReadySinceMs = 0;

inline bool IsUiZh() noexcept {
    return g_uiLanguage.load(std::memory_order_acquire) == 1;
}

// --- Standalone Hosted Public Lobby Auto-Start + Session Roster Injection (v0.35, FutureSoldierFix-independent) ---
constexpr uint8_t      kMaxLobbyBotSubIdx = 11u;

struct LobbySessionBot {
    bool     active = false;
    uint8_t  subIdx = 0u;
    uint8_t  hostPeerId = 0u;
    uint8_t  team = 2u;
    uint8_t  classId = 0u;
    bool     spawnedInMatch = false;
    uint32_t uid = 0u;
    char     nameUtf8[50]{};
};

LobbySessionBot        g_lobbyBots[kMaxLobbyBotSubIdx + 1]{};
std::atomic<bool>      g_lobbyInHosted{false};
std::atomic<bool>      g_lobbyOnlineHostActive{false};
std::atomic<uint8_t>   g_lobbyKind{0};
std::atomic<uint8_t>   g_lobbyMin{0};
std::atomic<uint8_t>   g_lobbyMax{0};
std::atomic<int>       g_lobbySessionCount{0};
std::atomic<int>       g_lobbyInjectedBotCount{0};
std::atomic<uint32_t>  g_lobbyHostPeerId{0xFFFFFFFFu};
std::atomic<uint32_t>  g_lobbyActiveSubMask{0u};
std::atomic<uintptr_t> g_lobbyTrackedModeObj{0};
uintptr_t              g_lobbyObjTracked = 0;
uint8_t                g_lobbyOrigMin = 0;
uint8_t                g_lobbyLastLoggedMin = 0;
bool                   g_lobbyWeLowered = false;
int                    g_lobbySignatureOk = -1; // -1=unchecked, 0=mismatch, 1=ok
bool                   g_lobbyWasInMatch = false;
bool                   g_lobbySlot0Dumped = false;
std::atomic<bool>      g_lobbyHasRemoteHuman{false};
std::atomic<bool>      g_onlineSessionClientSide{false};
bool                   g_lobbyRemoteDeferLogged = false;
bool                   g_lobbyRemoteMpLogged = false;
uint8_t                g_lastPinnedOverridePeer = 0xFFu;
std::atomic<uint32_t>  g_lobbyClassCycle{0};

std::atomic<bool>      g_onlineModeUpdateHookActive{false};
std::atomic<uintptr_t> g_onlineModeUpdateSlot{0};
std::atomic<uintptr_t> g_origOnlineModeUpdate{0};
std::atomic<bool>      g_onlineModeIsLocalHookActive{false};
std::atomic<uintptr_t> g_onlineModeIsLocalSlot{0};
std::atomic<uintptr_t> g_origOnlineModeIsLocal{0};
std::atomic<bool>      g_onlineModeGetSlotsHookActive{false};
std::atomic<uintptr_t> g_onlineModeGetSlotsSlot{0};
std::atomic<uintptr_t> g_origOnlineModeGetSlots{0};
std::atomic<bool>      g_onlineModeElectHostHookActive{false};
std::atomic<uintptr_t> g_onlineModeElectHostSlot{0};
std::atomic<uintptr_t> g_origOnlineModeElectHost{0};

// --- Reversible AI_EntityPlayer::vf[18] hook state (guards against local player hijack) ---
std::atomic<bool>      g_playerVf18HookActive{false};
std::atomic<uintptr_t> g_playerVf18Slot{0};
std::atomic<uintptr_t> g_origPlayerVf18{0};
std::atomic<bool>      g_spawningBotArmed{false};
std::atomic<uintptr_t> g_localPlayerEnt{0};
std::atomic<uintptr_t> g_pendingBotGao{0};
std::atomic<uint32_t>  g_botTargetTeam{2};
std::atomic<uint8_t>   g_botTargetClass{0};
std::atomic<bool>      g_botTargetUseMapSpawn{false};
// --- Character Appearance & Spawn State (v0.15) ---
std::atomic<uint8_t>   g_botTargetBodyElem{0};
std::atomic<uint8_t>   g_botTargetBodySpec{0x14};
std::atomic<uint8_t>   g_botTargetHeadElem{0xFF};
std::atomic<uint8_t>   g_botTargetHeadVariant{0xFF};
uint32_t               g_matchAppearanceSalt = 0;
bool                   g_loggedAppearanceTables = false;

std::atomic<uint32_t>  g_botSeq{1};

// --- Reversible AI_EntityPlayer::vf[19] hook state (routes living Bots through UpdateLocal) ---
std::atomic<bool>      g_playerVf19HookActive{false};
std::atomic<uintptr_t> g_playerVf19Slot{0};
std::atomic<uintptr_t> g_origPlayerVf19{0};
std::atomic<uintptr_t> g_playerVf19AiBase{0};

// --- Reversible AI_EntityPlayer Host replication hooks (fixes ActionList NetVar, post-serialize, and CC flags) ---
std::atomic<bool>      g_playerActionSyncHookActive{false};
std::atomic<uintptr_t> g_playerActionSyncSlot{0};
std::atomic<uintptr_t> g_origPlayerActionSync{0};
std::atomic<bool>      g_playerPostNetSerHookActive{false};
std::atomic<uintptr_t> g_playerPostNetSerSlot{0};
std::atomic<uintptr_t> g_origPlayerPostNetSer{0};
std::atomic<bool>      g_playerCcUpdateHookActive{false};
std::atomic<uintptr_t> g_playerCcUpdateSlot{0};
std::atomic<uintptr_t> g_origPlayerCcUpdate{0};

// --- Reversible cNetPlayer::vf[18] hook state (guards against IS_LOCAL corner-camera lock) ---
std::atomic<bool>      g_netPlayerVf18HookActive{false};
std::atomic<uintptr_t> g_netPlayerVf18Slot{0};
std::atomic<uintptr_t> g_origNetPlayerVf18{0};
std::atomic<bool>      g_spawningNetPlayerArmed{false};
std::atomic<bool>      g_autoSpawnBodyAfterNetPlayer{false};
std::atomic<uintptr_t> g_pendingNetPlayerForBody{0};
std::atomic<uintptr_t> g_localNetPlayer{0};
std::atomic<uint32_t>  g_netPlayerTargetTeam{2};
std::atomic<uint8_t>   g_netPlayerTargetClass{0};
std::atomic<uint32_t>  g_netPlayerTargetUid{0};
std::atomic<uint8_t>   g_netPlayerTargetLobbySubIdx{0};
std::atomic<uint32_t>  g_netPlayerSeq{1};

// --- Staggered Main-Thread 6v6 Spawn / Respawn Queue ---
enum class SpawnJobType : uint8_t {
    NewBot = 0,
    RespawnBot
};

struct SpawnJob {
    SpawnJobType type = SpawnJobType::NewBot;
    uint32_t     team = 2;
    uint8_t      classId = 0;
    bool         useMapSpawn = true;
    int          respawnBotIdx = -1;
    uint8_t      lobbySubIdx = 0;
    uint32_t     lobbyUid = 0;
};

std::mutex              g_spawnQueueMtx;
std::deque<SpawnJob>    g_spawnQueue;
ULONGLONG               g_lastSpawnStepMs = 0;
ULONGLONG               g_inflightStartMs = 0;
ULONGLONG               g_lastAutoRespawnScanMs = 0;
std::atomic<uint32_t>   g_f6ClassCycle{0};
uint32_t                g_tickLastRulesMgr = 0;
uint32_t                g_tickLastMatchState = 0;
ULONGLONG               g_lastDropPurgeMs = 0;
uint32_t                g_totalDropsPurged = 0;
uint32_t                g_dropPurgeEvents = 0;
std::atomic<uint32_t>   g_objRecMarkReq{0};

struct RecentSpawnPos {
    bool  valid = false;
    float pos[3]{};
};
constexpr size_t kRecentSpawnSlots = 16;
RecentSpawnPos g_recentSpawns[kRecentSpawnSlots]{};
uintptr_t      g_lastTeamPickedGrp[3]{};
size_t         g_recentSpawnCursor = 0;

// --- Bot Registry & Roster/Name/Loadout Hook State ---
constexpr size_t kMaxBots = 16;
constexpr int32_t kBotSessionIdxBase = 0x7100;
constexpr uint32_t kBotUidMin = 0x71000001u;
constexpr uint32_t kBotUidMax = 0x710000FFu;

struct BotRecord {
    uint32_t  userId = 0;
    int32_t   sessionIdx = 0;
    uintptr_t netPlayer = 0;
    uintptr_t entity = 0;
    uintptr_t pGao = 0;
    uint32_t  team = 0;
    uint8_t   classId = 0; // 0=Rifleman, 1=Scout, 2=Engineer
    uint8_t   bodyElemIdx = 0;
    uint8_t   bodySpecId = 0x14;
    uint8_t   headElemIdx = 0xFF;
    uint8_t   headVariantId = 0xFF;
    uint8_t   primaryWpnElem = 0;
    uint8_t   secondaryWpnElem = 0;
    ULONGLONG deadSinceMs = 0;
    bool      respawnQueued = false;
    bool      kicked = false;
    bool      hasSessionSlot = false;
    uint8_t   lobbySubIdx = 0;
    bool      wpnLogged = false;
    bool      armedLogged = false;
    bool      vf19Logged = false;
    bool      replDiagLogged = false;
    wchar_t   name[32]{};
};

BotRecord                g_bots[kMaxBots]{};
std::atomic<uint32_t>    g_botCount{0};
std::atomic<uintptr_t>   g_botRegistryRulesMgr{0};
std::atomic<uintptr_t>   g_aiBaseCached{0};
std::atomic<int32_t>     g_lastRealSessionCount{1};

// --- Reversible AI_EntityPlayer::vt[+0x3B0] PrepareWeaponLoadout hook ---
std::atomic<bool>        g_playerLoadoutHookActive{false};
std::atomic<uintptr_t>   g_playerLoadoutSlot{0};
std::atomic<uintptr_t>   g_origPlayerLoadout{0};

// --- Reversible EngineApi::vt[+0x54] FreeWString hook ---
std::atomic<bool>        g_freeWStrHookActive{false};
std::atomic<uintptr_t>   g_freeWStrSlot{0};
std::atomic<uintptr_t>   g_origFreeWStr{0};

// --- Reversible ApiTable roster / player name hooks ---
std::atomic<bool>        g_rosterHooksActive{false};
std::atomic<uintptr_t>   g_rosterApiTable{0};
std::atomic<uintptr_t>   g_origApiGetSessionIdxByUid{0};
std::atomic<uintptr_t>   g_origApiGetSessionCount{0};
std::atomic<uintptr_t>   g_origApiGetUserIdByIdx{0};
std::atomic<uintptr_t>   g_origApiGetPlayerName{0};
std::atomic<uintptr_t>   g_origApiGetPlayerInfo3C{0};
std::atomic<uintptr_t>   g_origApiGetPlayerInfo2E80{0};
std::atomic<uintptr_t>   g_origApiGetPlayerFlag30C8{0};
std::atomic<uintptr_t>   g_origApiGetPlayerFlag30F4{0};
std::atomic<uintptr_t>   g_origApiGetPlayerFlag2EB4{0};
std::atomic<uintptr_t>   g_origApiGetLocalPlayerCount{0};
std::atomic<uintptr_t>   g_origApiGetSlotsByPeer{0};

// --- Last spawned Bot + Reversible cPlayerDamageState::OnDamage diagnostic hook ---
std::atomic<uintptr_t> g_lastSpawnedBotEnt{0};
std::atomic<uintptr_t> g_lastSpawnedBotGao{0};
std::atomic<bool>      g_dmgHookActive{false};
std::atomic<uintptr_t> g_dmgVtableSlot{0};
std::atomic<uintptr_t> g_origPlayerDamage{0};

const wchar_t* ClassTagWide(uint8_t classId) noexcept {
    switch (classId) {
        case 0:  return L"RIF";
        case 1:  return L"SCT";
        case 2:  return L"ENG";
        default: return L"BOT";
    }
}

const char* ClassTagAscii(uint8_t classId) noexcept {
    switch (classId) {
        case 0:  return "RIF";
        case 1:  return "SCT";
        case 2:  return "ENG";
        default: return "BOT";
    }
}

void ClearSpawnQueue() noexcept {
    std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
    g_spawnQueue.clear();
}

void ClearBotRegistry(uintptr_t newRulesMgr) noexcept {
    BotController::ResetAll();
    BotController::ShutdownBrainHost();
    ClearSpawnQueue();
    std::memset(g_recentSpawns, 0, sizeof(g_recentSpawns));
    std::memset(g_lastTeamPickedGrp, 0, sizeof(g_lastTeamPickedGrp));
    g_recentSpawnCursor = 0;
    g_lastSpawnStepMs = 0;
    g_inflightStartMs = 0;
    g_matchAppearanceSalt = GetTickCount();
    g_loggedAppearanceTables = false;
    g_botCount.store(0, std::memory_order_release);
    std::memset(g_bots, 0, sizeof(g_bots));
    g_netPlayerSeq.store(1, std::memory_order_release);
    g_botRegistryRulesMgr.store(newRulesMgr, std::memory_order_release);
}

void ResetBotRegistryIfMatchChanged(uint32_t rulesMgr) noexcept {
    if (!rulesMgr) return;
    const uintptr_t prev = g_botRegistryRulesMgr.load(std::memory_order_acquire);
    if (prev != static_cast<uintptr_t>(rulesMgr)) {
        ClearBotRegistry(static_cast<uintptr_t>(rulesMgr));
        Core::Logger::Log("ROSTER", "Match changed (rulesMgr 0x%08X -> 0x%08X); reset Bot registry.",
                          static_cast<uint32_t>(prev), rulesMgr);
    }
}

int RegisterOrUpdateBot(uint32_t userId, uintptr_t netPlayer, uintptr_t entity,
                        uintptr_t pGao, uint32_t team, uint8_t classId = 0xFFu,
                        uint8_t bodyElemIdx = 0u, uint8_t bodySpecId = 0u,
                        uint8_t headElemIdx = 0xFFu, uint8_t headVariantId = 0xFFu,
                        bool hasSessionSlot = false, uint8_t lobbySubIdx = 0u,
                        const wchar_t* explicitName = nullptr) noexcept {
    if (userId == 0) return -1;
    const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    for (uint32_t i = 0; i < cnt; ++i) {
        if (g_bots[i].userId == userId) {
            if (netPlayer) g_bots[i].netPlayer = netPlayer;
            if (entity) {
                if (g_bots[i].entity != entity) {
                    g_bots[i].wpnLogged = false;
                    g_bots[i].armedLogged = false;
                    g_bots[i].vf19Logged = false;
                    g_bots[i].replDiagLogged = false;
                    g_bots[i].deadSinceMs = 0;
                    g_bots[i].respawnQueued = false;
                }
                g_bots[i].entity = entity;
            }
            if (pGao) g_bots[i].pGao = pGao;
            if (team) g_bots[i].team = team;
            if (hasSessionSlot) {
                g_bots[i].hasSessionSlot = true;
                if (lobbySubIdx != 0u) g_bots[i].lobbySubIdx = lobbySubIdx;
            }
            if (explicitName && explicitName[0] != L'\0') {
                std::swprintf(g_bots[i].name, std::size(g_bots[i].name), L"%ls", explicitName);
            } else if (classId <= 2u && g_bots[i].classId != classId) {
                g_bots[i].classId = classId;
                std::swprintf(g_bots[i].name, std::size(g_bots[i].name), L"Bot %u [%ls]", i + 1, ClassTagWide(classId));
            }
            if (classId <= 2u) g_bots[i].classId = classId;
            if (bodyElemIdx != 0u) g_bots[i].bodyElemIdx = bodyElemIdx;
            if (bodySpecId != 0u)  g_bots[i].bodySpecId = bodySpecId;
            if (headElemIdx != 0xFFu) g_bots[i].headElemIdx = headElemIdx;
            if (headVariantId != 0xFFu) g_bots[i].headVariantId = headVariantId;
            return static_cast<int>(i);
        }
    }
    if (cnt >= kMaxBots) return -1;
    const uint8_t effectiveCls = (classId <= 2u) ? classId : 0u;
    BotRecord& r = g_bots[cnt];
    std::memset(&r, 0, sizeof(r));
    r.userId = userId;
    r.sessionIdx = kBotSessionIdxBase + static_cast<int32_t>(cnt);
    r.netPlayer = netPlayer;
    r.entity = entity;
    r.pGao = pGao;
    r.team = team;
    r.classId = effectiveCls;
    r.bodyElemIdx = bodyElemIdx;
    r.bodySpecId = bodySpecId ? bodySpecId : 0x14u;
    r.headElemIdx = headElemIdx;
    r.headVariantId = headVariantId;
    r.hasSessionSlot = hasSessionSlot;
    r.lobbySubIdx = lobbySubIdx;
    r.wpnLogged = false;
    r.armedLogged = false;
    r.vf19Logged = false;
    r.replDiagLogged = false;
    r.kicked = false;
    if (explicitName && explicitName[0] != L'\0') {
        std::swprintf(r.name, std::size(r.name), L"%ls", explicitName);
    } else {
        std::swprintf(r.name, std::size(r.name), L"Bot %u [%ls]", cnt + 1, ClassTagWide(effectiveCls));
    }
    g_botCount.store(cnt + 1, std::memory_order_release);
    return static_cast<int>(cnt);
}

int FindBotByUid(uint32_t uid) noexcept {
    const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    for (uint32_t i = 0; i < cnt; ++i) {
        if (g_bots[i].userId == uid) return static_cast<int>(i);
    }
    return -1;
}

bool IsTrackedLobbyBotUid(uint32_t uid) noexcept {
    if (!g_lobbyOnlineHostActive.load(std::memory_order_acquire)) return false;
    const uint32_t hostPeer = g_lobbyHostPeerId.load(std::memory_order_acquire);
    if (hostPeer >= 0xFFu) return false;
    const uint32_t subIdx = uid & 0xFFu;
    if ((uid >> 8) != hostPeer || subIdx < 1u || subIdx > kMaxLobbyBotSubIdx) {
        return false;
    }
    return (g_lobbyActiveSubMask.load(std::memory_order_acquire) & (1u << subIdx)) != 0u;
}

bool IsBotUid(uint32_t uid) noexcept {
    if (uid == 0u) return false;
    if ((uid >= kBotUidMin && uid <= kBotUidMax) || (uid >= 0x70000001u && uid <= 0x7000FFFFu)) {
        return true;
    }
    if (IsTrackedLobbyBotUid(uid)) return true;
    return FindBotByUid(uid) >= 0;
}

int FindBotBySessionIdx(int32_t idx, int32_t realCount) noexcept {
    const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    if (idx >= kBotSessionIdxBase) {
        const uint32_t botIdx = static_cast<uint32_t>(idx - kBotSessionIdxBase);
        if (botIdx < cnt && !g_bots[botIdx].hasSessionSlot) return static_cast<int>(botIdx);
        return -1;
    }
    if (realCount > 0 && idx >= realCount) {
        int32_t virtOrdinal = idx - realCount;
        for (uint32_t i = 0; i < cnt; ++i) {
            if (g_bots[i].hasSessionSlot) continue;
            if (virtOrdinal == 0) return static_cast<int>(i);
            --virtOrdinal;
        }
    }
    return -1;
}

int FindBotByEntity(uintptr_t ent) noexcept {
    if (!ent) return -1;
    const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    for (uint32_t i = 0; i < cnt; ++i) {
        if (g_bots[i].entity == ent) return static_cast<int>(i);
    }
    uint32_t uid = 0;
    if (Core::SafeRead(ent + Game::PlayerOff::kUserId, uid) && IsBotUid(uid)) {
        return FindBotByUid(uid);
    }
    return -1;
}

bool IsBotEntityPtr(uintptr_t ent) noexcept {
    if (!ent) return false;
    if (FindBotByEntity(ent) >= 0) return true;
    uint32_t uid = 0;
    return Core::SafeRead(ent + Game::PlayerOff::kUserId, uid) && IsBotUid(uid);
}

constexpr size_t kDummyPoolSize = 16;
alignas(16) uint8_t  g_dummyNetPlayers[kDummyPoolSize][0x400]{};
uint32_t             g_dummyB0Slots[kDummyPoolSize]{};

// --- POD-only SEH execution helpers (no C++ destructors in scope) ---
LONG SehCaptureFilter(EXCEPTION_POINTERS* ep, uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    if (ep && ep->ExceptionRecord) {
        if (outExcCode) *outExcCode = ep->ExceptionRecord->ExceptionCode;
        if (outExcAddr) *outExcAddr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

bool SehCallGetLocalPeerId(uintptr_t fnAddr, uint32_t* outPeerId) noexcept {
    if (!fnAddr || !outPeerId) return false;
    *outPeerId = 0xFFFFFFFFu;
    __try {
        using GetLocalPeerIdFn = uint32_t(__cdecl*)();
        auto fn = reinterpret_cast<GetLocalPeerIdFn>(fnAddr);
        *outPeerId = fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehCallSpawnRep(uintptr_t fnAddr, uint32_t bankIdx, uint32_t elemIdx, uint32_t ownerPeerId,
                     const float* pMatrix, void* parentGao, uint32_t flags,
                     void** outGao, uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    *outGao = nullptr;
    *outExcCode = 0;
    *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<SpawnRepFn>(fnAddr);
        *outGao = fn(bankIdx, elemIdx, ownerPeerId, pMatrix, parentGao, flags);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallOnPlayerJoined(uintptr_t fnAddr, void* rulesMgr, uint32_t peerId,
                           uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    *outExcCode = 0;
    *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<OnPlayerJoinedFn>(fnAddr);
        fn(rulesMgr, peerId);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallPlayerVf18(uintptr_t fnAddr, void* playerEnt,
                       uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    *outExcCode = 0;
    *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<PlayerVf18Fn>(fnAddr);
        fn(playerEnt);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

__declspec(noinline) void CallUsercallEaxFloatRet4(uintptr_t fnAddr, uintptr_t objInEax, float dtVal) noexcept {
    __asm {
        push ecx
        push edx
        push dtVal
        mov eax, objInEax
        mov ecx, fnAddr
        call ecx
        pop edx
        pop ecx
    }
}

__declspec(noinline) void CallUsercallEsiVoid(uintptr_t fnAddr, uintptr_t entInEsi) noexcept {
    __asm {
        push esi
        push ecx
        push edx
        mov esi, entInEsi
        mov ecx, fnAddr
        call ecx
        pop edx
        pop ecx
        pop esi
    }
}

__declspec(noinline) void CallUsercallEaxRet0(uintptr_t fnAddr, uintptr_t argInEax) noexcept {
    __asm {
        push ecx
        push edx
        mov eax, argInEax
        mov ecx, fnAddr
        call ecx
        pop edx
        pop ecx
    }
}

bool SehCallUsercallEaxRet0(uintptr_t fnAddr, uintptr_t argInEax, uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (!fnAddr || !argInEax) return false;
    uint32_t exc = 0;
    __try {
        CallUsercallEaxRet0(fnAddr, argInEax);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), &exc, nullptr)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

void MarkU8NetVarForCreate(uintptr_t entAddr, uintptr_t netVarOff, uint8_t value) noexcept {
    const uintptr_t nv = entAddr + netVarOff;
    *reinterpret_cast<uint8_t*>(nv + 0x0Cu) = value;
    *reinterpret_cast<uint8_t*>(nv + 0x0Du) = value;
    *reinterpret_cast<uint8_t*>(nv + 0x0Au) |= 0x40u;
}

bool SehCallPlayerVoidWithLocalFlag(uintptr_t fnAddr, void* entPtr, uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (!fnAddr || !entPtr) return false;

    const uintptr_t ent = reinterpret_cast<uintptr_t>(entPtr);
    uint8_t* pFlags = reinterpret_cast<uint8_t*>(ent + Game::EntityOff::kFlags);
    uint8_t savedFlags = 0;
    bool forcedLocalBit = false;
    __try {
        savedFlags = *pFlags;
        if ((savedFlags & 0x01u) == 0u) {
            *pFlags = static_cast<uint8_t>(savedFlags | 0x01u);
            forcedLocalBit = true;
        }
        reinterpret_cast<PlayerVf18Fn>(fnAddr)(entPtr);
        if (forcedLocalBit) {
            *pFlags = static_cast<uint8_t>((*pFlags & ~0x01u) | (savedFlags & 0x01u));
            forcedLocalBit = false;
        }
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, nullptr)) {
        if (forcedLocalBit) {
            *pFlags = static_cast<uint8_t>((*pFlags & ~0x01u) | (savedFlags & 0x01u));
        }
        return false;
    }
}

bool SehDestroyGao(uintptr_t aiBase, uintptr_t pGao, uint32_t* outExcCode) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (!aiBase || !pGao) return false;
    uint32_t exc = 0;
    __try {
        CallUsercallEsiVoid(aiBase + Game::AiRva::kDestroyGao, pGao);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), &exc, nullptr)) {
        if (outExcCode) *outExcCode = exc;
        return false;
    }
}

bool SehApiTableGetCount(uintptr_t fnAddr, uintptr_t table, uint32_t* outCount) noexcept {
    if (outCount) *outCount = 0;
    if (!fnAddr || !table || !outCount) return false;
    __try {
        using TableCountFn = uint32_t(__cdecl*)(uintptr_t);
        *outCount = reinterpret_cast<TableCountFn>(fnAddr)(table);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehApiTableGetEntry(uintptr_t fnAddr, uintptr_t table, uint32_t idx, uintptr_t* outEntry) noexcept {
    if (outEntry) *outEntry = 0;
    if (!fnAddr || !table || !outEntry) return false;
    __try {
        using TableEntryFn = uintptr_t(__cdecl*)(uintptr_t, uint32_t);
        *outEntry = reinterpret_cast<TableEntryFn>(fnAddr)(table, idx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehRunBotLocalUpdate(uintptr_t aiBase, void* entPtr,
                          uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (outExcAddr) *outExcAddr = 0;
    if (!aiBase || !entPtr) return false;

    const uintptr_t ent = reinterpret_cast<uintptr_t>(entPtr);
    uint8_t* pFlags = reinterpret_cast<uint8_t*>(ent + Game::EntityOff::kFlags);
    uint8_t savedFlags = 0;
    bool flagsChanged = false;
    __try {
        savedFlags = *pFlags;
        if ((savedFlags & 0x01u) == 0u) {
            *pFlags = static_cast<uint8_t>(savedFlags | 0x01u);
            flagsChanged = true;
        }

        auto fnHumanLocal = reinterpret_cast<PlayerVf18Fn>(aiBase + Game::AiRva::kHumanUpdateLocal);
        fnHumanLocal(entPtr);

        if (flagsChanged) {
            *pFlags = savedFlags;
            flagsChanged = false;
        }

        float dt = *reinterpret_cast<float*>(ent + Game::PlayerOff::kDeltaTime);
        if (!(dt >= 0.0f && dt < 0.25f)) {
            dt = 0.016f;
        }

        CallUsercallEaxFloatRet4(aiBase + Game::AiRva::kPlayerSub2A78Update, ent + 0x2A78u, dt);

        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(entPtr);
        reinterpret_cast<PlayerVf18Fn>(vtable[Game::AiRva::kPlayerMovePostOff / 4])(entPtr);

        CallUsercallEaxFloatRet4(aiBase + Game::AiRva::kPlayerSub247CUpdate, ent + 0x247Cu, dt);
        CallUsercallEsiVoid(aiBase + Game::AiRva::kPlayerUpdateSensorOutline, ent);

        reinterpret_cast<PlayerVf18Fn>(vtable[Game::AiRva::kPlayerVisUpdateOff / 4])(entPtr);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        if (flagsChanged) {
            *pFlags = savedFlags;
        }
        return false;
    }
}

bool SehCallPlayerLoadout(uintptr_t fnAddr, void* playerEnt, uint8_t* outRes,
                           uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    *outRes = 0;
    *outExcCode = 0;
    *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<PlayerLoadoutFn>(fnAddr);
        *outRes = fn(playerEnt);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallNetPlayerVf18(uintptr_t fnAddr, void* netPlayerEnt,
                          uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    *outExcCode = 0;
    *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<NetPlayerVf18Fn>(fnAddr);
        fn(netPlayerEnt);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallScoreboardSync(uintptr_t fnAddr, void* scoreMgr, uint32_t peerId,
                           uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    *outExcCode = 0;
    *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<ScoreboardSyncFn>(fnAddr);
        fn(scoreMgr, peerId);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallOnlineModeUpdate(uintptr_t fnAddr, void* modeObj,
                             uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (outExcAddr) *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<OnlineModeUpdateFn>(fnAddr);
        fn(modeObj);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallOnlineModeElectHost(uintptr_t fnAddr, void* modeObj,
                                uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (outExcAddr) *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<OnlineModeElectHostFn>(fnAddr);
        fn(modeObj);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallOnlineModeIsLocal(uintptr_t fnAddr, void* modeObj, uint32_t slotIdx, uint32_t* outRes) noexcept {
    if (outRes) *outRes = 0;
    __try {
        auto fn = reinterpret_cast<OnlineModeIsLocalSlotFn>(fnAddr);
        const uint32_t r = fn(modeObj, slotIdx);
        if (outRes) *outRes = r;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehCallOnlineModeGetSlotsByPeer(uintptr_t fnAddr, void* modeObj, uint32_t peerId,
                                     int32_t* outSlots, uint32_t isSessionPeerId, uint32_t* outRes) noexcept {
    if (outRes) *outRes = 0;
    __try {
        auto fn = reinterpret_cast<OnlineModeGetSlotsByPeerFn>(fnAddr);
        const uint32_t r = fn(modeObj, peerId, outSlots, isSessionPeerId);
        if (outRes) *outRes = r;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SehCallRemoveSessionSlotByIdx(uintptr_t fnAddr, void* modeObj, uint32_t slotIdx,
                                   uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (outExcAddr) *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<SessionRemoveSlotFn>(fnAddr);
        fn(modeObj, slotIdx);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

bool SehCallRsServerSendToConn(uintptr_t fnAddr, void* rsServer, uint32_t channel, uint32_t msgType,
                               const void* data, uint32_t len, uint32_t connIdx,
                               uint32_t* outExcCode, uintptr_t* outExcAddr) noexcept {
    if (outExcCode) *outExcCode = 0;
    if (outExcAddr) *outExcAddr = 0;
    __try {
        auto fn = reinterpret_cast<RsServerSendToConnFn>(fnAddr);
        fn(rsServer, channel, msgType, data, len, connIdx);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        return false;
    }
}

uint8_t* PrepareDummyNetPlayer(size_t slot, uint32_t team, uint8_t classId, uint32_t fakeUserId) noexcept {
    const size_t idx = slot % kDummyPoolSize;
    uint8_t* buf = g_dummyNetPlayers[idx];
    std::memset(buf, 0, 0x400);
    g_dummyB0Slots[idx] = 0;

    buf[0x2C] = 0x00; // IS_LOCAL = 0
    *reinterpret_cast<uint32_t*>(buf + 0xB0) =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_dummyB0Slots[idx]));
    buf[0xB4] = static_cast<uint8_t>(team);
    buf[0xB5] = (classId <= 2u) ? classId : 0u;
    *reinterpret_cast<uint32_t*>(buf + 0xB8) = fakeUserId;
    *reinterpret_cast<uint32_t*>(buf + 0xBC) = 0xFFu;
    for (uintptr_t off = 0x2D6; off <= 0x2DE; off += 2) {
        *reinterpret_cast<uint16_t*>(buf + off) = 0xFFFFu;
    }
    return buf;
}

std::string FormatExcInfo(uint32_t excCode, uintptr_t excAddr, uintptr_t aiBase) {
    if (excCode == 0 && excAddr == 0) {
        return "exc=0x00000000";
    }
    char buf[128];
    if (aiBase != 0 && excAddr >= aiBase && excAddr < aiBase + 0x02000000u) {
        std::snprintf(buf, sizeof(buf), "exc=0x%08X addr=0x%08X (ai+0x%06X)",
                      excCode, static_cast<uint32_t>(excAddr), static_cast<uint32_t>(excAddr - aiBase));
    } else if (g_exeBase != 0 && excAddr >= g_exeBase && excAddr < g_exeBase + 0x04000000u) {
        std::snprintf(buf, sizeof(buf), "exc=0x%08X addr=0x%08X (exe+0x%06X)",
                      excCode, static_cast<uint32_t>(excAddr), static_cast<uint32_t>(excAddr - g_exeBase));
    } else {
        std::snprintf(buf, sizeof(buf), "exc=0x%08X addr=0x%08X",
                      excCode, static_cast<uint32_t>(excAddr));
    }
    return buf;
}

uint32_t ReadAiSingleton(uintptr_t aiBase, uintptr_t rva) {
    uint32_t val = 0;
    Core::SafeRead(aiBase + rva, val);
    return val;
}

bool WritePtrSlot(uintptr_t slotAddr, uintptr_t expectedVal, uintptr_t newVal) {
    if (!Core::IsReadableMemory(reinterpret_cast<const void*>(slotAddr), sizeof(uintptr_t))) {
        return false;
    }
    uintptr_t cur = 0;
    if (!Core::SafeRead(slotAddr, cur) || cur != expectedVal) {
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(slotAddr), sizeof(uintptr_t), PAGE_READWRITE, &oldProt)) {
        return false;
    }
    *reinterpret_cast<uintptr_t*>(slotAddr) = newVal;
    DWORD dummy = 0;
    VirtualProtect(reinterpret_cast<void*>(slotAddr), sizeof(uintptr_t), oldProt, &dummy);
    return true;
}

std::string FormatMatrixShort(const float* pMatrix) {
    if (!pMatrix) {
        return "mat=null";
    }
    float m[16]{};
    if (!Core::SafeReadBytes(reinterpret_cast<uintptr_t>(pMatrix), m, sizeof(m))) {
        return "mat=unreadable";
    }
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "r0=(%.2f,%.2f,%.2f) pos=(%.2f,%.2f,%.2f)",
                  m[0], m[1], m[2], m[12], m[13], m[14]);
    return buf;
}

void* __cdecl HookSpawnReplicatedGao(uint32_t bankIdx, uint32_t elemIdx, uint32_t ownerPeerId,
                                     const float* pMatrix, void* parentGao, uint32_t flags) {
    if (bankIdx == g_cfg.testBankIdx && parentGao) {
        g_lastPlayerParentGao.store(reinterpret_cast<uintptr_t>(parentGao), std::memory_order_release);
    }
    auto orig = reinterpret_cast<SpawnRepFn>(g_origSpawnRep.load(std::memory_order_acquire));
    void* ret = orig ? orig(bankIdx, elemIdx, ownerPeerId, pMatrix, parentGao, flags) : nullptr;
    if (g_spawnHookActive.load(std::memory_order_relaxed)) {
        std::string matStr = FormatMatrixShort(pMatrix);
        Core::Logger::Log("SPAWN_REP",
                          "tid=%lu bank=0x%02X elem=0x%04X owner=0x%08X flags=0x%02X parent=0x%08X %s -> gao=0x%08X",
                          GetCurrentThreadId(), bankIdx, elemIdx, ownerPeerId, flags,
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(parentGao)),
                          matStr.c_str(),
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ret)));
        Core::Logger::Flush();
    }
    return ret;
}

void* __cdecl HookSpawnLocalGao(uint32_t bankIdx, uint32_t elemIdx, const float* pMatrix,
                                void* parentGao, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t flags) {
    auto orig = reinterpret_cast<SpawnLocFn>(g_origSpawnLoc.load(std::memory_order_acquire));
    void* ret = orig ? orig(bankIdx, elemIdx, pMatrix, parentGao, a5, a6, a7, flags) : nullptr;
    if (g_spawnHookActive.load(std::memory_order_relaxed)) {
        std::string matStr = FormatMatrixShort(pMatrix);
        Core::Logger::Log("SPAWN_LOC",
                          "tid=%lu bank=0x%02X elem=0x%04X flags=0x%02X parent=0x%08X args=(0x%X,0x%X,0x%X) %s -> gao=0x%08X",
                          GetCurrentThreadId(), bankIdx, elemIdx, flags,
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(parentGao)),
                          a5, a6, a7, matStr.c_str(),
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ret)));
        Core::Logger::Flush();
    }
    return ret;
}

void DisableSpawnObserver(const char* reason) {
    if (!g_spawnHookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_spawnHookActive.store(false, std::memory_order_release);

    const uintptr_t apiTable = g_hookedApiTable.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origRep = g_origSpawnRep.load(std::memory_order_acquire);
    const uintptr_t origLoc = g_origSpawnLoc.load(std::memory_order_acquire);

    bool repRestored = false;
    bool locRestored = false;
    if (apiTable) {
        if (origRep) {
            repRestored = WritePtrSlot(apiTable + Game::ApiOff::kSpawnReplicatedGao,
                                       reinterpret_cast<uintptr_t>(&HookSpawnReplicatedGao), origRep);
        }
        if (origLoc) {
            locRestored = WritePtrSlot(apiTable + Game::ApiOff::kSpawnLocalGao,
                                       reinterpret_cast<uintptr_t>(&HookSpawnLocalGao), origLoc);
        }
    }
    Core::Logger::Log("HOOK", "F8 SpawnObserver DISABLED (%s): repRestored=%d locRestored=%d",
                      reason, repRestored ? 1 : 0, locRestored ? 1 : 0);
    Core::Logger::Flush();
}

void EnableSpawnObserver() {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("HOOK", "Cannot enable F8 SpawnObserver: AICLASS_PC_F.dll not loaded.");
        Core::Logger::Flush();
        return;
    }
    uintptr_t apiTable = 0;
    if (!Core::SafeRead(ai.Base() + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) {
        Core::Logger::Log("HOOK", "Cannot enable F8 SpawnObserver: ApiTable pointer is null.");
        Core::Logger::Flush();
        return;
    }

    uintptr_t curRep = 0, curLoc = 0;
    if (!Core::SafeRead(apiTable + Game::ApiOff::kSpawnReplicatedGao, curRep) ||
        !Core::SafeRead(apiTable + Game::ApiOff::kSpawnLocalGao, curLoc) ||
        !curRep || !curLoc) {
        Core::Logger::Log("HOOK", "Cannot enable F8 SpawnObserver: ApiTable slots unreadable (apiTable=0x%08X).",
                          static_cast<uint32_t>(apiTable));
        Core::Logger::Flush();
        return;
    }

    const uintptr_t hookRep = reinterpret_cast<uintptr_t>(&HookSpawnReplicatedGao);
    const uintptr_t hookLoc = reinterpret_cast<uintptr_t>(&HookSpawnLocalGao);
    if (curRep == hookRep || curLoc == hookLoc) {
        Core::Logger::Log("HOOK", "F8 SpawnObserver already installed on apiTable=0x%08X.",
                          static_cast<uint32_t>(apiTable));
        g_spawnHookActive.store(true, std::memory_order_release);
        Core::Logger::Flush();
        return;
    }

    g_origSpawnRep.store(curRep, std::memory_order_release);
    g_origSpawnLoc.store(curLoc, std::memory_order_release);

    const bool okRep = WritePtrSlot(apiTable + Game::ApiOff::kSpawnReplicatedGao, curRep, hookRep);
    const bool okLoc = WritePtrSlot(apiTable + Game::ApiOff::kSpawnLocalGao, curLoc, hookLoc);
    if (!okRep || !okLoc) {
        if (okRep) WritePtrSlot(apiTable + Game::ApiOff::kSpawnReplicatedGao, hookRep, curRep);
        if (okLoc) WritePtrSlot(apiTable + Game::ApiOff::kSpawnLocalGao, hookLoc, curLoc);
        Core::Logger::Log("HOOK", "Failed to patch ApiTable=0x%08X (okRep=%d okLoc=%d).",
                          static_cast<uint32_t>(apiTable), okRep ? 1 : 0, okLoc ? 1 : 0);
        Core::Logger::Flush();
        return;
    }

    g_hookedApiTable.store(apiTable, std::memory_order_release);
    g_spawnHookActive.store(true, std::memory_order_release);
    Core::Logger::Log("HOOK", "F8 SpawnObserver ENABLED (apiTable=0x%08X, origRep=0x%08X, origLoc=0x%08X)",
                      static_cast<uint32_t>(apiTable), static_cast<uint32_t>(curRep), static_cast<uint32_t>(curLoc));
    Core::Logger::Flush();
}

void LogPlayerEntitiesSummary(const char* tag, uintptr_t aiBase) {
    const uint32_t entMgr = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);
    if (!entMgr) {
        Core::Logger::Log(tag, "cEntityManager is null.");
        return;
    }
    Game::EntityTypeVector playerVec{};
    const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                              (Game::EntityMgrOff::kPlayerTypeId - 1) * Game::EntityMgrOff::kTypeVecStride;
    Core::SafeRead(vecAddr, playerVec);
    Core::Logger::Log(tag, "AI_EntityPlayer (type_id=%zu): count=%u cap=%u data=0x%08X",
                      Game::EntityMgrOff::kPlayerTypeId, playerVec.count, playerVec.capacity, playerVec.dataPtr);
    const uint32_t maxP = std::min<uint32_t>(playerVec.count, 16);
    for (uint32_t i = 0; i < maxP && playerVec.dataPtr; ++i) {
        uint32_t ent = 0;
        if (!Core::SafeRead(playerVec.dataPtr + i * 4, ent) || !ent) continue;
        uint32_t vt = 0, pGao = 0, team = 0, uid = 0, netP = 0;
        uint16_t handle = 0;
        uint8_t flags = 0, alleg = 0;
        float hp1 = 0.0f, hp2 = 0.0f, hp3 = 0.0f;
        Core::SafeRead(ent + Game::EntityOff::kVtable, vt);
        Core::SafeRead(ent + Game::EntityOff::kGao, pGao);
        Core::SafeRead(ent + Game::EntityOff::kHandle, handle);
        Core::SafeRead(ent + Game::EntityOff::kFlags, flags);
        Core::SafeRead(ent + Game::PlayerOff::kTeam, team);
        Core::SafeRead(ent + Game::PlayerOff::kAllegiance, alleg);
        Core::SafeRead(ent + Game::PlayerOff::kHealth1, hp1);
        Core::SafeRead(ent + Game::PlayerOff::kHealth2, hp2);
        Core::SafeRead(ent + Game::PlayerOff::kHealth3, hp3);
        Core::SafeRead(ent + Game::PlayerOff::kUserId, uid);
        Core::SafeRead(ent + Game::PlayerOff::kNetPlayerPtr, netP);
        uint32_t fsm = 0, wpnMgr = 0;
        uint8_t wBank = 0, w0 = 0, w1 = 0, w2 = 0;
        uint16_t wh0 = 0xFFFFu, wh1 = 0xFFFFu;
        Core::SafeRead(ent + Game::PlayerOff::kWeaponFsmState, fsm);
        Core::SafeRead(ent + Game::PlayerOff::kWeaponBank, wBank);
        Core::SafeRead(ent + Game::PlayerOff::kWeaponElem0, w0);
        Core::SafeRead(ent + Game::PlayerOff::kWeaponElem1, w1);
        Core::SafeRead(ent + Game::PlayerOff::kWeaponElem2, w2);
        Core::SafeRead(ent + Game::PlayerOff::kWeaponMgrPtr, wpnMgr);
        if (wpnMgr) {
            Core::SafeRead(wpnMgr + 0x08, wh0);
            Core::SafeRead(wpnMgr + 0x0A, wh1);
        }
        const uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : 0;
        Core::Logger::Log(tag, "  player[%u] ent=0x%08X vt=+0x%06X h=0x%04X f=0x%02X team=%u alleg=%u uid=0x%08X netP=0x%08X pGao=0x%08X hp=(%.1f,%.1f,%.1f) fsm=%u wBank=0x%02X w=(0x%02X,0x%02X,0x%02X) wH=(0x%04X,0x%04X)",
                          i, ent, vtRva, handle, flags, team, alleg, uid, netP, pGao, hp1, hp2, hp3,
                          fsm, wBank, w0, w1, w2, wh0, wh1);
    }
}

void LogNetPlayersSummary(const char* tag, uintptr_t aiBase) {
    const uint32_t rulesMgr = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
    if (!rulesMgr) {
        Core::Logger::Log(tag, "cNetRulesManager is null.");
        return;
    }
    uint32_t cap = 0, cnt = 0, dataPtr = 0;
    Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecCap, cap);
    Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecCount, cnt);
    Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecData, dataPtr);
    Core::Logger::Log(tag, "cNetPlayer* list: count=%u cap=%u data=0x%08X", cnt, cap, dataPtr);
    const uint32_t maxPlayers = std::min<uint32_t>(cnt, 16);
    for (uint32_t i = 0; i < maxPlayers && dataPtr; ++i) {
        uint32_t netPlayer = 0;
        if (!Core::SafeRead(dataPtr + i * 4, netPlayer) || !netPlayer) continue;
        uint32_t vt = 0, pGao = 0, userId = 0, peerId = 0;
        uint8_t b4_7[4]{};
        uint8_t rdy[3]{};
        Core::SafeRead(netPlayer + 0x00, vt);
        Core::SafeRead(netPlayer + 0x14, pGao);
        Core::SafeReadBytes(netPlayer + 0xB4, b4_7, sizeof(b4_7));
        Core::SafeRead(netPlayer + 0xB8, userId);
        Core::SafeRead(netPlayer + 0xBC, peerId);
        Core::SafeReadBytes(netPlayer + Game::NetPlayerOff::kLoadoutReady0, rdy, sizeof(rdy));
        const uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : 0;
        Core::Logger::Log(tag, "  cNetPlayer[%u]=0x%08X vt=+0x%06X pGao=0x%08X team/cls=[%02X %02X %02X %02X] user=0x%08X peer=0x%08X rdy=[%u,%u,%u]",
                          i, netPlayer, vtRva, pGao, b4_7[0], b4_7[1], b4_7[2], b4_7[3], userId, peerId, rdy[0], rdy[1], rdy[2]);
    }
}

void LogScoreboardNonZero(const char* tag, uintptr_t aiBase) {
    const uint32_t scoreMgr = ReadAiSingleton(aiBase, Game::AiRva::kScoreboardManagerPtr);
    if (!scoreMgr) {
        Core::Logger::Log(tag, "cScoreboardStatsManager is null.");
        return;
    }
    for (size_t s = 0; s < Game::ScoreboardOff::kSlotCount; ++s) {
        const uintptr_t slotAddr = scoreMgr + Game::ScoreboardOff::kSlotsBase + s * Game::ScoreboardOff::kSlotStride;
        uint32_t dwords[Game::ScoreboardOff::kSlotStride / 4]{};
        if (!Core::SafeReadBytes(slotAddr, dwords, sizeof(dwords))) continue;
        if (dwords[0] == 0xFFFFFFFFu) continue;
        std::string nonZero;
        for (size_t dw = 0; dw < std::size(dwords); ++dw) {
            if (dwords[dw] != 0) {
                char item[48];
                std::snprintf(item, sizeof(item), "+0x%02X=0x%X(%u) ",
                              static_cast<uint32_t>(dw * 4), dwords[dw], dwords[dw]);
                nonZero += item;
            }
        }
        if (!nonZero.empty()) {
            Core::Logger::Log(tag, "  scoreSlot[%zu] @ 0x%08X: %s",
                              s, static_cast<uint32_t>(slotAddr), nonZero.c_str());
        }
    }
}

uint32_t FindLocalPlayerEntity(uintptr_t aiBase) {
    const uint32_t entMgr = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);
    if (!entMgr) return 0;

    Game::EntityTypeVector playerVec{};
    const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                              (Game::EntityMgrOff::kPlayerTypeId - 1) * Game::EntityMgrOff::kTypeVecStride;
    if (!Core::SafeRead(vecAddr, playerVec) || playerVec.count == 0 || !playerVec.dataPtr) {
        return 0;
    }

    uint32_t firstEnt = 0;
    uint32_t firstLocal = 0;
    const uint32_t maxP = std::min<uint32_t>(playerVec.count, 32);
    for (uint32_t i = 0; i < maxP; ++i) {
        uint32_t ent = 0;
        if (!Core::SafeRead(playerVec.dataPtr + i * 4, ent) || !ent) continue;
        if (!firstEnt) firstEnt = ent;
        uint8_t flags = 0;
        if (Core::SafeRead(ent + Game::EntityOff::kFlags, flags) && (flags & 0x01u) != 0) {
            if (!firstLocal) firstLocal = ent;
            float hp2 = 0.0f;
            uint16_t hFlags = 0;
            if (Core::SafeRead(ent + Game::PlayerOff::kHealth2, hp2) &&
                Core::SafeRead(ent + Game::PlayerOff::kHealthFlags, hFlags) &&
                hp2 > 0.0f && (hFlags & 0x02u) != 0u) {
                return ent;
            }
        }
    }
    return firstLocal ? firstLocal : firstEnt;
}

bool GetLocalPlayerPosAndForward(uintptr_t aiBase, float& outX, float& outY, float& outZ,
                                 float& outFx, float& outFy) {
    outX = outY = outZ = 0.0f;
    outFx = 0.0f;
    outFy = 1.0f;

    const uint32_t ent = FindLocalPlayerEntity(aiBase);
    if (!ent) return false;
    uint32_t pGao = 0;
    if (!Core::SafeRead(ent + Game::EntityOff::kGao, pGao) || !pGao) return false;

    uint32_t aabbPtr = 0;
    if (!Core::SafeRead(pGao + 0x2C, aabbPtr) || !aabbPtr) return false;
    float aabb[6]{};
    if (!Core::SafeReadBytes(aabbPtr, aabb, sizeof(aabb))) return false;

    outX = 0.5f * (aabb[0] + aabb[3]);
    outY = 0.5f * (aabb[1] + aabb[4]);
    outZ = aabb[2];

    uint32_t matPtr = 0;
    if (Core::SafeRead(pGao + 0x24, matPtr) && matPtr) {
        float row2[4]{};
        if (Core::SafeReadBytes(matPtr + 0x20, row2, sizeof(row2))) {
            const float len = std::sqrt(row2[0] * row2[0] + row2[1] * row2[1]);
            if (std::isfinite(len) && len > 0.01f) {
                outFx = row2[0] / len;
                outFy = row2[1] / len;
            }
        }
    }
    return std::isfinite(outX) && std::isfinite(outY) && std::isfinite(outZ);
}

void __fastcall HookPlayerVf18(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<PlayerVf18Fn>(g_origPlayerVf18.load(std::memory_order_acquire));
    const uintptr_t entAddr = reinterpret_cast<uintptr_t>(thisPtr);
    const uintptr_t localEnt = g_localPlayerEnt.load(std::memory_order_acquire);

    uint32_t pGao = 0;
    Core::SafeRead(entAddr + Game::EntityOff::kGao, pGao);

    const bool armed = g_spawningBotArmed.load(std::memory_order_acquire);
    const uintptr_t pendingGao = g_pendingBotGao.load(std::memory_order_acquire);
    const bool isOurBot = (entAddr != 0 && entAddr != localEnt) &&
                          (armed || (pendingGao != 0 && pGao == pendingGao));

    if (!isOurBot) {
        if (orig) orig(thisPtr);
        return;
    }

    g_spawningBotArmed.store(false, std::memory_order_release);
    g_pendingBotGao.store(0, std::memory_order_release);

    Core::AiClassRef ai;
    const uintptr_t aiBase = ai ? ai.Base() : 0;

    uint8_t preFlags = 0;
    uint32_t preTeam = 0, preUid = 0, preNetP = 0, mgr7710FC = 0;
    Core::SafeRead(entAddr + Game::EntityOff::kFlags, preFlags);
    Core::SafeRead(entAddr + Game::PlayerOff::kTeam, preTeam);
    Core::SafeRead(entAddr + Game::PlayerOff::kUserId, preUid);
    Core::SafeRead(entAddr + Game::PlayerOff::kNetPlayerPtr, preNetP);
    if (aiBase) {
        mgr7710FC = ReadAiSingleton(aiBase, Game::AiRva::kSingleton7710FC);
    }

    Core::Logger::Log("BOT_VF18", "Intercepted bot ent=0x%08X pGao=0x%08X | pre: f=0x%02X team=%u uid=0x%08X netP=0x%08X mgr7710FC=0x%08X",
                      static_cast<uint32_t>(entAddr), pGao, preFlags, preTeam, preUid, preNetP, mgr7710FC);

    const uint32_t targetTeam = g_botTargetTeam.load(std::memory_order_acquire);
    const uint8_t targetClass = g_botTargetClass.load(std::memory_order_acquire);
    const uint8_t targetBodyElem = g_botTargetBodyElem.load(std::memory_order_acquire);
    const uint8_t targetBodySpec = g_botTargetBodySpec.load(std::memory_order_acquire);
    const uint8_t targetHeadElem = g_botTargetHeadElem.load(std::memory_order_acquire);
    const uint8_t targetHeadVariant = g_botTargetHeadVariant.load(std::memory_order_acquire);

    const uint8_t fixedFlags = static_cast<uint8_t>(preFlags & ~0x01u);
    *reinterpret_cast<uint8_t*>(entAddr + Game::EntityOff::kFlags) = fixedFlags;
    *reinterpret_cast<uint32_t*>(entAddr + Game::PlayerOff::kTeam) = targetTeam;

    if (targetHeadElem != 0xFFu) {
        MarkU8NetVarForCreate(entAddr, Game::PlayerOff::kHeadElemNetVar, targetHeadElem);
    }
    if (targetHeadVariant != 0xFFu) {
        MarkU8NetVarForCreate(entAddr, Game::PlayerOff::kHeadVariantNetVar, targetHeadVariant);
    }

    bool boundRealNetPlayer = false;
    const uintptr_t pendingNp = g_pendingNetPlayerForBody.exchange(0, std::memory_order_acq_rel);
    if (pendingNp) {
        uint32_t pendingUid = 0, pendingB0 = 0;
        uint8_t pendingFlags = 0, pendingTeam = 0;
        Core::SafeRead(pendingNp + 0x2C, pendingFlags);
        Core::SafeRead(pendingNp + 0xB0, pendingB0);
        Core::SafeRead(pendingNp + 0xB4, pendingTeam);
        if (Core::SafeRead(pendingNp + 0xB8, pendingUid)) {
            *reinterpret_cast<uint32_t*>(entAddr + Game::PlayerOff::kUserId) = pendingUid;
            boundRealNetPlayer = true;
            Core::Logger::Log("BOT_VF18", "Bound bot to pending cNetPlayer=0x%08X uid=0x%08X team=%u f=0x%02X b0=0x%08X",
                              static_cast<uint32_t>(pendingNp), pendingUid, pendingTeam, pendingFlags, pendingB0);
        }
    }

    if (!boundRealNetPlayer && aiBase) {
        const uint32_t rulesMgr = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
        if (rulesMgr) {
            uint32_t npCount = 0, npData = 0;
            Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecCount, npCount);
            Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecData, npData);
            if (npCount >= 2 && npData) {
                uint32_t secondNetPlayer = 0;
                if (Core::SafeRead(npData + (npCount - 1) * 4, secondNetPlayer) && secondNetPlayer) {
                    uint32_t secondUid = 0, secondB0 = 0;
                    uint8_t secondFlags = 0, secondTeam = 0;
                    Core::SafeRead(secondNetPlayer + 0x2C, secondFlags);
                    Core::SafeRead(secondNetPlayer + 0xB0, secondB0);
                    Core::SafeRead(secondNetPlayer + 0xB4, secondTeam);
                    if (Core::SafeRead(secondNetPlayer + 0xB8, secondUid)) {
                        *reinterpret_cast<uint32_t*>(entAddr + Game::PlayerOff::kUserId) = secondUid;
                        boundRealNetPlayer = true;
                        Core::Logger::Log("BOT_VF18", "Bound bot to cNetPlayer[%u]=0x%08X uid=0x%08X team=%u f=0x%02X b0=0x%08X",
                                          npCount - 1, secondNetPlayer, secondUid, secondTeam, secondFlags, secondB0);
                    }
                }
            }
        }
    }

    if (!boundRealNetPlayer) {
        const uint32_t seq = g_botSeq.fetch_add(1, std::memory_order_acq_rel);
        const uint32_t fakeUserId = 0x70000000u + seq;
        uint8_t* dummyPtr = PrepareDummyNetPlayer(seq - 1, targetTeam, targetClass, fakeUserId);
        uint32_t dummyB0 = 0;
        Core::SafeRead(reinterpret_cast<uintptr_t>(dummyPtr) + 0xB0, dummyB0);
        *reinterpret_cast<uint32_t*>(entAddr + Game::PlayerOff::kUserId) = fakeUserId;
        *reinterpret_cast<uint32_t*>(entAddr + Game::PlayerOff::kNetPlayerPtr) =
            static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dummyPtr));
        Core::Logger::Log("BOT_VF18", "Prepared dummyNetPlayer[%u]=0x%08X b0=0x%08X team=%u cls=%u fakeUid=0x%08X",
                          static_cast<uint32_t>((seq - 1) % kDummyPoolSize),
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dummyPtr)),
                          dummyB0, targetTeam, static_cast<uint32_t>(targetClass), fakeUserId);
    }

    uint32_t excCode = 0;
    uintptr_t excAddr = 0;
    const bool ok = orig ? SehCallPlayerVf18(reinterpret_cast<uintptr_t>(orig), thisPtr, &excCode, &excAddr) : false;
    std::string excStr = FormatExcInfo(excCode, excAddr, aiBase);

    uint8_t postFlags = 0;
    uint8_t postAlleg = 0;
    uint32_t postTeam = 0, postNetP = 0, postUid = 0, postFsm = 0;
    uint8_t wBank = 0, w0 = 0, w1 = 0, w2 = 0;
    float hp1 = 0.0f, hp2 = 0.0f, hp3 = 0.0f;
    Core::SafeRead(entAddr + Game::EntityOff::kFlags, postFlags);
    if ((postFlags & 0x01u) != 0) {
        Core::Logger::Log("BOT_VF18", "WARNING: IS_LOCAL bit re-set inside vf[18] (f=0x%02X); clearing again.", postFlags);
        postFlags = static_cast<uint8_t>(postFlags & ~0x01u);
        *reinterpret_cast<uint8_t*>(entAddr + Game::EntityOff::kFlags) = postFlags;
    }
    Core::SafeRead(entAddr + Game::PlayerOff::kTeam, postTeam);
    Core::SafeRead(entAddr + Game::PlayerOff::kAllegiance, postAlleg);
    Core::SafeRead(entAddr + Game::PlayerOff::kUserId, postUid);
    Core::SafeRead(entAddr + Game::PlayerOff::kNetPlayerPtr, postNetP);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponFsmState, postFsm);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponBank, wBank);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponElem0, w0);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponElem1, w1);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponElem2, w2);
    Core::SafeRead(entAddr + Game::PlayerOff::kHealth1, hp1);
    Core::SafeRead(entAddr + Game::PlayerOff::kHealth2, hp2);
    Core::SafeRead(entAddr + Game::PlayerOff::kHealth3, hp3);

    uint32_t actualBodySpec32 = targetBodySpec;
    uint8_t actualHeadElem = targetHeadElem;
    uint8_t actualHeadVar = targetHeadVariant;
    Core::SafeRead(entAddr + Game::PlayerOff::kBodySpecId, actualBodySpec32);
    Core::SafeRead(entAddr + Game::PlayerOff::kHeadElemIdx, actualHeadElem);
    Core::SafeRead(entAddr + Game::PlayerOff::kHeadVariantId, actualHeadVar);
    if (ok) {
        if (actualHeadElem != 0xFFu) {
            MarkU8NetVarForCreate(entAddr, Game::PlayerOff::kHeadElemNetVar, actualHeadElem);
        }
        if (actualHeadVar != 0xFFu) {
            MarkU8NetVarForCreate(entAddr, Game::PlayerOff::kHeadVariantNetVar, actualHeadVar);
        }
    }
    const uint8_t finalBodySpec = (actualBodySpec32 >= 0x14u && actualBodySpec32 <= 0x1Cu)
        ? static_cast<uint8_t>(actualBodySpec32)
        : targetBodySpec;

    RegisterOrUpdateBot(postUid, postNetP, entAddr, pGao, postTeam, targetClass,
                        targetBodyElem, finalBodySpec, actualHeadElem, actualHeadVar);
    g_lastSpawnedBotEnt.store(entAddr, std::memory_order_release);
    g_lastSpawnedBotGao.store(pGao, std::memory_order_release);

    uint32_t pGao40 = 0, pGao4C = 0;
    if (pGao) {
        Core::SafeRead(pGao + 0x40, pGao40);
        Core::SafeRead(pGao + 0x4C, pGao4C);
    }
    uint8_t intelValid = 0;
    uint16_t intelH = 0;
    uint32_t intelF = 0;
    Core::SafeRead(entAddr + Game::PlayerOff::kIntelElementValid, intelValid);
    Core::SafeRead(entAddr + Game::PlayerOff::kIntelElement, intelH);
    Core::SafeRead(entAddr + Game::PlayerOff::kIntelElement + 0x04, intelF);

    Core::Logger::Log("BOT_VF18", "Post-init: ok=%d %s f=0x%02X team=%u alleg=%u body=0x%02X(spec=0x%02X) head=0x%02X(var=%u) intel(v=%u h=0x%04X f=0x%08X) hp=(%.1f,%.1f,%.1f) fsm=%u wBank=0x%02X w=(0x%02X,0x%02X,0x%02X) netP=0x%08X pGao=0x%08X",
                      ok ? 1 : 0, excStr.c_str(), postFlags, postTeam, postAlleg,
                      static_cast<uint32_t>(targetBodyElem), static_cast<uint32_t>(finalBodySpec),
                      static_cast<uint32_t>(actualHeadElem), static_cast<uint32_t>(actualHeadVar),
                      static_cast<uint32_t>(intelValid), static_cast<uint32_t>(intelH), intelF,
                      hp1, hp2, hp3,
                      postFsm, wBank, w0, w1, w2, postNetP, pGao);
    if (localEnt) {
        uint8_t lwBank = 0, lw0 = 0, lw1 = 0, lw2 = 0;
        uint32_t lFsm = 0;
        Core::SafeRead(localEnt + Game::PlayerOff::kWeaponFsmState, lFsm);
        Core::SafeRead(localEnt + Game::PlayerOff::kWeaponBank, lwBank);
        Core::SafeRead(localEnt + Game::PlayerOff::kWeaponElem0, lw0);
        Core::SafeRead(localEnt + Game::PlayerOff::kWeaponElem1, lw1);
        Core::SafeRead(localEnt + Game::PlayerOff::kWeaponElem2, lw2);
        Core::Logger::Log("BOT_VF18", "Local loadout ref (0x%08X): fsm=%u wBank=0x%02X w=(0x%02X,0x%02X,0x%02X)",
                          static_cast<uint32_t>(localEnt), lFsm, lwBank, lw0, lw1, lw2);
    }
    Core::Logger::Flush();
}

bool EnsureVtableSlotHook(const char* hookName,
                          uintptr_t vtableRva,
                          uintptr_t slotOff,
                          uintptr_t expectedOrigRva,
                          uintptr_t hookAddr,
                          std::atomic<bool>& activeFlag,
                          std::atomic<uintptr_t>& slotStore,
                          std::atomic<uintptr_t>& origStore,
                          uintptr_t* outAiBase = nullptr) {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("HOOK", "Cannot hook %s: AICLASS_PC_F.dll not loaded.", hookName);
        Core::Logger::Flush();
        return false;
    }
    const uintptr_t aiBase = ai.Base();
    if (outAiBase) *outAiBase = aiBase;
    const uintptr_t slotAddr = aiBase + vtableRva + slotOff;
    const uintptr_t expectedOrig = aiBase + expectedOrigRva;

    uintptr_t curSlot = 0;
    if (!Core::SafeRead(slotAddr, curSlot)) {
        Core::Logger::Log("HOOK", "%s slot unreadable at 0x%08X.", hookName, static_cast<uint32_t>(slotAddr));
        Core::Logger::Flush();
        return false;
    }

    const bool wasActive = activeFlag.load(std::memory_order_acquire);
    if (curSlot == hookAddr) {
        slotStore.store(slotAddr, std::memory_order_release);
        activeFlag.store(true, std::memory_order_release);
        return true;
    }
    if (curSlot != expectedOrig) {
        activeFlag.store(false, std::memory_order_release);
        Core::Logger::Log("HOOK", "Unexpected %s=0x%08X (expected 0x%08X); aborting hook.",
                          hookName, static_cast<uint32_t>(curSlot), static_cast<uint32_t>(expectedOrig));
        Core::Logger::Flush();
        return false;
    }

    origStore.store(curSlot, std::memory_order_release);
    if (!WritePtrSlot(slotAddr, curSlot, hookAddr)) {
        activeFlag.store(false, std::memory_order_release);
        Core::Logger::Log("HOOK", "Failed to patch %s slot 0x%08X.", hookName, static_cast<uint32_t>(slotAddr));
        Core::Logger::Flush();
        return false;
    }

    slotStore.store(slotAddr, std::memory_order_release);
    activeFlag.store(true, std::memory_order_release);
    Core::Logger::Log("HOOK", "%s hook %s (slot=0x%08X, orig=0x%08X).",
                      hookName,
                      wasActive ? "re-installed after reload" : "installed",
                      static_cast<uint32_t>(slotAddr),
                      static_cast<uint32_t>(curSlot));
    Core::Logger::Flush();
    return true;
}

bool EnsurePlayerVf18HookInstalled() {
    return EnsureVtableSlotHook(
        "AI_EntityPlayer::vf[18]",
        Game::AiRva::kPlayerVtableRva,
        Game::AiRva::kPlayerVf18SlotOff,
        Game::AiRva::kPlayerVf18,
        reinterpret_cast<uintptr_t>(&HookPlayerVf18),
        g_playerVf18HookActive,
        g_playerVf18Slot,
        g_origPlayerVf18);
}

void RemovePlayerVf18Hook(const char* reason) {
    if (!g_playerVf18HookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_playerVf18HookActive.store(false, std::memory_order_release);
    g_spawningBotArmed.store(false, std::memory_order_release);
    g_pendingBotGao.store(0, std::memory_order_release);

    const uintptr_t slotAddr = g_playerVf18Slot.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origFn = g_origPlayerVf18.exchange(0, std::memory_order_acq_rel);
    bool restored = false;
    if (slotAddr && origFn) {
        restored = WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerVf18), origFn);
    }
    Core::Logger::Log("HOOK", "AI_EntityPlayer::vf[18] hook removed (%s): restored=%d",
                      reason, restored ? 1 : 0);
    Core::Logger::Flush();
}

void __fastcall HookPlayerVf19(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<PlayerVf18Fn>(g_origPlayerVf19.load(std::memory_order_acquire));
    const uintptr_t entAddr = reinterpret_cast<uintptr_t>(thisPtr);
    const int botIdx = FindBotByEntity(entAddr);
    if (botIdx < 0 || !BotController::IsEnabled()) {
        if (orig) orig(thisPtr);
        return;
    }

    uint32_t fsm = 0;
    float hp2 = 0.0f;
    uint16_t hFlags = 0;
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponFsmState, fsm);
    Core::SafeRead(entAddr + Game::PlayerOff::kHealth2, hp2);
    Core::SafeRead(entAddr + Game::PlayerOff::kHealthFlags, hFlags);
    if (fsm != 7u || hp2 <= 0.0f || (hFlags & 0x02u) == 0u) {
        if (orig) orig(thisPtr);
        return;
    }

    const uintptr_t aiBase = g_playerVf19AiBase.load(std::memory_order_acquire);
    if (!aiBase) {
        if (orig) orig(thisPtr);
        return;
    }

    uint32_t excCode = 0;
    uintptr_t excAddr = 0;
    const bool ok = SehRunBotLocalUpdate(aiBase, thisPtr, &excCode, &excAddr);
    if (botIdx < static_cast<int>(kMaxBots) && !g_bots[botIdx].vf19Logged) {
        g_bots[botIdx].vf19Logged = true;
        Core::Logger::Log("BOT_VF19", "Bot[%d] ent=0x%08X redirected UpdateRemote -> UpdateLocal (ok=%d exc=0x%08X)",
                          botIdx + 1, static_cast<uint32_t>(entAddr), ok ? 1 : 0, excCode);
        Core::Logger::Flush();
    }
    if (botIdx < static_cast<int>(kMaxBots) && !g_bots[botIdx].replDiagLogged) {
        uint8_t flags2C = 0;
        uint8_t heFlags = 0, heId = 0xFFu, heVal = 0xFFu, heLast = 0xFFu;
        uint8_t hvFlags = 0, hvId = 0xFFu, hvVal = 0xFFu, hvLast = 0xFFu;
        Core::SafeRead(entAddr + Game::EntityOff::kFlags, flags2C);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadElemNetVar + 0x0Au, heFlags);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadElemNetVar + 0x0Bu, heId);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadElemNetVar + 0x0Cu, heVal);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadElemNetVar + 0x0Du, heLast);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadVariantNetVar + 0x0Au, hvFlags);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadVariantNetVar + 0x0Bu, hvId);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadVariantNetVar + 0x0Cu, hvVal);
        Core::SafeRead(entAddr + Game::PlayerOff::kHeadVariantNetVar + 0x0Du, hvLast);
        if (heId != 0xFFu && (heFlags & 0x30u) != 0u) {
            g_bots[botIdx].replDiagLogged = true;
            uint32_t excHe = 0, excHv = 0;
            if (heVal != 0xFFu) {
                SehCallUsercallEaxRet0(aiBase + Game::AiRva::kMarkNetVarDirty,
                                       entAddr + Game::PlayerOff::kHeadElemNetVar, &excHe);
            }
            if (hvVal != 0xFFu && hvId != 0xFFu && (hvFlags & 0x30u) != 0u) {
                SehCallUsercallEaxRet0(aiBase + Game::AiRva::kMarkNetVarDirty,
                                       entAddr + Game::PlayerOff::kHeadVariantNetVar, &excHv);
            }
            uint8_t nmFlags = 0, nmId = 0xFFu, actFlags = 0, actId = 0xFFu;
            uint32_t actCnt2010 = 0, actCnt204C = 0;
            Core::SafeRead(entAddr + Game::PlayerOff::kNetMoveVar + 0x0Au, nmFlags);
            Core::SafeRead(entAddr + Game::PlayerOff::kNetMoveVar + 0x0Bu, nmId);
            Core::SafeRead(entAddr + Game::PlayerOff::kActionNetVar + 0x0Au, actFlags);
            Core::SafeRead(entAddr + Game::PlayerOff::kActionNetVar + 0x0Bu, actId);
            Core::SafeRead(entAddr + Game::PlayerOff::kActionNetVar + 0x10u, actCnt2010);
            Core::SafeRead(entAddr + Game::PlayerOff::kActionNetVar + 0x4Cu, actCnt204C);
            Core::Logger::Log("BOT_REPL",
                              "Bot[%d] ent=0x%08X f2C=0x%02X headElem(id=%u f=0x%02X v=0x%02X last=0x%02X exc=0x%X) "
                              "headVar(id=%u f=0x%02X v=%u last=%u exc=0x%X) netMove(id=%u f=0x%02X) "
                              "actList(id=%u f=0x%02X cnt=%u delta=%u)",
                              botIdx + 1, static_cast<uint32_t>(entAddr), flags2C,
                              heId, heFlags, heVal, heLast, excHe,
                              hvId, hvFlags, hvVal, hvLast, excHv,
                              nmId, nmFlags, actId, actFlags, actCnt2010, actCnt204C);
            Core::Logger::Flush();
        }
    }
    if (!ok && orig) {
        orig(thisPtr);
    }
}

void __fastcall HookPlayerActionSync(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<PlayerVf18Fn>(g_origPlayerActionSync.load(std::memory_order_acquire));
    const uintptr_t entAddr = reinterpret_cast<uintptr_t>(thisPtr);
    if (FindBotByEntity(entAddr) >= 0 && BotController::IsEnabled()) {
        uint32_t excCode = 0;
        if (SehCallPlayerVoidWithLocalFlag(reinterpret_cast<uintptr_t>(orig), thisPtr, &excCode)) {
            return;
        }
    }
    if (orig) orig(thisPtr);
}

void __fastcall HookPlayerPostNetSerialize(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<PlayerVf18Fn>(g_origPlayerPostNetSer.load(std::memory_order_acquire));
    const uintptr_t entAddr = reinterpret_cast<uintptr_t>(thisPtr);
    if (FindBotByEntity(entAddr) >= 0 && BotController::IsEnabled()) {
        uint32_t excCode = 0;
        if (SehCallPlayerVoidWithLocalFlag(reinterpret_cast<uintptr_t>(orig), thisPtr, &excCode)) {
            return;
        }
    }
    if (orig) orig(thisPtr);
}

void __fastcall HookPlayerCcUpdate(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<PlayerVf18Fn>(g_origPlayerCcUpdate.load(std::memory_order_acquire));
    const uintptr_t entAddr = reinterpret_cast<uintptr_t>(thisPtr);
    if (FindBotByEntity(entAddr) >= 0 && BotController::IsEnabled()) {
        uint32_t fsm = 0;
        float hp2 = 0.0f;
        uint16_t hFlags = 0;
        Core::SafeRead(entAddr + Game::PlayerOff::kWeaponFsmState, fsm);
        Core::SafeRead(entAddr + Game::PlayerOff::kHealth2, hp2);
        Core::SafeRead(entAddr + Game::PlayerOff::kHealthFlags, hFlags);
        if (fsm == 7u && hp2 > 0.0f && (hFlags & 0x02u) != 0u) {
            uint32_t excCode = 0;
            if (SehCallPlayerVoidWithLocalFlag(reinterpret_cast<uintptr_t>(orig), thisPtr, &excCode)) {
                return;
            }
        }
    }
    if (orig) orig(thisPtr);
}

bool EnsurePlayerReplHooksInstalled() {
    bool okAction = EnsureVtableSlotHook(
        "AI_EntityPlayer::vt[+0x408]",
        Game::AiRva::kPlayerVtableRva,
        Game::AiRva::kPlayerActionSyncSlotOff,
        Game::AiRva::kPlayerActionSync,
        reinterpret_cast<uintptr_t>(&HookPlayerActionSync),
        g_playerActionSyncHookActive,
        g_playerActionSyncSlot,
        g_origPlayerActionSync);
    bool okPost = EnsureVtableSlotHook(
        "AI_EntityPlayer::vt[+0x94]",
        Game::AiRva::kPlayerVtableRva,
        Game::AiRva::kPlayerPostNetSerializeSlotOff,
        Game::AiRva::kPlayerPostNetSerialize,
        reinterpret_cast<uintptr_t>(&HookPlayerPostNetSerialize),
        g_playerPostNetSerHookActive,
        g_playerPostNetSerSlot,
        g_origPlayerPostNetSer);
    bool okCc = EnsureVtableSlotHook(
        "AI_EntityPlayer::vt[+0x3EC]",
        Game::AiRva::kPlayerVtableRva,
        Game::AiRva::kPlayerCcUpdateSlotOff,
        Game::AiRva::kPlayerCcUpdate,
        reinterpret_cast<uintptr_t>(&HookPlayerCcUpdate),
        g_playerCcUpdateHookActive,
        g_playerCcUpdateSlot,
        g_origPlayerCcUpdate);
    return okAction && okPost && okCc;
}

void RemovePlayerReplHooks(const char* reason) {
    if (g_playerActionSyncHookActive.exchange(false, std::memory_order_acq_rel)) {
        const uintptr_t slotAddr = g_playerActionSyncSlot.exchange(0, std::memory_order_acq_rel);
        const uintptr_t origFn = g_origPlayerActionSync.exchange(0, std::memory_order_acq_rel);
        bool restored = (slotAddr && origFn) &&
            WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerActionSync), origFn);
        Core::Logger::Log("HOOK", "AI_EntityPlayer::vt[+0x408] hook removed (%s): restored=%d",
                          reason, restored ? 1 : 0);
    }
    if (g_playerPostNetSerHookActive.exchange(false, std::memory_order_acq_rel)) {
        const uintptr_t slotAddr = g_playerPostNetSerSlot.exchange(0, std::memory_order_acq_rel);
        const uintptr_t origFn = g_origPlayerPostNetSer.exchange(0, std::memory_order_acq_rel);
        bool restored = (slotAddr && origFn) &&
            WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerPostNetSerialize), origFn);
        Core::Logger::Log("HOOK", "AI_EntityPlayer::vt[+0x94] hook removed (%s): restored=%d",
                          reason, restored ? 1 : 0);
    }
    if (g_playerCcUpdateHookActive.exchange(false, std::memory_order_acq_rel)) {
        const uintptr_t slotAddr = g_playerCcUpdateSlot.exchange(0, std::memory_order_acq_rel);
        const uintptr_t origFn = g_origPlayerCcUpdate.exchange(0, std::memory_order_acq_rel);
        bool restored = (slotAddr && origFn) &&
            WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerCcUpdate), origFn);
        Core::Logger::Log("HOOK", "AI_EntityPlayer::vt[+0x3EC] hook removed (%s): restored=%d",
                          reason, restored ? 1 : 0);
    }
    Core::Logger::Flush();
}

bool EnsurePlayerVf19HookInstalled() {
    uintptr_t aiBase = 0;
    if (!EnsureVtableSlotHook(
            "AI_EntityPlayer::vf[19]",
            Game::AiRva::kPlayerVtableRva,
            Game::AiRva::kPlayerVf19SlotOff,
            Game::AiRva::kPlayerVf19,
            reinterpret_cast<uintptr_t>(&HookPlayerVf19),
            g_playerVf19HookActive,
            g_playerVf19Slot,
            g_origPlayerVf19,
            &aiBase)) {
        return false;
    }
    g_playerVf19AiBase.store(aiBase, std::memory_order_release);
    return true;
}

void RemovePlayerVf19Hook(const char* reason) {
    if (!g_playerVf19HookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_playerVf19HookActive.store(false, std::memory_order_release);
    g_playerVf19AiBase.store(0, std::memory_order_release);

    const uintptr_t slotAddr = g_playerVf19Slot.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origFn = g_origPlayerVf19.exchange(0, std::memory_order_acq_rel);
    bool restored = false;
    if (slotAddr && origFn) {
        restored = WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerVf19), origFn);
    }
    Core::Logger::Log("HOOK", "AI_EntityPlayer::vf[19] hook removed (%s): restored=%d",
                      reason, restored ? 1 : 0);
    Core::Logger::Flush();
}

void __fastcall HookNetPlayerVf18(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<NetPlayerVf18Fn>(g_origNetPlayerVf18.load(std::memory_order_acquire));
    const uintptr_t npAddr = reinterpret_cast<uintptr_t>(thisPtr);
    const uintptr_t localNp = g_localNetPlayer.load(std::memory_order_acquire);

    const bool armed = g_spawningNetPlayerArmed.load(std::memory_order_acquire);
    const bool isOurNetPlayer = (npAddr != 0 && npAddr != localNp && armed);
    if (!isOurNetPlayer) {
        if (orig) orig(thisPtr);
        return;
    }

    g_spawningNetPlayerArmed.store(false, std::memory_order_release);

    Core::AiClassRef ai;
    const uintptr_t aiBase = ai ? ai.Base() : 0;

    uint8_t preFlags = 0;
    uint8_t preBytes[4]{};
    uint32_t preUid = 0, prePeer = 0, pGao = 0;
    Core::SafeRead(npAddr + 0x14, pGao);
    Core::SafeRead(npAddr + 0x2C, preFlags);
    Core::SafeReadBytes(npAddr + 0xB4, preBytes, sizeof(preBytes));
    Core::SafeRead(npAddr + 0xB8, preUid);
    Core::SafeRead(npAddr + 0xBC, prePeer);

    Core::Logger::Log("NETP_VF18", "Intercepted bot cNetPlayer=0x%08X pGao=0x%08X | pre: f=0x%02X tc=[%02X %02X %02X %02X] uid=0x%08X peer=0x%08X",
                      static_cast<uint32_t>(npAddr), pGao, preFlags,
                      preBytes[0], preBytes[1], preBytes[2], preBytes[3], preUid, prePeer);

    const uint32_t targetTeam = g_netPlayerTargetTeam.load(std::memory_order_acquire);
    const uint8_t targetClass = g_netPlayerTargetClass.load(std::memory_order_acquire);
    const uint32_t reqUid = g_netPlayerTargetUid.exchange(0u, std::memory_order_acq_rel);
    const uint8_t reqSubIdx = g_netPlayerTargetLobbySubIdx.exchange(0u, std::memory_order_acq_rel);
    const uint32_t rulesMgr = aiBase ? ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr) : 0u;
    ResetBotRegistryIfMatchChanged(rulesMgr);
    const uint32_t chosenUid = (reqUid != 0u) ? reqUid : (0x71000000u + g_netPlayerSeq.fetch_add(1, std::memory_order_acq_rel));
    const bool hasSessSlot = (reqSubIdx >= 1u && reqSubIdx <= kMaxLobbyBotSubIdx);

    wchar_t explicitNameBuf[32]{};
    if (hasSessSlot && g_lobbyBots[reqSubIdx].active && g_lobbyBots[reqSubIdx].nameUtf8[0] != '\0') {
        MultiByteToWideChar(CP_UTF8, 0, g_lobbyBots[reqSubIdx].nameUtf8, -1,
                            explicitNameBuf, static_cast<int>(std::size(explicitNameBuf)));
        explicitNameBuf[std::size(explicitNameBuf) - 1] = L'\0';
    }

    *reinterpret_cast<uint8_t*>(npAddr + 0x2C) = static_cast<uint8_t>(preFlags & ~0x01u);
    *reinterpret_cast<uint8_t*>(npAddr + 0xB4) = static_cast<uint8_t>(targetTeam);
    *reinterpret_cast<uint8_t*>(npAddr + 0xB5) = (targetClass <= 2u) ? targetClass : 0u;
    *reinterpret_cast<uint32_t*>(npAddr + 0xB8) = chosenUid;
    *reinterpret_cast<uint32_t*>(npAddr + 0xBC) = 0xFFu;
    *reinterpret_cast<uint8_t*>(npAddr + Game::NetPlayerOff::kLoadoutReady0) = 1;
    *reinterpret_cast<uint8_t*>(npAddr + Game::NetPlayerOff::kLoadoutReady1) = 1;
    *reinterpret_cast<uint8_t*>(npAddr + Game::NetPlayerOff::kLoadoutReady2) = 1;

    uint32_t excCode = 0;
    uintptr_t excAddr = 0;
    const bool ok = orig ? SehCallNetPlayerVf18(reinterpret_cast<uintptr_t>(orig), thisPtr, &excCode, &excAddr) : false;
    std::string excStr = FormatExcInfo(excCode, excAddr, aiBase);

    *reinterpret_cast<uint8_t*>(npAddr + Game::NetPlayerOff::kLoadoutReady0) = 1;
    *reinterpret_cast<uint8_t*>(npAddr + Game::NetPlayerOff::kLoadoutReady1) = 1;
    *reinterpret_cast<uint8_t*>(npAddr + Game::NetPlayerOff::kLoadoutReady2) = 1;

    uint8_t postFlags = 0, postTeam = 0;
    uint32_t postUid = 0, b0Ptr = 0;
    Core::SafeRead(npAddr + 0x2C, postFlags);
    if ((postFlags & 0x01u) != 0) {
        Core::Logger::Log("NETP_VF18", "WARNING: IS_LOCAL bit re-set inside cNetPlayer::vf[18] (f=0x%02X); clearing again.", postFlags);
        postFlags = static_cast<uint8_t>(postFlags & ~0x01u);
        *reinterpret_cast<uint8_t*>(npAddr + 0x2C) = postFlags;
    }
    Core::SafeRead(npAddr + 0xB0, b0Ptr);
    Core::SafeRead(npAddr + 0xB4, postTeam);
    Core::SafeRead(npAddr + 0xB8, postUid);

    if (hasSessSlot && g_lobbyBots[reqSubIdx].active) {
        g_lobbyBots[reqSubIdx].spawnedInMatch = true;
    }
    RegisterOrUpdateBot(postUid ? postUid : chosenUid, npAddr, 0, 0, postTeam, targetClass,
                        0u, 0u, 0xFFu, 0xFFu, hasSessSlot, reqSubIdx,
                        explicitNameBuf[0] != L'\0' ? explicitNameBuf : nullptr);

    Core::Logger::Log("NETP_VF18", "Post-init: ok=%d %s f=0x%02X team=%u cls=%u(%s) uid=0x%08X b0=0x%08X rdy=[1,1,1]",
                      ok ? 1 : 0, excStr.c_str(), postFlags, postTeam,
                      static_cast<uint32_t>(targetClass), ClassTagAscii(targetClass),
                      postUid, b0Ptr);
    if (aiBase) {
        if (ok) {
            const uint32_t scoreMgr = ReadAiSingleton(aiBase, Game::AiRva::kScoreboardManagerPtr);
            if (scoreMgr) {
                uint32_t syncExc = 0;
                uintptr_t syncAddr = 0;
                const bool syncOk = SehCallScoreboardSync(
                    aiBase + Game::AiRva::kScoreboardSyncToUi,
                    reinterpret_cast<void*>(scoreMgr), 0xFFu, &syncExc, &syncAddr);
                std::string syncExcStr = FormatExcInfo(syncExc, syncAddr, aiBase);
                Core::Logger::Log("NETP_VF18", "ScoreboardSyncToUI(0xFF): ok=%d %s",
                                  syncOk ? 1 : 0, syncExcStr.c_str());
            }
            if (g_autoSpawnBodyAfterNetPlayer.exchange(false, std::memory_order_acq_rel)) {
                g_pendingNetPlayerForBody.store(npAddr, std::memory_order_release);
                g_pendingCmd.store(3, std::memory_order_release);
                Core::Logger::Log("NETP_VF18", "Auto-queued body spawn for cNetPlayer=0x%08X on next tick.",
                                  static_cast<uint32_t>(npAddr));
            }
        } else {
            g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
        }
        LogNetPlayersSummary("NETP_VF18", aiBase);
        LogScoreboardNonZero("NETP_VF18", aiBase);
    }
    Core::Logger::Flush();
}

bool EnsureNetPlayerVf18HookInstalled() {
    return EnsureVtableSlotHook(
        "cNetPlayer::vf[18]",
        Game::AiRva::kNetPlayerVtableRva,
        Game::AiRva::kNetPlayerVf18SlotOff,
        Game::AiRva::kNetPlayerVf18,
        reinterpret_cast<uintptr_t>(&HookNetPlayerVf18),
        g_netPlayerVf18HookActive,
        g_netPlayerVf18Slot,
        g_origNetPlayerVf18);
}

void RemoveNetPlayerVf18Hook(const char* reason) {
    if (!g_netPlayerVf18HookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_netPlayerVf18HookActive.store(false, std::memory_order_release);
    g_spawningNetPlayerArmed.store(false, std::memory_order_release);

    const uintptr_t slotAddr = g_netPlayerVf18Slot.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origFn = g_origNetPlayerVf18.exchange(0, std::memory_order_acq_rel);
    bool restored = false;
    if (slotAddr && origFn) {
        restored = WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookNetPlayerVf18), origFn);
    }
    Core::Logger::Log("HOOK", "cNetPlayer::vf[18] hook removed (%s): restored=%d",
                      reason, restored ? 1 : 0);
    Core::Logger::Flush();
}

void __fastcall HookPlayerDamage(void* thisPtr, void* /*edx*/, void* dmgEvent, void* arg2) {
    auto orig = reinterpret_cast<DamageOnHitFn>(g_origPlayerDamage.load(std::memory_order_acquire));

    const uintptr_t selfAddr = reinterpret_cast<uintptr_t>(thisPtr);
    const uintptr_t evAddr = reinterpret_cast<uintptr_t>(dmgEvent);

    uint32_t victimPtrPtr = 0, victimEnt = 0;
    uint8_t evType = 0, subType = 0;
    Core::SafeRead(selfAddr + 0x0C, victimPtrPtr);
    if (victimPtrPtr) {
        Core::SafeRead(victimPtrPtr, victimEnt);
    }
    if (evAddr) {
        Core::SafeRead(evAddr + 0x02, evType);
        Core::SafeRead(evAddr + 0x1B, subType);
    }

    float hpBefore = 0.0f;
    uint32_t team = 0;
    uint16_t hFlags = 0;
    uint8_t flags = 0, alleg = 0;
    if (victimEnt) {
        Core::SafeRead(victimEnt + Game::EntityOff::kFlags, flags);
        Core::SafeRead(victimEnt + Game::PlayerOff::kTeam, team);
        Core::SafeRead(victimEnt + Game::PlayerOff::kAllegiance, alleg);
        Core::SafeRead(victimEnt + Game::PlayerOff::kHealthFlags, hFlags);
        Core::SafeRead(victimEnt + Game::PlayerOff::kHealth2, hpBefore);
    }

    if (orig) {
        orig(thisPtr, dmgEvent, arg2);
    }

    float hpAfter = 0.0f;
    if (victimEnt) {
        Core::SafeRead(victimEnt + Game::PlayerOff::kHealth2, hpAfter);
    }

    if (evType == 1 || std::fabs(hpAfter - hpBefore) >= 0.001f) {
        Core::Logger::Log("DMG", "victim=0x%08X f=0x%02X team=%u alleg=%u hFlags=0x%04X evType=%u sub=%u hp2: %.2f -> %.2f",
                          victimEnt, flags, team, alleg, hFlags, evType, subType, hpBefore, hpAfter);
        Core::Logger::Flush();
    }
}

bool EnsureDamageHookInstalled() {
    return EnsureVtableSlotHook(
        "cPlayerDamageState::OnDamage",
        Game::AiRva::kDamageStateVtableRva,
        Game::AiRva::kDamageStateOnDmgOff,
        Game::AiRva::kDamageStateOnDamage,
        reinterpret_cast<uintptr_t>(&HookPlayerDamage),
        g_dmgHookActive,
        g_dmgVtableSlot,
        g_origPlayerDamage);
}

void RemoveDamageHook(const char* reason) {
    if (!g_dmgHookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_dmgHookActive.store(false, std::memory_order_release);

    const uintptr_t slotAddr = g_dmgVtableSlot.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origFn = g_origPlayerDamage.exchange(0, std::memory_order_acq_rel);
    bool restored = false;
    if (slotAddr && origFn) {
        restored = WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerDamage), origFn);
    }
    Core::Logger::Log("HOOK", "cPlayerDamageState::OnDamage hook removed (%s): restored=%d",
                      reason, restored ? 1 : 0);
    Core::Logger::Flush();
}

// --- Weapon Loadout Hook (AI_EntityPlayer::vt[+0x3B0] = 0x101D1420) ---
bool SehCollectLoadedWeaponElems(uintptr_t loadoutMgr, uint32_t outElems[256], size_t* outCount) noexcept {
    if (outCount) *outCount = 0;
    if (!loadoutMgr || !outElems || !outCount) return false;
    uint32_t exc = 0;
    __try {
        const int32_t cnt = *reinterpret_cast<const int32_t*>(loadoutMgr + Game::LoadoutMgrOff::kLoadedWpnCount);
        const uintptr_t dataPtr = *reinterpret_cast<const uintptr_t*>(loadoutMgr + Game::LoadoutMgrOff::kLoadedWpnData);
        if (!dataPtr || cnt <= 0 || cnt > 256) return false;
        size_t written = 0;
        const uint32_t* arr = reinterpret_cast<const uint32_t*>(dataPtr);
        for (int32_t i = 0; i < cnt && written < 256u; ++i) {
            const uint32_t elem = arr[i];
            if (elem >= 1u && elem <= 0xFEu) {
                outElems[written++] = elem;
            }
        }
        *outCount = written;
        return written > 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        (void)exc;
        *outCount = 0;
        return false;
    }
}

void PickClassWeaponLoadout(uintptr_t aiBase,
                            uint8_t classId,
                            uint32_t seed,
                            uint8_t& outW0,
                            uint8_t& outW1,
                            size_t& outLiveCatalogCount) noexcept {
    static constexpr uint8_t kCat0Pistols[]  = { 0x9A, 0x81, 0xAD, 0x9B, 0x70, 0x6B, 0x9C, 0x65 };
    static constexpr uint8_t kCat1PdwMp[]    = { 0x7A, 0x67, 0x7F, 0x6D, 0x98, 0x7E };
    static constexpr uint8_t kCat2Shotguns[] = { 0x97, 0xB1, 0xA7, 0x6F, 0x7C };
    static constexpr uint8_t kCat3Smgs[]     = { 0x72, 0x6C, 0x75, 0x74, 0x77 };
    static constexpr uint8_t kCat4Ars[]      = { 0xDC, 0x68, 0x69, 0x66, 0x6E, 0x76, 0x73, 0x80, 0x86 };
    static constexpr uint8_t kCat5Lmgs[]     = { 0x83, 0xA9, 0x82, 0x84, 0x79, 0x6A, 0x78, 0x7B };
    static constexpr uint8_t kCat6Snipers[]  = { 0xB2, 0x85, 0x94, 0x71, 0xB4, 0x93, 0x95, 0xB3 };

    uint32_t liveElems[256]{};
    size_t liveCnt = 0;
    const uintptr_t loadoutMgr = aiBase ? ReadAiSingleton(aiBase, Game::AiRva::kDefaultLoadoutTablePtr) : 0u;
    if (loadoutMgr) {
        SehCollectLoadedWeaponElems(loadoutMgr, liveElems, &liveCnt);
    }
    outLiveCatalogCount = liveCnt;

    auto isLive = [&](uint8_t elem) -> bool {
        if (liveCnt == 0) return false;
        for (size_t k = 0; k < liveCnt; ++k) {
            if (liveElems[k] == static_cast<uint32_t>(elem)) return true;
        }
        return false;
    };

    std::array<uint8_t, 32> primPool{};
    size_t primCnt = 0;
    auto pushPrimPool = [&](const uint8_t* arr, size_t n, bool filterLive) {
        for (size_t k = 0; k < n && primCnt < primPool.size(); ++k) {
            if (!filterLive || isLive(arr[k])) {
                primPool[primCnt++] = arr[k];
            }
        }
    };

    const bool useLiveFilter = (liveCnt > 0);
    if (classId == 1u) {
        // Scout: Snipers & SMGs
        pushPrimPool(kCat6Snipers, std::size(kCat6Snipers), useLiveFilter);
        pushPrimPool(kCat3Smgs, std::size(kCat3Smgs), useLiveFilter);
    } else if (classId == 2u) {
        // Engineer: PDWs & Shotguns
        pushPrimPool(kCat1PdwMp, std::size(kCat1PdwMp), useLiveFilter);
        pushPrimPool(kCat2Shotguns, std::size(kCat2Shotguns), useLiveFilter);
    } else {
        // Rifleman: Assault Rifles & LMGs
        pushPrimPool(kCat4Ars, std::size(kCat4Ars), useLiveFilter);
        pushPrimPool(kCat5Lmgs, std::size(kCat5Lmgs), useLiveFilter);
    }

    if (primCnt > 0) {
        outW0 = primPool[seed % primCnt];
    } else {
        // Fallback 1: live default loadout table per class ([AICLASS+0x771000] + 0x6C + cls*0x28)
        uint32_t defPrim = 0;
        if (loadoutMgr && classId <= 2u) {
            Core::SafeRead(loadoutMgr + Game::LoadoutMgrOff::kClassDefaultBase +
                               static_cast<uintptr_t>(classId) * Game::LoadoutMgrOff::kClassDefaultStride,
                           defPrim);
        }
        if (defPrim >= 1u && defPrim <= 0xFEu) {
            outW0 = static_cast<uint8_t>(defPrim);
        } else {
            outW0 = (classId == 1u) ? 0xB2u : ((classId == 2u) ? 0x7Au : 0xDCu);
        }
    }

    std::array<uint8_t, 16> secPool{};
    size_t secCnt = 0;
    for (uint8_t p : kCat0Pistols) {
        if ((!useLiveFilter || isLive(p)) && secCnt < secPool.size()) {
            secPool[secCnt++] = p;
        }
    }
    if (classId == 1u) {
        for (uint8_t mp : kCat1PdwMp) {
            if ((!useLiveFilter || isLive(mp)) && secCnt < secPool.size()) {
                secPool[secCnt++] = mp;
            }
        }
    }

    if (secCnt > 0) {
        outW1 = secPool[(seed / 3u) % secCnt];
    } else {
        uint32_t defSec = 0;
        if (loadoutMgr && classId <= 2u) {
            Core::SafeRead(loadoutMgr + Game::LoadoutMgrOff::kClassDefaultBase + 0x04u +
                               static_cast<uintptr_t>(classId) * Game::LoadoutMgrOff::kClassDefaultStride,
                           defSec);
        }
        outW1 = (defSec >= 1u && defSec <= 0xFEu) ? static_cast<uint8_t>(defSec) : 0x9Au;
    }
}

uint8_t __fastcall HookPlayerPrepareLoadout(void* thisPtr, void* /*edx*/) {
    const uintptr_t origFn = g_origPlayerLoadout.load(std::memory_order_acquire);
    const uintptr_t entAddr = reinterpret_cast<uintptr_t>(thisPtr);

    uint8_t origRes = 0;
    uint32_t excCode = 0;
    uintptr_t excAddr = 0;
    const bool callOk = origFn ? SehCallPlayerLoadout(origFn, thisPtr, &origRes, &excCode, &excAddr) : false;

    if (!IsBotEntityPtr(entAddr)) {
        return callOk ? origRes : 0u;
    }

    uint8_t bank = 0, w0 = 0, w1 = 0, w2 = 0;
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponBank, bank);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponElem0, w0);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponElem1, w1);
    Core::SafeRead(entAddr + Game::PlayerOff::kWeaponElem2, w2);

    const int botIdx = FindBotByEntity(entAddr);
    if (!g_cfg.botDiverseWeapons && callOk && origRes != 0 && bank != 0 && bank != 0xFFu && w0 != 0 && w0 != 0xFFu) {
        if (botIdx >= 0 && !g_bots[botIdx].wpnLogged) {
            g_bots[botIdx].wpnLogged = true;
            Core::Logger::Log("BOT_WPN", "Bot[%d] ent=0x%08X native loadout ok: bank=0x%02X w=(0x%02X,0x%02X,0x%02X)",
                              botIdx + 1, static_cast<uint32_t>(entAddr), bank, w0, w1, w2);
            Core::Logger::Flush();
        }
        return 1u;
    }

    uintptr_t aiBase = g_aiBaseCached.load(std::memory_order_acquire);
    if (!aiBase) {
        Core::AiClassRef ai;
        if (ai) {
            aiBase = ai.Base();
            g_aiBaseCached.store(aiBase, std::memory_order_release);
        }
    }

    uint8_t chosenBank = 0x2Bu;
    if (aiBase) {
        uint8_t b = 0;
        if (Core::SafeRead(aiBase + Game::AiRva::kWeaponBankIdxByte, b) && b != 0u && b != 0xFFu) {
            chosenBank = b;
        }
    }
    uint8_t chosenW0 = 0xDCu, chosenW1 = 0x9Au, chosenW2 = 0x9Au;
    const uint8_t cls = (botIdx >= 0) ? g_bots[botIdx].classId : g_botTargetClass.load(std::memory_order_acquire);
    const char* modeLabel = "diverseClass";
    size_t liveCatCnt = 0;

    if (g_cfg.botDiverseWeapons) {
        if (botIdx >= 0 && g_bots[botIdx].primaryWpnElem != 0u) {
            chosenW0 = g_bots[botIdx].primaryWpnElem;
            chosenW1 = (g_bots[botIdx].secondaryWpnElem != 0u) ? g_bots[botIdx].secondaryWpnElem : 0x9Au;
            chosenW2 = chosenW1;
            modeLabel = "diverseCached";
        } else {
            const uint32_t seed = static_cast<uint32_t>(GetTickCount()) ^
                                  (static_cast<uint32_t>(botIdx >= 0 ? (botIdx + 1) : 1) * 2654435761u) ^
                                  static_cast<uint32_t>(entAddr);
            PickClassWeaponLoadout(aiBase, cls, seed, chosenW0, chosenW1, liveCatCnt);
            chosenW2 = chosenW1;
            if (botIdx >= 0) {
                g_bots[botIdx].primaryWpnElem = chosenW0;
                g_bots[botIdx].secondaryWpnElem = chosenW1;
            }
        }
    } else {
        modeLabel = "fallback";
        const uint32_t localEnt = aiBase ? FindLocalPlayerEntity(aiBase) : 0u;
        if (localEnt) {
            uint8_t lb = 0, lw0 = 0, lw1 = 0, lw2 = 0;
            Core::SafeRead(localEnt + Game::PlayerOff::kWeaponBank, lb);
            Core::SafeRead(localEnt + Game::PlayerOff::kWeaponElem0, lw0);
            Core::SafeRead(localEnt + Game::PlayerOff::kWeaponElem1, lw1);
            Core::SafeRead(localEnt + Game::PlayerOff::kWeaponElem2, lw2);
            if (lb != 0 && lb != 0xFFu && lw0 != 0 && lw0 != 0xFFu) {
                chosenBank = lb;
                chosenW0 = lw0;
                chosenW1 = (lw1 != 0 && lw1 != 0xFFu) ? lw1 : 0x9Au;
                chosenW2 = lw2;
                modeLabel = "localCopy";
            }
        }
    }

    *reinterpret_cast<uint8_t*>(entAddr + Game::PlayerOff::kWeaponBank) = chosenBank;
    *reinterpret_cast<uint8_t*>(entAddr + Game::PlayerOff::kWeaponElem0) = chosenW0;
    *reinterpret_cast<uint8_t*>(entAddr + Game::PlayerOff::kWeaponElem1) = chosenW1;
    *reinterpret_cast<uint8_t*>(entAddr + Game::PlayerOff::kWeaponElem2) = chosenW2;
    *reinterpret_cast<uint8_t*>(entAddr + Game::PlayerOff::kLoadoutReadyFlag) = 1u;
    *reinterpret_cast<uint32_t*>(entAddr + Game::PlayerOff::kWeaponFsmState) = 1u;

    if (botIdx < 0 || !g_bots[botIdx].wpnLogged) {
        if (botIdx >= 0) g_bots[botIdx].wpnLogged = true;
        std::string excStr = FormatExcInfo(excCode, excAddr, aiBase);
        Core::Logger::Log("BOT_WPN", "Bot[%d] cls=%u(%s) ent=0x%08X injected loadout (%s): origOk=%d origRes=%u liveCat=%zu %s -> bank=0x%02X w=(0x%02X,0x%02X,0x%02X) fsm=1",
                          botIdx >= 0 ? (botIdx + 1) : 0,
                          static_cast<uint32_t>(cls), ClassTagAscii(cls),
                          static_cast<uint32_t>(entAddr), modeLabel,
                          callOk ? 1 : 0, origRes, liveCatCnt, excStr.c_str(),
                          chosenBank, chosenW0, chosenW1, chosenW2);
        Core::Logger::Flush();
    }
    return 1u;
}

bool EnsurePlayerLoadoutHookInstalled() {
    uintptr_t aiBase = 0;
    if (!EnsureVtableSlotHook(
            "AI_EntityPlayer::vt[+0x3B0] PrepareLoadout",
            Game::AiRva::kPlayerVtableRva,
            Game::AiRva::kPlayerLoadoutSlotOff,
            Game::AiRva::kPlayerPrepareLoadout,
            reinterpret_cast<uintptr_t>(&HookPlayerPrepareLoadout),
            g_playerLoadoutHookActive,
            g_playerLoadoutSlot,
            g_origPlayerLoadout,
            &aiBase)) {
        return false;
    }
    g_aiBaseCached.store(aiBase, std::memory_order_release);
    return true;
}

void RemovePlayerLoadoutHook(const char* reason) {
    if (!g_playerLoadoutHookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_playerLoadoutHookActive.store(false, std::memory_order_release);
    const uintptr_t slotAddr = g_playerLoadoutSlot.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origFn = g_origPlayerLoadout.exchange(0, std::memory_order_acq_rel);
    bool restored = false;
    if (slotAddr && origFn) {
        restored = WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookPlayerPrepareLoadout), origFn);
    }
    Core::Logger::Log("HOOK", "AI_EntityPlayer::vt[+0x3B0] hook removed (%s): restored=%d",
                      reason, restored ? 1 : 0);
    Core::Logger::Flush();
}

// --- Engine FreeWString & ApiTable Roster Hooks (for distinct Bot names + Tab scoreboard UI) ---
void __fastcall HookEngineFreeWString(void* thisPtr, void* /*edx*/, void* ptr) {
    const uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    const uintptr_t lo = reinterpret_cast<uintptr_t>(&g_bots[0]);
    const uintptr_t hi = reinterpret_cast<uintptr_t>(&g_bots[kMaxBots]);
    if (p >= lo && p < hi) {
        return;
    }
    uintptr_t origAddr = g_origFreeWStr.load(std::memory_order_acquire);
    if (!origAddr && g_isDx11 && g_exeBase != 0u) {
        origAddr = (g_exeBase - Game::Dx11Va::kPreferredBase) + Game::Dx11Va::kEngineFreeWString;
    }
    auto orig = reinterpret_cast<EngineFreeWStrFn>(origAddr);
    if (orig) {
        orig(thisPtr, ptr);
    }
}

bool IsOnlineSessionActive(uintptr_t& outModeObj,
                           uint8_t& outLocalPeerId,
                           uint8_t& outIsHost,
                           uint32_t& outSessionCnt) noexcept {
    outModeObj = 0;
    outLocalPeerId = 0;
    outIsHost = 0;
    outSessionCnt = 0;
    if (!g_isDx11 || g_exeBase == 0) {
        return false;
    }
    const uintptr_t relDelta = g_exeBase - Game::Dx11Va::kPreferredBase;
    uintptr_t modeObj = 0;
    if (!Core::SafeRead(relDelta + Game::Dx11Va::kNetModeObjPtr, modeObj) || !modeObj) {
        return false;
    }
    uintptr_t vt = 0;
    uint8_t isHost = 0, localPeer = 0, recSize = 0;
    uint32_t sessCnt = 0;
    if (!Core::SafeRead(modeObj, vt) || vt != (relDelta + Game::Dx11Va::kOnlineModeVtable) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRecordSize, recSize) ||
        recSize != Game::OnlineLobbyOff::kRecordExpectedSize ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kIsHost, isHost) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kLocalPeerId, localPeer) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt)) {
        return false;
    }
    if (sessCnt > Game::OnlineLobbyOff::kMaxSessionSlots) {
        sessCnt = static_cast<uint32_t>(Game::OnlineLobbyOff::kMaxSessionSlots);
    }
    outModeObj = modeObj;
    outLocalPeerId = localPeer;
    outIsHost = isHost;
    outSessionCnt = sessCnt;
    return true;
}

bool IsHostedOnlineSessionActive(uintptr_t& outModeObj, uint8_t& outHostPeerId, uint32_t& outSessionCnt) noexcept {
    outModeObj = 0;
    outHostPeerId = 0;
    outSessionCnt = 0;
    if (!g_lobbyOnlineHostActive.load(std::memory_order_acquire)) {
        return false;
    }
    uint8_t isHost = 0;
    if (!IsOnlineSessionActive(outModeObj, outHostPeerId, isHost, outSessionCnt) || isHost == 0u) {
        outModeObj = 0;
        outHostPeerId = 0;
        outSessionCnt = 0;
        return false;
    }
    return true;
}

bool IsInjectedLobbyBotSlotOnMode(uintptr_t modeObj, int32_t slotIdx) noexcept {
    if (!modeObj || slotIdx < 0) return false;
    uint32_t sessCnt = 0u;
    if (!Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt) ||
        sessCnt > Game::OnlineLobbyOff::kMaxSessionSlots ||
        static_cast<uint32_t>(slotIdx) >= sessCnt) {
        return false;
    }
    const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                               static_cast<uintptr_t>(slotIdx) * Game::OnlineLobbyOff::kSlotStride;
    uint8_t slotSub = 0u;
    if (!Core::SafeRead(slotAddr + Game::SessionSlotOff::kLocalSubIdx, slotSub)) {
        return false;
    }
    if (slotSub >= 1u && slotSub <= kMaxLobbyBotSubIdx) {
        return true;
    }
    char platPrefix[9]{};
    return Core::SafeReadBytes(slotAddr + Game::SessionSlotOff::kPlatformIdBlob, platPrefix, sizeof(platPrefix)) &&
           std::memcmp(platPrefix, "GRFS_BOT_", 9) == 0;
}

bool IsLobbyBotSlotOnHost(int32_t idx) noexcept {
    if (idx < 0) return false;
    uintptr_t modeObj = 0;
    uint8_t hostPeer = 0;
    uint32_t sessCnt = 0;
    if (!IsHostedOnlineSessionActive(modeObj, hostPeer, sessCnt)) {
        return false;
    }
    const uint32_t uIdx = static_cast<uint32_t>(idx);
    if (uIdx >= sessCnt) return false;
    const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                               static_cast<uintptr_t>(uIdx) * Game::OnlineLobbyOff::kSlotStride;
    uint8_t peerId = 0, subIdx = 0;
    if (!Core::SafeRead(slotAddr + Game::SessionSlotOff::kPeerId, peerId) ||
        !Core::SafeRead(slotAddr + Game::SessionSlotOff::kLocalSubIdx, subIdx)) {
        return false;
    }
    return (peerId == hostPeer && subIdx >= 1u && subIdx <= kMaxLobbyBotSubIdx);
}

int32_t __cdecl HookApiGetSessionIdxByUid(uint32_t userId) {
    const int botIdx = FindBotByUid(userId);
    if (botIdx >= 0 && !g_bots[botIdx].hasSessionSlot) {
        return g_bots[botIdx].sessionIdx;
    }
    auto orig = reinterpret_cast<ApiGetSessionIdxByUidFn>(g_origApiGetSessionIdxByUid.load(std::memory_order_acquire));
    return orig ? orig(userId) : -1;
}

int32_t __cdecl HookApiGetSessionCount() {
    auto orig = reinterpret_cast<ApiGetSessionCountFn>(g_origApiGetSessionCount.load(std::memory_order_acquire));
    const int32_t realCnt = orig ? orig() : 0;
    g_lastRealSessionCount.store(realCnt, std::memory_order_release);

    const uintptr_t aiBase = g_aiBaseCached.load(std::memory_order_acquire);
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (aiBase != 0 && retAddr == aiBase + Game::AiRva::kGetPlayerNameRetRva) {
        const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
        int32_t virtualCnt = 0;
        for (uint32_t i = 0; i < cnt; ++i) {
            if (!g_bots[i].hasSessionSlot) {
                ++virtualCnt;
            }
        }
        return realCnt + virtualCnt;
    }
    return realCnt;
}

uint32_t __cdecl HookApiGetUserIdByIdx(int32_t idx) {
    const int botIdx = FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire));
    if (botIdx >= 0) {
        return g_bots[botIdx].userId;
    }
    auto orig = reinterpret_cast<ApiGetUserIdByIdxFn>(g_origApiGetUserIdByIdx.load(std::memory_order_acquire));
    return orig ? orig(idx) : 0xFFFFFFFFu;
}

const wchar_t* __cdecl HookApiGetPlayerName(int32_t idx) {
    if (g_freeWStrHookActive.load(std::memory_order_acquire)) {
        const int botIdx = FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire));
        if (botIdx >= 0) {
            return g_bots[botIdx].name;
        }
    }
    auto orig = reinterpret_cast<ApiGetPlayerNameFn>(g_origApiGetPlayerName.load(std::memory_order_acquire));
    return orig ? orig(idx) : L"";
}

void __cdecl HookApiGetPlayerInfo3C(int32_t idx, void* outBuf, uint32_t sz) {
    if (FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire)) >= 0) {
        return;
    }
    auto orig = reinterpret_cast<ApiGetPlayerInfo3CFn>(g_origApiGetPlayerInfo3C.load(std::memory_order_acquire));
    if (orig) orig(idx, outBuf, sz);
}

void __cdecl HookApiGetPlayerInfo2E80(int32_t idx, void* outBuf, uint32_t sz) {
    const int botIdx = FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire));
    if (botIdx >= 0) {
        if (outBuf && sz >= 1) {
            static_cast<uint8_t*>(outBuf)[0] = static_cast<uint8_t>(g_bots[botIdx].team);
        }
        return;
    }
    auto orig = reinterpret_cast<ApiGetPlayerInfo2E80Fn>(g_origApiGetPlayerInfo2E80.load(std::memory_order_acquire));
    if (orig) orig(idx, outBuf, sz);
}

uint8_t __cdecl HookApiGetFlag30C8(int32_t idx) {
    if (FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire)) >= 0) {
        return 0;
    }
    uintptr_t modeObj = 0;
    uint8_t localPeer = 0, isHost = 0;
    uint32_t sessCnt = 0;
    if (IsOnlineSessionActive(modeObj, localPeer, isHost, sessCnt) &&
        IsInjectedLobbyBotSlotOnMode(modeObj, idx)) {
        return 0;
    }
    auto orig = reinterpret_cast<ApiGetPlayerFlag1Fn>(g_origApiGetPlayerFlag30C8.load(std::memory_order_acquire));
    return orig ? orig(idx) : 0;
}

uint8_t __cdecl HookApiGetFlag30F4(int32_t idx, uint32_t arg) {
    if (FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire)) >= 0) {
        return 0;
    }
    auto orig = reinterpret_cast<ApiGetPlayerFlag2Fn>(g_origApiGetPlayerFlag30F4.load(std::memory_order_acquire));
    return orig ? orig(idx, arg) : 0;
}

uint8_t __cdecl HookApiGetFlag2EB4(int32_t idx) {
    if (FindBotBySessionIdx(idx, g_lastRealSessionCount.load(std::memory_order_acquire)) >= 0) {
        return 0;
    }
    auto orig = reinterpret_cast<ApiGetPlayerFlag1Fn>(g_origApiGetPlayerFlag2EB4.load(std::memory_order_acquire));
    return orig ? orig(idx) : 0;
}

uint32_t __cdecl HookApiGetLocalPlayerCount() {
    auto orig = reinterpret_cast<ApiGetLocalPlayerCountFn>(g_origApiGetLocalPlayerCount.load(std::memory_order_acquire));
    uintptr_t modeObj = 0;
    uint8_t hostPeer = 0;
    uint32_t sessCnt = 0;
    if (IsHostedOnlineSessionActive(modeObj, hostPeer, sessCnt)) {
        uint32_t humanCount = 0u;
        for (uint32_t i = 0u; i < sessCnt; ++i) {
            const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                       static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
            uint8_t peerId = 0, subIdx = 0;
            if (Core::SafeRead(slotAddr + Game::SessionSlotOff::kPeerId, peerId) &&
                Core::SafeRead(slotAddr + Game::SessionSlotOff::kLocalSubIdx, subIdx) &&
                peerId == hostPeer && subIdx == 0u) {
                ++humanCount;
            }
        }
        return humanCount;
    }
    return orig ? orig() : 0u;
}

uint32_t __cdecl HookApiGetSlotsByPeer(uint32_t peerId, int32_t* outSlots, uint32_t flag) {
    auto orig = reinterpret_cast<ApiGetSlotsByPeerFn>(g_origApiGetSlotsByPeer.load(std::memory_order_acquire));
    int32_t tmp[Game::OnlineLobbyOff::kMaxSessionSlots]{};
    const uint32_t count = orig ? orig(peerId, outSlots ? tmp : nullptr, flag) : 0u;
    if (!outSlots || count == 0u) {
        return count;
    }
    const uint32_t scanMax = (std::min)(count, static_cast<uint32_t>(Game::OnlineLobbyOff::kMaxSessionSlots));
    uintptr_t modeObj = 0;
    uint8_t localPeer = 0, isHost = 0;
    uint32_t sessCnt = 0;
    if (!IsOnlineSessionActive(modeObj, localPeer, isHost, sessCnt)) {
        for (uint32_t i = 0u; i < scanMax; ++i) {
            outSlots[i] = tmp[i];
        }
        return scanMax;
    }
    uint32_t filtered = 0u;
    for (uint32_t i = 0u; i < scanMax; ++i) {
        const int32_t sIdx = tmp[i];
        if (sIdx >= 0 && !IsInjectedLobbyBotSlotOnMode(modeObj, sIdx)) {
            outSlots[filtered++] = sIdx;
        }
    }
    return filtered;
}

void RemoveRosterHooks(const char* reason) {
    const uintptr_t apiTable = g_rosterApiTable.exchange(0, std::memory_order_acq_rel);
    if (g_rosterHooksActive.exchange(false, std::memory_order_acq_rel) && apiTable) {
        struct SlotRestore { uintptr_t off; std::atomic<uintptr_t>& orig; uintptr_t hook; bool clearOrig; };
        SlotRestore entries[] = {
            { Game::ApiOff::kGetSessionIdxByUid,  g_origApiGetSessionIdxByUid,  reinterpret_cast<uintptr_t>(&HookApiGetSessionIdxByUid), false },
            { Game::ApiOff::kGetSessionCount,     g_origApiGetSessionCount,     reinterpret_cast<uintptr_t>(&HookApiGetSessionCount), false },
            { Game::ApiOff::kGetUserIdByIdx,      g_origApiGetUserIdByIdx,      reinterpret_cast<uintptr_t>(&HookApiGetUserIdByIdx), false },
            { Game::ApiOff::kGetPlayerName,       g_origApiGetPlayerName,       reinterpret_cast<uintptr_t>(&HookApiGetPlayerName), false },
            { Game::ApiOff::kGetPlayerInfo3C,     g_origApiGetPlayerInfo3C,     reinterpret_cast<uintptr_t>(&HookApiGetPlayerInfo3C), false },
            { Game::ApiOff::kGetPlayerInfo2E80,   g_origApiGetPlayerInfo2E80,   reinterpret_cast<uintptr_t>(&HookApiGetPlayerInfo2E80), false },
            { Game::ApiOff::kGetPlayerFlag30C8,   g_origApiGetPlayerFlag30C8,   reinterpret_cast<uintptr_t>(&HookApiGetFlag30C8), false },
            { Game::ApiOff::kGetPlayerFlag30F4,   g_origApiGetPlayerFlag30F4,   reinterpret_cast<uintptr_t>(&HookApiGetFlag30F4), false },
            { Game::ApiOff::kGetPlayerFlag2EB4,   g_origApiGetPlayerFlag2EB4,   reinterpret_cast<uintptr_t>(&HookApiGetFlag2EB4), false },
            { Game::ApiOff::kGetLocalPlayerCount, g_origApiGetLocalPlayerCount, reinterpret_cast<uintptr_t>(&HookApiGetLocalPlayerCount), false },
            { Game::ApiOff::kGetSlotsByPeer,      g_origApiGetSlotsByPeer,      reinterpret_cast<uintptr_t>(&HookApiGetSlotsByPeer), false },
        };
        for (auto& e : entries) {
            const uintptr_t o = e.orig.load(std::memory_order_acquire);
            if (o) {
                uintptr_t cur = 0;
                if (WritePtrSlot(apiTable + e.off, e.hook, o) ||
                    (Core::SafeRead(apiTable + e.off, cur) && cur != e.hook)) {
                    e.clearOrig = true;
                }
            }
        }
        Sleep(20);
        for (auto& e : entries) {
            if (e.clearOrig) {
                e.orig.store(0, std::memory_order_release);
            }
        }
    }

    if (g_freeWStrHookActive.exchange(false, std::memory_order_acq_rel)) {
        const uintptr_t hookFree = reinterpret_cast<uintptr_t>(&HookEngineFreeWString);
        const uintptr_t slotAddr = g_freeWStrSlot.exchange(0, std::memory_order_acq_rel);
        const uintptr_t origFn = g_origFreeWStr.load(std::memory_order_acquire);
        bool clearOrig = false;
        if (slotAddr && origFn) {
            uintptr_t cur = 0;
            if (WritePtrSlot(slotAddr, hookFree, origFn) ||
                (Core::SafeRead(slotAddr, cur) && cur != hookFree)) {
                clearOrig = true;
            }
        }
        Sleep(10);
        if (clearOrig) {
            g_origFreeWStr.store(0, std::memory_order_release);
        }
    }
    Core::Logger::Log("HOOK", "Roster & FreeWString hooks removed (%s).", reason);
    Core::Logger::Flush();
}

bool EnsureRosterHooksInstalled() {
    Core::AiClassRef ai;
    if (!ai) {
        return false;
    }
    const uintptr_t aiBase = ai.Base();
    g_aiBaseCached.store(aiBase, std::memory_order_release);

    {
        uintptr_t engineApi = 0, engineVt = 0, curFree = 0;
        if (!Core::SafeRead(aiBase + Game::AiRva::kYetiEnginePtr, engineApi) || !engineApi ||
            !Core::SafeRead(engineApi, engineVt) || !engineVt ||
            !Core::SafeRead(engineVt + Game::EngineApiOff::kFreeWStringSlot, curFree) || !curFree) {
            Core::Logger::Log("HOOK", "Cannot hook EngineApi::vt[+0x54]: pointers unavailable.");
            Core::Logger::Flush();
            return false;
        }
        const uintptr_t hookFree = reinterpret_cast<uintptr_t>(&HookEngineFreeWString);
        if (curFree == hookFree) {
            if (g_origFreeWStr.load(std::memory_order_acquire) == 0u && g_isDx11 && g_exeBase != 0u) {
                g_origFreeWStr.store((g_exeBase - Game::Dx11Va::kPreferredBase) + Game::Dx11Va::kEngineFreeWString,
                                     std::memory_order_release);
            }
        } else {
            g_origFreeWStr.store(curFree, std::memory_order_release);
            if (!WritePtrSlot(engineVt + Game::EngineApiOff::kFreeWStringSlot, curFree, hookFree)) {
                g_freeWStrHookActive.store(false, std::memory_order_release);
                Core::Logger::Log("HOOK", "Failed to patch EngineApi::vt[+0x54] at 0x%08X.",
                                  static_cast<uint32_t>(engineVt + Game::EngineApiOff::kFreeWStringSlot));
                Core::Logger::Flush();
                return false;
            }
            Core::Logger::Log("HOOK", "EngineApi::vt[+0x54] FreeWString hook installed (slot=0x%08X, orig=0x%08X).",
                              static_cast<uint32_t>(engineVt + Game::EngineApiOff::kFreeWStringSlot),
                              static_cast<uint32_t>(curFree));
            Core::Logger::Flush();
        }
        g_freeWStrSlot.store(engineVt + Game::EngineApiOff::kFreeWStringSlot, std::memory_order_release);
        g_freeWStrHookActive.store(true, std::memory_order_release);
    }

    {
        uintptr_t apiTable = 0;
        if (!Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable) {
            Core::Logger::Log("HOOK", "Cannot install Roster ApiTable hooks: apiTable is null.");
            Core::Logger::Flush();
            return false;
        }
        struct SlotPatch { uintptr_t off; std::atomic<uintptr_t>& orig; uintptr_t hook; };
        SlotPatch patches[] = {
            { Game::ApiOff::kGetSessionIdxByUid,  g_origApiGetSessionIdxByUid,  reinterpret_cast<uintptr_t>(&HookApiGetSessionIdxByUid) },
            { Game::ApiOff::kGetSessionCount,     g_origApiGetSessionCount,     reinterpret_cast<uintptr_t>(&HookApiGetSessionCount) },
            { Game::ApiOff::kGetUserIdByIdx,      g_origApiGetUserIdByIdx,      reinterpret_cast<uintptr_t>(&HookApiGetUserIdByIdx) },
            { Game::ApiOff::kGetPlayerName,       g_origApiGetPlayerName,       reinterpret_cast<uintptr_t>(&HookApiGetPlayerName) },
            { Game::ApiOff::kGetPlayerInfo3C,     g_origApiGetPlayerInfo3C,     reinterpret_cast<uintptr_t>(&HookApiGetPlayerInfo3C) },
            { Game::ApiOff::kGetPlayerInfo2E80,   g_origApiGetPlayerInfo2E80,   reinterpret_cast<uintptr_t>(&HookApiGetPlayerInfo2E80) },
            { Game::ApiOff::kGetPlayerFlag30C8,   g_origApiGetPlayerFlag30C8,   reinterpret_cast<uintptr_t>(&HookApiGetFlag30C8) },
            { Game::ApiOff::kGetPlayerFlag30F4,   g_origApiGetPlayerFlag30F4,   reinterpret_cast<uintptr_t>(&HookApiGetFlag30F4) },
            { Game::ApiOff::kGetPlayerFlag2EB4,   g_origApiGetPlayerFlag2EB4,   reinterpret_cast<uintptr_t>(&HookApiGetFlag2EB4) },
            { Game::ApiOff::kGetLocalPlayerCount, g_origApiGetLocalPlayerCount, reinterpret_cast<uintptr_t>(&HookApiGetLocalPlayerCount) },
            { Game::ApiOff::kGetSlotsByPeer,      g_origApiGetSlotsByPeer,      reinterpret_cast<uintptr_t>(&HookApiGetSlotsByPeer) },
        };
        uint32_t repatchedCount = 0;
        for (auto& p : patches) {
            uintptr_t cur = 0;
            if (!Core::SafeRead(apiTable + p.off, cur) || !cur) {
                Core::Logger::Log("HOOK", "ApiTable slot +0x%04X unreadable.", static_cast<uint32_t>(p.off));
                RemoveRosterHooks("partial patch rollback");
                return false;
            }
            if (cur != p.hook) {
                p.orig.store(cur, std::memory_order_release);
                if (!WritePtrSlot(apiTable + p.off, cur, p.hook)) {
                    Core::Logger::Log("HOOK", "Failed to patch ApiTable +0x%04X.", static_cast<uint32_t>(p.off));
                    RemoveRosterHooks("partial patch rollback");
                    return false;
                }
                ++repatchedCount;
            }
        }
        g_rosterApiTable.store(apiTable, std::memory_order_release);
        g_rosterHooksActive.store(true, std::memory_order_release);
        if (repatchedCount > 0u) {
            Core::Logger::Log("HOOK", "Roster ApiTable hooks (%u/11 slots patched) installed on apiTable=0x%08X.",
                              repatchedCount, static_cast<uint32_t>(apiTable));
            Core::Logger::Flush();
        }
    }
    return true;
}

// --- Host Pre-Match Lobby & In-Match Session Roster Injection (SES_cl_Manager_LHHM) ---
void ResetLobbyBotTracking() noexcept {
    std::memset(g_lobbyBots, 0, sizeof(g_lobbyBots));
    g_lobbyActiveSubMask.store(0u, std::memory_order_release);
    g_lobbyInjectedBotCount.store(0, std::memory_order_release);
    g_lobbySessionCount.store(0, std::memory_order_release);
    g_lobbyHostPeerId.store(0xFFFFFFFFu, std::memory_order_release);
    g_lobbyOnlineHostActive.store(false, std::memory_order_release);
    g_lobbyHasRemoteHuman.store(false, std::memory_order_release);
    g_lobbyRemoteDeferLogged = false;
    g_lobbyRemoteMpLogged = false;
    g_lastPinnedOverridePeer = 0xFFu;
    g_lobbyWasInMatch = false;
    g_lobbySlot0Dumped = false;
}

void RebuildLobbyActiveSubMask() noexcept {
    uint32_t mask = 0u;
    int activeCnt = 0;
    for (uint8_t s = 1u; s <= kMaxLobbyBotSubIdx; ++s) {
        if (g_lobbyBots[s].active) {
            mask |= (1u << s);
            ++activeCnt;
        }
    }
    g_lobbyActiveSubMask.store(mask, std::memory_order_release);
    g_lobbyInjectedBotCount.store(activeCnt, std::memory_order_release);
}

int FindHostHumanSlotIdx(uintptr_t modeObj, uint8_t hostPeerId, uint32_t sessCnt) noexcept {
    for (uint32_t i = 0u; i < sessCnt; ++i) {
        const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                   static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
        uint8_t p = 0, sub = 0;
        if (Core::SafeRead(slotAddr + Game::SessionSlotOff::kPeerId, p) &&
            Core::SafeRead(slotAddr + Game::SessionSlotOff::kLocalSubIdx, sub) &&
            p == hostPeerId && sub == 0u) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int FindLobbySlotBySubIdx(uintptr_t modeObj, uint8_t hostPeerId, uint8_t subIdx, uint32_t sessCnt) noexcept {
    for (uint32_t i = 0u; i < sessCnt; ++i) {
        const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                   static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
        uint8_t p = 0, sub = 0;
        if (Core::SafeRead(slotAddr + Game::SessionSlotOff::kPeerId, p) &&
            Core::SafeRead(slotAddr + Game::SessionSlotOff::kLocalSubIdx, sub) &&
            p == hostPeerId && sub == subIdx) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

uint8_t AllocFreeLobbyBotSubIdx() noexcept {
    for (uint8_t s = 1u; s <= kMaxLobbyBotSubIdx; ++s) {
        if (!g_lobbyBots[s].active) {
            return s;
        }
    }
    return 0u;
}

bool AddLobbySessionBotSlot(uintptr_t modeObj,
                            int hostSlotIdx,
                            uint8_t hostPeerId,
                            uint8_t subIdx,
                            uint8_t team,
                            uint8_t classId,
                            bool inMatch) noexcept {
    if (!modeObj || hostSlotIdx < 0 || subIdx < 1u || subIdx > kMaxLobbyBotSubIdx) return false;
    uint32_t sessCnt = 0u, maxCap = 0u, freeSlots = 0u;
    if (!Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kMaxPlayersCap, maxCap)) {
        return false;
    }
    if (sessCnt >= Game::OnlineLobbyOff::kMaxSessionSlots || (maxCap > 0u && sessCnt >= maxCap)) {
        return false;
    }
    if (FindLobbySlotBySubIdx(modeObj, hostPeerId, subIdx, sessCnt) >= 0) {
        return false;
    }

    const uintptr_t srcSlotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                  static_cast<uintptr_t>(hostSlotIdx) * Game::OnlineLobbyOff::kSlotStride;
    const uintptr_t dstSlotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                  static_cast<uintptr_t>(sessCnt) * Game::OnlineLobbyOff::kSlotStride;

    uint8_t* srcPtr = reinterpret_cast<uint8_t*>(srcSlotAddr);
    uint8_t* dstPtr = reinterpret_cast<uint8_t*>(dstSlotAddr);
    if (!Core::IsReadableMemory(srcPtr, Game::OnlineLobbyOff::kSlotStride) ||
        !Core::IsReadableMemory(dstPtr, Game::OnlineLobbyOff::kSlotStride)) {
        return false;
    }

    std::memcpy(dstPtr, srcPtr, Game::OnlineLobbyOff::kSlotStride);
    dstPtr[Game::SessionSlotOff::kPeerId] = hostPeerId;
    dstPtr[Game::SessionSlotOff::kLocalSubIdx] = subIdx;

    const uint8_t effCls = (classId <= 2u) ? classId : 0u;
    char nameBuf[50]{};
    std::snprintf(nameBuf, sizeof(nameBuf), "Bot %u [%s]",
                  static_cast<unsigned>(subIdx), ClassTagAscii(effCls));
    const size_t nLen = std::min<size_t>(std::strlen(nameBuf), 0x31u);
    std::memset(dstPtr + Game::SessionSlotOff::kNameUtf8, 0, 50u);
    std::memcpy(dstPtr + Game::SessionSlotOff::kNameUtf8, nameBuf, nLen);
    dstPtr[Game::SessionSlotOff::kNameLen] = static_cast<uint8_t>(nLen);

    std::memset(dstPtr + Game::SessionSlotOff::kClanTagWide, 0, 8u);

    char platBuf[64]{};
    std::snprintf(platBuf, sizeof(platBuf), "GRFS_BOT_%02u", static_cast<unsigned>(subIdx));
    const size_t platLen = std::strlen(platBuf);
    std::memset(dstPtr + Game::SessionSlotOff::kPlatformIdBlob, 0, 64u);
    std::memcpy(dstPtr + Game::SessionSlotOff::kPlatformIdBlob, platBuf, platLen);
    dstPtr[Game::SessionSlotOff::kPlatformIdLen] = static_cast<uint8_t>(platLen);

    *reinterpret_cast<uint32_t*>(dstPtr + Game::SessionSlotOff::kUplayPid) = 0x71000000u + static_cast<uint32_t>(subIdx);
    dstPtr[Game::SessionSlotOff::kFlags] = static_cast<uint8_t>(dstPtr[Game::SessionSlotOff::kFlags] & ~0x02u);

    uint8_t cd1Len = dstPtr[Game::SessionSlotOff::kCustomData1Len];
    uint8_t* cd1 = dstPtr + Game::SessionSlotOff::kCustomData1;
    if (cd1Len != 0x3Cu) {
        std::memset(cd1, 0, 64u);
        cd1[0x14] = 1u;
        *reinterpret_cast<int32_t*>(cd1 + 0x38) = -1;
        dstPtr[Game::SessionSlotOff::kCustomData1Len] = 0x3Cu;
    }
    cd1[0x00] = effCls;
    cd1[0x20] = 1u; // Ready
    cd1[0x21] = 1u; // Synced

    uint8_t* cd2 = dstPtr + Game::SessionSlotOff::kCustomData2;
    std::memset(cd2, 0, 16u);
    cd2[0] = (team == 1u || team == 2u) ? team : 2u;
    cd2[1] = cd2[0];
    cd2[2] = inMatch ? 1u : 0u;
    dstPtr[Game::SessionSlotOff::kCustomData2Len] = 3u;

    dstPtr[Game::SessionSlotOff::kDirtySyncMask] = 0xFFu;

    *reinterpret_cast<uint32_t*>(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount) = sessCnt + 1u;
    if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kFreeSlotsRemaining, freeSlots) && freeSlots > 0u) {
        *reinterpret_cast<uint32_t*>(modeObj + Game::OnlineLobbyOff::kFreeSlotsRemaining) = freeSlots - 1u;
    }
    *reinterpret_cast<uint8_t*>(modeObj + Game::OnlineLobbyOff::kUiDirtyFlag) = 1u;
    *reinterpret_cast<uint8_t*>(modeObj + Game::OnlineLobbyOff::kRosterChangedFlag) = 1u;

    LobbySessionBot& rec = g_lobbyBots[subIdx];
    rec.active = true;
    rec.subIdx = subIdx;
    rec.hostPeerId = hostPeerId;
    rec.team = cd2[0];
    rec.classId = effCls;
    rec.spawnedInMatch = false;
    rec.uid = (static_cast<uint32_t>(hostPeerId) << 8) | static_cast<uint32_t>(subIdx);
    std::memcpy(rec.nameUtf8, nameBuf, sizeof(rec.nameUtf8));
    RebuildLobbyActiveSubMask();

    Core::Logger::Log("LOBBY_BOT",
                      "Injected session slot idx=%u subIdx=%u uid=0x%04X name=\"%s\" team=%u cls=%u (count=%u/%u)",
                      sessCnt, static_cast<unsigned>(subIdx), rec.uid, nameBuf,
                      static_cast<unsigned>(rec.team), static_cast<unsigned>(effCls),
                      sessCnt + 1u, maxCap);
    Core::Logger::Flush();
    return true;
}

bool RemoveLobbySessionBotSlot(uintptr_t modeObj, uint32_t slotIdx, uintptr_t relDelta) noexcept {
    if (!modeObj) return false;
    uint32_t sessCnt = 0u;
    if (!Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt) || slotIdx >= sessCnt) {
        return false;
    }
    const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                               static_cast<uintptr_t>(slotIdx) * Game::OnlineLobbyOff::kSlotStride;
    uint8_t peerId = 0u, subIdx = 0u;
    if (!Core::SafeRead(slotAddr + Game::SessionSlotOff::kPeerId, peerId) ||
        !Core::SafeRead(slotAddr + Game::SessionSlotOff::kLocalSubIdx, subIdx)) {
        return false;
    }

    const uint32_t uid = (static_cast<uint32_t>(peerId) << 8) | static_cast<uint32_t>(subIdx);
    uintptr_t rsServer = 0u;
    if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRsServerPtr, rsServer) && rsServer != 0u) {
        uint8_t inactive = 1u;
        uint32_t activeMask = 0u;
        if (Core::SafeRead(rsServer + Game::OnlineLobbyOff::kRsServerInactiveFlag, inactive) && inactive == 0u &&
            Core::SafeRead(modeObj + Game::OnlineLobbyOff::kActiveRemotePeerMask, activeMask) && activeMask != 0u) {
            const uintptr_t sendFn = relDelta + Game::Dx11Va::kRsServerSendToConn;
            for (uint32_t p = 0u; p < 32u; ++p) {
                if ((activeMask & (1u << p)) == 0u) continue;
                uint8_t connIdx = 0u;
                if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kPeerToConnIdx + p, connIdx)) {
                    uint32_t exc = 0u;
                    uintptr_t excAddr = 0u;
                    SehCallRsServerSendToConn(sendFn, reinterpret_cast<void*>(rsServer),
                                              2u, 0x2Au, &uid, 4u, static_cast<uint32_t>(connIdx),
                                              &exc, &excAddr);
                }
            }
        }
    }

    uint32_t remExc = 0u;
    uintptr_t remExcAddr = 0u;
    const bool ok = SehCallRemoveSessionSlotByIdx(relDelta + Game::Dx11Va::kSessionRemoveSlotByIdx,
                                                  reinterpret_cast<void*>(modeObj), slotIdx,
                                                  &remExc, &remExcAddr);
    if (subIdx >= 1u && subIdx <= kMaxLobbyBotSubIdx) {
        std::memset(&g_lobbyBots[subIdx], 0, sizeof(g_lobbyBots[subIdx]));
        RebuildLobbyActiveSubMask();
    }
    Core::Logger::Log("LOBBY_BOT",
                      "Removed session slot idx=%u subIdx=%u uid=0x%04X ok=%d exc=0x%08X",
                      slotIdx, static_cast<unsigned>(subIdx), uid, ok ? 1 : 0, remExc);
    Core::Logger::Flush();
    return ok;
}

void DumpHostSlot0Diagnostics(uintptr_t modeObj, int hostSlotIdx, uint8_t kind, uint8_t curMin, uint8_t curMax) noexcept {
    if (!modeObj || hostSlotIdx < 0) return;
    const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                               static_cast<uintptr_t>(hostSlotIdx) * Game::OnlineLobbyOff::kSlotStride;
    uint8_t buf[Game::OnlineLobbyOff::kSlotStride]{};
    if (!Core::SafeReadBytes(slotAddr, buf, sizeof(buf))) return;

    char cd1Hex[200]{};
    int hp = 0;
    const uint8_t cd1Len = std::min<uint8_t>(buf[Game::SessionSlotOff::kCustomData1Len], 0x3Cu);
    for (uint8_t i = 0u; i < cd1Len && hp + 4 < static_cast<int>(sizeof(cd1Hex)); ++i) {
        hp += std::snprintf(cd1Hex + hp, sizeof(cd1Hex) - hp, "%02X ", buf[Game::SessionSlotOff::kCustomData1 + i]);
    }
    char nameSafe[50]{};
    std::memcpy(nameSafe, buf + Game::SessionSlotOff::kNameUtf8, 49u);
    nameSafe[49] = '\0';
    const uint32_t pid = *reinterpret_cast<const uint32_t*>(buf + Game::SessionSlotOff::kUplayPid);
    const uint8_t cd2Len = buf[Game::SessionSlotOff::kCustomData2Len];
    const uint8_t* cd2 = buf + Game::SessionSlotOff::kCustomData2;
    Core::Logger::Log("LOBBY_BOT",
                      "Host slot[%d] peer=%u sub=%u name=\"%s\" pid=0x%08X flags=0x%02X rec=(kind=%u min=%u max=%u) cd1Len=%u cd1=[%s] cd2Len=%u cd2=[%u,%u,%u]",
                      hostSlotIdx,
                      static_cast<unsigned>(buf[Game::SessionSlotOff::kPeerId]),
                      static_cast<unsigned>(buf[Game::SessionSlotOff::kLocalSubIdx]),
                      nameSafe, pid, static_cast<unsigned>(buf[Game::SessionSlotOff::kFlags]),
                      static_cast<unsigned>(kind), static_cast<unsigned>(curMin), static_cast<unsigned>(curMax),
                      static_cast<unsigned>(cd1Len), cd1Hex,
                      static_cast<unsigned>(cd2Len),
                      static_cast<unsigned>(cd2[0]), static_cast<unsigned>(cd2[1]), static_cast<unsigned>(cd2[2]));
    Core::Logger::Flush();
}

bool HasRemoteHumanPeerInSession(uintptr_t modeObj, uint8_t hostPeerId, uint32_t sessCnt) noexcept {
    uint32_t activeMask = 0u;
    if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kActiveRemotePeerMask, activeMask)) {
        const uint32_t selfMask = (hostPeerId < 32u) ? (1u << hostPeerId) : 0u;
        if ((activeMask & ~selfMask) != 0u) {
            return true;
        }
    }
    const uint32_t clamped = std::min<uint32_t>(sessCnt, static_cast<uint32_t>(Game::OnlineLobbyOff::kMaxSessionSlots));
    for (uint32_t i = 0u; i < clamped; ++i) {
        const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                   static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
        uint8_t p = hostPeerId;
        if (Core::SafeRead(slotAddr + Game::SessionSlotOff::kPeerId, p) && p != hostPeerId) {
            return true;
        }
    }
    return false;
}

struct RankedHostEntry {
    uint8_t  peerId = 0u;
    uint8_t  pad[3]{};
    uint32_t score = 0u;
    uint32_t unreach = 0u;
};
static_assert(sizeof(RankedHostEntry) == 12);

void PrepareLobbyHostElectionBias(uintptr_t modeObj) noexcept {
    if (!g_cfg.pinMatchHostToLobbyHost || !modeObj) {
        return;
    }
    if (Core::IsReadableMemory(reinterpret_cast<const void*>(modeObj + Game::OnlineLobbyOff::kExcludeLocalHostFlag), 8u)) {
        *reinterpret_cast<uint8_t*>(modeObj + Game::OnlineLobbyOff::kExcludeLocalHostFlag) = 0u;
        *reinterpret_cast<uint8_t*>(modeObj + Game::OnlineLobbyOff::kDemoteHostOnTieFlag) = 0u;
        *reinterpret_cast<uint32_t*>(modeObj + Game::OnlineLobbyOff::kNonHostScoreBonus) = 0u;
    }
}

void EnforceLobbyHostAsMatchHost(uintptr_t modeObj, uint8_t hostPeerId, uintptr_t relDelta) noexcept {
    if (!g_cfg.pinMatchHostToLobbyHost || !modeObj) {
        return;
    }
    uint8_t elected = 0xFFu;
    uint32_t rankedCnt = 0u;
    uintptr_t rankedData = 0u;
    if (!Core::SafeRead(modeObj + Game::OnlineLobbyOff::kElectedMatchHostPeerId, elected) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRankedHostCount, rankedCnt) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRankedHostData, rankedData)) {
        return;
    }
    if (elected == 0xFFu || elected == hostPeerId) {
        return;
    }
    if (rankedData == 0u || rankedCnt == 0u || rankedCnt > 32u ||
        !Core::IsReadableMemory(reinterpret_cast<const void*>(rankedData), rankedCnt * sizeof(RankedHostEntry))) {
        return;
    }

    RankedHostEntry* entries = reinterpret_cast<RankedHostEntry*>(rankedData);
    uint32_t maxScore = entries[0].score;
    int hostIdx = -1;
    for (uint32_t i = 0u; i < rankedCnt; ++i) {
        if (entries[i].score > maxScore) {
            maxScore = entries[i].score;
        }
        if (entries[i].peerId == hostPeerId && hostIdx < 0) {
            hostIdx = static_cast<int>(i);
        }
    }
    if (hostIdx > 0) {
        const RankedHostEntry tmp = entries[0];
        entries[0] = entries[hostIdx];
        entries[hostIdx] = tmp;
    } else if (hostIdx < 0) {
        entries[0].peerId = hostPeerId;
        entries[0].pad[0] = 0u;
        entries[0].pad[1] = 0u;
        entries[0].pad[2] = 0u;
    }
    const uint32_t pinnedScore = (entries[0].score > maxScore + 100u) ? entries[0].score : (maxScore + 100u);
    entries[0].score = pinnedScore;
    entries[0].unreach = 0u;

    *reinterpret_cast<uint8_t*>(modeObj + Game::OnlineLobbyOff::kElectedMatchHostPeerId) = hostPeerId;
    *reinterpret_cast<uint32_t*>(modeObj + Game::OnlineLobbyOff::kElectedMatchHostScore) = pinnedScore;

    uint8_t pkt[1u + 32u * 5u]{};
    pkt[0] = static_cast<uint8_t>(rankedCnt);
    for (uint32_t i = 0u; i < rankedCnt; ++i) {
        const size_t off = 1u + static_cast<size_t>(i) * 5u;
        pkt[off] = entries[i].peerId;
        const uint32_t netScore = _byteswap_ulong(entries[i].score);
        std::memcpy(&pkt[off + 1u], &netScore, sizeof(uint32_t));
    }
    const uint32_t pktLen = 1u + rankedCnt * 5u;

    uint32_t broadcastCount = 0u;
    uintptr_t rsServer = 0u;
    if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRsServerPtr, rsServer) && rsServer != 0u) {
        uint8_t inactive = 1u;
        uint32_t activeMask = 0u;
        if (Core::SafeRead(rsServer + Game::OnlineLobbyOff::kRsServerInactiveFlag, inactive) && inactive == 0u &&
            Core::SafeRead(modeObj + Game::OnlineLobbyOff::kActiveRemotePeerMask, activeMask) && activeMask != 0u) {
            const uintptr_t sendFn = relDelta + Game::Dx11Va::kRsServerSendToConn;
            for (uint32_t p = 0u; p < 32u; ++p) {
                if ((activeMask & (1u << p)) == 0u || p == static_cast<uint32_t>(hostPeerId)) {
                    continue;
                }
                uint8_t connIdx = 0u;
                if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kPeerToConnIdx + p, connIdx)) {
                    uint32_t exc = 0u;
                    uintptr_t excAddr = 0u;
                    if (SehCallRsServerSendToConn(sendFn, reinterpret_cast<void*>(rsServer),
                                                  2u, 0x30u, pkt, pktLen, static_cast<uint32_t>(connIdx),
                                                  &exc, &excAddr)) {
                        ++broadcastCount;
                    }
                }
            }
        }
    }

    if (g_lastPinnedOverridePeer != elected || broadcastCount > 0u) {
        g_lastPinnedOverridePeer = elected;
        Core::Logger::Log(
            "NET_HOST",
            "Pinned Match Host to Lobby Host peer=%u (overrode peer=%u, rankedCnt=%u, score=%u; broadcast msg 0x30 to %u remote peer(s)).",
            static_cast<unsigned>(hostPeerId), static_cast<unsigned>(elected),
            rankedCnt, pinnedScore, broadcastCount);
        Core::Logger::Flush();
    }
}

void __fastcall HookOnlineModeElectHost(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<OnlineModeElectHostFn>(g_origOnlineModeElectHost.load(std::memory_order_acquire));
    const uintptr_t modeObj = reinterpret_cast<uintptr_t>(thisPtr);
    if (!g_isDx11 || g_exeBase == 0u || modeObj == 0u) {
        if (orig && thisPtr) SehCallOnlineModeElectHost(reinterpret_cast<uintptr_t>(orig), thisPtr, nullptr, nullptr);
        return;
    }

    const uintptr_t relDelta = g_exeBase - Game::Dx11Va::kPreferredBase;
    uintptr_t vt = 0u;
    uint8_t isHost = 0u, inMatch = 0u, hostPeerId = 0u;
    const bool validHost =
        Core::SafeRead(modeObj, vt) && vt == (relDelta + Game::Dx11Va::kOnlineModeVtable) &&
        Core::SafeRead(modeObj + Game::OnlineLobbyOff::kIsHost, isHost) && isHost != 0u &&
        Core::SafeRead(modeObj + Game::OnlineLobbyOff::kInMatch, inMatch) &&
        Core::SafeRead(modeObj + Game::OnlineLobbyOff::kLocalPeerId, hostPeerId);

    if (validHost) {
        PrepareLobbyHostElectionBias(modeObj);
    }
    if (orig) {
        SehCallOnlineModeElectHost(reinterpret_cast<uintptr_t>(orig), thisPtr, nullptr, nullptr);
    }
    if (validHost && inMatch == 0u) {
        EnforceLobbyHostAsMatchHost(modeObj, hostPeerId, relDelta);
    }
}

void __fastcall HookOnlineModeUpdate(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<OnlineModeUpdateFn>(g_origOnlineModeUpdate.load(std::memory_order_acquire));
    const uintptr_t modeObj = reinterpret_cast<uintptr_t>(thisPtr);
    if (!g_isDx11 || g_exeBase == 0u || modeObj == 0u) {
        if (orig && thisPtr) SehCallOnlineModeUpdate(reinterpret_cast<uintptr_t>(orig), thisPtr, nullptr, nullptr);
        return;
    }

    const uintptr_t relDelta = g_exeBase - Game::Dx11Va::kPreferredBase;
    uintptr_t vt = 0u;
    uint8_t inMatch = 0u, isHost = 0u, hostPeerId = 0u, recSize = 0u, started = 0u, kind = 0u, recMin = 0u, recMax = 0u;
    uint32_t sessCnt = 0u, maxCap = 0u;
    if (!Core::SafeRead(modeObj, vt) || vt != (relDelta + Game::Dx11Va::kOnlineModeVtable) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kIsHost, isHost) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kInMatch, inMatch) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kLocalPeerId, hostPeerId) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kMaxPlayersCap, maxCap) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRecordSize, recSize) ||
        isHost == 0u) {
        const bool isClientSession =
            (vt == (relDelta + Game::Dx11Va::kOnlineModeVtable)) &&
            (recSize == Game::OnlineLobbyOff::kRecordExpectedSize) &&
            (isHost == 0u);
        g_onlineSessionClientSide.store(isClientSession, std::memory_order_release);
        if (g_lobbyTrackedModeObj.load(std::memory_order_acquire) != 0u ||
            g_lobbyOnlineHostActive.load(std::memory_order_acquire)) {
            g_lobbyTrackedModeObj.store(0u, std::memory_order_release);
            ResetLobbyBotTracking();
        }
        if (orig) SehCallOnlineModeUpdate(reinterpret_cast<uintptr_t>(orig), thisPtr, nullptr, nullptr);
        return;
    }
    g_onlineSessionClientSide.store(false, std::memory_order_release);

    if (sessCnt > Game::OnlineLobbyOff::kMaxSessionSlots) {
        sessCnt = static_cast<uint32_t>(Game::OnlineLobbyOff::kMaxSessionSlots);
    }

    const uintptr_t recBase = modeObj + Game::OnlineLobbyOff::kRecord;
    if (recSize == Game::OnlineLobbyOff::kRecordExpectedSize) {
        Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecStarted, started);
        Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecKind, kind);
        Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecMinPlayers, recMin);
        Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecMaxPlayers, recMax);
    }

    if (g_lobbyTrackedModeObj.load(std::memory_order_acquire) != modeObj) {
        g_lobbyTrackedModeObj.store(modeObj, std::memory_order_release);
        ResetLobbyBotTracking();
    }

    g_lobbyOnlineHostActive.store(true, std::memory_order_release);
    g_lobbyHostPeerId.store(static_cast<uint32_t>(hostPeerId), std::memory_order_release);

    // Match -> Lobby transition (24/7 loop reset)
    if (g_lobbyWasInMatch && inMatch == 0u) {
        for (uint8_t s = 1u; s <= kMaxLobbyBotSubIdx; ++s) {
            g_lobbyBots[s].spawnedInMatch = false;
        }
        for (uint32_t i = 0u; i < sessCnt; ++i) {
            const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                       static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
            uint8_t* slotPtr = reinterpret_cast<uint8_t*>(slotAddr);
            if (slotPtr[Game::SessionSlotOff::kPeerId] == hostPeerId &&
                slotPtr[Game::SessionSlotOff::kLocalSubIdx] >= 1u &&
                slotPtr[Game::SessionSlotOff::kLocalSubIdx] <= kMaxLobbyBotSubIdx) {
                slotPtr[Game::SessionSlotOff::kCustomData1 + 0x20] = 1u;
                slotPtr[Game::SessionSlotOff::kCustomData1 + 0x21] = 1u;
                slotPtr[Game::SessionSlotOff::kCustomData2 + 2] = 0u;
                slotPtr[Game::SessionSlotOff::kDirtySyncMask] = 0xFFu;
            }
        }
        *reinterpret_cast<uint8_t*>(modeObj + Game::OnlineLobbyOff::kUiDirtyFlag) = 1u;
        Core::Logger::Log("LOBBY_BOT", "Returned to lobby (inMatch 1->0); reset bot slots ready for next match.");
        Core::Logger::Flush();
    }
    g_lobbyWasInMatch = (inMatch != 0u);

    const int hostSlotIdx = FindHostHumanSlotIdx(modeObj, hostPeerId, sessCnt);
    if (hostSlotIdx >= 0 && inMatch == 0u && !g_lobbySlot0Dumped) {
        g_lobbySlot0Dumped = true;
        DumpHostSlot0Diagnostics(modeObj, hostSlotIdx, kind, recMin, recMax);
    }

    if (hostSlotIdx >= 0) {
        uint8_t hostTeam = 1u;
        {
            const uintptr_t hAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                    static_cast<uintptr_t>(hostSlotIdx) * Game::OnlineLobbyOff::kSlotStride;
            uint8_t t0 = 0u, t1 = 0u;
            Core::SafeRead(hAddr + Game::SessionSlotOff::kCustomData2 + 0u, t0);
            Core::SafeRead(hAddr + Game::SessionSlotOff::kCustomData2 + 1u, t1);
            if (t0 == 1u || t0 == 2u) hostTeam = t0;
            else if (t1 == 1u || t1 == 2u) hostTeam = t1;
        }
        const uint8_t enemyTeam = (hostTeam == 1u) ? 2u : 1u;

        // Reconcile g_lobbyBots[] with live slots
        bool seenSub[kMaxLobbyBotSubIdx + 1]{};
        int curLobbyE = 0, curLobbyA = 0;
        for (uint32_t i = 0u; i < sessCnt; ++i) {
            const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                       static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
            uint8_t* slotPtr = reinterpret_cast<uint8_t*>(slotAddr);
            if (slotPtr[Game::SessionSlotOff::kPeerId] != hostPeerId) continue;
            const uint8_t s = slotPtr[Game::SessionSlotOff::kLocalSubIdx];
            if (s < 1u || s > kMaxLobbyBotSubIdx) continue;
            seenSub[s] = true;
            const uint8_t slotTeam = slotPtr[Game::SessionSlotOff::kCustomData2 + 0u];
            if (!g_lobbyBots[s].active) {
                g_lobbyBots[s].active = true;
                g_lobbyBots[s].subIdx = s;
                g_lobbyBots[s].hostPeerId = hostPeerId;
                g_lobbyBots[s].uid = (static_cast<uint32_t>(hostPeerId) << 8) | static_cast<uint32_t>(s);
                g_lobbyBots[s].classId = slotPtr[Game::SessionSlotOff::kCustomData1 + 0x00];
                std::memcpy(g_lobbyBots[s].nameUtf8, slotPtr + Game::SessionSlotOff::kNameUtf8, 50u);
            }
            if (slotTeam == 1u || slotTeam == 2u) {
                g_lobbyBots[s].team = slotTeam;
            }
            if (g_lobbyBots[s].team == hostTeam) ++curLobbyA;
            else ++curLobbyE;
        }
        for (uint8_t s = 1u; s <= kMaxLobbyBotSubIdx; ++s) {
            if (g_lobbyBots[s].active && !seenSub[s]) {
                std::memset(&g_lobbyBots[s], 0, sizeof(g_lobbyBots[s]));
            }
        }
        RebuildLobbyActiveSubMask();

        if (inMatch == 0u && started == 0u) {
            const int wantE = (std::max)(0, g_plannedEnemyBots.load(std::memory_order_acquire));
            const int wantA = (std::max)(0, g_plannedAllyBots.load(std::memory_order_acquire));
            const uint32_t rawCap = (maxCap > 0u) ? maxCap : 12u;
            const uint32_t recCap = (recMax >= 2u && recMax <= 16u) ? static_cast<uint32_t>(recMax) : 12u;
            const uint32_t effectiveMax = (std::max)(2u, (std::min)(12u, (std::min)(rawCap, recCap)));
            const bool hasRemoteHuman = HasRemoteHumanPeerInSession(modeObj, hostPeerId, sessCnt);
            g_lobbyHasRemoteHuman.store(hasRemoteHuman, std::memory_order_release);

            if (hasRemoteHuman && !g_cfg.allowLobbyBotsInMultiplayer) {
                uint32_t purged = 0u;
                for (int32_t idx = static_cast<int32_t>(sessCnt) - 1; idx >= 0; --idx) {
                    const uintptr_t sAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                            static_cast<uintptr_t>(idx) * Game::OnlineLobbyOff::kSlotStride;
                    uint8_t p = 0u, s = 0u;
                    if (Core::SafeRead(sAddr + Game::SessionSlotOff::kPeerId, p) &&
                        Core::SafeRead(sAddr + Game::SessionSlotOff::kLocalSubIdx, s) &&
                        p == hostPeerId && s >= 1u && s <= kMaxLobbyBotSubIdx) {
                        if (RemoveLobbySessionBotSlot(modeObj, static_cast<uint32_t>(idx), relDelta)) {
                            ++purged;
                            Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt);
                        }
                    }
                }
                if (!g_lobbyRemoteDeferLogged && (purged > 0u || wantE > 0 || wantA > 0)) {
                    g_lobbyRemoteDeferLogged = true;
                    Core::Logger::Log(
                        "LOBBY_BOT",
                        "Remote human peer detected; deferred planned bots (E=%d, A=%d, purgedSlots=%u) to in-match spawn for vanilla client compatibility.",
                        wantE, wantA, purged);
                    Core::Logger::Flush();
                    const bool zh = IsUiZh();
                    wchar_t msg[128]{};
                    std::swprintf(msg, 128,
                                  zh ? L"检测到联机客机: Bot 将在进入对局后自动生成 (E:%d / A:%d)"
                                     : L"Remote client detected: Bots deferred to match start (E:%d / A:%d)",
                                  wantE, wantA);
                    BotOverlay::ShowToast(msg, 3500u);
                }
            } else {
                if (!hasRemoteHuman) {
                    g_lobbyRemoteDeferLogged = false;
                    g_lobbyRemoteMpLogged = false;
                } else if (!g_lobbyRemoteMpLogged && (wantE > 0 || wantA > 0)) {
                    g_lobbyRemoteMpLogged = true;
                    Core::Logger::Log(
                        "LOBBY_BOT",
                        "Remote human peer detected; keeping Lobby Bot slots enabled (E=%d, A=%d; requires GRFS_PvpBots.asi on client).",
                        wantE, wantA);
                    Core::Logger::Flush();
                }
                if (wantE == 0 && wantA == 0) {
                    for (int32_t idx = static_cast<int32_t>(sessCnt) - 1; idx >= 0; --idx) {
                        const uintptr_t sAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                                static_cast<uintptr_t>(idx) * Game::OnlineLobbyOff::kSlotStride;
                        uint8_t p = 0u, s = 0u;
                        if (Core::SafeRead(sAddr + Game::SessionSlotOff::kPeerId, p) &&
                            Core::SafeRead(sAddr + Game::SessionSlotOff::kLocalSubIdx, s) &&
                            p == hostPeerId && s >= 1u && s <= kMaxLobbyBotSubIdx) {
                            RemoveLobbySessionBotSlot(modeObj, static_cast<uint32_t>(idx), relDelta);
                            Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt);
                        }
                    }
                } else {
                    const bool hooksReady = (g_rosterHooksActive.load(std::memory_order_acquire) || EnsureRosterHooksInstalled()) &&
                                            g_onlineModeGetSlotsHookActive.load(std::memory_order_acquire) &&
                                            g_onlineModeIsLocalHookActive.load(std::memory_order_acquire);
                    // Remove excess enemies (back-to-front)
                    for (int32_t idx = static_cast<int32_t>(sessCnt) - 1; idx >= 0 && curLobbyE > wantE; --idx) {
                        const uintptr_t sAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                                static_cast<uintptr_t>(idx) * Game::OnlineLobbyOff::kSlotStride;
                        uint8_t p = 0u, s = 0u, tm = 0u;
                        if (Core::SafeRead(sAddr + Game::SessionSlotOff::kPeerId, p) &&
                            Core::SafeRead(sAddr + Game::SessionSlotOff::kLocalSubIdx, s) &&
                            Core::SafeRead(sAddr + Game::SessionSlotOff::kCustomData2, tm) &&
                            p == hostPeerId && s >= 1u && s <= kMaxLobbyBotSubIdx && tm != hostTeam) {
                            if (RemoveLobbySessionBotSlot(modeObj, static_cast<uint32_t>(idx), relDelta)) {
                                --curLobbyE;
                                Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt);
                            }
                        }
                    }
                    // Remove excess allies (back-to-front)
                    for (int32_t idx = static_cast<int32_t>(sessCnt) - 1; idx >= 0 && curLobbyA > wantA; --idx) {
                        const uintptr_t sAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                                static_cast<uintptr_t>(idx) * Game::OnlineLobbyOff::kSlotStride;
                        uint8_t p = 0u, s = 0u, tm = 0u;
                        if (Core::SafeRead(sAddr + Game::SessionSlotOff::kPeerId, p) &&
                            Core::SafeRead(sAddr + Game::SessionSlotOff::kLocalSubIdx, s) &&
                            Core::SafeRead(sAddr + Game::SessionSlotOff::kCustomData2, tm) &&
                            p == hostPeerId && s >= 1u && s <= kMaxLobbyBotSubIdx && tm == hostTeam) {
                            if (RemoveLobbySessionBotSlot(modeObj, static_cast<uint32_t>(idx), relDelta)) {
                                --curLobbyA;
                                Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt);
                            }
                        }
                    }
                    // Yield slots if real humans pushed session count above effectiveMax
                    for (int32_t idx = static_cast<int32_t>(sessCnt) - 1; idx >= 0 && sessCnt > effectiveMax; --idx) {
                        const uintptr_t sAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                                static_cast<uintptr_t>(idx) * Game::OnlineLobbyOff::kSlotStride;
                        uint8_t p = 0u, s = 0u;
                        if (Core::SafeRead(sAddr + Game::SessionSlotOff::kPeerId, p) &&
                            Core::SafeRead(sAddr + Game::SessionSlotOff::kLocalSubIdx, s) &&
                            p == hostPeerId && s >= 1u && s <= kMaxLobbyBotSubIdx) {
                            if (RemoveLobbySessionBotSlot(modeObj, static_cast<uint32_t>(idx), relDelta)) {
                                Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt);
                            }
                        }
                    }
                    // Inject needed Bots (requires ApiTable hooks installed so host doesn't treat them as local pads)
                    if (hooksReady) {
                        while (curLobbyE < wantE && sessCnt < effectiveMax) {
                            const uint8_t sub = AllocFreeLobbyBotSubIdx();
                            if (sub == 0u) break;
                            const uint8_t cls = static_cast<uint8_t>(g_lobbyClassCycle.fetch_add(1u, std::memory_order_acq_rel) % 3u);
                            if (!AddLobbySessionBotSlot(modeObj, hostSlotIdx, hostPeerId, sub, enemyTeam, cls, false)) break;
                            ++curLobbyE;
                            ++sessCnt;
                        }
                        while (curLobbyA < wantA && sessCnt < effectiveMax) {
                            const uint8_t sub = AllocFreeLobbyBotSubIdx();
                            if (sub == 0u) break;
                            const uint8_t cls = static_cast<uint8_t>(g_lobbyClassCycle.fetch_add(1u, std::memory_order_acq_rel) % 3u);
                            if (!AddLobbySessionBotSlot(modeObj, hostSlotIdx, hostPeerId, sub, hostTeam, cls, false)) break;
                            ++curLobbyA;
                            ++sessCnt;
                        }
                    }
                }

                // Keep all live lobby bots marked Ready & Synced
                for (uint32_t i = 0u; i < sessCnt; ++i) {
                    const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                               static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
                    uint8_t* slotPtr = reinterpret_cast<uint8_t*>(slotAddr);
                    if (slotPtr[Game::SessionSlotOff::kPeerId] != hostPeerId) continue;
                    const uint8_t s = slotPtr[Game::SessionSlotOff::kLocalSubIdx];
                    if (s < 1u || s > kMaxLobbyBotSubIdx) continue;
                    if (slotPtr[Game::SessionSlotOff::kCustomData1 + 0x20] != 1u ||
                        slotPtr[Game::SessionSlotOff::kCustomData1 + 0x21] != 1u) {
                        slotPtr[Game::SessionSlotOff::kCustomData1 + 0x20] = 1u;
                        slotPtr[Game::SessionSlotOff::kCustomData1 + 0x21] = 1u;
                        slotPtr[Game::SessionSlotOff::kDirtySyncMask] |= 0x02u;
                    }
                    if (slotPtr[Game::SessionSlotOff::kCustomData2 + 2] != 0u) {
                        slotPtr[Game::SessionSlotOff::kCustomData2 + 2] = 0u;
                        slotPtr[Game::SessionSlotOff::kDirtySyncMask] |= 0x04u;
                    }
                }
            }
        } else if (inMatch != 0u) {
            // Match loading/live barrier guard: pending=1 until cNetPlayer spawned, then pending=0
            for (uint32_t i = 0u; i < sessCnt; ++i) {
                const uintptr_t slotAddr = modeObj + Game::OnlineLobbyOff::kSlotsBase +
                                           static_cast<uintptr_t>(i) * Game::OnlineLobbyOff::kSlotStride;
                uint8_t* slotPtr = reinterpret_cast<uint8_t*>(slotAddr);
                if (slotPtr[Game::SessionSlotOff::kPeerId] != hostPeerId) continue;
                const uint8_t s = slotPtr[Game::SessionSlotOff::kLocalSubIdx];
                if (s < 1u || s > kMaxLobbyBotSubIdx) continue;
                if (slotPtr[Game::SessionSlotOff::kCustomData1 + 0x20] != 1u ||
                    slotPtr[Game::SessionSlotOff::kCustomData1 + 0x21] != 1u) {
                    slotPtr[Game::SessionSlotOff::kCustomData1 + 0x20] = 1u;
                    slotPtr[Game::SessionSlotOff::kCustomData1 + 0x21] = 1u;
                    slotPtr[Game::SessionSlotOff::kDirtySyncMask] |= 0x02u;
                }
                const uint8_t desiredPending = g_lobbyBots[s].spawnedInMatch ? 0u : 1u;
                if (slotPtr[Game::SessionSlotOff::kCustomData2 + 2] != desiredPending) {
                    slotPtr[Game::SessionSlotOff::kCustomData2 + 2] = desiredPending;
                    slotPtr[Game::SessionSlotOff::kDirtySyncMask] |= 0x04u;
                }
            }
        }
    }

    Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt);
    g_lobbySessionCount.store(static_cast<int>(sessCnt), std::memory_order_release);

    PrepareLobbyHostElectionBias(modeObj);
    if (orig) {
        uint32_t exc = 0u;
        uintptr_t excAddr = 0u;
        SehCallOnlineModeUpdate(reinterpret_cast<uintptr_t>(orig), thisPtr, &exc, &excAddr);
    }
    if (inMatch == 0u) {
        EnforceLobbyHostAsMatchHost(modeObj, hostPeerId, relDelta);
    }
}

uint32_t __fastcall HookOnlineModeIsLocalSlot(void* thisPtr, void* /*edx*/, uint32_t slotIdx) {
    const uintptr_t orig = g_origOnlineModeIsLocal.load(std::memory_order_acquire);
    uint32_t res = 0u;
    if (orig && thisPtr) {
        SehCallOnlineModeIsLocal(orig, thisPtr, slotIdx, &res);
    }
    if (res != 0u && IsInjectedLobbyBotSlotOnMode(reinterpret_cast<uintptr_t>(thisPtr), static_cast<int32_t>(slotIdx))) {
        return 0u;
    }
    return res;
}

uint32_t __fastcall HookOnlineModeGetSlotsByPeer(void* thisPtr, void* /*edx*/, uint32_t peerId,
                                                 int32_t* outSlots, uint32_t isSessionPeerId) {
    const uintptr_t orig = g_origOnlineModeGetSlots.load(std::memory_order_acquire);
    if (!orig || !thisPtr) {
        return 0u;
    }
    int32_t tmp[Game::OnlineLobbyOff::kMaxSessionSlots]{};
    uint32_t rawCount = 0u;
    if (!SehCallOnlineModeGetSlotsByPeer(orig, thisPtr, peerId, tmp, isSessionPeerId, &rawCount)) {
        return 0u;
    }
    const uintptr_t modeObj = reinterpret_cast<uintptr_t>(thisPtr);
    const uint32_t scanMax = (std::min)(rawCount, static_cast<uint32_t>(Game::OnlineLobbyOff::kMaxSessionSlots));
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < scanMax; ++i) {
        const int32_t sIdx = tmp[i];
        if (!IsInjectedLobbyBotSlotOnMode(modeObj, sIdx)) {
            if (outSlots) {
                outSlots[kept] = sIdx;
            }
            ++kept;
        }
    }
    return kept;
}

bool InstallSingleOnlineModeSlotHook(const char* label,
                                     uintptr_t slotOff,
                                     uintptr_t expectedOrigVa,
                                     uintptr_t hookAddr,
                                     std::atomic<bool>& activeFlag,
                                     std::atomic<uintptr_t>& slotAddrStore,
                                     std::atomic<uintptr_t>& origFnStore) noexcept {
    const uintptr_t relDelta = g_exeBase - Game::Dx11Va::kPreferredBase;
    const uintptr_t slotAddr = relDelta + Game::Dx11Va::kOnlineModeVtable + slotOff;
    const uintptr_t expectedOrig = relDelta + expectedOrigVa;

    uintptr_t curSlot = 0u;
    if (!Core::SafeRead(slotAddr, curSlot)) return false;
    if (activeFlag.load(std::memory_order_acquire) && curSlot == hookAddr) {
        return true;
    }
    if (curSlot == hookAddr && origFnStore.load(std::memory_order_acquire) != 0u) {
        slotAddrStore.store(slotAddr, std::memory_order_release);
        activeFlag.store(true, std::memory_order_release);
        return true;
    }
    if (curSlot != expectedOrig) {
        Core::Logger::Log("LOBBY_BOT", "Unexpected %s=0x%08X (expected 0x%08X); aborting hook.",
                          label, static_cast<uint32_t>(curSlot), static_cast<uint32_t>(expectedOrig));
        Core::Logger::Flush();
        return false;
    }
    origFnStore.store(curSlot, std::memory_order_release);
    if (!WritePtrSlot(slotAddr, curSlot, hookAddr)) {
        return false;
    }
    slotAddrStore.store(slotAddr, std::memory_order_release);
    activeFlag.store(true, std::memory_order_release);
    Core::Logger::Log("LOBBY_BOT", "%s hook installed (slot=0x%08X, orig=0x%08X).",
                      label, static_cast<uint32_t>(slotAddr), static_cast<uint32_t>(curSlot));
    Core::Logger::Flush();
    return true;
}

bool EnsureOnlineModeUpdateHookInstalled() noexcept {
    if (!g_isDx11 || g_exeBase == 0u) return false;
    const bool okUpd = InstallSingleOnlineModeSlotHook(
        "SES_cl_Manager_LHHM::vt[+0x10] Update",
        Game::Dx11Va::kOnlineModeUpdateSlotOff,
        Game::Dx11Va::kOnlineModeUpdate,
        reinterpret_cast<uintptr_t>(&HookOnlineModeUpdate),
        g_onlineModeUpdateHookActive,
        g_onlineModeUpdateSlot,
        g_origOnlineModeUpdate);
    const bool okIsLocal = InstallSingleOnlineModeSlotHook(
        "SES_cl_Manager_LHHM::vt[+0x5C] IsLocalSlot",
        Game::Dx11Va::kOnlineModeIsLocalSlotOff,
        Game::Dx11Va::kOnlineModeIsLocalSlot,
        reinterpret_cast<uintptr_t>(&HookOnlineModeIsLocalSlot),
        g_onlineModeIsLocalHookActive,
        g_onlineModeIsLocalSlot,
        g_origOnlineModeIsLocal);
    const bool okGetSlots = InstallSingleOnlineModeSlotHook(
        "SES_cl_Manager_LHHM::vt[+0x64] GetSlotsByPeer",
        Game::Dx11Va::kOnlineModeGetSlotsByPeerOff,
        Game::Dx11Va::kOnlineModeGetSlotsByPeer,
        reinterpret_cast<uintptr_t>(&HookOnlineModeGetSlotsByPeer),
        g_onlineModeGetSlotsHookActive,
        g_onlineModeGetSlotsSlot,
        g_origOnlineModeGetSlots);
    const bool okElectHost = InstallSingleOnlineModeSlotHook(
        "SES_cl_Manager_LHHM::vt[+0x10C] ElectHost",
        Game::Dx11Va::kOnlineModeElectHostSlotOff,
        Game::Dx11Va::kOnlineModeElectHost,
        reinterpret_cast<uintptr_t>(&HookOnlineModeElectHost),
        g_onlineModeElectHostHookActive,
        g_onlineModeElectHostSlot,
        g_origOnlineModeElectHost);
    return okUpd && okIsLocal && okGetSlots && okElectHost;
}

void RemoveOnlineModeUpdateHook(const char* reason) noexcept {
    auto restoreSlot = [](std::atomic<bool>& activeFlag,
                          std::atomic<uintptr_t>& slotAddrStore,
                          std::atomic<uintptr_t>& origFnStore,
                          uintptr_t hookAddr) -> bool {
        if (!activeFlag.exchange(false, std::memory_order_acq_rel)) return false;
        const uintptr_t slotAddr = slotAddrStore.exchange(0u, std::memory_order_acq_rel);
        const uintptr_t origFn = origFnStore.exchange(0u, std::memory_order_acq_rel);
        return (slotAddr && origFn) ? WritePtrSlot(slotAddr, hookAddr, origFn) : false;
    };
    const bool rUpd = restoreSlot(g_onlineModeUpdateHookActive, g_onlineModeUpdateSlot,
                                  g_origOnlineModeUpdate, reinterpret_cast<uintptr_t>(&HookOnlineModeUpdate));
    const bool rLoc = restoreSlot(g_onlineModeIsLocalHookActive, g_onlineModeIsLocalSlot,
                                  g_origOnlineModeIsLocal, reinterpret_cast<uintptr_t>(&HookOnlineModeIsLocalSlot));
    const bool rGet = restoreSlot(g_onlineModeGetSlotsHookActive, g_onlineModeGetSlotsSlot,
                                  g_origOnlineModeGetSlots, reinterpret_cast<uintptr_t>(&HookOnlineModeGetSlotsByPeer));
    const bool rElect = restoreSlot(g_onlineModeElectHostHookActive, g_onlineModeElectHostSlot,
                                    g_origOnlineModeElectHost, reinterpret_cast<uintptr_t>(&HookOnlineModeElectHost));
    if (rUpd || rLoc || rGet || rElect) {
        ResetLobbyBotTracking();
        g_onlineSessionClientSide.store(false, std::memory_order_release);
        g_lobbyTrackedModeObj.store(0u, std::memory_order_release);
        Core::Logger::Log("LOBBY_BOT", "SES_cl_Manager_LHHM hooks removed (%s): upd=%d isLocal=%d getSlots=%d elect=%d",
                          reason, rUpd ? 1 : 0, rLoc ? 1 : 0, rGet ? 1 : 0, rElect ? 1 : 0);
        Core::Logger::Flush();
    }
}

// --- Main-thread Map Spawn Point Picker (AI_SpawningPosManager [AICLASS+0x771014]) ---
bool TryReadGaoPos(uint32_t pGao, float outPos[3]) noexcept {
    if (!pGao) return false;
    uint32_t aabbPtr = 0;
    if (!Core::SafeRead(pGao + 0x2C, aabbPtr) || !aabbPtr) return false;
    float aabb[6]{};
    if (!Core::SafeReadBytes(aabbPtr, aabb, sizeof(aabb))) return false;
    const float x = 0.5f * (aabb[0] + aabb[3]);
    const float y = 0.5f * (aabb[1] + aabb[4]);
    const float z = aabb[2];
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    outPos[0] = x;
    outPos[1] = y;
    outPos[2] = z;
    return true;
}

bool SehCallNativePickPvpSpawnPos(uintptr_t aiBase,
                                  void* spawnGroup,
                                  uint32_t targetTeam,
                                  uintptr_t* outSp,
                                  uint32_t* outExc) noexcept {
    if (outSp) *outSp = 0;
    if (outExc) *outExc = 0;
    if (!aiBase) return false;
    using NativePickSpawnFn = void* (__cdecl*)(void*, uint32_t);
    auto fn = reinterpret_cast<NativePickSpawnFn>(aiBase + Game::AiRva::kNativePickPvpSpawnPos);
    __try {
        void* sp = fn(spawnGroup, targetTeam);
        if (outSp) *outSp = reinterpret_cast<uintptr_t>(sp);
        return (sp != nullptr);
    } __except (SehCaptureFilter(GetExceptionInformation(), outExc, nullptr)) {
        return false;
    }
}

bool SehCallSpawnGroupSetActive(uintptr_t aiBase,
                                uintptr_t grp,
                                uint32_t bActive,
                                uint32_t* outExc) noexcept {
    if (outExc) *outExc = 0;
    if (!aiBase || !grp) return false;
    using SetActiveFn = void (__thiscall*)(void*, uint32_t);
    auto fn = reinterpret_cast<SetActiveFn>(aiBase + Game::AiRva::kSpawnGroupSetActive);
    __try {
        fn(reinterpret_cast<void*>(grp), bActive);
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExc, nullptr)) {
        return false;
    }
}

bool TryResolveGroupSampleSpawnPos(uintptr_t aiBase, uintptr_t grp, float outPos[3]) noexcept {
    if (!aiBase || !grp || !outPos) return false;
    uintptr_t childGaos[20]{};
    size_t childCnt = 0u;
    for (uint32_t s = 0u; s < 20u; ++s) {
        uintptr_t cGao = 0u;
        if (Core::SafeRead(grp + Game::SpawnGroupOff::kSpawningPosList + s * 4u, cGao) && cGao != 0u) {
            childGaos[childCnt++] = cGao;
        }
    }
    if (childCnt > 0u) {
        uintptr_t mgrPtr = 0u;
        int32_t count = 0;
        uintptr_t dataPtr = 0u;
        if (Core::SafeRead(aiBase + Game::AiRva::kAiSpawningPosManagerPtr, mgrPtr) && mgrPtr != 0u &&
            Core::SafeRead(mgrPtr + Game::SpawnPosOff::kMgrCount, count) && count > 0 && count <= 256 &&
            Core::SafeRead(mgrPtr + Game::SpawnPosOff::kMgrDataPtr, dataPtr) && dataPtr != 0u) {
            for (int32_t idx = 0; idx < count; ++idx) {
                uintptr_t spPtr = 0u;
                if (!Core::SafeRead(dataPtr + static_cast<size_t>(idx) * 4u, spPtr) || !spPtr) continue;
                uintptr_t spGao = 0u;
                if (!Core::SafeRead(spPtr + Game::EntityOff::kGao, spGao) || spGao == 0u) continue;
                for (size_t c = 0u; c < childCnt; ++c) {
                    if (childGaos[c] == spGao) {
                        if (Core::SafeReadBytes(spPtr + Game::SpawnPosOff::kPos, outPos, sizeof(float) * 3u)) {
                            return true;
                        }
                    }
                }
            }
        }
    }
    return Core::SafeReadBytes(grp + Game::SpawnGroupOff::kPos, outPos, sizeof(float) * 3u);
}

struct ActiveSpawnGroupInfo {
    uintptr_t grp = 0u;
    uint32_t  grpTeam = 0u;
};

bool ValidateSpawnPos(const float pos[3],
                      const float localPos[3],
                      bool hasLocalPos,
                      bool strictZ,
                      bool isDx11,
                      uintptr_t exeBase,
                      uintptr_t aiBase = 0u,
                      uint32_t team = 0u) noexcept;

void EnforcePermanentSecondarySpawns(uintptr_t aiBase,
                                     uint32_t rulesMgr,
                                     uint32_t matchState,
                                     bool matchIsOnline,
                                     bool matchIsHostAuth,
                                     ULONGLONG nowMs) noexcept {
    static uint32_t s_lastRulesMgr = 0u;
    static ULONGLONG s_lastTickMs = 0ull;
    static bool s_loggedMapDump = false;
    static uint32_t s_activationLogsLeft = 16u;
    static std::vector<uintptr_t> s_forcedActiveGrps;
    if (rulesMgr != s_lastRulesMgr) {
        s_lastRulesMgr = rulesMgr;
        s_loggedMapDump = false;
        s_activationLogsLeft = 16u;
        s_forcedActiveGrps.clear();
    }
    if (!aiBase || !rulesMgr) return;
    if (matchIsOnline && !matchIsHostAuth) return;
    if (matchState < 4u || matchState > 7u) return;

    const bool allowActivation = g_cfg.alwaysEnableSecondarySpawns;

    if (!allowActivation) {
        if (!s_forcedActiveGrps.empty()) {
            size_t reverted = 0u;
            for (uintptr_t grp : s_forcedActiveGrps) {
                uint8_t liveAct = 0u;
                if (Core::SafeRead(grp + Game::SpawnGroupOff::kActiveNetVal, liveAct) && liveAct != 0u) {
                    uint32_t exc = 0u;
                    if (SehCallSpawnGroupSetActive(aiBase, grp, 0u, &exc) && exc == 0u) {
                        ++reverted;
                    }
                }
            }
            Core::Logger::Log("SEC_SPAWN", "Reverted %zu/%zu forced secondary spawn group(s) back to stock rules.",
                              reverted, s_forcedActiveGrps.size());
            Core::Logger::Flush();
            s_forcedActiveGrps.clear();
        }
        if (s_loggedMapDump) {
            return;
        }
    }

    if (s_lastTickMs != 0ull && (nowMs - s_lastTickMs) < 250ull) {
        return;
    }
    s_lastTickMs = nowMs;

    uintptr_t entMgr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) {
        return;
    }
    uint32_t grpCount = 0;
    uintptr_t grpDataPtr = 0;
    if (!Core::SafeRead(entMgr + Game::EntityMgrOff::kSpawnPosGroupCount, grpCount) ||
        !Core::SafeRead(entMgr + Game::EntityMgrOff::kSpawnPosGroupData, grpDataPtr) ||
        grpCount == 0u || !grpDataPtr) {
        return;
    }
    const uint32_t clampedGrps = (std::min)(grpCount, 64u);

    std::vector<uintptr_t> deployUiGaos;
    uintptr_t deployMgr = ReadAiSingleton(aiBase, Game::AiRva::kDeployLocMgrPtr);
    if (deployMgr != 0u) {
        uint32_t mCount = 0;
        uintptr_t mDataPtr = 0;
        if (Core::SafeRead(deployMgr + Game::DeployMarkerOff::kMgrCount, mCount) &&
            Core::SafeRead(deployMgr + Game::DeployMarkerOff::kMgrDataPtr, mDataPtr) &&
            mCount > 0u && mDataPtr != 0u) {
            const uint32_t clampedMarkers = (std::min)(mCount, 64u);
            for (uint32_t m = 0; m < clampedMarkers; ++m) {
                uintptr_t marker = 0;
                if (!Core::SafeRead(mDataPtr + m * 4u, marker) || !marker) continue;
                uint8_t mFlags = 0u;
                uintptr_t grpGao = 0u;
                if (Core::SafeRead(marker + Game::EntityOff::kFlags, mFlags) && (mFlags & 0x08u) != 0u &&
                    Core::SafeRead(marker + Game::DeployMarkerOff::kGroupGaoPtr, grpGao) && grpGao != 0u) {
                    deployUiGaos.push_back(grpGao);
                }
            }
        }
    }

    auto isInDeployUi = [&](uintptr_t gao) -> bool {
        if (!gao) return false;
        for (uintptr_t uiGao : deployUiGaos) {
            if (uiGao == gao) return true;
        }
        return false;
    };

    bool anyInitialized = false;
    for (uint32_t g = 0; g < clampedGrps; ++g) {
        uintptr_t grp = 0;
        if (!Core::SafeRead(grpDataPtr + g * 4u, grp) || !grp) continue;
        uint8_t init160 = 0u;
        if (Core::SafeRead(grp + Game::SpawnGroupOff::kInitialized, init160) && init160 != 0u) {
            anyInitialized = true;
            break;
        }
    }

    if (!s_loggedMapDump && matchState >= 6u && anyInitialized) {
        s_loggedMapDump = true;
        Core::Logger::Log("SEC_SPAWN", "=== SpawnGroup Map Dump (grps=%u deployMarkers=%zu state=%u) ===",
                          grpCount, deployUiGaos.size(), matchState);
        for (uint32_t g = 0; g < clampedGrps; ++g) {
            uintptr_t grp = 0;
            if (!Core::SafeRead(grpDataPtr + g * 4u, grp) || !grp) continue;
            uint8_t flags = 0u, init160 = 0u, defAct = 0u, liveAct = 0u;
            uint32_t team = 0u;
            uintptr_t gao = 0u;
            float gPos[3]{};
            Core::SafeRead(grp + Game::EntityOff::kFlags, flags);
            Core::SafeRead(grp + Game::EntityOff::kGao, gao);
            Core::SafeRead(grp + Game::SpawnGroupOff::kInitialized, init160);
            Core::SafeRead(grp + Game::SpawnGroupOff::kDefaultActive, defAct);
            Core::SafeRead(grp + Game::SpawnGroupOff::kActiveNetVal, liveAct);
            Core::SafeRead(grp + Game::SpawnGroupOff::kTeamId, team);
            Core::SafeReadBytes(grp + Game::SpawnGroupOff::kPos, gPos, sizeof(gPos));
            uint32_t childCnt = 0u;
            for (uint32_t s = 0; s < 20u; ++s) {
                uintptr_t cGao = 0;
                if (Core::SafeRead(grp + Game::SpawnGroupOff::kSpawningPosList + s * 4u, cGao) && cGao != 0u) {
                    ++childCnt;
                }
            }
            Core::Logger::Log(
                "SEC_SPAWN",
                "grp[%u]=0x%08X gao=0x%08X flags=0x%02X init=%u def=%u live=%u team=%u inUI=%u pos=(%.1f,%.1f,%.1f) children=%u",
                g, static_cast<uint32_t>(grp), static_cast<uint32_t>(gao),
                static_cast<uint32_t>(flags), static_cast<uint32_t>(init160),
                static_cast<uint32_t>(defAct), static_cast<uint32_t>(liveAct),
                team, isInDeployUi(gao) ? 1u : 0u,
                gPos[0], gPos[1], gPos[2], childCnt);
        }
        Core::Logger::Flush();
    }

    if (!allowActivation) {
        return;
    }

    for (uint32_t g = 0; g < clampedGrps; ++g) {
        uintptr_t grp = 0;
        if (!Core::SafeRead(grpDataPtr + g * 4u, grp) || !grp) continue;
        uint8_t flags = 0u, init160 = 0u, defAct = 1u, liveAct = 0u;
        uint32_t team = 0u;
        uintptr_t gao = 0u;
        if (!Core::SafeRead(grp + Game::EntityOff::kFlags, flags) ||
            !Core::SafeRead(grp + Game::EntityOff::kGao, gao) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kInitialized, init160) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kDefaultActive, defAct) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kActiveNetVal, liveAct) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kTeamId, team)) {
            continue;
        }
        if ((flags & 0x08u) == 0u || init160 == 0u || defAct != 0u) {
            continue;
        }
        const bool inUi = isInDeployUi(gao);
        const bool eligible = (inUi && (team == 0u || team == 1u || team == 2u)) ||
                              (deployUiGaos.empty() && (team == 1u || team == 2u));
        if (!eligible || liveAct != 0u) {
            continue;
        }

        // Pre-validate DLC/custom secondary group geometry before exposing it to human deploy UI or bots
        float samplePos[3]{};
        if (TryResolveGroupSampleSpawnPos(aiBase, grp, samplePos)) {
            const uint32_t checkTeam = (team == 1u || team == 2u) ? team : 1u;
            bool groupGeomOk = ValidateSpawnPos(samplePos, nullptr, false, false, g_isDx11, g_exeBase, aiBase, checkTeam);
            if (groupGeomOk && team == 0u &&
                BotController::IsPosInNonMissionKillZoneSafe(aiBase, samplePos, 1u) &&
                BotController::IsPosInNonMissionKillZoneSafe(aiBase, samplePos, 2u)) {
                groupGeomOk = false;
            }
            if (!groupGeomOk) {
                if (s_activationLogsLeft > 0u) {
                    --s_activationLogsLeft;
                    Core::Logger::Log(
                        "SEC_SPAWN",
                        "Skipped unsafe/OOB DLC secondary grp=0x%08X team=%u pos=(%.1f,%.1f,%.1f)",
                        static_cast<uint32_t>(grp), team, samplePos[0], samplePos[1], samplePos[2]);
                    Core::Logger::Flush();
                }
                continue;
            }
        }

        uint32_t exc = 0u;
        const bool okAct = SehCallSpawnGroupSetActive(aiBase, grp, 1u, &exc);
        if (okAct && exc == 0u) {
            if (std::find(s_forcedActiveGrps.begin(), s_forcedActiveGrps.end(), grp) == s_forcedActiveGrps.end()) {
                s_forcedActiveGrps.push_back(grp);
            }
        }
        if (s_activationLogsLeft > 0u) {
            --s_activationLogsLeft;
            float gPos[3]{};
            Core::SafeReadBytes(grp + Game::SpawnGroupOff::kPos, gPos, sizeof(gPos));
            Core::Logger::Log(
                "SEC_SPAWN",
                "Activated secondary deployment grp=0x%08X team=%u inUI=%u pos=(%.1f,%.1f,%.1f) exc=0x%08X",
                static_cast<uint32_t>(grp), team, inUi ? 1u : 0u, gPos[0], gPos[1], gPos[2], exc);
            Core::Logger::Flush();
        }
    }
}

void CollectActiveTeamSpawnGroups(uintptr_t aiBase,
                                  uint32_t targetTeam,
                                  std::vector<ActiveSpawnGroupInfo>& outPrimary,
                                  std::vector<ActiveSpawnGroupInfo>& outSecondary) noexcept {
    outPrimary.clear();
    outSecondary.clear();
    if (!aiBase || targetTeam == 0u) return;
    uintptr_t entMgr = 0;
    if (!Core::SafeRead(aiBase + Game::AiRva::kEntityManagerPtr, entMgr) || !entMgr) {
        return;
    }
    uint32_t grpCount = 0;
    uint32_t grpDataPtr = 0;
    if (!Core::SafeRead(entMgr + Game::EntityMgrOff::kSpawnPosGroupCount, grpCount) ||
        !Core::SafeRead(entMgr + Game::EntityMgrOff::kSpawnPosGroupData, grpDataPtr) ||
        grpCount == 0u || !grpDataPtr) {
        return;
    }
    const uint32_t clampedGrps = (std::min)(grpCount, 64u);
    for (uint32_t g = 0; g < clampedGrps; ++g) {
        uintptr_t grp = 0;
        if (!Core::SafeRead(grpDataPtr + g * 4u, grp) || !grp) continue;
        uint8_t flags = 0u;
        uint8_t liveActive = 0u;
        uint8_t defaultActive = 1u;
        uint32_t grpTeam = 0u;
        if (!Core::SafeRead(grp + Game::EntityOff::kFlags, flags) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kActiveNetVal, liveActive) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kDefaultActive, defaultActive) ||
            !Core::SafeRead(grp + Game::SpawnGroupOff::kTeamId, grpTeam)) {
            continue;
        }
        if ((flags & 0x08u) != 0u && liveActive != 0u && (grpTeam == targetTeam || grpTeam == 0u)) {
            if (defaultActive == 0u) {
                outSecondary.push_back(ActiveSpawnGroupInfo{ grp, grpTeam });
            } else {
                outPrimary.push_back(ActiveSpawnGroupInfo{ grp, grpTeam });
            }
        }
    }
}

bool ValidateSpawnPos(const float pos[3],
                      const float localPos[3],
                      bool hasLocalPos,
                      bool strictZ,
                      bool isDx11,
                      uintptr_t exeBase,
                      uintptr_t aiBase,
                      uint32_t team) noexcept {
    if (!pos) return false;
    const float x = pos[0], y = pos[1], z = pos[2];
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return false;
    }
    if (std::fabs(x) < 0.05f && std::fabs(y) < 0.05f && std::fabs(z) < 0.05f) {
        return false;
    }
    if (std::fabs(x) > 1500.0f || std::fabs(y) > 1500.0f || std::fabs(z) > 400.0f) {
        return false;
    }
    if (hasLocalPos && strictZ && std::fabs(z - localPos[2]) > 40.0f) {
        return false;
    }
    if (aiBase != 0u && (team == 1u || team == 2u) &&
        BotController::IsPosInNonMissionKillZoneSafe(aiBase, pos, team)) {
        return false;
    }
    if (BotController::IsPosOutsideMapEnvelopeSafe(pos)) {
        return false;
    }
    if (isDx11 && exeBase != 0) {
        const float flrS[3]{ x, y, z + 1.25f };
        const float flrE[3]{ x, y, z - 2.20f };
        bool floorClear = false;
        if (BotController::ProbeWorldRayClearDx11(exeBase, flrS, flrE, &floorClear) && floorClear) {
            return false; // No solid floor beneath spawn point (out-of-map void)
        }
        const float headS[3]{ x, y, z + 0.35f };
        const float headE[3]{ x, y, z + 1.65f };
        bool headClear = true;
        if (BotController::ProbeWorldRayClearDx11(exeBase, headS, headE, &headClear) && !headClear) {
            return false; // Buried beneath solid geometry / floor
        }
        // Reject points trapped inside solid props/containers/models
        static constexpr float kCardinal[4][2]{ {1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f} };
        int blockedRays = 0;
        const float midS[3]{ x, y, z + 0.95f };
        for (int r = 0; r < 4; ++r) {
            const float midE[3]{ x + kCardinal[r][0] * 0.55f, y + kCardinal[r][1] * 0.55f, z + 0.95f };
            bool rayClear = true;
            if (BotController::ProbeWorldRayClearDx11(exeBase, midS, midE, &rayClear) && !rayClear) {
                ++blockedRays;
            }
        }
        if (blockedRays >= 3) {
            return false;
        }
    }
    return true;
}

bool PickMapSpawnPoint(uintptr_t aiBase,
                       uint32_t targetTeam,
                       uint32_t localTeam,
                       uint8_t classId,
                       float localPos[3],
                       bool hasLocalPos,
                       uint32_t spawnOrdinal,
                       float outPos[3],
                       int botSlot = -1) noexcept {
    const uint32_t spawnMgr = aiBase ? ReadAiSingleton(aiBase, Game::AiRva::kAiSpawningPosManagerPtr) : 0u;
    if (!spawnMgr) return false;

    std::vector<std::array<float, 3>> occupied;
    if (hasLocalPos) {
        occupied.push_back({localPos[0], localPos[1], localPos[2]});
    }
    const uint32_t botCnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    for (uint32_t b = 0; b < botCnt; ++b) {
        if (!g_bots[b].pGao) continue;
        float bPos[3]{};
        if (TryReadGaoPos(static_cast<uint32_t>(g_bots[b].pGao), bPos)) {
            occupied.push_back({bPos[0], bPos[1], bPos[2]});
        }
    }
    for (size_t r = 0; r < kRecentSpawnSlots; ++r) {
        if (g_recentSpawns[r].valid) {
            occupied.push_back({g_recentSpawns[r].pos[0], g_recentSpawns[r].pos[1], g_recentSpawns[r].pos[2]});
        }
    }

    auto computeMinClr = [&](const float p[3]) -> float {
        float minClr = 50.0f;
        for (const auto& o : occupied) {
            const float dx = p[0] - o[0];
            const float dy = p[1] - o[1];
            const float dz = p[2] - o[2];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < minClr) minClr = d;
        }
        return minClr;
    };

    auto applySafeNudge = [&](float p[3], float minClr) {
        if (minClr < 1.8f) {
            for (uint32_t k = 0; k < 6u; ++k) {
                const float ang = static_cast<float>((spawnOrdinal + k) % 6u) * 1.0471975f;
                const float cand[3]{ p[0] + std::cos(ang) * 0.65f, p[1] + std::sin(ang) * 0.65f, p[2] };
                bool horizOk = true;
                if (g_isDx11 && g_exeBase != 0) {
                    const float hS[3]{ p[0], p[1], p[2] + 0.90f };
                    const float hE[3]{ cand[0], cand[1], cand[2] + 0.90f };
                    bool hClear = true;
                    if (BotController::ProbeWorldRayClearDx11(g_exeBase, hS, hE, &hClear) && !hClear) {
                        horizOk = false;
                    }
                }
                if (horizOk && ValidateSpawnPos(cand, localPos, hasLocalPos, false, g_isDx11, g_exeBase)) {
                    p[0] = cand[0];
                    p[1] = cand[1];
                    p[2] = cand[2];
                    break;
                }
            }
        }
        p[2] += 0.06f;
    };

    auto recordRecentSpawn = [&](const float p[3]) {
        g_recentSpawns[g_recentSpawnCursor % kRecentSpawnSlots].valid = true;
        g_recentSpawns[g_recentSpawnCursor % kRecentSpawnSlots].pos[0] = p[0];
        g_recentSpawns[g_recentSpawnCursor % kRecentSpawnSlots].pos[1] = p[1];
        g_recentSpawns[g_recentSpawnCursor % kRecentSpawnSlots].pos[2] = p[2];
        ++g_recentSpawnCursor;
    };

    // Priority 0: Native Primary & Secondary/Anti-Camp Spawn Groups
    std::vector<std::array<float, 3>> enemies;
    if (hasLocalPos && localTeam != 0u && localTeam != targetTeam) {
        enemies.push_back({localPos[0], localPos[1], localPos[2]});
    }
    for (uint32_t b = 0; b < botCnt; ++b) {
        if (!g_bots[b].pGao || !g_bots[b].entity || g_bots[b].team == 0u || g_bots[b].team == targetTeam) continue;
        float bHp2 = 0.0f;
        uint16_t bHFlags = 0u;
        if (!Core::SafeRead(g_bots[b].entity + Game::PlayerOff::kHealth2, bHp2) ||
            !Core::SafeRead(g_bots[b].entity + Game::PlayerOff::kHealthFlags, bHFlags) ||
            bHp2 <= 0.0f || (bHFlags & 0x02u) == 0u) {
            continue;
        }
        float ePos[3]{};
        if (TryReadGaoPos(static_cast<uint32_t>(g_bots[b].pGao), ePos)) {
            enemies.push_back({ePos[0], ePos[1], ePos[2]});
        }
    }
    auto computeMinEnemyDist = [&](const float p[3]) -> float {
        float minD = 999.0f;
        for (const auto& e : enemies) {
            const float dx = p[0] - e[0];
            const float dy = p[1] - e[1];
            const float dz = p[2] - e[2];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < minD) minD = d;
        }
        return minD;
    };

    const uint8_t botPolicy = AutoTest::IsEnabled()
        ? AutoTest::GetEffectiveTeamPolicy(targetTeam, static_cast<uint8_t>(g_cfg.botAiPolicy))
        : static_cast<uint8_t>(g_cfg.botAiPolicy);
    const ULONGLONG nowMs = GetTickCount64();

    std::vector<ActiveSpawnGroupInfo> primaryGroups;
    std::vector<ActiveSpawnGroupInfo> secondaryGroups;
    CollectActiveTeamSpawnGroups(aiBase, targetTeam, primaryGroups, secondaryGroups);
    struct GroupSpawnCand {
        float pos[3]{};
        uintptr_t grp = 0;
        uint32_t grpTeam = 0;
        bool isSecondary = false;
        bool isNeutralAltDeploy = false;
        float minAllyClr = 0.0f;
        float minEnemyDist = 999.0f;
        BotController::SpawnDangerEval danger{};
    };
    std::vector<GroupSpawnCand> groupCands;
    auto probeGroupList = [&](const std::vector<ActiveSpawnGroupInfo>& grps, bool isSecondary) {
        for (const auto& gi : grps) {
            uintptr_t sp = 0;
            uint32_t exc = 0;
            if (SehCallNativePickPvpSpawnPos(aiBase, reinterpret_cast<void*>(gi.grp), targetTeam, &sp, &exc) && sp != 0) {
                float p[3]{};
                if (Core::SafeReadBytes(sp + Game::SpawnPosOff::kPos, p, sizeof(p)) &&
                    ValidateSpawnPos(p, localPos, hasLocalPos, true, g_isDx11, g_exeBase, aiBase, targetTeam)) {
                    GroupSpawnCand c{};
                    c.pos[0] = p[0];
                    c.pos[1] = p[1];
                    c.pos[2] = p[2];
                    c.grp = gi.grp;
                    c.grpTeam = gi.grpTeam;
                    c.isSecondary = isSecondary;
                    c.isNeutralAltDeploy = isSecondary && (gi.grpTeam == 0u);
                    c.minAllyClr = computeMinClr(p);
                    c.minEnemyDist = computeMinEnemyDist(p);
                    c.danger = BotController::EvaluateSpawnCandidate(targetTeam, botPolicy, gi.grp, isSecondary, p, nowMs);
                    groupCands.push_back(c);
                }
            }
        }
    };
    probeGroupList(secondaryGroups, true);
    probeGroupList(primaryGroups, false);

    if (!groupCands.empty()) {
        size_t chosenIdx = 0u;
        bool antiCampRedirect = false;
        bool rallyWaveUsed = false;

        if (botPolicy < 9u) {
            std::vector<size_t> safeCands;
            for (size_t idx = 0; idx < groupCands.size(); ++idx) {
                if (groupCands[idx].minEnemyDist >= 24.0f) {
                    safeCands.push_back(idx);
                }
            }
            if (!safeCands.empty()) {
                if (!g_cfg.alwaysEnableSecondarySpawns) {
                    std::vector<size_t> safeSec;
                    for (size_t idx : safeCands) {
                        if (groupCands[idx].isSecondary) safeSec.push_back(idx);
                    }
                    const auto& poolIdx = !safeSec.empty() ? safeSec : safeCands;
                    std::vector<size_t> clearPool;
                    for (size_t idx : poolIdx) {
                        if (groupCands[idx].minAllyClr >= 2.0f) clearPool.push_back(idx);
                    }
                    const auto& finalPool = !clearPool.empty() ? clearPool : poolIdx;
                    chosenIdx = finalPool[spawnOrdinal % finalPool.size()];
                } else {
                    std::vector<size_t> clearPool;
                    for (size_t idx : safeCands) {
                        if (groupCands[idx].minAllyClr >= 2.0f) clearPool.push_back(idx);
                    }
                    const auto& finalPool = !clearPool.empty() ? clearPool : safeCands;
                    chosenIdx = finalPool[spawnOrdinal % finalPool.size()];
                }
            } else {
                float bestScore = -1e9f;
                for (size_t idx = 0; idx < groupCands.size(); ++idx) {
                    const float sc = groupCands[idx].minEnemyDist + std::min(groupCands[idx].minAllyClr, 4.0f) * 1.5f;
                    if (sc > bestScore) {
                        bestScore = sc;
                        chosenIdx = idx;
                    }
                }
            }
        } else if (botPolicy == 9u) {
            // V9: Death-location & spawn-camp aware spawn selection (preserved for V10 vs V9 A/B)
            bool anyPrimaryCamped = false;
            bool teamDisadvantaged = false;
            for (const auto& c : groupCands) {
                if (c.danger.primaryBaseCamped) anyPrimaryCamped = true;
                if (c.danger.teamDisadvantaged) teamDisadvantaged = true;
                if (!c.isSecondary && (c.minEnemyDist < 30.0f || c.danger.deathHeat >= 0.8f || c.danger.earlyDeathHeat >= 0.5f)) {
                    anyPrimaryCamped = true;
                }
            }
            const uintptr_t prevTeamGrp = (targetTeam == 1u || targetTeam == 2u) ? g_lastTeamPickedGrp[targetTeam] : 0u;
            float bestScore = -1e9f;
            for (size_t idx = 0; idx < groupCands.size(); ++idx) {
                const auto& c = groupCands[idx];
                float sc = std::min(c.minEnemyDist, 55.0f) * 1.15f;
                if (c.minEnemyDist < 22.0f) sc -= 60.0f;
                if (c.minEnemyDist < 14.0f) sc -= 40.0f;
                sc -= c.danger.deathHeat * 18.0f + c.danger.earlyDeathHeat * 26.0f;
                sc += std::min(c.minAllyClr, 5.0f) * 1.2f;
                if (c.minAllyClr < 2.0f) sc -= 8.0f;
                if (anyPrimaryCamped || teamDisadvantaged) {
                    if (c.isSecondary && c.minEnemyDist >= 24.0f && c.danger.earlyDeathHeat < 0.5f) {
                        sc += 34.0f;
                    } else if (!c.isSecondary) {
                        sc -= 28.0f;
                    }
                }
                if (prevTeamGrp != 0u && c.grp != prevTeamGrp) {
                    sc += 5.0f;
                }
                sc += static_cast<float>((idx + spawnOrdinal) % groupCands.size()) * 0.15f;
                if (sc > bestScore) {
                    bestScore = sc;
                    chosenIdx = idx;
                }
            }
            const auto& chosen = groupCands[chosenIdx];
            antiCampRedirect = (chosen.isSecondary && (anyPrimaryCamped || teamDisadvantaged));
        } else {
            // V10: Safe-buffer Secondary priority, strict primary camp separation, hot-spawn cooldown, and counter-wave rally
            bool anyPrimaryCamped = false;
            bool teamDisadvantaged = false;
            bool wavePressure = false;
            for (const auto& c : groupCands) {
                if (c.danger.primaryBaseCamped) anyPrimaryCamped = true;
                if (c.danger.teamDisadvantaged) teamDisadvantaged = true;
                if (c.danger.wavePressureActive) wavePressure = true;
                if (!c.isSecondary && (c.minEnemyDist < 30.0f || c.danger.deathHeat >= 0.8f || c.danger.earlyDeathHeat >= 0.45f)) {
                    anyPrimaryCamped = true;
                }
            }
            const uintptr_t prevTeamGrp = (targetTeam == 1u || targetTeam == 2u) ? g_lastTeamPickedGrp[targetTeam] : 0u;
            auto scoreV10Cand = [&](size_t idx, uintptr_t rallyGrp) -> float {
                const auto& c = groupCands[idx];
                float sc = std::min(c.minEnemyDist, 55.0f) * 1.15f;
                if (c.minEnemyDist >= 32.0f) sc += 18.0f;
                else if (c.minEnemyDist < 28.0f) sc -= 18.0f;
                if (c.minEnemyDist < 22.0f) sc -= 60.0f;
                if (c.minEnemyDist < 14.0f) sc -= 40.0f;
                sc -= c.danger.deathHeat * 18.0f + c.danger.earlyDeathHeat * 26.0f;
                if (c.danger.groupOnHotCooldown) sc -= 55.0f;
                sc += std::min(c.minAllyClr, 5.0f) * 1.2f;
                if (c.minAllyClr < 2.0f) sc -= 8.0f;
                if (c.isSecondary && !c.danger.groupOnHotCooldown &&
                    c.minEnemyDist >= 28.0f && c.danger.earlyDeathHeat < 0.45f) {
                    if (c.isNeutralAltDeploy) {
                        // Neutral Alternate Deployment: strong midfield flank & anti-camp breaker, avoid feeding into wipe waves
                        sc += 18.0f;
                        if ((spawnOrdinal % 3u) != 0u) {
                            sc += 10.0f;
                        }
                        if (wavePressure) {
                            sc -= 14.0f;
                        }
                    } else {
                        // Team Secondary Respawn Base (20-spawn home-side fallback): reliable regroup base under pressure
                        sc += 14.0f;
                        if ((spawnOrdinal % 2u) == 1u) {
                            sc += 6.0f;
                        }
                        if (wavePressure || teamDisadvantaged) {
                            sc += 38.0f;
                        }
                    }
                }
                if (anyPrimaryCamped || teamDisadvantaged) {
                    if (c.isSecondary && !c.danger.groupOnHotCooldown &&
                        c.minEnemyDist >= 28.0f && c.danger.earlyDeathHeat < 0.45f && c.danger.deathHeat < 0.95f) {
                        sc += c.isNeutralAltDeploy ? 48.0f : 30.0f;
                    } else if (!c.isSecondary && anyPrimaryCamped) {
                        sc -= 45.0f;
                    }
                }
                if (rallyGrp != 0u && c.grp == rallyGrp && !c.danger.groupOnHotCooldown && c.minEnemyDist >= 24.0f) {
                    sc += 24.0f;
                } else if (prevTeamGrp != 0u && groupCands.size() > 1u) {
                    sc += (c.grp != prevTeamGrp) ? 5.0f : -10.0f;
                }
                sc += static_cast<float>((idx + spawnOrdinal) % groupCands.size()) * 0.15f;
                return sc;
            };

            uintptr_t bestSafeSecGrp = 0u;
            float bestSafeSecScore = -1e9f;
            for (size_t idx = 0; idx < groupCands.size(); ++idx) {
                const auto& c = groupCands[idx];
                if (!c.isSecondary || c.danger.groupOnHotCooldown || c.minEnemyDist < 28.0f || c.danger.earlyDeathHeat >= 0.35f) {
                    continue;
                }
                const float sc = scoreV10Cand(idx, 0u);
                if (sc > bestSafeSecScore) {
                    bestSafeSecScore = sc;
                    bestSafeSecGrp = c.grp;
                }
            }
            const uintptr_t activeRallyGrp = (wavePressure || teamDisadvantaged)
                ? BotController::TryLatchRallySecondaryGroup(targetTeam, botPolicy, bestSafeSecGrp, nowMs)
                : 0u;

            float bestScore = -1e9f;
            for (size_t idx = 0; idx < groupCands.size(); ++idx) {
                const float sc = scoreV10Cand(idx, activeRallyGrp);
                if (sc > bestScore) {
                    bestScore = sc;
                    chosenIdx = idx;
                }
            }
            const auto& chosen = groupCands[chosenIdx];
            antiCampRedirect = (chosen.isSecondary && (anyPrimaryCamped || teamDisadvantaged));
            rallyWaveUsed = (activeRallyGrp != 0u && chosen.grp == activeRallyGrp && !chosen.danger.groupOnHotCooldown && chosen.minEnemyDist >= 24.0f);
        }

        // Safe Tactical Squad-Spawn Fallback when no safe secondary deployment group is available
        bool anySafeSecondary = false;
        float primaryCenter[3]{};
        size_t primaryCount = 0u;
        bool anyPrimCampGroup = false;
        bool anyTeamDisadvGroup = false;
        for (const auto& c : groupCands) {
            if (c.isSecondary && !c.danger.groupOnHotCooldown && c.minEnemyDist >= 28.0f && c.danger.earlyDeathHeat < 0.45f) {
                anySafeSecondary = true;
            }
            if (!c.isSecondary) {
                primaryCenter[0] += c.pos[0];
                primaryCenter[1] += c.pos[1];
                primaryCenter[2] += c.pos[2];
                ++primaryCount;
            }
            if (c.danger.primaryBaseCamped) anyPrimCampGroup = true;
            if (c.danger.teamDisadvantaged) anyTeamDisadvGroup = true;
        }
        if (primaryCount > 0u) {
            const float inv = 1.0f / static_cast<float>(primaryCount);
            primaryCenter[0] *= inv;
            primaryCenter[1] *= inv;
            primaryCenter[2] *= inv;
        }
        const bool teamPressuredOverall = (botPolicy >= 9u) &&
            (anyPrimCampGroup || anyTeamDisadvGroup || BotController::IsTeamSpawnPressured(targetTeam, nowMs));
        if (!anySafeSecondary && botPolicy >= 9u && (teamPressuredOverall || (spawnOrdinal % 3u == 2u))) {
            bool foundSquadSpot = false;
            float bestSquadScore = -1e9f;
            float bestSquadPos[3]{};
            float bestSquadClr = 0.0f;
            float bestSquadEnemyDist = 999.0f;
            float bestSquadHeat = 0.0f;

            for (uint32_t b = 0; b < botCnt; ++b) {
                if (!g_bots[b].pGao || !g_bots[b].entity || g_bots[b].team != targetTeam) continue;
                if (!BotController::IsBotSafeForSquadSpawn(b, nowMs)) continue;
                float bHp2 = 0.0f;
                uint16_t bHFlags = 0u;
                if (!Core::SafeRead(g_bots[b].entity + Game::PlayerOff::kHealth2, bHp2) ||
                    !Core::SafeRead(g_bots[b].entity + Game::PlayerOff::kHealthFlags, bHFlags) ||
                    bHp2 < 75.0f || (bHFlags & 0x02u) == 0u) {
                    continue;
                }
                float allyPos[3]{};
                if (!TryReadGaoPos(static_cast<uint32_t>(g_bots[b].pGao), allyPos)) continue;
                if (BotController::IsPosInEnemyBaseZoneSafe(targetTeam, allyPos)) continue;
                if (computeMinEnemyDist(allyPos) < 28.0f) continue;
                if (primaryCount > 0u) {
                    const float pdx = allyPos[0] - primaryCenter[0];
                    const float pdy = allyPos[1] - primaryCenter[1];
                    if ((pdx * pdx + pdy * pdy) < (25.0f * 25.0f)) continue;
                }

                for (uint32_t k = 0u; k < 6u; ++k) {
                    const float ang = static_cast<float>((spawnOrdinal + k) % 6u) * 1.0471975f;
                    const float cand[3]{ allyPos[0] + std::cos(ang) * 2.2f, allyPos[1] + std::sin(ang) * 2.2f, allyPos[2] };
                    if (!ValidateSpawnPos(cand, localPos, hasLocalPos, false, g_isDx11, g_exeBase, aiBase, targetTeam)) continue;
                    if (BotController::IsPosInEnemyBaseZoneSafe(targetTeam, cand)) continue;
                    if (g_isDx11 && g_exeBase != 0) {
                        const float hS[3]{ allyPos[0], allyPos[1], allyPos[2] + 0.90f };
                        const float hE[3]{ cand[0], cand[1], cand[2] + 0.90f };
                        bool hClear = true;
                        if (BotController::ProbeWorldRayClearDx11(g_exeBase, hS, hE, &hClear) && !hClear) continue;
                    }
                    const float candAllyClr = computeMinClr(cand);
                    if (candAllyClr < 1.5f) continue;
                    const float candEnemyDist = computeMinEnemyDist(cand);
                    if (candEnemyDist < 24.0f) continue;

                    const auto candDanger = BotController::EvaluateSpawnCandidate(targetTeam, botPolicy, 0u, true, cand, nowMs);
                    if (candDanger.deathHeat >= 0.8f) continue;

                    bool anyEnemyLos = false;
                    if (g_isDx11 && g_exeBase != 0) {
                        const float candEye[3]{ cand[0], cand[1], cand[2] + 1.45f };
                        for (const auto& en : enemies) {
                            const float enEye[3]{ en[0], en[1], en[2] + 1.45f };
                            bool losClear = true;
                            if (BotController::ProbeWorldRayClearDx11(g_exeBase, enEye, candEye, &losClear) && losClear) {
                                anyEnemyLos = true;
                                break;
                            }
                        }
                    }
                    if (anyEnemyLos) continue;

                    const float sc = (std::min)(candEnemyDist, 85.0f) - candDanger.deathHeat * 15.0f + (std::min)(candAllyClr, 4.0f) * 1.5f;
                    if (sc > bestSquadScore) {
                        bestSquadScore = sc;
                        bestSquadPos[0] = cand[0];
                        bestSquadPos[1] = cand[1];
                        bestSquadPos[2] = cand[2];
                        bestSquadClr = candAllyClr;
                        bestSquadEnemyDist = candEnemyDist;
                        bestSquadHeat = candDanger.deathHeat;
                        foundSquadSpot = true;
                    }
                }
            }

            if (foundSquadSpot) {
                outPos[0] = bestSquadPos[0];
                outPos[1] = bestSquadPos[1];
                outPos[2] = bestSquadPos[2];
                applySafeNudge(outPos, bestSquadClr);
                recordRecentSpawn(outPos);
                BotController::NotifyBotSpawnedAtGroup(botSlot, targetTeam, botPolicy, 0u, true, teamPressuredOverall, outPos, nowMs);
                AutoTest::OnBotSpawnSelected(botSlot, static_cast<uint8_t>(targetTeam), botPolicy, true, teamPressuredOverall, outPos, nowMs);
                HumanRecorder::OnBotSpawned(targetTeam, true, true, teamPressuredOverall, outPos, nowMs);
                if (teamPressuredOverall) {
                    AutoTest::OnTacticalDecision(4u);
                }
                Core::Logger::Log(
                    "SPAWN_POS",
                    "src=squad_spawn pol=%u team=%u cls=%u(%s) picked=(%.2f,%.2f,%.2f) minClr=%.1fm minEnemy=%.1fm heat=%.2f antiCamp=%d",
                    static_cast<uint32_t>(botPolicy), targetTeam,
                    static_cast<uint32_t>(classId), ClassTagAscii(classId),
                    outPos[0], outPos[1], outPos[2], bestSquadClr, bestSquadEnemyDist, bestSquadHeat,
                    teamPressuredOverall ? 1 : 0);
                return true;
            }
        }

        const GroupSpawnCand& picked = groupCands[chosenIdx];
        if (targetTeam == 1u || targetTeam == 2u) {
            g_lastTeamPickedGrp[targetTeam] = picked.grp;
        }
        outPos[0] = picked.pos[0];
        outPos[1] = picked.pos[1];
        outPos[2] = picked.pos[2];
        applySafeNudge(outPos, picked.minAllyClr);
        recordRecentSpawn(outPos);
        BotController::NotifyBotSpawnedAtGroup(botSlot, targetTeam, botPolicy, picked.grp, picked.isSecondary, antiCampRedirect, outPos, nowMs);
        AutoTest::OnBotSpawnSelected(botSlot, static_cast<uint8_t>(targetTeam), botPolicy, picked.isSecondary, antiCampRedirect, outPos, nowMs);
        HumanRecorder::OnBotSpawned(targetTeam, picked.isSecondary, false, antiCampRedirect, outPos, nowMs);
        if (antiCampRedirect) {
            AutoTest::OnTacticalDecision(4u);
        }
        if (rallyWaveUsed) {
            AutoTest::OnTacticalDecision(6u);
        }
        const char* srcLabel = picked.isSecondary
            ? (picked.isNeutralAltDeploy ? "native_alt_deploy" : "native_sec_base")
            : "native_primary";
        Core::Logger::Log(
            "SPAWN_POS",
            "src=%s pol=%u grp=0x%08X team=%u cls=%u(%s) picked=(%.2f,%.2f,%.2f) minClr=%.1fm minEnemy=%.1fm heat=%.2f early=%.2f antiCamp=%d",
            srcLabel,
            static_cast<uint32_t>(botPolicy),
            static_cast<uint32_t>(picked.grp), targetTeam,
            static_cast<uint32_t>(classId), ClassTagAscii(classId),
            outPos[0], outPos[1], outPos[2], picked.minAllyClr, picked.minEnemyDist,
            picked.danger.deathHeat, picked.danger.earlyDeathHeat, antiCampRedirect ? 1 : 0);
        return true;
    }

    // Primary: call native AICLASS spawn selector (refreshes active mode/phase spawn filters + LOS scoring)
    bool hasNativeBackup = false;
    float nativePos[3]{};
    float nativeMinClr = 0.0f;
    uintptr_t nativeSp = 0;
    uint32_t nativeExc = 0;
    if (SehCallNativePickPvpSpawnPos(aiBase, nullptr, targetTeam, &nativeSp, &nativeExc) && nativeSp != 0) {
        if (Core::SafeReadBytes(nativeSp + Game::SpawnPosOff::kPos, nativePos, sizeof(nativePos)) &&
            ValidateSpawnPos(nativePos, localPos, hasLocalPos, true, g_isDx11, g_exeBase, aiBase, targetTeam)) {
            nativeMinClr = computeMinClr(nativePos);
            if (nativeMinClr >= 2.0f) {
                outPos[0] = nativePos[0];
                outPos[1] = nativePos[1];
                outPos[2] = nativePos[2] + 0.06f;
                recordRecentSpawn(outPos);
                Core::Logger::Log("SPAWN_POS",
                                  "src=native team=%u cls=%u(%s) picked=(%.2f,%.2f,%.2f) minClr=%.1fm",
                                  targetTeam, static_cast<uint32_t>(classId), ClassTagAscii(classId),
                                  outPos[0], outPos[1], outPos[2], nativeMinClr);
                return true;
            }
            hasNativeBackup = true;
        }
    } else if (nativeExc != 0u) {
        Core::Logger::Log("SPAWN_POS", "Native PickPvpSpawnPos exc=0x%08X team=%u", nativeExc, targetTeam);
    }

    int32_t totalCnt = 0;
    uint32_t dataPtr = 0;
    if (!Core::SafeRead(spawnMgr + Game::SpawnPosOff::kMgrCount, totalCnt) ||
        !Core::SafeRead(spawnMgr + Game::SpawnPosOff::kMgrDataPtr, dataPtr) ||
        totalCnt <= 0 || !dataPtr) {
        if (hasNativeBackup) {
            outPos[0] = nativePos[0];
            outPos[1] = nativePos[1];
            outPos[2] = nativePos[2];
            applySafeNudge(outPos, nativeMinClr);
            recordRecentSpawn(outPos);
            Core::Logger::Log("SPAWN_POS",
                              "src=native_backup team=%u cls=%u(%s) picked=(%.2f,%.2f,%.2f) minClr=%.1fm",
                              targetTeam, static_cast<uint32_t>(classId), ClassTagAscii(classId),
                              outPos[0], outPos[1], outPos[2], nativeMinClr);
            return true;
        }
        return false;
    }

    struct Candidate {
        float pos[3];
        uint32_t team;
    };
    std::vector<Candidate> teamCands;
    std::vector<Candidate> neutralCands;
    const int32_t clampedTotal = std::min<int32_t>(totalCnt, 256);
    size_t rejectedCount = 0;

    auto collectCandidates = [&](bool strictZ) {
        teamCands.clear();
        neutralCands.clear();
        rejectedCount = 0;
        for (int32_t i = 0; i < clampedTotal; ++i) {
            uint32_t sp = 0;
            if (!Core::SafeRead(dataPtr + static_cast<uint32_t>(i) * 4u, sp) || !sp) continue;
            uint8_t enabled = 0;
            if (!Core::SafeRead(sp + Game::SpawnPosOff::kEnabled, enabled) || enabled == 0u) continue;
            float pos[3]{};
            if (!Core::SafeReadBytes(sp + Game::SpawnPosOff::kPos, pos, sizeof(pos))) continue;
            if (!ValidateSpawnPos(pos, localPos, hasLocalPos, strictZ, g_isDx11, g_exeBase, aiBase, targetTeam)) {
                ++rejectedCount;
                continue;
            }
            uint32_t spTeam = 0;
            Core::SafeRead(sp + Game::SpawnPosOff::kTeam, spTeam);
            if (spTeam == targetTeam) {
                teamCands.push_back(Candidate{{pos[0], pos[1], pos[2]}, spTeam});
            } else if (spTeam == 0u) {
                neutralCands.push_back(Candidate{{pos[0], pos[1], pos[2]}, spTeam});
            }
        }
        if (teamCands.empty() && !neutralCands.empty() && hasLocalPos) {
            std::vector<Candidate> filtered;
            filtered.reserve(neutralCands.size());
            for (const auto& c : neutralCands) {
                const float ldx = c.pos[0] - localPos[0];
                const float ldy = c.pos[1] - localPos[1];
                const float distLocal = std::sqrt(ldx * ldx + ldy * ldy);
                if (distLocal <= 180.0f && std::fabs(c.pos[2] - localPos[2]) <= 25.0f) {
                    filtered.push_back(c);
                }
            }
            if (!filtered.empty()) {
                neutralCands.swap(filtered);
            }
        }
    };

    collectCandidates(true);
    if (teamCands.empty() && neutralCands.empty()) {
        collectCandidates(false);
    }

    const std::vector<Candidate>& pool = !teamCands.empty() ? teamCands : neutralCands;
    if (pool.empty()) {
        if (hasNativeBackup) {
            outPos[0] = nativePos[0];
            outPos[1] = nativePos[1];
            outPos[2] = nativePos[2];
            applySafeNudge(outPos, nativeMinClr);
            recordRecentSpawn(outPos);
            Core::Logger::Log("SPAWN_POS",
                              "src=native_backup team=%u cls=%u(%s) picked=(%.2f,%.2f,%.2f) rej=%zu total=%d minClr=%.1fm",
                              targetTeam, static_cast<uint32_t>(classId), ClassTagAscii(classId),
                              outPos[0], outPos[1], outPos[2], rejectedCount, totalCnt, nativeMinClr);
            return true;
        }
        Core::Logger::Log("SPAWN_POS",
                          "No valid spawn point found for team=%u (rej=%zu total=%d).",
                          targetTeam, rejectedCount, totalCnt);
        return false;
    }

    size_t bestIdx = 0;
    float bestScore = -1e9f;
    float bestMinClr = 0.0f;
    const bool isEnemy = (localTeam != 0u && targetTeam != localTeam);

    for (size_t i = 0; i < pool.size(); ++i) {
        const Candidate& c = pool[i];
        const float minClr = computeMinClr(c.pos);

        float score = std::min(minClr, 14.0f) * 3.0f;
        if (minClr < 2.2f) {
            score -= (2.2f - minClr) * 25.0f;
        }

        if (hasLocalPos) {
            const float ldx = c.pos[0] - localPos[0];
            const float ldy = c.pos[1] - localPos[1];
            const float distLocal = std::sqrt(ldx * ldx + ldy * ldy);
            if (isEnemy) {
                if (distLocal >= 16.0f && distLocal <= 85.0f) {
                    score += 24.0f;
                } else if (distLocal < 12.0f) {
                    score -= (12.0f - distLocal) * 4.0f;
                }
            } else {
                if (distLocal >= 3.5f && distLocal <= 35.0f) {
                    score += 18.0f;
                } else if (distLocal < 2.5f) {
                    score -= 30.0f;
                }
            }
        }

        // Deterministic slight rotation tie-breaker so repeated runs don't lock onto one spawn forever
        const float tie = 0.05f * static_cast<float>((i + spawnOrdinal) % pool.size());
        score += tie;

        if (score > bestScore) {
            bestScore = score;
            bestIdx = i;
            bestMinClr = minClr;
        }
    }

    outPos[0] = pool[bestIdx].pos[0];
    outPos[1] = pool[bestIdx].pos[1];
    outPos[2] = pool[bestIdx].pos[2];

    applySafeNudge(outPos, bestMinClr);
    recordRecentSpawn(outPos);

    Core::Logger::Log("SPAWN_POS",
                      "src=scan team=%u cls=%u(%s) picked=(%.2f,%.2f,%.2f) from %zu valid (team=%zu rej=%zu total=%d minClr=%.1fm)",
                      targetTeam, static_cast<uint32_t>(classId), ClassTagAscii(classId),
                      outPos[0], outPos[1], outPos[2],
                      pool.size(), teamCands.size(), rejectedCount, totalCnt, bestMinClr);
    return true;
}

uint8_t FallbackBodyElemForTeamClass(uint32_t team, uint8_t classId, uint8_t& outBodySpec) noexcept {
    const uint8_t baseSpec = (classId == 1u) ? 0x17u : ((classId == 2u) ? 0x1Au : 0x14u);
    outBodySpec = baseSpec;
    if (team == 2u) {
        switch (baseSpec) {
            case 0x14u: return 0xC8u; // Bodark Rifleman
            case 0x17u: return 0xD2u; // Bodark Scout
            case 0x1Au: return 0xDCu; // Bodark Engineer
            default:    return 0xC8u;
        }
    }
    switch (baseSpec) {
        case 0x14u: return 0x64u; // Ghost Rifleman
        case 0x17u: return 0x6Eu; // Ghost Scout
        case 0x1Au: return 0x78u; // Ghost Engineer
        default:    return 0x64u;
    }
}

void ResolveBotAppearance(uintptr_t aiBase,
                          uint32_t team,
                          uint8_t classId,
                          uint32_t seed,
                          uint8_t& outBodyElem,
                          uint8_t& outBodySpec,
                          uint8_t& outHeadElem,
                          uint8_t& outHeadVariant) noexcept {
    outBodyElem = FallbackBodyElemForTeamClass(team, classId, outBodySpec);
    outHeadElem = 0xFFu;
    outHeadVariant = 0xFFu;

    const uint8_t baseSpec = outBodySpec;
    uintptr_t apiTable = 0, fnCount = 0, fnEntry = 0;
    if (!aiBase ||
        !Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) || !apiTable ||
        !Core::SafeRead(apiTable + Game::ApiOff::kTableGetCount, fnCount) || !fnCount ||
        !Core::SafeRead(apiTable + Game::ApiOff::kTableGetEntry, fnEntry) || !fnEntry) {
        return;
    }

    const uint32_t bodyTbl = ReadAiSingleton(aiBase, Game::AiRva::kCharacterBodySpecTablePtr);
    const uint32_t headTbl = ReadAiSingleton(aiBase, Game::AiRva::kCharacterHeadSpecTablePtr);
    const uint32_t varTbl  = ReadAiSingleton(aiBase, Game::AiRva::kCharacterHeadVariantTablePtr);

    uint32_t bodyCnt = 0, headCnt = 0, varCnt = 0;
    if (bodyTbl) SehApiTableGetCount(fnCount, bodyTbl, &bodyCnt);
    if (headTbl) SehApiTableGetCount(fnCount, headTbl, &headCnt);
    if (varTbl)  SehApiTableGetCount(fnCount, varTbl,  &varCnt);

    if (!g_loggedAppearanceTables) {
        g_loggedAppearanceTables = true;
        Core::Logger::Log("APPEAR", "Appearance tables: BodySpec=%u HeadSpec=%u HeadVariantSpec=%u",
                          bodyCnt, headCnt, varCnt);
        Core::Logger::Flush();
    }

    if (bodyTbl && bodyCnt > 0u) {
        uint8_t matchElems[32]{};
        uint8_t matchSpecs[32]{};
        uint32_t matchCnt = 0u;
        const uint32_t scanBody = std::min<uint32_t>(bodyCnt, 128u);
        for (uint32_t k = 0; k < scanBody && matchCnt < 32u; ++k) {
            uintptr_t e = 0;
            if (!SehApiTableGetEntry(fnEntry, bodyTbl, k, &e) || !e) continue;
            uint32_t eTeam = 0, eSpec = 0;
            uint8_t eElem = 0;
            if (!Core::SafeRead(e + 0x1Cu, eTeam) ||
                !Core::SafeRead(e + 0x20u, eSpec) ||
                !Core::SafeRead(e + 0x08u, eElem)) {
                continue;
            }
            if (eTeam == team &&
                eSpec >= baseSpec && eSpec <= static_cast<uint32_t>(baseSpec + 2u) &&
                eElem != 0u && eElem != 0xFFu) {
                matchElems[matchCnt] = eElem;
                matchSpecs[matchCnt] = static_cast<uint8_t>(eSpec);
                ++matchCnt;
            }
        }
        if (matchCnt > 0u) {
            const uint32_t pick = seed % matchCnt;
            outBodyElem = matchElems[pick];
            outBodySpec = matchSpecs[pick];
        }
    }

    if (headTbl && headCnt > 0u) {
        uint8_t exactHeads[64]{};
        uint32_t exactCnt = 0u;
        uint8_t teamHeads[64]{};
        uint32_t teamCnt = 0u;
        const uint32_t scanHead = std::min<uint32_t>(headCnt, 128u);
        for (uint32_t k = 0; k < scanHead; ++k) {
            uintptr_t s = 0;
            if (!SehApiTableGetEntry(fnEntry, headTbl, k, &s) || !s) continue;
            int32_t hElem = -1;
            uint32_t hTeam = 0, hSpec = 0;
            if (!Core::SafeRead(s + 0x08u, hElem) ||
                !Core::SafeRead(s + 0x18u, hTeam) ||
                !Core::SafeRead(s + 0x1Cu, hSpec)) {
                continue;
            }
            if (hTeam == team && hElem >= 0 && hElem < 0xFF) {
                if (teamCnt < 64u) {
                    teamHeads[teamCnt++] = static_cast<uint8_t>(hElem);
                }
                if (hSpec == static_cast<uint32_t>(outBodySpec) && exactCnt < 64u) {
                    exactHeads[exactCnt++] = static_cast<uint8_t>(hElem);
                }
            }
        }
        if (exactCnt > 0u) {
            outHeadElem = exactHeads[(seed * 5u + 3u) % exactCnt];
        } else if (teamCnt > 0u) {
            outHeadElem = teamHeads[(seed * 5u + 3u) % teamCnt];
        }
    }

    if (varTbl && varCnt > 0u) {
        uint8_t varIndices[64]{};
        uint32_t validVars = 0u;
        const uint32_t scanVar = std::min<uint32_t>(varCnt, 64u);
        for (uint32_t k = 0; k < scanVar && validVars < 64u; ++k) {
            uintptr_t v = 0;
            if (!SehApiTableGetEntry(fnEntry, varTbl, k, &v) || !v) continue;
            int32_t v18 = -1, v1C = -1;
            if (Core::SafeRead(v + 0x18u, v18) && Core::SafeRead(v + 0x1Cu, v1C) &&
                v18 >= 0 && v1C >= 0) {
                varIndices[validVars++] = static_cast<uint8_t>(k);
            }
        }
        if (validVars > 0u) {
            outHeadVariant = varIndices[(seed * 7u + 1u) % validVars];
        }
    }
}

bool IsDroppedWeaponVtable(uintptr_t vt, uintptr_t aiBase) noexcept {
    if (!aiBase || vt < aiBase) return false;
    const uintptr_t rva = vt - aiBase;
    return rva == Game::AiRva::kDroppedWeaponBaseVtable ||
           rva == Game::AiRva::kDroppedWeaponNetVtable1 ||
           rva == Game::AiRva::kDroppedWeaponNetVtable2 ||
           rva == Game::AiRva::kDroppedWeaponNetVtable3;
}

bool TryReadEntityPosFromGao(uintptr_t pGao, float outPos[3]) noexcept {
    if (!pGao || !outPos) return false;
    uintptr_t aabbPtr = 0;
    if (!Core::SafeRead(pGao + 0x2Cu, aabbPtr) || !aabbPtr) return false;
    float aabb[6]{};
    if (!Core::SafeReadBytes(aabbPtr, aabb, sizeof(aabb))) return false;
    const float x = 0.5f * (aabb[0] + aabb[3]);
    const float y = 0.5f * (aabb[1] + aabb[4]);
    const float z = aabb[2];
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    outPos[0] = x;
    outPos[1] = y;
    outPos[2] = z;
    return true;
}

void PurgeDroppedWeaponsOnMainThread(uintptr_t aiBase, ULONGLONG nowMs) noexcept {
    if (!aiBase || !g_cfg.disableWeaponDrops) return;
    if (nowMs >= g_lastDropPurgeMs && (nowMs - g_lastDropPurgeMs) < 50ull) return;
    g_lastDropPurgeMs = nowMs;

    const uint32_t entMgr = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);
    if (!entMgr) return;

    uintptr_t dropsToDestroy[32]{};
    size_t destroyCnt = 0u;
    auto pushUniqueDrop = [&](uintptr_t gao) {
        if (!gao || destroyCnt >= 32u) return;
        for (size_t d = 0; d < destroyCnt; ++d) {
            if (dropsToDestroy[d] == gao) return;
        }
        dropsToDestroy[destroyCnt++] = gao;
    };

    auto inspectCand = [&](uintptr_t entPtr) {
        if (!entPtr || destroyCnt >= 32u) return;
        uint32_t vt = 0u, dGao = 0u;
        if (!Core::SafeRead(entPtr + Game::EntityOff::kVtable, vt) || !IsDroppedWeaponVtable(vt, aiBase)) {
            return;
        }
        if (Core::SafeRead(entPtr + Game::EntityOff::kGao, dGao) && dGao != 0u) {
            pushUniqueDrop(dGao);
        }
    };

    uint32_t activeCnt = 0u, activeData = 0u;
    Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecCount, activeCnt);
    Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecData, activeData);
    const uint32_t scanActive = std::min<uint32_t>(activeCnt, static_cast<uint32_t>(Game::EntityMgrOff::kHandleSlotCount));
    for (uint32_t k = 0; k < scanActive && activeData != 0u; ++k) {
        uint32_t entPtr = 0u;
        if (Core::SafeRead(activeData + k * 4u, entPtr) && entPtr) {
            inspectCand(entPtr);
        }
    }

    for (size_t s = 0; s < Game::EntityMgrOff::kHandleSlotCount && destroyCnt < 32u; ++s) {
        uint32_t entPtr = 0u;
        if (Core::SafeRead(entMgr + Game::EntityMgrOff::kHandleSlots + s * 4u, entPtr) && entPtr) {
            inspectCand(entPtr);
        }
    }

    if (destroyCnt == 0u) return;

    uint32_t destroyed = 0u;
    for (size_t d = 0; d < destroyCnt; ++d) {
        uint32_t dExc = 0u;
        if (SehDestroyGao(aiBase, dropsToDestroy[d], &dExc)) {
            ++destroyed;
        }
    }
    if (destroyed > 0u) {
        g_totalDropsPurged += destroyed;
        ++g_dropPurgeEvents;
        if (g_dropPurgeEvents <= 15u || (g_dropPurgeEvents % 20u) == 0u) {
            Core::Logger::Log("DROP_PURGE", "Purged %u dropped weapon(s) (total=%u)",
                              destroyed, g_totalDropsPurged);
            Core::Logger::Flush();
        }
    }
}

struct ObjRecState {
    struct TrackedObj {
        uintptr_t ent = 0;
        uintptr_t gao = 0;
        uint32_t  vtRva = 0;
        uint16_t  handle = 0;
        uint8_t   flags = 0;
        uint8_t   typeTag = 0;
        float     pos[3]{};
        bool      hasPos = false;
        uint32_t  dwords[128]{};
        bool      seenThisTick = false;
    };

    uintptr_t  lastRulesMgr = 0;
    uintptr_t  lastGameModePtr = 0;
    ULONGLONG  lastPollMs = 0;
    ULONGLONG  lastFlushMs = 0;
    uint32_t   markSeq = 0;
    uint32_t   lastGameModeDwords[64]{};
    bool       hasGameModeSnap = false;
    TrackedObj objs[32]{};
    size_t     objCount = 0;
    uint32_t   lastInteractActVt = 0;

    void Reset() noexcept {
        lastGameModePtr = 0;
        hasGameModeSnap = false;
        objCount = 0;
        lastInteractActVt = 0;
        std::memset(lastGameModeDwords, 0, sizeof(lastGameModeDwords));
    }
};

ObjRecState g_objRec{};

void ReadSafeDwords(uintptr_t baseAddr, uint32_t* outBuf, size_t dwordCount) noexcept {
    std::memset(outBuf, 0, dwordCount * sizeof(uint32_t));
    if (!baseAddr) return;
    for (size_t k = 0; k < dwordCount; ++k) {
        uint32_t val = 0u;
        if (Core::SafeRead(baseAddr + k * sizeof(uint32_t), val)) {
            outBuf[k] = val;
        }
    }
}

bool IsCommonNonObjectiveVt(uintptr_t vt, uintptr_t aiBase) noexcept {
    if (!aiBase || vt < aiBase) return false;
    const uintptr_t rva = vt - aiBase;
    return rva == Game::AiRva::kPlayerVtableRva ||
           rva == Game::AiRva::kNetPlayerVtableRva ||
           rva == 0x6DA9D8u || // SpectatorCamera
           rva == 0x68CB28u || // AI_PlayerSpawningPositionGroup
           IsDroppedWeaponVtable(vt, aiBase);
}

bool IsStandardLocalPlayerActionVt(uint32_t vtRva) noexcept {
    return vtRva == 0x6717F8u || // always-active base player action (ent+0x1530)
           vtRva == 0x67FC58u || // always-active posture controller (ent+0x3E28)
           vtRva == 0x6C22A0u || // cActionPlayerMove
           vtRva == 0x6C31E0u || // cActionPlayerRush
           vtRva == 0x6803D0u || // Action 0x87 Cover
           vtRva == 0x680368u || // Action 0x23 CoverEnter
           vtRva == 0x671478u || // Action 0x04 WeaponShoot
           vtRva == 0x6800F0u || // Action 0x09 Reload
           vtRva == 0x672348u;   // Action 0x10 Vault
}

void TickObjectiveRecorderMainThread(uintptr_t aiBase,
                                     uintptr_t localPlayerEnt,
                                     uint32_t rulesMgr,
                                     uint32_t matchState,
                                     ULONGLONG nowMs) noexcept {
    if (!aiBase || !rulesMgr || matchState != 7u || !BotController::IsCoverRecEnabled()) {
        if (matchState != 7u || !rulesMgr) {
            g_objRec.Reset();
            g_objRec.lastRulesMgr = rulesMgr;
        }
        return;
    }

    const bool markNow = (g_objRecMarkReq.exchange(0u, std::memory_order_acq_rel) > 0u);
    if (!markNow && g_objRec.lastPollMs != 0 && (nowMs - g_objRec.lastPollMs) < 200ull) {
        return;
    }
    g_objRec.lastPollMs = nowMs;

    uint32_t gameModePtr = 0u, localTeam = 0u;
    float matchTime = 0.0f;
    Core::SafeRead(rulesMgr + Game::NetRulesOff::kGameModePtr, gameModePtr);
    Core::SafeRead(rulesMgr + Game::NetRulesOff::kLocalTeam, localTeam);
    Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchTime, matchTime);

    uint32_t gameModeVt = 0u, gameModeVtRva = 0u;
    uint8_t modeByte = 0u;
    if (gameModePtr != 0u) {
        Core::SafeRead(gameModePtr, gameModeVt);
        Core::SafeRead(gameModePtr + 0x08u, modeByte);
        if (gameModeVt >= aiBase) gameModeVtRva = gameModeVt - static_cast<uint32_t>(aiBase);
    }

    if (rulesMgr != g_objRec.lastRulesMgr || gameModePtr != g_objRec.lastGameModePtr) {
        g_objRec.Reset();
        g_objRec.lastRulesMgr = rulesMgr;
        g_objRec.lastGameModePtr = gameModePtr;
    }

    float localPos[3]{};
    bool hasLocalPos = false;
    if (localPlayerEnt != 0u) {
        uintptr_t lGao = 0u;
        if (Core::SafeRead(localPlayerEnt + Game::EntityOff::kGao, lGao) && lGao) {
            hasLocalPos = TryReadEntityPosFromGao(lGao, localPos);
        }
    }

    bool emitted = false;
    if (markNow) {
        ++g_objRec.markSeq;
        Core::Logger::Log(
            "OBJ_REC",
            "================ USER MARK #%u (t=%.2fs modeByte=%u gmVt=+0x%06X localTeam=%u localPos=(%.1f,%.1f,%.1f)) ================",
            g_objRec.markSeq, matchTime, static_cast<uint32_t>(modeByte), gameModeVtRva, localTeam,
            hasLocalPos ? localPos[0] : 0.0f, hasLocalPos ? localPos[1] : 0.0f, hasLocalPos ? localPos[2] : 0.0f);
        emitted = true;
    }

    // 1. GameMode object snapshot & delta tracking (+0x00..+0xFC)
    if (gameModePtr != 0u) {
        uint32_t curGm[64]{};
        ReadSafeDwords(gameModePtr, curGm, 64u);
        if (!g_objRec.hasGameModeSnap || markNow) {
            std::string nonZero;
            size_t shown = 0;
            for (size_t d = 1; d < 64u && shown < 24u; ++d) {
                if (curGm[d] != 0u) {
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "+0x%02X=0x%X ", static_cast<unsigned>(d * 4u), curGm[d]);
                    nonZero += buf;
                    ++shown;
                }
            }
            Core::Logger::Log(
                "OBJ_REC",
                "MODE_SNAP gm=0x%08X vt=+0x%06X modeByte=%u state=%u nz=[%s]",
                gameModePtr, gameModeVtRva, static_cast<uint32_t>(modeByte), matchState, nonZero.c_str());
            std::memcpy(g_objRec.lastGameModeDwords, curGm, sizeof(curGm));
            g_objRec.hasGameModeSnap = true;
            emitted = true;
        } else {
            std::string deltas;
            size_t diffCnt = 0;
            for (size_t d = 1; d < 64u && diffCnt < 8u; ++d) {
                const uint32_t off = static_cast<uint32_t>(d * 4u);
                if (off == 0x0Cu || off == 0x14u || off == 0x18u ||
                    off == 0x1Cu || off == 0xE0u || off == 0xE4u) {
                    continue; // filter match-clock / continuous UI countdown floats
                }
                if (curGm[d] != g_objRec.lastGameModeDwords[d]) {
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "+0x%02X:%X->%X ",
                                  off, g_objRec.lastGameModeDwords[d], curGm[d]);
                    deltas += buf;
                    ++diffCnt;
                }
            }
            if (diffCnt > 0u) {
                Core::Logger::Log("OBJ_REC", "GM_DELTA gm=0x%08X vt=+0x%06X diffs=[%s]",
                                  gameModePtr, gameModeVtRva, deltas.c_str());
                emitted = true;
            }
            std::memcpy(g_objRec.lastGameModeDwords, curGm, sizeof(curGm));
        }
    }

    // 2. Collect live objective entities (type_id 52 / 81 / 83) + nearby interactables on Mark
    const uint32_t entMgr = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);
    if (entMgr != 0u) {
        for (size_t k = 0; k < g_objRec.objCount; ++k) {
            g_objRec.objs[k].seenThisTick = false;
        }

        struct CandObj {
            uintptr_t ent;
            uint8_t   typeTag;
        };
        CandObj cands[32]{};
        size_t candCnt = 0u;
        auto pushUniqueCand = [&](uintptr_t ent, uint8_t tag) {
            if (!ent || candCnt >= 32u) return;
            for (size_t c = 0; c < candCnt; ++c) {
                if (cands[c].ent == ent) return;
            }
            cands[candCnt++] = CandObj{ ent, tag };
        };

        const size_t objTypeIds[3]{
            Game::EntityMgrOff::kGameTypeObjTypeId,
            Game::EntityMgrOff::kObjectiveTypeIdA,
            Game::EntityMgrOff::kObjectiveTypeIdB
        };
        for (size_t tIdx = 0; tIdx < 3u; ++tIdx) {
            const size_t tid = objTypeIds[tIdx];
            Game::EntityTypeVector vec{};
            const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                      (tid - 1u) * Game::EntityMgrOff::kTypeVecStride;
            if (!Core::SafeRead(vecAddr, vec) || vec.count == 0u || !vec.dataPtr) continue;
            const uint32_t take = std::min<uint32_t>(vec.count, 32u);
            for (uint32_t k = 0; k < take; ++k) {
                uint32_t ent = 0u;
                if (Core::SafeRead(vec.dataPtr + k * 4u, ent) && ent != 0u) {
                    pushUniqueCand(ent, static_cast<uint8_t>(tid));
                }
            }
        }

        if (markNow && hasLocalPos) {
            uintptr_t nearbyLogged[16]{};
            size_t nearbyCnt = 0u;
            auto checkNearby = [&](uintptr_t entPtr) {
                if (!entPtr || nearbyCnt >= 16u) return;
                for (size_t n = 0; n < nearbyCnt; ++n) {
                    if (nearbyLogged[n] == entPtr) return;
                }
                uint32_t vt = 0u, pGao = 0u;
                if (!Core::SafeRead(entPtr + Game::EntityOff::kVtable, vt) || IsCommonNonObjectiveVt(vt, aiBase)) {
                    return;
                }
                if (!Core::SafeRead(entPtr + Game::EntityOff::kGao, pGao) || !pGao) return;
                float pos[3]{};
                if (!TryReadEntityPosFromGao(pGao, pos)) return;
                const float dx = pos[0] - localPos[0];
                const float dy = pos[1] - localPos[1];
                const float dz = pos[2] - localPos[2];
                const float distSq = dx * dx + dy * dy + dz * dz;
                if (distSq > (10.0f * 10.0f)) return;
                nearbyLogged[nearbyCnt++] = entPtr;

                uint16_t h = 0u;
                uint8_t f = 0u;
                Core::SafeRead(entPtr + Game::EntityOff::kHandle, h);
                Core::SafeRead(entPtr + Game::EntityOff::kFlags, f);
                const uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : vt;
                Core::Logger::Log(
                    "OBJ_REC",
                    "NEARBY_ENT ent=0x%08X vt=+0x%06X h=0x%04X f=0x%02X pos=(%.1f,%.1f,%.1f) dist=%.1fm",
                    static_cast<uint32_t>(entPtr), vtRva, static_cast<uint32_t>(h), static_cast<uint32_t>(f),
                    pos[0], pos[1], pos[2], std::sqrt(distSq));
                emitted = true;
            };

            uint32_t activeCnt = 0u, activeData = 0u;
            Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecCount, activeCnt);
            Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecData, activeData);
            const uint32_t scanActive = std::min<uint32_t>(activeCnt, static_cast<uint32_t>(Game::EntityMgrOff::kHandleSlotCount));
            for (uint32_t k = 0; k < scanActive && activeData != 0u; ++k) {
                uint32_t entPtr = 0u;
                if (Core::SafeRead(activeData + k * 4u, entPtr) && entPtr) checkNearby(entPtr);
            }
            for (size_t s = 0; s < Game::EntityMgrOff::kHandleSlotCount; ++s) {
                uint32_t entPtr = 0u;
                if (Core::SafeRead(entMgr + Game::EntityMgrOff::kHandleSlots + s * 4u, entPtr) && entPtr) checkNearby(entPtr);
            }
        }

        for (size_t c = 0; c < candCnt; ++c) {
            const uintptr_t ent = cands[c].ent;
            uint32_t vt = 0u, pGao = 0u;
            uint16_t h = 0u;
            uint8_t f = 0u;
            Core::SafeRead(ent + Game::EntityOff::kVtable, vt);
            Core::SafeRead(ent + Game::EntityOff::kGao, pGao);
            Core::SafeRead(ent + Game::EntityOff::kHandle, h);
            Core::SafeRead(ent + Game::EntityOff::kFlags, f);
            const uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : vt;

            float pos[3]{};
            const bool hasPos = TryReadEntityPosFromGao(pGao, pos);
            float dist = -1.0f;
            if (hasPos && hasLocalPos) {
                const float dx = pos[0] - localPos[0];
                const float dy = pos[1] - localPos[1];
                const float dz = pos[2] - localPos[2];
                dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            }

            uint32_t curDwords[128]{};
            ReadSafeDwords(ent, curDwords, 128u);

            size_t foundIdx = g_objRec.objCount;
            for (size_t k = 0; k < g_objRec.objCount; ++k) {
                if (g_objRec.objs[k].ent == ent) {
                    foundIdx = k;
                    break;
                }
            }

            if (foundIdx == g_objRec.objCount) {
                if (g_objRec.objCount < 32u) {
                    ObjRecState::TrackedObj& tr = g_objRec.objs[g_objRec.objCount++];
                    tr.ent = ent;
                    tr.gao = pGao;
                    tr.vtRva = vtRva;
                    tr.handle = h;
                    tr.flags = f;
                    tr.typeTag = cands[c].typeTag;
                    tr.pos[0] = pos[0]; tr.pos[1] = pos[1]; tr.pos[2] = pos[2];
                    tr.hasPos = hasPos;
                    std::memcpy(tr.dwords, curDwords, sizeof(curDwords));
                    tr.seenThisTick = true;
                }
                std::string nonZero;
                size_t shown = 0;
                for (size_t d = 12u; d < 128u && shown < 16u; ++d) { // +0x30..+0x1FC
                    if (curDwords[d] != 0u) {
                        char buf[32];
                        std::snprintf(buf, sizeof(buf), "+0x%02X=0x%X ", static_cast<unsigned>(d * 4u), curDwords[d]);
                        nonZero += buf;
                        ++shown;
                    }
                }
                Core::Logger::Log(
                    "OBJ_REC",
                    "OBJ_ENTITY type=%u ent=0x%08X vt=+0x%06X h=0x%04X f=0x%02X pos=(%.1f,%.1f,%.1f) dist=%.1fm nz=[%s]",
                    static_cast<uint32_t>(cands[c].typeTag), static_cast<uint32_t>(ent), vtRva,
                    static_cast<uint32_t>(h), static_cast<uint32_t>(f),
                    pos[0], pos[1], pos[2], dist, nonZero.c_str());
                emitted = true;
            } else {
                ObjRecState::TrackedObj& tr = g_objRec.objs[foundIdx];
                tr.seenThisTick = true;
                if (markNow) {
                    std::string nonZero;
                    size_t shown = 0;
                    for (size_t d = 12u; d < 128u && shown < 16u; ++d) {
                        if (curDwords[d] != 0u) {
                            char buf[32];
                            std::snprintf(buf, sizeof(buf), "+0x%02X=0x%X ", static_cast<unsigned>(d * 4u), curDwords[d]);
                            nonZero += buf;
                            ++shown;
                        }
                    }
                    Core::Logger::Log(
                        "OBJ_REC",
                        "OBJ_ENTITY type=%u ent=0x%08X vt=+0x%06X h=0x%04X f=0x%02X pos=(%.1f,%.1f,%.1f) dist=%.1fm nz=[%s]",
                        static_cast<uint32_t>(tr.typeTag), static_cast<uint32_t>(ent), vtRva,
                        static_cast<uint32_t>(h), static_cast<uint32_t>(f),
                        pos[0], pos[1], pos[2], dist, nonZero.c_str());
                    emitted = true;
                } else {
                    float moveDistSq = 0.0f;
                    if (hasPos && tr.hasPos) {
                        const float mdx = pos[0] - tr.pos[0];
                        const float mdy = pos[1] - tr.pos[1];
                        const float mdz = pos[2] - tr.pos[2];
                        moveDistSq = mdx * mdx + mdy * mdy + mdz * mdz;
                    }
                    std::string diffs;
                    size_t diffCnt = 0;
                    for (size_t d = 8u; d < 128u && diffCnt < 10u; ++d) { // +0x20..+0x1FC
                        const uint32_t off = static_cast<uint32_t>(d * 4u);
                        if (off == 0x74u || off == 0x78u || off == 0x7Cu ||
                            off == 0x1B8u || off == 0x1D0u) {
                            continue; // filter per-frame objective countdown/delta-time floats
                        }
                        if (curDwords[d] != tr.dwords[d]) {
                            char buf[48];
                            std::snprintf(buf, sizeof(buf), "+0x%02X:%X->%X ",
                                          off, tr.dwords[d], curDwords[d]);
                            diffs += buf;
                            ++diffCnt;
                        }
                    }
                    if (diffCnt > 0u || moveDistSq > (0.40f * 0.40f)) {
                        Core::Logger::Log(
                            "OBJ_REC",
                            "OBJ_DELTA ent=0x%08X vt=+0x%06X h=0x%04X dist=%.1fm pos=(%.1f,%.1f,%.1f) diffs=[%s]",
                            static_cast<uint32_t>(ent), vtRva, static_cast<uint32_t>(h), dist,
                            pos[0], pos[1], pos[2], diffs.c_str());
                        emitted = true;
                    }
                }
                tr.gao = pGao;
                tr.vtRva = vtRva;
                tr.handle = h;
                tr.flags = f;
                tr.pos[0] = pos[0]; tr.pos[1] = pos[1]; tr.pos[2] = pos[2];
                tr.hasPos = hasPos;
                std::memcpy(tr.dwords, curDwords, sizeof(curDwords));
            }
        }

        // Remove disappeared objectives
        for (size_t k = 0; k < g_objRec.objCount; ) {
            if (!g_objRec.objs[k].seenThisTick) {
                Core::Logger::Log("OBJ_REC", "OBJ_REMOVED ent=0x%08X vt=+0x%06X h=0x%04X",
                                  static_cast<uint32_t>(g_objRec.objs[k].ent),
                                  g_objRec.objs[k].vtRva,
                                  static_cast<uint32_t>(g_objRec.objs[k].handle));
                emitted = true;
                g_objRec.objs[k] = g_objRec.objs[g_objRec.objCount - 1u];
                --g_objRec.objCount;
            } else {
                ++k;
            }
        }
    }

    // 3. Detect non-standard local player interaction Actions (Hack / Plant / Defuse / Pickup / Revive / DataMug)
    if (localPlayerEnt != 0u) {
        uint32_t actCnt = 0u, actArr = 0u;
        Core::SafeRead(localPlayerEnt + Game::PlayerOff::kActiveActionCount, actCnt);
        Core::SafeRead(localPlayerEnt + Game::PlayerOff::kActiveActionVecData, actArr);
        const uint32_t capped = (actArr && actCnt <= 32u) ? std::min<uint32_t>(actCnt, 8u) : 0u;
        uint32_t foundInteractVt = 0u;
        for (uint32_t a = 0; a < capped; ++a) {
            uint32_t actPtr = 0u;
            if (!Core::SafeRead(actArr + a * sizeof(uint32_t), actPtr) || !actPtr) continue;
            uint32_t vt = 0u, d08 = 0u, st0C = 0u;
            if (!Core::SafeRead(actPtr, vt)) continue;
            const uint32_t vtRva = (vt >= aiBase && vt < aiBase + 0x900000u)
                ? static_cast<uint32_t>(vt - aiBase)
                : vt;
            if (IsStandardLocalPlayerActionVt(vtRva)) continue;
            foundInteractVt = vtRva;
            if (vtRva != g_objRec.lastInteractActVt || markNow) {
                Core::SafeRead(actPtr + 0x08u, d08);
                Core::SafeRead(actPtr + 0x0Cu, st0C);
                const int32_t entOff = (actPtr >= localPlayerEnt && actPtr < localPlayerEnt + 0x8000u)
                    ? static_cast<int32_t>(actPtr - localPlayerEnt)
                    : -1;

                uintptr_t nearEnt = 0u;
                uint32_t nearVt = 0u;
                uint16_t nearH = 0u;
                float nearDist = -1.0f;
                if (hasLocalPos) {
                    float bestSq = 1e30f;
                    for (size_t k = 0; k < g_objRec.objCount; ++k) {
                        if (!g_objRec.objs[k].hasPos) continue;
                        const float dx = g_objRec.objs[k].pos[0] - localPos[0];
                        const float dy = g_objRec.objs[k].pos[1] - localPos[1];
                        const float dz = g_objRec.objs[k].pos[2] - localPos[2];
                        const float d2 = dx * dx + dy * dy + dz * dz;
                        if (d2 < bestSq) {
                            bestSq = d2;
                            nearEnt = g_objRec.objs[k].ent;
                            nearVt = g_objRec.objs[k].vtRva;
                            nearH = g_objRec.objs[k].handle;
                            nearDist = std::sqrt(d2);
                        }
                    }
                }
                Core::Logger::Log(
                    "OBJ_REC",
                    "LOCAL_INTERACT_ACT vt=+0x%06X entOff=%s0x%X st=%u d08=0x%X localPos=(%.1f,%.1f,%.1f) nearObj(ent=0x%08X vt=+0x%06X h=0x%04X dist=%.1fm)",
                    vtRva, (entOff >= 0) ? "+" : "-", static_cast<unsigned>(std::abs(entOff)), st0C, d08,
                    hasLocalPos ? localPos[0] : 0.0f, hasLocalPos ? localPos[1] : 0.0f, hasLocalPos ? localPos[2] : 0.0f,
                    static_cast<uint32_t>(nearEnt), nearVt, static_cast<uint32_t>(nearH), nearDist);
                emitted = true;
            }
            break;
        }
        g_objRec.lastInteractActVt = foundInteractVt;
    }

    if (emitted && (markNow || g_objRec.lastFlushMs == 0 || (nowMs - g_objRec.lastFlushMs) >= 1500ull)) {
        g_objRec.lastFlushMs = nowMs;
        Core::Logger::Flush();
    }
}

void CleanupDeadBotCorpseAndDropsOnMainThread(uintptr_t aiBase, BotRecord& rec, int targetIdx) noexcept {
    if (!aiBase) return;
    const uint32_t localEnt = FindLocalPlayerEntity(aiBase);
    const uint32_t entMgr = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);

    uint16_t oldHandle = 0;
    uintptr_t validOldGao = 0;
    const uintptr_t oldEnt = rec.entity;
    if (oldEnt != 0 && oldEnt != localEnt) {
        uint32_t vt = 0, entGao = 0;
        uint16_t h = 0;
        if (Core::SafeRead(oldEnt + Game::EntityOff::kVtable, vt) &&
            vt == (aiBase + Game::AiRva::kPlayerVtableRva) &&
            Core::SafeRead(oldEnt + Game::EntityOff::kHandle, h) &&
            h != 0u && h != 0xFFFFu &&
            Core::SafeRead(oldEnt + Game::EntityOff::kGao, entGao)) {
            bool slotMatches = true;
            if (entMgr != 0u) {
                uint32_t slotEnt = 0u;
                slotMatches = Core::SafeRead(
                    entMgr + Game::EntityMgrOff::kHandleSlots + static_cast<uintptr_t>(h & 0x1FFu) * 4u,
                    slotEnt) && (slotEnt == oldEnt);
            }
            if (slotMatches) {
                oldHandle = h;
                validOldGao = (rec.pGao != 0 && rec.pGao == entGao) ? rec.pGao : entGao;
            }
        }
    }
    if (oldHandle == 0 && rec.netPlayer != 0) {
        uint16_t npH = 0;
        if (Core::SafeRead(rec.netPlayer + Game::NetPlayerOff::kBodyHandle, npH) && npH != 0u && npH != 0xFFFFu) {
            oldHandle = npH;
        }
    }

    uintptr_t dropsToDestroy[16]{};
    size_t destroyDropCnt = 0u;
    if (g_cfg.disableWeaponDrops && entMgr != 0u) {
        uint32_t activeCnt = 0u, activeData = 0u;
        Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecCount, activeCnt);
        Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecData, activeData);
        const uint32_t scanCnt = std::min<uint32_t>(activeCnt, static_cast<uint32_t>(Game::EntityMgrOff::kHandleSlotCount));

        struct DropCand {
            uintptr_t gao;
            bool ownedByDyingBot;
            bool orphaned;
        };
        DropCand cands[64]{};
        size_t totalDrops = 0u;

        for (uint32_t k = 0; k < scanCnt && activeData != 0u; ++k) {
            uint32_t entPtr = 0u;
            if (!Core::SafeRead(activeData + k * 4u, entPtr) || !entPtr) continue;
            uint32_t vt = 0u, dGao = 0u;
            if (!Core::SafeRead(entPtr + Game::EntityOff::kVtable, vt) || !IsDroppedWeaponVtable(vt, aiBase)) {
                continue;
            }
            if (!Core::SafeRead(entPtr + Game::EntityOff::kGao, dGao) || !dGao) {
                continue;
            }
            uint16_t ownerH = 0xFFFFu;
            Core::SafeRead(entPtr + Game::DroppedWeaponOff::kOwnerHandle, ownerH);

            const bool isOldBotsDrop = (oldHandle != 0u && ownerH == oldHandle);
            bool ownerAlive = false;
            if (!isOldBotsDrop && ownerH != 0u && ownerH != 0xFFFFu) {
                uint32_t ownerEnt = 0u;
                if (Core::SafeRead(entMgr + Game::EntityMgrOff::kHandleSlots + static_cast<uintptr_t>(ownerH & 0x1FFu) * 4u, ownerEnt) &&
                    ownerEnt != 0u && ownerEnt != oldEnt) {
                    uint32_t ovt = 0u;
                    uint16_t oh = 0u, ohFlags = 0u;
                    float ohp2 = 0.0f;
                    if (Core::SafeRead(ownerEnt + Game::EntityOff::kVtable, ovt) &&
                        ovt == (aiBase + Game::AiRva::kPlayerVtableRva) &&
                        Core::SafeRead(ownerEnt + Game::EntityOff::kHandle, oh) && oh == ownerH &&
                        Core::SafeRead(ownerEnt + Game::PlayerOff::kHealth2, ohp2) &&
                        Core::SafeRead(ownerEnt + Game::PlayerOff::kHealthFlags, ohFlags) &&
                        ohp2 > 0.0f && (ohFlags & 0x02u) != 0u) {
                        ownerAlive = true;
                    }
                }
            }

            if (totalDrops < 64u) {
                cands[totalDrops++] = DropCand{ dGao, isOldBotsDrop, !ownerAlive };
            }
        }

        auto pushUniqueDrop = [&](uintptr_t gao) {
            if (!gao || destroyDropCnt >= 16u) return;
            for (size_t d = 0; d < destroyDropCnt; ++d) {
                if (dropsToDestroy[d] == gao) return;
            }
            dropsToDestroy[destroyDropCnt++] = gao;
        };

        for (size_t c = 0; c < totalDrops; ++c) {
            if (cands[c].ownedByDyingBot) {
                pushUniqueDrop(cands[c].gao);
            }
        }
        if (totalDrops > 6u) {
            for (size_t c = 0; c < totalDrops && destroyDropCnt < 16u; ++c) {
                if (cands[c].orphaned) {
                    pushUniqueDrop(cands[c].gao);
                }
            }
        }
    }

    uint32_t dropsDestroyed = 0u;
    for (size_t d = 0; d < destroyDropCnt; ++d) {
        uint32_t dExc = 0u;
        if (SehDestroyGao(aiBase, dropsToDestroy[d], &dExc)) {
            ++dropsDestroyed;
        }
    }

    bool corpseDestroyed = false;
    uint32_t corpseExc = 0u;
    rec.entity = 0;
    rec.pGao = 0;
    if (rec.netPlayer) {
        *reinterpret_cast<uint8_t*>(rec.netPlayer + Game::NetPlayerOff::kBodyDestroyedFlag) = 1u;
        *reinterpret_cast<uint16_t*>(rec.netPlayer + Game::NetPlayerOff::kBodyHandle) = 0u;
    }
    if (validOldGao != 0u) {
        corpseDestroyed = SehDestroyGao(aiBase, validOldGao, &corpseExc);
    }

    if (validOldGao != 0u || dropsDestroyed > 0u) {
        Core::Logger::Log("CLEANUP", "Bot[%d] despawned old corpse ent=0x%08X gao=0x%08X h=0x%04X ok=%d(exc=0x%08X) drops=%u/%zu",
                          targetIdx + 1, static_cast<uint32_t>(oldEnt), static_cast<uint32_t>(validOldGao),
                          static_cast<uint32_t>(oldHandle), corpseDestroyed ? 1 : 0, corpseExc,
                          dropsDestroyed, destroyDropCnt);
        Core::Logger::Flush();
    }
}

void ExecuteSpawnBodyOnMainThread(uint32_t explicitTeam = 0u,
                                  uint8_t explicitClass = 0xFFu,
                                  bool useMapSpawn = false,
                                  uint8_t presetBodyElem = 0u,
                                  uint8_t presetBodySpec = 0u,
                                  uint8_t presetHeadElem = 0xFFu,
                                  uint8_t presetHeadVar = 0xFFu,
                                  int respawnBotIdx = -1) {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("EXP_F6", "Aborted: AICLASS_PC_F.dll not loaded.");
        Core::Logger::Flush();
        return;
    }
    const uintptr_t aiBase = ai.Base();

    if (!EnsurePlayerVf18HookInstalled() || !EnsurePlayerVf19HookInstalled()) {
        Core::Logger::Log("EXP_F6", "Aborted: failed to install AI_EntityPlayer::vf[18]/vf[19] guard hooks.");
        Core::Logger::Flush();
        return;
    }
    if (!EnsurePlayerReplHooksInstalled()) {
        Core::Logger::Log("EXP_F6", "Warning: failed to install one or more AI_EntityPlayer replication hooks.");
        Core::Logger::Flush();
    }
    EnsurePlayerLoadoutHookInstalled();
    EnsureRosterHooksInstalled();
    EnsureDamageHookInstalled();

    uintptr_t spawnRepFn = 0;
    {
        uintptr_t apiTable = 0;
        if (Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) && apiTable) {
            uintptr_t liveRep = 0;
            if (Core::SafeRead(apiTable + Game::ApiOff::kSpawnReplicatedGao, liveRep) && liveRep) {
                if (liveRep == reinterpret_cast<uintptr_t>(&HookSpawnReplicatedGao)) {
                    spawnRepFn = g_origSpawnRep.load(std::memory_order_acquire);
                } else {
                    spawnRepFn = liveRep;
                }
            }
        }
    }
    if (!spawnRepFn) {
        Core::Logger::Log("EXP_F6", "Aborted: SpawnReplicatedGAO pointer unavailable.");
        Core::Logger::Flush();
        return;
    }

    const uint32_t localEnt = FindLocalPlayerEntity(aiBase);
    g_localPlayerEnt.store(localEnt, std::memory_order_release);

    uint32_t localTeam = 0;
    const uint32_t rulesMgr = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
    if (rulesMgr) {
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kLocalTeam, localTeam);
    }
    if (localTeam == 0 && localEnt) {
        Core::SafeRead(localEnt + Game::PlayerOff::kTeam, localTeam);
    }
    const uint32_t defaultEnemyTeam = (localTeam == 0u) ? 1u : ((localTeam == 2u) ? 1u : 2u);
    const uint32_t targetTeam = (explicitTeam != 0u) ? explicitTeam : defaultEnemyTeam;
    const uint8_t targetClass = (explicitClass <= 2u) ? explicitClass : g_botTargetClass.load(std::memory_order_acquire);

    float px = 0, py = 0, pz = 0, fx = 0, fy = 1;
    const bool hasLocalPos = GetLocalPlayerPosAndForward(aiBase, px, py, pz, fx, fy);

    float sx = 0.0f, sy = 0.0f, sz = 0.0f;
    float localPos3[3]{ px, py, pz };
    bool pickedFromMap = false;
    if (useMapSpawn) {
        float mapPos[3]{};
        if (PickMapSpawnPoint(aiBase, targetTeam, localTeam, targetClass, localPos3, hasLocalPos,
                              g_botSeq.load(std::memory_order_acquire), mapPos, respawnBotIdx)) {
            sx = mapPos[0];
            sy = mapPos[1];
            sz = mapPos[2];
            pickedFromMap = true;
        }
    }

    if (!pickedFromMap) {
        if (!hasLocalPos) {
            Core::Logger::Log("EXP_F6", "Aborted: could not read local AI_EntityPlayer position.");
            Core::Logger::Flush();
            return;
        }
        const float rx = -fy;
        const float ry = fx;
        const float latOffset = (targetTeam == localTeam) ? 2.0f : 0.0f;
        sx = px + fx * g_cfg.spawnForwardMeters + rx * latOffset;
        sy = py + fy * g_cfg.spawnForwardMeters + ry * latOffset;
        sz = pz + 0.06f;
        if (g_isDx11 && g_exeBase != 0) {
            const float hS[3]{ px, py, pz + 0.90f };
            const float hE[3]{ sx, sy, sz + 0.90f };
            const float candPos[3]{ sx, sy, sz };
            bool hClear = true;
            if ((BotController::ProbeWorldRayClearDx11(g_exeBase, hS, hE, &hClear) && !hClear) ||
                !ValidateSpawnPos(candPos, localPos3, true, false, true, g_exeBase)) {
                sx = px;
                sy = py;
                sz = pz + 0.06f;
            }
        }
    }

    alignas(16) float mat[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        sx,   sy,   sz,   1.0f
    };

    void* parentGao = reinterpret_cast<void*>(g_lastPlayerParentGao.load(std::memory_order_acquire));
    uint32_t parentFallbackLocalGao = 0;
    if (parentGao == nullptr && localEnt != 0) {
        Core::SafeRead(localEnt + Game::EntityOff::kGao, parentFallbackLocalGao);
        if (parentFallbackLocalGao != 0) {
            parentGao = reinterpret_cast<void*>(static_cast<uintptr_t>(parentFallbackLocalGao));
        }
    }
    uint32_t bodyOwnerPeerId = 0u;
    {
        uintptr_t apiTable = 0;
        if (Core::SafeRead(aiBase + Game::AiRva::kAiApiTablePtr, apiTable) && apiTable) {
            uintptr_t getPeerFn = 0;
            if (Core::SafeRead(apiTable + Game::ApiOff::kGetLocalPeerId, getPeerFn) && getPeerFn) {
                uint32_t queriedPeer = 0xFFFFFFFFu;
                if (SehCallGetLocalPeerId(getPeerFn, &queriedPeer) && queriedPeer != 0xFFFFFFFFu) {
                    bodyOwnerPeerId = queriedPeer;
                }
            }
        }
    }
    uint8_t chosenBodyElem = presetBodyElem;
    uint8_t chosenBodySpec = presetBodySpec;
    uint8_t chosenHeadElem = presetHeadElem;
    uint8_t chosenHeadVar  = presetHeadVar;
    if (chosenBodyElem == 0u) {
        const uint32_t seq = g_botSeq.load(std::memory_order_acquire);
        const uint32_t appearSeed = g_matchAppearanceSalt ^ (seq * 2654435761u) ^ (targetTeam * 131u) ^ targetClass;
        ResolveBotAppearance(aiBase, targetTeam, targetClass, appearSeed,
                             chosenBodyElem, chosenBodySpec, chosenHeadElem, chosenHeadVar);
    } else if (chosenBodySpec == 0u) {
        chosenBodySpec = (targetClass == 1u) ? 0x17u : ((targetClass == 2u) ? 0x1Au : 0x14u);
    }

    Core::Logger::Log("EXP_F6", "SpawnBody (tid=%lu): bank=0x%02X elem=0x%04X(spec=0x%02X head=0x%02X var=%u) team=%u cls=%u(%s) mapSpawn=%d pos=(%.2f,%.2f,%.2f)",
                      GetCurrentThreadId(), g_cfg.testBankIdx, static_cast<uint32_t>(chosenBodyElem),
                      static_cast<uint32_t>(chosenBodySpec), static_cast<uint32_t>(chosenHeadElem),
                      static_cast<uint32_t>(chosenHeadVar),
                      targetTeam, static_cast<uint32_t>(targetClass), ClassTagAscii(targetClass),
                      pickedFromMap ? 1 : 0, sx, sy, sz);

    g_botTargetTeam.store(targetTeam, std::memory_order_release);
    g_botTargetClass.store(targetClass, std::memory_order_release);
    g_botTargetBodyElem.store(chosenBodyElem, std::memory_order_release);
    g_botTargetBodySpec.store(chosenBodySpec, std::memory_order_release);
    g_botTargetHeadElem.store(chosenHeadElem, std::memory_order_release);
    g_botTargetHeadVariant.store(chosenHeadVar, std::memory_order_release);
    g_pendingBotGao.store(0, std::memory_order_release);
    g_spawningBotArmed.store(true, std::memory_order_release);
    g_inflightStartMs = GetTickCount64();

    void* retGao = nullptr;
    uint32_t excCode = 0;
    uintptr_t excAddr = 0;
    bool ok = SehCallSpawnRep(spawnRepFn, g_cfg.testBankIdx, chosenBodyElem,
                              bodyOwnerPeerId, mat, parentGao, 0x01,
                              &retGao, &excCode, &excAddr);

    if ((!ok || retGao == nullptr) && chosenBodyElem != g_cfg.testElemIdx) {
        Core::Logger::Log("EXP_F6", "SpawnBody elem=0x%02X returned ok=%d gao=0x%08X exc=0x%08X; falling back to 0x%02X.",
                          static_cast<uint32_t>(chosenBodyElem), ok ? 1 : 0,
                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(retGao)),
                          excCode, g_cfg.testElemIdx);
        Core::Logger::Flush();
        chosenBodyElem = static_cast<uint8_t>(g_cfg.testElemIdx);
        g_botTargetBodyElem.store(chosenBodyElem, std::memory_order_release);
        g_pendingBotGao.store(0, std::memory_order_release);
        g_spawningBotArmed.store(true, std::memory_order_release);
        excCode = 0;
        excAddr = 0;
        retGao = nullptr;
        ok = SehCallSpawnRep(spawnRepFn, g_cfg.testBankIdx, g_cfg.testElemIdx,
                             bodyOwnerPeerId, mat, parentGao, 0x01,
                             &retGao, &excCode, &excAddr);
    }

    if (g_spawningBotArmed.load(std::memory_order_acquire)) {
        if (ok && retGao != nullptr) {
            g_pendingBotGao.store(reinterpret_cast<uintptr_t>(retGao), std::memory_order_release);
        } else {
            g_spawningBotArmed.store(false, std::memory_order_release);
            g_pendingBotGao.store(0, std::memory_order_release);
        }
    }

    std::string excStr = FormatExcInfo(excCode, excAddr, aiBase);
    Core::Logger::Log("EXP_F6", "Call result: ok=%d %s retGao=0x%08X",
                      ok ? 1 : 0, excStr.c_str(),
                      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(retGao)));
    Core::Logger::Flush();
}

void ResolveLocalAndEnemyTeams(uintptr_t aiBase, uint32_t& outLocalTeam, uint32_t& outEnemyTeam, uint32_t& outRulesMgr, uint32_t& outLocalNp) noexcept {
    outLocalTeam = 0;
    outRulesMgr = aiBase ? ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr) : 0u;
    outLocalNp = 0;
    if (outRulesMgr) {
        uint32_t npCount = 0, npData = 0;
        Core::SafeRead(outRulesMgr + Game::NetRulesOff::kPlayerVecCount, npCount);
        Core::SafeRead(outRulesMgr + Game::NetRulesOff::kPlayerVecData, npData);
        if (npCount >= 1 && npData) {
            const uint32_t scanMax = std::min<uint32_t>(npCount, 16u);
            uint32_t firstNp = 0u;
            for (uint32_t i = 0u; i < scanMax; ++i) {
                uint32_t np = 0u;
                if (!Core::SafeRead(npData + i * 4u, np) || !np) continue;
                if (firstNp == 0u) firstNp = np;
                uint8_t npFlags = 0u;
                if (Core::SafeRead(np + 0x2Cu, npFlags) && (npFlags & 0x01u) != 0u) {
                    outLocalNp = np;
                    break;
                }
            }
            if (outLocalNp == 0u) {
                outLocalNp = firstNp;
            }
        }
        Core::SafeRead(outRulesMgr + Game::NetRulesOff::kLocalTeam, outLocalTeam);
        if (outLocalTeam == 0 && outLocalNp) {
            uint8_t teamByte = 0;
            Core::SafeRead(outLocalNp + 0xB4, teamByte);
            outLocalTeam = teamByte;
        }
    }
    if (outLocalTeam == 0) {
        const uint32_t localEnt = aiBase ? FindLocalPlayerEntity(aiBase) : 0u;
        if (localEnt) {
            Core::SafeRead(localEnt + Game::PlayerOff::kTeam, outLocalTeam);
        }
    }
    if (outLocalTeam == 0) outLocalTeam = 2u;
    outEnemyTeam = (outLocalTeam == 2u) ? 1u : 2u;
}

void ReadMatchHostAuthority(uintptr_t aiBase, bool& outIsOnline, bool& outIsMatchHost, uint16_t& outNetFlags) noexcept {
    outIsOnline = false;
    outIsMatchHost = true;
    outNetFlags = 0u;
    if (!aiBase) return;
    const uint32_t netMgr = ReadAiSingleton(aiBase, Game::AiRva::kAiNetworkManagerPtr);
    if (!netMgr) return;
    uint16_t flags = 0u;
    if (!Core::SafeRead(netMgr + Game::AiNetMgrOff::kFlags9E, flags)) return;
    outNetFlags = flags;
    outIsOnline = (flags & 0x0010u) != 0u;
    outIsMatchHost = !outIsOnline || ((flags & 0x0020u) != 0u);
}

bool IsPassiveClientModeNow() noexcept {
    if (g_onlineSessionClientSide.load(std::memory_order_acquire)) {
        return true;
    }
    Core::AiClassRef ai;
    if (ai) {
        bool isOnline = false, isMatchHost = true;
        uint16_t netFlags = 0u;
        ReadMatchHostAuthority(ai.Base(), isOnline, isMatchHost, netFlags);
        if (isOnline && !isMatchHost) {
            return true;
        }
    }
    return false;
}

void ExecuteOneClickBotStep1(uint32_t explicitTeam = 0u, uint8_t explicitClass = 0u, bool useMapSpawn = false,
                             uint8_t lobbySubIdx = 0u, uint32_t lobbyUid = 0u) {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("EXP_F6", "Aborted: AICLASS_PC_F.dll not loaded.");
        Core::Logger::Flush();
        return;
    }
    const uintptr_t aiBase = ai.Base();
    uint32_t localTeam = 0, enemyTeam = 0, rulesMgr = 0, localNp = 0;
    ResolveLocalAndEnemyTeams(aiBase, localTeam, enemyTeam, rulesMgr, localNp);
    if (!rulesMgr) {
        Core::Logger::Log("EXP_F6", "Aborted: cNetRulesManager is null.");
        Core::Logger::Flush();
        return;
    }

    bool isOnline = false, isMatchHost = true;
    uint16_t netFlags = 0u;
    ReadMatchHostAuthority(aiBase, isOnline, isMatchHost, netFlags);
    if (isOnline && !isMatchHost) {
        Core::Logger::Log("EXP_F6", "Aborted: not Match Host (netFlags=0x%04X, bit 0x20=0).", netFlags);
        Core::Logger::Flush();
        return;
    }

    if (!EnsureNetPlayerVf18HookInstalled() || !EnsurePlayerVf18HookInstalled() || !EnsurePlayerVf19HookInstalled()) {
        Core::Logger::Log("EXP_F6", "Aborted: failed to install cNetPlayer/Player vf[18]/vf[19] hooks.");
        Core::Logger::Flush();
        return;
    }
    if (!EnsurePlayerReplHooksInstalled()) {
        Core::Logger::Log("EXP_F6", "Warning: failed to install one or more AI_EntityPlayer replication hooks.");
        Core::Logger::Flush();
    }
    EnsurePlayerLoadoutHookInstalled();
    EnsureRosterHooksInstalled();
    EnsureDamageHookInstalled();

    ResetBotRegistryIfMatchChanged(rulesMgr);
    g_localNetPlayer.store(localNp, std::memory_order_release);

    const uint32_t targetTeam = (explicitTeam != 0u) ? explicitTeam : enemyTeam;
    const uint8_t targetClass = (explicitClass <= 2u) ? explicitClass : 0u;
    const uint32_t peerId = 0xFFu;
    const uintptr_t fnAddr = aiBase + Game::AiRva::kNetRulesOnPlayerJoined;

    Core::Logger::Log("EXP_F6", "=== OneClickBot Step 1 (tid=%lu): team=%u (localTeam=%u) cls=%u(%s) mapSpawn=%d lobbySub=%u uid=0x%X netFlags=0x%04X matchHost=%d ===",
                      GetCurrentThreadId(), targetTeam, localTeam,
                      static_cast<uint32_t>(targetClass), ClassTagAscii(targetClass), useMapSpawn ? 1 : 0,
                      static_cast<unsigned>(lobbySubIdx), lobbyUid,
                      static_cast<unsigned>(netFlags), isMatchHost ? 1 : 0);

    g_netPlayerTargetTeam.store(targetTeam, std::memory_order_release);
    g_netPlayerTargetClass.store(targetClass, std::memory_order_release);
    g_netPlayerTargetUid.store(lobbyUid, std::memory_order_release);
    g_netPlayerTargetLobbySubIdx.store(lobbySubIdx, std::memory_order_release);
    g_botTargetTeam.store(targetTeam, std::memory_order_release);
    g_botTargetClass.store(targetClass, std::memory_order_release);
    g_botTargetUseMapSpawn.store(useMapSpawn, std::memory_order_release);
    g_spawningNetPlayerArmed.store(true, std::memory_order_release);
    g_autoSpawnBodyAfterNetPlayer.store(true, std::memory_order_release);
    g_inflightStartMs = GetTickCount64();

    uint32_t excCode = 0;
    uintptr_t excAddr = 0;
    const bool ok = SehCallOnPlayerJoined(fnAddr, reinterpret_cast<void*>(rulesMgr), peerId, &excCode, &excAddr);
    if (!ok) {
        g_spawningNetPlayerArmed.store(false, std::memory_order_release);
        g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
    }

    std::string excStr = FormatExcInfo(excCode, excAddr, aiBase);
    Core::Logger::Log("EXP_F6", "Step 1 result: ok=%d %s", ok ? 1 : 0, excStr.c_str());
    Core::Logger::Flush();
}

bool IsBotRecordDead(const BotRecord& r) noexcept {
    if (!r.netPlayer) return false;
    if (r.entity == 0) return true;
    float hp2 = 0.0f;
    uint16_t hFlags = 0;
    if (!Core::SafeRead(r.entity + Game::PlayerOff::kHealth2, hp2) ||
        !Core::SafeRead(r.entity + Game::PlayerOff::kHealthFlags, hFlags) ||
        hp2 <= 0.0f || (hFlags & 0x02u) == 0u) {
        return true;
    }
    return false;
}

void ExecuteRespawnBotByIdxOnMainThread(int targetIdx, bool useMapSpawn) {
    Core::AiClassRef ai;
    if (!ai) return;
    const uintptr_t aiBase = ai.Base();
    const uint32_t rulesMgr = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
    ResetBotRegistryIfMatchChanged(rulesMgr);

    const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    if (targetIdx < 0 || static_cast<uint32_t>(targetIdx) >= cnt) return;

    BotRecord& rec = g_bots[targetIdx];
    rec.respawnQueued = false;
    rec.deadSinceMs = 0;
    if (!rec.netPlayer || !IsBotRecordDead(rec)) {
        return;
    }

    Core::Logger::Log("EXP_F7", "Respawning dead Bot[%d] cls=%u(%s) team=%u uid=0x%08X netP=0x%08X (old ent=0x%08X) mapSpawn=%d...",
                      targetIdx + 1, static_cast<uint32_t>(rec.classId), ClassTagAscii(rec.classId),
                      rec.team, rec.userId,
                      static_cast<uint32_t>(rec.netPlayer),
                      static_cast<uint32_t>(rec.entity),
                      useMapSpawn ? 1 : 0);
    Core::Logger::Flush();

    EnsurePlayerLoadoutHookInstalled();
    EnsureRosterHooksInstalled();
    EnsureDamageHookInstalled();

    *reinterpret_cast<uint8_t*>(rec.netPlayer + Game::NetPlayerOff::kLoadoutReady0) = 1u;
    *reinterpret_cast<uint8_t*>(rec.netPlayer + Game::NetPlayerOff::kLoadoutReady1) = 1u;
    *reinterpret_cast<uint8_t*>(rec.netPlayer + Game::NetPlayerOff::kLoadoutReady2) = 1u;
    *reinterpret_cast<uint8_t*>(rec.netPlayer + 0xB5) = (rec.classId <= 2u) ? rec.classId : 0u;

    const uint8_t savedBodyElem = rec.bodyElemIdx;
    const uint8_t savedBodySpec = rec.bodySpecId;
    const uint8_t savedHeadElem = rec.headElemIdx;
    const uint8_t savedHeadVar  = rec.headVariantId;

    CleanupDeadBotCorpseAndDropsOnMainThread(aiBase, rec, targetIdx);

    rec.wpnLogged = false;
    rec.armedLogged = false;
    rec.vf19Logged = false;
    g_pendingNetPlayerForBody.store(rec.netPlayer, std::memory_order_release);
    ExecuteSpawnBodyOnMainThread(rec.team, rec.classId, useMapSpawn,
                                 savedBodyElem, savedBodySpec, savedHeadElem, savedHeadVar, targetIdx);
    AutoTest::OnBotRespawn(static_cast<size_t>(targetIdx));
}

bool SehWriteU32(uintptr_t addr, uint32_t val) noexcept {
    if (!Core::IsReadableMemory(reinterpret_cast<const void*>(addr), sizeof(uint32_t))) {
        return false;
    }
    __try {
        *reinterpret_cast<uint32_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        DWORD oldProt = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint32_t), PAGE_READWRITE, &oldProt)) {
            return false;
        }
        *reinterpret_cast<uint32_t*>(addr) = val;
        DWORD dummy = 0;
        VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint32_t), oldProt, &dummy);
        return true;
    }
}

bool SehWriteU8(uintptr_t addr, uint8_t val) noexcept {
    if (!Core::IsReadableMemory(reinterpret_cast<const void*>(addr), sizeof(uint8_t))) {
        return false;
    }
    __try {
        *reinterpret_cast<uint8_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        DWORD oldProt = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint8_t), PAGE_READWRITE, &oldProt)) {
            return false;
        }
        *reinterpret_cast<uint8_t*>(addr) = val;
        DWORD dummy = 0;
        VirtualProtect(reinterpret_cast<void*>(addr), sizeof(uint8_t), oldProt, &dummy);
        return true;
    }
}

void TickHostedLobbyAutoStart(uintptr_t exeBase) noexcept {
    if (!exeBase) {
        g_lobbyInHosted.store(false, std::memory_order_release);
        return;
    }
    const uintptr_t relDelta = exeBase - Game::Dx11Va::kPreferredBase;
    if (g_lobbySignatureOk < 0) {
        uint8_t sig[14]{};
        const uintptr_t sigAddr = relDelta + Game::Dx11Va::kLobbyGetterKnownAt;
        const uintptr_t expectedModeGlobal = relDelta + Game::Dx11Va::kNetModeObjPtr;
        bool ok = false;
        if (Core::SafeReadBytes(sigAddr, sig, sizeof(sig))) {
            const uint32_t opGlobal = *reinterpret_cast<const uint32_t*>(&sig[2]);
            ok = (sig[0] == 0x8Bu && sig[1] == 0x0Du && opGlobal == static_cast<uint32_t>(expectedModeGlobal) &&
                  sig[6] == 0x8Bu && sig[7] == 0x01u && sig[8] == 0x8Bu && sig[9] == 0x90u &&
                  sig[10] == 0x8Cu && sig[11] == 0x00u && sig[12] == 0x00u && sig[13] == 0x00u);
        }
        g_lobbySignatureOk = ok ? 1 : 0;
        if (!ok) {
            Core::Logger::Log("LOBBY", "DX11 lobby signature mismatch at 0x%08X; hosted lobby auto-start disabled.",
                              static_cast<uint32_t>(sigAddr));
            Core::Logger::Flush();
        }
    }
    if (g_lobbySignatureOk != 1) {
        g_lobbyInHosted.store(false, std::memory_order_release);
        return;
    }

    if (!g_onlineModeUpdateHookActive.load(std::memory_order_acquire) ||
        !g_onlineModeIsLocalHookActive.load(std::memory_order_acquire) ||
        !g_onlineModeGetSlotsHookActive.load(std::memory_order_acquire) ||
        !g_onlineModeElectHostHookActive.load(std::memory_order_acquire)) {
        EnsureOnlineModeUpdateHookInstalled();
    }

    uintptr_t modeObj = 0;
    const uintptr_t modePtrAddr = relDelta + Game::Dx11Va::kNetModeObjPtr;
    const uintptr_t onlineVtAddr = relDelta + Game::Dx11Va::kOnlineModeVtable;
    if (!Core::SafeRead(modePtrAddr, modeObj) || !modeObj) {
        g_onlineSessionClientSide.store(false, std::memory_order_release);
        g_lobbyInHosted.store(false, std::memory_order_release);
        g_lobbyObjTracked = 0;
        g_lobbyOrigMin = 0;
        g_lobbyLastLoggedMin = 0;
        g_lobbyWeLowered = false;
        return;
    }

    uintptr_t vt = 0;
    uint8_t recSize = 0, inMatch = 1, isHost = 0;
    if (!Core::SafeRead(modeObj, vt) || vt != onlineVtAddr ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kRecordSize, recSize) ||
        recSize != Game::OnlineLobbyOff::kRecordExpectedSize ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kInMatch, inMatch) ||
        !Core::SafeRead(modeObj + Game::OnlineLobbyOff::kIsHost, isHost)) {
        g_onlineSessionClientSide.store(false, std::memory_order_release);
        g_lobbyInHosted.store(false, std::memory_order_release);
        g_lobbyObjTracked = 0;
        g_lobbyOrigMin = 0;
        g_lobbyLastLoggedMin = 0;
        g_lobbyWeLowered = false;
        return;
    }

    g_onlineSessionClientSide.store(isHost == 0u, std::memory_order_release);

    const uintptr_t recBase = modeObj + Game::OnlineLobbyOff::kRecord;
    uint8_t started = 1, kind = 0, curMin = 0, curMax = 0;
    if (!Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecStarted, started) ||
        !Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecKind, kind) ||
        !Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecMinPlayers, curMin) ||
        !Core::SafeRead(recBase + Game::OnlineLobbyOff::kRecMaxPlayers, curMax) ||
        inMatch != 0u || started != 0u || isHost == 0u) {
        g_lobbyInHosted.store(false, std::memory_order_release);
        g_lobbyObjTracked = 0;
        g_lobbyOrigMin = 0;
        g_lobbyLastLoggedMin = 0;
        g_lobbyWeLowered = false;
        return;
    }

    if (g_lobbyObjTracked != modeObj) {
        g_lobbyObjTracked = modeObj;
        g_lobbyOrigMin = curMin;
        g_lobbyLastLoggedMin = 0;
        g_lobbyWeLowered = false;
    } else if (curMin > g_lobbyOrigMin) {
        g_lobbyOrigMin = curMin;
    }

    g_lobbyKind.store(kind, std::memory_order_release);
    g_lobbyMin.store(curMin, std::memory_order_release);
    g_lobbyMax.store(curMax, std::memory_order_release);
    {
        uint32_t sessCnt = 0u;
        if (Core::SafeRead(modeObj + Game::OnlineLobbyOff::kSessionPlayerCount, sessCnt)) {
            if (sessCnt > Game::OnlineLobbyOff::kMaxSessionSlots) {
                sessCnt = static_cast<uint32_t>(Game::OnlineLobbyOff::kMaxSessionSlots);
            }
            g_lobbySessionCount.store(static_cast<int>(sessCnt), std::memory_order_release);
        }
    }
    g_lobbyInHosted.store(true, std::memory_order_release);
    if (!g_rosterHooksActive.load(std::memory_order_acquire)) {
        EnsureRosterHooksInstalled();
    }

    if (kind == 1u || kind == 5u) {
        const int totalPlanned = g_plannedEnemyBots.load(std::memory_order_acquire) +
                                 g_plannedAllyBots.load(std::memory_order_acquire);
        if (g_cfg.autoLowerLobbyMinPlayers && totalPlanned > 0 && g_lobbyOrigMin > 0u) {
            const uint8_t desiredMin = static_cast<uint8_t>((std::max)(1, static_cast<int>(g_lobbyOrigMin) - totalPlanned));
            if (curMin != desiredMin && SehWriteU8(recBase + Game::OnlineLobbyOff::kRecMinPlayers, desiredMin)) {
                g_lobbyMin.store(desiredMin, std::memory_order_release);
                g_lobbyWeLowered = true;
                if (desiredMin != g_lobbyLastLoggedMin) {
                    g_lobbyLastLoggedMin = desiredMin;
                    Core::Logger::Log("LOBBY", "Lowered hosted lobby min players %u -> %u (kind=%u plannedBots=%d origMin=%u max=%u)",
                                      static_cast<unsigned>(curMin), static_cast<unsigned>(desiredMin),
                                      static_cast<unsigned>(kind), totalPlanned,
                                      static_cast<unsigned>(g_lobbyOrigMin), static_cast<unsigned>(curMax));
                    Core::Logger::Flush();
                }
            }
        } else if (g_lobbyWeLowered && g_lobbyOrigMin > 0u && curMin != g_lobbyOrigMin) {
            if (SehWriteU8(recBase + Game::OnlineLobbyOff::kRecMinPlayers, g_lobbyOrigMin)) {
                g_lobbyMin.store(g_lobbyOrigMin, std::memory_order_release);
                g_lobbyWeLowered = false;
                g_lobbyLastLoggedMin = 0;
            }
        }
    }
}

void DisableHostKickersForBots(uintptr_t aiBase, uint32_t rulesMgr) noexcept {
    if (!aiBase) return;
    uint32_t pingKick = 0;
    if (Core::SafeRead(aiBase + Game::AiRva::kEnablePingHostKicker, pingKick) && pingKick != 0u) {
        if (SehWriteU32(aiBase + Game::AiRva::kEnablePingHostKicker, 0u)) {
            Core::Logger::Log("NET_GUARD", "Disabled Adversarial\\EnablePingHostKicker (%u -> 0) to prevent 30s multi-bot host disconnect.",
                              pingKick);
            Core::Logger::Flush();
        }
    }
    uint32_t maxIdle = 0;
    if (Core::SafeRead(aiBase + Game::AiRva::kMaxIdleTime, maxIdle) && maxIdle != 0u) {
        if (SehWriteU32(aiBase + Game::AiRva::kMaxIdleTime, 0u)) {
            Core::Logger::Log("NET_GUARD", "Disabled Adversarial\\MaxIdleTime (%u -> 0).", maxIdle);
            Core::Logger::Flush();
        }
    }
    if (rulesMgr != 0u) {
        uint32_t mgrIdle = 0;
        if (Core::SafeRead(rulesMgr + Game::NetRulesOff::kMaxIdleTimeVal, mgrIdle) && mgrIdle != 0u) {
            SehWriteU32(rulesMgr + Game::NetRulesOff::kMaxIdleTimeVal, 0u);
        }
    }
    uint32_t emptyTeamSec = 0;
    if (Core::SafeRead(aiBase + Game::AiRva::kInitialEmptyTeamAllowedTime, emptyTeamSec) && emptyTeamSec < 120u) {
        if (SehWriteU32(aiBase + Game::AiRva::kInitialEmptyTeamAllowedTime, 120u)) {
            Core::Logger::Log("NET_GUARD", "Raised Adversarial\\GameMode\\Initial Empty Team Allowed Time (%u -> 120s) to prevent instant forfeit before Bots deploy.",
                              emptyTeamSec);
            Core::Logger::Flush();
        }
    }
}

void HandleHotkeysAndSpawnQueueOnMainThread(uintptr_t aiBase) {
    if (!aiBase) return;
    const ULONGLONG nowMs = GetTickCount64();

    // Watchdog in case any in-flight spawn failed silently
    if (g_inflightStartMs != 0 && (nowMs - g_inflightStartMs) >= 2500ull) {
        g_spawningNetPlayerArmed.store(false, std::memory_order_release);
        g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
        g_spawningBotArmed.store(false, std::memory_order_release);
        g_pendingBotGao.store(0, std::memory_order_release);
        g_inflightStartMs = 0;
    }

    uint32_t localTeam = 0, enemyTeam = 0, rulesMgr = 0, localNp = 0;
    ResolveLocalAndEnemyTeams(aiBase, localTeam, enemyTeam, rulesMgr, localNp);

    uint32_t matchState = 0;
    if (rulesMgr != 0u) {
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchState, matchState);
    }

    // Always-on match lifecycle reset (independent of F10 LiveMonitor)
    if ((g_tickLastRulesMgr != 0u && rulesMgr != g_tickLastRulesMgr) ||
        (g_tickLastMatchState != 0u && matchState == 0u)) {
        g_autoDeployedForRulesMgr = 0u;
        g_matchReadySinceMs = 0ull;
        const bool hadState = (g_botCount.load(std::memory_order_acquire) > 0u) ||
                              (g_lastPlayerParentGao.load(std::memory_order_acquire) != 0u) ||
                              (g_localNetPlayer.load(std::memory_order_acquire) != 0u);
        g_spawningBotArmed.store(false, std::memory_order_release);
        g_pendingBotGao.store(0, std::memory_order_release);
        g_spawningNetPlayerArmed.store(false, std::memory_order_release);
        g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
        g_pendingNetPlayerForBody.store(0, std::memory_order_release);
        g_pendingCmd.store(0, std::memory_order_release);
        g_localPlayerEnt.store(0, std::memory_order_release);
        g_localNetPlayer.store(0, std::memory_order_release);
        g_lastSpawnedBotEnt.store(0, std::memory_order_release);
        g_lastSpawnedBotGao.store(0, std::memory_order_release);
        g_lastPlayerParentGao.store(0, std::memory_order_release);
        BotController::ResetCoverRecorder();
        g_objRec.Reset();
        g_totalDropsPurged = 0;
        g_dropPurgeEvents = 0;
        ClearBotRegistry(static_cast<uintptr_t>(rulesMgr));
        if (hadState) {
            Core::Logger::Log("MATCH", "Lifecycle reset (rules 0x%08X->0x%08X state %u->%u); ready for next match.",
                              g_tickLastRulesMgr, rulesMgr, g_tickLastMatchState, matchState);
            Core::Logger::Flush();
        }
    }
    if ((g_lobbyInjectedBotCount.load(std::memory_order_acquire) > 0 ||
         g_plannedEnemyBots.load(std::memory_order_acquire) > 0 ||
         g_plannedAllyBots.load(std::memory_order_acquire) > 0) &&
        g_autoDeployedForRulesMgr != rulesMgr &&
        matchState != g_tickLastMatchState) {
        Core::Logger::Log("PREP_ROSTER", "Match state transition %u -> %u (rules=0x%08X, lobbyBots=%d, planned E=%d A=%d)",
                          g_tickLastMatchState, matchState, rulesMgr,
                          g_lobbyInjectedBotCount.load(std::memory_order_acquire),
                          g_plannedEnemyBots.load(std::memory_order_acquire),
                          g_plannedAllyBots.load(std::memory_order_acquire));
        Core::Logger::Flush();
    }
    g_tickLastRulesMgr = rulesMgr;
    g_tickLastMatchState = matchState;

    if (g_botCount.load(std::memory_order_acquire) > 0u ||
        g_lobbyInjectedBotCount.load(std::memory_order_acquire) > 0 ||
        g_plannedEnemyBots.load(std::memory_order_acquire) > 0 ||
        g_plannedAllyBots.load(std::memory_order_acquire) > 0) {
        DisableHostKickersForBots(aiBase, rulesMgr);
    }

    if (rulesMgr != 0u && matchState == 7u) {
        PurgeDroppedWeaponsOnMainThread(aiBase, nowMs);
    }

    bool matchIsOnline = false;
    bool matchIsHostAuth = true;
    uint16_t matchNetFlags = 0u;
    ReadMatchHostAuthority(aiBase, matchIsOnline, matchIsHostAuth, matchNetFlags);

    if (rulesMgr != 0u) {
        EnforcePermanentSecondarySpawns(aiBase, rulesMgr, matchState, matchIsOnline, matchIsHostAuth, nowMs);
    }

    // 1. Auto-deploy Menu/Lobby planned roster once when entering active match (after settle delay)
    if (rulesMgr != 0u && matchState == 7u && g_autoDeployedForRulesMgr != rulesMgr) {
        const uint32_t liveLocalEnt = FindLocalPlayerEntity(aiBase);
        uint32_t localFsm = 0u;
        if (liveLocalEnt != 0u) {
            Core::SafeRead(liveLocalEnt + Game::PlayerOff::kWeaponFsmState, localFsm);
        }
        if (liveLocalEnt != 0u && localFsm >= 6u) {
            if (g_matchReadySinceMs == 0ull) {
                g_matchReadySinceMs = nowMs;
            }
            const ULONGLONG deployDelayMs = g_lobbyHasRemoteHuman.load(std::memory_order_acquire) ? 1500ull : 300ull;
            if ((nowMs - g_matchReadySinceMs) >= deployDelayMs) {
                g_autoDeployedForRulesMgr = rulesMgr;
                if (matchIsOnline && !matchIsHostAuth) {
                    Core::Logger::Log(
                        "PREP_ROSTER",
                        "Passive Client mode (netFlags=0x%04X, isMatchHost=0): skipping local bot deploy; Host controls bots.",
                        static_cast<unsigned>(matchNetFlags));
                    Core::Logger::Flush();
                } else {
                    if (g_cfg.botAiAutoStart && !BotController::IsEnabled()) {
                        BotController::SetEnabled(true);
                    }

                bool deployedFromSession = false;
                if (g_lobbyOnlineHostActive.load(std::memory_order_acquire)) {
                    LobbySessionBot enemyTodos[kMaxLobbyBotSubIdx]{};
                    LobbySessionBot allyTodos[kMaxLobbyBotSubIdx]{};
                    size_t eCnt = 0u, aCnt = 0u;
                    for (uint8_t s = 1u; s <= kMaxLobbyBotSubIdx; ++s) {
                        if (g_lobbyBots[s].active && !g_lobbyBots[s].spawnedInMatch) {
                            if (g_lobbyBots[s].team != localTeam) {
                                enemyTodos[eCnt++] = g_lobbyBots[s];
                            } else {
                                allyTodos[aCnt++] = g_lobbyBots[s];
                            }
                        }
                    }
                    const size_t todoCnt = eCnt + aCnt;
                    if (todoCnt > 0u) {
                        deployedFromSession = true;
                        DisableHostKickersForBots(aiBase, rulesMgr);
                        ResetBotRegistryIfMatchChanged(rulesMgr);
                        uint32_t qE = 0u, qA = 0u;
                        std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
                        size_t ei = 0u, aiIdx = 0u;
                        while ((ei < eCnt || aiIdx < aCnt) && g_spawnQueue.size() < 32u) {
                            if (ei < eCnt && g_spawnQueue.size() < 32u) {
                                SpawnJob job{};
                                job.type = SpawnJobType::NewBot;
                                job.team = enemyTodos[ei].team;
                                job.classId = enemyTodos[ei].classId;
                                job.useMapSpawn = g_cfg.useMapSpawnPoints;
                                job.lobbySubIdx = enemyTodos[ei].subIdx;
                                job.lobbyUid = enemyTodos[ei].uid;
                                g_spawnQueue.push_back(job);
                                ++ei;
                                ++qE;
                            }
                            if (aiIdx < aCnt && g_spawnQueue.size() < 32u) {
                                SpawnJob job{};
                                job.type = SpawnJobType::NewBot;
                                job.team = allyTodos[aiIdx].team;
                                job.classId = allyTodos[aiIdx].classId;
                                job.useMapSpawn = g_cfg.useMapSpawnPoints;
                                job.lobbySubIdx = allyTodos[aiIdx].subIdx;
                                job.lobbyUid = allyTodos[aiIdx].uid;
                                g_spawnQueue.push_back(job);
                                ++aiIdx;
                                ++qA;
                            }
                        }
                        if (qE > 0u || qA > 0u) {
                            wchar_t toastBuf[128]{};
                            std::swprintf(toastBuf, 128,
                                          IsUiZh() ? L"开局自动部署大厅 Bot: 敌方 +%u / 友方 +%u"
                                                   : L"Match Start: Deployed Lobby Bots (E:+%u / A:+%u)",
                                          qE, qA);
                            BotOverlay::ShowToast(toastBuf, 3800u);
                            Core::Logger::Log("PREP_ROSTER", "Auto-deployed %zu hosted lobby session bot(s): A=+%u E=+%u",
                                              todoCnt, qA, qE);
                            Core::Logger::Flush();
                        }
                    }
                }

                const int planE = g_plannedEnemyBots.load(std::memory_order_acquire);
                const int planA = g_plannedAllyBots.load(std::memory_order_acquire);
                const bool useAutoTestRoster =
                    !deployedFromSession && (planE == 0 && planA == 0) &&
                    AutoTest::IsEnabled() && g_cfg.autoTestAutoDeploy &&
                    (g_cfg.autoTestEnemyBots > 0u || g_cfg.autoTestAllyBots > 0u);
                const int effPlanE = useAutoTestRoster ? static_cast<int>(g_cfg.autoTestEnemyBots) : planE;
                const int effPlanA = useAutoTestRoster ? static_cast<int>(g_cfg.autoTestAllyBots) : planA;
                if (!deployedFromSession && (effPlanE > 0 || effPlanA > 0)) {
                    DisableHostKickersForBots(aiBase, rulesMgr);
                    ResetBotRegistryIfMatchChanged(rulesMgr);
                    const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
                    uint32_t curEnemies = 0, curAllies = 0;
                    for (uint32_t i = 0; i < cnt; ++i) {
                        if (g_bots[i].team == localTeam) ++curAllies;
                        else ++curEnemies;
                    }
                    std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
                    for (const auto& j : g_spawnQueue) {
                        if (j.type == SpawnJobType::NewBot) {
                            if (j.team == localTeam) ++curAllies;
                            else ++curEnemies;
                        }
                    }
                    const uint32_t targetE = static_cast<uint32_t>(effPlanE);
                    const uint32_t targetA = static_cast<uint32_t>(effPlanA);
                    const uint32_t needE = (targetE > curEnemies) ? (targetE - curEnemies) : 0u;
                    const uint32_t needA = (targetA > curAllies) ? (targetA - curAllies) : 0u;
                    const uint32_t totalAfter = curEnemies + curAllies;
                    uint32_t room = (kMaxBots > totalAfter) ? static_cast<uint32_t>(kMaxBots - totalAfter) : 0u;
                    uint32_t qE = 0, qA = 0;
                    while ((qE < needE || qA < needA) && room > 0 && g_spawnQueue.size() < 32u) {
                        if (qE < needE && room > 0) {
                            SpawnJob job{};
                            job.type = SpawnJobType::NewBot;
                            job.team = enemyTeam;
                            job.classId = static_cast<uint8_t>((curEnemies + qE) % 3u);
                            job.useMapSpawn = g_cfg.useMapSpawnPoints;
                            g_spawnQueue.push_back(job);
                            ++qE;
                            --room;
                        }
                        if (qA < needA && room > 0 && g_spawnQueue.size() < 32u) {
                            SpawnJob job{};
                            job.type = SpawnJobType::NewBot;
                            job.team = localTeam;
                            job.classId = static_cast<uint8_t>((curAllies + qA) % 3u);
                            job.useMapSpawn = g_cfg.useMapSpawnPoints;
                            g_spawnQueue.push_back(job);
                            ++qA;
                            --room;
                        }
                    }
                    if (qE > 0u || qA > 0u) {
                        wchar_t toastBuf[128]{};
                        std::swprintf(toastBuf, 128,
                                      IsUiZh() ? L"开局自动部署预配阵容: 敌方 +%u / 友方 +%u"
                                               : L"Match Start: Deployed Planned Bots (E:+%u / A:+%u)",
                                      qE, qA);
                        BotOverlay::ShowToast(toastBuf, 3800u);
                        Core::Logger::Log("PREP_ROSTER", "Auto-deployed planned match roster: A=+%u E=+%u (plan A=%d E=%d)",
                                          qA, qE, planA, planE);
                        Core::Logger::Flush();
                    }
                }
                }
            }
        }
    } else if (matchState != 7u) {
        g_matchReadySinceMs = 0ull;
    }

    // 1b. Handle F12: One-Click Full 6v6 Match Fill (up to cfg.matchEnemyBots enemies + cfg.matchAllyBots allies)
    if (g_pendingFill6v6Req.exchange(false, std::memory_order_acq_rel)) {
        const uint32_t liveLocalEnt = FindLocalPlayerEntity(aiBase);
        uint32_t localFsm = 0u;
        if (liveLocalEnt != 0u) {
            Core::SafeRead(liveLocalEnt + Game::PlayerOff::kWeaponFsmState, localFsm);
        }
        if (matchIsOnline && !matchIsHostAuth) {
            BotOverlay::ShowToast(IsUiZh() ? L"客机被动模式: 请在主机端操作 Bot"
                                           : L"Client Passive Mode: Control Bots from Host",
                                  3000u);
            Core::Logger::Log("MATCH_6V6", "F12 ignored on passive Client (netFlags=0x%04X, isMatchHost=0).",
                              static_cast<unsigned>(matchNetFlags));
            Core::Logger::Flush();
        } else if (rulesMgr == 0u || liveLocalEnt == 0u || matchState != 7u || localFsm < 6u) {
            Core::Logger::Log("MATCH_6V6", "F12 ignored: match not fully active yet (rules=0x%08X state=%u localEnt=0x%08X localFsm=%u). Wait until you have spawned in-game with weapons ready.",
                              rulesMgr, matchState, liveLocalEnt, localFsm);
            Core::Logger::Flush();
        } else {
            if (g_cfg.botAiAutoStart && !BotController::IsEnabled()) {
                BotController::SetEnabled(true);
                Core::Logger::Log("BOT_AI", "Auto-enabled BotAI on F12/F6 spawn.");
            }
            DisableHostKickersForBots(aiBase, rulesMgr);
            ResetBotRegistryIfMatchChanged(rulesMgr);
            const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
            uint32_t curEnemies = 0, curAllies = 0;
            for (uint32_t i = 0; i < cnt; ++i) {
                if (g_bots[i].team == localTeam) ++curAllies;
                else ++curEnemies;
            }

            std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
            for (const auto& j : g_spawnQueue) {
                if (j.type == SpawnJobType::NewBot) {
                    if (j.team == localTeam) ++curAllies;
                    else ++curEnemies;
                }
            }

            const uint32_t needEnemies = (g_cfg.matchEnemyBots > curEnemies) ? (g_cfg.matchEnemyBots - curEnemies) : 0u;
            const uint32_t needAllies  = (g_cfg.matchAllyBots > curAllies) ? (g_cfg.matchAllyBots - curAllies) : 0u;
            const uint32_t totalAfter = curEnemies + curAllies;
            uint32_t room = (kMaxBots > totalAfter) ? static_cast<uint32_t>(kMaxBots - totalAfter) : 0u;

            uint32_t qE = 0, qA = 0;
            while ((qE < needEnemies || qA < needAllies) && room > 0 && g_spawnQueue.size() < 32u) {
                if (qA < needAllies && room > 0) {
                    SpawnJob job{};
                    job.type = SpawnJobType::NewBot;
                    job.team = localTeam;
                    job.classId = static_cast<uint8_t>((curAllies + qA) % 3u);
                    job.useMapSpawn = g_cfg.useMapSpawnPoints;
                    g_spawnQueue.push_back(job);
                    ++qA;
                    --room;
                }
                if (qE < needEnemies && room > 0) {
                    SpawnJob job{};
                    job.type = SpawnJobType::NewBot;
                    job.team = enemyTeam;
                    job.classId = static_cast<uint8_t>((curEnemies + qE) % 3u);
                    job.useMapSpawn = g_cfg.useMapSpawnPoints;
                    g_spawnQueue.push_back(job);
                    ++qE;
                    --room;
                }
            }
            Core::Logger::Log("MATCH_6V6", "F12 Fill 6v6: localTeam=%u enemyTeam=%u existing=(A=%u,E=%u) queued=(A=%u,E=%u)",
                              localTeam, enemyTeam, curAllies, curEnemies, qA, qE);
            Core::Logger::Flush();
        }
    }

    // 1c. AutoTest Scenario 2: mid-match asymmetric flip after Team A first terminal hack starts running
    if (matchState == 7u && rulesMgr != 0u && AutoTest::IsEnabled()) {
        const uint32_t flipLocalEnt = FindLocalPlayerEntity(aiBase);
        uint32_t flipLocalFsm = 0u;
        if (flipLocalEnt != 0u) {
            Core::SafeRead(flipLocalEnt + Game::PlayerOff::kWeaponFsmState, flipLocalFsm);
        }
        if (flipLocalEnt != 0u && flipLocalFsm >= 6u && AutoTest::ShouldTriggerScenario2Flip(localTeam)) {
            const uint32_t cntFlip = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
            uint32_t keptA = 0u;
            uint32_t kickedA = 0u;
            for (uint32_t i = 0; i < cntFlip; ++i) {
                BotRecord& r = g_bots[i];
                if (r.team != localTeam || r.kicked) continue;
                if (keptA == 0u && r.entity != 0u) {
                    ++keptA;
                    continue;
                }
                if (kickedA < 4u) {
                    BotController::PrepareBotRemoval(i, aiBase);
                    CleanupDeadBotCorpseAndDropsOnMainThread(aiBase, r, static_cast<int>(i));
                    r.kicked = true;
                    r.respawnQueued = false;
                    AutoTest::OnBotKicked(i);
                    ++kickedA;
                }
            }
            g_pendingAddEnemyCount.fetch_add(5u, std::memory_order_acq_rel);
            Core::Logger::Log("AUTOTEST",
                              "OBJ_SCENARIO2_FLIP teamA=%u kept=%u kicked=%u addedTeamB=5",
                              localTeam, keptA, kickedA);
            Core::Logger::Flush();
        }
    }

    // 2. Drain F6/UI (+1 Enemy Bot) and F7/UI (+1 Ally Bot) live reinforcement queues
    const uint32_t reqAddE = g_pendingAddEnemyCount.exchange(0u, std::memory_order_acq_rel);
    const uint32_t reqAddA = g_pendingAddAllyCount.exchange(0u, std::memory_order_acq_rel);
    if (reqAddE > 0u || reqAddA > 0u) {
        const uint32_t liveLocalEnt = FindLocalPlayerEntity(aiBase);
        uint32_t localFsm = 0u;
        if (liveLocalEnt != 0u) {
            Core::SafeRead(liveLocalEnt + Game::PlayerOff::kWeaponFsmState, localFsm);
        }
        if (matchIsOnline && !matchIsHostAuth) {
            BotOverlay::ShowToast(IsUiZh() ? L"客机被动模式: 请在主机端操作 Bot"
                                           : L"Client Passive Mode: Control Bots from Host",
                                  3000u);
            Core::Logger::Log("EXP_ADD", "+1 Bot ignored on passive Client (netFlags=0x%04X, isMatchHost=0).",
                              static_cast<unsigned>(matchNetFlags));
            Core::Logger::Flush();
        } else if (rulesMgr == 0u || liveLocalEnt == 0u || matchState != 7u || localFsm < 6u) {
            Core::Logger::Log("EXP_ADD", "+1 Bot ignored on tick: match not fully active yet (rules=0x%08X state=%u localEnt=0x%08X localFsm=%u).",
                              rulesMgr, matchState, liveLocalEnt, localFsm);
            Core::Logger::Flush();
        } else {
            if (g_cfg.botAiAutoStart && !BotController::IsEnabled()) {
                BotController::SetEnabled(true);
                Core::Logger::Log("BOT_AI", "Auto-enabled BotAI on +1 Bot spawn.");
            }
            DisableHostKickersForBots(aiBase, rulesMgr);
            ResetBotRegistryIfMatchChanged(rulesMgr);
            const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
            uint32_t curEnemies = 0, curAllies = 0;
            for (uint32_t i = 0; i < cnt; ++i) {
                if (g_bots[i].team == localTeam) ++curAllies;
                else ++curEnemies;
            }
            std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
            for (const auto& j : g_spawnQueue) {
                if (j.type == SpawnJobType::NewBot) {
                    if (j.team == localTeam) ++curAllies;
                    else ++curEnemies;
                }
            }
            uint32_t room = (kMaxBots > (curEnemies + curAllies)) ? static_cast<uint32_t>(kMaxBots - (curEnemies + curAllies)) : 0u;
            for (uint32_t k = 0; k < reqAddE && room > 0 && g_spawnQueue.size() < 32u; ++k) {
                SpawnJob job{};
                job.type = SpawnJobType::NewBot;
                job.team = enemyTeam;
                job.classId = static_cast<uint8_t>(g_f6ClassCycle.fetch_add(1u, std::memory_order_acq_rel) % 3u);
                job.useMapSpawn = g_cfg.useMapSpawnPoints;
                g_spawnQueue.push_back(job);
                --room;
            }
            for (uint32_t k = 0; k < reqAddA && room > 0 && g_spawnQueue.size() < 32u; ++k) {
                SpawnJob job{};
                job.type = SpawnJobType::NewBot;
                job.team = localTeam;
                job.classId = static_cast<uint8_t>(g_f6ClassCycle.fetch_add(1u, std::memory_order_acq_rel) % 3u);
                job.useMapSpawn = g_cfg.useMapSpawnPoints;
                g_spawnQueue.push_back(job);
                --room;
            }
        }
    }

    // 3. Handle F7: Manual Instant Respawn of all dead Bots
    if (g_pendingRespawnAllReq.exchange(false, std::memory_order_acq_rel)) {
        const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
        uint32_t queuedRespawns = 0;
        std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
        for (uint32_t i = 0; i < cnt && g_spawnQueue.size() < 32u; ++i) {
            if (g_bots[i].kicked) continue;
            if (IsBotRecordDead(g_bots[i]) && !g_bots[i].respawnQueued) {
                g_bots[i].respawnQueued = true;
                SpawnJob job{};
                job.type = SpawnJobType::RespawnBot;
                job.team = g_bots[i].team;
                job.classId = g_bots[i].classId;
                job.useMapSpawn = (cnt > 1u) && g_cfg.useMapSpawnPoints;
                job.respawnBotIdx = static_cast<int>(i);
                g_spawnQueue.push_back(job);
                ++queuedRespawns;
            }
        }
        Core::Logger::Log("EXP_F7", "F7 manual respawn queued %u dead bot(s) (totalBots=%u).", queuedRespawns, cnt);
        Core::Logger::Flush();
    }

    // 4. Periodic Auto-Respawn scan every 500ms during active match (requires local player alive/spawned & matchState != 0)
    if (g_cfg.botAutoRespawn && rulesMgr != 0 && matchState == 7u && (nowMs - g_lastAutoRespawnScanMs >= 500ull)) {
        g_lastAutoRespawnScanMs = nowMs;
        {
            const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
            const ULONGLONG delayMs = static_cast<ULONGLONG>(g_cfg.botAutoRespawnDelaySec * 1000.0f);
            for (uint32_t i = 0; i < cnt; ++i) {
                BotRecord& r = g_bots[i];
                if (r.kicked || !r.netPlayer) continue;
                if (IsBotRecordDead(r)) {
                    if (r.deadSinceMs == 0) {
                        r.deadSinceMs = nowMs;
                        AutoTest::OnBotDeath(i);
                    } else if (!r.respawnQueued && (nowMs - r.deadSinceMs) >= delayMs) {
                        std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
                        if (g_spawnQueue.size() < 32u) {
                            r.respawnQueued = true;
                            SpawnJob job{};
                            job.type = SpawnJobType::RespawnBot;
                            job.team = r.team;
                            job.classId = r.classId;
                            job.useMapSpawn = (cnt > 1u) && g_cfg.useMapSpawnPoints;
                            job.respawnBotIdx = static_cast<int>(i);
                            g_spawnQueue.push_back(job);
                        }
                    }
                } else {
                    if (r.deadSinceMs != 0) {
                        AutoTest::OnBotRespawn(i);
                    }
                    r.deadSinceMs = 0;
                    r.respawnQueued = false;
                }
            }
        }
    }

    // 5. Pop at most one staggered SpawnJob every 220ms when no spawn is mid-flight
    const bool busyInflight =
        g_spawningNetPlayerArmed.load(std::memory_order_acquire) ||
        g_autoSpawnBodyAfterNetPlayer.load(std::memory_order_acquire) ||
        g_spawningBotArmed.load(std::memory_order_acquire) ||
        (g_pendingCmd.load(std::memory_order_acquire) != 0);

    if (!busyInflight && (nowMs - g_lastSpawnStepMs >= 220ull)) {
        SpawnJob nextJob{};
        bool hasJob = false;
        {
            std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
            if (!g_spawnQueue.empty()) {
                nextJob = g_spawnQueue.front();
                g_spawnQueue.pop_front();
                hasJob = true;
            }
        }
        if (hasJob) {
            g_lastSpawnStepMs = nowMs;
            if (nextJob.type == SpawnJobType::NewBot) {
                const bool canInjectMatchSessionSlot =
                    !(g_lobbyHasRemoteHuman.load(std::memory_order_acquire) && !g_cfg.allowLobbyBotsInMultiplayer);
                if (canInjectMatchSessionSlot &&
                    nextJob.lobbySubIdx == 0u &&
                    g_lobbyOnlineHostActive.load(std::memory_order_acquire)) {
                    uintptr_t modeObj = 0u;
                    uint8_t hostPeer = 0u;
                    uint32_t sessCnt = 0u;
                    if (IsHostedOnlineSessionActive(modeObj, hostPeer, sessCnt)) {
                        const int hostSlotIdx = FindHostHumanSlotIdx(modeObj, hostPeer, sessCnt);
                        uint32_t maxCap = 0u;
                        Core::SafeRead(modeObj + Game::OnlineLobbyOff::kMaxPlayersCap, maxCap);
                        const uint32_t effectiveMax = (std::max)(2u, (std::min)(12u, maxCap > 0u ? maxCap : 12u));
                        if (hostSlotIdx >= 0 && sessCnt < effectiveMax) {
                            const uint8_t sub = AllocFreeLobbyBotSubIdx();
                            if (sub != 0u &&
                                AddLobbySessionBotSlot(modeObj, hostSlotIdx, hostPeer, sub,
                                                       static_cast<uint8_t>(nextJob.team), nextJob.classId, true)) {
                                nextJob.lobbySubIdx = sub;
                                nextJob.lobbyUid = g_lobbyBots[sub].uid;
                            }
                        }
                    }
                }
                ExecuteOneClickBotStep1(nextJob.team, nextJob.classId, nextJob.useMapSpawn,
                                        nextJob.lobbySubIdx, nextJob.lobbyUid);
            } else if (nextJob.type == SpawnJobType::RespawnBot) {
                ExecuteRespawnBotByIdxOnMainThread(nextJob.respawnBotIdx, nextJob.useMapSpawn);
            }
        }
    }
}

void __fastcall HookAiNetTick(void* thisPtr, void* /*edx*/) {
    auto orig = reinterpret_cast<AiNetTickFn>(g_origAiNetTick.load(std::memory_order_acquire));
    if (orig) {
        orig(thisPtr);
    }

    const int cmd = g_pendingCmd.exchange(0, std::memory_order_acq_rel);
    if (cmd == 3) {
        const uint32_t team = g_botTargetTeam.load(std::memory_order_acquire);
        const uint8_t cls = g_botTargetClass.load(std::memory_order_acquire);
        const bool useMap = g_botTargetUseMapSpawn.load(std::memory_order_acquire);
        ExecuteSpawnBodyOnMainThread(team, cls, useMap);
        g_inflightStartMs = 0;
    }

    const uintptr_t aiBase = g_aiBaseCached.load(std::memory_order_acquire);
    if (aiBase != 0) {
        HandleHotkeysAndSpawnQueueOnMainThread(aiBase);
    }

    const uint32_t botCnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    AutoTest::OnMainTick(g_tickLastMatchState, g_tickLastRulesMgr, botCnt);
    const bool recOn = BotController::IsCoverRecEnabled();
    if (aiBase != 0 && (botCnt > 0 || recOn)) {
        const uint32_t liveLocalEnt = FindLocalPlayerEntity(aiBase);
        if (liveLocalEnt != 0) {
            g_localPlayerEnt.store(liveLocalEnt, std::memory_order_release);
        }
        if (recOn) {
            const uintptr_t localRecEnt = liveLocalEnt ? static_cast<uintptr_t>(liveLocalEnt) : g_localPlayerEnt.load(std::memory_order_acquire);
            BotController::TickCoverRecorderMainThread(
                aiBase,
                g_isDx11,
                g_exeBase,
                localRecEnt,
                g_cfg);
            const uint32_t rulesMgrRec = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
            uint32_t matchStateRec = 0u;
            if (rulesMgrRec != 0u) {
                Core::SafeRead(rulesMgrRec + Game::NetRulesOff::kMatchState, matchStateRec);
            }
            TickObjectiveRecorderMainThread(
                aiBase,
                localRecEnt,
                rulesMgrRec,
                matchStateRec,
                GetTickCount64());
        }
        if (botCnt > 0) {
            BotController::BotSlotView views[kMaxBots]{};
            for (uint32_t i = 0; i < botCnt; ++i) {
                views[i].userId  = g_bots[i].userId;
                views[i].team    = g_bots[i].team;
                views[i].classId = g_bots[i].classId;
                views[i].entity  = g_bots[i].entity;
                views[i].pGao    = g_bots[i].pGao;
            }
            BotController::TickMainThread(
                aiBase,
                g_isDx11,
                g_exeBase,
                views,
                botCnt,
                liveLocalEnt ? static_cast<uintptr_t>(liveLocalEnt) : g_localPlayerEnt.load(std::memory_order_acquire),
                g_cfg);
        }
    }
}

bool EnsureAiNetTickHookInstalled() {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("TICK", "Cannot hook AI_NetworkManager::vf[14]: AICLASS_PC_F.dll not loaded.");
        Core::Logger::Flush();
        return false;
    }
    const uintptr_t aiBase = ai.Base();
    g_aiBaseCached.store(aiBase, std::memory_order_release);
    const uintptr_t slotAddr = aiBase + Game::AiRva::kAiNetMgrVtable + Game::AiRva::kAiNetTickSlotOff;
    const uintptr_t expectedOrig = aiBase + Game::AiRva::kAiNetTick;
    const uintptr_t hookAddr = reinterpret_cast<uintptr_t>(&HookAiNetTick);

    uintptr_t curSlot = 0;
    if (!Core::SafeRead(slotAddr, curSlot)) {
        Core::Logger::Log("TICK", "Vtable slot unreadable at 0x%08X.", static_cast<uint32_t>(slotAddr));
        Core::Logger::Flush();
        return false;
    }
    if (g_tickHookActive.load(std::memory_order_acquire) && curSlot == hookAddr) {
        return true;
    }
    if (curSlot == hookAddr && g_origAiNetTick.load(std::memory_order_acquire) != 0) {
        g_tickVtableSlot.store(slotAddr, std::memory_order_release);
        g_tickHookActive.store(true, std::memory_order_release);
        return true;
    }
    if (curSlot != expectedOrig) {
        Core::Logger::Log("TICK", "Unexpected AI_NetworkManager::vf[14]=0x%08X (expected 0x%08X); aborting hook.",
                          static_cast<uint32_t>(curSlot), static_cast<uint32_t>(expectedOrig));
        Core::Logger::Flush();
        return false;
    }

    g_origAiNetTick.store(curSlot, std::memory_order_release);
    if (!WritePtrSlot(slotAddr, curSlot, hookAddr)) {
        Core::Logger::Log("TICK", "Failed to patch vtable slot 0x%08X.", static_cast<uint32_t>(slotAddr));
        Core::Logger::Flush();
        return false;
    }

    g_tickVtableSlot.store(slotAddr, std::memory_order_release);
    g_tickHookActive.store(true, std::memory_order_release);
    Core::Logger::Log("TICK", "Main-thread AI_NetworkManager::vf[14] hook installed (slot=0x%08X, orig=0x%08X).",
                      static_cast<uint32_t>(slotAddr), static_cast<uint32_t>(curSlot));
    Core::Logger::Flush();
    return true;
}

void RemoveAiNetTickHook(const char* reason) {
    if (!g_tickHookActive.load(std::memory_order_acquire)) {
        return;
    }
    g_tickHookActive.store(false, std::memory_order_release);
    g_pendingCmd.store(0, std::memory_order_release);
    g_pendingAddEnemyCount.store(0u, std::memory_order_release);
    g_pendingAddAllyCount.store(0u, std::memory_order_release);
    g_pendingRespawnAllReq.store(false, std::memory_order_release);
    g_pendingFill6v6Req.store(false, std::memory_order_release);
    g_autoDeployedForRulesMgr = 0u;
    g_tickLastRulesMgr = 0;
    g_tickLastMatchState = 0;
    ClearSpawnQueue();

    const uintptr_t slotAddr = g_tickVtableSlot.exchange(0, std::memory_order_acq_rel);
    const uintptr_t origFn = g_origAiNetTick.exchange(0, std::memory_order_acq_rel);
    bool restored = false;
    if (slotAddr && origFn) {
        restored = WritePtrSlot(slotAddr, reinterpret_cast<uintptr_t>(&HookAiNetTick), origFn);
    }
    Core::Logger::Log("TICK", "Main-thread AI_NetworkManager::vf[14] hook removed (%s): restored=%d",
                      reason, restored ? 1 : 0);
    Core::Logger::Flush();
}

bool IsPlausibleCoord(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return false;
    }
    if (std::fabs(x) > 10000.0f || std::fabs(y) > 10000.0f || std::fabs(z) > 10000.0f) {
        return false;
    }
    if (std::fabs(x) < 1e-4f && std::fabs(y) < 1e-4f && std::fabs(z) < 1e-4f) {
        return false;
    }
    return true;
}

std::string ProbeGaoCoords(uint32_t pGao) {
    if (!pGao) {
        return "gao=null";
    }
    std::string out;
    for (uint32_t off : { 0x30u, 0x40u, 0x50u }) {
        float xyz[3]{};
        if (Core::SafeReadBytes(pGao + off, xyz, sizeof(xyz)) && IsPlausibleCoord(xyz[0], xyz[1], xyz[2])) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "gao+0x%X=(%.2f,%.2f,%.2f) ", off, xyz[0], xyz[1], xyz[2]);
            out += buf;
        }
    }
    for (uint32_t ptrOff : { 0x20u, 0x24u, 0x28u, 0x2Cu }) {
        uint32_t matPtr = 0;
        if (Core::SafeRead(pGao + ptrOff, matPtr) && matPtr > 0x10000u) {
            float xyz[3]{};
            if (Core::SafeReadBytes(matPtr + 0x30u, xyz, sizeof(xyz)) && IsPlausibleCoord(xyz[0], xyz[1], xyz[2])) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "[gao+0x%X]+0x30=(%.2f,%.2f,%.2f) ", ptrOff, xyz[0], xyz[1], xyz[2]);
                out += buf;
            }
        }
    }
    if (out.empty()) {
        out = "coords=n/a";
    }
    return out;
}

void DumpGaoMatrix4x4(const char* label, uint32_t pGao) {
    if (!pGao) {
        return;
    }
    uint32_t matPtr = 0;
    if (Core::SafeRead(pGao + 0x24, matPtr) && matPtr > 0x10000u) {
        float m[16]{};
        if (Core::SafeReadBytes(matPtr, m, sizeof(m))) {
            Core::Logger::Log("DUMP", "  %s [pGao+0x24]=0x%08X orientation matrix:", label, matPtr);
            for (int r = 0; r < 4; ++r) {
                Core::Logger::Log("DUMP", "    row%d: [ %10.4f, %10.4f, %10.4f, %10.4f ]",
                                  r, m[r * 4 + 0], m[r * 4 + 1], m[r * 4 + 2], m[r * 4 + 3]);
            }
        }
    }
    uint32_t aabbPtr = 0;
    if (Core::SafeRead(pGao + 0x2C, aabbPtr) && aabbPtr > 0x10000u) {
        float aabb[6]{};
        if (Core::SafeReadBytes(aabbPtr, aabb, sizeof(aabb))) {
            Core::Logger::Log("DUMP", "  %s [pGao+0x2C]=0x%08X AABB: min=(%.2f,%.2f,%.2f) max=(%.2f,%.2f,%.2f) center=(%.2f,%.2f,%.2f)",
                              label, aabbPtr, aabb[0], aabb[1], aabb[2], aabb[3], aabb[4], aabb[5],
                              0.5f * (aabb[0] + aabb[3]), 0.5f * (aabb[1] + aabb[4]), aabb[2]);
        }
    }
}

void HexDumpBlock(const char* label, uintptr_t addr, size_t maxBytes) {
    if (!addr) {
        Core::Logger::Log("DUMP", "%s: null", label);
        return;
    }
    std::vector<uint8_t> buf(maxBytes);
    if (!Core::SafeReadBytes(addr, buf.data(), buf.size())) {
        Core::Logger::Log("DUMP", "%s @ 0x%08X: unreadable (%zu B)", label, static_cast<uint32_t>(addr), maxBytes);
        return;
    }
    Core::Logger::Log("DUMP", "%s @ 0x%08X (%zu B):", label, static_cast<uint32_t>(addr), maxBytes);
    for (size_t off = 0; off < buf.size(); off += 16) {
        char hex[64]{};
        char asc[20]{};
        size_t lineLen = std::min<size_t>(16, buf.size() - off);
        int hp = 0;
        for (size_t i = 0; i < lineLen; ++i) {
            uint8_t b = buf[off + i];
            hp += std::snprintf(hex + hp, sizeof(hex) - hp, "%02X ", b);
            asc[i] = (b >= 32 && b < 127) ? static_cast<char>(b) : '.';
        }
        asc[lineLen] = '\0';
        Core::Logger::Log("DUMP", "  +0x%03X: %-48s |%s|", static_cast<uint32_t>(off), hex, asc);
    }
}

void DumpFullSnapshot() {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("SNAP", "AICLASS_PC_F.dll is not currently loaded (in launcher/menu?).");
        Core::Logger::Flush();
        return;
    }
    const uintptr_t aiBase = ai.Base();
    Core::Logger::Log("SNAP", "================ FULL PVP SNAPSHOT (AICLASS @ 0x%08X, host=%s @ 0x%08X) ================",
                      static_cast<uint32_t>(aiBase), g_isDx11 ? "DX11" : "DX9/Other", static_cast<uint32_t>(g_exeBase));

    const uint32_t netMgr    = ReadAiSingleton(aiBase, Game::AiRva::kAiNetworkManagerPtr);
    const uint32_t spawnMgr  = ReadAiSingleton(aiBase, Game::AiRva::kAiSpawningPosManagerPtr);
    const uint32_t tmMgr     = ReadAiSingleton(aiBase, Game::AiRva::kAiTeamMateManagerPtr);
    const uint32_t advMgr    = ReadAiSingleton(aiBase, Game::AiRva::kAdversarialManagerPtr);
    const uint32_t facMgr    = ReadAiSingleton(aiBase, Game::AiRva::kFactionManagerPtr);
    const uint32_t rulesMgr  = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
    const uint32_t nmeMgr    = ReadAiSingleton(aiBase, Game::AiRva::kNmeManagerPtr);
    const uint32_t scoreMgr  = ReadAiSingleton(aiBase, Game::AiRva::kScoreboardManagerPtr);
    const uint32_t entMgr    = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);
    const uint32_t apiTable  = ReadAiSingleton(aiBase, Game::AiRva::kAiApiTablePtr);
    const uint32_t yetiEng   = ReadAiSingleton(aiBase, Game::AiRva::kYetiEnginePtr);

    uint8_t netPlayerBankIdx = 0;
    Core::SafeRead(aiBase + Game::AiRva::kNetPlayerBankIdx, netPlayerBankIdx);

    Core::Logger::Log("SNAP",
        "Singletons: EntMgr=0x%08X NetRules=0x%08X AdvMgr=0x%08X AiNet=0x%08X Score=0x%08X SpawnPos=0x%08X Faction=0x%08X NME=0x%08X TeamMate=0x%08X",
        entMgr, rulesMgr, advMgr, netMgr, scoreMgr, spawnMgr, facMgr, nmeMgr, tmMgr);
    Core::Logger::Log("SNAP", "EnginePtrs: ApiTable=0x%08X YetiEngine=0x%08X NetPlayerBankIdx=0x%02X",
                      apiTable, yetiEng, netPlayerBankIdx);

    if (g_isDx11) {
        uint32_t relMgr = 0;
        uint32_t relVt = 0;
        Core::SafeRead(Game::Dx11Va::kRelManagerPtr, relMgr);
        if (relMgr) Core::SafeRead(relMgr, relVt);
        Core::Logger::Log("SNAP", "DX11 REL_cl_Manager=0x%08X (vt=0x%08X)", relMgr, relVt);
    }

    if (netMgr) {
        uint16_t flags9e = 0;
        uint8_t flagsa0 = 0;
        Core::SafeRead(netMgr + 0x9E, flags9e);
        Core::SafeRead(netMgr + 0xA0, flagsa0);
        Core::Logger::Log("SNAP", "AI_NetworkManager: +0x9E=0x%04X +0xA0=0x%02X", flags9e, flagsa0);
    }

    if (advMgr) {
        uint8_t advBytes[8]{};
        Core::SafeReadBytes(advMgr + 0x08, advBytes, sizeof(advBytes));
        Core::Logger::Log("SNAP", "cAdversarialManager: +0x08..+0x0F = %02X %02X %02X %02X %02X %02X %02X %02X (swapFlag +0x0A=%u)",
                          advBytes[0], advBytes[1], advBytes[2], advBytes[3],
                          advBytes[4], advBytes[5], advBytes[6], advBytes[7], advBytes[2]);
    }

    if (rulesMgr) {
        uint32_t gameModePtr = 0;
        uint32_t gameModeVt = 0;
        uint32_t gameModeVtRva = 0;
        uint8_t gameModeByte = 0;
        uint32_t matchState = 0;
        float matchTime = 0.0f;
        uint32_t netPlayerCount = 0;
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kGameModePtr, gameModePtr);
        if (gameModePtr) {
            Core::SafeRead(gameModePtr, gameModeVt);
            Core::SafeRead(gameModePtr + 0x08, gameModeByte);
            if (gameModeVt >= aiBase) gameModeVtRva = gameModeVt - static_cast<uint32_t>(aiBase);
        }
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchTime, matchTime);
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchState, matchState);
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecCount, netPlayerCount);
        Core::Logger::Log("SNAP",
                          "cNetRulesManager: GameMode=0x%08X(gmVt=+0x%06X [+8]=%u) matchTime=%.2fs matchState=%u cNetPlayerCount=%u",
                          gameModePtr, gameModeVtRva, gameModeByte, matchTime, matchState, netPlayerCount);
    }

    if (!entMgr) {
        Core::Logger::Log("SNAP", "cEntityManager is null (not in world).");
        Core::Logger::Flush();
        return;
    }

    uint32_t activeCap = 0, activeCount = 0, activeData = 0;
    Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecCap, activeCap);
    Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecCount, activeCount);
    Core::SafeRead(entMgr + Game::EntityMgrOff::kActiveVecData, activeData);
    Core::Logger::Log("SNAP", "cEntityManager +0x78 dynamic vec: count=%u cap=%u data=0x%08X",
                      activeCount, activeCap, activeData);

    const uint32_t activeLogMax = std::min<uint32_t>(activeCount, 64);
    for (uint32_t i = 0; i < activeLogMax && activeData; ++i) {
        uint32_t ent = 0;
        if (!Core::SafeRead(activeData + i * 4, ent) || !ent) continue;
        uint32_t vt = 0, pGao = 0;
        uint16_t handle = 0;
        uint8_t flags = 0;
        Core::SafeRead(ent + Game::EntityOff::kVtable, vt);
        Core::SafeRead(ent + Game::EntityOff::kGao, pGao);
        Core::SafeRead(ent + Game::EntityOff::kHandle, handle);
        Core::SafeRead(ent + Game::EntityOff::kFlags, flags);
        uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : 0;
        std::string coords = ProbeGaoCoords(pGao);
        Core::Logger::Log("SNAP", "  dyn[%2u] ent=0x%08X vtRVA=+0x%06X handle=0x%04X flags=0x%02X pGao=0x%08X %s",
                          i, ent, vtRva, handle, flags, pGao, coords.c_str());
    }

    uint32_t nonNullSlots = 0;
    for (size_t s = 0; s < Game::EntityMgrOff::kHandleSlotCount; ++s) {
        uint32_t ent = 0;
        if (!Core::SafeRead(entMgr + Game::EntityMgrOff::kHandleSlots + s * 4, ent) || !ent) continue;
        ++nonNullSlots;
        uint32_t vt = 0, pGao = 0;
        uint16_t handle = 0;
        uint8_t flags = 0;
        Core::SafeRead(ent + Game::EntityOff::kVtable, vt);
        Core::SafeRead(ent + Game::EntityOff::kGao, pGao);
        Core::SafeRead(ent + Game::EntityOff::kHandle, handle);
        Core::SafeRead(ent + Game::EntityOff::kFlags, flags);
        uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : 0;
        std::string coords = ProbeGaoCoords(pGao);
        Core::Logger::Log("SNAP", "  slot[%3zu] ent=0x%08X vtRVA=+0x%06X h=0x%04X f=0x%02X gao=0x%08X %s",
                          s, ent, vtRva, handle, flags, pGao, coords.c_str());
    }
    Core::Logger::Log("SNAP", "Total non-null handle slots: %u / %zu",
                      nonNullSlots, Game::EntityMgrOff::kHandleSlotCount);

    Core::Logger::Log("SNAP", "--- Per-Type Vectors (type_id 1..%zu) ---", Game::EntityMgrOff::kTypeVecCount);
    for (size_t t = 1; t <= Game::EntityMgrOff::kTypeVecCount; ++t) {
        Game::EntityTypeVector vec{};
        uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase + (t - 1) * Game::EntityMgrOff::kTypeVecStride;
        if (!Core::SafeRead(vecAddr, vec) || vec.count == 0) continue;

        std::string members;
        const uint32_t showMax = std::min<uint32_t>(vec.count, 16);
        for (uint32_t k = 0; k < showMax && vec.dataPtr; ++k) {
            uint32_t ent = 0;
            if (!Core::SafeRead(vec.dataPtr + k * 4, ent) || !ent) continue;
            uint32_t vt = 0;
            uint16_t handle = 0;
            Core::SafeRead(ent + Game::EntityOff::kVtable, vt);
            Core::SafeRead(ent + Game::EntityOff::kHandle, handle);
            uint32_t vtRva = (vt >= aiBase) ? (vt - static_cast<uint32_t>(aiBase)) : 0;
            char item[48];
            std::snprintf(item, sizeof(item), "(h=0x%04X,vt=+0x%06X) ", handle, vtRva);
            members += item;
        }
        Core::Logger::Log("SNAP", "  type_id=%2zu: count=%u cap=%u | %s",
                          t, vec.count, vec.capacity, members.c_str());
    }

    Core::Logger::Log("SNAP", "================ END FULL SNAPSHOT ================");
    Core::Logger::Flush();
}

void DumpDeepHex() {
    Core::AiClassRef ai;
    if (!ai) {
        Core::Logger::Log("DUMP", "AICLASS_PC_F.dll not loaded.");
        Core::Logger::Flush();
        return;
    }
    const uintptr_t aiBase = ai.Base();
    const size_t bytes = g_cfg.deepDumpBytes;

    uint8_t netPlayerBankIdx = 0;
    Core::SafeRead(aiBase + Game::AiRva::kNetPlayerBankIdx, netPlayerBankIdx);
    Core::Logger::Log("DUMP", "================ DEEP HEX DUMP v0.7.1 (%zu B/mgr, NetPlayerBankIdx=0x%02X) ================",
                      bytes, netPlayerBankIdx);

    const uint32_t rulesMgr = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
    const uint32_t advMgr   = ReadAiSingleton(aiBase, Game::AiRva::kAdversarialManagerPtr);
    const uint32_t netMgr   = ReadAiSingleton(aiBase, Game::AiRva::kAiNetworkManagerPtr);
    const uint32_t scoreMgr = ReadAiSingleton(aiBase, Game::AiRva::kScoreboardManagerPtr);
    const uint32_t spawnMgr = ReadAiSingleton(aiBase, Game::AiRva::kAiSpawningPosManagerPtr);
    const uint32_t entMgr   = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);

    HexDumpBlock("cNetRulesManager", rulesMgr, bytes);
    HexDumpBlock("cAdversarialManager", advMgr, std::min<size_t>(bytes, 0x104));
    HexDumpBlock("AI_NetworkManager", netMgr, bytes);
    HexDumpBlock("cScoreboardStatsManager", scoreMgr, bytes);
    HexDumpBlock("AI_SpawningPosManager", spawnMgr, bytes);

    if (scoreMgr) {
        Core::Logger::Log("DUMP", "--- Decoded cScoreboardStatsManager slots 0..3 ---");
        for (size_t s = 0; s < 4; ++s) {
            const uintptr_t slotAddr = scoreMgr + Game::ScoreboardOff::kSlotsBase + s * Game::ScoreboardOff::kSlotStride;
            uint32_t dwords[Game::ScoreboardOff::kSlotStride / 4]{};
            if (!Core::SafeReadBytes(slotAddr, dwords, sizeof(dwords))) continue;
            std::string nonZero;
            for (size_t dw = 0; dw < std::size(dwords); ++dw) {
                if (dwords[dw] != 0) {
                    char item[48];
                    std::snprintf(item, sizeof(item), "+0x%02X=0x%X(%u) ",
                                  static_cast<uint32_t>(dw * 4), dwords[dw], dwords[dw]);
                    nonZero += item;
                }
            }
            Core::Logger::Log("DUMP", "  scoreSlot[%zu] @ 0x%08X: %s",
                              s, static_cast<uint32_t>(slotAddr), nonZero.empty() ? "(all zero)" : nonZero.c_str());
        }
    }

    if (rulesMgr) {
        LogNetPlayersSummary("DUMP", aiBase);
        uint32_t cnt = 0, dataPtr = 0;
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecCount, cnt);
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kPlayerVecData, dataPtr);
        const uint32_t maxPlayers = std::min<uint32_t>(cnt, 16);
        for (uint32_t i = 0; i < maxPlayers && dataPtr; ++i) {
            uint32_t netPlayer = 0;
            if (!Core::SafeRead(dataPtr + i * 4, netPlayer) || !netPlayer) continue;
            char label[64];
            std::snprintf(label, sizeof(label), "cNetPlayer[%u]", i);
            HexDumpBlock(label, netPlayer, 512);
        }
    }

    if (entMgr) {
        LogPlayerEntitiesSummary("DUMP", aiBase);
        Game::EntityTypeVector playerVec{};
        const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                  (Game::EntityMgrOff::kPlayerTypeId - 1) * Game::EntityMgrOff::kTypeVecStride;
        Core::SafeRead(vecAddr, playerVec);
        const uint32_t maxP = std::min<uint32_t>(playerVec.count, 16);
        for (uint32_t i = 0; i < maxP && playerVec.dataPtr; ++i) {
            uint32_t ent = 0;
            if (!Core::SafeRead(playerVec.dataPtr + i * 4, ent) || !ent) continue;
            char label[64];
            std::snprintf(label, sizeof(label), "AI_EntityPlayer[%u]", i);
            HexDumpBlock(label, ent, 1024);

            uint32_t pGao = 0;
            Core::SafeRead(ent + Game::EntityOff::kGao, pGao);
            if (pGao) {
                std::snprintf(label, sizeof(label), "AI_EntityPlayer[%u].pGao", i);
                HexDumpBlock(label, pGao, 128);
                DumpGaoMatrix4x4(label, pGao);
            }
        }
    }

    Core::Logger::Log("DUMP", "================ END DEEP HEX DUMP v0.7.1 ================");
    Core::Logger::Flush();
}

void StepLiveMonitor() {
    if (!g_mon.active) return;

    Core::AiClassRef ai;
    if (!ai) {
        if (g_mon.initialized) {
            Core::Logger::Log("MON", "AICLASS_PC_F.dll unloaded; resetting monitor baseline.");
            Core::Logger::Flush();
            g_mon.initialized = false;
            g_mon.slots.fill(SlotSnapshot{});
            g_mon.hpTrackCount = 0;
        }
        return;
    }
    const uintptr_t aiBase = ai.Base();
    const uint32_t entMgr = ReadAiSingleton(aiBase, Game::AiRva::kEntityManagerPtr);
    const uint32_t rulesMgr = ReadAiSingleton(aiBase, Game::AiRva::kNetRulesManagerPtr);
    const uint32_t netMgr = ReadAiSingleton(aiBase, Game::AiRva::kAiNetworkManagerPtr);

    uint32_t curState = 0;
    uint16_t curNetFlags = 0;
    if (rulesMgr) Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchState, curState);
    if (netMgr) Core::SafeRead(netMgr + 0x9E, curNetFlags);

    std::array<SlotSnapshot, Game::EntityMgrOff::kHandleSlotCount> curSlots{};
    std::array<HpTrackEntry, 16> curHp{};
    size_t curHpCount = 0;
    if (entMgr) {
        for (size_t s = 0; s < curSlots.size(); ++s) {
            uint32_t ent = 0;
            if (!Core::SafeRead(entMgr + Game::EntityMgrOff::kHandleSlots + s * 4, ent) || !ent) continue;
            curSlots[s].entPtr = ent;
            Core::SafeRead(ent + Game::EntityOff::kVtable, curSlots[s].vtable);
            Core::SafeRead(ent + Game::EntityOff::kHandle, curSlots[s].handle);
            Core::SafeRead(ent + Game::EntityOff::kFlags, curSlots[s].flags);
        }
        Game::EntityTypeVector playerVec{};
        const uintptr_t vecAddr = entMgr + Game::EntityMgrOff::kTypeVecsBase +
                                  (Game::EntityMgrOff::kPlayerTypeId - 1) * Game::EntityMgrOff::kTypeVecStride;
        if (Core::SafeRead(vecAddr, playerVec) && playerVec.dataPtr) {
            const uint32_t maxP = std::min<uint32_t>(playerVec.count, static_cast<uint32_t>(curHp.size()));
            for (uint32_t i = 0; i < maxP; ++i) {
                uint32_t ent = 0;
                float hp2 = 0.0f;
                if (Core::SafeRead(playerVec.dataPtr + i * 4, ent) && ent &&
                    Core::SafeRead(ent + Game::PlayerOff::kHealth2, hp2)) {
                    curHp[curHpCount].entPtr = ent;
                    curHp[curHpCount].hp1 = hp2;
                    ++curHpCount;
                }
            }
        }
    }

    if (!g_mon.initialized) {
        g_mon.initialized = true;
        g_mon.netRulesPtr = rulesMgr;
        g_mon.matchState = curState;
        g_mon.netFlags = curNetFlags;
        g_mon.slots = curSlots;
        g_mon.hpTrack = curHp;
        g_mon.hpTrackCount = curHpCount;
        Core::Logger::Log("MON", "Baseline captured: rules=0x%08X state=%u netFlags=0x%04X players=%zu",
                          rulesMgr, curState, curNetFlags, curHpCount);
        Core::Logger::Flush();
        return;
    }

    bool anyChange = false;
    if (g_mon.netRulesPtr != rulesMgr || g_mon.matchState != curState || g_mon.netFlags != curNetFlags) {
        Core::Logger::Log("MON", "STATE_CHANGE: rules 0x%08X->0x%08X matchState %u->%u netFlags 0x%04X->0x%04X",
                          g_mon.netRulesPtr, rulesMgr, g_mon.matchState, curState, g_mon.netFlags, curNetFlags);
        if (curState == 0 && g_mon.matchState != 0) {
            g_spawningBotArmed.store(false, std::memory_order_release);
            g_pendingBotGao.store(0, std::memory_order_release);
            g_spawningNetPlayerArmed.store(false, std::memory_order_release);
            g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
            g_pendingNetPlayerForBody.store(0, std::memory_order_release);
            g_lastSpawnedBotEnt.store(0, std::memory_order_release);
            g_lastSpawnedBotGao.store(0, std::memory_order_release);
            ClearBotRegistry(static_cast<uintptr_t>(rulesMgr));
        }
        g_mon.netRulesPtr = rulesMgr;
        g_mon.matchState = curState;
        g_mon.netFlags = curNetFlags;
        anyChange = true;
    }

    for (size_t i = 0; i < curHpCount; ++i) {
        for (size_t j = 0; j < g_mon.hpTrackCount; ++j) {
            if (curHp[i].entPtr == g_mon.hpTrack[j].entPtr &&
                std::fabs(curHp[i].hp1 - g_mon.hpTrack[j].hp1) >= 0.05f) {
                uint32_t team = 0;
                uint8_t flags = 0, alleg = 0;
                Core::SafeRead(curHp[i].entPtr + Game::PlayerOff::kTeam, team);
                Core::SafeRead(curHp[i].entPtr + Game::EntityOff::kFlags, flags);
                Core::SafeRead(curHp[i].entPtr + Game::PlayerOff::kAllegiance, alleg);
                Core::Logger::Log("MON", "HP_CHANGE ent=0x%08X team=%u alleg=%u f=0x%02X hp %.1f -> %.1f",
                                  curHp[i].entPtr, team, alleg, flags, g_mon.hpTrack[j].hp1, curHp[i].hp1);
                anyChange = true;
                break;
            }
        }
    }

    for (size_t s = 0; s < curSlots.size(); ++s) {
        const auto& prev = g_mon.slots[s];
        const auto& cur = curSlots[s];
        if (prev.entPtr == cur.entPtr && prev.handle == cur.handle) continue;

        if (prev.entPtr != 0) {
            uint32_t prevRva = (prev.vtable >= aiBase) ? (prev.vtable - static_cast<uint32_t>(aiBase)) : 0;
            Core::Logger::Log("MON", "-DESPAWN slot[%3zu] ent=0x%08X h=0x%04X vtRVA=+0x%06X",
                              s, prev.entPtr, prev.handle, prevRva);
        }
        if (cur.entPtr != 0) {
            uint32_t curRva = (cur.vtable >= aiBase) ? (cur.vtable - static_cast<uint32_t>(aiBase)) : 0;
            Core::Logger::Log("MON", "+SPAWN   slot[%3zu] ent=0x%08X h=0x%04X vtRVA=+0x%06X f=0x%02X",
                              s, cur.entPtr, cur.handle, curRva, cur.flags);
        }
        anyChange = true;
    }

    const uint32_t botCnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
    for (uint32_t i = 0; i < botCnt; ++i) {
        BotRecord& b = g_bots[i];
        if (!b.entity || b.armedLogged) continue;
        uint32_t fsm = 0;
        if (Core::SafeRead(b.entity + Game::PlayerOff::kWeaponFsmState, fsm) && fsm == 7u) {
            uint32_t wpnMgr = 0;
            uint16_t wh0 = 0xFFFFu, wh1 = 0xFFFFu;
            Core::SafeRead(b.entity + Game::PlayerOff::kWeaponMgrPtr, wpnMgr);
            if (wpnMgr) {
                Core::SafeRead(wpnMgr + 0x08, wh0);
                Core::SafeRead(wpnMgr + 0x0A, wh1);
            }
            b.armedLogged = true;
            Core::Logger::Log("BOT_WPN", "Bot[%u] ent=0x%08X ARMED (fsm=7): wH=(0x%04X,0x%04X)",
                              i + 1, static_cast<uint32_t>(b.entity), wh0, wh1);
            anyChange = true;
        }
    }

    if (anyChange) {
        g_mon.slots = curSlots;
        g_mon.hpTrack = curHp;
        g_mon.hpTrackCount = curHpCount;
        Core::Logger::Flush();
    } else if (curHpCount != g_mon.hpTrackCount) {
        g_mon.hpTrack = curHp;
        g_mon.hpTrackCount = curHpCount;
    }
}

bool IsGameWindowForeground() noexcept {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid == GetCurrentProcessId();
}

bool IsInActiveLiveMatch(uintptr_t* outAiBase = nullptr,
                         uint32_t* outRulesMgr = nullptr,
                         uint32_t* outLocalTeam = nullptr,
                         uint32_t* outEnemyTeam = nullptr) noexcept {
    Core::AiClassRef ai;
    if (!ai) return false;
    const uintptr_t aiBase = ai.Base();
    uint32_t localTeam = 0, enemyTeam = 0, rulesMgr = 0, localNp = 0;
    ResolveLocalAndEnemyTeams(aiBase, localTeam, enemyTeam, rulesMgr, localNp);
    uint32_t matchState = 0;
    if (rulesMgr != 0u) {
        Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchState, matchState);
    }
    const uint32_t liveLocalEnt = FindLocalPlayerEntity(aiBase);
    uint32_t localFsm = 0u;
    if (liveLocalEnt != 0u) {
        Core::SafeRead(liveLocalEnt + Game::PlayerOff::kWeaponFsmState, localFsm);
    }
    if (outAiBase) *outAiBase = aiBase;
    if (outRulesMgr) *outRulesMgr = rulesMgr;
    if (outLocalTeam) *outLocalTeam = localTeam;
    if (outEnemyTeam) *outEnemyTeam = enemyTeam;
    return (rulesMgr != 0u && liveLocalEnt != 0u && matchState == 7u && localFsm >= 6u);
}

void QueryUiSnapshot(BotOverlay::Snapshot* out) noexcept {
    if (!out) return;
    BotOverlay::Snapshot s{};
    s.inHostedLobby              = g_lobbyInHosted.load(std::memory_order_acquire);
    s.isClientPassive            = IsPassiveClientModeNow();
    s.allowLobbyBotsInMultiplayer = g_cfg.allowLobbyBotsInMultiplayer;
    s.lobbyKind                  = g_lobbyKind.load(std::memory_order_acquire);
    s.lobbyMin          = g_lobbyMin.load(std::memory_order_acquire);
    s.lobbyMax          = g_lobbyMax.load(std::memory_order_acquire);
    s.lobbySessionCount = g_lobbySessionCount.load(std::memory_order_acquire);
    s.lobbyInjectedBots = g_lobbyInjectedBotCount.load(std::memory_order_acquire);
    s.plannedEnemyCount          = g_plannedEnemyBots.load(std::memory_order_acquire);
    s.plannedAllyCount           = g_plannedAllyBots.load(std::memory_order_acquire);
    s.autoLowerLobbyMin          = g_cfg.autoLowerLobbyMinPlayers;
    s.alwaysEnableSecondarySpawns = g_cfg.alwaysEnableSecondarySpawns;
    s.aiEnabled                  = BotController::IsEnabled();
    s.allowFire         = g_cfg.botAllowFire;
    s.useCover          = g_cfg.botUseCover;
    s.allowGrenades     = g_cfg.botAllowGrenades;
    s.coverRecEnabled   = BotController::IsCoverRecEnabled();
    s.skillPreset       = g_skillPreset.load(std::memory_order_acquire);
    s.uiLanguage        = g_uiLanguage.load(std::memory_order_acquire);

    {
        std::lock_guard<std::mutex> lock(g_spawnQueueMtx);
        s.queuedCount = static_cast<int>(g_spawnQueue.size());
    }

    Core::AiClassRef ai;
    if (ai) {
        const uintptr_t aiBase = ai.Base();
        uint32_t localTeam = 0, enemyTeam = 0, rulesMgr = 0, localNp = 0;
        ResolveLocalAndEnemyTeams(aiBase, localTeam, enemyTeam, rulesMgr, localNp);
        uint32_t matchState = 0;
        if (rulesMgr != 0u) {
            Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchState, matchState);
        }
        const uint32_t liveLocalEnt = FindLocalPlayerEntity(aiBase);
        uint32_t localFsm = 0u;
        if (liveLocalEnt != 0u) {
            Core::SafeRead(liveLocalEnt + Game::PlayerOff::kWeaponFsmState, localFsm);
        }
        s.matchState = matchState;
        s.localTeam  = localTeam;
        s.inMatch    = (rulesMgr != 0u && matchState == 7u && liveLocalEnt != 0u && localFsm >= 6u);

        if (rulesMgr != 0u && matchState != 0u) {
            const uint32_t cnt = std::min<uint32_t>(g_botCount.load(std::memory_order_acquire), static_cast<uint32_t>(kMaxBots));
            for (uint32_t i = 0; i < cnt; ++i) {
                const bool dead = IsBotRecordDead(g_bots[i]);
                if (g_bots[i].team == localTeam) {
                    ++s.liveAllyTotal;
                    if (!dead) ++s.liveAllyAlive;
                } else {
                    ++s.liveEnemyTotal;
                    if (!dead) ++s.liveEnemyAlive;
                }
            }
        }
    }
    *out = s;
}

void UiAddEnemyBot() noexcept {
    const bool zh = IsUiZh();
    if (IsPassiveClientModeNow()) {
        BotOverlay::ShowToast(zh ? L"客机被动模式: 请在主机端操作 Bot"
                                 : L"Client Passive Mode: Control Bots from Host",
                              2800u);
        return;
    }
    if (IsInActiveLiveMatch()) {
        if (EnsureAiNetTickHookInstalled()) {
            g_pendingAddEnemyCount.fetch_add(1u, std::memory_order_acq_rel);
            BotOverlay::ShowToast(zh ? L"+1 敌方 Bot 已加入部署队列" : L"+1 Enemy Bot queued for deploy", 2600u);
            Core::Logger::Log("EXP_F6", "Queued +1 enemy Bot on next main-thread Tick...");
            Core::Logger::Flush();
        } else {
            BotOverlay::ShowToast(zh ? L"添加失败: AI Tick Hook 不可用" : L"Failed: AI Tick Hook unavailable", 2800u);
        }
    } else {
        const bool inLobby = g_lobbyInHosted.load(std::memory_order_acquire);
        const int capBots = inLobby ? static_cast<int>(kMaxLobbyBotSubIdx) : static_cast<int>(kMaxBots);
        const int curE = g_plannedEnemyBots.load(std::memory_order_acquire);
        const int curA = g_plannedAllyBots.load(std::memory_order_acquire);
        if (curE + curA >= capBots) {
            BotOverlay::ShowToast(
                zh ? (inLobby ? L"大厅 Bot 人数已达上限 (主机 + 11 Bot = 12人)" : L"预配阵容已达上限 (最多 16 名 Bot)")
                   : (inLobby ? L"Lobby Bot limit reached (Host + 11 Bots = 12)" : L"Planned Bot limit reached (Max 16)"),
                2800u);
            return;
        }
        const int nextE = g_plannedEnemyBots.fetch_add(1, std::memory_order_acq_rel) + 1;
        wchar_t msg[128]{};
        std::swprintf(msg, 128,
                      zh ? (inLobby ? L"大厅列表已注入 +1 敌方 Bot (敌 %d / 友 %d)" : L"菜单预配: +1 敌方 Bot (敌方 %d / 友方 %d)")
                         : (inLobby ? L"Lobby: +1 Enemy Bot injected (E:%d / A:%d)" : L"Menu Preset: +1 Enemy Bot (E:%d / A:%d)"),
                      nextE, curA);
        BotOverlay::ShowToast(msg, 3200u);
        Core::Logger::Log("PREP_ROSTER", "Menu/Lobby +1 Enemy Bot -> planned=(E=%d, A=%d)", nextE, curA);
        Core::Logger::Flush();
    }
}

void UiAddAllyBot() noexcept {
    const bool zh = IsUiZh();
    if (IsPassiveClientModeNow()) {
        BotOverlay::ShowToast(zh ? L"客机被动模式: 请在主机端操作 Bot"
                                 : L"Client Passive Mode: Control Bots from Host",
                              2800u);
        return;
    }
    if (IsInActiveLiveMatch()) {
        if (EnsureAiNetTickHookInstalled()) {
            g_pendingAddAllyCount.fetch_add(1u, std::memory_order_acq_rel);
            BotOverlay::ShowToast(zh ? L"+1 友方 Bot 已加入部署队列" : L"+1 Ally Bot queued for deploy", 2600u);
            Core::Logger::Log("EXP_F7", "Queued +1 ally Bot on next main-thread Tick...");
            Core::Logger::Flush();
        } else {
            BotOverlay::ShowToast(zh ? L"添加失败: AI Tick Hook 不可用" : L"Failed: AI Tick Hook unavailable", 2800u);
        }
    } else {
        const bool inLobby = g_lobbyInHosted.load(std::memory_order_acquire);
        const int capBots = inLobby ? static_cast<int>(kMaxLobbyBotSubIdx) : static_cast<int>(kMaxBots);
        const int curE = g_plannedEnemyBots.load(std::memory_order_acquire);
        const int curA = g_plannedAllyBots.load(std::memory_order_acquire);
        if (curE + curA >= capBots) {
            BotOverlay::ShowToast(
                zh ? (inLobby ? L"大厅 Bot 人数已达上限 (主机 + 11 Bot = 12人)" : L"预配阵容已达上限 (最多 16 名 Bot)")
                   : (inLobby ? L"Lobby Bot limit reached (Host + 11 Bots = 12)" : L"Planned Bot limit reached (Max 16)"),
                2800u);
            return;
        }
        const int nextA = g_plannedAllyBots.fetch_add(1, std::memory_order_acq_rel) + 1;
        wchar_t msg[128]{};
        std::swprintf(msg, 128,
                      zh ? (inLobby ? L"大厅列表已注入 +1 友方 Bot (敌 %d / 友 %d)" : L"菜单预配: +1 友方 Bot (敌方 %d / 友方 %d)")
                         : (inLobby ? L"Lobby: +1 Ally Bot injected (E:%d / A:%d)" : L"Menu Preset: +1 Ally Bot (E:%d / A:%d)"),
                      curE, nextA);
        BotOverlay::ShowToast(msg, 3200u);
        Core::Logger::Log("PREP_ROSTER", "Menu/Lobby +1 Ally Bot -> planned=(E=%d, A=%d)", curE, nextA);
        Core::Logger::Flush();
    }
}

void UiFill6v6() noexcept {
    const bool zh = IsUiZh();
    if (IsPassiveClientModeNow()) {
        BotOverlay::ShowToast(zh ? L"客机被动模式: 请在主机端操作 Bot"
                                 : L"Client Passive Mode: Control Bots from Host",
                              2800u);
        return;
    }
    if (IsInActiveLiveMatch()) {
        if (EnsureAiNetTickHookInstalled()) {
            g_pendingFill6v6Req.store(true, std::memory_order_release);
            BotOverlay::ShowToast(zh ? L"正在补满 6v6 对局阵容..." : L"Filling full 6v6 match roster...", 3000u);
            Core::Logger::Log("MATCH_6V6", "Queued Fill 6v6 Match (%u Enemies + %u Allies) on next main-thread Tick...",
                              g_cfg.matchEnemyBots, g_cfg.matchAllyBots);
            Core::Logger::Flush();
        }
    } else {
        const bool inLobby = g_lobbyInHosted.load(std::memory_order_acquire);
        const int planE = static_cast<int>(g_cfg.matchEnemyBots);
        const int planA = static_cast<int>(g_cfg.matchAllyBots);
        g_plannedEnemyBots.store(planE, std::memory_order_release);
        g_plannedAllyBots.store(planA, std::memory_order_release);
        wchar_t msg[128]{};
        std::swprintf(msg, 128,
                      zh ? (inLobby ? L"大厅已注入 6v6 完整阵容 (敌 %d / 友 %d)，满员即自动开局"
                                    : L"菜单预配已设为 6v6 (敌 %d / 友 %d)，进大厅自动注入列表")
                         : (inLobby ? L"Lobby filled for 6v6 (E:%d / A:%d), auto-starts at min players"
                                    : L"Menu preset set to 6v6 (E:%d / A:%d) for next lobby"),
                      planE, planA);
        BotOverlay::ShowToast(msg, 3500u);
        Core::Logger::Log("PREP_ROSTER", "Menu/Lobby preset Fill 6v6 -> planned=(E=%d, A=%d)", planE, planA);
        Core::Logger::Flush();
    }
}

void UiClearPlanned() noexcept {
    const bool zh = IsUiZh();
    if (IsPassiveClientModeNow()) {
        BotOverlay::ShowToast(zh ? L"客机被动模式: 请在主机端操作 Bot"
                                 : L"Client Passive Mode: Control Bots from Host",
                              2800u);
        return;
    }
    const bool inLobby = g_lobbyInHosted.load(std::memory_order_acquire);
    g_plannedEnemyBots.store(0, std::memory_order_release);
    g_plannedAllyBots.store(0, std::memory_order_release);
    BotOverlay::ShowToast(
        zh ? (inLobby ? L"已清空大厅注入 Bot (0 / 0)" : L"已清零菜单预配 Bot 人数 (0 / 0)")
           : (inLobby ? L"Cleared all lobby injected Bots (0 / 0)" : L"Reset planned Bot roster (0 / 0)"),
        2600u);
    Core::Logger::Log("PREP_ROSTER", "Cleared Menu/Lobby planned roster (0/0).");
    Core::Logger::Flush();
}

void UiRespawnDead() noexcept {
    const bool zh = IsUiZh();
    if (IsPassiveClientModeNow()) {
        BotOverlay::ShowToast(zh ? L"客机被动模式: 请在主机端操作 Bot"
                                 : L"Client Passive Mode: Control Bots from Host",
                              2800u);
        return;
    }
    if (IsInActiveLiveMatch() && EnsureAiNetTickHookInstalled()) {
        g_pendingRespawnAllReq.store(true, std::memory_order_release);
        BotOverlay::ShowToast(zh ? L"已队列复活所有已阵亡 Bot" : L"Queued respawn for all dead Bots", 2600u);
        Core::Logger::Log("EXP_F7", "Queued RespawnAllDeadBots on next main-thread Tick...");
        Core::Logger::Flush();
    } else {
        BotOverlay::ShowToast(zh ? L"当前不在实战对局中，无法复活" : L"Cannot respawn: not in an active match", 2600u);
    }
}

void UiToggleAi() noexcept {
    const bool next = !BotController::IsEnabled();
    BotController::SetEnabled(next);
    const bool zh = IsUiZh();
    BotOverlay::ShowToast(
        zh ? (next ? L"Bot AI 主控: 已开启" : L"Bot AI 主控: 已暂停")
           : (next ? L"Bot AI Master: ON" : L"Bot AI Master: PAUSED"),
        2400u);
    Core::Logger::Log("BOT_AI", "Bot AI %s (UI/F4 toggle).", next ? "ENABLED" : "DISABLED");
    Core::Logger::Flush();
}

void UiToggleFire() noexcept {
    g_cfg.botAllowFire = !g_cfg.botAllowFire;
    const bool zh = IsUiZh();
    BotOverlay::ShowToast(
        zh ? (g_cfg.botAllowFire ? L"Bot 自动开火: 开启" : L"Bot 自动开火: 关闭")
           : (g_cfg.botAllowFire ? L"Bot Auto Fire: ON" : L"Bot Auto Fire: OFF"),
        2400u);
}

void UiToggleCover() noexcept {
    g_cfg.botUseCover = !g_cfg.botUseCover;
    const bool zh = IsUiZh();
    BotOverlay::ShowToast(
        zh ? (g_cfg.botUseCover ? L"Bot 掩体战术: 开启" : L"Bot 掩体战术: 关闭")
           : (g_cfg.botUseCover ? L"Bot Tactical Cover: ON" : L"Bot Tactical Cover: OFF"),
        2400u);
}

void UiToggleGrenades() noexcept {
    g_cfg.botAllowGrenades = !g_cfg.botAllowGrenades;
    const bool zh = IsUiZh();
    BotOverlay::ShowToast(
        zh ? (g_cfg.botAllowGrenades ? L"Bot 投掷手雷: 开启" : L"Bot 投掷手雷: 关闭")
           : (g_cfg.botAllowGrenades ? L"Bot Grenades: ON" : L"Bot Grenades: OFF"),
        2400u);
}

void UiCycleSkill(int delta) noexcept {
    int cur = g_skillPreset.load(std::memory_order_acquire);
    cur = (cur + delta + 3) % 3;
    g_skillPreset.store(cur, std::memory_order_release);
    const bool zh = IsUiZh();
    if (cur == 0) {
        g_cfg.botAimSpreadDeg  = 1.95f;
        g_cfg.botReactionSec   = 0.26f;
        g_cfg.botBurstPauseSec = 0.48f;
        BotOverlay::ShowToast(zh ? L"难度预设: 新兵 (Halo普通散布)" : L"Skill Preset: Rookie", 2600u);
    } else if (cur == 1) {
        g_cfg.botAimSpreadDeg  = 1.35f;
        g_cfg.botReactionSec   = 0.15f;
        g_cfg.botBurstPauseSec = 0.36f;
        BotOverlay::ShowToast(zh ? L"难度预设: 标准 (Halo高难度)" : L"Skill Preset: Standard", 2600u);
    } else {
        g_cfg.botAimSpreadDeg  = 0.85f;
        g_cfg.botReactionSec   = 0.09f;
        g_cfg.botBurstPauseSec = 0.22f;
        BotOverlay::ShowToast(zh ? L"难度预设: 精锐 (Halo传奇)" : L"Skill Preset: Veteran", 2600u);
    }
}

void UiToggleLobbyAutoStart() noexcept {
    g_cfg.autoLowerLobbyMinPlayers = !g_cfg.autoLowerLobbyMinPlayers;
    const bool zh = IsUiZh();
    BotOverlay::ShowToast(
        zh ? (g_cfg.autoLowerLobbyMinPlayers ? L"公开大厅自动降人数开局: 开启" : L"公开大厅自动降人数开局: 关闭")
           : (g_cfg.autoLowerLobbyMinPlayers ? L"Lobby Force-Lower Min Players: ON" : L"Lobby Force-Lower Min Players: OFF"),
        2600u);
}

void UiToggleSecondarySpawns() noexcept {
    const bool zh = IsUiZh();
    if (IsPassiveClientModeNow()) {
        BotOverlay::ShowToast(zh ? L"客机被动模式: 备用出生点由主机控制"
                                 : L"Client Passive Mode: Controlled by Host",
                              2800u);
        return;
    }
    g_cfg.alwaysEnableSecondarySpawns = !g_cfg.alwaysEnableSecondarySpawns;
    BotOverlay::ShowToast(
        zh ? (g_cfg.alwaysEnableSecondarySpawns ? L"备用出生点: 打开 (常驻开启)" : L"备用出生点: 默认 (按原版规则)")
           : (g_cfg.alwaysEnableSecondarySpawns ? L"Secondary Spawns: ON (Always Active)" : L"Secondary Spawns: Default (Stock Rules)"),
        2800u);
    Core::Logger::Log("SEC_SPAWN", "Secondary spawns mode toggled -> %s (UI).",
                      g_cfg.alwaysEnableSecondarySpawns ? "ON" : "DEFAULT");
    Core::Logger::Flush();
}

void UiToggleCoverRec() noexcept {
    const bool next = !BotController::IsCoverRecEnabled();
    BotController::SetCoverRecEnabled(next);
    if (next && !g_tickHookActive.load(std::memory_order_acquire)) {
        EnsureAiNetTickHookInstalled();
    }
    if (!next) {
        BotController::ResetCoverRecorder();
    }
    const bool zh = IsUiZh();
    BotOverlay::ShowToast(
        zh ? (next ? L"调试录制与F1打标: 已开启" : L"调试录制与F1打标: 已关闭")
           : (next ? L"Debug Recorder / F1 Marker: ON" : L"Debug Recorder / F1 Marker: OFF"),
        2400u);
    Core::Logger::Log("COVER_REC", "CoverRecorder toggled -> %s (UI).", next ? "ON" : "OFF");
    Core::Logger::Flush();
}

void UiToggleLanguage() noexcept {
    const int next = (g_uiLanguage.load(std::memory_order_acquire) == 0) ? 1 : 0;
    g_uiLanguage.store(next, std::memory_order_release);
    g_cfg.uiLanguage = next;
    BotOverlay::ShowToast((next == 1) ? L"界面语言: 简体中文" : L"UI Language: English", 2400u);
    Core::Logger::Log("BOT_UI", "Overlay language switched -> %s", (next == 1) ? "ZH" : "EN");
    Core::Logger::Flush();
}

DWORD WINAPI WorkerProc(LPVOID) {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    g_exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    g_isDx11 = (std::wcsstr(exePath, L"DX11") != nullptr);

    BotOverlay::UiBridge uiBridge{};
    uiBridge.querySnapshot          = &QueryUiSnapshot;
    uiBridge.onAddEnemy             = &UiAddEnemyBot;
    uiBridge.onAddAlly              = &UiAddAllyBot;
    uiBridge.onFill6v6              = &UiFill6v6;
    uiBridge.onClearPlanned          = &UiClearPlanned;
    uiBridge.onToggleLobbyAutoStart  = &UiToggleLobbyAutoStart;
    uiBridge.onToggleSecondarySpawns = &UiToggleSecondarySpawns;
    uiBridge.onRespawnDead           = &UiRespawnDead;
    uiBridge.onToggleAi             = &UiToggleAi;
    uiBridge.onToggleFire           = &UiToggleFire;
    uiBridge.onToggleCover          = &UiToggleCover;
    uiBridge.onToggleGrenades       = &UiToggleGrenades;
    uiBridge.onCycleSkill           = &UiCycleSkill;
    uiBridge.onToggleCoverRec       = &UiToggleCoverRec;
    uiBridge.onToggleLanguage       = &UiToggleLanguage;
    BotOverlay::Init(uiBridge);

    Core::Logger::Log("INIT", "GRFS_PvpBots v0.38.0-alpha (Pre-Match Lobby Session Roster Injection + 2-PC Sync + V11 Modular AI + F8 UI) started. exeBase=0x%08X isDx11=%d",
                      static_cast<uint32_t>(g_exeBase), g_isDx11 ? 1 : 0);
    Core::Logger::Log("INIT", "Hotkeys: F8(Menu)=0x%02X F6(+1Enemy)=0x%02X F7(+1Ally/Shift+F7=Respawn)=0x%02X F12(Fill6v6)=0x%02X DebugHotkeys=%s",
                      g_cfg.uiMenuKey, g_cfg.spawnBodyKey, g_cfg.joinFakePeerKey, g_cfg.fill6v6Key,
                      g_cfg.debugHotkeysEnabled ? "ON" : "OFF");
    Core::Logger::Flush();

    uintptr_t lastAiBase = 0;
    bool prevUiMenu = false;
    bool prevRecMark = false, prevRecToggle = false;
    bool prevCoverTest = false, prevBotAi = false, prevBody = false, prevPeer = false, prevFill6v6 = false, prevHook = false, prevSnap = false, prevMon = false, prevDump = false;
    ULONGLONG lastMonTick = 0;
    ULONGLONG lastAutoRecHookMs = 0;
    ULONGLONG lastUiAttachMs = 0;
    bool uiWelcomeShown = false;

    while (WaitForSingleObject(g_stopEvent, 50) == WAIT_TIMEOUT) {
        {
            Core::AiClassRef ai;
            const uintptr_t curBase = ai.Base();
            if (curBase != lastAiBase) {
                RemoveRosterHooks("AICLASS module reload/unload");
                if (g_playerLoadoutHookActive.load(std::memory_order_acquire)) {
                    RemovePlayerLoadoutHook("AICLASS module reload/unload");
                }
                if (g_dmgHookActive.load(std::memory_order_acquire)) {
                    RemoveDamageHook("AICLASS module reload/unload");
                }
                if (g_netPlayerVf18HookActive.load(std::memory_order_acquire)) {
                    RemoveNetPlayerVf18Hook("AICLASS module reload/unload");
                }
                if (g_playerVf18HookActive.load(std::memory_order_acquire)) {
                    RemovePlayerVf18Hook("AICLASS module reload/unload");
                }
                if (g_playerVf19HookActive.load(std::memory_order_acquire)) {
                    RemovePlayerVf19Hook("AICLASS module reload/unload");
                }
                RemovePlayerReplHooks("AICLASS module reload/unload");
                if (g_tickHookActive.load(std::memory_order_acquire)) {
                    RemoveAiNetTickHook("AICLASS module reload/unload");
                }
                if (g_spawnHookActive.load(std::memory_order_acquire)) {
                    DisableSpawnObserver("AICLASS module reload/unload");
                }
                ClearBotRegistry(0);
                g_aiBaseCached.store(curBase, std::memory_order_release);
                g_localPlayerEnt.store(0, std::memory_order_release);
                g_localNetPlayer.store(0, std::memory_order_release);
                g_pendingNetPlayerForBody.store(0, std::memory_order_release);
                g_lastSpawnedBotEnt.store(0, std::memory_order_release);
                g_lastSpawnedBotGao.store(0, std::memory_order_release);
                g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
                g_lastPlayerParentGao.store(0, std::memory_order_release);
                lastAiBase = curBase;
                Core::Logger::Log("MOD", "AICLASS_PC_F.dll state changed -> base=0x%08X", static_cast<uint32_t>(curBase));
                Core::Logger::Flush();
            } else if (curBase != 0 && g_tickHookActive.load(std::memory_order_acquire)) {
                const uintptr_t tickSlot = g_tickVtableSlot.load(std::memory_order_acquire);
                uintptr_t curFn = 0;
                if (!tickSlot || !Core::SafeRead(tickSlot, curFn) ||
                    curFn != reinterpret_cast<uintptr_t>(&HookAiNetTick)) {
                    g_tickHookActive.store(false, std::memory_order_release);
                    g_tickVtableSlot.store(0, std::memory_order_release);
                    g_origAiNetTick.store(0, std::memory_order_release);
                    g_playerVf19HookActive.store(false, std::memory_order_release);
                    g_origPlayerVf19.store(0, std::memory_order_release);
                    g_playerVf18HookActive.store(false, std::memory_order_release);
                    g_origPlayerVf18.store(0, std::memory_order_release);
                    g_netPlayerVf18HookActive.store(false, std::memory_order_release);
                    g_origNetPlayerVf18.store(0, std::memory_order_release);
                    g_dmgHookActive.store(false, std::memory_order_release);
                    g_origPlayerDamage.store(0, std::memory_order_release);
                    g_playerLoadoutHookActive.store(false, std::memory_order_release);
                    g_origPlayerLoadout.store(0, std::memory_order_release);
                    if (g_spawnHookActive.load(std::memory_order_acquire)) {
                        DisableSpawnObserver("AICLASS same-base reload");
                    }

                    ClearSpawnQueue();
                    ClearBotRegistry(0);
                    g_objRec.Reset();
                    BotController::ResetCoverRecorder();
                    g_totalDropsPurged = 0;
                    g_dropPurgeEvents = 0;
                    g_pendingCmd.store(0, std::memory_order_release);
                    g_pendingAddEnemyCount.store(0u, std::memory_order_release);
                    g_pendingAddAllyCount.store(0u, std::memory_order_release);
                    g_pendingRespawnAllReq.store(false, std::memory_order_release);
                    g_pendingFill6v6Req.store(false, std::memory_order_release);
                    g_autoDeployedForRulesMgr = 0u;
                    g_matchReadySinceMs = 0ull;
                    g_spawningBotArmed.store(false, std::memory_order_release);
                    g_spawningNetPlayerArmed.store(false, std::memory_order_release);
                    g_autoSpawnBodyAfterNetPlayer.store(false, std::memory_order_release);
                    g_localPlayerEnt.store(0, std::memory_order_release);
                    g_localNetPlayer.store(0, std::memory_order_release);
                    g_pendingNetPlayerForBody.store(0, std::memory_order_release);
                    g_lastSpawnedBotEnt.store(0, std::memory_order_release);
                    g_lastSpawnedBotGao.store(0, std::memory_order_release);
                    g_lastPlayerParentGao.store(0, std::memory_order_release);
                    g_tickLastRulesMgr = 0;
                    g_tickLastMatchState = 0;

                    AutoTest::OnAiClassReload();
                    Core::Logger::Log("MOD", "Detected AICLASS same-base reload (vtable restored); reset hook flags.");
                    Core::Logger::Flush();
                }
            }
        }

        const bool allowHotkeys = IsGameWindowForeground() &&
                                  ((GetAsyncKeyState(VK_MENU) & 0x8000) == 0) &&
                                  ((GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0);
        const bool dbgKeys      = allowHotkeys && g_cfg.debugHotkeysEnabled;
        const bool curUiMenu    = g_cfg.uiOverlayEnabled && allowHotkeys && ((GetAsyncKeyState(g_cfg.uiMenuKey) & 0x8000) != 0);
        const bool curRecMark   = allowHotkeys && ((GetAsyncKeyState(g_cfg.coverRecMarkKey) & 0x8000) != 0);
        const bool curRecToggle = dbgKeys && ((GetAsyncKeyState(g_cfg.coverRecToggleKey) & 0x8000) != 0);
        const bool curCoverTest = dbgKeys && ((GetAsyncKeyState(g_cfg.coverTestToggleKey) & 0x8000) != 0);
        const bool curBotAi     = dbgKeys && ((GetAsyncKeyState(g_cfg.botAiToggleKey) & 0x8000) != 0);
        const bool curBody      = allowHotkeys && ((GetAsyncKeyState(g_cfg.spawnBodyKey) & 0x8000) != 0);
        const bool curPeer      = allowHotkeys && ((GetAsyncKeyState(g_cfg.joinFakePeerKey) & 0x8000) != 0);
        const bool curFill6v6   = allowHotkeys && ((GetAsyncKeyState(g_cfg.fill6v6Key) & 0x8000) != 0);
        const bool curHook      = dbgKeys && (g_cfg.spawnHookKey != g_cfg.uiMenuKey) &&
                                  ((GetAsyncKeyState(g_cfg.spawnHookKey) & 0x8000) != 0);
        const bool curSnap      = dbgKeys && ((GetAsyncKeyState(g_cfg.snapshotKey) & 0x8000) != 0);
        const bool curMon       = dbgKeys && ((GetAsyncKeyState(g_cfg.liveMonitorKey) & 0x8000) != 0);
        const bool curDump      = dbgKeys && ((GetAsyncKeyState(g_cfg.deepDumpKey) & 0x8000) != 0);

        if (curUiMenu && !prevUiMenu) {
            BotOverlay::ToggleMenu();
        }

        if (curRecToggle && !prevRecToggle) {
            const bool next = !BotController::IsCoverRecEnabled();
            BotController::SetCoverRecEnabled(next);
            if (next && !g_tickHookActive.load(std::memory_order_acquire)) {
                EnsureAiNetTickHookInstalled();
            }
            if (!next) {
                BotController::ResetCoverRecorder();
            }
            Core::Logger::Log("COVER_REC", "CoverRecorder toggled -> %s (F2).", next ? "ON" : "OFF");
            Core::Logger::Flush();
        }
        if (curRecMark && !prevRecMark) {
            if (!g_tickHookActive.load(std::memory_order_acquire)) {
                EnsureAiNetTickHookInstalled();
            }
            BotController::RequestDiagMarkDump();
            BotController::RequestCoverRecMark();
            g_objRecMarkReq.fetch_add(1u, std::memory_order_acq_rel);
            Core::Logger::Log("COVER_REC", "Queued USER MARK (F1).");
            Core::Logger::Flush();
        }
        if (curCoverTest && !prevCoverTest) {
            const bool next = !BotController::IsCoverTestMode();
            BotController::SetCoverTestMode(next);
            Core::Logger::Log("COVER_TEST", "CoverTestMode toggled -> %s (F3).", next ? "ON" : "OFF");
            Core::Logger::Flush();
        }
        if (curBotAi && !prevBotAi) {
            UiToggleAi();
        }

        if (curBody && !prevBody) {
            UiAddEnemyBot();
        }
        if (curPeer && !prevPeer) {
            if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
                UiRespawnDead();
            } else {
                UiAddAllyBot();
            }
        }
        if (curFill6v6 && !prevFill6v6) {
            UiFill6v6();
        }
        if (curHook && !prevHook) {
            if (g_spawnHookActive.load(std::memory_order_acquire)) {
                DisableSpawnObserver("user F8 toggle");
            } else {
                EnableSpawnObserver();
            }
        }
        if (curSnap && !prevSnap) {
            DumpFullSnapshot();
        }
        if (curMon && !prevMon) {
            g_mon.active = !g_mon.active;
            g_mon.initialized = false;
            if (g_mon.active) {
                EnsureDamageHookInstalled();
            }
            Core::Logger::Log("MON", "Live monitor %s", g_mon.active ? "ENABLED" : "DISABLED");
            Core::Logger::Flush();
        }
        if (curDump && !prevDump) {
            DumpDeepHex();
        }

        prevUiMenu    = curUiMenu;
        prevRecMark   = curRecMark;
        prevRecToggle = curRecToggle;
        prevCoverTest = curCoverTest;
        prevBotAi     = curBotAi;
        prevBody    = curBody;
        prevPeer    = curPeer;
        prevFill6v6 = curFill6v6;
        prevHook = curHook;
        prevSnap = curSnap;
        prevMon  = curMon;
        prevDump = curDump;

        const ULONGLONG now = GetTickCount64();
        if (g_isDx11 && g_exeBase != 0) {
            TickHostedLobbyAutoStart(g_exeBase);
        }
        if (AutoTest::IsEnabled()) {
            AutoTest::TryAttachDirectInputInjector();
            const bool inLobby = g_lobbyInHosted.load(std::memory_order_acquire);
            const int lobbyInjected = g_lobbyInjectedBotCount.load(std::memory_order_acquire);
            AutoTest::OnLobbyState(inLobby, lobbyInjected);

            static uintptr_t s_autoTestLobbyObj = 0u;
            if (!inLobby) {
                s_autoTestLobbyObj = 0u;
            } else if (g_cfg.autoTestAutoDeploy && g_lobbyObjTracked != 0u && s_autoTestLobbyObj != g_lobbyObjTracked) {
                s_autoTestLobbyObj = g_lobbyObjTracked;
                if (g_plannedEnemyBots.load(std::memory_order_acquire) == 0 &&
                    g_plannedAllyBots.load(std::memory_order_acquire) == 0 &&
                    (g_cfg.autoTestEnemyBots > 0u || g_cfg.autoTestAllyBots > 0u)) {
                    g_plannedEnemyBots.store(static_cast<int>(g_cfg.autoTestEnemyBots), std::memory_order_release);
                    g_plannedAllyBots.store(static_cast<int>(g_cfg.autoTestAllyBots), std::memory_order_release);
                    Core::Logger::Log("AUTOTEST",
                                      "Auto-triggered hosted lobby bot injection: E=%u A=%u (lobbyObj=0x%08X)",
                                      g_cfg.autoTestEnemyBots, g_cfg.autoTestAllyBots,
                                      static_cast<uint32_t>(g_lobbyObjTracked));
                    Core::Logger::Flush();
                }
            }
        }
        if (AutoTest::IsNullRenderRequested()) {
            if (g_isDx11 && g_exeBase != 0) {
                AutoTest::TryAttachNullRender(g_exeBase);
            }
        } else if (g_cfg.uiOverlayEnabled && g_isDx11 && g_exeBase != 0 &&
            !BotOverlay::IsAttached() && (now - lastUiAttachMs) >= 250ull) {
            lastUiAttachMs = now;
            if (BotOverlay::TryAttach(g_exeBase) && !uiWelcomeShown) {
                uiWelcomeShown = true;
                BotOverlay::ShowToast(
                    IsUiZh() ? L"GRFS PvP Bots v0.38.0 已就绪  [F8] 控制台  [F6] +1敌方  [F7] +1友方  [F12] 6v6"
                             : L"GRFS PvP Bots v0.38.0 Ready  [F8] Menu  [F6] +Enemy  [F7] +Ally  [F12] 6v6",
                    4500u);
            }
        }
        const bool needAutoAttachTick =
            BotController::IsCoverRecEnabled() ||
            (AutoTest::IsEnabled() && g_cfg.autoTestAutoDeploy) ||
            g_lobbyInjectedBotCount.load(std::memory_order_acquire) > 0 ||
            g_plannedEnemyBots.load(std::memory_order_acquire) > 0 ||
            g_plannedAllyBots.load(std::memory_order_acquire) > 0 ||
            g_pendingAddEnemyCount.load(std::memory_order_acquire) > 0u ||
            g_pendingAddAllyCount.load(std::memory_order_acquire) > 0u ||
            g_pendingFill6v6Req.load(std::memory_order_acquire);
        uint32_t autoTestRulesMgr = 0u;
        uint32_t autoTestMatchState = 0u;
        if (lastAiBase != 0 && needAutoAttachTick) {
            const uint32_t rulesMgr = ReadAiSingleton(lastAiBase, Game::AiRva::kNetRulesManagerPtr);
            autoTestRulesMgr = rulesMgr;
            if (rulesMgr != 0u) {
                DisableHostKickersForBots(lastAiBase, rulesMgr);
                Core::SafeRead(rulesMgr + Game::NetRulesOff::kMatchState, autoTestMatchState);
                if (!g_tickHookActive.load(std::memory_order_acquire) && (now - lastAutoRecHookMs) >= 250ull) {
                    lastAutoRecHookMs = now;
                    if (autoTestMatchState >= 4u && autoTestMatchState <= 7u) {
                        EnsureRosterHooksInstalled();
                        if (EnsureAiNetTickHookInstalled()) {
                            Core::Logger::Log("TICK", "Auto-attached main-thread tick hook on match load (rules=0x%08X, state=%u).",
                                              rulesMgr, autoTestMatchState);
                            Core::Logger::Flush();
                        }
                    }
                }
            }
        }
        if (AutoTest::IsEnabled()) {
            if (lastAiBase != 0 && autoTestRulesMgr == 0u) {
                autoTestRulesMgr = ReadAiSingleton(lastAiBase, Game::AiRva::kNetRulesManagerPtr);
                if (autoTestRulesMgr != 0u) {
                    Core::SafeRead(autoTestRulesMgr + Game::NetRulesOff::kMatchState, autoTestMatchState);
                }
            }
            HWND curHwnd = nullptr;
            if (g_isDx11 && g_exeBase != 0) {
                const uintptr_t dxutPtrAddr = (g_exeBase - Game::Dx11Va::kPreferredBase) + Game::Dx11Va::kDxutStatePtr;
                uintptr_t dxutState = 0;
                if (Core::SafeRead(dxutPtrAddr, dxutState) && dxutState) {
                    Core::SafeRead(dxutState + Game::DxutOff::kHwndFocus, curHwnd);
                }
            }
            AutoTest::OnWorkerState(
                lastAiBase, autoTestRulesMgr, autoTestMatchState,
                g_botCount.load(std::memory_order_acquire), curHwnd);
            DWORD exitCode = 0;
            if (AutoTest::ShouldExitProcess(&exitCode)) {
                Core::Logger::Log("AUTOTEST", "Exiting process cleanly with code=%lu.", static_cast<unsigned long>(exitCode));
                Core::Logger::Flush();
                AutoTest::WriteFinalReport();
                TerminateProcess(GetCurrentProcess(), exitCode);
            }
        }
        if (g_mon.active && (now - lastMonTick) >= g_cfg.monitorIntervalMs) {
            lastMonTick = now;
            StepLiveMonitor();
        }
    }

    RemoveOnlineModeUpdateHook("shutdown");
    RemoveRosterHooks("shutdown");
    if (g_playerLoadoutHookActive.load(std::memory_order_acquire)) {
        RemovePlayerLoadoutHook("shutdown");
    }
    if (g_dmgHookActive.load(std::memory_order_acquire)) {
        RemoveDamageHook("shutdown");
    }
    if (g_netPlayerVf18HookActive.load(std::memory_order_acquire)) {
        RemoveNetPlayerVf18Hook("shutdown");
    }
    if (g_playerVf18HookActive.load(std::memory_order_acquire)) {
        RemovePlayerVf18Hook("shutdown");
    }
    if (g_playerVf19HookActive.load(std::memory_order_acquire)) {
        RemovePlayerVf19Hook("shutdown");
    }
    RemovePlayerReplHooks("shutdown");
    if (g_tickHookActive.load(std::memory_order_acquire)) {
        RemoveAiNetTickHook("shutdown");
    }
    if (g_spawnHookActive.load(std::memory_order_acquire)) {
        DisableSpawnObserver("shutdown");
    }
    Core::Logger::Log("SHUT", "Worker thread stopping.");
    Core::Logger::Flush();
    return 0;
}

bool ScanAndPatchPunkBusterDx11(uintptr_t exeBase, int* outPatched, int* outAlready, uint32_t* outExc) noexcept {
    if (outPatched) *outPatched = 0;
    if (outAlready) *outAlready = 0;
    if (outExc) *outExc = 0;
    if (!exeBase) return false;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBase);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(exeBase + static_cast<uintptr_t>(dos->e_lfanew));
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const uintptr_t lo = exeBase;
        const uintptr_t hi = lo + static_cast<uintptr_t>(nt->OptionalHeader.SizeOfImage);
        const auto* sec = IMAGE_FIRST_SECTION(nt);
        const WORD nSec = nt->FileHeader.NumberOfSections;

        int patched = 0;
        int already = 0;
        for (WORD s = 0; s < nSec; ++s) {
            if ((sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0u) continue;
            const uintptr_t secStart = exeBase + static_cast<uintptr_t>(sec[s].VirtualAddress);
            const DWORD rawSize = sec[s].Misc.VirtualSize ? sec[s].Misc.VirtualSize : sec[s].SizeOfRawData;
            if (rawSize < 21u || secStart < lo || secStart + rawSize > hi) continue;

            auto* cur = reinterpret_cast<uint8_t*>(secStart);
            const size_t limit = static_cast<size_t>(rawSize - 21u);
            for (size_t off = 0; off <= limit; ++off) {
                uint8_t* p = cur + off;
                if (p[0] != 0x50u) continue;
                if (p[7] != 0x89u || p[8] != 0x46u || p[9] != 0x08u ||
                    p[10] != 0x3Bu || p[11] != 0xC3u || p[12] != 0x75u ||
                    p[14] != 0x5Fu || p[15] != 0x5Eu || p[16] != 0xB8u) {
                    continue;
                }
                const bool isUnpatched = (p[1] == 0xFFu && p[2] == 0x15u);
                const bool isPatchedAlready = (p[1] == 0x58u && p[2] == 0x31u && p[3] == 0xC0u &&
                                               p[4] == 0x90u && p[5] == 0x90u && p[6] == 0x90u);
                if (!isUnpatched && !isPatchedAlready) continue;

                const uintptr_t strVa = *reinterpret_cast<const uint32_t*>(p + 17);
                if (strVa < lo || strVa + 40u > hi) continue;
                const char* msg = reinterpret_cast<const char*>(strVa);
                if (std::strncmp(msg, "PB Error: ", 10) != 0 || std::strstr(msg, "DLL Load Failure") == nullptr) {
                    continue;
                }

                if (isPatchedAlready) {
                    ++already;
                    continue;
                }
                DWORD oldProt = 0;
                if (VirtualProtect(p + 1, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    static constexpr uint8_t kDisablePatch[6]{ 0x58u, 0x31u, 0xC0u, 0x90u, 0x90u, 0x90u };
                    std::memcpy(p + 1, kDisablePatch, 6);
                    DWORD dummy = 0;
                    VirtualProtect(p + 1, 6, oldProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), p + 1, 6);
                    ++patched;
                }
            }
        }
        if (outPatched) *outPatched = patched;
        if (outAlready) *outAlready = already;
        return true;
    } __except (SehCaptureFilter(GetExceptionInformation(), outExc, nullptr)) {
        return false;
    }
}

void DisablePunkBusterLoads(uintptr_t exeBase) noexcept {
    int patched = 0;
    int already = 0;
    uint32_t exc = 0;
    if (!ScanAndPatchPunkBusterDx11(exeBase, &patched, &already, &exc)) {
        Core::Logger::Log("PB", "PunkBuster guard scan failed (exc=0x%08X).", exc);
        Core::Logger::Flush();
        return;
    }
    Core::Logger::Log("PB", "PunkBuster guard: patched=%d alreadyDisabled=%d", patched, already);
    for (const char* dll : { "pbcl.dll", "pbsv.dll" }) {
        if (GetModuleHandleA(dll) != nullptr) {
            Core::Logger::Log("PB", "Warning: %s was already loaded before DisablePunkBusterLoads!", dll);
        }
    }
    Core::Logger::Flush();
}

} // namespace

void Init(HMODULE selfModule) {
    const std::wstring pluginDir = Core::GetModuleDirectory(selfModule);
    const std::wstring gameRoot = Core::ResolveGameRoot(selfModule);
    g_cfg = Core::LoadConfig(pluginDir + L"GRFS_PvpBots.ini");
    if (!g_cfg.enabled) {
        return;
    }

    g_uiLanguage.store(g_cfg.uiLanguage, std::memory_order_release);
    BotController::SetPluginsDirectory(pluginDir);
    BotController::SetEnabled(g_cfg.botAiAutoStart);
    BotController::SetCoverTestMode(g_cfg.botCoverTestMode);
    BotController::SetCoverRecEnabled(g_cfg.coverRecAutoStart);

    Core::Logger::Init(gameRoot + g_cfg.logFile);
    AutoTest::Init(g_cfg, gameRoot, reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
    HumanRecorder::Init(g_cfg, gameRoot);
    if (g_cfg.disablePunkBuster) {
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (std::wcsstr(exePath, L"DX11") != nullptr) {
            DisablePunkBusterLoads(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
        }
    }
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent) {
        return;
    }
    g_workerThread = CreateThread(nullptr, 0, WorkerProc, nullptr, 0, nullptr);
}

void Shutdown() {
    BotController::SetEnabled(false);
    BotController::ResetCoverRecorder();
    BotController::ResetAll();
    BotController::ShutdownBrainHost();
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_workerThread) {
        WaitForSingleObject(g_workerThread, 3000);
        CloseHandle(g_workerThread);
        g_workerThread = nullptr;
    }
    BotOverlay::Shutdown();
    AutoTest::Shutdown();
    HumanRecorder::Shutdown();
    RemoveOnlineModeUpdateHook("Shutdown fallback");
    RemoveRosterHooks("Shutdown fallback");
    if (g_playerLoadoutHookActive.load(std::memory_order_acquire)) {
        RemovePlayerLoadoutHook("Shutdown fallback");
    }
    if (g_dmgHookActive.load(std::memory_order_acquire)) {
        RemoveDamageHook("Shutdown fallback");
    }
    if (g_netPlayerVf18HookActive.load(std::memory_order_acquire)) {
        RemoveNetPlayerVf18Hook("Shutdown fallback");
    }
    if (g_playerVf18HookActive.load(std::memory_order_acquire)) {
        RemovePlayerVf18Hook("Shutdown fallback");
    }
    if (g_playerVf19HookActive.load(std::memory_order_acquire)) {
        RemovePlayerVf19Hook("Shutdown fallback");
    }
    RemovePlayerReplHooks("Shutdown fallback");
    if (g_tickHookActive.load(std::memory_order_acquire)) {
        RemoveAiNetTickHook("Shutdown fallback");
    }
    if (g_spawnHookActive.load(std::memory_order_acquire)) {
        DisableSpawnObserver("Shutdown fallback");
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
    Core::Logger::Shutdown();
}

} // namespace PvpBots
