#include "AddressLib.h"
#include "Engine.h"
#include "MenuUI.h"
#include "NeckSolver.h"
#include "Settings.h"

#include <Windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace {

constexpr std::uint32_t kPluginVersion = 0x00010300; // 1.3.0.0
constexpr const char*   kPluginName    = "NeckJointFix";

AddressLib::Database g_addrDb;
std::uint32_t        g_pluginHandle = 0;

// Verified Address Library IDs across 1.5.97 (Format 1), 1.6.1170 (Format 2), and 1.7.104 (Format 5)
constexpr std::uint64_t kSE_VTABLE_Character       = 261397;
constexpr std::uint64_t kAE_VTABLE_Character       = 207886;

constexpr std::uint64_t kSE_VTABLE_PlayerCharacter = 261916;
constexpr std::uint64_t kAE_VTABLE_PlayerCharacter = 208040;

constexpr std::uint64_t kSE_BSFixedString_Ctor     = 67819;
constexpr std::uint64_t kAE_BSFixedString_Ctor     = 69161;

constexpr std::uint64_t kSE_Actor_IsInRagdollState = 36492;
constexpr std::uint64_t kAE_Actor_IsInRagdollState = 37491;

constexpr std::uint64_t kSE_Main_Update            = 35565;
constexpr std::uint64_t kAE_Main_Update            = 36564;

constexpr std::size_t kVtableSlot_UpdateAnimation = 0x7D;

std::uintptr_t g_vtCharacterAddr = 0;
std::uintptr_t g_vtPlayerAddr    = 0;

using UpdateAnimationFn = void (*)(Engine::Actor*, float);
UpdateAnimationFn g_origCharacterUpdateAnim = nullptr;
UpdateAnimationFn g_origPlayerUpdateAnim    = nullptr;

using MainUpdateSubFn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
MainUpdateSubFn g_origMainUpdateSub = nullptr;

// Lock-free per-frame actor collector populated during UpdateAnimation and swept on Main::Update after Havok jobs finish
struct FrameActorBuffer {
    static constexpr std::size_t kMaxActors = 256;
    SRWLOCK                                    lock{};
    std::size_t                                count{ 0 };
    std::array<Engine::Actor*, kMaxActors>     actors{};

    FrameActorBuffer() { InitializeSRWLock(&lock); }

    void Record(Engine::Actor* actor) {
        if (!actor) return;
        AcquireSRWLockExclusive(&lock);
        bool exists = false;
        for (std::size_t i = 0; i < count; ++i) {
            if (actors[i] == actor) { exists = true; break; }
        }
        if (!exists && count < kMaxActors) {
            actors[count++] = actor;
        }
        ReleaseSRWLockExclusive(&lock);
    }

    void Clear() {
        AcquireSRWLockExclusive(&lock);
        count = 0;
        ReleaseSRWLockExclusive(&lock);
    }

    std::size_t Drain(std::array<Engine::Actor*, kMaxActors>& out) {
        AcquireSRWLockExclusive(&lock);
        const std::size_t n = count;
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = actors[i];
        }
        count = 0;
        ReleaseSRWLockExclusive(&lock);
        return n;
    }
};

FrameActorBuffer  g_frameActors;
std::atomic<bool> g_prevKeyDown{ false };

void PollHotkey() {
    const int vk = Config::SettingsManager::Get().Snapshot().toggleKey;
    if (vk <= 0 || vk >= 256) return;

    HWND fg = GetForegroundWindow();
    if (!fg) return;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid != GetCurrentProcessId()) return;

    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool wasDown = g_prevKeyDown.exchange(down, std::memory_order_relaxed);
    if (down && !wasDown) {
        Config::SettingsManager::Get().ToggleEnabled();
        Solver::NeckSolver::Get().NotifySettingsChanged();
    }
}

void Hook_CharacterUpdateAnimation(Engine::Actor* a_this, float a_delta) {
    if (g_origCharacterUpdateAnim) {
        g_origCharacterUpdateAnim(a_this, a_delta);
    }
    g_frameActors.Record(a_this);
    Solver::NeckSolver::Get().ProcessActor(a_this, false, false);
}

void Hook_PlayerUpdateAnimation(Engine::Actor* a_this, float a_delta) {
    if (g_origPlayerUpdateAnim) {
        g_origPlayerUpdateAnim(a_this, a_delta);
    }
    PollHotkey();
    g_frameActors.Record(a_this);
    Solver::NeckSolver::Get().ProcessActor(a_this, true, false);
}

