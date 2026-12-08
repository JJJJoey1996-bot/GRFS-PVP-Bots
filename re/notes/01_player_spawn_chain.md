# Note 01: PVP Player Spawn, Death/Respawn & M1 Chain

## 1. Live Capture Verification (Rounds 1–3 & v0.2 Capture, `GRFS_PvpBots.log`)
- **Singletons active in PVP**: `cEntityManager`, `cNetRulesManager`, `cAdversarialManager`, `AI_NetworkManager`, `cScoreboardStatsManager`, `AI_SpawningPosManager`.
- **Singletons always NULL in PVP**: `cFactionManager`, `cNMEManager`, `AI_TeamMateManager`.
- **v0.2 `F8` Exact Physical PVP Soldier Spawn (`L306`)**:
  - `[SPAWN_REP] tid=34476 bank=0x37 elem=0x0064 owner=0x00000000 flags=0x01 parent=0xFF2FA858 r0=(0.11,-0.99,0.00) pos=(-169.60,-6.91,0.14) -> gao=0xFF307C10` (`AI_EntityPlayer[0].pGao`)
  - Immediately followed (6–33 ms later) by child spawns with `parent=0xFF307C10`:
    - `bank=0x39 elem=0x000C`, `bank=0x38 elem=0x000D` (`flags=0x01`, gear/helmet/body)
    - `bank=0x64` (`flags=0xFF`, attachments/FX)
    - `bank=0x2B elem=0x00DC` (`flags=0x01`, primary weapon) + `bank=0x2B elem=0x009A` (`flags=0x01`, secondary weapon)
  - `DX11 SpawnReplicatedGAO` (`0x00B69080`) checks `parentGao == nullptr` cleanly (`test eax, eax; je 0xb6908f`).
- **Exact Transform & Health Verified from `F11` Diff**:
  - `cNetPlayer` is `vtRVA = +0x6815E8` (`type_id = 28`), `NetPlayerBankIdx = 0x2C`, `+0x1D0/+0x1D4` spawn sequence (`1 -> 2`).
  - `AI_EntityPlayer` (`vtRVA = +0x67F6F8`, `type_id = 8`): health floats `100.0f` at `+0x16C`, `+0x178`, `+0x17C`.
  - `[pGao + 0x2C]`: world AABB `{minX, minY, minZ, maxX, maxY, maxZ}` (`(-169.99,-7.60,0.15)..(-169.05,-6.22,1.91)`, center matches `(-169.60,-6.91,0.15)`).
  - `[pGao + 0x24] + 0x20` (`row2`) / `+0x30` (`row3`): horizontal facing unit vectors.

## 2. Static RE: PVP Join, Bank Spawn & Main-Thread Tick
1. `AI_NetworkManager::OnPeerJoined` (`AICLASS+0x3b243`) -> `cNetRulesManager::OnPlayerJoined(peerId)` (`AICLASS+0x93020`) + `cScoreboardStatsManager::AddPlayer(peerId)` (`AICLASS+0xb7460`).
2. `AI_MultiSpawnerPlayer::SpawnEntity` (`AICLASS+0x262930`) reads `bankIdx` (`vf+0x58`), `elemIdx` (`vf+0x54`), `flags` (`+0x20`) -> `InstantiateGAOFromBank` (`AICLASS+0x9e4e0`) -> `ApiTable[+0x1B04]` (`SpawnReplicatedGAO`).
3. `AI_NetworkManager::vf[14]` (`AICLASS+0x3c3a0`, vtable slot `aiBase + 0x63eb38 + 0x38`) runs every frame on main game thread (`tid=34476`).

