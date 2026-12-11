// The hit reactions' dispatchers, native (Native 60 FPS batch B, the enemy core: claude/native-60-map.md "Enemy core:
// the map", "Grilled: batch B"). An enemy in mode 1 (hit reactions: func_0024C0F0, the decomp's src/cod/0024c0f0.c)
// or mode 2 (func_0025E600, src/cod/0025e600.c) runs its phase's handler from the mode's phase table through this
// dispatcher once a game update. On entering the mode (mode 1: step 0; mode 2: every update) it lets go of what the
// enemy holds or carries (thrown weapons, the attached object, its effects); mode 1 then fixes the phase of a few
// enemy numbers and, after the handler, runs the fade-in.
//
// Frame-rate lines are marked [fr]. At k = 1 (30 FPS) they do nothing: the decomp's logic. At k > 1 the step hold
// (kamite/game/step_hold.h, the frame-rate module) runs before the handler's jalr, where the fps60 hooks ran it on the
// recompiled function (recomp/kamite.toml 0x24C368 / 0x24C36C, 0x25E768 / 0x25E76C; handlerEnd 0x24C37C, 0x25E778):
// on an update after the 30 FPS frame's first, after a change the enemy's own handler made, the handler is held
// (the jalr goes to NoOp_100318) and the tick's motion calls, requests and frame flags are repeated. A shadowed run only
// decides (the original's hooks keep the module's records); the real run commits.
//
// The callees are recompiled guest code: it runs on a fiber (kGuestCalls, kamite/game/guest_call.h), charging 8
// cycles per call where the original does (no loops); the hold's repeats are host calls, as the hooks make them.

#include "kamite/game/enemies/hold_native.h"
#include "kamite/game/game_native.h"
#include "kamite/game/guest_call.h"
#include "kamite/game/step_hold.h"
#include "kamite/game/view/cEm00.h"

#include <type_traits>

namespace kamite::game::enemies
{
    namespace
    {
        using kamite::native::NativeFunction;
        using kamite::native::Ra;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names).
        constexpr uint32_t kThrowHeld = 0x26A938u;     // EmThrower_throwHeld(self, which, 0)
        constexpr uint32_t kDetach = 0x1C2318u;        // ClearField630_SetField2F6_1C2318(unk70C)
        constexpr uint32_t kRelease730 = 0x1D0108u;    // func_001D0108(unk730)
        constexpr uint32_t kBreakWeapons = 0x26BB70u;  // cEm_breakHeldWeapons(self)
        constexpr uint32_t kDropGoto = 0x1D0408u;      // func_001D0408(gotoEffect)
        constexpr uint32_t kKillEffect = 0x306200u;    // KillEffect(self, 1, 2)
        constexpr uint32_t kClearState6 = 0x1D04D0u;   // Obj1D00_ClearState_6(&weapon366->base)
        constexpr uint32_t kClearState7 = 0x1D05C0u;   // Obj1D00_ClearState_7(fx6)
        constexpr uint32_t kRelease6EC = 0x26B1E8u;    // ReleaseField6ECByTag564_26B1E8(self)
        constexpr uint32_t kStepFadeIn = 0x26EA50u;    // cEm00_stepFadeIn(self)
        constexpr uint32_t kFadeIn26A = 0x276478u;     // func_00276478(self)
        constexpr uint32_t kFadeInOther = 0x2A87E8u;   // func_002A87E8(self, 0)

        constexpr uint32_t kFrameSize = 0x30u;         // both originals' frame (s0, s1, ra: not written, see GuestFrame)
        constexpr uint32_t kPhases1 = 0x3BF738u;       // D_003BF738: mode 1's phase table (cPmf[0x28])
        constexpr uint32_t kPhases2 = 0x3BF878u;       // D_003BF878: mode 2's (cPmf[5])
        constexpr uint32_t kPhaseCount1 = 0x28u, kPhaseCount2 = 5u;

