# GRFS-PVP-Bots AI 全自动盲测与多地图循环回归对接文档 (`AI Self-Test Guide`)

> **适用范围**：`Future Soldier DX11.exe`（PC v1.8）+ `AICLASS_PC_F.dll` + `GRFS_PvpBots.asi`
> **核心原则**：**零视觉 Token 消耗**（纯进程内 C++ 遥测 + DirectInput 状态机宏）、**对普通玩家零影响**、**单图连续 3 次 PASS 后自动递增跑完同模式全部 18 张地图**。

---

## 1. 设计目标与对普通玩家零影响保证

- 自测能力**默认完全关闭**（`Core::Config::autoTestEnabled = false`），仅当由自动化脚本通过子进程环境变量注入 `GRFS_AUTOTEST=1` 时激活。
- **未启用自测时**：
  - 不安装 Bink 开场跳过 Hook、Focus 伪装 Hook、DirectInput 按键注入 Hook、Loadout 自动部署与 D3D11 截图捕获。
  - 不创建自测监控线程、不修改 `StreamerBudget`、不修改 `plugins\GRFS_PvpBots.ini`、`plugins\FutureSoldierFix.ini`、`crosscom.toml` 或 `FutureSoldierFix.asi`。
- 因此**同一份编译部署后的 `plugins\GRFS_PvpBots.asi` 可直接交给玩家自测**，玩家双击启动游戏完全不受影响。

---

## 2. 自动化流水线架构（Zero Vision Tokens）

单次 120 秒自定模式盲测由 [`scripts/run_ai_selftest.ps1`](../scripts/run_ai_selftest.ps1) 驱动 [`src/autotest/self_test.cpp`](../src/autotest/self_test.cpp)，多图循环由 [`scripts/run_ai_map_suite.ps1`](../scripts/run_ai_map_suite.ps1) 编排：

1. **前置清理与进程拉起**
   - 清理旧的 `Future Soldier DX11.exe` 残留进程，清除上一次的 `GRFS_AutoTest_Report.json` / `LiveState.json` / `KeyCmd.txt` / `ShotCmd.txt`。
   - 通过 `ProcessStartInfo` 注入环境变量（`GRFS_AUTOTEST=1`、`GRFS_AUTOTEST_EXIT=1`、`GRFS_AUTOTEST_AUTODEPLOY=1`、`GRFS_AUTOTEST_SKIP_INTRO=1`、`GRFS_AUTOTEST_SPOOF_FOCUS=1` 等）启动游戏（`FutureSoldierFix.asi` 会按需拉起 `GRFSFIX_Server\crosscom-server.exe`）。
2. **后台加速与开场动画跳过**
   - `IntroCtrl` 状态 9 自动跳过 + Bink 开场片头 IAT Hook 自动跳过，并在加载阶段临时提升 `StreamerBudget`（进入主菜单后还原），约 10~15 秒即可直达主菜单。
   - `HookedPresent` 在自测模式下强制关闭 VSync 限帧，配合 `PostMessageW` 与焦点伪装确保游戏可在后台无人值守运行。
3. **状态机驱动 DirectInput 菜单宏**
   - 脚本实时轮询 `GRFS_AutoTest_LiveState.json`（含 `aiLoaded`、`menuScreen`、`inHostedLobby`、`lobbyBotsCur`、`matchState`），按步写入 `GRFS_AutoTest_KeyCmd.txt` 由游戏内 `DirectInput` Hook 精准按键。
   - 固定路径：**`scr=0` (`PRESS ANY KEY`) → `scr=35` (`MULTIPLAYER`) → `scr=23` (`CONNECTION` → 切换 `Custom Match` → `HOST MATCH`) → `scr=8` (`// LOBBY`，等待 11/11 BOT 注入完毕) → 可选打开 `// SELECT MAP` 切换目标地图 → `LAUNCH`**。
4. **对局启动、自动部署与 120s 退出**
   - 进入 `matchState == 7` 后，自动通过 `cMenuRespawn` 确认本地主机出生（无需手动点选兵种），触发 `PREP_ROSTER` 自动部署 `6v5 = 11` 名 BOT，并精确记录 **`DurationSec`（默认 `120` 秒，即 2 分钟）** 后自动退出进程、输出 `GRFS_AutoTest_Report.json`。
