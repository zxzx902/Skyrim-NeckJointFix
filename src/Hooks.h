#pragma once

#include "AddressLib.h"
#include "Engine.h"
#include "NeckSolver.h"

#include <Windows.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace Hooks {

// ============================================================================
// Virtual Memory Inspection Helpers
// ============================================================================
inline bool IsReadableCommittedMemory(const void* addr, std::size_t byteLen) noexcept {
    if (!addr || byteLen == 0) return false;
    auto cur = reinterpret_cast<std::uintptr_t>(addr);
    const std::uintptr_t end = cur + byteLen;
    if (end < cur) return false;

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) {
            return false;
        }
        if (mbi.State != MEM_COMMIT) {
            return false;
        }
        const DWORD prot = mbi.Protect & 0xFFu;
        if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 || prot == PAGE_NOACCESS) {
            return false;
        }
        const bool readable =
            prot == PAGE_READONLY ||
            prot == PAGE_READWRITE ||
            prot == PAGE_WRITECOPY ||
            prot == PAGE_EXECUTE_READ ||
            prot == PAGE_EXECUTE_READWRITE ||
            prot == PAGE_EXECUTE_WRITECOPY;
        if (!readable) {
            return false;
        }
        const auto regionEnd = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

inline bool IsExecutableCommittedMemory(const void* addr, std::size_t byteLen) noexcept {
    if (!addr || byteLen == 0) return false;
    auto cur = reinterpret_cast<std::uintptr_t>(addr);
    const std::uintptr_t end = cur + byteLen;
    if (end < cur) return false;

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) {
            return false;
        }
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            return false;
        }
        const DWORD prot = mbi.Protect & 0xFFu;
        const bool executable =
            prot == PAGE_EXECUTE ||
            prot == PAGE_EXECUTE_READ ||
            prot == PAGE_EXECUTE_READWRITE ||
            prot == PAGE_EXECUTE_WRITECOPY;
        if (!executable) {
            return false;
        }
        const auto regionEnd = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

// ============================================================================
// SRWLOCK-Synchronized O(1) Per-Frame RefHandle Collector
// Stores ONLY 32-bit Engine::RefHandle integers (zero raw Actor* pointers!).
// ============================================================================
class FrameActorHandleCollector {
public:
    static constexpr std::size_t kMaxActors   = 512;
    static constexpr std::size_t kHashBuckets = 1024; // Power of 2, load factor <= 0.5

    FrameActorHandleCollector() noexcept {
        InitializeSRWLock(&lock_);
    }

    void Record(Engine::RefHandle handle) noexcept {
        if (handle == Engine::kInvalidRefHandle) return;

        AcquireSRWLockExclusive(&lock_);
        if (count_ < kMaxActors && TryInsertBucketLocked(handle)) {
            handles_[count_++] = handle;
        }
        ReleaseSRWLockExclusive(&lock_);
    }

    void Clear() noexcept {
        AcquireSRWLockExclusive(&lock_);
        count_ = 0;
        AdvanceEpochLocked();
        ReleaseSRWLockExclusive(&lock_);
    }

    void Drain(std::vector<Engine::RefHandle>& out) {
        AcquireSRWLockExclusive(&lock_);
        out.assign(handles_.begin(), handles_.begin() + count_);
        count_ = 0;
        AdvanceEpochLocked();
        ReleaseSRWLockExclusive(&lock_);
    }

    std::size_t Size() const noexcept {
        AcquireSRWLockShared(&lock_);
        const std::size_t n = count_;
        ReleaseSRWLockShared(&lock_);
        return n;
    }

private:
    void AdvanceEpochLocked() noexcept {
        ++epoch_;
        if (epoch_ == 0) {
            bucketEpoch_.fill(0);
            epoch_ = 1;
        }
    }

