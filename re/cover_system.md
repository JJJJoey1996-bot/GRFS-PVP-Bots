# GRFS Cover System Reference (`Future Soldier DX11.exe` + `AICLASS_PC_F.dll` v1.8)

Compact, machine-oriented index of baked map cover nodes, cylinder/point queries, native cover lifecycle (`Action 0x87`), and posture bitmasks for tactical AI routing and cover combat.

---

## 1. Baked Map Cover Database (`Future Soldier DX11.exe`)

- **Zone ID Array**: `[0x00FF0BDC] + 0xA1C` (`uint32_t zoneIds[]`, terminated by `0xFFFFFFFF`, resolved by `ZoneIdToCoverDb` `0x00A2D840`).
- **World Zone Lookup**: `[0x00FE92F8]`
  - `+0x78` (`u32`): table entry count.
  - `+0x7C` (`uintptr_t`): array of `0x10`-byte entries (`+0x08` = `u32 zoneId`, `+0x0C` = `zonePtr`).
- **Per-Zone Cover Data (`cCoverData`)**: `*(uintptr_t*)(zonePtr + 0x2154)` (validated via `kCoverGetInfoPrep` `0x00B64220`):
  - `+0x14`: `CoverNode** nodeArray` (index masked with `& 0x7FFF`).
  - `+0x34`: `uint16_t* remapTable`.
  - `+0x3A`: `uint16_t count` (e.g., `cnt3A = 1201`, yielding `985` unique baked cover nodes across tested map).
  - External cover ID encoding: `(zoneArrayIdx << 16) | remapIdx`.
- **Single Cover Node (`cCoverNode`, decoded by `CoverNodeToInfo` `0x009BD640`)**:
  - `+0x08` (`float[3]`): outward wall normal (`vec3`, copied directly into `AI_EntityHuman+0x69C` by `EnterCover`).
  - `+0x14` (`u32`): node metadata dword (`NativeCoverInfo+0x10`).
  - `+0x7C` (`float[3]`): **exact player snap world position** (zero outward offset needed).
  - `+0x90` (`u32`): `u28`.
  - `+0x98`, `+0x9A`, `+0x9B` (`u8`): baked cover type / height / edge bits (`CoverTypeDecode` `0x009BD1A0`).

---

## 2. Native Cover Query APIs (`ApiTable = [AICLASS+0x75CC04]`)

- `ApiOff::kCoverFindInCylinder` (`0x2B38` -> DX11 `0x00B658D0`):
  `uint32_t __cdecl(const float* cyl5, uint32_t maxCount, uint32_t zero, uint32_t one)`
  - **`cyl5 = { x, y, z, minRadius, maxRadius }`** (NOTE: `minRadius < maxRadius`, e.g., `0.0f .. 22.0f`; engine internal cap `0x64` = `100`).
  - Returns an XOR-encoded cover list handle (`listH ^ 0x7BE0C4FA`). Always release with `kCoverListRelease`!
- `ApiOff::kCoverListGetCount` (`0x1B80` -> `0x00B67D40`): `uint32_t __cdecl(uint32_t listH)`
- `ApiOff::kCoverListGetId` (`0x1B88` -> `0x00B67E30`): `uint32_t __cdecl(uint32_t listH, uint32_t idx)`
- `ApiOff::kCoverListIsValid` (`0x1BA8` -> `0x00B67D80`): `uint8_t __cdecl(uint32_t listH)`
- `ApiOff::kCoverListRelease` (`0x1BAC` -> `0x00B682E0`): `void __cdecl(uint32_t listH)`
- `ApiOff::kCoverFindNearest` (`0x259C` -> `0x00B65680`): `uint32_t __cdecl(const float* pos3, float maxRadius, uint32_t onlyHigh)` (single nearest cover ID across all Z floors).
- `ApiOff::kCoverIsValid` (`0x25C8` -> `0x00B641E0`): `uint8_t __cdecl(uint32_t coverId)`
- `ApiOff::kCoverGetInfoPrep` (`0x2B3C` -> `0x00B64220`): `uint32_t __cdecl(uint32_t coverId)` -> read `0x30`-byte `NativeCoverInfo*` via `YetiEngine->vt[+0x30]()`:
  - `+0x00` `u8 valid0` (baked cover type bitmask: `(valid0 & 0x04) != 0` = **Low Crouch Cover**; `0x01/0x02` = High Wall), `+0x01` `u8 validEnabled` (always `1` for active covers; NOT High/Low!), `+0x02` `u8 edgeFlags` (`0x01/0x02` = corner edges, `0x04` = low cover flag), `+0x03` `u8 pad03`
  - `+0x04` `float dir[3]` (outward normal), `+0x18` `float pos[3]` (exact snap world pos)

---

## 3. Entity Cover Fields, Lifecycle & `Action 0x87` (`AICLASS_PC_F.dll`)

