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

    bool IsSE() const noexcept { return major == 1 && minor < 6; }        // 1.5.x (e.g. 1.5.97.0)
    bool IsAE16() const noexcept { return major == 1 && minor == 6; }     // 1.6.x (1.6.317 .. 1.6.1179)
    bool IsAE17() const noexcept { return major == 1 && minor == 7; }     // 1.7.x (1.7.99 .. 1.7.104+)

    // Explicit verified whitelist for Main::Update post-Havok NullSub call-site offset.
    // Unverified future versions return false and safely fall back to UpdateAnimation without blind patching.
    bool TryGetMainUpdateNullsubOffset(std::size_t& outOffset) const noexcept {
        outOffset = 0;
        if (major == 1 && minor == 5 && patch >= 39 && patch <= 97) {
            outOffset = 0x748; // Verified 1.5.97 (Main::Update+0x748 -> 0x5B3738)
            return true;
        }
        if (major == 1 && minor == 6 && patch >= 317 && patch <= 1179) {
            outOffset = 0xC26; // Verified 1.6.317..1.6.1179 (Main::Update+0xC26 -> 0x5DAB76)
            return true;
        }
        if (major == 1 && minor == 7 && (patch == 99 || patch == 104)) {
            outOffset = 0xC38; // Verified 1.7.99 & 1.7.104 (Main::Update+0xC38)
            return true;
        }
        return false;
    }

    std::string ToString() const {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", major, minor, patch, build);
        return buf;
    }
};

// Queries PE image base & SizeOfImage for strict in-module address bounds validation
inline bool QueryModuleImageRange(HMODULE mod, std::uintptr_t& outBase, std::size_t& outSize) noexcept {
    outBase = 0;
    outSize = 0;
    if (!mod) mod = GetModuleHandleW(nullptr);
    if (!mod) return false;

    const auto base = reinterpret_cast<std::uintptr_t>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<std::size_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage == 0) {
        return false;
    }
    outBase = base;
    outSize = static_cast<std::size_t>(nt->OptionalHeader.SizeOfImage);
    return true;
}

