#include "AddressLib.h"
#include "Engine.h"
#include "Hooks.h"
#include "NeckSolver.h"
#include "Settings.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

int g_totalChecks  = 0;
int g_failedChecks = 0;

void CheckImpl(bool cond, const char* expr, const char* file, int line, const char* detail = nullptr) {
    ++g_totalChecks;
    if (!cond) {
        ++g_failedChecks;
        std::fprintf(stderr, "  [FAIL] %s:%d: %s", file, line, expr);
        if (detail && detail[0] != '\0') {
            std::fprintf(stderr, " (%s)", detail);
        }
        std::fprintf(stderr, "\n");
    }
}

#define CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)
#define CHECK_MSG(expr, msg) CheckImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__, (msg))

constexpr float kPi       = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

Engine::NiMatrix3 RotX(float deg) {
    const float r = deg * kDegToRad;
    const float c = std::cos(r);
    const float s = std::sin(r);
    Engine::NiMatrix3 m{};
    m.entry[0][0] = 1.0f; m.entry[0][1] = 0.0f; m.entry[0][2] = 0.0f;
    m.entry[1][0] = 0.0f; m.entry[1][1] = c;    m.entry[1][2] = s;
    m.entry[2][0] = 0.0f; m.entry[2][1] = -s;   m.entry[2][2] = c;
    return m;
}

Engine::NiMatrix3 RotY(float deg) {
    const float r = deg * kDegToRad;
    const float c = std::cos(r);
    const float s = std::sin(r);
    Engine::NiMatrix3 m{};
    m.entry[0][0] = c;    m.entry[0][1] = 0.0f; m.entry[0][2] = -s;
    m.entry[1][0] = 0.0f; m.entry[1][1] = 1.0f; m.entry[1][2] = 0.0f;
    m.entry[2][0] = s;    m.entry[2][1] = 0.0f; m.entry[2][2] = c;
    return m;
}

Engine::NiMatrix3 RotZ(float deg) {
    const float r = deg * kDegToRad;
    const float c = std::cos(r);
    const float s = std::sin(r);
    Engine::NiMatrix3 m{};
    m.entry[0][0] = c;    m.entry[0][1] = s;    m.entry[0][2] = 0.0f;
    m.entry[1][0] = -s;   m.entry[1][1] = c;    m.entry[1][2] = 0.0f;
    m.entry[2][0] = 0.0f; m.entry[2][1] = 0.0f; m.entry[2][2] = 1.0f;
    return m;
}

Engine::NiMatrix3 Spine2Rest() {
    Engine::NiMatrix3 m{};
    m.entry[0][0] = 1.0000f; m.entry[0][1] =  0.0000f; m.entry[0][2] = 0.0000f;
    m.entry[1][0] = 0.0000f; m.entry[1][1] =  0.9710f; m.entry[1][2] = 0.2390f;
    m.entry[2][0] = 0.0000f; m.entry[2][1] = -0.2390f; m.entry[2][2] = 0.9710f;
    return m.Orthonormalized();
}

Engine::NiMatrix3 NeckRest() {
    Engine::NiMatrix3 m{};
    m.entry[0][0] =  1.0000f; m.entry[0][1] =  0.0110f; m.entry[0][2] =  0.0000f;
    m.entry[1][0] = -0.0110f; m.entry[1][1] =  0.9981f; m.entry[1][2] =  0.0580f;
    m.entry[2][0] =  0.0006f; m.entry[2][1] = -0.0580f; m.entry[2][2] =  0.9983f;
    return m.Orthonormalized();
}

Engine::NiMatrix3 HeadRest() {
    Engine::NiMatrix3 m{};
    m.entry[0][0] =  1.0000f; m.entry[0][1] =  0.0000f; m.entry[0][2] =  0.0010f;
    m.entry[1][0] =  0.0000f; m.entry[1][1] =  0.9818f; m.entry[1][2] = -0.1900f;
    m.entry[2][0] = -0.0010f; m.entry[2][1] =  0.1900f; m.entry[2][2] =  0.9818f;
    return m.Orthonormalized();
}

float AngularErrorDeg(const Engine::NiMatrix3& a, const Engine::NiMatrix3& b) {
    const Engine::NiMatrix3 d = a.Transpose() * b;
    const float tr = d.entry[0][0] + d.entry[1][1] + d.entry[2][2];
    const float cosAng = std::clamp((tr - 1.0f) * 0.5f, -1.0f, 1.0f);
    return std::acos(cosAng) * kRadToDeg;
}

bool MatrixNear(const Engine::NiMatrix3& a, const Engine::NiMatrix3& b, float eps = 1e-4f) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            if (std::fabs(a.entry[r][c] - b.entry[r][c]) > eps)
                return false;
    return true;
}

bool PointNear(const Engine::NiPoint3& a, const Engine::NiPoint3& b, float eps = 1e-4f) {
    return (a - b).Length() <= eps;
}

// ============================================================================
// Mock NetImmerse Scene Graph & Skyrim Actor / HandleManager Runtime
// ============================================================================
struct MockNiNode {
    Engine::NiAVObject           av{};
    std::vector<MockNiNode*>     children;
    std::atomic<std::uint64_t>*  downwardPassCounter{ nullptr };

    static void* s_vtable[0x30];
    static bool  s_vtInit;

    MockNiNode(const char* nodeName, MockNiNode* parentNode, std::atomic<std::uint64_t>* counter) {
        InitVtable();
        av.vtable        = s_vtable;
        av.refCount      = 1;
        av.name.data     = nodeName;
        av.local.rotate  = Engine::NiMatrix3::Identity();
        av.local.scale   = 1.0f;
        av.world.rotate  = Engine::NiMatrix3::Identity();
        av.world.scale   = 1.0f;
        downwardPassCounter = counter;
        if (parentNode) {
            av.parent = &parentNode->av;
            parentNode->children.push_back(this);
        }
    }

    static MockNiNode* FromAV(Engine::NiAVObject* obj) {
        return reinterpret_cast<MockNiNode*>(obj);
    }

    static Engine::NiAVObject* VCall_GetObjectByName(Engine::NiAVObject* self, const Engine::BSFixedString& target) {
        if (!self || !target.data) return nullptr;
        if (self->name.data && std::strcmp(self->name.data, target.data) == 0) {
            return self;
        }
        MockNiNode* node = FromAV(self);
        for (MockNiNode* ch : node->children) {
            if (Engine::NiAVObject* hit = VCall_GetObjectByName(&ch->av, target)) {
                return hit;
            }
        }
        return nullptr;
    }

    void ComputeWorldRecursive() {
        if (av.parent) {
            av.world.translate = av.parent->world.translate +
                                 (av.parent->world.rotate * av.local.translate) * av.parent->world.scale;
            av.world.rotate    = av.parent->world.rotate * av.local.rotate;
            av.world.scale     = av.parent->world.scale * av.local.scale;
        } else {
            av.world = av.local;
        }
        for (MockNiNode* ch : children) {
            ch->ComputeWorldRecursive();
        }
    }

    static void VCall_UpdateDownwardPass(Engine::NiAVObject* self, Engine::NiUpdateData&, std::uint32_t) {
        MockNiNode* node = FromAV(self);
        if (node->downwardPassCounter) {
            node->downwardPassCounter->fetch_add(1, std::memory_order_relaxed);
        }
        node->ComputeWorldRecursive();
    }

    static void InitVtable() {
        if (s_vtInit) return;
        std::memset(s_vtable, 0, sizeof(s_vtable));
        s_vtable[0x2A] = reinterpret_cast<void*>(&VCall_GetObjectByName);
        s_vtable[0x2C] = reinterpret_cast<void*>(&VCall_UpdateDownwardPass);
        s_vtInit = true;
    }
};
void* MockNiNode::s_vtable[0x30]{};
bool  MockNiNode::s_vtInit = false;

struct MockNPCBaseForm {
    std::uint8_t raw[0x48]{};

    explicit MockNPCBaseForm(bool female) {
        raw[0x1A] = Engine::Actor::kFormType_NPC; // 0x2B
        const std::uint32_t flags = female ? 1u : 0u;
        std::memcpy(raw + 0x38, &flags, sizeof(flags));
    }
};

struct MockRig {
    std::atomic<std::uint64_t> updatePassCount{ 0 };
    std::unique_ptr<MockNiNode> root;
    std::unique_ptr<MockNiNode> spine1;
    std::unique_ptr<MockNiNode> spine2;
    std::vector<std::unique_ptr<MockNiNode>> midChain;
    std::unique_ptr<MockNiNode> neck;
    std::unique_ptr<MockNiNode> head;
    std::unique_ptr<MockNiNode> lClav;
    std::unique_ptr<MockNiNode> rClav;