5. **错误弹窗自动关闭与崩溃防护**
   - 外层 PowerShell 看门狗每帧巡检 `#32770` 对话框与 `WerFault.exe`，若弹出内存/崩溃报错框会自动关闭弹窗并记录 `[POPUP_DISMISSED]`；内层 `SetUnhandledExceptionFilter` 与 SEH 计数器同步记录 `sehExceptionCount` 和 `module+RVA`。

---

## 3. 异常检测模型与门禁判定

对局期间 `ObserveBotMotion`（位于 [`src/autotest/self_test.cpp`](../src/autotest/self_test.cpp)）以 `250 ms` 采样窗口持续追踪每位存活且已武装（未在掩体中、未在翻越/爬梯/交互中）的 BOT：

| 检测项 | 日志/报告标识 | 判定规则 | 对应问题 |
| :--- | :--- | :--- | :--- |
| **1 秒原地卡步** | `STUCK_MOVE_1S` | 连续处于 `Walk`/`Sprint` 状态 `>= 1.0s`，首尾 3D 位移 `d3 <= 0.15m`、窗口峰值偏移 `maxDisp1s <= 0.20m` 且路径总长 `path1s <= 0.30m` | 卡墙、卡栏杆、楼梯/坡度原地空跑 |
| **原地打圈/往返** | `SPIN_LOOP` | `5.5s` 滑动窗口内累计步长 `L_path >= 5.0m`，但净位移 `D_net <= 1.6m`、位移效率 `D_net/L_path <= 0.22`、`R_box <= 2.5m`（连续命中 2 次或累计偏航角 `cumYawDeg >= 270°`） | 绕不可达目标/掩体死循环转圈 |
| **持续停滞** | `STUCK_MOVE` | 连续 `Walk`/`Sprint >= 4.5s` 且 `L_path <= 0.85m`、`D_net <= 0.65m` | 物理冻结或长时移动失效 |
| **全场零交互** | `zeroInteractionBots` | 对局时长 `>= 30s` 后仍有 BOT 满足 `shotsFired == 0 && deaths == 0` | 疑似掉出地图外虚空、未武装或 AI 未激活 |
| **工程健康度** | `sehExceptionCount` / `verdict` | 任何 SEH 异常、未处理崩溃（`CRASH`）、主线程卡死（`STALL`）或超时（`TIMEOUT`）均判 `FAIL` | 内存越界、指针失效、主线程死锁 |

### 单局门禁标准（`run_ai_map_suite.ps1` 严格校验）
- `run_ai_selftest.ps1` 返回码为 `0`（报告 `verdict` 为 `PASS` 或允许的轻微 `WARN`）
- `everEnteredLobby == true` 且 `lobbyBotsPeak == EnemyBots + AllyBots`（默认 11）
- `armedBots == EnemyBots + AllyBots`（默认 11）
- `zeroInteractionBots == 0`
- `stuckMoveCount == 0`
- `sehExceptionCount == 0`

---

## 4. 全地图自动循环测试对接命令（常用手册）

> **Shell 规范（Windows PowerShell 5.1）**：以下脚本均兼容 WinPS 5.1，禁止使用 `&&` / `||` 连接命令。

### 4.1 标准全地图顺序自动循环测试（默认：单图连过 3 遍切下一图，每局 120s）
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_map_suite.ps1" -RunsPerMap 3 -DurationSec 120
```
- **执行流程**：
  1. 先调用 `scripts\build_and_deploy.ps1` 编译并部署最新 `GRFS_PvpBots.asi`（如无需重编可加 `-SkipBuild`）。
  2. 从 `configs\autotest_conflict_maps.json` 的第 0 号地图（`Pipeline`）开始，**每张图连续跑满 3 遍且 3/3 全部通过门禁后，自动切换到下一张地图**。
  3. 默认 `-StopOnFail:$true`：**任何一局未达标立即停止循环**，在控制台打印报告路径、日志路径以及断点续跑命令；AI 修复后直接从失败地图继续跑，无需从头重跑。
  4. 每一局结束后会实时刷新输出目录下的 `suite_summary.json` 和 `suite_summary.md`（并附带首名 BOT 出生 3D 坐标用于核验确实切换到了对应地图）。

### 4.2 断点续跑（修复完第 N 张图的 Bug 后从第 N 张图继续）
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_map_suite.ps1" -StartMapIndex 4 -RunsPerMap 3 -DurationSec 120
```
- 可搭配 `-EndMapIndex 7` 指定只测区间 `[4..7]`，或搭配 `-MapFilter "Overpass,Cargo,Palace"` 按名字/编号点测。

