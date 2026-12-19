#pragma once

#include <Windows.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <intrin.h>

namespace Engine {

// ============================================================================
// SKSE64 Binary ABI (Matches official skse64/PluginAPI.h across 1.5 / 1.6 / 1.7)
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
    };

    // versionIndependence (+0x308)
    enum : std::uint32_t {
        kVersionIndependent_AddressLibraryPostAE = 1u << 0,
        kVersionIndependent_Signatures           = 1u << 1,
        kVersionIndependent_StructsPost629       = 1u << 2,
    };

    // versionIndependenceEx (+0x304)
    enum : std::uint32_t {
        kVersionIndependentEx_NoStructUse      = 1u << 0,
        kVersionIndependentEx_AddressLibraryV5 = 1u << 1,
    };

    std::uint32_t dataVersion;            // +0x000
    std::uint32_t pluginVersion;          // +0x004
    char          name[256];              // +0x008
    char          author[256];            // +0x108
    char          supportEmail[252];      // +0x208
    std::uint32_t versionIndependenceEx;  // +0x304 (offset 772)
    std::uint32_t versionIndependence;    // +0x308 (offset 776)
    std::uint32_t compatibleVersions[16]; // +0x30C (offset 780..843)
    std::uint32_t seVersionRequired;      // +0x34C (offset 844..847)
};
static_assert(offsetof(SKSEPluginVersionData, versionIndependenceEx) == 772);
static_assert(offsetof(SKSEPluginVersionData, versionIndependence) == 776);
static_assert(sizeof(SKSEPluginVersionData) == 0x350);

struct SKSEInterface {
    enum : std::uint32_t {
        kInterface_Invalid       = 0,
        kInterface_Scaleform     = 1,
        kInterface_Papyrus       = 2,
        kInterface_Serialization = 3,
        kInterface_Task          = 4,
        kInterface_Messaging     = 5,
        kInterface_Object        = 6,
        kInterface_Trampoline    = 7
    };

    std::uint32_t skseVersion;
    std::uint32_t runtimeVersion;
    std::uint32_t editorVersion;
    std::uint32_t isEditor;
    void*         (*QueryInterface)(std::uint32_t a_id);
    std::uint32_t (*GetPluginHandle)();
    std::uint32_t (*GetReleaseIndex)();
    const void*   (*GetPluginInfo)(const char* a_name);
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
// NetImmerse / Gamebryo Math & Scene Graph ABI
// Base NiAVObject layout (+0x00..+0xB0) and vtable slots (0x2A, 0x2C) are
// invariant across Skyrim SE 1.5.97, AE 1.6.x, and 1.7.x.
// ============================================================================
struct NiPoint3 {
    float x{ 0.0f };
    float y{ 0.0f };
    float z{ 0.0f };

    constexpr NiPoint3() = default;
    constexpr NiPoint3(float ax, float ay, float az) : x(ax), y(ay), z(az) {}

    NiPoint3 operator+(const NiPoint3& r) const noexcept { return { x + r.x, y + r.y, z + r.z }; }
    NiPoint3 operator-(const NiPoint3& r) const noexcept { return { x - r.x, y - r.y, z - r.z }; }
    NiPoint3 operator*(float s) const noexcept { return { x * s, y * s, z * s }; }

    float Dot(const NiPoint3& r) const noexcept { return x * r.x + y * r.y + z * r.z; }
    NiPoint3 Cross(const NiPoint3& r) const noexcept {
        return {
            y * r.z - z * r.y,
            z * r.x - x * r.z,
            x * r.y - y * r.x
        };
    }

    float LengthSq() const noexcept { return x * x + y * y + z * z; }
    float Length() const noexcept { return std::sqrt(LengthSq()); }
    bool  IsFinite() const noexcept { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
};
static_assert(sizeof(NiPoint3) == 0x0C);

struct NiMatrix3 {
    float entry[3][3]{
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f }
    };

    static constexpr NiMatrix3 Identity() noexcept { return NiMatrix3{}; }

    NiMatrix3 Transpose() const noexcept {
        NiMatrix3 out;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                out.entry[r][c] = entry[c][r];
        return out;
    }

