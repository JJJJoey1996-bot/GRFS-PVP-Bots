# GRFS PVP Objectives & RB Coordination Pathfinder (`AICLASS_PC_F.dll` v1.8)

Compact reference of Conflict objective state/interaction layouts and the RB Coordination tactical pathfinder (`ApiTable+0x2D14` + `NavPathParams::InitProfile`).

---

## 1. Conflict Mode & Objective Entities (`cGameModeConflict`, `vt +0x6DF9E8`)

- **`cNetRulesManager + 0x08` (`GameMode`)**: `vt +0x6DF9E8`, `+0x08 modeByte = 2` (Conflict). `+0x4C` increments on objective capture (`0 -> 0x64` = `+100` score).
- **Conflict Site Entity Pair** (co-located at the objective coordinates, `pGao+0x2C` AABB midpoint):
  1. **`AI_EntityObjectiveBase` (`type_id 81/83`, `vt +0x687118`)**:
     - `+0x88` (`u32` team): `1` = Ghost, `2` = Bodark.
     - `+0x120` (`u32` active state): `0x101` when this site objective is currently active (`0x202` / `0x303` / `0` when inactive/completed).
     - `+0x1B8` (`float` timerSec): live countdown (`> 0.5f && < 3600.0f` when active; `BF800000` = `-1.0f` when inactive).
     - `+0x1CC` (`u32` progress): `0..100` (capture / hack completion percentage).
     - `+0x1D4` (`ptr` `kHudProgressOwnerPtr`): non-null on the site's authoritative `AI_EntityObjectiveBase` that accumulates live `+0x1CC` progress (`0` on the mirrored team marker). Both teams' bots prefer the `+0x1D4 != 0` owner (`+60` score bonus).
  2. **`AI_EntityGameTypeObject` / `AI_UsableObject` (`type_id 52`, `vt +0x6D7200`)**:
     - Paired usable terminal within `<= 2.5m` XY of the active `AI_EntityObjectiveBase` (`handle` at `+0x18`).
     - `+0x164` (`u32` state), `+0x168` (`NetVar<u16>` user container), `+0x174` (`u16` `currentUserHandle`: active hacking player handle, or `0` when free).
     - Note: Some `type_id 81` entries may also exist without a `vt +0x6D7200` terminal; bots prefer active objectives paired with a `vt +0x6D7200` usable terminal.

---

## 2. Native Terminal Interaction Protocol (`cActionUseObject` `ent+0x382C`)

- **`AI_UsableObject::Update` (`0x497470`, `vt[+0x50]` on `+0x6D7200`)**:
  - Checks whether the entity referenced by `usableObj+0x168/+0x174` still has `[userEnt + 0x3874] == usableObj->handle`. If not, clears `usableObj+0x168/+0x174` to `0`.
- **Player Embedded Action (`ent+0x382C`, `vt +0x6801B0`, `cActionUseObject`)**:
  - `+0x3874` (`u16` `PlayerOff::kUseObjTargetHandle`, i.e., `cActionUseObject + 0x48`): target `AI_UsableObject` entity handle.
  - **`AI_EntityPlayer::SetUsableObjHandle` (`0x1D9990`, `void __usercall(eax=ent, ecx=const u16* pHandle) ret 0`)**: writes `[ent+0x3874]` and marks the NetVar dirty (`[ent+0x3836] |= 0x40`, calling `0x16AB40` when ready).
  - **`NetVarU16::Set` (`0x173E80`, `void __usercall(eax=netVarPtr, stack const u16* pVal) ret 4`)**: callee-cleaned `ret 4`; writes `[usableObj+0x168]` (`+0x174`) directly so `AI_UsableObject::Update` binds cleanly and starts ticking `+0x1CC` (`0..100%`).
  - **`AI_EntityObjectiveBase` Progress Pipeline (`0x102159A0..0x10215D10` -> `0x100575C0`)**:
  - `AI_EntityObjectiveBase` calls `0x100575C0(this)` to find an active player whose `ent+0x1FE0` `activeActions` holds **Action `0x46` (`cActionUseObject`, embedded at `ent+0x382C`)** targeting `[act46+0x48] == this` (or paired `usableObj->handle`).
  - It reads `ApiTable[+0x215C](pGao, 0x17)` (`kGaoGetAnimChannelProgress` on GAO animation channel `0x17`, `[0.0f..1.0f]`) combined with objective duration, rounds to `[1..100]`, and writes `[objEnt + 0x1CC]`.
  - **Merely setting `[ent+0x3874]` + `usableObj+0x174` without activating `Action 0x46` keeps channel `0x17` at `0.0f`, pinning progress at `1%`.**
