```yaml
schema: grfs-pvp-bots-agents/v2
project: "GRFS PVP AI Bots (Tom Clancy's Ghost Recon: Future Soldier PC v1.8)"
stage:
  version: "v0.38.0-alpha"
  status: "Alpha (2-PC Host+Client & Headless Multi-Map Verified)"
  gate: "M5 Verified -> M6 (All-Mode Objectives & Broad Multi-PC Endurance)"
paths:
  repo_root: "."
  default_game_root: "../Tom Clancy's Ghost Recon Future Soldier"
  re_knowledge_base: "re/"
re_knowledge_base:
  handoff_doc: "docs/DEVELOPER_HANDOFF.md"
  self_test_doc: "docs/AI_SELFTEST.md"
  symbol_table: "re/addresses_bot.tsv"
  struct_layouts: "re/structs.md"
  cover_system: "re/cover_system.md"
  objectives_and_nav: "re/objectives.md"
  cpp_constants: "src/game/managers.hpp"
  notes_dir: "re/notes/"
toolchain:
  cpp: "CMake + VS2022 BuildTools (MSVC Win32 / x86, C++20, static /MT)"
  python: "Python 3.13 (scripts/re_query.py)"
  shell: "Windows PowerShell 5.1"
hard_guardrails:
  - "NEVER replace or alter FutureSoldierFix.asi / Cross-Com loader DLLs unnecessarily; keep GRFS_PvpBots.asi 100% standalone."
  - "NEVER commit compiled binaries (*.asi, *.dll, *.exe, *.pdb, *.lib, *.obj, *.zip), dist/, or runtime logs (*.log)."
  - "NEVER bind VK_F5 (reserved by Cross-Com Enhanced / FutureSoldierFix overlay). Bot UI uses VK_F8."
  - "ALWAYS hold a GetModuleHandleExW reference via Core::AiClassRef when reading AICLASS_PC_F.dll memory, because the game unloads and reloads AICLASS_PC_F.dll (often at the SAME base address) on mode/map transitions."
  - "NEVER clear EngineApi WString hook orig pointers (g_origFreeWStr) across AICLASS reloads while EngineApi::vt[+0x54] remains hooked (pool exhaustion crash)."
  - "NEVER start Action 0x23 (cActionCoverEnter) on synthetic Bots (ent+0x33E0 cPlayerCover* is nullptr -> permanent freeze)."
  - "ALWAYS verify live vtable/ApiTable slot pointers in Ensure*HookInstalled() rather than trusting cached g_*HookActive booleans."
  - "KEEP PinMatchHostToLobbyHost (kExcludeLocalHostFlag / kDemoteHostOnTieFlag) and AI_EntityPlayer NetVar sync hooks (vt[+0x94/+0x3EC/+0x408] + kMarkNetVarDirty) active so unpatched remote clients receive full bot animations and head meshes."
  - "ALWAYS lock RefreshTeamBaseZones to Primary Home Base groups (kDefaultActive != 0); NEVER let Permanent Secondary Deployment Locations inflate enemy-base No-Go Zones."
  - "KEEP botAiPolicy bounds in src/core/config.cpp synced with max policy (currently 11), and NEVER alter locked 3A spatial cone accuracy parameters during tactical AI evolution."
  - "NEVER use `&&` or `||` in PowerShell 5.1; use `;` and check $LASTEXITCODE."
re_discipline:
  - "1. LOOKUP FIRST: Read docs/DEVELOPER_HANDOFF.md, re/addresses_bot.tsv, re/structs.md, and src/game/managers.hpp BEFORE running any disassembly query."
  - "2. NO GOD-FUNCTION DUMPS: NEVER read multi-thousand-line functions in full. Narrow via scripts/re_query.py str|xref|rtti first, then inspect 50-150 line slices."
  - "3. PERSIST IMMEDIATELY: Write every newly verified RVA, vtable slot, struct offset, calling convention, or crash vector into re/addresses_bot.tsv, re/structs.md, and src/game/managers.hpp."
  - "4. AI-NATIVE FORMAT: Keep re/*, AGENTS.md, docs/DEVELOPER_HANDOFF.md, docs/TASKLIST.md, and code comments in compact, structured English."
```

# GRFS PVP AI Bots — Engineering & RE Specification

## 1. Mission & Developer Onboarding
- **Goal**: Host-side human-like AI Bots for *Tom Clancy's Ghost Recon: Future Soldier* PC v1.8 DX11 PVP (`Adversarial`) modes using **Scheme A**.
- **Read First**: Start with [`docs/DEVELOPER_HANDOFF.md`](docs/DEVELOPER_HANDOFF.md) for the current capability matrix, hook lifecycle, crash post-mortems, and prioritized `P0`–`P3` roadmap.

## 2. Architecture & Ecosystem Compatibility
- **Standalone Plugin**: Compiles to `plugins\GRFS_PvpBots.asi` + `plugins\GRFS_PvpBots.ini`, loaded via Ultimate ASI Loader (`winmm.dll` / `dinput8.dll`).
- Works both **minimally** alongside [JDevWebb/cross-com-enhanced](https://github.com/JDevWebb/cross-com-enhanced) and **as a drop-in mod pack** alongside [JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix](https://github.com/JJJJoey1996-bot/Ghost-Recon-Future-Soldier-Multiplayer-Fix) (`FutureSoldierFix.asi`).
- Includes an idempotent built-in PunkBuster load guard (`[General] DisablePunkBuster = true`) and automatic PVP host-kicker / empty-team-forfeit guards.

## 3. Build, Deploy & Packaging (PowerShell 5.1)
```powershell
# Build & deploy to sibling game directory (or set $env:GRFS_GAME_ROOT / -GameRoot):
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build_and_deploy.ps1

# Build both release ZIP packages into dist\ (Minimal Cross-Com + Multiplayer-Fix ModPack):
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\package_releases.ps1

# Remove GRFS_PvpBots.* from plugins\:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\clean_deploy.ps1
```
