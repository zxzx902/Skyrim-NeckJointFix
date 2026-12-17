#pragma once

#include <Windows.h>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Engine {

// ============================================================================
// SKSE64 Binary ABI (Compatible with 1.5.x SE, 1.6.x AE, and 1.7.x)
// ============================================================================
struct PluginInfo {
    enum : std::uint32_t { kInfoVersion = 1 };
    std::uint32_t infoVersion;
    const char*   name;
    std::uint32_t version;
};

struct SKSEPluginVersionData {
    enum : std::uint32_t {
        kVersion = 1,
        // structureIndependence (+0x304)
        kStructureIndependent_NoStructs      = 1u << 0,
        kStructureIndependent_UpdatedStructs = 1u << 1,
        // addressIndependence (+0x308)
        kAddressIndependent_AddressLibrary   = 1u << 0,
        kAddressIndependent_Signatures       = 1u << 1,
    };

    std::uint32_t dataVersion;            // +0x000
    std::uint32_t pluginVersion;          // +0x004
    char          name[256];              // +0x008
    char          author[256];            // +0x108
    char          supportEmail[252];      // +0x208
    std::uint32_t structureIndependence;  // +0x304 (offset 772)
    std::uint32_t addressIndependence;    // +0x308 (offset 776)
    std::uint32_t compatibleVersions[16]; // +0x30C (offset 780..843)
    std::uint32_t seVersionRequired;      // +0x34C (offset 844..847)
};
static_assert(offsetof(SKSEPluginVersionData, structureIndependence) == 772);
static_assert(offsetof(SKSEPluginVersionData, addressIndependence) == 776);
static_assert(sizeof(SKSEPluginVersionData) == 0x350);

struct SKSEInterface {
    enum : std::uint32_t {
        kInterface_Invalid   = 0,
        kInterface_Scaleform = 1,
        kInterface_Papyrus   = 2,
        kInterface_Serialization = 3,
        kInterface_Task      = 4,
        kInterface_Messaging = 5,
        kInterface_Object    = 6,
        kInterface_Trampoline = 7
    };

    std::uint32_t skseVersion;
    std::uint32_t runtimeVersion;
    std::uint32_t editorVersion;
    std::uint32_t isEditor;
    void* (*QueryInterface)(std::uint32_t a_id);
    std::uint32_t (*GetPluginHandle)();
    std::uint32_t (*GetReleaseIndex)();
    const void* (*GetPluginInfo)(const char* a_name);
};

struct SKSEMessagingInterface {
    enum : std::uint32_t {
        kVersion              = 2,
        kMessage_PostLoad     = 0,
        kMessage_PostPostLoad = 1,
        kMessage_PreLoadGame  = 2,
        kMessage_PostLoadGame = 3,
        kMessage_SaveGame     = 4,
        kMessage_DeleteGame   = 5,
        kMessage_InputLoaded  = 6,
        kMessage_NewGame      = 7,
        kMessage_DataLoaded   = 8
    };

    struct Message {
        const char*   sender;
        std::uint32_t type;
        std::uint32_t dataLen;
        void*         data;
    };
    using EventCallback = void (*)(Message* a_msg);

    std::uint32_t interfaceVersion;
    bool (*RegisterListener)(std::uint32_t a_plugin, const char* a_sender, EventCallback a_callback);
    bool (*Dispatch)(std::uint32_t a_plugin, std::uint32_t a_messageType, void* a_data, std::uint32_t a_dataLen, const char* a_receiver);
};

struct SKSETrampolineInterface {
    enum : std::uint32_t { kVersion = 1 };
    std::uint32_t interfaceVersion;
    void* (*AllocateFromBranchPool)(std::uint32_t a_plugin, std::size_t a_size);
    void* (*AllocateFromLocalPool)(std::uint32_t a_plugin, std::size_t a_size);
};

// ============================================================================
// NetImmerse / Gamebryo Math & Scene Graph ABI (Identical across 1.5/1.6/1.7)
// ============================================================================
struct NiPoint3 {
    float x{ 0.0f };
    float y{ 0.0f };
    float z{ 0.0f };

    constexpr NiPoint3() = default;
    constexpr NiPoint3(float ax, float ay, float az) : x(ax), y(ay), z(az) {}

    NiPoint3 operator+(const NiPoint3& r) const { return { x + r.x, y + r.y, z + r.z }; }
    NiPoint3 operator-(const NiPoint3& r) const { return { x - r.x, y - r.y, z - r.z }; }
    NiPoint3 operator*(float s) const { return { x * s, y * s, z * s }; }

    float LengthSq() const { return x * x + y * y + z * z; }
    float Length() const { return std::sqrt(LengthSq()); }
    bool  IsFinite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
};
static_assert(sizeof(NiPoint3) == 0x0C);