    explicit MockRig(int intermediateSp2ToNeckNodes = 0) {
        root   = std::make_unique<MockNiNode>("NPC Root [Root]", nullptr, &updatePassCount);
        spine1 = std::make_unique<MockNiNode>("NPC Spine1 [Spn1]", root.get(), &updatePassCount);
        spine1->av.local.translate = { 0.0f, 0.0f, 92.0f };

        spine2 = std::make_unique<MockNiNode>("NPC Spine2 [Spn2]", spine1.get(), &updatePassCount);
        spine2->av.local.rotate    = Spine2Rest();
        spine2->av.local.translate = { 0.0f, 0.0f, 12.0f };

        MockNiNode* neckParent = spine2.get();
        for (int i = 0; i < intermediateSp2ToNeckNodes; ++i) {
            auto aux = std::make_unique<MockNiNode>("AuxMidNode", neckParent, &updatePassCount);
            aux->av.local.rotate    = RotZ(1.5f) * RotX(-0.8f);
            aux->av.local.translate = { 0.05f, -0.03f, 0.25f };
            aux->av.local.scale     = 1.0f;
            neckParent = aux.get();
            midChain.push_back(std::move(aux));
        }

        neck = std::make_unique<MockNiNode>("NPC Neck [Neck]", neckParent, &updatePassCount);
        neck->av.local.rotate    = NeckRest();
        neck->av.local.translate = { 0.0f, 0.0f, 20.0f };

        head = std::make_unique<MockNiNode>("NPC Head [Head]", neck.get(), &updatePassCount);
        head->av.local.rotate    = HeadRest();
        head->av.local.translate = { 0.0f, 0.0f, 7.3928f };

        lClav = std::make_unique<MockNiNode>("NPC L Clavicle [LClv]", spine2.get(), &updatePassCount);
        lClav->av.local.rotate    = Engine::NiMatrix3::Identity();
        lClav->av.local.translate = { -3.5f, 0.5f, 11.0f };

        rClav = std::make_unique<MockNiNode>("NPC R Clavicle [RClv]", spine2.get(), &updatePassCount);
        rClav->av.local.rotate    = Engine::NiMatrix3::Identity();
        rClav->av.local.translate = { 3.5f, 0.5f, 11.0f };

        root->ComputeWorldRecursive();
    }
};

struct MockActor {
    Engine::Actor   actor{};
    MockNPCBaseForm npcBase;
    MockRig         rig;
    bool            dead{ false };
    bool            ragdoll{ false };
    std::atomic<int>* deleteThisCounter{ nullptr };

    static void* s_charVtable[0xA0];
    static void* s_playerVtable[0xA0];
    static void* s_handleRefVtable[4];
    static bool  s_vtReady;

    MockActor(bool isPlayer, bool isFemale, int extraMidNodes = 0, std::atomic<int>* delCounter = nullptr)
        : npcBase(isFemale), rig(extraMidNodes), deleteThisCounter(delCounter) {
        InitVtables();
        actor.vtable          = isPlayer ? s_playerVtable : s_charVtable;
        actor.formFlags       = 0;
        actor.formID          = isPlayer ? Engine::Actor::kPlayerRefFormID : 0x0001A2B3u;
        actor.formType        = Engine::Actor::kFormType_Character;
        actor.handleRefVtable = s_handleRefVtable;
        actor.handleRefCount  = 1u | Engine::Actor::kHandleValidBit;
        actor.baseObject      = &npcBase;
    }

    static MockActor* FromEngineActor(Engine::Actor* a) {
        return reinterpret_cast<MockActor*>(a);
    }

    static Engine::NiAVObject* VCall_Get3D(Engine::Actor* a, bool) {
        MockActor* self = FromEngineActor(a);
        return self->rig.root ? &self->rig.root->av : nullptr;
    }

    static bool VCall_IsDead(Engine::Actor* a, bool) {
        return FromEngineActor(a)->dead;
    }

    static bool MockIsInRagdoll(const Engine::Actor* a) {
        return reinterpret_cast<const MockActor*>(a)->ragdoll;
    }

    static void VCall_HandleRefDeleteThis(void* handleRefSubObj) {
        auto* engActor = reinterpret_cast<Engine::Actor*>(
            reinterpret_cast<std::uintptr_t>(handleRefSubObj) - offsetof(Engine::Actor, handleRefVtable));
        MockActor* self = FromEngineActor(engActor);
        if (self->deleteThisCounter) {
            self->deleteThisCounter->fetch_add(1, std::memory_order_relaxed);
        }
    }

    static void InitVtables() {
        if (s_vtReady) return;
        std::memset(s_charVtable, 0, sizeof(s_charVtable));
        std::memset(s_playerVtable, 0, sizeof(s_playerVtable));
        s_charVtable[0x6F]   = reinterpret_cast<void*>(&VCall_Get3D);
        s_charVtable[0x99]   = reinterpret_cast<void*>(&VCall_IsDead);
        s_playerVtable[0x6F] = reinterpret_cast<void*>(&VCall_Get3D);
        s_playerVtable[0x99] = reinterpret_cast<void*>(&VCall_IsDead);

        s_handleRefVtable[0] = nullptr;
        s_handleRefVtable[1] = reinterpret_cast<void*>(&VCall_HandleRefDeleteThis);
        s_vtReady = true;
    }
};
void* MockActor::s_charVtable[0xA0]{};
void* MockActor::s_playerVtable[0xA0]{};
void* MockActor::s_handleRefVtable[4]{};
bool  MockActor::s_vtReady = false;

// Thread-safe mock BSPointerHandle table simulating Skyrim's HandleManager with generation/age bits
class MockHandleManager {
public:
    static MockHandleManager& Get() {
        static MockHandleManager inst;
        return inst;
    }

    void Reset() {
        std::lock_guard<std::mutex> lk(mtx_);
        entries_.clear();
        ptrToHandle_.clear();
        nextIndex_ = 1;
    }

    Engine::RefHandle Register(Engine::Actor* actor) {
        std::lock_guard<std::mutex> lk(mtx_);
        const std::uint32_t idx = nextIndex_++;
        const std::uint32_t age = (idx * 7u + 3u) & 0x3FFu;
        const Engine::RefHandle h = (age << 20) | (idx & 0xFFFFFu);
        entries_[h] = actor;
        ptrToHandle_[actor] = h;
        return h;
    }

    void UnregisterAndDestroy(Engine::Actor* actor) {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = ptrToHandle_.find(actor);
        if (it != ptrToHandle_.end()) {
            entries_.erase(it->second);
            ptrToHandle_.erase(it);
        }
    }

    static void CreateRefHandleHook(Engine::RefHandle& outHandle, Engine::Actor* actor) {
        auto& mgr = Get();
        std::lock_guard<std::mutex> lk(mgr.mtx_);
        if (!actor) {
            outHandle = Engine::kInvalidRefHandle;
            return;
        }
        auto it = mgr.ptrToHandle_.find(actor);
        outHandle = (it != mgr.ptrToHandle_.end()) ? it->second : Engine::kInvalidRefHandle;
    }

    static bool LookupByHandleHook(const Engine::RefHandle& handle, Engine::ActorPtr& outPtr) {
        outPtr.reset();
        if (handle == Engine::kInvalidRefHandle) return false;
        auto& mgr = Get();
        std::lock_guard<std::mutex> lk(mgr.mtx_);
        auto it = mgr.entries_.find(handle);
        if (it == mgr.entries_.end() || !it->second) {
            return false;
        }
        Engine::Actor* live = it->second;
        live->IncRefCount();
        outPtr.AttachAlreadyAddRefed(live);
        return true;
    }

private:
    std::mutex mtx_;
    std::uint32_t nextIndex_{ 1 };
    std::unordered_map<Engine::RefHandle, Engine::Actor*> entries_;
    std::unordered_map<Engine::Actor*, Engine::RefHandle> ptrToHandle_;
};

void ResetEnvironment() {
    Config::SettingsManager::Get().Apply(Config::SettingsData{});
    auto& solver = Solver::NeckSolver::Get();
    solver.BindEngineFunctions(nullptr, &MockActor::MockIsInRagdoll);
    solver.InitBoneNamesDirectForTesting();
    solver.ClearCache();
    solver.NotifySettingsChanged();
    MockHandleManager::Get().Reset();
    Hooks::FrameDispatcher::Get().Clear();
}

