# Skyrim-NeckJointFix

**Runtime 3D Cervical Kinematics & Anti-Giraffe-Neck SKSE64 Plugin for *The Elder Scrolls V: Skyrim***  
**《上古卷轴5：天际》特定动画角色脖子不自然伸长与侧歪运行时三维运动学修复插件**

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Skyrim-1.5.97%20%7C%201.6.1170%20%7C%201.7.x-success)](#universal-3-generation-single-dll-architecture)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus)](#building-from-source)

- **Single Universal `.dll`**: Natively supports **Skyrim SE `1.5.97`**, **Skyrim AE `1.6.x` (`1.6.640` / `1.6.1170` / GOG `1.6.1179`)**, and **Skyrim `1.7.x` (`1.7.99` / `1.7.104+`)** in one zero-dependency binary.
- **Zero Asset / Save Intrusion**: No `.esp` / `.esl`, no `.nif` / `.tri` / `.hkx` edits, no cosave data written. Works out of the box with all body replacers (CBBE 3BA, BHUNP, UBE, HIMBO), High Poly Head, Vanilla/EFM heads, and thousands of pre-generated NPC FaceGen meshes.
- **Live In-Game Tuning (`F1`)**: Optional native integration with **SKSE Menu Framework** (Bilingual `简体中文 / English`), featuring live 3D telemetry and instant paused-scene preview.

---

## 目录 / Contents

1. [问题成因：为什么天际角色在特定动画下会变“长颈鹿脖子”或“歪脖子”？](#1-问题成因为什么天际角色在特定动画下会变长颈鹿脖子或歪脖子)
2. [核心算法：统一 `Spine2` 空间三轴正交球铰求解器](#2-核心算法统一-spine2-空间三轴正交球铰求解器)
3. [单 DLL 跨三代版本（1.5.97 / 1.6.1170 / 1.7.x）通用架构](#3-单-dll-跨三代版本1597--161170--17x通用架构)
4. [安装与游戏内实时调参说明](#4-安装与游戏内实时调参说明)
5. [源码编译指南 (VS2022 / VS2026)](#5-源码编译指南-vs2022--vs2026)
6. [English Technical Summary](#6-english-technical-summary)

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
   - 即便部分动作作者在 `.hkx` 中手动调短了 `NPC Head` 的 Z 轴平移，Havok 运行时也会因 `lockTranslation = true` 强制丢弃动画位移轨道并锁死回 `7.3928`。

---

## 2. 核心算法：统一 `Spine2` 空间三轴正交球铰求解器

`NeckJointFix` 采用与 `Mu Joint Fix` 同源的**双阶段动画后置骨骼补偿架构**（`UpdateAnimation` 虚表钩子 `0x7D` + `Main::Update` 帧末异步动画汇总钩子），在每帧所有 Havok 工作线程及 TDM/Gaze 头瞄写入 `NiNode` 之后、物理（Faster HDT-SMP / CBPC）与画面渲染之前，直接在 `NPC Spine2` 绑定空间对头部三维总旋转 $\Delta R$ 执行闭式正交修正：

1. **三轴正交解耦球铰补偿（X 满额锁中防歪 + Y 柔和背移 + Z 强力轴向缩短）**：
   - **`X` 轴（左右防歪，`fLateralRatio = 0.68`）**：施加完整的三维球铰 C1 侧向补偿，彻底抵消高枢轴与 `Neck` 力臂在 `Yaw + Pitch/Roll` 复合姿态下的左右甩偏，将颅底死死钉在两肩正中央的脊柱中线上（侧歪误差 `< 0.04` 单位）。
   - **`Y` 轴（前后居中，`fDorsalRatio = 0.22`）**：独立温和控制前后方向偏移，避免过度向背侧推挤导致后颈挤成直角台阶或下巴底压出折痕。
   - **`Z` 轴（沿颈缩短，`fC1PivotRatio = 0.72` + `fExtensionCompress = 1.20`）**：强力沿颈椎轴线收回肩膀，消除长颈鹿伸长。
   - **站立与纯水平转头零干扰**：因基准偏移沿颈轴方向定义，默认站立（$\Delta R = \mathbf{I}$）时位移严格为 `(0, 0, 0)`，绝不会在平时把角色变成“缩头乌龟”。
2. **360° 全向 Rodrigues 最小旋转颈轴对齐 & 视线 100% 严格守恒**：
   - 通过 Rodrigues 最小旋转向量在任意 360° 朝向下平滑收敛 `NPC Neck` 的异常前探与侧撇，再通过正交逆矩阵 $R_h^{\text{new}} = R_{\text{cme\_neck}}^T (R_n^{\text{new}})^T R_{\text{cme\_sp2}}^T R_{\text{total}}$ 反解头部局部旋转，确保 **`NPC Head` 在世界空间的三维朝向（眼神、视线、头瞄方向）误差 `< 1e-15`（100% 不变）**。
   - 头模作为 `NPC Head` 子节点保持 100% 刚体跟随（表情、口型、眼球、头盔、SMP 物理头发自动严丝合缝同步），而颈根接缝圈 100% 归属 `NPC Spine2`，**永远零颈部接缝裂口**。
3. **64 分片 `SRWLOCK` 幂等防叠加缓存与暂停实时预览**：
   - 自动识别游戏暂停或控制台 `tai` 冻结帧，杜绝逐帧累加漂移；同时支持在 `F1` 菜单暂停时间（`FreezeTimeOnMenu = true`）时实时拖动滑块即时变形预览。

---

## 3. 单 DLL 跨三代版本（1.5.97 / 1.6.1170 / 1.7.x）通用架构

- **双代 SKSE Loader 握手导出**：同时导出 `SKSEPlugin_Query`（兼容 `1.5.97` 的 SKSE `2.0.20`）、`SKSEPlugin_Version`（`structureIndependence = 0x3`, `addressIndependence = 0x1`，兼容 `1.6.x` 与 `1.7.x` 的 SKSE `2.2.6+`）及 `SKSEPlugin_Load`。
- **三代 Address Library 二进制格式全原生支持**：
  - `1.5.x`（`version-1-5-97-0.bin`）：**Format 1**（`SE_ID`）
  - `1.6.x`（`versionlib-1-6-1170-0.bin`）：**Format 2**（差分编码 `AE_ID`）
  - `1.7.x`（`versionlib-1-7-99-0.bin` / `versionlib-1-7-104-0.bin`）：**Format 5**（96 字节头 + 平面 `uint32` RVA 表 `AE_ID`，彻底规避旧版框架在 `1.7.x` 启动时报 `expected format 2, got 5` 的问题）。
- **零脆弱结构体偏移依赖 & 零外部 VC++ 运行库依赖**：不读取在 `1.6.629 / 1.6.1130` 发生偏移变动的 `Actor` 尾部字段；采用 `/MT` 静态链接 CRT，仅依赖 Windows 原生系统 DLL。

---

## 4. 安装与游戏内实时调参说明

1. **前置要求**：
   - SKSE64（对应你的游戏本体版本）
   - [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)
   - *（可选）* [SKSE Menu Framework](https://www.nexusmods.com/skyrimspecialedition/mods/120352)（用于游戏内按 `F1` 呼出可视化调参面板）
2. **安装**：将 Release 中的压缩包通过 **Mod Organizer 2 (MO2)** 或 Vortex 安装并勾选即可（任意排序位置均可，随时可安全卸载）。
3. **日志路径**：`Documents\My Games\Skyrim Special Edition\SKSE\NeckJointFix.log`
4. **配置文件**：`Data\SKSE\Plugins\NeckJointFix.ini`（模板见仓库 [`config/NeckJointFix.ini`](config/NeckJointFix.ini)）。

---

## 5. 源码编译指南 (VS2022 / VS2026)

本项目为零第三方库依赖的纯净 C++20 工程，支持 **Visual Studio 2022** 或 **Visual Studio 2026** + **CMake 3.21+** + **Ninja** 一键极速编译（约 2 秒）：

```bat
REM 在 x64 Native Tools Command Prompt for VS 2022 / 2026 中执行:
cmake --preset release
cmake --build --preset release
```

编译产物位于 `build/NeckJointFix.dll` 与 `build/NeckJointFix.pdb`。

---

## 6. English Technical Summary

**Skyrim-NeckJointFix** fixes the infamous "giraffe neck" elongation and sideways neck shear seen during forward-leaning + upward/sideways-gazing animations (sitting, sneaking, leaning, Poser, OStim, and TDM/Gaze headtracking).

- **Root Cause**: Vanilla and High Poly Head meshes have **0% skin weight on `NPC Neck [Neck]`** (skinning exclusively between `NPC Spine2` and `NPC Head`), while `NPC Head`'s pivot sits at ear/nose skull-center height ($Z = 120.344$) rather than the anatomical atlanto-occipital C1 joint ($Z \approx 115.5$). Backward head pitch swings the lower skull/jaw outward like a pendulum (stretching the throat up to `237%`), while combined `Yaw + Pitch/Roll` swings the skull base sideways off the spinal midline.
- **Solution**: Evaluates a closed-form 3-axis decoupled spherical C1 relocation + 360° Rodrigues neck-axis alignment directly in `NPC Spine2` bind space after Havok & procedural headtracking finish each frame, preserving **100% exact world head/eye gaze orientation**, **zero offset in standing rest pose**, **zero neck-seam gap**, and **zero save/asset modification** across Skyrim SE `1.5.97`, AE `1.6.1170`, and `1.7.x`.
