# Verified Memory Layouts (GRFS PC v1.8)

All `AICLASS` offsets are verified from `AICLASS_PC_F.dll` disassembly (`re/out/aiclass`) and live Round 1–3 PVP captures (`GRFS_PvpBots.log`).

## 1. `cEntityManager` (`AICLASS+0x7711e8`, size `0xEE4`)
Created at `0x100378a0`, constructed at `0x1019d4d0`.
- `+0x78`: dynamic active entity vector (`capacity`, `count`, `cEntity** data`).
- `+0xF8`: **512-slot entity handle lookup table** (`cEntity* slots[512]`, total `0x800` bytes).
- `+0x90C`: **91 per-type entity vectors** (`type_id = 1 .. 0x5B`, stride `0x10` bytes).

### Live-Verified PVP `type_id` Mapping (from Round 1–3 snapshots)
| `type_id` | VTable RVA(s) | Decoded Class / Role |
| ---: | :--- | :--- |
| `1` | (all active) | All dynamic entities |
| `2` | `+0x6815E8`, `+0x68CB28`, `+0x6DA9D8` | World cameras, spawn groups, human attachments |
| `3` | `+0x687118`, `+0x6D7200`, `+0x67B4C0`, `+0x67F6F8`, `+0x694E50` | Gameplay objects + players + gadgets |
| `4` | `+0x67B4C0`, `+0x67F6F8`, `+0x694E50` | Actors / dynamic physical objects |
| **`8`, `27`** | **`+0x67F6F8`** | **`AI_EntityPlayer` (physical PVP player body)** |
| `16, 17, 26` | `+0x694E50` | `AI_EntityThrown` (equipped/thrown gadget) |
| `28` | `+0x6815E8` | **`cNetPlayer` (logical PVP player controller)** |
| `38` | `+0x67B4C0` | Vehicle / destructible dynamic prop |
| `52` | `+0x6D7200` | `AI_EntityGameTypeObject` (PVP objective zones) |
| `73` | `+0x68CB28` | `AI_PlayerSpawningPositionGroup` |
| `81, 83` | `+0x687118` | `AI_EntityObjectiveBase` |
| `84` | `+0x6DA9D8` | Spectator cameras |

## 2. `cEntity` & `AI_EntityPlayer` (`vt +0x67F6F8`, size `0x4C28`)
- `+0x00`: `void** vtable` (`vf+0x6C` = `bool IsOfType(uint32_t type_id)`)
- `+0x14`: `void* pGao` (Yeti GameObject):
  - `[pGao + 0x24]`: transform matrix (`row2` at `+0x20` and `row3` at `+0x30` hold horizontal facing unit vectors)
  - `[pGao + 0x2C]`: world AABB `{minX, minY, minZ, maxX, maxY, maxZ}` (`center = (min+max)/2`)
  - `+0x40` / `+0x4C`: engine/network ownership flags (`DX11 0x00A51AC0` sets `IS_NET_MASTER=1` on `netObj+0x6` and populates `+0x40` / `+0x4C` when `SpawnReplicatedGAO` receives `localPeerId=0`, vs remote puppet `0xA0000003` / `0` when `ownerPeerId=0xFF`)