// ============================================================================
// TEST 1 (Report Problem 1 - P0):
// Partial bone updates (1000 single-component perturbations on Spine2 & Head)
// MUST NEVER double-shorten Head.translate or lock out restoration (< 3.5f).
// ============================================================================
void Test01_AntiAccumulation_PartialBoneUpdates() {
    std::printf("[Test 01] P0 Anti-Accumulation Cache & 1000x Single-Component Perturbation Regression...\n");
    ResetEnvironment();

    MockActor player(true, true);
    const Engine::RefHandle hPlayer = MockHandleManager::Get().Register(&player.actor);

    // Report Problem 1 exact initial setup: Neck=20.0, Head=7.3928, Backward pitch 55 deg
    player.rig.head->av.local.rotate = HeadRest() * RotX(-55.0f);
    player.rig.root->ComputeWorldRecursive();

    auto& solver = Solver::NeckSolver::Get();
    solver.ProcessActor(&player.actor, hPlayer, true, false);

    const float firstSolvedLen = player.rig.head->av.local.translate.Length();
    std::printf("  Initial Head len=7.392800 -> 1st solve=%.6f\n", firstSolvedLen);
    CHECK(firstSolvedLen < 6.0f && firstSolvedLen > 3.8f);

    // Calling again with identical pose must hit idempotent cache (0 extra UpdateDownwardPass calls)
    const std::uint64_t passesAfterFirst = player.rig.updatePassCount.load();
    solver.ProcessActor(&player.actor, hPlayer, true, false);
    CHECK(player.rig.updatePassCount.load() == passesAfterFirst);
    CHECK( std::fabs(player.rig.head->av.local.translate.Length() - firstSolvedLen) < 1e-6f );

    // Phase A: 400 iterations nudging ONLY Spine2.translate.x += 0.01 (Head.translate NOT reset!)
    for (int i = 0; i < 400; ++i) {
        player.rig.spine2->av.local.translate.x += 0.01f;
        solver.ProcessActor(&player.actor, hPlayer, true, false);
    }
    const float lenAfterSp2Trans = player.rig.head->av.local.translate.Length();
    std::printf("  After 400x Spine2.translate.x+=0.01 perturbations: Head len=%.6f (expected %.6f)\n",
                lenAfterSp2Trans, firstSolvedLen);
    CHECK(std::fabs(lenAfterSp2Trans - firstSolvedLen) < 1e-4f);

    // Phase B: 300 iterations nudging ONLY Spine2.rotate (Head.translate & Neck.rotate NOT reset!)
    for (int i = 0; i < 300; ++i) {
        const float wob = 0.05f * std::sin(static_cast<float>(i) * 0.2f);
        player.rig.spine2->av.local.rotate = Spine2Rest() * RotZ(wob);
        solver.ProcessActor(&player.actor, hPlayer, true, false);
    }
    const float lenAfterSp2Rot = player.rig.head->av.local.translate.Length();
    CHECK(std::fabs(lenAfterSp2Rot - firstSolvedLen) < 2e-3f);

    // Phase C: 300 iterations nudging ONLY Head.rotate back and forth while Neck.rotate & Head.translate remain unrefreshed!
    player.rig.spine2->av.local.rotate = Spine2Rest();
    solver.ProcessActor(&player.actor, hPlayer, true, false);
    const Engine::NiMatrix3 startWorldHead = player.rig.head->av.world.rotate;

    for (int i = 0; i < 300; ++i) {
        const float deltaYaw = (i % 2 == 0) ? 0.25f : -0.25f;
        player.rig.head->av.local.rotate = player.rig.head->av.local.rotate * RotZ(deltaYaw);
        solver.ProcessActor(&player.actor, hPlayer, true, false);
    }
    const float lenAfterHeadRot1000 = player.rig.head->av.local.translate.Length();
    const float gazeDriftDeg = AngularErrorDeg(startWorldHead, player.rig.head->av.world.rotate);
    std::printf("  After 1000 total single-component perturbations: Head len=%.6f, gaze drift=%.5f deg\n",
                lenAfterHeadRot1000, gazeDriftDeg);
    CHECK(std::fabs(lenAfterHeadRot1000 - firstSolvedLen) < 2e-3f);
    CHECK(gazeDriftDeg < 0.05f);

    // Phase D: Disable master switch -> MUST restore original Head length 7.392800 cleanly!
    Config::SettingsData cfg = Config::SettingsManager::Get().Snapshot();
    cfg.enabled = false;
    Config::SettingsManager::Get().Apply(cfg);
    solver.NotifySettingsChanged();
    solver.ProcessActor(&player.actor, hPlayer, true, false);

    const float restoredLen = player.rig.head->av.local.translate.Length();
    std::printf("  After bEnabled=false restoration: Head len=%.6f (expected 7.392800)\n", restoredLen);
    CHECK(std::fabs(restoredLen - 7.3928f) < 1e-4f);
}

// ============================================================================
// TEST 2 (Report Problem 2 - P1 & Section V.1):
// P_out(strength=0) == P_orig, C0 continuity across strength [0..1.5],
// strict ||P_out - P_orig|| <= fMaxRetraction across 500 extreme 3D poses,
// and world Head gaze conservation (< 0.01 deg).
// ============================================================================
void Test02_StrengthContinuity_And_MaxRetractionCap() {
    std::printf("[Test 02] P1 Strength Continuity, Hard fMaxRetraction Cap & <0.01 deg Gaze Invariant...\n");
    ResetEnvironment();
    auto& solver = Solver::NeckSolver::Get();

    // 2A. Exact reproduction from Report Problem 2: Neck rotated 30 deg, fStrength=0.001, fMaxRetraction=1.0
    {
        MockActor actor(true, true);
        const Engine::RefHandle h = MockHandleManager::Get().Register(&actor.actor);
        actor.rig.neck->av.local.rotate = NeckRest() * RotX(30.0f);
        actor.rig.head->av.local.rotate = HeadRest();
        actor.rig.root->ComputeWorldRecursive();
        const Engine::NiPoint3 origWorldHead = actor.rig.head->av.world.translate;

        Config::SettingsData cfg{};
        cfg.strength      = 0.001f;
        cfg.maxRetraction = 1.0f;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();

        solver.ProcessActor(&actor.actor, h, true, false);
        const float dispAt001 = (actor.rig.head->av.world.translate - origWorldHead).Length();
        std::printf("  Neck 30 deg @ fStrength=0.001, fMaxRetraction=1.0 -> actual displacement=%.6f (v1.3.0 bug was 4.237507)\n",
                    dispAt001);
        CHECK(dispAt001 < 0.02f);

        // Now raise fStrength=1.0 while keeping fMaxRetraction=1.0 -> displacement must clamp strictly <= 1.0!
        cfg.strength = 1.0f;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();
        solver.ProcessActor(&actor.actor, h, true, false);
        const float dispAt100Clamped = (actor.rig.head->av.world.translate - origWorldHead).Length();
        std::printf("  Neck 30 deg @ fStrength=1.000, fMaxRetraction=1.0 -> clamped displacement=%.6f (must be <= 1.0)\n",
                    dispAt100Clamped);
        CHECK(dispAt100Clamped <= 1.001f);
    }

    // 2B. Continuous strength sweep from 0.000 -> 1.500 in 0.001 increments (zero step jump!)
    {
        MockActor actor(true, true);
        const Engine::RefHandle h = MockHandleManager::Get().Register(&actor.actor);
        actor.rig.neck->av.local.rotate = NeckRest() * RotX(28.0f) * RotZ(-22.0f);
        actor.rig.head->av.local.rotate = HeadRest() * RotX(-52.0f) * RotZ(35.0f) * RotY(15.0f);
        actor.rig.root->ComputeWorldRecursive();

        const Engine::NiPoint3 origWorldPos = actor.rig.head->av.world.translate;
        Engine::NiPoint3 prevWorldPos       = origWorldPos;
        float maxAdjacentStep               = 0.0f;

        Config::SettingsData cfg{};
        cfg.maxRetraction  = 7.0f;
        cfg.spine2Coupling = 0.25f;

        for (int step = 0; step <= 1500; ++step) {
            cfg.strength = static_cast<float>(step) * 0.001f;
            Config::SettingsManager::Get().Apply(cfg);
            solver.NotifySettingsChanged();
            solver.ProcessActor(&actor.actor, h, true, false);

            const Engine::NiPoint3 curPos = actor.rig.head->av.world.translate;
            if (step == 0) {
                CHECK((curPos - origWorldPos).Length() < 1e-5f);
            } else {
                const float jump = (curPos - prevWorldPos).Length();
                maxAdjacentStep = std::max(maxAdjacentStep, jump);
            }
            prevWorldPos = curPos;
        }
        std::printf("  Strength 0.000->1.500 sweep (1500 steps): max step delta=%.6f units (continuous, zero jump)\n",
                    maxAdjacentStep);
        CHECK(maxAdjacentStep < 0.03f);
    }

    // 2C. 500 Random 3D Poses: verify ||P_out - P_orig|| <= fMaxRetraction AND world Head gaze error < 0.01 deg
    {
        std::mt19937 rng(20261219u);
        std::uniform_real_distribution<float> angDist(-72.0f, 72.0f);
        std::uniform_real_distribution<float> scaleDist(0.85f, 1.35f);
        const std::array<float, 3> caps{ 1.0f, 3.0f, 7.0f };

        float worstCapOvershoot = 0.0f;
        float worstGazeErrDeg   = 0.0f;

        for (int i = 0; i < 500; ++i) {
            ResetEnvironment();
            MockActor actor(true, true);
            const Engine::RefHandle h = MockHandleManager::Get().Register(&actor.actor);

            actor.rig.neck->av.local.rotate = NeckRest() * RotZ(angDist(rng)) * RotX(angDist(rng) * 0.6f) * RotY(angDist(rng) * 0.4f);
            actor.rig.head->av.local.rotate = HeadRest() * RotZ(angDist(rng)) * RotX(angDist(rng)) * RotY(angDist(rng) * 0.5f);
            actor.rig.head->av.local.scale  = scaleDist(rng);
            actor.rig.root->ComputeWorldRecursive();

            const Engine::NiPoint3  origPos  = actor.rig.head->av.world.translate;
            const Engine::NiMatrix3 origGaze = actor.rig.head->av.world.rotate;

            Config::SettingsData cfg{};
            cfg.strength       = 1.35f;
            cfg.maxRetraction  = caps[static_cast<std::size_t>(i) % caps.size()];
            cfg.spine2Coupling = (i % 2 == 0) ? 0.0f : 0.45f;
            Config::SettingsManager::Get().Apply(cfg);
            solver.NotifySettingsChanged();

            solver.ProcessActor(&actor.actor, h, true, false);

            const float disp    = (actor.rig.head->av.world.translate - origPos).Length();
            const float gazeErr = AngularErrorDeg(origGaze, actor.rig.head->av.world.rotate);

            worstCapOvershoot = std::max(worstCapOvershoot, disp - cfg.maxRetraction);
            worstGazeErrDeg   = std::max(worstGazeErrDeg, gazeErr);

            CHECK(disp <= cfg.maxRetraction + 2e-3f);
            CHECK(gazeErr < 0.01f);
        }
        std::printf("  500 random 3D poses: max cap overshoot=%+.6f, max gaze angular error=%.6f deg (<0.01 deg)\n",
                    worstCapOvershoot, worstGazeErrDeg);
    }
}

