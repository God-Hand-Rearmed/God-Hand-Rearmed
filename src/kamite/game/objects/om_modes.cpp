// The breakable map objects' mode handlers, native (Native 60 FPS pilot: claude/native-60-map.md, decisions in
// claude/native-60-plan.md). Fourteen cOl* / cOm* classes (their RTTI names below) share these modes:
//   mode 0  cOmBase_checkDamage: hp <= 0 -> mode 2, another hit -> mode 1 (not native: no frame-rate rule)
//   mode 1  the hit recoil: a 15-frame wait in which the object takes no damage, then mode 0     <- here
//   mode 2  the break: effect, sound, item drop, debris; 30 frames, a 15-frame fade, then mode 3       <- here
//           (batch 2: it calls guest code, so it runs on a fiber: kamite/game/guest_call.h)
//   mode 3  cOmBase_dieCommon -> ReleaseObj
// The decomp has these as func_XXXXXXXX (13 of the 14 mode 1s are one source, src/cod/00173e60.c); the functions keep
// its names. The classes have no decomp headers: their +0x654 timer is read raw (the name goes upstream).
//
// Frame-rate lines are marked [fr]: at k = 1 (30 FPS) they are the decomp's logic; at 60 they do what the patches
// they replace did (km_fps60_countdown_self: the timer steps on the tick only).

#include "kamite/game/game_native.h"
#include "kamite/game/guest_call.h"
#include "kamite/game/view/cObj.h"

#include "ps2_runtime_macros.h"

