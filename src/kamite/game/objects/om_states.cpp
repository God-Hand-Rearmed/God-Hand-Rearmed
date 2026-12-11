// The props' states and small ticks, native (Native 60 FPS, family "om_states"): the gimmicks that turn a part when they are
// triggered (doors, flaps), the ones that strike, break or shake, and the one-counter ticks beside them. The decomp's
// src/cod/0017b0d8.c, 0017b2e0.c, 0017e2f8.c, 0017e4c8.c, 00181118.c, 001812b8.c, 00194558.c, 0019b4d0.c, 001a47f8.c, 001a49a8.c,
// 001a5540.c, 001aa478.c, 00114e28.c (func_001AA6C0), 001aafc8.c, 0014ec88.c (func_001ABA20), 0012bfb8.c
// (cEm00_stepMotionCounter), 001b4460.c, 001ad818.c (func_001B54E8).
//
// Frame-rate lines are marked [fr]: the counters step once a 30 FPS frame (kamite/game/handler.h has each rule and the hook it
// stands for). At 30 they are the decomp's lines. A counter's test without a mark has no hook: it runs on every update.

#include "kamite/game/handler.h"

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names).
        constexpr uint32_t kInitMove = 0x1C6988u;       // cOmSub_initMove1_ang(move, self, part, frames, ang[4], 0, f12, f13)
        constexpr uint32_t kSetVibration = 0x1C7D50u;   // cOmSub_setVibration(move, n, n, f12, f13, f14)
        constexpr uint32_t kMove = 0x1C3F38u;           // cOmSub_move(move): 0 when the move is done
        constexpr uint32_t kSeCallFlat = 0x2CB8A0u;     // cSnd_SeCall_2CB8A0(&D_005FEE00, bank, se, -1, -1, 0, 0)
        constexpr uint32_t kSeCall = 0x2CBA48u;         // cSnd_SeCall_2CBA48(&D_005FEE00, bank, se, self, 0, part, 0, 0)
        constexpr uint32_t kSetEffect = 0x306528u;      // SetEffect(kind, effect, self, 0, -1, EFFECT_FOLLOW_OWNER)
        constexpr uint32_t kSetEffectPos = 0x306838u;   // SetEffectPos(kind, effect, 0, &pos, -1, f12 scale)
        constexpr uint32_t kKillEffect = 0x306200u;     // KillEffect(self, kind, effect)
        constexpr uint32_t kKillEffectFlag = 0x3063B8u; // KillEffectWithFlag(self, kind, effect, 30)
        constexpr uint32_t kFlapDone = 0x1A4CF8u;       // func_001A4CF8(self)
        constexpr uint32_t kGuardEnd = 0x180CD8u;       // func_00180CD8(self)
        constexpr uint32_t kGetPlayer = 0x2DB6B0u;      // Getplayer()
        constexpr uint32_t kTouches = 0x1FDD38u;        // func_001FDD38(trigger, player): 1 = touched
        constexpr uint32_t kCheckDamage = 0x1B7380u;    // cOmBase_checkDamage(self, take): 1 = hit
        constexpr uint32_t kMeshColor = 0x1B71A0u;      // cOmBase_setMeshColorFromLayer(self, layer, r, g, b)
        constexpr uint32_t kGetSpeedRate = 0x292F50u;   // cEmManage_GetSpeedRate(&D_005864F0)
        constexpr uint32_t kSetMotionStep = 0x158288u;  // SetMotionStep(self, f12)
        constexpr uint32_t kMotion = 0x2A8578u;         // func_002A8578(self, motion, seq, blend, 0, 0, f12): starts a motion
        constexpr uint32_t kSetMotionInfo = 0x157568u;  // setMotionInfo(self, motion, seq, blend, flags, f12, f13)
        constexpr uint32_t kMoveMotion = 0x157C18u;     // moveMotion(self): nonzero at the motion's end
        constexpr uint32_t kCollActive = 0x1FD668u;     // cDamageUnit_SetDamageCollActive(unit, on)
        constexpr uint32_t kRotVec = 0x150830u;         // VecRotVec(out, in, rot, order)
        constexpr uint32_t kNullRotation = 0x14F9F0u;   // cObjBase_addNullSpeed_Rotation(self, f12)
        constexpr uint32_t kNullSpeed = 0x14F928u;      // cObjBase_addNullSpeed(self, f12)
        constexpr uint32_t kDropParts = 0x1AAB10u;      // func_001AAB10(self)
        constexpr uint32_t kBreakFlags = 0x1B7908u;     // SetField5B0Bit2ClearBit8_1B7908(self)

        constexpr uint32_t kSound = 0x5FEE00u, kEmManage = 0x5864F0u, kPlayerReady = 0x5CB010u; // D_005CB010 (u8)
        constexpr uint32_t kStrikeArg = 0x747B00u, kPhaseTable = 0x3BDB18u;                     // D_00747B00, D_003BDB18
        constexpr uint32_t kNone = 0xFFFFFFFFu;                                                // -1
        constexpr uint32_t kFlags0 = 0x5B0u, kKnock = 0x5C0u;                                  // cOmBase: int, cVec

        struct Function
        {
            const char *name;
            uint32_t address, size, frame, object; // frame: its stack frame; object: the bytes of the object it uses
        };

        template <class Env>
        struct Om : Handler<Env> // PLANTS FROM HERE
        {
            using H = Handler<Env>;
            using H::ctx, H::env, H::obj, H::s, H::self;
            using Handler<Env>::Handler;

            template <class T>
            view::Field<Env, T> f(uint32_t offset) const { return this->template field<T>(offset); }
            uint32_t at32(uint32_t address) const { return this->template mem<uint32_t>(address); }
            uint32_t part(uint32_t i) const { return i < obj().partNum() ? at32(obj().children() + 4u * i) : 0u; } // cOmBase_childAt
            uint32_t inPack(uint32_t offset) const { return at32(obj().pack() + offset) + obj().pack(); } // a file of the object's pack

            void enterPhaseInto(uint8_t phase) const // enterPhase where the code runs straight on into it (F1)
            {
                fallInto(this->env, this->self, phase, true);
                enterPhase(phase);
            }
            void enterPhase(uint8_t phase) const
            {
                obj().phase() = phase;
                obj().step() = uint8_t{0};
                obj().stepArg() = uint8_t{0};
            }
            void enterMode(uint8_t mode) const { this->setState(mode, 0, 0, 0); }
            void breakInto(uint8_t mode) const // setDown
            {
                f<uint32_t>(kFlags0) = f<uint32_t>(kFlags0) | 1u;
                enterMode(mode);
            }
            void indirect(uint32_t target, uint32_t ra, std::initializer_list<Arg> args) const
            {
                int r = ee::a0;
                for (const Arg x : args)
                    ee::setLow64(ctx, r++, x.v);
                env.callGuest(ctx, target, kamite::native::Ra{ra}, true, static_cast<int>(args.size()), 0);
            }
            uint32_t slotThis(uint32_t slot) const // the object as the vtable's slot wants it
            {
                return self + static_cast<uint32_t>(static_cast<int32_t>(this->template mem<int16_t>(obj().vtable() + 8u * slot)));
            }
            uint32_t slotFunction(uint32_t slot) const { return at32(obj().vtable() + 8u * slot + 4u); }

            void flatSound(uint32_t se, uint32_t ra)
            {
                this->call(kSeCallFlat, ra, {word(kSound), word(2u), word(se), word(kNone), word(kNone), word(0u), word(0u)});
            }
            void sound(uint32_t bank, uint32_t se, uint32_t atPart, uint32_t ra)
            {
                this->call(kSeCall, ra, {word(kSound), word(bank), word(se), s(), word(0u), word(atPart), word(0u), word(0u)});
            }
            void followEffect(uint32_t effect, uint32_t ra)
            {
                this->call(kSetEffect, ra, {word(1u), word(effect), s(), word(0u), word(kNone), word(kNone)});
            }
            bool moving(uint32_t move, uint32_t ra) { return this->call(kMove, ra, {word(self + move)}) != 0u; }
            bool motionEnds(uint32_t ra) { return this->call(kMoveMotion, ra, {s()}) != 0u; }
            void nullSpeeds(uint32_t rotationRa, uint32_t speedRa)
            {
                this->call(kNullRotation, rotationRa, {s()}, {1.0f});
                this->call(kNullSpeed, speedRa, {s()}, {1.0f});
            }
            // A countdown's load before a plain - 1 (km_fps60_om_cd_*: countdownLoadAny): one more on the updates that don't count.
            uint32_t raised(uint32_t n) const { return this->held() && n != 0u ? n + 1u : n; }
            // A hit's flash: `left` frames, white on the odd ones and at the end, red on the even ones.
            void flash(uint32_t offset, uint32_t layer, uint32_t whiteRa, uint32_t redRa, uint32_t endRa)
            {
                const auto left = f<uint32_t>(offset);
                const uint32_t seen = raised(left); // [fr]
                if (seen == 0u)
                    return;
                const uint32_t n = seen - 1u;
                left = n;
                if (n != 0u && (n & 1u) == 0u)
                    this->call(kMeshColor, redRa, {s(), word(layer)}, {1.0f, 0.0f, 0.0f});
                else
                    this->call(kMeshColor, n != 0u ? whiteRa : endRa, {s(), word(layer)}, {1.0f, 1.0f, 1.0f});
            }
        };

        // ---- the gimmicks that turn a part ------------------------------------------------------------------------------
        // Each has a step that turns it and one that turns it back: phase 0 starts the turn (90 frames: the swings, two parts
        // at once, and the quarter turns; 12: the flaps), phase 1 waits 7 frames, phase 2 turns, phase 3 holds 15 frames.
        struct Turn
        {
            Function fn;
            bool back;                                // the way back: only when it has turned; else only when it hasn't
            float angle;                              // 0: between the flap's two angles
            uint32_t move, move2;                     // the moves' work (cOmSub; 0: one part)
            uint32_t triggered, timer;                // u8, and u8 `turned` after it; short
            uint32_t startSe, endSe;                  // 0: none
            uint32_t init, shake, init2, shake2;      // the original's return addresses
            uint32_t startRa, go, go2, endRa, doneRa; // ...
        };
        constexpr Turn kTurns[] = {
            {{"func_0017B0D8", 0x17B0D8u, 0x208u, 0x70u, 0x8B0u}, false, -1.3962634f, 0x610u, 0x770u, 0x600u, 0x604u, 0u, 0u,
             0x17B1B4u, 0x17B1D0u, 0x17B1F8u, 0x17B214u, 0u, 0x17B24Cu, 0x17B258u, 0u, 0u},
            {{"func_0017B2E0", 0x17B2E0u, 0x268u, 0x70u, 0x8B0u}, true, 1.3962634f, 0x610u, 0x770u, 0x600u, 0x604u, 0x1Fu, 0x20u,
             0x17B3D0u, 0x17B3ECu, 0x17B414u, 0x17B430u, 0x17B484u, 0x17B494u, 0x17B4A0u, 0x17B4D4u, 0u},
            {{"func_0017E2F8", 0x17E2F8u, 0x1D0u, 0x50u, 0x750u}, false, -1.5707964f, 0x610u, 0u, 0x600u, 0x602u, 0x1Fu, 0x20u,
             0x17E3ACu, 0x17E3D0u, 0u, 0u, 0x17E424u, 0x17E434u, 0u, 0x17E460u, 0u},
            {{"func_0017E4C8", 0x17E4C8u, 0x190u, 0x50u, 0x750u}, true, 1.5707964f, 0x610u, 0u, 0x600u, 0x602u, 0u, 0u,
             0x17E590u, 0x17E5B4u, 0u, 0u, 0u, 0x17E5ECu, 0u, 0u, 0u},
            {{"func_001A47F8", 0x1A47F8u, 0x1B0u, 0x60u, 0x79Eu}, false, 0.0f, 0x600u, 0u, 0x760u, 0x79Cu, 0x85u, 0u,
             0x1A48B4u, 0x1A48D4u, 0u, 0u, 0x1A4918u, 0x1A4930u, 0u, 0u, 0x1A4970u},
            {{"func_001A49A8", 0x1A49A8u, 0x1C8u, 0x60u, 0x79Eu}, true, 0.0f, 0x600u, 0u, 0x760u, 0x79Cu, 0x85u, 0u,
             0x1A4A78u, 0x1A4A98u, 0u, 0u, 0x1A4ADCu, 0x1A4AF4u, 0u, 0u, 0x1A4B34u},
        };
        constexpr uint32_t kFlapFrom = 0x794u, kFlapTo = 0x798u; // float: cOmFlap's angA, angB

        template <class Env>
        void turn(Om<Env> &h, const Turn &t)
        {
            const auto obj = h.obj();
            const auto timer = h.template f<int16_t>(t.timer);
            const auto turned = h.template f<uint8_t>(t.triggered + 1u);
            const bool flap = t.doneRa != 0u;
            switch (obj.phase())
            {
            case 0:
            {
                if (t.back && turned == 0u)
                    return h.enterMode(0);
                if (!t.back && turned == 1u)
                    return;
                float angle = t.angle;
                if (flap)
                {
                    const float from = h.template f<float>(kFlapFrom), to = h.template f<float>(kFlapTo);
                    angle = t.back ? fsub(to, from) : fsub(from, to);
                }
                h.setLocalVec(0u, angle, 0.0f, 0.0f, 1.0f);
                const auto start = [&](uint32_t move, uint32_t part, uint32_t initRa, uint32_t shakeRa) {
                    h.call(kInitMove, initRa, {word(h.self + move), h.s(), word(part), word(flap ? 12u : 90u), word(h.localAddress(0u)), word(0u)}, {0.2f, 0.0f});
                    if (flap)
                        h.call(kSetVibration, shakeRa, {word(h.self + move), word(3u), word(3u)}, {4.0f, 0.0f, 4.0f});
                    else
                        h.call(kSetVibration, shakeRa, {word(h.self + move), word(5u), word(5u)}, {2.0f, 0.5f, 2.0f});
                };
                start(t.move, 0u, t.init, t.shake);
                if (t.move2 != 0u)
                    start(t.move2, 2u, t.init2, t.shake2);
                timer = int16_t{7};
                h.enterPhaseInto(1); // [fr] F1: runs on into it
                [[fallthrough]];
            }
            case 1:
                // [fr] the guard phase 3 has (km_fps60_cd_guard_neg_*): the turn starts on the tick after the wait's last step, as
                // at 30 (half a 30 FPS frame early before; Dec 10, claude/suspicions-map.md)
                if (h.guardLoad(timer, 0, t.timer) < 0)
                {
                    if (flap)
                        h.flatSound(t.startSe, t.startRa);
                    h.enterPhase(2);
                    if (!flap && t.startSe != 0u)
                        h.flatSound(t.startSe, t.startRa);
                }
                h.countDown(timer); // [fr]
                return;
            case 2:
            {
                const bool first = h.moving(t.move, t.go);
                const bool second = t.move2 != 0u && h.moving(t.move2, t.go2);
                if (first || second)
                    return;
                if (t.endSe != 0u)
                    h.flatSound(t.endSe, t.endRa);
                turned = static_cast<uint8_t>(t.back ? 0u : 1u);
                timer = int16_t{15};
                h.template f<uint8_t>(t.triggered) = uint8_t{0};
                return h.enterPhase(3);
            }
            case 3:
                if (h.guardLoad(timer, 0, t.timer) < 0) // [fr]
                {
                    if (flap)
                        h.call(kFlapDone, t.doneRa, {h.s()});
                    h.enterMode(0);
                }
                h.countDown(timer); // [fr]
                return;
            default:
                return;
            }
        }

        // ---- the one with a guard (func_00181118, func_001812B8) -----------------------------------------------------------
        // Mode 0: the phase's handler, a guard point back every 4 frames, a new hit's damage off the guard (hp); at 0 it goes to
        // mode 1, the throw: its arms turn back, then down, with an effect.
        constexpr uint32_t kRegenWait = 0x60Au, kTake = 0x60Cu; // s8; cDamageTake *: the volume that takes the hits
        constexpr uint32_t kJolt = 0x600u, kJoltY = 0x604u;     // short: frames left; float: its height
        template <class Env>
        void guarded(Om<Env> &h)
        {
            const auto obj = h.obj();
            const uint32_t entry = kPhaseTable + 8u * obj.phase(); // EM_PHASE_RUN: {s16 adjust, s16 index, s16 tableOff | the handler}
            const int32_t index = h.template mem<int16_t>(entry + 2u);
            int32_t delta = h.template mem<int16_t>(entry);
            uint32_t handler = h.at32(entry + 4u);
            if (index >= 0)
            {
                const int32_t tableOff = h.template mem<int16_t>(entry + 4u);
                const uint32_t slot = h.at32(h.self + static_cast<uint32_t>(tableOff)) + 8u * static_cast<uint32_t>(index) - 8u;
                handler = h.at32(slot + 4u);
                delta += h.template mem<int16_t>(slot);
            }
            h.indirect(handler, 0x1811ACu, {word(h.self + static_cast<uint32_t>(delta))});

            const auto setHp = [&](int32_t hp) { obj.hp() = static_cast<int16_t>(hp >= obj.hpMax() ? static_cast<int32_t>(obj.hpMax()) : hp); };
            const auto wait = h.template f<int8_t>(kRegenWait);
            h.countDown(wait); // [fr]
            if (wait <= 0)
            {
                wait = int8_t{4};
                setHp(obj.hp() + 1);
            }
            const uint32_t take = h.template f<uint32_t>(kTake);
            if (take != 0u && (h.at32(take + 0x60u) & 1u) != 0u) // hitFlags
            {
                const uint32_t power = h.at32(take + 0x4Cu);
                obj.hitFlash() = 3.0f;
                setHp(static_cast<int32_t>(static_cast<uint32_t>(static_cast<int32_t>(obj.hp())) - power));
                if (obj.hp() <= 0)
                    h.enterMode(1);
                else
                {
                    h.template f<int16_t>(kJolt) = int16_t{8};
                    h.template f<uint32_t>(kJoltY) = h.at32(obj.pos() + 4u);
                }
                h.sound(0u, 10u, 0u, 0x181298u);
            }
            h.call(kGuardEnd, 0x1812A0u, {h.s()});
        }

        constexpr uint32_t kArmMove = 0x610u, kArmWait = 0x608u;        // cOmSub's work; short
        constexpr uint32_t kThrowing = 0x770u, kThrown = 0x771u;        // u8
        constexpr uint32_t kSolidFlags = 0x5B8u;                        // int
        template <class Env>
        void throwArms(Om<Env> &h)
        {
            const auto obj = h.obj();
            const auto wait = h.template f<int16_t>(kArmWait);
            const auto turnArm = [&](uint32_t part, uint32_t frames, float angle, uint32_t ra) {
                h.setLocalVec(0u, 0.0f, 0.0f, angle, 1.0f);
                h.call(kInitMove, ra, {word(h.self + kArmMove), h.s(), word(part), word(frames), word(h.localAddress(0u)), word(0u)}, {0.0f, 0.0f});
            };
            switch (dispatchState(h.self, obj.phase())) // [fr] F1: 0xFF on a held update's tail
            {
            case 0:
                wait = int16_t{10};
                h.template f<uint32_t>(kSolidFlags) = h.template f<uint32_t>(kSolidFlags) & ~0x100u;
                h.template f<uint8_t>(kThrowing) = uint8_t{1};
                h.enterPhaseInto(1); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                if (h.guardLoad(wait, 0, kArmWait) < 0) // [fr] km_fps60_cd_guard_neg_s1_608: the throw on the tick after the wait (Dec 10)
                {
                    turnArm(1u, 10u, 2.0943952f, 0x181374u);
                    h.sound(2u, 0xDCu, h.part(1u), 0x1813BCu);
                    h.enterPhase(2);
                }
                h.countDown(wait); // [fr]
                return;
            case 2:
                if (h.moving(kArmMove, 0x1813D0u))
                    return;
                turnArm(1u, 2u, -0.17453292f, 0x181420u);
                return h.enterPhase(3);
            case 3:
                if (!h.moving(kArmMove, 0x18143Cu))
                {
                    turnArm(2u, 6u, -1.5707964f, 0x18148Cu);
                    h.sound(2u, 0xDDu, h.part(2u), 0x1814D4u);
                    h.sound(2u, 0xDEu, h.part(2u), 0x181518u);
                    h.followEffect(1u, 0x181538u);
                    h.enterPhase(4);
                }
                h.countDown(wait); // [fr]
                return;
            case 4:
                if (h.moving(kArmMove, 0x181560u))
                    return;
                h.template f<uint8_t>(kThrown) = uint8_t{1};
                return h.enterPhase(5);
            case 5:
                return h.enterMode(2);
            default:
                return;
            }
        }

        // ---- the breakable one (func_00194558) ------------------------------------------------------------------------------
        // It breaks (mode 2) when the player touches its trigger or its hp runs out; a hit flashes it for 8 frames.
        template <class Env>
        void breakable(Om<Env> &h)
        {
            constexpr uint32_t kGive = 0x604u, kTrigger = 0x608u, kFlash = 0xAF4u; // cDamageTake *; void *; int
            const auto trigger = h.template f<uint32_t>(kTrigger);
            if (trigger != 0u && h.template mem<uint8_t>(kPlayerReady) != 0u)
            {
                h.call(kGetPlayer, 0x194588u, {});
                const Arg player{ee::u64(h.ctx, ee::v0)};
                if (h.call(kTouches, 0x194594u, {word(trigger), player}) == 1u)
                    h.breakInto(2);
            }
            if (h.call(kCheckDamage, 0x1945CCu, {h.s(), word(h.template f<uint32_t>(kGive))}) == 1u)
            {
                if (h.obj().hp() <= 0)
                    h.breakInto(2);
                else
                {
                    h.sound(2u, 0x8Cu, h.part(1u), 0x19464Cu);
                    h.template f<uint32_t>(kFlash) = 8u;
                }
            }
            h.flash(kFlash, 2u, 0x19468Cu, 0x1946ACu, 0x1946D0u);
        }

        // cOmBase_blinkTick: the same flash on its own.
        template <class Env>
        void blinkTick(Om<Env> &h)
        {
            h.flash(0x9E0u, 1u, 0x1AA4B8u, 0x1AA4D4u, 0x1AA4F4u);
        }

        // cOmTimed_tick: 15 frames, then mode 0. Phase 0 also asks for the lock-on position (vtable slot 16) and drops it.
        template <class Env>
        void timedTick(Om<Env> &h)
        {
            const auto timer = h.template f<int16_t>(0xA90u);
            switch (h.obj().phase())
            {
            case 0:
                h.indirect(h.slotFunction(16u), 0x19B514u, {word(h.slotThis(16u))});
                timer = int16_t{15};
                h.enterPhaseInto(1); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                h.countDown(timer); // [fr]
                if (timer <= 0)
                    h.enterMode(0);
                return;
            default:
                return;
            }
        }

        // ---- the striking one (func_001A5540) -------------------------------------------------------------------------------
        // One attack motion: its damage volume on for 12 frames, off for 58, then on until the motion ends; then mode 1. It also
        // dies when its hp runs out.
        template <class Env>
        void strike(Om<Env> &h)
        {
            constexpr uint32_t kGive = 0x620u, kTakes = 0x624u, kTimer = 0x628u; // cDamageGive *; cDamageTake *; short
            const auto obj = h.obj();
            const auto timer = h.template f<int16_t>(kTimer);
            const auto volume = [&](uint32_t on, uint32_t ra) {
                if (const uint32_t give = h.template f<uint32_t>(kGive); give != 0u)
                    h.call(kCollActive, ra, {word(give), word(on)});
            };
            h.call(kGetSpeedRate, 0x1A5564u, {word(kEmManage)});
            const float rate = h.f0();
            obj.speedRate() = rate;
            h.call(kSetMotionStep, 0x1A5578u, {h.s()}, {rate});
            switch (obj.phase())
            {
            case 0:
                h.indirect(h.slotFunction(14u), 0x1A55D0u, {word(h.slotThis(14u)), word(kStrikeArg)});
                h.indirect(h.slotFunction(15u), 0x1A55E8u, {word(h.slotThis(15u)), word(kStrikeArg)});
                h.call(kMotion, 0x1A5614u, {h.s(), word(h.inPack(0xCu)), word(h.inPack(0x10u)), word(0u), word(0u), word(0u)}, {0.0f});
                h.followEffect(2u, 0x1A5634u);
                volume(1u, 0x1A5648u);
                timer = int16_t{12};
                h.enterPhaseInto(1); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                h.motionEnds(0x1A5664u);
                h.countDown(timer); // [fr]
                if (timer < 0)
                {
                    volume(0u, 0x1A568Cu);
                    timer = int16_t{58};
                    h.enterPhase(2);
                }
                break;
            case 2:
                h.motionEnds(0x1A56A8u);
                h.countDown(timer); // [fr]
                if (timer < 0)
                {
                    volume(1u, 0x1A56D0u);
                    h.enterPhase(3);
                }
                break;
            case 3:
                if (h.motionEnds(0x1A56E8u))
                {
                    const uint32_t knock = h.self + kKnock;
                    h.template f<float>(kKnock) = 0.0f;
                    h.template f<float>(kKnock + 4u) = 0.0f;
                    h.template f<float>(kKnock + 8u) = 10.0f;
                    h.setLocalVec(0u, 0.0f, 0.86f, 0.0f, 1.0f);
                    h.call(kRotVec, 0x1A573Cu, {word(knock), word(knock), word(h.localAddress(0u)), word(0u)});
                    h.enterMode(1);
                }
                break;
            default:
                break;
            }
            if (h.call(kCheckDamage, 0x1A5758u, {h.s(), word(h.template f<uint32_t>(kTakes))}) == 1u && obj.hp() <= 0)
                h.breakInto(1);
        }

        // ---- func_001AA6C0: it breaks apart (effect, two sounds, the parts), 30 and 15 frames later it is back in mode 0 --------
        template <class Env>
        void breakApart(Om<Env> &h)
        {
            const auto timer = h.template f<int16_t>(0x600u);
            switch (dispatchState(h.self, h.obj().phase())) // [fr] F1: 0xFF on a held update's tail
            {
            case 0:
            {
                h.call(kKillEffect, 0x1AA724u, {h.s(), word(11u), word(0u)});
                h.call(kKillEffectFlag, 0x1AA738u, {h.s(), word(3u), word(2u), word(30u)});
                h.indirect(h.slotFunction(16u), 0x1AA750u, {word(h.slotThis(16u))}); // the lock-on position
                const uint32_t from = ee::u32(h.ctx, ee::v0), pos = h.localAddress(0u);
                h.setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f);
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.template mem<uint32_t>(pos + i) = h.at32(from + i);
                h.call(kSetEffectPos, 0x1AA790u, {word(0u), word(7u), word(0u), word(pos), word(kNone)}, {1.0f});
                h.sound(0u, 0x5Bu, h.part(5u), 0x1AA7D8u);
                h.sound(2u, 0x87u, h.part(5u), 0x1AA81Cu);
                h.call(kDropParts, 0x1AA824u, {h.s()});
                h.call(kBreakFlags, 0x1AA82Cu, {h.s()});
                timer = int16_t{30};
                h.enterPhaseInto(1); // [fr] F1: runs on into it
                [[fallthrough]];
            }
            case 1:
                h.countDown(timer); // [fr]
                if (timer <= 0)
                {
                    timer = int16_t{15};
                    h.enterPhase(2);
                }
                return;
            case 2:
                h.countDown(timer); // [fr]
                if (timer <= 0)
                    h.enterPhase(3);
                return;
            case 3:
                return h.enterMode(0);
            default:
                return;
            }
        }

        // ---- func_001AAFC8, func_001ABA20: two motion states of one class, with a countdown before the state ---------------------
        constexpr uint32_t kMotionFlags = 0x9D0u, kMotionWait = 0x9D4u, kMotionCount = 0x9E4u; // int
        template <class Env>
        void motionWait(Om<Env> &h)
        {
            if (const uint32_t n = h.exactLoad(kMotionWait); n != 0u) // [fr]
                h.template f<uint32_t>(kMotionWait) = n - 1u;
        }
        template <class Env>
        void motionThenHold(Om<Env> &h) // plays its motion; once flag 0x80000000 is up it stands still and ends an effect
        {
            const auto obj = h.obj();
            const auto flags = h.template f<uint32_t>(kMotionFlags);
            motionWait(h);
            switch (obj.step())
            {
            case 0:
                flags = flags & 0xBFFFFFFFu;
                h.call(kMotion, 0x1AB060u, {h.s(), word(h.inPack(0xCu)), word(h.inPack(0x6Cu)), word(10u), word(0u), word(0u)}, {0.0f});
                h.nextStepInto(); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                if (h.motionEnds(0x1AB074u) && (flags & 0x80000000u) != 0u)
                {
                    obj.stepArg() = uint8_t{0};
                    h.template f<uint32_t>(kMotionCount) = 0u;
                    h.nextStep();
                }
                return h.nullSpeeds(0x1AB0B0u, 0x1AB0BCu);
            case 2:
            {
                h.call(kSetMotionInfo, 0x1AB0F0u, {h.s(), word(h.inPack(0xCu)), word(0u), word(0u), word(0u)}, {0.0f, 0.0f});
                h.motionEnds(0x1AB0F8u);
                h.nullSpeeds(0x1AB104u, 0x1AB110u);
                const auto count = h.template f<uint32_t>(kMotionCount);
                const uint32_t n = count;
                count = n + 1u; // every update (no hook); only `< 300` is asked
                if (static_cast<int32_t>(n) < 300 && obj.stepArg() == 0u)
                {
                    h.call(kKillEffect, 0x1AB144u, {h.s(), word(10u), word(2u)});
                    obj.stepArg() = static_cast<uint8_t>(obj.stepArg() + 1u);
                }
                return;
            }
            default:
                return;
            }
        }
        template <class Env>
        void motionHeld(Om<Env> &h) // steps 0 / 1 hold a motion's first frame, 2 / 3 play it to its end
        {
            const auto obj = h.obj();
            const auto flags = h.template f<uint32_t>(kMotionFlags);
            motionWait(h);
            switch (obj.step())
            {
            case 0:
                flags = flags & 0xBFFFFFFFu;
                h.call(kSetMotionInfo, 0x1ABAC0u, {h.s(), word(h.inPack(0x40u)), word(h.inPack(0x68u)), word(0u), word(0u)}, {0.0f, 0.0f});
                h.motionEnds(0x1ABAC8u);
                h.nextStepInto(); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                return h.nullSpeeds(0x1ABAE8u, 0x1ABAF4u);
            case 2:
                h.nextStepInto(); // [fr] F1: runs on into it
                [[fallthrough]];
            case 3:
                if (h.motionEnds(0x1ABB08u))
                    h.enterMode(0);
                return h.nullSpeeds(0x1ABB34u, 0x1ABB40u);
            default:
                return;
            }
        }

        // cEm00_stepMotionCounter: plays the motion; phase 2 once the counter has run out.
        template <class Env>
        void motionCounter(Om<Env> &h)
        {
            constexpr uint32_t kCount = 0x984u; // short
            const auto count = h.template f<int16_t>(kCount);
            h.motionEnds(0x1AF644u);
            if (h.guardLoad(count, 1, kCount) <= 0) // [fr]
                h.enterPhase(2);
            h.countDown(count); // [fr]
        }

        // func_001B54E8 (cOmb3, the blade machine, hit): while flag 0x10 is up, part 0 turns 6 degrees one way and back; at 0 its
        // colour is put back. [fr] The turn once a 30 FPS frame (km_fps60_float_add_f0f1) and the end on the tick after the
        // count's last step (km_fps60_cd_guard_s0_644): at 60 the turn ran on every update with the count's parity of the frame,
        // so a hit left the part turned -6 degrees or swung it 12 (Dec 10, claude/suspicions-map.md).
        template <class Env>
        void jitter(Om<Env> &h)
        {
            const auto flags = h.template f<uint32_t>(0x600u);
            const auto left = h.template f<uint16_t>(0x644u);
            if ((flags & 0x10u) == 0u)
                return;
            if (h.guardLoad(static_cast<int16_t>(static_cast<uint16_t>(left)), 1, 0x644u) == 0) // [fr]
            {
                h.call(kMeshColor, 0x1B5530u, {h.s(), word(0u)}, {1.0f, 1.0f, 1.0f});
                flags = flags & ~0x10u;
                return;
            }
            const auto rotY = h.template mem<float>(h.part(0u) + 0x104u);
            if (!h.held()) // [fr]
                rotY = fadd(rotY, (left & 1u) != 0u ? -0.10471976f : 0.10471976f);
            h.countDown(left); // [fr]
        }

        // func_001B4460: a 30-frame shake of the yaw around where it was (4 degrees on odd frames), then mode 2. No calls: no fiber.
        template <class Env>
        bool shakeYaw(Env &env, R5900Context *ctx)
        {
            Om<Env> h(env, ctx, 0u);
            if (!recordAt(h.self, 0x644u, h.at))
                return false;
            const auto obj = h.obj();
            const auto rotY = h.template f<float>(0x104u), baseRotY = h.template f<float>(0x640u);
            const auto left = h.template f<uint32_t>(0x63Cu);
            switch (dispatchState(h.self, obj.phase())) // [fr] F1: 0xFF on a held update's tail
            {
            case 0:
                left = 30u;
                baseRotY = rotY;
                h.phaseInto(uint8_t{1}); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                // [fr] the end on the tick after the count's last step (km_fps60_cd_guard_a0_63c; half a 30 FPS frame early before,
                // Dec 10): the guarded count also gives the frame's yaw, as the original's andi in the beqz's delay slot
                if (const uint32_t seen = static_cast<uint32_t>(h.guardLoad(static_cast<int32_t>(static_cast<uint32_t>(left)), 1, 0x63Cu)); seen != 0u)
                {
                    rotY = fadd(baseRotY, fmul((seen & 1u) != 0u ? 1.0f : 0.0f, 0.06981317f));
                    h.countDown(left); // [fr]
                }
                else
                    obj.phase() = uint8_t{2};
                break;
            case 2:
                obj.mode() = uint8_t{2};
                rotY = baseRotY;
                obj.phase() = uint8_t{0};
                break;
            default:
                break;
            }
            return returnToCaller(ctx);
        }

        // ---- registration ---------------------------------------------------------------------------------------------------
        constexpr Function kGuarded{"func_00181118", 0x181118u, 0x198u, 0x20u, 0x610u}, kThrowArms{"func_001812B8", 0x1812B8u, 0x2F0u, 0x60u, 0x772u},
            kBreakable{"func_00194558", 0x194558u, 0x188u, 0x30u, 0xAF8u}, kTimedTick{"cOmTimed_tick", 0x19B4D0u, 0xB0u, 0x30u, 0xA92u},
            kStrike{"func_001A5540", 0x1A5540u, 0x268u, 0x50u, 0x62Au}, kBlinkTick{"cOmBase_blinkTick", 0x1AA478u, 0x88u, 0x10u, 0x9E4u},
            kBreakApart{"func_001AA6C0", 0x1AA6C0u, 0x1F8u, 0x50u, 0x602u}, kMotionThenHold{"func_001AAFC8", 0x1AAFC8u, 0x1A0u, 0x30u, 0x9E8u},
            kMotionHeld{"func_001ABA20", 0x1ABA20u, 0x138u, 0x30u, 0x9D8u}, kMotionCounter{"cEm00_stepMotionCounter", 0x1AF630u, 0x50u, 0x20u, 0x986u},
            kJitter{"func_001B54E8", 0x1B54E8u, 0xB8u, 0x30u, 0x646u};

        template <class Env, const Function &F, void (*Body)(Om<Env> &)>
        bool onObject(Env &env, R5900Context *ctx)
        {
            Om<Env> h(env, ctx, F.frame);
            if (!h.enter(F.object, F.frame))
                return false;
            Body(h);
            return h.leave();
        }
        template <class Env, int T>
        bool turnOn(Env &env, R5900Context *ctx)
        {
            Om<Env> h(env, ctx, kTurns[T].fn.frame);
            if (!h.enter(kTurns[T].fn.object, kTurns[T].fn.frame))
                return false;
            turn(h, kTurns[T]);
            return h.leave();
        }
        template <const Function &F, void (*Real)(Om<RealEnv> &), void (*Shadow)(Om<ShadowEnv> &)>
        void add()
        {
            kamite::native::registerFunction(handlerNative(F.name, F.address, F.size, "om_states", true, &guest::onFiber<&onObject<RealEnv, F, Real>>,
                                                           &onObject<ShadowEnv, F, Shadow>));
        }
        template <int T>
        void addTurn()
        {
            const Function &f = kTurns[T].fn;
            kamite::native::registerFunction(
                handlerNative(f.name, f.address, f.size, "om_states", true, &guest::onFiber<&turnOn<RealEnv, T>>, &turnOn<ShadowEnv, T>));
        }
    }

    // Family "om_states" (KAMITE_NATIVE_OM_STATES=0 / KAMITE_NATIVE_OFF=om_states: the recompiled functions with their hooks).
    void registerOmStateNatives()
    {
        addTurn<0>();
        addTurn<1>();
        addTurn<2>();
        addTurn<3>();
        addTurn<4>();
        addTurn<5>();
        add<kGuarded, &guarded<RealEnv>, &guarded<ShadowEnv>>();
        add<kThrowArms, &throwArms<RealEnv>, &throwArms<ShadowEnv>>();
        add<kBreakable, &breakable<RealEnv>, &breakable<ShadowEnv>>();
        add<kTimedTick, &timedTick<RealEnv>, &timedTick<ShadowEnv>>();
        add<kStrike, &strike<RealEnv>, &strike<ShadowEnv>>();
        add<kBlinkTick, &blinkTick<RealEnv>, &blinkTick<ShadowEnv>>();
        add<kBreakApart, &breakApart<RealEnv>, &breakApart<ShadowEnv>>();
        add<kMotionThenHold, &motionThenHold<RealEnv>, &motionThenHold<ShadowEnv>>();
        add<kMotionHeld, &motionHeld<RealEnv>, &motionHeld<ShadowEnv>>();
        add<kMotionCounter, &motionCounter<RealEnv>, &motionCounter<ShadowEnv>>();
        add<kJitter, &jitter<RealEnv>, &jitter<ShadowEnv>>();
        {
            kamite::native::NativeFunction fn{"func_001B4460", 0x1B4460u, "om_states", true, &shakeYaw<RealEnv>, &shakeYaw<ShadowEnv>, nullptr};
            fn.flags = kamite::native::NativeFunction::kRenderPath;
            fn.returns = 0u;
            fn.size = 0xC8u;
            kamite::native::registerFunction(fn);
        }
    }
}