// ============================================================================
// TEST 3 (Report Problems 3 & 4 - P1 & Section V.4):
// Zero idle overhead when disabled from startup; single-frame restoration when
// disabling bApplyToNPCs, exceeding fMaxNpcDistance, toggling bFemaleOnly, or
// setting fSpine2Coupling back to 0.0 (including Clavicle local & world restore).
// ============================================================================
void Test03_HotSwitch_Scope_Distance_Clavicles_And_ZeroIdleOverhead() {
    std::printf("[Test 03] P1 Scope/Distance/Clavicle Hot-Restore & Zero Disabled-Startup Overhead...\n");
    ResetEnvironment();
    auto& solver = Solver::NeckSolver::Get();

    MockActor player(true, true);
    MockActor maleNpc(false, false);
    const Engine::RefHandle hPlayer = MockHandleManager::Get().Register(&player.actor);
    const Engine::RefHandle hNpc    = MockHandleManager::Get().Register(&maleNpc.actor);

    player.rig.head->av.local.rotate  = HeadRest() * RotX(-55.0f);
    maleNpc.rig.head->av.local.rotate = HeadRest() * RotX(-55.0f);
    maleNpc.rig.root->av.local.translate = { 300.0f, 0.0f, 0.0f };
    player.rig.root->ComputeWorldRecursive();
    maleNpc.rig.root->ComputeWorldRecursive();

    // 3A. Disabled from startup -> MUST incur ZERO UpdateDownwardPass calls!
    {
        Config::SettingsData cfg{};
        cfg.enabled = false;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();

        player.rig.updatePassCount.store(0);
        maleNpc.rig.updatePassCount.store(0);
        for (int f = 0; f < 10; ++f) {
            solver.ProcessActor(&player.actor, hPlayer, true, false);
            solver.ProcessActor(&maleNpc.actor, hNpc, false, false);
        }
        CHECK(player.rig.updatePassCount.load() == 0);
        CHECK(maleNpc.rig.updatePassCount.load() == 0);
    }

    // 3B. Enable via FrameDispatcher, solve Player + NPC, then turn off bApplyToNPCs while PAUSED (no UpdateAnimation!)
    auto& disp = Hooks::FrameDispatcher::Get();
    disp.Configure(&MockHandleManager::CreateRefHandleHook,
                   &MockHandleManager::LookupByHandleHook,
                   reinterpret_cast<std::uintptr_t>(MockActor::s_charVtable),
                   reinterpret_cast<std::uintptr_t>(MockActor::s_playerVtable),
                   nullptr,
                   true);

    {
        Config::SettingsData cfg{};
        cfg.enabled        = true;
        cfg.applyToNPCs    = true;
        cfg.maxNpcDistance = 1000.0f;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();

        disp.OnUpdateAnimation(&player.actor, true);
        disp.OnUpdateAnimation(&maleNpc.actor, false);
        disp.OnMainUpdatePostHavok();

        CHECK(maleNpc.rig.head->av.local.translate.Length() < 5.0f);

        // Turn off bApplyToNPCs in F1 menu while game is PAUSED (only OnMainUpdatePostHavok runs!)
        cfg.applyToNPCs = false;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();
        disp.OnMainUpdatePostHavok();

        CHECK(std::fabs(maleNpc.rig.head->av.local.translate.Length() - 7.3928f) < 1e-4f);
        CHECK(player.rig.head->av.local.translate.Length() < 5.0f);

        // Re-enable NPCs, verify shortened, then move NPC beyond fMaxNpcDistance (3000 > 1000) -> 1-frame restore!
        cfg.applyToNPCs = true;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();
        disp.OnUpdateAnimation(&maleNpc.actor, false);
        disp.OnMainUpdatePostHavok();
        CHECK(maleNpc.rig.head->av.local.translate.Length() < 5.0f);

        maleNpc.rig.root->av.local.translate = { 3000.0f, 0.0f, 0.0f };
        maleNpc.rig.root->ComputeWorldRecursive();
        disp.OnMainUpdatePostHavok();
        CHECK(std::fabs(maleNpc.rig.head->av.local.translate.Length() - 7.3928f) < 1e-4f);

        // Move back close, solve, then enable bFemaleOnly=true -> male NPC restores in 1 frame!
        maleNpc.rig.root->av.local.translate = { 200.0f, 0.0f, 0.0f };
        maleNpc.rig.root->ComputeWorldRecursive();
        disp.OnUpdateAnimation(&maleNpc.actor, false);
        disp.OnMainUpdatePostHavok();
        CHECK(maleNpc.rig.head->av.local.translate.Length() < 5.0f);

        cfg.femaleOnly = true;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();
        disp.OnMainUpdatePostHavok();
        CHECK(std::fabs(maleNpc.rig.head->av.local.translate.Length() - 7.3928f) < 1e-4f);
    }

    // 3C. Spine2 Coupling 0.5 -> 0.0 Clavicle & World-Transform Restoration (Report Problem 4)
    {
        const Engine::NiMatrix3 origLClavLocal = player.rig.lClav->av.local.rotate;
        const Engine::NiMatrix3 origRClavLocal = player.rig.rClav->av.local.rotate;
        const Engine::NiMatrix3 origSp2Local   = player.rig.spine2->av.local.rotate;

        Config::SettingsData cfg{};
        cfg.enabled        = true;
        cfg.spine2Coupling = 0.50f;
        cfg.armPreserve    = 0.85f;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();
        disp.OnMainUpdatePostHavok();

        CHECK(!MatrixNear(player.rig.lClav->av.local.rotate, origLClavLocal, 1e-3f));
        CHECK(!MatrixNear(player.rig.spine2->av.local.rotate, origSp2Local, 1e-3f));

        // Now set fSpine2Coupling back to 0.0 while keeping plugin ENABLED!
        cfg.spine2Coupling = 0.00f;
        Config::SettingsManager::Get().Apply(cfg);
        solver.NotifySettingsChanged();
        disp.OnMainUpdatePostHavok();

        std::printf("  Spine2Coupling 0.5->0.0: LClav.rot[1][1]=%.6f (expected 1.000000)\n",
                    player.rig.lClav->av.local.rotate.entry[1][1]);
        CHECK(MatrixNear(player.rig.spine2->av.local.rotate, origSp2Local, 1e-5f));
        CHECK(MatrixNear(player.rig.lClav->av.local.rotate, origLClavLocal, 1e-5f));
        CHECK(MatrixNear(player.rig.rClav->av.local.rotate, origRClavLocal, 1e-5f));
        // Verify world matrix of clavicle matches fresh downward pass
        const Engine::NiMatrix3 expectedLClavWorld =
            player.rig.spine1->av.world.rotate * origSp2Local * origLClavLocal;
        CHECK(MatrixNear(player.rig.lClav->av.world.rotate, expectedLClavWorld, 1e-4f));
    }
}