- `+0x18`: `uint16_t handle`
- `+0x2C`: `uint8_t flags` — **bit 0 (`0x01`) = `IS_LOCAL_PLAYER`** (camera takeover, HUD, input sync, `cNetRulesManager + 0x64` registration), **bit 1 (`0x02`) = `IS_MASTER`**
- `+0x74`: `float deltaTime` (tick delta seconds used by `AI_EntityPlayer::UpdateStateMachine` and locomotion push `0x10162410`)
- `+0x88`: `uint32_t team` (read by `GetTeam` `vt+0xBC`, written by `SetTeam` `vt+0xC0`; compared against `cNetRulesManager + 0x38` in `0x101c3bbe`)
- `+0x16C`, `+0x178`, `+0x17C`: `float` health values (`+0x124` embedded `cHealthComponent`: `+0x170` = `uint16_t healthFlags` where bit 1 (`0x02`) = `ALIVE` and bit 2 (`0x04`) = `INVINCIBLE`; `+0x178` (`+0x54`) = **live current HP**, `+0x17C` (`+0x58`) = max HP)
- `+0x1C4`: `uint8_t allegiance` (`0` = local/self, `1` = friendly/Ghost, `2` = enemy/Bodark, set in `0x101c3b90` alongside `ApiTable[+0x0BD8]`)
- `+0x210`: `uint32_t moveCapabilityFlags` (`AI_EntityHuman::SetMoveDirection` at `0x10157186` requires bit `0x00200000` set, otherwise zeroes `+0x520`)
- `+0x440`: `float desiredFacingYaw` (rad); `+0x444`: `uint8_t desiredFacingEnable`
- `+0x450..+0x45C`: `float aimParams[4]` (`+0x458` aimYaw, `+0x45C` aimPitch written by `SetAimDirection` `vt[+0x21C]` (`0x10158550`) from a unit direction vector, read by `0x10162410`)
- `+0x520`: `float moveSpeed01` (`[0..1]`); `+0x524`: `uint8_t moveFlag` (`bFlag` arg3 of `SetMoveDirection`, must be `1` when `loco+0x228 & 2` at `0x102491EB`); `+0x534`: `float moveYawRad` (written by `SetMoveDirection` / `SetMoveParams`, cleared by `0x10153280` unless active action handles locomotion)
- `+0x53C`: `void* pLocomotionCtrl` (points to `+0x2B0C` embedded `cPlayerLocomotionCtrl` with vtable `0x10674558`, updated via `0x10251270` and `0x10162410` -> `vt[+0x20]`)
- `+0x1FD0..+0x1FEC`: `AI_EntityHuman` action pool & active action stack (`+0x1FD4` pool count, `+0x1FE4` active count, `+0x1FEC` `Action**` array, selected by `0x10149700`)
- `+0x22F8`: `void* pWeaponMgr` (weapon inventory/slots manager; `+0x08`/`+0x0A`/`+0x0C` hold `uint16_t` weapon entity handles)
- `+0x22FC`: `uint32_t activeWeaponSlot` (`0` = primary, `1` = secondary)
- `+0x230C..+0x230E`: `uint8_t weaponElem[3]` (primary/secondary/tertiary weapon elem IDs; observed `0xDC`/`0x9A`)
- `+0x2319`: `uint8_t weaponBank` (`0x2B` observed)
- `+0x25C0`: `uint32_t weaponFsmState` (`0` = waiting loadout, `1` -> `2` -> `3` spawning weapons -> `5` -> `6` -> `7` equipped & ready)
- `+0x33D4`: `uint32_t userId` (matched against `cNetPlayer + 0xB8` in `cNetRulesManager::FindNetPlayerByUserId`)
- `+0x46FC`: `cNetPlayer*` bound logical player controller (written by `cNetPlayer::BindBody` `0x101f2440`; dereferenced `[+0x2D6]` in `0x101c1b8d`)
- `+0x48A5`: `uint8_t loadoutReadyFlag` (set to `1` by `AI_EntityPlayer::PrepareWeaponLoadout` `0x101d1420`)

## 3. `cNetPlayer` (`vt +0x6815E8`, `type_id = 28`)
Spawned per peer in `cNetRulesManager::OnPlayerJoined`:
- `+0x14`: `void* pGao`
- `+0x2C`: `uint8_t flags` — bit 0 (`0x01`) = `IS_LOCAL_PLAYER` (checked in `cNetPlayer::vf[18]` `0x101F1382`, triggers local camera hijack when set)
- `+0xB0`: `void** ppSubObj1C` (pointer to `0x1C`-byte subobject allocated on demand by `CreateB0` `0x101F3CF0`; dereferenced unconditionally in `AI_EntityPlayer::vf[18]` at `0x101C3526`)
- `+0xB4..+0xB7`: 4 `uint8_t` role/team/class bytes (`[01 01 00 00]` = Team 1 Ghost, Class 1)
- `+0xB8`: `uint32_t userId` / profile ID
- `+0xBC`: `uint32_t peerId`
- `+0x1D0`, `+0x1D4`: `uint32_t` respawn/life sequence counter (`1 -> 2` verified on respawn)
- `+0x6F0`, `+0x6F1`, `+0x6F2`: `uint8_t loadoutReadyFlags[3]` (checked in `0x101d42e0`; all 3 must be non-zero for `AI_EntityPlayer::UpdateWeaponLoadoutFSM` to progress past state `0`)