        // cEm00's unnamed fields (decomp unkNNN), read raw.
        constexpr uint32_t kUnk70C = 0x70Cu;  // int: the attached object
        constexpr uint32_t kUnk730 = 0x730u;  // int: an effect handle
        constexpr uint32_t kUnk1864 = 0x1864u; // unsigned char
        constexpr uint32_t kFlag2Effect = 0x20u; // emFlags2: KillEffect(self, 1, 2) pending

        template <class Env>
        KM_NATIVE_INLINE int16_t read16s(Env &env, uint32_t offset)
        {
            int16_t v;
            std::memcpy(&v, env.at(offset, 2u), 2);
            return v;
        }

        // A call whose a0 is self as the original passes it (s0 = the entry a0, all 64 bits), then a1.. as listed.
        template <class Env>
        KM_NATIVE_INLINE void callSelf(Env &env, R5900Context *ctx, uint64_t selfReg, uint32_t target, Ra ra,
                                       std::initializer_list<uint32_t> rest = {})
        {
            ee::setLow64(ctx, ee::a0, selfReg);
            int reg = ee::a1;
            for (const uint32_t v : rest)
                ee::setS32(ctx, reg++, v);
            env.callGuest(ctx, target, ra, false, 1 + static_cast<int>(rest.size()), 0);
        }

        // A kept pointer: if (p != 0) { callee(p); p = 0; } (clear: false for the ones the original only passes on).
        template <class Env>
        KM_NATIVE_INLINE void releaseKept(Env &env, R5900Context *ctx, const view::Field<Env, int32_t> &kept,
                                          uint32_t target, Ra ra, bool clear)
        {
            const uint32_t p = static_cast<uint32_t>(static_cast<int32_t>(kept));
            if (p == 0u)
                return;
            call(env, ctx, target, ra, {p});
            if (clear)
                kept = 0;
        }
        template <class Env>
        KM_NATIVE_INLINE void releaseKept(Env &env, R5900Context *ctx, const view::Field<Env, uint32_t> &kept,
                                          uint32_t target, Ra ra, bool clear)
        {
            const uint32_t p = kept;
            if (p == 0u)
                return;
            call(env, ctx, target, ra, {p});
            if (clear)
                kept = 0u;
        }

        // if (emFlags2 & 0x20) { KillEffect(self, 1, 2); emFlags2 &= ~0x20; }
        template <class Env>
        KM_NATIVE_INLINE void killPendingEffect(Env &env, R5900Context *ctx, const view::cEm00<Env> &em, uint64_t selfReg,
                                                Ra ra)
        {
            if (!(static_cast<uint32_t>(em.emFlags2()) & kFlag2Effect))
                return;
            callSelf(env, ctx, selfReg, kKillEffect, ra, {1u, 2u});
            em.emFlags2() = static_cast<uint32_t>(em.emFlags2()) & ~kFlag2Effect;
        }

        // The phase's handler from the mode's table (cPmf: a direct function, or a virtual one through the vtable at
        // self + delta2), and the object it gets (self + the adjustments). (A table, object or vtable outside plain
        // RAM: never: they live in the ELF's .data and the object heaps.)
        template <class Env>
        KM_NATIVE_INLINE void phaseHandler(Env &env, uint32_t self, uint32_t table, uint32_t phase, uint32_t &fn,
                                           uint32_t &arg)
        {
            uint32_t e = 0;
            kamite::native::plainRam(table + 8u * phase, 8u, e);
            const int16_t delta = read16s(env, e);
            const int16_t index = read16s(env, e + 2u);
            if (index < 0)
            {
                fn = ee::read32(env, e + 4u);
                arg = self + static_cast<uint32_t>(static_cast<int32_t>(delta));
                return;
            }
            uint32_t slot = 0, entry = 0;
            kamite::native::plainRam(self + static_cast<uint32_t>(static_cast<int32_t>(read16s(env, e + 4u))), 4u, slot);
            const uint32_t vt = ee::read32(env, slot);
            kamite::native::plainRam(vt + (static_cast<uint32_t>(index) << 3) - 8u, 8u, entry); // ld s1, -8(...)
            fn = ee::read32(env, entry + 4u);
            arg = self + static_cast<uint32_t>(static_cast<int32_t>(read16s(env, entry)) + static_cast<int32_t>(delta));
        }