// ============================================================================
// TEST 4 (Report Problem 5 - P2):
// Standing rest pose (even with depressed clavicles!) and pure horizontal Yaw
// MUST produce exact (0, 0, 0) displacement.
// ============================================================================
void Test04_StandingRestPose_And_PureYaw_StrictZeroOffset() {
    std::printf("[Test 04] P2 Standing Rest Pose (Depressed Clavicles) & Pure Yaw Zero-Offset Invariant...\n");
    ResetEnvironment();
    auto& solver = Solver::NeckSolver::Get();

    MockActor player(true, true);
    const Engine::RefHandle h = MockHandleManager::Get().Register(&player.actor);

    // Depress clavicles strongly (exact condition that triggered dZ = -0.195577 in Report Problem 5!)
    player.rig.lClav->av.local.rotate.entry[2][2] = -0.50f;
    player.rig.rClav->av.local.rotate.entry[2][2] = -0.50f;
    player.rig.root->ComputeWorldRecursive();
    const Engine::NiPoint3 restWorldHead = player.rig.head->av.world.translate;

    solver.ProcessActor(&player.actor, h, true, false);
    const Solver::Telemetry tel = solver.GetPlayerTelemetry();
    const float restDisp = (player.rig.head->av.world.translate - restWorldHead).Length();
    std::printf("  Rest pose + depressed clavicles: dX=%+.6f, dY=%+.6f, dZ=%+.6f, worldDisp=%.6f\n",
                tel.deltaX, tel.deltaY, tel.deltaZ, restDisp);
    CHECK(std::fabs(tel.deltaX) < 1e-6f);
    CHECK(std::fabs(tel.deltaY) < 1e-6f);
    CHECK(std::fabs(tel.deltaZ) < 1e-6f);
    CHECK(restDisp < 1e-6f);

    // Pure horizontal left/right Yaw around Head-bind +Z axis -> crown vector stays (0,0,1), zero offset!
    for (float yawDeg : { -70.0f, -35.0f, 35.0f, 70.0f }) {
        player.rig.head->av.local.rotate = HeadRest() * RotZ(yawDeg);
        player.rig.root->ComputeWorldRecursive();
        const Engine::NiPoint3 yawOrigPos = player.rig.head->av.world.translate;
        solver.ProcessActor(&player.actor, h, true, true);
        const float yawDisp = (player.rig.head->av.world.translate - yawOrigPos).Length();
        CHECK(yawDisp < 1e-4f);
    }
}

// ============================================================================
// TEST 5 (Report Section V.2 - P2):
// Deep custom skeleton intermediate node chains (> 6 levels) & broken chain guard.
// ============================================================================
void Test05_DeepCustomSkeletonHierarchy_And_BrokenChainGuard() {
    std::printf("[Test 05] P2 Custom Skeleton 10-Level Intermediate Chain & Broken Hierarchy Guard...\n");
    ResetEnvironment();
    auto& solver = Solver::NeckSolver::Get();

    // 5A. 10 auxiliary nodes between Spine2 and Neck (> old 6-node cap)
    {
        MockActor deepActor(true, true, 10);
        const Engine::RefHandle h = MockHandleManager::Get().Register(&deepActor.actor);
        deepActor.rig.head->av.local.rotate = HeadRest() * RotX(-50.0f) * RotZ(30.0f);
        deepActor.rig.root->ComputeWorldRecursive();
        const Engine::NiMatrix3 origWorldGaze = deepActor.rig.head->av.world.rotate;

        solver.ProcessActor(&deepActor.actor, h, true, false);
        const float gazeErr = AngularErrorDeg(origWorldGaze, deepActor.rig.head->av.world.rotate);
        std::printf("  10-node intermediate chain: Head len=%.4f, world gaze err=%.6f deg\n",
                    deepActor.rig.head->av.local.translate.Length(), gazeErr);
        CHECK(deepActor.rig.head->av.local.translate.Length() < 6.0f);
        CHECK(gazeErr < 0.01f);
    }

    // 5B. Broken/excessive chain (20 nodes > 16 limit) must abort safely without corrupting Head!
    {
        MockActor overDeepActor(true, true, 20);
        const Engine::RefHandle h = MockHandleManager::Get().Register(&overDeepActor.actor);
        overDeepActor.rig.head->av.local.rotate = HeadRest() * RotX(-50.0f);
        overDeepActor.rig.root->ComputeWorldRecursive();
        const Engine::NiMatrix3 origHeadLocal = overDeepActor.rig.head->av.local.rotate;

        solver.ProcessActor(&overDeepActor.actor, h, true, false);
        CHECK(std::fabs(overDeepActor.rig.head->av.local.translate.Length() - 7.3928f) < 1e-6f);
        CHECK(MatrixNear(overDeepActor.rig.head->av.local.rotate, origHeadLocal, 1e-6f));
    }
}

