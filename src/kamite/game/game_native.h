#pragma once

// What every readable game native (src/kamite/game/, claude/native-60-plan.md) shares: the frame rate read through
// the native's env, retail's cycle charges as marked lines, and the return to the guest caller.

#include "kamite/game/frame_rate.h"
#include "kamite/game/step_hold.h"
#include "kamite/game/view/view.h"
#include "kamite/game_layout.h"
#include "kamite/native/ee_ctx.h"
#include "kamite/native/native_function.h"

#include <initializer_list>
#include <type_traits>

namespace kamite::game
{
    namespace ee = kamite::native::ee;

    // The update that does the 30 FPS frame's discrete work (frame_rate.h). The game's frame counter is read through
    // the env, so the shadow harness records it as read and offline tests can set either half.
    template <class Env>
    KM_NATIVE_INLINE uint32_t frameCounter(Env &env)
    {
        constexpr uint32_t counter = GameWork::address(GameWork::kFrameCount) & PS2_RAM_MASK;
        return ee::read32(env, counter);
    }

    // The step hold is told of a phase (`phase`) or step store that runs straight on into the new state (km_fps60_phase_ft_*,
    // km_fps60_step_ft_*, F1): the update after it isn't held. Leaf natives; handler.h's stepInto / phaseInto.
    template <class Env>
    KM_NATIVE_INLINE void fallInto(Env &env, uint32_t self, uint8_t value, bool phase)
    {
        if constexpr (std::is_same_v<Env, kamite::native::RealEnv>)
            if (rate::k() > 1u)
                rate::hold::fallThroughStored(env.ram, self, value, phase);
    }
    // A handler's state as its dispatch reads it: 0xFF on a held update's tail (F1, step_hold.h tailHandler: the switch is
    // skipped, the work after it runs; km_fps60_held_tail_*).
    KM_NATIVE_INLINE uint8_t dispatchState(uint32_t self, uint8_t value)
    {
        return rate::k() > 1u && rate::hold::heldTail(self) ? uint8_t{0xFF} : value;
    }
    template <class Env>
    KM_NATIVE_INLINE bool tick(Env &env)
    {
        return rate::subStepAt(frameCounter(env)) == 0u;
    }
    // Which update of its 30 FPS frame this is (0 .. k - 1; 0 at k = 1).
    template <class Env>
    KM_NATIVE_INLINE uint32_t subStep(Env &env)
    {
        return rate::subStepAt(frameCounter(env));
    }

    // Retail's cycle charges (the recompiler's model: a back-edge is a checkpoint, a jal 8 cycles): a native charges
    // what the recompiled function would, so the EE's timing (thread switches, vblanks) stays the PS2 game's.
    template <class Env>
    KM_NATIVE_INLINE void backEdge(Env &env) { env.checkpoint(32u); }
    template <class Env>
    KM_NATIVE_INLINE void guestCall(Env &env) { env.call(); }

    // jr ra: back to the guest caller.
    KM_NATIVE_INLINE bool returnToCaller(R5900Context *ctx)
    {
        ctx->pc = ee::u32(ctx, ee::ra);
        ctx->in_delay_slot = false;
        return true;
    }

    // A record the native reads and writes: its RAM offset, or false when [address, address + size) is not plain RAM
    // (the native declines before doing anything: the recompiled function runs instead).
    KM_NATIVE_INLINE bool recordAt(uint32_t address, uint32_t size, uint32_t &offset)
    {
        return kamite::native::plainRam(address, size, offset);
    }

    // ---- kGuestCalls natives (guest_call.h; moved here from om_modes.cpp, Dec 6) ----
    // A guest frame like the original's: sp moved down by its prologue, back at the end; the stack bytes the original
    // addresses (buffers passed to callees) at the same offsets. The saved registers are not written: the native keeps
    // its state in C++, the callees preserve the guest's (the bytes are the call's dead stack).
    template <class Env>
    struct GuestFrame
    {
        Env &env;
        R5900Context *ctx;
        uint32_t entrySp, entryRa, sp, spRam;
        GuestFrame(Env &e, R5900Context *c, uint32_t size)
            : env(e), ctx(c), entrySp(ee::u32(c, ee::sp)), entryRa(ee::u32(c, ee::ra)), sp(entrySp - size), spRam(0)
        {
        }
        bool fits(uint32_t size) { return kamite::native::plainRam(sp, size, spRam); }
        void enter() { ee::setS32(ctx, ee::sp, sp); }
        // jr ra: the caller's sp and ra back (the original restores them from its frame)
        bool leave()
        {
            ee::setS32(ctx, ee::sp, entrySp);
            ee::setS32(ctx, ee::ra, entryRa);
            return returnToCaller(ctx);
        }
    };

    // A guest call: its integer arguments (EABI: a0-a3, t0-t3) set as the original's delay slots leave them, then
    // the jal / jalr (`floats`: how many of f12.. it also passes, set by the native before; `ra`: the original's return
    // address for it, kamite::native::Ra).
    template <class Env>
    KM_NATIVE_INLINE void call(Env &env, R5900Context *ctx, uint32_t target, kamite::native::Ra ra,
                               std::initializer_list<uint32_t> values, int floats = 0, bool indirect = false)
    {
        int reg = ee::a0;
        for (const uint32_t v : values)
            ee::setS32(ctx, reg++, v);
        env.callGuest(ctx, target, ra, indirect, static_cast<int>(values.size()), floats);
    }

    // A call the original makes from a hook inside its body, not by a jal (the step hold's repeats, step_hold.h
    // runHeld): the arguments set on the context as the hook sets them (a0.., and f12 when `floats` is 1), nothing
    // charged, the whole context put back after, as the hook does.
    template <class Env>
    void hostCall(Env &env, R5900Context *ctx, uint32_t target, std::initializer_list<uint32_t> values, int floats = 0,
                  float f12 = 0.0f)
    {
        const R5900Context saved = *ctx;
        int reg = ee::a0;
        for (const uint32_t v : values)
            ee::setS32(ctx, reg++, v);
        if (floats > 0)
            ctx->f[12] = f12;
        env.hostCall(ctx, target, static_cast<int>(values.size()), floats);
        *ctx = saved;
    }
}