## 4. `cNetRulesManager` (`AICLASS+0x7710ec`, size `0x3DC`)
Constructed at `0x1008c250`, vtable `AICLASS+0x64d284`.
- `+0x08`: `void* pGameModeObj` (`[+0x8] + 0x8` = active mode byte; `1` observed in TDM)
- `+0x10`: `float` elapsed match time (verified `28.60s -> 141.73s` in Round 3)
- `+0x24`: `uint32_t matchState` (`7` = active match, `18` = death/endcam, `16` = leaving, `0` = menu)
- `+0x38`: `uint32_t localTeam` (compared in `0x101c3bbe` against `player->GetTeam()`)
- `+0x64`: local player entity vector (`flags & 0x01`, populated in `OnPlayerBodySpawned` `0x10092670`)
- `+0x74`: per-team player vectors (`+0x74 + team * 0x10`)
- `+0xC4`: 15 fixed slots (stride `0x10` bytes)
- `+0x1BC`: `uint32_t` spawn/respawn sequence counter (verified `1 -> 2` on Round 3 respawn)
- `+0x1CC` (`cap`), `+0x1D0` (`count`), `+0x1D8` (`cNetPlayer** data`): active **`cNetPlayer*`** array (`count=1` persisted across death/respawn)
- `+0x1EC`: 3-block team/faction structure

## 5. `cScoreboardStatsManager` (`AICLASS+0x771118`)
Verified in `0x100b7460` (`AddPlayer`) and Round 3 before/after suicide diff:
- `+0x0C`: 16 fixed player stat slots, stride **`0x38`** (`56` bytes per slot):
  - `slot + 0x00`: `uint32_t userId`
  - `slot + 0x0C`: `uint32_t` Score (`0 -> 50 -> 100 -> 150` verified at `+50/kill`)
  - `slot + 0x20` (`+0x2C` for slot 0): `uint32_t` elapsed match seconds (`28 -> 141`)
  - `slot + 0x24`: `uint32_t` **Kills count** (`0 -> 1 -> 2 -> 3` verified in Test 6)
  - `slot + 0x28` (`+0x34` for slot 0): `uint32_t` **Deaths count** (`0 -> 1` after grenade suicide / Bot kills)
  - `slot + 0x35`: `uint8_t` team ID (`1` or `2`)

## 8. `ApiTable` Player Roster & Name Lookup (`[AICLASS+0x75cc04]`)
Used by `cNetRulesManager::GetPlayerNameByUserId` (`0x100925a0`), `updateScoreboard` (`0x104607d0`), and `0x103eae40`:
- `+0x3074(uid) -> int idx` (`-1` causes scoreboard builders to skip the `cScoreboardStatsManager` slot)
- `+0x308C() -> int count` (total session peers; also used by `AI_NetworkManager` loops)
- `+0x30D4(idx) -> uint32_t uid` (matched against target `userId` in `0x100925a0`)
- `+0x3090(idx) -> wchar_t* name` (caller copies with `0x10002ee0` and frees with `EngineApi->vt[+0x54](ptr)`)
- `+0x3080(idx, outBuf, 0x3C)`, `+0x2E80(idx, outBuf, 3)`, `+0x30C8(idx)`, `+0x30F4(idx, 0)`, `+0x2EB4(idx)` (auxiliary UI metadata queries per roster slot; `+0x2E80` writes **`out3[0] = teamId`** where `1` selects Team 1 UI column and `!= 1` selects Team 2 UI column in `0x10460957..0x10460A75`)

## 6. `cAdversarialManager` (`AICLASS+0x771034`, size `0x104`)
- `+0x0A`: `uint8_t swapFactions` (`0x10058e00` flips Team 1 <-> Team 2)

## 7. `AI_NetworkManager` (`AICLASS+0x770ffc`)
- `+0x1C`: peer table (`8` bytes per entry: `uint32_t peerId`, `uint8_t state`, ...), count at `+0x9C`
- `+0x9E`: `uint16_t netFlags` (`0x017E` / `0x027E` / `0x007E` observed in solo PVP host)
- `+0xA0`: `uint8_t stateBits` (`0x30` observed)

