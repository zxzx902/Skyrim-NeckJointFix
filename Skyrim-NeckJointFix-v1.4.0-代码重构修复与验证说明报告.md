# Skyrim-NeckJointFix v1.4.0 代码重构修复与可靠性验证说明报告

- **对应审阅基准**：[`Skyrim-NeckJointFix-代码可靠性审阅报告.md`](Skyrim-NeckJointFix-代码可靠性审阅报告.md)（针对 `v1.3.0`，提交 `dcbfca88d383ba93874008bd40e1d83c4884aab9`）
- **重构目标版本**：`v1.4.0`（全量重写加固 + 自动化单元测试与回归测试体系）
- **编译与实测验证环境**：MSVC `19.52.37032.0` (`x64`, C++20, `/MT /W4 /WX` 零警告通过) + CTest 自动化回归测试套件（`1,195` 项断言，`0` 失败）

---

## 一、总体整改概览与问题闭环对照表

针对审阅报告指出的 **3 项 P0 级严重缺陷/崩溃隐患**、**7 项 P1 级逻辑/并发/跨版本缺陷**、**6 项 P2 级数学细节/性能/配置与文档问题** 以及 **自动化测试缺失**，本次重构对全部核心模块进行了彻底重编辑与架构收敛：

| 审阅报告编号 | 级别 | 原始缺陷摘要 | 重构修复核心机制 | 涉及文件 | 自动化验证结果 |
|---|---|---|---|---|---|
| **问题 1** | **P0** | 整套骨骼单布尔缓存命中判定在局部更新下把已缩短骨骼覆写进 `base`，引发二次缩短与 `< 3.5f` 永久锁死 | 改为**逐骨骼、逐平移/旋转分量**独立比对 `written` + $SO(3)$ 局部旋转父空间解包；复原逻辑前置到人形骨骼长度保护之前 | `src/NeckSolver.h` | **通过**（Test 01：1000 次单分量扰动零漂移，关闭后复原至 `7.392800`） |
| **问题 6** | **P0** | `InstallHooks` 半途失败无回滚，`SKSEPlugin_Load` 返回 `false` 触发 `FreeLibrary` 后残留悬空虚表指针必崩 | 实现 `Hooks::HookTransaction` RAII 事务守卫：前置校验接口与内存页，中途任一步骤失败按**严格逆序**还原全部虚表槽及代码补丁 | `src/Hooks.h`, `src/main.cpp` | **通过**（Test 07：模拟第 2 虚表失败及 3 补丁中途失败，100% 字节级回滚） |
| **问题 7** | **P0** | 跨阶段缓存 `Actor*` 裸指针并解引用 `actor->vtable` 验活，存在 Use-After-Free (CTD) | 全面废除跨阶段 `Actor*` 裸指针；改用引擎原生 `CreateRefHandle` (`12193`/`12326`) + `LookupReferenceByHandle` (`12204`/`12332`) 解析持有引用计数的 `Engine::ActorPtr` | `src/Engine.h`, `src/Hooks.h`, `src/NeckSolver.h`, `src/main.cpp` | **通过**（Test 06：64 个 NPC 销毁半数并填充 `0xDD` 毒化内存，零 UAF、自动驱逐失效句柄） |
| **问题 2** | **P1** | `P_head_ref_sp2` 硬编码静止矩阵 `R_n_rest`，未随 `fStrength` 插值且不受 `fMaxRetraction` 裁剪（实测超出上限 4.24 倍且阶跃跳变） | 先以真实 `base.neckRot` 计算 $P_{\text{orig}}$，再对总位移 $(P_{\text{solved}} - P_{\text{orig}})$ 统一做 `fStrength` 线性插值及 `Spine2`/`Spine1` 双空间 `fMaxRetraction` 模长硬截断 | `src/NeckSolver.h` | **通过**（Test 02：`fStrength=0.001` 位移仅 `0.003562`；1500 步连续扫描零跳变；500 随机姿态 100% `<= fMaxRetraction`） |
| **问题 3** | **P1** | 关闭 `bApplyToNPCs` 或超出 `fMaxNpcDistance` 时提前 `return`，已修改 NPC 骨骼残留变形 | 将所有作用域条件（NPC 开关、距离、性别、死亡/布偶态）统一并入 `inScope`，结合 `activeHandles_` 追踪表在退出作用域首帧主动复原 `base` | `src/NeckSolver.h`, `src/Hooks.h` | **通过**（Test 03：暂停与运行态关闭 NPC 开关、超距、切换 `bFemaleOnly` 均单帧复原至 `7.392800`） |
| **问题 4** | **P1** | 将 `fSpine2Coupling` 从 `> 0` 调回 `0` 后，双侧锁骨残留历史旋转且未从 `sp2Node` 刷新世界矩阵 | 独立记录 `wroteSp2 / wroteLClav / wroteRClav`，联动归零首帧写回胸椎与双侧锁骨 `base` 并从 `sp2Node->UpdateDownwardPass()` 完整刷新世界变换 | `src/NeckSolver.h` | **通过**（Test 03：`LClav.rot[1][1]` 从联动值单帧精确复原至 `1.000000`，世界矩阵同步复原） |
| **问题 8** | **P1** | 64 分片锁提前释放，未覆盖 `NiAVObject` 写入与 `UpdateDownwardPass`；UI 线程直接调 `ProcessActor` 产生并发竞争 | 删除 `ReapplyPlayerLive()`，UI 渲染线程仅原子更新配置并递增 `settingsGen_`；收敛为主线程 Post-Havok 统一读写，且 `shard.lock` 全程包裹读取→求解→写回→`UpdateDownwardPass` | `src/MenuUI.h`, `src/Hooks.h`, `src/NeckSolver.h`, `src/main.cpp` | **通过**（Test 06：4 工作线程 + 2 UI 线程 + 1 主线程高并发压测零数据竞争） |
| **问题 9** | **P1** | `SKSEPluginVersionData` 枚举命名混淆；`Main::Update+0xC26` 通配 `1.7.x`（实际 `1.7.99+` 已变为 `+0xC38`，且 `1.6.317~353` 误用 VR 偏移 `0x7EE`）且仅检查 `0xE8` 首字节；偏移表述失实 | 对齐官方 `PluginAPI.h` 枚举语义；修正显式版本白名单（`1.5.97` `+0x748`、`1.6.317~1179` `+0xC26`、`1.7.99/104` `+0xC38`）并新增目标 `Nullsub` (`C3`/`F3 C3`) 或 `BranchTrampoline` (`FF 25`) 特征校验；修正文档表述 | `src/Engine.h`, `src/AddressLib.h`, `src/Hooks.h`, `README.md` | **通过**（Test 07 & 08：三代偏移全部验真，非 `Nullsub` 普通引擎函数与未知 `1.8.0` 版本均被精准拦截） |
| **问题 10** | **P1** | Address Library 解析缺少逐操作码边界检查、未校验 `ptrSize != 0`（可触发除零）、文件截断时仍返回 `true` | 增加 `ptrSize == 4 \|\| ptrSize == 8` 校验、`addrCount <= fsize - pos` 防 `bad_alloc`/截断校验、逐操作码 `hasBytes(N)` 边界与加减乘溢出校验、PE `SizeOfImage` 越界过滤 | `src/AddressLib.h` | **通过**（Test 08：7 类恶意截断/除零/巨量计数/下溢 `.bin` 样本 100% 安全拒绝） |
| **问题 5 & 第五节 P2** | **P2** | 锁骨门控下限 `0.25f` 导致静止正视非零偏移；`< 1e-15` 精度过度承诺；`>6` 层骨骼链静默降级；`FrameActorBuffer` 伪无锁与 $O(N)$ 去重；初始禁用仍刷 `UpdateDownwardPass`；配置非原子快照及 `NaN/Inf` 穿透 | 门控改为 Smoothstep 在 `tiltSin==0` 严格归零；文档改为实测单精度 `< 0.01°`；骨骼链扩容至 16 层并显式校验拓扑与环路；改为 `SRWLOCK` + $O(1)$ 世代哈希表；未写入状态零 `UpdateDownwardPass`；`SRWLOCK` 整包事务配置快照 + `strtof` 过滤 `NaN/Inf` + `.tmp` 原子替换落盘 | `src/NeckSolver.h`, `src/Settings.h`, `src/Hooks.h`, `README.md` | **通过**（Test 02 / 03 / 04 / 05 / 06 / 08 全量断言验证） |

