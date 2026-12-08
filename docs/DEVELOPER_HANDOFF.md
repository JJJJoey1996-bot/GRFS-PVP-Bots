```yaml
schema: grfs-pvp-bots-handoff/v1
version: "v0.36.1-alpha"
status: "early-alpha-developer-preview"
target_binary: "Future Soldier DX11.exe (PC v1.8 Uplay) + AICLASS_PC_F.dll"
architecture: "Scheme A — Host-only in-process synthetic PVP players + native engine actuators"
testing_scope: "Single-PC only (extremely limited coverage; 2-PC / remote human joiner testing still required)"
dx9_support: false
standalone_asi: true
reserved_hotkeys: ["VK_F5 (Cross-Com Enhanced / FutureSoldierFix overlay)"]
primary_hotkey: "VK_F8 (DX11 Bot Console UI)"
```

# GRFS PvP AI Bots — Structured Developer & AI Handoff (`v0.36.1-alpha`)

This document is structured for rapid onboarding by human mod developers and AI coding assistants. Every RVA, struct offset, calling convention, and bug post-mortem below has been verified against `Future Soldier DX11.exe` (preferred base `0x00400000`), `AICLASS_PC_F.dll` (preferred base `0x10000000`), and live runtime logs (`GRFS_PvpBots.log`).

---

## 1. Current State Matrix (What Works vs What Needs Work)

| Subsystem | Status | Verified Behavior | Known Gaps / Caveats |
| :--- | :--- | :--- | :--- |
| **ASI Loader & Startup** | Working (1 PC) | Standalone `GRFS_PvpBots.asi` (x86 C++20 `/MT`), zero dependency on `FutureSoldierFix.asi`; built-in idempotent PunkBuster disabler (`0x00479417`, `0x004799DC`) | DX11 v1.8 only; 4GB LAA patch on `Future Soldier DX11.exe` strongly recommended to prevent OOM with 11 bots |
| **Pre-Match Hosted Lobby Injection** | Working (1 PC) | Injects up to 11 synthetic `SES_cl_Manager_LHHM` slots `(hostPeerId, localSubIdx=1..11)`, triggers natural min-player countdown, survives lobby -> match transition | Remote client rendering of pre-match lobby bots on real 2-PC setups is unverified |
| **6v6 Spawning, Weapons & Scoreboard** | Working (1 PC) | Synthetic `cNetPlayer` (`type_id=28`) + `AI_EntityPlayer` (`type_id=8/27`), native class weapons, scoreboard sync, killfeed, auto-respawn (`Shift+F7` manual) | Custom spawns on unseen DLC/multiplayer maps need broader playtesting |
| **Combat, Perception & NavMesh** | Alpha (Single PC) | DX11 `moQueryRayCast` LOS, acoustic perception, smoothed aim (`vt[+0x21C]`), real PVP ballistics (`vt[+0x90/+0x94]`), reload (`0x09`), weapon swap (`0x0B`), grenades (`0x12`), NavMesh `TaskPathFind`, `Action 0x10/0x11/0x2D` crossings/ladders | Edge cases remain on complex map geometry, railings, stairs, prone hitboxes, and ally/enemy CQB crowding |
| **Cover System (`Action 0x87`)** | Alpha (Single PC) | Queries baked `cCoverManager`, snaps without `Action 0x23` freeze, hides crouched behind low cover, peaks/fires, aligns normals | Needs further tuning against awkward wall angles & cover-to-cover transitions |
| **Game Modes & Objectives** | Partial (Conflict only) | Conflict mode (`cGameModeConflict` + `AI_UsableObject` + `Action 0x46` + `CommitUseCompleted`) works on tested maps | **Saboteur, Decoy, Siege** objective logic not yet implemented |
| **Post-Match Return to Lobby** | Working (1 PC) | Survives full Lobby -> Match -> Scoreboard -> Return-to-Lobby loop (`v0.35.3` WString fix) | Repeated multi-round endurance across all maps/modes still needs testing |
| **Multi-PC / Remote Client Sync** | **UNVERIFIED** | Earlier VM LAN test encountered disconnects; P2P Lighthouse replication for bots has not been verified in 2-PC testing on `v0.35–v0.36.1` | **Highest priority (`P0`) for next developer!** |
| **DX11 Standalone UI (`F8`)** | Working (1 PC) | English default + live EN/ZH toggle, mouse + keyboard navigation, top toast notifications | English strings added in `v0.36`; may need minor layout polish across resolutions |