    bool TryInsertBucketLocked(Engine::RefHandle handle) noexcept {
        std::uint32_t h = handle * 2654435761u;
        h ^= (h >> 16);
        std::size_t idx = static_cast<std::size_t>(h) & (kHashBuckets - 1);

        for (std::size_t step = 0; step < kHashBuckets; ++step) {
            if (bucketEpoch_[idx] != epoch_) {
                bucketEpoch_[idx]  = epoch_;
                bucketHandle_[idx] = handle;
                return true;
            }
            if (bucketHandle_[idx] == handle) {
                return false; // Already queued this frame
            }
            idx = (idx + 1) & (kHashBuckets - 1);
        }
        return false;
    }

    mutable SRWLOCK                               lock_{};
    std::uint32_t                                 epoch_{ 1 };
    std::size_t                                   count_{ 0 };
    std::array<Engine::RefHandle, kMaxActors>     handles_{};
    std::array<std::uint32_t, kHashBuckets>       bucketEpoch_{};
    std::array<Engine::RefHandle, kHashBuckets>   bucketHandle_{};
};

// ============================================================================
// Transactional Hook Installer with Automatic Reverse-Order RAII Rollback
// Ensures zero dangling vtable/code pointers if SKSEPlugin_Load returns false
// and SKSE unloads this DLL via FreeLibrary().
// ============================================================================
class HookTransaction {
public:
    HookTransaction() noexcept = default;
    HookTransaction(const HookTransaction&)            = delete;
    HookTransaction& operator=(const HookTransaction&) = delete;

    ~HookTransaction() noexcept {
        if (!committed_) {
            Rollback();
        }
    }

    template <typename Fn>
    bool InstallVtableHook(std::uintptr_t vtableAddr,
                           std::size_t slotIndex,
                           Fn detour,
                           Fn* outOrig,
                           DWORD writableProtect = PAGE_READWRITE) noexcept {
        if (!vtableAddr || !detour || !outOrig || patchCount_ >= kMaxPatches) {
            return false;
        }
        auto* slotPtr = reinterpret_cast<std::uintptr_t*>(vtableAddr) + slotIndex;
        if (!IsReadableCommittedMemory(slotPtr, sizeof(std::uintptr_t))) {
            return false;
        }

        const std::uintptr_t origVal = *slotPtr;
        if (!origVal || !IsExecutableCommittedMemory(reinterpret_cast<const void*>(origVal), 1)) {
            return false;
        }

        DWORD oldProt = 0;
        if (!VirtualProtect(slotPtr, sizeof(std::uintptr_t), writableProtect, &oldProt)) {
            if (!VirtualProtect(slotPtr, sizeof(std::uintptr_t), PAGE_EXECUTE_READWRITE, &oldProt)) {
                return false;
            }
        }

        *slotPtr = reinterpret_cast<std::uintptr_t>(detour);
        DWORD dummy = 0;
        VirtualProtect(slotPtr, sizeof(std::uintptr_t), oldProt, &dummy);

        *outOrig = reinterpret_cast<Fn>(origVal);

        PatchEntry& rec   = patches_[patchCount_++];
        rec.kind          = PatchKind::kVtableSlot;
        rec.vtableSlotPtr = slotPtr;
        rec.origSlotVal   = origVal;
        rec.origOutSlot   = reinterpret_cast<void**>(outOrig);
        return true;
    }

