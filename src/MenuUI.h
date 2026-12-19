#pragma once

#include "NeckSolver.h"
#include "Settings.h"

#include <Windows.h>
#include <cstdio>
#include <type_traits>

namespace UI {

struct ImVec2 {
    float x{ 0.0f };
    float y{ 0.0f };
};
static_assert(sizeof(ImVec2) == 8);

class MenuIntegration {
public:
    static MenuIntegration& Get() {
        static MenuIntegration inst;
        return inst;
    }

    bool TryRegister() {
        if (registered_) return true;

        HMODULE smf = GetModuleHandleW(L"SKSEMenuFramework.dll");
        if (!smf) {
            Log::Logger::Get().Info("SKSEMenuFramework.dll not loaded; running in INI-only mode.");
            return false;
        }

        auto loadSym = [&](auto& fnPtr, const char* symName) -> bool {
            fnPtr = reinterpret_cast<std::decay_t<decltype(fnPtr)>>(GetProcAddress(smf, symName));
            return fnPtr != nullptr;
        };

        if (!loadSym(fnAddSectionItem_, "AddSectionItem") ||
            !loadSym(fnSeparatorText_,  "igSeparatorText") ||
            !loadSym(fnText_,           "igText") ||
            !loadSym(fnTextDisabled_,   "igTextDisabled") ||
            !loadSym(fnTextWrapped_,    "igTextWrapped") ||
            !loadSym(fnCheckbox_,       "igCheckbox") ||
            !loadSym(fnSliderFloat_,    "igSliderFloat") ||
            !loadSym(fnButton_,         "igButton") ||
            !loadSym(fnSameLine_,       "igSameLine") ||
            !loadSym(fnSpacing_,        "igSpacing") ||
            !loadSym(fnIsItemHovered_,  "igIsItemHovered") ||
            !loadSym(fnSetTooltip_,     "igSetTooltip")) {
            Log::Logger::Get().Warn("SKSEMenuFramework.dll found, but required C-ImGui exports were incomplete.");
            return false;
        }

        loadSym(fnGetVersion_, "GetMenuFrameworkVersion");
        const float ver = fnGetVersion_ ? fnGetVersion_() : 0.0f;

        fnAddSectionItem_("Neck Joint Fix (颈部修复)/Settings (参数调节)", &MenuIntegration::RenderCallback);
        registered_ = true;
        Log::Logger::Get().Info("Registered in-game control panel with SKSE Menu Framework (v%.2f).", ver);
        return true;
    }

private:
    static void __cdecl RenderCallback() {
        Get().Render();
    }

    void Tooltip(const char* text) const {
        if (fnIsItemHovered_ && fnSetTooltip_ && fnIsItemHovered_(0)) {
            fnSetTooltip_("%s", text);
        }
    }

