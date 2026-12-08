# GRFS PVP AI Bots — Engineering History

## Round 0 (2026-12-07) — Repo Init, M1 Static RE Kickoff & Read-Only Probe
- **Context**: User wants PVP (`Adversarial`) AI Bots for GRFS PC v1.8, prioritizing Scheme A (low overhead, host in-process) if binary obfuscation is low, with a rigorous task breakdown and early M1 feasibility gate.
- **Static RE verified** (via `GRFS-PC-Patch-GitHub\re\out\`):
  - Zero packing/obfuscation; `AICLASS_PC_F.dll` uses clean MSVC x86 `/O2` code with 120 plaintext `Singleton<T>` strings and 33,987 strings.
  - Located key singletons: `AI_NetworkManager` (`AICLASS+0x770ffc`), `cAdversarialManager` (`AICLASS+0x771034`), `cEntityManager` (`AICLASS+0x7711e8`, size `0xee4`), `cNetRulesManager` (`AICLASS+0x7710ec`, size `0x3dc`), `cScoreboardStatsManager` (`AICLASS+0x771118`).
  - Decoded `cEntityManager` core structure (`ctor 0x1019d4d0`, `Lookup 0x1019d810`, `RegisterEntity 0x1019d860`): `+0xF8` 512-slot handle table, `+0x78` active entity vector, `+0x90C` 91 per-type vectors (`type_id 1..91`).
  - Checked `AI_MenuOnLineFakeClient` / `Monkey`: confirmed to be Ubisoft's automated UI/network stress-test script, not PVP combat AI.
- **Deliverable**: Standalone Git repo `GRFS-PVP-Bots` + pure-Win32 read-only live probe `plugins\GRFS_PvpBots.asi` (`F9` snapshot, `F10` live diff, `F11` deep hex dump).

## Round 1 (2026-12-07) — Live 3-Round Capture Analysis & Probe v0.2
- **Live Capture (`GRFS_PvpBots.log`, 3,793 lines, 3 rounds)**:
  - Confirmed PVP active vs null singletons (`cFactionManager`/`cNMEManager`/`AI_TeamMateManager` are all `NULL` in PVP).
  - Captured exact Round 3 grenade throw (`+0x6D37D8` at `14:55:23.606`), death, and respawn (`-DESPAWN 0xB132` + `+SPAWN 0xBD34` of `vtRVA=+0x67F6F8` at `14:55:49.636`).
  - Verified `vtRVA=+0x67F6F8` (`type_id = 8 & 27`, size `0x4C28`) is `AI_EntityPlayer`.
  - Diffed Round 3 before/after respawn dumps: decoded `cScoreboardStatsManager` (`+0x0C`, 16x`0x38`, `+0x20` seconds, `+0x28` deaths `0->1`) and `cNetRulesManager` (`+0x10` match time, `+0x1BC` spawn count `1->2`, `+0x1CC` `cNetPlayer*` vector).
  - Traced `AI_NetworkManager::OnPeerJoined` -> `cNetRulesManager::OnPlayerJoined` (`0x10093020`) -> `InstantiateGAOFromBank` (`0x1009e4e0`) -> `ApiTable[+0x1B04 / +0x0504]` + `cNetPlayer::Init` (`0x101f3f40`).
- **Deliverable (v0.2)**: Upgraded `GRFS_PvpBots.asi` so `F11` dumps `type_id=8` `AI_EntityPlayer` (1024 B + `[pGao+0x24]` 4x4 matrix) and `cNetPlayer*` (512 B + header fields), and added reversible `F8` passthrough spawn observer on `ApiTable[+0x1B04]` and `ApiTable[+0x0504]`.

## Round 2 (2026-12-07) — v0.2 Capture Breakthroughs & M1.4 Experimental Spawner (v0.3)
- **v0.2 Capture (`GRFS_PvpBots.log`, 614 lines)**:
  - `F8` caught exact physical PVP soldier spawn on main thread (`tid=34476`): `bank=0x37 elem=0x0064 flags=0x01 parent=0xFF2FA858 -> gao=0xFF307C10`, followed automatically by gear (`0x39/0x38`), attachments (`0x64`), and primary/secondary weapons (`0x2B`).
  - Verified `cNetPlayer` is `vtRVA=+0x6815E8` (`type_id=28`), `AI_EntityPlayer` health `100.0f` at `+0x16C/+0x178/+0x17C`, world AABB at `[pGao+0x2C]`, and facing basis at `[pGao+0x24]+0x20`.
  - Located `AI_MultiSpawnerPlayer::SpawnEntity` (`AICLASS+0x262930`) and main-thread `AI_NetworkManager::vf[14]` (`AICLASS+0x3C3A0`, slot `+0x38` on vtable `0x63EB38`).
- **Deliverable (v0.3)**: Implemented main-thread `AI_NetworkManager::vf[14]` vtable hook + SEH-guarded `F6` (direct `SpawnReplicatedGAO(0x37, 0x0064)` 4m ahead) and `F7` (`cNetRulesManager::OnPlayerJoined` fake peer join) experiments.

## Round 3 (2026-12-07) — Test 3 Milestone, Crash Root-Cause & v0.4 Clean Enemy Bot Fix
- **Test 3 Observation**: `F6` spawned a full 3D second Ghost soldier (`Ghost_D598`) in front of the player, but threw `0xC0000005`, hijacked camera/input, omitted weapon models/scoreboard entry, and crashed on `F7` or bot cover+grenade.
- **Root Cause Disassembly**:
  - `DX11 0x00A51B0B..0x00A51B2B`: passing `ownerPeerId = 1` (neither `LocalPeerId = 0` nor `0xFF`) called remote-peer lookup `0x00A50EF0` -> `NULL` -> crash at `[eax + 0x80]`, aborting `SpawnReplicatedGAO` before weapon/actor attachment completed. **`0xFF` skips both local ownership and remote-peer lookup.**
  - `AICLASS 0x101C18A0` (`AI_EntityPlayer::vf[18]`): `flags +0x2C` bit `0x01` (`IS_LOCAL_PLAYER`) and `[+0x33D4]/[+0x46FC]` `cNetPlayer` binding caused camera takeover, input sync, and team allegiance (`+0x88`, `+0x1C4`) matching local team (`cNetRulesManager + 0x38`).
- **Deliverable (v0.4)**:
  - Default `TestOwnerPeerId = 0xFF` for both `F6` and `F7`.
  - Reversible `AI_EntityPlayer::vf[18]` hook during `F6` clearing `flags & ~0x01`, assigning enemy team (`+0x88`), and supplying an isolated/dummy `cNetPlayer` (`+0x2D6 = 0xFFFF`).
  - Log rotation (`.prev.log`) and `F10` live HP-change tracking (`HP_CHANGE`).

## Round 4 (2026-12-07) — Test 4 Log Diagnosis & v0.5 (`+0xB0` + `cNetPlayer::vf[18]` Guard)
- **Test 4 Capture (`GRFS_PvpBots.log`, 225 lines)**:
  - `F6` spawned `AI_EntityPlayer` cleanly (`ok=1`, `f=0x5E`, `team=1`, `alleg=2`, zero camera hijack!), **but** `AI_EntityPlayer::vf[18]` threw `0xC0000005` inside `0x101C3526` (`mov edi, [[cNetPlayer+0xB0]]`) because dummy `+0xB0` was `0`, skipping visibility activation (`0x101C3A8E -> 0x101C3C40`).
  - `F7` (`OnPlayerJoined(0xFF)`) completed `ok=1` and spawned a genuine `cNetPlayer` (`vtRVA=+0x6815E8`), **but** with `f=0xFF` (`IS_LOCAL_PLAYER = 1`), causing `cNetPlayer::vf[18]` (`0x101F1310`) to lock the local camera to a corner view.
- **Deliverable (v0.5)**:
  - 16-slot dummy `cNetPlayer` pool with valid `+0xB0` indirection slot (`CreateB0` `0x101F3CF0`).
  - Reversible `cNetPlayer::vf[18]` hook during `F7` clearing `flags & ~0x01` and setting enemy team/uid/peer.
  - Exact SEH `ExceptionAddress` formatting + `>= 512 B` `.prev.log` rotation guard.

## Round 5 (2026-12-07) — Test 5 Breakthroughs & v0.6 One-Click Enemy Bot + Damage/Scoreboard/Weapon Test
- **Test 5 Capture (`GRFS_PvpBots.log`, 819 lines)**:
  - Standalone `F6` (dummy `cNetPlayer`) fixed `0x101C3526` and made the Bot visible, but faulted at `DX11 0x00B774D8` before `cPlayerDamageState` setup — explaining gunless & invincible behavior.
  - `F7` (`OnPlayerJoined(0xFF)`) + `cNetPlayer::vf[18]` hook succeeded cleanly WITHOUT camera lock, created real enemy `cNetPlayer`s + `scoreSlot[1..3]` entries, and allowed subsequent `F6` to complete `AI_EntityPlayer::vf[18]` with `ok=1 exc=0x00000000`!
- **Static RE Verified**:
  - Live HP is `+0x178` (`cHealthComponent + 0x54`), decremented by `0x1000A100` (`ApplyDamage`) and gated by `+0x170` (`+0x4C` bits `0x2`/`0x4`) inside `cPlayerDamageState::OnDamage` (`AICLASS+0x39D820`, vtable slot `AICLASS+0x6C0CAC`).
  - Flash HUD scoreboard update is `cScoreboardStatsManager::SyncToUI` (`AICLASS+0xB7460`, `__stdcall(scoreMgr, peerId)`).
- **Deliverable (v0.6)**:
  - Unified `F6` into a one-click real-`cNetPlayer` + `SyncToUI` + `ok=1` Bot pipeline.
  - Added reversible `cPlayerDamageState::OnDamage` diagnostic hook + fixed `F10` to monitor `+0x178` live HP.
  - Repurposed `F7` to attach primary rifle (`bank=0x2B, elem=0x00DC`) onto the spawned Bot.

## Round 6 (2026-12-07) — Test 6 Core M1 Proven + v0.7 Armed Loadout / Roster Names / Respawn
- **Test 6 Capture (`GRFS_PvpBots.log`, 758 lines)**:
  - User pressed `F6` 3 times -> spawned 3 independent enemy Bots (`0x014D1E90`, `0x017D9030`, `0x3B0262F0`), all completing `AI_EntityPlayer::vf[18]` with `ok=1 exc=0x00000000`, `f=0x5E`, `team=2, alleg=2`, zero crashes, zero camera hijack.
  - User shot and killed all 3 Bots (`hp2: 100 -> 0`) with full genuine kill UI, killfeed, and `cScoreboardStatsManager` updates (`scoreSlot[0]` Score `0->150`, Kills `0->3`; `scoreSlot[1..3]` Deaths `1` each).
  - Remaining M1.5 polish items identified: (1) Bots held no weapons because `cNetPlayer + 0x6F0..0x6F2` == 0 kept `AI_EntityPlayer` weapon FSM (`+0x25C0`) stuck at state `0`; (2) killfeed & Tab scoreboard showed local name / omitted bot rows because `uid=0x7100000X` was missing from `ApiTable` session roster (`+0x3074/+0x308C/+0x3090/+0x30D4`); (3) dead Bots need clean respawn.
- **Static RE Verified**:
  - Weapon loadout FSM `0x10155B30` calls `AI_EntityPlayer::vt[+0x3B0]` (`0x101D1420`) -> `0x101D42E0` checking `cNetPlayer + 0x6F0..+0x6F2`, then sets `+0x2319` bank (`0x2B`) / `+0x230C..+0x230E` weapon elem IDs and advances `+0x25C0` (`0->1->2->3->5->6->7`) to spawn & equip weapons natively via `0x1011A500` -> `0x10155D20`.
  - Scoreboard/killfeed lookup chain via `updateScoreboard` (`0x104607D0`), `0x103EAE40`, `GetPlayerNameByUserId` (`0x100925A0` ret RVA `0x0925B7`), `ApiTable` slots (`+0x3074`, `+0x308C`, `+0x30D4`, `+0x3090`, `+0x3080`, `+0x2E80`, `+0x30C8`, `+0x30F4`, `+0x2EB4`), and `EngineApi::vt[+0x54]` (`FreeWString` `ret 4`).
- **Deliverable (v0.7)**:
  - Set `cNetPlayer + 0x6F0..0x6F2 = 1` + reversible `AI_EntityPlayer::vt[+0x3B0]` hook ensuring Bots populate `+0x2319/+0x230C..+0x230E` and enter weapon FSM cleanly.
  - Added `BotRecord` registry (`Bot 1..16`), `EngineApi::vt[+0x54]` `FreeWString` guard, and 9 reversible `ApiTable` roster hooks (with `_ReturnAddress()` guard on `+0x308C` strictly for `0x100925A0`).
  - Repurposed `F7` to respawn the first dead Bot bound to its existing `cNetPlayer`.

## Round 7 (2026-12-07) — Test 7 Verification, Scoreboard Team Fix (v0.7.1) & M1 Gate Passed
- **Test 7 Capture (`GRFS_PvpBots.log`, 716 lines)**:
  - `F6` spawned `Bot 1` and `Bot 2` (`0x016B2820`, `0x014CCAD0`) with `ok=1 exc=0x00000000`, `team=1` (opposite user `localTeam=2`), `alleg=2`.
  - Both Bots progressed natively to weapon FSM `fsm=7` (`wBank=0x2B w=(0x66,0x70,0xFF)`) and spawned held weapon handles (`wH=(0xFFFF, 0x008D)` and `(0xFFFF, 0x009A)`).
  - Tab scoreboard and killfeed displayed `Bot 1` / `Bot 2` with live updates; `F7` respawned dead `Bot 1` on its existing `cNetPlayer` (`0x016AF0D0 -> 0x015656B0`), and killing it again incremented `Bot 1` Deaths `1 -> 2` cleanly.
  - One remaining UI issue observed: Bots appeared in Team 2's scoreboard column alongside the local player (when local player was Team 2 and Bots were Team 1).
- **Root Cause (`0x10460932..0x10460A75`)**:
  - `updateScoreboard` initializes a 3-byte stack buffer `{0, 0, 1}`, calls `ApiTable[+0x2E80](sessionIdx, out3, 3)`, and reads `out3[0]` as Team ID (`1` = Team 1 column, anything else = Team 2 column). Our stubbed `HookApiGetPlayerInfo2E80` left `out3[0] = 0`, forcing all Bots into the Team 2 column.
- **Deliverable (v0.7.1 — M1 Gate Complete)**:
  - Updated `HookApiGetPlayerInfo2E80` to write `out3[0] = static_cast<uint8_t>(bot.team)`.
  - Added `[BOT_WPN] ... ARMED (fsm=7)` handle logging in `StepLiveMonitor`.
  - Published `docs/FEASIBILITY_REPORT.md` with formal **GO — Scheme A** verdict.

### 2026-12-07 — Test 8 PASSED (M1 Gate Closed) & v0.8 (M2.1+M2.2 Prototype)
- **Live Test 8 Result (PASS)**:
  - `F6` x2 spawned `Bot 1` and `Bot 2` on the opposing enemy team (`team=2, alleg=2`), both visibly holding **primary rifles** (`ARMED (fsm=7)`), both rendered on the opposing enemy faction column of the Tab scoreboard as `Bot 1` / `Bot 2`.
  - Both Bots took real ballistic damage, dropped primary rifles on death, and `F7` cleanly respawned dead `Bot 1` (`Deaths 1 -> 2`).
- **M2.1/M2.2 Static RE Breakthrough**:
  - Confirmed `AI_EntityPlayer` (`+0x67F6F8`) inherits directly from **`AI_EntityHuman`**, sharing `AI_EntityHuman::Update` (`0x10150FB0`), `SetMoveDirection` (`vt[+0x1FC]`, checking capability bit `0x200000` at `+0x210`), `StopMove` (`vt[+0x1F4]`), `SetAimTargetPos` (`vt[+0x21C]`), `GetBonePos` (`vt[+0x110]`), and `GetActiveWeapon` (`vt[+0xF8]`).
  - Decoded `cWeapon::Trigger` (`vt[+0x90]`, `0x1010C790`) + `NativeFireParams` (`0x68` bytes, initialized via `0x10043760`), spawning real projectiles via `AI_ProjectileManager` (`+0x77100C`), plus `NAV_cl_CoverObject` (`DX11 +0xDE0814`) / `cCoverManager` (`+0x6EFD70`) / `MPCover_Arenas` for upcoming M2.3/M3.
- **Deliverable (v0.8 — M2.1 + M2.2 First Live Combat Bot Prototype)**:
  - Added `src/bot/bot_controller.hpp` and `src/bot/bot_controller.cpp`: native `SetAimTargetPos`, `SetMoveDirection` tactical approach/strafe/backpedal, `2s` post-armed grace period, `cWeapon::Trigger` burst-fire/pause FSM with spread jitter, and automatic magazine reload cycle.
  - Added `[BotAI]` config section (`ToggleKey=0x73` F4, `AutoStart`, `AllowFire`, `AllowMove`, `EngageRangeMeters`, `BurstSec`, `BurstPauseSec`, `ReloadSec`, `AimSpreadDeg`).
  - Deployed `GRFS_PvpBots.asi` (`242688` B) and `GRFS_PvpBots.ini` for Test 9.

### 2026-12-07 — Test 9 Analysis, Hybrid Architecture Alignment & v0.9 (Real Ballistics + Locomotion Push)
- **Live Test 9 Result**:
  - Bot armed (`fsm=7`, `30/30 res=150`), fired 130+ visual/audible bursts, reloaded 4x, toggled cleanly with `F4`, and respawned cleanly with `F7`, **but**: (1) bullets dealt 0 damage to local player, and (2) Bot remained stationary (`moved=0.00m`, `actActive=2`).
- **Root-Cause Static RE Verified**:
  - **Zero Damage**: `cWeapon::FireShot` (`0x1010F5E0`) intentionally skips `0x1010FBD0` -> `cWeapon::vt[+0x94]` (`0x1010FFC0`) at `0x1010FB73` in PVP modes when `IS_LOCAL_PLAYER == 0`, waiting for net Event `0x42`, and restores `[wpn+0xF0]` at `0x1010FBA7`. Calling `cWeapon::vt[+0x94]()` directly with `fp` in `[wpn+0xF0]` invokes `AI_ProjectileManager::SpawnBullet` (`0x10047990`) with zero `IS_LOCAL_PLAYER` check.
  - **Zero Movement**: `AI_EntityPlayer` (`actActive=2`) was not running an Action that invokes `0x10162410(ent)` (`cPlayerLocomotionCtrl::vt[+0x20]` `0x102490D0`), leaving `+0x520`/`+0x534`/`+0x450` unconsumed while `0x10153280` cleared `+0x520`.
- **Architecture Alignment**:
  - Benchmarked CoD `Bot Warfare`, SPT-AKI (`BigBrain + SAIN + Waypoints`), and BF3 `fun-bots`; aligned with user on 4-layer hybrid architecture (native body/raycast/cover + hotkey waypoint recorder + custom SAIN-style PVP brain).
- **Deliverable (v0.9)**:
  - Added `SehWeaponSpawnBullet` calling `cWeapon::vt[+0x94]` with saved/restored `[wpn+0xF0]` after each fired shot.
  - Added `SehUpdateLocomotion` (`AICLASS+0x162410`) every armed tick + detailed `MOVE_DIAG` / `MOVE_DIAG_5S` (`loco` fields, `flags2C`, `dt74`, active Action stack vtables).

### 2026-12-07 — Test 10 Analysis & v0.9.1 (Authoritative Damage + Aim Direction + Walk `bFlag=1` + Facing Cone + Finite Reserve)
- **Live Test 10 Result**:
  - `cWeapon::vt[+0x94]` spawned real bullets that hit the local player and drew blood decals, and `Bot` rotated (`dir=(-1.00,0.02)` -> `(-0.85,0.52)`), **but**: (1) hits dealt 0 HP damage, (2) Bot spun at a fixed yaw (~0.02 rad) instead of aiming at the player (`moved=0.00m`), (3) bullets fired even while facing away, and (4) reserve ammo refilled infinitely.
- **Root-Cause Static RE Verified**:
  - **0 Damage**: `AI_ProjectileManager::CreateProjectile` (`0x10045BF4..0x10045C03`) only sets `[proj+0x6EE]=1` (read by `AI_ProjectileManager::Update` at `0x10044CF7` / `0x10044F05` / `0x100450C9` to dispatch damage) if BOTH `fp.b0 != 0` AND `(shooter+0x2C) & 1 != 0`.
  - **Wrong Aim Vector**: `AI_EntityHuman::vt[+0x21C]` (`0x10158550`) is `SetAimDirection(dirX, dirY, dirZ, speed, flags)`, not a world-space point! Passing world coords `(65.8, -3.9, 1.3)` locked `+0x458/+0x45C` near `(0.03, 0.01)`.
  - **0 Movement**: `loco+0x228=0x96` (bit `0x02` set), so `cPlayerLocomotionCtrl::vt[+0x20]` (`0x102491EB`) skipped updating `+0x3C4/+0x3C8` unless `[bot+0x524] != 0` (`SetMoveDirection` arg3 `bFlag = 1`).
- **Deliverable (v0.9.1)**:
  - Set `fp.b0 = 1` and temporarily set `(botEnt+0x2C) |= 1` (with SEH-safe restore) around `cWeapon::vt[+0x94]`.
  - Pass unit `baseAimDir` to `vt[+0x21C]`, pass `bFlag=1` to `SetMoveDirection`, gate `BurstFire` on horizontal facing cone (`dot >= 0.70`), consume real finite `kReserveAmmo` on reload (`out of ammo` once empty), and update startup banner to `v0.9.1`.

### 2026-12-07 — Test 11 Breakthrough (Real PVP Kills) & v0.9.2 (Live Respawn Tracking + `IS_NET_MASTER=1` Body GAO + Forward 360 Turning)
- **Live Test 11 Result**:
  - Real PVP bullets dealt genuine HP damage (`100 -> 62.5 -> 25 -> 0` and `100 -> 55 -> 17.5 -> 0`), killed the local player, incremented scoreboard Kills/Deaths, and eliminated backwards bullets (`dot=0.77..0.94`), **but**: (1) Bot stopped reacting after the local player died & respawned (`0x4533BFC0 -> 0x015BDEE0 -> 0x3C5208E0 -> 0x3C721730`), (2) `moved=0.00m` despite `loco 3C8=0.45, 540=1`, and (3) Bot turned 180° away when player approached `< 5.5m`.
- **Root-Cause Static & Log Analysis**:
  - **Post-Respawn Target Loss**: `g_localPlayerEnt` in `HookAiNetTick` was only refreshed on `F6`/`F7` and went stale when the local player's `AI_EntityPlayer` despawned/respawned.
  - **Still `moved=0.00m`**: `SpawnReplicatedGAO` with `ownerPeerId=0xFF` skipped `DX11 0x00A51B20` (`or byte [netObj+0x6], 1` = `IS_NET_MASTER`), leaving `pGao+0x40=0xA0000003` / `pGao+0x4C=0` (remote network puppet whose root displacement is driven externally rather than integrated locally).
  - **Back-Turning at `< 5.5m`**: In free-walk mode, legs align along `moveDir`, so `moveDir=(-fx,-fy)` physically turned the Bot away from the player.
- **Deliverable (v0.9.2)**:
  - Refresh alive `FindLocalPlayerEntity` every tick in `HookAiNetTick` + scan all live `type_id=8` entities in `SelectTargetEntity`.
  - Query `ApiTable[+0x0FB0]` (`GetLocalPeerId` = `0`) for `SpawnReplicatedGAO` of the Bot **body GAO** only (keeping `OnPlayerJoined` at `0xFF`, and keeping `HookPlayerVf18` clearing `flags2C & ~0x01`), logging `gao40`/`gao4C`.
  - Replace backpedal with forward-biased weave (`3.5..9m`) and slow direct forward turn (`<3.5m`) so the Bot always faces and tracks 360°.
