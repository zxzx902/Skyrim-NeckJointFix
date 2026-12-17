#pragma once

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace AddressLib {

struct RuntimeVersion {
    std::uint16_t major{ 0 };
    std::uint16_t minor{ 0 };
    std::uint16_t patch{ 0 };
    std::uint16_t build{ 0 };

    bool IsSE() const { return major == 1 && minor < 6; }       // 1.5.x (e.g. 1.5.97.0)
    bool IsAEPre629() const { return major == 1 && minor == 6 && patch < 629; } // 1.6.317..353
    bool IsAE629OrNewer() const { return (major == 1 && minor == 6 && patch >= 629) || (major == 1 && minor >= 7) || (major > 1); }

    std::string ToString() const {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", major, minor, patch, build);
        return buf;
    }
};

// Unpacks SKSE64's runtimeVersion (e.g. 0x01050610 -> 1.5.97.0; 0x01064920 -> 1.6.1170.0; 0x01070680 -> 1.7.104.0).
// Note: 1.5.97 SkyrimSE.exe has (1,0,0,0) in its PE VS_FIXEDFILEINFO resource, so SKSE's runtimeVersion MUST be primary!
inline bool QueryRuntimeVersion(std::uint32_t skseRuntimeVer, RuntimeVersion& outVer, std::filesystem::path& outExeDir) {
    wchar_t exePath[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    if (len == 0 || len >= std::size(exePath)) return false;

    outExeDir = std::filesystem::path(exePath).parent_path();

    if (skseRuntimeVer != 0) {
        outVer.major = static_cast<std::uint16_t>((skseRuntimeVer >> 24) & 0xFFu);
        outVer.minor = static_cast<std::uint16_t>((skseRuntimeVer >> 16) & 0xFFu);
        outVer.patch = static_cast<std::uint16_t>((skseRuntimeVer >> 4) & 0xFFFu);
        outVer.build = static_cast<std::uint16_t>(skseRuntimeVer & 0x0Fu);
        if (outVer.major >= 1 && outVer.minor >= 4) {
            return true;
        }
    }

    // Fallback to PE version resource if skseRuntimeVer was not provided
    DWORD dummy = 0;
    DWORD infoSize = GetFileVersionInfoSizeW(exePath, &dummy);
    if (infoSize == 0) return false;

    std::vector<std::uint8_t> buf(infoSize);
    if (!GetFileVersionInfoW(exePath, 0, infoSize, buf.data())) return false;

    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT ffiLen = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&ffi), &ffiLen) || !ffi) {
        return false;
    }

    outVer.major = static_cast<std::uint16_t>((ffi->dwFileVersionMS >> 16) & 0xFFFF);
    outVer.minor = static_cast<std::uint16_t>(ffi->dwFileVersionMS & 0xFFFF);
    outVer.patch = static_cast<std::uint16_t>((ffi->dwFileVersionLS >> 16) & 0xFFFF);
    outVer.build = static_cast<std::uint16_t>(ffi->dwFileVersionLS & 0xFFFF);
    return true;
}

// Supports Address Library Format 1 (1.5.x SE), Format 2 (1.6.x AE), AND Format 5 (1.7.x 2026+)
class Database {
public:
    bool Load(const RuntimeVersion& ver, const std::filesystem::path& exeDir, std::string& outDiag) {
        baseAddr_ = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        ver_ = ver;

        char fileName[128];
        if (ver.IsSE()) {
            std::snprintf(fileName, sizeof(fileName), "version-%u-%u-%u-%u.bin",
                          ver.major, ver.minor, ver.patch, ver.build);
        } else {
            std::snprintf(fileName, sizeof(fileName), "versionlib-%u-%u-%u-%u.bin",
                          ver.major, ver.minor, ver.patch, ver.build);
        }

        std::filesystem::path binPath = exeDir / "Data" / "SKSE" / "Plugins" / fileName;
        if (!std::filesystem::exists(binPath)) {
            outDiag = "Address Library file not found: " + binPath.string();
            return false;
        }

        std::ifstream f(binPath, std::ios::binary | std::ios::ate);
        if (!f) {
            outDiag = "Failed to open Address Library file: " + binPath.string();
            return false;
        }
        const auto fsize = static_cast<std::size_t>(f.tellg());
        if (fsize < 36) {
            outDiag = "Address Library file too small: " + binPath.string();
            return false;
        }

        std::vector<std::uint8_t> data(fsize);
        f.seekg(0, std::ios::beg);
        f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(fsize));

        auto readI32 = [&](std::size_t off) -> std::int32_t {
            std::int32_t v = 0;
            std::memcpy(&v, data.data() + off, 4);
            return v;
        };
        auto readU32 = [&](std::size_t off) -> std::uint32_t {
            std::uint32_t v = 0;
            std::memcpy(&v, data.data() + off, 4);
            return v;
        };
        auto readU16 = [&](std::size_t off) -> std::uint16_t {
            std::uint16_t v = 0;
            std::memcpy(&v, data.data() + off, 2);
            return v;
        };
        auto readU64 = [&](std::size_t off) -> std::uint64_t {
            std::uint64_t v = 0;
            std::memcpy(&v, data.data() + off, 8);
            return v;
        };

