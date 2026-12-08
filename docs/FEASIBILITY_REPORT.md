# M1 Go/No-Go Feasibility Report — Scheme A Verified

- **Project**: `GRFS-PVP-Bots` (Tom Clancy's Ghost Recon: Future Soldier PC v1.8)
- **Date**: 2026-12-07
- **Decision**: **GO — Scheme A (Host In-Process Synthetic PVP Player + Tactical AI)**

---

## 1. Executive Summary

Scheme A has passed every M1 gate criterion in live gameplay Tests 1–7 inside `Future Soldier DX11.exe` (`AICLASS_PC_F.dll`).  
We can cleanly create independent, enemy-team synthetic PVP players (`cNetPlayer` + `AI_EntityPlayer`) in-process on the host without camera hijack, input bleed, or crashes, with full native support for:
- Enemy team allegiance (`team` opposite `cNetRulesManager + 0x38`, `alleg = 2`), ballistic hit detection, live HP (`+0x178`), kill UI/SFX/killfeed, and dropped weapon pickups.
- Live `cScoreboardStatsManager` scoring (+50 pts / Kill / Death tracking) and Flash HUD Tab scoreboard / killfeed rendering under distinct names (`Bot 1..N`) separated into the enemy team column (`v0.7.1`).
- Native weapon loadout initialization (`AI_EntityPlayer + 0x25C0` FSM advancing `0 -> 7`, weapon entity handle bound at `[+0x22F8]`).
- Clean dead-bot respawn (`F7`) reusing the existing `cNetPlayer` and persistent scoreboard slot (Deaths incrementing `1 -> 2`).

---

## 2. Empirical Evidence (Tests 1–7)

| Milestone / Criterion | Verification & Technical Proof | Status |
| :--- | :--- | :--- |
| **Binary & Obfuscation Audit** | `AICLASS_PC_F.dll` is unencrypted MSVC x86 `/O2` with RTTI & plaintext `Singleton<T>` strings (`33,987` strings); `cEntityManager`, `cNetRulesManager`, `cScoreboardStatsManager`, `AI_NetworkManager` decoded statically and in live dumps. | Passed |
| **Independent `cNetPlayer` Creation** | `cNetRulesManager::OnPlayerJoined(rulesMgr, 0xFF)` (`AICLASS+0x93020`) + `cNetPlayer::vf[18]` (`+0x1F1310`) hook clearing `flags & ~0x01` creates real enemy `cNetPlayer` (`vt +0x6815E8`, `type_id = 28`) without corner-camera lock (`ownerPeerId = 0xFF` safely skips DX11 remote peer lookup at `0x00A51B0B`). | Passed |
| **Independent `AI_EntityPlayer` Body** | `ApiTable::SpawnReplicatedGAO(0x37, 0x0064, 0xFF, mat, nullptr, 0x01)` + `AI_EntityPlayer::vf[18]` (`+0x1C18A0`) hook (`flags & ~0x01`, `team = enemyTeam`, bound to pending `cNetPlayer`) spawns visible enemy soldiers (`f=0x5E, team=1/2, alleg=2`) with zero camera hijack or synced input (Test 6 & 7: `ok=1 exc=0x00000000`). | Passed |
| **Ballistic Damage, Kill & Loot** | `cPlayerDamageState::OnDamage` (`+0x39D820`, `ret 8`) decrements `cHealthComponent` live HP `+0x178` (`100.0 -> 58.83 -> 17.67 -> 0.00`), triggers native killfeed, UI banner, sound effects, and spawns dropped weapon pickups (`vt +0x667160`). | Passed |
| **Native Weapon Loadout (`fsm=7`)** | Setting `cNetPlayer + 0x6F0..+0x6F2 = 1` (`0x101D42E0`) and hooking `AI_EntityPlayer::vt[+0x3B0]` (`+0x1D1420`) populates `wBank = 0x2B` / `w = (w0, w1, w2)` and advances `+0x25C0` to `7` (`fsm=7`, weapon handles at `[+0x22F8]`: `wH=(0xFFFF, 0x008D)` observed in Test 7). | Passed |
| **Distinct Bot Names & Scoreboard** | `cScoreboardStatsManager` (`+0x771118`) updates Score (`+0x0C`), Kills (`+0x24`), and Deaths (`+0x28`); reversible `ApiTable` hooks (`+0x3074`, `+0x308C` return-addr guarded for `+0x0925B7`, `+0x30D4`, `+0x3090`, `+0x2E80` writing `out3[0]=bot.team`) + `EngineApi::vt[+0x54]` guard show `Bot 1..N` in killfeed and on the opposing team scoreboard column (`v0.7.1`). | Passed |
| **Clean Respawn (`F7`)** | Spawning a new `AI_EntityPlayer` bound to a dead Bot's existing `cNetPlayer` keeps `uid` and `cScoreboardStatsManager` continuity intact (Test 7: `Bot 1` respawned on `0x016AF0D0`, killed again, Deaths incremented `1 -> 2`, zero crash). | Passed |

---

## 3. Key Risks & Mitigation Plan (M2–M5)

1. **M2 (Locomotion, Aiming & Firing Control)**:
   - *Risk*: Bots currently stand idle and hold/equip secondary `wH=(0xFFFF, 0x008D)` unless primary slot `0` finishes transitioning or active slot is selected (`+0x22FC`); movement/aim/fire on non-local `AI_EntityPlayer` (`flags & 0x01 == 0`) cannot rely on local player keyboard/mouse polling.
   - *Mitigation*: Inspect `AI_EntityPlayer` FSM (`"Free Base Move"`, `"Free Base Aim"`, `+0x3270` blackboard / `+0x33C4` input state) and `INP_cl_SimulatedInputManager` (`DX11 0x00DA513C`) / `cWeapon` trigger (`0x10111550`) to inject synthetic movement vectors, aim pitch/yaw, primary weapon selection (`+0x22FC`), and fire/reload inputs cleanly per Bot on host main thread.
2. **M3 (World Perception & PVP Navigation)**:
   - *Risk*: PVP maps lack baked NPC ground NavMeshes.
   - *Mitigation*: Wrap native `moQueryRayCast` (`DX11 0x00DE0CA0`) for line-of-sight and ground checks, harvest runtime `AI_SpawningPosManager` / `NAV_cl_CoverObject` (`0x00DE0814`) / `AI_EntityGameTypeObject` objectives, and build a lightweight waypoint + A* graph per PVP map.
3. **M4 (Tactical FSM & Game Modes)**:
   - *Risk*: Mode-specific rules (Conflict, Decoy, Siege, Saboteur vs TDM) and difficulty fairness.
   - *Mitigation*: Start with TDM tactical FSM (Patrol -> Engage -> Seek Cover -> Peek/Fire -> Reload -> Respawn) with human-like reaction delay / spread / FOV cones, then add objective weights.
4. **M5 (Multiplayer Sync & `FutureSoldierFix` Integration)**:
   - *Risk*: Remote joiners in LAN/Online host matches must see Bot actions, gunfire, hits, and scoreboard names consistently.
   - *Mitigation*: Perform two-PC replication testing (`Lighthouse::RSServer` / `NET_cl_Server_LHHM`) and merge the verified `PvpBots::Init()` module into `FutureSoldierFix.asi` with F5 Overlay controls (`Add/Remove Bot`, `Difficulty`).
