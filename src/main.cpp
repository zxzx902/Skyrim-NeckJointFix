#include "AddressLib.h"
#include "Engine.h"
#include "Hooks.h"
#include "MenuUI.h"
#include "NeckSolver.h"
#include "Settings.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace {

constexpr std::uint32_t kPluginVersion = 0x00010400; // 1.4.0.0
constexpr const char*   kPluginName    = "NeckJointFix";

AddressLib::Database g_addrDb;
std::uint32_t        g_pluginHandle = 0;

// Verified Address Library IDs across 1.5.97 (Format 1), 1.6.x (Format 2), and 1.7.99+ (Format 5)
constexpr std::uint64_t kSE_VTABLE_Character        = 261397;
constexpr std::uint64_t kAE_VTABLE_Character        = 207886;

constexpr std::uint64_t kSE_VTABLE_PlayerCharacter  = 261916;
constexpr std::uint64_t kAE_VTABLE_PlayerCharacter  = 208040;

constexpr std::uint64_t kSE_BSFixedString_Ctor      = 67819;
constexpr std::uint64_t kAE_BSFixedString_Ctor      = 69161;

constexpr std::uint64_t kSE_Actor_IsInRagdollState  = 36492;
constexpr std::uint64_t kAE_Actor_IsInRagdollState  = 37491;

constexpr std::uint64_t kSE_Main_Update             = 35565;
constexpr std::uint64_t kAE_Main_Update             = 36564;

constexpr std::uint64_t kSE_CreateRefHandle         = 12193;
constexpr std::uint64_t kAE_CreateRefHandle         = 12326;

constexpr std::uint64_t kSE_LookupReferenceByHandle = 12204;
constexpr std::uint64_t kAE_LookupReferenceByHandle = 12332;

constexpr std::uint64_t kSE_PlayerCharacter_Sing    = 517014;
constexpr std::uint64_t kAE_PlayerCharacter_Sing    = 403521;

constexpr std::size_t kVtableSlot_UpdateAnimation = 0x7D;

using UpdateAnimationFn = void (*)(Engine::Actor*, float);
UpdateAnimationFn g_origCharacterUpdateAnim = nullptr;
UpdateAnimationFn g_origPlayerUpdateAnim    = nullptr;

using MainUpdateSubFn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
MainUpdateSubFn g_origMainUpdateSub = nullptr;

std::atomic<bool> g_mainUpdateHookActive{ false };
std::atomic<bool> g_prevKeyDown{ false };

void PollHotkey() {
    const int vk = Config::SettingsManager::Get().Snapshot().toggleKey;
    if (vk <= 0 || vk >= 256) return;

    HWND fg = GetForegroundWindow();
    if (!fg) return;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid != GetCurrentProcessId()) return;

    const bool down    = (GetAsyncKeyState(vk) & 0x8000) != 0;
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
    Hooks::FrameDispatcher::Get().OnUpdateAnimation(a_this, false);
}

void Hook_PlayerUpdateAnimation(Engine::Actor* a_this, float a_delta) {
    if (g_origPlayerUpdateAnim) {
        g_origPlayerUpdateAnim(a_this, a_delta);
    }
    if (!g_mainUpdateHookActive.load(std::memory_order_relaxed)) {
        PollHotkey();
    }
    Hooks::FrameDispatcher::Get().OnUpdateAnimation(a_this, true);
}

// Post-Havok Main::Update pass: executes on the Main Thread right after JobListManager
// and procedural headtracking (e.g. TDM) finish updating NiNodes, before physics/rendering.
std::uint64_t Hook_MainUpdatePostHavok(std::uint64_t a1, std::uint64_t a2, std::uint64_t a3, std::uint64_t a4) {
    const std::uint64_t ret = g_origMainUpdateSub ? g_origMainUpdateSub(a1, a2, a3, a4) : 0;
    PollHotkey();
    Hooks::FrameDispatcher::Get().OnMainUpdatePostHavok();
    return ret;
}

void* AllocateNearTrampoline(std::uintptr_t nearAddr,
                             const Engine::SKSEInterface* a_skse,
                             bool& outOwnedVirtualAlloc) {
    outOwnedVirtualAlloc = false;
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
    const std::uintptr_t gran    = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const std::uintptr_t minAddr = (nearAddr > 0x58000000ull) ? (nearAddr - 0x58000000ull) : gran;
    const std::uintptr_t maxAddr = nearAddr + 0x58000000ull;

    for (std::uintptr_t probe = (nearAddr & ~(gran - 1)); probe >= minAddr; probe -= gran) {
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(probe), 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
            outOwnedVirtualAlloc = true;
            return p;
        }
        if (probe < gran) break;
    }
    for (std::uintptr_t probe = (nearAddr & ~(gran - 1)) + gran; probe < maxAddr; probe += gran) {
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(probe), 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
            outOwnedVirtualAlloc = true;
            return p;
        }
    }
    return nullptr;
}