        const std::int32_t format = readI32(0);
        format_ = format;

        if (format == 1 || format == 2) {
            const std::int32_t nameLen = readI32(20);
            if (nameLen < 0 || 24 + static_cast<std::size_t>(nameLen) + 8 > fsize) {
                outDiag = "Corrupt Format 1/2 header in " + binPath.string();
                return false;
            }
            std::size_t pos = 24 + static_cast<std::size_t>(nameLen);
            const std::uint32_t ptrSize = readU32(pos);
            const std::uint32_t addrCount = readU32(pos + 4);
            pos += 8;

            idToRva_.reserve(addrCount);
            std::uint64_t prevId = 0;
            std::uint64_t prevOff = 0;

            for (std::uint32_t i = 0; i < addrCount && pos < fsize; ++i) {
                const std::uint8_t type = data[pos++];
                const std::uint8_t low = type & 0x0F;
                const std::uint8_t high = (type >> 4) & 0x0F;

                std::uint64_t curId = 0;
                switch (low) {
                    case 0: curId = readU64(pos); pos += 8; break;
                    case 1: curId = prevId + 1; break;
                    case 2: curId = prevId + data[pos++]; break;
                    case 3: curId = prevId - data[pos++]; break;
                    case 4: curId = prevId + readU16(pos); pos += 2; break;
                    case 5: curId = prevId - readU16(pos); pos += 2; break;
                    case 6: curId = readU16(pos); pos += 2; break;
                    case 7: curId = readU32(pos); pos += 4; break;
                    default: outDiag = "Unknown ID delta opcode in " + binPath.string(); return false;
                }

                const std::uint64_t tmpOff = (high & 8) ? (prevOff / ptrSize) : prevOff;
                std::uint64_t curOff = 0;
                switch (high & 7) {
                    case 0: curOff = readU64(pos); pos += 8; break;
                    case 1: curOff = tmpOff + 1; break;
                    case 2: curOff = tmpOff + data[pos++]; break;
                    case 3: curOff = tmpOff - data[pos++]; break;
                    case 4: curOff = tmpOff + readU16(pos); pos += 2; break;
                    case 5: curOff = tmpOff - readU16(pos); pos += 2; break;
                    case 6: curOff = readU16(pos); pos += 2; break;
                    case 7: curOff = readU32(pos); pos += 4; break;
                    default: outDiag = "Unknown Offset delta opcode in " + binPath.string(); return false;
                }
                if (high & 8) curOff *= ptrSize;

                prevId = curId;
                prevOff = curOff;
                idToRva_[curId] = static_cast<std::uint32_t>(curOff);
            }

            char msg[256];
            std::snprintf(msg, sizeof(msg), "Loaded %s (format=%d, entries=%zu)",
                          fileName, format, idToRva_.size());
            outDiag = msg;
            loaded_ = true;
            return true;
        } else if (format == 5) {
            if (fsize < 96) {
                outDiag = "Corrupt Format 5 header in " + binPath.string();
                return false;
            }
            const std::uint32_t count = readU32(92);
            if (96ull + static_cast<std::uint64_t>(count) * 4ull > fsize) {
                outDiag = "Truncated Format 5 table in " + binPath.string();
                return false;
            }
            flatRva_.resize(count);
            std::memcpy(flatRva_.data(), data.data() + 96, static_cast<std::size_t>(count) * 4);

            char msg[256];
            std::snprintf(msg, sizeof(msg), "Loaded %s (format=5 flat table, entries=%u)",
                          fileName, count);
            outDiag = msg;
            loaded_ = true;
            return true;
        }

        outDiag = "Unsupported Address Library format=" + std::to_string(format) + " in " + binPath.string();
        return false;
    }

    std::uint32_t LookupRva(std::uint64_t seId, std::uint64_t aeId) const {
        if (!loaded_) return 0;
        const std::uint64_t targetId = ver_.IsSE() ? seId : aeId;
        if (format_ == 5) {
            return (targetId < flatRva_.size()) ? flatRva_[static_cast<std::size_t>(targetId)] : 0;
        }
        auto it = idToRva_.find(targetId);
        return (it != idToRva_.end()) ? it->second : 0;
    }

    std::uintptr_t ResolveAddress(std::uint64_t seId, std::uint64_t aeId) const {
        const std::uint32_t rva = LookupRva(seId, aeId);
        return rva ? (baseAddr_ + rva) : 0;
    }

    std::uintptr_t BaseAddress() const { return baseAddr_; }
    const RuntimeVersion& Version() const { return ver_; }
    std::int32_t          Format() const { return format_; }

private:
    bool          loaded_{ false };
    std::int32_t  format_{ 0 };
    std::uintptr_t baseAddr_{ 0 };
    RuntimeVersion ver_{};
    std::unordered_map<std::uint64_t, std::uint32_t> idToRva_;
    std::vector<std::uint32_t> flatRva_;
};

} // namespace AddressLib
