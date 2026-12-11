#pragma once

// A native EE function: hand-written C++ that replaces one recompiled guest function (claude/native-next.md, rung 0
// rules; rung 2's shadow harness checks it). Each one is described by a NativeFunction and registered by its
// subsystem's file (libvu0.cpp ...); native.cpp installs it, shadow.cpp checks it against the recompiled code.
//
// The rules a native's run() follows (claude/gt3-revisited.md "Rules for native replacements"):
//   - It works on the guest RAM through env.ram (the real RAM, or the shadow harness's scratch copy of the footprint)
//     and on ctx, nothing else: no globals, no runtime calls, no host state.
//   - It returns false, having changed nothing, when it declines a call (huge or special values, a pointer outside
//     plain RAM: the entry checks); the slot's previous function then runs. It returns true when it ran.
//   - EE time is charged where the original charges it: env.checkpoint(32) at each taken backward branch, env.call()
//     at each guest call (8 cycles; ctx->pc set to the callee first). When either returns true (a checkpoint came due)
//     it leaves ctx and RAM exactly as the original has them at that point and returns true: the original's resume
//     entry carries on later.
//   - It leaves ctx as the original does, scratch registers included (the harness compares the whole context), unless
//     its NativeFunction lists a don't-care field with a reason.
//   - Floats run under the game thread's MXCSR (chop + DAZ / FTZ); maths through vu_vec.h only.

#include "ps2_runtime.h"
#include "runtime/ps2_address.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

// The natives' one-instruction helpers (ee_ctx.h, plainRam) must inline: a call per guest instruction costs more than
// the instruction (GCC and MSVC leave them out of line in a big file otherwise).
#if defined(_MSC_VER)
#define KM_NATIVE_INLINE __forceinline
#else
#define KM_NATIVE_INLINE inline __attribute__((always_inline))
#endif

namespace kamite::native
{
    // The guest bytes a call reads or writes, as the function addresses them (before the RAM mask). The harness
    // copies them into its scratch RAM before the native runs and compares them after the original ran.
    struct Footprint
    {
        static constexpr int kMaxRanges = 16;
        struct Range
        {
            uint32_t address;
            uint32_t size;
        };
        Range ranges[kMaxRanges];
        int count = 0;
        bool overflow = false; // more than kMaxRanges: the call is not checked
        void add(uint32_t address, uint32_t size)
        {
            if (count < kMaxRanges)
                ranges[count++] = Range{address, size};
            else
                overflow = true;
        }
    };

    // A recorded footprint (a NativeFunction with footprint == nullptr; rung 3, K's pick): the harness runs the native
    // on its scratch with every first touch of a byte filled from the real RAM and logged; the log is the call's
    // footprint. Ranges are RAM offsets (address & PS2_RAM_MASK). A rerun (an early exit, or shadow_test rerun) starts
    // from the saved bytes: a range it hadn't touched before is filled with zeros and marks it strayed.
    struct Recording
    {
        std::vector<Footprint::Range> ranges;
        std::vector<uint8_t> in;        // each range's bytes as filled (the call's input), in range order
        const uint8_t *real = nullptr;  // the RAM to fill from; nullptr on a rerun
        uint32_t maxBytes = 0;
        uint32_t maxRanges = 0;         // 0 = kMaxRecordedRanges
        uint32_t bytes = 0;
        bool overflow = false;          // more than maxRanges ranges or maxBytes bytes: not checked
        bool strayed = false;           // a rerun touched a byte the first run hadn't
        static constexpr size_t kMaxRecordedRanges = 256;
        void reset(const uint8_t *from, uint32_t limit, uint32_t rangeLimit = 0u)
        {
            ranges.clear();
            in.clear();
            real = from;
            maxBytes = limit;
            maxRanges = rangeLimit;
            bytes = 0;
            overflow = strayed = false;
        }
        // recording.cpp: fill [offset, offset + size) on first touch; mark / unmark the ranges' bytes as present (a
        // rerun marks the saved ranges first; the harness unmarks them after every run).
        void touch(uint8_t *scratch, uint32_t offset, uint32_t size);
        void mark() const;
        void unmark() const;
    };

    struct RealEnv;
    struct ShadowEnv;
    // The original's return address for one of its guest calls (its jal / jalr + 8; for a tail call, its own caller's
    // ra). Every guest call a native makes states it (batch C, K's grill Dec 6): the native's callee sees a trampoline in
    // ra, and the hooks that tell callers apart (the 60 FPS rolls, turns, motion steps ..., the cases' roll track) read
    // the game's own site through kamite::game::guest::siteOf. A type of its own, so it can't be left out or swapped.
    struct Ra
    {
        uint32_t value;
    };
#ifdef KAMITE_RATE_LAB
    extern int g_callInts, g_callFloats; // the argument counts of the guest call being made (native_fuzz.cpp)
#endif
}