## 9. `cWeapon` & `NativeFireParams` (`0x68` bytes)
`AI_EntityPlayer::GetActiveWeapon` (`vt[+0xF8]` = `0x1015d640`) returns `cWeapon*`:
- `+0xA0`: `uint16_t ownerHandle` (read by `cWeapon::vt[+0x94]` `0x1010ffc0` as projectile owner handle)
- `+0xF0`: `NativeFireParams fireParams` (`0x68` bytes; `cWeapon::FireShot` `0x1010f5e0` skips `0x1010fbd0` -> `vt[+0x94]` at `0x1010fb73` for non-local `AI_EntityPlayer` in PVP modes and restores previous `[wpn+0xF0]` bytes at `0x1010fba7`)
- `+0x17C`: `uint16_t reserveAmmo` (refilled via `0x1010df70`)
- `+0x17E`: `uint16_t magAmmo` (decremented on shot; reloaded via `0x1010e0c0` up to `+0x348`)
- `+0x184`: `uint32_t fireParamMode` (copied to `NativeFireParams+0x04`)
- `+0x348`: `uint32_t maxMagCapacity`
- `+0x4E0`: `float fireParamF50` (copied to `NativeFireParams+0x50`)
- `+0x4E4`: `uint8_t fireParamB54` (copied to `NativeFireParams+0x54`)

`NativeFireParams` (`0x68` bytes, initialized via `0x10043760`, passed to `cWeapon::vt[+0x90]` `0x1010c790`):
- `+0x00` `u8 b0` (`1` required together with `(shooter+0x2C)&1` in `CreateProjectile` `0x10045BF4..0x10045C03` to set projectile `[proj+0x6EE]=1` so `AI_ProjectileManager::Update` `0x10044CF7`/`0x10044F05`/`0x100450C9` applies authoritative PVP hit damage instead of FX-only), `+0x01` `u8 b1`, `+0x04` `u32 mode` (`wpn+0x184`), `+0x08` `float spread`
- `+0x0C..+0x14` `float muzzlePos[3]`
- `+0x18..+0x20` `float aimOrigin[3]`
- `+0x24..+0x2C` `float aimDir[3]` (normalized unit ray)
- `+0x30..+0x38` `float targetPos[3]`
- `+0x3C` `uint16_t targetHandle`, `+0x40` `uint32_t targetBone`
- `+0x45` `u8 b45=1`, `+0x50` `float f50` (`wpn+0x4E0`), `+0x54` `u8 b54` (`wpn+0x4E4`), `+0x55` `u8 b55=1`, `+0x56` `u8 b56=1`

## 10. Posture Masks (`AI_EntityPlayer` `+0x2230..+0x2281`) & `PostureToAnim` (`0x1015E6C0` / `0x1015E900`)
`AI_EntityHuman::SyncPostureBits` (`0x1015CB50`, `__usercall eax=ent*`) diffs capability (`+0x2230/+0x2234/+0x2238`), desired (`+0x2258/+0x225C/+0x2260`), and shadow (`+0x226C/+0x2270/+0x2274`) masks, then calls `vt[+0x3F8]` / `vt[+0x3FC]` to push/pop `(animGroup, animState)` into `pLocomotionCtrl`.

### Group 1 (`+0x2230` cap / `+0x2258` desired / `+0x226C` shadow) via Jump Table `0x1015E900`
| Mask | `bitIdx` | `(animGroup, animState)` | Role / Source |
| ---: | ---: | :--- | :--- |
| `0x00000001` | `1` | `(0x01, 0x01)` | `Free Base Move` (Stand Walk; base layer for high cover / rush) |
| `0x00000002` | `2` | `(0x16, 0x10)` | `Free Crouch Move` (Crouch / low-cover base layer) |
| `0x00000008` | `4` | `(0x03, 0x03)` | Campaign safe-zone light jog (managed by `cActionPlayerMove` `0x103AAC00` — NOT Adversarial Sprint) |
| `0x00000100` | `9` | `(0x04, 0x04)` | `Free Base Aim` (ADS) |
| `0x00000400` | `11` | `(0x18, 0x12)` | `Free Crouch Aim` (Crouch / low-cover ADS) |
| `0x00000800` | `12` | `(0x0F, 0x16)` | Cover Blind-Fire upper posture |
| `0x00001000` | `13` | `(0x10, 0x17)` | **Prone** (`Free Prone Move`) |
| `0x00004000` | `15` | `(0x1B, 0x0C)` | **`cActionPlayerRush` — Hold-A Tactical Sprint / Roadie Run** (`0x103B776F`, layered on `0x01`) |
| `0x00008000` | `16` | `(0x1C, 0x0D)` | **`cActionCoverSwap` — Cover-to-Cover Sprint** (`0x10392F4C`, layered on `0x01`) |

