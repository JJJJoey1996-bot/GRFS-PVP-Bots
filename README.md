# GRFS PvP AI Bots (`v0.38.0-alpha`)

> **⚠️ ALPHA / DEVELOPER PREVIEW — HOST-ONLY BOT ENGINE FOR GRFS PC v1.8 DX11**
>
> **Tested on both 2-PC Multiplayer (`Win` host + `Mac/CrossOver` client) and automated headless multi-map / DLC regression (`Pipeline`, `Riot`, `Skyline`, `Palace`). Still under active development; expect edge-case quirks on untested modes or >2-PC sessions.**
> **If you are a developer or AI coding agent taking over or building on this project, read the structured [`docs/DEVELOPER_HANDOFF.md`](docs/DEVELOPER_HANDOFF.md), [`docs/AI_SELFTEST.md`](docs/AI_SELFTEST.md), and [`AGENTS.md`](AGENTS.md) first.**

Host-side in-process PvP (`Adversarial`) AI Bots ASI plugin (`GRFS_PvpBots.asi`) + reverse-engineering knowledge base for **Tom Clancy's Ghost Recon: Future Soldier** on **PC v1.8 (`Future Soldier DX11.exe`)**.

---

## Preview Screenshots

| 6v6 Scoreboard with Injected Bots | In-Game Conflict Match with Objective Bots |
| :---: | :---: |
| ![6v6 Scoreboard with Bots](screenshots/01_scoreboard_6v6_bots.jpg) | ![In-Game Conflict Match with Bots](screenshots/02_ingame_conflict_objective.jpg) |

---

## Ecosystem & Related Projects