namespace kamite::game::guest
{
    // kamite/game/guest_call.cpp: a guest call / a back-edge charge of a native on a fiber (NativeFunction::kGuestCalls).
    void call(kamite::native::RealEnv &env, R5900Context *ctx, uint32_t target, kamite::native::Ra ra, bool indirect);
    void backEdge(kamite::native::RealEnv &env, uint32_t cycles);
    // ... and a hook's host call made by a native (RealEnv::hostCall).
    void hostCall(kamite::native::RealEnv &env, R5900Context *ctx, uint32_t target);
}

namespace kamite::native
{
    // native.cpp: the entry observers of `address` (FunctionHooks::observeEntry), run by a native that runs an observed
    // function inline where the guest call would have entered it (K's pick, Nov 21).
    void runEntryObservers(uint32_t address, uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime);

    // Where a native's memory accesses go: the real RAM (RealEnv) or the shadow scratch (ShadowEnv). Both are the
    // runtime's 128 MB backing: a guest address in plain RAM is ram + (address & PS2_RAM_MASK). New natives reach RAM
    // through env.at(offset, size) (the bytes of one access, offset from plainRam): the real RAM's pointer, or the
    // scratch's with a recorded footprint filled on first touch.
    // PS2X_EE_LOOP_CYCLES, read as the runtime reads it (eeCheckpointFull): what a backward branch's 32 stands for.
    inline uint32_t eeLoopCycles()
    {
        static const uint32_t cycles = [] {
            const char *v = std::getenv("PS2X_EE_LOOP_CYCLES");
            const int n = v && *v ? std::atoi(v) : 32;
            return static_cast<uint32_t>(n < 1 ? 1 : n);
        }();
        return cycles;
    }

    // Both envs can run a native without mid-function checkpoints (NativeFunction::kChargeAtEnd; K's answer 2 on the
    // method, Nov 21): with atEnd set, checkpoint() and call() only add up what the original would charge there (a
    // backward branch's 32 as PS2X_EE_LOOP_CYCLES) and never come due; finish(), after the native ran to its end, charges
    // the sum once and says whether a checkpoint came due (ctx is then the original's at its return: the scheduler resumes
    // the caller at ra). native.cpp and the harness set atEnd and call finish() (runNative below); natives don't.
    struct RealEnv
    {
        uint8_t *ram;
        PS2Runtime *runtime;
        bool atEnd = false;
        uint64_t owed = 0;   // atEnd: cycles summed so far (loops apart)
        uint64_t loops = 0;  // atEnd: backward branches so far
        // kGuestCalls (kamite/game/guest_call.h): the native runs on a fiber; its context.
        bool fiber = false;
        R5900Context *ctx = nullptr;
        bool checkpoint(uint32_t cycles)
        {
            if (atEnd)
            {
                if (cycles == 32u)
                    ++loops;
                else
                    owed += cycles;
                return false;
            }
            if (fiber) // a due back-edge parks the fiber (the thread carries on later): the native goes on
            {
                kamite::game::guest::backEdge(*this, cycles);
                return false;
            }
            return runtime->eeCheckpointDue(cycles);
        }
        // kGuestCalls: a guest call (the jal / jalr; 8 cycles first). The native has set the arguments and sp as the
        // original has them at its call; this returns once the callee has returned (its results in ctx: v0 / v1 / f0 /
        // f1), the fiber parked in between if a checkpoint came due or the callee yielded or waited.
        void callGuest(R5900Context *c, uint32_t target, Ra ra, bool indirect = false, [[maybe_unused]] int ints = 8, [[maybe_unused]] int floats = 0)
        {
#ifdef KAMITE_RATE_LAB
            g_callInts = ints, g_callFloats = floats;
#endif
            kamite::game::guest::call(*this, c, target, ra, indirect);
        }
        // A call the original makes from a hook inside its body, not by a jal (the step hold's repeats:
        // kamite/game/step_hold.h runHeld): nothing charged here; the callee runs to its end (beginHostCall: its
        // checkpoints never unwind, their cycles still charged), as the hook ran it. The native sets the arguments and
        // puts its context back after (game_native.h hostCall).
        void hostCall(R5900Context *c, uint32_t target, [[maybe_unused]] int ints = 8, [[maybe_unused]] int floats = 0)
        {
#ifdef KAMITE_RATE_LAB
            g_callInts = ints, g_callFloats = floats; // the fuzzer compares these arguments (a stale count compared others)
#endif
            kamite::game::guest::hostCall(*this, c, target);
        }
        bool call() // EeScheduler::kGuestDispatchCycles
        {
            if (atEnd)
            {
                owed += 8u;
                return false;
            }
            return runtime->eeCheckpointDue(8u);
        }
        bool finish()
        {
            uint64_t total = owed + loops * eeLoopCycles();
            atEnd = false;
            owed = loops = 0;
            bool due = false;
            while (total != 0u)
            {
                // eeCheckpointDue reads 32 as a loop's PS2X_EE_LOOP_CYCLES: a sum of exactly 32 goes as 31 + 1 then.
                uint32_t part = total > 0x40000000u ? 0x40000000u : static_cast<uint32_t>(total);
                if (part == 32u && eeLoopCycles() != 32u)
                    part = 31u;
                due |= runtime->eeCheckpointDue(part);
                total -= part;
            }
            return due;
        }
        void discard()
        {
            atEnd = false;
            owed = loops = 0;
        }
        uint8_t *at(uint32_t offset, uint32_t) { return ram + offset; }
        // An observed function run inline: its observers first, on the real RAM and context (ctx at its entry).
        void observe(uint32_t address, R5900Context *ctx) { runEntryObservers(address, ram, ctx, runtime); }
    };