    template <typename Fn>
    bool InstallRel32CallHook(std::uint8_t* callSite,
                              const void* jumpTarget,
                              std::uintptr_t origCallee,
                              Fn* outOrigCallee,
                              void* ownedVirtualAllocStub = nullptr) noexcept {
        if (!callSite || !jumpTarget || !outOrigCallee || patchCount_ >= kMaxPatches) {
            return false;
        }
        if (!IsExecutableCommittedMemory(callSite, 5) || callSite[0] != 0xE8) {
            if (ownedVirtualAllocStub) {
                VirtualFree(ownedVirtualAllocStub, 0, MEM_RELEASE);
            }
            return false;
        }

        const std::intptr_t delta =
            reinterpret_cast<std::intptr_t>(jumpTarget) - reinterpret_cast<std::intptr_t>(callSite + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            if (ownedVirtualAllocStub) {
                VirtualFree(ownedVirtualAllocStub, 0, MEM_RELEASE);
            }
            return false;
        }

        std::uint8_t savedBytes[5]{};
        std::memcpy(savedBytes, callSite, 5);

        DWORD oldProt = 0;
        if (!VirtualProtect(callSite, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            if (ownedVirtualAllocStub) {
                VirtualFree(ownedVirtualAllocStub, 0, MEM_RELEASE);
            }
            return false;
        }

        *outOrigCallee = reinterpret_cast<Fn>(origCallee);
        const auto rel32 = static_cast<std::int32_t>(delta);
        std::memcpy(callSite + 1, &rel32, 4);

        DWORD dummy = 0;
        VirtualProtect(callSite, 5, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), callSite, 5);

        PatchEntry& rec = patches_[patchCount_++];
        rec.kind        = PatchKind::kRel32Call;
        rec.codeSite    = callSite;
        std::memcpy(rec.origCodeBytes, savedBytes, 5);
        rec.origOutSlot = reinterpret_cast<void**>(outOrigCallee);
        rec.ownedAlloc  = ownedVirtualAllocStub;
        return true;
    }

    void RegisterCleanupAlloc(void* ownedVirtualAllocStub) noexcept {
        if (!ownedVirtualAllocStub || patchCount_ >= kMaxPatches) return;
        PatchEntry& rec = patches_[patchCount_++];
        rec.kind        = PatchKind::kAllocOnly;
        rec.ownedAlloc  = ownedVirtualAllocStub;
    }

    void Commit() noexcept {
        committed_ = true;
    }

    void Rollback() noexcept {
        while (patchCount_ > 0) {
            const PatchEntry& rec = patches_[--patchCount_];
            if (rec.kind == PatchKind::kVtableSlot && rec.vtableSlotPtr) {
                DWORD oldProt = 0;
                if (VirtualProtect(rec.vtableSlotPtr, sizeof(std::uintptr_t), PAGE_READWRITE, &oldProt) ||
                    VirtualProtect(rec.vtableSlotPtr, sizeof(std::uintptr_t), PAGE_EXECUTE_READWRITE, &oldProt)) {
                    *rec.vtableSlotPtr = rec.origSlotVal;
                    DWORD dummy = 0;
                    VirtualProtect(rec.vtableSlotPtr, sizeof(std::uintptr_t), oldProt, &dummy);
                }
                if (rec.origOutSlot) {
                    *rec.origOutSlot = nullptr;
                }
            } else if (rec.kind == PatchKind::kRel32Call && rec.codeSite) {
                DWORD oldProt = 0;
                if (VirtualProtect(rec.codeSite, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    std::memcpy(rec.codeSite, rec.origCodeBytes, 5);
                    DWORD dummy = 0;
                    VirtualProtect(rec.codeSite, 5, oldProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), rec.codeSite, 5);
                }
                if (rec.origOutSlot) {
                    *rec.origOutSlot = nullptr;
                }
                if (rec.ownedAlloc) {
                    VirtualFree(rec.ownedAlloc, 0, MEM_RELEASE);
                }
            } else if (rec.kind == PatchKind::kAllocOnly && rec.ownedAlloc) {
                VirtualFree(rec.ownedAlloc, 0, MEM_RELEASE);
            }
        }
        committed_ = false;
    }

    std::size_t PatchCount() const noexcept { return patchCount_; }
    bool        IsCommitted() const noexcept { return committed_; }

private:
    enum class PatchKind : std::uint8_t {
        kNone = 0,
        kVtableSlot,
        kRel32Call,
        kAllocOnly
    };