### 4.3 全图普查模式（不停机收集所有地图的 Bug 清单）
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_map_suite.ps1" -RunsPerMap 3 -DurationSec 120 -StopOnFail:$false
```
- 某张图出现失败时记录到 `suite_summary.md` 并跳过该图剩余次数，继续测试下一张图，适合一次性摸排全图兼容问题。

### 4.4 单地图独立回归 & 离线分析
```powershell
# 单跑默认首图（Pipeline）120s：
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_selftest.ps1" -MenuMacroFile "configs\autotest_menu_default_map.json" -DurationSec 120

# 快速验证特定地图（如 Market，index=1）仅跑 1 局 30s：
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_map_suite.ps1" -SkipBuild -StartMapIndex 1 -EndMapIndex 1 -RunsPerMap 1 -DurationSec 30

# 低资源 NullRender 后台测试（跳过 GPU Draw，保留 DX11 射线/NavMesh）：
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_map_suite.ps1" -NullRender -RunsPerMap 3 -DurationSec 120

# 仅离线解析上次生成的报告：
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\run_ai_selftest.ps1" -AnalyzeOnly
```

---

## 5. 自定模式（Conflict）全地图索引表与选图宏机制

[`configs/autotest_conflict_maps.json`](../configs/autotest_conflict_maps.json) 记录了实机抓图验证的 `// LOBBY (scr=8)` → `// SELECT MAP` 全部 18 张 Conflict 地图（与联机补丁 DLC 解锁一致）：

| `index` | UI 编号 | 地图名 (`name`) | DLC 标记 | 右移按键次数 (`0xCD`) |
| :---: | :---: | :--- | :---: | :---: |
| `0` | `1` | `Pipeline`（默认） | 否 | `0`（直接 LAUNCH） |
| `1` | `2` | `Market` | 否 | `1` |
| `2` | `3` | `Overpass` | 否 | `2` |
| `3` | `4` | `Harbor` | 否 | `3` |
| `4` | `5` | `Cargo` | 否 | `4` |
| `5` | `6` | `Rig` | 否 | `5` |
| `6` | `7` | `Sand Storm` | 否 | `6` |
| `7` | `8` | `Underground` | 否 | `7` |
| `8` | `9` | `Mill` | 否 | `8` |
| `9` | `10` | `Alpha` | 否 | `9` |
| `10` | `11` | `Riot` | 是 | `10` |
| `11` | `12` | `Skyline` | 是 | `11` |
| `12` | `13` | `Evicted` | 是 | `12` |
| `13` | `14` | `Switchback` | 是 | `13` |
| `14` | `15` | `Palace` | 是 | `14` |
| `15` | `16` | `Transit` | 否 | `15` |
| `16` | `17` | `Market (Night)` | 否 | `16` |
| `17` | `18` | `Harbor (Night)` | 否 | `17` |

**选图精确按键序列（`scr=8` 且 `inHostedLobby=true` 时）**：
1. 大厅默认焦点位于第 `0` 项 `LAUNCH`，第 `1` 项为 `GAME TYPE`，第 `2` 项为 `MAP`。
2. `index == 0`：等待 2.5s 后直接发 `0x1C` (`Enter`) 点击 `LAUNCH`。
3. `index > 0`：发 `0xD0, 0xD0, 0x1C`（下移两项并进入 `// SELECT MAP`，此时 `menuScreen` 仍为 `8`）→ 发 `index` 次 `0xCD`（`Right`，轮播图支持左右循环）→ 发 `0x1C` 选定地图（选定后焦点自动回到大厅第 `0` 项 `LAUNCH`）→ 再发 `0x1C` 启动对局。

---

## 6. AI 自测 → 定位修复 → 复检标准 SOP 闭环

