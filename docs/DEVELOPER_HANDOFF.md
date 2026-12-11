```yaml
schema: grfs-pvp-bots-handoff/v2
version: "v0.38.0-alpha"
status: "alpha-2pc-and-headless-verified"
target_binary: "Future Soldier DX11.exe (PC v1.8 Uplay) + AICLASS_PC_F.dll"
architecture: "Scheme A — Host-only in-process synthetic PVP players + native engine actuators"
testing_scope: "2-PC Host+Remote Client verified (Win+Mac/CrossOver) + automated headless LAN regression across Pipeline + DLC maps (Riot, Skyline, Palace)"
dx9_support: false
standalone_asi: true
default_ai_policy: 11
reserved_hotkeys: ["VK_F5 (Cross-Com Enhanced / FutureSoldierFix overlay)"]
primary_hotkey: "VK_F8 (DX11 Bot Console UI)"
debug_marker_hotkey: "VK_F1 (Always-on 3D diagnostic snapshot -> GRFS_PvpBots.log)"
```

# GRFS PvP AI Bots — Structured Developer & AI Handoff (`v0.38.0-alpha`)

This document is structured for rapid onboarding by human mod developers and AI coding assistants. Every RVA, struct offset, calling convention, and bug post-mortem below has been verified against `Future Soldier DX11.exe` (preferred base `0x00400000`), `AICLASS_PC_F.dll` (preferred base `0x10000000`), and live runtime logs (`GRFS_PvpBots.log`).

---

## 1. Current State Matrix (What Works vs What Needs Work)

| Subsystem | Status | Verified Behavior | Known Gaps / Caveats |
| :--- | :--- | :--- | :--- |
| **ASI Loader & Startup** | Working (1 PC) | Standalone `GRFS_PvpBots.asi` (x86 C++20 `/MT`), zero dependency on `FutureSoldierFix.asi`; built-in idempotent PunkBuster disabler (`0x00479417`, `0x004799DC`) | DX11 v1.8 only; 4GB LAA patch on `Future Soldier DX11.exe` strongly recommended to prevent OOM with 11 bots |
| **Pre-Match Hosted Lobby Injection** | Working (2-PC) | Injects up to 11 synthetic `SES_cl_Manager_LHHM` slots `(hostPeerId, localSubIdx=1..11)`, supports multiplayer lobby bots (`AllowLobbyBotsInMultiplayer`), pins match host to lobby host (`PinMatchHostToLobbyHost`), auto-triggers countdown | Remote clients may see host-injected bots in custom lobby UI or directly on match start depending on lobby sync timing |
| **2-PC Remote Client Replication** | **Verified (Win + Mac)** | Host wraps `AI_EntityPlayer::vf[19]`, `vt[+0x94] OnPostNetSerialize`, `vt[+0x3EC] CcUpdate`, `vt[+0x408] ActionSync`, and marks `kHeadElemNetVar`/`kHeadVariantNetVar` dirty (`0x19FC10`) so **unpatched** remote clients render bot heads, animations & gunfire | Broad >2-PC / high-latency WAN stress testing still recommended |
| **Optional Secondary Spawns & Anti-Camp** | Verified (`Pipeline`, `Riot`, `Skyline`, `Palace`) | Defaults to stock rules (`AlwaysEnableSecondarySpawns = false`); live `F8` host toggle (`Secondary Spawn Points (Host)` / `[ Default ]` ↔ `[ ON ]`) runs `SetActive(1/0)` (`0x26A780`) and replicates to unpatched clients in `cMenuRespawn`/`TacMap`; adds map-bounds validation against out-of-bounds DLC spawns and natural counter-flank spawn weighting; `RefreshTeamBaseZones` locked to primary bases only | Certain maps contain out-of-bounds secondary spawn group coordinates when forced `ON`; keep `[ Default ]` unless testing anti-camp maps |
| **Tactical AI `V1–V11` (`AiPolicy=11` default, `GRFS_AiBrain`)** | Verified (Unit Tests + Live Match + DLC) | **13/13 unit tests** (`GRFS_AiBrainTests.exe`) + human match forensics + multi-DLC verified; fuses **Bot Warfare** (task stack & stuck recovery), **YaPB** (decaying 3D danger heatmap & multi-lane egress), **SAIN** (directional FOV/acoustic threat memory, rear turn-before-fire, elevation-aware cover scoring), and **Questing Bots** (squad macro objective/role director), plus Iter 1–4 forensic combat upgrades (DBNO `0.27s` median finish, `9.5m` CQB-vs-Cover boundary, no open-ground sprint-lock/suicide grenades, `CoverAdsFire` damage tuck-back `hp < 72`, open-ground evasive strafe) with locked **3A dynamic spatial spread cone** & max-2 Attack Tokens | Staircase/catwalk geometry & non-Conflict modes still benefit from wider map sweeps |
| **Conflict Objectives & Headless AutoTest** | Verified (Zero-Token) | Multi-terminal Conflict (`cGameModeConflict` + `Action 0x46` + `CommitUseCompleted`), terminal switch/re-capture, 360° hacker escort ring; `src/autotest/` runs DirectInput macro + C++ telemetry (no vision tokens) with `spawnMetrics`, `_replay.json`, optional `[MatchRecorder]` human+bot combat replay (`GRFS_HumanMatch_Replay.jsonl` / `Summary.json`, default `false` in public template), and dev `GRFS_AiBrain.dll` live hot-reload sandbox | **Saboteur, Decoy, Siege** objective brains not yet implemented |
| **Post-Match Return to Lobby** | Working | Survives full Lobby -> Match -> Scoreboard -> Return-to-Lobby loop (`v0.35.3` WString fix); watchdog exits cleanly on natural match end | Extended multi-hour endurance still open |
| **DX11 Standalone UI (`F8`) & `F1` Marker** | Working | English default + live EN/ZH toggle, mouse + keyboard navigation, top toast notifications; **`F1` diagnostic snapshot always enabled** | Per-language/UI INI persistence optional (`P2`) |

