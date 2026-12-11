#pragma once

// What the natives of the game's state handlers share (a handler = the function a mode / phase table runs on an object
// once a game update: Gene's moves, the enemies' states, the props'): the object, its guest calls, the PS2's float and
// vector steps, and the frame-rate rules the 60 FPS hooks had, under one name each. At k = 1 (30 FPS) every rule is the
// decomp's plain line. Checked by the fuzzer (kamite/native_fuzz.h, tools/native/fuzz.py).

#include "kamite/game/countdown_notes.h"
#include "kamite/game/game_native.h"
#include "kamite/game/guest_call.h"
#include "kamite/game/step_hold.h"
#include "kamite/game/view/cGameObj.h"
#include "ps2_runtime_macros.h"

#include <initializer_list>
#include <type_traits>

namespace kamite::game
{
    // A guest call's integer argument: the register's low 64 bits. word(): as addiu / lui / lw / addu leave it.
    struct Arg
    {
        uint64_t v;
    };
    KM_NATIVE_INLINE Arg word(uint32_t x) { return Arg{static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(x)))}; }

    // The EE's scalar floats (the recompiled code's own operations).
    KM_NATIVE_INLINE float bitsToFloat(uint32_t bits)
    {
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    KM_NATIVE_INLINE uint32_t floatToBits(float f)
    {
        uint32_t b;
        std::memcpy(&b, &f, 4);
        return b;
    }
    KM_NATIVE_INLINE float fmul(float a, float b) { return FPU_MUL_S(a, b); }
    KM_NATIVE_INLINE float fadd(float a, float b) { return FPU_ADD_S(a, b); }
    KM_NATIVE_INLINE float fsub(float a, float b) { return FPU_SUB_S(a, b); }
    KM_NATIVE_INLINE bool fle(float a, float b) { return ee::fpuKey(floatToBits(a)) <= ee::fpuKey(floatToBits(b)); } // c.le.s
    KM_NATIVE_INLINE bool flt(float a, float b) { return ee::fpuKey(floatToBits(a)) < ee::fpuKey(floatToBits(b)); }  // c.lt.s
    KM_NATIVE_INLINE bool feq(float a, float b) { return ee::fpuKey(floatToBits(a)) == ee::fpuKey(floatToBits(b)); } // c.eq.s

    template <class Env>
    struct Handler
    {
        static constexpr bool kReal = std::is_same_v<Env, kamite::native::RealEnv>;

        Env &env;
        R5900Context *ctx;
        uint64_t selfReg;       // the entry's a0 as its register holds it (passed on as it is)
        uint32_t self, at = 0;  // the object: guest address, RAM offset
        GuestFrame<Env> frame;

        // frameSize: the original's stack frame (its first addiu sp); buffers passed to callees lie at its own offsets.
        Handler(Env &e, R5900Context *c, uint32_t frameSize)
            : env(e), ctx(c), selfReg(ee::u64(c, ee::a0)), self(static_cast<uint32_t>(selfReg)), frame(e, c, frameSize)
        {
        }
        // false: decline (the object isn't in plain RAM), nothing changed.
        bool enter(uint32_t objectSize, uint32_t frameSize)
        {
            if (!recordAt(self, objectSize, at) || !frame.fits(frameSize))
                return false;
            frame.enter();
            return true;
        }
        bool leave() { return frame.leave(); }

        view::cGameObj<Env> obj() const { return {env, at}; }

        // ---- memory ----
        static uint32_t ram(uint32_t address, uint32_t size) // a guest address's RAM offset (outside plain RAM: never, 0)
        {
            uint32_t o = 0;
            kamite::native::plainRam(address, size, o);
            return o;
        }
        template <class T>
        view::Field<Env, T> field(uint32_t offset) const { return {env, at + offset}; } // of the object
        template <class T>
        view::Field<Env, T> mem(uint32_t address) const { return {env, ram(address, sizeof(T))}; }
        template <class T>
        view::Field<Env, T> local(uint32_t offset) const { return {env, frame.spRam + offset}; } // of the stack frame
        uint32_t localAddress(uint32_t offset) const { return frame.sp + offset; }
        void setLocalVec(uint32_t offset, float x, float y, float z, float w) const
        {
            local<float>(offset) = x;
            local<float>(offset + 4u) = y;
            local<float>(offset + 8u) = z;
            local<float>(offset + 12u) = w;
        }

        // ---- guest calls ----
        Arg s() const { return Arg{selfReg}; }
        // callee(args..., f12.. = floats), `ra` = the original's return address. Returns v0.
        uint32_t call(uint32_t target, uint32_t ra, std::initializer_list<Arg> args, std::initializer_list<float> floats = {})
        {
            int r = ee::a0;
            for (const Arg x : args)
                ee::setLow64(ctx, r++, x.v);
            int f = 12;
            for (const float x : floats)
                ctx->f[f++] = x;
            env.callGuest(ctx, target, kamite::native::Ra{ra}, false, static_cast<int>(args.size()), static_cast<int>(floats.size()));
            return ee::u32(ctx, ee::v0);
        }
        float f0() const { return ctx->f[0]; } // a callee's float result

        // A virtual call through a g++ 2.x entry {delta, index, function} at `entry`: this = self + delta (+ a1 ...).
        uint32_t callEntry(uint32_t entry, uint32_t ra, std::initializer_list<Arg> rest = {})
        {
            const int32_t delta = mem<int16_t>(entry);
            const uint32_t target = mem<uint32_t>(entry + 4u);
            ee::setLow64(ctx, ee::a0, word(self + static_cast<uint32_t>(delta)).v);
            int r = ee::a1;
            for (const Arg x : rest)
                ee::setLow64(ctx, r++, x.v);
            env.callGuest(ctx, target, kamite::native::Ra{ra}, true, 1 + static_cast<int>(rest.size()), 0);
            return ee::u32(ctx, ee::v0);
        }
        // children[i], 0 past partNum (the decomp's childAtRange)
        uint32_t part(uint32_t i) const { return i < obj().partNum() ? static_cast<uint32_t>(mem<uint32_t>(obj().children() + 4u * i)) : 0u; }

        // ---- VU0 ----
        __m128 loadVec(uint32_t address) const
        {
            __m128 v;
            std::memcpy(&v, env.at(ram(address & ~15u, 16u), 16u), 16);
            return v;
        }
        void storeVec(uint32_t address, __m128 v) const { std::memcpy(env.at(ram(address & ~15u, 16u), 16u), &v, 16); }
        // v.xyz += d.xyz (the decomp's VU0_VADD_XYZ_IP / CVEC_ADD_TO): w kept
        void addXyz(uint32_t v, uint32_t d) const
        {
            const __m128 a = loadVec(v), sum = PS2_VADD(a, loadVec(d));
            storeVec(v, PS2_VBLEND(a, sum, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
        }

        // ---- the frame-rate rules [fr] ----
        // An update after the 30 FPS frame's first (frame_patches' skipFrame); never at 30.
        bool held() const { return rate::k() > 1u && !tick(env); }
        // n - 1 / n + 1 once a 30 FPS frame: stored back unchanged on its other updates (km_fps60_countdown*, _countup*,
        // _pl56e_store: the hooks' forms differ with the instruction, not in what is stored).
        template <class T>
        void countDown(const view::Field<Env, T> &n) const
        {
            const T v = n;
            n = static_cast<T>(held() ? v : v - 1);
        }
        template <class T>
        void countUp(const view::Field<Env, T> &n) const
        {
            const T v = n;
            n = static_cast<T>(held() ? v : v + 1);
        }
        // A countdown's load whose decrement follows plainly (km_fps60_om_cd_* / countdown_pl15b* built on countdownLoad*): one
        // more on the other updates, unless it is 0.
        uint32_t raised(uint32_t n) const { return held() && n != 0u ? n + 1u : n; }
        // An exact countdown's load (km_fps60_em_cd_* and the others on countdownLoadExact: the 1 -> 0 step is seen on the next 30 FPS frame).
        // `bytes`: the load's size; the value comes back as the game sees it, the decrement is a plain - 1.
        uint32_t exactLoad(uint32_t offset, uint32_t bytes = 4u) const
        {
            uint32_t v = 0;
            std::memcpy(&v, env.at(at + offset, bytes), bytes);
            if (rate::k() == 1u)
                return v;
            return rate::countdown::load(v, (self + offset) & PS2_RAM_MASK, frameCounter(env), held(), kReal);
        }
        // A toggle's load inside its window (km_fps60_grab_toggle_*, _spark_toggle_*): it flips once a 30 FPS frame.
        uint32_t toggleLoad(uint32_t offset, uint32_t bytes) const
        {
            uint32_t v = 0;
            std::memcpy(&v, env.at(at + offset, bytes), bytes);
            if (rate::k() == 1u)
                return v;
            return rate::toggle::load(v, (self + offset) & PS2_RAM_MASK, frameCounter(env), held(), kReal);
        }
        // A signed test of a countdown that steps elsewhere (km_fps60_cd_guard_*; threshold 1, or 0 for `< 0` tests).
        int32_t guardLoad(int32_t value, int32_t threshold, uint32_t offset) const
        {
            if (rate::k() == 1u)
                return value;
            return rate::countdown::guard(value, threshold, (self + offset) & PS2_RAM_MASK, frameCounter(env), held(), kReal);
        }
        // step = `step`, where the code runs straight on into that step (km_fps60_step_ft_*: the step hold is told, so the
        // frame's second update isn't held). A plain obj().step() store: the next update starts the step.
        void stepInto(uint8_t step) const
        {
            fallInto(env, self, step, false);
            obj().step() = step;
        }
        void nextStepInto() const { stepInto(static_cast<uint8_t>(obj().step() + 1u)); }
        // phase = `phase`, where the code runs straight on into that phase (an object's: km_fps60_phase_ft_*, F1).
        void phaseInto(uint8_t phase) const
        {
            fallInto(env, self, phase, true);
            obj().phase() = phase;
        }
        void nextStep() const { obj().step() = static_cast<uint8_t>(obj().step() + 1u); }

        // mode / phase / step / stepArg = 0: back to the object's neutral state
        void setState(uint8_t mode, uint8_t phase, uint8_t step, uint8_t arg) const
        {
            obj().mode() = mode;
            obj().phase() = phase;
            obj().step() = step;
            obj().stepArg() = arg;
        }
    };

    // The common flags of a handler's native: a void function on a fiber, what lasts compared.
    KM_NATIVE_INLINE kamite::native::NativeFunction handlerNative(const char *name, uint32_t address, uint32_t size, const char *family, bool checked,
                                                                  bool (*real)(kamite::native::RealEnv &, R5900Context *),
                                                                  bool (*shadow)(kamite::native::ShadowEnv &, R5900Context *))
    {
        kamite::native::NativeFunction fn{name, address, family, checked, real, shadow, nullptr};
        fn.flags = kamite::native::NativeFunction::kRenderPath | kamite::native::NativeFunction::kGuestCalls;
        fn.returns = 0u;
        fn.size = size;
        return fn;
    }
}