- **Group 2 Low Cover (`+0x2234` / `+0x225C` / `+0x2270`)**: `0x0001`=Idle, `0x0020`=BlindFire, `0x0100`=AdsPeek.
- **Group 3 High Cover (`+0x2238` / `+0x2260` / `+0x2274`)**: `0x0001`=Idle, `0x0100`=BlindFire, `0x1000`=AdsPeek.
- `+0x2281` `uint8_t postureLockByte`: clear to `0` before `SyncPostureBits`.

## 11. Sensor Grenade & Through-Wall Outline (`IntelElement` & `cSensorGrenade`)
- `cSensorGrenade` (`vtRVA +0x69E428`): `+0x20C` `u16 ownerHandle`, `+0x230` `float scanRadius`, `+0x23C` `u32 spottedCount`, `+0x244` `u32* spottedIntelHandles`.
- `AI_EntityPlayer`:
  - `+0x1C5` `u8 detectedFlag` -> `vt[+0x15C]` (`0x101C1734`) sets `+0x33D9` `u8 outlineActiveFlag`.
  - `+0x2A78` inline `IntelElement` (`+0x00` `u16 handle`, `+0x04` `u32 flags`: `0x1=T1`, `0x2=T2`, `0x80000=Outline`, `0x100000=Detected`), `+0x2B08` `u8 intelElementValid`.
  - `+0x46E4` `u8 sensorOutlineActive`, `+0x46E8` `float sensorOutlineTimer`.
  - Native sync calls: `IntelElement::HandleMsg5B` (`0x10298E30`), `UpdateSensorOutline` (`0x101D2EA0`), `Sub2A78Update` (`0x10298610`), `Sub247CUpdate` (`0x10286360`).

## 12. Spawning Positions, Cover, Loadout Tables & Anti-Kick Rules
- **`AI_SpawningPosManager` (`AICLASS+0x771014`)**: `+0x04` `i32 count`, `+0x0C` `AI_SpawningPos** data` (`+0x18` `u8 enabled`, `+0x1C` `float pos[3]`, `+0xB4` `u32 team`).
- **`NativeCoverInfo` (`0x30` B via `ApiTable[+0x2B3C]` + `EngineApi->vt[+0x30]`)**: `+0x00` `u8 valid0`, `+0x01` `u8 coverTypeEnum` (`1, 2, 4, 8` observed — NOT a `0/1` high-cover boolean; verify physical height via `moQueryRayCast` at `z+0.78m` vs `z+1.48m`), `+0x02` `u8 edgeFlags` (bit `0x04` checked at `0x1004AF79`), `+0x04` `float dir[3]` (cover edge normal; negated at `0x1012E965`), `+0x18` `float pos[3]`.
- **`cCoverManager` (`AICLASS+0x7713A4`)**: `+0x8BC` holds `0x5F0`-byte `TaskPathFind` param block (sentinel `0xABCDABCD` at `+0x5EC`).
- **Weapons (`[AICLASS+0x771000]` + `AICLASS+0x7288D0`)**: `kStaticWeaponTable` (`0x7288D0`) = 7 categories x 16 `u32` elem IDs (stride `0x40`); `LoadoutMgr` `+0x1C` count, `+0x20` data, `+0x6C + classId*0x28` primary, `+0x70 + classId*0x28` secondary.
- **Anti-Kick Globals (`Adversarial`)**: `AICLASS+0x72690C` `EnablePingHostKicker` (`0` skips `0x1008DF30` at `0x10090E72`), `AICLASS+0x7268E0` `MaxIdleTime` (`0` + `cNetRulesManager+0x354 <= 0` disables idle kick).

