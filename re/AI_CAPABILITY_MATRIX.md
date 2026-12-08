# GRFS AI Capability Matrix & Campaign Parameter Reference (`AICLASS_PC_F.dll` v1.8)

Unified reference catalog for `GRFS-PVP-Bots` (MCP-style observation/action/tuning master table).  
All RVAs, offsets, and campaign default values below are verified against `AICLASS_PC_F.dll` (preferred base `0x10000000`), `src/game/managers.hpp`, and `src/bot/bot_controller.cpp` (`v0.30-fix-freeze-speed-stairs`).

---

## 1. Sensor & World-State Read Channels (Observation Space / `get_*`)

| Capability / Channel | Status | Native Binding / Source (`AICLASS_PC_F.dll` / `DX11.exe`) | Current Usage (`v0.27`) |
| :--- | :--- | :--- | :--- |
| **Actor State** (`pos`, `facing`, `head bone 7`, `hp`, `alive`, `team`, `classId`, `ammo`) | **WIRED** | `AI_EntityPlayer`: `vt+0x70` (`GetPos`), `vt+0x78` (`GetDir`), `vt+0x110` (`GetBonePos`), `+0x178` (`hp`), `+0x170` (`alive`), `+0x88` (`team`), `cWeapon` `+0x17E`/`+0x17C` | Full per-tick read (`bot_controller.cpp`) |
| **Physics LOS & Wall Raycast** | **WIRED** | DX11.exe: `0x9A19E0` (`Submit`), `0x6996B0` (`Flush`), `0x6996D0` (`IsReady`), `0x6996F0` (`GetHits`) | Target LOS (`100ms` cache), 3-ray cover peek check, CQB backpedal wall check |
| **Native NavMesh Path & Crossing Links** | **WIRED** | `ApiTable` `+0x2D14` (`Request`), `+0x2D18` (`Release`), `linkType`: `2/4`=ladder entry/exit, `3`=ladder shaft, `5`=crossing, `6..13`=vault/jumpdown | Path steering + Action `0x10` / `0x11` / `0x2D` triggers |
| **Native Cover Mesh (`cCoverManager`)** | **WIRED** | `[AICLASS+0x7713A4]`, `ApiTable` `+0x2B38` (`FindInCylinder`), `+0x2B3C` (`GetInfo`), `EngineApi->vt[+0x30]` | `22m` cylinder cover search + reservation + high/low + 3-ray peek check |
| **Conflict Objective & Usable Terminal** | **WIRED** | `cEntityManager` `type_id=81,83` (`AI_EntityObjectiveBase`) & `52` (`AI_EntityGameTypeObject`), `UsableObj` `+0x164` (`&0x18` lock), `+0x174` (`userHandle`) | Designated hacker selection, terminal hack/defend (`Action 0x46`) |
| **Team Spawn Base / No-Go Zones** | **WIRED** | `[AICLASS+0x771014]` (`AI_SpawningPosManager`), `+0x04` count, `+0x0C` entries (`+0x18` enabled, `+0x1C` pos, `+0xB4` team) | Dynamic per-team spawn AABB + `10m..11m` enemy-base leash & forced retreat |
| **Sensor Grenade Outline Intel (`Msg 0x5B`)** | **WIRED** | `Sensor` `vt+0x69E428`, `kIntelHandleMsg5B = 0x298E30`, `ent+0x2A78` (`IntelElement`, `+0x04` bits `0x80000`/`0x100000`) | Local red outline & spotted state sync |
| **Local Player Pose / Priority** | **WIRED** | `cNetRulesManager + 0x64`, `localPlayerEnt` Pos/Team | Friendly avoidance & highest yield priority (`100`) |
| **Auditory Stimulus Bus** (Gunfire / Silencer / Sprint / Explosion / Ally Shout) | **WIRED** | Live `cWeapon` mag-delta shot detection + `AI_EntityHuman` `+0x226C`/`+0x520` sprint/cover-swap + `AI_EntityThrown` (`0x694E50`) | Full SP-style auditory alerting & sector turn (`botHearGunshotMeters`, `botHearSprintMeters`, `botAllyShoutMeters`) |
| **Target In-Cover & Last-Known Suppression Edge** | **WIRED** | Enemy `lastKnownTargetPos` + `+1.42m` crest raycast guard (`botCoverSuppressSec`) | Triggers Cover Suppression Fire & tracks stationary camp duration for Frag Flush (`Action 0x12`) |
| **Native `Player Suppression` Gauge Read** | **READY_TO_WIRE** | `[AICLASS + 0x725E78..0x725FDC]` tweak table & per-player suppression component | Lets bots react natively when heavily suppressed (`>= 60` PVP / `3` Camp) by ducking/blind-firing |
| **Danger / Thrown Grenade Evade** | **WIRED** | `AI_EntityThrown` (`type_id=16,17,26`, `vt+0x694E50`) filtered by `> 1.2m` from alive player belts | Alerts nearby bots (`botHearExploMeters`) and evades live detached grenades within `5.5m` |
| **Optical Camo / Stealth State** | **READY_TO_WIRE** | `State\AllowCamo` / entity camo bit (`Soldier\Detection\Range\CIS Super Camo` = `5.0m`) | Adjusts visual detect range (`5m` cloaked vs full range) and Intel Grenade counterplay |
| **`AI_TacticPosition` / `AI_FightAreaDestination` / `AI_DestructibleCover`** | **PENDING_RESEARCH** | `AICLASS_PC_F.dll` spatial classes (`0x7400CC`, etc.) | Milestone B cover-cluster graph & lane extraction |