---

## 2. Repository & Knowledge Base Map

### Source Files (`src/`)
- [src/dllmain.cpp](../src/dllmain.cpp) — Minimal ASI entry calling `PvpBots::Init(hModule)` / `PvpBots::Shutdown()`.
- [src/core/config.hpp](../src/core/config.hpp), [src/core/config.cpp](../src/core/config.cpp) — INI loader (`GRFS_PvpBots.ini`, `[General]`, `[Match]`, `[BotAI]` with `AiPolicy` clamped `0..11`, `[MatchRecorder]`, `UiLanguage`, `DisablePunkBuster`).
- [src/core/mem.hpp](../src/core/mem.hpp), `src/core/mem.cpp` — SEH memory helpers + **`Core::AiClassRef`** RAII `GetModuleHandleExW` pin (critical because `AICLASS_PC_F.dll` unloads/reloads on mode/map changes!).
- [src/core/logger.hpp](../src/core/logger.hpp), `src/core/logger.cpp` — Thread-safe `GRFS_PvpBots.log` writer.
- [src/game/managers.hpp](../src/game/managers.hpp) — All verified `AICLASS_PC_F.dll` RVAs, `Future Soldier DX11.exe` VAs, struct offsets, posture bitmasks, and action IDs.
- [src/probe/pvp_probe.cpp](../src/probe/pvp_probe.cpp) — Runtime supervisor, hooks, pre-match lobby `SES_cl_Manager_LHHM` injection, spawn pipeline (native `0x052C90` + DX11 raycast & map-bounds validation), WString pool management, PunkBuster guard, hotkey polling, UI bridge.
- [src/bot/bot_controller.cpp](../src/bot/bot_controller.cpp), [src/bot/bot_controller.hpp](../src/bot/bot_controller.hpp) — Main-thread Bot AI loop (`TickMainThread`), `V1–V11` tactical brains (`botAiPolicy = 11` default): 3A dynamic spatial cone + max-2 Attack Tokens, DX11 vertical/prone LOS, NavMesh + capsule separation/tangle break, `Action 0x87` cover, `0x12` grenades, `0x46` Conflict hacking, V9–V11 spawn-danger & counter-wave interfaces, forensic combat guards (DBNO precision finish, `9.5m` CQB-vs-Cover split, damage tuck-back, evasive strafe), and always-on `[USER_MARK]` (`F1`) snapshotting.
- `src/ai/` (`V11` Modular AI Brain):
  - [src/ai/brain_c_api.hpp](../src/ai/brain_c_api.hpp), [src/ai/brain_dll_exports.cpp](../src/ai/brain_dll_exports.cpp), [src/ai/brain_host.hpp](../src/ai/brain_host.hpp), [src/ai/brain_host.cpp](../src/ai/brain_host.cpp) — Dev hot-reload C-ABI boundary (`GRFS_AiBrain.dll`); note release `GRFS_PvpBots.asi` statically compiles all `src/ai/`, `src/nav/`, and `src/perception/` sources directly with zero external DLL dependency.
  - [src/ai/task_stack.hpp](../src/ai/task_stack.hpp), [src/ai/task_stack.cpp](../src/ai/task_stack.cpp) — **Bot Warfare** hierarchical goal/task stack (`Engage`, `Cover`, `Objective`, `Flank`, `Retreat`, `Patrol`) and velocity-stall stuck recovery.
  - [src/ai/tactical_brain.hpp](../src/ai/tactical_brain.hpp), [src/ai/tactical_brain.cpp](../src/ai/tactical_brain.cpp), [src/ai/personality.hpp](../src/ai/personality.hpp) — **SAIN** elevation-aware cover scoring, tactical state evaluation, and class/persona tuning.
  - [src/ai/objective_director.hpp](../src/ai/objective_director.hpp), [src/ai/objective_director.cpp](../src/ai/objective_director.cpp) — **Questing Bots** macro squad objective & role director (`Objective`, `Assault`, `Support`, `Flank`).