// Unpacks SKSE64's runtimeVersion (e.g. 0x01050610 -> 1.5.97.0; 0x01064920 -> 1.6.1170.0; 0x01070680 -> 1.7.104.0).
// Note: 1.5.97 SkyrimSE.exe has (1,0,0,0) in its PE VS_FIXEDFILEINFO resource, so SKSE's runtimeVersion MUST be primary.
inline bool QueryRuntimeVersion(std::uint32_t skseRuntimeVer, RuntimeVersion& outVer, std::filesystem::path& outExeDir) {
    wchar_t exePath[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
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
    const DWORD infoSize = GetFileVersionInfoSizeW(exePath, &dummy);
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

// Supports Address Library Format 1 (1.5.x SE), Format 2 (1.6.x AE), AND Format 5 (1.7.99+ flat table)
// with strict per-opcode bounds checks, division-by-zero prevention, and truncation rejection.
class Database {
public:
    bool Load(const RuntimeVersion& ver, const std::filesystem::path& exeDir, std::string& outDiag) {
        std::uintptr_t modBase = 0;
        std::size_t    modSize = 0;
        if (!QueryModuleImageRange(nullptr, modBase, modSize)) {
            modBase = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        }

        char fileName[128];
        if (ver.IsSE()) {
            std::snprintf(fileName, sizeof(fileName), "version-%u-%u-%u-%u.bin",
                          ver.major, ver.minor, ver.patch, ver.build);
        } else {
            std::snprintf(fileName, sizeof(fileName), "versionlib-%u-%u-%u-%u.bin",
                          ver.major, ver.minor, ver.patch, ver.build);
        }

        const std::filesystem::path binPath = exeDir / "Data" / "SKSE" / "Plugins" / fileName;
        return LoadFromFile(binPath, ver, modBase, modSize, outDiag);
    }

    bool LoadFromFile(const std::filesystem::path& binPath,
                      const RuntimeVersion& ver,
                      std::uintptr_t moduleBase,
                      std::size_t moduleSize,
                      std::string& outDiag) {
        Reset();
        baseAddr_  = moduleBase;
        imageSize_ = moduleSize;
        ver_       = ver;

        std::error_code ec;
        if (!std::filesystem::exists(binPath, ec) || ec) {
            outDiag = "Address Library file not found: " + binPath.string();
            return false;
        }

        std::ifstream f(binPath, std::ios::binary | std::ios::ate);
        if (!f.is_open()) {
            outDiag = "Failed to open Address Library file: " + binPath.string();
            return false;
        }

        const std::streamoff endPos = f.tellg();
        if (endPos < 36 || static_cast<std::uint64_t>(endPos) > 256ull * 1024ull * 1024ull) {
            outDiag = "Invalid or too-small Address Library file size: " + binPath.string();
            return false;
        }
        const auto fsize = static_cast<std::size_t>(endPos);

        std::vector<std::uint8_t> data(fsize);
        f.seekg(0, std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(fsize)) ||
            static_cast<std::size_t>(f.gcount()) != fsize) {
            outDiag = "Failed to read complete Address Library file: " + binPath.string();
            return false;
        }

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
        const std::string displayFile = binPath.filename().string();

        if (format == 1 || format == 2) {
            const std::int32_t nameLen = readI32(20);
            if (nameLen < 0 || nameLen > 4096 ||
                static_cast<std::size_t>(nameLen) > fsize - 32) {
                outDiag = "Corrupt Format 1/2 header name length in " + binPath.string();
                Reset();
                return false;
            }

            std::size_t pos = 24 + static_cast<std::size_t>(nameLen);
            const std::uint32_t ptrSize   = readU32(pos);
            const std::uint32_t addrCount = readU32(pos + 4);
            pos += 8;

            if (ptrSize != 4u && ptrSize != 8u) {
                outDiag = "Invalid pointer size (" + std::to_string(ptrSize) + ") in " + binPath.string();
                Reset();
                return false;
            }

            // Every delta-encoded entry requires at least 1 opcode byte; prevents both truncated accepts and bad_alloc DoS
            if (addrCount > (fsize - pos)) {
                outDiag = "Truncated Format 1/2 entry count (" + std::to_string(addrCount) + ") in " + binPath.string();
                Reset();
                return false;
            }

            auto hasBytes = [&](std::size_t need) noexcept -> bool {
                return need <= (fsize - pos);
            };

            idToRva_.reserve(addrCount);
            std::uint64_t prevId  = 0;
            std::uint64_t prevOff = 0;

            for (std::uint32_t i = 0; i < addrCount; ++i) {
                if (!hasBytes(1)) {
                    outDiag = "Truncated entry opcode at index " + std::to_string(i) + " in " + binPath.string();
                    Reset();
                    return false;
                }
                const std::uint8_t type = data[pos++];
                const std::uint8_t low  = type & 0x0Fu;
                const std::uint8_t high = (type >> 4) & 0x0Fu;

                std::uint64_t curId = 0;
                switch (low) {
                    case 0:
                        if (!hasBytes(8)) { outDiag = "Truncated ID u64 in " + binPath.string(); Reset(); return false; }
                        curId = readU64(pos); pos += 8;
                        break;
                    case 1:
                        curId = prevId + 1;
                        break;
                    case 2:
                        if (!hasBytes(1)) { outDiag = "Truncated ID +u8 in " + binPath.string(); Reset(); return false; }
                        curId = prevId + data[pos++];
                        break;
                    case 3: {
                        if (!hasBytes(1)) { outDiag = "Truncated ID -u8 in " + binPath.string(); Reset(); return false; }
                        const std::uint8_t d = data[pos++];
                        if (d > prevId) { outDiag = "ID delta underflow in " + binPath.string(); Reset(); return false; }
                        curId = prevId - d;
                        break;
                    }
                    case 4:
                        if (!hasBytes(2)) { outDiag = "Truncated ID +u16 in " + binPath.string(); Reset(); return false; }
                        curId = prevId + readU16(pos); pos += 2;
                        break;
                    case 5: {
                        if (!hasBytes(2)) { outDiag = "Truncated ID -u16 in " + binPath.string(); Reset(); return false; }
                        const std::uint16_t d = readU16(pos); pos += 2;
                        if (d > prevId) { outDiag = "ID delta underflow in " + binPath.string(); Reset(); return false; }
                        curId = prevId - d;
                        break;
                    }
                    case 6:
                        if (!hasBytes(2)) { outDiag = "Truncated ID u16 in " + binPath.string(); Reset(); return false; }
                        curId = readU16(pos); pos += 2;
                        break;
                    case 7:
                        if (!hasBytes(4)) { outDiag = "Truncated ID u32 in " + binPath.string(); Reset(); return false; }
                        curId = readU32(pos); pos += 4;
                        break;
                    default:
                        outDiag = "Unknown ID delta opcode (" + std::to_string(low) + ") in " + binPath.string();
                        Reset();
                        return false;
                }

                const std::uint64_t tmpOff = (high & 8u) ? (prevOff / ptrSize) : prevOff;
                std::uint64_t curOff = 0;
                switch (high & 7u) {
                    case 0:
                        if (!hasBytes(8)) { outDiag = "Truncated Offset u64 in " + binPath.string(); Reset(); return false; }
                        curOff = readU64(pos); pos += 8;
                        break;
                    case 1:
                        curOff = tmpOff + 1;
                        break;
                    case 2:
                        if (!hasBytes(1)) { outDiag = "Truncated Offset +u8 in " + binPath.string(); Reset(); return false; }
                        curOff = tmpOff + data[pos++];
                        break;
                    case 3: {
                        if (!hasBytes(1)) { outDiag = "Truncated Offset -u8 in " + binPath.string(); Reset(); return false; }
                        const std::uint8_t d = data[pos++];
                        if (d > tmpOff) { outDiag = "Offset delta underflow in " + binPath.string(); Reset(); return false; }
                        curOff = tmpOff - d;
                        break;
                    }
                    case 4:
                        if (!hasBytes(2)) { outDiag = "Truncated Offset +u16 in " + binPath.string(); Reset(); return false; }
                        curOff = tmpOff + readU16(pos); pos += 2;
                        break;
                    case 5: {
                        if (!hasBytes(2)) { outDiag = "Truncated Offset -u16 in " + binPath.string(); Reset(); return false; }
                        const std::uint16_t d = readU16(pos); pos += 2;
                        if (d > tmpOff) { outDiag = "Offset delta underflow in " + binPath.string(); Reset(); return false; }
                        curOff = tmpOff - d;
                        break;
                    }
                    case 6:
                        if (!hasBytes(2)) { outDiag = "Truncated Offset u16 in " + binPath.string(); Reset(); return false; }
                        curOff = readU16(pos); pos += 2;
                        break;
                    case 7:
                        if (!hasBytes(4)) { outDiag = "Truncated Offset u32 in " + binPath.string(); Reset(); return false; }
                        curOff = readU32(pos); pos += 4;
                        break;
                    default:
                        outDiag = "Unknown Offset delta opcode in " + binPath.string();
                        Reset();
                        return false;
                }

                if (high & 8u) {
                    if (curOff > (UINT64_MAX / ptrSize)) {
                        outDiag = "Offset multiplication overflow in " + binPath.string();
                        Reset();
                        return false;
                    }
                    curOff *= ptrSize;
                }
                if (curOff > UINT32_MAX) {
                    outDiag = "RVA exceeds 32-bit module range in " + binPath.string();
                    Reset();
                    return false;
                }

                prevId  = curId;
                prevOff = curOff;
                idToRva_[curId] = static_cast<std::uint32_t>(curOff);
            }

            char msg[256];
            std::snprintf(msg, sizeof(msg), "Loaded %s (format=%d, entries=%u, unique=%zu)",
                          displayFile.c_str(), format, addrCount, idToRva_.size());
            outDiag = msg;
            loaded_ = true;
            return true;
        } else if (format == 5) {
            if (fsize < 96) {
                outDiag = "Corrupt Format 5 header in " + binPath.string();
                Reset();
                return false;
            }
            const std::uint32_t count = readU32(92);
            if (96ull + static_cast<std::uint64_t>(count) * 4ull > fsize) {
                outDiag = "Truncated Format 5 table in " + binPath.string();
                Reset();
                return false;
            }
            flatRva_.resize(count);
            if (count > 0) {
                std::memcpy(flatRva_.data(), data.data() + 96, static_cast<std::size_t>(count) * 4);
            }

            char msg[256];
            std::snprintf(msg, sizeof(msg), "Loaded %s (format=5 flat table, entries=%u)",
                          displayFile.c_str(), count);
            outDiag = msg;
            loaded_ = true;
            return true;
        }

        outDiag = "Unsupported Address Library format=" + std::to_string(format) + " in " + binPath.string();
        Reset();
        return false;
    }

    void Reset() {
        loaded_    = false;
        format_    = 0;
        baseAddr_  = 0;
        imageSize_ = 0;
        idToRva_.clear();
        flatRva_.clear();
    }

    std::uint32_t LookupRva(std::uint64_t seId, std::uint64_t aeId) const noexcept {
        if (!loaded_) return 0;
        const std::uint64_t targetId = ver_.IsSE() ? seId : aeId;
        if (format_ == 5) {
            return (targetId < flatRva_.size()) ? flatRva_[static_cast<std::size_t>(targetId)] : 0;
        }
        const auto it = idToRva_.find(targetId);
        return (it != idToRva_.end()) ? it->second : 0;
    }

    std::uintptr_t ResolveAddress(std::uint64_t seId, std::uint64_t aeId) const noexcept {
        const std::uint32_t rva = LookupRva(seId, aeId);
        if (!rva) return 0;
        if (imageSize_ > 0 && static_cast<std::size_t>(rva) >= imageSize_) {
            return 0;
        }
        return baseAddr_ + rva;
    }

    bool IsAddressInModule(std::uintptr_t addr, std::size_t byteLen = 1) const noexcept {
        if (!baseAddr_ || addr < baseAddr_) return false;
        if (imageSize_ == 0) return true;
        const std::size_t rel = static_cast<std::size_t>(addr - baseAddr_);
        return rel < imageSize_ && byteLen <= (imageSize_ - rel);
    }

    bool                  IsLoaded() const noexcept { return loaded_; }
    std::uintptr_t        BaseAddress() const noexcept { return baseAddr_; }
    std::size_t           ImageSize() const noexcept { return imageSize_; }
    const RuntimeVersion& Version() const noexcept { return ver_; }
    std::int32_t          Format() const noexcept { return format_; }

private:
    bool           loaded_{ false };
    std::int32_t   format_{ 0 };
    std::uintptr_t baseAddr_{ 0 };
    std::size_t    imageSize_{ 0 };
    RuntimeVersion ver_{};
    std::unordered_map<std::uint64_t, std::uint32_t> idToRva_;
    std::vector<std::uint32_t> flatRva_;
};

} // namespace AddressLib
