# Skyrim-NeckJointFix v1.3.0 严格代码可靠性审阅报告

**审阅结论：核心数学思路有一定合理性，但工程可靠性尚未达到稳定发布的标准。存在实际可复现的骨骼重复修正、关闭后无法恢复、位移安全限制失效，以及潜在的游戏闪退（CTD）风险。**

如果这是准备发布到 Nexus Mods 的正式版本，建议暂缓作为 Stable 版本发布，先修复报告中列出的高优先级（P0 / P1）问题。

本次审阅不仅包含全量源码静态分析与 SKSE64 官方加载器交叉核对，还使用 MSVC x64 编译器实际编译了源码，并编写了独立的模拟骨骼回归测试程序直接调用原始 `NeckSolver` 进行了实测验证。

---

## 一、审阅范围与总体评分

- **目标仓库**：`https://github.com/zxzx902/Skyrim-NeckJointFix`
- **审阅提交**：`dcbfca88d383ba93874008bd40e1d83c4884aab9`
- **插件版本**：v1.3.0（2026-12-17）
- **代码规模**：总计 2547 行（其中 C++ 核心源码约 2250 行）
- **交叉核对基准**：`ianpatt/skse64`（提交 `25b72352adb6543fa6d0bd3795780672b2e238e0`）

### 工程可靠性评分

> 注：以下为基于源码审阅与隔离测试的工程质量评价，不直接等同于实际游戏内的崩溃概率。

| 审阅项目 | 评分 | 评价 |
|---|---:|---|
| 源码可编译性 | 9/10 | MSVC x64 编译、链接无误 |
| 代码结构与可读性 | 7/10 | 模块划分清晰，部分注释存在过度承诺 |
| 核心运动学算法 | 6/10 | 整体反解思路合理，但部分数学约束不成立 |
| 骨骼防叠加机制 | 3/10 | **已实际复现重复收缩与漂移锁定** |
| 多线程安全 | 4/10 | 缓存有分片锁，但场景节点（`NiAVObject`）读写缺乏完整同步 |
| 内存及对象生命周期 | 3/10 | 跨动画阶段保存 `Actor*` 裸指针，存在 UAF 风险 |
| Hook 安装可靠性 | 4/10 | 缺乏事务回滚机制与充分的指令上下文校验 |
| 跨版本兼容性 | 5/10 | 有三代地址库适配设计，但硬编码偏移较多且缺少版本白名单校验 |
| 配置及异常处理 | 5/10 | 有基础参数 `clamp`，但非有限浮点数与文件 IO 异常路径不完整 |
| 存档与资产侵入性 | 9/10 | 纯运行时内存操作，无修改存档或外部模型资产的逻辑 |
| 自动化测试 | 1/10 | 仓库未附带单元测试或回归测试体系 |

**综合工程可靠性：5.0 / 10（属于有实用价值、但亟待加固状态机与生命周期管理的 Beta 版本）。**

---

## 二、实测复现的逻辑与算法缺陷

以下问题均通过独立模拟骨骼测试程序（模拟 `Actor`、`NiAVObject`、父子骨骼链与虚函数表）直接调用仓库原始 `NeckSolver` 实测复现。

### 🔴 问题 1：防叠加缓存存在严重缺陷，会导致脖子二次/多次叠加缩短且无法恢复

- **严重程度**：P0｜实测已复现
- **涉及代码**：`src/NeckSolver.h:149-200`

#### 机理分析
README 宣称拥有“64 分片 `SRWLOCK` 幂等防叠加缓存，杜绝逐帧累加漂移”。但源码中的缓存命中判定逻辑为：

```cpp
const bool sameAsWritten =
    slot.hasWritten &&
    slot.sp2Ptr == sp2Node &&
    slot.neckPtr == neckNode &&
    NearEqual(headNode->local.translate, slot.written.headTrans, 1.5e-3f) &&
    NearEqual(headNode->local.rotate,    slot.written.headRot,   1.5e-3f) &&
    NearEqual(neckNode->local.rotate,    slot.written.neckRot,   1.5e-3f) &&
    NearEqual(sp2Node->local.rotate,     slot.written.sp2Rot,    1.5e-3f) &&
    NearEqual(sp2Node->local.translate,  slot.written.sp2Trans,  1.5e-3f);
```