    NiMatrix3 operator*(const NiMatrix3& b) const noexcept {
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

    NiPoint3 operator*(const NiPoint3& v) const noexcept {
        return {
            entry[0][0] * v.x + entry[0][1] * v.y + entry[0][2] * v.z,
            entry[1][0] * v.x + entry[1][1] * v.y + entry[1][2] * v.z,
            entry[2][0] * v.x + entry[2][1] * v.y + entry[2][2] * v.z
        };
    }

    bool IsFinite() const noexcept {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                if (!std::isfinite(entry[r][c]))
                    return false;
        return true;
    }

    // Re-orthonormalize columns via Gram-Schmidt so floating-point rounding never introduces shear/scale
    NiMatrix3 Orthonormalized() const noexcept {
        if (!IsFinite()) return Identity();

        NiPoint3 c0{ entry[0][0], entry[1][0], entry[2][0] };
        NiPoint3 c1{ entry[0][1], entry[1][1], entry[2][1] };

        const float n0 = c0.Length();
        if (n0 < 1e-5f) return Identity();
        c0 = c0 * (1.0f / n0);

        const float dot01 = c0.Dot(c1);
        c1 = c1 - c0 * dot01;
        const float n1 = c1.Length();
        if (n1 < 1e-5f) return Identity();
        c1 = c1 * (1.0f / n1);

        // c2 = c0 x c1 (right-handed)
        const NiPoint3 c2 = c0.Cross(c1);

        NiMatrix3 out;
        out.entry[0][0] = c0.x; out.entry[0][1] = c1.x; out.entry[0][2] = c2.x;
        out.entry[1][0] = c0.y; out.entry[1][1] = c1.y; out.entry[1][2] = c2.y;
        out.entry[2][0] = c0.z; out.entry[2][1] = c1.z; out.entry[2][2] = c2.z;
        return out;
    }
};
static_assert(sizeof(NiMatrix3) == 0x24);

struct NiTransform {
    NiMatrix3 rotate;        // +0x00
    NiPoint3  translate;     // +0x24
    float     scale{ 1.0f }; // +0x30
};
static_assert(sizeof(NiTransform) == 0x34);

struct BSFixedString {
    const char* data{ nullptr };
};
static_assert(sizeof(BSFixedString) == 0x08);

struct NiUpdateData {
    float         time{ 0.0f };
    std::uint32_t flags{ 1 }; // 1 = kDirty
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
        if (!vtable || !vtable[0x2A] || !a_name.data) return nullptr;
        using Fn = NiAVObject* (*)(NiAVObject*, const BSFixedString&);
        return reinterpret_cast<Fn>(vtable[0x2A])(this, a_name);
    }

