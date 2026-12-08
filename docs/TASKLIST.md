# GRFS PVP AI Bots — Master Task List

> **Rule**: Always verify **M1 (Go/No-Go Gate)** before writing M2–M5 gameplay/AI systems.

## M0: Engineering Scaffold & Live Runtime Probe (Infrastructure)
- [x] **M0.1** Create standalone `GRFS-PVP-Bots` Git repository, directory layout, `.gitignore`, `AGENTS.md`, `README.md`, `ARCHITECTURE.md`, `TASKLIST.md`, `HISTORY.md`.
- [x] **M0.2** Build initial RE knowledge base (`re/addresses_bot.tsv`, `re/structs.md`, `re/notes/01_player_spawn_chain.md`) and `scripts/re_query.py`.
- [x] **M0.3** Implement pure-Win32 x86 `CMakeLists.txt`, `scripts/build_and_deploy.ps1`, `scripts/clean_deploy.ps1`.
- [x] **M0.4** Implement crash-proof read-only probe `GRFS_PvpBots.asi` (`F9` snapshot, `F10` 250ms live diff monitor, `F11` deep hex dump).
- [x] **M0.5** Compile, deploy to `plugins\GRFS_PvpBots.asi`, verify existing patch files untouched, commit M0 baseline.
- [x] **M0.6 (User Live Test)** Enter solo PVP custom match and capture first `GRFS_PvpBots.log` (`F9` + `F10` + `F11`).

## M1: [CRITICAL GATE — Go/No-Go] Synthetic Interactive PVP Target Bot (Scheme A Proof)
- [x] **M1.1 (Static + Runtime RE)** Identify exact player `type_id` in `cEntityManager` (`type_id=8, 27`, `vtRVA=+0x67F6F8` = `AI_EntityPlayer`, size `0x4C28`) and decode `cScoreboardStatsManager` (`+0x0C`, 16x`0x38`) + `cNetRulesManager` (`+0x1CC` `cNetPlayer*` vector).
- [x] **M1.2 (Static + Runtime RE)** Capture exact `bankIdx`/`elemIdx`/`ownerPeerId` via `F8` spawn observer on `ApiTable[+0x1B04/+0x0504]` (`bank=0x37, elem=0x0064`) and decode `AI_EntityPlayer` / `cNetPlayer` coords, health (`+0x16C/+0x178/+0x17C`), and spawn chain.
- [x] **M1.3 (Static RE)** Trace `Lighthouse::RSServer` / `NET_cl_Server_LHHM` / `AI_NetworkManager` peer slot binding and PVP bullet damage/kill/respawn authority (`cPlayerDamageState::OnDamage`, `cScoreboardStatsManager::SyncToUI`, weapon FSM `+0x25C0`, `ApiTable` UI roster).
- [x] **M1.4 (Live Spike — Test 7 PASSED)** Add main-thread `AI_NetworkManager::vf[14]` hook + `F6`/`F7` experimental spawn commands to instantiate enemy PVP target bots in solo host match:
  - [x] Pass criterion 1: Model spawns on enemy team (`team=1/2, alleg=2`), visible, zero camera hijack (verified Tests 6–7).
  - [x] Pass criterion 2: Shooting deals real ballistic damage and kills with normal killfeed/SFX (verified Tests 6–7).
  - [x] Pass criterion 3: `cScoreboardStatsManager` + Tab UI updates score, kills, deaths, distinct names (`Bot 1..N`), and opposing team column (`v0.7.1`, `out3[0]=bot.team`).
  - [x] Pass criterion 4: Native weapon loadout FSM (`fsm=7`, `wH=(0xFFFF, 0x008D)`) and clean `F7` respawn reusing `cNetPlayer` (verified Test 7, Deaths `1 -> 2`).
- [x] **M1.5 (Decision — GO Scheme A)** Wrote `docs/FEASIBILITY_REPORT.md`: confirmed **GO Scheme A** (Host In-Process Synthetic PVP Player + Tactical AI).

## Approved 4-Layer Hybrid Architecture Roadmap
1. **Body & Actuator Layer (Native Engine Reuse)**: Synthetic `cNetPlayer` + `AI_EntityPlayer`, `cWeapon::vt[+0x90]` + `cWeapon::vt[+0x94]` real PVP ballistics, and native `cPlayerLocomotionCtrl` (`0x10162410` / or per-bot isolated virtual input if needed).
2. **Perception & Cover Layer (Native Queries)**: `moQueryRayCast` (`0xde0ca0`) for anti-wallhack LOS/occlusion + baked map `NAV_cl_CoverObject` (`0xde0814`) / `cCoverManager` cover points.
3. **Navigation Layer (Hybrid Pathing)**: `nav::TaskPathFind` (`0xde05c8`) + hotkey in-game Waypoint/Trace Recorder (`.json`) & A* router per PVP map.
4. **Tactical Brain & Humanization Layer (Custom SAIN-style Layered PVP FSM)**: Staggered-tick layered decisions (Survival/Cover -> Engage/Peek/Flank -> Mode Objectives) + aim smoothing, reaction delay, burst spread, and difficulty presets (never porting SP scripted AI).