    struct PatchEntry {
        PatchKind       kind{ PatchKind::kNone };
        std::uintptr_t* vtableSlotPtr{ nullptr };
        std::uintptr_t  origSlotVal{ 0 };
        std::uint8_t*   codeSite{ nullptr };
        std::uint8_t    origCodeBytes[5]{};
        void**          origOutSlot{ nullptr };
        void*           ownedAlloc{ nullptr };
    };

    static constexpr std::size_t kMaxPatches = 12;
    std::array<PatchEntry, kMaxPatches> patches_{};
    std::size_t                         patchCount_{ 0 };
    bool                                committed_{ false };
};

// ============================================================================
// Main::Update Post-Havok NullSub Call-Site & Target Signature Verifier
// Checks:
//   1. Explicit runtime version whitelist (1.5.97=+0x748, 1.6.317..1179=+0xC26, 1.7.99/104=+0xC38)
//   2. Call-site lies inside executable module image & starts with E8 (CALL rel32)
//   3. Target callee is either:
//      - An in-module Nullsub (`C3`, `F3 C3`, `C2 00 00`, or inline JMP `E9` / `FF 25`), OR
//      - An executable branch-trampoline stub (`FF 25 00 00 00 00` / `E9`) chained by another SKSE plugin
//   Rejects arbitrary non-Nullsub engine function prologues (e.g. `48 89 5C 24 ...`) to prevent mis-hooking!
// ============================================================================
inline bool ValidateMainUpdateCallSite(std::uintptr_t fnMainUpdate,
                                       const AddressLib::RuntimeVersion& ver,
                                       std::uintptr_t moduleBase,
                                       std::size_t moduleSize,
                                       std::uint8_t*& outCallSite,
                                       std::uintptr_t& outOrigTarget,
                                       std::string& outReason) {
    outCallSite   = nullptr;
    outOrigTarget = 0;

    if (!fnMainUpdate) {
        outReason = "Main::Update address is null";
        return false;
    }

    std::size_t callOffset = 0;
    if (!ver.TryGetMainUpdateNullsubOffset(callOffset) || callOffset == 0) {
        outReason = "Runtime version " + ver.ToString() + " is not in the verified Main::Update call-offset whitelist";
        return false;
    }

    const std::uintptr_t siteAddr = fnMainUpdate + callOffset;
    if (moduleBase != 0 && moduleSize != 0) {
        if (siteAddr < moduleBase || (siteAddr - moduleBase) + 5 > moduleSize) {
            outReason = "Main::Update call-site lies outside module image bounds";
            return false;
        }
    }

    auto* site = reinterpret_cast<std::uint8_t*>(siteAddr);
    if (!IsExecutableCommittedMemory(site, 5)) {
        outReason = "Main::Update call-site is not committed executable memory";
        return false;
    }

    if (site[0] != 0xE8u) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Main::Update+0x%zX opcode is 0x%02X (expected 0xE8 CALL rel32)",
                      callOffset, site[0]);
        outReason = buf;
        return false;
    }

    std::int32_t origRel = 0;
    std::memcpy(&origRel, site + 1, 4);
    const std::uintptr_t origTarget =
        reinterpret_cast<std::uintptr_t>(site + 5) + static_cast<std::intptr_t>(origRel);

    if (!IsExecutableCommittedMemory(reinterpret_cast<const void*>(origTarget), 2)) {
        outReason = "Main::Update CALL target is not committed executable memory";
        return false;
    }

    const auto* tb = reinterpret_cast<const std::uint8_t*>(origTarget);
    const bool targetInModule =
        (moduleBase == 0 || moduleSize == 0) ||
        (origTarget >= moduleBase && (origTarget - moduleBase) < moduleSize);

    bool validTargetSig = false;
    if (targetInModule) {
        // Native Nullsub (`ret` / `rep ret` / `ret 0`) or inline detour (`jmp rel32` / `jmp [rip+0]`)
        if (tb[0] == 0xC3u ||
            (tb[0] == 0xF3u && tb[1] == 0xC3u) ||
            (IsExecutableCommittedMemory(tb, 3) && tb[0] == 0xC2u && tb[1] == 0x00u && tb[2] == 0x00u) ||
            tb[0] == 0xE9u ||
            (tb[0] == 0xFFu && tb[1] == 0x25u)) {
            validTargetSig = true;
        }
    } else {
        // Chained SKSE BranchTrampoline allocated outside SkyrimSE.exe by an earlier-loaded SKSE plugin (e.g. TDM/OAR)
        if (IsExecutableCommittedMemory(tb, 6) &&
            ((tb[0] == 0xFFu && tb[1] == 0x25u) || tb[0] == 0xE9u)) {
            validTargetSig = true;
        }
    }

    if (!validTargetSig) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "Main::Update+0x%zX target 0x%llX failed Nullsub/Trampoline signature check (prologue: %02X %02X)",
                      callOffset, static_cast<unsigned long long>(origTarget), tb[0], tb[1]);
        outReason = buf;
        return false;
    }

    outCallSite   = site;
    outOrigTarget = origTarget;
    outReason     = "OK";
    return true;
}