- [src/nav/danger_grid.hpp](../src/nav/danger_grid.hpp), [src/nav/danger_grid.cpp](../src/nav/danger_grid.cpp) — **YaPB** decaying 3D death-danger heatmap and multi-lane egress routing.
- [src/perception/threat_memory.hpp](../src/perception/threat_memory.hpp), [src/perception/threat_memory.cpp](../src/perception/threat_memory.cpp) — **SAIN** directional FOV + acoustic threat memory (gunshots, sprint footsteps, explosions, ally callouts, close sense).
- [src/autotest/self_test.hpp](../src/autotest/self_test.hpp), [src/autotest/self_test.cpp](../src/autotest/self_test.cpp) — Zero-vision-token headless self-test harness (`GRFS_AUTOTEST=1`), NullRender GPU skip, DirectInput macro runner, locomotion anomaly detectors (`STUCK_MOVE_1S`, `SPIN_LOOP`), A/B combat metrics, `spawnMetrics`, and `_replay.json` spatial export.
- [src/autotest/human_recorder.hpp](../src/autotest/human_recorder.hpp), [src/autotest/human_recorder.cpp](../src/autotest/human_recorder.cpp) — `[MatchRecorder]` human + bot perception/decision & pre-death kill forensics logger (`GRFS_HumanMatch_Replay.jsonl` / `Summary.json`).
- [tests/test_ai_brain.cpp](../tests/test_ai_brain.cpp) — Standalone unit test suite (`GRFS_AiBrainTests.exe`, 13/13 tests covering task stack, danger grid, threat memory, cover scoring, and squad objective allocation).
- [src/ui/bot_overlay.hpp](../src/ui/bot_overlay.hpp), [src/ui/bot_overlay.cpp](../src/ui/bot_overlay.cpp) — Standalone `IDXGISwapChain::Present` DX11 overlay (`F8` menu + toasts + EN/ZH rendering via GDI offscreen `CanvasBuffer`).

