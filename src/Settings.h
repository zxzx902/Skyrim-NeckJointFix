#pragma once

#include <Windows.h>
#include <ShlObj.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

namespace Log {

class Logger {
public:
    static Logger& Get() {
        static Logger inst;
        return inst;
    }

    void Init() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (initialized_) return;

        PWSTR docsPath = nullptr;
        std::filesystem::path logDir;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docsPath)) && docsPath) {
            logDir = std::filesystem::path(docsPath) / L"My Games" / L"Skyrim Special Edition" / L"SKSE";
            CoTaskMemFree(docsPath);
        } else {
            logDir = L"Data\\SKSE\\Plugins";
        }

        std::error_code ec;
        std::filesystem::create_directories(logDir, ec);
        logPath_ = logDir / L"NeckJointFix.log";
        file_.open(logPath_, std::ios::out | std::ios::trunc);
        initialized_ = true;
    }

    template <typename... Args>
    void Info(const char* fmt, Args... args) {
        Write("INFO", fmt, args...);
    }

    template <typename... Args>
    void Warn(const char* fmt, Args... args) {
        Write("WARN", fmt, args...);
    }

    template <typename... Args>
    void Error(const char* fmt, Args... args) {
        Write("ERROR", fmt, args...);
    }

private:
    template <typename... Args>
    void Write(const char* level, const char* fmt, Args... args) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!file_.is_open()) return;

        SYSTEMTIME st{};
        GetLocalTime(&st);

        char msg[1024];
        if constexpr (sizeof...(Args) == 0) {
            std::snprintf(msg, sizeof(msg), "%s", fmt);
        } else {
            std::snprintf(msg, sizeof(msg), fmt, args...);
        }

        char line[1200];
        std::snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] [%s] %s\n",
                      st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level, msg);
        file_ << line;
        file_.flush();
    }

    bool                  initialized_{ false };
    std::filesystem::path logPath_;
    std::ofstream         file_;
    std::mutex            mtx_;
};

} // namespace Log

namespace Config {

struct SettingsData {
    // [General]
    bool  enabled{ true };
    int   toggleKey{ 0 };            // Virtual-Key code (0 = disabled, e.g. VK_PAUSE = 19, VK_F9 = 120)

    // [Solver] - Full 3-Axis Decoupled Spine2-Space Spherical C1 Solver
    float strength{ 1.00f };         // Master blend multiplier [0.0 .. 1.5]
    float lateralRatio{ 0.68f };     // Left-Right (X) 3D ball-joint C1 centering [0.0 .. 1.0] (0.68 locks skull base C1 dead-center on X=0 spine midline, eliminating sideways crooked neck!)
    float dorsalRatio{ 0.22f };      // Front-Back (Y) sagittal centering [0.0 .. 0.80] (0.22 prevents nape L-kink crush & under-chin fold!)
    float c1PivotRatio{ 0.72f };     // Up-Down (Z) axial shortening along cervical spine [0.0 .. 1.20]
    float sCurveDamping{ 0.55f };    // 3D Neck-axis omnidirectional alignment damping [0.0 .. 0.90]
    float extensionCompress{ 1.20f }; // Extra axial shortening when Head hyper-extends backward (>10 deg) [0.0 .. 3.5]
    float clavicleDropComp{ 0.28f }; // Extra axial neck tuck when shoulders/clavicles drop downward [0.0 .. 0.80]
    float headScaleComp{ 0.85f };    // Extra lever-arm compensation when Head Scale > 1.0 [0.0 .. 1.50]
    float downPitchWeight{ 0.25f };  // Gentle weight when looking downward so chin never clips into chest [0.0 .. 1.0]
    float maxRetraction{ 7.00f };    // Safety cap on maximum translation offset in Skyrim units [1.0 .. 12.0]

    // [Optional Thoracic Spine2] - Defaults to 0.00 so chest/collarbone seam stays 100% untouched & crease-free
    float spine2Coupling{ 0.00f };
    float spine2MaxAngle{ 12.0f };
    float armPreserve{ 0.85f };

    // [Scope]
    bool  applyToPlayer{ true };
    bool  applyToNPCs{ true };
    bool  femaleOnly{ false };
    float maxNpcDistance{ 2500.0f };

    // [UI]
    int   language{ 0 };             // 0 = 简体中文, 1 = English
};

class SettingsManager {
public:
    static SettingsManager& Get() {
        static SettingsManager inst;
        return inst;
    }

    void InitPath(const std::filesystem::path& exeDir) {
        iniPath_ = exeDir / "Data" / "SKSE" / "Plugins" / "NeckJointFix.ini";
    }

