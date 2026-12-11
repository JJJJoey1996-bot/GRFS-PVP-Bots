#include "ai/brain_host.hpp"
#include "core/logger.hpp"

namespace Ai {
namespace {

bool FileTimesEqual(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

} // namespace

BrainHost::~BrainHost() noexcept {
    Shutdown();
}

void BrainHost::SetPluginsDirectory(const std::wstring& pluginsDir) noexcept {
    m_pluginsDir = pluginsDir;
    if (!m_pluginsDir.empty() && m_pluginsDir.back() != L'\\' && m_pluginsDir.back() != L'/') {
        m_pluginsDir.push_back(L'\\');
    }
}

void BrainHost::EnsureInitialized() noexcept {
    if (m_api && m_ctx) return;
    m_api = GetStaticBrainApiV1();
    if (m_api && m_api->createContext) {
        m_ctx = m_api->createContext();
    }
}

void BrainHost::Shutdown() noexcept {
    if (m_api && m_ctx && m_api->destroyContext) {
        m_api->destroyContext(m_ctx);
    }
    m_ctx = nullptr;
    m_api = nullptr;
    if (m_extModule) {
        FreeLibrary(m_extModule);
        m_extModule = nullptr;
    }
    m_hasLastWriteTime = false;
}

bool BrainHost::TryLoadFromLiveDll(const FILETIME& liveFt) noexcept {
    if (m_pluginsDir.empty()) return false;
    const std::wstring livePath = m_pluginsDir + L"GRFS_AiBrain_live.dll";
    const uint32_t nextSlot = m_slotToggle ^ 1u;
    const std::wstring slotPath = m_pluginsDir +
        ((nextSlot == 0u) ? L"GRFS_AiBrain_slot0.dll" : L"GRFS_AiBrain_slot1.dll");

    if (!CopyFileW(livePath.c_str(), slotPath.c_str(), FALSE)) {
        Core::Logger::Log("BRAIN_HOTRELOAD", "CopyFileW failed err=%lu", GetLastError());
        Core::Logger::Flush();
        return false;
    }

    HMODULE mod = LoadLibraryW(slotPath.c_str());
    if (!mod) {
        Core::Logger::Log("BRAIN_HOTRELOAD", "LoadLibraryW failed err=%lu", GetLastError());
        Core::Logger::Flush();
        return false;
    }

    auto getFn = reinterpret_cast<GetBrainApiV1Fn>(GetProcAddress(mod, "GetBrainApiV1"));
    if (!getFn) {
        FreeLibrary(mod);
        Core::Logger::Log("BRAIN_HOTRELOAD", "GetProcAddress(GetBrainApiV1) missing");
        Core::Logger::Flush();
        return false;
    }

    const BrainApiV1* newApi = getFn();
    if (!newApi || newApi->abiVersion != kBrainAbiVersion || !newApi->createContext || !newApi->tickBotBrain) {
        FreeLibrary(mod);
        Core::Logger::Log("BRAIN_HOTRELOAD", "ABI mismatch (got=%u expected=%u)",
                          newApi ? newApi->abiVersion : 0u, kBrainAbiVersion);
        Core::Logger::Flush();
        return false;
    }

    void* newCtx = newApi->createContext();
    if (!newCtx) {
        FreeLibrary(mod);
        Core::Logger::Log("BRAIN_HOTRELOAD", "createContext returned nullptr");
        Core::Logger::Flush();
        return false;
    }

    // Swap cleanly on the game's main thread
    const BrainApiV1* oldApi = m_api;
    void* oldCtx = m_ctx;
    HMODULE oldMod = m_extModule;

    m_api = newApi;
    m_ctx = newCtx;
    m_extModule = mod;
    m_slotToggle = nextSlot;
    m_lastLiveWriteTime = liveFt;
    m_hasLastWriteTime = true;
    ++m_reloadCount;

    if (oldApi && oldCtx && oldApi->destroyContext) {
        oldApi->destroyContext(oldCtx);
    }
    if (oldMod) {
        FreeLibrary(oldMod);
    }

    Core::Logger::Log("BRAIN_HOTRELOAD", "Loaded GRFS_AiBrain_live.dll -> slot=%u reload=%u",
                      m_slotToggle, m_reloadCount);
    Core::Logger::Flush();
    return true;
}

bool BrainHost::PollHotReload(bool forceReload, uint64_t nowMs) noexcept {
    EnsureInitialized();
    if (m_pluginsDir.empty()) return false;
    if (!forceReload && m_lastPollMs != 0ull && nowMs >= m_lastPollMs && (nowMs - m_lastPollMs) < 500ull) {
        return false;
    }
    m_lastPollMs = nowMs;

    const std::wstring livePath = m_pluginsDir + L"GRFS_AiBrain_live.dll";
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(livePath.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }

    if (!forceReload && m_hasLastWriteTime && FileTimesEqual(fad.ftLastWriteTime, m_lastLiveWriteTime)) {
        return false;
    }

    return TryLoadFromLiveDll(fad.ftLastWriteTime);
}

void BrainHost::ResetAll() noexcept {
    EnsureInitialized();
    if (m_api && m_ctx && m_api->resetAll) {
        m_api->resetAll(m_ctx);
    }
}

void BrainHost::ResetBot(uint32_t slotIdx, uint8_t classId) noexcept {
    EnsureInitialized();
    if (m_api && m_ctx && m_api->resetBot) {
        m_api->resetBot(m_ctx, slotIdx, classId);
    }
}

void BrainHost::RecordDeath(uint32_t team, const float pos[3], uint64_t nowMs) noexcept {
    EnsureInitialized();
    if (m_api && m_ctx && m_api->recordDeath) {
        m_api->recordDeath(m_ctx, team, pos, nowMs);
    }
}

void BrainHost::RecordDamage(uint32_t team, const float pos[3], float dmg, uint64_t nowMs) noexcept {
    EnsureInitialized();
    if (m_api && m_ctx && m_api->recordDamage) {
        m_api->recordDamage(m_ctx, team, pos, dmg, nowMs);
    }
}

void BrainHost::RecordEnemySighting(uint32_t observerTeam, const float enemyPos[3], uint64_t nowMs) noexcept {
    EnsureInitialized();
    if (m_api && m_ctx && m_api->recordEnemySighting) {
        m_api->recordEnemySighting(m_ctx, observerTeam, enemyPos, nowMs);
    }
}

void BrainHost::UpdateTeamDirector(const TeamDirectorInput& in) noexcept {
    EnsureInitialized();
    if (m_api && m_ctx && m_api->updateTeamDirector) {
        m_api->updateTeamDirector(m_ctx, &in);
    }
}

RoleAssignment BrainHost::GetRoleAssignment(uint32_t team, uint32_t slotIdx) const noexcept {
    RoleAssignment out{};
    if (m_api && m_ctx && m_api->getRoleAssignment) {
        m_api->getRoleAssignment(m_ctx, team, slotIdx, &out);
    }
    return out;
}

Perception::ThreatEval BrainHost::EvaluatePerception(uint32_t slotIdx, const Perception::PerceptionInput& in) noexcept {
    Perception::ThreatEval out{};
    EnsureInitialized();
    if (m_api && m_ctx && m_api->evaluatePerception) {
        m_api->evaluatePerception(m_ctx, slotIdx, &in, &out);
    }
    return out;
}

BrainCommand BrainHost::TickBot(uint32_t slotIdx, const BotObservation& obs) noexcept {
    BrainCommand out{};
    EnsureInitialized();
    if (m_api && m_ctx && m_api->tickBotBrain) {
        m_api->tickBotBrain(m_ctx, slotIdx, &obs, &out);
    }
    return out;
}

} // namespace Ai