// ============================================================================
// TEST 6 (Report Problems 7 & 8 - P0/P1 & Section V.3):
// RefHandle lifecycle stress, destroyed-actor memory poisoning (0xDD UAF trap),
// BSHandleRefObject refcounting, and multi-threaded Worker + UI + Main concurrency.
// ============================================================================
void Test06_ActorHandleLifecycle_PoisonUAF_And_ConcurrencyStress() {
    std::printf("[Test 06] P0/P1 RefHandle UAF Poison Trap & Multi-Threaded Worker/UI/Main Stress...\n");
    ResetEnvironment();

    auto& disp = Hooks::FrameDispatcher::Get();
    disp.Configure(&MockHandleManager::CreateRefHandleHook,
                   &MockHandleManager::LookupByHandleHook,
                   reinterpret_cast<std::uintptr_t>(MockActor::s_charVtable),
                   reinterpret_cast<std::uintptr_t>(MockActor::s_playerVtable),
                   nullptr,
                   true);

    // 6A. Deterministic UAF Poison Trap: enqueue 64 NPCs in UpdateAnimation, destroy & 0xDD-poison half BEFORE Main::Update!
    {
        MockActor player(true, true);
        const Engine::RefHandle hPlayer = MockHandleManager::Get().Register(&player.actor);
        CHECK(hPlayer != Engine::kInvalidRefHandle);
        player.rig.head->av.local.rotate = HeadRest() * RotX(-45.0f);
        player.rig.root->ComputeWorldRecursive();

        struct RawSlot {
            alignas(MockActor) unsigned char storage[sizeof(MockActor)];
            MockActor* ptr{ nullptr };
            Engine::RefHandle handle{ 0 };
        };
        std::vector<std::unique_ptr<RawSlot>> pool;
        for (int i = 0; i < 64; ++i) {
            auto slot = std::make_unique<RawSlot>();
            slot->ptr = new (slot->storage) MockActor(false, (i % 2) == 0);
            slot->ptr->rig.head->av.local.rotate = HeadRest() * RotX(-50.0f) * RotZ(static_cast<float>(i));
            slot->ptr->rig.root->ComputeWorldRecursive();
            slot->handle = MockHandleManager::Get().Register(&slot->ptr->actor);
            pool.push_back(std::move(slot));
        }

        // Frame 1: All 64 NPCs + Player animate and solve
        disp.OnUpdateAnimation(&player.actor, true);
        for (auto& s : pool) {
            disp.OnUpdateAnimation(&s->ptr->actor, false);
        }
        disp.OnMainUpdatePostHavok();

        // Frame 2: Queue all 64 NPCs on worker phase, THEN immediately destroy & 0xDD-poison even-indexed NPCs!
        for (auto& s : pool) {
            disp.OnUpdateAnimation(&s->ptr->actor, false);
        }
        for (std::size_t i = 0; i < pool.size(); i += 2) {
            MockHandleManager::Get().UnregisterAndDestroy(&pool[i]->ptr->actor);
            pool[i]->ptr->~MockActor();
            // Fill freed memory with 0xDD poison: any raw actor->vtable read would dereference 0xDDDDDDDDDDDDDDDD and crash!
            std::memset(pool[i]->storage, 0xDD, sizeof(MockActor));
            pool[i]->ptr = nullptr;
        }

        // Main::Update drains handles: destroyed handles fail LookupReferenceByHandle safely & get evicted!
        disp.OnMainUpdatePostHavok();

        for (std::size_t i = 0; i < pool.size(); ++i) {
            if (i % 2 == 0) {
                CHECK(!Solver::NeckSolver::Get().IsHandleActive(pool[i]->handle));
            } else {
                CHECK(Solver::NeckSolver::Get().IsHandleActive(pool[i]->handle));
                // Verify refcount returned cleanly to 1 (no refcount leak from Engine::ActorPtr!)
                CHECK((pool[i]->ptr->actor.handleRefCount & Engine::Actor::kRefCountMask) == 1u);
                MockHandleManager::Get().UnregisterAndDestroy(&pool[i]->ptr->actor);
                pool[i]->ptr->~MockActor();
                pool[i]->ptr = nullptr;
            }
        }
    }

    // 6B. Multi-threaded concurrency stress: 4 worker threads + 2 UI preset-toggle threads + 1 Main thread
    {
        ResetEnvironment();
        disp.Configure(&MockHandleManager::CreateRefHandleHook,
                       &MockHandleManager::LookupByHandleHook,
                       reinterpret_cast<std::uintptr_t>(MockActor::s_charVtable),
                       reinterpret_cast<std::uintptr_t>(MockActor::s_playerVtable),
                       nullptr,
                       true);

        MockActor player(true, true);
        MockHandleManager::Get().Register(&player.actor);
        player.rig.head->av.local.rotate = HeadRest() * RotX(-50.0f);
        player.rig.root->ComputeWorldRecursive();

        std::vector<std::unique_ptr<MockActor>> npcs;
        for (int i = 0; i < 48; ++i) {
            auto a = std::make_unique<MockActor>(false, true);
            a->rig.head->av.local.rotate = HeadRest() * RotX(-40.0f) * RotZ(20.0f);
            a->rig.root->ComputeWorldRecursive();
            MockHandleManager::Get().Register(&a->actor);
            npcs.push_back(std::move(a));
        }

        std::atomic<bool> stop{ false };
        std::atomic<bool> tornPresetDetected{ false };

        // Two distinct atomic presets to test transactional SettingsManager::Snapshot() consistency
        Config::SettingsData presetA{};
        presetA.strength = 0.40f; presetA.lateralRatio = 0.30f; presetA.maxRetraction = 2.50f;
        Config::SettingsData presetB{};
        presetB.strength = 1.25f; presetB.lateralRatio = 0.90f; presetB.maxRetraction = 9.50f;

        Config::SettingsManager::Get().Apply(presetA);

        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t]() {
                while (!stop.load(std::memory_order_relaxed)) {
                    disp.OnUpdateAnimation(&player.actor, true);
                    for (std::size_t i = static_cast<std::size_t>(t); i < npcs.size(); i += 4) {
                        disp.OnUpdateAnimation(&npcs[i]->actor, false);
                    }
                }
            });
        }

        std::thread uiWriter([&]() {
            int iter = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                Config::SettingsManager::Get().Apply((iter++ % 2 == 0) ? presetA : presetB);
                Solver::NeckSolver::Get().NotifySettingsChanged();
            }
        });

        std::thread uiReader([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                const Config::SettingsData snap = Config::SettingsManager::Get().Snapshot();
                const bool matchA = (std::fabs(snap.strength - 0.40f) < 1e-5f &&
                                     std::fabs(snap.lateralRatio - 0.30f) < 1e-5f &&
                                     std::fabs(snap.maxRetraction - 2.50f) < 1e-5f);
                const bool matchB = (std::fabs(snap.strength - 1.25f) < 1e-5f &&
                                     std::fabs(snap.lateralRatio - 0.90f) < 1e-5f &&
                                     std::fabs(snap.maxRetraction - 9.50f) < 1e-5f);
                if (!matchA && !matchB) {
                    tornPresetDetected.store(true, std::memory_order_relaxed);
                }
            }
        });

        for (int frame = 0; frame < 250; ++frame) {
            disp.OnMainUpdatePostHavok();
        }

        stop.store(true, std::memory_order_relaxed);
        for (auto& w : workers) w.join();
        uiWriter.join();
        uiReader.join();

        CHECK(!tornPresetDetected.load());
    }
}

// ============================================================================
// TEST 7 (Report Problems 6 & 9 - P0/P1):
// Transactional Hook Rollback on partial failure & Main::Update Call-Site +
// Callee Nullsub/Trampoline Signature Validation across 1.5.97 / 1.6.x / 1.7.x.
// ============================================================================
void DummyOrigCharAnim(Engine::Actor*, float) {}
void DummyOrigPlayerAnim(Engine::Actor*, float) {}
void DummyDetourCharAnim(Engine::Actor*, float) {}
void DummyDetourPlayerAnim(Engine::Actor*, float) {}
std::uint64_t DummyDetourMainSub(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) { return 0; }