只要上述 5 项变换中有**任意一项**发生微小变化（`sameAsWritten == false`），代码就会进入 `else` 分支，**把当前整套骨骼的实时姿态直接覆盖写入 `slot.base`（原始基准姿态）**。

当出现“部分骨骼更新”时（例如：Havok 锁死了 `Head` 位移未重刷，插件已将 `Head` 缩短；随后其他动画/物理/头瞄插件仅微调了 `Spine2` 或 `Head` 旋转，而未重置 `Head.translate`）：
1. `sameAsWritten` 因 `Spine2` 变化而判定为 `false`；
2. 插件把**已经被缩短过的 `headNode->local.translate`** 当作全新的原始基准存入 `slot.base.headTrans`；
3. 求解器在已缩短的基础上再次叠加缩短；
4. 一旦 `headLen` 被缩到小于 `3.5f`，会触发第 198 行的长度保护 `if (headLen < 3.5f ...) return;` 直接提前退出，导致**即便关闭插件总开关也永远无法进入后续恢复分支**。

#### 实测数据
初始条件：`Neck` 长度 `20.0`，`Head` 长度 `7.3928`，仰头 `55°`，默认配置。

| 测试步骤 | `Head` 本地长度 | 状态说明 |
|---|---:|---|
| 初始原始骨骼 | `7.392800` | 正常 |
| 第 1 次求解修正 | `4.495531` | 正常缩短 |
| 姿态完全不变再次调用 | `4.495531` | 缓存命中跳过 |
| 仅微调 `Spine2.translate.x += 0.01` | **`2.299846`** | **发生二次叠加缩短（仅剩原长 31.1%）** |
| 继续微调 `Spine2` | `2.299846` | 触发 `< 3.5f` 长度保护被锁死 |
| 关闭插件总开关（`bEnabled = false`） | **`2.299846`** | **提前返回，无法恢复原始脖子长度** |

#### 修复建议
- 不要用“整套骨骼全部一致”的单一布尔值决定是否覆盖全部 `slot.base`；应按单个骨骼、单个变换分量分别追踪“是否为本插件上次写入值”。
- 恢复原始姿态的逻辑必须放在人形骨骼长度保护（`headLen < 3.5f`）**之前**执行。
- 仅在确认动画系统重新刷入了外部原始姿态时更新对应分量的 `base`。

---

### 🔴 问题 2：总体修正强度（`fStrength`）与最大回缩上限（`fMaxRetraction`）数学约束失效

- **严重程度**：P1｜实测已复现
- **涉及代码**：`src/NeckSolver.h:336-403`

#### 机理分析
在计算参考头部位置 `P_head_ref_sp2` 时（第 339-342 行）：

```cpp
const Engine::NiPoint3 P_head_ref_sp2 =
    P_neck_sp2 +
    ((cmeSp2.rot * R_n_new) * cmeNeck.trans) * sNeckChain +
    ((cmeSp2.rot * R_n_rest * cmeNeck.rot) * base.headTrans) * (sNeckChain * cmeNeck.scale);
```

第三项直接使用了静止绑定态矩阵 `R_n_rest`，而非当前动画的真实颈部旋转 `base.neckRot`。这意味着在叠加 `deltaBind` 之前，`P_head_ref_sp2` **已经隐式执行了一次完整的颈部力臂重置位移**，且该项：
1. **没有乘以 `cfg.strength`**；
2. **不受后续 `deltaBind.Length() > maxRetScaled` 的安全上限裁剪**。

#### 实测数据
测试条件：`Neck` 旋转 `30°`，总强度 `fStrength = 0.001`（0.1%），最大回缩限制 `fMaxRetraction = 1.0`。

- 预期最大位移：`<= 1.0`（且在 `0.1%` 强度下应接近 `0`）
- 实测头部实际位移：**`4.237507`**（超出安全上限 **4.24 倍**，且当 `strength` 从 `0` 调至 `0.0002` 时会产生阶跃跳变）。

#### 修复建议
严格满足边界不变量 $P_{\text{out}}(\text{strength}=0) = P_{\text{orig}}$ 与 $\|P_{\text{out}} - P_{\text{orig}}\| \le D_{\max}$：
1. 先用真实动画旋转 `base.neckRot` 算出原始头部在 `Spine2` 空间的位置 $P_{\text{orig}}$；
2. 算出全强度目标位置 $P_{\text{solved}}$；
3. 对总位移向量 $\Delta P = (P_{\text{solved}} - P_{\text{orig}})$ 统一做 `strength` 插值与 `maxRetraction` 模长截断，再反解 `T_h_new`。