// Post-Havok Main::Update pass: runs on Main Thread right after JobListManager finishes writing Havok & TDM poses onto NiNodes!
std::uint64_t Hook_MainUpdatePostHavok(std::uint64_t a1, std::uint64_t a2, std::uint64_t a3, std::uint64_t a4) {
    const std::uint64_t ret = g_origMainUpdateSub ? g_origMainUpdateSub(a1, a2, a3, a4) : 0;

    std::array<Engine::Actor*, FrameActorBuffer::kMaxActors> batch{};
    const std::size_t n = g_frameActors.Drain(batch);
    for (std::size_t i = 0; i < n; ++i) {
        Engine::Actor* actor = batch[i];
        if (!actor) continue;
        // Verify C++ object vtable is still live Character or PlayerCharacter
        const auto vt = reinterpret_cast<std::uintptr_t>(actor->vtable);
        if (vt == g_vtPlayerAddr) {
            Solver::NeckSolver::Get().ProcessActor(actor, true, false);
        } else if (vt == g_vtCharacterAddr) {
            Solver::NeckSolver::Get().ProcessActor(actor, false, false);
        }
    }
    return ret;
}

template <typename Fn>
Fn SwapVtableSlot(std::uintptr_t vtableAddr, std::size_t slotIndex, Fn detour) {
    if (!vtableAddr) return nullptr;
    auto* slotPtr = reinterpret_cast<std::uintptr_t*>(vtableAddr) + slotIndex;

    DWORD oldProtect = 0;
    if (!VirtualProtect(slotPtr, sizeof(std::uintptr_t), PAGE_EXECUTE_READWRITE, &oldProtect)) {
        return nullptr;
    }
    const auto orig = reinterpret_cast<Fn>(*slotPtr);
    *slotPtr = reinterpret_cast<std::uintptr_t>(detour);
    DWORD dummy = 0;
    VirtualProtect(slotPtr, sizeof(std::uintptr_t), oldProtect, &dummy);
    return orig;
}

void* AllocateNearTrampoline(std::uintptr_t nearAddr, const Engine::SKSEInterface* a_skse) {
    if (a_skse && a_skse->QueryInterface) {
        auto* tramp = static_cast<Engine::SKSETrampolineInterface*>(
            a_skse->QueryInterface(Engine::SKSEInterface::kInterface_Trampoline));
        if (tramp && tramp->AllocateFromBranchPool) {
            if (void* mem = tramp->AllocateFromBranchPool(g_pluginHandle, 16)) {
                return mem;
            }
        }
    }

    // Fallback: scan for a free 64KB region within +/- 1.5GB of nearAddr
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const std::uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const std::uintptr_t minAddr = (nearAddr > 0x58000000ull) ? (nearAddr - 0x58000000ull) : gran;
    const std::uintptr_t maxAddr = nearAddr + 0x58000000ull;

    for (std::uintptr_t probe = (nearAddr & ~(gran - 1)); probe >= minAddr; probe -= gran) {
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(probe), 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
            return p;
        }
        if (probe < gran) break;
    }
    for (std::uintptr_t probe = (nearAddr & ~(gran - 1)) + gran; probe < maxAddr; probe += gran) {
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(probe), 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
            return p;
        }
    }
    return nullptr;
}