void Test07_TransactionalHookRollback_And_MainUpdateSignatureValidation() {
    std::printf("[Test 07] P0/P1 Transactional Hook Rollback & Main::Update Signature Verifier...\n");

    using AnimFn = void (*)(Engine::Actor*, float);
    using SubFn  = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);

    // Allocate mock vtable page and mock executable module image
    auto* vtPage = static_cast<std::uintptr_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    auto* reservedUncommitted =
        VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_NOACCESS);
    auto* codeImg = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 0x4000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    CHECK(vtPage != nullptr && reservedUncommitted != nullptr && codeImg != nullptr);

    vtPage[0x7D] = reinterpret_cast<std::uintptr_t>(&DummyOrigCharAnim);
    vtPage[0x100 + 0x7D] = reinterpret_cast<std::uintptr_t>(&DummyOrigPlayerAnim);
    DWORD oldProt = 0;
    VirtualProtect(vtPage, 4096, PAGE_READONLY, &oldProt);

    // 7A. Partial failure test: Hook 1 (Character vtable) succeeds, Hook 2 (uncommitted page) FAILS ->
    // HookTransaction MUST restore Character vtable slot 0x7D back to DummyOrigCharAnim!
    {
        AnimFn origChar   = nullptr;
        AnimFn origPlayer = nullptr;
        {
            Hooks::HookTransaction txn;
            const bool ok1 = txn.InstallVtableHook(reinterpret_cast<std::uintptr_t>(vtPage),
                                                   0x7D,
                                                   &DummyDetourCharAnim,
                                                   &origChar);
            CHECK(ok1);
            CHECK(vtPage[0x7D] == reinterpret_cast<std::uintptr_t>(&DummyDetourCharAnim));

            const bool ok2 = txn.InstallVtableHook(reinterpret_cast<std::uintptr_t>(reservedUncommitted),
                                                   0x7D,
                                                   &DummyDetourPlayerAnim,
                                                   &origPlayer);
            CHECK(!ok2);
            // Exiting scope without txn.Commit() triggers reverse-order Rollback()!
        }
        CHECK(vtPage[0x7D] == reinterpret_cast<std::uintptr_t>(&DummyOrigCharAnim));
        CHECK(origChar == nullptr);
        CHECK(origPlayer == nullptr);
    }

    // 7B. Full 3-hook rollback test (2 vtables + 1 E8 rel32 call patch rolled back when post-hook step fails)
    {
        std::memset(codeImg, 0xCC, 0x4000);
        // Place valid Nullsub (`C3`) at +0x2000
        codeImg[0x2000] = 0xC3;
        // Place Main::Update at +0x0100, and E8 CALL rel32 at +0x0100 + 0xC38 = +0x0D38 (1.7.104 offset!)
        const std::size_t fnOff   = 0x0100;
        const std::size_t siteOff = fnOff + 0xC38;
        codeImg[siteOff] = 0xE8;
        const auto relToNullsub = static_cast<std::int32_t>(0x2000 - (siteOff + 5));
        std::memcpy(codeImg + siteOff + 1, &relToNullsub, 4);

        // Place 14-byte jump stub at +0x2100
        std::uint8_t* stub = codeImg + 0x2100;
        stub[0] = 0xFF; stub[1] = 0x25; stub[2] = 0; stub[3] = 0; stub[4] = 0; stub[5] = 0;
        const auto detourAddr = reinterpret_cast<std::uintptr_t>(&DummyDetourMainSub);
        std::memcpy(stub + 6, &detourAddr, 8);

        std::uint8_t origCallBytes[5]{};
        std::memcpy(origCallBytes, codeImg + siteOff, 5);

        AnimFn origChar   = nullptr;
        AnimFn origPlayer = nullptr;
        SubFn  origSub    = nullptr;
        {
            Hooks::HookTransaction txn;
            CHECK(txn.InstallVtableHook(reinterpret_cast<std::uintptr_t>(vtPage), 0x7D, &DummyDetourCharAnim, &origChar));
            CHECK(txn.InstallVtableHook(reinterpret_cast<std::uintptr_t>(vtPage + 0x100), 0x7D, &DummyDetourPlayerAnim, &origPlayer));
            CHECK(txn.InstallRel32CallHook(codeImg + siteOff,
                                           stub,
                                           reinterpret_cast<std::uintptr_t>(codeImg + 0x2000),
                                           &origSub));
            CHECK(std::memcmp(codeImg + siteOff, origCallBytes, 5) != 0);
            // Do NOT commit -> simulate SKSEMessagingInterface::RegisterListener failure!
        }
        CHECK(vtPage[0x7D] == reinterpret_cast<std::uintptr_t>(&DummyOrigCharAnim));
        CHECK(vtPage[0x100 + 0x7D] == reinterpret_cast<std::uintptr_t>(&DummyOrigPlayerAnim));
        CHECK(std::memcmp(codeImg + siteOff, origCallBytes, 5) == 0);
        CHECK(origChar == nullptr && origPlayer == nullptr && origSub == nullptr);
    }

    // 7C. Main::Update Call-Site & Callee Signature Verification Matrix
    {
        const auto modBase = reinterpret_cast<std::uintptr_t>(codeImg);
        const std::size_t modSize = 0x4000;
        std::memset(codeImg, 0xCC, modSize);

        // Native Nullsub at +0x2500 (`C3`)
        codeImg[0x2500] = 0xC3;
        // Real non-Nullsub engine function at +0x2600 (`48 89 5C 24 08 57` - typical MSVC prologue)
        const std::uint8_t realPrologue[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57 };
        std::memcpy(codeImg + 0x2600, realPrologue, sizeof(realPrologue));

        auto writeCall = [&](std::size_t atOff, std::size_t targetOff) {
            codeImg[atOff] = 0xE8;
            const auto rel = static_cast<std::int32_t>(static_cast<std::intptr_t>(targetOff) - static_cast<std::intptr_t>(atOff + 5));
            std::memcpy(codeImg + atOff + 1, &rel, 4);
        };

        std::uint8_t*  outSite   = nullptr;
        std::uintptr_t outTarget = 0;
        std::string    reason;

        // 1.5.97 (+0x748 -> Nullsub): PASS
        writeCall(0x0100 + 0x748, 0x2500);
        CHECK(Hooks::ValidateMainUpdateCallSite(modBase + 0x0100, { 1, 5, 97, 0 }, modBase, modSize, outSite, outTarget, reason));

        // 1.6.353 (+0xC26 -> Nullsub): PASS
        writeCall(0x0100 + 0xC26, 0x2500);
        CHECK(Hooks::ValidateMainUpdateCallSite(modBase + 0x0100, { 1, 6, 353, 0 }, modBase, modSize, outSite, outTarget, reason));

        // 1.6.1170 (+0xC26 -> Nullsub): PASS
        CHECK(Hooks::ValidateMainUpdateCallSite(modBase + 0x0100, { 1, 6, 1170, 0 }, modBase, modSize, outSite, outTarget, reason));

        // 1.7.104 (+0xC38 -> Nullsub): PASS
        writeCall(0x0100 + 0xC38, 0x2500);
        CHECK(Hooks::ValidateMainUpdateCallSite(modBase + 0x0100, { 1, 7, 104, 0 }, modBase, modSize, outSite, outTarget, reason));

        // 1.6.1170 (+0xC26 -> non-Nullsub real engine function 48 89 5C 24): MUST REJECT!
        writeCall(0x0100 + 0xC26, 0x2600);
        CHECK(!Hooks::ValidateMainUpdateCallSite(modBase + 0x0100, { 1, 6, 1170, 0 }, modBase, modSize, outSite, outTarget, reason));

        // Unknown future version 1.8.0.0: MUST REJECT (no blind wildcard patching!)
        CHECK(!Hooks::ValidateMainUpdateCallSite(modBase + 0x0100, { 1, 8, 0, 0 }, modBase, modSize, outSite, outTarget, reason));
    }

    VirtualFree(vtPage, 0, MEM_RELEASE);
    VirtualFree(reservedUncommitted, 0, MEM_RELEASE);
    VirtualFree(codeImg, 0, MEM_RELEASE);
}

// ============================================================================
// TEST 8 (Report Problem 10 & Section V.5 - P1/P2):
// Address Library Format 1/2/5 valid & hostile/truncated/div-by-zero binary
// fuzzing + SettingsManager INI NaN/Inf filtering & atomic save/load roundtrip.
// ============================================================================
void AppendU16(std::vector<std::uint8_t>& b, std::uint16_t v) {
    const std::size_t o = b.size();
    b.resize(o + 2);
    std::memcpy(b.data() + o, &v, 2);
}
void AppendU32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    const std::size_t o = b.size();
    b.resize(o + 4);
    std::memcpy(b.data() + o, &v, 4);
}
void AppendI32(std::vector<std::uint8_t>& b, std::int32_t v) {
    const std::size_t o = b.size();
    b.resize(o + 4);
    std::memcpy(b.data() + o, &v, 4);
}
void AppendU64(std::vector<std::uint8_t>& b, std::uint64_t v) {
    const std::size_t o = b.size();
    b.resize(o + 8);
    std::memcpy(b.data() + o, &v, 8);
}

std::vector<std::uint8_t> MakeFormat2Header(std::int32_t format, std::uint32_t ptrSize, std::uint32_t addrCount) {
    std::vector<std::uint8_t> b;
    AppendI32(b, format);   // 0: format
    AppendI32(b, 1);        // 4: major
    AppendI32(b, 6);        // 8: minor
    AppendI32(b, 1170);     // 12: patch
    AppendI32(b, 0);        // 16: build
    AppendI32(b, 12);       // 20: nameLen = 12 ("SkyrimSE.exe")
    const char* nm = "SkyrimSE.exe";
    b.insert(b.end(), nm, nm + 12);
    AppendU32(b, ptrSize);
    AppendU32(b, addrCount);
    return b;
}