### Reverse-Engineering Knowledge Base (`re/` & `docs/`)
- [re/addresses_bot.tsv](../re/addresses_bot.tsv) — Primary machine-readable address & signature table (`279` lines).
- [re/structs.md](../re/structs.md) — Decoded `cEntityManager`, `AI_EntityPlayer`, `cNetPlayer`, `cNetRulesManager`, and "Do Not Repeat" list.
- [re/cover_system.md](../re/cover_system.md) — Baked `cCoverData` / `cCoverNode`, `Action 0x87` vs `Action 0x23`, posture masks.
- [re/objectives.md](../re/objectives.md) — Conflict objective state, `Action 0x46`, `NavPathParams::InitProfile`, native crossings/ladders.
- [re/AI_CAPABILITY_MATRIX.md](../re/AI_CAPABILITY_MATRIX.md) — Engine AI capabilities and native SP/PVP actuator matrix.
- [docs/HISTORY.md](HISTORY.md) — Chronological test & fix log.
- [docs/AI_SELFTEST.md](AI_SELFTEST.md) — AI headless/low-cost automated blind self-test & multi-map 3-pass regression suite ([`scripts/run_ai_map_suite.ps1`](../scripts/run_ai_map_suite.ps1), zero impact on players).

---

## 3. Core Architecture & Lifecycle (How It Works)

