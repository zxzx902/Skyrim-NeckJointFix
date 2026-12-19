#pragma once

#include <Windows.h>
#include <ShlObj.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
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
    int   toggleKey{ 0 };             // Virtual-Key code (0 = disabled, e.g. VK_PAUSE = 19, VK_F9 = 120)

    // [Solver] - Full 3-Axis Decoupled Spine2-Space Spherical C1 Solver
    float strength{ 1.00f };          // Master blend multiplier [0.0 .. 1.5]
    float lateralRatio{ 0.68f };      // Left-Right (X) 3D ball-joint C1 centering [0.0 .. 1.0]
    float dorsalRatio{ 0.22f };       // Front-Back (Y) sagittal centering [0.0 .. 0.80]
    float c1PivotRatio{ 0.72f };      // Up-Down (Z) axial shortening along cervical spine [0.0 .. 1.20]
    float sCurveDamping{ 0.55f };     // 3D Neck-axis omnidirectional alignment damping [0.0 .. 0.90]
    float extensionCompress{ 1.20f }; // Extra axial shortening when Head hyper-extends backward (>10 deg) [0.0 .. 3.5]
    float clavicleDropComp{ 0.28f };  // Extra axial neck tuck when shoulders/clavicles drop downward [0.0 .. 0.80]
    float headScaleComp{ 0.85f };     // Extra lever-arm compensation when Head Scale > 1.0 [0.0 .. 1.50]
    float downPitchWeight{ 0.25f };   // Gentle weight when looking downward so chin never clips into chest [0.0 .. 1.0]
    float maxRetraction{ 7.00f };     // Hard safety cap on maximum total Head displacement in Skyrim units [1.0 .. 12.0]

    // [Optional Thoracic Spine2] - Defaults to 0.00 so chest/collarbone seam stays untouched & crease-free
    float spine2Coupling{ 0.00f };
    float spine2MaxAngle{ 12.0f };
    float armPreserve{ 0.85f };

    // [Scope]
    bool  applyToPlayer{ true };
    bool  applyToNPCs{ true };
    bool  femaleOnly{ false };
    float maxNpcDistance{ 2500.0f };

    // [UI]
    int   language{ 0 };              // 0 = 简体中文, 1 = English
};

class SettingsManager {
public:
    static SettingsManager& Get() {
        static SettingsManager inst;
        return inst;
    }

    static SettingsData Sanitize(const SettingsData& s, const SettingsData& fallback = SettingsData{}) noexcept {
        SettingsData out{};
        out.enabled           = s.enabled;
        out.toggleKey         = std::clamp(s.toggleKey, 0, 255);
        out.strength          = ClampFinite(s.strength,          0.0f,    1.50f,  fallback.strength);
        out.lateralRatio      = ClampFinite(s.lateralRatio,      0.0f,    1.00f,  fallback.lateralRatio);
        out.dorsalRatio       = ClampFinite(s.dorsalRatio,       0.0f,    0.80f,  fallback.dorsalRatio);
        out.c1PivotRatio      = ClampFinite(s.c1PivotRatio,      0.0f,    1.20f,  fallback.c1PivotRatio);
        out.sCurveDamping     = ClampFinite(s.sCurveDamping,     0.0f,    0.90f,  fallback.sCurveDamping);
        out.extensionCompress = ClampFinite(s.extensionCompress, 0.0f,    3.50f,  fallback.extensionCompress);
        out.clavicleDropComp  = ClampFinite(s.clavicleDropComp,  0.0f,    0.80f,  fallback.clavicleDropComp);
        out.headScaleComp     = ClampFinite(s.headScaleComp,     0.0f,    1.50f,  fallback.headScaleComp);
        out.downPitchWeight   = ClampFinite(s.downPitchWeight,   0.0f,    1.00f,  fallback.downPitchWeight);
        out.maxRetraction     = ClampFinite(s.maxRetraction,     1.0f,    12.0f,  fallback.maxRetraction);
        out.spine2Coupling    = ClampFinite(s.spine2Coupling,    0.0f,    0.60f,  fallback.spine2Coupling);
        out.spine2MaxAngle    = ClampFinite(s.spine2MaxAngle,    0.0f,    30.0f,  fallback.spine2MaxAngle);
        out.armPreserve       = ClampFinite(s.armPreserve,       0.0f,    1.00f,  fallback.armPreserve);
        out.applyToPlayer     = s.applyToPlayer;
        out.applyToNPCs       = s.applyToNPCs;
        out.femaleOnly        = s.femaleOnly;
        out.maxNpcDistance    = ClampFinite(s.maxNpcDistance,    0.0f, 20000.0f,  fallback.maxNpcDistance);
        out.language          = std::clamp(s.language, 0, 1);
        return out;
    }