    SettingsData Snapshot() const {
        SettingsData s;
        s.enabled           = enabled_.load(std::memory_order_relaxed);
        s.toggleKey         = toggleKey_.load(std::memory_order_relaxed);
        s.strength          = strength_.load(std::memory_order_relaxed);
        s.lateralRatio      = lateralRatio_.load(std::memory_order_relaxed);
        s.dorsalRatio       = dorsalRatio_.load(std::memory_order_relaxed);
        s.c1PivotRatio      = c1PivotRatio_.load(std::memory_order_relaxed);
        s.sCurveDamping     = sCurveDamping_.load(std::memory_order_relaxed);
        s.extensionCompress = extensionCompress_.load(std::memory_order_relaxed);
        s.clavicleDropComp  = clavicleDropComp_.load(std::memory_order_relaxed);
        s.headScaleComp     = headScaleComp_.load(std::memory_order_relaxed);
        s.downPitchWeight   = downPitchWeight_.load(std::memory_order_relaxed);
        s.maxRetraction     = maxRetraction_.load(std::memory_order_relaxed);
        s.spine2Coupling    = spine2Coupling_.load(std::memory_order_relaxed);
        s.spine2MaxAngle    = spine2MaxAngle_.load(std::memory_order_relaxed);
        s.armPreserve       = armPreserve_.load(std::memory_order_relaxed);
        s.applyToPlayer     = applyToPlayer_.load(std::memory_order_relaxed);
        s.applyToNPCs       = applyToNPCs_.load(std::memory_order_relaxed);
        s.femaleOnly        = femaleOnly_.load(std::memory_order_relaxed);
        s.maxNpcDistance    = maxNpcDistance_.load(std::memory_order_relaxed);
        s.language          = language_.load(std::memory_order_relaxed);
        return s;
    }

    void Apply(const SettingsData& s) {
        enabled_.store(s.enabled, std::memory_order_relaxed);
        toggleKey_.store(std::clamp(s.toggleKey, 0, 255), std::memory_order_relaxed);
        strength_.store(std::clamp(s.strength, 0.0f, 1.5f), std::memory_order_relaxed);
        lateralRatio_.store(std::clamp(s.lateralRatio, 0.0f, 1.0f), std::memory_order_relaxed);
        dorsalRatio_.store(std::clamp(s.dorsalRatio, 0.0f, 0.80f), std::memory_order_relaxed);
        c1PivotRatio_.store(std::clamp(s.c1PivotRatio, 0.0f, 1.20f), std::memory_order_relaxed);
        sCurveDamping_.store(std::clamp(s.sCurveDamping, 0.0f, 0.90f), std::memory_order_relaxed);
        extensionCompress_.store(std::clamp(s.extensionCompress, 0.0f, 3.5f), std::memory_order_relaxed);
        clavicleDropComp_.store(std::clamp(s.clavicleDropComp, 0.0f, 0.80f), std::memory_order_relaxed);
        headScaleComp_.store(std::clamp(s.headScaleComp, 0.0f, 1.50f), std::memory_order_relaxed);
        downPitchWeight_.store(std::clamp(s.downPitchWeight, 0.0f, 1.0f), std::memory_order_relaxed);
        maxRetraction_.store(std::clamp(s.maxRetraction, 1.0f, 12.0f), std::memory_order_relaxed);
        spine2Coupling_.store(std::clamp(s.spine2Coupling, 0.0f, 0.60f), std::memory_order_relaxed);
        spine2MaxAngle_.store(std::clamp(s.spine2MaxAngle, 0.0f, 30.0f), std::memory_order_relaxed);
        armPreserve_.store(std::clamp(s.armPreserve, 0.0f, 1.0f), std::memory_order_relaxed);
        applyToPlayer_.store(s.applyToPlayer, std::memory_order_relaxed);
        applyToNPCs_.store(s.applyToNPCs, std::memory_order_relaxed);
        femaleOnly_.store(s.femaleOnly, std::memory_order_relaxed);
        maxNpcDistance_.store(std::clamp(s.maxNpcDistance, 0.0f, 20000.0f), std::memory_order_relaxed);
        language_.store(std::clamp(s.language, 0, 1), std::memory_order_relaxed);
    }

    void ToggleEnabled() {
        bool cur = enabled_.load(std::memory_order_relaxed);
        enabled_.store(!cur, std::memory_order_relaxed);
    }

    void ResetDefaults() {
        SettingsData def{};
        def.language = language_.load(std::memory_order_relaxed);
        Apply(def);
    }