    // Thread-safety rule: Render() executes on the D3D11/ImGui render thread.
    // It NEVER touches Actor* or NiAVObject* scene nodes directly; it only updates
    // SettingsManager atomically and bumps NeckSolver::NotifySettingsChanged() so the
    // Main Thread Post-Havok pass applies or restores poses safely (including while paused).
    void Render() {
        Config::SettingsData cfg = Config::SettingsManager::Get().Snapshot();
        const bool zh = (cfg.language == 0);
        bool changed = false;

        if (fnButton_(zh ? "Language: 简体中文 -> English" : "Language: English -> 简体中文", ImVec2{ 0.0f, 0.0f })) {
            cfg.language = zh ? 1 : 0;
            changed = true;
        }
        fnSameLine_(0.0f, 12.0f);
        if (fnButton_(zh ? "保存配置到 INI" : "Save to INI", ImVec2{ 0.0f, 0.0f })) {
            if (Config::SettingsManager::Get().Save()) {
                statusMsg_ = zh ? "已保存至 Data\\SKSE\\Plugins\\NeckJointFix.ini" : "Saved to Data\\SKSE\\Plugins\\NeckJointFix.ini";
            } else {
                statusMsg_ = zh ? "保存 INI 失败！" : "Failed to save INI!";
            }
        }
        fnSameLine_(0.0f, 8.0f);
        if (fnButton_(zh ? "从 INI 重新加载" : "Reload INI", ImVec2{ 0.0f, 0.0f })) {
            Config::SettingsManager::Get().Load();
            cfg = Config::SettingsManager::Get().Snapshot();
            Solver::NeckSolver::Get().NotifySettingsChanged();
            statusMsg_ = zh ? "已从 INI 重新加载配置" : "Reloaded from INI";
        }
        fnSameLine_(0.0f, 8.0f);
        if (fnButton_(zh ? "恢复推荐默认" : "Reset Defaults", ImVec2{ 0.0f, 0.0f })) {
            Config::SettingsManager::Get().ResetDefaults();
            cfg = Config::SettingsManager::Get().Snapshot();
            Solver::NeckSolver::Get().NotifySettingsChanged();
            statusMsg_ = zh ? "已恢复 v1.4.0 三维球铰防歪+轴向缩短默认参数" : "Restored v1.4.0 3-axis defaults";
        }

        if (statusMsg_ && statusMsg_[0] != '\0') {
            fnTextDisabled_("%s", statusMsg_);
        }

        fnSpacing_();
        fnSeparatorText_(zh ? "玩家实时三维颈椎遥测 (3D Cervical Telemetry)" : "Live 3D Cervical Telemetry");
        const Solver::Telemetry tel = Solver::NeckSolver::Get().GetPlayerTelemetry();
        if (zh) {
            fnText_("状态: %s  |  头部缩放: %.2f  |  颈轴全向收敛: %.1f°",
                    tel.active ? "生效中 (Active)" : "未激活/待机", tel.headScale, tel.neckSwingDampedDeg);
            fnText_("三维总倾角: %.1f°  |  后仰分量: %.1f°  |  侧倾分量: %+5.1f°",
                    tel.totalTiltDeg, tel.backwardPitchDeg, tel.lateralTiltDeg);
            fnText_("实际总位移 (dX=左右防歪, dY=前后居中, dZ=沿颈缩短): dX=%+5.2f, dY=%+5.2f, dZ=%+5.2f",
                    tel.deltaX, tel.deltaY, tel.deltaZ);
        } else {
            fnText_("Status: %s  |  Head Scale: %.2f  |  3D Neck Swing Damped: %.1f deg",
                    tel.active ? "Active" : "Standby", tel.headScale, tel.neckSwingDampedDeg);
            fnText_("Total 3D Tilt: %.1f deg  |  Backward: %.1f deg  |  Lateral: %+5.1f deg",
                    tel.totalTiltDeg, tel.backwardPitchDeg, tel.lateralTiltDeg);
            fnText_("Applied 3D Offset (dX=Anti-Crooked, dY=Sagittal, dZ=Axial): dX=%+5.2f, dY=%+5.2f, dZ=%+5.2f",
                    tel.deltaX, tel.deltaY, tel.deltaZ);
        }

        fnSpacing_();
        fnSeparatorText_(zh ? "核心开关与快速预设 (Master & Presets)" : "Master Switch & Quick Presets");
        if (fnCheckbox_(zh ? "启用三维颈部伸长与防歪修复 (Enable 3D Neck Fix)" : "Enable 3D Neck Joint Fix", &cfg.enabled)) {
            changed = true;
        }

        if (fnButton_(zh ? "预设: 三维防歪+短脖均衡 (v1.4 默认推荐)" : "Preset: 3D Anti-Crooked + Short (v1.4 Default)", ImVec2{ 0.0f, 0.0f })) {
            cfg.strength = 1.00f; cfg.lateralRatio = 0.68f; cfg.dorsalRatio = 0.22f; cfg.c1PivotRatio = 0.72f;
            cfg.sCurveDamping = 0.55f; cfg.extensionCompress = 1.20f; cfg.clavicleDropComp = 0.28f;
            cfg.headScaleComp = 0.85f; cfg.downPitchWeight = 0.25f; cfg.spine2Coupling = 0.00f;
            changed = true;
        }
        fnSameLine_(0.0f, 8.0f);
        if (fnButton_(zh ? "预设: 极强短脖 + 强力锁中" : "Preset: Strong Shortening + Strict Center", ImVec2{ 0.0f, 0.0f })) {
            cfg.strength = 1.10f; cfg.lateralRatio = 0.72f; cfg.dorsalRatio = 0.20f; cfg.c1PivotRatio = 0.82f;
            cfg.sCurveDamping = 0.65f; cfg.extensionCompress = 1.65f; cfg.clavicleDropComp = 0.35f;
            cfg.headScaleComp = 0.95f; cfg.downPitchWeight = 0.25f; cfg.spine2Coupling = 0.00f;
            changed = true;
        }
        fnSameLine_(0.0f, 8.0f);
        if (fnButton_(zh ? "预设: 轻柔自然微调" : "Preset: Gentle Natural", ImVec2{ 0.0f, 0.0f })) {
            cfg.strength = 0.85f; cfg.lateralRatio = 0.65f; cfg.dorsalRatio = 0.20f; cfg.c1PivotRatio = 0.60f;
            cfg.sCurveDamping = 0.45f; cfg.extensionCompress = 0.85f; cfg.clavicleDropComp = 0.20f;
            cfg.headScaleComp = 0.75f; cfg.downPitchWeight = 0.20f; cfg.spine2Coupling = 0.00f;
            changed = true;
        }

        fnSpacing_();
        fnSeparatorText_(zh ? "三轴正交解耦核心参数 (3-Axis Decoupled C1 Solver)" : "3-Axis Decoupled C1 Solver");

        if (fnSliderFloat_(zh ? "总体修正强度 (Strength)" : "Overall Strength",
                           &cfg.strength, 0.0f, 1.50f, "%.2f", 0)) {
            changed = true;
        }

        if (fnSliderFloat_(zh ? "左右侧向防歪锁中比 (X Lateral Ratio)" : "Left-Right Anti-Crooked Ratio (X)",
                           &cfg.lateralRatio, 0.0f, 1.00f, "%.2f", 0)) {
            changed = true;
        }
        Tooltip(zh ? "关键防歪脖参数！在前倾同时侧转头/歪头(如 TDM 头瞄追侧面镜头)时，0.68 抵消高颅心枢轴与 Neck 力臂的左右甩偏，\n"
                     "把颅底锁在两肩正中央的脊柱中线上。"
                   : "Full C1 ball-joint lateral centering (0.68 locks skull base C1 on the X=0 spinal midline under any Yaw+Pitch/Roll).");

        if (fnSliderFloat_(zh ? "前后背侧柔和居中比 (Y Dorsal Ratio)" : "Front-Back Sagittal Ratio (Y)",
                           &cfg.dorsalRatio, 0.0f, 0.80f, "%.2f", 0)) {
            changed = true;
        }
        Tooltip(zh ? "单独控制前后方向的支点偏移（0.15~0.28 最圆润，既不把后颈压成直角，也不挤压下巴底）。"
                   : "Moderates front-back dorsal shift independently of X, keeping nape curve smooth and chin crease-free.");

        if (fnSliderFloat_(zh ? "上下沿颈轴回缩比 (Z Axial Ratio)" : "Axial Neck Shortening Ratio (Z)",
                           &cfg.c1PivotRatio, 0.0f, 1.20f, "%.2f", 0)) {
            changed = true;
        }

        if (fnSliderFloat_(zh ? "仰头过伸额外压缩 (Extension Compress)" : "Hyper-Extension Axial Compress (Z)",
                           &cfg.extensionCompress, 0.0f, 3.50f, "%.2f", 0)) {
            changed = true;
        }

        if (fnSliderFloat_(zh ? "三维颈轴全向收敛 (3D Neck Alignment)" : "3D Neck-Axis Alignment",
                           &cfg.sCurveDamping, 0.0f, 0.90f, "%.2f", 0)) {
            changed = true;
        }
        Tooltip(zh ? "在 360° 全方向收敛 NPC Neck 的异常前探与侧撇，同时严格保持头部最终视线朝向不变。"
                   : "Omnidirectionally aligns NPC Neck toward Head tilt while preserving world Head gaze orientation.");

        if (fnSliderFloat_(zh ? "锁骨下沉联动补偿 (Clavicle Drop Comp)" : "Clavicle Drop Compensation",
                           &cfg.clavicleDropComp, 0.0f, 0.80f, "%.2f", 0)) {
            changed = true;
        }
        if (fnSliderFloat_(zh ? "大头预设缩放补偿 (Head Scale Comp)" : "Head Scale Compensation",
                           &cfg.headScaleComp, 0.0f, 1.50f, "%.2f", 0)) {
            changed = true;
        }
        if (fnSliderFloat_(zh ? "低头俯视防穿模权重 (Down Pitch Weight)" : "Downward Pitch Anti-Clip Weight",
                           &cfg.downPitchWeight, 0.0f, 1.00f, "%.2f", 0)) {
            changed = true;
        }
        if (fnSliderFloat_(zh ? "最大总位移安全上限 (Max Retraction)" : "Max Total Displacement Cap",
                           &cfg.maxRetraction, 1.0f, 12.0f, "%.1f", 0)) {
            changed = true;
        }

        fnSpacing_();
        fnSeparatorText_(zh ? "可选上胸椎联动 (Optional Thoracic Spine2 Coupling)" : "Optional Thoracic Spine2 Coupling");
        if (fnSliderFloat_(zh ? "胸椎后仰分担比 (Spine2 Coupling)" : "Spine2 Coupling Ratio",
                           &cfg.spine2Coupling, 0.0f, 0.60f, "%.2f", 0)) {
            changed = true;
        }
        if (cfg.spine2Coupling > 1e-4f) {
            if (fnSliderFloat_(zh ? "胸椎最大后仰角 (Spine2 Max Angle)" : "Spine2 Max Angle (deg)",
                               &cfg.spine2MaxAngle, 0.0f, 30.0f, "%.1f", 0)) {
                changed = true;
            }
            if (fnSliderFloat_(zh ? "双肩锁骨保持比 (Arm/Clavicle Preserve)" : "Arm / Clavicle Preserve",
                               &cfg.armPreserve, 0.0f, 1.00f, "%.2f", 0)) {
                changed = true;
            }
        }

        fnSpacing_();
        fnSeparatorText_(zh ? "作用对象范围 (Actor Scope)" : "Actor Scope");
        if (fnCheckbox_(zh ? "对玩家角色生效 (Apply to Player)" : "Apply to Player", &cfg.applyToPlayer)) changed = true;
        fnSameLine_(0.0f, 16.0f);
        if (fnCheckbox_(zh ? "对周围 NPC 生效 (Apply to NPCs)" : "Apply to NPCs", &cfg.applyToNPCs)) changed = true;
        fnSameLine_(0.0f, 16.0f);
        if (fnCheckbox_(zh ? "仅女性角色 (Female Only)" : "Female Only", &cfg.femaleOnly)) changed = true;

        if (fnSliderFloat_(zh ? "NPC 生效最大距离 (Max NPC Distance)" : "Max NPC Distance",
                           &cfg.maxNpcDistance, 0.0f, 8000.0f, "%.0f", 0)) {
            changed = true;
        }

        if (changed) {
            Config::SettingsManager::Get().Apply(cfg);
            Solver::NeckSolver::Get().NotifySettingsChanged();
        }
    }

    bool        registered_{ false };
    const char* statusMsg_{ "" };

    float (__cdecl* fnGetVersion_)(){ nullptr };
    void  (__cdecl* fnAddSectionItem_)(const char*, void (__cdecl*)()){ nullptr };
    void  (__cdecl* fnSeparatorText_)(const char*){ nullptr };
    void  (__cdecl* fnText_)(const char*, ...){ nullptr };
    void  (__cdecl* fnTextDisabled_)(const char*, ...){ nullptr };
    void  (__cdecl* fnTextWrapped_)(const char*, ...){ nullptr };
    bool  (__cdecl* fnCheckbox_)(const char*, bool*){ nullptr };
    bool  (__cdecl* fnSliderFloat_)(const char*, float*, float, float, const char*, int){ nullptr };
    bool  (__cdecl* fnButton_)(const char*, ImVec2){ nullptr };
    void  (__cdecl* fnSameLine_)(float, float){ nullptr };
    void  (__cdecl* fnSpacing_)(){ nullptr };
    bool  (__cdecl* fnIsItemHovered_)(int){ nullptr };
    void  (__cdecl* fnSetTooltip_)(const char*, ...){ nullptr };
};

} // namespace UI
