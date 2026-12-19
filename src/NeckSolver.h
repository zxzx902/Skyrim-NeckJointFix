#pragma once

#include "Engine.h"
#include "Settings.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Solver {

struct Telemetry {
    bool  active{ false };
    float spine2ArchDeg{ 0.0f };
    float totalTiltDeg{ 0.0f };
    float backwardPitchDeg{ 0.0f };
    float lateralTiltDeg{ 0.0f };
    float neckSwingDampedDeg{ 0.0f };
    float clavicleDropUnits{ 0.0f };
    float headScale{ 1.0f };
    float deltaX{ 0.0f };
    float deltaY{ 0.0f };
    float deltaZ{ 0.0f };
};

class NeckSolver {
public:
    using BSFixedStringCtorFn = Engine::BSFixedString* (*)(Engine::BSFixedString*, const char*);
    using IsInRagdollStateFn  = bool (*)(const Engine::Actor*);

    static NeckSolver& Get() {
        static NeckSolver inst;
        return inst;
    }

    void BindEngineFunctions(BSFixedStringCtorFn ctorFn, IsInRagdollStateFn ragdollFn) noexcept {
        bsFixedStringCtor_ = ctorFn;
        isInRagdollState_  = ragdollFn;
    }

    // Allows standalone unit/regression tests to inject pre-interned bone names without SkyrimSE.exe
    void InitBoneNamesDirectForTesting() noexcept {
        strSpine2_.data    = "NPC Spine2 [Spn2]";
        strNeck_.data      = "NPC Neck [Neck]";
        strCmeNeck_.data   = "CME Neck [Neck]";
        strHead_.data      = "NPC Head [Head]";
        strLClavicle_.data = "NPC L Clavicle [LClv]";
        strRClavicle_.data = "NPC R Clavicle [RClv]";
        bonesInitialized_.store(true, std::memory_order_release);
    }

    void InitBoneNames() {
        if (bonesInitialized_.load(std::memory_order_acquire) || !bsFixedStringCtor_) return;

        bool expected = false;
        if (!bonesInitInProgress_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return;
        }

        bsFixedStringCtor_(&strSpine2_,    "NPC Spine2 [Spn2]");
        bsFixedStringCtor_(&strNeck_,      "NPC Neck [Neck]");
        bsFixedStringCtor_(&strCmeNeck_,   "CME Neck [Neck]");
        bsFixedStringCtor_(&strHead_,      "NPC Head [Head]");
        bsFixedStringCtor_(&strLClavicle_, "NPC L Clavicle [LClv]");
        bsFixedStringCtor_(&strRClavicle_, "NPC R Clavicle [RClv]");

        bonesInitialized_.store(true, std::memory_order_release);
        Log::Logger::Get().Info("Interned skeleton BSFixedString bone names successfully.");
    }

    void NotifySettingsChanged() noexcept {
        settingsGen_.fetch_add(1, std::memory_order_acq_rel);
    }

    std::uint64_t CurrentSettingsGen() const noexcept {
        return settingsGen_.load(std::memory_order_acquire);
    }

    void ClearCache() noexcept {
        playerHandle_.store(Engine::kInvalidRefHandle, std::memory_order_relaxed);
        hasPlayerPos_.store(false, std::memory_order_relaxed);
        playerX_.store(0.0f, std::memory_order_relaxed);
        playerY_.store(0.0f, std::memory_order_relaxed);
        playerZ_.store(0.0f, std::memory_order_relaxed);

        ClearActiveHandles();

        for (auto& shard : shards_) {
            AcquireSRWLockExclusive(&shard.lock);
            for (auto& slot : shard.slots) {
                slot = NodeCacheSlot{};
            }
            ReleaseSRWLockExclusive(&shard.lock);
        }

        Telemetry resetTel{};
        UpdateTelemetry(resetTel);
    }

    // Evicts all cached state for an unloaded/destroyed RefHandle without dereferencing any pointer
    void EvictHandle(Engine::RefHandle handle) noexcept {
        if (handle == Engine::kInvalidRefHandle) return;
        RemoveActiveHandle(handle);

        Engine::RefHandle expectedPlayer = handle;
        playerHandle_.compare_exchange_strong(expectedPlayer, Engine::kInvalidRefHandle, std::memory_order_relaxed);

        for (auto& shard : shards_) {
            AcquireSRWLockExclusive(&shard.lock);
            for (auto& slot : shard.slots) {
                if (slot.actorHandle == handle) {
                    slot = NodeCacheSlot{};
                }
            }
            ReleaseSRWLockExclusive(&shard.lock);
        }
    }

    Engine::RefHandle GetPlayerHandle() const noexcept {
        return playerHandle_.load(std::memory_order_relaxed);
    }

    // Copies currently active (modified) RefHandles so Main::Update can restore out-of-scope or paused actors
    void CollectActiveHandles(std::vector<Engine::RefHandle>& out) const {
        AcquireSRWLockShared(&activeHandlesLock_);
        out.assign(activeHandles_.begin(), activeHandles_.end());
        ReleaseSRWLockShared(&activeHandlesLock_);
    }

    bool IsHandleActive(Engine::RefHandle handle) const noexcept {
        if (handle == Engine::kInvalidRefHandle) return false;
        bool found = false;
        AcquireSRWLockShared(&activeHandlesLock_);
        for (const Engine::RefHandle h : activeHandles_) {
            if (h == handle) {
                found = true;
                break;
            }
        }
        ReleaseSRWLockShared(&activeHandlesLock_);
        return found;
    }

    Telemetry GetPlayerTelemetry() const noexcept {
        Telemetry t;
        AcquireSRWLockShared(&telemetryLock_);
        t = playerTelemetry_;
        ReleaseSRWLockShared(&telemetryLock_);
        return t;
    }

    // Compatibility overload (uses kInvalidRefHandle when invoked directly by standalone tests)
    void ProcessActor(Engine::Actor* actor, bool isPlayer, bool forceReapply = false) {
        ProcessActor(actor, Engine::kInvalidRefHandle, isPlayer, forceReapply);
    }