- **Entity Offsets (`AI_EntityHuman` / `AI_EntityPlayer`)**:
  - `+0x392` (`u8` `kCoverLocoModeByte`): bit `0x01` = Free, bit `0x02` = InCover.
  - `+0x67C` (`u16` `kCoverFlagsCurr`) & `+0x68C` (`u16` `kCoverFlagsTarget`): `0x01`=InCover, `0x02`=FacingRight, `0x04`=**HighStand** (`coverHeightEnum=0`), `0x08`=**LowCrouch** (`coverHeightEnum=1`), `0x20`/`0x40`=Corner/OverTop Peek, `0x200`=Aim/LeanActive, `0x400`=ADS, `0x2000`=LowOverTop.
  - `+0x69C` (`float[3]` `kCoverNormalVec`): outward wall normal stored by `EnterCover`.
  - `+0x3524` (`kCoverAction23Obj`): embedded `Action 0x23` (`cActionCoverEnter`, `vt+0x680368`, `+0x0C` state: `2=active`).
  - `+0x3F34` (`kCoverAction87Obj`): embedded pool index `60` (`Action 0x87`, `vt+0x6803D0`, `+0x0C` state: `2=active`, `3=inactive`).
  - `+0x09C4` (`kWeaponShootAction04Obj`, `vt+0x671478`), `+0x1BD8` (`kVaultAction10Obj`, `vt+0x672348` low-cover vault).
- **Required Entry Sequence** (NOTE: `coverHeightEnum` is `0 = High/Standing`, `1 = Low/Crouched`!):
  1. Walk or Cover-Swap Sprint (`des1 = 0x8001`, with `0.35s` stuck fallback to `Rush 0x4001`) cleanly to flush distance (`<= 0.28m`) using proportional final deceleration (`clamp(dist*0.70, 0.52..0.92)`).
  2. Call `AI_EntityHuman::EnterCover` (`0x15C280`: `thiscall(outNormal3, bFacingRight, coverHeightEnum)`) + `SetCurrentCoverHeight` (`0x15C650`: `usercall(eax=ent, edi=coverHeightEnum, stack=bFacingRight)`) + `AlignToCoverNormal` (`0x1613D0`) + `SetCoverPosture(1, 0)` + `Action 0x87` (`0x3952F0`).
  - **CRITICAL `Action 0x23` (`cActionCoverEnter`, `ent+0x3524`) Bot Pitfall (Test 25)**: NEVER start `Action 0x23` on remote-spawned Bots! Because `[ent+0x33E0]` (`cPlayerCover*`) is `nullptr` on Bots, `Action 0x23` never receives anim completion event `0xCF`, remains stuck in `state=2` permanently, blocks `Action 0x87` (`a87=0`) at `~0.9m` off the wall, and locks out `Action 0x86` locomotion (causing bots to spin in place with zero translation).
- **Slide Along Cover Tangent**:
  - Call `SetCurrentCoverHeight` + `AlignToCoverNormal` + `SetCoverPosture(1, 0)` + `SetMoveParams(vt[+0x2B4], speed01, slideYaw, 0, 0, 1)`. Do NOT call `SetMoveDir` during native cover slide.
- **Required Exit Sequence**:
  1. Call `kPlayerStopCoverAction87` (`0x1E4220`: `usercall(eax=ent) ret`).
  2. Call `AI_EntityHuman::SetCoverPosture` (`0x156AF0`: `(0, 0)`).
  3. Call `AI_EntityHuman::LeaveCover` (`0x15C340`: `thiscall(ent)`), clear `+0x444 = 0`.

---

## 4. Live-Verified High & Low Cover Posture Bitmasks (`[COVER_REC]` Ground Truth)

Engine convention: **`+0x225C` (`des2`) = High / Standing (`ht2299=0`, `67C & 0x04`)** and **`+0x2260` (`des3`) = Low / Crouched (`ht2299=1`, `67C & 0x08`)**. Enable capability masks `+0x2234 |= 0x00018831` and `+0x2238 |= 0x01A88341`, and `+0x2281 = 0`.