---

## 2. Native Actuator & Action Channels (Action Space / `act_*`)

| Action / Capability | Status | Engine Mechanism / Action ID / Offset | Notes & Constraints |
| :--- | :--- | :--- | :--- |
| **Move Walk / Jog / Sprint-Rush** | **WIRED** | `vt+0x1FC` (`SetMoveDirection`), `vt+0x1F4` (`StopMove`), `kPlayerSyncPostureBits = 0x15CB50`, `0x4000` (`cActionPlayerRush`) | Requires `kMoveCapabilityFlags` (`+0x210`) bit `0x00200000` unlocked |
| **Aim Direction & Aim Mode (Hip / ADS / Irons)** | **WIRED** | `vt+0x21C` (`SetAimPos`), `vt+0x248` (`SetAimMode`: `0=hip, 1=ADS, 2=irons`), `vt+0x214` (`SetAimEntity`) | Smoothed yaw/pitch turn rate + micro-sway |
| **Fire & Authoritative PVP Projectile** | **WIRED** | `cWeapon::vt[+0x90]` (`Trigger`), `vt[+0x94]` (`SpawnBullet`), `NativeFireParams` (`b0=1`) | Authoritative damage on PVP host |
| **Native Weapon Reload (`Action 0x09`)** | **WIRED** | `kPlayerStartReload = 0x16B3E0` (`void* __stdcall(ent)`) | Native reload animation + mag refill |
| **Low-Obstacle Vault (`Action 0x10`)** | **WIRED** | `ent+0x1BD8` (`kVaultAction10Obj`), `linkType 6..13` + `5` crossing triple | Triggered automatically by NavMesh crossing triple |
| **High-Ledge JumpDown (`Action 0x11`)** | **WIRED** | `linkType 6..13` + `5` crossing triple (`dz < -0.55m`) | Verified native drop-down from elevated platforms |
| **Climb Ladder (`Action 0x2D` `cActionUseLadder`)** | **WIRED** | `ent+0x3990` (`kLadderAction2DObj`, `vt+0x6762C0`), `linkType 2/4` + `3` triple | Locks `AI_Ladder+0x18` during climb; timeout skip on busy ladder |
| **Native Cover Enter / Slide / Peek / Blindfire / Leave** | **WIRED** | `Action 0x87` (`ent+0x3F34`, `0x3952F0`), `Action 0x23` (`ent+0x3524`, `0x3950F0`), `kHumanAlignToCoverNormal` (`0x1613D0`) | 3-ray peek validation (`canOverTop`, `canCornerRight`, `canCornerLeft`); `0x8000` (`CoverSwap`) disabled in combat to prevent exaggerated snap |
| **Conflict Terminal Hack (`Action 0x46` `cActionUseObject`)** | **WIRED** | `ent+0x382C` (`kUseObjActionObj`), `+0x3874` (`targetHandle`), post-complete `(usable+0x164 & 0x18)==0` | Full progress sync & clean exit; designated hacker skips grenade distractions |
| **Crouch & Prone** | **WIRED / READY** | `kPlayerSetCrouch = 0x156DD0`, posture mask `0x02` = Crouch (`des1=0x3`), **`0x800` = Prone** (`des1=0x801`) | `0x800` Prone bit verified from Mark 4 F1 recording (`0x02` Crouch already synced) |
| **Cover Suppression Burst Fire** | **WIRED** | Reuses `Fire` + `ADS`, aimed `~1.42m` above `lastKnownTargetPos` crest (`dist >= 5m`, wall-raycast guarded) | Generates real bullet whistling (`WhistlingRadius`) & native `Player Suppression` gauge buildup |
| **Throw Grenade (`Action 0x12`)** | **WIRED** | `ent+0x3B6C` (`vt+0x680218`): `vt[+0x298](&h)` -> `Start 0x39C5F0` -> `GetThrowMode 0x15D700` (fallback `0x0A` Frag) -> `Configure 0x39A8D0` (`[act12+0x77]=0`) -> `StopConflicting 0x07F0E0` | Decoded from Mark 1 F1 recording; guarded by `0x0A` Frag fallback + `1800ms` force-cancel timeout against `st=2` deadlock |
| **Swap Weapon (`Action 0x0B`)** | **WIRED** | `ent+0x0A54` (`vt+0x671540`), wrapper `0x159500` (`Start 0x16BAD0`), reads `ent+0x22FC` (`activeWeaponSlot`) | Decoded from Mark 3 F1 recording; swaps to pistol mid-CQB when primary mag hits `0` |
| **Secondary Gadget Equip & Deploy (`Action 0x49` / `0x4A`)** | **DECODED** | `Action 0x49` (`ent+0x1A34`, `vt+0x6E0BB0`, `Start 0x16C5B0`, wrapper `0x15A5F0`) + `Action 0x4A` (`ent+0x1A6C`, `vt+0x6E0C10`, `Start 0x16C700`, wrapper `0x15A650`) | Decoded from Mark 2 F1 recording (ammo box / secondary equipment placement) |
| **Melee / CQB Stealth Takedown (`Action 0x53`)** | **DECODED** | `Action 0x53` (`ent+0x3ADC`, `vt+0x680548`, `Start 0x182F40`, `act53+0x3C..44` targetPos, `+0x48` handle, `+0x4C` ent); stealth F1 also logged **`Action 0x05`** (`ent+0x3B2C`, `vt+0x67FBF8`) & **`Action 0x09`** (`ent+0x3740`, `vt+0x6800F0`); `Action 0x40` (`ent+0x3600`, `vt+0x680088`) = flinch | Confirmed across Mark 6/9 and v0.29 stealth assassination F1 marks; `Action 0x53` + `0x05`/`0x09` SEH primitives ready |
| **Shoulder Swap** | **CONFIRMED_LOCAL_ONLY** | Camera-only descriptor (`Left Shoulder Descriptor ID`); body left/right in cover handled by `SehUpdateNativeCoverSide` | Mark 5 F1 recording verified `229C` / Action slots unchanged by camera shoulder swap |
| **Revive Downed Teammate (`eActionRevive` / `eActionHeal`)** | **NEEDS_F1_RECORDING** | `eActionRevive`, `Data Mugging\Revive or hack range` (`0x6BF930`) | Optional for modes with downed/revivable teammates |