---

## 2. Repository & Knowledge Base Map

### Source Files (`src/`)
- [src/dllmain.cpp](../src/dllmain.cpp) — Minimal ASI entry calling `PvpBots::Init(hModule)` / `PvpBots::Shutdown()`.
- [src/core/config.hpp](../src/core/config.hpp), [src/core/config.cpp](../src/core/config.cpp) — INI loader (`GRFS_PvpBots.ini`, `[General]`, `[Match]`, `[BotAI]`, `UiLanguage`, `DisablePunkBuster`).
- [src/core/mem.hpp](../src/core/mem.hpp), `src/core/mem.cpp` — SEH memory helpers + **`Core::AiClassRef`** RAII `GetModuleHandleExW` pin (critical because `AICLASS_PC_F.dll` unloads/reloads on mode/map changes!).
- [src/core/logger.hpp](../src/core/logger.hpp), `src/core/logger.cpp` — Thread-safe `GRFS_PvpBots.log` writer.
- [src/game/managers.hpp](../src/game/managers.hpp) — All verified `AICLASS_PC_F.dll` RVAs, `Future Soldier DX11.exe` VAs, struct offsets, posture bitmasks, and action IDs.
- [src/probe/pvp_probe.cpp](../src/probe/pvp_probe.cpp) — Runtime supervisor, hooks, pre-match lobby `SES_cl_Manager_LHHM` injection, spawn pipeline (native `0x052C90` + DX11 raycast validation), WString pool management, PunkBuster guard, hotkey polling, UI bridge.
- [src/bot/bot_controller.cpp](../src/bot/bot_controller.cpp) — Main-thread Bot AI loop (`TickMainThread`): perception, DX11 raycast LOS, NavMesh pathing, stuck/slope/vault handling (`AUTO_VAULT`), cover (`Action 0x87`), grenade throws (`0x12`), weapon swap (`0x0B`), Conflict terminal hacking (`0x46`), aiming & firing, and `[COVER_REC]` F1 coordinate recorder.
- [src/ui/bot_overlay.hpp](../src/ui/bot_overlay.hpp), [src/ui/bot_overlay.cpp](../src/ui/bot_overlay.cpp) — Standalone `IDXGISwapChain::Present` DX11 overlay (`F8` menu + toasts + EN/ZH rendering via GDI offscreen `CanvasBuffer`).

### Reverse-Engineering Knowledge Base (`re/` & `docs/`)
- [re/addresses_bot.tsv](../re/addresses_bot.tsv) — Primary machine-readable address & signature table (`279` lines).
- [re/structs.md](../re/structs.md) — Decoded `cEntityManager`, `AI_EntityPlayer`, `cNetPlayer`, `cNetRulesManager`, and "Do Not Repeat" list.
- [re/cover_system.md](../re/cover_system.md) — Baked `cCoverData` / `cCoverNode`, `Action 0x87` vs `Action 0x23`, posture masks.
- [re/objectives.md](../re/objectives.md) — Conflict objective state, `Action 0x46`, `NavPathParams::InitProfile`, native crossings/ladders.
- [re/AI_CAPABILITY_MATRIX.md](../re/AI_CAPABILITY_MATRIX.md) — Engine AI capabilities and native SP/PVP actuator matrix.
- [docs/HISTORY.md](HISTORY.md) — Chronological test & fix log.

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