    struct ShadowEnv
    {
        uint8_t *ram;
        int dueAt = 0;          // the checkpoint (1-based) that comes due in this run; 0 = none
        int checkpoints = 0;    // checkpoints charged so far
        uint64_t charged = 0;   // their EE cycles
        uint32_t loopCycles = 32u; // what a backward branch's 32 stands for (PS2X_EE_LOOP_CYCLES)
        Recording *record = nullptr; // a recorded footprint: fill on first touch
        bool atEnd = false;     // as RealEnv's: sum, charge once at finish() (one checkpoint)
        uint64_t owed = 0;
        uint8_t *at(uint32_t offset, uint32_t size)
        {
            if (record)
                record->touch(ram, offset, size);
            return ram + offset;
        }
        bool due()
        {
            ++checkpoints;
            return checkpoints == dueAt;
        }
        bool checkpoint(uint32_t cycles)
        {
            if (atEnd)
            {
                owed += cycles == 32u ? loopCycles : cycles;
                return false;
            }
            charged += cycles == 32u ? loopCycles : cycles;
            return due();
        }
        bool call()
        {
            if (atEnd)
            {
                owed += 8u;
                return false;
            }
            charged += 8u;
            return due();
        }
        bool finish()
        {
            charged += owed;
            const bool hadOwed = owed != 0u;
            atEnd = false;
            owed = 0;
            return hadOwed && due();
        }
        void discard()
        {
            atEnd = false;
            owed = 0;
        }
        // The shadow run leaves observers to the real call (they act on the real RAM).
        void observe(uint32_t, R5900Context *) {}
        // kGuestCalls: a guest call (8 cycles). The lockstep harness (shadow.cpp) parks the native here and runs the
        // callee once, for real, inside the original; tools set their own (shadow_test's stub callees).
        // ints / floats: the argument registers the call passes (a0-a3, t0-t3; f12-f19), the ones the harness compares.
        void (*guestCall)(ShadowEnv &env, R5900Context *ctx, uint32_t target, bool indirect, int ints, int floats) = nullptr;
        void *user = nullptr; // guestCall's state
        void callGuest(R5900Context *c, uint32_t target, Ra, bool indirect = false, int ints = 8, int floats = 0)
        {
            charged += 8u;
            ++checkpoints;
            guestCall(*this, c, target, indirect, ints, floats);
        }
        // A hook's host call (RealEnv::hostCall): nothing charged; the lockstep matches it against the original's hook
        // making the same call (kamite/game/step_hold.h inHookCall), not against a jal from its body.
        bool host = false; // the call guestCall is given is a host call
        void hostCall(R5900Context *c, uint32_t target, int ints = 8, int floats = 0)
        {
            host = true;
            guestCall(*this, c, target, false, ints, floats);
            host = false;
        }
    };

    // A context field the comparison leaves out (with the reason, which the summary prints).
    struct DontCare
    {
        uint32_t offset;
        uint32_t size;
        const char *reason;
    };