## 3. M1.4 Spike Design (v0.3) & Test 3 Root Cause
Hook `AI_NetworkManager::vf[14]` on demand to dispatch two SEH-guarded main-thread experiments:
- **`F6` (Experiment 1 — Direct Physical Soldier Spawn)**: Call `ApiTable[+0x1B04](0x37, 0x0064, ownerPeerId, pMatrix_4m_ahead, parentGao, 0x01)` and inspect `type_id = 8` for a 2nd `AI_EntityPlayer`.
- **`F7` (Experiment 2 — Logical Peer Join)**: Call `cNetRulesManager::OnPlayerJoined(rulesMgr, peerId)` and inspect `cNetPlayer` count (`+0x1D0`) and `type_id = 8`.

### Test 4 Findings & v0.5 Fix
- **`F6` invisible bot root cause**: `GRFS_PvpBots.log` showed `owner=0x000000FF` fixed `SpawnReplicatedGAO` (`ok=1 retGao=0xFF306504`) and `AI_EntityPlayer` spawned with `f=0x5E, team=1, alleg=2`, **but** `AI_EntityPlayer::vf[18]` threw `0xC0000005` inside `0x101C3526` (`mov ecx, [cNetPlayer + 0xB0]; mov edi, [ecx]`) because `g_dummyNetPlayer + 0xB0` was `0`, aborting before actor visibility (`0x101C3A8E -> 0x101C3C40`).
- **`F7` corner-camera lock root cause**: `OnPlayerJoined(0xFF)` succeeded (`ok=1`), spawning a genuine `cNetPlayer` (`vtRVA=+0x6815E8`), whose `cNetPlayer::vf[18]` (`0x101F1310`) had `flags & 0x01 == 1`, forcing local respawn-corner camera mode (`0x101F1382`).
- **v0.5 Fix**:
  1. 16-slot dummy `cNetPlayer` pool with `[+0xB0]` pointing to a zeroed `uint32_t` slot so `0x101C3526` passes cleanly into `CreateB0` (`0x101F3CF0`).
  2. Reversible `cNetPlayer::vf[18]` (`AICLASS+0x1F1310`) hook during `F7` clearing `flags &= ~0x01`, setting enemy team/uid/peer (`0xFF`), preserving local camera while registering scoreboard & rules slots.
  3. Pod-only SEH `ExceptionAddress` logging + size-guarded `.prev.log` rotation (`>= 512 B`).

### Test 5 Findings & v0.6 Plan
- **Huge Breakthrough (`F7` + `F6` together)**:
  - Pressing `F7` created genuine enemy `cNetPlayer`s (`cNetPlayer[1..3]`, `team=1, f=0xDE/0x5E`) WITHOUT camera lock, AND populated `scoreSlot[1..3]` (`0x71000001..3`) with live ticking timers!
  - Subsequent `F6` bound cleanly to real `cNetPlayer`s and completed **`AI_EntityPlayer::vf[18]`: `ok=1 exc=0x00000000`**!
- **Why the first `F6` Bot (spawned BEFORE `F7`) was gunless & invincible**:
  - The pre-`F7` `dummyNetPlayer` faulted later at `DX11 0x00B774D8` (`[[arg+0x18]+0x08]`), skipping `cPlayerDamageState` setup (`0x101E7CE2` -> `0x1039D4A0`)!
  - Meanwhile `cNetPlayer::vf[18]` calls `0x100B7040` (`OnNetPlayerSpawned`), whereas Flash HUD scoreboard updates come from `cScoreboardStatsManager::SyncToUI` (`0x100B7460`, `__stdcall`), and `cHealthComponent` live HP is `+0x178` (`+0x54`), NOT `+0x16C`.
- **v0.6 Changes**:
  1. Unified one-click `F6`: runs `OnPlayerJoined(0xFF)` -> `SyncToUI(0xFF)` -> auto-queues `AI_EntityPlayer` spawn on next tick bound to that real `cNetPlayer` (`ok=1` guaranteed!).
  2. Reversible `cPlayerDamageState::OnDamage` (`0x1039D820`, slot `0x106C0CAC`) hook + `F10` tracking `kHealth2` (`+0x178`).
  3. `F7` repurposed to test `SpawnReplicatedGAO(0x2B, 0x00DC, 0xFF, botGao)` weapon attachment.