// ============================================================================
// Handle-Safe Per-Frame Dispatcher
// Converts live Actor* -> RefHandle at UpdateAnimation time, and resolves
// RefHandle -> ref-counted Engine::ActorPtr on the Main Thread Post-Havok pass.
// ============================================================================
class FrameDispatcher {
public:
    static FrameDispatcher& Get() {
        static FrameDispatcher inst;
        return inst;
    }

    void Configure(Engine::CreateRefHandleFn createHandleFn,
                   Engine::LookupReferenceByHandleFn lookupFn,
                   std::uintptr_t vtCharacterAddr,
                   std::uintptr_t vtPlayerAddr,
                   Engine::Actor* const* playerSingletonPtr,
                   bool deferToMainThreadPostHavok) noexcept {
        createRefHandle_    = createHandleFn;
        lookupByHandle_     = lookupFn;
        vtCharacterAddr_    = vtCharacterAddr;
        vtPlayerAddr_       = vtPlayerAddr;
        playerSingletonPtr_ = playerSingletonPtr;
        deferToMainThread_  = deferToMainThreadPostHavok;
    }

    void SetDeferToMainThread(bool defer) noexcept {
        deferToMainThread_ = defer;
    }

    void Clear() noexcept {
        collector_.Clear();
        lastObservedPlayerHandle_.store(Engine::kInvalidRefHandle, std::memory_order_relaxed);
    }

    void OnUpdateAnimation(Engine::Actor* actor, bool isPlayer) {
        if (!actor || actor->IsDeletedOrDisabled()) return;

        Engine::RefHandle handle = Engine::kInvalidRefHandle;
        if (createRefHandle_) {
            createRefHandle_(handle, actor);
        }

        if (isPlayer && handle != Engine::kInvalidRefHandle) {
            lastObservedPlayerHandle_.store(handle, std::memory_order_relaxed);
        }

        if (deferToMainThread_ && createRefHandle_ && lookupByHandle_) {
            // Worker-thread safe: ONLY enqueue the 32-bit RefHandle; do NOT touch NiAVObject here!
            if (handle != Engine::kInvalidRefHandle) {
                collector_.Record(handle);
            }
            return;
        }

        // Single-stage fallback (only when Main::Update hook is unavailable on an unverified runtime):
        // `actor` is guaranteed alive inside its virtual UpdateAnimation call, and NeckSolver serializes
        // the entire read-solve-write-UpdateDownwardPass under its shard SRWLOCK.
        Solver::NeckSolver::Get().ProcessActor(actor, handle, isPlayer, false);
    }