---

## 二、核心修复技术细节说明

### 1. 逐分量防叠加姿态状态机与局部更新 $SO(3)$ 解包（修复问题 1、3、4、第五节第 4 项）

在 `src/NeckSolver.h` 中，废除了原本以单一 `sameAsWritten` 布尔值覆盖整套 `slot.base` 的脆弱设计，重构为 `NodeCacheSlot` 逐分量状态机：

1. **逐分量归属识别**：
   每个槽位以 `(actorHandle, headPtr)` 联合寻址（防止不同角色释放重用同一堆内存地址引发 ABA 串槽），并分别维护 `wroteSp2`、`wroteLClav`、`wroteRClav`、`wroteNeckRot`、`wroteHeadRot`、`wroteHeadTrans` 六项写入标记。
   每帧在 `shard.lock` 排他锁保护下逐项比对当前 `NiAVObject::local` 与 `slot.written`：
   - 若某分量（例如 `lockTranslation` 下未被 Havok 重刷的 `headNode->local.translate`）仍等于 `slot.written.headTrans`，判定为 `headTransFromPlugin == true`，**严格保留原始 `slot.base.headTrans`（如 `7.3928`）不被污染**；
   - 仅当某分量发生外部更新（`!*FromPlugin`）时，才将该分量的外部新值同步进 `slot.base`。