---

## 3. Single-Player Campaign AI Numeric Reference (`AICLASS_PC_F.dll` v1.8)

Extracted from the engine's compiled tweak-variable table (`.data` descriptor records `[namePtr, descPtr, type, varPtr]`).

### 3A. Vision & Visual Discovery
| Engine Tweak Path | RVA | Campaign Default | Engine Meaning / Role |
| :--- | :--- | :--- | :--- |
| `Soldier\Detection\Weather Factor\NormalDistSight` | `0x722708` | **`30.0 m`** | Normal sight distance baseline (`m`) in clear weather (scaled by archetype & alert state) |
| `Soldier\Detection\Weather Factor\NormalAngleSight` | `0x72270C` | **`1.3 rad` (`~74.5 deg` half-cone)** | Horizontal sight half-angle (`~149 deg` total cone FOV) |
| `Soldier\Detection\Range\Close Visual Distance` | `0x725684` | **`5.0 m`** | Close-range near-instant visual detection distance (`m`) |
| `Soldier\Detection\Range\CIS Super Camo` | `0x725964` | **`5.0 m`** | Detection distance against optical camo targets (`m`) |
| `Soldier\Detection\Range\Cadaver Visual Discovery Dist` | `0x72568C` | **`18.0 m`** | Range at which an AI visually discovers a corpse (`m`) |
| `Soldier\Detection\Range\Death of Friend in front of me` | `0x725690` | **`20.0 m`** | Instant alert when an ally dies within sight (`m`) |
| `Soldier\Detection\Range\Friend In Fight Visual Dist` | `0x72569C` | **`20.0 m`** | Alert propagation when seeing an ally in active combat (`m`) |
| `Soldier\Firing\Far Distance for Firing Mode` | `0x710594` | **`35.0 m`** | Distance threshold switching rapid vs precise fire pattern (`m`) |