    // Core kinematics & state-machine entry point.
    // Callers MUST ensure `actor` is kept alive (e.g. via Engine::ActorPtr from LookupReferenceByHandle).
    void ProcessActor(Engine::Actor* actor,
                      Engine::RefHandle actorHandle,
                      bool isPlayer,
                      bool forceReapply = false) {
        if (!actor || !bonesInitialized_.load(std::memory_order_acquire)) return;
        if (actor->IsDeletedOrDisabled()) {
            if (actorHandle != Engine::kInvalidRefHandle) {
                EvictHandle(actorHandle);
            }
            return;
        }

        if (isPlayer && actorHandle != Engine::kInvalidRefHandle) {
            playerHandle_.store(actorHandle, std::memory_order_relaxed);
        }

        Engine::NiAVObject* root3d = actor->Get3D(false);
        if (!root3d) {
            if (actorHandle != Engine::kInvalidRefHandle) {
                RemoveActiveHandle(actorHandle);
            }
            return;
        }

        if (isPlayer) {
            const auto& wp = root3d->world.translate;
            if (wp.IsFinite()) {
                playerX_.store(wp.x, std::memory_order_relaxed);
                playerY_.store(wp.y, std::memory_order_relaxed);
                playerZ_.store(wp.z, std::memory_order_relaxed);
                hasPlayerPos_.store(true, std::memory_order_release);
            }
        }

        const Config::SettingsData cfg = Config::SettingsManager::Get().Snapshot();

        bool inScope = cfg.enabled && (cfg.strength > 1e-6f);
        if (inScope) {
            if (actor->IsDead(true) || (isInRagdollState_ && isInRagdollState_(actor))) {
                inScope = false;
            }
        }
        if (inScope) {
            if (isPlayer) {
                if (!cfg.applyToPlayer) inScope = false;
            } else {
                if (!cfg.applyToNPCs) {
                    inScope = false;
                } else if (cfg.maxNpcDistance > 0.0f &&
                           hasPlayerPos_.load(std::memory_order_acquire) &&
                           root3d->world.translate.IsFinite()) {
                    const float dx = root3d->world.translate.x - playerX_.load(std::memory_order_relaxed);
                    const float dy = root3d->world.translate.y - playerY_.load(std::memory_order_relaxed);
                    const float dz = root3d->world.translate.z - playerZ_.load(std::memory_order_relaxed);
                    if ((dx * dx + dy * dy + dz * dz) > (cfg.maxNpcDistance * cfg.maxNpcDistance)) {
                        inScope = false;
                    }
                }
            }
        }
        if (inScope && cfg.femaleOnly && !actor->IsFemale()) {
            inScope = false;
        }

        // Fast-path when disabled/out-of-scope and this handle holds no prior modifications to restore
        if (!inScope && actorHandle != Engine::kInvalidRefHandle && !IsHandleActive(actorHandle)) {
            if (isPlayer) {
                Telemetry t{};
                t.active = false;
                UpdateTelemetry(t);
            }
            return;
        }

        Engine::NiAVObject* sp2Node  = root3d->GetObjectByName(strSpine2_);
        Engine::NiAVObject* neckNode = sp2Node ? sp2Node->GetObjectByName(strNeck_) : nullptr;
        Engine::NiAVObject* headNode = neckNode ? neckNode->GetObjectByName(strHead_) : nullptr;
        if (!sp2Node || !neckNode || !headNode) {
            if (actorHandle != Engine::kInvalidRefHandle) {
                RemoveActiveHandle(actorHandle);
            }
            return;
        }

        if (!sp2Node->local.rotate.IsFinite()  || !sp2Node->local.translate.IsFinite()  ||
            !neckNode->local.rotate.IsFinite() || !neckNode->local.translate.IsFinite() ||
            !headNode->local.rotate.IsFinite() || !headNode->local.translate.IsFinite()) {
            return;
        }

        Engine::NiAVObject* lClavNode = sp2Node->GetObjectByName(strLClavicle_);
        Engine::NiAVObject* rClavNode = sp2Node->GetObjectByName(strRClavicle_);

        ChainTransform cmeSp2{};
        ChainTransform cmeNeck{};
        const bool validHierarchy =
            TryGetChainBetween(sp2Node, neckNode, cmeSp2) &&
            TryGetChainBetween(neckNode, headNode, cmeNeck);

        const std::uint64_t curGen = CurrentSettingsGen();
        Shard& shard = GetShard(headNode);

        bool      markHandleActive   = false;
        bool      markHandleInactive = false;
        bool      emitTelemetry      = false;
        Telemetry telOut{};

        {
            // Hold shard lock across the ENTIRE read -> solve/restore -> NiAVObject write -> UpdateDownwardPass
            // transaction so concurrent access to the same skeleton tree is strictly serialized.
            ScopedSRWExclusive shardGuard(shard.lock);
            NodeCacheSlot& slot = shard.FindOrAlloc(actorHandle, headNode, ++shard.clock);

            constexpr float kRotMatchEps   = 1.5e-3f;
            constexpr float kTransMatchEps = 1.5e-3f;

            const bool hasValidLClav =
                lClavNode && lClavNode->local.rotate.IsFinite() && lClavNode->local.translate.IsFinite();
            const bool hasValidRClav =
                rClavNode && rClavNode->local.rotate.IsFinite() && rClavNode->local.translate.IsFinite();

            bool sp2RotFromPlugin    = false;
            bool sp2TransFromPlugin  = false;
            bool neckRotFromPlugin   = false;
            bool headRotFromPlugin   = false;
            bool headTransFromPlugin = false;
            bool lClavRotFromPlugin  = false;
            bool lClavTransFromPlugin = false;
            bool rClavRotFromPlugin  = false;
            bool rClavTransFromPlugin = false;

            const bool sameTopology =
                slot.hasBase &&
                slot.sp2Ptr == sp2Node &&
                slot.neckPtr == neckNode;

            if (!sameTopology) {
                slot.sp2Ptr         = sp2Node;
                slot.neckPtr        = neckNode;
                slot.hasBase        = true;
                slot.hasWritten     = false;
                slot.ClearWroteFlags();

                slot.base.sp2Rot    = sp2Node->local.rotate;
                slot.base.sp2Trans  = sp2Node->local.translate;
                slot.base.neckRot   = neckNode->local.rotate;
                slot.base.neckTrans = neckNode->local.translate;
                slot.base.headRot   = headNode->local.rotate;
                slot.base.headTrans = headNode->local.translate;
                slot.base.hasLClav  = hasValidLClav;
                if (hasValidLClav) {
                    slot.base.lClavRot   = lClavNode->local.rotate;
                    slot.base.lClavTrans = lClavNode->local.translate;
                }
                slot.base.hasRClav = hasValidRClav;
                if (hasValidRClav) {
                    slot.base.rClavRot   = rClavNode->local.rotate;
                    slot.base.rClavTrans = rClavNode->local.translate;
                }
            } else {
                // Per-component tracking: distinguish values written by this plugin on the previous pass
                // from fresh animation/procedural values written externally by Havok/TDM/Poser.
                sp2RotFromPlugin    = slot.hasWritten && slot.wroteSp2 &&
                                      NearEqual(sp2Node->local.rotate, slot.written.sp2Rot, kRotMatchEps);
                sp2TransFromPlugin  = slot.hasWritten && slot.wroteSp2 &&
                                      NearEqual(sp2Node->local.translate, slot.written.sp2Trans, kTransMatchEps);
                neckRotFromPlugin   = slot.hasWritten && slot.wroteNeckRot &&
                                      NearEqual(neckNode->local.rotate, slot.written.neckRot, kRotMatchEps);
                headRotFromPlugin   = slot.hasWritten && slot.wroteHeadRot &&
                                      NearEqual(headNode->local.rotate, slot.written.headRot, kRotMatchEps);
                headTransFromPlugin = slot.hasWritten && slot.wroteHeadTrans &&
                                      NearEqual(headNode->local.translate, slot.written.headTrans, kTransMatchEps);

                lClavRotFromPlugin   = hasValidLClav && slot.hasWritten && slot.wroteLClav && slot.base.hasLClav &&
                                       NearEqual(lClavNode->local.rotate, slot.written.lClavRot, kRotMatchEps);
                lClavTransFromPlugin = hasValidLClav && slot.hasWritten && slot.wroteLClav && slot.base.hasLClav &&
                                       NearEqual(lClavNode->local.translate, slot.written.lClavTrans, kTransMatchEps);
                rClavRotFromPlugin   = hasValidRClav && slot.hasWritten && slot.wroteRClav && slot.base.hasRClav &&
                                       NearEqual(rClavNode->local.rotate, slot.written.rClavRot, kRotMatchEps);
                rClavTransFromPlugin = hasValidRClav && slot.hasWritten && slot.wroteRClav && slot.base.hasRClav &&
                                       NearEqual(rClavNode->local.translate, slot.written.rClavTrans, kTransMatchEps);

                if (!sp2RotFromPlugin)    slot.base.sp2Rot    = sp2Node->local.rotate;
                if (!sp2TransFromPlugin)  slot.base.sp2Trans  = sp2Node->local.translate;
                slot.base.neckTrans = neckNode->local.translate; // Never modified by NeckSolver
                if (!neckRotFromPlugin)   slot.base.neckRot   = neckNode->local.rotate;
                if (!headTransFromPlugin) slot.base.headTrans = headNode->local.translate;

                if (!headRotFromPlugin) {
                    if ((neckRotFromPlugin || sp2RotFromPlugin) && validHierarchy) {
                        // Partial update: Head.rotate was perturbed externally while Neck/Spine2 still holds
                        // our damped/arched rotation. Unwrap Head.rotate back into slot.base's parent frame
                        // so world gaze changes smoothly with zero jump and zero neck-damping drift.
                        const Engine::NiMatrix3 R_actual_sp1 =
                            sp2Node->local.rotate * cmeSp2.rot * neckNode->local.rotate * cmeNeck.rot * headNode->local.rotate;
                        const Engine::NiMatrix3 R_base_parent =
                            slot.base.sp2Rot * cmeSp2.rot * slot.base.neckRot * cmeNeck.rot;
                        slot.base.headRot = (R_base_parent.Transpose() * R_actual_sp1).Orthonormalized();
                    } else {
                        slot.base.headRot = headNode->local.rotate;
                    }
                }

                slot.base.hasLClav = hasValidLClav;
                if (hasValidLClav) {
                    if (!lClavRotFromPlugin)   slot.base.lClavRot   = lClavNode->local.rotate;
                    if (!lClavTransFromPlugin) slot.base.lClavTrans = lClavNode->local.translate;
                }
                slot.base.hasRClav = hasValidRClav;
                if (hasValidRClav) {
                    if (!rClavRotFromPlugin)   slot.base.rClavRot   = rClavNode->local.rotate;
                    if (!rClavTransFromPlugin) slot.base.rClavTrans = rClavNode->local.translate;
                }
            }

            const PoseSnapshot& base = slot.base;
            const float s_sp2 = SafeScale(sp2Node->local.scale);
            const float s_n   = SafeScale(neckNode->local.scale);
            const float s_h   = SafeScale(headNode->local.scale);

            // Humanoid bone length guard evaluated on uncorrupted base pose
            const float neckLen = base.neckTrans.Length();
            const float headLen = base.headTrans.Length();
            const bool validHumanoidLengths =
                validHierarchy &&
                (neckLen >= 12.0f && neckLen <= 34.0f) &&
                (headLen >= 3.5f  && headLen <= 14.0f);

            const bool wantSolve = inScope && validHumanoidLengths;

            // ----------------------------------------------------------------
            // RESTORATION / STANDBY PATH (Executed BEFORE any length-guard exit!)
            // Only touches scene nodes if slot.hasWritten == true; zero overhead when already clean.
            // ----------------------------------------------------------------
            if (!wantSolve) {
                if (slot.hasWritten) {
                    bool restoredSp2Tree  = false;
                    bool restoredNeckTree = false;

                    if (sp2RotFromPlugin)     { sp2Node->local.rotate      = base.sp2Rot;     restoredSp2Tree = true; }
                    if (sp2TransFromPlugin)   { sp2Node->local.translate   = base.sp2Trans;   restoredSp2Tree = true; }
                    if (lClavRotFromPlugin)   { lClavNode->local.rotate    = base.lClavRot;   restoredSp2Tree = true; }
                    if (lClavTransFromPlugin) { lClavNode->local.translate = base.lClavTrans; restoredSp2Tree = true; }
                    if (rClavRotFromPlugin)   { rClavNode->local.rotate    = base.rClavRot;   restoredSp2Tree = true; }
                    if (rClavTransFromPlugin) { rClavNode->local.translate = base.rClavTrans; restoredSp2Tree = true; }

                    if (neckRotFromPlugin)    { neckNode->local.rotate     = base.neckRot;    restoredNeckTree = true; }
                    if (headRotFromPlugin)    { headNode->local.rotate     = base.headRot;    restoredNeckTree = true; }
                    if (headTransFromPlugin)  { headNode->local.translate  = base.headTrans;  restoredNeckTree = true; }

                    if ((restoredSp2Tree || neckRotFromPlugin) && !headRotFromPlugin) {
                        headNode->local.rotate = base.headRot;
                        restoredNeckTree = true;
                    }

                    if (restoredSp2Tree) {
                        Engine::NiUpdateData ud{ 0.0f, 1 };
                        sp2Node->UpdateDownwardPass(ud, 0);
                    } else if (restoredNeckTree) {
                        Engine::NiUpdateData ud{ 0.0f, 1 };
                        neckNode->UpdateDownwardPass(ud, 0);
                    }

                    slot.hasWritten = false;
                    slot.ClearWroteFlags();
                    markHandleInactive = true;
                }

                if (isPlayer) {
                    emitTelemetry    = true;
                    telOut           = Telemetry{};
                    telOut.active    = false;
                    telOut.headScale = s_h;
                }
            } else {
                // Check idempotent paused-frame cache hit (all live bones match last solved output & settings unchanged)
                const bool allMatchLastSolved =
                    slot.hasWritten &&
                    !forceReapply &&
                    slot.appliedGen == curGen &&
                    std::fabs(s_h - slot.appliedHeadScale) <= 1e-4f &&
                    NearEqual(sp2Node->local.rotate,     slot.written.sp2Rot,    kRotMatchEps) &&
                    NearEqual(sp2Node->local.translate,  slot.written.sp2Trans,  kTransMatchEps) &&
                    NearEqual(neckNode->local.rotate,    slot.written.neckRot,   kRotMatchEps) &&
                    NearEqual(neckNode->local.translate, slot.written.neckTrans, kTransMatchEps) &&
                    NearEqual(headNode->local.rotate,    slot.written.headRot,   kRotMatchEps) &&
                    NearEqual(headNode->local.translate, slot.written.headTrans, kTransMatchEps) &&
                    (!slot.wroteLClav || (lClavRotFromPlugin && lClavTransFromPlugin)) &&
                    (!slot.wroteRClav || (rClavRotFromPlugin && rClavTransFromPlugin));

                if (!allMatchLastSolved) {
                    static const Engine::NiMatrix3 R_sp2_rest   = MakeSpine2RestMatrix();
                    static const Engine::NiMatrix3 R_sp2_rest_T = R_sp2_rest.Transpose();
                    static const Engine::NiMatrix3 R_n_rest     = MakeNeckRestMatrix();
                    static const Engine::NiMatrix3 R_n_rest_T   = R_n_rest.Transpose();
                    static const Engine::NiMatrix3 R_h_rest     = MakeHeadRestMatrix();

                    constexpr float kRadToDeg = 57.2957795f;
                    constexpr float kDegToRad = 0.0174532925f;

                    // Exact original Head orientation in Spine1 space (preserved across all 3D axes)
                    const Engine::NiMatrix3 R_head_in_sp1 =
                        base.sp2Rot * cmeSp2.rot * base.neckRot * cmeNeck.rot * base.headRot;

                    PoseSnapshot outPose = base;
                    float sp2ArchDeg   = 0.0f;
                    bool  wroteSp2Now   = false;
                    bool  wroteLClavNow = false;
                    bool  wroteRClavNow = false;

                    // Preliminary total Head rotation in current Spine2 space
                    const Engine::NiMatrix3 R_bind_in_sp2     = cmeSp2.rot * R_n_rest * cmeNeck.rot * R_h_rest;
                    const Engine::NiMatrix3 R_tot_in_sp2_orig = cmeSp2.rot * base.neckRot * cmeNeck.rot * base.headRot;
                    const Engine::NiMatrix3 dR_tot_orig       = R_bind_in_sp2.Transpose() * R_tot_in_sp2_orig;
                    const float prelimBwdDeg =
                        std::asin(std::clamp(std::max(0.0f, -dR_tot_orig.entry[1][2]), 0.0f, 1.0f)) * kRadToDeg;

                    if (prelimBwdDeg > 8.0f && cfg.spine2Coupling > 1e-4f && cfg.spine2MaxAngle > 0.1f) {
                        const float excessDeg = prelimBwdDeg - 8.0f;
                        const float ramp      = std::clamp(excessDeg / 15.0f, 0.0f, 1.0f);
                        sp2ArchDeg = std::min(cfg.spine2MaxAngle,
                                              (cfg.spine2Coupling * cfg.strength) * excessDeg * (ramp * (2.0f - ramp)));

                        if (sp2ArchDeg > 1e-5f) {
                            wroteSp2Now = true;
                            const float archRad = -sp2ArchDeg * kDegToRad;
                            outPose.sp2Rot =
                                (R_sp2_rest * MakeRotX(archRad) * (R_sp2_rest_T * base.sp2Rot)).Orthonormalized();
                            const Engine::NiPoint3 vT3{ 0.0f, 0.0f, 12.0f };
                            outPose.sp2Trans =
                                base.sp2Trans + ((base.sp2Rot * vT3) - (outPose.sp2Rot * vT3)) * s_sp2;

                            if (cfg.armPreserve > 1e-3f) {
                                const float partRad = -(sp2ArchDeg * (1.0f - cfg.armPreserve)) * kDegToRad;
                                const Engine::NiMatrix3 R_sp2_part =
                                    (R_sp2_rest * MakeRotX(partRad) * (R_sp2_rest_T * base.sp2Rot)).Orthonormalized();
                                const Engine::NiPoint3 T_sp2_part =
                                    base.sp2Trans + ((base.sp2Rot * vT3) - (R_sp2_part * vT3)) * s_sp2;
                                if (lClavNode && base.hasLClav) {
                                    wroteLClavNow = PreserveClavicle(
                                        sp2Node, lClavNode, s_sp2, R_sp2_part, T_sp2_part,
                                        outPose.sp2Rot, outPose.sp2Trans,
                                        base.lClavRot, base.lClavTrans,
                                        outPose.lClavRot, outPose.lClavTrans);
                                }
                                if (rClavNode && base.hasRClav) {
                                    wroteRClavNow = PreserveClavicle(
                                        sp2Node, rClavNode, s_sp2, R_sp2_part, T_sp2_part,
                                        outPose.sp2Rot, outPose.sp2Trans,
                                        base.rClavRot, base.rClavTrans,
                                        outPose.rClavRot, outPose.rClavTrans);
                                }
                            }
                        }
                    }

                    // ========================================================
                    // UNIFIED SPINE2-SPACE 3D SOLVER
                    // Guarantees:
                    //   1) P_out(strength = 0) == P_orig (continuous, zero step jump)
                    //   2) ||P_out - P_orig|| <= fMaxRetraction (strictly bounded in Spine2 & Spine1 space)
                    //   3) Standing rest & pure horizontal yaw -> exact (0, 0, 0) displacement
                    // ========================================================
                    const Engine::NiMatrix3 R_total_sp2 = outPose.sp2Rot.Transpose() * R_head_in_sp1;
                    const Engine::NiMatrix3 dR_total    = R_bind_in_sp2.Transpose() * R_total_sp2;

                    const float ux = std::clamp(dR_total.entry[0][2], -1.0f, 1.0f);
                    const float uy = std::clamp(dR_total.entry[1][2], -1.0f, 1.0f);
                    const float uz = std::clamp(dR_total.entry[2][2], -1.0f, 1.0f);

                    // 1. Omnidirectional 3D Neck-Axis Alignment (scaled by strength for C0 continuity, plus unit target)
                    float neckSwingDampedDeg = 0.0f;
                    const float effAlign  = std::clamp(cfg.sCurveDamping * cfg.strength, 0.0f, 0.90f);
                    const float unitAlign = std::clamp(cfg.sCurveDamping, 0.0f, 0.90f);

                    const Engine::NiMatrix3 R_n_new =
                        ComputeAlignedNeckRot(base.neckRot, R_n_rest, R_n_rest_T, ux, uy, effAlign, &neckSwingDampedDeg);
                    const Engine::NiMatrix3 R_n_unit =
                        ComputeAlignedNeckRot(base.neckRot, R_n_rest, R_n_rest_T, ux, uy, unitAlign, nullptr);

                    // 2. True original Head position P_orig_sp2 vs unit-strength solved reference P_ref_unit_sp2
                    const Engine::NiPoint3 P_neck_sp2 =
                        cmeSp2.trans + (cmeSp2.rot * base.neckTrans) * cmeSp2.scale;
                    const float sNeckChain = cmeSp2.scale * s_n;
                    const float chainScale = sNeckChain * cmeNeck.scale;

                    const Engine::NiPoint3 P_orig_sp2 =
                        P_neck_sp2 +
                        ((cmeSp2.rot * base.neckRot) * cmeNeck.trans) * sNeckChain +
                        ((cmeSp2.rot * base.neckRot * cmeNeck.rot) * base.headTrans) * chainScale;

                    const Engine::NiPoint3 P_ref_unit_sp2 =
                        P_neck_sp2 +
                        ((cmeSp2.rot * R_n_unit) * cmeNeck.trans) * sNeckChain +
                        ((cmeSp2.rot * R_n_rest * cmeNeck.rot) * base.headTrans) * chainScale;

                    // 3. Unit-strength 3-axis decoupled C1 ball-joint offset in Head-bind frame
                    const float tDown  = std::clamp((0.20f - uy) / 0.20f, 0.0f, 1.0f);
                    const float herm   = tDown * tDown * (3.0f - 2.0f * tDown);
                    const float wPitch = cfg.downPitchWeight + (1.0f - cfg.downPitchWeight) * herm;

                    const float scaleBoost = 1.0f + cfg.headScaleComp * std::max(0.0f, s_h - 1.0f);
                    const float L_eff      = headLen * scaleBoost * chainScale;

                    Engine::NiPoint3 deltaBindUnit{
                        ux * (cfg.lateralRatio * L_eff * wPitch),
                        uy * (cfg.dorsalRatio  * L_eff * wPitch),
                        (uz - 1.0f) * (cfg.c1PivotRatio * L_eff * wPitch)
                    };

                    const float bwdDeg = std::asin(std::min(1.0f, std::max(0.0f, -uy))) * kRadToDeg;
                    if (bwdDeg > 10.0f && cfg.extensionCompress > 1e-4f) {
                        const float tExt = std::clamp((bwdDeg - 10.0f) / 48.0f, 0.0f, 1.0f);
                        const float sExt = tExt * tExt * (3.0f - 2.0f * tExt);
                        deltaBindUnit.z -= cfg.extensionCompress * scaleBoost * chainScale * sExt;
                    }

                    // Clavicle depression linkage: smoothstep gate vanishes to exact 0.0 at tiltSin == 0 (rest pose)
                    float clavDropUnits = 0.0f;
                    const float tiltSin = std::sqrt(std::min(1.0f, ux * ux + uy * uy));
                    if (cfg.clavicleDropComp > 1e-4f) {
                        float dropSum = 0.0f;
                        int   clavCnt = 0;
                        if (base.hasLClav) {
                            dropSum += std::max(0.0f, -0.301f - base.lClavRot.entry[2][2]) * 14.04f;
                            ++clavCnt;
                        }
                        if (base.hasRClav) {
                            dropSum += std::max(0.0f, -0.301f - base.rClavRot.entry[2][2]) * 14.04f;
                            ++clavCnt;
                        }
                        if (clavCnt > 0) {
                            clavDropUnits = dropSum / static_cast<float>(clavCnt);
                            const float gateRaw = std::clamp(tiltSin * 2.0f, 0.0f, 1.0f);
                            const float gate    = gateRaw * gateRaw * (3.0f - 2.0f * gateRaw);
                            deltaBindUnit.z -= cfg.clavicleDropComp * clavDropUnits * chainScale * gate;
                        }
                    }

                    const Engine::NiPoint3 P_solved_unit_sp2 = P_ref_unit_sp2 + (R_bind_in_sp2 * deltaBindUnit);

                    // 4. Unified strength interpolation & hard maxRetraction clamp on total displacement (P_solved - P_orig)
                    Engine::NiPoint3 totalDeltaSp2 = (P_solved_unit_sp2 - P_orig_sp2) * cfg.strength;
                    const float maxRetScaled = cfg.maxRetraction * chainScale;
                    const float magSp2 = totalDeltaSp2.Length();
                    if (magSp2 > maxRetScaled && magSp2 > 1e-6f) {
                        totalDeltaSp2 = totalDeltaSp2 * (maxRetScaled / magSp2);
                    }

                    Engine::NiPoint3 P_head_target_sp2 = P_orig_sp2 + totalDeltaSp2;

                    // When Spine2 coupling also arched Spine2, enforce total displacement cap in Spine1/character space too
                    if (wroteSp2Now) {
                        const Engine::NiPoint3 P_orig_sp1   = base.sp2Trans    + (base.sp2Rot    * P_orig_sp2)        * s_sp2;
                        const Engine::NiPoint3 P_target_sp1 = outPose.sp2Trans + (outPose.sp2Rot * P_head_target_sp2) * s_sp2;
                        Engine::NiPoint3 deltaSp1 = P_target_sp1 - P_orig_sp1;
                        const float maxRetSp1 = maxRetScaled * s_sp2;
                        const float magSp1 = deltaSp1.Length();
                        if (magSp1 > maxRetSp1 && magSp1 > 1e-6f) {
                            deltaSp1 = deltaSp1 * (maxRetSp1 / magSp1);
                            const Engine::NiPoint3 P_clamped_sp1 = P_orig_sp1 + deltaSp1;
                            P_head_target_sp2 =
                                (outPose.sp2Rot.Transpose() * (P_clamped_sp1 - outPose.sp2Trans)) * (1.0f / s_sp2);
                        }
                    }

                    // 5. Inverse kinematics for exact Head local rotation & translation
                    const Engine::NiMatrix3 R_cme2_Rn = cmeSp2.rot * R_n_new;
                    const Engine::NiMatrix3 R_h_new =
                        (cmeNeck.rot.Transpose() * R_cme2_Rn.Transpose() * R_total_sp2).Orthonormalized();

                    const Engine::NiPoint3 vecInNeck =
                        (R_cme2_Rn.Transpose() * (P_head_target_sp2 - P_neck_sp2)) * (1.0f / std::max(0.1f, sNeckChain));
                    const Engine::NiPoint3 T_h_new =
                        (cmeNeck.rot.Transpose() * (vecInNeck - cmeNeck.trans)) * (1.0f / std::max(0.1f, cmeNeck.scale));

                    if (outPose.sp2Rot.IsFinite() && outPose.sp2Trans.IsFinite() &&
                        R_n_new.IsFinite()        && R_h_new.IsFinite()          && T_h_new.IsFinite()) {
                        outPose.neckRot   = R_n_new;
                        outPose.headRot   = R_h_new;
                        outPose.headTrans = T_h_new;

                        const bool wroteNeckRotNow   = !NearEqual(outPose.neckRot,   base.neckRot,   1e-6f);
                        const bool wroteHeadRotNow   = !NearEqual(outPose.headRot,   base.headRot,   1e-6f);
                        const bool wroteHeadTransNow = !NearEqual(outPose.headTrans, base.headTrans, 1e-6f);

                        bool needSp2Pass  = false;
                        bool needNeckPass = false;

                        if (wroteSp2Now) {
                            sp2Node->local.rotate    = outPose.sp2Rot;
                            sp2Node->local.translate = outPose.sp2Trans;
                            needSp2Pass = true;
                        } else if (slot.wroteSp2) {
                            if (sp2RotFromPlugin)   { sp2Node->local.rotate    = base.sp2Rot;   needSp2Pass = true; }
                            if (sp2TransFromPlugin) { sp2Node->local.translate = base.sp2Trans; needSp2Pass = true; }
                        }

                        if (wroteLClavNow && outPose.lClavRot.IsFinite() && outPose.lClavTrans.IsFinite()) {
                            lClavNode->local.rotate    = outPose.lClavRot;
                            lClavNode->local.translate = outPose.lClavTrans;
                            needSp2Pass = true;
                        } else if (slot.wroteLClav) {
                            if (lClavRotFromPlugin)   { lClavNode->local.rotate    = base.lClavRot;   needSp2Pass = true; }
                            if (lClavTransFromPlugin) { lClavNode->local.translate = base.lClavTrans; needSp2Pass = true; }
                        }

                        if (wroteRClavNow && outPose.rClavRot.IsFinite() && outPose.rClavTrans.IsFinite()) {
                            rClavNode->local.rotate    = outPose.rClavRot;
                            rClavNode->local.translate = outPose.rClavTrans;
                            needSp2Pass = true;
                        } else if (slot.wroteRClav) {
                            if (rClavRotFromPlugin)   { rClavNode->local.rotate    = base.rClavRot;   needSp2Pass = true; }
                            if (rClavTransFromPlugin) { rClavNode->local.translate = base.rClavTrans; needSp2Pass = true; }
                        }

                        if (wroteNeckRotNow || wroteHeadRotNow || wroteHeadTransNow ||
                            slot.wroteNeckRot || slot.wroteHeadRot || slot.wroteHeadTrans) {
                            neckNode->local.rotate    = outPose.neckRot;
                            headNode->local.rotate    = outPose.headRot;
                            headNode->local.translate = outPose.headTrans;
                            needNeckPass = true;
                        }

                        if (needSp2Pass) {
                            Engine::NiUpdateData updateData{ 0.0f, 1 };
                            sp2Node->UpdateDownwardPass(updateData, 0);
                        } else if (needNeckPass) {
                            Engine::NiUpdateData updateData{ 0.0f, 1 };
                            neckNode->UpdateDownwardPass(updateData, 0);
                        }

                        // Record exact live values & per-bone write flags in the same lock scope
                        slot.written           = outPose;
                        slot.written.sp2Rot    = sp2Node->local.rotate;
                        slot.written.sp2Trans  = sp2Node->local.translate;
                        slot.written.neckRot   = neckNode->local.rotate;
                        slot.written.neckTrans = neckNode->local.translate;
                        slot.written.headRot   = headNode->local.rotate;
                        slot.written.headTrans = headNode->local.translate;
                        if (hasValidLClav) {
                            slot.written.lClavRot   = lClavNode->local.rotate;
                            slot.written.lClavTrans = lClavNode->local.translate;
                        }
                        if (hasValidRClav) {
                            slot.written.rClavRot   = rClavNode->local.rotate;
                            slot.written.rClavTrans = rClavNode->local.translate;
                        }

                        slot.wroteSp2         = wroteSp2Now;
                        slot.wroteLClav       = wroteLClavNow;
                        slot.wroteRClav       = wroteRClavNow;
                        slot.wroteNeckRot     = wroteNeckRotNow;
                        slot.wroteHeadRot     = wroteHeadRotNow;
                        slot.wroteHeadTrans   = wroteHeadTransNow;
                        slot.hasWritten       = slot.wroteSp2 || slot.wroteLClav || slot.wroteRClav ||
                                                slot.wroteNeckRot || slot.wroteHeadRot || slot.wroteHeadTrans;
                        slot.appliedGen       = curGen;
                        slot.appliedHeadScale = s_h;

                        if (slot.hasWritten) {
                            markHandleActive = true;
                        } else {
                            markHandleInactive = true;
                        }

                        if (isPlayer) {
                            const Engine::NiPoint3 appliedDeltaBind =
                                R_bind_in_sp2.Transpose() * (P_head_target_sp2 - P_orig_sp2);
                            emitTelemetry             = true;
                            telOut.active             = true;
                            telOut.spine2ArchDeg      = sp2ArchDeg;
                            telOut.totalTiltDeg       = std::asin(tiltSin) * kRadToDeg;
                            telOut.backwardPitchDeg   = bwdDeg;
                            telOut.lateralTiltDeg     = std::asin(std::clamp(ux, -1.0f, 1.0f)) * kRadToDeg;
                            telOut.neckSwingDampedDeg = neckSwingDampedDeg;
                            telOut.clavicleDropUnits  = clavDropUnits;
                            telOut.headScale          = s_h;
                            telOut.deltaX             = appliedDeltaBind.x;
                            telOut.deltaY             = appliedDeltaBind.y;
                            telOut.deltaZ             = appliedDeltaBind.z;
                        }
                    }
                }
            }
        } // shard.lock released here before touching any other lock

        if (actorHandle != Engine::kInvalidRefHandle) {
            if (markHandleActive) {
                AddActiveHandle(actorHandle);
            } else if (markHandleInactive) {
                RemoveActiveHandle(actorHandle);
            }
        }

        if (emitTelemetry) {
            UpdateTelemetry(telOut);
        }
    }

private:
    struct ScopedSRWExclusive {
        SRWLOCK& lk;
        explicit ScopedSRWExclusive(SRWLOCK& l) noexcept : lk(l) { AcquireSRWLockExclusive(&lk); }
        ~ScopedSRWExclusive() noexcept { ReleaseSRWLockExclusive(&lk); }
        ScopedSRWExclusive(const ScopedSRWExclusive&) = delete;
        ScopedSRWExclusive& operator=(const ScopedSRWExclusive&) = delete;
    };