---

### 🟠 问题 3：关闭 NPC 作用开关或超出距离后，不会主动恢复已修改的 NPC 骨骼

- **严重程度**：P1｜实测已复现
- **涉及代码**：`src/NeckSolver.h:113-123`、`src/NeckSolver.h:202-233`

#### 机理分析
第 114 行在检测到 `!isPlayer && !cfg.applyToNPCs`（或超出 `maxNpcDistance`）时直接 `return;`，而恢复 `slot.base` 的代码位于第 208 行的 `if (!scopeEnabled)` 块中，永远无法到达。

#### 实测数据
NPC 头部长度在开启修正时从 `7.392800` 变为 `4.495531`；随后将 `bApplyToNPCs` 设为 `false`，再次更新时头部长度依然停留在 **`4.495531`**。在 Havok `lockTranslation` 未重刷平移轨道的帧里，NPC 会一直残留变形。

#### 修复建议
将提前退出条件合并进 `scopeEnabled` 判定中：若该角色的缓存槽位标记为 `hasWritten == true` 且当前仍在插件接管状态，退出作用域时应先执行一次 `base` 恢复并清除 `hasWritten` 标记，随后再跳过后续帧。

---

### 🟠 问题 4：关闭 `Spine2` 胸椎联动后，锁骨（Clavicle）残留历史旋转且场景树更新不完整

- **严重程度**：P1｜实测已复现
- **涉及代码**：`src/NeckSolver.h:414-434`

#### 机理分析
当用户开启 `fSpine2Coupling > 0` 后又将其调回 `0` 时，`sp2ArchDeg` 变为 `0`：
1. 代码写回了 `sp2Node`，但 `if (sp2ArchDeg > 1e-3f)` 为假，**没有将 `lClavNode` / `rClavNode` 恢复为 `base.lClavRot` / `base.lClavTrans`**；
2. `else` 分支仅对子节点 `neckNode->UpdateDownwardPass()` 做了更新，未从 `sp2Node` 向下更新，导致 `Spine2` 与双肩锁骨的世界变换矩阵未能同步刷新。

#### 实测数据
开启 `fSpine2Coupling = 0.5` 后左锁骨 `rotate[1][1]` 从 `1.000000` 变为 `0.984196`；将联动调回 `0.0` 后，左锁骨依然停留在 **`0.984196`** 未恢复。

---

### 🟠 问题 5：“默认站立严格零位移”的宣传不严格成立

- **严重程度**：P2｜实测已复现
- **涉及代码**：`src/NeckSolver.h:369-388`

#### 机理分析
锁骨下沉联动补偿的门控系数为：

```cpp
const float gate = std::clamp(tiltSin * 2.0f, 0.25f, 1.0f);
```

由于下限硬编码为 `0.25f`，即便头部完全处于静止正视姿态（$\Delta R = \mathbf{I}$，`tiltSin == 0`），只要角色双肩锁骨姿态偏低，仍会保留 25% 的轴向回缩。实测在静止头颈矩阵 + 下沉锁骨姿态下产生了 `dZ = -0.195577` 的非零偏移。若设计目标是正视零干扰，`tiltSin == 0` 时门控下限应平滑归零。

---

## 三、潜在游戏闪退（CTD）与并发安全隐患

以下问题通过静态路径分析与 SKSE64 官方加载器源码交叉核实确认。

### 🔴 问题 6：Hook 安装半途失败无回滚，SKSE 卸载 DLL 后留下悬空虚表指针（必崩路径）

- **严重程度**：P0｜已与 SKSE 官方加载器交叉确认
- **涉及代码**：`src/main.cpp:279-285`、`src/main.cpp:391-393`
- **SKSE 官方参考**：`skse64/PluginManager.cpp:201-205`