    // Verified SE / AE / 1.7 vtable slot 0x2C (+0x160)
    void UpdateDownwardPass(NiUpdateData& a_data, std::uint32_t a_arg2 = 0) {
        if (!vtable || !vtable[0x2C]) return;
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

// ============================================================================
// Engine Handle & Base TESObjectREFR / Actor ABI
// Avoids Actor/TESObjectREFR tail runtime-data fields shifted in 1.6.629/1130;
// uses only stable base TESForm (+0x00), BSHandleRefObject (+0x20), and
// TESObjectREFR::data.objectReference (+0x40), plus BSPointerHandle resolution.
// ============================================================================
using RefHandle = std::uint32_t;
inline constexpr RefHandle kInvalidRefHandle = 0u;

struct Actor {
    // TESForm (+0x00 .. +0x20)
    void**        vtable;               // +0x00
    void*         sourceFiles;          // +0x08
    std::uint32_t formFlags;            // +0x10
    std::uint32_t formID;               // +0x14 (0x00000014 == PlayerCharacter)
    std::uint16_t inGameFormFlags;      // +0x18
    std::uint8_t  formType;             // +0x1A (0x3E == kCharacter)
    std::uint8_t  pad1B;                // +0x1B
    std::uint32_t pad1C;                // +0x1C

    // BSHandleRefObject (+0x20 .. +0x30)
    void**                 handleRefVtable; // +0x20 (slot 0 = dtor, slot 1 = DeleteThis)
    volatile std::uint32_t handleRefCount;  // +0x28 (bits 0..9 = refCount, bit 10 = kHandleValid)
    std::uint32_t          pad2C;           // +0x2C

    // BSTEventSink<BSAnimationGraphEvent> (+0x30) + IAnimationGraphManagerHolder (+0x38)
    void* animEventSinkVtable;          // +0x30
    void* animGraphHolderVtable;        // +0x38

    // TESObjectREFR::OBJ_REFR::objectReference (+0x40)
    void* baseObject;                   // +0x40

    static constexpr std::uint32_t kRefCountMask       = 0x3FFu;
    static constexpr std::uint32_t kHandleValidBit     = 1u << 10;
    static constexpr std::uint32_t kFormFlag_Deleted   = 1u << 5;
    static constexpr std::uint32_t kFormFlag_Disabled  = 1u << 11;
    static constexpr std::uint32_t kPlayerRefFormID    = 0x00000014u;
    static constexpr std::uint8_t  kFormType_NPC       = 0x2Bu;
    static constexpr std::uint8_t  kFormType_Character = 0x3Eu;

    // Matches RE::BSHandleRefObject::IncRefCount
    void IncRefCount() noexcept {
        _InterlockedIncrement(reinterpret_cast<volatile long*>(&handleRefCount));
    }

    // Matches RE::BSHandleRefObject::DecRefCount (invokes BSHandleRefObject::DeleteThis on subobject +0x20 when 10-bit count hits 0)
    void DecRefCount() noexcept {
        const auto newVal = static_cast<std::uint32_t>(
            _InterlockedDecrement(reinterpret_cast<volatile long*>(&handleRefCount)));
        if ((newVal & kRefCountMask) == 0u) {
            if (handleRefVtable && handleRefVtable[1]) {
                using DeleteThisFn = void (*)(void*);
                reinterpret_cast<DeleteThisFn>(handleRefVtable[1])(&handleRefVtable);
            }
        }
    }

    bool IsDeletedOrDisabled() const noexcept {
        return (formFlags & (kFormFlag_Deleted | kFormFlag_Disabled)) != 0u;
    }

    bool IsPlayerRef() const noexcept {
        return formID == kPlayerRefFormID;
    }

    // Verified SE / AE / 1.7 vtable slot 0x6F (+0x378)
    NiAVObject* Get3D(bool a_firstPerson) {
        if (!vtable || !vtable[0x6F]) return nullptr;
        using Fn = NiAVObject* (*)(Actor*, bool);
        return reinterpret_cast<Fn>(vtable[0x6F])(this, a_firstPerson);
    }

    // Verified SE / AE / 1.7 vtable slot 0x99 (+0x4C8)
    bool IsDead(bool a_notEssential = true) {
        if (!vtable || !vtable[0x99]) return false;
        using Fn = bool (*)(Actor*, bool);
        return reinterpret_cast<Fn>(vtable[0x99])(this, a_notEssential);
    }

    // Verified SE / AE / 1.7 TESObjectREFR::baseObject (+0x40) -> TESForm::formType (+0x1A == 0x2B NPC) -> TESActorBaseData::flags (+0x38 & 1)
    bool IsFemale() const noexcept {
        const auto basePtr = reinterpret_cast<std::uintptr_t>(baseObject);
        if (!basePtr) return false;
        const auto baseFormType = *reinterpret_cast<std::uint8_t const*>(basePtr + 0x1A);
        if (baseFormType != kFormType_NPC) return false;
        const auto actorFlags = *reinterpret_cast<std::uint32_t const*>(basePtr + 0x38);
        return (actorFlags & 1u) != 0u;
    }
};
static_assert(offsetof(Actor, formFlags) == 0x10);
static_assert(offsetof(Actor, formID) == 0x14);
static_assert(offsetof(Actor, formType) == 0x1A);
static_assert(offsetof(Actor, handleRefVtable) == 0x20);
static_assert(offsetof(Actor, handleRefCount) == 0x28);
static_assert(offsetof(Actor, baseObject) == 0x40);

// Binary-compatible with RE::NiPointer<RE::Actor> (sizeof == 8) for LookupReferenceByHandle
class ActorPtr {
public:
    constexpr ActorPtr() noexcept = default;
    constexpr ActorPtr(std::nullptr_t) noexcept {}

    ActorPtr(const ActorPtr& rhs) noexcept : ptr_(rhs.ptr_) {
        if (ptr_) ptr_->IncRefCount();
    }

    ActorPtr(ActorPtr&& rhs) noexcept : ptr_(rhs.ptr_) {
        rhs.ptr_ = nullptr;
    }

    ActorPtr& operator=(const ActorPtr& rhs) noexcept {
        if (this != &rhs) {
            reset();
            ptr_ = rhs.ptr_;
            if (ptr_) ptr_->IncRefCount();
        }
        return *this;
    }

    ActorPtr& operator=(ActorPtr&& rhs) noexcept {
        if (this != &rhs) {
            reset();
            ptr_ = rhs.ptr_;
            rhs.ptr_ = nullptr;
        }
        return *this;
    }

    ~ActorPtr() noexcept {
        reset();
    }

    void reset() noexcept {
        if (ptr_) {
            Actor* old = ptr_;
            ptr_ = nullptr;
            old->DecRefCount();
        }
    }

    // Used only by unit-test mock LookupReferenceByHandle implementations
    void AttachAlreadyAddRefed(Actor* raw) noexcept {
        reset();
        ptr_ = raw;
    }

    Actor* get() const noexcept { return ptr_; }
    Actor* operator->() const noexcept { return ptr_; }
    Actor& operator*() const noexcept { return *ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
    Actor* ptr_{ nullptr };
};
static_assert(sizeof(ActorPtr) == sizeof(void*));

using CreateRefHandleFn         = void (*)(RefHandle& a_handleOut, Actor* a_refTo);
using LookupReferenceByHandleFn = bool (*)(const RefHandle& a_handle, ActorPtr& a_refrOut);

} // namespace Engine