void TryInstallMainUpdateHook(const Engine::SKSEInterface* a_skse) {
    const std::uintptr_t fnMainUpdate = g_addrDb.ResolveAddress(kSE_Main_Update, kAE_Main_Update);
    if (!fnMainUpdate) return;

    const auto& ver = g_addrDb.Version();
    std::size_t callOffset = 0;
    if (ver.IsSE()) {
        callOffset = 0x748;      // Verified 1.5.97 Main::Update post-job NullSub call site (+5B3738)
    } else if (ver.IsAEPre629()) {
        callOffset = 0x7EE;      // Verified 1.6.317..353 Main::Update post-job call site
    } else if (ver.IsAE629OrNewer()) {
        callOffset = 0xC26;      // Verified 1.6.629+ / 1.6.1170 / 1.7.x Main::Update post-job call site
    }
    if (!callOffset) return;

    auto* site = reinterpret_cast<std::uint8_t*>(fnMainUpdate + callOffset);
    if (site[0] != 0xE8) {
        Log::Logger::Get().Warn("Main::Update+0x%zX opcode is 0x%02X (expected 0xE8); relying on UpdateAnimation vtable hook only.",
                                callOffset, site[0]);
        return;
    }

    std::int32_t origRel = 0;
    std::memcpy(&origRel, site + 1, 4);
    const std::uintptr_t origTarget = reinterpret_cast<std::uintptr_t>(site + 5) + static_cast<std::intptr_t>(origRel);

    auto* stub = static_cast<std::uint8_t*>(AllocateNearTrampoline(reinterpret_cast<std::uintptr_t>(site), a_skse));
    if (!stub) {
        Log::Logger::Get().Warn("Could not allocate near branch trampoline for Main::Update; relying on UpdateAnimation hook.");
        return;
    }

    // Write 14-byte absolute jump stub: FF 25 00 00 00 00 <64-bit target>
    const std::uintptr_t detourAddr = reinterpret_cast<std::uintptr_t>(&Hook_MainUpdatePostHavok);
    stub[0] = 0xFF;
    stub[1] = 0x25;
    stub[2] = 0x00;
    stub[3] = 0x00;
    stub[4] = 0x00;
    stub[5] = 0x00;
    std::memcpy(stub + 6, &detourAddr, 8);
    FlushInstructionCache(GetCurrentProcess(), stub, 14);

    const std::intptr_t newDelta = reinterpret_cast<std::intptr_t>(stub) - reinterpret_cast<std::intptr_t>(site + 5);
    if (newDelta < INT32_MIN || newDelta > INT32_MAX) {
        Log::Logger::Get().Warn("Trampoline stub out of +/-2GB rel32 range; skipping Main::Update hook.");
        return;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return;
    }
    g_origMainUpdateSub = reinterpret_cast<MainUpdateSubFn>(origTarget);
    const auto rel32 = static_cast<std::int32_t>(newDelta);
    std::memcpy(site + 1, &rel32, 4);
    DWORD dummy = 0;
    VirtualProtect(site, 5, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), site, 5);

    Log::Logger::Get().Info("Installed Main::Update post-Havok sync hook at +0x%llX (chained orig=0x%llX).",
                            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(site) - g_addrDb.BaseAddress()),
                            static_cast<unsigned long long>(origTarget));
}

bool InstallHooks(const Engine::SKSEInterface* a_skse) {
    g_vtCharacterAddr = g_addrDb.ResolveAddress(kSE_VTABLE_Character,       kAE_VTABLE_Character);
    g_vtPlayerAddr    = g_addrDb.ResolveAddress(kSE_VTABLE_PlayerCharacter, kAE_VTABLE_PlayerCharacter);
    const auto fnStrCtor = g_addrDb.ResolveAddress(kSE_BSFixedString_Ctor,    kAE_BSFixedString_Ctor);
    const auto fnRagdoll = g_addrDb.ResolveAddress(kSE_Actor_IsInRagdollState, kAE_Actor_IsInRagdollState);

    if (!g_vtCharacterAddr || !g_vtPlayerAddr || !fnStrCtor) {
        Log::Logger::Get().Error(
            "Missing required Address Library entries (vtChar=0x%llX, vtPlayer=0x%llX, BSFixedString::ctor=0x%llX). Plugin disabled safely.",
            static_cast<unsigned long long>(g_vtCharacterAddr),
            static_cast<unsigned long long>(g_vtPlayerAddr),
            static_cast<unsigned long long>(fnStrCtor));
        return false;
    }

    Solver::NeckSolver::Get().BindEngineFunctions(
        reinterpret_cast<Solver::NeckSolver::BSFixedStringCtorFn>(fnStrCtor),
        reinterpret_cast<Solver::NeckSolver::IsInRagdollStateFn>(fnRagdoll));

    g_origCharacterUpdateAnim = SwapVtableSlot(g_vtCharacterAddr, kVtableSlot_UpdateAnimation, &Hook_CharacterUpdateAnimation);
    g_origPlayerUpdateAnim    = SwapVtableSlot(g_vtPlayerAddr,    kVtableSlot_UpdateAnimation, &Hook_PlayerUpdateAnimation);

    if (!g_origCharacterUpdateAnim || !g_origPlayerUpdateAnim) {
        Log::Logger::Get().Error("Failed to install UpdateAnimation vtable hooks via VirtualProtect.");
        return false;
    }

    Log::Logger::Get().Info(
        "Installed UpdateAnimation hooks (slot 0x%zX): Character orig=0x%llX, PlayerCharacter orig=0x%llX",
        kVtableSlot_UpdateAnimation,
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_origCharacterUpdateAnim)),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_origPlayerUpdateAnim)));

    TryInstallMainUpdateHook(a_skse);
    return true;
}