    NeckSolver() {
        InitializeSRWLock(&telemetryLock_);
        InitializeSRWLock(&activeHandlesLock_);
        for (auto& s : shards_) {
            InitializeSRWLock(&s.lock);
        }
    }

    static float SafeScale(float s) noexcept {
        return (std::isfinite(s) && s > 0.1f) ? s : 1.0f;
    }

    static Engine::NiMatrix3 MakeRotX(float rad) noexcept {
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        Engine::NiMatrix3 m{};
        m.entry[0][0] = 1.0f; m.entry[0][1] = 0.0f; m.entry[0][2] = 0.0f;
        m.entry[1][0] = 0.0f; m.entry[1][1] = c;    m.entry[1][2] = s;
        m.entry[2][0] = 0.0f; m.entry[2][1] = -s;   m.entry[2][2] = c;
        return m;
    }

    static Engine::NiMatrix3 MakeAxisAngle(const Engine::NiPoint3& ax, float rad) noexcept {
        const float c   = std::cos(rad);
        const float s   = std::sin(rad);
        const float omc = 1.0f - c;
        Engine::NiMatrix3 m{};
        m.entry[0][0] = c + ax.x * ax.x * omc;
        m.entry[0][1] = ax.x * ax.y * omc - ax.z * s;
        m.entry[0][2] = ax.x * ax.z * omc + ax.y * s;
        m.entry[1][0] = ax.y * ax.x * omc + ax.z * s;
        m.entry[1][1] = c + ax.y * ax.y * omc;
        m.entry[1][2] = ax.y * ax.z * omc - ax.x * s;
        m.entry[2][0] = ax.z * ax.x * omc - ax.y * s;
        m.entry[2][1] = ax.z * ax.y * omc + ax.x * s;
        m.entry[2][2] = c + ax.z * ax.z * omc;
        return m;
    }