## M2: Bot Locomotion & Combat Execution
- [x] **M2.1** *(verified Tests 12–20)* Drive bot position, velocity, yaw/pitch, stance (stand/crouch/ADS), and native `0x4000 | 0x01` Hold-A Tactical Sprint (`6.2–6.6 m/s`, verified Test 20) cleanly via `AI_EntityPlayer::vf[19]` -> `UpdateLocal`, `SetMoveDirection`, `SyncPostureBits`, and `UpdateLocomotion`.
- [x] **M2.2** *(verified Tests 11–20)* Drive smoothed aiming (`SetAimDirection` `vt[+0x21C]`), perception-gated burst firing (`cWeapon::Trigger` `vt[+0x90]`), authoritative PVP ballistic bullets (`cWeapon::vt[+0x94]` with `[proj+0x6EE]=1`), and finite-reserve magazine reload (`cWeapon::Reload` / `StartReload`).
- [x] **M2.3 (Core Done, Polish Ongoing)** Clean Free-Stance tactical cover using `NativeCoverInfo::dir` wall normal + dual-height `moQueryRayCast` (`z+0.78m` / `z+1.48m`) crouch-hide (`0x02`) & physical stand-up / corner-step ADS peek (`0x101`) + pure `0x4000` cover bounding (`v0.14c` awaiting Test 21; dropped raw `225C/2260` & `0x8000`), and Sensor Grenade red outline detection (`IntelElement::HandleMsg5B` + `UpdateSensorOutline`, verified Test 18). Grenade/gadget throwing pending.

## M3: Perception & PVP Navigation
- [x] **M3.1** Native `moQueryRayCast` (`0xde0ca0`) for zero-wallhack LOS checks, cover occlusion, and obstacle feelers.
- [x] **M3.2** Runtime `AI_SpawningPosManager` (`F12` 6v6 team spawns verified Test 19) & `cCoverManager` (`NAV_cl_CoverObject`) queries per loaded PVP map.
- [x] **M3.3 (Baseline Done)** Native `ApiTable[+0x2D14/+0x2D18]` `TaskPathFind` waypoint navigation + stuck/detour steering active; custom map waypoint fallback optional if needed.

## M4: Tactical AI Brain, Squads & Game Modes
- [x] **M4.1 (Core Done)** Layered tactical FSM: Patrol -> EngageOpen -> MoveToCover -> InCoverHidden -> CoverPeekFire + Auto-Respawn & `F7` RespawnAll + 30s multi-bot PingHostKicker guard (`0x72690C = 0`, verified Test 19) + Match-2/3 same-base reload hook guard (`v0.14b`, verified Test 20).
- [x] **M4.2 (Core Done)** Human-like aim smoothing, reaction delay, FOV/LOS perception, spread, and 3-class tuning (`RIF`/`SCT`/`ENG` + diverse class weapons verified Test 19).
- [ ] **M4.3 (In Progress — v0.15 / v0.17-covertest)** Distinct faction/class character models + randomized heads/variants (`v0.15`: `Ghost 0x64..0x7A` / `Bodark 0xC8..0xDE` + `st_CharacterBodySpec`/`HeadSpec`/`HeadVariantSpec`), dead corpse + dropped weapon cleanup (`v0.15` `DestroyGAO`), and **`v0.17-covertest` Native Cover Verification Mode** (`BotCoverTestMode` default ON, `F3` live toggle, tight `<=0.28m` snap + cover slot reservation, strict dual chest/head Low/High classification, Phase 5 native Cover ADS Peek `+0x225C/+0x2260`, and long-range `6–18m` tactical-Rush cover-to-cover transfer; baked `985`-node DB & pose tables documented in `re/cover_system.md`); AI grenade/gadget throwing & mode objectives (Conflict, Decoy, Siege, Saboteur) remaining.

## M5: Multiplayer Sync, Polish & Patch Merge
- [x] **M5.1** Verified **Test 21** (`v0.14c`: clean Free-Stance cover crouch-hide, physical low/high peek, zero mid-air leaning or frame-1 freeze); **Test 22** (`v0.15`: corpse/drop cleanup + distinct models + higher cover frequency); **Test 24 pending** (`v0.17-covertest`: tight wall snap, strict low/high, native cover ADS peek, long cover transfer).
- [ ] **M5.2** Two-PC test with human joiners: verify/fix `Lighthouse` replication so joiners see bots, animations, gunfire, hits, and scoreboard identically.
- [ ] **M5.3** Merge clean module into `FutureSoldierFix` + F5 Overlay UI (`docs/TASKLIST.md` M5 gate).