#### 机理分析
```cpp
g_origCharacterUpdateAnim = SwapVtableSlot(g_vtCharacterAddr, kVtableSlot_UpdateAnimation, &Hook_CharacterUpdateAnimation);
g_origPlayerUpdateAnim    = SwapVtableSlot(g_vtPlayerAddr,    kVtableSlot_UpdateAnimation, &Hook_PlayerUpdateAnimation);

if (!g_origCharacterUpdateAnim || !g_origPlayerUpdateAnim) {
    Log::Logger::Get().Error("Failed to install UpdateAnimation vtable hooks via VirtualProtect.");
    return false;
}
```

若第 1 个 `Character` 虚表篡改成功，而第 2 个 `PlayerCharacter` 虚表修改失败（或后续初始化返回 `false`），`SKSEPlugin_Load` 会返回 `false`。
经核对 SKSE64 官方 `PluginManager.cpp`：当 `SKSEPlugin_Load` 返回失败时，SKSE 会立即执行 `FreeLibrary(plugin.handle)` **将本插件 DLL 从进程地址空间卸载**。此时 `Character` 虚表槽位 `0x7D` 仍指向已卸载 DLL 内的 `Hook_CharacterUpdateAnimation` 地址，游戏进入主界面刷新任意 NPC 动画时即刻触发访问违例（CTD）。

#### 修复建议
所有虚表与代码补丁安装必须实现事务性回滚：先校验所有目标地址与内存页可写性，若中途任一步骤失败，按逆序将已替换的虚表槽恢复为原始函数指针后再返回 `false`。

---

### 🔴 问题 7：跨阶段缓存 `Actor*` 裸指针并用解引用 `actor->vtable` 验活（UAF 风险）

- **严重程度**：P0｜潜在 CTD
- **涉及代码**：`src/main.cpp:50-87`、`src/main.cpp:128-144`、`src/NeckSolver.h:81-87`

#### 机理分析
1. `FrameActorBuffer` 在多线程 `UpdateAnimation` 期间收集 `Engine::Actor*` 裸指针，延迟到 `Main::Update` 阶段遍历消费；同时 `playerActor_` 也以裸指针缓存供 UI 线程随时调用 `ReapplyPlayerLive()`。
2. 第 137 行试图通过读取虚表验活：
   ```cpp
   // Verify C++ object vtable is still live Character or PlayerCharacter
   const auto vt = reinterpret_cast<std::uintptr_t>(actor->vtable);
   ```
   **在 C++ 中，对已销毁/释放的对象解引用读取 `actor->vtable` 本身就是未定义行为（Use-After-Free）**。一旦该内存页在析构后被释放或重用，读取瞬间即可崩溃，无法起到安全验活作用。

#### 修复建议
改用引擎原生的引用句柄（`ActorHandle` / `BSPointerHandle`）存储角色标识，在 `Main::Update` 主线程消费时通过句柄安全解析出存活的 `NiPointer<Actor>` 智能指针并在处理期间持有引用计数。

---

### 🔴 问题 8：64 分片锁仅保护了内部缓存槽，未保护 `NiAVObject` 骨骼节点并发读写

- **严重程度**：P1｜数据竞争风险
- **涉及代码**：`src/main.cpp:110-144`、`src/MenuUI.h:222-225`、`src/NeckSolver.h:145-191, 414-436`

#### 机理分析
`ProcessActor` 存在三条触发路径：
1. Havok / 动画工作线程触发的 `Hook_CharacterUpdateAnimation`；
2. 主线程触发的 `Hook_MainUpdatePostHavok`；
3. 渲染 / ImGui UI 线程触发的 `MenuIntegration::Render() -> ReapplyPlayerLive()`。

当前 `shard.lock` 在第 190 行读取完 `slot.base` 后即被释放，随后的 `local.rotate` / `local.translate` 写入以及 `UpdateDownwardPass()` 均在**无锁状态**下直接操作引擎场景图节点。UI 线程实时拖动滑块调用 `ReapplyPlayerLive()` 时，可能与正在执行的动画线程同时读写玩家同一棵骨骼树并并发调用 `UpdateDownwardPass`，引发矩阵撕裂或崩溃。

#### 修复建议
- UI 线程仅更新配置快照与脏标记，**不要在 ImGui 渲染回调中直接调用 `ProcessActor` 修改 3D 场景树**；
- 评估将架构简化为“前序阶段仅收集 `ActorHandle`，主线程 Post-Havok 阶段统一单次读取、求解并写回骨骼”，消除双阶段重复写入。

---

## 四、跨版本兼容性与二进制解析审阅