- **Native Activation & Completion (`v0.22` / `v0.23`)**:
  - **Start (`SehStartBotTerminalInteraction`)**: calls `kPlayerStartUseObjAction46` (`0x39A730(ent)`) to push `Action 0x46` into `ent+0x1FE0` and drive GAO channel `0x17`, binds `[act46+0x48]` via `kUseObjActionSetTarget` (`0x4D1B20`), clears `[act46+0x51] = 0`, and syncs `[ent+0x3874]` (`0x1D9990`) + `usableObj+0x168` (`0x173E80`).
  - **100% Event `0xD3` Completion Chain**: for the host local player, `cActionUseObject::OnEventD3` (`0x4D1B70`) calls `AI_UsableObject::OnUseCompleted` (`0x4976C0`), which gates on `player+0x2C & 1` and invokes host commit **`AI_UsableObject::CommitUseCompleted` (`0x497720`, `void __stdcall(void* usableObj, void* netPlayer) ret 8`)**. `CommitUseCompleted` handles all PVP modes (`modeByte 1..7, 10`, incl. Conflict, Decoy, Sabotage, Siege): writes `[usableObj+0x1C0] = netPlayer->handle`, calls **`AI_EntityObjectiveBase::OnCompleted` (`0x215310`)** to award score and advance `+0x120` (`0x101 -> 0x202/0x303`), and dispatches GAO event `0x121`.
  - **Complete (`SehCompleteBotTerminalInteraction`, `v0.23`)**: waits until `elapsedMs >= 2000` AND (`myObj.progress >= 100` OR `animProg >= 0.995f` OR (`peakInteractAnimProg >= 0.88f && (act46St >= 3 || animProg <= 0.05f)`)), invokes `kUsableObjCommitUseCompleted` (`0x497720(usableEnt, netPlayer)`), applies a `2000ms` post-complete cooldown (`interactCooldownUntilMs`), and stops `Action 0x46`. After commit, `usableObj+0x164` transitions `0x07 -> 0x0F` (setting bits `0x08`/`0x10`, checked at `0x10497EF1`); `v0.25` guards `atTerminal` on `(usable+0x164 & 0x18) == 0` so bots do not crouch and re-hack a completed terminal.
  - **Stop (`SehStopBotTerminalInteraction`)**: calls `kPlayerStopUseObjAction46` (`0x399830`, `eax=ent`) and clears `[ent+0x3874] = 0` + `usableObj+0x168/+0x174 = 0`.

---

## 3. RB Coordination Pathfinder & Native Crossing NavMesh Profiles (`ApiTable+0x2D14`)

- The in-game RB Coordination line uses the **exact same `ApiTable+0x2D14` (`nav::TaskPathFind`) engine API** (`4` callers in `AICLASS_PC_F.dll`: `0x0B48F5`, `0x2B2C9D`, `0x5796EC`, `0x5B0174`).
- **`NavPathParams::InitProfile` (`0x2B20E0`, `void __usercall(eax=params5F0, ecx=profileId) ret 0`)** initializes `0x5F0` traversal weights (from config table `0x1073FE94..0x10740064`; `-1.0f` = FORBIDDEN link cost):
  - **Profile `2` (used by `BuildNavPathParams` in `v0.25` and RB at `0x0B48A2`)**: sets `Crossing Outer steeple 0..7` (`+0x08..+0x38`) and **`+0x0C` (`NPC\PathFindProfile\Ladder`)** to **`1.0f` / `20.0f` / `255.0f`**, enabling both high-ledge drop-downs / low-obstacle vaults AND native ladder climbs. (`v0.24` had temporarily disabled `+0x0C = -1.0f` until Action `0x2D` ladder climbing was implemented.)
  - **Profile `0` (`0x102B20E7`)**: sets `+0x00 = 1.0f` (walkable ground/ramps/stairs), `+0x04/+0x14/+0x40/+0x48 = 100.0f`, and `+0x08..+0x3C = -1.0f` (all crossings forbidden).