struct NiMatrix3 {
    float entry[3][3]{
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f }
    };

    static constexpr NiMatrix3 Identity() { return NiMatrix3{}; }

    NiMatrix3 Transpose() const {
        NiMatrix3 out;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                out.entry[r][c] = entry[c][r];
        return out;
    }

    NiMatrix3 operator*(const NiMatrix3& b) const {
        NiMatrix3 out{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                out.entry[r][c] =
                    entry[r][0] * b.entry[0][c] +
                    entry[r][1] * b.entry[1][c] +
                    entry[r][2] * b.entry[2][c];
            }
        }
        return out;
    }

    NiPoint3 operator*(const NiPoint3& v) const {
        return {
            entry[0][0] * v.x + entry[0][1] * v.y + entry[0][2] * v.z,
            entry[1][0] * v.x + entry[1][1] * v.y + entry[1][2] * v.z,
            entry[2][0] * v.x + entry[2][1] * v.y + entry[2][2] * v.z
        };
    }

    bool IsFinite() const {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                if (!std::isfinite(entry[r][c]))
                    return false;
        return true;
    }

    // Re-orthonormalize columns via Gram-Schmidt so floating-point rounding never introduces shear/scale
    NiMatrix3 Orthonormalized() const {
        NiPoint3 c0{ entry[0][0], entry[1][0], entry[2][0] };
        NiPoint3 c1{ entry[0][1], entry[1][1], entry[2][1] };

        float n0 = c0.Length();
        if (n0 < 1e-5f) return Identity();
        c0 = c0 * (1.0f / n0);

        float dot01 = c0.x * c1.x + c0.y * c1.y + c0.z * c1.z;
        c1 = c1 - c0 * dot01;
        float n1 = c1.Length();
        if (n1 < 1e-5f) return Identity();
        c1 = c1 * (1.0f / n1);

        // c2 = c0 x c1 (right-handed)
        NiPoint3 c2{
            c0.y * c1.z - c0.z * c1.y,
            c0.z * c1.x - c0.x * c1.z,
            c0.x * c1.y - c0.y * c1.x
        };

        NiMatrix3 out;
        out.entry[0][0] = c0.x; out.entry[0][1] = c1.x; out.entry[0][2] = c2.x;
        out.entry[1][0] = c0.y; out.entry[1][1] = c1.y; out.entry[1][2] = c2.y;
        out.entry[2][0] = c0.z; out.entry[2][1] = c1.z; out.entry[2][2] = c2.z;
        return out;
    }
};
static_assert(sizeof(NiMatrix3) == 0x24);

struct NiTransform {
    NiMatrix3 rotate;             // +0x00
    NiPoint3  translate;          // +0x24
    float     scale{ 1.0f };      // +0x30
};
static_assert(sizeof(NiTransform) == 0x34);

struct BSFixedString {
    const char* data{ nullptr };
};
static_assert(sizeof(BSFixedString) == 0x08);

struct NiUpdateData {
    float         time{ 0.0f };
    std::uint32_t flags{ 1 };     // 1 = kDirty
};
static_assert(sizeof(NiUpdateData) == 0x08);

struct NiAVObject {
    void**        vtable;          // +0x00
    std::uint32_t refCount;        // +0x08
    std::uint32_t pad0C;           // +0x0C
    BSFixedString name;            // +0x10
    void*         controller;      // +0x18
    void**        extraData;       // +0x20
    std::uint16_t extraDataSize;   // +0x28
    std::uint16_t maxExtraSize;    // +0x2A
    std::uint32_t pad2C;           // +0x2C
    NiAVObject*   parent;          // +0x30
    std::uint32_t parentIndex;     // +0x38
    std::uint32_t unk3C;           // +0x3C
    void*         collisionObject; // +0x40
    NiTransform   local;           // +0x48 .. +0x7C
    NiTransform   world;           // +0x7C .. +0xB0

    // Verified SE / AE / 1.7 vtable slot 0x2A (+0x150)
    NiAVObject* GetObjectByName(const BSFixedString& a_name) {
        if (!a_name.data) return nullptr;
        using Fn = NiAVObject* (*)(NiAVObject*, const BSFixedString&);
        return reinterpret_cast<Fn>(vtable[0x2A])(this, a_name);
    }

    // Verified SE / AE / 1.7 vtable slot 0x2C (+0x160)
    void UpdateDownwardPass(NiUpdateData& a_data, std::uint32_t a_arg2 = 0) {
        using Fn = void (*)(NiAVObject*, NiUpdateData&, std::uint32_t);
        reinterpret_cast<Fn>(vtable[0x2C])(this, a_data, a_arg2);
    }
};
static_assert(offsetof(NiAVObject, name) == 0x10);
static_assert(offsetof(NiAVObject, parent) == 0x30);
static_assert(offsetof(NiAVObject, local) == 0x48);
static_assert(offsetof(NiAVObject, local) + offsetof(NiTransform, translate) == 0x6C);
static_assert(offsetof(NiAVObject, world) == 0x7C);
static_assert(offsetof(NiAVObject, world) + offsetof(NiTransform, translate) == 0xA0);

// Minimal structure-independent Actor wrapper (uses stable base TESObjectREFR vtable + baseObject)
struct Actor {
    void** vtable; // +0x00

    // Verified SE / AE / 1.7 vtable slot 0x6F (+0x378)
    NiAVObject* Get3D(bool a_firstPerson) {
        using Fn = NiAVObject* (*)(Actor*, bool);
        return reinterpret_cast<Fn>(vtable[0x6F])(this, a_firstPerson);
    }

    // Verified SE / AE / 1.7 vtable slot 0x99 (+0x4C8)
    bool IsDead(bool a_notEssential = true) {
        using Fn = bool (*)(Actor*, bool);
        return reinterpret_cast<Fn>(vtable[0x99])(this, a_notEssential);
    }

    // Verified SE / AE / 1.7 TESObjectREFR::baseObject (+0x40) -> TESForm::formType (+0x1A == 0x2B NPC) -> TESActorBaseData::flags (+0x38 & 1)
    bool IsFemale() const {
        const auto basePtr = *reinterpret_cast<std::uintptr_t const*>(reinterpret_cast<std::uintptr_t>(this) + 0x40);
        if (!basePtr) return false;
        const auto formType = *reinterpret_cast<std::uint8_t const*>(basePtr + 0x1A);
        if (formType != 0x2B) return false; // kNPC
        const auto actorFlags = *reinterpret_cast<std::uint32_t const*>(basePtr + 0x38);
        return (actorFlags & 1u) != 0u;
    }
};

} // namespace Engine