    void InitPath(const std::filesystem::path& exeDir) {
        std::lock_guard<std::mutex> lk(ioMtx_);
        iniPath_ = exeDir / "Data" / "SKSE" / "Plugins" / "NeckJointFix.ini";
    }

    void SetIniPathForTesting(const std::filesystem::path& customPath) {
        std::lock_guard<std::mutex> lk(ioMtx_);
        iniPath_ = customPath;
    }

    // Transactionally consistent whole-struct snapshot (never returns torn presets across concurrent updates)
    SettingsData Snapshot() const noexcept {
        AcquireSRWLockShared(&cfgLock_);
        const SettingsData copy = data_;
        ReleaseSRWLockShared(&cfgLock_);
        return copy;
    }

    void Apply(const SettingsData& s) noexcept {
        AcquireSRWLockExclusive(&cfgLock_);
        data_ = Sanitize(s, data_);
        ReleaseSRWLockExclusive(&cfgLock_);
    }

    bool ToggleEnabled() noexcept {
        AcquireSRWLockExclusive(&cfgLock_);
        data_.enabled = !data_.enabled;
        const bool nowEnabled = data_.enabled;
        ReleaseSRWLockExclusive(&cfgLock_);
        return nowEnabled;
    }

    void ResetDefaults() noexcept {
        AcquireSRWLockExclusive(&cfgLock_);
        SettingsData def{};
        def.language = data_.language;
        data_ = Sanitize(def);
        ReleaseSRWLockExclusive(&cfgLock_);
    }

    bool Load() {
        std::lock_guard<std::mutex> lk(ioMtx_);
        SettingsData s{};
        std::error_code ec;
        if (iniPath_.empty() || !std::filesystem::exists(iniPath_, ec) || ec) {
            Apply(s);
            return false;
        }

        std::ifstream f(iniPath_);
        if (!f.is_open()) {
            Apply(s);
            return false;
        }

        auto trim = [](std::string str) -> std::string {
            const auto b = str.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return {};
            const auto e = str.find_last_not_of(" \t\r\n");
            return str.substr(b, e - b + 1);
        };
        auto lower = [](std::string str) -> std::string {
            for (char& ch : str) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return str;
        };
        auto parseBool = [&](const std::string& v, bool fallback) -> bool {
            const std::string lv = lower(v);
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
            const auto cpos = line.find_first_of(";#");
            if (cpos != std::string::npos) line.erase(cpos);
            line = trim(line);
            if (line.empty() || line.front() == '[') continue;

            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = lower(trim(line.substr(0, eq)));
            const std::string val = trim(line.substr(eq + 1));
            if (key.empty() || val.empty()) continue;

            if (key == "benabled" || key == "enabled") s.enabled = parseBool(val, s.enabled);
            else if (key == "itogglekey" || key == "togglekey") TryParseInt(val, s.toggleKey);
            else if (key == "fstrength" || key == "strength") TryParseFiniteFloat(val, s.strength);
            else if (key == "flateralratio" || key == "lateralratio") TryParseFiniteFloat(val, s.lateralRatio);
            else if (key == "fdorsalratio" || key == "dorsalratio") TryParseFiniteFloat(val, s.dorsalRatio);
            else if (key == "fc1pivotratio" || key == "c1pivotratio") TryParseFiniteFloat(val, s.c1PivotRatio);
            else if (key == "fscurvedamping" || key == "scurvedamping") TryParseFiniteFloat(val, s.sCurveDamping);
            else if (key == "fextensioncompress" || key == "extensioncompress") TryParseFiniteFloat(val, s.extensionCompress);
            else if (key == "fclavicledropcomp" || key == "clavicledropcomp") TryParseFiniteFloat(val, s.clavicleDropComp);
            else if (key == "fheadscalecomp" || key == "headscalecomp") TryParseFiniteFloat(val, s.headScaleComp);
            else if (key == "fdownpitchweight" || key == "downpitchweight") TryParseFiniteFloat(val, s.downPitchWeight);
            else if (key == "fmaxretraction" || key == "maxretraction") TryParseFiniteFloat(val, s.maxRetraction);
            else if (key == "fspine2coupling" || key == "spine2coupling") TryParseFiniteFloat(val, s.spine2Coupling);
            else if (key == "fspine2maxangle" || key == "spine2maxangle") TryParseFiniteFloat(val, s.spine2MaxAngle);
            else if (key == "farmpreserve" || key == "armpreserve") TryParseFiniteFloat(val, s.armPreserve);
            else if (key == "bapplytoplayer" || key == "applytoplayer") s.applyToPlayer = parseBool(val, s.applyToPlayer);
            else if (key == "bapplytonpcs" || key == "applytonpcs") s.applyToNPCs = parseBool(val, s.applyToNPCs);
            else if (key == "bfemaleonly" || key == "femaleonly") s.femaleOnly = parseBool(val, s.femaleOnly);
            else if (key == "fmaxnpcdistance" || key == "maxnpcdistance") TryParseFiniteFloat(val, s.maxNpcDistance);
            else if (key == "ilanguage" || key == "language") TryParseInt(val, s.language);
        }

        Apply(s);
        return true;
    }