### 3.1 Pre-Match Hosted Lobby Injection (`v0.35`–`v0.35.3`)
1. Reads `Dx11Va::kNetModeObjPtr` (`0x00FE9A88`). When the user hosts a Quick Match or Squad lobby (`OnlineModeVtable` `0x00DDCDC4`), `TickHostedLobbyAutoStart` detects the hosted `SES_cl_Manager_LHHM` (`Mode + 0x28`).
2. Installs permanent EXE vtable hooks on `SES_cl_Manager_LHHM`:
   - `vt[+0x5C]` (`IsLocalSlot`, `0x00A53B00`): hides synthetic sub-indices (`localSubIdx >= 1`) from game HUD/slot checks that expect `subIdx == 0` only.
   - `vt[+0x64]` (`GetSlotsByPeer`, `0x00A54150`): provides a clean 16-DWORD temp buffer and filters `subIdx >= 1` when called from `AICLASS_PC_F.dll` (see Critical Invariant #2 below!).
3. Synthesizes virtual session peers `(hostPeerId, localSubIdx = 1..11)` with UID `0x71000001..0x710000FF` and registers them via native session messages so they appear in the pre-match lobby UI and naturally trigger the match start countdown when `sessionCount >= lobbyMin`.

### 3.2 Match Load, Roster Hooks & Entity Spawning
1. As `cNetRulesManager` enters `matchState >= 4`, `pvp_probe.cpp` attaches:
   - `AI_NetworkManager::vf[14]` (`vt[+0x38]`, `0x03C3A0`) — **all entity spawning and Bot AI ticks run synchronously on the game's main thread inside this hook**!
   - `EngineApi::vt[+0x54]` (`AllocWString` / `FreeWString`) & `ApiTable` player name/info lookups for synthetic Bot UIDs `0x71000001..0x710000FF`.
   - `cPlayerDamageState::vt[+0x44]` (`OnDamage`, `0x39D820`), `cNetPlayer::vf[18]` (`0x1F1310`), `AI_EntityPlayer::vf[18/19]` (`0x1C18A0`/`0x1C42D0`), and `vt[+0x3B0]` (`PrepareWeaponLoadout`).
2. After `matchState == 7` settles (`300ms`), Bots deploy one per tick step (`60ms` pacing, enemies queued first):
   - Spawns `cNetPlayer` via `cNetRulesManager::OnPlayerJoined` (`0x093020`).
   - Picks map spawn via `PickMapSpawnPoint`: calls native `AICLASS+0x052C90(nullptr, targetTeam)` first, then falls back to `AI_SpawningPosManager`, validating every candidate through DX11 raycasts (floor below + headroom above) to reject void/underground points.
   - Spawns `AI_EntityPlayer` body via `SpawnReplicatedGAO(bank=0x37, elem=0x64, ownerPeerId=0xFF)` (using `0xFF` so `DX11+0xA51AC0` never marks the Bot as the local player's camera/controller!), sets team/allegiance/character class skin & randomized head, binds `cNetPlayer <-> AI_EntityPlayer`, and registers on `cScoreboardStatsManager`.

### 3.3 Bot AI Controller (`BotController::TickMainThread`, `V11` Default)
- **3A Spatial Cone & Attack Token Director:** Aims at `Spine2` chest center (`targetHead` only if head-only peeked); computes live cone from First-Shot Grace Period, target angular velocity, sustained-fire convergence, and cover exposure ratio. Global director grants max **2 Attack Tokens** (`other shooters` get `3.0x` suppressive spread cone). Accuracy parameters stay strictly locked across `V1–V11`.
- **V11 Modular Brain & Forensic Combat Rules (`botAiPolicy = 11`):**
  - Fuses **Bot Warfare** hierarchical task stack & stall recovery (`src/ai/task_stack.*`), **YaPB** decaying 3D danger grid & multi-lane egress (`src/nav/danger_grid.*`), **SAIN** directional vision/acoustic threat memory & elevation-aware cover scoring (`src/perception/threat_memory.*`, `src/ai/tactical_brain.*`), and **Questing Bots** squad macro objective/role director (`src/ai/objective_director.*`); optional `GRFS_AiBrain.dll` hot-reload in dev (`hot_reload_brain.ps1`) while `GRFS_PvpBots.asi` compiles all modules statically for standalone release.
  - **Forensic Combat Upgrades (Iter 1–4):** Forces DBNO (`targetHp <= 3.0f`) low aim height & close-range precision finish (`0.27s` live median), enforces `9.5m` CQB-vs-Cover doctrine, blocks unarmed open-ground sprint-lock and suicide open-ground grenade pulls, adds proactive `CoverAdsFire` damage tuck-back (`hp < 72`) and open-ground evasive strafing under fire, enforces natural rear-flank turn-before-fire delay (`st.acquiredFromRear`), and validates elevation-aware cover shelter & uphill grenade flush arcs.
- **Perception, Personas & Throwables:** Vision FOV + 180° awareness reduction, acoustic alerts, Sensor Grenade outlines, vertical/prone bone-7 raycasts; distinct `RIF` / `SCT` (longer range/narrower cone) / `ENG` personas, plus `50%` per-life `GrenadeFirst` variant (`1` throwable/life) and sight-lost cover flush (`0.95s` when counter-pushing).
- **Navigation & Stuck Recovery:** `ApiTable[+0x2D14]` (`TaskPathFind`, `Profile 2`), 360° whisker steering, close `<0.92m` capsule separation & `850ms` yield cap, `ORBIT_BREAK` / `TANGLE_BREAK` real 3D anchor rerouting, native crossings (`0x10`/`0x11`), native ladders (`0x2D` with `900ms` settle), `AUTO_VAULT`, and `VOID_FALL_KILL` (`z < minRefZ - 8.5m` for `4.0s`).
- **Optional Secondary Spawns & V10 Anti-Camp Counter-Attack (`botAiPolicy = 10`):**
  - `EnforcePermanentSecondarySpawns` defaults OFF (`AlwaysEnableSecondarySpawns = false`, `[ Default ]`) to keep maps with out-of-bounds secondary spawn groups safe; toggling **Secondary Spawn Points (Host)** to `[ ON ]` in `F8` activates secondary groups (`SetActive(1)` at `0x26A780`) from `matchState 4..7` and reverts any forced groups (`SetActive(0)`) immediately when switched back to `[ Default ]`. `PickMapSpawnPoint` skips dead enemies and scores active buffers (`>= 30–32m`), applies `35s` hot-spawn cooldowns on wiped groups, and latches a `5.5s` `rallySecondaryGrp` (`TryLatchRallySecondaryGroup`) so losing squads counter-attack together instead of trickling 1-by-1.
  - `counterPush` boosts target priority on base/spawn campers, penalizes covers inside clustered `45s` death centroids, and speeds up cover bounding (`220ms`).

---

## 4. Critical Engine Invariants & Crash Post-Mortems (DO NOT REPEAT)

1. **2-PC Remote Animation Desync & Headless Bot Meshes (`v0.36.2`–`v0.37.0`)**
   - *Trap:* Redirecting only `AI_EntityPlayer::vf[19]` (`UpdateRemote -> UpdateLocal`) left bots sliding backward/sideways with missing head meshes on remote clients, because `OnPostNetSerialize` (`vt[+0x94]`), `UpdateCharacterController` (`vt[+0x3EC]`), and `SyncActions` (`vt[+0x408]`) gate NetMove/ActionList serialization on the local-player flag, and `+0x4B88`/`+0x4B78` head NetVars needed dirty marking; host election (`vt[+0x10C]`) could also migrate host off the Bot PC on match start.
   - *Rule:* Keep all 3 replication vtable wrappers, `kMarkNetVarDirty` (`0x19FC10`) calls, and `PinMatchHostToLobbyHost = true` enabled.
2. **Primary Base vs Secondary Deployment Group Zone Bleed (`v0.37.0`)**
   - *Trap:* Activating mid-map Secondary Deployment Locations caused `RefreshTeamBaseZones` to expand enemy No-Go Zones across the entire midfield, triggering false `BASE_LEASH` retreats.
   - *Rule:* Filter `RefreshTeamBaseZones` strictly to child GAOs belonging to `AI_PlayerSpawningPositionGroup`s with `kDefaultActive != 0`.
3. **Synthetic Mid-Air Escape Goals & Ladder Floor-Clipping (`v0.37.0`)**
   - *Trap:* Generating synthetic horizontal `botPos + esc * 14m` patrol goals on elevated catwalks kept bots orbiting (`ORBIT_BREAK`); ending `ladderActive` after `250ms` clipped bots through floors (`z = -10.37`).
   - *Rule:* Break tangles/orbits using real 3D NavMesh anchors (`hasPatrolGoal = false`), require `>= 900ms` settle on `ladderActive`, and retain `VOID_FALL_KILL`.
4. **`config.cpp` Policy Clamps & Watchdog Natural Match Exit**
   - *Rule:* Keep `botAiPolicy` / `autoTestTeam*Policy` upper bounds in `src/core/config.cpp` synced with max policy (`11`); keep `WatchdogProc` handling natural `matchState != 7` match exits (`>= 2.5s` grace) so timed tests don't hang after an early round win.
5. **`AICLASS_PC_F.dll` Same-Base Reload & WString Pool Exhaustion (`v0.35.3`)**
   - *Trap:* The game unloads and reloads `AICLASS_PC_F.dll` on menu/lobby/map transitions — frequently at the **exact same base address** (`0x10000000`).
   - *Post-mortem:* Returning to lobby after a match crashed at `AICLASS+0x2EF0` because `g_origFreeWStr` had been zeroed on reload while `EngineApi::vt[+0x54]` remained hooked, leaking every temporary WString in the fixed-size pool `[0x00FE9488]` until fatal pool exhaustion.
   - *Rule:* **Never** clear `g_origFreeWStr` while `EngineApi::vt[+0x54]` is hooked; retain `kEngineFreeWString = 0x00B9EC20` fallback; detect `AICLASS` reloads via its `.vtable` values rather than module base address alone, and always hold `Core::AiClassRef` around `AICLASS` reads.
6. **Map-Load Stack Overflow in `AICLASS+0x93020` (`v0.35.1`)**
   - *Trap:* `AICLASS+0x93020` calls `SES_cl_Manager_LHHM::vt[+0x64]` (`GetSlotsByPeer`) with only a **4-DWORD stack buffer** (`int32_t outSlots[4]`). With >4 injected lobby bots sharing `hostPeerId`, writing 11 slot indices corrupts the stack and crashes at `EXE+0x651B2B`.
   - *Rule:* Keep the permanent EXE vtable hook on `vt[+0x64]` using a local 16-DWORD buffer and filtering `localSubIdx >= 1` for `AICLASS` callers.
7. **Instant 5-Second Empty-Team Victory Forfeit (`v0.35.2`)**
   - *Trap:* `Adversarial\GameMode\Initial Empty Team Allowed Time` (`AICLASS+0x716B64`) defaults to **`5` seconds**. If bots deploy after `matchState == 7` begins, the match immediately ends in Victory before enemy bots spawn.
   - *Rule:* Raise `AICLASS+0x716B64` to `120u` early (`matchState >= 4`), hook `AI_NetworkManager` at `matchState >= 4`, settle only `300ms`, and **always queue Enemy bots before Ally bots**.
8. **30-Second Bot Auto-Kick (`PingHostKicker` / `MaxIdleTime`)**
   - *Rule:* Zero `AICLASS+0x72690C` (`kEnablePingHostKicker = 0`), `AICLASS+0x7268E0` (`kMaxIdleTime = 0`), and `rulesMgr+0x354 = 0` on every match load.
9. **NEVER Start `Action 0x23` (`cActionCoverEnter`) on Bots**
   - *Trap:* `[ent+0x33E0]` (`cPlayerCover*`) is `nullptr` on Bots, so `Action 0x23` never finishes, permanently trapping bots in a spin-in-place state.
   - *Rule:* Drive cover strictly via `EnterCover` + `SetCurrentCoverHeight` + `AlignToCoverNormal` + `SetCoverPosture` + **`Action 0x87`**.
10. **Slope / Staircase `AUTO_VAULT` Clipping (`v0.36`)**
    - *Rule:* Do NOT trigger `AUTO_VAULT` (`Action 0x10`) unless the bot is genuinely stuck (`consecStuckCount >= 1 || stuckTimerSec >= 0.45f`), Z-delta indicates flat ground (no stairs/ramps), and a far-side vertical open-air raycast (`Z+1.40 -> Z+0.38` at `1.55m` ahead) is clear + solid floor exists below.
11. **PunkBuster Conflict**
    - *Rule:* Keep `[General] DisablePunkBuster = true` (idempotent hook at `0x00479417` and `0x004799DC` on `Future Soldier DX11.exe`).
12. **Hotkey Isolation**
    - *Rule:* **Never bind `VK_F5`** (reserved for Cross-Com Enhanced / FutureSoldierFix overlay). Bot UI uses **`VK_F8`**.
13. **Headless Self-Test vs Steam SDR Relay & Stale LiveCmd (`v0.38.0`)**
    - *Trap:* When public Steam SDR hosts exist (`steam_relay = true` in `crosscom.toml`), `scr=35` menu macros can stall trying to join a remote host; leftover `GRFS_AutoTest_LiveCmd.txt` (`6 EXIT`) causes immediate self-test exit.
    - *Rule:* Temporarily set only the uncommented `steam_relay = false` line in `crosscom.toml` (LAN mode, leaving comment lines intact) during headless tests and restore `steam_relay = true` right after; delete any stale `GRFS_AutoTest_LiveCmd.txt` before launching `run_ai_selftest.ps1`.
14. **V11 Combat Anti-Regression Invariants (`v0.38.0`)**
    - *Rule:* Preserve DBNO (`targetHp <= 3.0f`) low aim-height finish, the empirical `9.5m` CQB-vs-Cover split, open-ground unarmed sprint-lock and suicide-grenade guards, `CoverAdsFire` damage tuck-back (`hp < 72`), open-ground evasive strafing, and natural `st.acquiredFromRear` turn-before-fire delay (no instant 180° snap-kills).

---

## 5. Prioritized Roadmap for Next Developers

1. **`[P0]` Additional Game-Mode Objective Brains (Saboteur / Decoy / Siege)**
   - Conflict (`cGameModeConflict` + terminal rotation/steal) is verified end-to-end across vanilla & DLC maps; extend `BotController` + `ObjectiveDirector` for **Saboteur**, **Decoy**, and **Siege** (`re/objectives.md` already documents `CommitUseCompleted` mode bytes `1..7, 10`).
2. **`[P1]` Full 18-Map V11 Regression Sweep & >2-PC Endurance Testing**
   - `Pipeline` plus DLC maps `Riot`, `Skyline`, and `Palace` passed V11 LAN headless regression; run `scripts\run_ai_map_suite.ps1 -RunsPerMap 3 -DurationSec 120` with `AiPolicy=11` across the full 18-map list (`configs\autotest_conflict_maps.json`).
   - Run multi-hour >2-PC WAN/LAN sessions (Win + Linux/Mac Proton/CrossOver clients) to stress-test `Lighthouse` replication under packet loss.
3. **`[P2]` Tactical Polish & INI Persistence**
   - Persist live `F8` menu toggles (`UiLanguage`, `AiPolicy`, `AlwaysEnableSecondarySpawns`, `[MatchRecorder] Enabled`) back to `GRFS_PvpBots.ini`.
   - DX9 RVA porting (low priority due to 32-bit DX9 VA headroom limits).

---

## 6. Build, Deploy, Self-Test & Live Debugging Workflow

### Build, Unit Tests, Deploy & Packaging
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_and_deploy.ps1 -GameRoot "C:\Path\To\GRFS"
.\build_x86\Release\GRFS_AiBrainTests.exe
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\package_releases.ps1 -Version "v0.38.0"
```

### Zero-Vision-Token Headless Self-Test, Hot-Reload Sandbox & Match Recorder
- See [`docs/AI_SELFTEST.md`](AI_SELFTEST.md) for single-map (`run_ai_selftest.ps1`), `-Team1Policy`/`-Team2Policy` A/B evolution, 18-map regression (`run_ai_map_suite.ps1`), `GRFS_AiBrainTests.exe` unit tests, dev hot-reload sandbox (`scripts\start_live_sandbox.ps1`, `scripts\hot_reload_brain.ps1`, `scripts\live_cmd.ps1`), and `[MatchRecorder]` human+bot combat forensic replay (`GRFS_HumanMatch_Replay.jsonl` / `Summary.json`).

### Logging & Always-On `F1` Coordinate Marker Workflow
- Output log: `<GameRoot>\GRFS_PvpBots.log` (tags: `INIT`, `PB`, `LOBBY`, `PREP_ROSTER`, `SEC_SPAWN`, `SPAWN_POS`, `ROSTER`, `BOT_AI`, `USER_MARK`, `AUTOTEST`, `ERR`).
- **`F1`** is always active in live matches: stand near any issue and press **`F1`** to write `[USER_MARK]` player coords + all live bots' 3D positions, states, cover IDs, and ally distances into `GRFS_PvpBots.log`.
- Set `DebugHotkeysEnabled = true` in `GRFS_PvpBots.ini` only if you also need `F9` (snapshot), `F10` (250ms monitor), or `F11` (hex dump).