## 13. Verified Traps, Crashers & Engine Invariants (Do-Not-Repeat List)
| Trap / Invariant | Why It Breaks | Required Rule |
| :--- | :--- | :--- |
| `[AICLASS+0x771168]` (`cViewportManager`), `0x100DE8E0`, `[ent+0x33D1]`, `[ent+0x33D2]` | Corrupts HUD/viewport rendering or crashes | **NEVER** read/write/call these paths |
| `[ent+0x2258]` bit `0x1000` | Mapped to **Prone** `(0x10, 0x17)`, NOT Sprint | **NEVER** set `0x1000` for Sprint |
| `[ent+0x2258]` bit `0x08` | Campaign safe-zone light jog; reverted to `0x01` by `cActionPlayerMove` (`0x103AAC00`) | Use `0x4000` (`cActionPlayerRush`) for tactical sprint |
| `[ent+0x2258]` bit `0x8000` (`cActionCoverSwap`) | Mapped to `cActionCoverSwap`; without an active `cActionCoverSwap` spline, freezes Bot in frame-1 crouch-launch sprint pose (both while stationary and moving) | **NEVER** set `0x8000` raw; always use `0x4000 | 0x01` (`cActionPlayerRush`) for all sprints |
| Raw `+0x225C` / `+0x2260` (`vt[+0x3FC]`) cover-lean masks | Drives wall-lean animations without `cPlayerCover` wall/edge binding, causing mid-air leaning & head-in-wall clipping | **NEVER** set `+0x225C` / `+0x2260` raw; use clean Free-Stance Crouch (`0x02`) hide + Stand ADS (`0x101`) / corner-step peek driven by `NativeCoverInfo::dir` + `moQueryRayCast` |
| `AICLASS_PC_F.dll` same-base reload | Game unloads & reloads `AICLASS_PC_F.dll` at the **same** base (`0x3B500000`) between matches, wiping vtable/ApiTable patches while `curBase == lastAiBase` | Every `Ensure*HookInstalled()` MUST read and verify the live slot (`curSlot == hookAddr`), never trust cached `g_*HookActive` booleans |

## 14. Corpse & Dropped Weapon Despawn + Character Appearance Customization (`v0.15`)
- **GAO Despawn (`DestroyGAO` `0x1009E610`, `__usercall esi = pGao`)**:
  - Calls `ReleaseGAOHandleByPtr` (`0x1009E710`) on `[AICLASS+0x7710FC]`, then calls `ApiTable[+0x43C](pGao)` (`ApiOff::kDestroyGao`).
  - `cNetPlayer::DespawnBody` (`0x101F40E0`) checks `[netP+0x272] == 0` (`kBodyDestroyedFlag`), looks up `[netP+0x270]` (`uint16_t kBodyHandle`) via `0x10059D10`, destroys `ent->+0x14` (`pGao`) with `0x1009E610`, and sets `+0x272 = 1`.
  - **`AI_NetDroppedWeapon` (`vtRVA` `0x695E68` / `0x696080` / `0x696298` / `0x6964B0`)**: `+0x57C` (`DroppedWeaponOff::kOwnerHandle`, NetVar at `+0x570`) holds the shooter's entity handle (`SetOwnerHandle` `0x102A92A0`). Collect pointers into a temporary stack array before calling `DestroyGAO` so `cEntityManager` iteration never sees mid-loop mutation.
- **Multiplayer Faction/Class Body Models (`bank=0x37`, `AI_MultiSpawnerPlayer::GetElemIdx` `0x102629A0` & `st_CharacterBodySpec` `AICLASS+0x7712E8`)**:
  - `bodySpec` (`AI_EntityPlayer+0x108` `u32`): Rifleman = `0x14..0x16`, Scout = `0x17..0x19`, Engineer = `0x1A..0x1C`.
  - Bank `0x37` fallback `elemIdx`: Team 1 Ghost (`0x64..0x66`, `0x6E..0x70`, `0x78..0x7A`); Team 2 Bodark (`0xC8..0xCA`, `0xD2..0xD4`, `0xDC..0xDE`).
  - Runtime table entries (`ApiTable[+0x10]` count, `ApiTable[+0x18]` get):
    - `st_CharacterBodySpec` (`0x7712E8`): `+0x08` `u8 elemIdx`, `+0x1C` `u32 team`, `+0x20` `u32 bodySpec`.
    - `st_CharacterHeadSpec` (`0x7712E0`, bank `AICLASS+0x728E48`): `+0x08` `i32 headElemIdx`, `+0x18` `u32 team`, `+0x1C` `u32 bodySpec`.
    - `st_CharacterHeadVariantSpec` (`0x7712E4`): `+0x18` `i32`, `+0x1C` `i32` (both `>= 0` when valid).
  - Pre-writing `+0x4B88` (`kHeadElemIdx`) and `+0x4B78` (`kHeadVariantId`) before `AI_EntityPlayer::vf[18]` allows native `EquipCharacterPacks` (`0x101D9AD0`), `EquipCharacterHead` (`0x101D9C50`), and `ApplyHeadVariant` (`0x101D9D80`) to attach heads, gear, and packs natively.