    bool Load() {
        std::lock_guard<std::mutex> lk(ioMtx_);
        SettingsData s{};
        if (!std::filesystem::exists(iniPath_)) {
            Apply(s);
            return false;
        }

        std::ifstream f(iniPath_);
        if (!f) {
            Apply(s);
            return false;
        }

        auto trim = [](std::string str) -> std::string {
            auto b = str.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return {};
            auto e = str.find_last_not_of(" \t\r\n");
            return str.substr(b, e - b + 1);
        };
        auto lower = [](std::string str) -> std::string {
            for (char& ch : str) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return str;
        };
        auto parseBool = [&](const std::string& v, bool fallback) -> bool {
            std::string lv = lower(v);
            if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
            if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
            return fallback;
        };

        std::string line;
        while (std::getline(f, line)) {
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
            auto cpos = line.find_first_of(";#");
            if (cpos != std::string::npos) line.erase(cpos);
            line = trim(line);
            if (line.empty() || line.front() == '[') continue;

            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = lower(trim(line.substr(0, eq)));
            std::string val = trim(line.substr(eq + 1));
            if (key.empty() || val.empty()) continue;

            try {
                if (key == "benabled" || key == "enabled") s.enabled = parseBool(val, s.enabled);
                else if (key == "itogglekey" || key == "togglekey") s.toggleKey = std::stoi(val);
                else if (key == "fstrength" || key == "strength") s.strength = std::stof(val);
                else if (key == "flateralratio" || key == "lateralratio") s.lateralRatio = std::stof(val);
                else if (key == "fdorsalratio" || key == "dorsalratio") s.dorsalRatio = std::stof(val);
                else if (key == "fc1pivotratio" || key == "c1pivotratio") s.c1PivotRatio = std::stof(val);
                else if (key == "fscurvedamping" || key == "scurvedamping") s.sCurveDamping = std::stof(val);
                else if (key == "fextensioncompress" || key == "extensioncompress") s.extensionCompress = std::stof(val);
                else if (key == "fclavicledropcomp" || key == "clavicledropcomp") s.clavicleDropComp = std::stof(val);
                else if (key == "fheadscalecomp" || key == "headscalecomp") s.headScaleComp = std::stof(val);
                else if (key == "fdownpitchweight" || key == "downpitchweight") s.downPitchWeight = std::stof(val);
                else if (key == "fmaxretraction" || key == "maxretraction") s.maxRetraction = std::stof(val);
                else if (key == "fspine2coupling" || key == "spine2coupling") s.spine2Coupling = std::stof(val);
                else if (key == "fspine2maxangle" || key == "spine2maxangle") s.spine2MaxAngle = std::stof(val);
                else if (key == "farmpreserve" || key == "armpreserve") s.armPreserve = std::stof(val);
                else if (key == "bapplytoplayer" || key == "applytoplayer") s.applyToPlayer = parseBool(val, s.applyToPlayer);
                else if (key == "bapplytonpcs" || key == "applytonpcs") s.applyToNPCs = parseBool(val, s.applyToNPCs);
                else if (key == "bfemaleonly" || key == "femaleonly") s.femaleOnly = parseBool(val, s.femaleOnly);
                else if (key == "fmaxnpcdistance" || key == "maxnpcdistance") s.maxNpcDistance = std::stof(val);
                else if (key == "ilanguage" || key == "language") s.language = std::stoi(val);
            } catch (...) {
            }
        }

        Apply(s);
        return true;
    }