    static Engine::NiMatrix3 ComputeAlignedNeckRot(const Engine::NiMatrix3& baseNeckRot,
                                                   const Engine::NiMatrix3& R_n_rest,
                                                   const Engine::NiMatrix3& R_n_rest_T,
                                                   float ux,
                                                   float uy,
                                                   float alignWeight,
                                                   float* outSwingDeg) noexcept {
        if (outSwingDeg) *outSwingDeg = 0.0f;
        if (alignWeight <= 1e-6f) {
            return baseNeckRot;
        }

        constexpr float kRadToDeg = 57.2957795f;
        const Engine::NiMatrix3 dR_n = R_n_rest_T * baseNeckRot;
        const Engine::NiPoint3  zCur{ dR_n.entry[0][2], dR_n.entry[1][2], dR_n.entry[2][2] };
        const float             zIdealZ = std::sqrt(std::max(0.01f, 1.0f - 0.16f * (ux * ux + uy * uy)));
        const Engine::NiPoint3  zIdeal{ 0.40f * ux, 0.40f * uy, zIdealZ };

        Engine::NiPoint3 zGoal = zCur * (1.0f - alignWeight) + zIdeal * alignWeight;
        const float gn = zGoal.Length();
        if (gn <= 1e-5f) {
            return baseNeckRot;
        }
        zGoal = zGoal * (1.0f / gn);

        const Engine::NiPoint3 axis = zCur.Cross(zGoal);
        const float sa = axis.Length();
        const float ca = std::clamp(zCur.Dot(zGoal), -1.0f, 1.0f);
        if (sa <= 1e-6f) {
            return baseNeckRot;
        }

        const float ang = std::atan2(sa, ca);
        if (outSwingDeg) *outSwingDeg = ang * kRadToDeg;
        const Engine::NiPoint3  ax   = axis * (1.0f / sa);
        const Engine::NiMatrix3 R_sw = MakeAxisAngle(ax, ang);
        return (R_n_rest * R_sw * dR_n).Orthonormalized();
    }