        // The jalr to the phase's handler (or the held update's NoOp_100318), a0 = the adjusted object.
        template <class Env>
        KM_NATIVE_INLINE void runHandler(Env &env, R5900Context *ctx, uint32_t handler, uint32_t arg, Ra ra)
        {
            call(env, ctx, handler, ra, {arg}, 0, true);
            handlerReturned(env);
        }

        // func_0024C0F0: mode 1 (hit reactions).
        template <class Env>
        bool hitReactionMain(Env &env, R5900Context *ctx)
        {
            const uint64_t selfReg = ee::u64(ctx, ee::a0);
            const uint32_t self = static_cast<uint32_t>(selfReg);
            uint32_t at;
            if (!recordAt(self, view::cEm00Layout::size, at))
                return false;
            const view::cEm00<Env> em{env, at};
            GuestFrame<Env> frame{env, ctx, kFrameSize};
            frame.enter();

            view::raw<uint8_t>(em, kUnk1864) = uint8_t{0};
            if (em.step() == 0u) // the reaction's first update: let go of everything
            {
                em.emFlags() = static_cast<int32_t>((static_cast<uint32_t>(em.emFlags()) | 2u) & ~0x8000u);
                callSelf(env, ctx, selfReg, kThrowHeld, Ra{0x24C138u}, {0u, 0u});
                callSelf(env, ctx, selfReg, kThrowHeld, Ra{0x24C148u}, {1u, 0u});
                releaseKept(env, ctx, view::raw<int32_t>(em, kUnk70C), kDetach, Ra{0x24C15Cu}, true);
                releaseKept(env, ctx, view::raw<int32_t>(em, kUnk730), kRelease730, Ra{0x24C174u}, true);
                callSelf(env, ctx, selfReg, kBreakWeapons, Ra{0x24C180u});
                releaseKept(env, ctx, em.gotoEffect(), kDropGoto, Ra{0x24C194u}, true);
                killPendingEffect(env, ctx, em, selfReg, Ra{0x24C1B4u});
                releaseKept(env, ctx, em.gotoEffect(), kDropGoto, Ra{0x24C1DCu}, true);
                if (em.phase() != 8u)
                    em.hitCount() = uint8_t{0};
                releaseKept(env, ctx, em.weapon366(), kClearState6, Ra{0x24C204u}, false);
                releaseKept(env, ctx, em.fx6(), kClearState7, Ra{0x24C218u}, false);
                if (em.emNo() == 0x279)
                    callSelf(env, ctx, selfReg, kRelease6EC, Ra{0x24C230u});
                const int32_t no = em.emNo();
                if (em.phase() == 2u && (no == 0x260 || no == 0x264 || no == 0x265 || no == 0x26A))
                {
                    em.step() = uint8_t{0};
                    em.mode() = uint8_t{1};
                    em.phase() = uint8_t{1};
                    em.stepArg() = uint8_t{0};
                }
                const int32_t no2 = em.emNo();
                if ((no2 == 0x260 || no2 == 0x264 || no2 == 0x265) && em.phase() == 8u && em.hp() <= 0)
                {
                    em.mode() = uint8_t{1};
                    em.phase() = uint8_t{3};
                    em.step() = uint8_t{0};
                    em.stepArg() = uint8_t{0};
                }
            }
            if (em.phase() >= kPhaseCount1)
                em.phase() = uint8_t{0};
            uint32_t handler = 0, arg = 0;
            phaseHandler(env, self, kPhases1, em.phase(), handler, arg);
            stepHold(env, ctx, self, at, handler); // [fr]
            runHandler(env, ctx, handler, arg, Ra{0x24C378u});

            callSelf(env, ctx, selfReg, kStepFadeIn, Ra{0x24C380u});
            if (ee::u64(ctx, ee::v0) == 0u) // bnel v0, zero: the fade-in is still running
            {
                if (em.emNo() == 0x26A)
                    callSelf(env, ctx, selfReg, kFadeIn26A, Ra{0x24C3A0u});
                else
                    callSelf(env, ctx, selfReg, kFadeInOther, Ra{0x24C3B0u}, {0u});
            }
            return frame.leave();
        }