### 3.3 Bot AI Controller (`BotController::TickMainThread`)
- **Perception:** Enemy detection within `VisionFovDeg` + DX11 `moQueryRayCast` (`0x009A19E0`) chest/head LOS, plus sound alerts (gunshots, sprinting, explosions, ally shouts) and Sensor Grenade outlines (`IntelElement::HandleMsg5B`).
- **Navigation:** `ApiTable[+0x2D14]` (`TaskPathFind`, `Profile 2`), 360-degree whisker/feeler steering, friendly right-hand yielding/cover-seat preservation (`v0.32`), native crossings (`Action 0x10/0x11`), native ladders (`Action 0x2D`), and slope-guarded `AUTO_VAULT` (`v0.36`).
- **Combat:** Distance-scaled aim smoothing, class-varied weapons (`RIF` / `SCT` / `ENG`), `cWeapon::Trigger` + `SpawnBullet`, native `Action 0x09` reload, `Action 0x0B` weapon swap, `Action 0x12` grenade flush against camped targets, and `Action 0x87` cover peek/hide.

---

## 4. Critical Engine Invariants & Crash Post-Mortems (DO NOT REPEAT)

1. **`AICLASS_PC_F.dll` Same-Base Reload & WString Pool Exhaustion (`v0.35.3`)**
   - *Trap:* The game unloads and reloads `AICLASS_PC_F.dll` on menu/lobby/map transitions — frequently at the **exact same base address** (`0x10000000`).
   - *Post-mortem:* Returning to lobby after a match crashed at `AICLASS+0x2EF0` because `g_origFreeWStr` had been zeroed on reload while `EngineApi::vt[+0x54]` remained hooked, leaking every temporary WString in the fixed-size pool `[0x00FE9488]` until fatal pool exhaustion.
   - *Rule:* **Never** clear `g_origFreeWStr` while `EngineApi::vt[+0x54]` is hooked; retain `kEngineFreeWString = 0x00B9EC20` fallback; detect `AICLASS` reloads via its `.vtable` values rather than module base address alone, and always hold `Core::AiClassRef` around `AICLASS` reads.
2. **Map-Load Stack Overflow in `AICLASS+0x93020` (`v0.35.1`)**
   - *Trap:* `AICLASS+0x93020` calls `SES_cl_Manager_LHHM::vt[+0x64]` (`GetSlotsByPeer`) with only a **4-DWORD stack buffer** (`int32_t outSlots[4]`). With >4 injected lobby bots sharing `hostPeerId`, writing 11 slot indices corrupts the stack and crashes at `EXE+0x651B2B`.
   - *Rule:* Keep the permanent EXE vtable hook on `vt[+0x64]` using a local 16-DWORD buffer and filtering `localSubIdx >= 1` for `AICLASS` callers.
3. **Instant 5-Second Empty-Team Victory Forfeit (`v0.35.2`)**
   - *Trap:* `Adversarial\GameMode\Initial Empty Team Allowed Time` (`AICLASS+0x716B64`) defaults to **`5` seconds**. If bots deploy after `matchState == 7` begins, the match immediately ends in Victory before enemy bots spawn.
   - *Rule:* Raise `AICLASS+0x716B64` to `120u` early (`matchState >= 4`), hook `AI_NetworkManager` at `matchState >= 4`, settle only `300ms`, and **always queue Enemy bots before Ally bots**.
4. **30-Second Bot Auto-Kick (`PingHostKicker` / `MaxIdleTime`)**
   - *Rule:* Zero `AICLASS+0x72690C` (`kEnablePingHostKicker = 0`), `AICLASS+0x7268E0` (`kMaxIdleTime = 0`), and `rulesMgr+0x354 = 0` on every match load.