### 🟠 问题 9：跨三代“零脆弱结构体偏移依赖”表述失实，且 `Main::Update` 钩子校验过弱

- **严重程度**：P1
- **涉及代码**：`src/Engine.h:20-43, 217-278`、`src/main.cpp:195-216`

1. **硬编码偏移依然存在**：`Engine.h` 硬编码了 `NiAVObject` 布局（`parent +0x30`、`local +0x48`、`world +0x7C`）、虚表槽位（`GetObjectByName 0x2A`、`UpdateDownwardPass 0x2C`、`Actor::Get3D 0x6F`、`Actor::IsDead 0x99`、`UpdateAnimation 0x7D`）以及 `TESObjectREFR::baseObject (+0x40)`、`TESForm::formType (+0x1A)`、`TESActorBaseData::flags (+0x38)`。代码中的 `static_assert(offsetof(...))` 仅校验了插件自建结构体的内部对齐，无法检验宿主游戏二进制的真实布局。
2. **`Main::Update` 调用点通配风险**：`ver.IsAE629OrNewer()` 对所有 `>= 1.6.629` 及未来所有的 `1.7.x+` 一律硬编码偏移 `+0xC26`，且仅检查首字节 `site[0] == 0xE8`（相对 `CALL`）。若未来游戏小版本更新导致函数体偏移变动且 `+0xC26` 恰好落在另一条 `CALL` 指令首字节上，插件将错误劫持无关函数。建议增加调用点前后特征字节序列（Signature）校验或明确受支持版本白名单。
3. **SKSE 版本标志命名混淆**：`Engine.h:25` 将 `versionIndependenceEx`（插件内命名为 `structureIndependence`）的 `1u << 1` 命名为 `kStructureIndependent_UpdatedStructs`。对照 SKSE64 官方 `PluginAPI.h:320`，该位实际为 `kVersionIndependentEx_AddressLibraryV5`（兼容 1.7.99+ Format 5 地址库）。虽然最终按位或出的数值 `0x3` 碰巧同时置上了 `NoStructUse (bit 0)` 与 `AddressLibraryV5 (bit 1)` 从而能通过 SKSE 检查，但枚举语义错误极易在后续维护时埋下隐患。

---

### 🟠 问题 10：Address Library 二进制解析器缺乏逐项边界检查与除零保护

- **严重程度**：P1
- **涉及代码**：`src/AddressLib.h:133-191`

在解析 Format 1 / Format 2 地址库文件时：
1. 循环条件 `for (uint32_t i = 0; i < addrCount && pos < fsize; ++i)` 内部根据 `low` / `high` 操作码每次向后读取 1~8 字节（`readU16` / `readU32` / `readU64`），**读取前未检查 `pos + N <= fsize`**，遇到截断或损坏的 `.bin` 文件会发生 `std::vector` 越界内存读取；
2. 第 166 行 `(high & 8) ? (prevOff / ptrSize) : prevOff` 未校验文件头读出的 `ptrSize != 0`，损坏文件可触发整数除零异常；
3. 循环因 `pos >= fsize` 提前终止（实际条目少于 `addrCount`）时，函数依然返回 `true` 将残缺地址表标记为加载成功。

---

## 五、数学细节、性能与配置管理问题（P2）

1. **README `< 1e-15` 精度承诺失实**：插件全程采用单精度 `float`（机器精度 $\epsilon \approx 1.19 \times 10^{-7}$），经过多步三角函数、矩阵连乘与 Gram-Schmidt 正交化后，单精度浮点数不可能达到双精度量级的 $10^{-15}$ 误差。应改为实测角误差（例如 `< 0.01°`）。
2. **自定义骨骼中间节点超过 6 层静默降级**：`GetChainBetween`（`src/NeckSolver.h:483-503`）最多向上回溯 6 层父节点，若自定义骨骼在 `Spine2` 与 `Neck` 之间插入更多辅助节点，未找到祖先时直接返回默认单位变换而不报错跳过，会导致后续矩阵空间错位。
3. **`FrameActorBuffer` 并非无锁结构**：注释自称 `Lock-free per-frame actor collector`（`src/main.cpp:49`），实际每次 `Record()` 均获取排他锁 `AcquireSRWLockExclusive` 并做 $O(N)$ 线性去重扫描。
4. **插件初始禁用时仍产生多余场景树更新**：当 `bEnabled = false` 从启动保持禁用时，`ProcessActor` 仍会每次写回未变化的 `base` 并调用 `sp2Node->UpdateDownwardPass()`，产生无意义开销。
5. **配置快照非事务原子性 & `std::stof` 未过滤 `NaN/Inf`**：`SettingsManager` 对 20 个配置项分别使用独立的 `relaxed` 原子变量，`Snapshot()` 在并发修改时可能读到新旧混杂的半套预设参数；且 `Load()` 中 `std::stof("nan")` 解析出的 `NaN` 穿过 `std::clamp` 后仍可能污染配置。