    // Main-Thread Post-Havok Sweep:
    // Resolves every queued + active RefHandle via LookupReferenceByHandle into an Engine::ActorPtr
    // (holding BSHandleRefObject refCount > 0 across ProcessActor), automatically evicting dead handles.
    void OnMainUpdatePostHavok() {
        if (!lookupByHandle_) return;

        thread_local std::vector<Engine::RefHandle> frameBatch;
        thread_local std::vector<Engine::RefHandle> activeBatch;
        thread_local std::vector<Engine::RefHandle> merged;

        frameBatch.clear();
        activeBatch.clear();
        merged.clear();

        collector_.Drain(frameBatch);
        Solver::NeckSolver::Get().CollectActiveHandles(activeBatch);

        auto appendUnique = [&](Engine::RefHandle h) {
            if (h == Engine::kInvalidRefHandle) return;
            for (const Engine::RefHandle existing : merged) {
                if (existing == h) return;
            }
            merged.push_back(h);
        };

        // Ensure Player handle is always included (enables instant live preview even while game is paused in F1 menu!)
        Engine::RefHandle playerHandle = lastObservedPlayerHandle_.load(std::memory_order_relaxed);
        if (playerHandle == Engine::kInvalidRefHandle) {
            playerHandle = Solver::NeckSolver::Get().GetPlayerHandle();
        }
        if (playerHandle == Engine::kInvalidRefHandle && playerSingletonPtr_ && createRefHandle_) {
            Engine::Actor* playerRaw = *playerSingletonPtr_;
            if (playerRaw && !playerRaw->IsDeletedOrDisabled()) {
                createRefHandle_(playerHandle, playerRaw);
                if (playerHandle != Engine::kInvalidRefHandle) {
                    lastObservedPlayerHandle_.store(playerHandle, std::memory_order_relaxed);
                }
            }
        }

        appendUnique(playerHandle);
        for (const Engine::RefHandle h : frameBatch) {
            appendUnique(h);
        }
        for (const Engine::RefHandle h : activeBatch) {
            appendUnique(h);
        }

        for (const Engine::RefHandle h : merged) {
            Engine::ActorPtr actorPtr;
            if (!lookupByHandle_(h, actorPtr) || !actorPtr) {
                Solver::NeckSolver::Get().EvictHandle(h);
                continue;
            }

            // `actorPtr` now holds a live BSHandleRefObject reference count; reading vtable/formID is 100% UAF-free
            if (actorPtr->IsDeletedOrDisabled()) {
                Solver::NeckSolver::Get().EvictHandle(h);
                continue;
            }

            const auto vt = reinterpret_cast<std::uintptr_t>(actorPtr->vtable);
            if ((vtPlayerAddr_ != 0 && vt == vtPlayerAddr_) || actorPtr->IsPlayerRef()) {
                Solver::NeckSolver::Get().ProcessActor(actorPtr.get(), h, true, false);
            } else if ((vtCharacterAddr_ != 0 && vt == vtCharacterAddr_) ||
                       actorPtr->formType == Engine::Actor::kFormType_Character) {
                Solver::NeckSolver::Get().ProcessActor(actorPtr.get(), h, false, false);
            } else {
                Solver::NeckSolver::Get().EvictHandle(h);
            }
        }
    }

private:
    FrameDispatcher() = default;

    FrameActorHandleCollector         collector_{};
    Engine::CreateRefHandleFn         createRefHandle_{ nullptr };
    Engine::LookupReferenceByHandleFn lookupByHandle_{ nullptr };
    std::uintptr_t                    vtCharacterAddr_{ 0 };
    std::uintptr_t                    vtPlayerAddr_{ 0 };
    Engine::Actor* const*             playerSingletonPtr_{ nullptr };
    bool                              deferToMainThread_{ false };
    std::atomic<Engine::RefHandle>    lastObservedPlayerHandle_{ Engine::kInvalidRefHandle };
};

} // namespace Hooks