> **Note on "Longest Vision in Campaign"**: Per-mission/archetype presets in `AI_Soldier` also define `Detection Range {Idle, Suspicious, Fight} {Std, Recon}` and `Fight Max Shoot Dist` (sniper/recon profiles reach across open engagements ~`75m–100m`).

### 3B. Auditory, Gunfire, Movement & Explosion Triggers
What wakes an AI up in Campaign even outside its direct sight cone:

| Engine Tweak Path | RVA | Campaign Default | Trigger Condition |
| :--- | :--- | :--- | :--- |
| `Soldier\Detection\Range\Explo` | `0x70CEE4` | **`70.0 m`** | Explosion detonation radius (`m`) |
| `Soldier\Detection\Range\Shoot` | `0x70CEF0` | **`60.0 m`** | Unsuppressed gunshot detection radius (`m`) |
| `Soldier\Detection\Range\Scream Radius` | `0x70CEF8` | **`50.0 m`** | Vocal alert / combat callout propagation radius between teammates (`m`) |
| `Soldier\Detection\Range\High Sound Dist` | `0x725688` | **`15.0 m`** | **Rush / Sprint, cover slam, and high-noise movement** in every alert level (`m`) |
| `Soldier\Detection\Range\Fall Body Hear Dist` | `0x725694` | **`15.0 m`** | Loud body fall (`5.0 m` if stealth-killed, `0x725698`) |
| `Soldier\Detection\Range\Silencer` | `0x70CEF4` | **`10.0 m`** | Suppressed weapon shot hear radius (`m`) |
| `Soldier\Detection\Range\Rebound` | `0x70CEE8` | **`10.0 m`** | Bullet impact nearby (`5.0 m` for Intel rebound, `0x70CEEC`) |
| `Soldier\Detection\Range\UAV High Sound` | `0x72595C` | **`6.0 m`** | Flying UAV acoustic detection (`m`) |
| `Soldier\Detection\Range\Whistling` | `0x70CEDC` | **`5.0 m`** | Near-miss bullet whistling radius (`m`) |
| `Soldier\Detection\Range\Crawler High Sound` | `0x725960` | **`3.0 m`** | Ground UAV crawler acoustic detection (`m`) |

### 3C. Reaction Delays, Memory & Stance/Weather Modifiers
| Engine Tweak Path | RVA | Campaign Default | Notes |
| :--- | :--- | :--- | :--- |
| `Soldier\Detection\Delay Reaction\Delay Reaction For Damage` | `0x76DC9C` | **`~0.0 s`** | Instant turn/alert when shot |
| `Soldier\Detection\Delay Reaction\Delay Reaction For Whisling Bullets` | `0x70CF1C` | **`1.0 s`** | Reaction delay to near-miss bullets |
| `Soldier\Detection\Delay Reaction\Delay Reaction For Teammember Death` | `0x70CF30` | **`1.5 s`** | Reaction delay when ally drops |
| `Soldier\Detection\Delay Reaction\...For Hearing Shoot / Explo / Scream / Fight` | `0x70CF20..2C` | **`2.0 s`** | Reaction delay to distant gunfire/explosion/scream |
| `Soldier\Detection\Sensor Memory\Shoot Storage Time` | `0x70CF34` | **`3.0 s`** | How long a gunshot location stays remembered in sensor memory |
| `Soldier\Detection\Alert Level Change\Timer Suspicious To Unaware` | `0x70D21C` | **`2.0 s`** | Decay back to unaware if stimulus stops |
| `Soldier\Detection\Alert Level Change\Timer Endangered To Alerted` | `0x70D220` | **`2000.0 s`** | Once endangered in combat, stays alerted across the fight |
| `SensorModifier\In Cover` / `In Prone` / `In Cover Swap` | `0x7259A0..AC` | **`1.2x` (`1.1x` Crouch)** | Sensor difficulty / confirmation scaling when player hides low or in cover |

