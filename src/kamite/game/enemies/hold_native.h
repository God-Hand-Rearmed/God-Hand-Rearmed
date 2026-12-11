#pragma once

// The enemies' step hold in a native dispatcher (kamite/game/step_hold.h): the decision before the handler's jalr and
// the record after it, where the fps60 hooks run them on the recompiled function. A shadowed run only decides (the
// original's hooks keep the module's records); the real run commits. Used by the hit reactions' dispatchers
// (cEm00_dispatch.cpp) and the enemy kinds' updates (batch E: cls_a.cpp func_00277568, cEm00_kinds.cpp KindUpdate).

#include "kamite/game/game_native.h"
#include "kamite/game/step_hold.h"
#include "kamite/native/native_function.h"

#include <cstdint>
#include <cstring>
#include <type_traits>

namespace kamite::game::enemies
{
    using kamite::native::RealEnv;

    // The held update's work through the native's env (step_hold.h runHeld's Act): RAM through the env, the
    // repeats as host calls; the commit side only in the real run.
    template <class Env>
    struct HoldAct
    {
        static constexpr bool kReal = std::is_same_v<Env, RealEnv>;
        Env &env;
        R5900Context *ctx;
        uint32_t objAt;
        uint32_t &handler;
        void callsBegin()
        {
            if constexpr (kReal)
                rate::hold::heldCalls(true);
        }
        void callsEnd()
        {
            if constexpr (kReal)
                rate::hold::heldCalls(false);
        }
        uint32_t read32(uint32_t offset) { return ee::read32(env, objAt + offset); }
        void write32(uint32_t offset, uint32_t v) { ee::write32(env, objAt + offset, v); }
        void setF32(uint32_t offset, float v)
        {
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            write32(offset, bits);
        }
        void call(uint32_t fn, uint32_t a0, float f12) { hostCall(env, ctx, fn, {a0}, 1, f12); }
        void request(const rate::hold::ActionRequest &r)
        {
            hostCall(env, ctx, r.fn, {r.args[0], r.args[1], r.args[2], r.args[3], r.args[4], r.args[5], r.args[6]});
        }
        void noop() { handler = rate::hold::kNoOp; }
    };

    // [fr] The step hold before the handler's jalr (k > 1: the fps60 hooks' place).
    template <class Env>
    KM_NATIVE_INLINE void stepHold(Env &env, R5900Context *ctx, uint32_t self, uint32_t selfAt, uint32_t &handler, bool kind = false)
    {
        if (rate::k() == 1u)
            return;
        rate::hold::Dispatch d;
        d.obj = self;
        d.kind = kind;
        d.fn = kind ? handler : 0u;
        d.state = ee::read32(env, selfAt + rate::hold::kState);
        d.motion = ee::read32(env, selfAt + rate::hold::kMotion);
        d.counter = frameCounter(env);
        const rate::hold::Plan p = rate::hold::decide(d);
        if constexpr (HoldAct<Env>::kReal)
            rate::hold::begin(d, env.ram);
        if (p.held)
        {
            HoldAct<Env> act{env, ctx, selfAt, handler};
            rate::hold::runHeld(p, self, act);
            if constexpr (HoldAct<Env>::kReal)
                rate::hold::afterHeld(d, env.ram);
        }
        if constexpr (HoldAct<Env>::kReal)
            rate::hold::upkeep(d.counter);
    }

    // [fr] After the handler returns (k > 1): the module records what it left (the real run).
    template <class Env>
    KM_NATIVE_INLINE void handlerReturned(Env &env)
    {
        if constexpr (std::is_same_v<Env, RealEnv>)
            if (rate::k() > 1u)
                rate::hold::handlerEnd(env.ram);
    }
}
