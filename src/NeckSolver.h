#pragma once

#include "Engine.h"
#include "Settings.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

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

    void BindEngineFunctions(BSFixedStringCtorFn ctorFn, IsInRagdollStateFn ragdollFn) {
        bsFixedStringCtor_ = ctorFn;
        isInRagdollState_  = ragdollFn;
    }

    void InitBoneNames() {
        if (bonesInitialized_.load(std::memory_order_acquire) || !bsFixedStringCtor_) return;

        bsFixedStringCtor_(&strSpine2_,    "NPC Spine2 [Spn2]");
        bsFixedStringCtor_(&strNeck_,      "NPC Neck [Neck]");
        bsFixedStringCtor_(&strCmeNeck_,   "CME Neck [Neck]");
        bsFixedStringCtor_(&strHead_,      "NPC Head [Head]");
        bsFixedStringCtor_(&strLClavicle_, "NPC L Clavicle [LClv]");
        bsFixedStringCtor_(&strRClavicle_, "NPC R Clavicle [RClv]");

        bonesInitialized_.store(true, std::memory_order_release);
        Log::Logger::Get().Info("Interned skeleton BSFixedString bone names successfully.");
    }

    void NotifySettingsChanged() {
        settingsGen_.fetch_add(1, std::memory_order_relaxed);
    }

    void ClearCache() {
        playerActor_.store(nullptr, std::memory_order_relaxed);
        for (auto& shard : shards_) {
            AcquireSRWLockExclusive(&shard.lock);
            for (auto& slot : shard.slots) {
                slot = NodeCacheSlot{};
            }
            ReleaseSRWLockExclusive(&shard.lock);
        }
    }

    Telemetry GetPlayerTelemetry() const {
        Telemetry t;
        AcquireSRWLockShared(&telemetryLock_);
        t = playerTelemetry_;
        ReleaseSRWLockShared(&telemetryLock_);
        return t;
    }

    void ReapplyPlayerLive() {
        NotifySettingsChanged();
        Engine::Actor* player = playerActor_.load(std::memory_order_relaxed);
        if (player) {
            ProcessActor(player, true, true);
        }
    }

    void ProcessActor(Engine::Actor* actor, bool isPlayer, bool forceReapply = false) {
        if (!actor || !bonesInitialized_.load(std::memory_order_acquire)) return;

        if (isPlayer) {
            playerActor_.store(actor, std::memory_order_relaxed);
        }

        if (actor->IsDead(true)) return;
        if (isInRagdollState_ && isInRagdollState_(actor)) return;

        Engine::NiAVObject* root3d = actor->Get3D(false);
        if (!root3d) return;

        if (isPlayer) {
            const auto& wp = root3d->world.translate;
            if (wp.IsFinite()) {
                playerX_.store(wp.x, std::memory_order_relaxed);
                playerY_.store(wp.y, std::memory_order_relaxed);
                playerZ_.store(wp.z, std::memory_order_relaxed);
            }
        }

        const Config::SettingsData cfg = Config::SettingsManager::Get().Snapshot();

        if (!isPlayer) {
            if (!cfg.applyToNPCs) return;
            if (cfg.maxNpcDistance > 0.0f) {
                const float dx = root3d->world.translate.x - playerX_.load(std::memory_order_relaxed);
                const float dy = root3d->world.translate.y - playerY_.load(std::memory_order_relaxed);
                const float dz = root3d->world.translate.z - playerZ_.load(std::memory_order_relaxed);
                if ((dx * dx + dy * dy + dz * dz) > (cfg.maxNpcDistance * cfg.maxNpcDistance)) {
                    return;
                }
            }
        }

        Engine::NiAVObject* sp2Node  = root3d->GetObjectByName(strSpine2_);
        Engine::NiAVObject* neckNode = sp2Node ? sp2Node->GetObjectByName(strNeck_) : root3d->GetObjectByName(strNeck_);
        Engine::NiAVObject* headNode = neckNode ? neckNode->GetObjectByName(strHead_) : nullptr;
        if (!sp2Node || !neckNode || !headNode) return;

        if (!sp2Node->local.rotate.IsFinite()  || !sp2Node->local.translate.IsFinite()  ||
            !neckNode->local.rotate.IsFinite() || !neckNode->local.translate.IsFinite() ||
            !headNode->local.rotate.IsFinite() || !headNode->local.translate.IsFinite()) {
            return;
        }

        Engine::NiAVObject* lClavNode = sp2Node->GetObjectByName(strLClavicle_);
        Engine::NiAVObject* rClavNode = sp2Node->GetObjectByName(strRClavicle_);

        const std::uint64_t curGen = settingsGen_.load(std::memory_order_relaxed);

        Shard& shard = GetShard(headNode);
        PoseSnapshot base{};
        bool shouldSkip = false;

        {
            AcquireSRWLockExclusive(&shard.lock);
            NodeCacheSlot& slot = shard.FindOrAlloc(headNode, ++shard.clock);

            const bool sameAsWritten =
                slot.hasWritten &&
                slot.sp2Ptr == sp2Node &&
                slot.neckPtr == neckNode &&
                NearEqual(headNode->local.translate, slot.written.headTrans, 1.5e-3f) &&
                NearEqual(headNode->local.rotate,    slot.written.headRot,   1.5e-3f) &&
                NearEqual(neckNode->local.rotate,    slot.written.neckRot,   1.5e-3f) &&
                NearEqual(sp2Node->local.rotate,     slot.written.sp2Rot,    1.5e-3f) &&
                NearEqual(sp2Node->local.translate,  slot.written.sp2Trans,  1.5e-3f);

            if (sameAsWritten) {
                if (!forceReapply && slot.appliedGen == curGen) {
                    shouldSkip = true;
                } else {
                    base = slot.base;
                }
            } else {
                slot.sp2Ptr         = sp2Node;
                slot.neckPtr        = neckNode;
                slot.base.sp2Rot    = sp2Node->local.rotate;
                slot.base.sp2Trans  = sp2Node->local.translate;
                slot.base.neckRot   = neckNode->local.rotate;
                slot.base.neckTrans = neckNode->local.translate;
                slot.base.headRot   = headNode->local.rotate;
                slot.base.headTrans = headNode->local.translate;
                if (lClavNode && lClavNode->local.rotate.IsFinite() && lClavNode->local.translate.IsFinite()) {
                    slot.base.hasLClav   = true;
                    slot.base.lClavRot   = lClavNode->local.rotate;
                    slot.base.lClavTrans = lClavNode->local.translate;
                } else {
                    slot.base.hasLClav = false;
                }
                if (rClavNode && rClavNode->local.rotate.IsFinite() && rClavNode->local.translate.IsFinite()) {
                    slot.base.hasRClav   = true;
                    slot.base.rClavRot   = rClavNode->local.rotate;
                    slot.base.rClavTrans = rClavNode->local.translate;
                } else {
                    slot.base.hasRClav = false;
                }
                base = slot.base;
            }
            ReleaseSRWLockExclusive(&shard.lock);
        }

        if (shouldSkip) return;

        // Humanoid bone length guard
        const float neckLen = base.neckTrans.Length();
        const float headLen = base.headTrans.Length();
        if (neckLen < 12.0f || neckLen > 34.0f || headLen < 3.5f || headLen > 14.0f) {
            return;
        }

        const bool scopeEnabled =
            cfg.enabled &&
            cfg.strength > 1e-4f &&
            (isPlayer ? cfg.applyToPlayer : cfg.applyToNPCs) &&
            (!cfg.femaleOnly || actor->IsFemale());

        if (!scopeEnabled) {
            sp2Node->local.rotate     = base.sp2Rot;
            sp2Node->local.translate  = base.sp2Trans;
            neckNode->local.rotate    = base.neckRot;
            headNode->local.rotate    = base.headRot;
            headNode->local.translate = base.headTrans;
            if (lClavNode && base.hasLClav) {
                lClavNode->local.rotate    = base.lClavRot;
                lClavNode->local.translate = base.lClavTrans;
            }
            if (rClavNode && base.hasRClav) {
                rClavNode->local.rotate    = base.rClavRot;
                rClavNode->local.translate = base.rClavTrans;
            }
            Engine::NiUpdateData ud{ 0.0f, 1 };
            sp2Node->UpdateDownwardPass(ud, 0);

            RecordWritten(shard, headNode, sp2Node, neckNode, base, curGen);
            if (isPlayer) {
                Telemetry t{};
                t.active = false;
                t.headScale = headNode->local.scale;
                UpdateTelemetry(t);
            }
            return;
        }

        // Intermediate edit nodes: CME Spine2 (between Spine2 and Neck) & CME Neck (between Neck and Head)
        const ChainTransform cmeSp2  = GetChainBetween(sp2Node, neckNode);
        const ChainTransform cmeNeck = GetChainBetween(neckNode, headNode);

        const float s_sp2 = SafeScale(sp2Node->local.scale);
        const float s_n   = SafeScale(neckNode->local.scale);
        const float s_h   = SafeScale(headNode->local.scale);

        static const Engine::NiMatrix3 R_sp2_rest   = MakeSpine2RestMatrix();
        static const Engine::NiMatrix3 R_sp2_rest_T = R_sp2_rest.Transpose();
        static const Engine::NiMatrix3 R_n_rest     = MakeNeckRestMatrix();
        static const Engine::NiMatrix3 R_n_rest_T   = R_n_rest.Transpose();
        static const Engine::NiMatrix3 R_h_rest     = MakeHeadRestMatrix();

        constexpr float kRadToDeg = 57.2957795f;
        constexpr float kDegToRad = 0.0174532925f;

        // Exact original Head orientation in Spine1 space (100.000% preserved across all 3D axes!)
        const Engine::NiMatrix3 R_head_in_sp1 = base.sp2Rot * cmeSp2.rot * base.neckRot * cmeNeck.rot * base.headRot;

        // Optional Spine2 thoracic coupling (defaults to 0.00 = untouched Spine2 & Clavicles)
        PoseSnapshot outPose = base;
        float sp2ArchDeg = 0.0f;

        // Preliminary total Head rotation in current Spine2 space
        const Engine::NiMatrix3 R_bind_in_sp2 = cmeSp2.rot * R_n_rest * cmeNeck.rot * R_h_rest;
        const Engine::NiMatrix3 R_tot_in_sp2_orig = cmeSp2.rot * base.neckRot * cmeNeck.rot * base.headRot;
        const Engine::NiMatrix3 dR_tot_orig = R_bind_in_sp2.Transpose() * R_tot_in_sp2_orig;
        const float prelimBwdDeg = std::asin(std::clamp(std::max(0.0f, -dR_tot_orig.entry[1][2]), 0.0f, 1.0f)) * kRadToDeg;

        if (prelimBwdDeg > 8.0f && cfg.spine2Coupling > 1e-4f && cfg.spine2MaxAngle > 0.1f) {
            const float excessDeg = prelimBwdDeg - 8.0f;
            const float ramp = std::clamp(excessDeg / 15.0f, 0.0f, 1.0f);
            sp2ArchDeg = std::min(cfg.spine2MaxAngle, (cfg.spine2Coupling * cfg.strength) * excessDeg * (ramp * (2.0f - ramp)));

            const float archRad = -sp2ArchDeg * kDegToRad;
            outPose.sp2Rot = (R_sp2_rest * MakeRotX(archRad) * (R_sp2_rest_T * base.sp2Rot)).Orthonormalized();
            const Engine::NiPoint3 vT3{ 0.0f, 0.0f, 12.0f };
            outPose.sp2Trans = base.sp2Trans + ((base.sp2Rot * vT3) - (outPose.sp2Rot * vT3)) * s_sp2;

            if (cfg.armPreserve > 1e-3f) {
                const float partRad = -(sp2ArchDeg * (1.0f - cfg.armPreserve)) * kDegToRad;
                const Engine::NiMatrix3 R_sp2_part = (R_sp2_rest * MakeRotX(partRad) * (R_sp2_rest_T * base.sp2Rot)).Orthonormalized();
                const Engine::NiPoint3 T_sp2_part = base.sp2Trans + ((base.sp2Rot * vT3) - (R_sp2_part * vT3)) * s_sp2;
                if (lClavNode && base.hasLClav) {
                    PreserveClavicle(sp2Node, lClavNode, s_sp2, R_sp2_part, T_sp2_part, outPose.sp2Rot, outPose.sp2Trans,
                                     base.lClavRot, base.lClavTrans, outPose.lClavRot, outPose.lClavTrans);
                }
                if (rClavNode && base.hasRClav) {
                    PreserveClavicle(sp2Node, rClavNode, s_sp2, R_sp2_part, T_sp2_part, outPose.sp2Rot, outPose.sp2Trans,
                                     base.rClavRot, base.rClavTrans, outPose.rClavRot, outPose.rClavTrans);
                }
            }
        }

        // ====================================================================
        // UNIFIED SPINE2-SPACE 3D SOLVER (Eliminates BOTH Giraffe Stretch AND Sideways Crooked Neck!)
        // ====================================================================
        // True Head target orientation inside outPose.sp2Rot's Spine2 space:
        const Engine::NiMatrix3 R_total_sp2 = outPose.sp2Rot.Transpose() * R_head_in_sp1;
        // Total 3D Head rotation relative to Spine2 bind pose (captures Neck + Head + TDM Headtracking together!)
        const Engine::NiMatrix3 dR_total = R_bind_in_sp2.Transpose() * R_total_sp2;

        // Column 2 of dR_total = Head crown (+Z) vector in Head-bind frame (+X right, +Y forward, +Z up):
        // Equal to (0, 0, 1) in rest pose AND equal to (0, 0, 1) under pure left/right Yaw!
        const float ux = std::clamp(dR_total.entry[0][2], -1.0f, 1.0f);
        const float uy = std::clamp(dR_total.entry[1][2], -1.0f, 1.0f);
        const float uz = std::clamp(dR_total.entry[2][2], -1.0f, 1.0f);

        // 1. Omnidirectional 3D Neck-Axis Alignment (replaces 1D X-only S-curve damping; zero yaw/roll distortion!)
        Engine::NiMatrix3 R_n_new = base.neckRot;
        float neckSwingDampedDeg = 0.0f;
        const float effAlign = std::clamp(cfg.sCurveDamping * cfg.strength, 0.0f, 0.90f);
        if (effAlign > 1e-4f) {
            const Engine::NiMatrix3 dR_n = R_n_rest_T * base.neckRot;
            const Engine::NiPoint3 zCur{ dR_n.entry[0][2], dR_n.entry[1][2], dR_n.entry[2][2] };
            const float zIdealZ = std::sqrt(std::max(0.01f, 1.0f - 0.16f * (ux * ux + uy * uy)));
            const Engine::NiPoint3 zIdeal{ 0.40f * ux, 0.40f * uy, zIdealZ };

            Engine::NiPoint3 zGoal = zCur * (1.0f - effAlign) + zIdeal * effAlign;
            const float gn = zGoal.Length();
            if (gn > 1e-5f) {
                zGoal = zGoal * (1.0f / gn);
                // Rodrigues minimal swing rotation from zCur to zGoal in Neck-rest frame
                const Engine::NiPoint3 axis{
                    zCur.y * zGoal.z - zCur.z * zGoal.y,
                    zCur.z * zGoal.x - zCur.x * zGoal.z,
                    zCur.x * zGoal.y - zCur.y * zGoal.x
                };
                const float sa = axis.Length();
                const float ca = std::clamp(zCur.x * zGoal.x + zCur.y * zGoal.y + zCur.z * zGoal.z, -1.0f, 1.0f);
                if (sa > 1e-5f) {
                    const float ang = std::atan2(sa, ca);
                    neckSwingDampedDeg = ang * kRadToDeg;
                    const Engine::NiPoint3 ax = axis * (1.0f / sa);
                    const Engine::NiMatrix3 R_sw = MakeAxisAngle(ax, ang);
                    R_n_new = (R_n_rest * R_sw * dR_n).Orthonormalized();
                }
            }
        }

        // 2. Reference Head position in Spine2 space (cancels wild sideways/forward Neck lever-arm swing while preserving persistent CME Neck offsets!)
        const Engine::NiPoint3 P_neck_sp2 = cmeSp2.trans + (cmeSp2.rot * base.neckTrans) * cmeSp2.scale;
        const float sNeckChain = cmeSp2.scale * s_n;
        const Engine::NiPoint3 P_head_ref_sp2 =
            P_neck_sp2 +
            ((cmeSp2.rot * R_n_new) * cmeNeck.trans) * sNeckChain +
            ((cmeSp2.rot * R_n_rest * cmeNeck.rot) * base.headTrans) * (sNeckChain * cmeNeck.scale);

        // 3. 3-Axis Decoupled C1 Ball-Joint Displacement in Head-Bind Frame:
        //    - X (Left/Right): Full C1 ball-joint radius (cfg.lateralRatio = 0.68) -> locks skull base C1 dead-center on X=0 spinal midline!
        //    - Y (Front/Back): Moderated sagittal shift (cfg.dorsalRatio = 0.22) -> prevents nape L-kink crush & under-chin fold!
        //    - Z (Up/Down):    Strong axial shortening (cfg.c1PivotRatio = 0.72) + hyper-extension compression -> cures giraffe neck!
        const float tDown = std::clamp((0.20f - uy) / 0.20f, 0.0f, 1.0f); // 1.0 when uy <= 0 (backward/sideways), gentle when uy >= +0.20 (looking down)
        const float herm  = tDown * tDown * (3.0f - 2.0f * tDown);
        const float wPitch = cfg.downPitchWeight + (1.0f - cfg.downPitchWeight) * herm;

        const float scaleBoost = 1.0f + cfg.headScaleComp * std::max(0.0f, s_h - 1.0f);
        const float chainScale = sNeckChain * cmeNeck.scale;
        const float L_eff      = headLen * scaleBoost * chainScale;

        Engine::NiPoint3 deltaBind{
            ux * (cfg.strength * cfg.lateralRatio * L_eff * wPitch),
            uy * (cfg.strength * cfg.dorsalRatio  * L_eff * wPitch),
            (uz - 1.0f) * (cfg.strength * cfg.c1PivotRatio * L_eff * wPitch)
        };

        const float bwdDeg = std::asin(std::min(1.0f, std::max(0.0f, -uy))) * kRadToDeg;
        if (bwdDeg > 10.0f && cfg.extensionCompress > 1e-4f) {
            const float tExt = std::clamp((bwdDeg - 10.0f) / 48.0f, 0.0f, 1.0f);
            const float sExt = tExt * tExt * (3.0f - 2.0f * tExt);
            deltaBind.z -= cfg.strength * cfg.extensionCompress * scaleBoost * chainScale * sExt;
        }

        // Clavicle depression linkage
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
                const float gate = std::clamp(tiltSin * 2.0f, 0.25f, 1.0f);
                deltaBind.z -= cfg.strength * cfg.clavicleDropComp * clavDropUnits * chainScale * gate;
            }
        }

        const float maxRetScaled = cfg.maxRetraction * chainScale;
        const float mag = deltaBind.Length();
        if (mag > maxRetScaled && mag > 1e-5f) {
            deltaBind = deltaBind * (maxRetScaled / mag);
        }

        const Engine::NiPoint3 P_head_target_sp2 = P_head_ref_sp2 + (R_bind_in_sp2 * deltaBind);

        // 4. Solve exact Head local rotation & translation so Spine2-space Head pose == (R_total_sp2, P_head_target_sp2)
        const Engine::NiMatrix3 R_cme2_Rn = cmeSp2.rot * R_n_new;
        const Engine::NiMatrix3 R_h_new = (cmeNeck.rot.Transpose() * R_cme2_Rn.Transpose() * R_total_sp2).Orthonormalized();

        const Engine::NiPoint3 vecInNeck = (R_cme2_Rn.Transpose() * (P_head_target_sp2 - P_neck_sp2)) * (1.0f / std::max(0.1f, sNeckChain));
        const Engine::NiPoint3 T_h_new   = (cmeNeck.rot.Transpose() * (vecInNeck - cmeNeck.trans)) * (1.0f / std::max(0.1f, cmeNeck.scale));

        if (!outPose.sp2Rot.IsFinite() || !outPose.sp2Trans.IsFinite() ||
            !R_n_new.IsFinite()        || !R_h_new.IsFinite()          || !T_h_new.IsFinite()) {
            return;
        }

        outPose.neckRot   = R_n_new;
        outPose.headRot   = R_h_new;
        outPose.headTrans = T_h_new;

        sp2Node->local.rotate     = outPose.sp2Rot;
        sp2Node->local.translate  = outPose.sp2Trans;
        neckNode->local.rotate    = outPose.neckRot;
        headNode->local.rotate    = outPose.headRot;
        headNode->local.translate = outPose.headTrans;

        if (sp2ArchDeg > 1e-3f) {
            if (lClavNode && base.hasLClav && outPose.lClavRot.IsFinite() && outPose.lClavTrans.IsFinite()) {
                lClavNode->local.rotate    = outPose.lClavRot;
                lClavNode->local.translate = outPose.lClavTrans;
            }
            if (rClavNode && base.hasRClav && outPose.rClavRot.IsFinite() && outPose.rClavTrans.IsFinite()) {
                rClavNode->local.rotate    = outPose.rClavRot;
                rClavNode->local.translate = outPose.rClavTrans;
            }
            Engine::NiUpdateData updateData{ 0.0f, 1 };
            sp2Node->UpdateDownwardPass(updateData, 0);
        } else {
            Engine::NiUpdateData updateData{ 0.0f, 1 };
            neckNode->UpdateDownwardPass(updateData, 0);
        }

        RecordWritten(shard, headNode, sp2Node, neckNode, outPose, curGen);

        if (isPlayer) {
            Telemetry t{};
            t.active             = true;
            t.spine2ArchDeg      = sp2ArchDeg;
            t.totalTiltDeg       = std::asin(tiltSin) * kRadToDeg;
            t.backwardPitchDeg   = bwdDeg;
            t.lateralTiltDeg     = std::asin(std::clamp(ux, -1.0f, 1.0f)) * kRadToDeg;
            t.neckSwingDampedDeg = neckSwingDampedDeg;
            t.clavicleDropUnits  = clavDropUnits;
            t.headScale          = s_h;
            t.deltaX             = deltaBind.x;
            t.deltaY             = deltaBind.y;
            t.deltaZ             = deltaBind.z;
            UpdateTelemetry(t);
        }
    }

