// Host-side checks of the native EE functions and the shadow harness (claude/native-next.md rung 2), against the
// recompiled functions generated from K's SLUS_215.03 (generated/ is not in the repo: build it first, README.md).
//
//   1. natives:    each native against its recompiled function on random game-like inputs, every checkpoint pattern
//                  (none due, due at each), aliasing (out = an input); context, RAM and EE cycles must be identical, and
//                  the natives may only decline the inputs they are meant to (special values, huge values).
//   2. footprints: every byte the recompiled function changes lies in the native's declared footprint.
//   3. invisible:  a call through the shadow harness leaves context, RAM, cycles and checkpoint calls exactly as the
//                  recompiled function alone does, early exits included; every call compared, 0 mismatches.
//   4. detection:  a wrong native (one bit of one result, a register, the cycles) is caught and saved; a loose native
//                  passes within its ulps and fails with 0.
//   5. vectors:    writes libvu0 test vectors for libvu0_check (plain C++ and NEON under qemu).
//   "bench": ns per call, recompiled vs native (host compiler, not MSVC: a hint, K's replays are the measure).
//   "rerun <case>.<rate>.native.bin": each saved mismatch's input through the native and the recompiled function
//   again, here; prints where they differ (and whether this host agrees with what the game saw).
#include "kamite/native/native.h"
#include "kamite/native/draw_list.h"
#include "kamite/native/shadow.h"
#include "kamite/native/libvu0_core.h"
#include "kamite/native/collision_core.h" // C4: ChkLine's schedule for the setups
#include "kamite/texture_slots.h"
#include "kamite/model_detail.h"
#include "ps2_runtime_macros.h" // batch 2 vectors: the runtime's FPU / VU0 ops as the reference

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <type_traits>
#include <string>
#include <vector>

#include <sys/mman.h>
#include <xmmintrin.h>

// The recompiled functions (generated/*.cpp, built alongside).
void sceVu0MulMatrix_0x30a2e0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
void sceVu0ApplyMatrix_0x30a2b0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
void _sceVu0ecossin_0x30a5d0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
void sceVu0RotMatrixX_0x30a700(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
void sceVu0RotMatrixY_0x30a7b8(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
void sceVu0RotMatrixZ_0x30a650(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
// rung 3, step a, batch 1
#define KM_RECOMPILED(name) void name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
KM_RECOMPILED(sceVu0CopyMatrix_0x30a548)
KM_RECOMPILED(sceVu0UnitMatrix_0x30a5a0)
KM_RECOMPILED(sceVu0MulVector_0x30a4d0)
KM_RECOMPILED(sceVu0ScaleVector_0x30a4e8)
KM_RECOMPILED(sceVu0OuterProduct_0x30a328)
KM_RECOMPILED(sceVu0Normalize_0x30a370)
KM_RECOMPILED(sceVu0TransMatrix_0x30a508)
KM_RECOMPILED(sceVu0TransposeMatrix_0x30a3b0)
KM_RECOMPILED(sceVu0InversMatrix_0x30a3f8)
KM_RECOMPILED(sceVu0CameraMatrix_0x30a8c8)
KM_RECOMPILED(sceVu0NormalLightMatrix_0x30a978)
KM_RECOMPILED(capVu0Length_0x1f7df8)
KM_RECOMPILED(Tramp_001F7DF8_00101E28_0x101e28)
KM_RECOMPILED(MtxCopy_0x147528)
KM_RECOMPILED(MtxMultiply_0x147548)
KM_RECOMPILED(func_0014FF00_0x14ff00)
KM_RECOMPILED(func_0031A650_0x31a650)
KM_RECOMPILED(func_0031A600_0x31a600)
// rung 3, step a, batch 2
KM_RECOMPILED(func_001503B8_0x1503b8)
KM_RECOMPILED(func_001F8DF8_0x1f8df8)
KM_RECOMPILED(func_002D7E50_0x2d7e50)
KM_RECOMPILED(func_002D8008_0x2d8008)
KM_RECOMPILED(func_002D8070_0x2d8070)
KM_RECOMPILED(func_00150DC8_0x150dc8)
KM_RECOMPILED(func_00150F68_0x150f68)
KM_RECOMPILED(func_00151168_0x151168)
KM_RECOMPILED(func_00155AE8_0x155ae8)
KM_RECOMPILED(func_00155BE8_0x155be8)
KM_RECOMPILED(func_00155C68_0x155c68)
KM_RECOMPILED(func_00155D60_0x155d60)
KM_RECOMPILED(PostInc_D_00566E10_0015B0F0_15B0F0_0x15b0f0)
KM_RECOMPILED(cModel_getMeshPtr_0x14b6f8)
KM_RECOMPILED(ForwardNodeUpdate_14D768_0x14d768)
KM_RECOMPILED(cModel_nodeLayerScreen_0x14be38)
// batches 3-4 (readable natives from the decomp's C)
KM_RECOMPILED(func_0014C5A0_0x14c5a0)
KM_RECOMPILED(func_00151398_0x151398)
KM_RECOMPILED(func_00148BD8_0x148bd8)
KM_RECOMPILED(func_0014B9A0_0x14b9a0)
KM_RECOMPILED(func_00151368_0x151368)
// batches 3-4b (the texture cache's misses)
KM_RECOMPILED(func_00151630_0x151630)
KM_RECOMPILED(func_00151688_0x151688)
KM_RECOMPILED(func_00151990_0x151990)
KM_RECOMPILED(func_00151CC0_0x151cc0)
KM_RECOMPILED(func_00151FA0_0x151fa0)
KM_RECOMPILED(Tim2CalcBufWidth_0x309c30)
KM_RECOMPILED(ps2___muldi3_0x31de10)
KM_RECOMPILED(func_00148D30_0x148d30)
KM_RECOMPILED(func_00148690_0x148690)
KM_RECOMPILED(cModel_setNodeMaterial_0x14b4d0)
KM_RECOMPILED(ForwardAttackByMode_14B5D8_0x14b5d8)
KM_RECOMPILED(func_00154240_0x154240)
KM_RECOMPILED(tanf_0x3a1ae8)
KM_RECOMPILED(ps2___kernel_tanf_0x3a4830)
KM_RECOMPILED(ps2___ieee754_rem_pio2f_0x3a3768)
KM_RECOMPILED(ps2___kernel_rem_pio2f_0x3a3dd8)
KM_RECOMPILED(func_003A19D8_0x3a19d8)
KM_RECOMPILED(scalbnf_0x3a4e28)
KM_RECOMPILED(floorf_0x3a4d18)
KM_RECOMPILED(copysignf_0x3a4f88)
KM_RECOMPILED(func_0030AA40_0x30aa40)
KM_RECOMPILED(func_0014C7E8_0x14c7e8)
KM_RECOMPILED(cModel_Tag_set_rate_0x14ac90)
// rung 3 step b3 B: cModel_Tag_set_scr's subtree
KM_RECOMPILED(func_0014D0E8_0x14d0e8)
KM_RECOMPILED(func_00153B00_0x153b00)
KM_RECOMPILED(func_002D81A0_0x2d81a0)
KM_RECOMPILED(cModel_nodeLayer_0x14bef8)
KM_RECOMPILED(func_0014B810_0x14b810)
KM_RECOMPILED(cModel_queuePacket_0x14c6b8)
KM_RECOMPILED(cModel_Tag_set_scr_0x14aab8)
KM_RECOMPILED(SearchDataByTwoNames_0x31cdc0)
KM_RECOMPILED(cIDBase_getSlotPtr_0x1522c0)
// rung 4, M1 batch 1: the hierarchy leaves (+ sceVu0RotMatrix, MtxInitRotVec's callee for order 5)
KM_RECOMPILED(Adjust_theta_vec_0x1f7da0)
KM_RECOMPILED(MtxInitTransVec_0x1476d0)
KM_RECOMPILED(MtxInitRotVec_0x147728)
KM_RECOMPILED(MtxInitScaleVec_0x147a08)
KM_RECOMPILED(MtxMulRotVec_0x147b60)
KM_RECOMPILED(MtxMulScaleVec_0x147bf8)
KM_RECOMPILED(sceVu0RotMatrix_0x30a870)
// M1 batch 2 (+ func_001501D0's twist path: callees only)
KM_RECOMPILED(MtxMulTransVec_0x147b18)
KM_RECOMPILED(MtxInitCoord_0x147a48)
KM_RECOMPILED(cParts_calcLocal_0x150138)
KM_RECOMPILED(MtxInverse_0x147568)
KM_RECOMPILED(func_001501D0_0x1501d0)
KM_RECOMPILED(MtxInitRotQuaternion_0x1478a8)
KM_RECOMPILED(CopyVec3ToField30_147C40_0x147c40)
KM_RECOMPILED(ForwardVec3At30_147C60_0x147c60)
KM_RECOMPILED(func_00150710_0x150710)
KM_RECOMPILED(Quaternion_SetRotationAxis_0x159fc8)
KM_RECOMPILED(capVu0Cos_0x1f7fb8)
KM_RECOMPILED(sinf_0x3a19f8)
KM_RECOMPILED(ps2___kernel_cosf_0x3a3c80)
KM_RECOMPILED(ps2___kernel_sinf_0x3a4728)
// M1's blend batch (+ its callees: capVu0LengthSq, sceVu0ScaleVectorXYZ, capVu0Atan2)
KM_RECOMPILED(func_00156D70_0x156d70)
KM_RECOMPILED(func_0015A6A0_0x15a6a0)
KM_RECOMPILED(func_0015A190_0x15a190)
KM_RECOMPILED(capVu0LengthSq_0x1f7e28)
KM_RECOMPILED(sceVu0ScaleVectorXYZ_0x30aba0)
KM_RECOMPILED(capVu0Atan2_0x1f8180)
// M2 (batch 3): the per-model passes
KM_RECOMPILED(cModel_calcParts_0x149eb8)
KM_RECOMPILED(cModel_calcWorldParts_0x14a038)
// M3 (batch 1): the Hermite track and its half-float unpacks
KM_RECOMPILED(func_00156508_0x156508)
KM_RECOMPILED(func_00156550_0x156550)
KM_RECOMPILED(func_00158CD0_0x158cd0)
// M3 (batch 2): the root channels' decode
KM_RECOMPILED(func_00159AD0_0x159ad0)
KM_RECOMPILED(RecDecode_readHeader_0x1599b0)
KM_RECOMPILED(func_00159DA0_0x159da0)
// M4: the pose and its interpolators (kind 3 native; kinds 0 / 2 / 5 / 6 callees only)
KM_RECOMPILED(func_00158328_0x158328)
KM_RECOMPILED(func_00158FC8_0x158fc8)
KM_RECOMPILED(GetField_2_158CC8_0x158cc8)
KM_RECOMPILED(func_00158FB8_0x158fb8)
KM_RECOMPILED(func_00159300_0x159300)
KM_RECOMPILED(func_00159490_0x159490)
// M5 batch 1: matrix to Euler and its helpers (+ the asinf wrapper's libm / soft-double callees)
KM_RECOMPILED(capVu0Acos_0x1f8140)
KM_RECOMPILED(func_003A1B78_0x3a1b78)
KM_RECOMPILED(ps2___ieee754_asinf_0x3a2558)
KM_RECOMPILED(ps2___ieee754_sqrtf_0x3a3b48)
KM_RECOMPILED(isnanf_0x3a4e00)
KM_RECOMPILED(MtxGetScaleVec_0x148160)
KM_RECOMPILED(func_00147C88_0x147c88)
KM_RECOMPILED(fptodp_0x31edd0)
KM_RECOMPILED(dptofp_0x31eae0)
KM_RECOMPILED(matherr_0x3a4ac8)
KM_RECOMPILED(Obj0000_Get_D_003FA62C_3A4FB8_0x3a4fb8)
KM_RECOMPILED(ps2___unpack_f_0x31ec48)
KM_RECOMPILED(ps2___make_dp_0x31eab0)
KM_RECOMPILED(ps2___pack_d_0x31de78)
KM_RECOMPILED(ps2___unpack_d_0x31dfa8)
KM_RECOMPILED(ps2___make_fp_0x31eda0)
KM_RECOMPILED(ps2___pack_f_0x31eb38)
KM_RECOMPILED(dpcmp_0x31e870)
KM_RECOMPILED(ps2___fpcmp_parts_d_0x31e758)
// M5 batch 2: the IK leaves
KM_RECOMPILED(capVu0ApplyMatrixXYZ_0x1f8350)
KM_RECOMPILED(Quat_rotatePoint_0x15ada0)
KM_RECOMPILED(func_0015ABA0_0x15aba0)
KM_RECOMPILED(cModel_aimIkPart_0x153808)
// M5 batch 3: func_00153158 (IK's two-bone solve) and its debug draws (empty stubs: callees only)
KM_RECOMPILED(func_00153158_0x153158)
KM_RECOMPILED(Circle_line2_0x15f2a8)
KM_RECOMPILED(drawArrow_0x15fb98)
// rung 4 collision, C1
KM_RECOMPILED(sceVu0InnerProduct_0x30a348)
KM_RECOMPILED(func_00133948_0x133948)
KM_RECOMPILED(func_00133408_0x133408)
KM_RECOMPILED(func_00135EC8_0x135ec8)
KM_RECOMPILED(func_001361A0_0x1361a0)
KM_RECOMPILED(HitProbe_probeHitPoint_0x1365b8)
// rung 4 collision, C2: the grid
KM_RECOMPILED(func_0012F288_0x12f288)
KM_RECOMPILED(func_0012F4C8_0x12f4c8)
KM_RECOMPILED(func_0012F600_0x12f600)
KM_RECOMPILED(func_0012F750_0x12f750)
KM_RECOMPILED(func_00136030_0x136030)
KM_RECOMPILED(func_00136458_0x136458)
// rung 4 collision, C3: the solids and the query
KM_RECOMPILED(func_00130700_0x130700)
KM_RECOMPILED(func_0012ED60_0x12ed60)
KM_RECOMPILED(ChkLine_0x131e10)
#undef KM_RECOMPILED

// ---- the runtime pieces the generated code and the harness call ----------------------------------------------------
namespace
{
    int g_checkpointCalls = 0; // eeCheckpointDue calls so far
    int g_dueAt = 0;           // the call that comes due (1-based), 0 = none
    uint64_t g_charged = 0;    // EE cycles charged
    bool g_stopRequested = false;
}

bool PS2Runtime::eeCheckpointDue(uint32_t cycles) noexcept
{
    g_charged += cycles == 32u ? 32u : cycles;
    return ++g_checkpointCalls == g_dueAt;
}
// RealEnv::commitOk (the C4 diagnostic, ChkLine): the harness sees no EE events, except KM_EVENT_EVERY=n: every n-th
// check says one is due, so the native declines after a whole run (its writes put back: "a declined call changed
// nothing" checks it); g_eventFired lets the recorded run's decision differ then.
namespace
{
    bool g_eventFired = false;
    long g_eventDeclines = 0;
}
bool PS2Runtime::eeEventWithin(uint64_t) const noexcept
{
    static const long every = [] {
        const char *v = std::getenv("KM_EVENT_EVERY");
        return v && *v ? std::atol(v) : 0L;
    }();
    static long n = 0;
    if (every > 0 && ++n % every == 0)
        return g_eventFired = true;
    return false;
}
__m128i PS2Runtime::Load128(uint8_t *, R5900Context *ctx, uint32_t a)
{
    std::fprintf(stderr, "unexpected Load128 (special address) %08X pc %08X\n", a, ctx ? ctx->pc : 0u);
    std::abort();
}
void PS2Runtime::Store128(uint8_t *, R5900Context *, uint32_t, __m128i)
{
    std::fprintf(stderr, "unexpected Store128 (special address)\n");
    std::abort();
}
uint8_t PS2Runtime::Load8(uint8_t *, R5900Context *, uint32_t a)
{
    std::fprintf(stderr, "unexpected Load8 (special address) %08X\n", a);
    std::abort();
}
uint16_t PS2Runtime::Load16(uint8_t *, R5900Context *, uint32_t a)
{
    std::fprintf(stderr, "unexpected Load16 (special address) %08X\n", a);
    std::abort();
}
uint32_t PS2Runtime::Load32(uint8_t *, R5900Context *ctx, uint32_t a)
{
    std::fprintf(stderr, "unexpected Load32 (special address) %08X at pc %08X\n", a, ctx ? ctx->pc : 0u);
    std::abort();
}
uint64_t PS2Runtime::Load64(uint8_t *, R5900Context *, uint32_t a)
{
    std::fprintf(stderr, "unexpected Load64 (special address) %08X\n", a);
    std::abort();
}
void PS2Runtime::Store32(uint8_t *, R5900Context *, uint32_t, uint32_t)
{
    std::fprintf(stderr, "unexpected Store32 (special address)\n");
    std::abort();
}
void PS2Runtime::Store8(uint8_t *, R5900Context *, uint32_t, uint8_t)
{
    std::fprintf(stderr, "unexpected Store8 (special address)\n");
    std::abort();
}
void PS2Runtime::Store16(uint8_t *, R5900Context *, uint32_t, uint16_t)
{
    std::fprintf(stderr, "unexpected Store16 (special address)\n");
    std::abort();
}
bool PS2Runtime::dispatchGuestBranch(uint8_t *, R5900Context *, uint32_t target, uint32_t, uint32_t, GuestBranchKind, const char *)
{
    std::fprintf(stderr, "unexpected indirect branch to 0x%08X\n", target);
    std::abort();
}
void PS2Runtime::Store64(uint8_t *, R5900Context *, uint32_t, uint64_t)
{
    std::fprintf(stderr, "unexpected Store64 (special address)\n");
    std::abort();
}
void PS2Runtime::SignalException(R5900Context *, PS2Exception)
{
    std::fprintf(stderr, "unexpected SignalException\n");
    std::abort();
}
void PS2Runtime::requestStop() { g_stopRequested = true; }
// func_00150F68's `break 7` (the natives decline before it): the recompiled function's only.
int g_breaks = 0;
void PS2Runtime::handleBreak(uint8_t *, R5900Context *) { ++g_breaks; }
// native.cpp is not linked: no entry observers here.
void kamite::native::runEntryObservers(uint32_t, uint8_t *, R5900Context *, PS2Runtime *) {}
// The draw list (draw_list.cpp: the walker's registry) is off here: the natives' registration is skipped.
namespace kamite::native::draw_list
{
    bool g_on = false;
    uint32_t g_queueCaller = 0u;
    uint64_t g_uploadsUnlisted = 0u;
    void listPackets(uint32_t, const uint32_t *, const uint32_t *, const uint64_t *, uint32_t, Source) {}
    void rewriting(uint32_t, uint32_t, uint32_t) {}
}

// The patch flags and host hooks the generated code reads (ps2_runtime.cpp's; not linked here): the TIM2 loader's
// texture_slots hook at 0x151C70, registered by texture_slots::install() and switched per call by the setups.
std::atomic<uint32_t> g_ps2xPatchFlags{0u};
namespace
{
    std::vector<std::string> g_flagNames;
    std::vector<std::pair<std::string, PS2Runtime::RecompiledFunction>> g_hostHooks;
}
uint32_t ps2xPatchFlagMask(const char *name)
{
    for (size_t i = 0; i < g_flagNames.size(); ++i)
        if (g_flagNames[i] == name)
            return 1u << i;
    g_flagNames.emplace_back(name);
    return 1u << (g_flagNames.size() - 1u);
}
void ps2xSetPatchFlag(const char *name, bool enabled)
{
    const uint32_t mask = ps2xPatchFlagMask(name);
    if (enabled)
        g_ps2xPatchFlags.fetch_or(mask);
    else
        g_ps2xPatchFlags.fetch_and(~mask);
}
bool ps2xPatchFlag(const char *name) { return (g_ps2xPatchFlags.load() & ps2xPatchFlagMask(name)) != 0u; }
void ps2xRegisterHostHook(const char *name, PS2Runtime::RecompiledFunction hook) { g_hostHooks.emplace_back(name, hook); }
PS2Runtime::RecompiledFunction ps2xHostHook(const char *name)
{
    for (const auto &[n, hook] : g_hostHooks)
        if (n == name)
            return hook;
    return nullptr;
}

// The generated JAL (ps2_runtime.cpp callGuestFunctionAs): the callee's slot (its recompiled function, or the shadow
// harness's entry when the nested checks route shadowed callees through it), the 8-cycle checkpoint first.
using SlotFunction = PS2Runtime::RecompiledFunction;
std::vector<std::pair<uint32_t, SlotFunction>> g_callees; // set in main: every recompiled function in the test
bool g_nestedCalls = false;                               // route callees that have a shadow slot to shadow::entry
bool g_nativeCallees = false; // bench: callees with a checked native run it (as in play), declines the recompiled code
bool runCalleeNative(uint8_t *rdram, R5900Context *ctx, uint32_t targetPc); // below, by the registry
SlotFunction g_ecossinSlot = &_sceVu0ecossin_0x30a5d0;    // the rung-2 nested test's switch
bool PS2Runtime::callGuestFunction(uint8_t *rdram, R5900Context *ctx, uint32_t targetPc, uint32_t, uint32_t fallthroughPc)
{
    SlotFunction fn = nullptr;
    for (const auto &[address, f] : g_callees)
        if (address == targetPc)
            fn = f;
    if (targetPc == 0x30A5D0u)
        fn = g_ecossinSlot;
    else if (g_nestedCalls && kamite::native::shadow::stats(targetPc))
        fn = &kamite::native::shadow::entry;
    if (!fn)
    {
        std::fprintf(stderr, "unexpected call of 0x%08X\n", targetPc);
        std::abort();
    }
    ctx->pc = targetPc;
    if (eeCheckpointDue(8u))
        return false;
    if (!g_nativeCallees || !runCalleeNative(rdram, ctx, targetPc))
        fn(rdram, ctx, this);
    return ctx->pc == fallthroughPc;
}
// The generated JALR (the pose's interpolator table, rung 4 M4): the same dispatch as a JAL (callGuestFunctionAs).
bool PS2Runtime::callGuestFunctionIndirect(uint8_t *rdram, R5900Context *ctx, uint32_t targetPc, uint32_t sourcePc,
                                           uint32_t fallthroughPc)
{
    return callGuestFunction(rdram, ctx, targetPc, sourcePc, fallthroughPc);
}

// native.cpp is not linked: collect the registrations here.
static std::vector<kamite::native::NativeFunction> g_natives;
void kamite::native::registerFunction(const NativeFunction &function) { g_natives.push_back(function); }
bool runCalleeNative(uint8_t *rdram, R5900Context *ctx, uint32_t targetPc)
{
    for (const kamite::native::NativeFunction &fn : g_natives)
        if (fn.address == targetPc && fn.checked)
        {
            alignas(64) static unsigned char storage[64]; // never dereferenced (eeCheckpointDue: the stub above)
            kamite::native::RealEnv env{rdram, reinterpret_cast<PS2Runtime *>(storage)};
            return kamite::native::runNative(fn, fn.runReal, env, ctx);
        }
    return false;
}

namespace
{
    using kamite::native::NativeFunction;
    using Recompiled = void (*)(uint8_t *, R5900Context *, PS2Runtime *);

    int g_failures = 0;
    void fail(const char *what)
    {
        if (++g_failures <= 20)
            std::printf("FAIL: %s\n", what);
    }

    // Two 128 MB backings (lazily committed) like the runtime's; tests use the first 1 MB and the coefficients' block.
    struct Region
    {
        uint32_t begin, size;
    };
    // + batch 2's fixed addresses: the texture manager D_004664A0 (its tables up to +0x3F8AB) and the GS table 0x4A5D80, the allocator 0x566E10, the view matrix pointer 0x5CAFF0,
    // 0x7476B0 / 0x747A2C / 0x747AA8, the order table's descriptors 0x755780...
    constexpr Region kRegions[] = {{0u, 1u << 20}, {0x3C3C00u, 0x100u}, {0x466000u, 0x40590u}, {0x566E00u, 0x20u},
                                   {0x5CAFF0u, 0x10u}, {0x747600u, 0x500u}, {0x755700u, 0x100u},
                                   {0x4F8000u, 0x18000u}, // batch 3: the frame allocator's areas around 0x506E10
                                   // step a: func_00154240's constants (D_003BD870..89F, D_004A6940) and the light set
                                   {0x3BD800u, 0x200u}, {0x4A6900u, 0x100u}, {0x604700u, 0x80u}, {0x61A800u, 0x200u},
                                   // the 0x14C7E8 batch: tanf's T table, the screen values D_003C1180 / 1190, D_00586B88
                                   {0x45EF00u, 0x100u}, {0x3C1100u, 0x100u}, {0x586B00u, 0x100u},
                                   {0x45EB00u, 0x400u}, // C4 chat: rem_pio2f's tables (two_over_pi 0x45EBD0, npio2_hw 0x45EEE8)
                                   // rung 4: Adjust_theta_vec's table (0x3BF110)
                                   {0x3BF100u, 0x60u}, {0x41EA00u, 0x40u}, // + MtxInitRotVec's / 0x147C88's switches, capVu0Cos's table (0x3BF140)
                                   {0x42C340u, 0x40u}, {0x41EE40u, 0x20u}, // + capVu0Atan2's table, 0x15A190's next
                                   {0x41EDF0u, 0x40u}, // M3: func_00156550's table
                                   {0x45F000u, 0x40u}, // M5: _LIB_VERSION (0x45F024)
                                   {0x41D600u, 0x100u},  // collision C3: the solids' corner tables (0x41D630 / 0x41D640)
                                   {0x5CAE50u, 0x1A0u}}; // C4: ChkLine's scroll D_005CAE50
    constexpr uint32_t usedBytes()
    {
        uint32_t total = 0;
        for (const Region &r : kRegions)
            total += r.size;
        return total;
    }
    constexpr uint32_t kUsed = usedBytes();
    uint8_t *backing()
    {
        void *p = mmap(nullptr, PS2_RDRAM_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        return static_cast<uint8_t *>(p);
    }
    uint8_t *g_ramA = backing(), *g_ramB = backing(), *g_ramC = backing(); // C: recorded footprints' scratch
    alignas(64) unsigned char g_runtimeStorage[64]; // never dereferenced by the stubs
    PS2Runtime *const g_rt = reinterpret_cast<PS2Runtime *>(g_runtimeStorage);

    std::mt19937_64 g_rng(0x6748524E61746976ull);

    uint32_t gameFloat()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 100u);
        const uint32_t sign = (g_rng() & 1u) << 31;
        float f;
        if (pick < 55)
            f = std::ldexp(static_cast<float>(g_rng() % 1000000u) / 1000000.0f + 0.5f, static_cast<int>(g_rng() % 24u) - 12);
        else if (pick < 70)
            f = static_cast<float>(static_cast<int>(g_rng() % 2001u) - 1000) / 8.0f; // round numbers, 0
        else if (pick < 78)
            f = (pick & 1) ? 1.0f : 0.0f;
        else if (pick < 85)
        {
            const uint32_t bits = static_cast<uint32_t>(g_rng()) & 0x007FFFFFu; // a denormal (or 0)
            return sign | bits;
        }
        else if (pick < 92)
            f = std::ldexp(1.0f + static_cast<float>(g_rng() % 1000u) / 1000.0f, static_cast<int>(g_rng() % 40u) + 20);
        else if (pick < 96)
            return sign | (0x5E7FFFF0u + static_cast<uint32_t>(g_rng() % 0x20u)); // either side of the 2^62 limit
        else if (pick < 98)
            return sign | 0x7F7FFFFFu; // FLT_MAX
        else
            return sign | (0x7F800000u | (static_cast<uint32_t>(g_rng()) & 0x7FFFFFu)); // exponent 255
        uint32_t bits;
        std::memcpy(&bits, &f, 4);
        return bits | sign;
    }
    // Mostly ordinary values (what the game passes), sometimes the specials above.
    uint32_t inputFloat(bool wild)
    {
        if (wild)
            return gameFloat();
        float f = std::ldexp(static_cast<float>(g_rng() % 2000001u) / 1000000.0f - 1.0f, static_cast<int>(g_rng() % 12u) - 4);
        uint32_t bits;
        std::memcpy(&bits, &f, 4);
        return bits;
    }

    void randomContext(R5900Context &ctx)
    {
        auto *bytes = reinterpret_cast<uint8_t *>(&ctx);
        for (size_t i = 0; i < sizeof(ctx); ++i)
            bytes[i] = static_cast<uint8_t>(g_rng());
        std::memset(&ctx.r[0], 0, 16);
        const float vf0[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // VU0's constant register
        std::memcpy(&ctx.vu0_vf[0], vf0, 16);
    }
    // An angle as the game passes them (radians), sometimes -0, a denormal, or past the natives' limits.
    float angle()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 100u);
        float f;
        if (pick < 80)
            f = (static_cast<float>(g_rng() % 2000001u) / 1000000.0f - 1.0f) * 7.0f;
        else if (pick < 84)
            f = 0.0f;
        else if (pick < 88)
            return -0.0f;
        else if (pick < 91)
        {
            uint32_t bits = (static_cast<uint32_t>(g_rng()) & 0x807FFFFFu); // a denormal
            std::memcpy(&f, &bits, 4);
        }
        else if (pick < 96)
            f = (static_cast<float>(g_rng() % 2000001u) / 1000000.0f - 1.0f) * 40.0f; // some past 16 / 32
        else
        {
            const uint32_t bits = gameFloat();
            std::memcpy(&f, &bits, 4);
        }
        return f;
    }
    void setGpr(R5900Context &ctx, int reg, uint32_t value)
    {
        const int64_t wide = static_cast<int32_t>(value);
        std::memcpy(&ctx.r[reg], &wide, 8); // upper doubleword: random, as a real register may hold
    }
    void fillFloats(uint8_t *ram, uint32_t address, int count, bool wild)
    {
        for (int i = 0; i < count; ++i)
        {
            const uint32_t v = inputFloat(wild);
            std::memcpy(ram + address + 4u * i, &v, 4);
        }
    }

    // One call's setup: argument registers and RAM contents, the same in both backings.
    struct Call
    {
        R5900Context ctx;
        int dueAt;
    };

    void setU32(uint32_t at, uint32_t v)
    {
        std::memcpy(g_ramA + at, &v, 4);
        std::memcpy(g_ramB + at, &v, 4);
    }
    void randomBytes(uint32_t at, uint32_t size)
    {
        for (uint32_t i = 0; i < size; ++i)
            g_ramA[at + i] = static_cast<uint8_t>(g_rng());
        std::memcpy(g_ramB + at, g_ramA + at, size);
    }

    // Rung 3's batch 1 on top of the libvu0 setup: a stack (sp, its frame's old bytes random), a3, sometimes a zero
    // vector, a broken vf0, inputs in the frame; the queue's tables (descriptors, slots, tails, the frame half word).
    void setupBatch1(const NativeFunction &fn, Call &call, bool wild, uint32_t base, uint32_t seg)
    {
        const uint32_t sp = 0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u);
        randomBytes(sp - 0x100u, 0x100u);
        setGpr(call.ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        setGpr(call.ctx, 7, (base + 0x300u) | seg);
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
        if (pick == 0)
            std::memset(g_ramA + base + 0x100u, 0, 16), std::memcpy(g_ramB + base + 0x100u, g_ramA + base + 0x100u, 16);
        else if (pick == 1)
            std::memset(g_ramA + base + 0x200u, 0, 16), std::memcpy(g_ramB + base + 0x200u, g_ramA + base + 0x200u, 16);
        else if (pick == 2 && wild)
        {
            const float two = 2.0f;
            std::memcpy(reinterpret_cast<uint8_t *>(&call.ctx.vu0_vf[0]) + 12, &two, 4);
        }
        else if (pick == 3)
            setGpr(call.ctx, 5 + static_cast<int>(g_rng() % 3u), (sp - 0x40u) | seg); // an input inside the frame
        else if (pick == 4)
            setGpr(call.ctx, 4, (sp - 0x20u) | seg); // the output inside the frame
        else if (pick == 5)
            setGpr(call.ctx, 4, ((base + 0x104u) | seg)); // unaligned out
        if (fn.address == 0x30A978u && g_rng() % 2u) // NormalLightMatrix: light w lanes as the game has them
            for (uint32_t v = 0x100u; v <= 0x300u; v += 0x100u)
                setU32(base + v + 12u, 0u);

        if (fn.address != 0x14FF00u && fn.address != 0x31A650u && fn.address != 0x31A600u)
            return;
        // The queue: the frame half word, a table at base (descriptors at +0xB00 + 8 * index + 4 * half, indexes -2..11),
        // descriptors at 0x40000 + 0x40 * k (+0 slots, +0x20 the first index), slots at 0x50000, tails at 0x60000.
        setU32(0x7476B0u, static_cast<uint32_t>(g_rng()));
        const uint32_t mirror = (g_rng() % 4u == 0u) ? 0x20000000u : 0u;
        for (int i = -4; i < 24; ++i)
            setU32(base + 0xB00u + static_cast<uint32_t>(4 * i), (0x40000u + 0x40u * static_cast<uint32_t>(g_rng() % 16u)) | mirror);
        for (uint32_t k = 0; k < 16; ++k)
        {
            setU32(0x40000u + 0x40u * k, (0x50000u + 0x100u * static_cast<uint32_t>(g_rng() % 8u)) | mirror);
            setU32(0x40000u + 0x40u * k + 0x20u, static_cast<uint32_t>(g_rng() % 24u));
        }
        randomBytes(0x50000u, 0x1000u);
        randomBytes(0x60000u, 0x200u);
        const uint32_t index = static_cast<uint32_t>(static_cast<int>(g_rng() % 14u) - 2); // some >= 10, some negative
        const uint32_t tail = 0x60000u + 8u * static_cast<uint32_t>(g_rng() % 32u);
        const uint32_t tail2 = (g_rng() % 2u) ? 0u : 0x60100u + 8u * static_cast<uint32_t>(g_rng() % 32u);
        const uint64_t order = (g_rng() % 8u == 0u) ? g_rng() : g_rng() % 32u; // an index (sometimes a huge one)
        if (fn.address == 0x14FF00u)
        {
            setGpr(call.ctx, 4, (0x40000u + 0x40u * static_cast<uint32_t>(g_rng() % 16u)) | mirror);
            std::memcpy(&call.ctx.r[5], &order, 8);
            setGpr(call.ctx, 6, 0x00ABC000u + static_cast<uint32_t>(g_rng() % 0x1000u) * 16u);
            setGpr(call.ctx, 7, (g_rng() % 8u == 0u) ? 0x50000u + 0x100u * static_cast<uint32_t>(g_rng() % 8u) : tail);
            return;
        }
        setGpr(call.ctx, 4, base | mirror);
        setGpr(call.ctx, 5, index);
        std::memcpy(&call.ctx.r[6], &order, 8);
        setGpr(call.ctx, 7, tail);
        setGpr(call.ctx, 8, tail2); // 0 half the time: the last tag is then a3's
    }

    // ---- rung 3, step a, batch 2: each function's tables, lists and arguments --------------------------------------
    void setU64(uint32_t at, uint64_t v)
    {
        std::memcpy(g_ramA + at, &v, 8);
        std::memcpy(g_ramB + at, &v, 8);
    }
    void setByte(uint32_t at, uint8_t v) { g_ramA[at] = g_ramB[at] = v; }
    void floatsAt(uint32_t at, int count, bool wild)
    {
        fillFloats(g_ramA, at, count, wild);
        std::memcpy(g_ramB + at, g_ramA + at, 4u * static_cast<uint32_t>(count));
    }
    void setFloat(uint32_t at, float f)
    {
        uint32_t bits;
        std::memcpy(&bits, &f, 4);
        setU32(at, bits);
    }
    void setGpr64(R5900Context &ctx, int reg, uint64_t value) { std::memcpy(&ctx.r[reg], &value, 8); }
    // A GS table index as the code sees it (andi 0xFF, bltz): mostly small, sometimes negative or with upper bits.
    uint64_t gsIndex()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
        if (pick == 0)
            return static_cast<uint64_t>(-static_cast<int64_t>(1 + g_rng() % 4u));
        if (pick == 1)
            return g_rng(); // anything
        return g_rng() % 300u;
    }
    // The order table at 0x754C80 the texture builders queue into (descriptors at +0xB00, as setupBatch1's).
    void orderTable(uint32_t mirror)
    {
        setU32(0x7476B0u, static_cast<uint32_t>(g_rng()));
        for (int i = -4; i < 24; ++i)
            setU32(0x755780u + static_cast<uint32_t>(4 * i), (0x40000u + 0x40u * static_cast<uint32_t>(g_rng() % 16u)) | mirror);
        for (uint32_t k = 0; k < 16; ++k)
        {
            setU32(0x40000u + 0x40u * k, (0x50000u + 0x100u * static_cast<uint32_t>(g_rng() % 8u)) | mirror);
            setU32(0x40000u + 0x40u * k + 0x20u, static_cast<uint32_t>(g_rng() % 24u));
        }
        randomBytes(0x50000u, 0x1000u);
    }
    // A mesh list from model + 0x25C (next at +0x404, the countdown byte at +0x385); its nodes.
    uint32_t g_meshSpacing = 0;
    int meshList(uint32_t model, uint32_t seg, bool cycles, bool zeroBytes)
    {
        const int n = static_cast<int>(g_rng() % 7u);
        const uint32_t spacing = g_meshSpacing = (g_rng() % 3u == 0u) ? 0x420u : (g_rng() % 4u == 0u) ? 0x100u : 0x800u;
        const uint32_t first = 0x30000u + 0x40u * static_cast<uint32_t>(g_rng() % 8u);
        for (int i = 0; i < n; ++i)
        {
            const uint32_t node = first + spacing * static_cast<uint32_t>(i);
            setU32(node + 0x404u, i + 1 < n ? (node + spacing) | seg : 0u);
            setByte(node + 0x385u, (zeroBytes && g_rng() % 30u == 0u) ? 0u : static_cast<uint8_t>(1u + g_rng() % 4u));
        }
        if (cycles && n > 0 && g_rng() % 4u == 0u)
            setU32(first + spacing * static_cast<uint32_t>(n - 1) + 0x404u, (first + spacing * static_cast<uint32_t>(g_rng() % n)) | seg);
        setU32(model + 0x25Cu, n ? first | seg : 0u);
        return n;
    }

    // The end of a texture cache table: every slot from `from` down to the kind's boundary cleared to -1, as the game
    // keeps them (func_00151398's insert writes the new entry over the -1 and none below it: a table with one -1 sent a
    // later lookup in the same call scanning into the RAM below, down past 0; found by the rung-4 batch-3 chat, Nov 27).
    void textureTableEnd(uint32_t w, uint64_t type, uint32_t from)
    {
        const uint32_t boundary = w + (type == 2u ? 0x3C9A0u : type == 1u ? 0x3D300u : 0x3C040u);
        for (uint32_t at = from; at >= boundary; at -= 0x10u)
            setU32(at, 0xFFFFFFFFu);
    }

    // A texture manager's cache table at w (func_00151398's layout): entries {name, b, c, v} from the kind's start
    // down; a hit (v < maxBlock) or, 1 in 6, a full table with no hit (the original returns 0 then; a miss in a table
    // that isn't full makes it insert and call the upload builders, which the test doesn't have).
    void textureTable(uint32_t w, uint64_t &name, uint64_t &type, uint32_t maxBlock)
    {
        const uint32_t kindPick = static_cast<uint32_t>(g_rng() % 6u);
        type = kindPick < 2 ? 2u : kindPick < 4 ? 1u : kindPick == 4 ? 0u : g_rng();
        const uint32_t start = w + (type == 2u ? 0x3D2F0u : type == 1u ? 0x3DC50u : 0x3C990u);
        const uint32_t boundary = w + (type == 2u ? 0x3C9A0u : type == 1u ? 0x3D300u : 0x3C040u);
        const bool full = g_rng() % 6u == 0u;
        const uint32_t n = full ? (start - boundary) / 0x10u : 1u + static_cast<uint32_t>(g_rng() % 24u);
        std::vector<uint32_t> names(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            names[i] = g_rng() % 8u == 0u ? 0x80000000u | static_cast<uint32_t>(g_rng()) : static_cast<uint32_t>(g_rng() % 0x7FFFFFu);
            const uint32_t at = start - 0x10u * i;
            setU32(at, names[i]);
            setU32(at + 4u, static_cast<uint32_t>(g_rng()));
            setU32(at + 8u, static_cast<uint32_t>(g_rng()));
            setU32(at + 12u, static_cast<uint32_t>(g_rng() % maxBlock));
        }
        textureTableEnd(w, type, start - 0x10u * n); // the end (at the boundary when full)
        name = names[g_rng() % n];
        if (full)
            name = 0xFFFFFFF0u; // in no entry (the random names stay below 0x7FFFFF or carry bit 31 with others)
        name = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(name))); // as the callers pass it
        if (full && g_rng() % 2u == 0u)
            name = names[g_rng() % n] ^ (1ull << 40); // upper bits no lw gives: never equal (a miss)
    }

    // ---- batches 3-4b: the texture cache's misses ------------------------------------------------------------------
    void setU16(uint32_t at, uint16_t v)
    {
        std::memcpy(g_ramA + at, &v, 2);
        std::memcpy(g_ramB + at, &v, 2);
    }
    // The fixed tables the builders read: the TIM / TM formats -> PSM (0x41ED68 / 80 / 98, the ELF's: 2 1 0 0x14 0x13
    // 0; a picture type of 0 or 7 reads either neighbour) and Tim2CalcBufWidth's (0x309C30) jump table (0x4502E0).
    void textureTables()
    {
        static const uint32_t jump[59] = {
            0x309C54u,0x309C54u,0x309C54u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C54u,
            0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C70u,0x309C70u,0x309C94u,
            0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C54u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,
            0x309C94u,0x309C94u,0x309C94u,0x309C54u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,
            0x309C54u,0x309C94u,0x309C94u,0x309C94u,0x309C54u,0x309C54u,0x309C54u,0x309C94u,0x309C94u,0x309C94u,0x309C94u,
            0x309C94u,0x309C94u,0x309C94u,0x309C54u};
        for (uint32_t i = 0; i < 59u; ++i)
            setU32(0x4502E0u + 4u * i, jump[i]);
        static const uint32_t formats[6] = {2u, 1u, 0u, 0x14u, 0x13u, 0u};
        for (uint32_t table : {0x41ED68u, 0x41ED80u, 0x41ED98u})
            for (uint32_t i = 0; i < 6u; ++i)
                setU32(table + 4u * i, formats[i]);
        setU32(0x41ED64u, g_rng() % 2u ? 0x13u : 0x3Bu + static_cast<uint32_t>(g_rng() % 4u)); // type 0's PSM
        setU32(0x41EDB0u, g_rng() % 2u ? 0x2Cu : 0x80000000u);                                // type 7 of the TM table
        setU32(0x41EA50u, 0x00323354u), setU32(0x41EA54u, 0u), setU32(0x41EA58u, 0x00324D54u), setU32(0x41EA5Cu, 0u); // "T32", "TM2"
    }
    // A texture manager at w: the uploads' object (its record counter at +0x3C, the next records' old bytes), the VRAM
    // cursors (+0x3DC60..), the register cursor and the upload counts (+0x3F8A8 / AA / AB), the GS flag, the order table.
    void textureManager(uint32_t w)
    {
        textureTables();
        orderTable((g_rng() % 4u == 0u) ? 0x20000000u : 0u);
        setU32(0x747A2Cu, g_rng() % 8u == 0u ? 0x800u : static_cast<uint32_t>(g_rng()) & ~0x800u);
        const uint32_t records = g_rng() % 16u == 0u ? 0x280u - static_cast<uint32_t>(g_rng() % 3u)
                                                    : static_cast<uint32_t>(g_rng() % 0x270u);
        setU32(w + 0x3Cu, records);
        const uint32_t from = w + 0x40u + std::min(records, 0x27Fu) * 0x180u;
        randomBytes(from, std::min(0x180u * 8u, w + 0x3C040u - from));
        for (uint32_t k = 0; k < 9u; ++k)
            setU32(w + 0x3DC60u + 4u * k, (k % 3u == 1u ? 0x1C20u : 0x2800u) + static_cast<uint32_t>(g_rng() % 0x400u));
        setU32(w + 0x3F8A8u, static_cast<uint32_t>(g_rng() % 0x100u) | (static_cast<uint32_t>(g_rng()) & 0xFFFF0000u));
        ps2xSetPatchFlag("texture_slots", g_rng() % 4u != 0u);
    }
    // A TIM picture header (0x30 bytes) at p: its type (1-5, sometimes 0 / 6 / 7), size, header size, CLUT size,
    // GsTex0 (random).
    void timPicture(uint32_t p)
    {
        randomBytes(p, 0x30u);
        setByte(p + 0x13u, g_rng() % 16u == 0u ? static_cast<uint8_t>(g_rng() % 8u) : static_cast<uint8_t>(1u + g_rng() % 5u));
        const uint32_t sizes = static_cast<uint32_t>(g_rng() % 16u);
        setU16(p + 0x14u, sizes == 0 ? static_cast<uint16_t>(g_rng() % 2048u) : static_cast<uint16_t>(1u << (g_rng() % 11u)));
        setU16(p + 0x16u, sizes == 1 ? static_cast<uint16_t>(g_rng() % 2048u) : static_cast<uint16_t>(1u << (g_rng() % 11u)));
        setU16(p + 0xCu, g_rng() % 8u == 0u ? static_cast<uint16_t>(g_rng() % 0x100u) : 0x30u);
        setU32(p + 4u, g_rng() % 3u == 0u ? 0x40u : g_rng() % 2u ? 0x400u : static_cast<uint32_t>(g_rng() % 0x1000u));
        setU32(p + 8u, g_rng() % 8u == 0u ? static_cast<uint32_t>(g_rng()) : static_cast<uint32_t>(g_rng() % 0x80000u));
    }
    // A texture file of class `kind` at f (0 TIM2, 1 TIM3, 2 the game's pack, 3 TM), as func_00151630 classifies them.
    void textureFile(int kind, uint32_t f)
    {
        randomBytes(f, 0x20u);
        switch (kind)
        {
        case 0:
        case 1:
        {
            const bool tim3 = kind == 1 || g_rng() % 4u == 0u;
            setByte(f, 'T'), setByte(f + 1u, 'I'), setByte(f + 2u, 'M'), setByte(f + 3u, tim3 ? '3' : '2');
            if (kind == 1)
            {
                setByte(f + 5u, 6u);
                timPicture(f + 0x10u);
                return;
            }
            const uint8_t format = g_rng() % 2u ? 0u : static_cast<uint8_t>(1u + g_rng() % 5u); // a TIM3 here: not 6
            setByte(f + 5u, format);
            const uint32_t n = g_rng() % 10u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 4u);
            setU16(f + 6u, static_cast<uint16_t>(n));
            for (uint32_t i = 0; i < n; ++i)
                timPicture(f + (format ? 0x80u : 0x10u) + 0x30u * i);
            return;
        }
        case 3:
        {
            setByte(f, 'T'), setByte(f + 1u, 'M');
            setByte(f + 3u, static_cast<uint8_t>(0x34u + g_rng() % 0x40u)); // not '2' / '3'
            const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
            setU32(f + 4u, pick == 0 ? 0x100u : (1u + static_cast<uint32_t>(g_rng() % 4u)) |
                                                    (pick == 1 ? static_cast<uint32_t>(g_rng()) & 0xFFFFFF00u : 0u));
            setU32(f + 0xCu, static_cast<uint32_t>(g_rng() % 0x200000u));
            for (uint32_t i = 0; i < 256u; ++i)
                setU32(f + 0x10u + 4u * i, 0x400u + 0x40u * (i % 8u));
            for (uint32_t i = 0; i < 8u; ++i)
                timPicture(f + 0x410u + 0x40u * i);
            return;
        }
        default:
        {
            // the pack: +0 the entry count (bit 31: relocated), +4 / +6 its size, +8 / +0xC the holders' sections,
            // +0x10 / +0x12 their counts, entries of 0x18 from +0x18, packets of 0x60 from +0x200
            const bool relocated = g_rng() % 2u == 0u;
            const uint32_t entries = g_rng() % 8u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 5u);
            setU32(f, entries | (relocated ? 0x80000000u : 0u));
            setU16(f + 4u, static_cast<uint16_t>(g_rng() % 2u ? 1u << (g_rng() % 10u) : g_rng()));
            setU16(f + 6u, static_cast<uint16_t>(g_rng() % 2u ? 1u << (g_rng() % 10u) : g_rng()));
            setU32(f + 8u, 0x100u), setU32(f + 0xCu, 0x180u);
            const uint32_t n1 = static_cast<uint32_t>(g_rng() % 5u), n2 = static_cast<uint32_t>(g_rng() % 4u);
            setU16(f + 0x10u, static_cast<uint16_t>(n1)), setU16(f + 0x12u, static_cast<uint16_t>(n2));
            randomBytes(f + 0x18u, 0x18u * 5u);
            randomBytes(f + 0x100u, 0x100u);
            randomBytes(f + 0x200u, 0x60u * 7u);
            for (uint32_t j = 0; j < 7u; ++j)
            {
                const bool second = j >= 4u;
                const uint32_t holder = second ? f + 0x180u + 0x10u * (j - 4u) : f + 0x100u + 0x10u * j;
                const uint32_t packet = f + 0x200u + 0x60u * static_cast<uint32_t>(g_rng() % 7u);
                setU32(holder + 4u, relocated ? packet : packet - (second ? f + 0x180u : f + 0x100u));
            }
            return;
        }
        }
    }
    // The table of type `type` in the manager at w with room left and no entry named `name` (a miss that inserts).
    void textureMissTable(uint32_t w, uint64_t type, uint32_t name)
    {
        const uint32_t start = w + (type == 2u ? 0x3D2F0u : type == 1u ? 0x3DC50u : 0x3C990u);
        const uint32_t n = static_cast<uint32_t>(g_rng() % 24u);
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t at = start - 0x10u * i;
            uint32_t v = static_cast<uint32_t>(g_rng() % 0x7FFFFFu);
            if (v == name)
                ++v;
            setU32(at, v), setU32(at + 4u, static_cast<uint32_t>(g_rng())), setU32(at + 8u, static_cast<uint32_t>(g_rng()));
            setU32(at + 12u, static_cast<uint32_t>(g_rng() % 0x10000u));
        }
        setU32(start - 0x10u * n, 0xFFFFFFFFu);
        randomBytes(start - 0x10u * n + 4u, 12u); // the new entry's old bytes
    }
    uint32_t textureFileAt() { return 0xD0000u + 0x800u * static_cast<uint32_t>(g_rng() % 16u); }
    uint64_t textureType()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        return pick < 3 ? 2u : pick < 5 ? 1u : pick < 7 ? 0u : g_rng();
    }

    // tanf's medium / huge paths (|x| past 3pi/4; the natives decline them, the original runs them): __ieee754_rem_pio2f and
    // __kernel_rem_pio2f read two_over_pi (0x45EBD0, 198 words), npio2_hw (0x45EEE8, 32), the constants after it,
    // init_jk (0x45EF90) and PIo2 (0x45EFA0, 11): the ELF's values, 0x45EBD0..0x45EFCB. Without them (zeros: jk = 0) the
    // kernel's loops overran its frame and the original went to a special address (C4 chat, Nov 28: the full run's nested
    // cModel_Tag_set_rate, and KM_ONLY=cModel_Tag_set_rate within 300k).
    void tanTables()
    {
        static constexpr uint32_t kRemPio2f[255] = {
            0x000000A2u, 0x000000F9u, 0x00000083u, 0x0000006Eu, 0x0000004Eu, 0x00000044u, 0x00000015u, 0x00000029u,
            0x000000FCu, 0x00000027u, 0x00000057u, 0x000000D1u, 0x000000F5u, 0x00000034u, 0x000000DDu, 0x000000C0u,
            0x000000DBu, 0x00000062u, 0x00000095u, 0x00000099u, 0x0000003Cu, 0x00000043u, 0x00000090u, 0x00000041u,
            0x000000FEu, 0x00000051u, 0x00000063u, 0x000000ABu, 0x000000DEu, 0x000000BBu, 0x000000C5u, 0x00000061u,
            0x000000B7u, 0x00000024u, 0x0000006Eu, 0x0000003Au, 0x00000042u, 0x0000004Du, 0x000000D2u, 0x000000E0u,
            0x00000006u, 0x00000049u, 0x0000002Eu, 0x000000EAu, 0x00000009u, 0x000000D1u, 0x00000092u, 0x0000001Cu,
            0x000000FEu, 0x0000001Du, 0x000000EBu, 0x0000001Cu, 0x000000B1u, 0x00000029u, 0x000000A7u, 0x0000003Eu,
            0x000000E8u, 0x00000082u, 0x00000035u, 0x000000F5u, 0x0000002Eu, 0x000000BBu, 0x00000044u, 0x00000084u,
            0x000000E9u, 0x0000009Cu, 0x00000070u, 0x00000026u, 0x000000B4u, 0x0000005Fu, 0x0000007Eu, 0x00000041u,
            0x00000039u, 0x00000091u, 0x000000D6u, 0x00000039u, 0x00000083u, 0x00000053u, 0x00000039u, 0x000000F4u,
            0x0000009Cu, 0x00000084u, 0x0000005Fu, 0x0000008Bu, 0x000000BDu, 0x000000F9u, 0x00000028u, 0x0000003Bu,
            0x0000001Fu, 0x000000F8u, 0x00000097u, 0x000000FFu, 0x000000DEu, 0x00000005u, 0x00000098u, 0x0000000Fu,
            0x000000EFu, 0x0000002Fu, 0x00000011u, 0x0000008Bu, 0x0000005Au, 0x0000000Au, 0x0000006Du, 0x0000001Fu,
            0x0000006Du, 0x00000036u, 0x0000007Eu, 0x000000CFu, 0x00000027u, 0x000000CBu, 0x00000009u, 0x000000B7u,
            0x0000004Fu, 0x00000046u, 0x0000003Fu, 0x00000066u, 0x0000009Eu, 0x0000005Fu, 0x000000EAu, 0x0000002Du,
            0x00000075u, 0x00000027u, 0x000000BAu, 0x000000C7u, 0x000000EBu, 0x000000E5u, 0x000000F1u, 0x0000007Bu,
            0x0000003Du, 0x00000007u, 0x00000039u, 0x000000F7u, 0x0000008Au, 0x00000052u, 0x00000092u, 0x000000EAu,
            0x0000006Bu, 0x000000FBu, 0x0000005Fu, 0x000000B1u, 0x0000001Fu, 0x0000008Du, 0x0000005Du, 0x00000008u,
            0x00000056u, 0x00000003u, 0x00000030u, 0x00000046u, 0x000000FCu, 0x0000007Bu, 0x0000006Bu, 0x000000ABu,
            0x000000F0u, 0x000000CFu, 0x000000BCu, 0x00000020u, 0x0000009Au, 0x000000F4u, 0x00000036u, 0x0000001Du,
            0x000000A9u, 0x000000E3u, 0x00000091u, 0x00000061u, 0x0000005Eu, 0x000000E6u, 0x0000001Bu, 0x00000008u,
            0x00000065u, 0x00000099u, 0x00000085u, 0x0000005Fu, 0x00000014u, 0x000000A0u, 0x00000068u, 0x00000040u,
            0x0000008Du, 0x000000FFu, 0x000000D8u, 0x00000080u, 0x0000004Du, 0x00000073u, 0x00000027u, 0x00000031u,
            0x00000006u, 0x00000006u, 0x00000015u, 0x00000056u, 0x000000CAu, 0x00000073u, 0x000000A8u, 0x000000C9u,
            0x00000060u, 0x000000E2u, 0x0000007Bu, 0x000000C0u, 0x0000008Cu, 0x0000006Bu, 0x3FC90F00u, 0x40490F00u,
            0x4096CB00u, 0x40C90F00u, 0x40FB5300u, 0x4116CB00u, 0x412FED00u, 0x41490F00u, 0x41623100u, 0x417B5300u,
            0x418A3A00u, 0x4196CB00u, 0x41A35C00u, 0x41AFED00u, 0x41BC7E00u, 0x41C90F00u, 0x41D5A000u, 0x41E23100u,
            0x41EEC200u, 0x41FB5300u, 0x4203F200u, 0x420A3A00u, 0x42108300u, 0x4216CB00u, 0x421D1400u, 0x42235C00u,
            0x4229A500u, 0x422FED00u, 0x42363600u, 0x423C7E00u, 0x4242C700u, 0x42490F00u, 0x00000000u, 0x3F000000u,
            0x43800000u, 0x3F22F984u, 0x3FC90F80u, 0x37354443u, 0x37354400u, 0x2E85A308u, 0x2E85A300u, 0x248D3132u,
            0x00000004u, 0x00000007u, 0x00000009u, 0x00000000u, 0x3FC90000u, 0x39F00000u, 0x37DA0000u, 0x33A20000u,
            0x2E840000u, 0x2B500000u, 0x27C20000u, 0x22D00000u, 0x1FC40000u, 0x1BC60000u, 0x17440000u,
        };
        for (uint32_t k = 0; k < 255u; ++k)
            setU32(0x45EBD0u + 4u * k, kRemPio2f[k]);
    }
    void setupBatch2(const NativeFunction &fn, Call &call, bool wild, uint32_t base, uint32_t seg)
    {
        R5900Context &ctx = call.ctx;
        uint32_t sp;
        std::memcpy(&sp, &ctx.r[29], 4);
        sp &= 0x1FFFFFFu;
        const uint32_t mirror = (g_rng() % 4u == 0u) ? 0x20000000u : 0u;
        switch (fn.address)
        {
        case 0x155D60u:
        {
            const uint32_t pick = static_cast<uint32_t>(g_rng() % 20u);
            // a 0 byte spins the original ~4G times: only when a checkpoint stops it early
            setByte(base + 0x385u, pick == 0 && call.dueAt ? 0u : pick == 1 ? 255u : static_cast<uint8_t>(1u + g_rng() % 6u));
            setGpr(ctx, 4, base | seg);
            setGpr64(ctx, 5, g_rng());
            setGpr(ctx, 6, (g_rng() % 8u == 0u) ? 0xFFFFFFFFu : static_cast<uint32_t>(g_rng() % 4u));
            return;
        }
        case 0x14B6F8u:
        {
            const int n = meshList(base, seg, true, false);
            setGpr(ctx, 4, base | seg);
            if (g_rng() % 16u == 0u)
                setGpr64(ctx, 5, (g_rng() << 32) | static_cast<uint32_t>(g_rng() % 10u)); // upper bits: no cycle wanted
            else
                setGpr64(ctx, 5, g_rng() % static_cast<uint64_t>(n + 3));
            uint64_t index;
            std::memcpy(&index, &ctx.r[5], 8);
            if (((index >> 32) != 0u || static_cast<uint32_t>(index) == 0u) && n > 0)
                meshList(base, seg, false, false); // rebuilt without a cycle
            return;
        }
        case 0x14D768u:
        {
            meshList(base, seg, false, call.dueAt != 0);
            setGpr(ctx, 4, base | seg);
            setGpr64(ctx, 5, g_rng());
            // nodes 0x100 apart: index 7 writes over the next node's link (the native declines; the original would
            // follow a garbage pointer): a 0 then, which ends the list
            const uint32_t index = static_cast<uint32_t>(g_rng() % 12u);
            if (g_meshSpacing == 0x100u && index >= 7u)
                setGpr64(ctx, 5, 0u);
            setGpr(ctx, 6, index);
            return;
        }
        case 0x15B0F0u:
        {
            const uint32_t half = static_cast<uint32_t>(g_rng());
            setU32(0x7476B0u, half);
            // the pointer below this half's limit (0x506E10 / 0x566E10) by up to 0x60000: room for most sizes, full for
            // some (Nov 23: it sat at or past the limit, so nearly every call was "full" and a wrong size went unseen)
            const uint32_t limit = 0x506E10u + (half & 1u) * 0x60000u;
            setU32(0x566E10u, limit - static_cast<uint32_t>(g_rng() % 0x60010u));
            setGpr(ctx, 4, (g_rng() % 8u == 0u) ? static_cast<uint32_t>(g_rng()) : static_cast<uint32_t>(g_rng() % 0x2000u));
            return;
        }
        case 0x155AE8u:
        case 0x155BE8u:
        case 0x155C68u:
            randomBytes(0x4A5D80u, 0x808u);
            setGpr64(ctx, fn.address == 0x155C68u ? 6 : 5, gsIndex());
            if (fn.address == 0x155AE8u)
            {
                setGpr(ctx, 4, base | seg);
                setGpr(ctx, 6, static_cast<uint32_t>(g_rng() % 4u));
            }
            else if (fn.address == 0x155BE8u)
            {
                setGpr(ctx, 4, base | seg);
                setGpr(ctx, 6, static_cast<uint32_t>(g_rng() % 8u));
                for (uint32_t k = 0; k < 8; ++k)
                    setU32(base + 0x220u + 4u * k, (0x60000u + 0x80u * static_cast<uint32_t>(g_rng() % 16u)) | seg);
            }
            else
            {
                setGpr(ctx, 4, (base + 8u * static_cast<uint32_t>(g_rng() % 32u)) | seg);
                setGpr(ctx, 5, (base + 8u * static_cast<uint32_t>(g_rng() % 32u)) | seg);
            }
            return;
        case 0x150DC8u:
        case 0x150F68u:
        case 0x151168u:
        {
            orderTable(mirror);
            const uint32_t pick = static_cast<uint32_t>(g_rng() % 12u);
            setU32(base + 0x3Cu, pick == 0 ? 0x280u : pick == 1 ? 0x27Fu : static_cast<uint32_t>(g_rng() % 12u));
            setU32(0x747A2Cu, static_cast<uint32_t>(g_rng()) & ((g_rng() % 4u == 0u) ? ~0u : ~0x800u));
            const uint64_t kind = g_rng() % 6u;
            const uint32_t sign = (g_rng() % 4u == 0u) ? 0xFFFFFFFFu : static_cast<uint32_t>(g_rng() % 2u);
            setGpr(ctx, 4, base | seg);
            if (fn.address == 0x150DC8u)
            {
                const uint32_t tex = 0x70000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u);
                randomBytes(0x70000u, 0x1000u);
                setU32(base + 0x304u, tex | seg);
                setGpr(ctx, 5, (base + 0x300u) | seg);
                setGpr(ctx, 6, static_cast<uint32_t>(g_rng()));
                setGpr(ctx, 7, sign);
                setGpr64(ctx, 8, kind);
                return;
            }
            setU32(sp, static_cast<uint32_t>(kind)); // the kind, on the caller's stack
            const uint32_t formats[6] = {0u, 0x13u, 0x14u, static_cast<uint32_t>(g_rng() % 30u), 0xFFFFFFFFu, 0x13u};
            setGpr(ctx, 5, static_cast<uint32_t>(g_rng()));
            setGpr(ctx, 6, formats[g_rng() % 6u]);
            setGpr(ctx, 7, static_cast<uint32_t>(g_rng()));
            setGpr64(ctx, 8, g_rng());
            setGpr(ctx, 9, (g_rng() % 10u == 0u) ? 0u : static_cast<uint32_t>(g_rng() % 1024u) - (g_rng() % 8u == 0u ? 512u : 0u));
            setGpr(ctx, 10, static_cast<uint32_t>(g_rng() % 1024u) - (g_rng() % 8u == 0u ? 512u : 0u));
            setGpr(ctx, 11, sign);
            return;
        }
        case 0x2D8070u:
        {
            floatsAt(base + 0x16150u, 5, wild);
            if (g_rng() % 8u == 0u) // near == far: a zero divisor
                setU32(base + 0x16154u, 0u), setU32(base + 0x16150u, 0u);
            for (uint32_t k = 0; k < 3; ++k)
                if (g_rng() % 2u)
                    setFloat(base + 0x16158u + 4u * k, static_cast<float>(static_cast<int>(g_rng() % 600u) - 100) / 2.0f);
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, (base + 0x200u) | seg);
            setGpr(ctx, 6, (base + 0x300u + 8u * static_cast<uint32_t>(g_rng() % 8u)) | seg);
            const uint32_t f = inputFloat(wild);
            std::memcpy(&ctx.f[12], &f, 4);
            return;
        }
        case 0x14BE38u:
        {
            const uint32_t node = base + 0x100u;
            setU32(node + 0x380u, static_cast<uint32_t>(g_rng()));
            setU32(base + 0x250u, static_cast<uint32_t>(g_rng()));
            if (g_rng() % 2u)
            {
                setFloat(base + 0x24Cu, 1.0f);
                setByte(base + 0x2B6u, 255u), setByte(base + 0x2B7u, 255u), setByte(base + 0x2BCu, 255u);
            }
            else
            {
                setU32(base + 0x24Cu, inputFloat(wild));
                setByte(base + 0x2B6u, static_cast<uint8_t>(g_rng())), setByte(base + 0x2B7u, static_cast<uint8_t>(g_rng()));
                setByte(base + 0x2BCu, static_cast<uint8_t>(g_rng()));
            }
            setU32(0x747AA8u, (g_rng() % 2u) ? 0u : static_cast<uint32_t>(g_rng()));
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, node | seg);
            return;
        }
        case 0x1503B8u:
            setGpr(ctx, 4, base | seg);
            if (g_rng() % 16u != 0u)
                setGpr(ctx, 5, (base + 0x200u) | seg);
            return;
        case 0x2D8008u:
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, (base + 0x100u) | seg);
            setGpr(ctx, 6, (base + 0x200u + 4u * static_cast<uint32_t>(g_rng() % 8u)) | seg);
            setGpr(ctx, 8, (base + 0x300u) | seg);
            return;
        case 0x2D7E50u:
            floatsAt(base + 0x161A0u, 24, wild);
            for (uint32_t v = 0x161A0u; v <= 0x161C0u && g_rng() % 2u; v += 0x10u)
                setU32(base + v + 12u, 0u); // light w lanes as the game has them
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 6, (0x80000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | seg);
            setGpr(ctx, 7, (0x90000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | seg);
            setGpr(ctx, 9, (base + 0x380u + 4u * static_cast<uint32_t>(g_rng() % 4u)) | seg);
            return;
        case 0x1F8DF8u:
        {
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, (base + 0x100u) | seg);
            setU32(0x5CAFF0u, (g_rng() % 8u == 0u) ? (base + 0x140u) | seg : (base + 0x200u) | seg);
            const uint32_t f = inputFloat(wild);
            std::memcpy(&ctx.f[12], &f, 4);
            return;
        }
        case 0x14C5A0u: // batch 3: queue the model's packet (cModel at base; decomp field names in packet.cpp)
        case 0x14C6B8u: // b3 B: cModel_queuePacket, the same function
        {
            orderTable(mirror);
            const uint32_t node = 0x30000u + 0x40u * static_cast<uint32_t>(g_rng() % 64u);
            setU32(base + 0x25Cu, g_rng() % 16u == 0u ? 0u : node | seg); // meshHead (0: the flags come from 0x380)
            const uint32_t flags = static_cast<uint32_t>(g_rng());
            const uint32_t pick = static_cast<uint32_t>(g_rng() % 4u);
            setU32(node + 0x380u, pick == 0 ? flags & ~0x4080u : pick == 1 ? flags | 0x4080u : flags);
            setU32(0x380u, static_cast<uint32_t>(g_rng()));
            for (uint32_t half = 0; half < 2; ++half)
            {
                const uint32_t packet = 0x60000u + 0x80u * static_cast<uint32_t>(g_rng() % 256u);
                setU32(base + 0x220u + 4u * half, packet | mirror); // (a packet at -0x70 would send the original to 0xFFFFFF90)
                randomBytes(packet + 0x70u, 0x10u); // the packet's last tag (0x31A650's t0 = start + 0x70)
            }
            const uint32_t kinds = static_cast<uint32_t>(g_rng() % 8u);
            setU32(base + 0x2C0u, kinds < 4 ? 0xAu : kinds == 4 ? static_cast<uint32_t>(g_rng()) & 0x7FFFFFFFu :
                                  static_cast<uint32_t>(g_rng() % 12u)); // per-node, any (non-negative: a negative kind
                                                                         // indexes the table backwards in the original
                                                                         // too), or 0..11 (10+ out of range)
            setU32(base + 0x2ACu, static_cast<uint32_t>(g_rng()));
            setGpr(ctx, 4, base | seg);
            setGpr64(ctx, 5, g_rng()); // short id: only the low 16 bits count
            // the stack clear of the data, or (1 in 16) its frame over the model's id: the original's sq s1 lands on it
            // (s1's upper half 0: an index of 0, harmless) and the native declines when it reads the id
            const bool over = g_rng() % 16u == 0u;
            const uint32_t stack = over ? base + 0x2C0u : 0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u);
            if (over)
                std::memset(reinterpret_cast<uint8_t *>(&ctx.r[17]) + 8, 0, 8);
            setGpr(ctx, 29, stack | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x151398u: // batch 3: the texture cache's lookup (manager w at 0x80000 + ...; tables below w + 0x3DC50)
        {
            uint64_t name, type;
            const uint32_t w = 0x80000u + 0x40u * static_cast<uint32_t>(g_rng() % 16u);
            if (g_rng() % 2u == 0u) // batches 3-4b: a miss with room (the name is the file: insert + builder)
            {
                const uint32_t f = textureFileAt();
                textureFile(static_cast<int>(g_rng() % 4u), f);
                textureManager(w);
                type = textureType();
                textureMissTable(w, type, f);
                name = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(f | (g_rng() % 8u == 0u ? 0x20000000u : 0u))));
            }
            else
                textureTable(w, name, type, 0x10000u);
            setGpr(ctx, 4, w | seg);
            setGpr64(ctx, 5, name);
            setGpr64(ctx, 6, type);
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x14B9A0u: // batch 3: a node's UV-scroll packet (cModel at base, its node at 0x30000 + ...)
        {
            orderTable(mirror);
            const uint32_t node = 0x30000u + 0x800u * static_cast<uint32_t>(g_rng() % 8u);
            const uint32_t half = [] { uint32_t v; std::memcpy(&v, g_ramA + 0x7476B0u, 4); return v & 1u; }();
            setU32(base + 0x250u, static_cast<uint32_t>(g_rng())); // objFlags (CMODEL_F_LATE 0x2000: kind 0x14, else 2)
            for (uint32_t h = 0; h < 2u; ++h)
                setU32(base + 0x220u + 4u * h, (0x68000u + 0x80u * static_cast<uint32_t>(g_rng() % 64u)) | mirror);
            for (uint32_t k = 0; k < 2u * 8u + 16u; k += 4u) // GS table entries 2, 3, 0x14, 0x15
                setU32(0x4A5D80u + 2u * 8u + k, static_cast<uint32_t>(g_rng())), setU32(0x4A5D80u + 0x14u * 8u + k, static_cast<uint32_t>(g_rng()));
            for (uint32_t k = 0; k < 0x40u; k += 4u)
                setU32(0x3BD860u + k, inputFloat(wild)), setU32(0x4A6940u + k, static_cast<uint32_t>(g_rng()));
            floatsAt(node + 0x38Cu, 2, wild);
            randomBytes(node + 0x90u, 8u), randomBytes(node + 0xB0u + 0x90u, 8u);
            const uint32_t flags = static_cast<uint32_t>(g_rng());
            setU32(node + 0x380u, g_rng() % 2u ? flags & ~0x4080u : flags | 0x4080u);
            const uint32_t kinds = static_cast<uint32_t>(g_rng() % 8u);
            setU32(base + 0x2C0u, kinds < 4 ? 0xAu : static_cast<uint32_t>(g_rng() % 12u));
            setU32(base + 0x2ACu, static_cast<uint32_t>(g_rng()));
            // the allocator: room in this half's area (it ends at 0x506E10 / 0x566E10), or (1 in 8) full
            const uint32_t limit = 0x506E10u + half * 0x60000u;
            const uint32_t room = g_rng() % 8u == 0u ? 0x100u : 0x120u + 0x10u * static_cast<uint32_t>(g_rng() % 0x400u);
            const uint32_t cur = half ? 0x506E10u + 0x10u * static_cast<uint32_t>(g_rng() % 0x900u) : limit - room;
            setU32(0x566E10u, cur);
            for (uint32_t k = 0; k < 0x120u && cur + k + 4u <= 0x510000u && cur >= 0x4F8000u; k += 4u)
                setU32(cur + k, static_cast<uint32_t>(g_rng())); // old bytes (the packet's tail tag is read back)
            if (g_rng() % 16u == 0u) // the slot tags over the node's uvScroll (read after them): the native declines
                setU32(base + 0x220u + 4u * half, node + 0x38Cu - 0x50u);
            if (g_rng() % 32u == 0u) // a broken vf0: UnitMatrix's result would follow it; the native declines
                ctx.vu0_vf[0] = _mm_set_ps(2.0f, 0.0f, 0.0f, 0.0f);
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, node | seg);
            setGpr64(ctx, 6, g_rng());
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x148BD8u: // batch 3: a mesh node's texture registers (node at base; the manager D_004664A0)
        {
            uint64_t name, type;
            const bool miss = g_rng() % 2u == 0u; // batches 3-4b: the texture's first lookup (insert + builder)
            uint32_t f = 0;
            if (miss)
            {
                f = textureFileAt();
                textureFile(static_cast<int>(g_rng() % 4u), f);
                textureManager(0x4664A0u);
                setU16(0x4664A0u + 0x3F8A8u, static_cast<uint16_t>(g_rng() % 64u)); // the rows below stay random
                type = textureType();
                textureMissTable(0x4664A0u, type, f);
                name = f;
            }
            else
                textureTable(0x4664A0u, name, type, 64u); // VRAM blocks 0..63: register rows at 0x4A4128 + 16 * block
            for (uint32_t row = 0; row < 64u * 16u + 8u; row += 4u)
                setU32(0x4A4128u + row, static_cast<uint32_t>(g_rng()));
            setU32(0x7476B0u, static_cast<uint32_t>(g_rng()));
            const uint32_t data = 0x70000u + 0x100u * static_cast<uint32_t>(g_rng() % 32u);
            const uint32_t n = g_rng() % 8u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 16u);
            setU32(base + 0x388u, data | seg);
            setU32(data + 8u, (n << 16) | static_cast<uint32_t>(g_rng() % 0x10000u)); // +0xA: the mesh count
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t entry = 0x100u + 0x20u * static_cast<uint32_t>(g_rng() % 64u); // from data
                setU32(data + 0x20u + 4u * i, entry);
                setByte(data + entry + 0x16u, g_rng() % 4u == 0u ? 0xFFu : static_cast<uint8_t>(g_rng()));
                for (uint32_t h = 0; h < 2u; ++h) // the packets' words, both halves
                    setU32(base + 0x300u + 0x40u * h + 4u * i, (0x60000u + 0x40u * static_cast<uint32_t>(g_rng() % 256u)) | mirror);
            }
            setByte(base + 0x387u, static_cast<uint8_t>(g_rng()));
            setGpr(ctx, 4, base | seg);
            setGpr64(ctx, 5, type);
            setGpr64(ctx, 6, name);
            setGpr64(ctx, 7, g_rng());
            // the stack clear of the data, or (1 in 16) one packet word pointing into another mesh's table entry
            // read later (a write onto a read: the native declines)
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            if (n > 1u && g_rng() % 16u == 0u)
            {
                uint32_t later;
                std::memcpy(&later, g_ramA + data + 0x20u + 4u * (n - 1u), 4);
                for (uint32_t h = 0; h < 2u; ++h)
                    setU32(base + 0x300u + 0x40u * h, data + later + 0x16u - 0x20u - 4u); // its sd covers the byte
            }
            return;
        }
        case 0x151630u: // batches 3-4b: the classification (a file's header)
        {
            const uint32_t f = textureFileAt();
            textureFile(static_cast<int>(g_rng() % 4u), f);
            if (g_rng() % 4u == 0u)
                randomBytes(f, 8u);
            setGpr(ctx, 4, f | seg);
            return;
        }
        case 0x151990u: // batches 3-4b: the builders (w, the file, pa / pb, the kind)
        case 0x151CC0u:
        case 0x151688u:
        case 0x151FA0u:
        {
            const int kind = fn.address == 0x151990u ? 0 : fn.address == 0x151CC0u ? 1 : fn.address == 0x151688u ? 2 : 3;
            const uint32_t w = 0x80000u + 0x40u * static_cast<uint32_t>(g_rng() % 16u);
            const uint32_t f = textureFileAt();
            textureFile(kind, f);
            textureManager(w);
            const uint32_t pa = w + 0x3DC60u + 0xCu * static_cast<uint32_t>(g_rng() % 3u);
            setGpr(ctx, 4, w | seg);
            setGpr(ctx, 5, f | (g_rng() % 8u == 0u ? 0x20000000u : 0u));
            setGpr(ctx, 6, pa | seg);
            setGpr(ctx, 7, (pa + 4u) | seg);
            setGpr64(ctx, 8, textureType());
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x148D30u: // batches 3-4b: a node's textures by mesh (node at base, the room's pack, the manager D_004664A0)
        {
            const uint32_t w = 0x4664A0u;
            textureManager(w);
            setU16(w + 0x3F8A8u, static_cast<uint16_t>(g_rng() % 64u));
            for (uint32_t row = 0; row < 128u * 16u + 8u; row += 4u)
                setU32(w + 0x3DC88u + row, static_cast<uint32_t>(g_rng()));
            const uint64_t kind = textureType();
            // the cache: a few random names, then the files' names (hits) unless they should miss
            const uint32_t start = w + (kind == 2u ? 0x3D2F0u : kind == 1u ? 0x3DC50u : 0x3C990u);
            uint32_t entries = 0;
            auto cache = [&](uint32_t name) {
                setU32(start - 0x10u * entries, name), setU32(start - 0x10u * entries + 12u, static_cast<uint32_t>(g_rng() % 64u));
                ++entries;
            };
            for (uint32_t i = g_rng() % 6u; i > 0; --i)
                cache(static_cast<uint32_t>(g_rng() % 0x7FFFFu) | 0x100000u);
            const bool named = g_rng() % 2u == 0u;
            const bool misses = g_rng() % 2u == 0u;
            uint32_t pack;
            if (named)
            {
                // a pack at 0xC8000: count, offsets, names ("T32" / "TM2" / others), its files (TIM2 / TIM3 / the pack)
                pack = 0xC8000u + 0x100u * static_cast<uint32_t>(g_rng() % 8u);
                const uint32_t count = g_rng() % 16u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 6u);
                setU32(pack, count);
                for (uint32_t i = 1; i <= count; ++i)
                {
                    const uint32_t f = 0xD0000u + 0x800u * ((i - 1u) % 16u);
                    textureFile(static_cast<int>(g_rng() % 3u), f);
                    setU32(pack + 4u * i, f - pack);
                    const uint32_t pick = static_cast<uint32_t>(g_rng() % 3u);
                    setU32(pack + 4u * (count + i), pick == 0 ? 0x00323354u : pick == 1 ? 0x00324D54u : static_cast<uint32_t>(g_rng()));
                    if (!misses || g_rng() % 2u)
                        cache(f);
                }
                cache(0u); // a slot with no such entry looks up name 0
            }
            else
            {
                pack = textureFileAt();
                const int fileKind = static_cast<int>(g_rng() % 4u);
                textureFile(fileKind, pack);
                if (fileKind == 3) // a TM pack: its pictures' names (all cached: they aren't files of their own)
                    for (uint32_t i = 0; i < 8u; ++i)
                        cache(pack + 0x400u + 0x40u * i);
                else if (!misses)
                    cache(pack);
            }
            textureTableEnd(w, kind, start - 0x10u * entries);
            setU32(0x747A9Cu, g_rng() % 16u == 0u ? 0u : pack); // D_00747A9C
            setU32(base + 0x380u, (static_cast<uint32_t>(g_rng()) & ~0x02000000u) | (named ? 0x02000000u : 0u));
            const uint32_t data = 0x70000u + 0x100u * static_cast<uint32_t>(g_rng() % 32u);
            const uint32_t n = g_rng() % 8u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 8u);
            setU32(base + 0x388u, data | seg);
            setU32(data + 8u, (n << 16) | static_cast<uint32_t>(g_rng() % 0x10000u));
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t entry = 0x100u + 0x20u * static_cast<uint32_t>(g_rng() % 64u);
                setU32(data + 0x20u + 4u * i, entry);
                setByte(data + entry + 0x16u, g_rng() % 4u == 0u ? 0xFFu : static_cast<uint8_t>(g_rng() % 8u));
                for (uint32_t h = 0; h < 2u; ++h)
                    setU32(base + 0x300u + 0x40u * h + 4u * i, (0x60000u + 0x40u * static_cast<uint32_t>(g_rng() % 256u)) | mirror);
            }
            setGpr(ctx, 4, base | seg);
            setGpr64(ctx, 5, kind);
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x148690u: // batches 3-4b: a node's material textures (node at base; +0x400 a name / file / pack by variant)
        {
            const uint32_t w = 0x4664A0u;
            textureManager(w);
            setU16(w + 0x3F8A8u, static_cast<uint16_t>(g_rng() % 64u));
            for (uint32_t row = 0; row < 128u * 16u + 8u; row += 4u)
                setU32(w + 0x3DC88u + row, static_cast<uint32_t>(g_rng()));
            const uint64_t kind = textureType();
            const uint32_t start = w + (kind == 2u ? 0x3D2F0u : kind == 1u ? 0x3DC50u : 0x3C990u);
            uint32_t entries = 0;
            auto cache = [&](uint32_t name) {
                setU32(start - 0x10u * entries, name), setU32(start - 0x10u * entries + 12u, static_cast<uint32_t>(g_rng() % 64u));
                ++entries;
            };
            for (uint32_t i = g_rng() % 6u; i > 0; --i)
                cache(static_cast<uint32_t>(g_rng() % 0x7FFFFu) | 0x100000u);
            const uint32_t how = static_cast<uint32_t>(g_rng() % 4u); // 0 / 3: one lookup, 1: getSlotPtr, 2: SearchDataByTwoNames
            const bool misses = g_rng() % 2u == 0u;
            uint32_t named;
            if (how == 2u)
            {
                named = 0xC8000u + 0x100u * static_cast<uint32_t>(g_rng() % 8u);
                const uint32_t count = g_rng() % 16u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 6u);
                setU32(named, count);
                for (uint32_t i = 1; i <= count; ++i)
                {
                    const uint32_t f = 0xD0000u + 0x800u * ((i - 1u) % 16u);
                    textureFile(static_cast<int>(g_rng() % 3u), f);
                    setU32(named + 4u * i, f - named);
                    const uint32_t pick = static_cast<uint32_t>(g_rng() % 3u);
                    setU32(named + 4u * (count + i), pick == 0 ? 0x00323354u : pick == 1 ? 0x00324D54u : static_cast<uint32_t>(g_rng()));
                    if (!misses || g_rng() % 2u)
                        cache(f);
                }
                cache(0u);
            }
            else
            {
                named = textureFileAt();
                const int fileKind = how == 1u ? static_cast<int>(g_rng() % 4u) : static_cast<int>(g_rng() % 3u);
                textureFile(fileKind, named);
                if (fileKind == 3)
                    for (uint32_t i = 0; i < 8u; ++i)
                        cache(named + 0x400u + 0x40u * i);
                else if (!misses)
                    cache(named);
            }
            textureTableEnd(w, kind, start - 0x10u * entries);
            const uint32_t variant = how == 0u ? 0x04000000u : how == 1u ? 0x08000000u : how == 2u ? 0x02000000u : 0u;
            setU32(base + 0x380u, (static_cast<uint32_t>(g_rng()) & ~0x0E000004u) | variant | (g_rng() % 8u == 0u ? 4u : 0u));
            setU32(base + 0x400u, named);
            setU32(base + 0x410u, g_rng() % 4u == 0u ? 0x40000000u : static_cast<uint32_t>(g_rng()) & ~0x40000000u);
            setByte(base + 0x387u, static_cast<uint8_t>(g_rng()));
            const uint32_t remap = g_rng() % 2u ? 0u : 0xC9000u + 0x100u * static_cast<uint32_t>(g_rng() % 4u);
            if (remap)
                for (uint32_t i = 0; i < 256u; ++i)
                    setByte(remap + i, g_rng() % 6u == 0u ? 0xFFu : static_cast<uint8_t>(g_rng() % 8u));
            const uint32_t data = 0x70000u + 0x100u * static_cast<uint32_t>(g_rng() % 32u);
            const uint32_t n = g_rng() % 8u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 8u);
            setU32(base + 0x388u, data | seg);
            setU32(data + 8u, (n << 16) | static_cast<uint32_t>(g_rng() % 0x10000u));
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t entry = 0x100u + 0x20u * static_cast<uint32_t>(g_rng() % 64u);
                setU32(data + 0x20u + 4u * i, entry);
                setByte(data + entry + 0x16u, g_rng() % 5u == 0u ? 0xFFu : static_cast<uint8_t>(g_rng() % 8u));
                for (uint32_t h = 0; h < 2u; ++h)
                    setU32(base + 0x300u + 0x40u * h + 4u * i, (0x60000u + 0x40u * static_cast<uint32_t>(g_rng() % 256u)) | mirror);
            }
            setGpr(ctx, 4, base | seg);
            setGpr64(ctx, 5, kind);
            setGpr64(ctx, 6, remap ? remap | (g_rng() % 4u == 0u ? 0x20000000u : 0u) : (g_rng() % 4u == 0u ? 0u : 0u));
            setGpr64(ctx, 7, g_rng());
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x14B4D0u: // step a: cModel_setNodeMaterial (model at 0x38000.., node at base; its callee's setup below)
        case 0x14B5D8u: // step a: ForwardAttackByMode (the same)
        {
            const bool material = fn.address == 0x14B4D0u;
            // the callee's path: the special pass (0x148BD8, 1 in 3) or the other (0x148690 / 0x148D30); its own setup
            // fills the node, the manager and the files, and its registers say what the model must hold
            const bool special = g_rng() % 3u == 0u;
            NativeFunction callee = fn;
            callee.address = special ? 0x148BD8u : material ? 0x148690u : 0x148D30u;
            setupBatch2(callee, call, wild, base, seg);
            uint64_t a1, a2;
            std::memcpy(&a1, &ctx.r[5], 8);
            std::memcpy(&a2, &ctx.r[6], 8);
            const uint32_t model = 0x38000u + 0x400u * static_cast<uint32_t>(g_rng() % 8u);
            randomBytes(model, 0x2E4u);
            setU32(model + 0x2C4u, static_cast<uint32_t>(a1)); // drawPrio: the callee's kind
            // the special pass: the node's flag and D_00747AA8 (the pass's name) both set; the other path: one of them
            // (or both) clear, so a random name never reaches the cache (its miss would read a file at a random address)
            const uint32_t clear = special ? 0u : 1u + static_cast<uint32_t>(g_rng() % 3u); // 1: the flag, 2: the pass, 3: both
            setU32(0x747AA8u, special ? static_cast<uint32_t>(a2) : (clear & 2u) ? 0u : static_cast<uint32_t>(g_rng()) | 1u);
            const bool flagOn = special || !(clear & 1u);
            uint32_t flags;
            std::memcpy(&flags, g_ramA + base + 0x380u, 4);
            if (material)
            {
                // the node: CMODEL_NODE_SPECIAL as above, CMODEL_NODE_ALPHA half the time
                flags = (flags & ~0x60000000u) | (flagOn ? 0x40000000u : 0u) |
                        (g_rng() % 2u ? 0x20000000u : 0u);
                setU32(base + 0x380u, flags);
                // the alpha: 1.0 x 255 x 255 x 255 (mode 3), near it, random, or past the host's exact range (declines)
                const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
                const uint32_t tint = pick < 3 ? 0x3F800000u : pick == 3 ? 0x3F800001u : pick == 4 ? 0x3F7FFFFFu
                                      : pick == 5 ? inputFloat(wild) : pick == 6 ? 0x7F000000u | static_cast<uint32_t>(g_rng() % 0x800000u)
                                      : static_cast<uint32_t>(g_rng() % 0x800000u); // a denormal
                setU32(model + 0x24Cu, tint);
                const bool full = pick < 4 || g_rng() % 2u;
                setByte(model + 0x2B6u, full ? 255u : static_cast<uint8_t>(g_rng()));
                setByte(model + 0x2B7u, full ? 255u : static_cast<uint8_t>(g_rng()));
                setByte(model + 0x2BCu, full ? 255u : static_cast<uint8_t>(g_rng()));
                // the texture exchange table: the callee's remap (its a2) copied to texSlot when it had one
                const bool exchange = !special && a2 != 0u;
                uint32_t texFlags;
                std::memcpy(&texFlags, g_ramA + model + 0x254u, 4);
                setU32(model + 0x254u, (texFlags & ~0x10000000u) | (exchange ? 0x10000000u : 0u));
                if (exchange)
                    for (uint32_t i = 0; i < 256u; ++i)
                        setByte(model + 0x2D4u + i, g_ramA[(static_cast<uint32_t>(a2) & 0x1FFFFFFu) + i]);
            }
            else
            {
                // node->info->flags: CMODEL_MESH_SPECIAL as the path wants
                const uint32_t info = 0x3A000u + 0x40u * static_cast<uint32_t>(g_rng() % 16u);
                setU32(base + 0x414u, info | seg);
                uint32_t mesh = static_cast<uint32_t>(g_rng()) & ~0x200000u;
                if (flagOn)
                    mesh |= 0x200000u;
                setU32(info + 0x34u, mesh);
            }
            setGpr(ctx, 4, model | seg);
            setGpr(ctx, 5, base | seg);
            return;
        }
        case 0x154240u: // step a: a node's lighting block (model at 0x38000.., node at base; the paths picked evenly)
        {
            const uint32_t model = 0x38000u + 0x400u * static_cast<uint32_t>(g_rng() % 8u);
            randomBytes(model, 0x2E4u);
            randomBytes(base + 0x380u, 0x98u);
            const uint32_t path = static_cast<uint32_t>(g_rng() % 4u); // 0x800000, 0x410's bit, 2D8008, 2D7E50
            uint32_t flags = static_cast<uint32_t>(g_rng()) & ~0x800001u;
            if (g_rng() % 16u == 0u)
                flags |= 1u; // hidden
            if (path == 0u)
                flags |= 0x800000u;
            if (g_rng() % 4u == 0u)
                flags |= 0x200000u;
            setU32(base + 0x380u, flags);
            uint32_t n410 = static_cast<uint32_t>(g_rng()) & ~0x20000000u;
            setU32(base + 0x410u, path == 1u || (path == 0u && g_rng() % 2u) ? n410 | 0x20000000u : n410);
            uint32_t m250 = static_cast<uint32_t>(g_rng()) & ~0x882000u;
            if (path == 2u || (path < 2u && g_rng() % 2u))
                m250 |= 0x800000u;
            if (g_rng() % 4u == 0u)
                m250 |= 0x80000u;
            if (g_rng() % 4u == 0u)
                m250 |= 0x2000u;
            setU32(model + 0x250u, m250);
            // the colour: sometimes w exactly 1.0 (the env pass)
            for (uint32_t o : {0x240u, 0x244u, 0x248u, 0x24Cu})
                setU32(model + o, inputFloat(wild));
            for (uint32_t o : {0x3A0u, 0x3A4u, 0x3A8u, 0x3ACu, 0x38Cu, 0x390u})
                setU32(base + o, inputFloat(wild));
            if (g_rng() % 2u)
            {
                setU32(model + 0x24Cu, 0x3F800000u);
                setU32(base + 0x3ACu, 0x3F800000u);
                setByte(model + 0x2B6u, 255u);
                setByte(model + 0x2B7u, 255u);
                setByte(model + 0x2BCu, 255u);
            }
            // pointers: the model's position, the camera, the mesh info, this frame's packets
            const uint32_t pos = 0x3C000u + 0x10u * static_cast<uint32_t>(g_rng() % 64u);
            floatsAt(pos, 4, wild);
            if (g_rng() % 8u == 0u)
                floatsAt(0x3C800u + (pos & 0x3F0u), 4, wild); // unused here
            setU32(model + 0xF0u, (g_rng() % 16u == 0u ? 0x3D210u : pos) | seg); // sometimes the eye itself
            const uint32_t view = 0x3D000u + 0x10u * static_cast<uint32_t>(g_rng() % 16u);
            floatsAt(view + 0x210u, 4, wild);
            setU32(0x5CAFF0u, view | seg);
            const uint32_t info = 0x3A800u + 0x40u * static_cast<uint32_t>(g_rng() % 16u);
            randomBytes(info + 0x58u, 2u);
            setU32(base + 0x414u, info | seg);
            for (uint32_t h = 0; h < 2u; ++h)
                setU32(model + 0x220u + 4u * h, (0x3E000u + 0x40u * static_cast<uint32_t>(g_rng() % 32u)) | seg);
            const uint32_t idPick = static_cast<uint32_t>(g_rng() % 4u);
            const uint16_t id = idPick == 0 ? 0u : idPick == 1 ? static_cast<uint16_t>(g_rng() % 200u)
                                : idPick == 2 ? static_cast<uint16_t>(-static_cast<int>(g_rng() % 200u)) : static_cast<uint16_t>(g_rng());
            setByte(model + 0x2ACu, static_cast<uint8_t>(id));
            setByte(model + 0x2ADu, static_cast<uint8_t>(id >> 8));
            setU32(0x7476B0u, static_cast<uint32_t>(g_rng()));
            setU32(0x747A2Cu, g_rng() % 3u == 0u ? 0x1000u : static_cast<uint32_t>(g_rng()) & ~0x1000u);
            setU32(0x747AA8u, g_rng() % 2u ? 0u : static_cast<uint32_t>(g_rng()) | 1u);
            // the light set and the constants
            floatsAt(0x604730u, 8, wild);
            floatsAt(0x61A850u, 0xD0u / 4u, wild);
            const uint32_t near = inputFloat(false), far = inputFloat(false);
            setU32(0x61A850u, near);
            setU32(0x61A854u, g_rng() % 8u == 0u ? near : far); // a zero range sometimes (declines)
            for (uint32_t k = 0; k < 3u; ++k)
            {
                const float c = static_cast<float>(static_cast<int>(g_rng() % 400u) - 60) * 0.75f;
                uint32_t bits;
                std::memcpy(&bits, &c, 4);
                setU32(0x61A858u + 4u * k, wild ? inputFloat(true) : bits);
            }
            for (uint32_t v = 0x61A8A0u; v <= 0x61A8C0u && g_rng() % 2u; v += 0x10u)
                setU32(v + 12u, 0u); // light w lanes as the game has them
            floatsAt(0x3BD870u, 12, wild);
            floatsAt(0x4A6940u, 16, wild);
            if (g_rng() % 32u == 0u)
                std::memset(&ctx.vu0_vf[0], 0, 16); // a broken vf0: declines
            setGpr(ctx, 4, model | seg);
            setGpr(ctx, 5, base | seg);
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x153B00u: // b3 B: a scenery node's lighting block (func_00154240's setup, then this function's paths)
        {
            NativeFunction sub = fn;
            sub.address = 0x154240u;
            setupBatch2(sub, call, wild, base, seg);
            uint32_t model;
            std::memcpy(&model, &ctx.r[4], 4);
            model &= 0x1FFFFFFu;
            uint32_t flags;
            std::memcpy(&flags, g_ramA + base + 0x380u, 4);
            // the colour row: dispFlags 0x800000 / D_00747A38 0x800, else 0x2D7E50 (model 0x800000), else 0x2D8008
            const uint32_t path = static_cast<uint32_t>(g_rng() % 4u);
            flags &= ~(0x800000u | 0x8000u | 0x200000u | 0x20000u | 2u | 0x40000u | 0x10000000u);
            if (path == 0u)
                flags |= 0x800000u;
            setU32(0x747A38u, path == 1u ? static_cast<uint32_t>(g_rng()) | 0x800u : static_cast<uint32_t>(g_rng()) & ~0x800u);
            uint32_t m250;
            std::memcpy(&m250, g_ramA + model + 0x250u, 4);
            m250 = (path == 2u || g_rng() % 4u == 0u) ? m250 | 0x800000u : m250 & ~0x800000u;
            setU32(model + 0x250u, g_rng() % 4u == 0u ? m250 | 0x80000u : m250 & ~0x80000u);
            if (g_rng() % 4u == 0u)
                flags |= 0x8000u; // +0x10 = Unit
            // the fog: one of the dispFlags paths (sometimes several: the first wins)
            static constexpr uint32_t kFogBits[5] = {0x200000u, 0x20000u, 2u, 0x40000u, 0x10000000u};
            const uint32_t fogPick = static_cast<uint32_t>(g_rng() % 7u);
            if (fogPick < 5u)
                flags |= kFogBits[fogPick];
            else if (fogPick == 5u)
                for (uint32_t b : kFogBits)
                    if (g_rng() % 2u)
                        flags |= b;
            setU32(base + 0x380u, flags);
            uint32_t info;
            std::memcpy(&info, g_ramA + base + 0x414u, 4);
            info &= 0x1FFFFFFu;
            const uint32_t bits = static_cast<uint32_t>(g_rng());
            setU32(info + 0x34u, g_rng() % 3u == 0u ? bits | 0x200000u : bits & ~0x200000u); // view space
            const uint32_t forcePick = static_cast<uint32_t>(g_rng() % 4u);
            setByte(model + 0x2BEu, forcePick == 0u ? 0x18u : forcePick == 1u ? 0x1Cu : static_cast<uint8_t>(g_rng()));
            const uint32_t fogByte = static_cast<uint32_t>(g_rng() % 8u);
            setByte(model + 0x2BDu, fogByte < 4u ? 0u : fogByte == 4u ? 1u : fogByte == 5u ? 2u : static_cast<uint8_t>(g_rng()));
            // the light set's ranges and colours (+0x08..+0x27, +0x60..+0x77) and the fixed fog (D_003C3D20..3D33)
            floatsAt(0x604708u, 8, wild);
            floatsAt(0x604760u, 6, wild);
            floatsAt(0x3C3D20u, 5, wild);
            if (g_rng() % 8u == 0u) // a zero range (declines)
            {
                setU32(0x604768u, 0u), setU32(0x604764u, 0u);
                setU32(0x3C3D24u, 0u), setU32(0x3C3D20u, 0u);
            }
            for (uint32_t pair : {0x604718u, 0x604720u, 0x604764u, 0x604770u, 0x3C3D20u})
                if (g_rng() % 2u) // ordinary ranges: near < far
                {
                    const float n = static_cast<float>(g_rng() % 2000u), f = n + 1.0f + static_cast<float>(g_rng() % 30000u);
                    setFloat(pair, n), setFloat(pair + 4u, f);
                }
            if (g_rng() % 64u == 0u) // this half's packet over the block's fog words: the dead stores alias (declines)
            {
                uint32_t parity;
                std::memcpy(&parity, g_ramA + 0x7476B0u, 4);
                setU32(model + 0x220u + 4u * (parity & 1u), (base + 0x160u + 0xD0u * (parity & 1u)) | seg);
            }
            return;
        }
        case 0x2D81A0u: // b3 B: the light set's fog colour and range (set at base)
        {
            floatsAt(base + 0x16150u, 5, wild);
            if (g_rng() % 8u == 0u) // near == far: a zero divisor
                setU32(base + 0x16154u, 0u), setU32(base + 0x16150u, 0u);
            for (uint32_t k = 0; k < 3; ++k)
                if (g_rng() % 2u)
                    setFloat(base + 0x16158u + 4u * k, static_cast<float>(static_cast<int>(g_rng() % 600u) - 100) / 2.0f);
            setGpr(ctx, 4, base | seg);
            const uint32_t alias = static_cast<uint32_t>(g_rng() % 16u);
            setGpr(ctx, 5, (alias == 0u ? base + 0x16150u - 0xCu : base + 0x200u) | seg);  // out +0xC over near
            setGpr(ctx, 6, (alias == 1u ? base + 0x16150u : base + 0x300u + 8u * static_cast<uint32_t>(g_rng() % 8u)) | seg);
            return;
        }
        case 0x14BEF8u: // b3 B: cModel_nodeLayer (model at base, node at base + 0x100, its info at base + 0x300)
        {
            const uint32_t node = base + 0x100u, info = base + 0x300u;
            setU32(node + 0x380u, static_cast<uint32_t>(g_rng()));
            setU32(base + 0x250u, static_cast<uint32_t>(g_rng()));
            if (g_rng() % 2u)
            {
                setFloat(base + 0x24Cu, 1.0f);
                setByte(base + 0x2B6u, 255u), setByte(base + 0x2B7u, 255u), setByte(base + 0x2BCu, 255u);
            }
            else
            {
                setU32(base + 0x24Cu, inputFloat(wild));
                setByte(base + 0x2B6u, static_cast<uint8_t>(g_rng())), setByte(base + 0x2B7u, static_cast<uint8_t>(g_rng()));
                setByte(base + 0x2BCu, static_cast<uint8_t>(g_rng()));
            }
            setByte(base + 0x2BEu, g_rng() % 4u ? 0xFEu : static_cast<uint8_t>(g_rng()));
            setU32(node + 0x414u, info | seg);
            setU32(info + 0x34u, static_cast<uint32_t>(g_rng()));
            setU32(0x747AA8u, (g_rng() % 2u) ? 0u : static_cast<uint32_t>(g_rng()));
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, node | seg);
            return;
        }
        case 0x14B810u: // b3 B: queue a scenery node's packet (cModel at base, the node at 0x30000 + ...)
        {
            orderTable(mirror);
            const uint32_t node = 0x30000u + 0x200u * static_cast<uint32_t>(g_rng() % 32u);
            const uint32_t flags = static_cast<uint32_t>(g_rng());
            const uint32_t pick = static_cast<uint32_t>(g_rng() % 4u);
            setU32(node + 0x380u, pick == 0 ? flags & ~0x4080u : pick == 1 ? flags | 0x4080u : flags);
            for (uint32_t half = 0; half < 2; ++half)
                randomBytes(node + 0xB0u * half + 0xA0u, 0x10u); // the packet's last tag (0x31A650's t0)
            setU32(0x7476B0u, static_cast<uint32_t>(g_rng()));
            const uint32_t kinds = static_cast<uint32_t>(g_rng() % 8u);
            setU32(base + 0x2C0u, kinds < 4 ? 0xAu : kinds == 4 ? static_cast<uint32_t>(g_rng()) & 0x7FFFFFFFu :
                                  static_cast<uint32_t>(g_rng() % 12u));
            setU32(base + 0x2ACu, static_cast<uint32_t>(g_rng()));
            setGpr(ctx, 4, base | seg);
            setGpr(ctx, 5, node | seg);
            setGpr64(ctx, 6, g_rng()); // short id: only the low 16 bits count
            setGpr(ctx, 29, (0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u)) | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            return;
        }
        case 0x3A1AE8u: // the 0x14C7E8 batch: tanf (f12; the ELF's T table, sometimes wild)
        case 0x30AA40u: // func_0030AA40 = sceVu0ViewScreenMatrix (a0 = m, f12-f19, farz at the caller's 0(sp))
        case 0x14C7E8u: // func_0014C7E8: a model's per-frame matrices (model at 0x38000.., its node list at 0x48000..)
        case 0x14D0E8u: // b3 B: func_0014D0E8, the scenery variant (the same model, buffer and camera; a mesh head)
        {
            static constexpr uint32_t kT[13] = {0x3EAAAAABu, 0x3E088889u, 0x3D5D0DD1u, 0x3CB327A4u, 0x3C11371Fu,
                                                0x3B6B6916u, 0x3ABEDE48u, 0x3A1A26C8u, 0x398137B9u, 0x38A3F445u,
                                                0x3895C07Au, 0xB79BAE5Fu, 0x37D95384u};
            for (uint32_t k = 0; k < 13u; ++k)
                setU32(0x45EFF0u + 4u * k, g_rng() % 16u == 0u ? inputFloat(true) : kT[k]);
            tanTables();
            const uint32_t spAt = 0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u);
            setGpr(ctx, 29, spAt | (g_rng() % 4u == 0u ? 0x80000000u : 0u));
            auto floatBits = [](float f) {
                uint32_t b;
                std::memcpy(&b, &f, 4);
                return b;
            };
            auto halfAngle = [&]() -> uint32_t { // tanf's argument: its paths and their edges
                const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
                const uint32_t sign = (g_rng() % 4u == 0u) ? 0x80000000u : 0u;
                if (pick < 6u)
                    return floatBits(static_cast<float>(g_rng() % 785398u) / 1000000.0f) | sign; // under pi/4
                if (pick < 9u)
                    return floatBits(0.7853982f + static_cast<float>(g_rng() % 1570796u) / 1000000.0f) | sign; // pi/4..3pi/4
                if (pick == 9u)
                    return (0x3F490FD8u + static_cast<uint32_t>(g_rng() % 6u)) | sign; // pi/4 either side
                if (pick == 10u)
                    return (0x3FC90FC8u + static_cast<uint32_t>(g_rng() % 0x20u)) | sign; // near pi/2 (pio2_2)
                if (pick == 11u)
                    return (0x3F2CA138u + static_cast<uint32_t>(g_rng() % 0x10u)) | sign; // kernel_tanf's 0.6744 edge
                if (pick == 12u)
                    return (static_cast<uint32_t>(g_rng()) % 0x31900000u) | sign; // tiny, denormal, 0
                if (pick == 13u)
                    return (0x4016CBE0u + static_cast<uint32_t>(g_rng() % 8u)) | sign; // 3pi/4 either side
                return inputFloat(true);
            };
            if (fn.address == 0x3A1AE8u)
            {
                const uint32_t a = halfAngle();
                std::memcpy(&ctx.f[12], &a, 4);
                return;
            }
            if (fn.address == 0x30AA40u)
            {
                uint32_t m = base + 0x40u * static_cast<uint32_t>(g_rng() % 8u);
                if (g_rng() % 32u == 0u)
                    m += 4u; // unaligned: declines
                if (g_rng() % 32u == 0u)
                    m = spAt - 0x60u; // in its own frame: declines
                setGpr(ctx, 4, m | mirror);
                for (int r = 12; r <= 19; ++r)
                {
                    const uint32_t v = inputFloat(wild && g_rng() % 4u == 0u);
                    std::memcpy(&ctx.f[r], &v, 4);
                }
                if (g_rng() % 2u) // the game's own arguments (zmin 1, zmax 65535, nearz 0.1, farz 600)
                {
                    ctx.f[17] = 1.0f;
                    ctx.f[18] = 65535.0f;
                    ctx.f[19] = 0.1f;
                }
                setU32(spAt, g_rng() % 2u ? floatBits(600.0f) : inputFloat(wild));
                return;
            }
            // func_0014C7E8
            const uint32_t self = 0x38000u + 0x400u * static_cast<uint32_t>(g_rng() % 8u);
            randomBytes(self, 0x2B8u);
            floatsAt(self, 16, wild);
            floatsAt(self + 128u, 16, wild);
            floatsAt(self + 304u, 2, wild);
            const uint32_t idx = static_cast<uint32_t>(g_rng() % 2u);
            setU32(0x7476B0u, static_cast<uint32_t>(g_rng() << 1) | idx);
            uint32_t buf = 0x3E000u + 0x200u * static_cast<uint32_t>(g_rng() % 8u);
            const uint32_t outs = 0x70000u + 0x10u * static_cast<uint32_t>(g_rng() % 64u); // clear of the nodes (0x48000..0x68000)
            const uint32_t view = 0x3D000u + 0x10u * static_cast<uint32_t>(g_rng() % 16u);
            floatsAt(view, 16, wild);
            floatsAt(view + 192u, 16, wild);
            floatsAt(0x4A6900u, 16, wild);
            uint32_t fov = floatBits(static_cast<float>(10u + g_rng() % 110u) + static_cast<float>(g_rng() % 1000u) / 1000.0f);
            const uint32_t fovPick = static_cast<uint32_t>(g_rng() % 16u);
            if (fovPick == 0u)
                fov = floatBits(90.0f);
            else if (fovPick == 1u)
                fov = floatBits(static_cast<float>(120u + g_rng() % 200u)); // past 270: tanf declines
            else if (fovPick == 2u)
                fov = inputFloat(true);
            setU32(view + 592u, fov);
            setU32(0x5CAFF0u, (view | (g_rng() % 64u == 0u ? 4u : 0u)) | seg); // sometimes unaligned: declines
            setU32(0x3C1190u, g_rng() % 4u ? floatBits(static_cast<float>(224u + g_rng() % 300u)) : inputFloat(wild));
            setU32(0x586B88u, g_rng() % 4u ? floatBits(0.75f + static_cast<float>(g_rng() % 1000u) / 1000.0f) : inputFloat(wild));
            const uint32_t widthPick = static_cast<uint32_t>(g_rng() % 16u);
            setU32(0x3C1180u, widthPick == 0u ? static_cast<uint32_t>(g_rng()) : widthPick < 8u ? 640u : static_cast<uint32_t>(g_rng() % 2048u));
            uint32_t flags = static_cast<uint32_t>(g_rng()) & ~0x1082000u;
            for (uint32_t bit : {0x2000u, 0x80000u, 0x1000000u})
                if (g_rng() % 2u)
                    flags |= bit;
            setU32(self + 592u, flags);
            // the node list: n nodes at 0x48000 + 0x200 i in a shuffled order
            const uint32_t nPick = static_cast<uint32_t>(g_rng() % 32u);
            uint32_t n = nPick == 0u ? 255u : nPick < 4u ? 1u : 1u + static_cast<uint32_t>(g_rng() % 24u);
            if (nPick == 31u && call.dueAt)
                n = 0u; // the do-while would spin 2^32 times: only when a checkpoint stops the original early
            setByte(self + 692u, static_cast<uint8_t>(n));
            uint32_t order[255];
            for (uint32_t i = 0; i < 255u; ++i)
                order[i] = i;
            for (uint32_t i = n ? n - 1u : 0u; i > 0u; --i)
                std::swap(order[i], order[g_rng() % (i + 1u)]);
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint32_t node = 0x48000u + 0x200u * order[i];
                floatsAt(node + 0x80u, 16, wild && g_rng() % 4u == 0u);
                floatsAt(node + 0xC0u, 3, wild && g_rng() % 4u == 0u);
                setU32(node + 324u, (i + 1u < n ? 0x48000u + 0x200u * order[i + 1u] : static_cast<uint32_t>(g_rng())) | seg);
            }
            const uint32_t head = 0x3F000u + 4u * static_cast<uint32_t>(g_rng() % 16u);
            setU32(head, (0x48000u + 0x200u * order[0]) | seg);
            setU32(self + 632u, head | seg);
            // aliasing: the outputs over an input (each declines)
            uint32_t outsAt = outs;
            const uint32_t alias = static_cast<uint32_t>(g_rng() % 48u);
            if (alias == 0u && n == 1u)
                outsAt = 0x48000u + 0x200u * order[0] + 0x70u; // the output over the node's own matrix
            else if (alias == 1u)
                buf = view - 0x10u; // buf+16 = the camera's matrix
            else if (alias == 2u)
                outsAt = buf + 0x100u; // the node outputs over buf+272
            else if (alias == 3u)
                buf |= 8u; // unaligned
            else if (alias == 4u)
                buf = spAt - 0x200u; // in the stack window
            setU32(self + 552u + 4u * idx, buf | seg);
            setU32(self + 560u + 4u * idx, outsAt | seg);
            setU32(self + 552u + 4u * (idx ^ 1u), static_cast<uint32_t>(g_rng()));
            setU32(self + 560u + 4u * (idx ^ 1u), static_cast<uint32_t>(g_rng()));
            if (g_rng() % 32u == 0u)
                std::memset(&ctx.vu0_vf[0], 0, 16); // a broken vf0 (the original's UnitMatrix reads it)
            if (fn.address == 0x14D0E8u)
            {
                // the mesh head (getMeshPtr(self, 0)) and its info's view-space bit; D_004A6940; sometimes no mesh
                // (the original reads address 0x414 then: the native declines)
                const uint32_t meshHead = 0x6C000u + 0x400u * static_cast<uint32_t>(g_rng() % 8u);
                const uint32_t info = 0x3A800u + 0x40u * static_cast<uint32_t>(g_rng() % 16u);
                setU32(self + 0x25Cu, g_rng() % 32u == 0u ? 0u : meshHead | seg);
                setU32(meshHead + 0x414u, info | seg);
                const uint32_t bits = static_cast<uint32_t>(g_rng());
                setU32(info + 0x34u, g_rng() % 3u == 0u ? bits | 0x200000u : bits & ~0x200000u);
                floatsAt(0x4A6940u, 16, wild);
                if (g_rng() % 48u == 0u) // the buffer over the mesh's info: a write over a read (declines)
                    setU32(self + 552u + 4u * idx, (info - 0x30u) | seg);
            }
            setGpr(ctx, 4, self | seg);
            return;
        }
        case 0x14AC90u: // step a's last item: cModel_Tag_set_rate fused (node 0 from the material callee's setup, the
                        // model from func_0014C7E8's, the other nodes cloned from node 0; each pass's flags at random)
        case 0x14AAB8u: // b3 B: cModel_Tag_set_scr fused (the same model and nodes; its own paths added at the end)
        {
            if (call.dueAt && g_rng() % 4u != 0u)
                call.dueAt = 0; // mostly whole runs: its checkpoints are many (decided first: the setups below spin
                                // the original 2^32 times only when a checkpoint stops it)
            const uint32_t node0 = 0x80000u;
            // 1. the material callee on node 0: the texture manager, its files, D_00747AA8, a model's material fields
            NativeFunction sub = fn;
            const bool forwardPath = g_rng() % 2u == 0u;
            sub.address = forwardPath ? 0x14B5D8u : 0x14B4D0u;
            setupBatch2(sub, call, wild, node0, seg);
            uint32_t matModel;
            std::memcpy(&matModel, &ctx.r[4], 4);
            matModel &= 0x1FFFFFFu;
            uint8_t material[0x2E4 + 0x100];
            std::memcpy(material, g_ramA + matModel, sizeof(material));
            orderTable(mirror); // (not every material path sets one; before the parts list, which may reach its slots)
            // 2. the matrices' setup: the model, its camera, its parts, the buffers, the stack
            sub.address = 0x14C7E8u;
            setupBatch2(sub, call, wild, base, seg);
            uint32_t self;
            std::memcpy(&self, &ctx.r[4], 4);
            self &= 0x1FFFFFFu;
            // the node matrices' outputs in an area of their own (away from the material's mesh data at 0x70000.. and
            // the order table's descriptors), and the buffer not in the stack (that setup's own-frame aliases land on
            // Tag_set_rate's saved pointers here: the original would follow garbage)
            {
                uint32_t idx;
                std::memcpy(&idx, g_ramA + 0x7476B0u, 4);
                idx &= 1u;
                uint32_t buf, outs;
                std::memcpy(&buf, g_ramA + self + 552u + 4u * idx, 4);
                std::memcpy(&outs, g_ramA + self + 560u + 4u * idx, 4);
                if ((buf & 0x1FFFFFFu) >= 0xE0000u && (buf & 0x1FFFFFFu) < 0x100000u)
                    setU32(self + 552u + 4u * idx, (0x3E000u + 0x200u * static_cast<uint32_t>(g_rng() % 8u)) | seg);
                (void)outs; // (its aliases there would run the parts' outputs over the order table's descriptors)
                setU32(self + 560u + 4u * idx, (0xA0000u + 0x10u * static_cast<uint32_t>(g_rng() % 64u)) | seg);
            }
            if (!wild) // that setup's screen values and FOV, wild a quarter of the time each: ordinary here (its own test
                       // covers them; most calls here should reach the passes after it)
            {
                uint32_t view;
                std::memcpy(&view, g_ramA + 0x5CAFF0u, 4);
                setFloat((view & 0x1FFFFF0u) + 592u, static_cast<float>(10u + g_rng() % 110u) + static_cast<float>(g_rng() % 1000u) / 1000.0f);
                setFloat(0x3C1190u, static_cast<float>(224u + g_rng() % 300u));
                setFloat(0x586B88u, 0.75f + static_cast<float>(g_rng() % 1000u) / 1000.0f);
                setU32(0x3C1180u, g_rng() % 2u ? 640u : static_cast<uint32_t>(g_rng() % 2048u));
                static constexpr uint32_t kT[13] = {0x3EAAAAABu, 0x3E088889u, 0x3D5D0DD1u, 0x3CB327A4u, 0x3C11371Fu,
                                                    0x3B6B6916u, 0x3ABEDE48u, 0x3A1A26C8u, 0x398137B9u, 0x38A3F445u,
                                                    0x3895C07Au, 0xB79BAE5Fu, 0x37D95384u}; // tanf's T, the ELF's
                for (uint32_t k = 0; k < 13u; ++k)
                    setU32(0x45EFF0u + 4u * k, kT[k]);
                tanTables();
            }
            // the material callee's model fields: tint.w, the alpha bytes, texFlags, drawPrio, the remap table
            for (uint32_t o : {0x24Cu, 0x254u, 0x2C4u})
            {
                uint32_t v;
                std::memcpy(&v, material + o, 4);
                setU32(self + o, v);
            }
            for (uint32_t o : {0x2B6u, 0x2B7u, 0x2BCu})
                setByte(self + o, material[o]);
            for (uint32_t i = 0; i < 0x100u; ++i)
                setByte(self + 0x2D4u + i, material[0x2D4u + i]);
            // 3. the model's own fields
            uint32_t objFlags;
            std::memcpy(&objFlags, g_ramA + self + 0x250u, 4);
            for (uint32_t bit : {0x10u, 0x400u, 0x800000u})
                objFlags = g_rng() % 2u ? objFlags | bit : objFlags & ~bit;
            // the material callees as node 0 was built for (another's node fields would name files at random addresses):
            // setNodeMaterial (0x80 clear) or ForwardAttackByMode (0x400000), or (1 in 4) neither
            objFlags = (objFlags | 0x80u) & ~0x400000u;
            if (g_rng() % 4u != 0u)
                objFlags = forwardPath ? objFlags | 0x400000u : objFlags & ~0x80u;
            setU32(self + 0x250u, objFlags);
            for (uint32_t o : {0x240u, 0x244u, 0x248u})
                setU32(self + o, inputFloat(wild));
            if (g_rng() % 4u == 0u) // alpha exactly 1.0 (the env pass, mode 3, layer 0x1E)
            {
                setU32(self + 0x24Cu, 0x3F800000u);
                setByte(self + 0x2B6u, 255u), setByte(self + 0x2B7u, 255u), setByte(self + 0x2BCu, 255u);
            }
            for (uint32_t k = 0; k < 6u; ++k) // the box: centre, half sizes
                setU32(self + 0x260u + 4u * k, inputFloat(wild && g_rng() % 4u == 0u));
            const uint16_t id = static_cast<uint16_t>(g_rng() % 4u == 0u ? g_rng() : g_rng() % 200u);
            setU16(self + 0x2ACu, id);
            const uint32_t kinds = static_cast<uint32_t>(g_rng() % 8u);
            setU32(self + 0x2C0u, kinds < 4 ? 0xAu : static_cast<uint32_t>(g_rng() % 12u));
            for (uint32_t h = 0; h < 2u; ++h)
            {
                const uint32_t packet = 0x9A000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u);
                setU32(self + 0x220u + 4u * h, packet | mirror);
                randomBytes(packet + 0x30u, 0x50u); // the light word, the slot tags, the queue's tail tag
            }
            const uint32_t pos = 0x3C000u + 0x10u * static_cast<uint32_t>(g_rng() % 64u);
            floatsAt(pos, 4, wild);
            setU32(self + 0xF0u, pos | seg);
            setByte(self + 0x2CCu, static_cast<uint8_t>(g_rng()));
            // 4. the mesh nodes: node 0 as built, the others its clones (same textures), each its own flags and colours
            const uint32_t nodes = g_rng() % 16u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 5u);
            setU32(self + 0x25Cu, nodes ? node0 | seg : 0u);
            uint32_t flags0;
            std::memcpy(&flags0, g_ramA + node0 + 0x380u, 4);
            for (uint32_t i = 0; i < nodes; ++i)
            {
                const uint32_t node = node0 + 0x800u * i;
                if (i > 0u)
                {
                    std::memcpy(g_ramA + node + 0x300u, g_ramA + node0 + 0x300u, 0x118u);
                    std::memcpy(g_ramB + node + 0x300u, g_ramA + node0 + 0x300u, 0x118u);
                    randomBytes(node, 0x300u); // its packets and lighting blocks' old bytes
                }
                uint32_t flags = (flags0 & 0x6E000004u) | (static_cast<uint32_t>(g_rng()) & ~0x6EE7C087u);
                for (uint32_t bit : {0x1u, 0x2u, 0x80u, 0x4000u, 0x10000u, 0x20000u, 0x40000u, 0x200000u, 0x800000u})
                    if (g_rng() % (bit == 1u ? 8u : bit == 0x200000u ? 4u : 2u) == 0u)
                        flags |= bit;
                setU32(node + 0x380u, flags);
                setByte(node + 0x385u, (call.dueAt && g_rng() % 40u == 0u) ? 0u : static_cast<uint8_t>(1u + g_rng() % 4u));
                setU32(node + 0x404u, i + 1u < nodes ? (node + 0x800u) | seg : 0u);
                for (uint32_t o : {0x3A0u, 0x3A4u, 0x3A8u, 0x3ACu, 0x38Cu, 0x390u})
                    setU32(node + o, inputFloat(wild));
                if (g_rng() % 2u)
                    setU32(node + 0x3ACu, 0x3F800000u);
                setU32(node + 0x410u, static_cast<uint32_t>(g_rng()));
                // its mesh info: node 0's flags (the forward path's special bit), its own far bit
                uint32_t info0, mesh;
                std::memcpy(&info0, g_ramA + node0 + 0x414u, 4);
                std::memcpy(&mesh, g_ramA + (info0 & 0x1FFFFFFu) + 0x34u, 4);
                const uint32_t info = 0x3A800u + 0x40u * i;
                setU32(node + 0x414u, info | seg);
                setU32(info + 0x34u, g_rng() % 2u ? mesh | 0x01000000u : mesh & ~0x01000000u);
                randomBytes(info + 0x58u, 2u);
            }
            // 5. the light set, the box test's thresholds, the camera's eye, the constants
            uint32_t view;
            std::memcpy(&view, g_ramA + 0x5CAFF0u, 4);
            view &= 0x1FFFFF0u;
            floatsAt(view + 0x210u, 4, wild);
            for (uint32_t o : {0x14u, 0x1Cu, 0x24u, 0x68u})
                setU32(0x604700u + o, inputFloat(wild));
            floatsAt(0x604730u, 8, wild);
            floatsAt(0x61A850u, 0xD0u / 4u, wild);
            const uint32_t nearV = inputFloat(false), farV = inputFloat(false);
            setU32(0x61A850u, nearV);
            setU32(0x61A854u, g_rng() % 8u == 0u ? nearV : farV);
            for (uint32_t k = 0; k < 3u; ++k)
                setFloat(0x61A858u + 4u * k, static_cast<float>(static_cast<int>(g_rng() % 400u) - 60) * 0.75f);
            for (uint32_t v = 0x61A8A0u; v <= 0x61A8C0u && g_rng() % 2u; v += 0x10u)
                setU32(v + 12u, 0u);
            floatsAt(0x3BD860u, 16, wild);
            floatsAt(0x4A6940u, 16, wild);
            uint32_t gsFlag;
            std::memcpy(&gsFlag, g_ramA + 0x747A2Cu, 4);
            setU32(0x747A2Cu, g_rng() % 3u == 0u ? gsFlag | 0x1000u : gsFlag & ~0x1000u);
            randomBytes(0x4A5D80u, 0x808u); // the GS table
            // 6. the frame allocator: room in this half's area, or (1 in 4) about full (a packet then lands at 0..0x8F)
            uint32_t half;
            std::memcpy(&half, g_ramA + 0x7476B0u, 4);
            half &= 1u;
            const uint32_t limit = 0x506E10u + half * 0x60000u;
            // (the edges: the first packet just fits or not, the last one just fits after it)
            static constexpr uint32_t kEdges[6] = {0x20u, 0x30u, 0x40u, 0xB0u, 0xC0u, 0xD0u};
            const uint32_t room = g_rng() % 4u == 0u ? kEdges[g_rng() % 6u] : 0x300u + 0x10u * static_cast<uint32_t>(g_rng() % 0x200u);
            const uint32_t cur = half ? 0x506E10u + 0x10u * static_cast<uint32_t>(g_rng() % 0x100u) : limit - room;
            setU32(0x566E10u, cur);
            for (uint32_t k = 0; k < 0x300u && cur + k + 4u <= 0x510000u && cur >= 0x4F8000u; k += 4u)
                setU32(cur + k, static_cast<uint32_t>(g_rng()));
            randomBytes(0u, 0x100u); // where a full allocator's packets go
            // 7. the arguments: id (only its low 16 bits count), the far flag, no_lod
            setGpr64(ctx, 5, (g_rng() & ~0xFFFFull) | id);
            setGpr64(ctx, 6, g_rng() % 8u == 0u ? g_rng() : g_rng() % 2u);
            ps2xSetPatchFlag("no_lod", g_rng() % 2u == 0u);
            if (fn.address == 0x14AAB8u)
            {
                // func_0014D0E8's fixed pass, a late model; func_00153B00's paths (view-space meshes, the colour row,
                // the layer force, the fog), cModel_nodeLayer's (back nodes, the layer force)
                uint32_t of;
                std::memcpy(&of, g_ramA + self + 0x250u, 4);
                for (uint32_t bit : {0x80000u, 0x2000u})
                    of = g_rng() % 3u == 0u ? of | bit : of & ~bit;
                setU32(self + 0x250u, of);
                setU32(0x747A38u, g_rng() % 4u == 0u ? 0x800u : 0u);
                if (g_rng() % 4u == 0u) // the far flag's upper word set (the original compares all 64 bits)
                    setGpr64(ctx, 6, (g_rng() << 32) | (g_rng() % 2u));
                const uint32_t forcePick = static_cast<uint32_t>(g_rng() % 6u);
                setByte(self + 0x2BEu, forcePick < 3u ? 0xFEu : forcePick == 3u ? 0x18u : forcePick == 4u ? 0x1Cu :
                                       static_cast<uint8_t>(g_rng() % 0x30u));
                const uint32_t fogByte = static_cast<uint32_t>(g_rng() % 8u);
                setByte(self + 0x2BDu, fogByte < 5u ? 0u : fogByte == 5u ? 1u : fogByte == 6u ? 2u : static_cast<uint8_t>(g_rng()));
                floatsAt(0x604708u, 8, wild);
                floatsAt(0x604760u, 6, wild);
                floatsAt(0x3C3D20u, 5, wild);
                for (uint32_t pair : {0x604718u, 0x604720u, 0x604764u, 0x604770u, 0x3C3D20u})
                    if (g_rng() % 2u)
                    {
                        const float n = static_cast<float>(g_rng() % 2000u), f = n + 1.0f + static_cast<float>(g_rng() % 30000u);
                        setFloat(pair, n), setFloat(pair + 4u, f);
                    }
                for (uint32_t i = 0; i < nodes; ++i) // the nodes' view-space bits and the scenery dispFlags bits
                {
                    const uint32_t info = 0x3A800u + 0x40u * i, node = node0 + 0x800u * i;
                    uint32_t m, f;
                    std::memcpy(&m, g_ramA + info + 0x34u, 4);
                    if (!(of & 0x400000u)) // (ForwardAttackByMode's material keys on it: its setup's bit stays)
                        setU32(info + 0x34u, g_rng() % 4u == 0u ? m | 0x200000u : m & ~0x200000u);
                    std::memcpy(&f, g_ramA + node + 0x380u, 4);
                    for (uint32_t bit : {0x8000u, 0x10000000u, 0x1000000u})
                        f = g_rng() % 4u == 0u ? f | bit : f & ~bit;
                    setU32(node + 0x380u, f);
                }
            }
            return;
        }
        default:
            return;
        }
    }

    // Picks the argument addresses for a function: a0 = out, a1 = matrix, a2 = matrix / vector; sometimes aliased.

    // ---- rung 4, M1 batch 1: the hierarchy leaves (motion.cpp) -------------------------------------------------------
    // Angles as the game passes them (angle(): radians, -0, denormals, some past the limits), the tables mostly the
    // ELF's (Adjust_theta_vec's 0x3BF110, ecossin's sin polynomial 0x3C3C90), rotOrders 0-5 mostly (some above, upper
    // bits random), aliasing (an input inside the output or the frames), misaligned pointers, KSEG mirrors.
    constexpr uint32_t kThetaTable[12] = {0x3EA2F983u, 0x40490FDBu, 0u, 0u, 1u, 1u, 1u, 1u,
                                          0xFFFFFFFEu, 0xFFFFFFFEu, 0xFFFFFFFEu, 0xFFFFFFFEu};
    constexpr uint32_t kSinPolynomial[4] = {0x362E9C14u, 0xB94FB21Fu, 0x3C08873Eu, 0xBE2AAAA4u};
    // A rotation (three random angles, the textbook way) times a scale, with a translation: MtxInverse's usual input.
    struct Mat4f
    {
        float v[16];
    };
    void randomRigid(Mat4f &m)
    {
        const double a = angle(), b = angle(), c = angle();
        const double s = 0.25 + static_cast<double>(g_rng() % 1000u) / 250.0;
        const double ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b), cc = std::cos(c), sc = std::sin(c);
        const double r[9] = {cb * cc, cb * sc, -sb, sa * sb * cc - ca * sc, sa * sb * sc + ca * cc, sa * cb,
                             ca * sb * cc + sa * sc, ca * sb * sc - sa * cc, ca * cb};
        for (int i = 0; i < 3; ++i)
        {
            for (int j = 0; j < 3; ++j)
                m.v[4 * i + j] = static_cast<float>(r[3 * i + j] * s);
            m.v[4 * i + 3] = 0.0f;
            m.v[12 + i] = static_cast<float>((static_cast<double>(g_rng() % 2001u) - 1000.0) / 8.0);
        }
        m.v[15] = 1.0f;
    }
    // MtxInitRotVec's jump table (the ELF's .rodata); sometimes two cases swapped (the natives decline)
    void setRotOrderTable()
    {
        static constexpr uint32_t kCases[6] = {0x147788u, 0x1477B0u, 0x1477D8u, 0x147810u, 0x147848u, 0x147880u};
        const uint32_t swap = g_rng() % 32u == 0u ? static_cast<uint32_t>(g_rng() % 6u) : 6u;
        for (uint32_t k = 0; k < 6u; ++k)
            setU32(0x41EA00u + 4u * k, kCases[k == swap ? (k + 1u) % 6u : k]);
    }
    void setThetaTable()
    {
        if (g_rng() % 8u)
            for (uint32_t i = 0; i < 12u; ++i)
                setU32(0x3BF110u + 4u * i, kThetaTable[i]);
        else
            floatsAt(0x3BF110u, 4, false), randomBytes(0x3BF120u, 32u);
    }
    // The blend batch's tables (the ELF's): capVu0Atan2's c0..c7, pi/4 at 0x42C350; 0x15A190's next index {1, 2, 0}.
    constexpr uint32_t kAtanTable[9] = {0x3F7FFFF5u, 0xBEAAA61Cu, 0x3E4C40A6u, 0xBE0E6C63u, 0x3DC577DFu,
                                        0xBD6501C4u, 0x3CB31652u, 0xBB84D7E7u, 0x3F490FDBu};
    void setBlendTables(bool sometimesWrong)
    {
        for (uint32_t k = 0; k < 9u; ++k)
            setU32(0x42C350u + 4u * k, kAtanTable[k]);
        const bool wrong = sometimesWrong && g_rng() % 32u == 0u;
        setU32(0x41EE48u, wrong ? 2u : 1u), setU32(0x41EE4Cu, 2u), setU32(0x41EE50u, 0u);
    }
    // A TRS matrix: a rotation, each row scaled on its own (0.25-4.25 x 0.5-2), a translation.
    void randomTrs(Mat4f &m)
    {
        randomRigid(m);
        for (int i = 0; i < 3; ++i)
        {
            const float f = 0.5f + static_cast<float>(g_rng() % 1000u) / 666.0f;
            for (int j = 0; j < 3; ++j)
                m.v[4 * i + j] *= f;
        }
    }
    void setMat4f(uint32_t at, const Mat4f &m)
    {
        for (uint32_t k = 0; k < 16u; ++k)
            setFloat(at + 4u * k, m.v[k]);
    }
    // A blend / slerp weight: mostly 0-1, sometimes exactly 0 or 1, sometimes outside.
    float blendWeight()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
        if (pick == 0)
            return 0.0f;
        if (pick == 1)
            return 1.0f;
        if (pick == 2)
            return static_cast<float>(g_rng() % 2001u) / 1000.0f - 0.5f;
        return static_cast<float>(g_rng() % 100001u) / 100000.0f;
    }
    void setQuat(uint32_t at)
    {
        double q[4], n = 0.0;
        for (double &c : q)
            c = static_cast<double>(static_cast<int>(g_rng() % 2001u) - 1000) / 1000.0, n += c * c;
        n = n > 0.0 ? std::sqrt(n) : 1.0;
        for (uint32_t k = 0; k < 4u; ++k)
            setFloat(at + 4u * k, static_cast<float>(q[k] / n));
    }
    void setAngles(uint32_t at)
    {
        for (uint32_t i = 0; i < 3u; ++i)
            setFloat(at + 4u * i, angle());
    }
    // M3: real Hermite tracks (KM_TRACKS=<file>: u32 n, u32 the motion's frames, u32 bytes, the track; written from the
    // game's em00.dat / pl00.dat in the sandbox, never committed); without it, made-up ones.
    struct RealTrack
    {
        uint32_t n, frames;
        std::vector<uint8_t> bytes;
    };
    const std::vector<RealTrack> &realTracks()
    {
        static const std::vector<RealTrack> tracks = [] {
            std::vector<RealTrack> out;
            const char *path = std::getenv("KM_TRACKS");
            std::FILE *f = path ? std::fopen(path, "rb") : nullptr;
            if (!f)
                return out;
            uint32_t head[3];
            while (std::fread(head, 4, 3, f) == 3)
            {
                RealTrack t{head[0], head[1], std::vector<uint8_t>(head[2])};
                if (std::fread(t.bytes.data(), 1, head[2], f) != head[2])
                    break;
                out.push_back(std::move(t));
            }
            std::fclose(f);
            std::printf("KM_TRACKS: %zu real tracks\n", out.size());
            return out;
        }();
        return tracks;
    }
    // func_00156550's table (the ELF's four quadwords), sometimes other words
    void setHalfTable(bool wild)
    {
        static constexpr uint32_t kTable[4] = {0x1F800000u, 0x28000000u, 0x7FFFFFu, 0x80000000u};
        for (uint32_t k = 0; k < 16u; ++k)
            setU32(0x41EDF0u + 4u * k, (wild && g_rng() % 4u == 0u) ? static_cast<uint32_t>(g_rng()) : kTable[k / 4u]);
    }
    // A half float as the game's tracks hold them, sometimes any 16 bits, sometimes upper bits set (the natives take a0
    // whole: lhu gives 16 bits, a test may give more)
    uint32_t halfWord()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        if (pick < 5)
            return static_cast<uint32_t>(g_rng() % 0x10000u);
        if (pick == 5)
            return 0u;
        if (pick == 6)
            return 0x7E00u | static_cast<uint32_t>(g_rng() % 0x200u); // the top exponent
        return static_cast<uint32_t>(g_rng());
    }

    // func_001501D0's twist (partFlags 0x800; the join's and the passes' setups only, so the others keep their draws):
    // the axis at 0x3BD8B0 (the ELF's (0, 1, 0, 1); sometimes a unit 4-vector or wild words) and capVu0Cos's polynomial
    // at 0x3BF140 (the ELF's: the same words as ecossin's kSinPolynomial; sometimes other values).
    void setTwistTables()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        if (pick < 6)
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(0x3BD8B0u + 4u * k, (k & 1u) ? 0x3F800000u : 0u);
        else if (pick == 6)
            setQuat(0x3BD8B0u);
        else
            floatsAt(0x3BD8B0u, 4, true);
        if (g_rng() % 8u)
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(0x3BF140u + 4u * k, kSinPolynomial[k]);
        else
            floatsAt(0x3BF140u, 4, false);
    }
    // A twist angle (part +0x150): 0 as the game mostly has it, -0, the game's other values (+-pi/6, -0.0683), angles up
    // to +-3pi/2, sinf's edges (h = angle / 2 at pi/4, the near-pi/2 path, 3pi/4) and past them (declined), denormals,
    // wild words.
    void setTwistAngle(uint32_t at)
    {
        static constexpr uint32_t kEdges[] = {0x3FC90FD8u, 0x3FC90FD9u, 0x3FC90FDBu, 0x40490FD0u, 0x40490FDBu,
                                              0x40490FDFu, 0x40490FE0u, 0x4096CBE3u, 0x4096CBE4u, 0x40C90FDBu};
        const uint32_t sign = (g_rng() & 1u) << 31;
        switch (g_rng() % 10u)
        {
        case 0:
        case 1: setU32(at, 0u); break;
        case 2: setU32(at, 0x80000000u); break;
        case 3: setFloat(at, (g_rng() % 3u == 0u) ? -0.0683f : (sign ? -0.5235988f : 0.5235988f)); break;
        case 4:
        case 5: setFloat(at, (static_cast<float>(g_rng() % 2000001u) / 1000000.0f - 1.0f) * 4.712389f); break;
        case 6: setU32(at, sign | kEdges[g_rng() % (sizeof(kEdges) / 4u)]); break;
        case 7: setU32(at, sign | (static_cast<uint32_t>(g_rng()) & 0x7FFFFFu)); break;
        case 8: setFloat(at, angle()); break;
        default: setU32(at, gameFloat()); break;
        }
    }
    // M2: a cModel and its parts as the game lays them out (cModel.h): the model's pos pointer +0xF0 = &mtx[12]
    // (+0xB0), each part's anchor +0xD0 = &mtxLocal[12] (+0x30), parents the model or an earlier part (sometimes a
    // later one), parts +0x2C0 + 0x160 i after the model; flags, blend, rotOrder and partNum varied; now and then a
    // twist part (declined), a list shorter than partNum, a part in the frames or unaligned, NO_CALC with a set matrix.
    void setupModel(uint32_t address, R5900Context &ctx, uint32_t sp, uint32_t pick, uint32_t seg, uint32_t base,
                    bool twistSetup)
    {
        setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        setRotOrderTable();
        setThetaTable();
        setBlendTables(false);
        const uint32_t model = base + (pick == 0 ? 4u : 0u);
        const uint32_t count = static_cast<uint32_t>(g_rng() % 9u); // 0-8 parts
        const uint32_t end = model + 0x2C0u + 0x160u * 8u;
        for (uint32_t a = base; a < end; a += 4u)
            setFloat(a, static_cast<float>(static_cast<int>(g_rng() % 2001u) - 1000) / 500.0f);
        auto rigidAt = [](uint32_t at) {
            Mat4f m;
            randomRigid(m);
            setMat4f(at, m);
        };
        auto trsAt = [](uint32_t at) {
            Mat4f m;
            randomTrs(m);
            setMat4f(at, m);
        };
        auto scaleAt = [](uint32_t at) {
            for (uint32_t i = 0; i < 3u; ++i)
                setFloat(at + 4u * i, 0.5f + static_cast<float>(g_rng() % 1000u) / 500.0f);
            setFloat(at + 12u, 1.0f);
        };
        rigidAt(model + 0x80u);
        setU32(model + 0xF0u, ((g_rng() % 8u) ? model + 0xB0u : model + 0x30u) | seg);
        setAngles(model + 0x100u);
        scaleAt(model + 0x110u);
        scaleAt(model + 0x120u);
        setU32(model + 0x140u, static_cast<uint32_t>(g_rng() & ~0xFFull) | (pick < 14 ? g_rng() % 6u : 6u + g_rng() % 250u));
        uint32_t objFlags = static_cast<uint32_t>(g_rng()) & ~0x40824u;
        if (g_rng() % 4u == 0u)
            objFlags |= 0x800u; // the owner builds the matrix
        if (address == 0x14A038u ? g_rng() % 8u != 0u : g_rng() % 4u == 0u)
            objFlags |= 0x20u;  // near
        if (g_rng() % 2u)
            objFlags |= 0x40000u; // 0x1501D0's unscaled path (with bit 2 clear)
        setU32(model + 0x250u, objFlags);
        setFloat(model + 0x27Cu, (g_rng() % 2u) ? 0.0f : blendWeight());
        const uint32_t listed = (g_rng() % 16u == 0u && count != 0u) ? count - 1u : count; // a short list: declined
        setU32(model + 0x2B4u, (static_cast<uint32_t>(g_rng()) & ~0xFFu) | count);
        uint32_t parts[8];
        for (uint32_t i = 0; i < 8u; ++i)
            parts[i] = model + 0x2C0u + 0x160u * i;
        setU32(model + 0x144u, (listed ? parts[0] : 0u) | seg);
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t part = parts[i];
            rigidAt(part);
            trsAt(part + 0x40u);
            rigidAt(part + 0x80u);
            uint32_t anchor = part + 0x30u;
            const uint32_t a = static_cast<uint32_t>(g_rng() % 32u);
            if (a == 0)
                anchor = part + 0x20u;   // inside the rows written first: declined
            else if (a == 1)
                anchor = model + 0x30u;  // another struct's words
            else if (a == 2)
                anchor = sp - 0x200u;    // in the pass's window (below the callee's own frames): declined
            setU32(part + 0xD0u, anchor | seg);
            for (uint32_t k = 0; k < 3u; ++k)
            {
                setFloat(part + 0x100u + 4u * k, angle());
                setFloat(part + 0x130u + 4u * k, (g_rng() % 4u) ? angle() * 0.0625f : 0.0f);
            }
            scaleAt(part + 0x110u);
            scaleAt(part + 0x120u);
            // past the last part: read, never followed (random); a short list's end: 0 (the pass walks on into
            // address 0, zeroed here, as the original would)
            uint32_t next = i + 1u < listed ? parts[i + 1u] : i + 1u < count ? 0u : static_cast<uint32_t>(g_rng());
            setU32(part + 0x144u, next | seg);
            uint32_t parent = (i == 0u || g_rng() % 3u == 0u) ? model : parts[g_rng() % i];
            if (g_rng() % 16u == 0u && i + 1u < count)
                parent = parts[i + 1u]; // a later part: its world not built yet this pass
            setU32(part + 0x148u, parent | seg);
            uint32_t flags = static_cast<uint32_t>(g_rng()) & ~0x100818u;
            if (g_rng() % 4u == 0u)
                flags |= 0x8u;
            if (g_rng() % 6u == 0u)
                flags |= 0x10u;
            if (g_rng() % 4u == 0u)
                flags |= 0x100000u;
            if (g_rng() % 24u == 0u)
                flags |= 0x800u; // the twist
            if (twistSetup && g_rng() % 3u == 0u)
                flags |= 0x800u;
            setU32(part + 0x154u, flags);
            if (twistSetup)
                setTwistAngle(part + 0x150u);
        }
        if (twistSetup)
            setTwistTables();
        for (uint32_t a = 0; a < 0x200u; a += 4u)
            setU32(a, 0u);
        setGpr(ctx, 4, model | seg);
    }
    // ---- M3 batch 2: the root channels' decode (func_00159AD0, RecDecode_readHeader, func_00159DA0) -----------------
    // A block at 0x80000 + 0x800k: a record at +8 (+0 = count << 16 | kind << 12 | 0x0FF, a root channel's; +8 = the keys'
    // offset from the block, or kind 0's value), the keys at the offset. Kind 1: a real Hermite track (KM_TRACKS) or a
    // made-up one (src = its 12-byte header, K[i] = src + 0xC + 4i); 3: six floats, K[i] = src + 0x18 + 8i (u16 frame,
    // value, out, in); 5 (and the other kinds' blocks): K[i] = q + 16i (u16 frame, floats value, out, in). time(K[0]) = 0;
    // kind 1: time(K[i]) = the sum of K[1..i]'s first bytes; 3 / 5: K[i]'s frame. After the last key (kinds 3 / 5: after
    // a key at frame 0xFFFF) the block is 0xFF bytes to its end: any walk stops there (255 frames a kind-1 step, 0xFFFF a
    // kind-3 / 5 one), as the garbage after a real track lets it; a walk that never ends would hang the recompiled
    // original, so t stays below 0xFFFF frames whenever a walk can follow.
    struct DecodeTrack
    {
        uint32_t kind = 0, n = 0, count = 0, block = 0, record = 0, p = 0, keys = 0, stride = 4;
        std::vector<uint32_t> times;
        uint32_t last() const { return times.empty() ? 0u : times.back(); }
    };
    DecodeTrack decodeTrack(uint32_t kind)
    {
        DecodeTrack d;
        d.kind = kind;
        d.block = 0x80000u + 0x800u * static_cast<uint32_t>(g_rng() % 32u);
        for (uint32_t a = 0; a < 0x800u; a += 4u)
            setU32(d.block + a, static_cast<uint32_t>(g_rng()));
        d.record = d.block + 8u;
        const uint32_t off = 0x20u + 4u * static_cast<uint32_t>(g_rng() % 4u);
        d.p = d.block + off;
        const std::vector<RealTrack> &real = realTracks();
        uint32_t end; // the first byte after the keys (and kind 3 / 5's 0xFFFF key)
        if (kind == 1u)
        {
            d.stride = 4u, d.keys = d.p + 0xCu;
            if (!real.empty() && g_rng() % 4u)
            {
                const RealTrack &r = real[g_rng() % real.size()];
                d.n = r.n;
                std::memcpy(g_ramA + d.p, r.bytes.data(), r.bytes.size());
                std::memcpy(g_ramB + d.p, r.bytes.data(), r.bytes.size());
            }
            else
            {
                d.n = static_cast<uint32_t>(g_rng() % 40u) + 1u;
                for (uint32_t k = 0; k < 6u; ++k)
                    setU16(d.p + 2u * k, static_cast<uint16_t>(halfWord()));
                for (uint32_t k = 0; k < d.n; ++k) // frames since the last key: mostly a few, some 0
                    setU32(d.keys + 4u * k, (static_cast<uint32_t>(g_rng()) & ~0xFFu) | ((g_rng() % 6u == 0u) ? 0u : g_rng() % 12u));
            }
            uint32_t sum = 0;
            for (uint32_t k = 0; k < d.n; ++k)
            {
                if (k)
                    sum += g_ramA[d.keys + 4u * k];
                d.times.push_back(sum);
            }
            end = d.keys + 4u * d.n;
        }
        else
        {
            d.stride = kind == 3u ? 8u : 0x10u, d.keys = kind == 3u ? d.p + 0x18u : d.p;
            d.n = static_cast<uint32_t>(g_rng() % 40u) + 1u;
            if (kind == 3u)
                for (uint32_t k = 0; k < 6u; ++k)
                    setU32(d.p + 4u * k, gameFloat());
            uint32_t time = 0;
            for (uint32_t k = 0; k <= d.n; ++k) // key n: frame 0xFFFF
            {
                if (k && k < d.n)
                    time += (g_rng() % 6u == 0u) ? 0u : static_cast<uint32_t>(g_rng() % 12u) + 1u;
                if (k < d.n)
                    d.times.push_back(time);
                const uint32_t key = d.keys + d.stride * k;
                setU16(key, static_cast<uint16_t>(k == d.n ? 0xFFFFu : k ? time : g_rng())); // K[0]'s frame is never read
                if (kind == 3u)
                    for (uint32_t q = 1; q < 4u; ++q)
                        setU16(key + 2u * q, static_cast<uint16_t>(g_rng()));
                else
                    for (uint32_t q = 1; q < 4u; ++q)
                        setU32(key + 4u * q, gameFloat());
            }
            end = d.keys + d.stride * (d.n + 1u);
        }
        for (uint32_t a = end; a < d.block + 0x800u; ++a)
            g_ramA[a] = g_ramB[a] = 0xFFu;
        d.count = d.n;
        if (g_rng() % 16u == 0u)
            d.count = static_cast<uint32_t>(g_rng() % 2u); // fewer than 2 keys: the header's reset
        setU32(d.record, (d.count << 16) | (kind << 12) | 0x0FFu);
        setU32(d.record + 8u, (kind == 1u || kind == 3u || kind == 5u) ? off : gameFloat());
        return d;
    }
    uint32_t decodeKind() // the record's kind: mostly 1 (the only one in the game's roots with 0), any of the 16
    {
        const uint32_t k = static_cast<uint32_t>(g_rng() % 16u);
        return k < 9u ? 1u : k < 11u ? 3u : k < 13u ? 5u : k == 13u ? 0u : static_cast<uint32_t>(g_rng() % 16u);
    }
    void setupDecode(uint32_t address, R5900Context &ctx, uint32_t sp, uint32_t pick, uint32_t seg, uint32_t base)
    {
        setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        setHalfTable(g_rng() % 8u == 0u);
        const DecodeTrack d = decodeTrack(decodeKind());
        const bool walks = d.kind == 1u || d.kind == 3u || d.kind == 5u;
        const uint32_t n = static_cast<uint32_t>(d.times.size());
        const auto time = [&](uint32_t k) { return k < n ? d.times[k] : (d.kind == 1u ? d.last() + 255u : 0xFFFFu); };
        // the cursor (word-aligned, as the motion's +0x1B4 / +0x1D4 / +0x1F4): as a walk leaves it at key i (1 <= i <= n;
        // n = the first key past the last), fresh (i = 1, as the header leaves it), kind 0, or garbage (any kind byte and
        // frames); its values and tangents any game floats
        const uint32_t cursor = base + 4u * static_cast<uint32_t>(g_rng() % 8u);
        const uint32_t state = static_cast<uint32_t>(g_rng() % 10u);
        const uint32_t i = (state < 3u || n < 2u) ? 1u : 1u + static_cast<uint32_t>(g_rng() % n);
        for (uint32_t a = 0; a < 0x20u; a += 4u)
            setU32(cursor + a, gameFloat());
        uint32_t cursorKind = walks ? d.kind : static_cast<uint32_t>(g_rng() % 16u);
        uint32_t t0 = time(i - 1u), t1 = time(i);
        if (state == 8u)
            cursorKind = 0u;
        else if (state == 9u)
        {
            cursorKind = (g_rng() % 2u) ? decodeKind() : static_cast<uint32_t>(g_rng() % 256u);
            t0 = static_cast<uint32_t>(g_rng() % 1200u), t1 = static_cast<uint32_t>(g_rng() % 1200u);
        }
        g_ramA[cursor] = g_ramB[cursor] = static_cast<uint8_t>(cursorKind);
        setU32(cursor + 4u, d.p);
        setU32(cursor + 8u, d.keys + d.stride * i);
        setU16(cursor + 0xCu, static_cast<uint16_t>(t0));
        setU16(cursor + 0xEu, static_cast<uint16_t>(t1));
        // t: a key's time (the equal path), between keys, x.5 (60 FPS), before t0 (start over), past the end, specials
        const float keyTime = n ? static_cast<float>(d.times[g_rng() % n]) : 0.0f;
        float t;
        const uint32_t tp = static_cast<uint32_t>(g_rng() % 10u);
        if (tp < 3u)
            t = keyTime;
        else if (tp < 6u)
            t = keyTime + static_cast<float>(g_rng() % 1000u) / 1000.0f * ((g_rng() % 4u) ? 1.0f : -1.0f);
        else if (tp < 7u)
            t = keyTime + 0.5f;
        else if (tp < 8u)
            t = (g_rng() % 2u) ? -static_cast<float>(g_rng() % 10u) : 0.0f;
        else if (tp < 9u)
            t = static_cast<float>(d.last() + static_cast<uint32_t>(g_rng() % 20u)) + ((g_rng() % 2u) ? 0.25f : 0.0f);
        else
        {
            // any game float when the cursor can't walk (a walk past 0xFFFF frames never ends), else -0, a denormal, a
            // negative one, or the top exponent's negatives
            uint32_t bits = gameFloat();
            if (cursorKind == 1u || cursorKind == 3u || cursorKind == 5u)
            {
                const uint32_t s = static_cast<uint32_t>(g_rng() % 4u);
                bits = s == 0u ? 0x80000000u : s == 1u ? (static_cast<uint32_t>(g_rng()) & 0x807FFFFFu)
                     : s == 2u ? (bits | 0x80000000u) : (0xFF800000u | (static_cast<uint32_t>(g_rng()) & 0x7FFFFFu));
            }
            std::memcpy(&t, &bits, 4);
        }
        ctx.f[12] = t;
        uint32_t record = d.record;
        if (address == 0x1599B0u && pick == 10u && d.kind == 1u && d.count >= 2u && g_rng() % 2u)
            setU32(d.record + 8u, sp - 0x30u - d.block); // the keys in the window (0x159DA0 reads s0's / f20's saves): declined
        else if (address == 0x1599B0u && (pick == 10u || pick == 11u))
        {
            // the record in the stack window (sp - 8: read intact by the original), or over the cursor (read after the
            // kind's write): both declined
            record = pick == 10u ? sp - 8u : cursor + 8u;
            std::memcpy(g_ramA + record, g_ramA + d.record, 12);
            std::memcpy(g_ramB + record, g_ramA + d.record, 12);
        }
        if (address == 0x159DA0u && pick == 10u && cursorKind == 1u)
            setU32(cursor + 4u, sp - 0x20u); // src in the frame (s0's save): declined
        setGpr(ctx, 4, cursor | seg), setGpr(ctx, 5, d.block | seg), setGpr(ctx, 6, record | seg);
    }

    // ---- M4: the pose func_00158328 and its kind-3 interpolator func_00158FC8 ------------------------------------------
    // Real mtb3 blocks (KM_BLOCKS=<file>: u32 records, u32 frames, u32 bytes, the block; tools/native/make_tracks.py
    // --blocks from the game's em00.dat / pl00.dat in the sandbox, never committed); without it, made-up ones.
    struct RealBlock
    {
        uint32_t records, frames;
        std::vector<uint8_t> bytes;
    };
    const std::vector<RealBlock> &realBlocks()
    {
        static const std::vector<RealBlock> blocks = [] {
            std::vector<RealBlock> out;
            const char *path = std::getenv("KM_BLOCKS");
            std::FILE *f = path ? std::fopen(path, "rb") : nullptr;
            if (!f)
                return out;
            uint32_t head[3];
            while (std::fread(head, 4, 3, f) == 3)
            {
                RealBlock b{head[0], head[1], std::vector<uint8_t>(head[2])};
                if (std::fread(b.bytes.data(), 1, head[2], f) != head[2])
                    break;
                out.push_back(std::move(b));
            }
            std::fclose(f);
            std::printf("KM_BLOCKS: %zu real mtb3 blocks\n", out.size());
            return out;
        }();
        return blocks;
    }
    // the real blocks' kind-3 tracks (0x18 + 8n bytes each)
    const std::vector<RealTrack> &realKind3()
    {
        static const std::vector<RealTrack> tracks = [] {
            std::vector<RealTrack> out;
            for (const RealBlock &b : realBlocks())
                for (uint32_t k = 0; k < b.records && 8u + 12u * k + 12u <= b.bytes.size(); ++k)
                {
                    const uint8_t *r = b.bytes.data() + 8u + 12u * k;
                    uint32_t off;
                    std::memcpy(&off, r + 8, 4);
                    const uint32_t n = r[2] | (r[3] << 8);
                    if ((r[1] >> 4) == 3u && off + 0x18u + 8u * n <= b.bytes.size())
                        out.push_back(RealTrack{n, b.frames, std::vector<uint8_t>(b.bytes.begin() + off,
                                                                                  b.bytes.begin() + off + 0x18u + 8u * n)});
                }
            return out;
        }();
        return tracks;
    }
    // A made-up kind-3 track: six game floats, n keys (u16 frame, ascending from 0 or a few frames, mostly a few apart,
    // some on one frame; value / in / out any 16 bits), then a key at frame 0xFFFF (where a decode's walk stops).
    void kind3Track(uint32_t at, uint32_t n)
    {
        for (uint32_t k = 0; k < 6u; ++k)
            setU32(at + 4u * k, gameFloat());
        uint32_t frame = (g_rng() % 4u) ? 0u : static_cast<uint32_t>(g_rng() % 20u);
        for (uint32_t k = 0; k <= n; ++k)
        {
            const uint32_t key = at + 0x18u + 8u * k;
            if (k)
                frame += (g_rng() % 6u == 0u) ? 0u : static_cast<uint32_t>(g_rng() % 12u) + 1u;
            setU16(key, static_cast<uint16_t>(k == n ? 0xFFFFu : frame));
            for (uint32_t q = 1; q < 4u; ++q)
                setU16(key + 2u * q, static_cast<uint16_t>(g_rng()));
        }
    }
    // A made-up Hermite (kind-1) track: six half floats, n keys (frames since the last: mostly a few, some 0)
    void hermiteTrack(uint32_t at, uint32_t n)
    {
        for (uint32_t k = 0; k < 6u; ++k)
            setU16(at + 2u * k, static_cast<uint16_t>(halfWord()));
        for (uint32_t k = 0; k < n; ++k)
            setU32(at + 0xCu + 4u * k, (static_cast<uint32_t>(g_rng()) & ~0xFFu) | ((g_rng() % 6u == 0u) ? 0u : g_rng() % 12u));
    }
    // The pose's table 0x3BD910 (the ELF's entries; wild: some of kinds 0-6 swapped for another runnable interpolator,
    // so the native follows the pointer, not the kind: kinds 1 / 3 / 5 (+8 a track's offset) to any, kinds 0 / 2 / 6 (+8
    // a value) only to one that reads no track; KeyTrack_sample is never an entry a record reaches here)
    void setKindTable(bool wild)
    {
        static constexpr uint32_t kElf[16] = {0x158CC8u, 0x158CD0u, 0x158FB8u, 0x158FC8u, 0x159200u, 0x159300u, 0x159490u, 0u,
                                              0x566E50u, 0u, 0u, 1u, 2u, 3u, 4u, 5u};
        static constexpr uint32_t kRunnable[6] = {0x158CC8u, 0x158FB8u, 0x159490u, 0x158CD0u, 0x158FC8u, 0x159300u};
        for (uint32_t k = 0; k < 16u; ++k)
        {
            const bool track = k == 1u || k == 3u || k == 5u;
            setU32(0x3BD910u + 4u * k, (wild && k < 7u && k != 4u && g_rng() % 4u == 0u) ? kRunnable[g_rng() % (track ? 6u : 3u)]
                                                                                       : kElf[k]);
        }
    }
    // Runs a recompiled function on RAM A during a setup (nothing comes due; the charges are the setup's, not the call's)
    void runOnA(void (*f)(uint8_t *, R5900Context *, PS2Runtime *), R5900Context ctx)
    {
        const int due = g_dueAt, calls = g_checkpointCalls;
        const uint64_t charged = g_charged;
        g_dueAt = 0;
        f(g_ramA, &ctx, g_rt);
        g_dueAt = due, g_checkpointCalls = calls, g_charged = charged;
    }
    void copyAtoB(uint32_t at, uint32_t size) { std::memcpy(g_ramB + at, g_ramA + at, size); }

    // The pose's object (a0, 16-aligned) with up to 16 parts after it (0x220 apart: the cursors reach +0x214), its parts
    // list at +0x440, the block (a real one at 0xA0000 + 0x1000k, padded with 0x800 bytes of 0xFF, or a made-up one at
    // 0xA0000 + 0x8000k); flags, partners (+0x14C), anchors (+0xD0: mostly the part's +0x70; now and then the object's
    // or another part's words), fp (+0x434 bit 1), the blend (+0x27C). Every cursor a record reaches starts from
    // RecDecode_readHeader (as setMotionInfo does), the others kind 0; half the time a recompiled pose at an earlier t
    // walks them on first. t: a key's frame, between, x.5, before the start, past the end, -0 / a denormal / negatives
    // (never far past the end: a walk past 0xFFFF frames never ends).
    void setupPose(R5900Context &ctx, uint32_t sp, uint32_t seg, uint32_t base, bool wild)
    {
        setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        setHalfTable(wild && g_rng() % 2u);
        setThetaTable();
        const std::vector<RealBlock> &real = realBlocks();
        uint32_t block, frames = 0, blockParts = 0;
        std::vector<uint32_t> times; // key times to aim t at
        if (!real.empty() && g_rng() % 4u)
        {
            const RealBlock &b = real[g_rng() % real.size()];
            block = 0xA0000u + 0x1000u * static_cast<uint32_t>(g_rng() % 16u);
            std::memcpy(g_ramA + block, b.bytes.data(), b.bytes.size());
            std::memcpy(g_ramB + block, b.bytes.data(), b.bytes.size());
            std::memset(g_ramA + block + b.bytes.size(), 0xFF, 0x800), std::memset(g_ramB + block + b.bytes.size(), 0xFF, 0x800);
            frames = b.frames;
            for (uint32_t k = 0; k < b.records; ++k)
            {
                const uint8_t p = b.bytes[8u + 12u * k];
                if (p != 0xFFu && b.bytes[9u + 12u * k] != 0xFFu)
                    blockParts = std::max<uint32_t>(blockParts, p + 1u);
            }
            for (uint32_t k = 0; k < 8u && frames; ++k)
                times.push_back(static_cast<uint32_t>(g_rng() % frames));
            setKindTable(false); // (a swapped entry reads a real track as another kind's: past its block)
        }
        else
        {
            block = 0xA0000u + 0x8000u * static_cast<uint32_t>(g_rng() % 8u);
            std::memset(g_ramA + block, 0xFF, 0x8000), std::memset(g_ramB + block, 0xFF, 0x8000);
            blockParts = static_cast<uint32_t>(g_rng() % 10u);
            uint32_t rec = block + 8u, data = (block + 8u + 12u * (10u + 9u * blockParts) + 15u) & ~15u;
            auto record = [&](uint32_t part, uint32_t ch) {
                const bool decode = ch < 3u ? part == 0xFFu : ch < 6u && part != 0xFFu;
                const uint32_t r = static_cast<uint32_t>(g_rng() % 16u);
                uint32_t kind = decode ? (r < 10u ? 1u : r < 13u ? 0u : 3u)
                                       : (r < 9u ? 1u : r < 12u ? 0u : r < 14u ? 3u : r == 14u ? ((g_rng() % 2u) ? 2u : 6u) : 5u);
                uint32_t n = static_cast<uint32_t>(g_rng() % 30u) + ((g_rng() % 8u) ? 2u : 0u);
                uint32_t payload = gameFloat();
                if (kind == 1u)
                {
                    hermiteTrack(data, n);
                    uint32_t sum = 0;
                    for (uint32_t k = 0; k < n; ++k)
                        times.push_back(sum += g_ramA[data + 0xCu + 4u * k]);
                    payload = data - block, data += (0xCu + 4u * n + 15u) & ~15u;
                }
                else if (kind == 3u || kind == 5u)
                {
                    kind3Track(data, n);
                    for (uint32_t k = 0; k < n; ++k)
                        times.push_back(g_ramA[data + 0x18u + 8u * k] | (g_ramA[data + 0x19u + 8u * k] << 8));
                    payload = data - block, data += (0x18u + 8u * (n + 1u) + 15u) & ~15u;
                }
                else
                    n = static_cast<uint32_t>(g_rng() % 4u);
                setU32(rec, (n << 16) | (kind << 12) | (ch << 8) | part);
                setU32(rec + 4u, static_cast<uint32_t>(g_rng()));
                setU32(rec + 8u, payload);
                rec += 12u;
            };
            for (uint32_t ch = 0; ch < 9u; ++ch)
                if (g_rng() % 3u)
                    record(0xFFu, ch);
            for (uint32_t p = 0; p < blockParts; ++p)
                for (uint32_t ch = 0; ch < 9u; ++ch)
                    if (g_rng() % ((ch < 3u || ch > 5u) ? 4u : 2u) == 0u)
                        record(p, ch);
            setU32(rec, 0x0000FF7Fu); // the terminator {0x7F, 0xFF}
            setKindTable(wild);
            for (uint32_t t : times)
                frames = std::max(frames, t + 1u);
        }
        setU32(block, 0x3362746Du); // "mtb3" (real blocks have it already)
        // the object and its parts
        const uint32_t obj = base, count = std::min<uint32_t>(16u, static_cast<uint32_t>(g_rng() % (blockParts + 3u)));
        const uint32_t list = obj + 0x440u, first = obj + 0x480u;
        for (uint32_t a = obj; a < first + 0x220u * 16u; a += 4u)
            setU32(a, gameFloat());
        auto part = [&](uint32_t i) { return first + 0x220u * i; };
        for (uint32_t i = 0; i < 16u; ++i) // (every part a partner may name has its fields)
        {
            const uint32_t pa = part(i);
            setU32(list + 4u * i, ((g_rng() % 32u == 0u && i) ? part(i - 1u) : pa) | seg); // now and then a part twice
            uint32_t flags = static_cast<uint32_t>(g_rng());
            for (const auto &[bit, odds] : std::initializer_list<std::pair<uint32_t, uint32_t>>{
                     {0x1u, 16u}, {0x80u, 2u}, {0x100u, 8u}, {0x200u, 8u}, {0x400u, 8u}, {0x2000u, 4u}, {0x8000u, 4u},
                     {0x100000u, 4u}, {0x800000u, 4u}, {0x1000000u, 8u}, {0x2000000u, 8u}})
                flags = g_rng() % odds == 0u ? flags | bit : flags & ~bit;
            setU32(pa + 0x154u, flags);
            const uint32_t partner = g_rng() % 4u ? 0u : (g_rng() % 4u ? part(i ^ 1u) : pa);
            setU32(pa + 0x14Cu, partner ? (partner | seg) : 0u);
            const uint32_t a = static_cast<uint32_t>(g_rng() % 32u);
            // (a == 2: z lands on the count +0x2B4, which the loop re-reads per lookup: parts past it are 0)
            setU32(pa + 0xD0u, (a == 0u ? obj + 0x340u : a == 1u ? part((i + 1u) % 16u) + 0x100u
                               : a == 2u && g_rng() % 4u == 0u ? obj + 0x2ACu : pa + 0x70u) | seg);
        }
        // fp, the blend, the clock
        setU32(obj + 0x434u, (static_cast<uint32_t>(g_rng()) & ~0xFFFFu) | ((g_rng() % 3u == 0u) ? 2u : 0u) |
                                 static_cast<uint32_t>(g_rng() % 0x10000u & ~2u));
        setFloat(obj + 0x27Cu, (g_rng() % 2u) ? 0.0f : (g_rng() % 8u) ? blendWeight() : -blendWeight());
        setU32(obj + 0x428u, block | ((g_rng() % 4u == 0u) ? seg : 0u));
        setU32(obj + 0x278u, list | seg);
        setU32(obj + 0x2B4u, (static_cast<uint32_t>(g_rng()) & ~0xFFu) | count);
        // the cursors: kind 0 (values only), then readHeader for each one a record reaches (the root's, each part's and
        // its partner's: the mirrored parts decode on their partner's)
        for (uint32_t c = obj + 0x1B4u; c < obj + 0x214u; c += 0x20u)
            g_ramA[c] = g_ramB[c] = 0u;
        for (uint32_t i = 0; i < 16u; ++i)
            for (uint32_t c = part(i) + 0x1B4u; c < part(i) + 0x214u; c += 0x20u)
                g_ramA[c] = g_ramB[c] = 0u;
        auto header = [&](uint32_t cursor, uint32_t record) {
            R5900Context h = ctx;
            setGpr(h, 29, sp), setGpr(h, 31, 0x00123450u);
            setGpr(h, 4, cursor), setGpr(h, 5, block), setGpr(h, 6, record);
            h.pc = 0x1599B0u;
            runOnA(&RecDecode_readHeader_0x1599b0, h);
            copyAtoB(cursor, 0x20u);
            copyAtoB(sp - 0x200u, 0x200u); // its frame
        };
        for (uint32_t rec = block + 8u; rec < block + 8u + 12u * 160u; rec += 12u)
        {
            const uint32_t p = g_ramA[rec], ch = g_ramA[rec + 1u] & 0xFu;
            if (g_ramA[rec + 1u] == 0xFFu)
                break;
            if (p == 0xFFu && ch < 3u)
                header(obj + 0x1B4u + 0x20u * ch, rec);
            else if (p < 16u && ch >= 3u && ch < 6u)
            {
                header(part(p) + 0x1B4u + 0x20u * (ch - 3u), rec);
                header(part(p ^ 1u) + 0x1B4u + 0x20u * (ch - 3u), rec);
            }
        }
        // t
        const float key = times.empty() ? 0.0f : static_cast<float>(times[g_rng() % times.size()]);
        float t;
        const uint32_t tp = static_cast<uint32_t>(g_rng() % 10u);
        if (tp < 3u)
            t = key;
        else if (tp < 6u)
            t = key + static_cast<float>(g_rng() % 1000u) / 1000.0f * ((g_rng() % 4u) ? 1.0f : -1.0f);
        else if (tp < 7u)
            t = key + 0.5f;
        else if (tp < 8u)
            t = (g_rng() % 2u) ? -static_cast<float>(g_rng() % 10u) : 0.0f;
        else if (tp < 9u)
            t = static_cast<float>(frames + static_cast<uint32_t>(g_rng() % 20u)) + ((g_rng() % 2u) ? 0.25f : 0.0f);
        else
        {
            const uint32_t s = static_cast<uint32_t>(g_rng() % 3u);
            const uint32_t bits = s == 0u ? 0x80000000u : s == 1u ? (static_cast<uint32_t>(g_rng()) & 0x807FFFFFu)
                                                        : (0x80000000u | static_cast<uint32_t>(g_rng() % 0x41000000u));
            std::memcpy(&t, &bits, 4);
        }
        if (g_rng() % 2u) // a pose at an earlier (or a later) frame walked the cursors first
        {
            setFloat(obj + 0x430u, std::max(0.0f, t - static_cast<float>(g_rng() % 30u) + ((g_rng() % 4u) ? 0.0f : 40.0f)));
            R5900Context w = ctx;
            setGpr(w, 29, sp), setGpr(w, 31, 0x00123450u), setGpr(w, 4, obj);
            w.pc = 0x158328u;
            runOnA(&func_00158328_0x158328, w);
            copyAtoB(obj, first + 0x220u * 16u - obj);
            copyAtoB(sp - 0x200u, 0x200u);
            copyAtoB(0u, 0x400u); // a part past a re-read count is 0: its fields are low RAM's
            g_ramA[obj + 0x2B4u] = g_ramB[obj + 0x2B4u] = static_cast<uint8_t>(count); // (an anchor on the count wrote it)
        }
        setFloat(obj + 0x430u, t);
        setGpr(ctx, 4, obj | seg);
    }


    // ---- M5 batch 1: matrix to Euler (func_00147C88) and its helpers ---------------------------------------------------
    // The ELF's tables: capVu0Atan2's (setBlendTables), 0x147C88's jump table 0x41EA20 (now and then an entry patched:
    // declined), _LIB_VERSION 0x45F024 (1 = _XOPEN_; sometimes -1 / 0 / 2). A matrix: a TRS (random rotation, each row
    // scaled), or a signed axis permutation scaled (the asin clamps at +-1, atan2's 1e-5 paths), now and then a zero row
    // (sqrt.s of 0: declined) or wild words; out on the matrix sometimes (every read comes first).
    float edgeValue() // a value for the scalar helpers: their branch edges and specials
    {
        static constexpr uint32_t kEdges[] = {0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x3F000000u, 0xBF000000u,
                                              0x3F79999Au, 0x3F799999u, 0x32000000u, 0x31FFFFFFu, 0x3727C5ACu, 0x3727C5ABu,
                                              0x3F800001u, 0x00400000u, 0x7F7FFFFFu, 0x7F800000u, 0x7FC00000u, 0xB727C5ACu};
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        uint32_t bits;
        if (pick < 4u)
        {
            const float f = static_cast<float>(static_cast<int>(g_rng() % 2000001u) - 1000000) / 1000000.0f;
            std::memcpy(&bits, &f, 4);
        }
        else if (pick < 6u)
            bits = kEdges[g_rng() % (sizeof(kEdges) / 4u)] + ((g_rng() % 4u == 0u) ? static_cast<uint32_t>(g_rng() % 3u) : 0u);
        else if (pick < 7u)
            bits = gameFloat();
        else
            bits = static_cast<uint32_t>(g_rng());
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    void eulerMatrix(uint32_t at, bool wild)
    {
        Mat4f m;
        randomTrs(m);
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        if (pick < 2u) // a signed axis permutation, each row scaled
        {
            static constexpr int kPerm[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
            const int *pp = kPerm[g_rng() % 6u];
            for (int r = 0; r < 3; ++r)
            {
                const float sc = (g_rng() % 2u) ? 1.0f : 0.5f + static_cast<float>(g_rng() % 1000u) / 500.0f;
                for (int k = 0; k < 3; ++k)
                    m.v[4 * r + k] = (k == pp[r]) ? ((g_rng() % 2u) ? sc : -sc) : 0.0f;
            }
        }
        setMat4f(at, m);
        if (pick == 2u)
            for (uint32_t k = 0; k < 3u; ++k)
                setU32(at + 16u * static_cast<uint32_t>(g_rng() % 3u) + 4u * k, 0u); // a zero row
        if (wild && pick == 3u)
            for (uint32_t k = 0; k < 12u; ++k)
                if (g_rng() % 4u == 0u)
                    setU32(at + 4u * k, gameFloat());
    }
    void setupEuler(uint32_t address, R5900Context &ctx, uint32_t sp, uint32_t pick, uint32_t seg, uint32_t base, bool wild)
    {
        setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        setBlendTables(false);
        static constexpr uint32_t kCases[6] = {0x147CF8u, 0x147DA0u, 0x147E5Cu, 0x147F14u, 0x147FB4u, 0x148070u};
        for (uint32_t k = 0; k < 6u; ++k)
            setU32(0x41EA20u + 4u * k, (wild && g_rng() % 32u == 0u) ? kCases[(k + 1u) % 6u] : kCases[k]);
        const uint32_t lib = static_cast<uint32_t>(g_rng() % 8u);
        setU32(0x45F024u, lib < 5u ? 1u : lib == 5u ? 0xFFFFFFFFu : lib == 6u ? 0u : 2u);
        switch (address)
        {
        case 0x1F8180u: // atan2(y, x)
        {
            float y = edgeValue(), xv = edgeValue();
            if (pick < 8u) // a direction scaled, as the game asks
            {
                const float a = angle(), r = std::ldexp(0.5f + static_cast<float>(g_rng() % 1000u) / 1000.0f, static_cast<int>(g_rng() % 30u) - 20);
                y = std::sin(a) * r, xv = std::cos(a) * r;
            }
            ctx.f[12] = y, ctx.f[13] = xv;
            return;
        }
        case 0x1F8140u: // acos(x)
        case 0x3A1B78u: // asinf(x)
            ctx.f[12] = (pick < 6u) ? std::cos(angle()) : edgeValue();
            return;
        default: // MtxGetScaleVec(out, m), func_00147C88(out, m, order)
        {
            const uint32_t m = base + 0x100u, out = pick == 0u ? m : pick == 1u ? m + 0x10u : base + 0x40u;
            eulerMatrix(m, wild);
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, m | seg);
            setGpr(ctx, 6, (static_cast<uint32_t>(g_rng()) & ~0xFFu) | ((g_rng() % 8u) ? g_rng() % 6u : 6u + g_rng() % 250u));
            return;
        }
        }
    }

    // ---- M5 batch 2: the IK leaves ------------------------------------------------------------------------------------
    // capVu0ApplyMatrixXYZ(out, m, v): a TRS matrix (sometimes wild words: past 2^62 declines), v an anchor-like vector;
    // out on v or on a row (every read first), addresses off by a word (lqc2 / sqc2 mask them).
    // Quat_rotatePoint(out, q, p): a unit quaternion (sometimes scaled, the scalar helpers' edges, wild words), a point;
    // out on q or p (every read first), q / p in the frame or out unaligned (declined).
    // func_0015ABA0(q, a, b): two directions (sometimes parallel or zero: the lengths' 0 path; edges; wild), b's w random;
    // out on a or b; a unaligned or in the window (declined); now and then 0x15A190's next table wrong (declined).
    // cModel_aimIkPart(model, part, target): setupModel's model and parts, the part's child its next with the part as its
    // parent (sometimes not), the part's position pointer +0xF0 its world's translation (sometimes the child's anchor, a
    // word off, in the window), a target (sometimes on the part's own words), twist and unscaled joins as setupModel's.
    void setupIk(uint32_t address, Call &call, uint32_t sp, uint32_t pick, uint32_t seg, uint32_t base, bool wild)
    {
        R5900Context &ctx = call.ctx;
        setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        auto vec = [](uint32_t at, int n, float scale) {
            for (int k = 0; k < n; ++k)
                setFloat(at + 4u * static_cast<uint32_t>(k),
                         static_cast<float>(static_cast<int>(g_rng() % 2001u) - 1000) / 1000.0f * scale);
        };
        auto getFloat = [](uint32_t at) {
            float f;
            std::memcpy(&f, g_ramA + at, 4);
            return f;
        };
        auto edges = [](uint32_t at, int n) {
            for (int k = 0; k < n; ++k)
                setFloat(at + 4u * static_cast<uint32_t>(k), edgeValue());
        };
        switch (address)
        {
        case 0x1F8350u: // capVu0ApplyMatrixXYZ(out, m, v)
        {
            const uint32_t m = base + 0x100u, v = base + 0x200u;
            Mat4f mm;
            randomTrs(mm);
            setMat4f(m, mm);
            vec(v, 4, (g_rng() % 4u) ? 2.0f : 300.0f);
            if (wild && g_rng() % 2u)
                for (uint32_t k = 0; k < 12u; ++k)
                    if (g_rng() % 4u == 0u)
                        setU32(m + 4u * k, gameFloat());
            if (wild && g_rng() % 4u == 0u)
                setU32(v + 4u * static_cast<uint32_t>(g_rng() % 4u), gameFloat());
            uint32_t out = base + 0x40u, a1 = m, a2 = v;
            if (pick == 0)
                out = v;
            else if (pick < 4)
                out = m + 0x10u * (pick - 1u);
            else if (pick == 4)
                out += 4u, a1 += 8u, a2 += 12u;
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, a1 | seg), setGpr(ctx, 6, a2 | seg);
            return;
        }
        case 0x15ADA0u: // Quat_rotatePoint(out, q, p): v0 = out
        {
            uint32_t q = base + 0x100u, p = base + 0x200u, out = base + 0x40u;
            setQuat(q);
            const uint32_t qp = static_cast<uint32_t>(g_rng() % 8u);
            if (qp == 0)
                for (uint32_t k = 0; k < 4u; ++k)
                    setFloat(q + 4u * k, getFloat(q + 4u * k) * 3.0f);
            else if (qp == 1)
                edges(q, 4);
            else if (qp == 2 && wild)
                floatsAt(q, 4, true);
            vec(p, 4, (g_rng() % 2u) ? 1.0f : 500.0f);
            if (g_rng() % 8u == 0u)
                edges(p, 3);
            else if (wild && g_rng() % 4u == 0u)
                floatsAt(p, 3, true);
            if (pick == 0)
                out = q;
            else if (pick == 1)
                out = p;
            else if (pick == 2)
                out = q + 4u; // overlapping q: every read comes first
            else if (pick == 3)
                q = sp - 0x30u, setQuat(q); // in the frame: declined
            else if (pick == 4)
                out += 2u; // unaligned: declined
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, q | seg), setGpr(ctx, 6, p | seg);
            return;
        }
        case 0x15ABA0u: // func_0015ABA0(q, a, b)
        {
            setBlendTables(true);
            uint32_t out = base + 0x40u, a = base + 0x100u, b = base + 0x200u;
            vec(a, 3, 1.0f), vec(b, 4, (g_rng() % 4u) ? 1.0f : 80.0f);
            const uint32_t sp2 = static_cast<uint32_t>(g_rng() % 10u);
            if (sp2 == 0) // parallel: b x a = 0
                for (uint32_t k = 0; k < 3u; ++k)
                    setFloat(a + 4u * k, getFloat(b + 4u * k) * ((g_rng() % 2u) ? 2.0f : -0.5f));
            else if (sp2 == 1)
                for (uint32_t k = 0; k < 3u; ++k)
                    setU32(((g_rng() % 2u) ? a : b) + 4u * k, 0u); // a zero vector
            else if (sp2 == 2)
                edges(g_rng() % 2u ? a : b, 3);
            else if (sp2 == 3 && wild)
                floatsAt(g_rng() % 2u ? a : b, 3, true);
            if (pick == 0)
                out = a;
            else if (pick == 1)
                out = b;
            else if (pick == 2)
                a += 2u; // unaligned: declined
            else if (pick == 3)
                b += 4u; // lqc2 masks it
            else if (pick == 4)
                a = sp - 0x40u; // in the window: declined
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, a | seg), setGpr(ctx, 6, b | seg);
            if (g_rng() % 4u) // five guest calls, each a checkpoint: most runs to the end
                call.dueAt = 0;
            return;
        }
        default: // cModel_aimIkPart(model, part, target)
        {
            const uint32_t model = base + (pick == 0 ? 4u : 0u); // setupModel's (unaligned: declined)
            uint32_t count = 0;
            do // a part and its child: two parts at least
            {
                setupModel(0x153808u, ctx, sp, pick, seg, base, g_rng() % 2u == 0u);
                count = g_ramA[model + 0x2B4u];
            } while (count < 2u);
            const uint32_t i = static_cast<uint32_t>(g_rng() % (count - 1u));
            const uint32_t part = model + 0x2C0u + 0x160u * i, child = part + 0x160u;
            setU32(part + 0x144u, child | seg);
            if (g_rng() % 8u)
                setU32(child + 0x148u, part | seg);
            if (g_rng() % 16u == 0u)
                setU32(child + 0xD0u, (child + 0x34u) | seg); // the anchor a word off: lqc2 masks it, 0x1501D0 reads it whole
            uint32_t parentOfPart = 0;
            std::memcpy(&parentOfPart, g_ramA + part + 0x148u, 4);
            if (g_rng() % 8u == 0u) // the parent's world row 3 w (1.0 in a rigid matrix): the inverse carries it
                setFloat((parentOfPart & PS2_RAM_MASK) + 0xBCu, static_cast<float>(g_rng() % 2001u) / 1000.0f);
            const uint32_t pp = static_cast<uint32_t>(g_rng() % 16u);
            uint32_t pos = part + 0xB0u;
            if (pp == 0)
                pos = child + 0x30u; // the child's anchor: Apply writes the vector it reads
            else if (pp == 1)
                pos = part + 0xB4u; // a word off: declined
            else if (pp == 2)
                pos = sp - 0x100u; // in the window: declined
            else if (pp == 3)
                pos = part + 0x30u; // the part's local translation (rewritten by the second MulMatrix)
            setU32(part + 0xF0u, pos | seg);
            uint32_t target = base + 0xE00u + 0x10u * static_cast<uint32_t>(g_rng() % 8u);
            vec(target, 4, 200.0f);
            const uint32_t tp = static_cast<uint32_t>(g_rng() % 16u);
            if (tp == 0)
                target = part + 0xB0u; // the part's own translation
            else if (tp == 1)
                target = child + 0x30u;
            else if (tp == 2 && wild)
                floatsAt(target, 4, true);
            if (wild && g_rng() % 4u == 0u)
                setU32(part + 4u * static_cast<uint32_t>(g_rng() % 16u), gameFloat());
            setGpr(ctx, 4, model | seg), setGpr(ctx, 5, part | seg), setGpr(ctx, 6, target | seg);
            if (g_rng() % 4u)
                call.dueAt = 0;
            return;
        }
        }
    }

    // ---- M5 batch 3: func_00153158(A, B, C), IK's two-bone solve -----------------------------------------------------
    // Three parts (A the upper bone, B the lower, C the end; cParts +0xF0 a position pointer, +0x158 the bone length, A
    // +0x160 a unit quaternion, A / B +0x80 world matrices, B +0xD0 its anchor), as the game lays them out (pos =
    // &mtx[12], anchor = &mtxLocal[12]). C's reach from A: 0 (A on C: sqrt.s of 0, declined), exactly la + lb or just
    // under (the clamps at 1.0: capVu0Acos's own decline), |la - lb| (folded), past la + lb (straight: no bend), mostly in
    // between (bent). The tables (capVu0Atan2's, 0x15A190's next, capVu0Cos's, 0x3BD8A0) mostly the ELF's; the debug bit
    // sometimes set (declined). Not standard (the vectors take standard: none of these): pos a word off (lqc2 masks it,
    // swc1 puts it back at the word), another vector, in the frame window or the frame copy's own address (declined),
    // two bytes off (declined); B's anchor or out on A's rows (step 9 reads what step 8 wrote), out on C's position or a
    // word off, B's own row 3, the anchor in the window (declined); B = A, C = B; unaligned parts (declined); wild words.
    void setupIkSolve(Call &call, uint32_t sp, uint32_t seg, uint32_t base, bool wild, bool standard)
    {
        R5900Context &ctx = call.ctx;
        setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
        auto unit01 = [] { return static_cast<float>(g_rng() % 100001u) / 100000.0f; };
        auto getFloat = [](uint32_t at) {
            float f;
            std::memcpy(&f, g_ramA + at, 4);
            return f;
        };
        setBlendTables(!standard);
        if (standard || g_rng() % 8u)
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(0x3BF140u + 4u * k, kSinPolynomial[k]);
        else
            floatsAt(0x3BF140u, 4, false);
        const uint32_t xp = standard ? 0u : static_cast<uint32_t>(g_rng() % 16u);
        if (xp < 13u)
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(0x3BD8A0u + 4u * k, (k == 0u || k == 3u) ? 0x3F800000u : 0u);
        else if (xp == 13u)
            setQuat(0x3BD8A0u);
        else
            floatsAt(0x3BD8A0u, 4, wild);
        setU32(0x747A2Cu, (static_cast<uint32_t>(g_rng()) & ~1u) | ((!standard && g_rng() % 16u == 0u) ? 1u : 0u));
        const uint32_t ap = standard ? 31u : static_cast<uint32_t>(g_rng() % 32u);
        uint32_t A = ap == 5u ? 0x3BF0C0u : base + 0x400u, B = base + 0x600u, C = base + 0x800u;
        const float S = (g_rng() % 2u) ? 1.0f : 60.0f;
        // A's world: a rotation (mostly unit rows; sometimes uniformly scaled or a TRS), its translation posA
        Mat4f wa;
        const uint32_t mp = static_cast<uint32_t>(g_rng() % 8u);
        if (mp < 2u)
            randomRigid(wa);
        else if (mp < 3u)
            randomTrs(wa);
        else
        {
            setQuat(A + 0x80u); // a unit quaternion's rotation, in double
            double q[4];
            for (uint32_t k = 0; k < 4u; ++k)
                q[k] = getFloat(A + 0x80u + 4u * k);
            const double x = q[0], y = q[1], z = q[2], w = q[3];
            const double r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
                                 2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                                 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)};
            for (int i = 0; i < 3; ++i)
            {
                for (int j = 0; j < 3; ++j)
                    wa.v[4 * i + j] = static_cast<float>(r[3 * i + j]);
                wa.v[4 * i + 3] = 0.0f;
            }
        }
        if (!standard && mp == 7u && g_rng() % 2u) // rows 0-2 zero: the world axis's 0 length (vf0)
            for (int k = 0; k < 12; ++k)
                wa.v[k] = 0.0f;
        for (int k = 0; k < 3; ++k)
            wa.v[12 + k] = (unit01() * 2.0f - 1.0f) * S;
        wa.v[15] = 1.0f;
        setMat4f(A + 0x80u, wa);
        const uint32_t reachCase = static_cast<uint32_t>(g_rng() % 16u);
        float la = S * (0.1f + unit01()), lb = S * (0.1f + unit01());
        if (reachCase == 7u) // la + lb a few-bit d (d d exact, so sqrt.s gives d back), la many-bit, lb = d - la
        {
            const float dd = S * static_cast<float>(4u + g_rng() % 12u) * 0.125f;
            la = dd * (0.25f + 0.5f * unit01());
            lb = dd - la;
        }
        setFloat(A + 0x158u, la);
        setQuat(A + 0x160u);
        const uint32_t qp = standard ? 0u : static_cast<uint32_t>(g_rng() % 16u);
        if (qp == 1u)
            for (uint32_t k = 0; k < 4u; ++k)
                setFloat(A + 0x160u + 4u * k, edgeValue());
        else if (qp == 2u && wild)
            floatsAt(A + 0x160u, 4, true);
        // C: posC = posA + dir * reach
        double d[3], n = 0.0;
        for (double &c : d)
            c = static_cast<double>(static_cast<int>(g_rng() % 2001u) - 1000) / 1000.0, n += c * c;
        n = n > 0.0 ? std::sqrt(n) : 1.0;
        const float lo = std::fabs(la - lb), hi = la + lb;
        float reach;
        bool axisReach = false;
        switch (reachCase)
        {
        case 0: reach = standard ? hi * 0.5f : 0.0f; break; // A on C (declined)
        case 1: reach = hi; break;
        case 2: reach = std::nextafter(hi, 0.0f); break;
        case 3: reach = lo; break;
        case 7: reach = hi, axisReach = true; break; // along x from the origin: dist == la + lb (c.lt.s: straight)
        case 6: reach = standard ? lo + 0.5f * (hi - lo) : lo * unit01(); break; // inside the fold: a cos past +-1
        case 4:
        case 5: reach = hi * (1.0f + unit01() * 0.3f); break; // straight
        default: reach = lo + unit01() * (hi - lo); break;     // bent
        }
        if (axisReach)
        {
            d[0] = n = 1.0, d[1] = d[2] = 0.0;
            for (uint32_t k = 0; k < 3u; ++k)
                wa.v[12 + k] = 0.0f, setFloat(A + 0xB0u + 4u * k, 0.0f);
        }
        for (uint32_t k = 0; k < 3u; ++k)
            setFloat(C + 0xB0u + 4u * k, wa.v[12 + k] + static_cast<float>(d[k] / n) * reach);
        setFloat(C + 0xBCu, 1.0f);
        if (wild && g_rng() % 4u == 0u)
            floatsAt(C + 0xB0u, 3, true);
        setU32(C + 0xF0u, (C + 0xB0u) | seg);
        // A's position pointer
        uint32_t posA = A + 0xB0u;
        const uint32_t pp = standard ? 15u : static_cast<uint32_t>(g_rng() % 16u);
        if (pp == 0u)
            posA = A + 0xB4u; // a word off: lqc2 reads the row, swc1 puts its first three words back at +4
        else if (pp == 1u)
        {
            posA = base + 0xA00u; // another vector (the matrix's translation then stays (0, 0, 0))
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(posA + 4u * k, *reinterpret_cast<const uint32_t *>(g_ramA + A + 0xB0u + 4u * k));
        }
        else if (pp == 2u)
            posA = sp - 0x130u + 0x30u; // the frame copy itself (the original skips the restore): declined
        else if (pp == 3u)
            posA = sp - 0x200u; // in the window: declined
        else if (pp == 4u)
            posA = A + 0xB2u; // two bytes off (swc1 would fault): declined
        setU32(A + 0xF0u, posA | seg);
        // B: its world (overwritten), its local matrix's translation as the anchor (the knee: (la, 0, 0) mostly)
        Mat4f wb;
        randomTrs(wb);
        setMat4f(B + 0x80u, wb);
        randomTrs(wb);
        setMat4f(B, wb);
        if (g_rng() % 4u)
        {
            setFloat(B + 0x30u, la), setFloat(B + 0x34u, 0.0f), setFloat(B + 0x38u, 0.0f), setFloat(B + 0x3Cu, 1.0f);
        }
        setFloat(B + 0x158u, lb);
        uint32_t anchor = B + 0x30u, out = B + 0xB0u;
        const uint32_t bp = standard ? 15u : static_cast<uint32_t>(g_rng() % 16u);
        if (bp == 0u)
            anchor = A + 0xB0u; // A's row 3: step 8's restore wrote it
        else if (bp == 1u)
            anchor = A + 0x84u; // A's row 0, a word off (lqc2 masks it): step 8 wrote it
        else if (bp == 2u)
            out = A + 0x90u; // A's row 1 (the last write)
        else if (bp == 3u)
            out = B + 0x34u; // a word off: sqc2 masks it
        else if (bp == 4u)
            anchor = sp - 0x40u; // in the window: declined
        else if (bp == 5u)
            out = C + 0xB0u; // C's position (read before any write)
        else if (bp == 6u)
            anchor = B + 0xB0u; // B's own row 3, just written (0, 0, 0, 1)
        setU32(B + 0xD0u, anchor | seg);
        setU32(B + 0xF0u, out | seg);
        // aliasing and alignment (ap 5: A at 0x3BF0C0, its matrix over capVu0Cos's table: step 9 reads what step 8 wrote)
        if (ap == 0u)
            B = A; // one part as both bones (its length lb, its anchor and out A's)
        else if (ap == 1u)
            C = B; // C's position is B's (read before any write)
        else if (ap == 2u)
        {
            setU32(A + 0xF4u, posA | seg), setU32(A + 0xF8u, posA | seg);
            A += 4u; // declined (its pointers sane for the original)
        }
        else if (ap == 3u)
        {
            setU32(B + 0xF8u, out | seg), setU32(B + 0xD8u, anchor | seg);
            B += 8u; // declined
        }
        else if (ap == 4u)
        {
            setU32(C + 0xF4u, 0u);
            C += 2u; // declined (lw at C +0xF2 reads a small address)
        }
        if (ap == 0u)
        {
            randomTrs(wb); // A's local matrix: the anchor's row
            setMat4f(A, wb);
            setU32(A + 0xD0u, (A + 0x30u) | seg);
            setFloat(A + 0x158u, lb);
        }
        if (ap == 1u)
        {
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(B + 0xB0u + 4u * k, *reinterpret_cast<const uint32_t *>(g_ramA + base + 0x800u + 0xB0u + 4u * k));
        }
        if (wild && g_rng() % 4u == 0u)
            setU32(A + 0x80u + 4u * static_cast<uint32_t>(g_rng() % 16u), gameFloat());
        if (wild && g_rng() % 4u == 0u)
            setU32((g_rng() % 2u ? A : B) + 0x158u, gameFloat());
        setGpr(ctx, 4, A | seg), setGpr(ctx, 5, B | seg), setGpr(ctx, 6, C | seg);
        if (g_rng() % 4u) // ~25 guest calls, each a checkpoint: most runs to the end
            call.dueAt = 0;
    }

    void setupMotion(const NativeFunction &fn, Call &call, bool wild, uint32_t base, uint32_t seg)
    {
        // Other natives: untouched, and no draws from g_rng (their setups stay the sequence they were proven on).
        if (fn.address != 0x1F7DA0u && fn.address != 0x1476D0u && fn.address != 0x147A08u && fn.address != 0x147728u &&
            fn.address != 0x147B60u && fn.address != 0x147BF8u && fn.address != 0x147B18u && fn.address != 0x147A48u &&
            fn.address != 0x150138u && fn.address != 0x147568u && fn.address != 0x1501D0u && fn.address != 0x156D70u &&
            fn.address != 0x15A6A0u && fn.address != 0x15A190u && fn.address != 0x1478A8u && fn.address != 0x149EB8u &&
            fn.address != 0x14A038u && fn.address != 0x156508u && fn.address != 0x156550u && fn.address != 0x158CD0u &&
            fn.address != 0x159AD0u && fn.address != 0x1599B0u && fn.address != 0x159DA0u && fn.address != 0x158FC8u &&
            fn.address != 0x158328u && fn.address != 0x1F8180u && fn.address != 0x1F8140u && fn.address != 0x3A1B78u &&
            fn.address != 0x148160u && fn.address != 0x147C88u && fn.address != 0x1F8350u && fn.address != 0x15ADA0u &&
            fn.address != 0x15ABA0u && fn.address != 0x153808u && fn.address != 0x153158u)
            return;
        R5900Context &ctx = call.ctx;
        // func_001501D0's twist (partFlags 0x800) in the join and both passes (rung 4, Nov 26): their own setups
        const bool twistSetup = fn.address == 0x1501D0u || fn.address == 0x149EB8u || fn.address == 0x14A038u;
        const uint32_t sp = 0xF0000u + 0x100u * static_cast<uint32_t>(g_rng() % 16u);
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
        if (g_rng() % 8u) // ecossin's own polynomial (else setupCall's ordinary values)
            for (uint32_t i = 0; i < 4u; ++i)
                setU32(0x3C3C90u + 4u * i, kSinPolynomial[i]);
        switch (fn.address)
        {
        case 0x1F7DA0u: // Adjust_theta_vec(v)
        {
            setThetaTable();
            const uint32_t v = base + 0x10u * static_cast<uint32_t>(g_rng() % 8u);
            const float scale = (g_rng() % 4u) ? 1.0f : 16.0f; // several turns
            for (uint32_t i = 0; i < 3u; ++i)
                if (wild && g_rng() % 2u)
                    setU32(v + 4u * i, gameFloat());
                else
                    setFloat(v + 4u * i, angle() * scale);
            setU32(v + 12u, (g_rng() % 4u) ? gameFloat() : static_cast<uint32_t>(g_rng())); // w: carried as is
            setGpr(ctx, 4, (v + (pick == 0 ? 4u : 0u)) | seg); // unaligned: lqc2 / sqc2 take it masked
            return;
        }
        case 0x1476D0u: // MtxInitTransVec(out, t)
        case 0x147A08u: // MtxInitScaleVec(out, s)
        {
            uint32_t out = base, src = base + 0x100u;
            if (pick == 0)
                src = out + 0x30u; // t inside out: read after the writes before it
            else if (pick == 1)
                src = out + 0x34u;
            else if (pick == 2)
                src = out + 4u * static_cast<uint32_t>(g_rng() % 14u);
            else if (pick == 3)
                out += 4u * (1u + static_cast<uint32_t>(g_rng() % 3u)); // word-aligned only (Scale: rows at out & ~0xF)
            else if (pick == 4)
                out += 2u; // declined
            else if (pick == 5)
                src += 1u; // declined
            setGpr(ctx, 4, out | seg);
            setGpr(ctx, 5, src | seg);
            return;
        }
        case 0x147728u: // MtxInitRotVec(out, angles, order)
        case 0x147B60u: // MtxMulRotVec(out, A, angles, order)
        case 0x147BF8u: // MtxMulScaleVec(out, A, scale)
        case 0x147B18u: // MtxMulTransVec(out, A, t)
        {
            const bool rot = fn.address == 0x147728u || fn.address == 0x147B60u, mul = fn.address != 0x147728u;
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setRotOrderTable();
            uint32_t out = base, a = base + 0x100u, in = base + 0x200u;
            if (rot)
                setAngles(in);
            uint64_t order = pick < 11 ? g_rng() % 6u : pick < 13 ? 6u + g_rng() % 250u : g_rng() % 6u;
            if (g_rng() % 4u == 0u)
                order |= g_rng() & ~0xFFull; // andi 0xFF
            switch (g_rng() % 16u)
            {
            case 0: in = out + 4u; break;               // angles / scale inside out (InitRotVec declines)
            case 1: in = sp - 0x20u; break;             // in the frames: declined
            case 2: out = sp - 0x40u; break;            // out in the frames: declined
            case 3: out = a; break;                     // out = A
            case 4: out = a + 0x10u; break;             // out overlapping A
            case 5: a = sp - 0x80u; break;              // A in the frames: declined
            case 6: out = base + 4u; break;             // unaligned out: masked
            case 7: in = base + 0x202u; break;          // unaligned angles / scale: declined
            case 8: setU32(0x3C3C90u, 0x7F800001u); break; // a NaN coefficient: declined
            default: break;
            }
            setGpr(ctx, 4, out | seg);
            if (mul)
                setGpr(ctx, 5, a | seg);
            setGpr(ctx, mul ? 6 : 5, in | seg);
            if (rot)
                setGpr64(ctx, mul ? 7 : 6, order);
            return;
        }
        case 0x156D70u: // func_00156D70(out, A, B; f12 = t): the blend
        {
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setBlendTables(false);
            uint32_t out = base, a = base + 0x100u, b = base + 0x200u;
            Mat4f ma, mb;
            randomTrs(ma);
            const uint32_t shape = static_cast<uint32_t>(g_rng() % 16u);
            if (shape == 0)
                mb = ma;                              // the same pose: dot 1, the lerp path
            else
            {
                randomTrs(mb);
                if (shape < 4)                        // a pose close to A
                    for (int k = 0; k < 16; ++k)
                        mb.v[k] = ma.v[k] + (mb.v[k] - ma.v[k]) * 0.01f;
            }
            if (g_rng() % 4u) // TRS matrices (else setupCall's random words: declines and odd quaternions)
                setMat4f(a, ma), setMat4f(b, mb);
            if (shape == 4)
                for (uint32_t k = 0; k < 4u; ++k)
                    setU32(a + 0x10u + 4u * k, 0u);   // a zero row: sqrt(0), declined
            switch (g_rng() % 12u)
            {
            case 0: out = a; break;
            case 1: out = b; break;
            case 2: out = sp - 0x40u; break;          // in the frames: declined
            case 3: a = sp - 0x100u; break;           // declined
            case 4: b = base + 0x208u; break;         // unaligned: declined
            case 5: a = sp - 0x1E0u; break;           // its own frame's bottom (the saved ra): declined
            default: break;
            }
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, a | seg), setGpr(ctx, 6, b | seg);
            ctx.f[12] = blendWeight();
            return;
        }
        case 0x15A6A0u: // func_0015A6A0(out, q1, q2; f12 = t): slerp
        {
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setBlendTables(false);
            uint32_t out = base, q1 = base + 0x100u, q2 = base + 0x200u;
            setQuat(q1);
            const uint32_t shape = static_cast<uint32_t>(g_rng() % 8u);
            if (shape <= 1) // q2 = q1 (the lerp path) or -q1 (the sign flip)
                for (uint32_t k = 0; k < 4u; ++k)
                {
                    uint32_t w;
                    std::memcpy(&w, g_ramA + q1 + 4u * k, 4);
                    setU32(q2 + 4u * k, shape == 0 ? w : w ^ 0x80000000u);
                }
            else
                setQuat(q2);
            switch (g_rng() % 10u)
            {
            case 0: out = q1; break;
            case 1: out = q2; break;
            case 2: out = q1 + 8u; break;             // a partial overlap: declined
            case 3: out = sp - 0x30u; break;          // declined
            case 4: q1 = sp - 0x70u; break;           // its own frame's bottom (the saved ra): declined
            default: break;
            }
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, q1 | seg), setGpr(ctx, 6, q2 | seg);
            ctx.f[12] = blendWeight();
            return;
        }
        case 0x15A190u: // func_0015A190(q, m): a quaternion from m's 3x3
        {
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setBlendTables(true);
            uint32_t out = base, m = base + 0x100u;
            if (g_rng() % 4u)
            {
                Mat4f r;
                randomRigid(r);
                if (g_rng() % 2u) // unit scale: a pure rotation (all four branches show up)
                    for (int i = 0; i < 3; ++i)
                    {
                        double n = 0.0;
                        for (int j = 0; j < 3; ++j)
                            n += static_cast<double>(r.v[4 * i + j]) * r.v[4 * i + j];
                        for (int j = 0; j < 3; ++j)
                            r.v[4 * i + j] = static_cast<float>(r.v[4 * i + j] / std::sqrt(n));
                    }
                setMat4f(m, r);
            }
            switch (g_rng() % 10u)
            {
            case 0: out = m + 0x20u; break;           // q inside m's 3x3: declined
            case 1: out = m + 0x30u; break;           // row 3: not read
            case 2: out = sp - 0x20u; break;          // declined
            case 3: m = sp - 0x80u; break;            // its own frame's bottom: declined
            default: break;
            }
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, m | seg);
            return;
        }
        case 0x1478A8u: // MtxInitRotQuaternion(out, q)
        {
            uint32_t out = base, q = base + 0x100u;
            if (g_rng() % 2u)
                setQuat(q);
            const uint32_t pick2 = static_cast<uint32_t>(g_rng() % 8u);
            if (pick2 == 0)
                q = out + 0x14u;                      // q inside out: read whole first
            else if (pick2 == 1)
                out = base + 2u;                      // declined
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, q | seg);
            return;
        }
        case 0x147A48u: // MtxInitCoord(out, t, angles, scale, t0 = order)
        {
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setRotOrderTable();
            uint32_t out = base, t = base + 0x100u, angles = base + 0x200u, scale = base + 0x300u;
            setAngles(angles);
            uint64_t order = pick < 13 ? g_rng() % 6u : 6u + g_rng() % 250u;
            if (g_rng() % 4u == 0u)
                order |= g_rng() & ~0xFFull;
            switch (g_rng() % 12u)
            {
            case 0: t = out + 0x30u; break;        // &out[12], as cModel's pos: read before its words are written
            case 6: t = out + 0x2Cu; break;        // its first word is out[11], written first: declined
            case 7: t = out + 0x34u; break;
            case 1: angles = out + 0x10u; break;   // declined
            case 2: scale = out + 0x20u; break;    // declined
            case 3: scale = sp - 0x30u; break;     // in the frames: declined
            case 4: out = base + 8u; break;        // unaligned out: declined
            case 5: t = base + 0x101u; break;      // declined
            default: break;
            }
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, t | seg), setGpr(ctx, 6, angles | seg), setGpr(ctx, 7, scale | seg);
            setGpr64(ctx, 8, order);
            return;
        }
        case 0x150138u: // cParts_calcLocal(part)
        case 0x1501D0u: // func_001501D0(part, flags): the world matrix from the parent's
        {
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setRotOrderTable();
            setThetaTable();
            const uint32_t part = base + (pick == 0 ? 4u : 0u); // unaligned: declined (the fields follow a0)
            uint32_t anchor = base + 0x380u, parent = base + 0x200u;
            for (uint32_t i = 0; i < 3u; ++i)
            {
                setFloat(part + 0x100u + 4u * i, angle());
                setFloat(part + 0x130u + 4u * i, (g_rng() % 4u) ? angle() * 0.0625f : 0.0f);
            }
            if (g_rng() % 4u) // ordinary scales (some 0: declined reciprocals)
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    setFloat(part + 0x110u + 4u * i, 0.5f + static_cast<float>(g_rng() % 1000u) / 500.0f);
                    setFloat(parent + 0x120u + 4u * i, (g_rng() % 64u) ? 0.5f + static_cast<float>(g_rng() % 1000u) / 500.0f : 0.0f);
                }
            setU32(part + 0x154u, (g_rng() % 8u == 0u) ? 0x800u : static_cast<uint32_t>(g_rng()) & ~0x800u);
            switch (g_rng() % 12u)
            {
            case 0: anchor = part + 0x20u; break;   // calcLocal: inside the local rows written first (declined)
            case 6: case 7: case 8: case 9: anchor = part + 0x30u; break; // &mtxLocal[12]: the game's own anchor
            case 10: anchor = part + 0x2Cu; break;  // calcLocal: overlaps mtxLocal[11] (declined)
            case 1: anchor = part + 0x124u; break;  // 0x1501D0: inside scaleCalc written first (declined)
            case 2: anchor = sp - 0x40u; break;     // in the frames: declined
            case 3: parent = part; break;           // declined
            case 4: parent = sp - 0x100u; break;    // declined
            case 5: parent = base + 0x208u; break;  // unaligned: declined
            default: break;
            }
            setU32(part + 0xD0u, anchor | seg);
            setU32(part + 0x148u, parent | seg);
            setGpr(ctx, 4, part | seg);
            const uint32_t flags = (g_rng() % 2u) ? 0x40000u : static_cast<uint32_t>(g_rng() % 4u == 0u ? g_rng() : 0x40004u);
            setGpr64(ctx, 5, flags | (g_rng() & 0xFFFFFFFF00000000ull));
            if (twistSetup) // always here (the join)
            {
                // mostly a twist part (other flag bits random half the time), its angle, the tables; now and then the
                // part moved onto the axis (0x3BD800: the world matrix the original writes covers 0x3BD8B0; declined)
                if (g_rng() % 4u)
                    setU32(part + 0x154u, 0x800u | ((g_rng() % 2u) ? static_cast<uint32_t>(g_rng()) : 0u));
                setTwistAngle(part + 0x150u);
                setTwistTables();
                if (pick != 0 && g_rng() % 32u == 0u)
                {
                    std::memcpy(g_ramA + 0x3BD800u, g_ramA + part, 0x160u);
                    std::memcpy(g_ramB + 0x3BD800u, g_ramA + part, 0x160u);
                    setGpr(ctx, 4, 0x3BD800u | seg);
                }
            }
            return;
        }
        case 0x156508u: // func_00156508(a0 = a half float): f0
            setGpr64(ctx, 4, (g_rng() % 4u == 0u) ? (static_cast<uint64_t>(g_rng()) << 32) | g_rng() : halfWord());
            return;
        case 0x156550u: // func_00156550(out, in): four half floats
        {
            setHalfTable(wild);
            uint32_t in = base + 0x100u, out = base + 0x200u;
            if (pick == 0)
                out = in; // in place
            else if (pick == 1)
                out = in + 8u; // overlapping (sq writes out & ~0xF)
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(in + 4u * k, halfWord());
            setGpr(ctx, 4, (out + ((pick == 2) ? 4u : 0u)) | seg), setGpr(ctx, 5, (in + ((pick == 3) ? 12u : 0u)) | seg);
            return;
        }
        case 0x158CD0u: // func_00158CD0(motion, record, f12 = t): f0
        {
            setGpr(ctx, 29, sp | ((g_rng() % 4u == 0u) ? 0x80000000u : 0u));
            setHalfTable(wild);
            const std::vector<RealTrack> &real = realTracks();
            // (an unaligned record or track would fault on the PS2: the recompiled run aborts on it, so none here)
            uint32_t track = 0x80000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u) + ((pick == 4) ? 2u : 0u);
            const bool inFrame = pick == 6 && g_rng() % 2u; // the track in the frame (a short made-up one): declined
            uint32_t n, frames;
            if (inFrame)
                track = sp - 0x80u;
            if (!inFrame && !real.empty() && g_rng() % 4u)
            {
                const RealTrack &r = real[g_rng() % real.size()];
                n = r.n, frames = r.frames;
                std::memcpy(g_ramA + track, r.bytes.data(), r.bytes.size());
                std::memcpy(g_ramB + track, r.bytes.data(), r.bytes.size());
            }
            else
            {
                n = (g_rng() % 8u == 0u) ? 0u : static_cast<uint32_t>(g_rng() % (inFrame ? 4u : 40u)) + 1u;
                frames = 0;
                for (uint32_t k = 0; k < 6u; ++k)
                    setU16(track + 2u * k, static_cast<uint16_t>(halfWord()));
                for (uint32_t k = 0; k < n; ++k)
                {
                    const uint32_t key = static_cast<uint32_t>(g_rng());
                    // frames since the last key: mostly a few, some 0 (two keys on one frame)
                    setU32(track + 0xCu + 4u * k, (key & ~0xFFu) | ((g_rng() % 6u == 0u) ? 0u : g_rng() % 12u));
                    frames += g_ramA[track + 0xCu + 4u * k];
                }
            }
            // t: a key's time (the equal path), between keys, x.5 (60 FPS), before / past the ends, specials
            float t;
            const uint32_t tp = static_cast<uint32_t>(g_rng() % 10u);
            float keyTime = 0.0f;
            const uint32_t stop = n ? static_cast<uint32_t>(g_rng() % n) : 0u;
            for (uint32_t k = 0; k <= stop && k < n; ++k)
                keyTime += static_cast<float>(g_ramA[track + 0xCu + 4u * k]);
            if (tp < 3)
                t = keyTime;
            else if (tp < 6)
                t = keyTime + static_cast<float>(g_rng() % 1000u) / 1000.0f * ((g_rng() % 2u) ? 1.0f : -1.0f);
            else if (tp < 7)
                t = keyTime + 0.5f;
            else if (tp < 8)
                t = static_cast<float>(frames) + static_cast<float>(g_rng() % 20u);
            else if (tp < 9)
                t = (g_rng() % 2u) ? -static_cast<float>(g_rng() % 10u) : 0.0f;
            else
            {
                const uint32_t bits = gameFloat();
                std::memcpy(&t, &bits, 4);
            }
            ctx.f[12] = t;
            // the record: +2 n, +8 the track's offset from a0 (any motion base; the add wraps)
            // (a record in the frame would be overwritten by the saved registers before its offset is read: the original
            // would then follow garbage; a track in the frame only reads garbage values: declined)
            const uint32_t record = base + ((pick == 5) ? 4u : 0u);
            const uint32_t motion = static_cast<uint32_t>(g_rng() % 0x200000u);
            setU32(record, static_cast<uint32_t>(g_rng()));
            setU16(record + 2u, static_cast<uint16_t>(n));
            setU32(record + 4u, static_cast<uint32_t>(g_rng()));
            setU32(record + 8u, track - motion);
            setGpr(ctx, 4, motion), setGpr(ctx, 5, record | seg);
            return;
        }
        case 0x159AD0u: // func_00159AD0(cursor, block, record, f12 = t): f0
        case 0x1599B0u: // RecDecode_readHeader(cursor, block, record)
        case 0x159DA0u: // func_00159DA0(cursor)
            setupDecode(fn.address, ctx, sp, pick, seg, base);
            return;
        case 0x158FC8u: // func_00158FC8(motion, record, f12 = t): f0 (a leaf)
        {
            const std::vector<RealTrack> &real = realKind3();
            // (an unaligned record or track would fault on the PS2: none here)
            const uint32_t track = 0x80000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            uint32_t n;
            if (!real.empty() && g_rng() % 4u)
            {
                const RealTrack &r = real[g_rng() % real.size()];
                n = r.n;
                std::memcpy(g_ramA + track, r.bytes.data(), r.bytes.size());
                std::memcpy(g_ramB + track, r.bytes.data(), r.bytes.size());
            }
            else
            {
                n = (g_rng() % 8u == 0u) ? 0u : static_cast<uint32_t>(g_rng() % 40u) + 1u;
                kind3Track(track, n);
            }
            auto frame = [&](uint32_t k) { return static_cast<float>(g_ramA[track + 0x18u + 8u * k] | (g_ramA[track + 0x19u + 8u * k] << 8)); };
            const float key = n ? frame(static_cast<uint32_t>(g_rng() % n)) : 0.0f;
            float t;
            const uint32_t tp = static_cast<uint32_t>(g_rng() % 10u);
            if (tp < 3u)
                t = key;
            else if (tp < 6u)
                t = key + static_cast<float>(g_rng() % 1000u) / 1000.0f * ((g_rng() % 4u) ? 1.0f : -1.0f);
            else if (tp < 7u)
                t = key + 0.5f;
            else if (tp < 8u)
                t = (n ? frame(0u) : 0.0f) - static_cast<float>(g_rng() % 10u);
            else if (tp < 9u)
                t = (n ? frame(n - 1u) : 0.0f) + static_cast<float>(g_rng() % 20u);
            else
            {
                const uint32_t bits = gameFloat();
                std::memcpy(&t, &bits, 4);
            }
            ctx.f[12] = t;
            const uint32_t record = base + ((pick == 5) ? 4u : 0u);
            const uint32_t motion = static_cast<uint32_t>(g_rng() % 0x200000u) & ~3u;
            setU32(record, static_cast<uint32_t>(g_rng()));
            setU16(record + 2u, static_cast<uint16_t>(n));
            setU32(record + 4u, static_cast<uint32_t>(g_rng()));
            setU32(record + 8u, track - motion);
            setGpr(ctx, 4, motion), setGpr(ctx, 5, record | seg);
            return;
        }
        case 0x1F8350u: // capVu0ApplyMatrixXYZ(out, m, v)
        case 0x15ADA0u: // Quat_rotatePoint(out, q, p)
        case 0x15ABA0u: // func_0015ABA0(q, a, b)
        case 0x153808u: // cModel_aimIkPart(model, part, target)
            setupIk(fn.address, call, sp, pick, seg, base, wild);
            return;
        case 0x153158u: // func_00153158(A, B, C)
            setupIkSolve(call, sp, seg, base, wild, false);
            return;
        case 0x1F8180u: // capVu0Atan2(f12 = y, f13 = x): f0
        case 0x1F8140u: // capVu0Acos(f12): f0
        case 0x3A1B78u: // asinf(f12): f0
        case 0x148160u: // MtxGetScaleVec(out, matrix)
        case 0x147C88u: // func_00147C88(out, matrix, order): Euler angles
            setupEuler(fn.address, ctx, sp, pick, seg, base, wild);
            if ((fn.address == 0x147C88u || fn.address == 0x3A1B78u) && g_rng() % 4u) // (each call a checkpoint, as the pose's)
                call.dueAt = 0;
            return;
        case 0x158328u: // the pose func_00158328(object)
            setupPose(ctx, sp, seg, base, wild);
            if (g_rng() % 4u) // every guest call is a checkpoint: most runs to the end, or few would be compared
                call.dueAt = 0;
            return;
        case 0x149EB8u: // cModel_calcParts(model)
        case 0x14A038u: // cModel_calcWorldParts(model): near models only
            setupModel(fn.address, ctx, sp, pick, seg, base, twistSetup);
            return;
        case 0x147568u: // MtxInverse(out, in)
        {
            uint32_t out = base, in = base + 0x100u;
            if (g_rng() % 2u) // a rotation x scale with a translation, as the game inverts
            {
                Mat4f m;
                randomRigid(m);
                for (uint32_t k = 0; k < 16u; ++k)
                    setFloat(in + 4u * k, m.v[k]);
            }
            const uint32_t pick2 = static_cast<uint32_t>(g_rng() % 16u);
            if (pick2 == 0)
                for (uint32_t k = 0; k < 12u; ++k)
                    setU32(in + 4u * k, 0u); // det 0: the unit matrix
            else if (pick2 == 1)
                for (uint32_t k = 0; k < 4u; ++k)
                {
                    uint32_t w;
                    std::memcpy(&w, g_ramA + in + 4u * k, 4);
                    setU32(in + 0x20u + 4u * k, w); // row 2 = row 0
                }
            else if (pick2 == 2)
                out = in;                                // in place
            else if (pick2 == 3)
                in += 4u;                                // unaligned: declined
            else if (pick2 == 4)
                setFloat(in + 4u * static_cast<uint32_t>(g_rng() % 11u), 1.0e13f); // past 2^41: declined
            setGpr(ctx, 4, out | seg), setGpr(ctx, 5, in | seg);
            return;
        }
        default:
            return;
        }
    }

    // ---- rung 4 collision, C1: the probes' leaves (claude/rung4-collision-map.md) ------------------------------------
    // g_collPlants: what a setup planted that a native may decline on (the decline probe's ledger, Nov 27).
    enum CollPlant : uint32_t
    {
        kPlantWild = 1u,          // wild words (huge / special values) in an input
        kPlantFrame = 2u,         // an input or the output in the frames' window
        kPlantOutUnaligned = 4u,  // out not word-aligned
        kPlantZeroNormal = 8u,    // the normal of 0x135EC8 zero (its normalize divides by 0)
        kPlantDegenerate = 16u,   // a quad edge of length 0 (0x1361A0's normalize of v1 - v0 / v3 - v0)
        kPlantAtVertex = 32u,     // the point on a quad vertex (0x1361A0's normalize of v_k - p)
        kPlantVf0 = 64u,          // vf0 not (0, 0, 0, 1) (setupBatch1's pick 2)
        kPlantWordUnaligned = 128u, // 0x133408's pointers not word-aligned
        kPlantFar = 256u,         // coordinates far enough apart that a difference passes 2^62 (normalizeInput)
    };
    uint32_t g_collPlants = 0;
    bool isCollisionC1(uint32_t a)
    {
        return a == 0x30A348u || a == 0x133948u || a == 0x133408u || a == 0x135EC8u || a == 0x1361A0u || a == 0x1365B8u;
    }
    // A world coordinate as the rooms have them (metres, a few hundred at most), sometimes round, 0 or -0
    float collCoord()
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 20u);
        if (pick == 0)
            return 0.0f;
        if (pick == 1)
            return -0.0f;
        if (pick < 5)
            return static_cast<float>(static_cast<int>(g_rng() % 801u) - 400) / 4.0f;
        return (static_cast<float>(g_rng() % 2000001u) / 1000000.0f - 1.0f) * static_cast<float>(1u << (g_rng() % 9u));
    }
    void setVec(uint32_t at, const float v[3], uint32_t w)
    {
        for (uint32_t i = 0; i < 3u; ++i)
            setFloat(at + 4u * i, v[i]);
        setU32(at + 12u, w);
    }
    uint32_t collW() { return (g_rng() % 2u) ? 0x3F800000u : (g_rng() % 2u) ? 0u : gameFloat(); } // a w lane: carried
    void unitVec(float n[3])
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        if (pick < 3) // axis-aligned, as most walls / floors
        {
            n[0] = n[1] = n[2] = 0.0f;
            n[pick] = (g_rng() % 2u) ? 1.0f : -1.0f;
            return;
        }
        double v[3], l = 0.0;
        do
        {
            l = 0.0;
            for (int i = 0; i < 3; ++i)
                v[i] = static_cast<double>(g_rng() % 2001u) / 1000.0 - 1.0, l += v[i] * v[i];
        } while (l < 1e-4);
        l = std::sqrt(l);
        for (int i = 0; i < 3; ++i)
            n[i] = static_cast<float>(v[i] / l);
        if (pick == 3) // a sloped one with a zero lane
            n[g_rng() % 3u] = 0.0f;
    }
    // A quad v0..v3 (four quadwords at q) on a plane: centre, two edges; mostly a parallelogram, sometimes skewed or bent,
    // either winding; the normal (v1 - v0) x (v3 - v0) normalized into nOut (the game's polygon normals point that way).
    void collQuad(uint32_t q, float nOut[3], float v[4][3], bool wild)
    {
        float c[3], u[3], w2[3];
        for (int i = 0; i < 3; ++i)
            c[i] = collCoord();
        const uint32_t shape = static_cast<uint32_t>(g_rng() % 6u);
        float n[3];
        unitVec(n);
        // two edge directions in the plane of n
        float a[3] = {n[1] - n[2], n[2] - n[0], n[0] - n[1]};
        if (std::fabs(a[0]) + std::fabs(a[1]) + std::fabs(a[2]) < 1e-3f)
            a[0] = n[1], a[1] = -n[0], a[2] = 0.0f;
        if (std::fabs(a[0]) + std::fabs(a[1]) + std::fabs(a[2]) < 1e-3f)
            a[0] = 0.0f, a[1] = n[2], a[2] = -n[1];
        float b[3] = {n[1] * a[2] - n[2] * a[1], n[2] * a[0] - n[0] * a[2], n[0] * a[1] - n[1] * a[0]};
        const float su = static_cast<float>(1u + g_rng() % 400u) / 40.0f, sv = static_cast<float>(1u + g_rng() % 400u) / 40.0f;
        for (int i = 0; i < 3; ++i)
            u[i] = a[i] * su, w2[i] = b[i] * sv;
        if (g_rng() % 2u)
            for (int i = 0; i < 3; ++i)
                std::swap(u[i], w2[i]); // the other winding
        for (int i = 0; i < 3; ++i)
        {
            v[0][i] = c[i] - u[i] - w2[i];
            v[1][i] = c[i] + u[i] - w2[i];
            v[2][i] = c[i] + u[i] + w2[i];
            v[3][i] = c[i] - u[i] + w2[i];
        }
        if (shape == 0) // skewed: v2 moved along the plane
            for (int i = 0; i < 3; ++i)
                v[2][i] += u[i] * 0.5f;
        else if (shape == 1) // bent: v2 off the plane
            for (int i = 0; i < 3; ++i)
                v[2][i] += n[i] * 0.25f;
        else if (shape == 2) // a triangle-ish quad: v3 = v0 + tiny
            for (int i = 0; i < 3; ++i)
                v[3][i] = v[0][i] + w2[i] * 0.001f;
        if (wild && g_rng() % 4u == 0u)
        {
            uint32_t bits = gameFloat();
            std::memcpy(&v[g_rng() % 4u][g_rng() % 3u], &bits, 4);
            g_collPlants |= kPlantWild;
        }
        if (g_rng() % 40u == 0u) // a zero edge
        {
            const uint32_t k = (g_rng() % 2u) ? 1u : 3u;
            for (int i = 0; i < 3; ++i)
                v[k][i] = v[0][i];
            g_collPlants |= kPlantDegenerate;
        }
        for (uint32_t k = 0; k < 4u; ++k)
            setVec(q + 16u * k, v[k], collW());
        // the normal as (v1 - v0) x (v3 - v0), normalized in double (the game's are close to that)
        double e1[3], e3[3];
        for (int i = 0; i < 3; ++i)
            e1[i] = static_cast<double>(v[1][i]) - v[0][i], e3[i] = static_cast<double>(v[3][i]) - v[0][i];
        double m[3] = {e1[1] * e3[2] - e1[2] * e3[1], e1[2] * e3[0] - e1[0] * e3[2], e1[0] * e3[1] - e1[1] * e3[0]};
        const double l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        for (int i = 0; i < 3; ++i)
            nOut[i] = l > 0.0 ? static_cast<float>(m[i] / l) : n[i];
    }
    // A point for the quad test: inside, outside, on an edge, on a vertex (declined), just outside an edge (the 1e-6
    // tolerance), the centre.
    void collPoint(const float v[4][3], float p[3])
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 12u);
        const float s = static_cast<float>(g_rng() % 1001u) / 1000.0f, t = static_cast<float>(g_rng() % 1001u) / 1000.0f;
        const uint32_t e = static_cast<uint32_t>(g_rng() % 4u);
        for (int i = 0; i < 3; ++i)
        {
            const float a = v[e][i], b = v[(e + 1) & 3][i];
            if (pick < 5) // inside the parallelogram v0 + s (v1 - v0) + t (v3 - v0)
                p[i] = v[0][i] + s * (v[1][i] - v[0][i]) + t * (v[3][i] - v[0][i]);
            else if (pick < 7) // outside: past an edge
                p[i] = v[0][i] + (1.0f + s) * (v[1][i] - v[0][i]) + t * (v[3][i] - v[0][i]);
            else if (pick < 9) // on an edge
                p[i] = a + s * (b - a);
            else if (pick == 9) // a vertex
                p[i] = a;
            else if (pick == 10) // just outside an edge
                p[i] = a + s * (b - a) + (v[(e + 2) & 3][i] - a) * -1.0e-7f;
            else
                p[i] = 0.25f * (v[0][i] + v[1][i] + v[2][i] + v[3][i]);
        }
        // on a vertex (the pick, or an edge / inside point at s or t 0 / 1): 0x1361A0's normalize of v_k - p divides by 0
        for (uint32_t k = 0; k < 4u; ++k)
        {
            double d2 = 0.0;
            for (int i = 0; i < 3; ++i)
            {
                const float d = v[k][i] - p[i];
                d2 += static_cast<double>(d) * d;
            }
            if (d2 < 1.0e-30)
                g_collPlants |= kPlantAtVertex;
        }
    }
    void setupCollision(const NativeFunction &fn, Call &call, bool wild, uint32_t base, uint32_t seg, bool standard = false)
    {
        if (!isCollisionC1(fn.address))
            return;
        R5900Context &ctx = call.ctx;
        g_collPlants = 0;
        if ((fn.address == 0x133408u || fn.address == 0x135EC8u || fn.address == 0x1361A0u || fn.address == 0x1365B8u) &&
            g_rng() % 4u) // guest calls / a loop are checkpoints: most runs to the end, or few would be compared
            call.dueAt = 0;
        uint32_t sp;
        std::memcpy(&sp, &ctx.r[29], 4);
        sp &= 0x1FFFFFFu;
        {
            uint32_t w3;
            std::memcpy(&w3, reinterpret_cast<const uint8_t *>(&ctx.vu0_vf[0]) + 12, 4);
            if (w3 != 0x3F800000u)
                g_collPlants |= kPlantVf0;
        }
        const uint32_t pick = standard ? 15u : static_cast<uint32_t>(g_rng() % 16u);
        const uint32_t window = fn.address == 0x135EC8u ? 0xB0u : fn.address == 0x1361A0u ? 0x150u : 0x190u;
        // an argument (by register) moved into the frames' window: declined (only the functions with frames)
        auto inFrame = [&](int reg) {
            setGpr(ctx, reg, (sp - 0x10u - 0x10u * static_cast<uint32_t>(g_rng() % (window / 0x10u))) | seg);
            g_collPlants |= kPlantFrame;
        };
        switch (fn.address)
        {
        case 0x30A348u: // sceVu0InnerProduct(a, b): f0
        case 0x133948u: // func_00133948(_, a, b): a = min, b = max
        {
            const uint32_t a = base + 0x10u * static_cast<uint32_t>(g_rng() % 8u), b = base + 0x100u + 0x10u * static_cast<uint32_t>(g_rng() % 8u);
            for (uint32_t at : {a, b})
                for (uint32_t i = 0; i < 4u; ++i)
                    if (wild && g_rng() % 3u == 0u)
                        setU32(at + 4u * i, gameFloat()), g_collPlants |= kPlantWild;
                    else
                        setFloat(at + 4u * i, (g_rng() % 3u) ? collCoord() : static_cast<float>(g_rng() % 2001u) / 1000.0f - 1.0f);
            if (g_rng() % 8u == 0u) // equal lanes, +0 / -0 ties, a denormal against 0
            {
                std::memcpy(g_ramA + b, g_ramA + a, 8), std::memcpy(g_ramB + b, g_ramA + a, 8);
                setU32(b + 8u, 0x80000000u), setU32(a + 8u, 0u), setU32(a + 12u, 0x00000123u), setU32(b + 12u, 0u);
            }
            const uint32_t ra = (pick == 0 ? b : a) + (pick == 1 ? 4u + 4u * static_cast<uint32_t>(g_rng() % 3u) : 0u);
            setGpr(ctx, fn.address == 0x30A348u ? 4 : 5, ra | seg); // aliasing (pick 0), unaligned (pick 1): masked
            setGpr(ctx, fn.address == 0x30A348u ? 5 : 6, b | seg);
            return;
        }
        case 0x133408u: // func_00133408(_, amin, amax, bmin, bmax): v0 = overlap
        {
            float amin[3], amax[3], bmin[3], bmax[3];
            for (int i = 0; i < 3; ++i)
            {
                const float c = collCoord(), h = static_cast<float>(g_rng() % 400u) / 16.0f;
                amin[i] = c - h, amax[i] = c + h;
                const uint32_t rel = static_cast<uint32_t>(g_rng() % 8u);
                const float h2 = static_cast<float>(g_rng() % 400u) / 16.0f;
                if (rel == 0) // touching: b starts where a ends (c.lt.s is strict)
                    bmin[i] = amax[i], bmax[i] = amax[i] + h2;
                else if (rel == 1)
                    bmax[i] = amin[i], bmin[i] = amin[i] - h2;
                else if (rel == 2) // apart
                    bmin[i] = amax[i] + 0.5f + h2, bmax[i] = bmin[i] + h2;
                else if (rel == 3)
                    bmax[i] = amin[i] - 0.5f - h2, bmin[i] = bmax[i] - h2;
                else if (rel == 4) // -0 against +0, a denormal against 0
                    amin[i] = amax[i] = 0.0f, bmin[i] = -0.0f, bmax[i] = (g_rng() % 2u) ? 1.0e-40f : -1.0e-40f;
                else // overlapping
                    bmin[i] = c - h2, bmax[i] = c + h2 * 0.5f;
            }
            const uint32_t at[4] = {base, base + 0x20u, base + 0x40u, base + 0x60u};
            const float *src[4] = {amin, amax, bmin, bmax};
            for (int k = 0; k < 4; ++k)
                for (uint32_t i = 0; i < 3u; ++i)
                    if (wild && g_rng() % 6u == 0u)
                        setU32(at[k] + 4u * i, gameFloat()), g_collPlants |= kPlantWild;
                    else
                        setFloat(at[k] + 4u * i, src[k][i]);
            uint32_t reg[4] = {at[0], at[1], at[2], at[3]};
            if (pick == 0)
                reg[3] = reg[1]; // bmax = amax (aliasing)
            else if (pick == 1)
                reg[g_rng() % 4u] += 2u, g_collPlants |= kPlantWordUnaligned;
            for (int k = 0; k < 4; ++k)
                setGpr(ctx, 5 + k, reg[k] | seg);
            return;
        }
        case 0x135EC8u: // func_00135EC8(start, end, normal, point, out): v0
        case 0x1365B8u: // HitProbe_probeHitPoint(start, end, quad, normal, out): v0
        {
            const bool probe = fn.address == 0x1365B8u;
            const uint32_t qa = base + 0x40u, so = base + 0x100u, eo = base + 0x110u, no = base + 0x120u, po = base + 0x130u,
                           oo = base + 0x180u;
            float n[3], v[4][3], p[3];
            collQuad(qa, n, v, wild);
            collPoint(v, p); // where the segment crosses the plane (if it does)
            const uint32_t npick = static_cast<uint32_t>(g_rng() % 16u);
            if (npick == 0) // an unnormalized normal
                for (int i = 0; i < 3; ++i)
                    n[i] *= 3.5f;
            else if (npick == 1 && !standard)
                n[0] = n[1] = n[2] = 0.0f, g_collPlants |= kPlantZeroNormal;
            else if (npick == 2) // a normal unrelated to the quad
                unitVec(n);
            setVec(no, n, collW());
            setVec(po, v[0], collW()); // 0x135EC8's plane point: the quad's v0 (as HitProbe passes it)
            // the segment: through p (crossing), stopping short, starting on the plane (t = 0), ending on it (t = 1),
            // parallel to it (n.d == 0 for axis-aligned normals), reversed, zero length
            float s[3], e[3], d[3];
            unitVec(d);
            const uint32_t seg2 = static_cast<uint32_t>(g_rng() % 10u);
            const float a = static_cast<float>(1u + g_rng() % 400u) / 40.0f, b = static_cast<float>(1u + g_rng() % 400u) / 40.0f;
            for (int i = 0; i < 3; ++i)
            {
                const float along = (seg2 == 6) ? (d[i] - n[i] * (d[0] * n[0] + d[1] * n[1] + d[2] * n[2])) : n[i] + d[i] * 0.3f;
                s[i] = p[i] + along * a;
                e[i] = p[i] - along * b;
                if (seg2 == 2) // stopping short
                    e[i] = p[i] + along * (a * 0.1f);
                else if (seg2 == 3) // starting on the plane point
                    s[i] = p[i];
                else if (seg2 == 4)
                    e[i] = p[i];
                else if (seg2 == 5)
                    std::swap(s[i], e[i]);
                else if (seg2 == 7)
                    e[i] = s[i];
            }
            if (seg2 == 8 && n[1] != 0.0f && n[0] == 0.0f && n[2] == 0.0f) // exactly on a floor's height, both ends
                s[1] = e[1] = v[0][1];
            if (wild && g_rng() % 4u == 0u)
            {
                uint32_t bits = gameFloat();
                std::memcpy(&s[g_rng() % 3u], &bits, 4);
                g_collPlants |= kPlantWild;
            }
            if (!standard && g_rng() % 50u == 0u) // far apart: a difference past 2^62
            {
                s[0] = 5.0e18f, e[0] = -5.0e18f; // past 2^62 (4.6e18): finiteXyz
                g_collPlants |= kPlantFar;
            }
            setVec(so, s, collW());
            setVec(eo, e, collW());
            for (uint32_t i = 0; i < 4u; ++i)
                setU32(oo + 4u * i, static_cast<uint32_t>(g_rng()));
            uint32_t out = oo;
            const uint32_t op = standard ? 9u : static_cast<uint32_t>(g_rng() % 10u);
            if (op == 0)
                out = 0u; // no output
            else if (op == 1)
                out = so; // over start (written last)
            else if (op == 2)
                out = oo + 2u, g_collPlants |= kPlantOutUnaligned;
            setGpr(ctx, 4, (so + (pick == 2 ? 8u : 0u)) | seg); // unaligned: lqc2 takes it masked
            setGpr(ctx, 5, eo | seg);
            setGpr(ctx, probe ? 7 : 6, no | seg);
            setGpr(ctx, probe ? 6 : 7, (probe ? qa : po) | seg);
            setGpr(ctx, 8, out ? (out | seg) : 0u);
            if (pick == 3)
                inFrame(4 + static_cast<int>(g_rng() % 4u));
            else if (pick == 4 && out)
                inFrame(8);
            return;
        }
        case 0x1361A0u: // func_001361A0(quad, point): v0
        {
            const uint32_t qa = base + 0x40u, po = base + 0x100u;
            float n[3], v[4][3], p[3];
            collQuad(qa, n, v, wild);
            collPoint(v, p);
            if (!standard && g_rng() % 60u == 0u)
                p[0] = 5.0e18f, g_collPlants |= kPlantFar; // v - p past 2^62: the normalize's check
            setVec(po, p, collW());
            setGpr(ctx, 4, (qa + (pick == 2 ? 4u : 0u)) | seg);
            setGpr(ctx, 5, po | seg);
            if (pick == 3)
                inFrame(4 + static_cast<int>(g_rng() % 2u));
            return;
        }
        default:
            return;
        }
    }

    // ---- rung 4 collision, C2: the grid (claude/rung4-collision-map.md "C2") ------------------------------------------
    // A room's collision laid out in the test RAM (kGridArea): the scroll, then its tables, each at the low four address
    // bits it has in the game (the real tables are word-aligned only). Real rooms come from KM_COLL=<file> (the scroll
    // D_005CAE50 and its tables copied out of the cases' guest RAM by the sandbox's pool script, never committed: u32
    // 'COLL', u32 regions, then u32 kind, u32 address, u32 size, the bytes; kinds 0 scroll, 1 header, 2 named groups, 3
    // attributes, 4 vertices, 5 normals, 6 polygons, 7 cells, 8 ids, 9+ solids); else, and a quarter of the time, a
    // made-up room. Degenerate polygons stay in.
    enum GridPlant : uint32_t
    {
        kPlantWalk = 512u,     // 0x12F4C8's walk past kMaxGridCells (the native's bound)
        kPlantUpper = 1024u,   // a 0x12F4C8 range register not sign-extended
        kPlantDivide = 2048u,  // a cell size the divide declines (0, a denormal, exponent 255) or a quotient past FLT_MAX
        kPlantPointer = 4096u, // a pointer the function follows misaligned (a table, the hit list)
    };
    bool isCollisionC2(uint32_t a)
    {
        return a == 0x12F288u || a == 0x12F4C8u || a == 0x12F600u || a == 0x12F750u || a == 0x136458u || a == 0x136030u;
    }
    struct CollRoom
    {
        uint32_t address[9] = {};
        std::vector<uint8_t> bytes[9];
        std::vector<std::pair<uint32_t, std::vector<uint8_t>>> solids; // kinds 9+: the chain at +0x190, in order (C3's)
    };
    const std::vector<CollRoom> &realRooms()
    {
        static const std::vector<CollRoom> rooms = [] {
            std::vector<CollRoom> out;
            const char *path = std::getenv("KM_COLL");
            std::FILE *f = path ? std::fopen(path, "rb") : nullptr;
            if (!f)
                return out;
            uint32_t head[2];
            while (std::fread(head, 4, 2, f) == 2 && head[0] == 0x4C4C4F43u)
            {
                CollRoom room;
                for (uint32_t r = 0; r < head[1]; ++r)
                {
                    uint32_t h[3];
                    if (std::fread(h, 4, 3, f) != 3)
                        break;
                    std::vector<uint8_t> b((h[2] + 3u) & ~3u);
                    if (std::fread(b.data(), 1, b.size(), f) != b.size())
                        break;
                    b.resize(h[2]);
                    if (h[0] < 9u)
                        room.address[h[0]] = h[1], room.bytes[h[0]] = std::move(b);
                    else
                        room.solids.emplace_back(h[1], std::move(b));
                }
                out.push_back(std::move(room));
            }
            std::fclose(f);
            std::printf("KM_COLL: %zu real rooms\n", out.size());
            return out;
        }();
        return rooms;
    }
    constexpr uint32_t kGridArea = 0x40000u, kGridAreaEnd = 0xC0000u;
    struct GridRoom
    {
        uint32_t scroll = 0, attrs = 0, verts = 0, normals = 0, polys = 0, cells = 0, ids = 0;
        uint32_t nAttr = 0, nVert = 0, nNorm = 0, nPoly = 0, nx = 0, ny = 0, nz = 0, nIds = 0;
        bool real = false;
    };
    GridRoom g_room;
    uint32_t rd32(uint32_t at)
    {
        uint32_t v;
        std::memcpy(&v, g_ramA + (at & 0x1FFFFFFu), 4);
        return v;
    }
    uint32_t rd16(uint32_t at)
    {
        uint16_t v;
        std::memcpy(&v, g_ramA + (at & 0x1FFFFFFu), 2);
        return v;
    }
    float rdF(uint32_t at)
    {
        const uint32_t b = rd32(at);
        float f;
        std::memcpy(&f, &b, 4);
        return f;
    }
    // a word near the natives' limits (|x| >= 2^61: a difference of two passes 2^62; exponent 255)
    bool wildBits(uint32_t b) { return (b & 0x7F800000u) >= 0x5E000000u; }
    // what a polygon of the room may decline on (the decline probe's ledger): wild words in its vertices or normal, a
    // zero edge of a quad (0x1361A0's e1 / e3), a normal whose squares underflow
    uint32_t polygonPlants(uint32_t k)
    {
        const uint32_t p = g_room.polys + 0x14u * k;
        const uint32_t corners = (rd32(p + 0x10u) & 1u) ? 4u : 3u;
        uint32_t plants = 0;
        float v[4][3];
        for (uint32_t j = 0; j < corners; ++j)
            for (uint32_t i = 0; i < 3u; ++i)
            {
                const uint32_t at = g_room.verts + 12u * rd16(p + 2u * j) + 4u * i;
                plants |= wildBits(rd32(at)) ? kPlantWild : 0u;
                v[j][i] = rdF(at);
            }
        const uint32_t nb = g_room.normals + 12u * rd16(p + 8u);
        double n2 = 0.0;
        for (uint32_t i = 0; i < 3u; ++i)
        {
            plants |= wildBits(rd32(nb + 4u * i)) ? kPlantWild : 0u;
            n2 += static_cast<double>(rdF(nb + 4u * i)) * rdF(nb + 4u * i);
        }
        if (n2 < 1.0e-36)
            plants |= kPlantZeroNormal;
        if (corners == 4u)
            for (uint32_t j : {1u, 3u})
                if (v[j][0] == v[0][0] && v[j][1] == v[0][1] && v[j][2] == v[0][2])
                    plants |= kPlantDegenerate;
        return plants;
    }
    void setBytes(uint32_t at, const void *p, size_t n)
    {
        std::memcpy(g_ramA + at, p, n);
        std::memcpy(g_ramB + at, p, n);
    }
    void setU16(uint32_t at, uint32_t v)
    {
        const uint16_t h = static_cast<uint16_t>(v);
        setBytes(at, &h, 2);
    }
    // the next table's address: 16-aligned past `at`, plus the game's low bits
    uint32_t gridNext(uint32_t at, uint32_t low4) { return ((at + 0x1Fu) & ~0xFu) + (low4 & 0xCu); }
    void placeRealRoom(const CollRoom &r, uint32_t scroll)
    {
        GridRoom g;
        g.real = true;
        g.scroll = scroll;
        setBytes(scroll, r.bytes[0].data(), 0x1A0u);
        uint32_t at = scroll + 0x1A0u;
        uint32_t where[9] = {};
        for (int k = 1; k < 9; ++k)
        {
            at = gridNext(at, r.address[k]);
            where[k] = at;
            if (!r.bytes[k].empty())
                setBytes(at, r.bytes[k].data(), r.bytes[k].size());
            at += static_cast<uint32_t>(r.bytes[k].size());
        }
        for (int k = 1; k < 9; ++k) // the scroll's pointers +0..+0x1C to the copies
            setU32(scroll + 4u * static_cast<uint32_t>(k - 1), where[k]);
        setU32(scroll + 0x190u, 0u); // the solids are C3's
        g.attrs = where[3], g.verts = where[4], g.normals = where[5], g.polys = where[6], g.cells = where[7], g.ids = where[8];
        g.nAttr = static_cast<uint32_t>(r.bytes[3].size() / 16u), g.nVert = static_cast<uint32_t>(r.bytes[4].size() / 12u);
        g.nNorm = static_cast<uint32_t>(r.bytes[5].size() / 12u), g.nPoly = static_cast<uint32_t>(r.bytes[6].size() / 0x14u);
        g.nIds = static_cast<uint32_t>(r.bytes[8].size() / 2u);
        g.nx = rd32(scroll + 0x60u), g.ny = rd32(scroll + 0x64u), g.nz = rd32(scroll + 0x68u);
        g_room = g;
    }
    // A made-up room: a small grid of 5 x 50 x 5 m cells (sometimes others), polygons on planes inside it (quads and
    // triangles, either winding; degenerate ones now and then: a zero edge, repeated vertices, a zero normal), the
    // normals as the game stores them (quads' unit, triangles' not), selectors from the vertices (sometimes not), cells
    // listing the polygons their boxes touch, three classes by the attribute's kind.
    void makeRoom(uint32_t scroll, bool wild)
    {
        GridRoom g;
        g.scroll = scroll;
        std::memset(g_ramA + scroll, 0, 0x1A0u), std::memset(g_ramB + scroll, 0, 0x1A0u);
        g.nx = 1u + static_cast<uint32_t>(g_rng() % 5u), g.ny = (g_rng() % 4u) ? 1u : 2u, g.nz = 1u + static_cast<uint32_t>(g_rng() % 5u);
        float cell[3] = {5.0f, 50.0f, 5.0f}, lo[3];
        if (g_rng() % 6u == 0u)
            for (float &c : cell)
                c = static_cast<float>(1u + g_rng() % 40u) / 4.0f;
        for (int i = 0; i < 3; ++i)
            lo[i] = collCoord() * 4.0f;
        const uint32_t num[3] = {g.nx, g.ny, g.nz};
        for (uint32_t i = 0; i < 3u; ++i)
        {
            setFloat(scroll + 0x30u + 4u * i, lo[i]);
            setFloat(scroll + 0x40u + 4u * i, lo[i] + cell[i] * static_cast<float>(num[i]) - static_cast<float>(g_rng() % 3u));
            setFloat(scroll + 0x50u + 4u * i, cell[i]);
            setU32(scroll + 0x60u + 4u * i, num[i]);
        }
        setU32(scroll + 0x3Cu, 0x3F800000u), setU32(scroll + 0x4Cu, 0x3F800000u), setU32(scroll + 0x5Cu, 0x3F800000u);
        const uint32_t nPoly = 1u + static_cast<uint32_t>(g_rng() % 24u);
        g.nAttr = 1u + static_cast<uint32_t>(g_rng() % 6u);
        g.attrs = gridNext(scroll + 0x200u, static_cast<uint32_t>(g_rng()));
        static constexpr uint32_t kAttrBits[6] = {0x1u, 0x81u, 0x281u, 0x15u, 0x14u, 0x2u};
        for (uint32_t k = 0; k < g.nAttr; ++k)
        {
            randomBytes(g.attrs + 16u * k, 16u);
            setU16(g.attrs + 16u * k + 2u, 1u << (g_rng() % 3u)); // the kind: wall / floor / ceiling
            setU32(g.attrs + 16u * k + 4u, kAttrBits[g_rng() % 6u]);
        }
        g.verts = gridNext(g.attrs + 16u * g.nAttr, static_cast<uint32_t>(g_rng()));
        g.nVert = 4u * nPoly;
        g.normals = gridNext(g.verts + 12u * g.nVert, static_cast<uint32_t>(g_rng()));
        g.nNorm = nPoly;
        g.polys = gridNext(g.normals + 12u * g.nNorm, static_cast<uint32_t>(g_rng()));
        g.nPoly = nPoly;
        float box[24][2][3];
        for (uint32_t k = 0; k < nPoly; ++k)
        {
            const bool quad = g_rng() % 5u != 0u;
            float v[4][3], n[3];
            // a quad on a plane inside the grid (collQuad's shapes, centred in the grid's box)
            collQuad(0xE8000u, n, v, wild); // scratch: written to both RAMs, overwritten below
            const float shift[3] = {lo[0] + cell[0] * num[0] * static_cast<float>(g_rng() % 1000u) / 1000.0f,
                                    lo[1] + std::min(cell[1] * num[1], 20.0f) * static_cast<float>(g_rng() % 1000u) / 1000.0f,
                                    lo[2] + cell[2] * num[2] * static_cast<float>(g_rng() % 1000u) / 1000.0f};
            for (auto &p : v)
                for (int i = 0; i < 3; ++i)
                    if (std::isfinite(p[i]) && std::fabs(p[i]) < 1.0e6f)
                        p[i] = p[i] * 0.25f + shift[i];
            if (g_rng() % 40u == 0u) // repeated vertices (the Elvis room's two)
                for (int i = 0; i < 3; ++i)
                    v[2][i] = v[1][i];
            for (uint32_t j = 0; j < 4u; ++j)
                for (uint32_t i = 0; i < 3u; ++i)
                    setFloat(g.verts + 12u * (4u * k + j) + 4u * i, v[j][i]);
            // the normal: a quad's unit, (v1 - v0) x (v3 - v0); a triangle's (v1 - v0) x (v2 - v0) as is; sometimes flipped
            // or zero (the facing test skips those)
            double e1[3], e2[3];
            for (int i = 0; i < 3; ++i)
                e1[i] = static_cast<double>(v[1][i]) - v[0][i], e2[i] = static_cast<double>(v[quad ? 3 : 2][i]) - v[0][i];
            double m[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            const double l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            const uint32_t npick = static_cast<uint32_t>(g_rng() % 30u);
            for (int i = 0; i < 3; ++i)
            {
                float c = quad ? (l > 0.0 ? static_cast<float>(m[i] / l) : n[i]) : static_cast<float>(m[i] * 0.37);
                if (npick == 0)
                    c = -c;
                else if (npick == 1)
                    c = 0.0f;
                if (!std::isfinite(c))
                    c = n[i];
                setFloat(g.normals + 12u * k + 4u * static_cast<uint32_t>(i), c);
            }
            if (wild && g_rng() % 8u == 0u)
                setU32(g.normals + 12u * k + 4u * static_cast<uint32_t>(g_rng() % 3u), gameFloat()), g_collPlants |= kPlantWild;
            const uint32_t p = g.polys + 0x14u * k;
            const uint32_t corners = quad ? 4u : 3u;
            for (uint32_t j = 0; j < 4u; ++j)
                setU16(p + 2u * j, j < corners ? 4u * k + j : 0xFFFFu);
            setU16(p + 8u, (g_rng() % 10u) ? k : static_cast<uint32_t>(g_rng() % nPoly));
            uint32_t sel = 0;
            for (uint32_t i = 0; i < 3u; ++i)
            {
                uint32_t mn = 0, mx = 0;
                for (uint32_t j = 1; j < corners; ++j)
                {
                    if (v[j][i] < v[mn][i])
                        mn = j;
                    if (v[j][i] > v[mx][i])
                        mx = j;
                }
                sel |= (mn << (4u * i)) | (mx << (4u * i + 2u));
                box[k][0][i] = v[mn][i], box[k][1][i] = v[mx][i];
            }
            if (g_rng() % 12u == 0u) // selectors that don't pick the box (a smaller or wrong one)
                sel = static_cast<uint32_t>(g_rng()) & 0xFFFu & (quad ? 0xFFFu : 0xAAAu);
            setU16(p + 0xAu, sel | (static_cast<uint32_t>(g_rng() % 16u) << 12));
            setU16(p + 0xCu, static_cast<uint32_t>(g_rng() % g.nAttr));
            setU16(p + 0xEu, static_cast<uint32_t>(g_rng()));
            uint32_t flags = (quad ? 1u : 0u) | (static_cast<uint32_t>(g_rng()) & 0xFFFFFF00u & ((g_rng() % 4u) ? 0u : ~0u));
            if (g_rng() % 10u == 0u)
                flags |= 2u; // off
            if (g_rng() % 8u == 0u)
                flags |= 4u; // seen
            setU32(p + 0x10u, flags);
        }
        // the cells: every polygon whose box touches the cell (now and then left out), by its attribute's kind
        g.cells = gridNext(g.polys + 0x14u * nPoly, static_cast<uint32_t>(g_rng()));
        g.ids = gridNext(g.cells + 8u * g.nx * g.ny * g.nz, static_cast<uint32_t>(g_rng()));
        uint32_t nIds = 0;
        for (uint32_t x = 0; x < g.nx; ++x)
            for (uint32_t y = 0; y < g.ny; ++y)
                for (uint32_t z = 0; z < g.nz; ++z)
                {
                    const uint32_t c = g.cells + 8u * ((x * g.ny + y) * g.nz + z);
                    const uint32_t at[3] = {x, y, z};
                    uint32_t count[3] = {}, list[3][24];
                    for (uint32_t k = 0; k < nPoly; ++k)
                    {
                        bool touches = g_rng() % 16u != 0u;
                        for (uint32_t i = 0; i < 3u; ++i)
                        {
                            const float c0 = lo[i] + cell[i] * static_cast<float>(at[i]), c1 = c0 + cell[i];
                            if (!(box[k][1][i] >= c0 && box[k][0][i] <= c1))
                                touches = false;
                        }
                        if (!touches && g_rng() % 30u != 0u)
                            continue;
                        const uint32_t kind = rd16(g.attrs + 16u * rd16(g.polys + 0x14u * k + 0xCu) + 2u);
                        const uint32_t cls = kind == 1u ? 0u : kind == 2u ? 1u : 2u;
                        list[cls][count[cls]++] = k;
                    }
                    if (count[0] + count[1] + count[2] == 0u)
                    {
                        setU32(c, 0xFFFFFFFFu), setU32(c + 4u, 0u);
                        continue;
                    }
                    setU32(c, nIds);
                    for (uint32_t cls = 0; cls < 3u; ++cls)
                    {
                        g_ramA[c + 4u + cls] = g_ramB[c + 4u + cls] = static_cast<uint8_t>(count[cls]);
                        for (uint32_t j = 0; j < count[cls]; ++j)
                            setU16(g.ids + 2u * nIds++, list[cls][j]);
                    }
                    g_ramA[c + 7u] = g_ramB[c + 7u] = static_cast<uint8_t>(g_rng());
                }
        g.nIds = nIds;
        for (uint32_t k = 0; k < 8u; ++k) // the pointers: header, named groups (unused here), the tables
            setU32(scroll + 4u * k, k == 2u ? g.attrs : k == 3u ? g.verts : k == 4u ? g.normals : k == 5u ? g.polys
                                    : k == 6u ? g.cells : k == 7u ? g.ids : scroll + 0x1A0u);
        if (g_rng() % 20u == 0u) // a negative cell size (0x12F288's unsigned clamp of a negative hi)
            setFloat(scroll + 0x50u + 4u * static_cast<uint32_t>(g_rng() % 3u), -5.0f);
        if (wild && g_rng() % 6u == 0u) // a cell size the divide declines, or 1e-30 (a quotient past FLT_MAX)
        {
            static constexpr uint32_t kBad[5] = {0u, 0x00000123u, 0x7F800000u, 0x0DA24260u, 0x80000000u};
            setU32(scroll + 0x50u + 4u * static_cast<uint32_t>(g_rng() % 3u), kBad[g_rng() % 5u]);
            g_collPlants |= kPlantDivide;
        }
        g_room = g;
    }
    // Place a room (real when the pool has one, three times in four) at kGridArea + a few words: the scroll 16-aligned
    // as the game's, now and then only word-aligned (lqc2 masks: the natives follow it).
    const CollRoom *g_realRoom = nullptr; // the pool's room gridRoom placed (C3 takes its solids), or none
    void gridRoom(bool wild, bool standard)
    {
        const std::vector<CollRoom> &rooms = realRooms();
        const uint32_t scroll = kGridArea + ((!standard && g_rng() % 16u == 0u) ? 4u * static_cast<uint32_t>(1u + g_rng() % 3u) : 0u);
        g_realRoom = nullptr;
        if (!standard && !rooms.empty() && g_rng() % 4u != 0u)
        {
            g_realRoom = &rooms[g_rng() % rooms.size()];
            placeRealRoom(*g_realRoom, scroll);
        }
        else
            makeRoom(scroll, wild);
    }
    // A point of polygon k (inside, on an edge, at a vertex, just outside, its centre); its corners in v, its count
    void gridPolygon(uint32_t k, float v[4][3], uint32_t &corners)
    {
        const uint32_t p = g_room.polys + 0x14u * k;
        corners = (rd32(p + 0x10u) & 1u) ? 4u : 3u;
        for (uint32_t j = 0; j < 4u; ++j)
        {
            const uint32_t id = j < corners ? rd16(p + 2u * j) : rd16(p);
            for (uint32_t i = 0; i < 3u; ++i)
                v[j][i] = rdF(g_room.verts + 12u * id + 4u * i);
        }
        if (corners == 3u)
            for (int i = 0; i < 3; ++i)
                v[3][i] = v[0][i];
    }
    void gridTarget(const float v[4][3], uint32_t corners, float t[3])
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 12u);
        float a = static_cast<float>(g_rng() % 1001u) / 1000.0f, b = static_cast<float>(g_rng() % 1001u) / 1000.0f;
        if (corners == 3u && a + b > 1.0f)
            a = 1.0f - a, b = 1.0f - b;
        const uint32_t e = static_cast<uint32_t>(g_rng() % corners);
        for (int i = 0; i < 3; ++i)
        {
            const float p0 = v[e][i], p1 = v[(e + 1) % corners][i];
            const float far = corners == 4u ? v[3][i] : v[2][i];
            if (pick < 6) // inside
                t[i] = v[0][i] + a * (v[1][i] - v[0][i]) + b * (far - v[0][i]);
            else if (pick < 8) // on an edge
                t[i] = p0 + a * (p1 - p0);
            else if (pick == 8) // a vertex (a normalize of v - p divides by 0: declined)
                t[i] = p0;
            else if (pick == 9) // just outside an edge
                t[i] = p0 + a * (p1 - p0) - (v[(e + 2) % corners][i] - p0) * 1.0e-6f;
            else if (pick == 10) // outside
                t[i] = v[0][i] + (1.0f + a) * (v[1][i] - v[0][i]) + b * (far - v[0][i]);
            else
                t[i] = corners == 4u ? 0.25f * (v[0][i] + v[1][i] + v[2][i] + v[3][i]) : (v[0][i] + v[1][i] + v[2][i]) / 3.0f;
        }
        for (uint32_t k = 0; k < corners; ++k)
        {
            double d2 = 0.0;
            for (int i = 0; i < 3; ++i)
            {
                const float d = v[k][i] - t[i];
                d2 += static_cast<double>(d) * d;
            }
            if (d2 < 1.0e-30)
                g_collPlants |= kPlantAtVertex;
        }
    }
    // A segment for a target point: against the plane's normal n (the facing test passes), along it, straight down (the
    // shadows' and the floor's probes), parallel, stopping short, starting / ending on it, zero length
    void gridSegment(const float t[3], const float n[3], float s[3], float e[3])
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 12u);
        float d[3];
        unitVec(d);
        const float a = static_cast<float>(1u + g_rng() % 400u) / 80.0f, b = static_cast<float>(1u + g_rng() % 400u) / 80.0f;
        for (int i = 0; i < 3; ++i)
        {
            const float along = pick < 5 ? n[i] + d[i] * 0.4f : pick < 7 ? (i == 1 ? 1.0f : 0.0f) : d[i];
            s[i] = t[i] + along * a, e[i] = t[i] - along * b;
            if (pick == 7) // stopping short
                e[i] = t[i] + along * (a * 0.2f);
            else if (pick == 8)
                s[i] = t[i];
            else if (pick == 9)
                e[i] = t[i];
            else if (pick == 10)
                e[i] = s[i];
        }
        if (pick == 11) // parallel to the plane
        {
            const float dn = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
            for (int i = 0; i < 3; ++i)
                s[i] = t[i] + (d[i] - n[i] * dn) * a + n[i] * 0.1f, e[i] = s[i] - (d[i] - n[i] * dn) * (a + b);
        }
    }
    // 0x12ED60's query state for 0x12F750: start / end (+0xB0 / +0xC0, +0xE0 / +0xF0), dir +0xD0 = (end - start) x
    // (1 / |end - start|) (vf0 for a zero length), the masks, the list, the distances
    void gridQuery(uint32_t scroll, const float s[3], const float e[3], uint32_t base, uint32_t sp, bool wild, bool standard)
    {
        float d[3], l2 = 0.0f;
        for (int i = 0; i < 3; ++i)
            d[i] = e[i] - s[i], l2 += d[i] * d[i];
        const float len = std::sqrt(l2), inv = len > 0.0f ? 1.0f / len : 0.0f;
        for (uint32_t i = 0; i < 3u; ++i)
        {
            for (uint32_t o : {0xB0u, 0xE0u})
                setFloat(scroll + o + 4u * i, s[i]);
            for (uint32_t o : {0xC0u, 0xF0u})
                setFloat(scroll + o + 4u * i, e[i]);
            setFloat(scroll + 0xD0u + 4u * i, d[i] * inv);
        }
        for (uint32_t o : {0xBCu, 0xCCu, 0xDCu, 0xECu, 0xFCu})
            setU32(o + scroll, (g_rng() % 4u) ? 0x3F800000u : collW());
        if (wild && g_rng() % 6u == 0u)
        {
            setU32(scroll + 0xE0u + 4u * static_cast<uint32_t>(g_rng() % 3u), gameFloat());
            g_collPlants |= kPlantWild;
        }
        if (!wild && !standard && g_rng() % 60u == 0u) // far apart: a difference past 2^62
            setFloat(scroll + 0xE0u, 5.0e18f), setFloat(scroll + 0xF0u, -5.0e18f), g_collPlants |= kPlantFar;
        setU32(scroll + 0x174u, 1u + static_cast<uint32_t>(g_rng() % 7u));
        setU32(scroll + 0x178u, (g_rng() % 3u) ? 0u : (g_rng() % 2u) ? 0x12Cu : static_cast<uint32_t>(g_rng() % 0x400u));
        const bool stepped = g_rng() % 2u != 0u;
        g_ramA[scroll + 0x181u] = g_ramB[scroll + 0x181u] = stepped ? static_cast<uint8_t>(1u + g_rng() % 255u) : 0u;
        g_ramA[scroll + 0x180u] = g_ramB[scroll + 0x180u] = static_cast<uint8_t>(g_rng() % 2u);
        const uint32_t lpick = standard ? static_cast<uint32_t>(g_rng() % 4u) * 2u : static_cast<uint32_t>(g_rng() % 8u);
        uint32_t list = 0u;
        if (standard && lpick < 4) // the vectors' layout: the list in the scroll's spare words
            list = scroll + 0x1C0u + 4u * static_cast<uint32_t>(g_rng() % 4u);
        else if (lpick < 4)
            list = base + 0x200u + 4u * static_cast<uint32_t>(g_rng() % 8u);
        else if (lpick == 4)
            list = base + 0x202u, g_collPlants |= kPlantPointer;
        else if (lpick == 5)
            list = sp - 0x10u - 0x10u * static_cast<uint32_t>(g_rng() % 0x2Eu), g_collPlants |= kPlantFrame;
        setU32(scroll + 0x18Cu, list);
        const uint32_t cap = static_cast<uint32_t>(g_rng() % 9u);
        setU32(scroll + 0x140u, cap);
        setU32(scroll + 0x17Cu, cap ? static_cast<uint32_t>(g_rng() % (cap + 1u)) : static_cast<uint32_t>(g_rng() % 3u));
        const uint32_t bpick = static_cast<uint32_t>(g_rng() % 6u);
        const float best = bpick == 0 ? l2 * static_cast<float>(g_rng() % 1000u) / 1000.0f : bpick == 1 ? 0.0f : l2;
        setFloat(scroll + 0x184u, best), setFloat(scroll + 0x188u, best);
    }
    void setupGrid(const NativeFunction &fn, Call &call, bool wild, uint32_t base, uint32_t seg, bool standard = false)
    {
        if (!isCollisionC2(fn.address))
            return;
        R5900Context &ctx = call.ctx;
        g_collPlants = 0;
        if (fn.address != 0x12F600u && g_rng() % 4u) // guest calls / loops are checkpoints: most runs to the end
            call.dueAt = 0;
        uint32_t sp;
        std::memcpy(&sp, &ctx.r[29], 4);
        sp &= 0x1FFFFFFu;
        {
            uint32_t w3;
            std::memcpy(&w3, reinterpret_cast<const uint8_t *>(&ctx.vu0_vf[0]) + 12, 4);
            if (w3 != 0x3F800000u)
                g_collPlants |= kPlantVf0;
        }
        const uint32_t pick = standard ? 15u : static_cast<uint32_t>(g_rng() % 16u);
        const uint32_t window = fn.address == 0x12F288u ? 0x40u : fn.address == 0x12F4C8u ? 0xC0u : fn.address == 0x12F750u ? 0x2E0u
                                : fn.address == 0x136458u ? 0x180u : fn.address == 0x136030u ? 0xC0u : 0u;
        auto inFrame = [&](uint32_t at) { return (sp - 0x10u - 0x10u * static_cast<uint32_t>(g_rng() % (window / 0x10u))) | (at & 0xCu); };
        gridRoom(wild, standard);
        g_collPlants &= static_cast<uint32_t>(kPlantVf0) | kPlantDivide; // the room's own: only a cell size the divide declines
        const GridRoom &g = g_room;
        if ((g.scroll & 0xFu) != 0u) // the scroll only word-aligned: lqc2 reads the quadword below (w lanes as xyz)
            g_collPlants |= kPlantPointer;
        const uint32_t s = g.scroll;
        switch (fn.address)
        {
        case 0x12F288u: // func_0012F288(scroll, boxMin, boxMax): v0
        {
            // the box: a segment's ends in or near the room, a case's own query (+0xB0 / +0xC0), outside it, on a cell
            // boundary, w lanes carried (0x133948 sorts them too)
            float lo[3], hi[3], p[3], q[3];
            for (uint32_t i = 0; i < 3u; ++i)
                lo[i] = rdF(s + 0x30u + 4u * i), hi[i] = rdF(s + 0x40u + 4u * i);
            const uint32_t bpick = static_cast<uint32_t>(g_rng() % 8u);
            for (uint32_t i = 0; i < 3u; ++i)
            {
                const float span = std::isfinite(hi[i] - lo[i]) && std::fabs(hi[i] - lo[i]) < 1.0e6f ? hi[i] - lo[i] : 10.0f;
                const float l0 = std::isfinite(lo[i]) && std::fabs(lo[i]) < 1.0e6f ? lo[i] : 0.0f;
                p[i] = l0 - 0.2f * span + 1.4f * span * static_cast<float>(g_rng() % 1001u) / 1000.0f;
                q[i] = p[i] + (static_cast<float>(g_rng() % 2001u) / 1000.0f - 1.0f) * ((g_rng() % 4u) ? 4.0f : span);
                if (bpick == 0) // on a cell boundary exactly
                    p[i] = l0 + rdF(s + 0x50u + 4u * i) * static_cast<float>(g_rng() % 4u);
                else if (bpick == 1) // outside: past the far end
                    p[i] = q[i] = l0 + span * 2.0f + 1.0f;
                else if (bpick == 2) // one point
                    q[i] = p[i];
            }
            const uint32_t a = standard ? s + 0x1E0u : base + 0x100u + 4u * static_cast<uint32_t>(g_rng() % 4u),
                           b = standard ? s + 0x1F0u : base + 0x140u;
            for (uint32_t i = 0; i < 3u; ++i)
                setFloat(a + 4u * i, p[i]), setFloat(b + 4u * i, q[i]);
            setU32(a + 12u, collW()), setU32(b + 12u, collW());
            setU32(s + 0x9Cu, collW()), setU32(s + 0xACu, collW());
            uint32_t ra = a, rb = b;
            if (bpick == 3 && g.real) // the case's own last query box (0x12ED60 passes +0xB0 / +0xC0)
                ra = s + 0xB0u, rb = s + 0xC0u;
            else if (bpick == 5 && !standard) // overlapping the box it writes: the word-by-word copy's order shows
            {
                static constexpr uint32_t kA[6] = {0x94u, 0x8Cu, 0x98u, 0xA0u, 0x9Cu, 0x90u}, kB[6] = {0xA4u, 0x9Cu, 0x94u, 0xA8u, 0x98u, 0x90u};
                const uint32_t o = static_cast<uint32_t>(g_rng() % 6u);
                ra = s + kA[o], rb = s + kB[o];
                for (uint32_t i = 0; i < 10u; ++i) // +0x88..+0xAC: the copies read the w lanes as coordinates here
                    setFloat(s + 0x88u + 4u * i, (i & 1u) ? p[i % 3u] : q[i % 3u]);
            }
            else if (bpick == 4) // the guards: the box already in place
            {
                ra = s + 0x90u, rb = s + 0xA0u;
                for (uint32_t i = 0; i < 3u; ++i)
                    setFloat(s + 0x90u + 4u * i, p[i]), setFloat(s + 0xA0u + 4u * i, q[i]);
            }
            if (wild && g_rng() % 5u == 0u)
            {
                setU32(a + 4u * static_cast<uint32_t>(g_rng() % 3u), gameFloat());
                g_collPlants |= kPlantWild;
            }
            if (pick == 0)
                ra += 2u, g_collPlants |= kPlantWordUnaligned;
            else if (pick == 1)
                ra = inFrame(ra), g_collPlants |= kPlantFrame;
            setGpr(ctx, 4, s | seg), setGpr(ctx, 5, ra | seg), setGpr(ctx, 6, rb | seg);
            if (pick == 2 && g_rng() % 2u) // the 64-bit guard compare: a1 as the scroll's +0x90 with other upper bits
            {
                const int64_t wide = static_cast<int64_t>(static_cast<int32_t>(s + 0x90u)) ^ (int64_t{1} << 40);
                std::memcpy(&ctx.r[5], &wide, 8);
                for (uint32_t i = 0; i < 3u; ++i)
                    setFloat(s + 0x90u + 4u * i, p[i]);
            }
            return;
        }
        case 0x12F4C8u: // func_0012F4C8(scroll, x0, x1, y0, y1, z0, z1, mask)
        {
            uint32_t r[6];
            const uint32_t num[3] = {g.nx, g.ny, g.nz};
            for (uint32_t i = 0; i < 3u; ++i)
            {
                const uint32_t n = num[i] ? num[i] : 1u;
                uint32_t a = static_cast<uint32_t>(g_rng() % n), b = static_cast<uint32_t>(g_rng() % n);
                if (a > b)
                    std::swap(a, b);
                const uint32_t rpick = static_cast<uint32_t>(g_rng() % 10u);
                if (rpick == 0)
                    a = 0u, b = n - 1u; // the whole axis
                else if (rpick == 1 && b > a)
                    std::swap(a, b);   // empty (hi < lo)
                r[2u * i] = a, r[2u * i + 1u] = b;
            }
            if (!standard && g_rng() % 60u == 0u) // a walk past the native's bound: rows only (y empty), the original's cheap
            {
                r[0] = 0u, r[1] = 65540u + static_cast<uint32_t>(g_rng() % 100u), r[2] = 1u, r[3] = 0u;
                g_collPlants |= kPlantWalk;
            }
            static constexpr int kRegs[6] = {5, 6, 7, 8, 9, 10};
            for (int k = 0; k < 6; ++k)
                setGpr(ctx, kRegs[k], r[k]);
            uint32_t mask = static_cast<uint32_t>(g_rng() % 8u);
            if (g_rng() % 4u == 0u)
                mask |= static_cast<uint32_t>(g_rng()) & ~7u;
            setGpr(ctx, 11, mask);
            if (pick == 0) // a range register's upper word not the sign of its lower (declined): x0, x1, y0 or z0 (the
            {              // original compares y1 / z1 raw every turn: their upper words would walk it past the cells)
                static constexpr int kSafe[4] = {5, 6, 7, 9};
                const int k = kSafe[g_rng() % 4u];
                uint32_t hi = static_cast<uint32_t>(g_rng()) | 1u;
                std::memcpy(reinterpret_cast<uint8_t *>(&ctx.r[k]) + 4, &hi, 4);
                g_collPlants |= kPlantUpper;
            }
            setGpr(ctx, 4, s | seg);
            return;
        }
        case 0x12F600u: // func_0012F600(scroll, cell, mask)
        {
            const uint32_t n = g.nx * g.ny * g.nz;
            uint32_t cell = g.cells + 8u * static_cast<uint32_t>(g_rng() % (n ? n : 1u));
            for (int tries = 0; tries < 4 && rd32(cell) == 0xFFFFFFFFu; ++tries) // mostly a listed cell (some empty)
                cell = g.cells + 8u * static_cast<uint32_t>(g_rng() % (n ? n : 1u));
            uint32_t mask = static_cast<uint32_t>(g_rng() % 8u);
            if (g_rng() % 4u == 0u)
                mask |= static_cast<uint32_t>(g_rng()) & ~7u;
            if (pick == 0)
                cell += 2u, g_collPlants |= kPlantPointer; // the start word misaligned
            setGpr(ctx, 4, s | seg), setGpr(ctx, 5, cell | seg), setGpr(ctx, 6, mask);
            return;
        }
        case 0x12F750u: // func_0012F750(scroll, id)
        {
            uint32_t k = static_cast<uint32_t>(g_rng() % (g.nPoly ? g.nPoly : 1u));
            float v[4][3], t[3], st[3], en[3], n[3];
            uint32_t corners;
            gridPolygon(k, v, corners);
            gridTarget(v, corners, t);
            const uint32_t nb = g.normals + 12u * rd16(g.polys + 0x14u * k + 8u);
            for (uint32_t i = 0; i < 3u; ++i)
                n[i] = rdF(nb + 4u * i);
            float nn[3] = {n[0], n[1], n[2]};
            const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (std::isfinite(l) && l > 1.0e-6f)
                for (float &c : nn)
                    c /= l;
            else
                nn[0] = 0.0f, nn[1] = 1.0f, nn[2] = 0.0f;
            gridSegment(t, nn, st, en);
            if (g.real && g_rng() % 8u == 0u) // the case's own last query
                for (uint32_t i = 0; i < 3u; ++i)
                    st[i] = rdF(s + 0xE0u + 4u * i), en[i] = rdF(s + 0xF0u + 4u * i);
            gridQuery(s, st, en, base, sp, wild, standard);
            const uint32_t p = g.polys + 0x14u * k;
            const uint32_t fpick = static_cast<uint32_t>(g_rng() % 10u);
            if (fpick < 6) // as 0x12F4C8 leaves it: not seen
                setU32(p + 0x10u, rd32(p + 0x10u) & ~4u);
            else if (fpick == 6)
                setU32(p + 0x10u, rd32(p + 0x10u) | 4u);
            if (g_rng() % 10u == 0u) // excluded by its group
                setU32(s + 0x178u, rd32(g.attrs + 16u * rd16(p + 0xCu) + 4u));
            if (!g.real && (rd32(p + 0x10u) & 1u) == 0u && g_rng() % 6u == 0u) // a triangle's selector picks its 4th
            {                                                                  // id (a valid one)
                setU16(p + 6u, rd16(p + 2u * static_cast<uint32_t>(g_rng() % 3u)));
                setU16(p + 0xAu, rd16(p + 0xAu) | 3u);
            }
            if (k < g.nPoly)
                g_collPlants |= polygonPlants(k);
            if (pick == 0) // a table misaligned (not the polygons': the original would read a garbage group id or a triangle's
            {              // 0xFFFF as a vertex id, past the tables and out of kRegions; C4 chat, the full run's nested check)
                uint32_t o = 4u * (2u + static_cast<uint32_t>(g_rng() % 6u));
                if (o == 0x14u)
                    o = 0x10u;
                setU32(s + o, rd32(s + o) + 2u);
                g_collPlants |= kPlantPointer;
            }
            setGpr(ctx, 4, s | seg), setGpr(ctx, 5, k);
            return;
        }
        case 0x136458u: // func_00136458(start, end, tri, out): v0
        case 0x136030u: // func_00136030(tri, p): v0
        {
            // a triangle of the room (a quad's first three corners for a quad), copied into three quadwords
            uint32_t k = static_cast<uint32_t>(g_rng() % (g.nPoly ? g.nPoly : 1u));
            float v[4][3], t[3];
            uint32_t corners;
            gridPolygon(k, v, corners);
            if (g_rng() % 3u == 0u)
                for (int i = 0; i < 3; ++i)
                    std::swap(v[1][i], v[2][i]); // the other winding
            if (g_rng() % 40u == 0u)
                for (int i = 0; i < 3; ++i)
                    v[2][i] = v[0][i], g_collPlants |= kPlantDegenerate;
            const uint32_t tri = base + 0x40u, so = base + 0x100u, eo = base + 0x110u, po = base + 0x120u, oo = base + 0x180u;
            for (uint32_t j = 0; j < 3u; ++j)
            {
                setVec(tri + 16u * j, v[j], (g_rng() % 2u) ? 0x3F800000u : collW());
                for (uint32_t i = 0; i < 3u; ++i)
                    g_collPlants |= wildBits(rd32(tri + 16u * j + 4u * i)) ? kPlantWild : 0u;
            }
            gridTarget(v, 3u, t);
            if (wild && g_rng() % 4u == 0u)
            {
                uint32_t bits = gameFloat();
                std::memcpy(&t[g_rng() % 3u], &bits, 4);
                g_collPlants |= kPlantWild;
            }
            if (fn.address == 0x136030u)
            {
                setVec(po, t, collW());
                setGpr(ctx, 4, (tri + (pick == 2 ? 4u : 0u)) | seg), setGpr(ctx, 5, po | seg);
                if (pick == 3)
                    setGpr(ctx, 4 + static_cast<int>(g_rng() % 2u), inFrame(0u) | seg), g_collPlants |= kPlantFrame;
                return;
            }
            double e1[3], e2[3];
            for (int i = 0; i < 3; ++i)
                e1[i] = static_cast<double>(v[1][i]) - v[0][i], e2[i] = static_cast<double>(v[2][i]) - v[0][i];
            float nn[3] = {static_cast<float>(e1[1] * e2[2] - e1[2] * e2[1]), static_cast<float>(e1[2] * e2[0] - e1[0] * e2[2]),
                           static_cast<float>(e1[0] * e2[1] - e1[1] * e2[0])};
            const float l = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
            if (std::isfinite(l) && l > 1.0e-6f)
                for (float &c : nn)
                    c /= l;
            else
                nn[0] = 0.0f, nn[1] = 1.0f, nn[2] = 0.0f;
            float st[3], en[3];
            gridSegment(t, nn, st, en);
            if (!standard && g_rng() % 50u == 0u)
                st[0] = 5.0e18f, en[0] = -5.0e18f, g_collPlants |= kPlantFar;
            setVec(so, st, collW()), setVec(eo, en, collW());
            for (uint32_t i = 0; i < 4u; ++i)
                setU32(oo + 4u * i, static_cast<uint32_t>(g_rng()));
            uint32_t out = oo;
            const uint32_t op = standard ? 9u : static_cast<uint32_t>(g_rng() % 10u);
            if (op == 0)
                out = 0u;
            else if (op == 1)
                out = so; // over start (written last)
            else if (op == 2)
                out = oo + 2u, g_collPlants |= kPlantOutUnaligned;
            setGpr(ctx, 4, (so + (pick == 2 ? 8u : 0u)) | seg), setGpr(ctx, 5, eo | seg);
            setGpr(ctx, 6, (tri + (pick == 4 ? 4u : 0u)) | seg), setGpr(ctx, 7, out ? (out | seg) : 0u);
            if (pick == 3)
                setGpr(ctx, 4 + static_cast<int>(g_rng() % 3u), inFrame(0u) | seg), g_collPlants |= kPlantFrame;
            else if (pick == 5 && out)
                setGpr(ctx, 7, inFrame(0u) | seg), g_collPlants |= kPlantFrame;
            return;
        }
        default:
            return;
        }
    }

    // ---- rung 4 collision, C3: the solids and the query (claude/rung4-collision-map.md "C3") ------------------------
    // func_00130700 (the solids of the scroll's list +0x190: boards and boxes) and func_0012ED60 (a whole line query) on a
    // room as setupGrid lays it out, the solids right after its tables. The cases' RAM has the solids only at their start
    // (boxes, 2-3 a room; they follow their owners every frame), so most are made up: boxes (8 corners, 6 faces, turned as
    // their owners turn them) and boards (4 corners on a plane, either winding), degenerate ones now and then (a zero edge,
    // a flat box, collinear corners), inactive ones and other types. The corner tables (0x41D630 / 0x41D640, read in place)
    // are the ELF's, now and then other corners.
    bool isCollisionC3(uint32_t a) { return a == 0x130700u || a == 0x12ED60u; }
    struct SolidsLayout
    {
        uint32_t end = 0;                     // the end of the solids' area
        std::vector<uint32_t> at, type;       // each solid's address and type, in chain order
    };
    SolidsLayout g_solids;
    void solidTables()
    {
        static constexpr uint32_t kBoard[4] = {0u, 3u, 2u, 1u};
        static constexpr uint32_t kBox[6][4] = {{0u, 3u, 2u, 1u}, {4u, 7u, 6u, 5u}, {3u, 7u, 6u, 2u},
                                                {2u, 6u, 5u, 1u}, {1u, 5u, 4u, 0u}, {0u, 4u, 7u, 3u}};
        const bool other = g_rng() % 8u == 0u;
        for (uint32_t k = 0; k < 4u; ++k)
            setU32(0x41D630u + 4u * k, other && g_rng() % 4u == 0u ? static_cast<uint32_t>(g_rng() % 4u) : kBoard[k]);
        for (uint32_t f = 0; f < 6u; ++f)
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(0x41D640u + 16u * f + 4u * k,
                       other && g_rng() % 4u == 0u ? static_cast<uint32_t>(g_rng() % 8u) : kBox[f][k]);
    }
    // the corners of face f of the solid at `at` (a board: f 0) in its table's order
    void solidFaceCorners(uint32_t at, uint32_t type, uint32_t f, float v[4][3])
    {
        const uint32_t corners = type == 1u ? at + 0xC0u : at + 0x110u, table = type == 1u ? 0x41D630u : 0x41D640u + 16u * f;
        for (uint32_t k = 0; k < 4u; ++k)
            for (uint32_t i = 0; i < 3u; ++i)
                v[k][i] = rdF(corners + 16u * rd32(table + 4u * k) + 4u * i);
    }
    // what a face may decline on (the probe's ledger): wild words, an edge c1 - c0 / c3 - c0 whose squares underflow or
    // overflow (the facing test's normalizes), a cross (c1 - c0) x (c3 - c0) near zero (the closer hit's Normalize) or
    // between nearly parallel edges (HitProbe's normalize of N), a solid only word-aligned (the closer hit's lqc2 reads the
    // quadwords below)
    uint32_t facePlants(uint32_t at, uint32_t type, uint32_t f)
    {
        float v[4][3];
        solidFaceCorners(at, type, f, v);
        uint32_t plants = (at & 0xFu) != 0u ? static_cast<uint32_t>(kPlantPointer) : 0u;
        for (const auto &p : v)
            for (float c : p)
            {
                uint32_t b;
                std::memcpy(&b, &c, 4);
                if (wildBits(b) || !std::isfinite(c))
                    plants |= kPlantWild;
            }
        double e1[3], e3[3], l1 = 0.0, l3 = 0.0;
        for (int i = 0; i < 3; ++i)
        {
            e1[i] = static_cast<double>(v[1][i]) - v[0][i], e3[i] = static_cast<double>(v[3][i]) - v[0][i];
            l1 += e1[i] * e1[i], l3 += e3[i] * e3[i];
        }
        if (!(l1 >= 1.0e-30 && l3 >= 1.0e-30 && l1 <= 1.0e36 && l3 <= 1.0e36))
            plants |= kPlantDegenerate;
        const double m[3] = {e1[1] * e3[2] - e1[2] * e3[1], e1[2] * e3[0] - e1[0] * e3[2], e1[0] * e3[1] - e1[1] * e3[0]};
        const double m2 = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
        if (!(m2 >= 1.0e-30) || (l1 > 0.0 && l3 > 0.0 && m2 / (l1 * l3) < 1.0e-20))
            plants |= kPlantZeroNormal;
        return plants;
    }
    // a point in the room's grid box (made-up solids sit in the room: 0x12ED60 reaches the solids only past 0x12F288)
    void roomPoint(uint32_t s, float p[3])
    {
        for (uint32_t i = 0; i < 3u; ++i)
        {
            float lo = rdF(s + 0x30u + 4u * i), hi = rdF(s + 0x40u + 4u * i);
            if (!std::isfinite(lo) || !std::isfinite(hi) || std::fabs(lo) > 1.0e6f || std::fabs(hi) > 1.0e6f)
                lo = 0.0f, hi = 10.0f;
            const float span = i == 1u ? std::min(hi - lo, 20.0f) : hi - lo;
            p[i] = lo + span * static_cast<float>(g_rng() % 1001u) / 1000.0f;
        }
    }
    // A made-up box at `at` around c: extents (sometimes one 0, a flat box, or one whose squares underflow), turned (a yaw,
    // sometimes any turn), the game's corner order (+y: (-x, -z), (+x, -z), (+x, +z), (-x, +z), then the same at -y), its
    // bounds (sometimes stale: moved, or larger), the six faces (the game's kinds 2 / 4 / 1 x 4, now and then others)
    void makeBox(uint32_t at, const float c[3], bool wild)
    {
        float e[3];
        for (float &x : e)
            x = static_cast<float>(1u + g_rng() % 300u) / 100.0f;
        const uint32_t dpick = static_cast<uint32_t>(g_rng() % 40u);
        if (dpick == 0)
            e[g_rng() % 3u] = 0.0f;
        else if (dpick == 1)
            e[g_rng() % 3u] = 1.0e-20f;
        double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        const uint32_t tpick = static_cast<uint32_t>(g_rng() % 10u);
        if (tpick < 6) // a yaw, as the game's doors / crates turn
        {
            const double t = static_cast<double>(g_rng() % 3600u) * 3.14159265358979 / 1800.0;
            r[0][0] = std::cos(t), r[0][2] = std::sin(t), r[2][0] = -std::sin(t), r[2][2] = std::cos(t);
        }
        else if (tpick == 9) // any turn (a unit quaternion)
        {
            double q[4], l = 0.0;
            do
            {
                l = 0.0;
                for (double &x : q)
                    x = static_cast<double>(g_rng() % 2001u) / 1000.0 - 1.0, l += x * x;
            } while (l < 1e-3);
            for (double &x : q)
                x /= std::sqrt(l);
            const double w = q[0], x = q[1], y = q[2], z = q[3];
            const double m[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
                                    {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
                                    {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
            std::memcpy(r, m, sizeof(r));
        }
        static constexpr int kSign[8][3] = {{-1, 1, -1}, {1, 1, -1}, {1, 1, 1}, {-1, 1, 1},
                                            {-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}};
        float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        for (uint32_t k = 0; k < 8u; ++k)
        {
            float p[3];
            for (int i = 0; i < 3; ++i)
            {
                double d = c[i];
                for (int j = 0; j < 3; ++j)
                    d += r[i][j] * kSign[k][j] * e[j];
                p[i] = static_cast<float>(d);
                mn[i] = std::min(mn[i], p[i]), mx[i] = std::max(mx[i], p[i]);
            }
            setVec(at + 0x110u + 16u * k, p, (g_rng() % 8u) ? 0x3F800000u : collW());
        }
        if (wild && g_rng() % 6u == 0u)
            setU32(at + 0x110u + 16u * static_cast<uint32_t>(g_rng() % 8u) + 4u * static_cast<uint32_t>(g_rng() % 3u), gameFloat());
        const uint32_t bpick = static_cast<uint32_t>(g_rng() % 10u);
        for (int i = 0; i < 3; ++i)
            if (bpick == 0) // stale: last frame's
            {
                const float d = static_cast<float>(static_cast<int>(g_rng() % 21u) - 10) / 20.0f;
                mn[i] += d, mx[i] += d;
            }
            else if (bpick == 1)
                mn[i] -= 0.5f, mx[i] += 0.5f;
        setVec(at + 0x10u, mn, 0x3F800000u), setVec(at + 0x20u, mx, 0x3F800000u);
        setVec(at + 0xA0u, e, 0x3F800000u);
        static constexpr uint32_t kKinds[6] = {2u, 4u, 1u, 1u, 1u, 1u};
        static constexpr uint32_t kOther[7] = {0u, 1u, 2u, 4u, 3u, 7u, 0x8002u};
        const uint32_t attr = (g_rng() % 2u) ? 0u : (g_rng() % 3u) ? 0x40u : static_cast<uint32_t>(g_rng() % 0x400u);
        for (uint32_t f = 0; f < 6u; ++f)
        {
            const uint32_t at2 = at + 0xB0u + 16u * f;
            setU16(at2, 0u);
            setU16(at2 + 2u, (g_rng() % 6u) ? kKinds[f] : kOther[g_rng() % 7u]);
            setU32(at2 + 4u, (g_rng() % 8u) ? attr : static_cast<uint32_t>(g_rng() % 0x400u));
            setU32(at2 + 8u, 0xFFFFu), setU32(at2 + 12u, 0u);
        }
    }
    // A made-up board at `at` around c: collQuad's quad (its winding, shapes, zero edges and wild words) moved there, now
    // and then its corners collinear (a zero normal: the facing test skips it), its bounds, the face (+0xA8)
    void makeBoard(uint32_t at, const float c[3], bool wild)
    {
        float n[3], v[4][3];
        collQuad(at + 0xC0u, n, v, wild);
        float m[3] = {};
        for (const auto &p : v)
            for (int i = 0; i < 3; ++i)
                m[i] += p[i] * 0.25f;
        for (auto &p : v)
            for (int i = 0; i < 3; ++i)
                if (std::isfinite(p[i]) && std::fabs(p[i]) < 1.0e6f && std::isfinite(m[i]) && std::fabs(m[i]) < 1.0e6f)
                    p[i] += c[i] - m[i];
        if (g_rng() % 30u == 0u) // collinear: corner 1 (the table's c3) on the line from corner 0 to corner 3 (its c1)
            for (int i = 0; i < 3; ++i)
                v[1][i] = v[0][i] + 0.5f * (v[3][i] - v[0][i]);
        float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        for (uint32_t k = 0; k < 4u; ++k)
        {
            setVec(at + 0xC0u + 16u * k, v[k], (g_rng() % 8u) ? 0x3F800000u : collW());
            for (int i = 0; i < 3; ++i)
                if (std::isfinite(v[k][i]))
                    mn[i] = std::min(mn[i], v[k][i]), mx[i] = std::max(mx[i], v[k][i]);
        }
        if (g_rng() % 10u == 0u)
            for (int i = 0; i < 3; ++i)
                mn[i] -= 0.5f, mx[i] += 0.5f;
        setVec(at + 0x10u, mn, 0x3F800000u), setVec(at + 0x20u, mx, 0x3F800000u);
        setU16(at + 0xA8u, 0u);
        static constexpr uint32_t kKinds[5] = {1u, 2u, 4u, 3u, 0u};
        setU16(at + 0xAAu, kKinds[(g_rng() % 4u) ? g_rng() % 3u : 3u + g_rng() % 2u]);
        setU32(at + 0xACu, (g_rng() % 2u) ? 0u : (g_rng() % 2u) ? 0x40u : static_cast<uint32_t>(g_rng() % 0x400u));
        setU32(at + 0xB0u, 0xFFFFu), setU32(at + 0xB4u, 0u);
    }
    // The solids' list: the case's own (relocated, three times in four when the room is real and has some) and 0-4 made
    // up, in a random order, 0x200 apart from `area` (16-aligned as the game's; now and then only word-aligned)
    void placeSolids(uint32_t s, uint32_t area, bool wild, bool standard)
    {
        SolidsLayout &L = g_solids;
        L = SolidsLayout{};
        uint32_t at = area;
        std::vector<uint32_t> slots;
        const bool real = !standard && g_realRoom && !g_realRoom->solids.empty() && g_rng() % 4u != 0u;
        if (real)
            for (const auto &[address, bytes] : g_realRoom->solids)
            {
                const uint32_t slot = at + (address & 0xCu);
                randomBytes(slot, 0x190u);
                setBytes(slot, bytes.data(), bytes.size());
                slots.push_back(slot);
                at += 0x200u;
            }
        const uint32_t made = real ? static_cast<uint32_t>(g_rng() % 3u)
                                   : (g_rng() % 8u == 0u ? 0u : 1u + static_cast<uint32_t>(g_rng() % 4u));
        for (uint32_t k = 0; k < made; ++k)
        {
            const uint32_t slot = at + ((!standard && g_rng() % 8u == 0u) ? 4u * (1u + static_cast<uint32_t>(g_rng() % 3u)) : 0u);
            randomBytes(slot, 0x190u);
            const uint32_t tpick = static_cast<uint32_t>(g_rng() % 12u);
            const uint32_t type = tpick < 7u ? 2u : tpick < 11u ? 1u : (g_rng() % 2u) ? 0u : (g_rng() % 2u) ? 3u : 0xFFFFFFFFu;
            setU32(slot + 4u, type);
            const uint32_t fpick = static_cast<uint32_t>(g_rng() % 10u);
            setU32(slot + 8u, fpick < 8u ? 5u : fpick == 8u ? 4u : static_cast<uint32_t>(g_rng()));
            float c[3];
            roomPoint(s, c);
            if (type == 1u)
                makeBoard(slot, c, wild);
            else
                makeBox(slot, c, wild);
            const uint32_t opick = static_cast<uint32_t>(g_rng() % 8u);
            setU32(slot + 0x30u, opick == 0u ? 0u : (opick == 1u && !slots.empty()) ? rd32(slots[g_rng() % slots.size()] + 0x30u)
                                                                                        : 0x1300000u + 0x10u * static_cast<uint32_t>(g_rng() % 0x10000u));
            slots.push_back(slot);
            at += 0x200u;
        }
        for (size_t k = slots.size(); k > 1u; --k)
            std::swap(slots[k - 1u], slots[g_rng() % k]);
        setU32(s + 0x190u, slots.empty() ? 0u : slots[0]);
        for (size_t k = 0; k < slots.size(); ++k)
        {
            setU32(slots[k], k + 1u < slots.size() ? slots[k + 1u] : 0u);
            L.at.push_back(slots[k]);
            L.type.push_back(rd32(slots[k] + 4u));
        }
        L.end = at;
    }
    // A row of solids (boxes, a third boards; owners shared now and then) along the segment st..en, appended to the list (a
    // query through several solids: the solids' list fills, a box's id is searched past its first entry, a board's isn't)
    void addSolidsAlong(const float st[3], const float en[3], bool wild)
    {
        SolidsLayout &L = g_solids;
        const uint32_t n = 2u + static_cast<uint32_t>(g_rng() % 3u);
        for (uint32_t k = 0; k < n; ++k)
        {
            const uint32_t slot = L.end, type = (g_rng() % 3u) ? 2u : 1u;
            randomBytes(slot, 0x190u);
            setU32(slot + 4u, type), setU32(slot + 8u, 5u);
            const float t = static_cast<float>(1u + g_rng() % 999u) / 1000.0f;
            float c[3];
            for (int i = 0; i < 3; ++i)
                c[i] = st[i] + (en[i] - st[i]) * t;
            if (type == 2u)
                makeBox(slot, c, wild);
            else
                makeBoard(slot, c, wild);
            setU32(slot + 0x30u, (g_rng() % 3u == 0u && !L.at.empty()) ? rd32(L.at[g_rng() % L.at.size()] + 0x30u)
                                                                        : 0x1300000u + 0x10u * static_cast<uint32_t>(g_rng() % 0x10000u));
            setU32(slot, 0u);
            if (!L.at.empty())
                setU32(L.at.back(), slot);
            L.at.push_back(slot), L.type.push_back(type);
            L.end += 0x200u;
        }
    }
    // what the solids' faces may decline on (active solids of type 1 / 2)
    uint32_t solidsPlants()
    {
        uint32_t plants = 0;
        for (size_t k = 0; k < g_solids.at.size(); ++k)
        {
            const uint32_t at = g_solids.at[k], type = g_solids.type[k];
            if ((rd32(at + 8u) & 1u) == 0u || (type != 1u && type != 2u))
                continue;
            for (uint32_t f = 0; f < (type == 1u ? 1u : 6u); ++f)
                plants |= facePlants(at, type, f);
        }
        return plants;
    }
    // a corner of an active solid on the segment st..en (the hit then lands on it: 0x1361A0's normalize of v - p)
    bool pointOnLine(const float st[3], const double d[3], double dd, const float p[3])
    {
        double c[3], cc = 0.0, t = 0.0;
        for (int i = 0; i < 3; ++i)
        {
            c[i] = static_cast<double>(p[i]) - st[i];
            t += c[i] * d[i], cc += c[i] * c[i];
        }
        if (!std::isfinite(cc + dd))
            return false;
        const double off = dd > 0.0 ? cc - t * t / dd : cc; // squared distance to the line
        return off <= 1.0e-10 * (cc + 1.0);
    }
    uint32_t cornersOnSegment(const float st[3], const float en[3])
    {
        double d[3], dd = 0.0;
        for (int i = 0; i < 3; ++i)
            d[i] = static_cast<double>(en[i]) - st[i], dd += d[i] * d[i];
        for (size_t k = 0; k < g_solids.at.size(); ++k)
        {
            const uint32_t at = g_solids.at[k], type = g_solids.type[k];
            if ((rd32(at + 8u) & 1u) == 0u || (type != 1u && type != 2u))
                continue;
            for (uint32_t j = 0; j < (type == 1u ? 4u : 8u); ++j)
            {
                double c[3], cc = 0.0, t = 0.0;
                for (int i = 0; i < 3; ++i)
                {
                    c[i] = static_cast<double>(rdF((type == 1u ? at + 0xC0u : at + 0x110u) + 16u * j + 4u * static_cast<uint32_t>(i))) - st[i];
                    t += c[i] * d[i], cc += c[i] * c[i];
                }
                if (!std::isfinite(cc + dd))
                    continue;
                const double off = dd > 0.0 ? cc - t * t / dd : cc; // squared distance to the line
                if (off <= 1.0e-10 * (cc + 1.0))
                    return kPlantAtVertex;
            }
        }
        return 0u;
    }
    // what the polygons a query box lo..hi reaches may decline on (polygonPlants over the cells it covers)
    uint32_t cellsPlants(uint32_t s, const float lo[3], const float hi[3], const float st[3], const float en[3])
    {
        double d[3], dd = 0.0;
        for (int i = 0; i < 3; ++i)
            d[i] = static_cast<double>(en[i]) - st[i], dd += d[i] * d[i];
        const GridRoom &g = g_room;
        int64_t a[3], b[3];
        const uint32_t num[3] = {g.nx, g.ny, g.nz};
        auto everyPolygon = [&]() { // no estimate of the cells (C4 chat): the whole room's
            uint32_t plants = 0;
            for (uint32_t k = 0; k < g.nPoly; ++k)
                plants |= polygonPlants(k);
            return plants | kPlantAtVertex;
        };
        for (uint32_t i = 0; i < 3u; ++i)
        {
            const float m0 = rdF(s + 0x30u + 4u * i), cell = rdF(s + 0x50u + 4u * i);
            if (!std::isfinite(m0) || !std::isfinite(cell) || !(std::fabs(cell) > 1.0e-6f) || num[i] == 0u)
                return everyPolygon();
            double qa = std::floor((static_cast<double>(lo[i]) - m0) / cell), qb = std::floor((static_cast<double>(hi[i]) - m0) / cell);
            if (qa > qb)
                std::swap(qa, qb);
            a[i] = static_cast<int64_t>(std::max(0.0, std::min(qa - 1.0, static_cast<double>(num[i]) - 1.0)));
            b[i] = static_cast<int64_t>(std::max(0.0, std::min(qb + 1.0, static_cast<double>(num[i]) - 1.0)));
        }
        if ((b[0] - a[0] + 1) * (b[1] - a[1] + 1) * (b[2] - a[2] + 1) > 8192)
            return everyPolygon();
        uint32_t plants = 0;
        for (int64_t x = a[0]; x <= b[0]; ++x)
            for (int64_t y = a[1]; y <= b[1]; ++y)
                for (int64_t z = a[2]; z <= b[2]; ++z)
                {
                    const uint32_t cell = g.cells + 8u * static_cast<uint32_t>((x * g.ny + y) * g.nz + z);
                    const uint32_t start = rd32(cell);
                    if (start == 0xFFFFFFFFu)
                        continue;
                    const uint32_t n = g_ramA[cell + 4u] + g_ramA[cell + 5u] + g_ramA[cell + 6u];
                    for (uint32_t k = 0; k < n; ++k)
                    {
                        const uint32_t id = rd16(g.ids + 2u * (start + k));
                        if (id >= g.nPoly)
                            continue;
                        plants |= polygonPlants(id);
                        float v[4][3]; // a vertex on the segment's line: the hit can land on it (a normalize of v - p)
                        uint32_t corners;
                        gridPolygon(id, v, corners);
                        for (uint32_t j = 0; j < corners; ++j)
                            if (pointOnLine(st, d, dd, v[j]))
                                plants |= kPlantAtVertex;
                    }
                }
        return plants;
    }
    // A segment for the query: at a solid's face (its table's corners, the normal (c1 - c0) x (c3 - c0)), at a polygon of
    // the room (0x12ED60), or anywhere in the room
    float g_segTarget[3] = {}; // solidsSegment's target point (on a face, a polygon or in the room)
    void solidsSegment(uint32_t s, bool polygonsToo, float st[3], float en[3])
    {
        const GridRoom &g = g_room;
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
        float v[4][3], t[3], n[3] = {0.0f, 1.0f, 0.0f};
        if (pick < (polygonsToo ? 4u : 7u) && !g_solids.at.empty())
        {
            const size_t k = g_rng() % g_solids.at.size();
            const uint32_t type = g_solids.type[k] == 1u ? 1u : 2u;
            const uint32_t f = type == 1u ? 0u : static_cast<uint32_t>(g_rng() % 6u);
            solidFaceCorners(g_solids.at[k], type, f, v);
            double e1[3], e3[3];
            for (int i = 0; i < 3; ++i)
                e1[i] = static_cast<double>(v[1][i]) - v[0][i], e3[i] = static_cast<double>(v[3][i]) - v[0][i];
            double m[3] = {e1[1] * e3[2] - e1[2] * e3[1], e1[2] * e3[0] - e1[0] * e3[2], e1[0] * e3[1] - e1[1] * e3[0]};
            const double l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            if (std::isfinite(l) && l > 1e-12)
                for (int i = 0; i < 3; ++i)
                    n[i] = static_cast<float>(m[i] / l);
            gridTarget(v, 4u, t);
        }
        else if (pick < 7u && polygonsToo && g.nPoly)
        {
            const uint32_t k = static_cast<uint32_t>(g_rng() % g.nPoly);
            uint32_t corners;
            gridPolygon(k, v, corners);
            gridTarget(v, corners, t);
            const uint32_t nb = g.normals + 12u * rd16(g.polys + 0x14u * k + 8u);
            float nn[3];
            for (uint32_t i = 0; i < 3u; ++i)
                nn[i] = rdF(nb + 4u * i);
            const float l = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
            if (std::isfinite(l) && l > 1.0e-6f)
                for (int i = 0; i < 3; ++i)
                    n[i] = nn[i] / l;
        }
        else
            roomPoint(s, t);
        for (const float x : t)
            if (!std::isfinite(x) || std::fabs(x) > 1.0e6f)
            {
                roomPoint(s, t);
                break;
            }
        std::memcpy(g_segTarget, t, sizeof(t)); // C4's overlap hits aim at it (no draw)
        gridSegment(t, n, st, en);
    }

    // ---- rung 4 collision, C4: ChkLine (claude/rung4-collision-map.md "C4") -----------------------------------------
    // setupSolids' query room with the scroll moved to D_005CAE50 (ChkLine's own, 16-aligned), ChkLine's arguments (the
    // caller's stack: +0 outCount, +8 / +0x10 / +0x18 the solids' outputs, byte +0x20 stepped) and, stepped, the
    // schedule's edges (chkSegment): zero-length lines and lengths whose squares underflow, lengths at and around each
    // segment count's boundary (8 / len clamped at 1: one segment up to 8 m), hits in the 1% overlap of two segments (and
    // at a segment's end / the next one's start), room-scale lines, and rarely the native's bound (kMaxSegments segments:
    // compared; one more: declined) on a line that misses the grid. A stepped line the original would not end (len
    // past ~1e8, or wild) is not set up: the byte goes to 0.
    constexpr uint32_t kPlantSegments = 8192u; // a stepped line past kMaxSegments segments (the native's bound)
    constexpr uint32_t kChkLineAt = 0x131E10u;
    bool g_chkStepped = false;
    namespace chk
    {
        namespace coll = kamite::native::collision;
        using kamite::native::Vec4;
        Vec4 vec3(const float v[3], float w = 1.0f)
        {
            return kamite::native::bitsOf(kamite::native::floatBits(v[0]), kamite::native::floatBits(v[1]),
                                          kamite::native::floatBits(v[2]), kamite::native::floatBits(w));
        }
        // the length capVu0Length gets for the line st..en (vsub.xyz, the squares, VSQRT); -1 when its check declines
        float length(Vec4 st, Vec4 en)
        {
            const Vec4 d = coll::subXyz(en, st);
            if (!kamite::native::libvu0::finiteXyz(d))
                return -1.0f;
            return kamite::native::lane<0>(kamite::native::libvu0::length(kamite::native::bitsOf(0u, 0u, 0u, 0x3F800000u), d, 0).vf4);
        }
        // the segments a stepped line of length len runs when it misses throughout (0: none; capped at limit + 1)
        uint64_t segments(float len, uint64_t limit = coll::kMaxSegments + 1u)
        {
            if (!(len >= 0.0f) || coll::equal(len, 0.0f))
                return 0u;
            coll::Exact x;
            float step;
            if (!coll::chkLineStep(x, len, step) || !x.ok)
                return 0u;
            float f22 = 0.0f, f20 = step;
            uint64_t n = 1u;
            while (n <= limit && coll::chkLineNext(x, step, f22, f20))
                ++n;
            return n;
        }
        // segment k's start / end along the line (f22_k, f20_k), for a line of length len
        bool segmentAt(float len, uint32_t k, float &f22, float &f20)
        {
            coll::Exact x;
            float step;
            if (!coll::chkLineStep(x, len, step))
                return false;
            f22 = 0.0f, f20 = step;
            for (uint32_t j = 0; j < k; ++j)
                if (!coll::chkLineNext(x, step, f22, f20))
                    return false;
            return true;
        }
        void along(const float st[3], const float u[3], float l, float en[3])
        {
            for (int i = 0; i < 3; ++i)
                en[i] = st[i] + u[i] * l;
        }
        // the smallest length l (by its bits, in lo..hi) whose line st + u l runs more than n segments
        float boundary(const float st[3], const float u[3], uint64_t n, float lo, float hi)
        {
            uint32_t a = kamite::native::floatBits(lo), b = kamite::native::floatBits(hi);
            auto more = [&](uint32_t bits) {
                float en[3];
                along(st, u, kamite::native::bitsFloat(bits), en);
                return segments(length(vec3(st), vec3(en)), n + 1u) > n;
            };
            if (!more(b))
                return hi;
            while (a + 1u < b)
            {
                const uint32_t m = a + (b - a) / 2u;
                (more(m) ? b : a) = m;
            }
            return kamite::native::bitsFloat(b);
        }
        bool unit(const float from[3], const float to[3], float u[3])
        {
            double d[3], l = 0.0;
            for (int i = 0; i < 3; ++i)
                d[i] = static_cast<double>(to[i]) - from[i], l += d[i] * d[i];
            l = std::sqrt(l);
            if (!std::isfinite(l) || l < 1.0e-3)
                return false;
            for (int i = 0; i < 3; ++i)
                u[i] = static_cast<float>(d[i] / l);
            return true;
        }
    }
    // the scroll to D_005CAE50 (the tables stay where setupGrid put them); its old place garbage
    void chkScroll()
    {
        const uint32_t from = g_room.scroll;
        setBytes(kamite::native::collision::kChkLineScroll, g_ramA + from, 0x1A0u);
        randomBytes(from, 0x1A0u);
        g_room.scroll = kamite::native::collision::kChkLineScroll;
    }
    // ChkLine's line st..en for a stepped call: the schedule's edges (the comment above); `standard`: no bound setups
    void chkSegment(uint32_t s, float st[3], float en[3], bool standard)
    {
        const uint32_t pick = static_cast<uint32_t>(g_rng() % 16u);
        float u[3];
        if (!chk::unit(st, en, u))
            unitVec(u);
        if (g_rng() % 4u == 0u) // along an axis
        {
            const int a = static_cast<int>(g_rng() % 3u);
            u[0] = u[1] = u[2] = 0.0f, u[a] = (g_rng() % 2u) ? 1.0f : -1.0f;
        }
        if (pick == 0u) // zero length
            std::memcpy(en, st, 12);
        else if (pick == 1u) // a length whose squares underflow (len 0, d not)
        {
            const int k = static_cast<int>(g_rng() % 3u);
            st[k] = 0.0f, std::memcpy(en, st, 12);
            en[k] = static_cast<float>(1u + g_rng() % 9u) * ((g_rng() % 2u) ? 1.0e-21f : -1.0e-20f);
        }
        else if (pick <= 6u) // at and around a segment count's boundary (1 -> 2 is the cap: len 8)
        {
            const uint64_t n = pick == 2u ? 1u : pick == 3u ? 2u : pick == 4u ? 3u : 4u + g_rng() % 40u;
            float l = chk::boundary(st, u, n, 1.0e-3f, 2.0e3f);
            if (n == 1u && g_rng() % 3u == 0u)
                l = 8.0f;
            const int ulps = static_cast<int>(g_rng() % 9u) - 4;
            l = kamite::native::bitsFloat(static_cast<uint32_t>(static_cast<int64_t>(kamite::native::floatBits(l)) + ulps));
            chk::along(st, u, l, en);
        }
        else if (pick <= 10u) // a hit in segment j's overlap with j + 1 (or at j's end / j + 1's start): back from the target
        {
            float v[3];
            if (!chk::unit(st, g_segTarget, v))
                return;
            const uint32_t j = static_cast<uint32_t>(g_rng() % 6u);
            const float l = 7.92f * static_cast<float>(j) + 9.0f + static_cast<float>(g_rng() % 4000u) / 100.0f;
            float f22 = 0.0f, f20 = 0.0f, g22 = 0.0f, g20 = 0.0f;
            if (!chk::segmentAt(l, j, f22, f20) || !chk::segmentAt(l, j + 1u, g22, g20))
                return;
            const uint32_t where = static_cast<uint32_t>(g_rng() % 4u);
            const float tt = where == 0u ? f20 : where == 1u ? g22 : g22 + (f20 - g22) * static_cast<float>(g_rng() % 1001u) / 1000.0f;
            for (int i = 0; i < 3; ++i)
                st[i] = g_segTarget[i] - v[i] * (l * tt);
            chk::along(st, v, l, en);
        }
        else if (pick == 11u) // room scale (up to 400 m)
        {
            const float k = static_cast<float>(2u + g_rng() % 60u);
            float d2 = 0.0f;
            for (int i = 0; i < 3; ++i)
                d2 += (en[i] - st[i]) * (en[i] - st[i]);
            if (std::isfinite(d2) && d2 * k * k < 160000.0f)
                for (int i = 0; i < 3; ++i)
                    en[i] = st[i] + (en[i] - st[i]) * k;
        }
        else if (pick == 12u && !standard && g_rng() % 32u == 0u) // the native's bound, on a line that misses the grid
        {
            float hi[3];
            for (uint32_t i = 0; i < 3u; ++i)
                hi[i] = rdF(s + 0x40u + 4u * i);
            for (int i = 0; i < 3; ++i)
                st[i] = (std::isfinite(hi[i]) && std::fabs(hi[i]) < 1.0e5f ? hi[i] : 0.0f) + 50.0f + static_cast<float>(g_rng() % 100u);
            const float up[3] = {0.57735f, 0.57735f, 0.57735f};
            const uint64_t n = kamite::native::collision::kMaxSegments - ((g_rng() % 2u) ? 1u : 0u);
            chk::along(st, up, chk::boundary(st, up, n, 1.0e3f, 1.0e5f), en);
        }
    }

    uint32_t g_solidsImageAt = 0; // setupSolids: where the room's image starts (the scroll's place before chkScroll)
    // ChkLine's registers and the caller's stack from setupSolids' query (0x12ED60's arguments): start a0, end a1,
    // outPoint a2, outNormal a3, mask t0, exclude t1, hits t2, capacity t3; sp +0 outCount, +8 / +0x10 / +0x18 the
    // solids' outputs, byte +0x20 stepped
    void chkLineCall(Call &call, uint32_t s, uint32_t seg, uint32_t sp, uint32_t spRaw, bool standard, uint32_t a1, uint32_t a2,
                     uint32_t outPoint, uint32_t outNormal, uint32_t mask, uint32_t exclude, uint32_t hits, uint32_t outCount,
                     uint32_t sList, uint32_t sCap, uint32_t sCount, uint32_t stepByte, uint32_t apick)
    {
        R5900Context &ctx = call.ctx;
        // an output over what ChkLine re-reads per segment: the caller's words, start (0x130700's *count = 0 per query)
        if (!standard && g_rng() % (stepByte ? 4u : 12u) == 0u)
        {
            const uint32_t k = static_cast<uint32_t>(g_rng() % 3u);
            if (k == 0u) // mostly the list's slot: a later segment's solid hit then has no list
                sCount = sp + 8u * ((g_rng() % 2u) ? 1u : static_cast<uint32_t>(g_rng() % 4u));
            else if (k == 1u)
                sCount = (a1 & ~3u) + 4u * static_cast<uint32_t>(g_rng() % 3u);
            else
                outCount = sp + 8u * static_cast<uint32_t>(g_rng() % 4u);
            if (k != 1u) // a count written over a pointer's slot: the next segment's pointer (1, 2, ...: misaligned)
                g_collPlants |= kPlantPointer;
        }
        randomBytes(sp, 0x28u);
        setU32(sp, outCount ? (outCount | seg) : 0u);
        setU32(sp + 8u, sList ? (sList | seg) : 0u), setU32(sp + 0x10u, sCap), setU32(sp + 0x18u, sCount ? (sCount | seg) : 0u);
        if (g_rng() % 40u == 0u) // the scroll's data word 0: nothing
            setU32(s, 0u);
        // stepped, a start / end planted in the window goes below ChkLine's own frame (and the thunk's): the prologue's
        // saves there would give the original a garbage length, a line that never ends
        if (stepByte)
            for (uint32_t *a : {&a1, &a2})
                if (((*a & 0x1FFFFFFu) & ~0xFu) - (sp - 0x190u) < 0x190u)
                    *a = (sp - 0x190u - 0x10u - 0x10u * static_cast<uint32_t>(g_rng() % 0x3Cu)) | (*a & 0xCu);
        if (stepByte) // the original must end: its length from the quadwords it reads, else the line goes whole
        {
            float qs[3], qe[3];
            for (uint32_t i = 0; i < 3u; ++i)
                qs[i] = rdF((a1 & ~0xFu) + 4u * i), qe[i] = rdF((a2 & ~0xFu) + 4u * i);
            const float len = chk::length(chk::vec3(qs), chk::vec3(qe));
            const uint64_t n = len >= 0.0f && len < 1.0e7f ? chk::segments(len) : ~uint64_t{0};
            if (n > kamite::native::collision::kMaxSegments + 1u && call.dueAt == 0) // a checkpoint that comes due ends it
                stepByte = 0u;
            else if (n > kamite::native::collision::kMaxSegments)
                g_collPlants |= len >= 0.0f ? kPlantSegments : kPlantWild;
        }
        g_ramA[sp + 0x20u] = g_ramB[sp + 0x20u] = static_cast<uint8_t>(stepByte);
        g_chkStepped = stepByte != 0u;
        const uint32_t pa = stepByte ? (a1 & ~0xFu) : a1, pe = stepByte ? (a2 & ~0xFu) : a2; // what the original reads
        setGpr(ctx, 4, a1 | seg), setGpr(ctx, 5, a2 | seg);
        setGpr(ctx, 6, outPoint ? (outPoint | seg) : 0u);
        setGpr(ctx, 7, outNormal == spRaw - 0x250u ? outNormal : outNormal ? (outNormal | seg) : 0u);
        setGpr(ctx, 8, mask), setGpr(ctx, 9, exclude), setGpr(ctx, 10, hits ? (hits | seg) : 0u);
        setGpr(ctx, 11, static_cast<uint32_t>(g_rng() % 9u)); // capacity (t3: its low word)
        if (!standard && apick == 0u && g_rng() % 2u) // the 64-bit guard compare: start as +0xE0 with other upper bits
        {
            const int64_t wide = static_cast<int64_t>(static_cast<int32_t>(a1 | seg)) ^ (int64_t{1} << 40);
            std::memcpy(&ctx.r[4], &wide, 8);
        }
        // the polygons and solids the line reaches (its box's cells), as the probe's ledger has them; a start / end word
        // past 2^61 (a segment of solidsSegment's can be: a normal it normalized under FTZ) is a wild input
        float lo[3], hi[3], ps[3], pq[3];
        for (uint32_t i = 0; i < 3u; ++i)
        {
            ps[i] = rdF(pa + 4u * i), pq[i] = rdF(pe + 4u * i);
            lo[i] = std::min(ps[i], pq[i]), hi[i] = std::max(ps[i], pq[i]);
            if (wildBits(rd32(pa + 4u * i)) || wildBits(rd32(pe + 4u * i)))
                g_collPlants |= kPlantWild;
        }
        if (std::isfinite(lo[0] + lo[1] + lo[2] + hi[0] + hi[1] + hi[2]))
            g_collPlants |= cellsPlants(s, lo, hi, ps, pq) | cornersOnSegment(ps, pq);
        // stepped, a start the queries write (on the scroll's words, or an output over it) moves the line from segment to
        // segment: anywhere in the room, so the ledger takes the whole room's polygons and any corner or vertex
        auto over = [&](uint32_t at, uint32_t size) { return at != 0u && ((at & 0x1FFFFFFu) + size > pa) && ((at & 0x1FFFFFFu) < pa + 16u); };
        if (stepByte && (((pa & 0x1FFFFFFu) - s < 0x1A0u) || over(sCount, 4u) || over(outCount, 4u) || over(outPoint, 12u) ||
                         over(outNormal, 12u) || over(hits, 4u) || over(sList, 32u)))
        {
            for (uint32_t k = 0; k < g_room.nPoly; ++k)
                g_collPlants |= polygonPlants(k);
            g_collPlants |= solidsPlants() | kPlantAtVertex;
        }
    }
    void setupSolids(const NativeFunction &fn, Call &call, bool wild, uint32_t base, uint32_t seg, bool standard = false)
    {
        const bool chkLine = fn.address == kChkLineAt; // C4: ChkLine on this setup (its draws only under chkLine)
        if (!isCollisionC3(fn.address) && !chkLine)
            return;
        R5900Context &ctx = call.ctx;
        g_collPlants = 0;
        if (g_rng() % 4u) // guest calls / loops are checkpoints: most runs to the end
            call.dueAt = 0;
        const bool query = fn.address == 0x12ED60u || chkLine;
        uint32_t w3;
        std::memcpy(&w3, reinterpret_cast<const uint8_t *>(&ctx.vu0_vf[0]) + 12, 4);
        const uint32_t pick = standard ? 15u : static_cast<uint32_t>(g_rng() % (query ? 32u : 16u)); // the plants: 0-12
        const uint32_t window = chkLine ? 0x550u : query ? 0x3D0u : 0x2F0u;
        gridRoom(wild, standard);
        g_solidsImageAt = g_room.scroll & ~0xFu; // the vectors' image starts here (C4: the tables' area)
        if (chkLine)
            chkScroll();
        g_collPlants = (w3 != 0x3F800000u ? static_cast<uint32_t>(kPlantVf0) : 0u) | (g_collPlants & kPlantDivide);
        const GridRoom &g = g_room;
        const uint32_t s = g.scroll;
        if ((s & 0xFu) != 0u) // the scroll only word-aligned: lqc2 reads the quadword below (w lanes as xyz)
            g_collPlants |= kPlantPointer;
        solidTables();
        placeSolids(s, ((g.ids + 2u * g.nIds + 0x3Fu) & ~0xFu) + 0x40u, wild, standard);
        g_collPlants |= solidsPlants();
        // the outputs' and arguments' block: the base block, or (the vectors' layout) right after the solids, with the
        // stack 0x400 past it (the frames' window clear of everything read)
        const uint32_t out = standard ? g_solids.end + 0x40u : base;
        uint32_t sp;
        if (standard)
        {
            sp = ((out + 0x400u + window + 0xFu) & ~0xFu);
            setGpr(ctx, 29, sp);
        }
        else
        {
            std::memcpy(&sp, &ctx.r[29], 4);
            sp &= 0x1FFFFFFu;
        }
        auto inFrame = [&](uint32_t at) { return (sp - 0x10u - 0x10u * static_cast<uint32_t>(g_rng() % (window / 0x10u))) | (at & 0xCu); };
        // an output in the window below the live frames (0x130700's own 0x160; 0x12ED60's 0xE0 and its callees' 0x160): the
        // original's write there must not hit a frame word it reads back (its loop variables, pointers, saved registers)
        const uint32_t live = chkLine ? 0x180u + 0xE0u + 0x160u : query ? 0xE0u + 0x160u : 0x160u;
        auto inDeepFrame = [&]() { return sp - live - 0x10u - 0x10u * static_cast<uint32_t>(g_rng() % ((window - live) / 0x10u)); };
        float st[3], en[3];
        solidsSegment(s, query, st, en);
        if (g.real && g_rng() % 8u == 0u) // the case's own last query
            for (uint32_t i = 0; i < 3u; ++i)
                st[i] = rdF(s + 0xB0u + 4u * i), en[i] = rdF(s + 0xC0u + 4u * i);
        uint32_t stepByte = 0u;
        if (chkLine)
        {
            stepByte = (g_rng() % 2u) ? 0u : (g_rng() % 4u) ? 1u : static_cast<uint32_t>(1u + g_rng() % 255u);
            if (stepByte || g_rng() % 4u == 0u)
                chkSegment(s, st, en, standard);
        }
        if (!standard && g_rng() % 5u == 0u && std::isfinite(st[0] + st[1] + st[2] + en[0] + en[1] + en[2]))
        {
            const bool none = g_solids.at.empty();
            addSolidsAlong(st, en, wild);
            if (none)
                setU32(s + 0x190u, g_solids.at[0]);
            g_collPlants |= solidsPlants();
        }
        g_collPlants |= cornersOnSegment(st, en);
        // the solids' outputs: a list (prefilled with some of the solids' ids), its capacity, the count (0 at entry)
        const uint32_t list = out + 0x300u + 4u * static_cast<uint32_t>(g_rng() % 4u);
        for (uint32_t k = 0; k < 8u; ++k)
            setU32(list + 4u * k, (!g_solids.at.empty() && g_rng() % 3u == 0u) ? rd32(g_solids.at[g_rng() % g_solids.at.size()] + 0x30u)
                                                                                : static_cast<uint32_t>(g_rng()));
        const uint32_t lpick = static_cast<uint32_t>(g_rng() % 10u);
        uint32_t sList = lpick == 0u ? 0u : list, sCap = static_cast<uint32_t>(g_rng() % 7u),
                 sCount = lpick == 1u ? 0u : out + 0x3C0u + 4u * static_cast<uint32_t>(g_rng() % 4u);
        if (lpick == 2u) // the count inside the list (then a small capacity: a count overwritten by an id stops there)
            sCount = list + 4u * static_cast<uint32_t>(g_rng() % 3u);
        else if (g_rng() % 30u == 0u)
            sCap = 0xFFFFFFFFu;
        setU32(out + 0x3C0u, static_cast<uint32_t>(g_rng())), setU32(out + 0x3C4u, static_cast<uint32_t>(g_rng()));
        setU32(out + 0x3C8u, static_cast<uint32_t>(g_rng())), setU32(out + 0x3CCu, static_cast<uint32_t>(g_rng()));
        if (pick == 3u)
            sList += 2u, g_collPlants |= kPlantPointer;
        else if (pick == 4u && sCount)
            sCount += 2u, g_collPlants |= kPlantPointer;
        else if (pick == 5u)
            (g_rng() % 2u ? sList : sCount) = inDeepFrame(), g_collPlants |= kPlantFrame;
        if (!query)
        {
            // func_00130700(scroll, list, capacity, count): 0x12ED60's query state, the query box as 0x12F288 / 0x12F750
            // leave it (the segment's, sorted; now and then another's or one that misses)
            gridQuery(s, st, en, out, sp, wild, standard); // its own plants (the list misaligned / in the frame) included
            const uint32_t bpick = static_cast<uint32_t>(g_rng() % 8u);
            float lo[3], hi[3];
            for (int i = 0; i < 3; ++i)
            {
                lo[i] = std::min(rdF(s + 0xE0u + 4u * i), rdF(s + 0xF0u + 4u * i));
                hi[i] = std::max(rdF(s + 0xE0u + 4u * i), rdF(s + 0xF0u + 4u * i));
                if (!std::isfinite(lo[i]) || !std::isfinite(hi[i]))
                    lo[i] = hi[i] = 0.0f;
                if (bpick == 6u)
                {
                    float p[3];
                    roomPoint(s, p);
                    lo[i] = p[i] - 1.0f, hi[i] = p[i] + 1.0f;
                }
                else if (bpick == 7u)
                    lo[i] = hi[i] = 1.0e5f;
            }
            setVec(s + 0x90u, lo, collW()), setVec(s + 0xA0u, hi, collW());
            setGpr(ctx, 4, s | seg);
            setGpr(ctx, 5, sList ? (sList | seg) : 0u), setGpr(ctx, 6, sCap), setGpr(ctx, 7, sCount ? (sCount | seg) : 0u);
            return;
        }
        // func_0012ED60(scroll, start, end, outPoint, outNormal, mask, exclude, hits, [sp] capacity, outCount, the solids'
        // outputs, stepped)
        uint32_t so = out + 0x100u + 4u * static_cast<uint32_t>(g_rng() % 4u), eo = out + 0x140u + 4u * static_cast<uint32_t>(g_rng() % 4u);
        if (chkLine && stepByte && g_rng() % 4u) // stepped reads start / end by lqc2: aligned, the line is the one aimed at
            so &= ~0xFu, eo &= ~0xFu;
        for (uint32_t i = 0; i < 4u; ++i)
            setU32(so + 4u * i, collW()), setU32(eo + 4u * i, collW());
        for (uint32_t i = 0; i < 3u; ++i)
            setFloat(so + 4u * i, st[i]), setFloat(eo + 4u * i, en[i]);
        if (wild && g_rng() % 6u == 0u)
            setU32((g_rng() % 2u ? so : eo) + 4u * static_cast<uint32_t>(g_rng() % 3u), gameFloat()), g_collPlants |= kPlantWild;
        if (!wild && !standard && g_rng() % 60u == 0u) // far apart: a difference past 2^62
            setFloat(so, 5.0e18f), setFloat(eo, -5.0e18f), g_collPlants |= kPlantFar;
        uint32_t a1 = so, a2 = eo;
        const uint32_t apick = standard ? 9u : static_cast<uint32_t>(g_rng() % 12u);
        if (apick == 0u) // the guards: start already at +0xE0 / end at +0xF0
        {
            for (uint32_t i = 0; i < 3u; ++i)
                setU32(s + 0xE0u + 4u * i, rd32(so + 4u * i));
            a1 = s + 0xE0u;
        }
        else if (apick == 1u)
        {
            for (uint32_t i = 0; i < 3u; ++i)
                setU32(s + 0xF0u + 4u * i, rd32(eo + 4u * i));
            a2 = s + 0xF0u;
        }
        else if (apick == 2u && g.real) // the case's own last query box (+0xB0 / +0xC0)
            a1 = s + 0xB0u, a2 = s + 0xC0u;
        else if (apick == 3u) // over the query words the copies write: their order shows
        {
            static constexpr uint32_t kA[4] = {0xE4u, 0xDCu, 0xB4u, 0xC8u};
            a1 = s + kA[g_rng() % 4u];
        }
        if (pick == 0u)
            ((g_rng() % 2u) ? a1 : a2) += 2u, g_collPlants |= kPlantWordUnaligned;
        else if (pick == 1u)
            ((g_rng() % 2u) ? a1 : a2) = inFrame(0u), g_collPlants |= kPlantFrame;
        // outPoint / outNormal: none, the block, the guards (+0x120 itself; the frame's own buffer sp - 0xD0: not written)
        const uint32_t ppick = standard ? 9u : static_cast<uint32_t>(g_rng() % 10u), npick = standard ? 9u : static_cast<uint32_t>(g_rng() % 10u);
        uint32_t outPoint = ppick < 2u ? 0u : out + 0x180u, outNormal = npick < 2u ? 0u : out + 0x190u;
        if (standard)
            outPoint = out + 0x180u, outNormal = out + 0x190u;
        if (ppick == 2u)
            outPoint = s + 0x120u;
        else if (ppick == 3u)
            outPoint = so; // over start (written last)
        else if (ppick == 4u && g_rng() % 4u == 0u)
            outPoint = s + 0x178u; // over the query's last words: z lands on the hit byte the return re-reads
        uint32_t spRaw;
        std::memcpy(&spRaw, &ctx.r[29], 4);
        if (npick == 2u)
            outNormal = spRaw - (chkLine ? 0x180u : 0u) - 0xD0u; // the frame's own buffer (the same mirror as sp: the guard compares the words)
        else if (npick == 3u && g_rng() % 4u == 0u)
            outNormal = s + 0x17Cu; // its y over the hit byte
        for (uint32_t i = 0; i < 8u; ++i)
            setU32(out + 0x180u + 4u * i, static_cast<uint32_t>(g_rng()));
        if (pick == 6u)
            outPoint = out + 0x1A2u, g_collPlants |= kPlantOutUnaligned;
        else if (pick == 7u)
            outNormal = out + 0x1A6u, g_collPlants |= kPlantOutUnaligned;
        else if (pick == 8u)
            ((g_rng() % 2u) ? outPoint : outNormal) = inDeepFrame() | 0x4u, g_collPlants |= kPlantFrame;
        // the hit list (+0x18C) and its capacity, outCount
        const uint32_t hpick = static_cast<uint32_t>(g_rng() % 8u);
        uint32_t hits = hpick < 2u ? 0u : out + 0x200u + 4u * static_cast<uint32_t>(g_rng() % 8u);
        if (standard)
            hits = out + 0x200u;
        if (pick == 9u)
            hits = out + 0x202u, g_collPlants |= kPlantPointer;
        else if (pick == 10u)
            hits = inDeepFrame(), g_collPlants |= kPlantFrame;
        uint32_t outCount = (!standard && g_rng() % 4u == 0u) ? 0u : out + 0x240u;
        if (!standard && g_rng() % 40u == 0u)
            outCount = s + 0x180u; // the count over the hit byte
        if (pick == 11u)
            outCount = out + 0x242u, g_collPlants |= kPlantPointer;
        else if (pick == 12u)
            outCount = inDeepFrame(), g_collPlants |= kPlantFrame;
        uint32_t mask = 1u + static_cast<uint32_t>(g_rng() % 7u);
        if (g_rng() % 6u == 0u)
            mask |= static_cast<uint32_t>(g_rng()) & ~7u;
        uint32_t exclude = (g_rng() % 3u) ? 0u : (g_rng() % 2u) ? 0x12Cu : static_cast<uint32_t>(g_rng() % 0x400u);
        if (g.nAttr && g_rng() % 10u == 0u)
            exclude = rd32(g.attrs + 16u * static_cast<uint32_t>(g_rng() % g.nAttr) + 4u);
        if (chkLine)
        {
            chkLineCall(call, s, seg, sp, spRaw, standard, a1, a2, outPoint, outNormal, mask, exclude, hits, outCount, sList, sCap,
                        sCount, stepByte, apick);
            return;
        }
        // the stack arguments (the caller's frame at sp: 64-bit slots, the low words read)
        randomBytes(sp, 0x30u);
        setU32(sp, static_cast<uint32_t>(g_rng() % 9u));
        setU32(sp + 8u, outCount ? (outCount | seg) : 0u);
        setU32(sp + 0x10u, sList ? (sList | seg) : 0u), setU32(sp + 0x18u, sCap), setU32(sp + 0x20u, sCount ? (sCount | seg) : 0u);
        g_ramA[sp + 0x28u] = g_ramB[sp + 0x28u] = (g_rng() % 2u) ? 0u : static_cast<uint8_t>(1u + g_rng() % 255u);
        if (g_rng() % 40u == 0u) // the scroll's data word 0: nothing
            setU32(s, 0u);
        setGpr(ctx, 4, s | seg), setGpr(ctx, 5, a1 | seg), setGpr(ctx, 6, a2 | seg);
        setGpr(ctx, 7, outPoint ? (outPoint | seg) : 0u);
        setGpr(ctx, 8, outNormal == spRaw - 0xD0u ? outNormal : outNormal ? (outNormal | seg) : 0u);
        setGpr(ctx, 9, mask), setGpr(ctx, 10, exclude), setGpr(ctx, 11, hits ? (hits | seg) : 0u);
        if (!standard && apick == 0u && g_rng() % 2u) // the 64-bit guard compare: a1 as +0xE0 with other upper bits
        {
            const int64_t wide = static_cast<int64_t>(static_cast<int32_t>(a1 | seg)) ^ (int64_t{1} << 40);
            std::memcpy(&ctx.r[5], &wide, 8);
        }
        // the polygons the query reaches (its box's cells), as the probe's ledger has them
        float lo[3], hi[3], ps[3], pe[3];
        for (uint32_t i = 0; i < 3u; ++i)
        {
            ps[i] = rdF(a1 + 4u * i), pe[i] = rdF(a2 + 4u * i);
            lo[i] = std::min(ps[i], pe[i]), hi[i] = std::max(ps[i], pe[i]);
        }
        if (std::isfinite(lo[0] + lo[1] + lo[2] + hi[0] + hi[1] + hi[2]))
            g_collPlants |= cellsPlants(s, lo, hi, ps, pe) | cornersOnSegment(ps, pe);
    }

    void setupCall(const NativeFunction &fn, Call &call, bool wild)
    {
        randomContext(call.ctx);
        call.ctx.pc = fn.address;
        const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
        uint32_t a0 = base, a1 = base + 0x100u, a2 = base + 0x200u;
        const uint32_t alias = static_cast<uint32_t>(g_rng() % 10u);
        if (alias == 0)
            a0 = a2; // out = B (MulMatrix in place on its right operand)
        else if (alias == 1)
            a0 = a1; // out = A
        else if (alias == 2)
            a0 = a2 + 0x10u; // out overlapping B unequally: the native declines MulMatrix
        // KSEG0 / uncached mirrors of the same RAM, as game pointers may be.
        const uint32_t mirror = static_cast<uint32_t>(g_rng() % 4u);
        const uint32_t seg = mirror == 0 ? 0x80000000u : mirror == 1 ? 0x20000000u : 0u;
        setGpr(call.ctx, 4, a0 | seg);
        setGpr(call.ctx, 5, a1 | seg);
        setGpr(call.ctx, 6, a2 | seg);
        setGpr(call.ctx, 31, 0x00123450u);
        std::memset(g_ramA + base, 0, 0x400);
        fillFloats(g_ramA, base, 256, wild);
        std::memcpy(g_ramB + base, g_ramA + base, 0x400);
        // ecossin's coefficients (the ELF's .data at 0x3C3C90; any values must give the original's bits)
        fillFloats(g_ramA, 0x3C3C90u, 4, false);
        std::memcpy(g_ramB + 0x3C3C90u, g_ramA + 0x3C3C90u, 16);
        call.ctx.f[12] = angle();
        const float x = angle() + 1.5707964f; // ecossin's own input: pi/2 -+ an angle
        std::memcpy(&call.ctx.vu0_vf[6], &x, 4);
        if (g_rng() % 2u)
            std::memset(&call.ctx.r[7], 0, 8); // r7: ecossin's sign choice (else random, mostly non-zero)
        call.dueAt = static_cast<int>(g_rng() % 5u); // 0 = none, else the checkpoint that comes due
        setupBatch1(fn, call, wild, base, seg);
        setupBatch2(fn, call, wild, base, seg);
        setupMotion(fn, call, wild, base, seg);
        setupCollision(fn, call, wild, base, seg);
        setupGrid(fn, call, wild, base, seg);
        setupSolids(fn, call, wild, base, seg);
    }

    // Runs `run` from the call's state on `ram`; returns the context after, the cycles and checkpoint calls.
    struct Outcome
    {
        R5900Context ctx;
        uint64_t charged;
        int checkpointCalls;
    };
    template <class Run>
    Outcome runFrom(const Call &call, Run run)
    {
        Outcome out;
        std::memcpy(static_cast<void *>(&out.ctx), &call.ctx, sizeof(R5900Context));
        g_checkpointCalls = 0;
        g_dueAt = call.dueAt;
        g_charged = 0;
        run(&out.ctx);
        out.charged = g_charged;
        out.checkpointCalls = g_checkpointCalls;
        return out;
    }

    bool ramEqual(const uint8_t *a, const uint8_t *b)
    {
        for (const Region &r : kRegions)
            if (std::memcmp(a + r.begin, b + r.begin, r.size) != 0)
                return false;
        return true;
    }
    void copyRam(uint8_t *to, const uint8_t *from)
    {
        for (const Region &r : kRegions)
            std::memcpy(to + r.begin, from + r.begin, r.size);
    }
    void saveRam(std::vector<uint8_t> &out, const uint8_t *from)
    {
        out.resize(kUsed);
        size_t at = 0;
        for (const Region &r : kRegions)
            std::memcpy(out.data() + at, from + r.begin, r.size), at += r.size;
    }
    bool sameAsSaved(const std::vector<uint8_t> &saved, const uint8_t *ram)
    {
        size_t at = 0;
        for (const Region &r : kRegions)
        {
            if (std::memcmp(saved.data() + at, ram + r.begin, r.size) != 0)
                return false;
            at += r.size;
        }
        return true;
    }

    bool sameOutcome(const Outcome &a, const Outcome &b)
    {
        return std::memcmp(&a.ctx, &b.ctx, sizeof(R5900Context)) == 0 && a.charged == b.charged &&
               a.checkpointCalls == b.checkpointCalls && ramEqual(g_ramA, g_ramB);
    }

    // K's answer 2 (the relaxed bar): a kRenderPath native is held to what lasts (lastingContextByte, the RAM outside
    // the call's dead stack, the cycles); kChargeAtEnd ones charge fewer, larger checkpoints (their count isn't compared).
    bool sameOutcomeFor(const NativeFunction &fn, const Call &call, const Outcome &a, const Outcome &b)
    {
        if (fn.flags == 0u)
            return sameOutcome(a, b);
        if (a.charged != b.charged)
            return false;
        if (!(fn.flags & NativeFunction::kChargeAtEnd) && a.checkpointCalls != b.checkpointCalls)
            return false;
        const bool renderPath = (fn.flags & NativeFunction::kRenderPath) != 0u;
        const auto *x = reinterpret_cast<const uint8_t *>(&a.ctx), *y = reinterpret_cast<const uint8_t *>(&b.ctx);
        for (size_t at = 0; at < sizeof(R5900Context); ++at)
            if (x[at] != y[at] && (!renderPath || kamite::native::lastingContextByte(fn, at)))
                return false;
        for (const Region &r : kRegions)
            for (uint32_t i = 0; i < r.size; ++i)
                if (g_ramA[r.begin + i] != g_ramB[r.begin + i] &&
                    (!renderPath || !kamite::native::deadStackByte(fn, call.ctx, r.begin + i)))
                    return false;
        return true;
    }

    void resetRam()
    {
        for (const Region &r : kRegions)
            std::memset(g_ramA + r.begin, 0, r.size), std::memset(g_ramB + r.begin, 0, r.size);
    }

    // KM_DIFF=1: where the first mismatches differ (context words by field, RAM words).
    // (a kRenderPath native: only what its comparison looks at)
    const NativeFunction *g_diffFn = nullptr;
    const Call *g_diffCall = nullptr;
    bool diffCounts(size_t ctxAt, int64_t ramAt)
    {
        if (!g_diffFn || !(g_diffFn->flags & NativeFunction::kRenderPath))
            return true;
        if (ramAt >= 0)
            return !kamite::native::deadStackByte(*g_diffFn, g_diffCall->ctx, static_cast<uint32_t>(ramAt));
        for (size_t k = ctxAt; k < ctxAt + 4; ++k)
            if (kamite::native::lastingContextByte(*g_diffFn, k))
                return true;
        return false;
    }
    void printDiff(const Outcome &a, const Outcome &b)
    {
        const auto *x = reinterpret_cast<const uint8_t *>(&a.ctx), *y = reinterpret_cast<const uint8_t *>(&b.ctx);
        for (size_t at = 0; at < sizeof(R5900Context); at += 4)
            if (std::memcmp(x + at, y + at, 4) != 0 && diffCounts(at, -1))
            {
                uint32_t u, v;
                std::memcpy(&u, x + at, 4), std::memcpy(&v, y + at, 4);
                const char *what = "?";
                size_t base = 0;
                if (at >= offsetof(R5900Context, r) && at < offsetof(R5900Context, r) + sizeof(a.ctx.r))
                    what = "r", base = offsetof(R5900Context, r);
                else if (at >= offsetof(R5900Context, vu0_vf) && at < offsetof(R5900Context, vu0_vf) + sizeof(a.ctx.vu0_vf))
                    what = "vf", base = offsetof(R5900Context, vu0_vf);
                else if (at >= offsetof(R5900Context, f) && at < offsetof(R5900Context, f) + sizeof(a.ctx.f))
                    what = "f", base = offsetof(R5900Context, f);
                std::printf("    ctx +0x%zX (%s %zu.%zu): recompiled %08X native %08X\n", at, what,
                            (at - base) / (std::strcmp(what, "f") == 0 ? 4 : 16), ((at - base) % 16) / 4, u, v);
            }
        if (a.charged != b.charged || a.checkpointCalls != b.checkpointCalls)
            std::printf("    cycles %llu / %llu, checkpoints %d / %d\n", (unsigned long long)a.charged,
                        (unsigned long long)b.charged, a.checkpointCalls, b.checkpointCalls);
        for (const Region &r : kRegions)
            for (uint32_t i = 0; i < r.size; i += 4)
                if (std::memcmp(g_ramA + r.begin + i, g_ramB + r.begin + i, 4) != 0 && diffCounts(0, r.begin + i))
                {
                    uint32_t u, v;
                    std::memcpy(&u, g_ramA + r.begin + i, 4), std::memcpy(&v, g_ramB + r.begin + i, 4);
                    std::printf("    ram %08X: recompiled %08X native %08X\n", r.begin + i, u, v);
                }
    }

    // ---- 1 + 2: natives against the recompiled functions; footprints ---------------------------------------------
    void checkNative(const NativeFunction &fn, Recompiled recompiled, int calls)
    {
        int ran = 0, declined = 0, declinedOrdinary = 0, early = 0, interrupted = 0;
        std::vector<uint8_t> before;
        for (int i = 0; i < calls; ++i)
        {
            Call call;
            const bool wild = (i % 4) == 3;
            setupCall(fn, call, wild);
            saveRam(before, g_ramA);
            // A recorded footprint: the native's shadow run on C, filled from B (still the input), records it; its
            // outcome must be the real run's (checked below).
            kamite::native::Recording rec;
            Outcome recorded{};
            bool recordedRan = false;
            if (!fn.footprint)
            {
                recorded = runFrom(call, [&](R5900Context *ctx) {
                    kamite::native::ShadowEnv env{g_ramC};
                    rec.reset(g_ramB, fn.maxBytes, fn.maxRanges);
                    env.record = &rec;
                    env.dueAt = call.dueAt;
                    recordedRan = kamite::native::runNative(fn, fn.runShadow, env, ctx);
                });
            }
            const Outcome original = runFrom(call, [&](R5900Context *ctx) { recompiled(g_ramA, ctx, g_rt); });
            bool accepted = false;
            g_eventFired = false;
            const Outcome native = runFrom(call, [&](R5900Context *ctx) {
                kamite::native::RealEnv env{g_ramB, g_rt};
                accepted = kamite::native::runNative(fn, fn.runReal, env, ctx);
            });
            // footprint: everything the original changed is declared (a recorded one: every range it recorded)
            kamite::native::Footprint fp;
            std::vector<kamite::native::Footprint::Range> ranges;
            if (fn.footprint)
            {
                fn.footprint(&call.ctx, fp);
                ranges.assign(fp.ranges, fp.ranges + fp.count);
            }
            else
                ranges = rec.ranges;
            size_t savedAt = 0;
            for (const Region &region : kRegions)
            {
                if (!fn.footprint && !accepted) // a declined recorded call recorded nothing
                    break;
                for (uint32_t i = 0; i < region.size; ++i, ++savedAt)
                {
                    const uint32_t at = region.begin + i;
                    if (g_ramA[at] == before[savedAt])
                        continue;
                    if ((fn.flags & NativeFunction::kRenderPath) && kamite::native::deadStackByte(fn, call.ctx, at))
                        continue; // the dead stack: the original's frames, not compared

                    bool inside = false;
                    for (const auto &range : ranges)
                        inside |= at - (range.address & PS2_RAM_MASK) < range.size;
                    if (!inside)
                    {
                        fail("the original wrote outside the footprint");
                        break;
                    }
                }
            }
            if (!fn.footprint)
            {
                // the recording run agrees with the real run: same decision, context, and bytes where it recorded
                if (recordedRan != accepted && !(g_eventFired && recordedRan))
                    fail("the recorded run decided otherwise than the real run");
                else if (g_eventFired && !accepted)
                    ++g_eventDeclines;
                else if (accepted)
                {
                    if (std::memcmp(&recorded.ctx, &native.ctx, sizeof(R5900Context)) != 0)
                        fail("the recorded run's context differs from the real run's");
                    for (const auto &r : rec.ranges)
                        if (std::memcmp(g_ramC + r.address, g_ramB + r.address, r.size) != 0)
                        {
                            fail("the recorded run's bytes differ from the real run's");
                            break;
                        }
                }
                for (const auto &r : rec.ranges)
                    std::memset(g_ramC + r.address, 0, r.size);
                rec.unmark();
            }
            if (!accepted)
            {
                ++declined;
                // a declined call changed nothing
                if (std::memcmp(&native.ctx, &call.ctx, sizeof(R5900Context)) != 0 || !sameAsSaved(before, g_ramB) ||
                    native.checkpointCalls != 0)
                {
                    fail("a declined call changed something");
                    if (std::getenv("KM_DIFF") && g_failures <= 3)
                        std::printf("    context %s, ram %s, checkpoints %d\n",
                                    std::memcmp(&native.ctx, &call.ctx, sizeof(R5900Context)) ? "changed" : "same",
                                    sameAsSaved(before, g_ramB) ? "same" : "changed", native.checkpointCalls);
                }
                if (!wild)
                    ++declinedOrdinary;
                copyRam(g_ramB, g_ramA); // back in step
                continue;
            }
            ++ran;
            early += original.ctx.pc != 0x00123450u;
            // Interrupted = the original's own checkpoint came due (it stops on the dueAt-th call), not merely a pc
            // that differs: a native that leaves a different pc (e.g. the original restored a frame it had overwritten,
            // so its ra differs) must be compared and fail (rung 4, Nov 25; planted: MtxMulScaleVec's out in its frame).
            const bool cameDue = call.dueAt != 0 && original.checkpointCalls == call.dueAt;
            if ((fn.flags & NativeFunction::kChargeAtEnd) && cameDue)
            {
                // the original stopped at one of its own checkpoints; the native ran through (the harness's
                // "interrupted"): the native must still have run to the return, its whole sum charged
                ++interrupted;
                if (native.ctx.pc != 0x00123450u)
                    fail("a charged-at-end native stopped before its return");
                copyRam(g_ramB, g_ramA);
                continue;
            }
            if (!sameOutcomeFor(fn, call, original, native))
            {
                char text[160];
                std::snprintf(text, sizeof(text), "%s call %d: native differs from the recompiled function (due at %d)",
                              fn.name, i, call.dueAt);
                fail(text);
                if (std::getenv("KM_DIFF") && g_failures <= 3)
                {
                    g_diffFn = &fn, g_diffCall = &call;
                    uint32_t sp0;
                    std::memcpy(&sp0, &call.ctx.r[29], 4);
                    std::printf("    (entry sp %08X)\n", sp0);
                    printDiff(original, native);
                    g_diffFn = nullptr;
                }
                copyRam(g_ramB, g_ramA);
            }
            else if (fn.flags & NativeFunction::kRenderPath)
                copyRam(g_ramB, g_ramA); // the dead stack the original wrote and the native didn't: back in step
        }
        std::printf("%-20s %d calls: %d native (%d stopped at a checkpoint), %d declined (%d with ordinary values: "
                    "aliasing, angles past the limit, Inf / NaN garbage in vf4)%s\n", fn.name, calls, ran, early, declined,
                    declinedOrdinary, fn.flags ? (fn.flags & NativeFunction::kChargeAtEnd ? " [render path, at end]"
                                                                                           : " [render path]") : "");
        if (fn.flags & NativeFunction::kChargeAtEnd)
        {
            std::printf("%-20s   interrupted (the original stopped at its own checkpoint) %d\n", "", interrupted);
            if (std::getenv("KM_EVENT_EVERY"))
            {
                std::printf("%-20s   declined for an EE event (KM_EVENT_EVERY) %ld\n", "", g_eventDeclines);
                g_eventDeclines = 0;
            }
            if (interrupted == ran)
                fail("every call interrupted: nothing compared");
        }
        resetRam();
    }

    // ---- 3: the harness is invisible -------------------------------------------------------------------------------
    uint64_t testCycles() { return g_charged; }
    bool g_nested = false; // checkInvisible: the shadowed run's ecossin calls go through the harness too
    std::string g_output = "/tmp/native_shadow_test/run";
    std::string testOutput() { return g_output; }
    std::string testHeader() { return "test"; }

    void checkInvisible(const NativeFunction &fn, Recompiled recompiled, int calls)
    {
        const kamite::native::shadow::Stats *stats = kamite::native::shadow::stats(fn.address);
        const uint64_t mismatchesBefore = stats->mismatches, checkedBefore = stats->checked;
        for (int i = 0; i < calls; ++i)
        {
            Call call;
            setupCall(fn, call, (i % 4) == 3);
            g_ecossinSlot = &_sceVu0ecossin_0x30a5d0;
            const Outcome alone = runFrom(call, [&](R5900Context *ctx) { recompiled(g_ramA, ctx, g_rt); });
            if (g_nested)
                g_ecossinSlot = &kamite::native::shadow::entry;
            const Outcome shadowed = runFrom(call, [&](R5900Context *ctx) { kamite::native::shadow::entry(g_ramB, ctx, g_rt); });
            g_ecossinSlot = &_sceVu0ecossin_0x30a5d0;
            if (!sameOutcome(alone, shadowed))
            {
                fail("the shadow harness changed the call's outcome");
                copyRam(g_ramB, g_ramA);
            }
        }
        std::printf("%-20s shadowed %d calls: checked %llu, matched %llu, declined %llu, skipped %llu, early exits %llu, "
                    "mismatches %llu\n", fn.name, calls, static_cast<unsigned long long>(stats->checked - checkedBefore),
                    static_cast<unsigned long long>(stats->matched), static_cast<unsigned long long>(stats->declined),
                    static_cast<unsigned long long>(stats->skipped), static_cast<unsigned long long>(stats->earlyExits),
                    static_cast<unsigned long long>(stats->mismatches - mismatchesBefore));
        if (stats->mismatches != mismatchesBefore)
            fail("mismatches reported for a correct native");
        resetRam();
    }

    // ---- 4: wrong natives are caught ---------------------------------------------------------------------------------
    // ApplyMatrix with a fault: 1 = the result's last bit, 2 = a3 written, 3 = a checkpoint too many, 4 = 1 ulp (loose).
    int g_fault = 0;
    template <class Env>
    bool faultyApply(Env &env, R5900Context *ctx)
    {
        const NativeFunction &good = g_natives[1];
        kamite::native::RealEnv *real = nullptr;
        (void)real;
        bool ran;
        if constexpr (std::is_same_v<Env, kamite::native::ShadowEnv>)
            ran = good.runShadow(env, ctx);
        else
            ran = good.runReal(env, ctx);
        if (!ran)
            return false;
        uint32_t out;
        std::memcpy(&out, &ctx->r[4], 4);
        uint8_t *p = env.ram + ((out & ~0xFu) & PS2_RAM_MASK);
        if (g_fault == 1 || g_fault == 4)
        {
            uint32_t w;
            std::memcpy(&w, p, 4);
            w += (w & 0x7F800000u) ? 1u : 0u; // one ulp (not on a zero: that would be a denormal)
            std::memcpy(p, &w, 4);
        }
        if (g_fault == 2)
            std::memset(&ctx->r[7], 0x5A, 4);
        if (g_fault == 5)
            std::memset(&ctx->r[16], 0x5A, 4); // s0: callee-saved, lasts
        if (g_fault == 3)
            env.checkpoint(32u);
        return true;
    }

    void checkDetection(const NativeFunction &apply)
    {
        const char *names[] = {"", "result bit", "register", "cycles", "1 ulp, loose"};
        for (int fault = 1; fault <= 4; ++fault)
        {
            g_fault = fault;
            for (uint32_t ulps : {0u, 1u})
            {
                if (fault != 4 && ulps)
                    continue;
                NativeFunction wrong = apply;
                wrong.address = 0x30A2B0u;
                wrong.runReal = &faultyApply<kamite::native::RealEnv>;
                wrong.runShadow = &faultyApply<kamite::native::ShadowEnv>;
                wrong.ulps = ulps;
                // a fresh harness slot per variant: a different (unused) address
                wrong.address = 0x00900000u + 0x10u * static_cast<uint32_t>(fault * 2 + ulps);
                kamite::native::shadow::add(wrong, &sceVu0ApplyMatrix_0x30a2b0);
                const kamite::native::shadow::Stats *stats = kamite::native::shadow::stats(wrong.address);
                for (int i = 0; i < 200; ++i)
                {
                    Call call;
                    setupCall(apply, call, false);
                    call.ctx.pc = wrong.address;
                    call.dueAt = 0;
                    runFrom(call, [&](R5900Context *ctx) { kamite::native::shadow::entry(g_ramB, ctx, g_rt); });
                }
                const bool expectCaught = !(fault == 4 && ulps == 1u);
                std::printf("fault %-14s ulps %u: checked %llu, mismatches %llu (context %llu ram %llu cycles %llu), saved %u, "
                            "worst ulps %u\n", names[fault], ulps, static_cast<unsigned long long>(stats->checked),
                            static_cast<unsigned long long>(stats->mismatches), static_cast<unsigned long long>(stats->mismatchCtx),
                            static_cast<unsigned long long>(stats->mismatchRam),
                            static_cast<unsigned long long>(stats->mismatchCycles), stats->saved, stats->worstUlps);
                // a zero result has no ulp to add: a few calls of fault 1 / 4 may match
                if (expectCaught && stats->mismatches < stats->checked / 2)
                    fail("a wrong native went unnoticed");
                if (!expectCaught && stats->mismatches != 0)
                    fail("a loose native within its ulps was reported");
                if (expectCaught && stats->saved != std::min<uint64_t>(16u, stats->mismatches))
                    fail("mismatches not saved");
            }
        }
        g_fault = 0;
        resetRam();
    }

    // ---- 4b: the relaxed bar (K's answer 2): scratch and the dead stack don't-care, what lasts still caught ------------
    void checkRelaxedDetection(const NativeFunction &apply)
    {
        struct Case
        {
            const char *name;
            int fault;
            int sp;           // 0 = random, 1 = just above the result (the result in the dead stack), 2 = below it
            bool caught;
        };
        const Case cases[] = {
            {"a3 (scratch)", 2, 0, false},       {"s0 (saved)", 5, 0, true},
            {"result, dead stack", 1, 1, false}, {"result, live", 1, 2, true},
            {"cycles", 3, 0, true},
        };
        int n = 0;
        for (const Case &c : cases)
        {
            g_fault = c.fault;
            NativeFunction wrong = apply;
            wrong.runReal = &faultyApply<kamite::native::RealEnv>;
            wrong.runShadow = &faultyApply<kamite::native::ShadowEnv>;
            wrong.flags = NativeFunction::kRenderPath;
            wrong.address = 0x00920000u + 0x10u * static_cast<uint32_t>(n++);
            kamite::native::shadow::add(wrong, &sceVu0ApplyMatrix_0x30a2b0);
            const kamite::native::shadow::Stats *stats = kamite::native::shadow::stats(wrong.address);
            for (int i = 0; i < 200; ++i)
            {
                Call call;
                setupCall(apply, call, false);
                call.ctx.pc = wrong.address;
                call.dueAt = 0;
                uint32_t out;
                std::memcpy(&out, &call.ctx.r[4], 4);
                out = (out & ~0xFu) & PS2_RAM_MASK;
                if (c.sp == 1)
                    setGpr(call.ctx, 29, out + 0x40u);
                else if (c.sp == 2)
                    setGpr(call.ctx, 29, out - 0x100u);
                runFrom(call, [&](R5900Context *ctx) { kamite::native::shadow::entry(g_ramB, ctx, g_rt); });
            }
            std::printf("relaxed %-20s checked %llu, mismatches %llu (context %llu ram %llu cycles %llu)\n", c.name,
                        static_cast<unsigned long long>(stats->checked), static_cast<unsigned long long>(stats->mismatches),
                        static_cast<unsigned long long>(stats->mismatchCtx), static_cast<unsigned long long>(stats->mismatchRam),
                        static_cast<unsigned long long>(stats->mismatchCycles));
            if (c.caught && stats->mismatches < stats->checked / 2)
                fail("the relaxed bar missed what lasts");
            if (!c.caught && stats->mismatches != 0)
                fail("the relaxed bar reported scratch / dead stack");
        }
        g_fault = 0;
        resetRam();
    }

    // The relaxed bar on real natives: twins of composites flagged kRenderPath | kChargeAtEnd (same bodies), shadowed
    // at a spare address: no mismatches, the harness invisible, interrupted calls counted and not compared.
    void checkTwinShadow(const NativeFunction &twin, Recompiled recompiled, int calls, uint32_t address)
    {
        NativeFunction slot = twin;
        slot.address = address;
        kamite::native::shadow::add(slot, recompiled);
        const kamite::native::shadow::Stats *stats = kamite::native::shadow::stats(address);
        for (int i = 0; i < calls; ++i)
        {
            Call call;
            setupCall(twin, call, (i % 4) == 3);
            call.ctx.pc = address;
            const Outcome alone = runFrom(call, [&](R5900Context *ctx) { recompiled(g_ramA, ctx, g_rt); });
            const Outcome shadowed = runFrom(call, [&](R5900Context *ctx) { kamite::native::shadow::entry(g_ramB, ctx, g_rt); });
            if (!sameOutcome(alone, shadowed))
            {
                fail("the shadow harness changed a relaxed call's outcome");
                copyRam(g_ramB, g_ramA);
            }
        }
        std::printf("%-20s twin shadowed %d: checked %llu, matched %llu, declined %llu, skipped %llu, interrupted %llu, "
                    "mismatches %llu\n", twin.name, calls, static_cast<unsigned long long>(stats->checked),
                    static_cast<unsigned long long>(stats->matched), static_cast<unsigned long long>(stats->declined),
                    static_cast<unsigned long long>(stats->skipped), static_cast<unsigned long long>(stats->interrupted),
                    static_cast<unsigned long long>(stats->mismatches));
        if (stats->mismatches != 0)
            fail("mismatches reported for a relaxed twin");
        if (stats->checked == 0)
            fail("no relaxed twin call compared");
        resetRam();
    }

    // A replay's layering (native.cpp, rung 4 Nov 26): a native registered again at a checked native's address (the
    // rung 4's *_twist variants, 98add9b) is shadowed with the live checked native as the function it checks against, whose declines run
    // the recompiled code. Here at a spare address: the shadowed call's outcome must be the recompiled alone's, and the
    // harness must report no mismatch.
    const NativeFunction *g_layerBase = nullptr;
    Recompiled g_layerRecompiled = nullptr;
    void layeredHeld(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        kamite::native::RealEnv env{rdram, rt};
        if (!kamite::native::runNative(*g_layerBase, g_layerBase->runReal, env, ctx))
            g_layerRecompiled(rdram, ctx, rt);
    }
    void checkLayered(const NativeFunction &variant, const NativeFunction &base, Recompiled recompiled, int calls,
                      uint32_t address)
    {
        g_layerBase = &base;
        g_layerRecompiled = recompiled;
        NativeFunction slot = variant;
        slot.address = address;
        kamite::native::shadow::add(slot, &layeredHeld);
        const kamite::native::shadow::Stats *stats = kamite::native::shadow::stats(address);
        for (int i = 0; i < calls; ++i)
        {
            Call call;
            setupCall(variant, call, (i % 4) == 3);
            call.ctx.pc = address;
            call.dueAt = 0; // the live native charges at its end: whole runs only (relaxed bar, as the replays compare)
            const Outcome alone = runFrom(call, [&](R5900Context *ctx) { recompiled(g_ramA, ctx, g_rt); });
            const Outcome shadowed = runFrom(call, [&](R5900Context *ctx) { kamite::native::shadow::entry(g_ramB, ctx, g_rt); });
            if (!sameOutcomeFor(variant, call, alone, shadowed))
            {
                if (std::getenv("KM_DIFF"))
                {
                    std::printf("  charged %llu vs %llu\n", static_cast<unsigned long long>(alone.charged),
                                static_cast<unsigned long long>(shadowed.charged));
                    const auto *x = reinterpret_cast<const uint8_t *>(&alone.ctx), *y = reinterpret_cast<const uint8_t *>(&shadowed.ctx);
                    for (size_t at = 0; at < sizeof(R5900Context); at += 4)
                        if (std::memcmp(x + at, y + at, 4) != 0 && kamite::native::lastingContextByte(variant, at))
                            std::printf("  ctx +0x%zX\n", at);
                    int shown = 0;
                    for (const Region &r : kRegions)
                        for (uint32_t i = 0; i < r.size && shown < 8; i += 4)
                            if (std::memcmp(g_ramA + r.begin + i, g_ramB + r.begin + i, 4) != 0 &&
                                !kamite::native::deadStackByte(variant, call.ctx, r.begin + i))
                                std::printf("  ram 0x%X\n", r.begin + i), ++shown;
                }
                fail("the layered shadow changed a call's outcome");
            }
            copyRam(g_ramB, g_ramA); // the live native leaves no frames: B's dead stack differs from A's after each call
        }
        std::printf("%-20s layered over %s %d: checked %llu, matched %llu, declined %llu, skipped %llu, interrupted %llu, "
                    "mismatches %llu\n", variant.name, base.name, calls, static_cast<unsigned long long>(stats->checked),
                    static_cast<unsigned long long>(stats->matched), static_cast<unsigned long long>(stats->declined),
                    static_cast<unsigned long long>(stats->skipped), static_cast<unsigned long long>(stats->interrupted),
                    static_cast<unsigned long long>(stats->mismatches));
        if (stats->mismatches != 0)
            fail("mismatches reported for a layered variant");
        if (stats->checked == 0)
            fail("no layered call compared");
        resetRam();
    }

    // ---- 5: test vectors for libvu0_check ----------------------------------------------------------------------------
    void writeVectors(const char *path, int count)
    {
        std::FILE *f = std::fopen(path, "wb");
        int written = 0;
        for (int i = 0; i < count; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            ctx.pc = 0x30A2B0u;
            const uint32_t base = 0x20000u;
            setGpr(ctx, 4, base);
            setGpr(ctx, 5, base + 0x100u);
            setGpr(ctx, 6, base + 0x200u);
            setGpr(ctx, 31, 0x00123450u);
            fillFloats(g_ramA, base + 0x100u, 16, false);
            fillFloats(g_ramA, base + 0x200u, 4, false);
            g_dueAt = 0;
            sceVu0ApplyMatrix_0x30a2b0(g_ramA, &ctx, g_rt);
            // matrix, vector, then the original's ACC and result
            std::fwrite(g_ramA + base + 0x100u, 1, 64, f);
            std::fwrite(g_ramA + base + 0x200u, 1, 16, f);
            std::fwrite(&ctx.vu0_acc, 1, 16, f);
            std::fwrite(&ctx.vu0_vf[9], 1, 16, f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d libvu0 vectors to %s\n", written, path);

        // RotMatrixX / Y / Z whole (ecossin + the rows + the product): <path>.rot
        const std::string rotPath = std::string(path) + ".rot";
        f = std::fopen(rotPath.c_str(), "wb");
        Recompiled rot[3] = {&sceVu0RotMatrixX_0x30a700, &sceVu0RotMatrixY_0x30a7b8, &sceVu0RotMatrixZ_0x30a650};
        written = 0;
        for (int i = 0; i < count; ++i)
        {
            const uint32_t axis = static_cast<uint32_t>(i % 3);
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t base = 0x20000u;
            setGpr(ctx, 4, base);
            setGpr(ctx, 5, base + 0x100u);
            setGpr(ctx, 31, 0x00123450u);
            fillFloats(g_ramA, base + 0x100u, 16, false);
            fillFloats(g_ramA, 0x3C3C90u, 4, false);
            for (int lane = 1; lane < 4; ++lane) // vf4's garbage lanes: ordinary values (the natives decline Inf / NaN)
            {
                const uint32_t v = inputFloat(false);
                std::memcpy(reinterpret_cast<uint8_t *>(&ctx.vu0_vf[4]) + 4 * lane, &v, 4);
            }
            float a = (static_cast<float>(g_rng() % 2000001u) / 1000000.0f - 1.0f) * 7.0f;
            ctx.f[12] = a;
            const uint32_t abits = kamite::native::floatBits(a);
            const bool negative = (abits & 0x80000000u) && (abits & 0x7F800000u);
            const float piOver2 = kamite::native::bitsFloat(0x3FC90FDBu);
            volatile float reduced = negative ? piOver2 + a : piOver2 - a;
            const uint32_t rbits = kamite::native::floatBits(reduced);
            uint8_t vf6[16];
            const uint32_t sext = (rbits & 0x80000000u) ? 0xFFFFFFFFu : 0u;
            std::memcpy(vf6, &rbits, 4), std::memcpy(vf6 + 4, &sext, 4), std::memcpy(vf6 + 8, reinterpret_cast<uint8_t *>(&ctx.r[8]) + 8, 8);
            const uint32_t negativeWord = negative ? 1u : 0u, status = ctx.vu0_status;
            std::fwrite(&axis, 4, 1, f);
            std::fwrite(&ctx.vu0_vf[0], 16, 1, f);
            std::fwrite(g_ramA + 0x3C3C90u, 16, 1, f);
            std::fwrite(&ctx.vu0_vf[4], 16, 1, f);
            std::fwrite(&ctx.vu0_vf[5], 16, 1, f);
            std::fwrite(vf6, 16, 1, f);
            std::fwrite(&ctx.vu0_vf[7], 16, 1, f);
            std::fwrite(&ctx.vu0_vf[8], 16, 1, f);
            std::fwrite(&ctx.vu0_q, 4, 1, f);
            std::fwrite(&status, 4, 1, f);
            std::fwrite(&negativeWord, 4, 1, f);
            std::fwrite(g_ramA + base + 0x100u, 64, 1, f);
            g_dueAt = 0;
            g_checkpointCalls = 0;
            rot[axis](g_ramA, &ctx, g_rt);
            const uint32_t statusAfter = ctx.vu0_status;
            std::fwrite(g_ramA + base, 64, 1, f);
            std::fwrite(&ctx.vu0_vf[4], 16 * 6, 1, f); // vf4-vf9
            std::fwrite(&ctx.vu0_acc, 16, 1, f);
            std::fwrite(&ctx.vu0_q, 4, 1, f);
            std::fwrite(&statusAfter, 4, 1, f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d RotMatrix vectors to %s\n", written, rotPath.c_str());

        // Rung 3's batch 1 maths (<path>.ops, 256-byte records: u32 kind, then inputs and the recompiled function's
        // results): 1 OuterProduct, 2 Normalize, 3 capVu0Length, 4 InversMatrix, 5 ScaleVector, 6 MulVector, 7 TransMatrix.
        const std::string opsPath = std::string(path) + ".ops";
        f = std::fopen(opsPath.c_str(), "wb");
        written = 0;
        for (int i = 0; i < count; ++i)
        {
            const uint32_t kind = 1u + static_cast<uint32_t>(i % 7);
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t base = 0x20000u;
            setGpr(ctx, 4, base);
            setGpr(ctx, 5, base + 0x100u);
            setGpr(ctx, 6, base + 0x200u);
            setGpr(ctx, 31, 0x00123450u);
            fillFloats(g_ramA, base + 0x100u, 16, false);
            fillFloats(g_ramA, base + 0x200u, 4, false);
            ctx.f[12] = static_cast<float>(static_cast<int>(g_rng() % 2001u) - 1000) / 37.0f;
            for (int lane = 0; lane < 4; ++lane) // vf5 / vf6 / ACC: ordinary values (their kept lanes are carried)
            {
                const uint32_t v5 = inputFloat(false), v6 = inputFloat(false), acc = inputFloat(false);
                std::memcpy(reinterpret_cast<uint8_t *>(&ctx.vu0_vf[5]) + 4 * lane, &v5, 4);
                std::memcpy(reinterpret_cast<uint8_t *>(&ctx.vu0_vf[6]) + 4 * lane, &v6, 4);
                std::memcpy(reinterpret_cast<uint8_t *>(&ctx.vu0_acc) + 4 * lane, &acc, 4);
            }
            uint8_t record[256] = {};
            std::memcpy(record, &kind, 4);
            std::memcpy(record + 4, g_ramA + base + 0x100u, 64);  // a1's 64 bytes
            std::memcpy(record + 68, g_ramA + base + 0x200u, 16); // a2's vector
            std::memcpy(record + 84, &ctx.vu0_vf[5], 16);
            std::memcpy(record + 100, &ctx.vu0_vf[6], 16);
            std::memcpy(record + 116, &ctx.vu0_acc, 16);
            std::memcpy(record + 132, &ctx.f[12], 4);
            std::memcpy(record + 136, &ctx.vu0_status, 2);
            g_dueAt = 0;
            switch (kind)
            {
            case 1: sceVu0OuterProduct_0x30a328(g_ramA, &ctx, g_rt); break;
            case 2: sceVu0Normalize_0x30a370(g_ramA, &ctx, g_rt); break;
            case 3: setGpr(ctx, 4, base + 0x100u), capVu0Length_0x1f7df8(g_ramA, &ctx, g_rt); break;
            case 4: sceVu0InversMatrix_0x30a3f8(g_ramA, &ctx, g_rt); break;
            case 5: sceVu0ScaleVector_0x30a4e8(g_ramA, &ctx, g_rt); break;
            case 6: sceVu0MulVector_0x30a4d0(g_ramA, &ctx, g_rt); break;
            default: sceVu0TransMatrix_0x30a508(g_ramA, &ctx, g_rt); break;
            }
            // results: out's 64 bytes (base), vf4-vf9, ACC, Q, status
            std::memcpy(record + 140, g_ramA + base, 64);
            std::memcpy(record + 204, &ctx.vu0_vf[4], 16);
            std::memcpy(record + 220, &ctx.vu0_acc, 16);
            std::memcpy(record + 236, &ctx.vu0_q, 4);
            std::memcpy(record + 240, &ctx.vu0_status, 2);
            std::memcpy(record + 242, &ctx.vu0_vf[5], 14); // vf5's first 14 bytes (Normalize's sum and root)
            std::fwrite(record, 1, sizeof(record), f);
            std::memset(g_ramA + base, 0, 0x300);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d batch-1 maths vectors to %s\n", written, opsPath.c_str());

        // Rung 3's batch 2 maths (<path>.b2, 64-byte records: u32 kind, inputs, the runtime's results (the recompiled
        // functions' ops)): 1 the light fade (near, far, f12 -> d, q0, q1, s0, s1, m), 2 VU0 max / min (a, b -> max,
        // min), 3 cvt.w.s (f -> word), 4 VU0 mul by 1.0 / add (a, b -> a * 1, a + b), 5 the node layer's product (alpha,
        // three bytes -> b0 / 255, b1 / 255, b2 / 255, the product).
        const std::string b2Path = std::string(path) + ".b2";
        f = std::fopen(b2Path.c_str(), "wb");
        written = 0;
        auto bitsOfF = [](float x) { uint32_t b; std::memcpy(&b, &x, 4); return b; };
        auto fOfBits = [](uint32_t b) { float x; std::memcpy(&x, &b, 4); return x; };
        for (int i = 0; i < count; ++i)
        {
            const uint32_t kind = 1u + static_cast<uint32_t>(i % 5);
            uint32_t rec[16] = {kind};
            switch (kind)
            {
            case 1:
            {
                const float n = fOfBits(gameFloat()), fa = (g_rng() % 4u) ? fOfBits(inputFloat(false)) : fOfBits(gameFloat());
                const float f12 = fOfBits(inputFloat(i % 3 == 0));
                uint32_t fcr31 = 0;
                const float d = ps2FpuSub(fa, n), q0 = ps2FpuDivide(fcr31, n, d), q1 = ps2FpuDivide(fcr31, f12, d);
                const float s0 = ps2FpuAdd(q0, 1.0f), s1 = ps2FpuSub(s0, q1), m = ps2FpuMul(s1, 255.0f);
                const float in[3] = {n, fa, f12}, out[6] = {d, q0, q1, s0, s1, m};
                for (int k = 0; k < 3; ++k)
                    rec[1 + k] = bitsOfF(in[k]);
                for (int k = 0; k < 6; ++k)
                    rec[4 + k] = bitsOfF(out[k]);
                break;
            }
            case 2:
            {
                alignas(16) uint32_t a[4], b[4];
                for (int k = 0; k < 4; ++k)
                {
                    const uint32_t pick = static_cast<uint32_t>(g_rng() % 8u);
                    a[k] = pick == 0 ? 0x80000000u : pick == 1 ? static_cast<uint32_t>(g_rng()) & 0x807FFFFFu : gameFloat();
                    b[k] = (g_rng() % 4u == 0u) ? a[k] ^ 0x80000000u : gameFloat();
                }
                const __m128 va = _mm_load_ps(reinterpret_cast<float *>(a)), vb = _mm_load_ps(reinterpret_cast<float *>(b));
                std::memcpy(rec + 1, a, 16), std::memcpy(rec + 5, b, 16);
                const __m128 mx = ps2VuMax(va, vb), mn = ps2VuMin(va, vb);
                std::memcpy(rec + 9, &mx, 16);
                std::memcpy(rec + 13, &mn, 12); // max, then min's xyz (the record's room)
                break;
            }
            case 3:
            {
                const uint32_t x = (g_rng() % 2u) ? gameFloat() : bitsOfF(static_cast<float>(static_cast<int>(g_rng() % 100000u) - 20000) / 7.0f);
                rec[1] = x;
                rec[2] = static_cast<uint32_t>(ps2FpuConvertToWord(fOfBits(x)));
                break;
            }
            case 4:
            {
                alignas(16) uint32_t a[4], b[4];
                for (int k = 0; k < 4; ++k)
                    a[k] = (g_rng() % 3u) ? inputFloat(false) : gameFloat(), b[k] = inputFloat(i % 2 == 0);
                const __m128 va = _mm_load_ps(reinterpret_cast<float *>(a)), vb = _mm_load_ps(reinterpret_cast<float *>(b));
                volatile float oneValue = 1.0f; // a constant 1.0 lets the compiler fold x * 1 to x (no flush)
                const __m128 one = _mm_set1_ps(oneValue);
                const __m128 mu = ps2VuMul(va, one), ad = ps2VuAdd(va, vb);
                std::memcpy(rec + 1, a, 16), std::memcpy(rec + 5, b, 16);
                std::memcpy(rec + 9, &mu, 12), std::memcpy(rec + 12, &ad, 16); // mul's xyz, add's xyzw
                break;
            }
            default:
            {
                const uint32_t alpha = (g_rng() % 3u) ? bitsOfF(1.0f) : gameFloat();
                const int b0 = static_cast<int>(g_rng() % 256u), b1 = (g_rng() % 2u) ? 255 : static_cast<int>(g_rng() % 256u);
                const int b2 = (g_rng() % 2u) ? 255 : static_cast<int>(g_rng() % 256u);
                uint32_t fcr31 = 0;
                const float k = fOfBits(0x437F0000u);
                const float q0 = ps2FpuDivide(fcr31, FPU_CVT_S_W(b0), k), q1 = ps2FpuDivide(fcr31, FPU_CVT_S_W(b1), k);
                const float q2 = ps2FpuDivide(fcr31, FPU_CVT_S_W(b2), k);
                const float pr = ps2FpuMul(ps2FpuMul(ps2FpuMul(fOfBits(alpha), q0), q1), q2);
                rec[1] = alpha, rec[2] = static_cast<uint32_t>(b0), rec[3] = static_cast<uint32_t>(b1), rec[4] = static_cast<uint32_t>(b2);
                rec[5] = bitsOfF(q0), rec[6] = bitsOfF(q1), rec[7] = bitsOfF(q2), rec[8] = bitsOfF(pr);
                break;
            }
            }
            std::fwrite(rec, 4, 16, f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d batch-2 maths vectors to %s\n", written, b2Path.c_str());

        // Rung 4 (<path>.motion, libvu0_check replays them on motion_core.h): the recompiled Adjust_theta_vec,
        // MtxInitRotVec, MtxMulRotVec, MtxMulScaleVec and MtxInverse (kind 4: A -> out) on clean contexts. A record: kind, order, in (v / angles /
        // scale), the theta table, the coefficients, A, then the original's 64 result bytes (theta: 16).
        const std::string motionPath = std::string(path) + ".motion";
        f = std::fopen(motionPath.c_str(), "wb");
        written = 0;
        const Recompiled motionFns[5] = {&Adjust_theta_vec_0x1f7da0, &MtxInitRotVec_0x147728, &MtxMulRotVec_0x147b60,
                                         &MtxMulScaleVec_0x147bf8, &MtxInverse_0x147568};
        for (int i = 0; i < count; ++i)
        {
            const uint32_t kind = static_cast<uint32_t>(i % 5);
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t out = 0x20000u, a = 0x20100u, in = 0x20200u;
            for (uint32_t k = 0; k < 12u; ++k)
                setU32(0x3BF110u + 4u * k, kThetaTable[k]);
            for (uint32_t k = 0; k < 4u; ++k)
                setU32(0x3C3C90u + 4u * k, kSinPolynomial[k]);
            for (uint32_t k = 0; k < 6u; ++k)
                setU32(0x41EA00u + 4u * k, 0x147788u + (k == 0u ? 0u : k == 1u ? 0x28u : k == 2u ? 0x50u : k == 3u ? 0x88u : k == 4u ? 0xC0u : 0xF8u));
            fillFloats(g_ramA, a, 16, false);
            if (kind == 4u && g_rng() % 2u)
            {
                Mat4f m;
                randomRigid(m);
                for (uint32_t k = 0; k < 16u; ++k)
                    setFloat(a + 4u * k, m.v[k]);
            }
            const uint32_t order = static_cast<uint32_t>(g_rng() % 7u);
            if (kind == 0u)
                for (uint32_t k = 0; k < 4u; ++k)
                    setFloat(out + 4u * k, angle() * ((g_rng() % 4u) ? 1.0f : 16.0f));
            else if (kind == 3u)
                fillFloats(g_ramA, in, 3, false);
            else
                for (uint32_t k = 0; k < 3u; ++k)
                    setFloat(in + 4u * k, angle());
            uint8_t record[4 + 4 + 16 + 48 + 16 + 64 + 64] = {};
            std::memcpy(record, &kind, 4);
            std::memcpy(record + 4, &order, 4);
            std::memcpy(record + 8, g_ramA + (kind == 0u ? out : in), 16);
            std::memcpy(record + 24, g_ramA + 0x3BF110u, 48);
            std::memcpy(record + 72, g_ramA + 0x3C3C90u, 16);
            std::memcpy(record + 88, g_ramA + a, 64);
            setGpr(ctx, 29, 0xF0000u);
            setGpr(ctx, 31, 0x00123450u);
            setGpr(ctx, 4, kind == 1u ? in + 0x100u : out); // InitRotVec: its own out, clear of its angles
            setGpr(ctx, 5, kind == 1u ? in : a);
            setGpr(ctx, 6, kind == 1u ? order : in);
            setGpr(ctx, 7, order);
            ctx.pc = kind == 0u ? 0x1F7DA0u : kind == 1u ? 0x147728u : kind == 2u ? 0x147B60u : kind == 3u ? 0x147BF8u : 0x147568u;
            g_dueAt = 0;
            motionFns[kind](g_ramA, &ctx, g_rt);
            std::memcpy(record + 152, g_ramA + (kind == 1u ? in + 0x100u : out), kind == 0u ? 16u : 64u);
            std::fwrite(record, 1, sizeof(record), f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d motion vectors to %s\n", written, motionPath.c_str());

        // The blend (<path>.blend): A, B, t, capVu0Atan2's table, 0x15A190's next -> the recompiled func_00156D70's out.
        const std::string blendPath = std::string(path) + ".blend";
        f = std::fopen(blendPath.c_str(), "wb");
        written = 0;
        for (int i = 0; i < count; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            setBlendTables(false);
            const uint32_t out = 0x20000u, a = 0x20100u, b = 0x20200u;
            Mat4f ma, mb;
            randomTrs(ma);
            randomTrs(mb);
            if (i % 8 == 0)
                mb = ma;
            setMat4f(a, ma), setMat4f(b, mb);
            setGpr(ctx, 29, 0xF0000u), setGpr(ctx, 31, 0x00123450u);
            setGpr(ctx, 4, out), setGpr(ctx, 5, a), setGpr(ctx, 6, b);
            const float t = blendWeight();
            ctx.f[12] = t;
            ctx.pc = 0x156D70u;
            uint8_t record[64 + 64 + 4 + 36 + 12 + 64];
            std::memcpy(record, g_ramA + a, 64), std::memcpy(record + 64, g_ramA + b, 64), std::memcpy(record + 128, &t, 4);
            std::memcpy(record + 132, g_ramA + 0x42C350u, 36), std::memcpy(record + 168, g_ramA + 0x41EE48u, 12);
            g_dueAt = 0;
            func_00156D70_0x156d70(g_ramA, &ctx, g_rt);
            std::memcpy(record + 180, g_ramA + out, 64);
            std::fwrite(record, 1, sizeof(record), f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d blend vectors to %s\n", written, blendPath.c_str());

        // The twist (<path>.twist): parent world, local, axis, angle, capVu0Cos's table -> the recompiled func_001501D0's
        // world matrix (the scaled path with partFlags 0x800: MtxMultiply, then the twist).
        const std::string twistPath = std::string(path) + ".twist";
        f = std::fopen(twistPath.c_str(), "wb");
        written = 0;
        for (int i = 0; i < count; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t part = 0x20000u, parent = 0x20200u;
            Mat4f pw, local;
            randomRigid(pw);
            randomTrs(local);
            setMat4f(parent + 0x80u, pw), setMat4f(part, local);
            setU32(part + 0x148u, parent), setU32(part + 0x154u, 0x800u);
            setTwistAngle(part + 0x150u);
            setTwistTables();
            setGpr(ctx, 29, 0xF0000u), setGpr(ctx, 31, 0x00123450u);
            setGpr(ctx, 4, part), setGpr(ctx, 5, 0u);
            ctx.pc = 0x1501D0u;
            uint8_t record[64 + 64 + 16 + 4 + 16 + 64];
            std::memcpy(record, g_ramA + parent + 0x80u, 64), std::memcpy(record + 64, g_ramA + part, 64);
            std::memcpy(record + 128, g_ramA + 0x3BD8B0u, 16), std::memcpy(record + 144, g_ramA + part + 0x150u, 4);
            std::memcpy(record + 148, g_ramA + 0x3BF140u, 16);
            g_dueAt = 0;
            func_001501D0_0x1501d0(g_ramA, &ctx, g_rt);
            std::memcpy(record + 164, g_ramA + part + 0x80u, 64);
            std::fwrite(record, 1, sizeof(record), f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d twist vectors to %s\n", written, twistPath.c_str());

        // The track (<path>.track, M3): n, t, func_00156550's table, the track (up to 64 keys) -> the recompiled
        // func_00158CD0's f0.
        const std::string trackPath = std::string(path) + ".track";
        f = std::fopen(trackPath.c_str(), "wb");
        written = 0;
        const std::vector<RealTrack> &real = realTracks();
        for (int i = 0; i < count; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            setHalfTable(false);
            const uint32_t record = 0x20000u, track = 0x20100u;
            uint8_t rec[4 + 4 + 64 + 0xC + 4 * 64 + 4] = {};
            uint32_t n = 0;
            if (!real.empty() && i % 4 != 3)
            {
                const RealTrack &r = real[g_rng() % real.size()];
                if (r.n <= 64u)
                {
                    n = r.n;
                    std::memcpy(g_ramA + track, r.bytes.data(), r.bytes.size());
                }
            }
            else
            {
                n = static_cast<uint32_t>(g_rng() % 65u);
                for (uint32_t k = 0; k < 6u; ++k)
                    setU16(track + 2u * k, static_cast<uint16_t>(halfWord()));
                for (uint32_t k = 0; k < n; ++k)
                    setU32(track + 0xCu + 4u * k, (static_cast<uint32_t>(g_rng()) & ~0xFFu) | (g_rng() % 10u));
            }
            float keyTime = 0.0f;
            const uint32_t stop = n ? static_cast<uint32_t>(g_rng() % n) : 0u;
            for (uint32_t k = 0; k <= stop && k < n; ++k)
                keyTime += static_cast<float>(g_ramA[track + 0xCu + 4u * k]);
            const float t = (g_rng() % 3u == 0u) ? keyTime : keyTime + static_cast<float>(static_cast<int>(g_rng() % 2001u) - 1000) / 1000.0f;
            setU16(record + 2u, static_cast<uint16_t>(n));
            setU32(record + 8u, track);
            setGpr(ctx, 29, 0xF0000u), setGpr(ctx, 31, 0x00123450u);
            setGpr(ctx, 4, 0u), setGpr(ctx, 5, record);
            ctx.f[12] = t;
            ctx.pc = 0x158CD0u;
            std::memcpy(rec, &n, 4), std::memcpy(rec + 4, &t, 4), std::memcpy(rec + 8, g_ramA + 0x41EDF0u, 64);
            std::memcpy(rec + 72, g_ramA + track, 0xC + 4 * 64);
            g_dueAt = 0;
            func_00158CD0_0x158cd0(g_ramA, &ctx, g_rt);
            std::memcpy(rec + 72 + 0xC + 4 * 64, &ctx.f[0], 4);
            std::fwrite(rec, 1, sizeof(rec), f);
            ++written;
        }
        std::fclose(f);
        std::printf("wrote %d track vectors to %s\n", written, trackPath.c_str());
        resetRam();

        // The decode (<path>.decode, M3 batch 2): setupDecode's calls of func_00159AD0 (the block's 0x800 bytes, the
        // cursor, t, 0x156550's table) -> the recompiled function's f0 and the cursor after it. libvu0_check runs
        // motion_core's RecDecoder on them (reads outside the block / the table: a decline there, not compared).
        const std::string decodePath = std::string(path) + ".decode";
        f = std::fopen(decodePath.c_str(), "wb");
        written = 0;
        for (int i = 0; i < count / 4; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            setupDecode(0x159AD0u, ctx, 0xF0000u, 0u, 0u, base);
            setGpr(ctx, 31, 0x00123450u);
            ctx.pc = 0x159AD0u;
            uint32_t head[4];
            std::memcpy(&head[0], &ctx.r[5], 4); // the block
            std::memcpy(&head[1], &ctx.r[4], 4); // the cursor
            std::memcpy(&head[2], &ctx.r[6], 4); // the record
            std::memcpy(&head[3], &ctx.f[12], 4);
            std::vector<uint8_t> rec(16 + 64 + 0x20 + 0x800 + 4 + 0x20);
            std::memcpy(rec.data(), head, 16);
            std::memcpy(rec.data() + 16, g_ramA + 0x41EDF0u, 64);
            std::memcpy(rec.data() + 80, g_ramA + head[1], 0x20);
            std::memcpy(rec.data() + 112, g_ramA + head[0], 0x800);
            g_dueAt = 0;
            func_00159AD0_0x159ad0(g_ramA, &ctx, g_rt);
            std::memcpy(rec.data() + 112 + 0x800, &ctx.f[0], 4);
            std::memcpy(rec.data() + 116 + 0x800, g_ramA + head[1], 0x20);
            std::fwrite(rec.data(), 1, rec.size(), f);
            ++written;
            resetRam();
        }
        std::fclose(f);
        std::printf("wrote %d decode vectors to %s\n", written, decodePath.c_str());

        // Kind 3 (<path>.kind3, M4): n (up to 32), t, the track (six floats, 33 keys) -> the recompiled func_00158FC8's f0
        const std::string kind3Path = std::string(path) + ".kind3";
        f = std::fopen(kind3Path.c_str(), "wb");
        written = 0;
        const std::vector<RealTrack> &real3 = realKind3();
        for (int i = 0; i < count / 4; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t record = 0x20000u, track = 0x20100u;
            uint8_t rec[4 + 4 + 0x18 + 8 * 33 + 4] = {};
            uint32_t n = static_cast<uint32_t>(g_rng() % 33u);
            if (!real3.empty() && i % 4 != 3 && real3[i % real3.size()].n <= 32u)
            {
                const RealTrack &r = real3[i % real3.size()];
                n = r.n;
                std::memcpy(g_ramA + track, r.bytes.data(), r.bytes.size());
            }
            else
                kind3Track(track, n);
            const uint32_t at = n ? static_cast<uint32_t>(g_rng() % n) : 0u;
            const float key = static_cast<float>(g_ramA[track + 0x18u + 8u * at] | (g_ramA[track + 0x19u + 8u * at] << 8));
            const float t = (g_rng() % 3u == 0u) ? key : key + static_cast<float>(static_cast<int>(g_rng() % 2001u) - 1000) / 100.0f;
            setU16(record + 2u, static_cast<uint16_t>(n));
            setU32(record + 8u, track);
            setGpr(ctx, 31, 0x00123450u), setGpr(ctx, 4, 0u), setGpr(ctx, 5, record);
            ctx.f[12] = t;
            ctx.pc = 0x158FC8u;
            std::memcpy(rec, &n, 4), std::memcpy(rec + 4, &t, 4), std::memcpy(rec + 8, g_ramA + track, 0x18 + 8 * 33);
            g_dueAt = 0;
            func_00158FC8_0x158fc8(g_ramA, &ctx, g_rt);
            std::memcpy(rec + 8 + 0x18 + 8 * 33, &ctx.f[0], 4);
            std::fwrite(rec, 1, sizeof(rec), f);
            ++written;
            resetRam();
        }
        std::fclose(f);
        std::printf("wrote %d kind-3 vectors to %s\n", written, kind3Path.c_str());

        // Euler (<path>.euler, M5): the matrix's 12 words, the order, _LIB_VERSION, capVu0Atan2's table -> the recompiled
        // func_00147C88's x, y, z; asinf (<path>.asinf): x, _LIB_VERSION -> the recompiled func_003A1B78's f0
        const std::string eulerPath = std::string(path) + ".euler", asinPath = std::string(path) + ".asinf";
        std::FILE *fe = std::fopen(eulerPath.c_str(), "wb"), *fa = std::fopen(asinPath.c_str(), "wb");
        int eulers = 0, asins = 0;
        for (int i = 0; i < count / 2; ++i)
        {
            R5900Context ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            const bool euler = i % 2 == 0;
            setupEuler(euler ? 0x147C88u : 0x3A1B78u, ctx, 0xF0000u, 2u + static_cast<uint32_t>(g_rng() % 14u), 0u, base, false);
            setGpr(ctx, 31, 0x00123450u);
            uint32_t lib, out = 0, m = 0, order = 0;
            std::memcpy(&lib, g_ramA + 0x45F024u, 4);
            g_dueAt = 0;
            if (euler)
            {
                std::memcpy(&out, &ctx.r[4], 4), std::memcpy(&m, &ctx.r[5], 4), std::memcpy(&order, &ctx.r[6], 4);
                uint8_t rec[48 + 4 + 4 + 36 + 12];
                std::memcpy(rec, g_ramA + m, 48), std::memcpy(rec + 48, &order, 4), std::memcpy(rec + 52, &lib, 4);
                std::memcpy(rec + 56, g_ramA + 0x42C350u, 36);
                ctx.pc = 0x147C88u;
                func_00147C88_0x147c88(g_ramA, &ctx, g_rt);
                std::memcpy(rec + 92, g_ramA + out, 12);
                std::fwrite(rec, 1, sizeof(rec), fe);
                ++eulers;
            }
            else
            {
                uint8_t rec[4 + 4 + 4];
                std::memcpy(rec, &ctx.f[12], 4), std::memcpy(rec + 4, &lib, 4);
                ctx.pc = 0x3A1B78u;
                func_003A1B78_0x3a1b78(g_ramA, &ctx, g_rt);
                std::memcpy(rec + 8, &ctx.f[0], 4);
                std::fwrite(rec, 1, sizeof(rec), fa);
                ++asins;
            }
            resetRam();
        }
        std::fclose(fe), std::fclose(fa);
        std::printf("wrote %d euler / %d asinf vectors to %s / .asinf\n", eulers, asins, eulerPath.c_str());

        // The IK leaves (<path>.aim, M5 batch 2): 64 words a record, w[0] the kind, inputs from w[1], the recompiled
        // function's result from w[40]. 0 capVu0ApplyMatrixXYZ: m's rows 0-2, v -> out; 1 Quat_rotatePoint: q, p -> out
        // (xyzw); 2 func_0015ABA0: a, b, 0x15A190's next table -> q; 3 sceVu0InversMatrix (aimIkPart's inverse): in -> out.
        const std::string aimPath = std::string(path) + ".aim";
        std::FILE *fi = std::fopen(aimPath.c_str(), "wb");
        int aims = 0;
        for (int i = 0; i < count; ++i)
        {
            Call call;
            R5900Context &ctx = call.ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u), kind = static_cast<uint32_t>(i % 4);
            static constexpr uint32_t kAddress[3] = {0x1F8350u, 0x15ADA0u, 0x15ABA0u};
            uint32_t w[64] = {kind};
            if (kind < 3u)
                setupIk(kAddress[kind], call, 0xF0000u, 5u + static_cast<uint32_t>(g_rng() % 11u), 0u, base, false);
            else
            {
                Mat4f m;
                if (g_rng() % 2u)
                    randomRigid(m);
                else
                    randomTrs(m);
                setMat4f(base + 0x100u, m);
                setGpr(ctx, 4, base + 0x40u), setGpr(ctx, 5, base + 0x100u);
            }
            setGpr(ctx, 31, 0x00123450u);
            uint32_t a0, a1, a2;
            std::memcpy(&a0, &ctx.r[4], 4), std::memcpy(&a1, &ctx.r[5], 4), std::memcpy(&a2, &ctx.r[6], 4);
            g_dueAt = 0;
            switch (kind)
            {
            case 0:
                std::memcpy(w + 1, g_ramA + (a1 & ~0xFu), 48), std::memcpy(w + 13, g_ramA + (a2 & ~0xFu), 16);
                ctx.pc = 0x1F8350u;
                capVu0ApplyMatrixXYZ_0x1f8350(g_ramA, &ctx, g_rt);
                std::memcpy(w + 40, g_ramA + (a0 & ~0xFu), 16);
                break;
            case 1:
                std::memcpy(w + 1, g_ramA + a1, 16), std::memcpy(w + 5, g_ramA + a2, 12);
                ctx.pc = 0x15ADA0u;
                Quat_rotatePoint_0x15ada0(g_ramA, &ctx, g_rt);
                std::memcpy(w + 40, g_ramA + a0, 16);
                break;
            case 2:
                std::memcpy(w + 1, g_ramA + a1, 12), std::memcpy(w + 4, g_ramA + (a2 & ~0xFu), 16);
                std::memcpy(w + 8, g_ramA + 0x41EE48u, 12);
                ctx.pc = 0x15ABA0u;
                func_0015ABA0_0x15aba0(g_ramA, &ctx, g_rt);
                std::memcpy(w + 40, g_ramA + a0, 16);
                break;
            default:
                std::memcpy(w + 1, g_ramA + a1, 64);
                ctx.pc = 0x30A3F8u;
                sceVu0InversMatrix_0x30a3f8(g_ramA, &ctx, g_rt);
                std::memcpy(w + 40, g_ramA + a0, 64);
                break;
            }
            std::fwrite(w, 4, 64, fi);
            ++aims;
            resetRam();
        }
        std::fclose(fi);
        std::printf("wrote %d IK-leaf vectors to %s\n", aims, aimPath.c_str());

        // IK's two-bone solve (<path>.ik, M5 batch 3): 96 words a record from setupIkSolve's standard layout (pos =
        // &mtx[12], anchor = &mtxLocal[12], no aliasing): w[0] the debug bit (0 in the standard layout); posA
        // w[1..4], posC w[5..8], la w[9], lb w[10], qA w[11..14], 0x3BD8A0's xyz w[15..17], A's rows 0-2 w[18..29], the
        // anchor w[30..33], capVu0Atan2's table w[34..42], 0x15A190's next w[43..45], capVu0Cos's w[46..49], w[50] 1 when the
        // native took the call (the check must decline exactly those it declined); the
        // recompiled function's A +0x80..+0xBF from w[60], B's from w[76].
        const std::string ikPath = std::string(path) + ".ik";
        std::FILE *fk = std::fopen(ikPath.c_str(), "wb");
        int iks = 0;
        for (int i = 0; i < count; ++i)
        {
            Call call;
            R5900Context &ctx = call.ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            setupIkSolve(call, 0xF0000u, 0u, base, false, true);
            setGpr(ctx, 31, 0x00123450u);
            const uint32_t A = base + 0x400u, B = base + 0x600u, C = base + 0x800u;
            uint32_t w[96] = {};
            uint32_t dbg;
            std::memcpy(&dbg, g_ramA + 0x747A2Cu, 4);
            w[0] = dbg & 1u; // (randomContext keeps vf0 (0, 0, 0, 1))
            std::memcpy(w + 1, g_ramA + A + 0xB0u, 16), std::memcpy(w + 5, g_ramA + C + 0xB0u, 16);
            std::memcpy(w + 9, g_ramA + A + 0x158u, 4), std::memcpy(w + 10, g_ramA + B + 0x158u, 4);
            std::memcpy(w + 11, g_ramA + A + 0x160u, 16), std::memcpy(w + 15, g_ramA + 0x3BD8A0u, 12);
            std::memcpy(w + 18, g_ramA + A + 0x80u, 48), std::memcpy(w + 30, g_ramA + B + 0x30u, 16);
            std::memcpy(w + 34, g_ramA + 0x42C350u, 36), std::memcpy(w + 43, g_ramA + 0x41EE48u, 12);
            std::memcpy(w + 46, g_ramA + 0x3BF140u, 16);
            g_dueAt = 0;
            ctx.pc = 0x153158u;
            for (const kamite::native::NativeFunction &fn : g_natives) // w[50]: the native took it (on B)
                if (fn.address == 0x153158u)
                {
                    R5900Context nctx = ctx;
                    kamite::native::RealEnv env{g_ramB, g_rt};
                    w[50] = kamite::native::runNative(fn, fn.runReal, env, &nctx) ? 1u : 0u;
                }
            func_00153158_0x153158(g_ramA, &ctx, g_rt);
            std::memcpy(w + 60, g_ramA + A + 0x80u, 64), std::memcpy(w + 76, g_ramA + B + 0x80u, 64);
            std::fwrite(w, 4, 96, fk);
            ++iks;
            resetRam();
        }
        std::fclose(fk);
        std::printf("wrote %d two-bone IK vectors to %s\n", iks, ikPath.c_str());

        // Collision C1 (<path>.coll, rung 4 collision): 64 words a record from setupCollision's standard layout (aligned,
        // out of the frames, an output): w[0] the kind (0 InnerProduct, 1 0x133948, 2 0x133408, 3 0x135EC8, 4 0x1361A0,
        // 5 HitProbe), w[1] 1 when the native took the call (the check must decline exactly those it declined), inputs
        // from w[4] (16 bytes each: a / b, or amin amax bmin bmax, or start end normal point, or the quad + the point,
        // or start end normal + the quad), the recompiled function's results from w[40] (f0 + vf5; a, b; v0 + cycles;
        // out + v0 + cycles).
        const std::string collPath = std::string(path) + ".coll";
        std::FILE *fc = std::fopen(collPath.c_str(), "wb");
        int colls = 0;
        const uint32_t kKinds[6] = {0x30A348u, 0x133948u, 0x133408u, 0x135EC8u, 0x1361A0u, 0x1365B8u};
        for (int i = 0; i < count; ++i)
        {
            const uint32_t kind = static_cast<uint32_t>(i % 6);
            const kamite::native::NativeFunction *fn = nullptr;
            for (const kamite::native::NativeFunction &f : g_natives)
                if (f.address == kKinds[kind])
                    fn = &f;
            Call call;
            R5900Context &ctx = call.ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            setGpr(ctx, 29, 0xF0000u);
            setupCollision(*fn, call, false, base, 0u, true);
            setGpr(ctx, 31, 0x00123450u);
            ctx.pc = kKinds[kind];
            uint32_t w[64] = {};
            w[0] = kind;
            auto in = [&](int at, int reg) {
                uint32_t a;
                std::memcpy(&a, &ctx.r[reg], 4);
                std::memcpy(w + at, g_ramA + ((a & ~0xFu) & 0x1FFFFFFu), 16);
            };
            auto in64 = [&](int at, int reg) {
                uint32_t a;
                std::memcpy(&a, &ctx.r[reg], 4);
                std::memcpy(w + at, g_ramA + ((a & ~0xFu) & 0x1FFFFFFu), 64);
            };
            auto words = [&](int at, int reg) {
                uint32_t a;
                std::memcpy(&a, &ctx.r[reg], 4);
                std::memcpy(w + at, g_ramA + (a & 0x1FFFFFFu), 12);
            };
            uint32_t outAt = 0;
            std::memcpy(&outAt, &ctx.r[8], 4);
            outAt &= 0x1FFFFFFu;
            switch (kind)
            {
            case 0: in(4, 4), in(8, 5); break;
            case 1: in(4, 5), in(8, 6); break;
            case 2: words(4, 5), words(8, 6), words(12, 7), words(16, 8); break;
            case 3: in(4, 4), in(8, 5), in(12, 6), in(16, 7); std::memcpy(w + 36, g_ramA + outAt, 12); break;
            case 4: in64(4, 4), in(20, 5); break;
            default: in(4, 4), in(8, 5), in(12, 7), in64(16, 6); std::memcpy(w + 36, g_ramA + outAt, 12); break;
            }
            {
                R5900Context nctx = ctx;
                kamite::native::RealEnv env{g_ramB, g_rt};
                w[1] = kamite::native::runNative(*fn, fn->runReal, env, &nctx) ? 1u : 0u;
            }
            g_dueAt = 0;
            g_charged = 0;
            Recompiled rec = nullptr;
            for (const auto &[address, f] : g_callees)
                if (address == kKinds[kind])
                    rec = f;
            rec(g_ramA, &ctx, g_rt);
            uint32_t a5, a6;
            std::memcpy(&a5, &ctx.r[5], 4), std::memcpy(&a6, &ctx.r[6], 4);
            switch (kind)
            {
            case 0: std::memcpy(w + 40, &ctx.f[0], 4), std::memcpy(w + 41, &ctx.vu0_vf[5], 16); break;
            case 1: // the original's a1 / a2 as set up
            {
                uint32_t r5, r6;
                std::memcpy(&r5, &call.ctx.r[5], 4), std::memcpy(&r6, &call.ctx.r[6], 4);
                std::memcpy(w + 40, g_ramA + ((r5 & ~0xFu) & 0x1FFFFFFu), 16);
                std::memcpy(w + 44, g_ramA + ((r6 & ~0xFu) & 0x1FFFFFFu), 16);
                break;
            }
            case 2:
            case 4: std::memcpy(w + 40, &ctx.r[2], 4), w[41] = static_cast<uint32_t>(g_charged); break;
            default:
                std::memcpy(w + 40, g_ramA + outAt, 12), std::memcpy(w + 43, &ctx.r[2], 4);
                w[44] = static_cast<uint32_t>(g_charged);
                break;
            }
            std::fwrite(w, 4, 64, fc);
            ++colls;
            resetRam();
        }
        std::fclose(fc);
        std::printf("wrote %d collision C1 vectors to %s\n", colls, collPath.c_str());

        // Collision C2 (<path>.grid, the grid): whole calls in the standard layout (setupGrid's: a made-up room at
        // kGridArea, its hit list and boxes in the scroll's spare words; the triangle tests' inputs in the base block),
        // each record: 16 words (w[0] the kind: 0 0x136030, 1 0x136458, 2 0x12F288, 3 0x12F600, 4 0x12F4C8, 5 0x12F750;
        // w[1] 1 when the native took the call, which the check must match; w[2..9] a0..t3, w[10] / w[11] a1 / a2's
        // upper words; w[12] VU0's status; w[13] the recompiled function's v0, w[14] its cycles; w[15] the image's guest
        // address), u32 the image's bytes, the image before, the image after the recompiled function.
        const std::string gridPath = std::string(path) + ".grid";
        std::FILE *fg = std::fopen(gridPath.c_str(), "wb");
        int grids = 0;
        const uint32_t kGridKinds[6] = {0x136030u, 0x136458u, 0x12F288u, 0x12F600u, 0x12F4C8u, 0x12F750u};
        for (int i = 0; i < count / 2; ++i)
        {
            const uint32_t kind = static_cast<uint32_t>(i % 6);
            const kamite::native::NativeFunction *fn = nullptr;
            for (const kamite::native::NativeFunction &f : g_natives)
                if (f.address == kGridKinds[kind])
                    fn = &f;
            Call call;
            R5900Context &ctx = call.ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            setGpr(ctx, 29, 0xF0000u);
            setupGrid(*fn, call, false, base, 0u, true);
            setGpr(ctx, 31, 0x00123450u);
            ctx.pc = kGridKinds[kind];
            uint32_t w[16] = {};
            w[0] = kind;
            for (int r = 4; r <= 11; ++r)
                std::memcpy(&w[2 + r - 4], &ctx.r[r], 4);
            std::memcpy(&w[10], reinterpret_cast<const uint8_t *>(&ctx.r[5]) + 4, 4);
            std::memcpy(&w[11], reinterpret_cast<const uint8_t *>(&ctx.r[6]) + 4, 4);
            w[12] = ctx.vu0_status;
            // the image: the base block for the triangle tests, the room (scroll to its last table) for the grid ones
            uint32_t at = base, bytes = 0x200u;
            if (kind >= 2u)
            {
                at = g_room.scroll & ~0xFu;
                bytes = ((g_room.ids + 2u * g_room.nIds + 0x1Fu) & ~0xFu) - at;
            }
            w[15] = at;
            std::vector<uint8_t> before(g_ramA + at, g_ramA + at + bytes);
            {
                R5900Context nctx = ctx;
                kamite::native::RealEnv env{g_ramB, g_rt};
                w[1] = kamite::native::runNative(*fn, fn->runReal, env, &nctx) ? 1u : 0u;
            }
            g_dueAt = 0;
            g_charged = 0;
            Recompiled rec = nullptr;
            for (const auto &[address, f] : g_callees)
                if (address == kGridKinds[kind])
                    rec = f;
            rec(g_ramA, &ctx, g_rt);
            std::memcpy(&w[13], &ctx.r[2], 4);
            w[14] = static_cast<uint32_t>(g_charged);
            std::fwrite(w, 4, 16, fg);
            std::fwrite(&bytes, 4, 1, fg);
            std::fwrite(before.data(), 1, bytes, fg);
            std::fwrite(g_ramA + at, 1, bytes, fg);
            ++grids;
            resetRam();
        }
        std::fclose(fg);
        std::printf("wrote %d collision C2 vectors to %s\n", grids, gridPath.c_str());

        // Collision C3 (<path>.solid, the solids and the query): whole calls in the standard layout (setupSolids': a made-up
        // room at kGridArea, its solids right after its tables, the outputs past them, the stack 0x400 + the window
        // further), each record: 24 words (w[0] the kind: 0 0x130700, 1 0x12ED60; w[1] 1 when the native took the call;
        // w[2..9] a0..t3, w[10] / w[11] a1 / a2's upper words; w[12] VU0's status; w[13] the recompiled function's v0, w[14]
        // its cycles; w[15] the image's guest address; w[16] sp, w[17] the frames' window), u32 the image's bytes (the scroll to the stack
        // arguments' end), the image before, the image after the recompiled function, then the corner tables 0x41D600..6FF.
        const std::string solidPath = std::string(path) + ".solid";
        std::FILE *fs = std::fopen(solidPath.c_str(), "wb");
        int solids = 0;
        const uint32_t kSolidKinds[2] = {0x130700u, 0x12ED60u};
        for (int i = 0; i < count / 2; ++i)
        {
            const uint32_t kind = static_cast<uint32_t>(i % 2);
            const kamite::native::NativeFunction *fn = nullptr;
            for (const kamite::native::NativeFunction &f : g_natives)
                if (f.address == kSolidKinds[kind])
                    fn = &f;
            Call call;
            R5900Context &ctx = call.ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            setupSolids(*fn, call, false, base, 0u, true);
            setGpr(ctx, 31, 0x00123450u);
            ctx.pc = kSolidKinds[kind];
            uint32_t w[24] = {};
            w[0] = kind;
            for (int r = 4; r <= 11; ++r)
                std::memcpy(&w[2 + r - 4], &ctx.r[r], 4);
            std::memcpy(&w[10], reinterpret_cast<const uint8_t *>(&ctx.r[5]) + 4, 4);
            std::memcpy(&w[11], reinterpret_cast<const uint8_t *>(&ctx.r[6]) + 4, 4);
            w[12] = ctx.vu0_status;
            std::memcpy(&w[16], &ctx.r[29], 4);
            w[17] = kind == 0u ? 0x2F0u : 0x3D0u; // the frames' window below sp (the recompiled function's frames: not compared)
            const uint32_t at = g_room.scroll & ~0xFu, bytes = w[16] + 0x30u - at;
            w[15] = at;
            std::vector<uint8_t> before(g_ramA + at, g_ramA + at + bytes);
            {
                R5900Context nctx = ctx;
                kamite::native::RealEnv env{g_ramB, g_rt};
                w[1] = kamite::native::runNative(*fn, fn->runReal, env, &nctx) ? 1u : 0u;
            }
            g_dueAt = 0;
            g_charged = 0;
            Recompiled rec = nullptr;
            for (const auto &[address, f] : g_callees)
                if (address == kSolidKinds[kind])
                    rec = f;
            rec(g_ramA, &ctx, g_rt);
            std::memcpy(&w[13], &ctx.r[2], 4);
            w[14] = static_cast<uint32_t>(g_charged);
            std::fwrite(w, 4, 24, fs);
            std::fwrite(&bytes, 4, 1, fs);
            std::fwrite(before.data(), 1, bytes, fs);
            std::fwrite(g_ramA + at, 1, bytes, fs);
            std::fwrite(g_ramA + 0x41D600u, 1, 0x100u, fs); // the corner tables (read only)
            ++solids;
            resetRam();
        }
        std::fclose(fs);
        std::printf("wrote %d collision C3 vectors to %s\n", solids, solidPath.c_str());

        // Collision C4 (<path>.chk, ChkLine): whole calls in setupSolids' standard layout with the scroll at D_005CAE50,
        // stepped or not (the schedule's edges but the bound), each record: 24 words (w[0] 0; w[1] 1 when the native took
        // the call; w[2..9] a0..t3, w[10] / w[11] a0 / a1's upper words; w[12] VU0's status; w[13] the recompiled function's
        // v0, w[14] its cycles; w[15] the image's guest address (the room's tables), w[16] sp, w[17] the frames' window),
        // u32 the image's bytes (to the caller's stack words' end), the image before, the image after, the scroll's 0x1A0
        // bytes before and after, the corner tables 0x41D600..6FF.
        const std::string chkPath = std::string(path) + ".chk";
        std::FILE *fchk = std::fopen(chkPath.c_str(), "wb");
        int chks = 0, chkStepped = 0;
        const kamite::native::NativeFunction *chkFn = nullptr;
        for (const kamite::native::NativeFunction &f : g_natives)
            if (f.address == kChkLineAt)
                chkFn = &f;
        for (int i = 0; chkFn && i < count / 2; ++i)
        {
            Call call;
            R5900Context &ctx = call.ctx;
            randomContext(ctx);
            const uint32_t base = 0x10000u + 0x400u * static_cast<uint32_t>(g_rng() % 64u);
            setupSolids(*chkFn, call, false, base, 0u, true);
            setGpr(ctx, 31, 0x00123450u);
            ctx.pc = kChkLineAt;
            uint32_t w[24] = {};
            for (int r = 4; r <= 11; ++r)
                std::memcpy(&w[2 + r - 4], &ctx.r[r], 4);
            std::memcpy(&w[10], reinterpret_cast<const uint8_t *>(&ctx.r[4]) + 4, 4);
            std::memcpy(&w[11], reinterpret_cast<const uint8_t *>(&ctx.r[5]) + 4, 4);
            w[12] = ctx.vu0_status;
            std::memcpy(&w[16], &ctx.r[29], 4);
            w[17] = 0x550u;
            const uint32_t at = g_solidsImageAt, bytes = w[16] + 0x28u - at, sc = kamite::native::collision::kChkLineScroll;
            w[15] = at;
            std::vector<uint8_t> before(g_ramA + at, g_ramA + at + bytes), scrollBefore(g_ramA + sc, g_ramA + sc + 0x1A0u);
            {
                R5900Context nctx = ctx;
                kamite::native::RealEnv env{g_ramB, g_rt};
                w[1] = kamite::native::runNative(*chkFn, chkFn->runReal, env, &nctx) ? 1u : 0u;
            }
            g_dueAt = 0;
            g_charged = 0;
            ChkLine_0x131e10(g_ramA, &ctx, g_rt);
            std::memcpy(&w[13], &ctx.r[2], 4);
            w[14] = static_cast<uint32_t>(g_charged);
            std::fwrite(w, 4, 24, fchk);
            std::fwrite(&bytes, 4, 1, fchk);
            std::fwrite(before.data(), 1, bytes, fchk);
            std::fwrite(g_ramA + at, 1, bytes, fchk);
            std::fwrite(scrollBefore.data(), 1, 0x1A0u, fchk);
            std::fwrite(g_ramA + sc, 1, 0x1A0u, fchk);
            std::fwrite(g_ramA + 0x41D600u, 1, 0x100u, fchk);
            ++chks, chkStepped += g_chkStepped;
            resetRam();
        }
        std::fclose(fchk);
        std::printf("wrote %d collision C4 vectors (%d stepped) to %s\n", chks, chkStepped, chkPath.c_str());
    }
}

namespace
{
    template <class Run>
    double nsPerCall(Run run)
    {
        static const int n = [] { // KM_BENCH_CALLS: fewer runs for the big ones (cModel_Tag_set_rate: microseconds each)
            const char *v = std::getenv("KM_BENCH_CALLS");
            return v && *v ? std::max(1, std::atoi(v)) : 2000000;
        }();
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i)
            run();
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / n;
    }

    // KM_BENCH_SETUPS=n: the mean over n setups the native takes (its paths mixed as the setup picks them), else one.
    void bench(const NativeFunction &fn, Recompiled recompiled)
    {
        const char *setups = std::getenv("KM_BENCH_SETUPS");
        const int n = setups ? std::max(1, std::atoi(setups)) : 1;
        double original = 0.0, native = 0.0, copy = 0.0, withNatives = 0.0;
        for (int i = 0; i < n; ++i)
        {
            Call call;
            do
            {
                setupCall(fn, call, false);
                if (fn.footprint) // the rung-2 six: fixed, ordinary arguments
                {
                    setGpr(call.ctx, 4, 0x30000u), setGpr(call.ctx, 5, 0x30100u), setGpr(call.ctx, 6, 0x30200u);
                    fillFloats(g_ramA, 0x30100u, 32, false);
                }
                copyRam(g_ramB, g_ramA);
                g_dueAt = 0;
                R5900Context probe;
                std::memcpy(static_cast<void *>(&probe), &call.ctx, sizeof(probe));
                kamite::native::RealEnv env{g_ramB, g_rt};
                if (kamite::native::runNative(fn, fn.runReal, env, &probe))
                    break; // a call the native takes
            } while (true);
            g_dueAt = 0;
            R5900Context ctx;
            original += nsPerCall([&] {
                std::memcpy(static_cast<void *>(&ctx), &call.ctx, sizeof(ctx));
                recompiled(g_ramA, &ctx, g_rt);
            });
            native += nsPerCall([&] {
                std::memcpy(static_cast<void *>(&ctx), &call.ctx, sizeof(ctx));
                kamite::native::RealEnv env{g_ramA, g_rt};
                kamite::native::runNative(fn, fn.runReal, env, &ctx);
            });
            copy += nsPerCall([&] { std::memcpy(static_cast<void *>(&ctx), &call.ctx, sizeof(ctx)); });
            if (std::getenv("KM_BENCH_NATIVE_CALLEES")) // the recompiled function with its callees' checked natives (play)
            {
                g_nativeCallees = true;
                withNatives += nsPerCall([&] {
                    std::memcpy(static_cast<void *>(&ctx), &call.ctx, sizeof(ctx));
                    recompiled(g_ramA, &ctx, g_rt);
                });
                g_nativeCallees = false;
            }
        }
        std::printf("%-20s recompiled %.1f ns, native %.1f ns (context copy %.1f ns subtracted)\n", fn.name,
                    (original - copy) / n, (native - copy) / n, copy / n);
        if (std::getenv("KM_BENCH_NATIVE_CALLEES"))
            std::printf("%-20s recompiled with its callees' checked natives %.1f ns\n", "", (withNatives - copy) / n);
    }
}

namespace
{
    template <class T>
    bool take(std::FILE *f, T *out, size_t size = sizeof(T)) { return std::fread(out, 1, size, f) == size; }

    int rerun(const char *path, const std::vector<std::pair<uint32_t, Recompiled>> &recompiledByAddress)
    {
        std::FILE *f = std::fopen(path, "rb");
        if (!f)
            return 2;
        char magic[8];
        int records = 0;
        while (take(f, magic, 8) && std::memcmp(magic, "GHRSHDW1", 8) == 0)
        {
            uint32_t ctxSize, address, kinds, count;
            char name[32];
            uint64_t call, nativeCycles, realCycles;
            take(f, &ctxSize), take(f, &address), take(f, name, 32), take(f, &call), take(f, &kinds);
            take(f, &nativeCycles), take(f, &realCycles), take(f, &count);
            if (ctxSize != sizeof(R5900Context))
            {
                std::printf("context size %u here %zu: the game's build lays it out differently\n", ctxSize, sizeof(R5900Context));
                return 2;
            }
            std::vector<kamite::native::Footprint::Range> ranges(count);
            uint32_t total = 0;
            for (auto &range : ranges)
                take(f, &range.address), take(f, &range.size), total += range.size;
            Call input;
            R5900Context gameNative, gameReal;
            take(f, &input.ctx, ctxSize), take(f, &gameNative, ctxSize), take(f, &gameReal, ctxSize);
            std::vector<uint8_t> in(total), gameNativeBytes(total), gameRealBytes(total);
            take(f, in.data(), total), take(f, gameNativeBytes.data(), total), take(f, gameRealBytes.data(), total);
            ++records;
            Recompiled recompiled = nullptr;
            const NativeFunction *fn = nullptr;
            for (const auto &[a, r] : recompiledByAddress)
                if (a == address)
                    recompiled = r;
            for (const NativeFunction &n : g_natives)
                if (n.address == address)
                    fn = &n;
            std::printf("record %d: %s call %llu, kinds %u, cycles native %llu / real %llu\n", records, name,
                        static_cast<unsigned long long>(call), kinds, static_cast<unsigned long long>(nativeCycles),
                        static_cast<unsigned long long>(realCycles));
            if (!recompiled || !fn)
            {
                std::printf("  (not built into this test)\n");
                continue;
            }
            resetRam();
            for (uint32_t i = 0, at = 0; i < count; at += ranges[i].size, ++i)
            {
                std::memcpy(g_ramA + (ranges[i].address & PS2_RAM_MASK), in.data() + at, ranges[i].size);
                std::memcpy(g_ramB + (ranges[i].address & PS2_RAM_MASK), in.data() + at, ranges[i].size);
            }
            input.dueAt = 0;
            const Outcome original = runFrom(input, [&](R5900Context *ctx) { recompiled(g_ramA, ctx, g_rt); });
            const Outcome native = runFrom(input, [&](R5900Context *ctx) {
                kamite::native::RealEnv env{g_ramB, g_rt};
                kamite::native::runNative(*fn, fn->runReal, env, ctx);
            });
            std::printf("  here: native %s the recompiled function; the recompiled function %s the game's real run\n",
                        sameOutcomeFor(*fn, input, original, native) ? "matches" : "DIFFERS from",
                        std::memcmp(&original.ctx, &gameReal, ctxSize) == 0 ? "matches" : "differs from");
        }
        std::fclose(f);
        return 0;
    }
}

int main(int argc, char **argv)
{
    // The game thread's float environment: round toward zero, denormals flushed (main.cpp applyEeFloatingPointMode).
    _mm_setcsr((_mm_getcsr() & ~0x6000u) | 0x6000u | 0x8040u);
    kamite::native::libvu0::registerFunctions();
    kamite::native::packet::registerFunctions();
    kamite::native::motion::registerFunctions();
    kamite::native::collision::registerFunctions();
    const NativeFunction &apply = g_natives[1];
    // Every native with its recompiled function.
    const std::vector<std::pair<uint32_t, Recompiled>> recompiled = {
        {0x30A2E0u, &sceVu0MulMatrix_0x30a2e0},  {0x30A2B0u, &sceVu0ApplyMatrix_0x30a2b0},
        {0x30A5D0u, &_sceVu0ecossin_0x30a5d0},   {0x30A700u, &sceVu0RotMatrixX_0x30a700},
        {0x30A7B8u, &sceVu0RotMatrixY_0x30a7b8}, {0x30A650u, &sceVu0RotMatrixZ_0x30a650},
        {0x30A548u, &sceVu0CopyMatrix_0x30a548}, {0x30A5A0u, &sceVu0UnitMatrix_0x30a5a0},
        {0x30A4D0u, &sceVu0MulVector_0x30a4d0},  {0x30A4E8u, &sceVu0ScaleVector_0x30a4e8},
        {0x30A328u, &sceVu0OuterProduct_0x30a328}, {0x30A370u, &sceVu0Normalize_0x30a370},
        {0x30A508u, &sceVu0TransMatrix_0x30a508}, {0x30A3B0u, &sceVu0TransposeMatrix_0x30a3b0},
        {0x30A3F8u, &sceVu0InversMatrix_0x30a3f8}, {0x30A8C8u, &sceVu0CameraMatrix_0x30a8c8},
        {0x30A978u, &sceVu0NormalLightMatrix_0x30a978}, {0x1F7DF8u, &capVu0Length_0x1f7df8},
        {0x101E28u, &Tramp_001F7DF8_00101E28_0x101e28}, {0x147528u, &MtxCopy_0x147528},
        {0x147548u, &MtxMultiply_0x147548},      {0x14FF00u, &func_0014FF00_0x14ff00},
        {0x31A650u, &func_0031A650_0x31a650},    {0x31A600u, &func_0031A600_0x31a600},
        {0x1503B8u, &func_001503B8_0x1503b8},    {0x1F8DF8u, &func_001F8DF8_0x1f8df8},
        {0x2D7E50u, &func_002D7E50_0x2d7e50},    {0x2D8008u, &func_002D8008_0x2d8008},
        {0x2D8070u, &func_002D8070_0x2d8070},    {0x150DC8u, &func_00150DC8_0x150dc8},
        {0x150F68u, &func_00150F68_0x150f68},    {0x151168u, &func_00151168_0x151168},
        {0x155AE8u, &func_00155AE8_0x155ae8},    {0x155BE8u, &func_00155BE8_0x155be8},
        {0x155C68u, &func_00155C68_0x155c68},    {0x155D60u, &func_00155D60_0x155d60},
        {0x15B0F0u, &PostInc_D_00566E10_0015B0F0_15B0F0_0x15b0f0}, {0x14B6F8u, &cModel_getMeshPtr_0x14b6f8},
        {0x14D768u, &ForwardNodeUpdate_14D768_0x14d768}, {0x14BE38u, &cModel_nodeLayerScreen_0x14be38},
        {0x14C5A0u, &func_0014C5A0_0x14c5a0},    {0x151398u, &func_00151398_0x151398},
        {0x148BD8u, &func_00148BD8_0x148bd8},    {0x14B9A0u, &func_0014B9A0_0x14b9a0},
        {0x151630u, &func_00151630_0x151630},    {0x151990u, &func_00151990_0x151990},
        {0x151CC0u, &func_00151CC0_0x151cc0},    {0x151688u, &func_00151688_0x151688},
        {0x151FA0u, &func_00151FA0_0x151fa0},    {0x148D30u, &func_00148D30_0x148d30},
        {0x148690u, &func_00148690_0x148690},    {0x14B4D0u, &cModel_setNodeMaterial_0x14b4d0},
        {0x14B5D8u, &ForwardAttackByMode_14B5D8_0x14b5d8}, {0x154240u, &func_00154240_0x154240},
        {0x3A1AE8u, &tanf_0x3a1ae8},             {0x30AA40u, &func_0030AA40_0x30aa40},
        {0x14C7E8u, &func_0014C7E8_0x14c7e8},    {0x14AC90u, &cModel_Tag_set_rate_0x14ac90},
        {0x14D0E8u, &func_0014D0E8_0x14d0e8},    {0x153B00u, &func_00153B00_0x153b00},
        {0x2D81A0u, &func_002D81A0_0x2d81a0},    {0x14BEF8u, &cModel_nodeLayer_0x14bef8},
        {0x14B810u, &func_0014B810_0x14b810},    {0x14C6B8u, &cModel_queuePacket_0x14c6b8},
        {0x14AAB8u, &cModel_Tag_set_scr_0x14aab8},
        {0x1F7DA0u, &Adjust_theta_vec_0x1f7da0}, {0x1476D0u, &MtxInitTransVec_0x1476d0},
        {0x147728u, &MtxInitRotVec_0x147728},    {0x147A08u, &MtxInitScaleVec_0x147a08},
        {0x147B60u, &MtxMulRotVec_0x147b60},     {0x147BF8u, &MtxMulScaleVec_0x147bf8},
        {0x147B18u, &MtxMulTransVec_0x147b18},   {0x147A48u, &MtxInitCoord_0x147a48},
        {0x150138u, &cParts_calcLocal_0x150138}, {0x147568u, &MtxInverse_0x147568},
        {0x1501D0u, &func_001501D0_0x1501d0},    {0x156D70u, &func_00156D70_0x156d70},
        {0x15A6A0u, &func_0015A6A0_0x15a6a0},    {0x15A190u, &func_0015A190_0x15a190},
        {0x1478A8u, &MtxInitRotQuaternion_0x1478a8},
        {0x149EB8u, &cModel_calcParts_0x149eb8}, {0x14A038u, &cModel_calcWorldParts_0x14a038},
        {0x156508u, &func_00156508_0x156508},    {0x156550u, &func_00156550_0x156550},
        {0x158CD0u, &func_00158CD0_0x158cd0},    {0x159AD0u, &func_00159AD0_0x159ad0},
        {0x1599B0u, &RecDecode_readHeader_0x1599b0}, {0x159DA0u, &func_00159DA0_0x159da0},
        {0x158FC8u, &func_00158FC8_0x158fc8},    {0x158328u, &func_00158328_0x158328},
        {0x1F8180u, &capVu0Atan2_0x1f8180},      {0x1F8140u, &capVu0Acos_0x1f8140},
        {0x3A1B78u, &func_003A1B78_0x3a1b78},    {0x148160u, &MtxGetScaleVec_0x148160},
        {0x147C88u, &func_00147C88_0x147c88},
        {0x1F8350u, &capVu0ApplyMatrixXYZ_0x1f8350}, {0x15ADA0u, &Quat_rotatePoint_0x15ada0},
        {0x15ABA0u, &func_0015ABA0_0x15aba0},    {0x153808u, &cModel_aimIkPart_0x153808},
        {0x153158u, &func_00153158_0x153158},
        {0x30A348u, &sceVu0InnerProduct_0x30a348}, {0x133948u, &func_00133948_0x133948},
        {0x133408u, &func_00133408_0x133408},    {0x135EC8u, &func_00135EC8_0x135ec8},
        {0x1361A0u, &func_001361A0_0x1361a0},    {0x1365B8u, &HitProbe_probeHitPoint_0x1365b8},
        {0x12F288u, &func_0012F288_0x12f288},    {0x12F4C8u, &func_0012F4C8_0x12f4c8},
        {0x12F600u, &func_0012F600_0x12f600},    {0x12F750u, &func_0012F750_0x12f750},
        {0x136030u, &func_00136030_0x136030},    {0x136458u, &func_00136458_0x136458},
        {0x130700u, &func_00130700_0x130700},    {0x12ED60u, &func_0012ED60_0x12ed60},
        {0x131E10u, &ChkLine_0x131e10}};
    g_callees.push_back({0x151368u, &func_00151368_0x151368}); // callees only (no native)
    g_callees.push_back({0x309C30u, &Tim2CalcBufWidth_0x309c30});
    g_callees.push_back({0x31DE10u, &ps2___muldi3_0x31de10});
    g_callees.push_back({0x31CDC0u, &SearchDataByTwoNames_0x31cdc0});
    g_callees.push_back({0x1522C0u, &cIDBase_getSlotPtr_0x1522c0});
    g_callees.push_back({0x30A870u, &sceVu0RotMatrix_0x30a870}); // MtxInitRotVec's order 5
    g_callees.push_back({0x15F2A8u, &Circle_line2_0x15f2a8}); // func_00153158's debug draws (empty stubs)
    g_callees.push_back({0x15FB98u, &drawArrow_0x15fb98});
    for (const auto &[address, f] : std::initializer_list<std::pair<uint32_t, void (*)(uint8_t *, R5900Context *, PS2Runtime *)>>{
             {0x158CC8u, &GetField_2_158CC8_0x158cc8}, {0x158FB8u, &func_00158FB8_0x158fb8},
             {0x159300u, &func_00159300_0x159300}, {0x159490u, &func_00159490_0x159490}})
        g_callees.push_back({address, f}); // the pose's other interpolators (inline in it, no natives of their own)
    for (const auto &[address, f] : std::initializer_list<std::pair<uint32_t, void (*)(uint8_t *, R5900Context *, PS2Runtime *)>>{
             {0x3A2558u, &ps2___ieee754_asinf_0x3a2558},
             {0x3A3B48u, &ps2___ieee754_sqrtf_0x3a3b48},
             {0x3A4E00u, &isnanf_0x3a4e00},
             {0x31EDD0u, &fptodp_0x31edd0},
             {0x31EAE0u, &dptofp_0x31eae0},
             {0x3A4AC8u, &matherr_0x3a4ac8},
             {0x3A4FB8u, &Obj0000_Get_D_003FA62C_3A4FB8_0x3a4fb8},
             {0x31EC48u, &ps2___unpack_f_0x31ec48},
             {0x31EAB0u, &ps2___make_dp_0x31eab0},
             {0x31DE78u, &ps2___pack_d_0x31de78},
             {0x31DFA8u, &ps2___unpack_d_0x31dfa8},
             {0x31EDA0u, &ps2___make_fp_0x31eda0},
             {0x31EB38u, &ps2___pack_f_0x31eb38},
             {0x31E870u, &dpcmp_0x31e870},
             {0x31E758u, &ps2___fpcmp_parts_d_0x31e758}})
        g_callees.push_back({address, f}); // asinf's libm (and its DOMAIN path's soft-double) callees (no natives)
    for (const auto &[address, f] : std::initializer_list<std::pair<uint32_t, void (*)(uint8_t *, R5900Context *, PS2Runtime *)>>{
             {0x1478A8u, &MtxInitRotQuaternion_0x1478a8}, {0x147C40u, &CopyVec3ToField30_147C40_0x147c40},
             {0x147C60u, &ForwardVec3At30_147C60_0x147c60}, {0x150710u, &func_00150710_0x150710},
             {0x159FC8u, &Quaternion_SetRotationAxis_0x159fc8}, {0x1F7FB8u, &capVu0Cos_0x1f7fb8},
             {0x3A19F8u, &sinf_0x3a19f8}, {0x3A3C80u, &ps2___kernel_cosf_0x3a3c80},
             {0x3A4728u, &ps2___kernel_sinf_0x3a4728}})
        g_callees.push_back({address, f}); // func_001501D0's twist path (no natives: the native declines it)
    for (const auto &[address, f] : std::initializer_list<std::pair<uint32_t, void (*)(uint8_t *, R5900Context *, PS2Runtime *)>>{
             {0x1F7E28u, &capVu0LengthSq_0x1f7e28}, {0x30ABA0u, &sceVu0ScaleVectorXYZ_0x30aba0},
             {0x1F8180u, &capVu0Atan2_0x1f8180}})
        g_callees.push_back({address, f}); // the blend's inline helpers (no natives of their own yet)
    for (const auto &[address, f] : std::initializer_list<std::pair<uint32_t, void (*)(uint8_t *, R5900Context *, PS2Runtime *)>>{
             {0x3A4830u, &ps2___kernel_tanf_0x3a4830}, {0x3A3768u, &ps2___ieee754_rem_pio2f_0x3a3768},
             {0x3A3DD8u, &ps2___kernel_rem_pio2f_0x3a3dd8}, {0x3A19D8u, &func_003A19D8_0x3a19d8},
             {0x3A4E28u, &scalbnf_0x3a4e28}, {0x3A4D18u, &floorf_0x3a4d18}, {0x3A4F88u, &copysignf_0x3a4f88}})
        g_callees.push_back({address, f}); // tanf's libm callees (no natives)
    kamite::texture_slots::install(); // its hook in the TIM2 loader (the setups switch the flag per call)
    kamite::model_detail::install();  // no_lod's hook at cModel_Tag_set_rate's entry (switched per call too)
    for (const auto &[address, f] : recompiled)
        g_callees.push_back({address, f});
    auto recompiledOf = [&](const NativeFunction &fn) {
        for (const auto &[address, f] : recompiled)
            if (address == fn.address)
                return f;
        std::printf("no recompiled function for %s\n", fn.name);
        std::exit(2);
    };
    if (argc > 1 && std::strcmp(argv[1], "camera") == 0) // func_0014C7E8's fixed cameras, from the recompiled CameraMatrix
    {
        for (float z : {50.0f, 145.0f})
        {
            R5900Context ctx;
            randomContext(ctx);
            const float in[12] = {0.0f, 0.0f, z, 1.0f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f};
            std::memcpy(g_ramA + 0x3C010u, in, sizeof(in));
            setGpr(ctx, 4, 0x3C100u);
            setGpr(ctx, 5, 0x3C010u);
            setGpr(ctx, 6, 0x3C020u);
            setGpr(ctx, 7, 0x3C030u);
            setGpr(ctx, 29, 0xF0000u);
            setGpr(ctx, 31, 0x00123450u);
            ctx.pc = 0x30A8C8u;
            sceVu0CameraMatrix_0x30a8c8(g_ramA, &ctx, g_rt);
            for (uint32_t k = 0; k < 16u; ++k)
            {
                uint32_t w;
                std::memcpy(&w, g_ramA + 0x3C100u + 4u * k, 4);
                std::printf("0x%08Xu,%s", w, k % 8u == 7u ? "\n" : " ");
            }
        }
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "vectors") == 0) // the maths vectors alone
    {
        writeVectors(argv[2], 20000);
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "rerun") == 0)
        return rerun(argv[2], recompiled);
    if (argc > 1 && std::strcmp(argv[1], "bench") == 0)
    {
        const char *only = std::getenv("KM_ONLY"); // one native's bench only
        for (const NativeFunction &fn : g_natives)
            if (!only || std::strcmp(fn.name, only) == 0)
                bench(fn, recompiledOf(fn));
        return 0;
    }
    const int calls = argc > 1 ? std::atoi(argv[1]) : 20000;

    // KM_ONLY=<name>: the native checks of that function only (a quick loop while one is being fixed).
    if (const char *only = std::getenv("KM_ONLY"))
    {
        for (const NativeFunction &fn : g_natives)
            if (std::strcmp(fn.name, only) == 0)
                checkNative(fn, recompiledOf(fn), calls);
        std::printf(g_failures ? "%d FAILURES\n" : "all passed\n", g_failures);
        return g_failures ? 1 : 0;
    }
    std::filesystem::remove_all("/tmp/native_shadow_test");
    kamite::native::shadow::Settings settings;
    settings.output = &testOutput;
    settings.header = &testHeader;
    settings.cycles = &testCycles;
    kamite::native::shadow::begin(settings);
    // One slot per address, as native.cpp keeps it: a native registered again at an address (as the *_twist variants were)
    // takes its slot in these checks (in a replay the checked one is live and the variant is the shadowed one).
    auto overridden = [&](const NativeFunction &fn) {
        bool later = false, seen = false;
        for (const NativeFunction &other : g_natives)
        {
            if (&other == &fn)
                seen = true;
            else if (seen && other.address == fn.address)
                later = true;
        }
        return later;
    };
    auto layered = [&](int n, uint32_t spare) {
        for (const NativeFunction &variant : g_natives)
            for (const NativeFunction &base : g_natives)
                if (&base != &variant && base.address == variant.address && overridden(base) && base.checked)
                {
                    checkLayered(variant, base, recompiledOf(variant), n, spare);
                    spare += 0x10u;
                }
    };
    if (std::getenv("KM_LAYERED")) // the replay's layering checks alone
    {
        layered(calls, 0x00931000u);
        std::printf(g_failures ? "%d FAILURES\n" : "all passed\n", g_failures);
        return g_failures ? 1 : 0;
    }
    for (const NativeFunction &fn : g_natives)
        checkNative(fn, recompiledOf(fn), calls);
    for (const NativeFunction &fn : g_natives)
        if (!overridden(fn))
            kamite::native::shadow::add(fn, recompiledOf(fn));
    for (const NativeFunction &fn : g_natives)
        if (!overridden(fn))
            checkInvisible(fn, recompiledOf(fn), calls);
    // Nested: RotMatrix shadowed while the ecossin it calls is shadowed too (its own frame); every native that calls
    // another (CameraMatrix, NormalLightMatrix, the wrappers, the queue) with its callees shadowed too.
    g_nested = true;
    for (const NativeFunction &fn : g_natives)
        if (std::strncmp(fn.name, "sceVu0RotMatrix", 15) == 0)
            checkInvisible(fn, recompiledOf(fn), calls / 4);
    g_nested = false;
    g_nestedCalls = true;
    for (const NativeFunction &fn : g_natives)
        for (uint32_t caller : {0x30A8C8u, 0x30A978u, 0x147528u, 0x147548u, 0x101E28u, 0x31A650u, 0x31A600u, 0x14D768u,
                                0x150DC8u, 0x150F68u, 0x151168u, 0x1503B8u, 0x2D8008u, 0x2D7E50u, 0x1F8DF8u,
                                0x154240u, 0x30AA40u, 0x14C7E8u, 0x14AC90u, 0x14D0E8u, 0x153B00u, 0x14B810u,
                                0x14C6B8u, 0x14AAB8u, 0x147728u, 0x147B60u, 0x147BF8u, 0x147B18u, 0x147A48u,
                                0x150138u, 0x1501D0u, 0x156D70u, 0x15A6A0u, 0x149EB8u, 0x14A038u, 0x158CD0u,
                                0x159AD0u, 0x1599B0u, 0x159DA0u, 0x158328u, 0x1F8140u, 0x147C88u, 0x148160u,
                                0x15ABA0u, 0x153808u, 0x153158u, 0x135EC8u, 0x1361A0u, 0x1365B8u, 0x12F288u,
                                0x12F4C8u, 0x12F750u, 0x136458u, 0x136030u, 0x130700u, 0x12ED60u, 0x131E10u})
            if (fn.address == caller && !overridden(fn))
                checkInvisible(fn, recompiledOf(fn), calls / 4);
    g_nestedCalls = false;

    checkDetection(apply);
    checkRelaxedDetection(apply);
    // Twins: the composites with loops and guest calls, run charged-at-end and compared on what lasts.
    {
        uint32_t spare = 0x00930000u;
        for (const NativeFunction &fn : g_natives)
            for (uint32_t a : {0x1F8DF8u, 0x1503B8u, 0x14D768u, 0x30A8C8u, 0x2D7E50u, 0x150F68u, 0x31A650u})
                if (fn.address == a)
                {
                    NativeFunction twin = fn;
                    twin.flags = NativeFunction::kRenderPath | NativeFunction::kChargeAtEnd;
                    checkNative(twin, recompiledOf(fn), calls / 2);
                    checkTwinShadow(twin, recompiledOf(fn), calls / 4, spare);
                    spare += 0x10u;
                }
        layered(calls / 2, spare); // the replay's layering: each variant shadowed over its live checked native
    }
    kamite::native::shadow::writeSummary();
    std::printf("summary: %s.native.txt (%ju bytes), records: %s.native.bin (%ju bytes)\n", g_output.c_str(),
                static_cast<uintmax_t>(std::filesystem::file_size(g_output + ".native.txt")), g_output.c_str(),
                static_cast<uintmax_t>(std::filesystem::file_size(g_output + ".native.bin")));

    if (argc > 2)
        writeVectors(argv[2], 20000);
    if (g_stopRequested)
        fail("the harness asked the runtime to stop");
    std::printf(g_failures ? "%d FAILURES\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