        // func_0025E600: mode 2.
        template <class Env>
        bool mode2Main(Env &env, R5900Context *ctx)
        {
            const uint64_t selfReg = ee::u64(ctx, ee::a0);
            const uint32_t self = static_cast<uint32_t>(selfReg);
            uint32_t at;
            if (!recordAt(self, view::cEm00Layout::size, at))
                return false;
            const view::cEm00<Env> em{env, at};
            GuestFrame<Env> frame{env, ctx, kFrameSize};
            frame.enter();

            callSelf(env, ctx, selfReg, kThrowHeld, Ra{0x25E620u}, {0u, 0u});
            callSelf(env, ctx, selfReg, kThrowHeld, Ra{0x25E630u}, {1u, 0u});
            callSelf(env, ctx, selfReg, kRelease6EC, Ra{0x25E638u});
            releaseKept(env, ctx, view::raw<int32_t>(em, kUnk70C), kDetach, Ra{0x25E64Cu}, true);
            releaseKept(env, ctx, view::raw<int32_t>(em, kUnk730), kRelease730, Ra{0x25E664u}, true);
            callSelf(env, ctx, selfReg, kBreakWeapons, Ra{0x25E670u});
            releaseKept(env, ctx, em.gotoEffect(), kDropGoto, Ra{0x25E684u}, true);
            releaseKept(env, ctx, em.weapon366(), kClearState6, Ra{0x25E69Cu}, false);
            releaseKept(env, ctx, em.fx6(), kClearState7, Ra{0x25E6B0u}, false);
            killPendingEffect(env, ctx, em, selfReg, Ra{0x25E6CCu});
            view::raw<uint8_t>(em, kUnk1864) = uint8_t{0};
            if (em.phase() >= kPhaseCount2)
                em.phase() = uint8_t{0};
            uint32_t handler = 0, arg = 0;
            phaseHandler(env, self, kPhases2, em.phase(), handler, arg);
            stepHold(env, ctx, self, at, handler); // [fr]
            runHandler(env, ctx, handler, arg, Ra{0x25E778u});
            return frame.leave();
        }
    }

    // Native 60 FPS family "em_core" (KAMITE_NATIVE_EM_CORE; KAMITE_NATIVE_OFF=em_core: the recompiled functions with
    // their hooks). Checked (Dec 6): shadowed at both rates with 0 mismatches (6e08938: mode 1 1993 calls at 30 / 2790 at
    // 60, mode 2 3312 / 6865), then live in K's replay of af69ba8: every .ram.bin = the reference but Elvis fire ring 30
    // (the merge's, unchanged).
    void registerDispatchNatives()
    {
        NativeFunction mode1{"func_0024C0F0", 0x24C0F0u, "em_core", true, &guest::onFiber<&hitReactionMain<RealEnv>>,
                             &hitReactionMain<ShadowEnv>, nullptr};
        mode1.flags = NativeFunction::kRenderPath | NativeFunction::kGuestCalls;
        mode1.returns = 0u;
        mode1.size = 0x2D8u;
        kamite::native::registerFunction(mode1);
        NativeFunction mode2{"func_0025E600", 0x25E600u, "em_core", true, &guest::onFiber<&mode2Main<RealEnv>>,
                             &mode2Main<ShadowEnv>, nullptr};
        mode2.flags = NativeFunction::kRenderPath | NativeFunction::kGuestCalls;
        mode2.returns = 0u;
        mode2.size = 0x190u;
        kamite::native::registerFunction(mode2);
    }
}