void WriteBytesToFile(const std::filesystem::path& p, const std::vector<std::uint8_t>& bytes) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void Test08_AddressLibFuzzing_And_SettingsNaNInfFiltering() {
    std::printf("[Test 08] P1/P2 AddressLib Corrupt/Truncated/DivZero Fuzzing & INI NaN/Inf Sanitization...\n");

    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "NeckJointFix_ReliabilityTests";
    std::error_code ec;
    std::filesystem::create_directories(tmpDir, ec);

    AddressLib::Database db;
    std::string diag;

    // 8A. Valid Format 2 binary (exercising full u64, +1, +u8, +u16, u32, and high&8 ptrSize scaling)
    {
        std::vector<std::uint8_t> b = MakeFormat2Header(2, 8, 3);
        // Entry 0: low=0 (u64 ID=100), high=0 (u64 RVA=0x1000)
        b.push_back(0x00); AppendU64(b, 100); AppendU64(b, 0x1000);
        // Entry 1: low=1 (prevId+1 = 101), high=8|1 ((prevOff/8 + 1)*8 = 0x1008)
        b.push_back(0x91);
        // Entry 2: low=4 (prevId + u16(500) = 601), high=7 (u32 RVA=0x250000)
        b.push_back(0x74); AppendU16(b, 500); AppendU32(b, 0x250000);

        const auto binPath = tmpDir / "valid_fmt2.bin";
        WriteBytesToFile(binPath, b);
        CHECK(db.LoadFromFile(binPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0x4000000ull, diag));
        CHECK(db.ResolveAddress(0, 100) == 0x140001000ull);
        CHECK(db.ResolveAddress(0, 101) == 0x140001008ull);
        CHECK(db.ResolveAddress(0, 601) == 0x140250000ull);
        // Out-of-image RVA check
        CHECK(db.LoadFromFile(binPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0x100000ull, diag));
        CHECK(db.ResolveAddress(0, 601) == 0); // 0x250000 >= 0x100000 module size -> safely rejected!
    }

    // 8B. Valid Format 5 binary (1.7.104 96-byte header + flat uint32 RVA table)
    {
        std::vector<std::uint8_t> b(96, 0);
        const std::int32_t fmt = 5;
        const std::uint32_t cnt = 4;
        std::memcpy(b.data(), &fmt, 4);
        std::memcpy(b.data() + 92, &cnt, 4);
        AppendU32(b, 0);
        AppendU32(b, 0x1110);
        AppendU32(b, 0x2220);
        AppendU32(b, 0x3330);

        const auto binPath = tmpDir / "valid_fmt5.bin";
        WriteBytesToFile(binPath, b);
        CHECK(db.LoadFromFile(binPath, { 1, 7, 104, 0 }, 0x140000000ull, 0x4000000ull, diag));
        CHECK(db.ResolveAddress(0, 2) == 0x140002220ull);
        CHECK(db.ResolveAddress(0, 99) == 0);
    }

    // 8C. Hostile/Corrupt Address Library Fuzz Cases (all MUST return false with zero crash/OOB/div-by-zero!)
    {
        const auto badPath = tmpDir / "corrupt.bin";

        // Case 1: ptrSize == 0 division-by-zero bomb!
        auto bDiv0 = MakeFormat2Header(2, 0, 1);
        bDiv0.push_back(0x91);
        WriteBytesToFile(badPath, bDiv0);
        CHECK(!db.LoadFromFile(badPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0, diag));
        CHECK(!db.IsLoaded());

        // Case 2: addrCount = 0xFFFFFFFF bad_alloc / premature-EOF bomb!
        auto bHugeCount = MakeFormat2Header(2, 8, 0xFFFFFFFFu);
        bHugeCount.push_back(0x11);
        WriteBytesToFile(badPath, bHugeCount);
        CHECK(!db.LoadFromFile(badPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0, diag));

        // Case 3: Truncated mid-u64 ID (low=0, only 3 bytes left)
        auto bTruncU64 = MakeFormat2Header(2, 8, 1);
        bTruncU64.push_back(0x00);
        bTruncU64.insert(bTruncU64.end(), { 1, 2, 3 });
        WriteBytesToFile(badPath, bTruncU64);
        CHECK(!db.LoadFromFile(badPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0, diag));

        // Case 4: Truncated mid-u16 Offset (low=1, high=4, only 1 byte left)
        auto bTruncU16 = MakeFormat2Header(2, 8, 1);
        bTruncU16.push_back(0x41);
        bTruncU16.push_back(0xAA);
        WriteBytesToFile(badPath, bTruncU16);
        CHECK(!db.LoadFromFile(badPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0, diag));

        // Case 5: Premature EOF (claims 4 entries, file ends cleanly after 2 entries)
        auto bShortEntries = MakeFormat2Header(1, 8, 4);
        bShortEntries.push_back(0x11);
        bShortEntries.push_back(0x11);
        WriteBytesToFile(badPath, bShortEntries);
        CHECK(!db.LoadFromFile(badPath, { 1, 5, 97, 0 }, 0x140000000ull, 0, diag));

        // Case 6: Delta subtraction underflow (prevId=0, low=3 -u8 delta=5)
        auto bUnderflow = MakeFormat2Header(2, 8, 1);
        bUnderflow.push_back(0x13);
        bUnderflow.push_back(5);
        WriteBytesToFile(badPath, bUnderflow);
        CHECK(!db.LoadFromFile(badPath, { 1, 6, 1170, 0 }, 0x140000000ull, 0, diag));

        // Case 7: Truncated Format 5 table (claims 500 entries in 104-byte file)
        std::vector<std::uint8_t> bTruncFmt5(104, 0);
        const std::int32_t fmt5 = 5;
        const std::uint32_t cnt500 = 500;
        std::memcpy(bTruncFmt5.data(), &fmt5, 4);
        std::memcpy(bTruncFmt5.data() + 92, &cnt500, 4);
        WriteBytesToFile(badPath, bTruncFmt5);
        CHECK(!db.LoadFromFile(badPath, { 1, 7, 104, 0 }, 0x140000000ull, 0, diag));
    }

    // 8D. SKSEPluginVersionData official bit semantics verification
    {
        constexpr std::uint32_t exFlags =
            Engine::SKSEPluginVersionData::kVersionIndependentEx_NoStructUse |
            Engine::SKSEPluginVersionData::kVersionIndependentEx_AddressLibraryV5;
        constexpr std::uint32_t viFlags =
            Engine::SKSEPluginVersionData::kVersionIndependent_AddressLibraryPostAE;
        CHECK(exFlags == 0x3u);
        CHECK(viFlags == 0x1u);
    }

    // 8E. SettingsManager NaN / Inf / Garbage INI Parsing & Atomic Save/Load Roundtrip
    {
        const auto iniPath = tmpDir / "hostile_NeckJointFix.ini";
        {
            std::ofstream f(iniPath, std::ios::trunc);
            f << "\xEF\xBB\xBF[General]\n"
              << "bEnabled = true\n"
              << "iToggleKey = 999999\n"
              << "[Solver]\n"
              << "fStrength = nan\n"
              << "fLateralRatio = -nan(ind)\n"
              << "fDorsalRatio = inf\n"
              << "fC1PivotRatio = -infinity\n"
              << "fSCurveDamping = 1e99\n"
              << "fExtensionCompress = 1.25abc\n"
              << "fClavicleDropComp = -5.0\n"
              << "fMaxRetraction = 999.0\n"
              << "[Scope]\n"
              << "fMaxNpcDistance = NaN\n";
        }

        auto& sm = Config::SettingsManager::Get();
        sm.SetIniPathForTesting(iniPath);
        CHECK(sm.Load());

        Config::SettingsData s = sm.Snapshot();
        CHECK(std::isfinite(s.strength) && std::fabs(s.strength - 1.00f) < 1e-5f);
        CHECK(std::isfinite(s.lateralRatio) && std::fabs(s.lateralRatio - 0.68f) < 1e-5f);
        CHECK(std::isfinite(s.dorsalRatio) && std::fabs(s.dorsalRatio - 0.22f) < 1e-5f);
        CHECK(std::isfinite(s.c1PivotRatio) && std::fabs(s.c1PivotRatio - 0.72f) < 1e-5f);
        CHECK(std::isfinite(s.sCurveDamping) && std::fabs(s.sCurveDamping - 0.55f) < 1e-5f);
        CHECK(std::isfinite(s.extensionCompress) && std::fabs(s.extensionCompress - 1.20f) < 1e-5f);
        CHECK(std::isfinite(s.clavicleDropComp) && std::fabs(s.clavicleDropComp - 0.0f) < 1e-5f);
        CHECK(std::isfinite(s.maxRetraction) && std::fabs(s.maxRetraction - 12.0f) < 1e-5f);
        CHECK(std::isfinite(s.maxNpcDistance) && std::fabs(s.maxNpcDistance - 2500.0f) < 1e-5f);
        CHECK(s.toggleKey == 255);

        // Also test direct Apply() with NaN/Inf floats in memory
        s.strength      = std::numeric_limits<float>::quiet_NaN();
        s.maxRetraction = std::numeric_limits<float>::infinity();
        sm.Apply(s);
        const Config::SettingsData s2 = sm.Snapshot();
        CHECK(std::isfinite(s2.strength) && std::isfinite(s2.maxRetraction));

        // Atomic Save() -> Load() roundtrip
        Config::SettingsData custom{};
        custom.strength      = 0.92f;
        custom.lateralRatio  = 0.71f;
        custom.maxRetraction = 5.50f;
        custom.language      = 1;
        sm.Apply(custom);
        CHECK(sm.Save());
        sm.ResetDefaults();
        CHECK(sm.Load());
        const Config::SettingsData reloaded = sm.Snapshot();
        CHECK(std::fabs(reloaded.strength - 0.92f) < 1e-4f);
        CHECK(std::fabs(reloaded.lateralRatio - 0.71f) < 1e-4f);
        CHECK(std::fabs(reloaded.maxRetraction - 5.50f) < 1e-4f);
        CHECK(reloaded.language == 1);
    }

    std::filesystem::remove_all(tmpDir, ec);
}

} // namespace

int main() {
    std::printf("====================================================================\n");
    std::printf("  Skyrim-NeckJointFix v1.4.0 Automated Reliability Test Suite\n");
    std::printf("====================================================================\n");

    Test01_AntiAccumulation_PartialBoneUpdates();
    Test02_StrengthContinuity_And_MaxRetractionCap();
    Test03_HotSwitch_Scope_Distance_Clavicles_And_ZeroIdleOverhead();
    Test04_StandingRestPose_And_PureYaw_StrictZeroOffset();
    Test05_DeepCustomSkeletonHierarchy_And_BrokenChainGuard();
    Test06_ActorHandleLifecycle_PoisonUAF_And_ConcurrencyStress();
    Test07_TransactionalHookRollback_And_MainUpdateSignatureValidation();
    Test08_AddressLibFuzzing_And_SettingsNaNInfFiltering();

    std::printf("--------------------------------------------------------------------\n");
    std::printf("  Total Assertions: %d  |  Failed: %d\n", g_totalChecks, g_failedChecks);
    std::printf("====================================================================\n");
    return (g_failedChecks == 0) ? 0 : 1;
}