private:
    NeckSolver() {
        InitializeSRWLock(&telemetryLock_);
        for (auto& s : shards_) {
            InitializeSRWLock(&s.lock);
        }
    }

    static float SafeScale(float s) {
        return (std::isfinite(s) && s > 0.1f) ? s : 1.0f;
    }

    static Engine::NiMatrix3 MakeRotX(float rad) {
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        Engine::NiMatrix3 m{};
        m.entry[0][0] = 1.0f; m.entry[0][1] = 0.0f; m.entry[0][2] = 0.0f;
        m.entry[1][0] = 0.0f; m.entry[1][1] = c;    m.entry[1][2] = s;
        m.entry[2][0] = 0.0f; m.entry[2][1] = -s;   m.entry[2][2] = c;
        return m;
    }

    static Engine::NiMatrix3 MakeAxisAngle(const Engine::NiPoint3& ax, float rad) {
        const float c = std::cos(rad);
        const float s = std::sin(rad);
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

    struct ChainTransform {
        Engine::NiMatrix3 rot{ Engine::NiMatrix3::Identity() };
        Engine::NiPoint3  trans{ 0.0f, 0.0f, 0.0f };
        float             scale{ 1.0f };
    };

    static ChainTransform GetChainBetween(Engine::NiAVObject* ancestor, Engine::NiAVObject* child) {
        Engine::NiAVObject* chain[6]{};
        int depth = 0;
        Engine::NiAVObject* cur = child ? child->parent : nullptr;
        while (cur && cur != ancestor && depth < 6) {
            chain[depth++] = cur;
            cur = cur->parent;
        }
        ChainTransform acc{};
        if (cur != ancestor) return acc;
        for (int i = depth - 1; i >= 0; --i) {
            Engine::NiAVObject* n = chain[i];
            const Engine::NiMatrix3 nr = n->local.rotate.IsFinite() ? n->local.rotate : Engine::NiMatrix3::Identity();
            const Engine::NiPoint3  nt = n->local.translate.IsFinite() ? n->local.translate : Engine::NiPoint3{};
            const float             ns = SafeScale(n->local.scale);
            acc.trans = acc.trans + (acc.rot * nt) * acc.scale;
            acc.rot   = acc.rot * nr;
            acc.scale = acc.scale * ns;
        }
        return acc;
    }

    static void PreserveClavicle(Engine::NiAVObject* sp2Node,
                                 Engine::NiAVObject* clavNode,
                                 float s_sp2,
                                 const Engine::NiMatrix3& R_sp2_part,
                                 const Engine::NiPoint3&  T_sp2_part,
                                 const Engine::NiMatrix3& R_sp2_new,
                                 const Engine::NiPoint3&  T_sp2_new,
                                 const Engine::NiMatrix3& baseClavRot,
                                 const Engine::NiPoint3&  baseClavTrans,
                                 Engine::NiMatrix3& outClavRot,
                                 Engine::NiPoint3&  outClavTrans) {
        const ChainTransform mid = GetChainBetween(sp2Node, clavNode);
        const float sParentTotal = s_sp2 * mid.scale;

        const Engine::NiMatrix3 R_parent_part = R_sp2_part * mid.rot;
        const Engine::NiPoint3  P_parent_part = T_sp2_part + (R_sp2_part * mid.trans) * s_sp2;

        const Engine::NiMatrix3 R_parent_new  = R_sp2_new * mid.rot;
        const Engine::NiPoint3  P_parent_new  = T_sp2_new + (R_sp2_new * mid.trans) * s_sp2;

        const Engine::NiMatrix3 R_target_sp1 = R_parent_part * baseClavRot;
        const Engine::NiPoint3  P_target_sp1 = P_parent_part + (R_parent_part * baseClavTrans) * sParentTotal;

        const Engine::NiMatrix3 R_parent_new_T = R_parent_new.Transpose();
        outClavRot   = (R_parent_new_T * R_target_sp1).Orthonormalized();
        outClavTrans = (R_parent_new_T * (P_target_sp1 - P_parent_new)) * (1.0f / sParentTotal);
    }

    static Engine::NiMatrix3 MakeSpine2RestMatrix() {
        Engine::NiMatrix3 m{};
        m.entry[0][0] = 1.0000f; m.entry[0][1] =  0.0000f; m.entry[0][2] = 0.0000f;
        m.entry[1][0] = 0.0000f; m.entry[1][1] =  0.9710f; m.entry[1][2] = 0.2390f;
        m.entry[2][0] = 0.0000f; m.entry[2][1] = -0.2390f; m.entry[2][2] = 0.9710f;
        return m.Orthonormalized();
    }

    static Engine::NiMatrix3 MakeNeckRestMatrix() {
        Engine::NiMatrix3 m{};
        m.entry[0][0] =  1.0000f; m.entry[0][1] =  0.0110f; m.entry[0][2] =  0.0000f;
        m.entry[1][0] = -0.0110f; m.entry[1][1] =  0.9981f; m.entry[1][2] =  0.0580f;
        m.entry[2][0] =  0.0006f; m.entry[2][1] = -0.0580f; m.entry[2][2] =  0.9983f;
        return m.Orthonormalized();
    }

    static Engine::NiMatrix3 MakeHeadRestMatrix() {
        Engine::NiMatrix3 m{};
        m.entry[0][0] =  1.0000f; m.entry[0][1] =  0.0000f; m.entry[0][2] =  0.0010f;
        m.entry[1][0] =  0.0000f; m.entry[1][1] =  0.9818f; m.entry[1][2] = -0.1900f;
        m.entry[2][0] = -0.0010f; m.entry[2][1] =  0.1900f; m.entry[2][2] =  0.9818f;
        return m.Orthonormalized();
    }

    static bool NearEqual(const Engine::NiPoint3& a, const Engine::NiPoint3& b, float eps) {
        return std::fabs(a.x - b.x) <= eps &&
               std::fabs(a.y - b.y) <= eps &&
               std::fabs(a.z - b.z) <= eps;
    }

    static bool NearEqual(const Engine::NiMatrix3& a, const Engine::NiMatrix3& b, float eps) {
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
        Engine::NiAVObject* headPtr{ nullptr };
        Engine::NiAVObject* sp2Ptr{ nullptr };
        Engine::NiAVObject* neckPtr{ nullptr };
        std::uint64_t       lastTouch{ 0 };
        std::uint64_t       appliedGen{ 0 };
        bool                hasWritten{ false };
        PoseSnapshot        base{};
        PoseSnapshot        written{};
    };

    struct Shard {
        static constexpr std::size_t kSlotsPerShard = 32;
        SRWLOCK                                   lock{};
        std::uint64_t                             clock{ 0 };
        std::array<NodeCacheSlot, kSlotsPerShard> slots{};

        NodeCacheSlot& FindOrAlloc(Engine::NiAVObject* headPtr, std::uint64_t now) {
            std::size_t lruIdx = 0;
            std::uint64_t minTouch = UINT64_MAX;
            for (std::size_t i = 0; i < kSlotsPerShard; ++i) {
                if (slots[i].headPtr == headPtr) {
                    slots[i].lastTouch = now;
                    return slots[i];
                }
                if (slots[i].headPtr == nullptr) {
                    slots[i] = NodeCacheSlot{};
                    slots[i].headPtr = headPtr;
                    slots[i].lastTouch = now;
                    return slots[i];
                }
                if (slots[i].lastTouch < minTouch) {
                    minTouch = slots[i].lastTouch;
                    lruIdx = i;
                }
            }
            slots[lruIdx] = NodeCacheSlot{};
            slots[lruIdx].headPtr = headPtr;
            slots[lruIdx].lastTouch = now;
            return slots[lruIdx];
        }
    };

    static constexpr std::size_t kNumShards = 64;
    Shard& GetShard(const void* ptr) {
        const auto h = (reinterpret_cast<std::uintptr_t>(ptr) >> 6) ^ (reinterpret_cast<std::uintptr_t>(ptr) >> 15);
        return shards_[h & (kNumShards - 1)];
    }

    static void RecordWritten(Shard& shard,
                              Engine::NiAVObject* headNode,
                              Engine::NiAVObject* sp2Node,
                              Engine::NiAVObject* neckNode,
                              const PoseSnapshot& written,
                              std::uint64_t gen) {
        AcquireSRWLockExclusive(&shard.lock);
        NodeCacheSlot& slot = shard.FindOrAlloc(headNode, ++shard.clock);
        slot.sp2Ptr     = sp2Node;
        slot.neckPtr    = neckNode;
        slot.written    = written;
        slot.appliedGen = gen;
        slot.hasWritten = true;
        ReleaseSRWLockExclusive(&shard.lock);
    }

    void UpdateTelemetry(const Telemetry& t) {
        AcquireSRWLockExclusive(&telemetryLock_);
        playerTelemetry_ = t;
        ReleaseSRWLockExclusive(&telemetryLock_);
    }

    BSFixedStringCtorFn bsFixedStringCtor_{ nullptr };
    IsInRagdollStateFn  isInRagdollState_{ nullptr };
    std::atomic<bool>   bonesInitialized_{ false };

    Engine::BSFixedString strSpine2_{};
    Engine::BSFixedString strNeck_{};
    Engine::BSFixedString strCmeNeck_{};
    Engine::BSFixedString strHead_{};
    Engine::BSFixedString strLClavicle_{};
    Engine::BSFixedString strRClavicle_{};

    std::atomic<Engine::Actor*> playerActor_{ nullptr };
    std::atomic<float>          playerX_{ 0.0f };
    std::atomic<float>          playerY_{ 0.0f };
    std::atomic<float>          playerZ_{ 0.0f };
    std::atomic<std::uint64_t>  settingsGen_{ 1 };

    std::array<Shard, kNumShards> shards_{};

    mutable SRWLOCK telemetryLock_{};
    Telemetry       playerTelemetry_{};
};

} // namespace Solver