| Cover State | Register | Facing Right Mask | Facing Left Mask | `67C` & `aim` |
| :--- | :--- | :--- | :--- | :--- |
| High Cover Idle (`ht=0`) | `+0x225C` | `0x00000001` | `0x00000800` | `0x0007 / 0x0005`, `aim=0` |
| High Left-Stick Lean (`ht=0`) | `+0x225C` | `0x00000010` | `0x00008000` | `0x0027 / 0x0025`, `aim=0` |
| **High Corner LT ADS (`ht=0`)** | `+0x225C` | `0x00000020` | `0x00010000` | `0x0227 / 0x0225`, `aim=1` |
| High Corner Blindfire (`ht=0`) | `+0x225C` | `0x00000004` | `0x00002000` | `+0x671478 (0x9C4)` active |
| Low Cover Idle (`ht=1`) | `+0x2260` | `0x00000001` | `0x00008000` | `0x000B / 0x0009`, `aim=0` |
| Low Blindfire Over-Top (`ht=1`) | `+0x2260` | `0x00000004` | `0x00040000` | `0x000B / 0x0009`, `+0x671478` |
| Low Left-Stick Lean Corner (`ht=1`) | `+0x2260` | `0x00000100` | `0x00800000` | `0x002B / 0x0029`, `aim=0` |
| Low Left-Stick Lean Over-Top (`ht=1`) | `+0x2260` | `0x00000010 / 0x20` | `0x00080000` | `0x004B / 0x0049`, `aim=0` |
| **Low Corner LT ADS (`ht=1`)** | `+0x2260` | `0x00000200` | `0x01000000` | `0x042B / 0x0429`, `aim=1` |
| **Low Over-Top LT ADS (`ht=1`)** | `+0x2260` | `0x00000040` | `0x00200000` | `0x244B / 0x2449`, `aim=1` |
| Cover-to-Cover Swap Sprint | `+0x2258` | `0x00008001` | `0x00008001` | `cActionCoverSwap` -> `Action 0x23` |

---

## 5. Height Verification & Tactical AI Reuse Guidelines

1. **Baked + Physical High/Low Classification**: Check `(info.valid0 & 0x04) != 0` FIRST (baked Low crouch cover — NEVER promote to High!). When `(valid0 & 0x04) == 0`, STILL require BOTH `z + 1.45m` and `z + 1.72m` DX11 raycasts within `-0.68m` to hit solid geometry before classifying as High (`coverHeightEnum = 0`); otherwise force Low (`coverHeightEnum = 1`).
2. **Cover Slot Reservation & Open-Hemisphere Exit**: Reject any `covId` reserved by another squadmate or within `1.6m`. When swapping out of cover, enforce `dotOut` (`>= 0.35` mid high wall, `>= -0.15` corner edge, `>= 0.15` low cover) and a clear `1.8m` exit raycast.
3. **Flush Perpendicular Wall Seating & Cover-Swap Entry (`v0.18d`)**: Sprint on long transfers with `des1 = 0x8001` (`0.35s` stuck fallback to `Rush 0x4001`) down to `1.6m`, glide smoothly down to `0.85m`, then steer toward `coverStandPos - outNormal * 0.06m` until `|perpGap| <= 0.07m && tanDist <= 0.22m` before entering `Action 0x87` (`perpMax = 0.07m, perpAvg = 0.046m` verified). Keep slide wall-hug compensation active.
4. **3-Ray Peek-Option Gate (`EvaluateCoverPeekOptions`, `v0.18d` & `v0.19`)**: Do NOT trust low-node `edgeFlags & 0x03` (`0x05/0x06` appear on mid-wall low nodes). Before initiating corner peek or LT ADS, verify (a) shoulder lateral clearance (`0.90m`), (b) wall termination before `0.85m` (`-outNormal * 0.95m` clear), and (c) forward firing lane (`2.20m`).
5. **Combat FSM Wiring (`v0.19-covercombat`)**: Never run `SehSyncBotPosture` or call `SehSetAimPos` while tucked in `InCoverHidden` (`Action 0x87` active); release native cover cleanly (`SehSetCoverAdsPeek(0)` -> `SehLeaveNativeCover`) before open-ground movement, and reload behind cover using `Action 0x09` while remaining tucked.

---

## 6. `cPlayerCover` `StartAction` Wrappers & Live Action Recorder (`v0.17b-coverrec`)

- **Six `cPlayerCover` `StartAction` wrappers (`void* __stdcall(void* ent)` ret `0x4`)**:
  - `0x3951F0` -> Action `0x22` (called at `0x103852C5`, cover approach/transition)
  - `0x3950F0` -> Action `0x23` (called at `0x103852D2` right before `AI_EntityPlayer::EnterCover` `0x1D0040`)
  - `0x3952F0` -> Action `0x87` (called at `0x10385A42`, steady-state `cActionCover` idle/slide)
  - `0x3953F0` -> Action `0x3D` (called at `0x1038BAD2`)
  - `0x395570` -> Action `0xA0` (called at `0x1038F26A`)
  - `0x395670` -> Action `0x3A` (called at `0x103916F8`)
- **Additional Cover/Posture Offsets**: `+0x2280` (`u8`), `+0x2299` (`u8` `kCoverHeightByte2299`), `+0x229C` (`u8`), `+0x3298` (`kCoverFlag3298`), `loco+0x54C/+0x554`.
- **Live `[COVER_REC]` Recorder**: Auto-attaches `AI_NetworkManager::vf[14]` tick hook when `matchState == 7 && localFsm >= 6` (works without pressing `F12`), toggled by `F2` (`[Probe] CoverRecKey`), with optional step separator marker `F1` (`[Probe] CoverRecMarkKey`).