    struct ChainTransform {
        Engine::NiMatrix3 rot{ Engine::NiMatrix3::Identity() };
        Engine::NiPoint3  trans{ 0.0f, 0.0f, 0.0f };
        float             scale{ 1.0f };
    };

    static constexpr int kMaxIntermediateBoneDepth = 16;

    // Traverses intermediate auxiliary nodes (e.g. CME Spine2, CME Neck, OStim/XPMSSE edit bones) up to 16 levels.
    // Returns false instead of silently returning identity if `ancestor` is not reached!
    static bool TryGetChainBetween(Engine::NiAVObject* ancestor,
                                   Engine::NiAVObject* child,
                                   ChainTransform& outChain) noexcept {
        outChain = ChainTransform{};
        if (!ancestor || !child || ancestor == child) return false;

        Engine::NiAVObject* chain[kMaxIntermediateBoneDepth]{};
        int depth = 0;
        Engine::NiAVObject* cur = child->parent;
        while (cur && cur != ancestor && depth < kMaxIntermediateBoneDepth) {
            // Cycle guard against corrupt scene graphs
            for (int k = 0; k < depth; ++k) {
                if (chain[k] == cur) return false;
            }
            chain[depth++] = cur;
            cur = cur->parent;
        }
        if (cur != ancestor) {
            return false;
        }

        ChainTransform acc{};
        for (int i = depth - 1; i >= 0; --i) {
            Engine::NiAVObject* n = chain[i];
            if (!n->local.rotate.IsFinite() || !n->local.translate.IsFinite()) {
                return false;
            }
            const float ns = SafeScale(n->local.scale);
            acc.trans = acc.trans + (acc.rot * n->local.translate) * acc.scale;
            acc.rot   = acc.rot * n->local.rotate;
            acc.scale = acc.scale * ns;
        }
        outChain = acc;
        return true;
    }