void OnSKSEMessage(Engine::SKSEMessagingInterface::Message* a_msg) {
    if (!a_msg) return;
    switch (a_msg->type) {
        case Engine::SKSEMessagingInterface::kMessage_PostLoad:
        case Engine::SKSEMessagingInterface::kMessage_PostPostLoad:
            UI::MenuIntegration::Get().TryRegister();
            break;
        case Engine::SKSEMessagingInterface::kMessage_DataLoaded:
            Solver::NeckSolver::Get().InitBoneNames();
            UI::MenuIntegration::Get().TryRegister();
            break;
        case Engine::SKSEMessagingInterface::kMessage_PreLoadGame:
        case Engine::SKSEMessagingInterface::kMessage_NewGame:
            g_frameActors.Clear();
            Solver::NeckSolver::Get().ClearCache();
            break;
        default:
            break;
    }
}

} // namespace

// ============================================================================
// Exported SKSE64 Entry Points (1.5.97 SE + 1.6.1170 AE + 1.7.x Universal)
// ============================================================================
extern "C" {

extern const Engine::SKSEPluginVersionData SKSEPlugin_Version{
    Engine::SKSEPluginVersionData::kVersion,
    kPluginVersion,
    "NeckJointFix",
    "NeckJointFix",
    "",
    Engine::SKSEPluginVersionData::kStructureIndependent_NoStructs |
        Engine::SKSEPluginVersionData::kStructureIndependent_UpdatedStructs,
    Engine::SKSEPluginVersionData::kAddressIndependent_AddressLibrary,
    { 0 },
    0
};

bool SKSEPlugin_Query(const Engine::SKSEInterface* a_skse, Engine::PluginInfo* a_info) {
    Log::Logger::Get().Init();

    if (a_info) {
        a_info->infoVersion = Engine::PluginInfo::kInfoVersion;
        a_info->name        = kPluginName;
        a_info->version     = kPluginVersion;
    }

    if (!a_skse || a_skse->isEditor) {
        Log::Logger::Get().Warn("Loaded inside Creation Kit editor; skipping runtime plugin.");
        return false;
    }

    Log::Logger::Get().Info("NeckJointFix v1.3.0 queried by SKSE (skseVersion=0x%08X, runtimeVersion=0x%08X).",
                            a_skse->skseVersion, a_skse->runtimeVersion);
    return true;
}

bool SKSEPlugin_Load(const Engine::SKSEInterface* a_skse) {
    Log::Logger::Get().Init();
    if (!a_skse || a_skse->isEditor) {
        return false;
    }

    if (a_skse->GetPluginHandle) {
        g_pluginHandle = a_skse->GetPluginHandle();
    }

    AddressLib::RuntimeVersion exeVer{};
    std::filesystem::path      exeDir;
    if (!AddressLib::QueryRuntimeVersion(a_skse->runtimeVersion, exeVer, exeDir)) {
        Log::Logger::Get().Error("Failed to determine Skyrim runtime version (raw=0x%08X).", a_skse->runtimeVersion);
        return false;
    }

    Log::Logger::Get().Info("NeckJointFix v1.3.0 loading on Skyrim runtime %s (Universal 1.5.97 / 1.6.1170 / 1.7.x build).",
                            exeVer.ToString().c_str());

    Config::SettingsManager::Get().InitPath(exeDir);
    if (Config::SettingsManager::Get().Load()) {
        Log::Logger::Get().Info("Loaded settings from %s", Config::SettingsManager::Get().Path().string().c_str());
    } else {
        Log::Logger::Get().Info("No existing NeckJointFix.ini found; using built-in anatomical defaults.");
    }

    std::string addrDiag;
    if (!g_addrDb.Load(exeVer, exeDir, addrDiag)) {
        Log::Logger::Get().Error("Address Library load failed: %s", addrDiag.c_str());
        return false;
    }
    Log::Logger::Get().Info("%s", addrDiag.c_str());

    if (!InstallHooks(a_skse)) {
        return false;
    }

    if (a_skse->QueryInterface) {
        auto* msg = static_cast<Engine::SKSEMessagingInterface*>(
            a_skse->QueryInterface(Engine::SKSEInterface::kInterface_Messaging));
        if (msg && msg->RegisterListener) {
            msg->RegisterListener(g_pluginHandle, "SKSE", &OnSKSEMessage);
            Log::Logger::Get().Info("Registered SKSE messaging listener.");
        }
    }

    const auto cfg = Config::SettingsManager::Get().Snapshot();
    Log::Logger::Get().Info(
        "Ready: enabled=%s strength=%.2f lateralX=%.2f dorsalY=%.2f axialZ=%.2f align3D=%.2f extCompress=%.2f",
        cfg.enabled ? "true" : "false",
        cfg.strength,
        cfg.lateralRatio,
        cfg.dorsalRatio,
        cfg.c1PivotRatio,
        cfg.sCurveDamping,
        cfg.extensionCompress);
    return true;
}

} // extern "C"