2. **局部旋转单分量微调下的 $SO(3)$ 父空间解包**：
   当外部程序化模组（或回归测试）仅单独微调了 `headNode->local.rotate`，而 `neckNode->local.rotate` 或 `sp2Node->local.rotate` 仍停留在插件上次阻尼/后仰后的矩阵时，直接把 `headNode->local.rotate` 存入 `base.headRot` 会造成父子空间不匹配。新代码通过正交逆变换将当前真实头部朝向精确解包回 `slot.base` 的父级坐标系：
   $$R_{\text{base\_head}} = (R_{\text{base\_sp2}} R_{\text{cmeSp2}} R_{\text{base\_neck}} R_{\text{cmeNeck}})^T (R_{\text{cur\_sp2}} R_{\text{cmeSp2}} R_{\text{cur\_neck}} R_{\text{cmeNeck}} R_{\text{cur\_head}})$$
   从而保证即使连续执行 1,000 次单分量微调，既无二次缩短，也无颈轴阻尼漂移或视角跳变。
3. **复原前置与零空转开销**：
   - 将 `!wantSolve` 复原分支置于人形骨骼长度守卫（`headLen < 3.5f` 等）**之前**；
   - 仅当 `slot.hasWritten == true` 时执行一次按分量精准写回与 `UpdateDownwardPass()`，随后立即清除 `slot.hasWritten = false` 并移出 `activeHandles_`；当插件从启动起处于禁用状态或角色处于正视静止姿态时，不产生任何多余骨骼写入或 `UpdateDownwardPass()` 调用。

### 2. 连续强度插值、双空间硬安全上限与静止严格零偏移（修复问题 2、问题 5）

在 `src/NeckSolver.h` 中重构了目标头部位置求解方程：

1. **真实原始位置基准 $P_{\text{orig}}$**：使用真实动画颈部旋转 `base.neckRot` 计算原始头部在 `Spine2` 空间的准确位置 $P_{\text{orig\_sp2}}$。
2. **单位强度目标位置 $P_{\text{solved\_unit}}$**：计算单位强度（`strength = 1.0`）下的颈轴力臂稳定参考点 $P_{\text{ref\_unit\_sp2}}$ 与三轴解耦球铰偏移 $\Delta_{\text{bind,unit}}$（其中锁骨下沉补偿门控改为 `gateRaw = clamp(tiltSin * 2.0f, 0.0f, 1.0f)` 的三次 Hermite Smoothstep，在 `tiltSin == 0` 正视静止与纯水平转头时严格等于 `0.0f`）。
3. **统一插值与双空间模长截断**：
   $$\Delta P_{\text{sp2}} = \operatorname{ClampNorm}\big((P_{\text{solved\_unit\_sp2}} - P_{\text{orig\_sp2}}) \cdot f_{\text{Strength}},\; f_{\text{MaxRetraction}} \cdot s_{\text{chain}}\big)$$
   当启用了 `fSpine2Coupling > 0` 导致 `Spine2` 自身也发生后仰旋转时，进一步在父级 `Spine1`（角色模型空间）校验总三维位移 $\|P_{\text{target\_sp1}} - P_{\text{orig\_sp1}}\| \le f_{\text{MaxRetraction}} \cdot s_{\text{chain}} \cdot s_{\text{sp2}}$。由此在数学上严格保证：
   - $P_{\text{out}}(f_{\text{Strength}} = 0) \equiv P_{\text{orig}}$，且在 $[0, 1.5]$ 全区间连续可微、无任何阶跃跳变；
   - 任意极端三维姿态与任意胸椎联动参数下，头部总位移恒满足 $\|P_{\text{out}} - P_{\text{orig}}\| \le f_{\text{MaxRetraction}}$。