    bool Save() const {
        std::lock_guard<std::mutex> lk(ioMtx_);
        if (iniPath_.empty()) return false;
        const SettingsData s = Snapshot();

        std::error_code ec;
        if (iniPath_.has_parent_path()) {
            std::filesystem::create_directories(iniPath_.parent_path(), ec);
        }

        const std::filesystem::path tmpPath = iniPath_.wstring() + L".tmp";
        {
            std::ofstream f(tmpPath, std::ios::out | std::ios::trunc);
            if (!f.is_open()) return false;

            f << "; ============================================================================\n"
              << "; NeckJointFix.ini - 特定动画角色脖子伸长与侧歪三维解耦运动学修复配置 (v1.4.0)\n"
              << "; 支持 Skyrim SE 1.5.97 / AE 1.6.1170 / 1.7.x (安装了 SKSE Menu Framework 可按 F1 实时调节)\n"
              << "; ============================================================================\n\n"
              << "[General]\n"
              << "bEnabled = " << (s.enabled ? "true" : "false") << "\n"
              << "iToggleKey = " << s.toggleKey << "\n\n"
              << "[Solver]\n"
              << "; 总体修正强度倍率 [0.00 ~ 1.50] (默认 1.00)\n"
              << "fStrength = " << FormatFloat(s.strength) << "\n\n"
              << "; 左右侧向(X轴)三维球铰 C1 锁中比 [0.00 ~ 1.00] (默认 0.68)\n"
              << "; 核心防歪脖参数！在前倾同时左右转头/歪头(Yaw+Pitch/Roll)时，抵消高颅心枢轴与 Neck 力臂的左右甩偏，将颅底锁在两肩正中央脊柱延长线上。\n"
              << "fLateralRatio = " << FormatFloat(s.lateralRatio) << "\n\n"
              << "; 前后背侧(Y轴)柔和居中比 [0.00 ~ 0.80] (默认 0.22)\n"
              << "; 单独控制前后方向偏移，避免把头往后背推得太狠导致后颈挤成直角或下巴底压出白线。\n"
              << "fDorsalRatio = " << FormatFloat(s.dorsalRatio) << "\n\n"
              << "; 上下轴向(Z轴)沿颈回缩比 [0.00 ~ 1.20] (默认 0.72)\n"
              << "; 主力消除长颈鹿脖子的轴向拉长。\n"
              << "fC1PivotRatio = " << FormatFloat(s.c1PivotRatio) << "\n\n"
              << "; 三维全向颈轴对齐阻尼 [0.00 ~ 0.90] (默认 0.55)\n"
              << "; 自动在任意 360° 转头/歪头方向上收敛 NPC Neck 的反向探出与侧撇，同时严格保持头部世界视线朝向不变。\n"
              << "fSCurveDamping = " << FormatFloat(s.sCurveDamping) << "\n\n"
              << "; 仰头过伸额外轴向压缩量 (天际单位) [0.00 ~ 3.50] (默认 1.20)\n"
              << "fExtensionCompress = " << FormatFloat(s.extensionCompress) << "\n\n"
              << "; 锁骨下沉联动回缩补偿 [0.00 ~ 0.80] (默认 0.28)\n"
              << "fClavicleDropComp = " << FormatFloat(s.clavicleDropComp) << "\n\n"
              << "; 大头预设力臂放大补偿 [0.00 ~ 1.50] (默认 0.85)\n"
              << "fHeadScaleComp = " << FormatFloat(s.headScaleComp) << "\n\n"
              << "; 低头俯视防穿模权重 [0.00 ~ 1.00] (默认 0.25)\n"
              << "fDownPitchWeight = " << FormatFloat(s.downPitchWeight) << "\n\n"
              << "; 单帧最大总位移安全上限 (天际单位) [1.00 ~ 12.00] (默认 7.00)\n"
              << "fMaxRetraction = " << FormatFloat(s.maxRetraction) << "\n\n"
              << "; [可选] 上胸椎联动比例 (默认 0.00 = 不改动胸椎，确保胸口锁骨接缝零折痕)\n"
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

            f.flush();
            if (!f.good()) {
                f.close();
                std::filesystem::remove(tmpPath, ec);
                return false;
            }
        }

        if (!MoveFileExW(tmpPath.c_str(), iniPath_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
        return true;
    }

    std::filesystem::path Path() const {
        std::lock_guard<std::mutex> lk(ioMtx_);
        return iniPath_;
    }

private:
    SettingsManager() {
        InitializeSRWLock(&cfgLock_);
        data_ = Sanitize(SettingsData{});
    }

    static float ClampFinite(float v, float lo, float hi, float fallback) noexcept {
        if (!std::isfinite(v)) {
            const float safeFallback = std::isfinite(fallback) ? fallback : lo;
            return std::clamp(safeFallback, lo, hi);
        }
        return std::clamp(v, lo, hi);
    }

    static bool TryParseFiniteFloat(const std::string& val, float& out) noexcept {
        if (val.empty()) return false;
        char* endPtr = nullptr;
        errno = 0;
        const float parsed = std::strtof(val.c_str(), &endPtr);
        if (endPtr == val.c_str() || errno == ERANGE || !std::isfinite(parsed)) {
            return false;
        }
        while (*endPtr == ' ' || *endPtr == '\t' || *endPtr == '\r' || *endPtr == '\n') {
            ++endPtr;
        }
        if (*endPtr != '\0') {
            return false;
        }
        out = parsed;
        return true;
    }

    static bool TryParseInt(const std::string& val, int& out) noexcept {
        if (val.empty()) return false;
        char* endPtr = nullptr;
        errno = 0;
        const long parsed = std::strtol(val.c_str(), &endPtr, 10);
        if (endPtr == val.c_str() || errno == ERANGE || parsed < -1000000L || parsed > 1000000L) {
            return false;
        }
        while (*endPtr == ' ' || *endPtr == '\t' || *endPtr == '\r' || *endPtr == '\n') {
            ++endPtr;
        }
        if (*endPtr != '\0') {
            return false;
        }
        out = static_cast<int>(parsed);
        return true;
    }

    static std::string FormatFloat(float v) {
        char buf[32];
        const float safe = std::isfinite(v) ? v : 0.0f;
        std::snprintf(buf, sizeof(buf), "%.2f", safe);
        return buf;
    }

    std::filesystem::path iniPath_;
    mutable std::mutex    ioMtx_;
    mutable SRWLOCK       cfgLock_{};
    SettingsData          data_{};
};

} // namespace Config