    static bool PreserveClavicle(Engine::NiAVObject* sp2Node,
                                 Engine::NiAVObject* clavNode,
                                 float s_sp2,
                                 const Engine::NiMatrix3& R_sp2_part,
                                 const Engine::NiPoint3&  T_sp2_part,
                                 const Engine::NiMatrix3& R_sp2_new,
                                 const Engine::NiPoint3&  T_sp2_new,
                                 const Engine::NiMatrix3& baseClavRot,
                                 const Engine::NiPoint3&  baseClavTrans,
                                 Engine::NiMatrix3& outClavRot,
                                 Engine::NiPoint3&  outClavTrans) noexcept {
        ChainTransform mid{};
        if (!TryGetChainBetween(sp2Node, clavNode, mid)) {
            return false;
        }
        const float sParentTotal = std::max(0.1f, s_sp2 * mid.scale);

        const Engine::NiMatrix3 R_parent_part = R_sp2_part * mid.rot;
        const Engine::NiPoint3  P_parent_part = T_sp2_part + (R_sp2_part * mid.trans) * s_sp2;

        const Engine::NiMatrix3 R_parent_new  = R_sp2_new * mid.rot;
        const Engine::NiPoint3  P_parent_new  = T_sp2_new + (R_sp2_new * mid.trans) * s_sp2;

        const Engine::NiMatrix3 R_target_sp1 = R_parent_part * baseClavRot;
        const Engine::NiPoint3  P_target_sp1 = P_parent_part + (R_parent_part * baseClavTrans) * sParentTotal;

        const Engine::NiMatrix3 R_parent_new_T = R_parent_new.Transpose();
        outClavRot   = (R_parent_new_T * R_target_sp1).Orthonormalized();
        outClavTrans = (R_parent_new_T * (P_target_sp1 - P_parent_new)) * (1.0f / sParentTotal);
        return outClavRot.IsFinite() && outClavTrans.IsFinite();
    }