### 3D. Cover Suppression Mechanics (Why SP AI Shoots Into Player Cover)
1. **Squad / Firing Pattern Trigger (`AICLASS_PC_F.dll`)**:
   - `NPC\Squad\MinDistToAskSuppressFire` (`0x7104A4`): **`5.0 m`** — enemy must be at least `5.0 m` away before requesting suppressive fire (prevents silly blind suppression at point-blank).
   - `NPC\Squad\Suppressing Burst Bullet Count` (`0x710590`): **`3`** bullets per suppress burst (tweak comment: `Can be 1, 3, 6, 10`).
   - `Sound\NPC Firing pattern\LMG\Low number of Enemies (use Suppress)` (`0x70CC50`): **`1`**; when `1` target is locked/tucked or few shooters active, heavy weapons switch to **Suppress** burst pattern toward the last-known cover edge (`lastKnownTargetPos`).
   - Why SP AI fires onto cover: when a detected enemy breaks LOS behind cover (`Sensor Memory` / `lastKnownTargetPos` valid within ~`3.0–6.0 s`, distance `>= 5.0 m`), the AI aims at the last-seen cover crest / corner (`lastKnownTargetPos + coverCrestOffset`) so bullets pass inside `WhistlingRadius`, building the target's suppression gauge (`+60` PVP Heavy Suppression threshold -> `0.6x` move speed, `0.6x` accuracy, camera wander, `12/s` decay velocity).

### 3E. Grenade Throwing Triggers (`Soldier\Grenade\*`)
Why and when Campaign AI throws grenades at a player:

| Engine Tweak Path | RVA | Campaign Default | Gameplay Condition |
| :--- | :--- | :--- | :--- |
| `Soldier\Grenade\Frag\Initial Time` | `0x726688` | **`40.0 s`** | Initial combat warmup before first Frag grenade is allowed |
| `Soldier\Grenade\Frag\Time Between` | `0x72668C` | **`40.0 s`** | Per-bot cooldown between Frag throws |
| **`Soldier\Grenade\Frag\NoMove Cumulated Time`** | `0x726690` | **`20.0 s`** | **Anti-camping trigger**: accumulates while the target stays stationary / pinned behind cover; throws Frag to flush them out |
| `Soldier\Grenade\Frag\Generic Time` | `0x726694` | **`20.0 s`** | Baseline grenade cadence timer |
| **`Soldier\Grenade\Intel\Camo Cumulated Time`** | `0x7266A0` | **`60.0 s`** | Accumulates when target relies on Optical Camo; throws Intel Sensor grenade to reveal them (`Initial/Between = 20s`) |
| `Soldier\Grenade\All\Time Between` | `0x7266C4` | **`20.0 s`** | Squad-wide cooldown between ANY grenade throws |
| `Soldier\Grenade\Off\Minimum delay between two launch` | `0x710598` | **`30.0 s`** | Global anti-spam delay across nearby soldiers (`RVA 0x710598`) |

---

## 4. Recommended PVP "Max-Alert" Perception & Suppression Tuning Table

To match human PVP responsiveness while keeping fair physics (still gated by DX11 LOS / gunfire audio / optical camo rather than omniscient wallhack):