    bool Save() const {
        std::lock_guard<std::mutex> lk(ioMtx_);
        const SettingsData s = Snapshot();

        std::error_code ec;
        std::filesystem::create_directories(iniPath_.parent_path(), ec);
        std::ofstream f(iniPath_, std::ios::out | std::ios::trunc);
        if (!f) return false;

        f << "; ============================================================================\n"
          << "; NeckJointFix.ini - 特定动画角色脖子伸长与侧歪三维解耦运动学修复配置 (v1.3.0)\n"
          << "; 支持 Skyrim SE 1.5.97 / AE 1.6.1170 / 1.7.x (安装了 SKSE Menu Framework 可按 F1 实时调节)\n"
          << "; ============================================================================\n\n"
          << "[General]\n"
          << "bEnabled = " << (s.enabled ? "true" : "false") << "\n"
          << "iToggleKey = " << s.toggleKey << "\n\n"
          << "[Solver]\n"
          << "; 总体修正强度倍率 [0.00 ~ 1.50] (默认 1.00)\n"
          << "fStrength = " << FormatFloat(s.strength) << "\n\n"
          << "; 左右侧向(X轴)三维球铰 C1 锁中比 [0.00 ~ 1.00] (默认 0.68)\n"
          << "; 核心防歪脖参数！在前倾同时左右转头/歪头(Yaw+Pitch/Roll)时，100% 抵消高颅心枢轴与 Neck 力臂的左右甩偏，将颅底死死锁在两肩正中央脊柱延长线上！\n"
          << "fLateralRatio = " << FormatFloat(s.lateralRatio) << "\n\n"
          << "; 前后背侧(Y轴)柔和居中比 [0.00 ~ 0.80] (默认 0.22)\n"
          << "; 单独控制前后方向偏移，避免把头往后背推得太狠导致后颈挤成直角或下巴底压出白线。\n"
          << "fDorsalRatio = " << FormatFloat(s.dorsalRatio) << "\n\n"
          << "; 上下轴向(Z轴)沿颈回缩比 [0.00 ~ 1.20] (默认 0.72)\n"
          << "; 主力消除长颈鹿脖子的轴向拉长。\n"
          << "fC1PivotRatio = " << FormatFloat(s.c1PivotRatio) << "\n\n"
          << "; 三维全向颈轴对齐阻尼 [0.00 ~ 0.90] (默认 0.55)\n"
          << "; 自动在任意 360° 转头/歪头方向上收敛 NPC Neck 的反向探出与侧撇，同时 100% 保持头部世界视线朝向不变。\n"
          << "fSCurveDamping = " << FormatFloat(s.sCurveDamping) << "\n\n"
          << "; 仰头过伸额外轴向压缩量 (天际单位) [0.00 ~ 3.50] (默认 1.20)\n"
          << "fExtensionCompress = " << FormatFloat(s.extensionCompress) << "\n\n"
          << "; 锁骨下沉联动回缩补偿 [0.00 ~ 0.80] (默认 0.28)\n"
          << "fClavicleDropComp = " << FormatFloat(s.clavicleDropComp) << "\n\n"
          << "; 大头预设力臂放大补偿 [0.00 ~ 1.50] (默认 0.85)\n"
          << "fHeadScaleComp = " << FormatFloat(s.headScaleComp) << "\n\n"
          << "; 低头俯视防穿模权重 [0.00 ~ 1.00] (默认 0.25)\n"
          << "fDownPitchWeight = " << FormatFloat(s.downPitchWeight) << "\n\n"
          << "; 单帧最大回缩位移安全上限 (天际单位) [1.00 ~ 12.00] (默认 7.00)\n"
          << "fMaxRetraction = " << FormatFloat(s.maxRetraction) << "\n\n"
          << "; [可选] 上胸椎联动比例 (默认 0.00 = 不改动胸椎，确保胸口锁骨接缝 100% 原生零折痕)\n"
          << "fSpine2Coupling = " << FormatFloat(s.spine2Coupling) << "\n"
          << "fSpine2MaxAngle = " << FormatFloat(s.spine2MaxAngle) << "\n"
          << "fArmPreserve = " << FormatFloat(s.armPreserve) << "\n\n"
          << "[Scope]\n"
          << "bApplyToPlayer = " << (s.applyToPlayer ? "true" : "false") << "\n"
          << "bApplyToNPCs = " << (s.applyToNPCs ? "true" : "false") << "\n"
          << "bFemaleOnly = " << (s.femaleOnly ? "true" : "false") << "\n"
          << "fMaxNpcDistance = " << FormatFloat(s.maxNpcDistance) << "\n\n"
          << "[UI]\n"
          << "iLanguage = " << s.language << "\n";

        return f.good();
    }

    const std::filesystem::path& Path() const { return iniPath_; }

private:
    static std::string FormatFloat(float v) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f", v);
        return buf;
    }

    std::filesystem::path iniPath_;
    mutable std::mutex    ioMtx_;

    std::atomic<bool>  enabled_{ true };
    std::atomic<int>   toggleKey_{ 0 };
    std::atomic<float> strength_{ 1.00f };
    std::atomic<float> lateralRatio_{ 0.68f };
    std::atomic<float> dorsalRatio_{ 0.22f };
    std::atomic<float> c1PivotRatio_{ 0.72f };
    std::atomic<float> sCurveDamping_{ 0.55f };
    std::atomic<float> extensionCompress_{ 1.20f };
    std::atomic<float> clavicleDropComp_{ 0.28f };
    std::atomic<float> headScaleComp_{ 0.85f };
    std::atomic<float> downPitchWeight_{ 0.25f };
    std::atomic<float> maxRetraction_{ 7.00f };
    std::atomic<float> spine2Coupling_{ 0.00f };
    std::atomic<float> spine2MaxAngle_{ 12.0f };
    std::atomic<float> armPreserve_{ 0.85f };
    std::atomic<bool>  applyToPlayer_{ true };
    std::atomic<bool>  applyToNPCs_{ true };
    std::atomic<bool>  femaleOnly_{ false };
    std::atomic<float> maxNpcDistance_{ 2500.0f };
    std::atomic<int>   language_{ 0 };
};

} // namespace Config