5. **NEVER Start `Action 0x23` (`cActionCoverEnter`) on Bots**
   - *Trap:* `[ent+0x33E0]` (`cPlayerCover*`) is `nullptr` on Bots, so `Action 0x23` never finishes, permanently trapping bots in a spin-in-place state.
   - *Rule:* Drive cover strictly via `EnterCover` + `SetCurrentCoverHeight` + `AlignToCoverNormal` + `SetCoverPosture` + **`Action 0x87`**.
6. **Slope / Staircase `AUTO_VAULT` Clipping (`v0.36`)**
   - *Rule:* Do NOT trigger `AUTO_VAULT` (`Action 0x10`) unless the bot is genuinely stuck (`consecStuckCount >= 1 || stuckTimerSec >= 0.45f`), Z-delta indicates flat ground (no stairs/ramps), and a far-side vertical open-air raycast (`Z+1.40 -> Z+0.38` at `1.55m` ahead) is clear + solid floor exists below.
7. **PunkBuster Conflict**
   - *Rule:* Keep `[General] DisablePunkBuster = true` (idempotent hook at `0x00479417` and `0x004799DC` on `Future Soldier DX11.exe`).
8. **Hotkey Isolation**
   - *Rule:* **Never bind `VK_F5`** (reserved for Cross-Com Enhanced / FutureSoldierFix overlay). Bot UI uses **`VK_F8`**.

---

## 5. Prioritized Roadmap for Next Developers

1. **`[P0]` Two-PC Multiplayer & Remote Client Replication (`Lighthouse` / P2P Sync)**
   - Verify what remote human clients actually see when joining a Bot-hosted match (lobby list sync, entity animations, gunfire/projectiles, damage/hitmarkers, scoreboard kills/deaths, match end).
   - Investigate why an earlier LAN VM test disconnected on match start (`cNetRulesManager` / `NET_cl_Server_LHHM` / `Lighthouse::RSServer` packet serialization).
2. **`[P1]` Broad Multi-Map & Multi-Mode Testing**
   - Stress-test `PickMapSpawnPoint` (`0x052C90` + DX11 raycasts) and staircase/railing navigation across every vanilla + DLC PVP map.
   - Implement objective brains for **Saboteur**, **Decoy**, and **Siege** (`re/objectives.md` notes `CommitUseCompleted` already handles mode bytes `1..7, 10`).
3. **`[P2]` Tactical AI & Combat Polish**
   - Fix prone target hitbox / aim-low compensation against prone human players.
   - Improve cover-to-cover flanking, suppression behavior, and post-vault / post-ladder recovery.
4. **`[P3]` Optional Enhancements**
   - Persistent saving of `UiLanguage` changes from `F8` back to `GRFS_PvpBots.ini`.
   - DX9 RVA porting (currently low priority due to DX9 32-bit VA space pressure).

---

## 6. Build, Deploy & Live Debugging Workflow

### Build & Deploy
- Open an x86-capable Visual Studio 2022 environment (CMake handles generator selection `-G "Visual Studio 17 2022" -A Win32`).
- Run:
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_and_deploy.ps1 -GameRoot "C:\Path\To\GRFS"
  ```

### Logging & `F1` Coordinate Marker Workflow
- Output log: `<GameRoot>\GRFS_PvpBots.log` (tags: `INIT`, `PB`, `LOBBY`, `PREP_ROSTER`, `SPAWN_POS`, `ROSTER`, `BOT_AI`, `COVER_REC`, `ERR`).
- To capture exact 3D map coordinates where a Bot gets stuck or clips:
  1. Press **`F8`** -> set **`Debug Recorder / F1 Marker`** to **`[ ON ]`**.
  2. Stand at the problem spot in-game and press **`F1`** (writes `USER MARK` world position, nearest cover/objective, and recent bot navigation states to `GRFS_PvpBots.log`).
  3. Set `DebugHotkeysEnabled = true` in `GRFS_PvpBots.ini` only if you also need `F9` (manager/entity snapshot), `F10` (250ms spawn/despawn monitor), or `F11` (hex dump).