## 15. Native Cover Entry, Alignment & Slide Contract (`v0.16-covertest`)
- `AI_EntityHuman` cover fields (`AICLASS_PC_F.dll`):
  - `+0x392` (`u8` `kCoverLocoModeByte`): locomotion mode byte; bit `0x01` = Free, bit `0x02` = InCover.
  - `+0x670` / `+0x67C` (`kCoverFlagsCurr`) and `+0x680` / `+0x68C` (`kCoverFlagsTarget`): current & target cover state masks (`bit 0x01` active, `bit 0x02` facingRight, `bit 0x04` lowCover, `bit 0x08` highCover).
  - `+0x690` / `+0x69C` (`vec3` `kCoverNormalVec`): outward cover normal stored by `EnterCover`.
- Verified `AI_EntityHuman` native cover entry/exit calls:
  - `AI_EntityHuman::EnterCover` (`0x15C280`): `void __thiscall(ent, const float* outNormal3, u32 bFacingRight, u32 coverHeightEnum) ret 0xC` — sets `+0x392` InCover (`0x02`), stores `outNormal3` into `+0x69C`, configures `+0x670`/`+0x680`.
  - `AI_EntityHuman::SetCurrentCoverHeight` (`0x15C650`): `void __usercall(eax=ent*, edi=coverHeightEnum, stack u32 bFacingRight) ret 4` — callee pops `bFacingRight`; updates low/high/side cover flags.
  - `AI_EntityHuman::SetCoverPosture` (`0x156AF0`): `void __thiscall(ent, u32 enable, u32 checkLocal) ret 8` — pass `checkLocal = 0` for bots so `(flags2C & 1)` does not block updating `+0x225C`/`+0x2260` + `SyncPostureBits` (`0x15CB50`).
  - `AI_EntityHuman::AlignToCoverNormal` (`0x1613D0`): `void __usercall(eax=ent*)`, 0 stack args, `ret` — negates `+0x69C` to set `[ent+0x440]` `kDesiredFacingYaw`, `[ent+0x444] = 1`, and snaps locomotion (`0x10161270`). Do NOT call `SetAimPos` (`vt[+0x21C]`) while locked in native cover idle/slide.
  - `AI_EntityHuman::LeaveCover` (`0x15C340`): `void __thiscall(ent) ret 0` (tail-jumps `vt[+0x388]`) — restores `+0x392` Free (`0x01`) and clears `+0x670` cover state.
- `NativeCoverInfo::dir` wall/air orientation must be verified two-sided (`+rawN` vs `-rawN`) via DX11 `moQueryRayCast` before calling `EnterCover` so the outward normal points into open space rather than into the wall.
- `Action 0x87` (`AI_EntityPlayer+0x3F34`, pool index `60`, `vt+0x6803D0`, `+0x0C` state: `2=active`, `3=inactive`) must be started/stopped alongside `EnterCover`/`LeaveCover`:
  - `kPlayerStartCoverAction87` (`0x3952F0`): `void* __stdcall(void* ent) ret 4` — inserts `Action 0x87` into active actions and drives cover idle/slide skeletal animation (`loco` `24C`/`260` state vectors).
  - `kPlayerStopCoverAction87` (`0x1E4220`): `void* __usercall(eax=void* ent)` 0 stack args `ret` — stops active `Action 0x87` before `LeaveCover`.
- `ApiOff::kCoverFindInCylinder` (`0x2B38` -> DX11 `0x00B658D0`): `u32 __cdecl(const float* cyl5, u32 maxCnt, u32 zero, u32 one)` where **`cyl5 = {x, y, z, minRadius, maxRadius}`** (e.g. `minRadius = 0.0f, maxRadius = 22.0f`; internal capacity `0x64`), with list lifecycle helpers `kCoverListGetCount` (`0x1B80`), `kCoverListGetId` (`0x1B88`), `kCoverListIsValid` (`0x1BA8`), and `kCoverListRelease` (`0x1BAC`). Always call `kCoverListRelease` when valid.
- Live proof on local player in cover (`node 0x21E`, `v0.16c`): `NativeCoverInfo::pos` (`coverNode+0x7C`) is ALREADY the exact player snap position (`184.66,-4.59,-4.73`), and `NativeCoverInfo::dir` (`coverNode+0x08`) is ALREADY the exact outward cover normal stored into `[ent+0x69C]` (`+0.368,-0.930,0`). Do NOT add an extra `+0.45m` offset on top of `info.pos`.
- Baked Map Cover Database (DX11):
  - `[0x00FF0BDC] + 0xA1C`: active map cover `zoneId[]` array (`0xFFFFFFFF`-terminated).
  - `[0x00FE92F8]`: `+0x78` entry count, `+0x7C` array of `0x10`-byte zone entries (`+0x08` `u32 zoneId`, `+0x0C` `zonePtr`).
  - `zonePtr + 0x2154` -> `cCoverData`: `+0x14` `CoverNode**`, `+0x34` `u16` remap table, `+0x3A` `u16` count (e.g. `985` unique baked cover nodes loaded across the tested map; `CoverNodeToInfo` at `0x009BD640` reads `+0x08` dir, `+0x7C` snap pos, `+0x98/+0x9A/+0x9B` height/edge flags).