    static Engine::NiMatrix3 MakeSpine2RestMatrix() noexcept {
        Engine::NiMatrix3 m{};
        m.entry[0][0] = 1.0000f; m.entry[0][1] =  0.0000f; m.entry[0][2] = 0.0000f;
        m.entry[1][0] = 0.0000f; m.entry[1][1] =  0.9710f; m.entry[1][2] = 0.2390f;
        m.entry[2][0] = 0.0000f; m.entry[2][1] = -0.2390f; m.entry[2][2] = 0.9710f;
        return m.Orthonormalized();
    }

    static Engine::NiMatrix3 MakeNeckRestMatrix() noexcept {
        Engine::NiMatrix3 m{};
        m.entry[0][0] =  1.0000f; m.entry[0][1] =  0.0110f; m.entry[0][2] =  0.0000f;
        m.entry[1][0] = -0.0110f; m.entry[1][1] =  0.9981f; m.entry[1][2] =  0.0580f;
        m.entry[2][0] =  0.0006f; m.entry[2][1] = -0.0580f; m.entry[2][2] =  0.9983f;
        return m.Orthonormalized();
    }

    static Engine::NiMatrix3 MakeHeadRestMatrix() noexcept {
        Engine::NiMatrix3 m{};
        m.entry[0][0] =  1.0000f; m.entry[0][1] =  0.0000f; m.entry[0][2] =  0.0010f;
        m.entry[1][0] =  0.0000f; m.entry[1][1] =  0.9818f; m.entry[1][2] = -0.1900f;
        m.entry[2][0] = -0.0010f; m.entry[2][1] =  0.1900f; m.entry[2][2] =  0.9818f;
        return m.Orthonormalized();
    }