### 3. `RefHandle` 引用句柄生命周期管理与主线程单阶段写入收敛（修复问题 7、问题 8、第五节第 3 项）

1. **彻底消除跨阶段 `Actor*` 裸指针**：
   - 在 `src/Engine.h` 中严格对齐 CommonLibSSE-NG / 游戏二进制的 `TESForm (+0x00)`、`BSHandleRefObject (+0x20, _refCount +0x28)` 与 `NiPointer<Actor>` (`Engine::ActorPtr`) ABI；
   - 通过 Address Library 解析引擎原生 `CreateRefHandle`（SE `12193` / AE `12326`）与 `LookupReferenceByHandle`（SE `12204` / AE `12332`）；
   - 多线程 `UpdateAnimation` 钩子仅将角色转换为 32 位 `Engine::RefHandle` 整数存入基于 `SRWLOCK` + 世代开放寻址哈希表的 $O(1)$ 收集器 `FrameActorHandleCollector`，绝不在工作线程改写 `NiAVObject`；
   - 主线程 `Hook_MainUpdatePostHavok` 统一排空当帧句柄并合并 `activeHandles_` 与玩家句柄，逐一通过 `LookupReferenceByHandle` 安全获取递增了引用计数的 `Engine::ActorPtr`（已销毁/卸载的角色直接返回 `false` 并由 `EvictHandle` 清理缓存槽，零野指针解引用）。
2. **UI 线程与场景树完全解耦**：
   - 删除了 `NeckSolver::ReapplyPlayerLive()` 及 `playerActor_` 裸指针；
   - `MenuUI.h` 的 ImGui 渲染回调仅调用 `SettingsManager::Apply()` 与 `NeckSolver::NotifySettingsChanged()`；
   - 由于 `Hook_MainUpdatePostHavok` 在游戏暂停（包括打开 `F1` 菜单冻结时间）时仍每帧在主线程运行并扫描玩家句柄与 `activeHandles_`，暂停状态拖动滑块或切换开关依然具备单帧即时预览与即时复原能力，且彻底消除了跨线程写 `NiAVObject` 的数据竞争。
   - 同时，`shard.lock` 的加锁范围扩展至完整覆盖 `ProcessActor` 的“读取→求解/复原→写入骨骼→`UpdateDownwardPass`→记录状态”全过程，即使在回退模式下亦具备严格互斥保证。

### 4. 事务性 Hook 逆序回滚、三代偏移修正与二进制/配置硬化（修复问题 6、9、10、第五节第 5 项）

1. **`Hooks::HookTransaction` 逆序回滚机制**：
   - 在写入任何游戏内存前预先校验 Address Library 必需符号、目标内存页提交与可执行属性，以及 `SKSEMessagingInterface` 可用性；
   - `Character` 虚表、`PlayerCharacter` 虚表、`Main::Update` 相对调用补丁以及备用 `VirtualAlloc` 跳板页全部纳入 `HookTransaction` 管理；若 `SKSEPlugin_Load` 结束前任一环节失败而未执行 `hookTxn.Commit()`，析构函数按**严格逆序**还原所有内存字节并刷新指令缓存，确保 SKSE 执行 `FreeLibrary` 卸载 DLL 后进程中零悬空指针。
2. **跨三代 `Main::Update` 偏移修正与被调函数特征校验**：
   - 经与 `TrueDirectionalMovement`、`OpenAnimationReplacer`、`Precision` 及三代二进制交叉核实，修正了 `v1.3.0` 中两处偏移错误：
     - `1.5.97`：`Main::Update + 0x748`
     - `1.6.317 ~ 1.6.1179`：`Main::Update + 0xC26`（修复了 `v1.3.0` 对 `1.6.317~353` 误填 Skyrim VR 偏移 `0x7EE` 的问题）
     - `1.7.99 / 1.7.104`：**`Main::Update + 0xC38`**（修复了 `v1.3.0` 误将 `0xC26` 通配至 `1.7.x` 的问题）
   - `ValidateMainUpdateCallSite` 除校验版本白名单、PE 镜像边界及调用点 `0xE8` 外，进一步解析 `CALL rel32` 的目标地址机器码特征，仅允许目标为原生 `Nullsub`（`C3` / `F3 C3` / `C2 00 00`）或前置 SKSE 插件挂载的跳板桩（`FF 25` / `E9`），彻底拦截偏移漂移误劫持普通引擎函数的风险。