- Full cover node tables, Low/High ADS Peek & Blindfire bitmasks (`+0x225C`/`+0x2260`), and AI reuse patterns are documented in [re/cover_system.md](file:///d:/Tom%20Clancy's%20Ghost%20Recon%20Future%20Soldier%20uplay%20DEV/GRFS-PVP-Bots/re/cover_system.md).

## 16. 2-PC Replication, Secondary Deployment Groups & Election Offsets (`v0.37.0`)
- **`OnlineMode` Host-Election Offsets (`Future Soldier DX11.exe`, `vt[+0x10C]` `0x00A56F10`)**:
  - `+0x1ACC` (`u8` `kElectedMatchHostPeerId`), `+0x1AD0` (`u32` `kElectedMatchHostScore`), `+0x1AD4` (`u32` `kRankedHostCount`), `+0x1AD8` (`RankedHostEntry*` `{u8 peerId, u8 pad[3], u32 score, u32 unreach}`).
  - Pinning local session host as match host (`PinMatchHostToLobbyHost = true`) prevents match-start host migration away from the bot-running PC (`+0x1C5C` `kExcludeLocalHostFlag`, `+0x1C5D` `kDemoteHostOnTieFlag`, `+0x1C60` `kNonHostScoreBonus`).
- **Bot Remote Replication & NetVar Layout (`AI_EntityPlayer`)**:
  - Wrap `vt[+0x94]` (`OnPostNetSerialize` `0x149670`), `vt[+0x3EC]` (`UpdateCharacterController` `0x1546C0`), and `vt[+0x408]` (`SyncActions` `0x1D3540`) with local-player flag so Bots serialize `kActionNetVar` (`+0x2000`, count `+0x2010`, sent-delta `+0x204C`) and `kNetMoveVar` (`+0x20B0`) identically to a real host player.
  - Mark `+0x4B88` / `+0x4B78` head mesh/variant NetVars dirty via `kMarkNetVarDirty` (`0x19FC10`) so unpatched remote clients render bot heads.
- **Permanent Secondary Deployment Groups (`AICLASS_PC_F.dll`)**:
  - `cEntityManager + 0xD90/+0xD94`: `AI_PlayerSpawningPositionGroup*` count/array (`kSpawnPosGroupCount` / `kSpawnPosGroupData`).
  - `AI_PlayerSpawningPositionGroup`: `+0x8C` `float[3] pos`, `+0xF0` `u8 activeNetVal`, `+0x100` `u8 teamNetVal`, `+0x104` `u8 defaultActive` (`0` = secondary/anti-camp group, `!= 0` = Primary Home Base), `+0x108` `u32 teamId` (`0=Both, 1=Ghost, 2=Bodark`), `+0x110` `void*[20] childGaos`, `+0x160` `u8 initialized`.
  - Calling `SetActive(1)` (`0x26A780`) from `matchState 4..7` replicates active secondary deployment markers (`[AICLASS+0x771018]` `kDeployLocMgrPtr`: `+0x04` cnt, `+0x0C` data, `+0x88` groupGaoPtr, `+0x90` markerType) to all clients automatically (`cMenuRespawn` / `TacMap`).
- **Menus & Spawn Protection**:
  - `[AICLASS+0x7712C0]` (`kMenusSingletonPtr`) -> `+0x1A0` `kStateObj` -> `+0x1D54` `u32 kScreen`, `+0x2074` `u32 kReason`.
  - `[AI_NetworkManager + 0x9E]` (`kFlags9E`): `0x04=SessionHost`, `0x08=ElectedMatchHost`, `0x10=IsOnline`, `0x20=IsMatchHostAuthority`.