bool TryInstallMainUpdateHook(const Engine::SKSEInterface* a_skse, Hooks::HookTransaction& txn) {
    const std::uintptr_t fnMainUpdate = g_addrDb.ResolveAddress(kSE_Main_Update, kAE_Main_Update);
    if (!fnMainUpdate) {
        Log::Logger::Get().Warn("Main::Update symbol missing in Address Library; using single-stage UpdateAnimation hook.");
        return false;
    }

    std::uint8_t*  site       = nullptr;
    std::uintptr_t origTarget = 0;
    std::string    reason;
    if (!Hooks::ValidateMainUpdateCallSite(fnMainUpdate,
                                           g_addrDb.Version(),
                                           g_addrDb.BaseAddress(),
                                           g_addrDb.ImageSize(),
                                           site,
                                           origTarget,
                                           reason)) {
        Log::Logger::Get().Warn("Skipping Main::Update post-Havok hook (%s); using UpdateAnimation fallback.",
                                reason.c_str());
        return false;
    }

    bool  ownedAlloc = false;
    auto* stub       = static_cast<std::uint8_t*>(
        AllocateNearTrampoline(reinterpret_cast<std::uintptr_t>(site), a_skse, ownedAlloc));
    if (!stub) {
        Log::Logger::Get().Warn("Could not allocate near branch trampoline for Main::Update; using UpdateAnimation fallback.");
        return false;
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

    if (!txn.InstallRel32CallHook(site,
                                  stub,
                                  origTarget,
                                  &g_origMainUpdateSub,
                                  ownedAlloc ? stub : nullptr)) {
        Log::Logger::Get().Warn("Failed to patch Main::Update CALL rel32 site; using UpdateAnimation fallback.");
        return false;
    }

    Log::Logger::Get().Info("Installed Main::Update post-Havok sync hook at +0x%llX (chained orig=0x%llX).",
                            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(site) - g_addrDb.BaseAddress()),
                            static_cast<unsigned long long>(origTarget));
    return true;
}