    struct NativeFunction
    {
        const char *name;      // the recompiled function's name (kamite_functions.csv)
        uint32_t address;      // its entry
        const char *subsystem; // its switch: KAMITE_NATIVE_<SUBSYSTEM> (unset = checked ones, 1 = all, 0 = none)
        bool checked;          // on by default (0 harness mismatches over all cases, replays identical, faster)
        bool (*runReal)(RealEnv &env, R5900Context *ctx);
        bool (*runShadow)(ShadowEnv &env, R5900Context *ctx);
        void (*footprint)(const R5900Context *ctx, Footprint &fp); // nullptr: recorded (Recording; env.at only)
        uint32_t ulps = 0;     // 0 = bit-exact; else a loose function: float words may differ by this many ulps
        uint32_t every = 1;    // the shadow harness checks every Nth call
        const DontCare *dontCare = nullptr;
        int dontCareCount = 0;
        uint32_t maxBytes = 0; // a recorded footprint's limit (0 = 64 KB); more is skipped
        uint32_t flags = 0;    // kRenderPath, kChargeAtEnd
        uint32_t deadStack = 0; // kRenderPath: the bytes below the entry sp that are dead after the call (0 = 64 KB)
        uint32_t returns = kReturnsV0 | kReturnsV1 | kReturnsF0; // kRenderPath: the return registers compared
        uint32_t maxRanges = 0; // a recorded footprint's range limit (0 = Recording::kMaxRecordedRanges); more is skipped
        uint32_t size = 0;      // kGuestCalls: the original's size in bytes (the lockstep shadow knows its calls by ra)

        // K's answer 2 on the method (Nov 21), for render-path natives (packets, object fields: what the game keeps):
        //  - kRenderPath: the harness compares what lasts: guest RAM outside the call's dead stack, v0 / v1's low 64
        //    bits and f0 (the results `returns` names), the callee-saved registers (s0-s7, gp, sp, fp, ra; f20-f31), pc and the
        //    rest of the context, and the EE cycles; the scratch registers (at, a0-a3, t0-t9, k0 / k1, v0 / v1's upper
        //    halves, hi / lo, sa, f1-f19, the FPU accumulator and fcr31, VU0's vf1-vf31 / vi1-vi15 / ACC / Q / P / I
        //    and its status / MAC / clip flags, branch_pc) and the stack below the entry sp are don't-care (lastingContextByte,
        //    deadStackByte). A native still sets everything the original's callers can read.
        //  - kChargeAtEnd: the native runs without mid-function checkpoints, its cycles (the original's own sum)
        //    charged once at its end (RealEnv / ShadowEnv atEnd). A call the original stopped at one of its own
        //    checkpoints can't be compared with a whole run: the harness counts it as interrupted.
        //    Proven by one K build (every .ram.bin identical); else back to the original's checkpoints.
        static constexpr uint32_t kRenderPath = 1u;
        static constexpr uint32_t kChargeAtEnd = 2u;
        //  - kGuestCalls (Native 60 FPS batch 2, claude/native-60-map.md "Batch 2 design"): the native calls recompiled
        //    guest code (env.callGuest). Its real run is on a fiber (kamite/game/guest_call.h) and charges as the
        //    original: 8 cycles before each guest call, 32 at each back-edge (never kChargeAtEnd); a due checkpoint or a
        //    callee that yields or waits parks the fiber, and the thread comes back to it through a return trampoline.
        //    The harness checks it in lockstep (shadow.cpp): segment by segment, each callee run once, for real.
        static constexpr uint32_t kGuestCalls = 4u;
        //  - kRateFix (Native 60 FPS, plan decision 11): the native fixes a 60 FPS rule the original lacks (its [fr] lines
        //    differ from the recompiled code at k > 1). The harness compares it at k = 1 (30 FPS) only, where it is the
        //    decomp's logic; at 60 the cases' 30-vs-60 comparison is its proof.
        static constexpr uint32_t kRateFix = 8u;
        static constexpr uint32_t kDefaultDeadStack = 64u * 1024u;
        // kRenderPath: which of v0 / v1 (their low 64 bits) and f0 are the function's result (a void function: none;
        // the rest of their bytes are scratch then). Default: all three, the conservative reading.
        static constexpr uint32_t kReturnsV0 = 1u, kReturnsV1 = 2u, kReturnsF0 = 4u;
    };