---

## 六、安全性与存档侵入性核查

经通读全部文件（含 CMake 构建脚本与导出表），确认：

- **无存档污染**：未注册 SKSE Cosave 序列化接口，不写入任何存档数据，无 `.esp/.esl` 依赖，随时卸载不会损坏既有存档文件本身。
- **无资产破坏**：不修改磁盘上的 `.nif` / `.hkx` / `.tri` 文件。
- **无恶意代码行为**：无联网请求、无进程注入外部程序、无隐私路径扫描；仅在 `Documents\My Games\Skyrim Special Edition\SKSE\NeckJointFix.log` 与 `Data\SKSE\Plugins\NeckJointFix.ini` 进行常规读写。

> 注：以上结论针对 GitHub 仓库当前源码；本次审阅未校验其 GitHub Releases 预编译二进制 DLL 是否与源码 100% 一致（建议用户自行从源码编译或核对构建产物）。

---

## 七、修复优先级路线图与发布验收清单

### 建议修复顺序

| 优先级 | 模块 | 具体整改项 |
|---|---|---|
| **P0** | `main.cpp` | 为 `InstallHooks` 增加失败逆序回滚，防止 `FreeLibrary` 后虚表悬空导致必崩 |
| **P0** | `main.cpp` / `NeckSolver.h` | 废除跨阶段 `Actor*` 裸指针缓存与 `actor->vtable` 验活，改用引擎 `ActorHandle` |
| **P0** | `NeckSolver.h` | 重构姿态缓存状态机：逐分量区分“插件写入值”与“外部动画输入值”，把恢复逻辑移至长度保护之前 |
| **P1** | `main.cpp` / `MenuUI.h` | 收敛为单一主线程 Post-Havok 骨骼写入阶段；UI 回调禁止直接调用 `ProcessActor` 改场景树 |
| **P1** | `NeckSolver.h` | 修复 `P_head_ref_sp2` 未随 `fStrength` 插值及不受 `fMaxRetraction` 约束的问题 |
| **P1** | `NeckSolver.h` | 补齐关闭 NPC 开关、超出距离、关闭 `Spine2` 联动时的骨骼与锁骨恢复逻辑 |
| **P1** | `AddressLib.h` / `main.cpp` | 补全地址库解析逐字节边界检查与 `ptrSize != 0` 校验；为 `Main::Update+offset` 增加指令特征校验 |
| **P2** | `NeckSolver.h` / `Settings.h` | 修正 `tiltSin == 0` 时的锁骨门控下限、配置整包原子快照、`NaN/Inf` 过滤及 README 过度宣传措辞 |

### 正式版（Stable）发布前必测清单

- [ ] **单分量扰动回归测试**：在已缩短状态下单独微调 `Spine2` 平移/旋转或 `Head` 旋转 1000 次，`Head` 长度不发生二次累加收缩。
- [ ] **连续插值与上限测试**：`fStrength` 从 `0.00` 连续递增至 `1.00` 无阶跃跳变；任意姿态下总位移严格 `<= fMaxRetraction`。
- [ ] **热开关恢复测试**：在游戏暂停与运行状态下分别关闭总开关、`bApplyToNPCs`、`fSpine2Coupling`，玩家与周围 NPC 头颈及锁骨均能单帧精确复原。
- [ ] **生命周期压力测试**：高密度 NPC 场景下频繁快速旅行、进出室内外加载门、控制台批量生成与销毁 Actor、连续读档无 CTD。
- [ ] **异常注入测试**：模拟损坏/截断的 Address Library `.bin` 文件、模拟单个 Hook 安装失败，确认插件能干净降级退出且游戏正常进入。
