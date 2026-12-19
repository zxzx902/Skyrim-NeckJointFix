# Skyrim-NeckJointFix (v1.4.0)

**Runtime 3D Cervical Kinematics & Anti-Giraffe-Neck SKSE64 Plugin for *The Elder Scrolls V: Skyrim***  
**《上古卷轴5：天际》特定动画角色脖子不自然伸长与侧歪运行时三维运动学修复插件**

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Skyrim-1.5.97%20%7C%201.6.x%20%7C%201.7.99%2F104-success)](#3-单-dll-跨三代版本1597--16x--17x通用与工程可靠性架构)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus)](#5-源码编译与自动化回归测试-vs2022--vs2026)
[![Changelog](https://img.shields.io/badge/Changelog-v1.4.0-informational.svg)](CHANGELOG.md)

- **Single Universal `.dll`**: Natively supports **Skyrim SE `1.5.97`**, **Skyrim AE `1.6.x` (`1.6.317` ~ `1.6.1170` / GOG `1.6.1179`)**, and **Skyrim `1.7.x` (`1.7.99` / `1.7.104`)** in one zero-CRT-dependency binary (`/MT`).
- **Zero Asset / Save Intrusion**: No `.esp` / `.esl`, no `.nif` / `.tri` / `.hkx` edits, no cosave data written. Works out of the box with all body replacers (CBBE 3BA, BHUNP, UBE, HIMBO), High Poly Head, Vanilla/EFM heads, and pre-generated NPC FaceGen meshes.
- **Hardened Lifecycle & Concurrency Safety (v1.4.0)**: Engine-native `ActorHandle` (`BSPointerHandle`) + ref-counted `ActorPtr` resolution, unified Main-Thread Post-Havok scene-graph mutation, per-component idempotent pose state machine, transactional RAII hook rollback, and a 1,195-assertion CTest regression suite.
- **Live In-Game Tuning (`F1`)**: Optional native integration with **SKSE Menu Framework** (Bilingual `简体中文 / English`), featuring live 3D telemetry and race-free paused-scene preview.

---

## 目录 / Contents

1. [问题成因：为什么天际角色在特定动画下会变“长颈鹿脖子”或“歪脖子”？](#1-问题成因为什么天际角色在特定动画下会变长颈鹿脖子或歪脖子)
2. [核心算法：统一 `Spine2` 空间三轴正交球铰求解器](#2-核心算法统一-spine2-空间三轴正交球铰求解器)
3. [单 DLL 跨三代版本（1.5.97 / 1.6.x / 1.7.x）通用与工程可靠性架构](#3-单-dll-跨三代版本1597--16x--17x通用与工程可靠性架构)
4. [安装与游戏内实时调参说明](#4-安装与游戏内实时调参说明)
5. [源码编译与自动化回归测试 (VS2022 / VS2026)](#5-源码编译与自动化回归测试-vs2022--vs2026)
6. [English Technical Summary](#6-english-technical-summary)
7. [更新日志（v1.4.0 变更明细）](CHANGELOG.md)

---

## 1. 问题成因：为什么天际角色在特定动画下会变“长颈鹿脖子”或“歪脖子”？

通过对原版/XPMSSE 骨骼（`skeleton_female.nif` / `skeleton.hkx`）、身形网格（`femalebody_1.nif`）与头模网格（原版头及高面头 High Poly Head `femalehead.nif`）的二进制蒙皮绑定分析，天际角色在**上半身前倾并抬头平视或侧向转头**（如前倾坐姿、潜行蹲姿、靠桌、扶膝、趴跪、Poser 摆姿、OStim 交互以及叠加了 TDM 万向移动头瞄 / 视线追踪）时出现怪异长脖子与侧向歪斜，源于三处底层引擎与资产缺陷叠加：

1. **`NPC Neck [Neck]` 蒙皮权重为 `0%`**：
   - 身形网格在锁骨颈根接缝处（$Z \approx 110 \sim 114$）`95% ~ 100%` 绑定在胸椎 `NPC Spine2 [Spn2]` 上；
   - 头模（无论原版头还是 High Poly Head）的 `BSDismemberSkinInstance` 中**仅有 `['NPC Spine2 [Spn2]', 'NPC Head [Head]']` 两根骨骼，完全不存在 `NPC Neck [Neck]`**；从下颌与脖颈中上段（$Z \ge 115$）开始，`85% ~ 98%` 的权重直接归属 `NPC Head [Head]`。
2. **`NPC Head [Head]` 旋转枢轴位置过高（位于颅骨正中心而非颅底寰枕关节 C1）**：
   - 角色下颌与喉部转折高度在 $Z \approx 114.8$，真实人类仰头/侧倾的解剖学支点（颅底寰枕关节 C1）在 $Z \approx 115.3 \sim 115.8$；
   - 但 B 社将 `NPC Head [Head]` 的旋转中心放在了 **$Z = 120.344$（鼻梁与耳道所在的颅骨中心）**，比真实颅底支点高出约 `5` 个天际单位！
   - **正侧面钟摆拉长效应**：当角色身体前倾、同时 `NPC Head` 绕 $Z = 120.344$ 向后仰起 `-55° ~ -75°` 以平视前方时，位于枢轴下方的整个下巴、喉部与上段脖子像钟摆底端一样被大幅向前甩离胸口——实测前喉长度暴增至原长的 **`180% ~ 237%`**，后颈也反常拉长至 **`116% ~ 128%`**。
   - **背面复合旋转歪脖子效应**：当角色前倾的同时侧向转头/追随镜头（如 TDM 头瞄形成 `Yaw + Pitch/Roll` 复合旋转）时，高枢轴与 `NPC Neck` 力臂会将颅底向侧面甩出 `2 ~ 3.5` 个单位，导致从背后观察时脖子向一侧折歪 `30° ~ 45°`。
3. **`skeleton.hkx` 的 `lockTranslation = true` 吞掉了动画师的手动修正**：
   - 即便部分动作作者在 `.hkx` 中手动调短了 `NPC Head` 的 Z 轴平移，Havok 运行时也会因 `lockTranslation = true` 强制丢弃动画位移轨道或跳过平移重刷。

---

## 2. 核心算法：统一 `Spine2` 空间三轴正交球铰求解器

`NeckJointFix` 采用**前序句柄收集 + 主线程 Post-Havok 统一骨骼求解架构**（`UpdateAnimation` 虚表钩子 `0x7D` 仅记录 `RefHandle`，由 `Main::Update` 帧末异步动画汇总钩子在主线程统一解析存活 `ActorPtr` 并写入 `NiAVObject`），在每帧所有 Havok 工作线程及 TDM/Gaze 头瞄完成后、物理（Faster HDT-SMP / CBPC）与画面渲染之前，在 `NPC Spine2` 绑定空间对头部三维总旋转 $\Delta R$ 执行闭式正交修正：

1. **三轴正交解耦球铰补偿 & 严格边界不变量**：
   - **`X` 轴（左右防歪，`fLateralRatio = 0.68`）**：施加三维球铰 C1 侧向补偿，抵消高枢轴与 `Neck` 力臂在 `Yaw + Pitch/Roll` 复合姿态下的左右甩偏，将颅底锁在两肩正中央的脊柱中线上。
   - **`Y` 轴（前后居中，`fDorsalRatio = 0.22`）**：独立温和控制前后方向偏移，避免过度向背侧推挤导致后颈挤成直角台阶或下巴底压出折痕。
   - **`Z` 轴（沿颈缩短，`fC1PivotRatio = 0.72` + `fExtensionCompress = 1.20`）**：沿颈椎轴线收回肩膀，消除长颈鹿伸长。
   - **严格数学边界约束**：对总位移向量 $\Delta P = (P_{\text{solved}} - P_{\text{orig}})$ 统一执行 `fStrength` 连续线性插值与 `fMaxRetraction` 欧氏模长硬截断，严格满足 $P_{\text{out}}(\text{strength}=0) = P_{\text{orig}}$（零阶跃跳变）与 $\|P_{\text{out}} - P_{\text{orig}}\| \le f_{\text{MaxRetraction}}$。
   - **站立与纯水平转头严格零偏移**：锁骨下沉门控在 `tiltSin == 0` 时经 Smoothstep 平滑归零；默认站立（$\Delta R = \mathbf{I}$）及纯水平左右转头时三维位移严格为 `(0, 0, 0)`，且后续静止帧零多余场景树更新。
2. **360° 全向 Rodrigues 最小旋转颈轴对齐 & 视线严格守恒**：
   - 通过 Rodrigues 最小旋转向量在任意 360° 朝向下平滑收敛 `NPC Neck` 的异常前探与侧撇，再通过正交逆矩阵 $R_h^{\text{new}} = R_{\text{cme\_neck}}^T (R_n^{\text{new}})^T R_{\text{cme\_sp2}}^T R_{\text{total}}$（配合 Gram-Schmidt 列正交归一化）反解头部局部旋转，确保 **`NPC Head` 在世界空间的三维视线朝向单精度角误差 `< 0.01°`**。
   - 支持最多 **16 层自定义骨骼中间辅助节点**（如 `CME Spine2`、`CME Neck`、XPMSSE/OStim 编辑骨骼），遇到拓扑不匹配或异常链深时安全跳过不污染矩阵。
3. **逐分量幂等防叠加状态机与单帧完整热复原**：
   - 对 `Spine2`、`Neck`、`Head` 与双侧 `Clavicle` 逐骨骼、逐平移/旋转分量独立追踪“本插件写入值”与“外部动画刷新值”，在局部单分量扰动（如 `lockTranslation` 未重刷 `Head.translate` 而仅微调 `Spine2` 或 `Head.rotate`）下配合 $SO(3)$ 父空间解包杜绝二次叠加收缩。
   - 关闭总开关、关闭 `bApplyToNPCs`、NPC 超出 `fMaxNpcDistance`、切换 `bFemaleOnly` 或将 `fSpine2Coupling` 调回 `0.00` 时，均在单帧内精确复原头颈、胸椎及双肩锁骨的本地与世界变换矩阵（暂停菜单下同样即时生效）。

---

## 3. 单 DLL 跨三代版本（1.5.97 / 1.6.x / 1.7.x）通用与工程可靠性架构

- **双代 SKSE Loader 标准握手导出**：同时导出 `SKSEPlugin_Query`（兼容 `1.5.97` 的 SKSE `2.0.20`）、标准 `SKSEPlugin_Version`（对齐官方 `PluginAPI.h`：`versionIndependenceEx = kVersionIndependentEx_NoStructUse | kVersionIndependentEx_AddressLibraryV5`，`versionIndependence = kVersionIndependent_AddressLibraryPostAE`）及 `SKSEPlugin_Load`。
- **三代 Address Library 二进制格式硬化解析**：
  - `1.5.x`（`version-1-5-97-0.bin`）：**Format 1**（`SE_ID`）
  - `1.6.x`（`versionlib-1-6-1170-0.bin`）：**Format 2**（差分编码 `AE_ID`）
  - `1.7.x`（`versionlib-1-7-99-0.bin` / `versionlib-1-7-104-0.bin`）：**Format 5**（96 字节头 + 平面 `uint32` RVA 表 `AE_ID`）
  - 内置逐操作码剩余字节边界校验、`ptrSize` 合法性校验（防除零）、防整数下溢/上溢与 PE 镜像范围（`SizeOfImage`）校验。
- **引擎原生 `RefHandle` 生命周期安全 & 事务性 Hook 回滚**：
  - 跨线程/跨阶段仅传递 32 位引擎 `RefHandle`（`CreateRefHandle` + `LookupReferenceByHandle` -> 引用计数 `ActorPtr`），彻底杜绝跨阶段缓存 `Actor*` 裸指针引发的 Use-After-Free。
  - `HookTransaction` RAII 逆序回滚守卫保证任一初始化步骤失败时完整还原所有虚表槽与代码补丁；`Main::Update` 钩子采用显式版本白名单（`1.5.97` `+0x748`、`1.6.317~1.6.1179` `+0xC26`、`1.7.99/1.7.104` `+0xC38`）+ 调用点 `0xE8` + 目标 `Nullsub`/`BranchTrampoline` 机器码特征双重校验。
- **稳定基类 ABI 边界 & 零外部 VC++ 运行库依赖**：不访问在 `1.6.629 / 1.6.1130` 发生偏移变动的 `Actor` 尾部成员，仅使用跨三代恒定的 NetImmerse `NiAVObject` 基类布局与 `TESForm` / `BSHandleRefObject` / `TESObjectREFR` 头部基类 ABI；采用 `/MT` 静态链接 CRT，仅依赖 Windows 原生系统 DLL。

---

## 4. 安装与游戏内实时调参说明

1. **前置要求**：
   - SKSE64（对应你的游戏本体版本）
   - [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)
   - *（可选）* [SKSE Menu Framework](https://www.nexusmods.com/skyrimspecialedition/mods/120352)（用于游戏内按 `F1` 呼出可视化调参面板；UI 线程仅原子提交配置快照，由主线程无竞争实时刷新预览）
2. **安装**：将 Release 压缩包通过 **Mod Organizer 2 (MO2)** 或 Vortex 安装并勾选即可（任意排序位置均可，随时可安全卸载）。
3. **日志路径**：`Documents\My Games\Skyrim Special Edition\SKSE\NeckJointFix.log`
4. **配置文件**：`Data\SKSE\Plugins\NeckJointFix.ini`（模板见仓库 [`config/NeckJointFix.ini`](config/NeckJointFix.ini)，采用临时文件原子替换写入并自动过滤非法数值）。

---

## 5. 源码编译与自动化回归测试 (VS2022 / VS2026)

本项目为零第三方库依赖的纯净 C++20 工程（开启 `/W4 /WX` 零警告严格编译），支持 **Visual Studio 2022** 或 **Visual Studio 2026** + **CMake 3.21+** + **Ninja** 一键编译及自动化回归测试：

```bat
REM 在 x64 Native Tools Command Prompt for VS 2022 / 2026 中执行:
cmake --preset release
cmake --build --preset release
ctest --test-dir build --output-on-failure
```

编译产物位于 `build/NeckJointFix.dll`、`build/NeckJointFix.pdb` 以及回归测试程序 `build/NeckJointFixTests.exe`（覆盖防叠加单分量 1000 次扰动、强度连续性与安全上限、暂停/运行热开关复原、`RefHandle` UAF 内存投毒压力测试、Hook 失败逆序回滚及损坏 `.bin`/`.ini` 模糊测试共 1,195 项断言）。

---

## 6. English Technical Summary

**Skyrim-NeckJointFix (v1.4.0)** fixes the "giraffe neck" elongation and sideways neck shear seen during forward-leaning + upward/sideways-gazing animations (sitting, sneaking, leaning, Poser, OStim, and TDM/Gaze headtracking).

- **Root Cause**: Vanilla and High Poly Head meshes have **0% skin weight on `NPC Neck [Neck]`** (skinning exclusively between `NPC Spine2` and `NPC Head`), while `NPC Head`'s pivot sits at skull-center height ($Z = 120.344$) rather than the anatomical atlanto-occipital C1 joint ($Z \approx 115.5$). Backward head pitch swings the lower skull/jaw outward like a pendulum, while combined `Yaw + Pitch/Roll` swings the skull base sideways off the spinal midline.
- **Solution & Reliability**: Collects engine-native `RefHandle`s during animation updates and evaluates a closed-form 3-axis decoupled spherical C1 relocation + 360° Rodrigues neck-axis alignment on a unified Main-Thread Post-Havok pass via ref-counted `ActorPtr` lookup. Enforces $P_{\text{out}}(\text{strength}=0) = P_{\text{orig}}$, $\|P_{\text{out}} - P_{\text{orig}}\| \le f_{\text{MaxRetraction}}$, `< 0.01°` world head/eye gaze conservation, exact `(0, 0, 0)` standing rest-pose offset, per-component idempotent anti-accumulation with single-frame hot restoration, transactional RAII hook rollback, and zero save/asset modification across Skyrim SE `1.5.97`, AE `1.6.x`, and `1.7.99` / `1.7.104`.