- **Waypoint Struct (`NavWaypoint28`, `0x1C` bytes per waypoint in `pendingPathObj`)**:
  - `+0x00` (`float[3]`): world position `(x, y, z)`.
  - `+0x0C` (`uint32_t` `linkType`):
    - **Crossing triple**: `wp[k].linkType in [6..13]` -> `wp[k+1].linkType == 5` -> `wp[k+2].linkType in [6..13]`.
    - **Ladder triple**: `wp[k].linkType in {2, 4}` -> `wp[k+1].linkType == 3` -> `wp[k+2].linkType in {2, 4}`.

---

## 4. Native Crossing & Ladder Execution (`Action 0x10 / 0x11 / 0x2D`, `[COVER_REC]` / `[OBJ_REC]`)

- **Native NavMesh Crossing Pipeline (`0x10375DB0..0x10376110`, wired in `v0.24` via `SehTriggerNativeNavCrossing`)**:
  - Resolves a NavMesh crossing triple `(wp0, wp1, wp2)` through **`kComputeCrossingFromNav` (`0x198A60`)** -> outputs `crossType`, `steepleId`, `subAnim`, and `endPos[3]`.
  - If `steepleId != 0xFFFF`, aligns movement dir and invokes **`kPlayerStartVaultAct10` (`0x376EB0`, Action `0x10`, `crossType == 1 || 2`)** or **`kPlayerStartCrossAct11` (`0x377030`, Action `0x11`, `crossType == 4` JumpDown)**, binding `steepleId` (`kAct23SetCoverFlags` `0x1E18E0`), `subAnim` (`0x4C57B0`), `endPos` (`0x4CBBE0`), `anchorPos` (`0x36CFE0` / `0x36CD40`), and `crossDir` (`0x36D080` / `0x36CDE0`).
  - While `Action 0x10`, `Action 0x11`, or `Action 0x2D` (`cActionUseLadder`) is active (`vt` checked in `ent+0x1FE0`), `TickMainThread` suspends free movement/aim/posture overrides so native physics & animations drive traversal cleanly.
- **Native NavMesh Ladder Pipeline (`0x10375080..0x10375220`, wired in `v0.25` via `SehTriggerNativeNavLadder` & `SehTickBotLadderClimb`)**:
  - Resolves `(wp0)` through **`kFindNearestLadder` (`0x36DF70`)** + **`kLadderRefResolve` (`0x36E0B0`)** -> `AI_Ladder*` (`+0x14` `pGao`, `+0x18` `occupied`, `+0x28` `numRungs`).
  - Starts **`kPlayerStartLadderAct2D` (`0x376D30`, `Action 0x2D`, `cActionUseLadder` at `ent+0x3990`, `vt +0x6762C0`)**, binds `[ent+0x2078]` NetVar via **`kPlayerSetLadderGaoKey` (`0x02FA00`)** using `ApiTable[+0x0544]` (`kGaoGetKey`) so Action `0x2D` `OnExit` (`0x4C9DF2`) automatically clears `[AI_Ladder+0x18] = 0` on finish or death, and configures dir (`0x36CF10`), start pos (`0x4875C0` -> `0x36CE80`), numRungs (`0x36CFA0`), `isTop` flags (`0x1E18E0`), `[act2D+0x5E]` (`targetRung = numRungs + 2` for bottom-up climb), and `[act2D+0x58] = 1.0f` climb speed.
  - Because `0x4C99AA` skips input rung-advance on remote/non-local entities unless `flags2C & 1`, `SehTickBotLadderClimb` refreshes `[act2D+0x5E] = targetRung` and `[act2D+0x58] = 1.0f` during phase `3` until the top-exit animation (`0x73`) finishes.
- **High-Ledge Drop-Down (`A` key, `cActionCrossing`, `vt +0x6719B0`)**: 5-slot pool at `ent + 0xB44..0xD94` (stride `0x94`, Action `0x11` runtime / pool IDs `0x3B..0x3F`).
- **Ladder Climb (`X` key / Action `0x2D`, `cActionUseLadder`, `vt +0x6762C0`)**: embedded at `ent + 0x3990` (previously mislabeled `cActionLanding` during drop-down/ladder mixed tests).
- **Low-Obstacle Vault (`cActionVault`, `vt +0x672348`, Action `0x10`)**: embedded at `ent + 0x1BD8` and `ent + 0x1C9C`.
- **RB Dynamic Guidance / Coordination (`cActionCoordination`, `vt +0x6800F0`)**: embedded at `ent + 0x3740`.