- **Most Players / Upstream Multiplayer Patch:** [JDevWebb/cross-com-enhanced](https://github.com/JDevWebb/cross-com-enhanced)
- **Development Environment / All-in-One Multiplayer Patch:** [JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix](https://github.com/JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix)
- **ASI Loader / Base PC Fixes Reference:** [Lyall/FutureSoldierFix](https://codeberg.org/Lyall/FutureSoldierFix) & [ThirteenAG Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) (`winmm.dll`)

Two separate pre-built ZIP packages are provided on the [**Releases**](../../releases) page depending on which multiplayer patch you run:

1. **Minimal Package for `JDevWebb/cross-com-enhanced`** (`GRFS-PvP-Bots-v0.38.0-Minimal-For-CrossComEnhanced.zip`)
   - Contains **only** the minimal loader & bot plugin (`winmm.dll` + `plugins/GRFS_PvpBots.asi` + `plugins/GRFS_PvpBots.ini`).
   - Does **not** include `FutureSoldierFix.asi` or any extra display/unlock/gyro tweaks from the all-in-one patch.
2. **Mod Pack for `JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix`** (`GRFS-PvP-Bots-v0.38.0-ModPack-For-MultiplayerFix.zip`)
   - Contains **only** `plugins/GRFS_PvpBots.asi` + `plugins/GRFS_PvpBots.ini`.
   - Drops cleanly into `plugins\` alongside `FutureSoldierFix.asi` with zero file conflicts (`F8` menu never collides with `F5`).

---

## ✨ What's New in `v0.38.0-alpha`
- **V11 Modular AI Brain (`[BotAI] AiPolicy = 11` Default, `GRFS_AiBrain`)** fusing four proven open-source tactical bot architectures into native C++:
  - **Bot Warfare** (`src/ai/task_stack.*`): Hierarchical goal/task stack (`Engage` / `Cover` / `Objective` / `Flank` / `Retreat` / `Patrol`) with anti-stuck velocity recovery and clean weapon-swap/reload loops.
  - **YaPB** (`src/nav/danger_grid.*`): Decaying 3D death-danger heatmap + multi-lane egress routing to stop single-lane feeding and break spawn-camping loops.
  - **SAIN** (`src/perception/threat_memory.*`, `src/ai/tactical_brain.*`): Directional FOV + acoustic threat memory (gunshots, footsteps, ally callouts, close proximity sense), natural rear-flank turn-before-fire reaction, and elevation-aware cover scoring.
  - **Questing Bots** (`src/ai/objective_director.*`): Squad macro objective & role director (`Objective` / `Assault` / `Support` / `Flank`) so bots decisively interact with objectives when safe instead of pacing idly.
- **Forensic Combat & Survival Upgrades:**
  - Fixed DBNO (`HP <= 3`) low aim height & precision finishing (median `0.27s` finish time in live matches).
  - Survival-weighted `9.5m` CQB-vs-Cover doctrine: eliminated unarmed open-ground sprint-lock, blocked open-ground suicide grenade pulls, added proactive `CoverAdsFire` damage tuck-back (`hp < 72`) and open-ground evasive strafing, and tightened horizontal spray & elevation-aware aiming.
- **Stock-Rules Secondary & Squad Counter-Attack Spawns:** `AlwaysEnableSecondarySpawns = false` by default (toggable live in `F8`), with map-bounds validation (preventing out-of-bounds spawns on DLC maps) and natural counter-flank spawn weighting.
- **Multi-DLC Self-Test Verified & Match Replay Recorder:** Verified across `Pipeline` + DLC maps `Riot`, `Skyline`, and `Palace` (0 SEH, 0 stuck, 0 fire-stall) alongside optional `[MatchRecorder]` human+bot combat forensic logging and dev hot-reload (`GRFS_AiBrain.dll`).

---

## ⚠️ Critical Prerequisites, Anti-Cheat & Pitfalls (Lessons Learned)

Before running or developing on top of this plugin, pay close attention to the following requirements learned during development:

1. **Disable PunkBuster Anti-Cheat (`pbcl.dll` / `pbsv.dll`)**
   - Stock PunkBuster fails on modern Windows (dead master servers) and interferes with runtime memory hooks / causes joiner drops.
   - `GRFS_PvpBots.asi` now automatically patches `pbcl.dll` / `pbsv.dll` loads at DX11 startup by default (`[General] DisablePunkBuster = true`, safe and idempotent even if `FutureSoldierFix` is already installed).
   - If you also use `FutureSoldierFix.ini`, keep `[PunkBuster] Disable = true`.
2. **Must Use `Future Soldier DX11.exe` (PC v1.8 Uplay) + Strongly Recommended 4GB LAA Patch**
   - All hooked offsets and raycasts target **PC v1.8 DirectX 11 (`Future Soldier DX11.exe`)**. **DX9 is NOT supported.**
   - Stock `Future Soldier DX11.exe` is 32-bit limited to 2 GB RAM and can crash with OOM (`Yeti` dump) when loading PVP maps + 11 bots. Using a **4GB Large Address Aware (LAA)** patched `Future Soldier DX11.exe` (already included in `Ghost-Recon-Future-Soldier-Multiplayer-Fix`) is strongly recommended.
3. **Modern Multi-Core CPU Deadlock (`MaxCpuCores = 4`)**
   - On modern CPUs with many cores, the Yeti engine can deadlock during startup unless process CPU affinity is capped (e.g., `4` physical cores). `FutureSoldierFix.ini` handles this automatically (`[System] MaxCpuCores = 4`). Minimal `cross-com-enhanced` setups on high-core-count CPUs may need CPU affinity set via Windows / launch script if startup freezes occur.
4. **Match Start Thresholds, Empty-Team Forfeit & Idle Kick Timers**
   - **Auto-patched in memory by `GRFS_PvpBots.asi`** every match load (no manual editing needed):
     - Raises `Adversarial\GameMode\Initial Empty Team Allowed Time` (`AICLASS+0x716B64`) from stock `5s` to `120s`, preventing instant auto-victory forfeits before Bots finish spawning into the opposing team.
     - Disables `PingHostKicker` (`AICLASS+0x72690C = 0`) and `MaxIdleTime` (`AICLASS+0x7268E0 = 0`, `rulesMgr+0x354 = 0`) so AI Bots are not auto-kicked for zero network ping after ~30 seconds.
   - **Pre-match Lobby Minimum Players:** Bots added in a hosted lobby occupy real `SES_cl_Manager_LHHM` slots and count toward the lobby's minimum player requirement so the countdown starts automatically. If you want to start with fewer players/bots than the mode's minimum, toggle `Force-Lower Lobby Min Start (Host)` in the `F8` menu (`AutoLowerLobbyMinPlayers = true` in `GRFS_PvpBots.ini`) or configure `quick_match_min_players` in Cross-Com Enhanced.
5. **Prevent Alt-Tab / Focus-Loss Network Stalls When Hosting**
   - If hosting on `FutureSoldierFix`, keep `[Borderless] Enabled = true` and `PauseOnFocusLoss = false` so minimizing or losing window focus does not stall P2P/Lighthouse updates.
6. **Host-Only Architecture (`F8` vs `F5`) & 2-PC Replication**
   - `GRFS_PvpBots.asi` only needs to be installed on the **match host** (Scheme A). Its overlay uses **`F8`** (never `F5`) to coexist with `FutureSoldierFix` / `Cross-Com Enhanced`.
   - Verified in 2-PC Win + Mac/CrossOver testing: unpatched remote clients see synced bot bodies, heads, gunfire, scoreboard stats, and replicated Secondary Deployment Locations.

---

## Installation & Quick Usage

### Option A: Minimal Setup on `JDevWebb/cross-com-enhanced`
1. Download `GRFS-PvP-Bots-v0.38.0-Minimal-For-CrossComEnhanced.zip` from [**Releases**](../../releases).
2. Extract into your *Tom Clancy's Ghost Recon: Future Soldier* root folder (where `Future Soldier DX11.exe` lives), placing `winmm.dll` in the root and `GRFS_PvpBots.asi` + `GRFS_PvpBots.ini` inside `plugins\`.
   - *(If your setup already uses another Ultimate ASI Loader DLL such as `dinput8.dll` or `winmm.dll`, you only need `plugins\GRFS_PvpBots.asi` and `plugins\GRFS_PvpBots.ini`.)*
3. Launch **`Future Soldier DX11.exe`**.

### Option B: Mod Pack Setup on `JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix`
1. Download `GRFS-PvP-Bots-v0.38.0-ModPack-For-MultiplayerFix.zip` from [**Releases**](../../releases).
2. Extract into your game root folder (`plugins\GRFS_PvpBots.asi` and `plugins\GRFS_PvpBots.ini` will be added next to `FutureSoldierFix.asi`).
3. Launch **`Future Soldier DX11.exe`**.

### In-Game Controls
- **`F8`** — Open/Close the standalone Bot Console UI (defaults to **English**; includes a live **`Language / 语言`** toggle for English / 简体中文).
- **`F6`** — Add **+1 Enemy Bot** (works in main menu preset, hosted lobby roster, and live match).
- **`F7`** — Add **+1 Ally Bot** (`Shift + F7` respawns all dead Bots in live match).
- **`F12`** — Fill full **6v6** roster (`6` Enemies + `5` Allies + local host = `12`).
- **`F1`** — Log player & live bot 3D coordinates / tactical states (`[USER_MARK]`) into `GRFS_PvpBots.log` *(always enabled)*.

---

## Building from Source (Windows x86)

Requires **Visual Studio 2022 Build Tools** (Desktop C++, Win32/x86) and **CMake 3.20+**:

```powershell
# Optional: set game install path (defaults to sibling "..\Tom Clancy's Ghost Recon Future Soldier")
$env:GRFS_GAME_ROOT = "D:\Path\To\Tom Clancy's Ghost Recon Future Soldier"
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_and_deploy.ps1
```

To build the two distributable ZIP packages into `dist\`:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\package_releases.ps1
```

---

## Developer Handoff & Reverse-Engineering Docs

- [`docs/DEVELOPER_HANDOFF.md`](docs/DEVELOPER_HANDOFF.md) — Structured technical & AI-agent handoff (architecture, hooks, crash post-mortems, engine invariants, known bugs, roadmap).
- [`AGENTS.md`](AGENTS.md) — Engineering rules, build commands, and RE micro-slice workflow.
- [`re/`](re/) — Verified RVAs (`addresses_bot.tsv`), C++ struct layouts (`structs.md`), cover system (`cover_system.md`), objectives & pathfinding (`objectives.md`), and capability matrix (`AI_CAPABILITY_MATRIX.md`).
- [`docs/HISTORY.md`](docs/HISTORY.md) — Reverse-engineering and test chronology.

---

## License

Released under the [MIT License](LICENSE). Contains no copyrighted Ubisoft assets or game binaries.