1. **查看汇总产物**：所有多图测试产物默认保存在 `selftest_reports\suite_<时间戳>\`（已被 `.gitignore` 忽略，不污染 Git 仓库）：
   - `suite_summary.md` / `suite_summary.json`：每张图的 `PASS/FAIL`、连续通过次数、首名 BOT 出生坐标指纹、`shots/deaths/respawns/stuck/spin/seh`。
   - `map_XX_<Name>_runY.json` 与 `.log`：失败当次的完整异常坐标 `anomalies[]`、目标坐标 `goal`、状态机标签（`tacState` / `gait`）及对应时段游戏日志。
2. **定位异常四步法**：
   - 若日志含 `[ERR]` / `exc=0x...` / `FATAL CRASH`：优先定位对应系统与 SEH 偏移；
   - 若 `spawn` 出现虚空或 `ZeroInteract > 0`：检查该地图 `PickMapSpawnPoint` / 出生射线检测与队伍分配；
   - 若出现 `STUCK_MOVE_1S`：对照报告中的 `pos` 与 `goal` 排查该地图特定台阶、栏杆、高差寻路或掩体进入逻辑；
   - 若出现多次 `SPIN_LOOP`：检查该区域目标点是否不可达或被黑名单重选机制漏过。
3. **修复并断点复检**：修改源码后，直接执行带 `-StartMapIndex <失败地图序号>`（不带 `-SkipBuild`，自动重新编译部署 `GRFS_PvpBots.asi`）的命令，使该地图连续 `3/3` 通过后自动延续跑完剩余全部地图，全部绿灯后再通知玩家复检。

---

## 7. A/B 策略演进、复活分布遥测与 V10 验证基线 (`v0.37.0`)

`run_ai_selftest.ps1` 支持 `-Team1Policy` / `-Team2Policy`（范围 `0..11`，对应 `config.cpp` 中 `GRFS_AUTOTEST_TEAM1_POLICY` / `GRFS_AUTOTEST_TEAM2_POLICY`），在锁定完全一致的 **3A 动态空间散布圆锥与攻击令牌参数** 前提下做同场对抗，并额外输出：

- **`spawnMetrics`（复活与死亡聚集指标）**：`primarySpawns`、`secondarySpawns`、`secondarySpawnShare`、`antiCampRedirects`、`earlyDeaths12s`（复活 12 秒内阵亡）、`nearOwnSpawnDeaths25m`、`nearPrimaryBaseDeaths32m`、`maxDeathCluster18m` 与 `deathClusterRatio`（同 `18m` 半径最大死亡簇占比）。
- **`tacticalMetrics` 扩充计数**：`antiCampRedirects`、`counterPushTargets`、`rallyWaveSpawns`。
- **`<Report>_replay.json`**：导出地形范围、掩体节点目录、逐次击杀坐标/掩体/姿态与时间轴轨迹样本，供 AI 复盘定位穿地、热出生点被蹲及协同波次问题。
- **自然结束安全退出**：若对局在 `DurationSec` 结束前正常结算退回大厅（`matchState != 7` 持续 `2.5s`），看门狗会自动落盘完整报告并退出，不再挂起等待超时。

### V8 → V9 → V10 无头 A/B 与 DLC 5 分钟验证实测数据
- **`V10 vs V9` 正向**（`Pipeline`, 240.1s, `T1=P9` 5v6 `T2=P10`）：`T2(P10)` **`K=28 D=14 KD=2.00`**，`57.4s` 拿下目标点（`P10` 自身 `spin=0, stuck=0`）。
- **`V10 vs V9` 换边**（`Pipeline`, 240.3s, `T1=P10` 5v6 `T2=P9`）：`T1(P10)` 以少打多逆转胜出 **`K=24 D=18 KD=1.33`** vs `P9` `18/24 (0.75)`，`196.3s` 拿下目标点（`P10` `spin=0, stuck=0`）。
- **`V10 vs V10` 镜像**（`Pipeline`, 240.2s）：`Verdict=PASS`（`spin=0, stuck=0, seh=0`, `11/11` armed）；劣势方（`T2`）`secondarySpawns=23/31 (74.2%)`、`antiCampRedirects=17`、`nearPrimaryBaseDeaths32m=0`、`deathClusterRatio=0.3462`。
- **DLC `Riot` 5 分钟**（`macro_10_Riot.json`, 300.1s, `P10 vs P10`）：`Verdict=PASS`（`spin=0, stuck=0, seh=0`, `11/11` armed，`8/8` 次级部署点全部激活），双方 `nearPrimaryBaseDeaths32m=0`，`deathClusterRatio` 分别为 `0.2632` 与 `0.3571`。

---

## 8. `V11` 模块化大脑单元测试、热重载沙盒、真人复盘与 `v0.38.0` 多 DLC 实测基线

### 8.1 纯 C++ 单元测试（无需启动游戏）
- 运行 `.\build_x86\Release\GRFS_AiBrainTests.exe`，预期 **`[PASS] All 13 GRFS V11 AI Brain unit tests passed.`**。
- 无需游戏进程即可验证：**Bot Warfare** 任务栈与卡死脱困、**YaPB** 衰减 3D 危险度网格与多路线分流、**SAIN** 方向性视听威胁记忆与掩体评分、**Questing Bots** 小队宏观目标/职责派单。

### 8.2 实时热重载沙盒与在线指令
- 开发阶段可通过 [`scripts/start_live_sandbox.ps1`](../scripts/start_live_sandbox.ps1)、[`scripts/hot_reload_brain.ps1`](../scripts/hot_reload_brain.ps1)（仅重编 `GRFS_AiBrain.dll` 实现局内逻辑热更）与 [`scripts/live_cmd.ps1`](../scripts/live_cmd.ps1)（写入 `GRFS_AutoTest_LiveCmd.txt`）加速同局迭代。
- **注意：** 发布版 `GRFS_PvpBots.asi` 已静态编入全部 V11 代码，运行时零外部 DLL 依赖；每次启动标准 `run_ai_selftest.ps1` 前，务必确保游戏目录没有残留的 `GRFS_AutoTest_LiveCmd.txt`（例如上次留下的 `6 EXIT` 指令），否则自测会在开局后立即退出。

### 8.3 `[MatchRecorder]` 真人实战复盘日志
- [`src/autotest/human_recorder.cpp`](../src/autotest/human_recorder.cpp) 在 `GRFS_PvpBots.ini` 开启 `[MatchRecorder] Enabled = true` 时（公开发行模板 `configs\GRFS_PvpBots.ini` 默认 `false`），自动记录真人玩家与 BOT 的视野/听觉感知、状态转换、受击前动作及阵亡归因，输出 `GRFS_HumanMatch_Replay.jsonl` 与 `Summary.json`，供量化分析（如 DBNO 补刀耗时、掩体存活率、`9.5m` 近战/掩体界线与反绕后行为）。

### 8.4 局域网自测避坑（Steam SDR 中继冲突）
- 若联机生态中存在公网 Steam SDR 中继房，`crosscom.toml` 开启 `steam_relay = true` 会使无头自测在 `scr=35` 尝试接入远端主机而超时。
- **标准做法：** 跑自动化无头自测前，临时把游戏根目录 `crosscom.toml` 中**未注释的配置行**改为 `steam_relay = false`（切局域网模式，切勿误改上方注释行），测试完成后立即恢复为 `steam_relay = true`。

### 8.5 `v0.38.0` V11 多 DLC 地图回归实测基线（LAN 模式，Stock 次级重生点）
以下基线均在 `AiPolicy=11`、`AlwaysEnableSecondarySpawns=false` 条件下跑通，全部达到 `11/11 armed`、`0 SEH`、`0 stuck`、`0 spin`、`0 fireStall`、`0` 次越界出生点拦截：
- **DLC `Riot`（120s）：** `Verdict=PASS`，累计开火 `546` 枪，`CoverShare=76.9%`，`CoverTime=24.4%`，`OpenDeath=69.2%`。
- **DLC `Skyline`（120s）：** `Verdict=PASS`，累计开火 `708` 枪，`CoverShare=91.7%`，`CoverTime=27.4%`，`OpenDeath=83.3%`。
- **DLC `Palace`（90s）：** `Verdict=PASS`，累计开火 `556` 枪，`CoverShare=50.0%`，`CoverTime=20.6%`。