| Parameter | Current `v0.27` | Campaign SP Default | **Recommended PVP "Max-Alert" Preset** | Rationale |
| :--- | :--- | :--- | :--- | :--- |
| **Visual Sight Max Range** | `40m` base (`34..56m` by class, `75m` cap) | `30m` `NormalDistSight` (Recon up to `~75-100m`) | **`85m` Rifleman / `100m` Scout / `65m` Engineer** (map-wide clear LOS) | No blind spot across long PVP sightlines |
| **Vision Cone FOV** | `115 deg` | `149 deg` (`1.3 rad` half-angle) | **`155 deg`** (`77.5 deg` half-angle) + **`7.0m` 360-deg close sense** | Matches fast mouse-look human peripheral awareness |
| **Reaction Delay (LOS -> Fire)** | `0.42s` | `0.0s` damage / `1.0s` whistle / `2.0s` remote | **`0.22s` Scout / `0.28s` Rifle / `0.32s` Eng** (`0.05s` on taking damage) | Sharp PVP snap without robotic 0-frame insta-aim |
| **Unsuppressed Gunfire Hear Radius** | Not wired (`5.5m` fixed) | `60.0m` (`Shoot`) | **`65.0m`** (alerts hearing bots & turns toward shot direction for `4.5s`) | Firing an unsuppressed gun reveals general sector |
| **Silenced Gunfire Hear Radius** | Not wired | `10.0m` (`Silencer`) | **`14.0m`** | Preserves silencer value while punishing point-blank ambushes |
| **Sprint / Rush / Cover-Slam Hear Radius** | `5.5m` fixed | `15.0m` (`High Sound Dist`) | **`18.0m`** (only if enemy is sprinting/cover-swapping) | Rewards crouch/slow sneak; catches careless sprinters |
| **Explosion / Frag Hear Radius** | Not wired | `70.0m` (`Explo`) | **`75.0m`** | Squad turns toward blast sector immediately |
| **Ally Combat Shout Propagation** | Not wired | `50.0m` (`Scream Radius`) | **`35.0m`** (teammate calls out contact) | Fast team-level reaction without teleporting radar |
| **Cover Suppression Fire Window** | Stops firing as soon as LOS drops | `minDist=5m`, `3`-round bursts (`Shoot Storage=3s`) | **`dist >= 5m` for `2.5s..5.0s` after enemy ducks behind cover** | Pins suppressed humans inside cover & enables teammate flanks |
| **Frag Grenade Flush Trigger** *(Phase 2 after F1)* | Not wired | `20s` stationary + `40s` squad CD | **`6.0s..8.0s` target pinned in same cover**, **`20s` squad CD** | Fast enough for dynamic PVP pacing instead of SP's `20s/40s` |

---

## 5. MCP-Style Control Interface Architecture (`BotCapabilityApi`)

Planned 3-layer separation so future tactical planners (Utility AI / GOAP / local MCP client / RL) interact through a single clean schema without touching game-memory hooks:

1. **Layer 1 — `NativeGameBridge` (Low-Level SEH-Safe Primitives)**  
   Encapsulates `AICLASS_PC_F.dll` offsets (`managers.hpp`), DX11 raycasts, NavMesh path tasks, and `cCoverManager`. No tactical decisions here.
2. **Layer 2 — `BotCapabilityApi` (MCP Tool Surface + Tunable Parameter Sheet)**  
   - **Typed Observation Snapshot** (`BotObservation` per slot, serializable to JSON): self state, perceived threats, recent acoustic stimuli (`Gunshot` / `Sprint` / `Explosion`), active Conflict objective, nearest danger triggers, and valid local cover nodes.
   - **Atomic Action Verbs**:  
     `ActMoveTo(goalPos, gait)` | `ActTakeCover(coverId)` | `ActPeekFire(mode, aimPos)` | `ActSuppressEdge(pos)` | `ActThrowGrenade(type, targetPos)` | `ActHackObjective(usableEnt)` | `ActReload()` | `ActSwapWeapon()`
   - **Live Tunable Parameter Table (`AiParamProfile`)**: INI-backed + hot-reloadable (and cleanly exportable over localhost JSON-RPC / MCP if external scripts tune/command bots later).
3. **Layer 3 — `TacticalBrain` (Pluggable Decision Policy)**  
   Role-based Squad/Utility/GOAP brain (Flanker, Suppressor, Breacher/Hacker, Sniper) issuing Layer-2 verbs.

---

## 6. 1-Minute In-Game F1 Recording Checklist (To Unlock Remaining Native Actions)

To wire **Frag/Sensor Grenades**, **Weapon Swap**, **Prone/Shoulder Swap**, and **Melee** cleanly without guessing action indices:
1. Spawn into any Solo PVP map (wait until match active, armed `fsm=7`).
2. Press **F2** (if `CoverRecorder` isn't already ON) and use **F1** right before performing each single action cleanly one at a time (~2 seconds apart):
   - **F1** -> Throw a **Frag Grenade** -> wait until throw animation finishes.
   - **F1** -> Throw a **Sensor Grenade** (if equipped on Recon/Scout).
   - **F1** -> **Swap Primary <-> Secondary Weapon**.
   - **F1** -> **Go Prone -> Stand up** & **Shoulder Swap** (camera left/right).
   - **F1** -> Perform a **Melee** swing / takedown.
   - *(Optional)* **F1** -> Deploy **UAV** / throw **Mine** / **Revive** (if applicable).
3. Exit game and share `GRFS_PvpBots.log` + approximate action order — we immediately extract the exact `AI_EntityHuman` action pool IDs (`Action*` addresses + state offsets) and wire them into `BotCapabilityApi`.