    // kRenderPath: is this byte of R5900Context compared (what lasts after the call), or scratch?
    inline bool lastingContextByte(const NativeFunction &fn, size_t offset)
    {
        auto in = [offset](size_t begin, size_t size) { return offset >= begin && offset < begin + size; };
        constexpr size_t r = offsetof(R5900Context, r), q = sizeof(__m128i);
        if (in(r, 32 * q))
        {
            const size_t reg = (offset - r) / q, byte = (offset - r) % q;
            if (reg == 1u || (reg >= 4u && reg <= 15u) || (reg >= 24u && reg <= 27u)) // at, a0-a3, t0-t7, t8-t9, k0-k1
                return false;
            if (reg == 2u || reg == 3u) // v0 / v1: a return value is the low 64 bits
                return byte < 8u && (fn.returns & (reg == 2u ? NativeFunction::kReturnsV0 : NativeFunction::kReturnsV1));
            return true;
        }
        if (in(offsetof(R5900Context, hi), 8) || in(offsetof(R5900Context, lo), 8) ||
            in(offsetof(R5900Context, hi1), 8) || in(offsetof(R5900Context, lo1), 8) ||
            in(offsetof(R5900Context, sa), 4))
            return false;
        if (in(offsetof(R5900Context, vu0_vf) + sizeof(__m128), 31 * sizeof(__m128))) // vf1-vf31 (vf0 is constant)
            return false;
        if (in(offsetof(R5900Context, vi) + 2, 15 * 2)) // vi1-vi15
            return false;
        if (in(offsetof(R5900Context, vu0_q), 4) || in(offsetof(R5900Context, vu0_p), 4) ||
            in(offsetof(R5900Context, vu0_i), 4) || in(offsetof(R5900Context, vu0_acc), sizeof(__m128)) ||
            in(offsetof(R5900Context, vu0_status), 2) || in(offsetof(R5900Context, vu0_mac_flags), 4) ||
            in(offsetof(R5900Context, vu0_clip_flags), 4) || in(offsetof(R5900Context, vu0_clip_flags2), 4))
            return false;
        if (in(offsetof(R5900Context, f) + 4, 19 * 4)) // f1-f19
            return false;
        if (in(offsetof(R5900Context, f), 4)) // f0: the float return value
            return (fn.returns & NativeFunction::kReturnsF0) != 0u;
        if (in(offsetof(R5900Context, f_acc), 4) || in(offsetof(R5900Context, fcr31), 4))
            return false;
        // The recompiler's last branch: read only while in_delay_slot (an exception in a delay slot), which stays
        // compared (false after a return); the caller's next branch rewrites it.
        if (in(offsetof(R5900Context, branch_pc), 4))
            return false;
        return true;
    }

    // kRenderPath: is this RAM offset in the call's dead stack, the deadStack bytes below the entry sp (sp at entry,
    // `before`)? Its frames and its callees' lie there; nothing reads them after the return.
    inline bool deadStackByte(const NativeFunction &fn, const R5900Context &before, uint32_t offset)
    {
        uint32_t sp;
        std::memcpy(&sp, &before.r[29], 4);
        const uint32_t window = fn.deadStack ? fn.deadStack : NativeFunction::kDefaultDeadStack;
        const uint32_t top = sp & PS2_RAM_MASK;
        return top >= window ? offset - (top - window) < window : offset < top;
    }

    // How native.cpp and the harness run a native: kChargeAtEnd sets the env's atEnd and charges the sum once after a
    // run (a decline charges nothing: the native changed nothing).
    template <class Env>
    inline bool runNative(const NativeFunction &fn, bool (*run)(Env &, R5900Context *), Env &env, R5900Context *ctx)
    {
        env.atEnd = (fn.flags & NativeFunction::kChargeAtEnd) != 0u;
        if (!run(env, ctx))
        {
            env.discard();
            return false;
        }
        if (env.atEnd)
            env.finish();
        return true;
    }

    // Called by each subsystem's register function before install().
    void registerFunction(const NativeFunction &function);

    // The guest address -> offset of a plain-RAM access of `size` bytes, or false for an address the native must decline
    // (scratchpad, I/O, VU memory, BIOS, KSEG2/3, or a range that wraps the backing): what READn / WRITEn take the
    // runtime's slow path for.
    KM_NATIVE_INLINE bool plainRam(uint32_t address, uint32_t size, uint32_t &offset)
    {
        if (Ps2IsSpecialAddress(address) || Ps2IsSpecialAddress(address + size - 1u))
            return false;
        offset = address & PS2_RAM_MASK;
        return offset + size <= PS2_RAM_MASK + 1u;
    }
}