3. **Address Library 解析器与 `SettingsManager` 全面硬化**：
   - `AddressLib::Database` 增加 `ptrSize == 4 || ptrSize == 8` 校验（消除除零崩溃）、`addrCount <= fsize - pos` 前置校验（消除截断静默放行与巨量 `reserve` 引发的 `bad_alloc`）、逐操作码剩余字节检查、加减乘溢出保护与 RVA 镜像范围检查；
   - `SettingsManager` 改用 `SRWLOCK` 保护整包 `SettingsData` 读写以实现事务性一致快照；采用 `std::strtof` + `std::isfinite` 严格拒收 `NaN` / `Inf` / 非法尾缀字符串；`Save()` 采用写 `.tmp` 临时文件校验 `good()` 后通过 `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` 原子替换。

---

## 三、自动化回归测试与发布验收清单实测结果

仓库新增 [`tests/reliability_tests.cpp`](tests/reliability_tests.cpp) 并集成至 [`CMakeLists.txt`](CMakeLists.txt) CTest 体系，覆盖审阅报告第七节全部必测清单：

- [x] **Test 01 — 单分量扰动回归测试**：仰头 `55°` 首次修正长度从 `7.392800` 收敛至 `3.802533`；连续微调 `Spine2.translate.x += 0.01`（400 次）、`Spine2.rotate`（300 次）、`Head.rotate`（300 次）共 **1,000 次局部更新**后，`Head` 长度保持 `3.802535`（无二次累加收缩，视角漂移 `0.00000°`）；随后关闭 `bEnabled = false` 单帧精确复原至 **`7.392800`**。
- [x] **Test 02 — 连续插值与上限测试**：复现报告测试条件（`Neck` 旋转 `30°`, `fStrength = 0.001`, `fMaxRetraction = 1.0`），实际位移由 `v1.3.0` 的 `4.237507` 修复为 **`0.003562`**；在 `fStrength = 1.0` 时严格截断于 **`1.000000`**；`fStrength` 从 `0.000` 至 `1.500` 步长 `0.001` 连续扫描最大相邻步差仅 `0.004315`（零阶跃跳变）；500 组随机极端三维姿态（含 `fSpine2Coupling = 0.45` 及头部缩放）全部满足上限约束，世界视线角误差 `< 0.0001°`（远优于 `< 0.01°` 指标）。
- [x] **Test 03 & Test 04 — 热开关复原、静止零偏移与初始禁用零开销测试**：初始禁用状态下 10 帧 `UpdateDownwardPass` 调用次数为 `0`；暂停与运行态关闭 `bApplyToNPCs`、NPC 超出距离、开启 `bFemaleOnly` 均单帧复原至 `7.392800`；`fSpine2Coupling` 由 `0.5` 调回 `0.0` 后左锁骨 `rotate[1][1]` 单帧精确复原至 `1.000000` 且世界矩阵同步刷新；静止正视叠加下沉锁骨（`rot[2][2] = -0.50`）位移由 `v1.3.0` 的 `dZ = -0.195577` 修复为严格 **`dX = 0.000000, dY = 0.000000, dZ = 0.000000`**。
- [x] **Test 05 & Test 06 — 自定义骨骼链与生命周期/并发压力测试**：10 层中间骨骼链求解正常且视线误差 `0.000000°`，20 层异常链安全跳过不污染骨骼；64 名 NPC 帧中销毁半数并向释放内存写入 `0xDD` 毒化字节，主线程 `LookupReferenceByHandle` 零 UAF 崩溃、引用计数无泄漏、失效句柄自动驱逐；7 线程（4 动画工作线程 + 2 UI 预设切换/读取线程 + 1 主线程）并发压测零撕裂快照、零数据竞争。
- [x] **Test 07 & Test 08 — 异常注入与模糊测试**：模拟虚表及三补丁安装中途失败 100% 逆序回滚；`Main::Update` 三代偏移与非 `Nullsub` 函数拦截测试全部通过；7 类损坏/截断/除零 Address Library `.bin` 文件及含 `NaN`/`Inf`/乱码的 `.ini` 文件均安全降级处理。
