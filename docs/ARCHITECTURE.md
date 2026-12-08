# GRFS PVP AI Bots — Architecture & Scheme Selection

## 1. Strategic Choice: Scheme A First, Scheme B Fallback

### Primary Target — Scheme A: Host In-Process Synthetic PVP Player + Tactical AI
- **How it works**: Inside the host's `Future Soldier DX11.exe` + `AICLASS_PC_F.dll`, allocate/register synthetic PVP peer/player slots (`AI_MultiSpawnerPlayer` / `cNetRulesManager` / `cEntityManager` / `Lighthouse::RSServer`) and drive their movement, cover, aiming, and weapon fire locally at 20–30 Hz, letting native `Lighthouse` replication broadcast them to connected human joiners.
- **Why try Scheme A first**:
  - Zero extra process memory/CPU overhead (easily supports 6v6 = 11 bots).
  - Zero obfuscation/anti-tamper in v1.8 binaries (`DX11.exe` has 1,725 RTTI vtables; `AICLASS_PC_F.dll` has 120 plaintext manager singletons and 33,987 strings).
  - Clean integration with the existing `FutureSoldierFix` / `Cross-Com` patch stack.
- **Go/No-Go Gate (Milestone M1)**: Prove we can spawn **1 valid enemy PVP target bot** in a solo custom match that is visible, damageable, increments `cScoreboardStatsManager`, and respawns.

### Fallback — Scheme B: Stripped Headless Real Client Bots
- **When triggered**: Only if M1 proves `AICLASS_PC_F.dll` hard-codes a single `LocalPlayer` singleton so deeply that multi-entity local simulation cannot be decoupled cleanly.
- **How it works**: Spawn N headless/render-stubbed `Future Soldier DX11.exe` child processes (`EnableInterwise = false` saves ~330 MB RAM each) connecting to host via `127.0.0.1`, driven by `INP_cl_SimulatedInputManager` (`0xda513c`).

## 2. Layer Separation (70%+ Shared Across Scheme A & B)

```text
+-------------------------------------------------------------------+
|  src/ui/ & src/dllmain.cpp                                        |
|  - Standalone ASI lifecycle now; merges into FutureSoldierFix     |
|    + F5 Overlay later via PvpBots::Init / Shutdown                |
+-------------------------------------------------------------------+
|  src/ai/          (FSM / Behavior Tree, Difficulty, Mode Goals)   |
|  src/nav/         (NAV_cl_CoverObject, Waypoints, A* Pathfinding) |
|  src/perception/  (Entity Queries, moQueryRayCast LOS, Threats)   |
+-------------------------------------------------------------------+
|  src/bot/  <-- ONLY layer swapped between Scheme A and Scheme B   |
|  - Scheme A: Synthetic Player Driver + Host Replication Hook      |
|  - Scheme B: Headless Process Supervisor + SimulatedInputManager  |
+-------------------------------------------------------------------+
|  src/game/ & src/probe/ & src/core/                               |
|  - Verified RVAs, SEH memory access, AICLASS reload guard, hooks  |
+-------------------------------------------------------------------+
```