#include <utility>

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::Ra;
        using kamite::native::NativeFunction;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        constexpr uint32_t kModeTimer = 0x654u; // s16: the current mode's frame timer (these classes; no decomp name)

        // Mode 1, the hit recoil (func_00173E60; cOl18's 0x1793D0 also plays a sound at its start: batch 2).
        template <class Env>
        bool hitRecoil(Env &env, R5900Context *ctx)
        {
            uint32_t at;
            if (!recordAt(ee::u32(ctx, ee::a0), kModeTimer + 2u, at))
                return false;
            const view::cObj<Env> self{env, at};
            const auto timer = view::raw<int16_t>(self, kModeTimer);
            switch (self.phase())
            {
            case 0:
                timer = 15;
                fallInto(env, ee::u32(ctx, ee::a0), uint8_t{1}, true); // [fr] F1: runs on into it
                self.phase() = 1;
                self.step() = 0;
                self.stepArg() = 0;
                [[fallthrough]];
            case 1:
                if (tick(env)) // [fr] one step per 30 FPS frame
                    timer -= 1;
                if (timer > 0)
                {
                    backEdge(env); // retail returns through a back-edge
                    return returnToCaller(ctx);
                }
                self.stepArg() = 0;
                self.mode() = 0;
                self.phase() = 0;
                self.step() = 0;
                return returnToCaller(ctx);
            default:
                return returnToCaller(ctx);
            }
        }

        // ---- batch 2: the natives that call guest code (NativeFunction::kGuestCalls) -------------------------------
        // The callees (guest addresses; the decomp's names).
        constexpr uint32_t kSetEffectPos = 0x306838u;          // SetEffectPos(kind, effect, 0, &pos, scale, -1)
        constexpr uint32_t kSeCall = 0x2CBA48u;                // cSnd_SeCall_2CBA48(&D_005FEE00, bank, se, obj, 0...)
        constexpr uint32_t kSoundManager = 0x5FEE00u;          // D_005FEE00
        constexpr uint32_t kBreakFlags = 0x1B7908u;            // SetField5B0Bit2ClearBit8_1B7908 (reaches the item drop)
        constexpr uint32_t kPartActive = 0x173900u;            // GetField_54_173900(record): the part still flies
        constexpr uint32_t kSpeedRate = 0x292F50u;             // cEmManage_GetSpeedRate(&D_005864F0)
        constexpr uint32_t kEmManage = 0x5864F0u;              // D_005864F0
        constexpr uint32_t kAdjustThetaVec = 0x1F7DA0u;        // Adjust_theta_vec(rot)
        constexpr uint32_t kMtxInitRotVec = 0x147728u;         // MtxInitRotVec(m, rot, 0)
        constexpr uint32_t kCopyVec3ToField30 = 0x147C40u;     // CopyVec3ToField30_147C40(m, pos)
        constexpr uint32_t kMtxMulScaleVec = 0x147BF8u;        // MtxMulScaleVec(m, m, scale)
        constexpr uint32_t kMtxCopy = 0x147528u;               // MtxCopy(dst, m)
        constexpr uint32_t kPartOff = 0x16F640u;               // Obj0000_Set_Byte_54(record, 0)

        // The recompiled code's FPU / VU0 arithmetic (ps2_runtime_macros.h), as the original's instructions do it.
        KM_NATIVE_INLINE float fmul(float a, float b) { return FPU_MUL_S(a, b); }
        KM_NATIVE_INLINE float fadd(float a, float b) { return FPU_ADD_S(a, b); }
        KM_NATIVE_INLINE float fdiv(float a, float b) { return FPU_DIV_S(a, b); }
        KM_NATIVE_INLINE uint32_t floatBits(float f)
        {
            uint32_t b;
            std::memcpy(&b, &f, 4);
            return b;
        }

        struct BreakClass
        {
            const char *rtti;
            const char *mode2;
            uint32_t mode2Address;
            uint32_t effect;    // SetEffectPos's effect
            uint32_t sound;     // cSnd_SeCall's se
            uint32_t parts;     // the debris loop's bound (parts 1 .. parts - 1)
            uint32_t debris;    // the class's debris set-up helper (func_XXXXXXXX(self))
            bool checked = false; // calls at both rates, 0 mismatches, and the live forced-park run ram = (on by default)
        };
        // The 14 classes' mode 2 (native-60-map.md's table; the sources differ only in these columns).
        constexpr BreakClass kBreak[] = {
            {"cOl0e", "func_00173EC0", 0x173EC0u, 0xCBu, 0xFu, 6u, 0x174448u, true},
            {"cOl10", "func_00174C88", 0x174C88u, 7u, 0u, 13u, 0x175220u},
            {"cOl18", "func_00179470", 0x179470u, 0xCCu, 1u, 6u, 0x1799F8u},
            {"cOl19", "func_0017A1E0", 0x17A1E0u, 7u, 0u, 9u, 0x17A778u},
            {"cOl1d", "func_0017CAF0", 0x17CAF0u, 0xCBu, 0x2Eu, 6u, 0x17D078u},
            {"cOl2d", "func_00181CF8", 0x181CF8u, 0xCBu, 6u, 6u, 0x182280u},
            {"cOm00", "func_00186E68", 0x186E68u, 0xCCu, 0xFu, 6u, 0x1873F0u},
            {"cOm08", "func_0018B778", 0x18B778u, 7u, 0u, 9u, 0x18BD10u},
            {"cOm09", "func_0018C580", 0x18C580u, 7u, 0u, 9u, 0x18CB18u, true},
            {"cOm0a", "func_0018D370", 0x18D370u, 0xCBu, 0xFu, 6u, 0x18D8F8u},
            {"cOm0b", "func_0018E128", 0x18E128u, 0xCCu, 0xFu, 6u, 0x18E6B0u},
            {"cOm24", "func_001994A0", 0x1994A0u, 7u, 0u, 9u, 0x199A38u},
            {"cOm31", "func_0019CA58", 0x19CA58u, 0xCCu, 0x10u, 6u, 0x19CFE0u},
            {"cOm3e", "func_0019F588", 0x19F588u, 7u, 0u, 13u, 0x19FB20u},
        };
        constexpr uint32_t kBreakSize = 0x328u; // each mode 2's size (all 14 the same code)

        // The debris records (no decomp name: native-60-map.md "What the 28 are"), part i at +0x6C0 + 0x60 (i - 1).
        constexpr uint32_t kDebris = 0x6C0u, kDebrisStride = 0x60u;
        constexpr uint32_t kDebrisPos = 0x00u, kDebrisRot = 0x10u, kDebrisVel = 0x20u, kDebrisSpin = 0x30u,
                           kDebrisScale = 0x40u, kDebrisMtx = 0x50u, kDebrisGravity = 0x58u;
        constexpr uint32_t kTintW = view::cObjLayout::tint + 12u; // the fade (decomp: tint.w)
        constexpr float kOffBelow = -1000.0f;                      // a part falling faster than this is switched off

        // Mode 2, the break (func_0018C580 and its 13 twins; src/cod/0018c580.c). The frame: pos at sp + 0x00 (the
        // effect's position), q10 / q20 at + 0x10 / + 0x20 (the debris steps), the matrix at + 0x30.
        template <class Env>
        bool breakMode(Env &env, R5900Context *ctx, const BreakClass &c)
        {
            const uint32_t selfAddr = ee::u32(ctx, ee::a0);
            uint32_t at;
            if (!recordAt(selfAddr, kDebris + kDebrisStride * (c.parts - 1u), at))
                return false;
            GuestFrame<Env> frame{env, ctx, 0x120u};
            if (!frame.fits(0x70u))
                return false;
            const view::cObj<Env> self{env, at};
            const auto timer = view::raw<int16_t>(self, kModeTimer);
            const uint32_t sp = frame.sp, spRam = frame.spRam; // the guest frame (sp after the prologue)
            frame.enter();

            switch (dispatchState(selfAddr, self.phase())) // [fr] F1: 0xFF on a held update's tail
            {
            case 0: {
                ee::write128(env, spRam, kamite::native::bitsOf(0u, 0u, 0u, 0x3F800000u)); // pos = vf0
                // getPos: vtable slot 0x10 (this + its delta)
                const uint32_t vt = self.vtable();
                uint32_t vtRam;
                if (!kamite::native::plainRam(vt + 0x80u, 8u, vtRam))
                    return frame.leave(); // (never: the class's vtable in .data; the original would fault the same)
                const int16_t delta = static_cast<int16_t>(ee::read32(env, vtRam) & 0xFFFFu);
                const uint32_t getPos = ee::read32(env, vtRam + 4u);
                call(env, ctx, getPos, Ra{c.mode2Address + 0x90u}, {selfAddr + static_cast<uint32_t>(static_cast<int32_t>(delta))}, 0, true);
                const uint32_t r = ee::u32(ctx, ee::v0);
                uint32_t rRam;
                // `beq sp, v0`: the whole 64-bit registers (the frame itself returned: nothing to copy)
                if (ee::u64(ctx, ee::v0) != ee::u64(ctx, ee::sp) && kamite::native::plainRam(r, 12u, rRam))
                    for (uint32_t k = 0; k < 12u; k += 4u)
                        ee::write32(env, spRam + k, ee::read32(env, rRam + k));
                ee::setFBits(ctx, 12, 0x3F800000u); // scale 1.0
                call(env, ctx, kSetEffectPos, Ra{c.mode2Address + 0xD0u}, {0u, c.effect, 0u, sp, 0xFFFFFFFFu}, 1);
                call(env, ctx, kSeCall, Ra{c.mode2Address + 0xF8u}, {kSoundManager, 2u, c.sound, selfAddr, 0u, 0u, 0u, 0u});
                call(env, ctx, c.debris, Ra{c.mode2Address + 0x100u}, {selfAddr});
                call(env, ctx, kBreakFlags, Ra{c.mode2Address + 0x108u}, {selfAddr});
                fallInto(env, selfAddr, uint8_t{1}, true); // [fr] F1: runs on into it
                self.phase() = 1;
                timer = 30;
                self.step() = 0;
                self.stepArg() = 0;
                [[fallthrough]];
            }
            case 1: {
                const int16_t n = static_cast<int16_t>(tick(env) ? timer - 1 : timer); // [fr] one step per 30 FPS frame
                timer = n;
                if (n <= 0)
                {
                    timer = 15;
                    self.phase() = 2;
                    self.step() = 0;
                    self.stepArg() = 0;
                }
                break;
            }
            case 2: {
                const int16_t was = timer;
                // [fr] one step per 30 FPS frame; a 0 still steps (km_fps60_om_cd_s1_654_2's rule until F3)
                const int16_t n = static_cast<int16_t>(tick(env) || was == 0 ? was - 1 : was);
                timer = n;
                const float alpha = fdiv(FPU_CVT_S_W(static_cast<int32_t>(n)), 15.0f);
                view::raw<float>(self, kTintW) = alpha;
                if (n <= 0)
                {
                    self.step() = 0;
                    self.phase() = 3;
                    self.stepArg() = 0;
                }
                break;
            }
            case 3:
                self.mode() = 3;
                self.phase() = 0;
                self.step() = 0;
                self.stepArg() = 0;
                break;
            default:
                break;
            }

            // The debris: parts 1 .. parts - 1 (or up to partNum), each moved by its velocity and spin x the speed rate.
            if (self.partNum() == 1u)
                return frame.leave();
            for (uint32_t i = 1u;;)
            {
                const uint32_t recAddr = selfAddr + kDebris + kDebrisStride * (i - 1u);
                const uint32_t rec = at + kDebris + kDebrisStride * (i - 1u);
                call(env, ctx, kPartActive, Ra{c.mode2Address + 0x1D0u}, {recAddr});
                if (ee::u32(ctx, ee::v0) == 1u)
                {
                    call(env, ctx, kSpeedRate, Ra{c.mode2Address + 0x1E8u}, {kEmManage});
                    const uint32_t rateBits = ee::fBits(ctx, 0);
                    float rate;
                    std::memcpy(&rate, &rateBits, 4);
                    using kamite::native::Vec4;
                    using kamite::native::blend;
                    const Vec4 r = kamite::native::splat(rate);
                    // pos += vel x rate (xyz; w kept), through the frame's q20 / q10 as the original stages it
                    const Vec4 vel = ee::read128(env, rec + kDebrisVel);
                    Vec4 step = blend<7>(vel, Vec4{PS2_VMUL(vel.v, r.v)});
                    ee::write128(env, spRam + 0x20u, step);
                    ee::write128(env, spRam + 0x10u, step);
                    const Vec4 pos = ee::read128(env, rec + kDebrisPos);
                    ee::write128(env, rec + kDebrisPos, blend<7>(pos, Vec4{PS2_VADD(pos.v, step.v)}));
                    // rot += spin x rate
                    const Vec4 spin = ee::read128(env, rec + kDebrisSpin);
                    step = blend<7>(spin, Vec4{PS2_VMUL(spin.v, r.v)});
                    ee::write128(env, spRam + 0x20u, step);
                    ee::write128(env, spRam + 0x10u, step);
                    const Vec4 rot = ee::read128(env, rec + kDebrisRot);
                    ee::write128(env, rec + kDebrisRot, blend<7>(rot, Vec4{PS2_VADD(rot.v, step.v)}));
                    // the part's matrix: rotation, position, scale, copied to the part
                    call(env, ctx, kAdjustThetaVec, Ra{c.mode2Address + 0x25Cu}, {recAddr + kDebrisRot});
                    call(env, ctx, kMtxInitRotVec, Ra{c.mode2Address + 0x26Cu}, {sp + 0x30u, recAddr + kDebrisRot, 0u});
                    call(env, ctx, kCopyVec3ToField30, Ra{c.mode2Address + 0x278u}, {sp + 0x30u, recAddr});
                    call(env, ctx, kMtxMulScaleVec, Ra{c.mode2Address + 0x288u}, {sp + 0x30u, sp + 0x30u, recAddr + kDebrisScale});
                    call(env, ctx, kMtxCopy, Ra{c.mode2Address + 0x294u}, {ee::read32(env, rec + kDebrisMtx), sp + 0x30u});
                    // vel.y += gravity x rate; switched off once it falls past -1000
                    float g, vy;
                    const uint32_t gBits = ee::read32(env, rec + kDebrisGravity), vyBits = ee::read32(env, rec + kDebrisVel + 4u);
                    std::memcpy(&g, &gBits, 4);
                    std::memcpy(&vy, &vyBits, 4);
                    const float v = fadd(vy, fmul(g, rate));
                    ee::write32(env, rec + kDebrisVel + 4u, floatBits(v));
                    if (ee::fpuKey(floatBits(v)) < ee::fpuKey(floatBits(kOffBelow)))
                    {
                        call(env, ctx, kPartOff, Ra{c.mode2Address + 0x2C0u}, {recAddr, 0u});
                    }
                }
                ++i;
                if (i >= c.parts || self.partNum() == i)
                    break;
                backEdge(env); // the loop's bne
            }
            return frame.leave();
        }

        template <int I>
        bool breakReal(kamite::native::RealEnv &env, R5900Context *ctx) { return breakMode(env, ctx, kBreak[I]); }
        template <int I>
        bool breakShadow(kamite::native::ShadowEnv &env, R5900Context *ctx) { return breakMode(env, ctx, kBreak[I]); }

        // cOl18's mode 1 (func_001793D0): hitRecoil with a sound at its start (cSnd_SeCall bank 2, se 2) and a
        // forward branch to its return (no back-edge charge).
        template <class Env>
        bool standRecoil(Env &env, R5900Context *ctx)
        {
            const uint32_t selfAddr = ee::u32(ctx, ee::a0);
            uint32_t at;
            if (!recordAt(selfAddr, kModeTimer + 2u, at))
                return false;
            GuestFrame<Env> frame{env, ctx, 0x20u};
            if (!frame.fits(0x20u))
                return false;
            const view::cObj<Env> self{env, at};
            const auto timer = view::raw<int16_t>(self, kModeTimer);
            frame.enter();
            switch (self.phase())
            {
            case 0:
                call(env, ctx, kSeCall, Ra{0x179424u}, {kSoundManager, 2u, 2u, selfAddr, 0u, 0u, 0u, 0u});
                timer = 15;
                fallInto(env, selfAddr, uint8_t{1}, true); // [fr] F1: runs on into it
                self.phase() = 1;
                self.step() = 0;
                self.stepArg() = 0;
                [[fallthrough]];
            case 1: {
                const int16_t n = static_cast<int16_t>(tick(env) ? timer - 1 : timer); // [fr] one step per 30 FPS frame
                timer = n;
                if (n <= 0)
                {
                    self.stepArg() = 0;
                    self.mode() = 0;
                    self.phase() = 0;
                    self.step() = 0;
                }
                return frame.leave();
            }
            default:
                return frame.leave();
            }
        }

        struct Class
        {
            const char *rtti;
            const char *mode1;
            uint32_t mode1Address;
            bool checked = false; // calls at both rates, 0 mismatches over all cases (on by default)
        };
        // The classes whose mode 1 is hitRecoil as it stands (cOl18's waits for batch 2's guest calls).
        constexpr Class kClasses[] = {
            {"cOl0e", "func_00173E60", 0x173E60u}, {"cOl10", "func_00174C28", 0x174C28u},
            {"cOl19", "func_0017A180", 0x17A180u}, {"cOl1d", "func_0017CA90", 0x17CA90u},
            {"cOl2d", "func_00181C98", 0x181C98u}, {"cOm00", "func_00186E08", 0x186E08u},
            {"cOm08", "func_0018B718", 0x18B718u}, {"cOm09", "func_0018C520", 0x18C520u, true},
            {"cOm0a", "func_0018D310", 0x18D310u}, {"cOm0b", "func_0018E0C8", 0x18E0C8u},
            {"cOm24", "func_00199440", 0x199440u}, {"cOm31", "func_0019C9F8", 0x19C9F8u},
            {"cOm3e", "func_0019F528", 0x19F528u},
        };
    }

    namespace
    {
        template <int I>
        void registerBreak()
        {
            NativeFunction fn{kBreak[I].mode2, kBreak[I].mode2Address, "om_modes", kBreak[I].checked, &guest::onFiber<&breakReal<I>>,
                              &breakShadow<I>, nullptr};
            fn.flags = NativeFunction::kRenderPath | NativeFunction::kGuestCalls;
            fn.returns = 0u;
            fn.size = kBreakSize;
            kamite::native::registerFunction(fn);
        }
        template <int... I>
        void registerBreaks(std::integer_sequence<int, I...>)
        {
            (registerBreak<I>(), ...);
        }
    }

    // Native 60 FPS family "om_modes" (KAMITE_NATIVE_OM_MODES; KAMITE_NATIVE_OFF=om_modes: the recompiled functions with
    // their patches). Each is shadowed until cases call it at both rates with 0 mismatches; then checked (on by default).
    // cOm09 (taru): K's BREAKABLES_NATIVE60FPS case, Dec 5 (15 / 15 at 30, 30 / 30 at 60).
    // The breaks of cOl0e and cOm09 (K's AB of b910eec: 158 + 251 and 92 + 182 matched at 30 + 60; the forced-park run
    // of 21b8ee7 with every om_modes native live: ram = on all): checked with their countdown patches kept, so the
    // native = the patched original at both rates. Deleting them (kRateFix) waits for F1 / F2's fixes in the natives:
    // the patched timing has F1, so two halves at 60 != one frame at 30 by design until then.
    void registerNatives()
    {
        for (const Class &c : kClasses)
        {
            // The class dispatchers (func_00173CB0 and its 13 twins) call the mode through the class's mode table and
            // write a0 / a1 before their next call: void, compared by what lasts. One possible checkpoint (the
            // back-edge at the end): charged at the end.
            NativeFunction fn{c.mode1, c.mode1Address, "om_modes", c.checked, &hitRecoil<RealEnv>, &hitRecoil<ShadowEnv>,
                              nullptr};
            fn.flags = NativeFunction::kRenderPath | NativeFunction::kChargeAtEnd;
            // a checked one's km_fps60_countdown_self patch is deleted (decision 7): the native alone carries the
            // tick rule, so the harness compares it at 30 (kRateFix) and the 60 rule is checked as two halves = a frame
            if (c.checked)
                fn.flags |= NativeFunction::kRateFix;
            fn.returns = 0u;
            kamite::native::registerFunction(fn);
        }
        // Batch 2: the natives that call guest code, on fibers (kGuestCalls): cOl18's mode 1 and the 14 breaks.
        // Charged as the original (8 per guest call, 32 per back-edge), never at the end.
        {
            NativeFunction fn{"func_001793D0", 0x1793D0u, "om_modes", false, &guest::onFiber<&standRecoil<RealEnv>>,
                              &standRecoil<ShadowEnv>, nullptr};
            fn.flags = NativeFunction::kRenderPath | NativeFunction::kGuestCalls;
            fn.returns = 0u;
            fn.size = 0xA0u;
            kamite::native::registerFunction(fn);
        }
        registerBreaks(std::make_integer_sequence<int, sizeof(kBreak) / sizeof(kBreak[0])>{});
    }
}
