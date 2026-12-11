// The step hold (step_hold.h). Moved from frame_patches.cpp (Dec 6, Native 60 FPS batch B): the same records, the same
// tests in the same order, split into decide / commit; the comments that explain each rule moved with it.

#include "kamite/game/step_hold.h"

#include "kamite/game/frame_rate.h"
#include "kamite/game_layout.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace kamite::game::rate::hold
{
    namespace
    {
        constexpr uint32_t kPressedAt = GameWork::address(GameWork::kPadBtn);
        State g_state;
        int g_hookCalls = 0;

        uint32_t word(const uint8_t *rdram, uint32_t address)
        {
            uint32_t v;
            std::memcpy(&v, rdram + (address & PS2_RAM_MASK), sizeof(v));
            return v;
        }
        void setWord(uint8_t *rdram, uint32_t address, uint32_t v) { std::memcpy(rdram + (address & PS2_RAM_MASK), &v, sizeof(v)); }
        float real(const uint8_t *rdram, uint32_t address)
        {
            float v;
            std::memcpy(&v, rdram + (address & PS2_RAM_MASK), sizeof(v));
            return v;
        }
        float height(const uint8_t *rdram, uint32_t obj) { return real(rdram, word(rdram, obj + 0xF0u) + 4u); }
        uint32_t playerState(const uint8_t *rdram) { return word(rdram, word(rdram, GameWork::address(GameWork::kPlayerObj)) + kState); }
        uint32_t counterOf(const uint8_t *rdram) { return word(rdram, GameWork::address(GameWork::kFrameCount)); }
        // The update after the 30 FPS frame's first (the hold only runs at k > 1, where this is frame_patches' oddHalf).
        bool heldUpdate(uint32_t counter) { return subStepAt(counter) != 0u; }

        // The tick's handler ended on a fall-through store: same mode and phase, the step it stored, nothing after.
        bool fellThrough(uint32_t obj, uint32_t counter, uint32_t before, uint32_t state)
        {
            const auto it = g_state.fallThrough.find(obj);
            return it != g_state.fallThrough.end() && !it->second.phase && it->second.counter + 1u == counter &&
                   (before & 0xFFFFu) == (state & 0xFFFFu) && ((state >> 16) & 0xFFu) == it->second.step;
        }

        // The record of the handler running now, on a tick (else nullptr: a held update's repeats, or no handler).
        HandlerMoves *tickMoves(const uint8_t *rdram, uint32_t obj)
        {
            State &s = g_state;
            if (s.holdCalling || s.handlerDepth <= 0 || obj == 0u || s.handlerStack[s.handlerDepth - 1] != obj)
                return nullptr;
            auto it = s.moves.find(obj);
            return it != s.moves.end() && it->second.counter == counterOf(rdram) ? &it->second : nullptr;
        }

        // The open Turn_dest answer: a turn if the object's heading now has it. Any other change of the heading since (a catch
        // or a snap that set it) ends the frame's turn.
        void settleTurn(const uint8_t *rdram, uint32_t obj, HandlerMoves &m)
        {
            const float now = real(rdram, obj + kHeading);
            const auto at = [now](float heading) { return std::fabs(wrapped(now - heading)) < 0.001f; };
            if (m.turnOpen && m.turnStep != 0.0f && at(m.turnFrom + m.turnStep))
                m.turn = m.turnTo, m.heading = now;
            else if (m.turn != 0.0f && !at(m.heading))
                m.turn = 0.0f;
            m.turnOpen = false;
        }

#include "kamite/fps60_setup_steps.inc"
        // The enemy kinds' (Dispatch::kind): a row per mode function (a phase dispatcher) and phase.
        struct KindSetupSteps
        {
            uint32_t fn, phase, steps;
        };
#include "kamite/fps60_kind_setup_steps.inc"
        // Does a kind's step begin by starting a motion? (fn: the mode's function its dispatch calls)
        bool kindStartsMotion(uint32_t fn, uint32_t state)
        {
            const uint32_t phase = state >> 8 & 0xFFu, step = state >> 16 & 0xFFu;
            const auto *end = std::end(kKindSetupSteps);
            const auto *it = std::lower_bound(std::begin(kKindSetupSteps), end, KindSetupSteps{fn, phase, 0u},
                                              [](const KindSetupSteps &a, const KindSetupSteps &b) { return a.fn != b.fn ? a.fn < b.fn : a.phase < b.phase; });
            return it != end && it->fn == fn && it->phase == phase && step < 32u && (it->steps >> step & 1u) != 0u;
        }
        // A kind's tick ended on a fall-through store (phase or step): the state is still as that store left it (mode,
        // phase, step; the argument byte is the step's data).
        bool kindFellThrough(uint32_t obj, uint32_t counter, uint32_t state)
        {
            const auto it = g_state.fallThrough.find(obj);
            return it != g_state.fallThrough.end() && it->second.counter + 1u == counter && (it->second.state & 0xFFFFFFu) == (state & 0xFFFFFFu);
        }
        // Does an enemy's step begin by starting a motion? (state: mode, phase, step, argument)
        bool startsMotion(uint32_t state)
        {
            const uint32_t mode = state & 0xFFu, phase = state >> 8 & 0xFFu, step = state >> 16 & 0xFFu;
            const uint32_t steps = mode == 0u && phase < std::size(kSetupSteps0)   ? kSetupSteps0[phase]
                                   : mode == 1u && phase < std::size(kSetupSteps1) ? kSetupSteps1[phase]
                                   : mode == 2u && phase < std::size(kSetupSteps2) ? kSetupSteps2[phase]
                                                                                   : 0u;
            return step < 32u && (steps >> step & 1u) != 0u;
        }

        // A hook's host call: the guest function run to its end on the context as the hook found it (a0 / f12 or a0..t2
        // set), the context put back after (game_options.cpp callGuest's way; a hooked function finds its hook by the pc).
        struct HookCall
        {
            HookCall() { ++g_hookCalls; }
            ~HookCall() { --g_hookCalls; }
        };
        template <class Set>
        void hostCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address, Set set)
        {
            if (!runtime || !runtime->hasFunction(address))
                return;
            PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(address);
            if (!fn)
                return;
            const R5900Context saved = *ctx;
            set(ctx);
            ctx->pc = address;
            HookCall marker;
            runtime->eeScheduler().beginHostCall();
            fn(rdram, ctx, runtime);
            runtime->eeScheduler().endHostCall();
            *ctx = saved;
        }

        // The held update's work on the real RAM and context (the hooks).
        struct HookAct
        {
            uint8_t *rdram;
            R5900Context *ctx;
            PS2Runtime *runtime;
            uint32_t obj;
            int fnReg;
            void callsBegin() { heldCalls(true); }
            void callsEnd() { heldCalls(false); }
            uint32_t read32(uint32_t offset) { return word(rdram, obj + offset); }
            void write32(uint32_t offset, uint32_t v) { setWord(rdram, obj + offset, v); }
            void setF32(uint32_t offset, float v) { std::memcpy(rdram + ((obj + offset) & PS2_RAM_MASK), &v, sizeof(v)); }
            void call(uint32_t fn, uint32_t a0, float f12)
            {
                hostCall(rdram, ctx, runtime, fn, [&](R5900Context *c) {
                    SET_GPR_U32(c, 4, a0);
                    c->f[12] = f12;
                });
            }
            void request(const ActionRequest &r)
            {
                hostCall(rdram, ctx, runtime, r.fn, [&](R5900Context *c) {
                    for (int i = 0; i < 7; ++i)
                        SET_GPR_U32(c, 4 + i, r.args[i]);
                });
            }
            void noop() { SET_GPR_U32(ctx, fnReg, kNoOp); }
        };
    }

    State &state() { return g_state; }
    float wrapped(float angle) { return std::remainder(angle, 6.2831853f); }
    bool inHookCall() { return g_hookCalls > 0; }
    uint32_t counterNow(const uint8_t *rdram) { return counterOf(rdram); }

    Plan decide(const Dispatch &d)
    {
        const State &s = g_state;
        Plan p;
        EnemyStep last{}; // a first dispatch of this object: the zeroed record frame_patches' map lookup made
        if (const auto it = s.step.find(d.obj); it != s.step.end())
            last = it->second;
        const uint32_t counter = d.counter;
        bool changed = last.counter + 1u == counter && last.state != d.state;
        // Only a change the object's own handler made is held: at 30 it takes effect the next frame. A change made
        // outside it since (a hit: the damage pass and the update set mode 1 / 2 or a guard's mode 0 reaction before
        // the dispatch) takes effect in the same frame at 30, so it runs now: the reaction's step 0 reads the blow in
        // the hit's own frame (Nov 1, K's demon counters: held, they launched sideways; Nov 3, T1's "Azel sweep
        // broken": Azel's phase 112 step 0 turns toward the attacker, held it found no blow). Until Nov 29 that test
        // was "step 0 with a take, +0x698", but +0x698 is the enemy's take unit for its whole life (func_1FE218 at its
        // set-up, released only by func_00208858 on removal; ELVIS_1MINUTE_30FPS: 0x578140 in every snapshot), so no
        // change into a step 0 was ever held: every new phase of every enemy began a vblank early after a first half
        // (Elvis 0.1 s ahead of the 30 FPS run after 9 s). Gene's dispatcher holds every change (Nov 1).
        if (!d.gene && changed && d.state != last.after)
            changed = false;
        // Gene hit or held (mode 1, func_0011A820; Dec 8): a catch, and the steps his holder writes, come from the holder's handler, after
        // his update: at 30 they take effect the next frame, when the holder's move is done (run on the second half, he was
        // put where the holder had been half a frame before: 0.19 m off in demon Elvis's grab). A hit is written inside his
        // own update, ahead of the dispatch, and takes effect at once.
        if (d.gene && changed && (d.state & 0xFFu) == 1u && d.state != s.geneAtStart)
            changed = false;
        if (changed && d.state == last.after && (d.kind ? kindFellThrough(d.obj, counter, d.state) : fellThrough(d.obj, counter, last.state, d.state)))
            changed = false; // the new step already began on the tick (fall-through): its second half runs now
        // k > 2: held since an earlier update of this 30 FPS frame, so held to its end, unless something outside the handler
        // changed the state since (as above).
        if (last.held && last.counter + 1u == counter && (d.gene || d.state == last.after))
            changed = true;
        p.held = changed && heldUpdate(counter);
        if (!p.held)
            return p;
        // Also when the change set a new motion (Nov 1): at 30 the frame that sets a motion steps it a whole frame
        // (set before moveMotion), so the held update steps it too; skipping it started every such motion half a frame
        // behind (Gene and enemies, all cases). Only the calls the tick's handler made (HandlerMoves, Nov 2); none on
        // record (the first update after a load): moveMotion + both null speeds at 1.0.
        if (const auto rec = s.moves.find(d.obj); rec != s.moves.end() && earlierThisFrame(rec->second.counter, counter))
        {
            p.fromTick = true;
            p.moves = rec->second;
            // Gene's motion step and rate as the tick's handler left them (Nov 4, case 2026-11-03_14-53-38, the phase
            // 59 mash): his update resets +0x5A8 and the step to 1.0 every frame before the dispatcher (func_00123460
            // 0x1236AC, heat level 0) and each handler sets its own again; held, the repeated moveMotion ran at 1.0 and
            // the second-half snap cut the frame. Enemies too (same case after 5e99f09): cEmManage's update hands
            // every enemy its step again before the hold. Same motion only.
            p.setStep = p.moves.stepped && p.moves.motion == d.motion;
            p.ownSpeed = !d.gene && p.moves.ownSpeed;
            p.rootDone = !d.gene && (p.moves.ended || (d.kind ? kindStartsMotion(d.fn, d.state) : startsMotion(d.state)));
            p.turn = d.gene ? 0.0f : p.moves.turn / static_cast<float>(k() - 1u);
            p.follow = d.gene && p.moves.stepped;
        }
        if (!d.gene)
        {
            if (const auto f = s.flags.find(d.obj); !d.kind && f != s.flags.end() && earlierThisFrame(f->second.counter, counter))
            {
                p.enemyFlags = true;
                p.flagsAdd[0] = f->second.added[0];
                p.flagsAdd[1] = f->second.added[1];
            }
        }
        else
        {
            // Gene's per-frame flags +0x15F4 (cleared every frame before his handler; the action chooser sets 0x400 and
            // 0x100 at 0x124108 / 0x1242BC): the "B :Carry" prompt vanished on every held update next to a pickup (Nov
            // 2, K's video; case 2026-11-02_11-38-52 frames 145 and 147: 0x520 -> 0x20). The bits the tick's handler added.
            p.geneFlags = d.obj == s.geneFlagsObj && earlierThisFrame(s.geneFlagsAt, counter) && s.geneFlagsAdded != 0u;
            p.geneFlagsAdd = s.geneFlagsAdded;
            // His update clears the "never clipped" bit (0x1092E0) and func_0011A820 the camera's target, each handler sets them again.
            const bool tick = d.obj == s.geneFlagsObj && earlierThisFrame(s.geneFlagsAt, counter);
            p.geneShown = tick && s.geneShown;
            p.geneAim = tick && (d.state & 0xFFu) == 1u;
            for (int i = 0; i < 2; ++i)
                p.geneAimAt[i] = s.geneAim[i];
            // Gene's slow-motion states call cEmManage_SetSpeedRate every frame (the roulette moves 0.1 / 0.05, the
            // dodge's slow-mo); held, the world ran one update at full speed after each such state change (Nov 1, case
            // shockwave30). The tick's call again.
            p.slowRate = earlierThisFrame(s.slowRateAt, counter) && s.slowRateManager != 0u;
            p.slowManager = s.slowRateManager;
            p.slowValue = s.slowRateValue;
        }
        return p;
    }

    void begin(const Dispatch &d, uint8_t *rdram)
    {
        State &s = g_state;
        const bool held = heldUpdate(d.counter);
        const bool holdGoesOn = held && k() > 2u && decide(d).held; // before the record below replaces the last one
        s.step[d.obj] = EnemyStep{d.state, d.counter, d.motion, d.state, holdGoesOn};
        // The handler about to run (handlerEnd pops it); on a tick its motion calls are recorded for the hold.
        if (s.handlerDepth >= 8)
            s.handlerDepth = 0;
        s.dispatchStack[s.handlerDepth] = d.obj;
        s.kindStack[s.handlerDepth] = d.kind;
        uint32_t &added = s.pressAdded[s.handlerDepth];
        added = 0u;
        if (const auto it = s.press.find(d.obj); it != s.press.end() && it->second.counter + 1u == d.counter)
        {
            const uint32_t pressed = word(rdram, kPressedAt);
            added = it->second.state & ~pressed;
            if (added != 0u)
                setWord(rdram, kPressedAt, pressed | added);
        }
        s.handlerStack[s.handlerDepth++] = held ? 0u : d.obj;
        if (held)
            return;
        if (d.gene)
        {
            s.geneFlagsObj = d.obj;
            s.geneFlagsAt = d.counter;
            s.geneFlagsBefore = word(rdram, d.obj + kGeneFrameFlags);
            s.geneFlagsAdded = 0u;
        }
        else
        {
            s.geneState = playerState(rdram);
            if (!d.kind) // the kinds' update doesn't clear the frame flags: nothing to repeat
            {
                EnemyFlags &f = s.flags[d.obj];
                if (f.counter != d.counter) // a second dispatch in the same update adds to the first's record
                {
                    f = EnemyFlags{d.counter};
                    for (int i = 0; i < 2; ++i)
                        f.before[i] = word(rdram, d.obj + kEnemyFrameFlags[i]);
                }
            }
        }
        HandlerMoves &moves = s.moves[d.obj];
        if (moves.counter != d.counter) // a second dispatch in the same update adds to the first's record
            moves = HandlerMoves{d.counter};
    }

    void heldCalls(bool on) { g_state.holdCalling = on; }

    void afterHeld(const Dispatch &d, uint8_t *rdram)
    {
        if (const uint32_t pressed = word(rdram, kPressedAt); pressed != 0u)
            g_state.press[d.obj] = EnemyStep{pressed, d.counter};
    }

    void upkeep(uint32_t counter)
    {
        if ((counter & 0x3FFu) != 0u)
            return;
        State &s = g_state;
        const uint32_t old = k() > 2u ? k() : 2u; // updates
        for (auto it = s.step.begin(); it != s.step.end();)
            it = counter - it->second.counter > old ? s.step.erase(it) : std::next(it);
        for (auto it = s.moves.begin(); it != s.moves.end();)
            it = counter - it->second.counter > old ? s.moves.erase(it) : std::next(it);
        for (auto it = s.fallThrough.begin(); it != s.fallThrough.end();)
            it = counter - it->second.counter > old ? s.fallThrough.erase(it) : std::next(it);
        for (auto it = s.press.begin(); it != s.press.end();)
            it = counter - it->second.counter > old ? s.press.erase(it) : std::next(it);
        for (auto it = s.flags.begin(); it != s.flags.end();)
            it = counter - it->second.counter > old ? s.flags.erase(it) : std::next(it);
        for (auto it = s.objects.begin(); it != s.objects.end();)
            it = counter - it->second.counter > old ? s.objects.erase(it) : std::next(it);
    }

    void handlerEnd(uint8_t *rdram)
    {
        State &s = g_state;
        if (s.handlerDepth <= 0)
            return;
        const uint32_t counter = counterOf(rdram);
        const uint32_t obj = s.handlerStack[--s.handlerDepth];
        // The press put back for this handler is its alone (Dec 8): everyone else read it on the held update.
        if (uint32_t &added = s.pressAdded[s.handlerDepth]; added != 0u)
        {
            setWord(rdram, kPressedAt, word(rdram, kPressedAt) & ~added);
            added = 0u;
        }
        if (const uint32_t any = s.dispatchStack[s.handlerDepth]; any != 0u)
        {
            auto st = s.step.find(any);
            if (st != s.step.end() && st->second.counter == counter)
                st->second.after = word(rdram, any + kState);
        }
        if (obj != 0u)
        {
            auto mv = s.moves.find(obj);
            if (mv != s.moves.end() && mv->second.counter == counter)
            {
                HandlerMoves &m = mv->second;
                m.stepped = true;
                m.motion = word(rdram, obj + kMotion);
                settleTurn(rdram, obj, m);
                m.heading = real(rdram, obj + kHeading);
                if (playerState(rdram) != s.geneState)
                    m.turn = 0.0f; // it caught Gene: his catch places both
                if (obj == s.geneFlagsObj)
                    m.follow = real(rdram, obj + kGeneFollow);
                // The handler set its height itself after its move (a landing's snap to the floor): not moved again. It caught
                // Gene (his state changed under it): his catch places both, so no further move of its own.
                if (m.ownSpeed)
                {
                    m.ownY = std::fabs(height(rdram, obj) - m.heightAfter) < 0.001f;
                    m.ownSpeed = obj == s.geneFlagsObj || playerState(rdram) == s.geneState;
                }
                std::memcpy(&m.step, rdram + ((obj + kMotionStep) & PS2_RAM_MASK), sizeof(m.step));
                std::memcpy(&m.rate, rdram + ((obj + kSpeedRate) & PS2_RAM_MASK), sizeof(m.rate));
            }
        }
        if (obj != 0u && obj != s.geneFlagsObj)
        {
            auto it = s.flags.find(obj);
            if (it != s.flags.end() && it->second.counter == counter)
                for (int i = 0; i < 2; ++i)
                    it->second.added[i] |= word(rdram, obj + kEnemyFrameFlags[i]) & ~it->second.before[i] & kEnemyFrameMask[i];
        }
        if (obj != 0u && obj == s.geneFlagsObj && s.geneFlagsAt == counter)
        {
            s.geneFlagsAdded = word(rdram, obj + kGeneFrameFlags) & ~s.geneFlagsBefore;
            s.geneShown = (word(rdram, obj + kModelFlags) & kNeverClipped) != 0u;
            for (int i = 0; i < 2; ++i)
                s.geneAim[i] = word(rdram, obj + kGeneAim[i]);
        }
    }

    void dispatchHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int objReg, int fnReg, bool gene, bool kind)
    {
        const uint32_t counter = counterOf(rdram);
        Dispatch d;
        d.obj = GPR_U32(ctx, objReg);
        d.state = word(rdram, d.obj + kState);
        d.motion = word(rdram, d.obj + kMotion);
        d.counter = counter;
        d.gene = gene;
        d.kind = kind;
        d.fn = kind ? GPR_U32(ctx, fnReg) : 0u;
        const Plan p = decide(d);
        begin(d, rdram);
        if (p.held)
        {
            HookAct act{rdram, ctx, runtime, d.obj, fnReg};
            runHeld(p, d.obj, act);
            afterHeld(d, rdram);
        }
        upkeep(counter);
    }

    void motionCalled(uint8_t *rdram, int which, uint32_t obj, float f12)
    {
        HandlerMoves *m = tickMoves(rdram, obj);
        if (!m)
            return;
        if (which == 0)
            m->move = static_cast<uint8_t>(m->move + 1 < 3 ? m->move + 1 : 3);
        else if (which == 1)
        {
            m->rot = static_cast<uint8_t>(m->rot + 1 < 3 ? m->rot + 1 : 3), m->rotF12 = f12;
            settleTurn(rdram, obj, *m);
            m->heading += real(rdram, obj + kRootTurn) * f12;
        }
        else if (which == 3)
        {
            m->byNull = static_cast<uint8_t>(m->byNull + 1 < 3 ? m->byNull + 1 : 3), m->byNullF12 = f12;
            std::memcpy(m->speed, rdram + ((obj + kNullSpeedAt) & PS2_RAM_MASK), sizeof(m->speed));
            m->ownSpeed = m->move != 0u && std::memcmp(m->speed, m->root, sizeof(m->root)) != 0;
        }
        else
        {
            m->null = static_cast<uint8_t>(m->null + 1 < 3 ? m->null + 1 : 3), m->nullF12 = f12;
            std::memcpy(m->speed, rdram + ((obj + kNullSpeedAt) & PS2_RAM_MASK), sizeof(m->speed));
            m->ownSpeed = m->ownY = m->move != 0u && std::memcmp(m->speed, m->root, sizeof(m->root)) != 0;
            m->heightAfter = height(rdram, obj) + m->speed[1] * real(rdram, obj + 0x114u) * f12; // +0x114: the scale's y
        }
    }

    void turnAsked(uint8_t *rdram, float heading, float angle, float most)
    {
        State &s = g_state;
        const uint32_t obj = s.handlerDepth > 0 ? s.handlerStack[s.handlerDepth - 1] : 0u;
        HandlerMoves *m = tickMoves(rdram, obj);
        if (!m || obj == s.geneFlagsObj)
            return;
        settleTurn(rdram, obj, *m);
        if (std::bit_cast<uint32_t>(heading) != word(rdram, obj + kHeading))
            return;
        const auto held = [](float a, float b) { return a > b ? b : a < -b ? -b : a; };
        m->turnOpen = true;
        m->turnFrom = heading;
        m->turnStep = held(angle, most);
        m->turnTo = m->turn + held(wrapped(angle - m->turn), most * static_cast<float>(k())) - m->turnStep;
    }

    void askLater(uint8_t *rdram, uint32_t obj, uint32_t fn)
    {
        if (HandlerMoves *m = tickMoves(rdram, obj))
        {
            m->late = fn;
            std::memcpy(m->lateFrom, rdram + ((obj + 0x490u) & PS2_RAM_MASK), sizeof(m->lateFrom));
        }
    }

    uint32_t frameContact(const uint8_t *rdram, uint32_t record, uint32_t hit)
    {
        const uint32_t counter = counterOf(rdram);
        if (subStepAt(counter) != 0u)
        {
            if (hit != 0u)
                g_state.contact[record] = EnemyStep{hit, counter};
            return 0u;
        }
        const auto it = g_state.contact.find(record);
        return hit != 0u || it == g_state.contact.end() || counter - it->second.counter >= k() ? hit : it->second.state;
    }

    const HandlerMoves *askedOnTick(const uint8_t *rdram, uint32_t obj, uint32_t fn) { return askedOnTickAt(counterOf(rdram), obj, fn); }

    const HandlerMoves *askedOnTickAt(uint32_t counter, uint32_t obj, uint32_t fn)
    {
        const uint32_t sub = subStepAt(counter);
        const auto it = g_state.moves.find(obj);
        return sub != 0u && it != g_state.moves.end() && it->second.counter + sub == counter && it->second.late == fn ? &it->second : nullptr;
    }

    bool inTickHandler(const uint8_t *rdram, uint32_t obj) { return obj != g_state.geneFlagsObj && tickMoves(rdram, obj) != nullptr; }

    void motionMoved(uint8_t *rdram, uint32_t obj, bool ended)
    {
        if (HandlerMoves *m = tickMoves(rdram, obj))
        {
            std::memcpy(m->root, rdram + ((obj + kNullSpeedAt) & PS2_RAM_MASK), sizeof(m->root));
            m->ended = ended;
        }
    }

    void requestMade(uint8_t *rdram, uint32_t fn, const uint32_t args[7])
    {
        State &s = g_state;
        if (s.holdCalling || s.handlerDepth <= 0 || s.handlerStack[s.handlerDepth - 1] == 0u)
            return;
        auto it = s.moves.find(s.handlerStack[s.handlerDepth - 1]);
        if (it == s.moves.end() || it->second.counter != counterOf(rdram) || it->second.requests >= 6u)
            return;
        ActionRequest &r = it->second.request[it->second.requests++];
        r.fn = fn;
        for (int i = 0; i < 7; ++i)
            r.args[i] = args[i];
    }

    void fallThroughStored(uint8_t *rdram, uint32_t obj, uint8_t step, bool phase)
    {
        // The state word as the store leaves it, inside an enemy kind's dispatch of this object (their rule, kindFellThrough).
        const State &st = g_state;
        const bool kind = st.handlerDepth > 0 && st.kindStack[st.handlerDepth - 1] && st.dispatchStack[st.handlerDepth - 1] == obj;
        const uint32_t shift = phase ? 8u : 16u;
        const uint32_t state = kind ? (word(rdram, obj + kState) & ~(0xFFu << shift)) | (static_cast<uint32_t>(step) << shift) : 0u;
        g_state.fallThrough[obj] = StepFallThrough{counterOf(rdram), step, phase, state};
    }

    void slowRateCalled(uint8_t *rdram, uint32_t manager, float value)
    {
        g_state.slowRateAt = counterOf(rdram);
        g_state.slowRateManager = manager;
        g_state.slowRateValue = value;
    }

    void frameStart(const uint8_t *rdram)
    {
        g_state.handlerDepth = 0;
        g_state.geneAtStart = playerState(rdram);
        // The objects dispatched on the update that just ended: their state as this one begins (before the game counts it).
        g_state.objectDepth = 0;
        const uint32_t counter = counterOf(rdram);
        for (auto &[obj, o] : g_state.objects)
            if (o.counter == counter)
            {
                o.begun = word(rdram, obj + kState);
                o.seen = true;
            }
    }

    bool decideObject(const ObjectDispatch &d)
    {
        if (!heldUpdate(d.counter))
            return false;
        const auto it = g_state.objects.find(d.obj);
        if (it == g_state.objects.end() || it->second.counter + 1u != d.counter)
            return false; // not dispatched on the update before (a first dispatch, a stopped object): nothing to hold
        const ObjectStep &last = it->second;
        // The state as this update began: what the handler left, or what whatever updated after it changed it to. A state
        // that changed since in this update (before the dispatch: a hit) runs at once.
        const uint32_t begun = last.seen ? last.begun : last.after;
        if (d.state != begun)
            return false;
        if (last.held) // k > 2: held since an earlier update of this 30 FPS frame
            return true;
        if (d.state == last.state)
            return false;
        // The handler's tick ended on a fall-through store into this phase (same mode) or step (same mode and phase): the new
        // state's first update already ran, as at 30, so its second half runs now.
        if (const auto f = g_state.fallThrough.find(d.obj);
            f != g_state.fallThrough.end() && f->second.counter + 1u == d.counter && d.state == last.after)
        {
            const StepFallThrough &ft = f->second;
            const bool into = ft.phase ? (last.state & 0xFFu) == (d.state & 0xFFu) && (d.state >> 8 & 0xFFu) == ft.step
                                       : (last.state & 0xFFFFu) == (d.state & 0xFFFFu) && (d.state >> 16 & 0xFFu) == ft.step;
            if (into)
                return false;
        }
        return true;
    }

    bool tailHandler(uint32_t fn)
    {
        // The breaks (om_modes, om_breaks, om_big_breaks: the debris move every update), the crusher's press, the four-part gate,
        // cOl2c's throw, cOm59, cOmb3's yaw shake, cOme9's pause (tools: their km_fps60_held_tail_* loads in the tomls).
        static constexpr uint32_t kTails[] = {
            0x172850u, 0x173EC0u, 0x174C88u, 0x175F38u, 0x1775C0u, 0x179470u, 0x17A1E0u, 0x17CAF0u, 0x1812B8u, 0x181CF8u,
            0x186E68u, 0x1881F0u, 0x189818u, 0x18AA60u, 0x18B778u, 0x18C580u, 0x18D370u, 0x18E128u, 0x18F858u, 0x190D28u,
            0x194D10u, 0x195068u, 0x1969D8u, 0x198000u, 0x1994A0u, 0x19B580u, 0x19CA58u, 0x19F588u, 0x1A17C8u, 0x1A2E88u,
            0x1A57A8u, 0x1A7A28u, 0x1AA6C0u, 0x1AF870u, 0x1B4460u, 0x1B4A18u, 0x1B5EA0u, 0x1BC748u, 0x1BE068u, 0x1BE198u,
            0x1BFD28u, 0x1C2DA0u};
        for (const uint32_t t : kTails)
            if (t == fn)
                return true;
        return false;
    }

    void beginObject(const ObjectDispatch &d, bool held, bool tail)
    {
        State &s = g_state;
        s.objects[d.obj] = ObjectStep{d.state, d.counter, d.state, 0u, false, held && k() > 2u};
        if (s.objectDepth >= 8)
            s.objectDepth = 0;
        s.objectTail[s.objectDepth] = held && tail;
        s.objectStack[s.objectDepth++] = d.obj;
    }

    bool heldTail(uint32_t obj)
    {
        const State &s = g_state;
        return s.objectDepth > 0 && s.objectStack[s.objectDepth - 1] == obj && s.objectTail[s.objectDepth - 1];
    }

    void objectHandlerEnd(uint8_t *rdram)
    {
        State &s = g_state;
        if (s.objectDepth <= 0)
            return;
        const uint32_t obj = s.objectStack[--s.objectDepth];
        s.objectTail[s.objectDepth] = false;
        if (const auto it = s.objects.find(obj); it != s.objects.end() && it->second.counter == counterOf(rdram))
            it->second.after = word(rdram, obj + kState);
    }

    void objectDispatchHook(uint8_t *rdram, R5900Context *ctx, int objReg, int fnReg)
    {
        ObjectDispatch d;
        d.obj = GPR_U32(ctx, objReg);
        d.state = word(rdram, d.obj + kState);
        d.counter = counterOf(rdram);
        const bool held = decideObject(d);
        const bool tail = held && tailHandler(GPR_U32(ctx, fnReg));
        beginObject(d, held, tail);
        if (held && !tail)
            SET_GPR_U32(ctx, fnReg, kNoOp);
        upkeep(d.counter);
    }
}