    static bool NearEqual(const Engine::NiPoint3& a, const Engine::NiPoint3& b, float eps) noexcept {
        return std::fabs(a.x - b.x) <= eps &&
               std::fabs(a.y - b.y) <= eps &&
               std::fabs(a.z - b.z) <= eps;
    }

    static bool NearEqual(const Engine::NiMatrix3& a, const Engine::NiMatrix3& b, float eps) noexcept {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                if (std::fabs(a.entry[r][c] - b.entry[r][c]) > eps)
                    return false;
        return true;
    }

    struct PoseSnapshot {
        Engine::NiMatrix3 sp2Rot{};
        Engine::NiPoint3  sp2Trans{};
        Engine::NiMatrix3 neckRot{};
        Engine::NiPoint3  neckTrans{};
        Engine::NiMatrix3 headRot{};
        Engine::NiPoint3  headTrans{};
        bool              hasLClav{ false };
        Engine::NiMatrix3 lClavRot{};
        Engine::NiPoint3  lClavTrans{};
        bool              hasRClav{ false };
        Engine::NiMatrix3 rClavRot{};
        Engine::NiPoint3  rClavTrans{};
    };

    struct NodeCacheSlot {
        Engine::RefHandle   actorHandle{ Engine::kInvalidRefHandle };
        Engine::NiAVObject* headPtr{ nullptr };
        Engine::NiAVObject* sp2Ptr{ nullptr };
        Engine::NiAVObject* neckPtr{ nullptr };
        std::uint64_t       lastTouch{ 0 };
        std::uint64_t       appliedGen{ 0 };
        float               appliedHeadScale{ 1.0f };
        bool                hasBase{ false };
        bool                hasWritten{ false };
        bool                wroteSp2{ false };
        bool                wroteLClav{ false };
        bool                wroteRClav{ false };
        bool                wroteNeckRot{ false };
        bool                wroteHeadRot{ false };
        bool                wroteHeadTrans{ false };
        PoseSnapshot        base{};
        PoseSnapshot        written{};

        void ClearWroteFlags() noexcept {
            wroteSp2       = false;
            wroteLClav     = false;
            wroteRClav     = false;
            wroteNeckRot   = false;
            wroteHeadRot   = false;
            wroteHeadTrans = false;
        }
    };

    struct Shard {
        static constexpr std::size_t kSlotsPerShard = 32;
        SRWLOCK                                   lock{};
        std::uint64_t                             clock{ 0 };
        std::array<NodeCacheSlot, kSlotsPerShard> slots{};

        NodeCacheSlot& FindOrAlloc(Engine::RefHandle actorHandle,
                                   Engine::NiAVObject* headPtr,
                                   std::uint64_t now) noexcept {
            std::size_t   emptyIdx = kSlotsPerShard;
            std::size_t   lruIdx   = 0;
            std::uint64_t minTouch = UINT64_MAX;

            for (std::size_t i = 0; i < kSlotsPerShard; ++i) {
                if (slots[i].headPtr == headPtr && slots[i].actorHandle == actorHandle) {
                    slots[i].lastTouch = now;
                    return slots[i];
                }
                if (slots[i].headPtr == nullptr) {
                    if (emptyIdx == kSlotsPerShard) {
                        emptyIdx = i;
                    }
                } else if (slots[i].lastTouch < minTouch) {
                    minTouch = slots[i].lastTouch;
                    lruIdx   = i;
                }
            }

            const std::size_t targetIdx = (emptyIdx < kSlotsPerShard) ? emptyIdx : lruIdx;
            slots[targetIdx]             = NodeCacheSlot{};
            slots[targetIdx].actorHandle = actorHandle;
            slots[targetIdx].headPtr     = headPtr;
            slots[targetIdx].lastTouch   = now;
            return slots[targetIdx];
        }
    };

    static constexpr std::size_t kNumShards = 64;
    Shard& GetShard(const void* ptr) noexcept {
        const auto v = reinterpret_cast<std::uintptr_t>(ptr);
        const auto h = (v >> 6) ^ (v >> 15) ^ (v >> 23);
        return shards_[h & (kNumShards - 1)];
    }

    void AddActiveHandle(Engine::RefHandle handle) {
        if (handle == Engine::kInvalidRefHandle) return;
        AcquireSRWLockExclusive(&activeHandlesLock_);
        bool exists = false;
        for (const Engine::RefHandle h : activeHandles_) {
            if (h == handle) {
                exists = true;
                break;
            }
        }
        if (!exists && activeHandles_.size() < 2048) {
            activeHandles_.push_back(handle);
        }
        ReleaseSRWLockExclusive(&activeHandlesLock_);
    }

    void RemoveActiveHandle(Engine::RefHandle handle) noexcept {
        if (handle == Engine::kInvalidRefHandle) return;
        AcquireSRWLockExclusive(&activeHandlesLock_);
        for (std::size_t i = 0; i < activeHandles_.size(); ++i) {
            if (activeHandles_[i] == handle) {
                activeHandles_[i] = activeHandles_.back();
                activeHandles_.pop_back();
                break;
            }
        }
        ReleaseSRWLockExclusive(&activeHandlesLock_);
    }

    void ClearActiveHandles() noexcept {
        AcquireSRWLockExclusive(&activeHandlesLock_);
        activeHandles_.clear();
        ReleaseSRWLockExclusive(&activeHandlesLock_);
    }

    void UpdateTelemetry(const Telemetry& t) noexcept {
        AcquireSRWLockExclusive(&telemetryLock_);
        playerTelemetry_ = t;
        ReleaseSRWLockExclusive(&telemetryLock_);
    }

    BSFixedStringCtorFn bsFixedStringCtor_{ nullptr };
    IsInRagdollStateFn  isInRagdollState_{ nullptr };
    std::atomic<bool>   bonesInitInProgress_{ false };
    std::atomic<bool>   bonesInitialized_{ false };

    Engine::BSFixedString strSpine2_{};
    Engine::BSFixedString strNeck_{};
    Engine::BSFixedString strCmeNeck_{};
    Engine::BSFixedString strHead_{};
    Engine::BSFixedString strLClavicle_{};
    Engine::BSFixedString strRClavicle_{};

    std::atomic<Engine::RefHandle> playerHandle_{ Engine::kInvalidRefHandle };
    std::atomic<bool>              hasPlayerPos_{ false };
    std::atomic<float>             playerX_{ 0.0f };
    std::atomic<float>             playerY_{ 0.0f };
    std::atomic<float>             playerZ_{ 0.0f };
    std::atomic<std::uint64_t>     settingsGen_{ 1 };

    std::array<Shard, kNumShards> shards_{};

    mutable SRWLOCK                activeHandlesLock_{};
    std::vector<Engine::RefHandle> activeHandles_;

    mutable SRWLOCK telemetryLock_{};
    Telemetry       playerTelemetry_{};
};

} // namespace Solver