bool InstallHooks(const Engine::SKSEInterface* a_skse, Hooks::HookTransaction& txn) {
    const auto vtCharacterAddr = g_addrDb.ResolveAddress(kSE_VTABLE_Character,        kAE_VTABLE_Character);
    const auto vtPlayerAddr    = g_addrDb.ResolveAddress(kSE_VTABLE_PlayerCharacter,  kAE_VTABLE_PlayerCharacter);
    const auto fnStrCtor       = g_addrDb.ResolveAddress(kSE_BSFixedString_Ctor,      kAE_BSFixedString_Ctor);
    const auto fnRagdoll       = g_addrDb.ResolveAddress(kSE_Actor_IsInRagdollState,  kAE_Actor_IsInRagdollState);
    const auto fnCreateHandle  = g_addrDb.ResolveAddress(kSE_CreateRefHandle,         kAE_CreateRefHandle);
    const auto fnLookupHandle  = g_addrDb.ResolveAddress(kSE_LookupReferenceByHandle, kAE_LookupReferenceByHandle);
    const auto addrPlayerSing  = g_addrDb.ResolveAddress(kSE_PlayerCharacter_Sing,    kAE_PlayerCharacter_Sing);

    if (!vtCharacterAddr || !vtPlayerAddr || !fnStrCtor || !fnCreateHandle || !fnLookupHandle) {
        Log::Logger::Get().Error(
            "Missing required Address Library entries (vtChar=0x%llX, vtPlayer=0x%llX, BSFixedString::ctor=0x%llX, "
            "CreateRefHandle=0x%llX, LookupByHandle=0x%llX). Plugin disabled safely.",
            static_cast<unsigned long long>(vtCharacterAddr),
            static_cast<unsigned long long>(vtPlayerAddr),
            static_cast<unsigned long long>(fnStrCtor),
            static_cast<unsigned long long>(fnCreateHandle),
            static_cast<unsigned long long>(fnLookupHandle));
        return false;
    }

    Solver::NeckSolver::Get().BindEngineFunctions(
        reinterpret_cast<Solver::NeckSolver::BSFixedStringCtorFn>(fnStrCtor),
        reinterpret_cast<Solver::NeckSolver::IsInRagdollStateFn>(fnRagdoll));

    // Install both vtable hooks inside the RAII HookTransaction: if either fails,
    // HookTransaction automatically rolls back any previously patched vtable slot!
    if (!txn.InstallVtableHook(vtCharacterAddr,
                               kVtableSlot_UpdateAnimation,
                               &Hook_CharacterUpdateAnimation,
                               &g_origCharacterUpdateAnim)) {
        Log::Logger::Get().Error("Failed to install Character::UpdateAnimation vtable hook.");
        return false;
    }

    if (!txn.InstallVtableHook(vtPlayerAddr,
                               kVtableSlot_UpdateAnimation,
                               &Hook_PlayerUpdateAnimation,
                               &g_origPlayerUpdateAnim)) {
        Log::Logger::Get().Error("Failed to install PlayerCharacter::UpdateAnimation vtable hook; rolling back Character hook.");
        return false;
    }

    Log::Logger::Get().Info(
        "Installed UpdateAnimation hooks (slot 0x%zX): Character orig=0x%llX, PlayerCharacter orig=0x%llX",
        kVtableSlot_UpdateAnimation,
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_origCharacterUpdateAnim)),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_origPlayerUpdateAnim)));

    const bool mainHookOk = TryInstallMainUpdateHook(a_skse, txn);
    g_mainUpdateHookActive.store(mainHookOk, std::memory_order_release);

    Hooks::FrameDispatcher::Get().Configure(
        reinterpret_cast<Engine::CreateRefHandleFn>(fnCreateHandle),
        reinterpret_cast<Engine::LookupReferenceByHandleFn>(fnLookupHandle),
        vtCharacterAddr,
        vtPlayerAddr,
        reinterpret_cast<Engine::Actor* const*>(addrPlayerSing),
        mainHookOk);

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
            Hooks::FrameDispatcher::Get().Clear();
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
    Engine::SKSEPluginVersionData::kVersionIndependentEx_NoStructUse |
        Engine::SKSEPluginVersionData::kVersionIndependentEx_AddressLibraryV5,
    Engine::SKSEPluginVersionData::kVersionIndependent_AddressLibraryPostAE,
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

    Log::Logger::Get().Info("NeckJointFix v1.4.0 queried by SKSE (skseVersion=0x%08X, runtimeVersion=0x%08X).",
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

    Log::Logger::Get().Info("NeckJointFix v1.4.0 loading on Skyrim runtime %s (Universal 1.5.97 / 1.6.x / 1.7.x build).",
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

    // Pre-validate SKSE Messaging interface BEFORE installing hooks so we never leave hooks active without lifecycle callbacks
    Engine::SKSEMessagingInterface* msgInterface = nullptr;
    if (a_skse->QueryInterface) {
        msgInterface = static_cast<Engine::SKSEMessagingInterface*>(
            a_skse->QueryInterface(Engine::SKSEInterface::kInterface_Messaging));
    }
    if (!msgInterface || !msgInterface->RegisterListener) {
        Log::Logger::Get().Error("SKSEMessagingInterface unavailable; aborting plugin load safely.");
        return false;
    }

    Hooks::HookTransaction hookTxn;
    if (!InstallHooks(a_skse, hookTxn)) {
        // hookTxn destructor automatically rolls back any partially applied hooks in reverse order
        g_mainUpdateHookActive.store(false, std::memory_order_release);
        return false;
    }

    if (!msgInterface->RegisterListener(g_pluginHandle, "SKSE", &OnSKSEMessage)) {
        Log::Logger::Get().Error("Failed to register SKSE messaging listener; rolling back all hooks safely.");
        g_mainUpdateHookActive.store(false, std::memory_order_release);
        return false;
    }
    Log::Logger::Get().Info("Registered SKSE messaging listener.");

    // Commit hook transaction only after every initialization step succeeded!
    hookTxn.Commit();

    const auto cfg = Config::SettingsManager::Get().Snapshot();
    Log::Logger::Get().Info(
        "Ready: enabled=%s mode=%s strength=%.2f lateralX=%.2f dorsalY=%.2f axialZ=%.2f align3D=%.2f extCompress=%.2f maxRet=%.2f",
        cfg.enabled ? "true" : "false",
        g_mainUpdateHookActive.load(std::memory_order_relaxed) ? "PostHavokMainThread" : "SingleStageFallback",
        cfg.strength,
        cfg.lateralRatio,
        cfg.dorsalRatio,
        cfg.c1PivotRatio,
        cfg.sCurveDamping,
        cfg.extensionCompress,
        cfg.maxRetraction);
    return true;
}

} // extern "C"
