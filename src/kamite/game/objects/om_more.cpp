// More of the props' updates, native (Native 60 FPS, family "om_states"): weapons, gimmicks and small effects objects. The decomp's
// src/cod files are named at each function; where the compiled code and the decomp's C differ, the code (generated/) is followed.
//
// Frame-rate lines are marked [fr]: the counters step once a 30 FPS frame (kamite/game/handler.h has each rule and the hook it
// stands for). At 30 they are the decomp's lines. A conditional constant patch (recomp/kamite.toml, flag fps60) is a "[fr] const".

#include "kamite/game/handler.h"

#include <iterator>

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::NativeFunction;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names).
        constexpr uint32_t kGetPlayer = 0x2DB6B0u; // Getplayer()
        constexpr uint32_t kLengthSq = 0x1F7E28u;  // capVu0LengthSq(vec): f0
        constexpr uint32_t kSin = 0x1F7EF0u;       // capVu0Sin(angle): f0
        constexpr uint32_t kAdjustTheta = 0x1F7D48u; // Adjust_theta(angle): f0
        constexpr uint32_t kSeCall = 0x2CBA48u;    // cSnd_SeCall_2CBA48(&D_005FEE00, bank, se, self, 0, part, 0, 0)
        constexpr uint32_t kVecLength = 0x101E28u; // Tramp_001F7DF8_00101E28(vec): its length, f0
        constexpr uint32_t kRand = 0x31D020u;      // fRand1_1(): -1 .. 1
        constexpr uint32_t kSetEffect = 0x306528u; // SetEffect(kind, effect, self, 0, -1, EFFECT_FOLLOW_OWNER)
        constexpr uint32_t kSound = 0x5FEE00u;     // D_005FEE00
        constexpr uint32_t kEmManage = 0x5864F0u;  // D_005864F0
        constexpr uint32_t kSpeedRate = 0x292F50u; // cEmManage_GetSpeedRate(&D_005864F0)
        constexpr uint32_t kChkLine = 0x131E10u;   // ChkLine(from, &a, &b, 0, 7, 0, 0, 0, stack...): 1 = hit

        struct Function
        {
            const char *name;
            uint32_t address, size, frame, object; // frame: its stack frame (0: no calls); object: the bytes of the object it uses
        };

        template <class Env>
        struct Om : Handler<Env> // PLANTS FROM HERE
        {
            using H = Handler<Env>;
            using H::ctx, H::env, H::obj, H::s, H::self;
            using Handler<Env>::Handler;

            template <class T>
            view::Field<Env, T> f(uint32_t offset) const { return this->template field<T>(offset); }
            view::Field<Env, uint8_t> u8(uint32_t o) const { return f<uint8_t>(o); }
            view::Field<Env, int8_t> s8(uint32_t o) const { return f<int8_t>(o); }
            view::Field<Env, uint16_t> u16(uint32_t o) const { return f<uint16_t>(o); }
            view::Field<Env, int16_t> s16(uint32_t o) const { return f<int16_t>(o); }
            view::Field<Env, uint32_t> u32(uint32_t o) const { return f<uint32_t>(o); }
            view::Field<Env, int32_t> s32(uint32_t o) const { return f<int32_t>(o); }
            view::Field<Env, float> flt32(uint32_t o) const { return f<float>(o); }
            view::Field<Env, uint32_t> loc32(uint32_t o) const { return this->template local<uint32_t>(o); }
            view::Field<Env, float> locf(uint32_t o) const { return this->template local<float>(o); }
            view::Field<Env, uint32_t> m32(uint32_t address) const { return this->template mem<uint32_t>(address); }
            view::Field<Env, float> memf(uint32_t address) const { return this->template mem<float>(address); }
            uint32_t at32(uint32_t address) const { return this->template mem<uint32_t>(address); }
            // enter3 for a phase the code runs straight on into (F1: the step hold is told, km_fps60_phase_ft_*)
            void enterInto(uint8_t phase, uint8_t step, uint8_t arg) const
            {
                fallInto(this->env, this->self, phase, true);
                enter3(phase, step, arg);
            }
            void enter3(uint8_t phase, uint8_t step, uint8_t arg) const // phase, step, stepArg
            {
                obj().phase() = phase;
                obj().step() = step;
                obj().stepArg() = arg;
            }
            void sound(uint32_t bank, uint32_t se, uint32_t ra)
            {
                this->call(kSeCall, ra, {word(kSound), word(bank), word(se), s(), word(0u), word(0u), word(0u), word(0u)});
            }
            // v.xyz = v.xyz * k, w kept (vmulx.xyz), in memory
            void scaleXyz(uint32_t v, float k) const
            {
                const __m128 a = this->loadVec(v);
                this->storeVec(v, PS2_VBLEND(a, PS2_VMUL(a, _mm_set1_ps(k)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
            }
            // sw zero, 0x104 into arm 1 and arm 2 (parts 1 and 2), where there are such parts
            void zeroArms() const
            {
                if (this->part(1u) != 0u)
                    m32(this->part(1u) + 0x104u) = 0u;
                if (this->part(2u) != 0u)
                    m32(this->part(2u) + 0x104u) = 0u;
            }
            void indirect(uint32_t target, uint32_t ra, std::initializer_list<Arg> args) const
            {
                int r = ee::a0;
                for (const Arg x : args)
                    ee::setLow64(ctx, r++, x.v);
                env.callGuest(ctx, target, kamite::native::Ra{ra}, true, static_cast<int>(args.size()), 0);
            }
            // A virtual call on any object through the entry at `slot` of its vtable (+0x214).
            void virtualCall(uint32_t object, uint32_t slot, uint32_t ra, std::initializer_list<Arg> rest = {})
            {
                const uint32_t vt = at32(object + 0x214u);
                const uint32_t target = at32(vt + 8u * slot + 4u);
                const int32_t delta = this->template mem<int16_t>(vt + 8u * slot);
                ee::setLow64(ctx, ee::a0, word(object + static_cast<uint32_t>(delta)).v);
                int r = ee::a1;
                for (const Arg x : rest)
                    ee::setLow64(ctx, r++, x.v);
                env.callGuest(ctx, target, kamite::native::Ra{ra}, true, 1 + static_cast<int>(rest.size()), 0);
            }
        };

        // ---- func_00178980 (cOl16 topples): the fall's speed w grows, the angle follows; no calls ---------------------------------
        template <class Env>
        void topple(Om<Env> &h)
        {
            const auto w = h.flt32(0x600u), rotX = h.flt32(0x100u);
            const float accel = rate::perFrame(0x3C03126Fu, 0x3B83126Fu, rate::Per::Div), gain = rate::perFrame(0x3C8EFA35u, 0x3C0EFA35u, rate::Per::Div); // [fr] const 0x178984 / 0x1789B4
            const float two = 2.0f, quarter = bitsToFloat(0x3FC90FDBu);
            float v = fadd(w, accel);
            w = v;
            if (fle(two, v))
                w = two;
            const float now = w;
            const float x = fadd(rotX, fmul(fmul(now, now), gain));
            rotX = x;
            if (fle(quarter, x))
                rotX = quarter;
        }

        // ---- func_00172570 (cOl0e): fades by Gene's distance ----------------------------------------------------------------------
        // Phases: 0 starts, 1 waits for Gene within 15, 2 fades out over 61 updates, 3 waits for him beyond 18, 4 fades in (and back
        // to 2 if he comes within 15 again). The count (+0xD94) steps once a 30 FPS frame in 2 and 4.
        template <class Env>
        void fadeByDistance(Om<Env> &h)
        {
            const auto obj = h.obj();
            const auto count = h.s16(0xD94u);
            const auto countU = h.u16(0xD94u);
            const auto tint = h.flt32(0x24Cu);
            h.call(kGetPlayer, 0x17258Cu, {});
            const uint32_t player = ee::u32(h.ctx, ee::v0);
            h.virtualCall(player, 16u, 0x1725A8u);
            const uint32_t from = ee::u32(h.ctx, ee::v0);
            h.virtualCall(h.self, 16u, 0x1725C0u);
            const uint32_t to = ee::u32(h.ctx, ee::v0);
            const uint32_t buf = h.localAddress(0u);
            h.storeVec(buf + 0x10u, _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0)));
            const __m128 a = h.loadVec(from), diff = PS2_VSUB(a, h.loadVec(to));
            const __m128 d = PS2_VBLEND(a, diff, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
            h.storeVec(buf + 0x10u, d);
            h.storeVec(buf, d);
            h.call(kLengthSq, 0x1725E8u, {word(buf)});
            const float dist = ps2FpuSqrt(h.ctx->fcr31, h.f0()); // sqrt.s: the sqrtf call after it needs a NaN, which the EE has none
            float t = 1.0f;
            if (!flt(15.0f, dist))
            {
                if (flt(5.0f, dist))
                    t = FPU_DIV_S(fsub(dist, 5.0f), 10.0f);
                else
                    t = 0.0f;
            }
            const int32_t n = FPU_CVT_W_S(fmul(fsub(1.0f, t), 60.0f)) + 1;
            const int32_t had = count;
            if (had < n)
                count = static_cast<int16_t>(n);
            // One count step and the tint it gives: `in` fades up, else down; the fade is capped at t.
            const auto fade = [&](bool in) {
                h.countUp(countU); // [fr] km_fps60_countup_self
                const int32_t c = static_cast<int16_t>(count);
                float v = FPU_DIV_S(FPU_CVT_S_W(c), 60.0f);
                if (!in)
                    v = fsub(1.0f, v);
                if (flt(t, v))
                    v = t;
                tint = v;
                return c;
            };
            switch (obj.phase())
            {
            case 0:
                h.enterInto(1, 0, 0); // [fr] F1: runs on into it
                [[fallthrough]];
            case 1:
                if (flt(dist, 15.0f))
                {
                    count = int16_t{0};
                    obj.phase() = uint8_t{2};
                    obj.step() = uint8_t{0};
                    obj.stepArg() = uint8_t{0};
                }
                return;
            case 2:
            {
                if (!(fade(false) < 0x3D))
                {
                    h.u32(0x24Cu) = 0u;
                    h.enter3(3, 0, 0);
                }
                return;
            }
            case 3:
                tint = 0.0f;
                if (flt(18.0f, dist))
                {
                    count = int16_t{0};
                    obj.phase() = uint8_t{4};
                    obj.step() = uint8_t{0};
                    obj.stepArg() = uint8_t{0};
                }
                return;
            case 4:
            {
                if (!(fade(true) < 0x3D))
                {
                    obj.phase() = uint8_t{1};
                    tint = 1.0f;
                    obj.step() = uint8_t{0};
                    obj.stepArg() = uint8_t{0};
                }
                if (flt(dist, 15.0f))
                {
                    const uint32_t m = static_cast<uint16_t>(count);
                    obj.step() = uint8_t{0};
                    obj.phase() = uint8_t{2};
                    count = static_cast<int16_t>(0x3Cu - m);
                    obj.stepArg() = uint8_t{0};
                }
                return;
            }
            default:
                return;
            }
        }

        // ---- func_00186398 (cOl40): its shaking part ------------------------------------------------------------------------------
        // Part 5 sways: its position's y and its rotation's x and z follow shakeY / shakeRotX / shakeRotZ times the sine of a phase; the
        // phase advances and the three amplitudes shrink to 0.9 each update (60 FPS: the step and the factor change, constants of
        // 0x1864A0 / 0x1864C0).
        template <class Env>
        void shakePart(Om<Env> &h)
        {
            constexpr uint32_t kPhase = 0xE1Cu, kPosY = 0xDF4u, kAmpY = 0xE10u, kRotX = 0xE00u, kAmpX = 0xE14u, kRotZ = 0xE08u, kAmpZ = 0xE18u; // floats
            constexpr uint32_t kShakePart = 5u;
            if (h.part(kShakePart) == 0u)
                return;
            const uint32_t pos = 0x10u, rot = 0x20u; // the frame's copies: position (w = 1), rotation
            const uint32_t first = h.part(kShakePart);
            h.loc32(pos) = h.at32(first + 0x30u);
            h.loc32(pos + 4u) = h.at32(first + 0x34u);
            h.loc32(pos + 8u) = h.at32(first + 0x38u);
            h.locf(pos + 12u) = 1.0f;
            const uint32_t from = h.part(kShakePart) + 0x100u;
            h.storeVec(h.localAddress(rot), h.loadVec(from));
            const auto sine = [&](uint32_t ra) {
                const float angle = h.flt32(kPhase);
                h.call(kSin, ra, {}, {angle});
                return h.f0();
            };
            float sin = sine(0x18645Cu);
            h.locf(pos + 4u) = fadd(h.flt32(kPosY), fmul(h.flt32(kAmpY), sin));
            sin = sine(0x186478u);
            h.locf(rot) = fadd(h.flt32(kRotX), fmul(h.flt32(kAmpX), sin));
            sin = sine(0x186494u);
            h.locf(rot + 8u) = fadd(h.flt32(kRotZ), fmul(h.flt32(kAmpZ), sin));
            const float step = rate::perFrame(0x3F490FDBu, 0x3EC90FDBu, rate::Per::Div), damp = rate::perFrame(0x3F666666u, 0x3F72DCE9u, rate::Per::Root); // [fr] const 0x1864A0 / 0x1864C0
            const float angle = h.flt32(kPhase);
            h.call(kAdjustTheta, 0x1864C0u, {}, {fadd(angle, step)});
            const float next = h.f0();
            const float y = fmul(h.flt32(kAmpY), damp), x = fmul(h.flt32(kAmpX), damp), z = fmul(h.flt32(kAmpZ), damp);
            h.flt32(kPhase) = next;
            h.flt32(kAmpY) = y;
            h.flt32(kAmpX) = x;
            h.flt32(kAmpZ) = z;
            const uint32_t anchor = h.at32(h.part(kShakePart) + 0xD0u);
            if (anchor != h.localAddress(pos))
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.m32(anchor + i) = h.loc32(pos + i);
            const uint32_t target = h.part(kShakePart) + 0x100u;
            if (target != h.localAddress(rot))
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.m32(target + i) = h.loc32(rot + i);
        }

        // ---- func_0018F618, func_001A6310: a rocking prop (cOmRocker, cOmRockerLow) ----------------------------------------------
        // Phase 0 picks a swing direction from the knock (a unit vector x 0.04 plus a little noise), then it swings 3 times 2 frames:
        // the angle follows the speed, which dies down x 0.9 and turns round; then it is back at rest in mode 0. At k > 1 each update
        // takes its share of the frame's swing; the frame's last update does the rest (F5).
        struct Rocker
        {
            Function fn;
            uint32_t dir, timer, vel; // cVec, short (count after it), float
            uint32_t sound;           // the sound
            uint32_t soundRa, lengthRa, randX, randZ, thetaRa;
        };
        constexpr Rocker kRockers[] = {
            {{"func_0018F618", 0x18F618u, 0x240u, 0x60u, 0x674u}, 0x660u, 0x650u, 0x670u, 7u, 0x18F678u, 0x18F6A8u, 0x18F75Cu, 0x18F770u, 0x18F7BCu},
            {{"func_001A6310", 0x1A6310u, 0x240u, 0x60u, 0x624u}, 0x610u, 0x600u, 0x620u, 0x96u, 0x1A6370u, 0x1A63A0u, 0x1A6454u, 0x1A6468u, 0x1A64B4u},
        };
        constexpr uint32_t kKnockAt = 0x5C0u;
        template <class Env>
        void rock(Om<Env> &h, const Rocker &r)
        {
            const auto obj = h.obj();
            const auto timer = h.u16(r.timer);
            const auto count = h.s16(r.timer + 2u);
            if (obj.phase() != 0u && obj.phase() != 1u)
                return;
            const bool entry = obj.phase() == 0u; // [fr] F5: the swing's first update
            if (entry)
            {
                h.sound(2u, r.sound, r.soundRa);
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.u32(r.dir + i) = h.u32(kKnockAt + i);
                h.call(kVecLength, r.lengthRa, {word(h.self + r.dir)});
                const float length = h.f0();
                if (flt(0.0f, length))
                {
                    const float inv = FPU_DIV_S(1.0f, length);
                    const float x = fmul(h.flt32(r.dir), inv), y = fmul(h.flt32(r.dir + 4u), inv), z = fmul(h.flt32(r.dir + 8u), inv);
                    h.flt32(r.dir) = x;
                    h.flt32(r.dir + 4u) = y;
                    h.flt32(r.dir + 8u) = z;
                }
                else
                {
                    h.flt32(r.dir) = 0.0f;
                    h.flt32(r.dir + 4u) = 0.0f;
                    h.flt32(r.dir + 8u) = 0.0f;
                }
                h.scaleXyz(h.self + r.dir, bitsToFloat(0x3D23D70Au));
                const float noise = bitsToFloat(0x3C23D70Au);
                h.call(kRand, r.randX, {});
                const float rx = h.f0();
                h.flt32(r.dir) = fadd(h.flt32(r.dir), fmul(rx, noise));
                h.call(kRand, r.randZ, {});
                const float rz = h.f0();
                const float z = fadd(h.flt32(r.dir + 8u), fmul(rz, noise));
                timer = uint16_t{2};
                h.flt32(r.vel) = bitsToFloat(0x3CD67750u);
                h.phaseInto(uint8_t{1}); // [fr] F1: runs on into it
                count = int16_t{0};
                h.flt32(r.dir + 8u) = z;
                obj.step() = uint8_t{0};
                obj.stepArg() = uint8_t{0};
            }
            // [fr] F5 (Dec 10): real sub-steps: the angle takes vel / k every update (its first update the frame's share so far:
            // entered on a second half, the whole step), the frame's discrete work (the decay, the timer, the turn round or the end)
            // is its last update's (km_fps60_rocker_swing / _decay / _timer)
            const float share = entry ? rate::shareTo(subStep(h.env)) : rate::perUpdate();
            const float swing = rate::k() > 1u ? fmul(h.flt32(r.vel), share) : static_cast<float>(h.flt32(r.vel));
            h.call(kAdjustTheta, r.thetaRa, {}, {fadd(h.flt32(0x100u), swing)});
            const float angle = h.f0();
            const bool last = subStep(h.env) + 1u == rate::k(); // [fr]
            const float vel = last ? fmul(h.flt32(r.vel), bitsToFloat(0x3F666666u)) : static_cast<float>(h.flt32(r.vel));
            h.flt32(0x100u) = angle;
            if (last) // [fr]
                timer = static_cast<uint16_t>(timer - 1u);
            h.flt32(r.vel) = vel;
            if (static_cast<int16_t>(timer) > 0)
                return;
            if (count < 2)
            {
                count = static_cast<int16_t>(count + 1);
                h.flt32(r.vel) = -vel;
                timer = uint16_t{2};
                obj.phase() = uint8_t{1};
                obj.stepArg() = uint8_t{0};
                obj.step() = uint8_t{0};
                return;
            }
            obj.stepArg() = uint8_t{0};
            h.u32(0x100u) = 0u;
            h.u32(0x108u) = 0u;
            obj.mode() = uint8_t{0};
            obj.phase() = uint8_t{0};
            obj.step() = uint8_t{0};
        }

        // ---- func_001A7A28: a gate with four swinging parts ----------------------------------------------------------------------
        // Steps: 0 finds the floor (a line down 50) and the stop 2 above it, 1 sinks it 0.5 an update to there, 2 starts the swing (func_001A7F58)
        // and a wait, 3 waits (or until +0x614 is 1), 4 lifts it 0.1 an update back to where it was and ends the phase. Every update the
        // parts 1..4 are swung by +0x613: 1 opens them 10 degrees (x the speed rate), 2 holds 60, 3 closes them 5 degrees.
        template <class Env>
        void gate(Om<Env> &h)
        {
            constexpr uint32_t kFloor = 0x61Cu, kStop = 0x620u, kTop = 0x624u, kPhaseN = 0x613u, kSkip = 0x614u, kWait = 0x616u, kHold = 0x618u, kWaitFrom = 0x628u;
            const auto obj = h.obj();
            const auto y = [&]() -> float { return h.memf(h.at32(h.self + 0xF0u) + 4u); }; // the position's y
            switch (dispatchState(h.self, obj.step())) // [fr] F1: 0xFF on a held update's tail
            {
            case 0:
            {
                const uint32_t pos = h.u32(0xF0u);
                h.flt32(kTop) = h.memf(pos + 4u);
                h.u32(0x5A0u) = h.u32(0x5A0u) & 0xFFFFFFFEu;
                if (feq(h.flt32(kStop), 0.0f))
                {
                    const uint32_t from = h.localAddress(0x30u), to = h.localAddress(0x40u);
                    h.storeVec(from, h.loadVec(pos));
                    h.storeVec(to, _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0)));
                    const float d = fsub(h.locf(0x34u), 50.0f);
                    h.loc32(0x20u) = 1u;
                    h.loc32(0x0u) = 0u;
                    h.loc32(0x8u) = 0u;
                    h.loc32(0x10u) = 0u;
                    h.flt32(kFloor) = d;
                    h.locf(0x34u) = d;
                    h.loc32(0x18u) = 0u;
                    const uint32_t hit = h.call(kChkLine, 0x1A7B00u, {word(pos), word(from), word(to), word(0u), word(7u), word(0u), word(0u), word(0u)});
                    if (hit != 0u)
                        h.flt32(kFloor) = h.locf(0x44u);
                    h.flt32(kStop) = fadd(h.flt32(kFloor), 2.0f);
                }
                obj.stepArg() = uint8_t{0};
                h.stepInto(uint8_t{1}); // [fr] F1: runs on into it
                [[fallthrough]];
            }
            case 1:
            {
                const float drop = rate::perFrame(0x3F000000u, 0x3E800000u, rate::Per::Div); // [fr] const 0x1A7B34
                const uint32_t pos = h.u32(0xF0u);
                h.memf(pos + 4u) = fsub(h.memf(pos + 4u), drop);
                if (fle(y(), h.flt32(kStop)))
                {
                    obj.stepArg() = uint8_t{0};
                    obj.step() = uint8_t{2};
                }
                break;
            }
            case 2:
                h.call(0x1A7F58u, 0x1A7B78u, {h.s()});
                {
                    const uint32_t n = static_cast<uint32_t>(h.u8(kPhaseN)) + 1u;
                    const uint16_t wait = h.u16(kWaitFrom);
                    obj.step() = uint8_t{3};
                    h.u16(kWait) = wait;
                    h.u8(kPhaseN) = static_cast<uint8_t>(n);
                }
                obj.stepArg() = uint8_t{0};
                break;
            case 3:
            {
                const auto wait = h.u16(kWait);
                const int32_t left = h.guardLoad(static_cast<int16_t>(wait), 1, kWait); // [fr]
                if (left <= 0 || h.u8(kSkip) == 1u)
                {
                    h.u8(kSkip) = uint8_t{0};
                    obj.step() = uint8_t{4};
                    obj.stepArg() = uint8_t{0};
                }
                h.countDown(wait); // [fr]
                break;
            }
            case 4:
            {
                const float rise = rate::perFrame(0x3DCCCCCDu, 0x3D4CCCCDu, rate::Per::Div); // [fr] const 0x1A7BD4
                const uint32_t pos = h.u32(0xF0u);
                h.memf(pos + 4u) = fadd(h.memf(pos + 4u), rise);
                if (fle(h.flt32(kTop), y()))
                {
                    obj.phase() = uint8_t{0};
                    h.u32(0x5A0u) = h.u32(0x5A0u) | 1u;
                    obj.step() = uint8_t{0};
                    obj.stepArg() = uint8_t{0};
                }
                break;
            }
            default:
                break;
            }
            const uint32_t a = h.part(1u), b = h.part(2u), c = h.part(3u), d = h.part(4u); // the swinging parts: +0x100 x, +0x108 z
            if (a == 0u || b == 0u || c == 0u || d == 0u)
                return;
            const uint32_t n = h.u8(kPhaseN);
            const auto swing = [&](bool open, float step) {
                const float k = step;
                h.call(kSpeedRate, open ? 0x1A7D1Cu : 0x1A7DF4u, {word(kEmManage)});
                float r = h.f0();
                h.memf(a + 0x100u) = open ? fadd(h.memf(a + 0x100u), fmul(r, k)) : fsub(h.memf(a + 0x100u), fmul(r, k));
                h.call(kSpeedRate, open ? 0x1A7D34u : 0x1A7E0Cu, {word(kEmManage)});
                r = h.f0();
                h.memf(b + 0x108u) = open ? fadd(h.memf(b + 0x108u), fmul(r, k)) : fsub(h.memf(b + 0x108u), fmul(r, k));
                h.call(kSpeedRate, open ? 0x1A7D4Cu : 0x1A7E24u, {word(kEmManage)});
                r = h.f0();
                h.memf(c + 0x100u) = open ? fsub(h.memf(c + 0x100u), fmul(r, k)) : fadd(h.memf(c + 0x100u), fmul(r, k));
                h.call(kSpeedRate, open ? 0x1A7D64u : 0x1A7E3Cu, {word(kEmManage)});
                r = h.f0();
                h.memf(d + 0x108u) = open ? fsub(h.memf(d + 0x108u), fmul(r, k)) : fadd(h.memf(d + 0x108u), fmul(r, k));
            };
            if (n == 1u)
            {
                const float open = bitsToFloat(0x3E32B8C2u), full = bitsToFloat(0x403DE44Eu);
                swing(true, open);
                if (fle(full, h.memf(a + 0x100u)))
                {
                    h.memf(a + 0x100u) = full;
                    h.memf(b + 0x108u) = full;
                    h.memf(c + 0x100u) = bitsToFloat(0xC03DE44Eu);
                    h.memf(d + 0x108u) = bitsToFloat(0xC03DE44Eu);
                    h.s16(kHold) = int16_t{60};
                    h.u8(kPhaseN) = static_cast<uint8_t>(h.u8(kPhaseN) + 1u);
                }
            }
            else if (n == 2u)
            {
                const auto left = h.u16(kHold);
                h.countDown(left); // [fr]
                if (static_cast<int16_t>(left) <= 0)
                    h.u8(kPhaseN) = static_cast<uint8_t>(h.u8(kPhaseN) + 1u);
            }
            else if (n == 3u)
            {
                swing(false, bitsToFloat(0x3DB2B8C2u));
                if (fle(h.memf(a + 0x100u), 0.0f))
                {
                    h.memf(a + 0x100u) = 0.0f;
                    h.memf(b + 0x108u) = 0.0f;
                    h.memf(c + 0x100u) = 0.0f;
                    h.memf(d + 0x108u) = 0.0f;
                    h.u8(kPhaseN) = uint8_t{0};
                }
            }
        }

        // ---- func_001B3548 (r505's iron ball in its hole): part 2's x rotation eases back to pi, no calls --------------------------------
        template <class Env>
        void settleBall(Om<Env> &h)
        {
            const float pi = bitsToFloat(0x40490FDBu), limit = bitsToFloat(0x40437A14u);
            const float damp = rate::perFrame(0x3F666666u, 0x3F72DCE9u, rate::Per::Root); // [fr] const 0x1B3580 (sqrt 0.9 at 60)
            const uint32_t part = h.part(2u);
            const float x = fadd(fmul(fsub(h.memf(part + 0x100u), pi), damp), pi);
            h.memf(part + 0x100u) = x;
            if (!fle(limit, x))
                return;
            h.memf(part + 0x100u) = pi;
            h.obj().phase() = uint8_t{2};
        }

        // ---- func_001BF2F0 (the casino's ticket box lid): part 1 turns 10 degrees an update until it is past 0, no calls ----------------
        // Then phase 1 puts a system flag back (D_00747A78 bit 25), clears flag 1 of +0x600 and ends the mode.
        template <class Env>
        void turnLid(Om<Env> &h)
        {
            const auto obj = h.obj();
            if (obj.phase() == 0u)
            {
                if (h.part(1u) == 0u)
                    return;
                const float step = rate::perFrame(0x3E32B8C2u, 0x3DB2B8C2u, rate::Per::Div); // [fr] const 0x1BF368
                h.memf(h.part(1u) + 0x100u) = fadd(h.memf(h.part(1u) + 0x100u), step);
                const float angle = h.memf(h.part(1u) + 0x100u);
                if (!flt(0.0f, angle))
                    return;
                h.m32(h.part(1u) + 0x100u) = 0u;
                obj.phase() = static_cast<uint8_t>(obj.phase() + 1u);
                return;
            }
            if (obj.phase() != 1u)
                return;
            const auto flags = h.m32(0x747A78u);
            flags = flags & 0xFDFFFFFFu;
            obj.mode() = uint8_t{0};
            const auto own = h.u32(0x600u);
            own = own & 0xFFFFFFFEu;
            obj.phase() = uint8_t{0};
        }

        // ---- func_001B76D8: a prop's model update --------------------------------------------------------------------------------
        // While active (flag 1 of +0x5B0) and not asked to stay hidden it is shown (flags2 bit 6 off); the texture scrolls (60 FPS: half a
        // step, km_fps60_model_scroll); if it has moved or turned (or flags2 bit 4 / 3) its parts are recalculated; then it remembers its
        // position (+0x490) and rotation (+0x5D0), and falls out of the world below y = -1000.
        template <class Env>
        void modelUpdate(Om<Env> &h)
        {
            constexpr uint32_t kFlags0 = 0x5B0u, kFlags2 = 0x5B8u, kSeen = 0x490u, kSeenRot = 0x5D0u, kRot = 0x100u, kSystem = 0x747A84u;
            const auto flags2 = h.u32(kFlags2);
            if ((h.u32(kFlags0) & 1u) == 1u && ((flags2 >> 9) & 1u) == 0u && (h.m32(kSystem) & 0x1000000u) == 0u)
                flags2 = flags2 & 0xFFFFFFBFu;
            h.call(0x14E4D0u, 0x1B7754u, {h.s()}, {rate::perUpdate()}); // [fr] km_fps60_model_scroll (1 / k)
            bool changed = ((flags2 >> 4) & 1u) == 1u || ((flags2 >> 3) & 1u) == 1u;
            if (!changed)
            {
                const uint32_t pos = h.u32(0xF0u);
                const auto differs = [&](uint32_t a, uint32_t b) {
                    for (uint32_t i = 0; i < 16u; i += 4u)
                        if (!feq(h.memf(a + i), h.memf(b + i)))
                            return true;
                    return false;
                };
                changed = differs(h.self + kSeen, pos) || differs(h.self + kSeenRot, h.self + kRot);
            }
            if (changed)
            {
                h.call(0x149EB8u, 0x1B786Cu, {h.s()});
                flags2 = flags2 & 0xFFFFFFEFu;
            }
            const uint32_t pos = h.u32(0xF0u);
            if (h.self + kSeen != pos)
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.u32(kSeen + i) = h.m32(pos + i);
            for (uint32_t i = 0; i < 12u; i += 4u)
                h.u32(kSeenRot + i) = h.u32(kRot + i);
            const float height = h.memf(h.u32(0xF0u) + 4u);
            if (flt(height, bitsToFloat(0xC47A0000u)))
                h.call(0x1B79B0u, 0x1B78E8u, {h.s()});
        }

        // ---- func_001CA040: a spinning prop (actor 0x3AA / 0x3AB shrinks part 5; the spin runs for a timer) ------------------------------
        // [fr] the shrink step is a float subtraction taken once a 30 FPS frame (km_fps60_sub_parity_f0f0f1); the timer (+0x684) and the
        // spin are per update in the speed rate, which is per update.
        template <class Env>
        void spinDown(Om<Env> &h)
        {
            constexpr uint32_t kActor = 0x2FEu, kTimer = 0x684u, kRestRot = 0x620u;
            const auto obj = h.obj();
            h.call(kSpeedRate, 0x1CA064u, {word(kEmManage)});
            const float rate = h.f0();
            const uint32_t actor = h.u16(kActor);
            if (actor == 0x3AAu || actor == 0x3ABu)
            {
                const uint32_t part = h.part(5u);
                if (part != 0u)
                {
                    const float k = bitsToFloat(0x3D4CCCCDu);
                    const float c = h.memf(part + 0x110u);
                    const float x = h.held() ? c : fsub(c, k); // [fr]
                    h.memf(part + 0x110u) = x;
                    if (flt(x, k))
                        h.memf(part + 0x110u) = k;
                    const float y = h.memf(part + 0x110u);
                    h.memf(part + 0x114u) = y;
                    h.memf(part + 0x118u) = y;
                }
            }
            if (obj.step() == 0u)
            {
                h.s8(0x531u) = int8_t{-1};
                const uint32_t again = h.u16(kActor);
                if (again != 0x3AEu && again != 0x3B7u)
                    h.call(0x306200u, 0x1CA11Cu, {h.s(), word(8u), word(2u)});
                h.nextStepInto(); // [fr] F1: runs on into it
            }
            const float timer = h.flt32(kTimer);
            if (!flt(0.0f, timer))
                return;
            h.flt32(kTimer) = fsub(timer, rate);
            const uint32_t first = h.obj().partNum() != 0u ? h.at32(h.obj().children()) : 0u;
            if (first == 0u)
                return;
            if (flt(0.0f, h.flt32(kTimer)))
            {
                const float spin = fadd(h.memf(first + 0x104u), fmul(rate, bitsToFloat(0x3F060A92u)));
                h.memf(first + 0x104u) = spin;
                h.call(kAdjustTheta, 0x1CA1B0u, {}, {spin});
                h.memf(first + 0x104u) = h.f0();
            }
            else
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.m32(first + 0x100u + i) = h.u32(kRestRot + i);
        }

        // ---- func_001B4528 (cOmb3, a spinning blade): phases 0..3 -------------------------------------------------------------------
        // 0 picks a wait (0..6 times 10 above its base) and starts the sound, 1 speeds up (x the speed rate and D_007474A0.timeScale) and
        // grows the blade (child 8) to 1, switching the two damage units on, 2 waits, 3 shrinks it to 0.2 with the units off and slows
        // down to a stop. [fr] The two float subtractions of phase 3 are taken once a 30 FPS frame (km_fps60_sub_parity_f0f0f1).
        template <class Env>
        void blade(Om<Env> &h)
        {
            constexpr uint32_t kTimeScale = 0x747A14u, kSpeed = 0x610u, kSpeedMax = 0x60Cu, kAccel = 0x614u, kDecel = 0x618u, kWaitBase = 0x634u,
                               kWait = 0x638u, kHitA = 0x654u, kHitB = 0x658u, kSe = 0x648u;
            constexpr uint32_t kBlade = 8u; // the child that grows (scale.x at +0x110)
            const auto obj = h.obj();
            const auto setUnits = [&](uint32_t on, uint32_t raA, uint32_t raB) {
                if (const uint32_t unit = h.u32(kHitA); unit != 0u)
                    h.call(0x1FD668u, raA, {word(unit), word(on)});
                if (const uint32_t unit = h.u32(kHitB); unit != 0u)
                    h.call(0x1FD668u, raB, {word(unit), word(on)});
            };
            const auto scale = [&](uint32_t child) { return h.memf(child + 0x110u); };
            const uint32_t phase = obj.phase();
            if (phase > 3u)
            {
                h.call(0x1B51B0u, 0x1B48C0u, {h.s()});
                return;
            }
            if (phase == 0u)
            {
                h.flt32(kSpeed) = 0.0f;
                h.call(0x31CEF8u, 0x1B458Cu, {});
                const int64_t roll = static_cast<int64_t>(ee::u64(h.ctx, ee::v0));
                int64_t n = roll < 0 ? 0 : roll;
                if (!(n < 6))
                    n = 6;
                const float base = h.flt32(kWaitBase);
                obj.step() = uint8_t{2};
                h.phaseInto(uint8_t{1}); // [fr] F1: runs on into it
                h.flt32(kWait) = fadd(base, FPU_CVT_S_W(static_cast<int32_t>(n * 10)));
                h.sound(2u, 0xABu, 0x1B45F4u);
                h.u32(kSe) = ee::u32(h.ctx, ee::v0);
            }
            if (phase <= 1u)
            {
                h.call(kSpeedRate, 0x1B4604u, {word(kEmManage)});
                const float rate = h.f0();
                const float speed = fadd(h.flt32(kSpeed), fmul(fmul(h.flt32(kAccel), rate), h.memf(kTimeScale)));
                const float top = h.flt32(kSpeedMax);
                h.flt32(kSpeed) = speed;
                if (fle(top, speed))
                {
                    const uint32_t first = h.part(kBlade); // before the call: the original keeps it in a register
                    h.call(kSpeedRate, 0x1B466Cu, {word(kEmManage)});
                    const float grow = fmul(fmul(h.f0(), bitsToFloat(0x3DCCCCCDu)), h.memf(kTimeScale));
                    scale(first) = fadd(scale(first), grow);
                    if (flt(1.0f, scale(h.part(kBlade))))
                    {
                        scale(h.part(kBlade)) = 1.0f;
                        setUnits(1u, 0x1B471Cu, 0x1B4730u);
                        obj.phase() = uint8_t{2};
                    }
                    h.flt32(kSpeed) = h.flt32(kSpeedMax);
                }
            }
            else if (phase == 2u)
            {
                if (fle(h.flt32(kWait), 0.0f))
                {
                    obj.step() = uint8_t{3};
                    obj.phase() = uint8_t{3};
                }
                else
                {
                    h.call(kSpeedRate, 0x1B4778u, {word(kEmManage)});
                    const float rate = h.f0();
                    h.flt32(kWait) = fsub(h.flt32(kWait), fmul(rate, h.memf(kTimeScale)));
                }
            }
            else
            {
                const float c = scale(h.part(kBlade)), step = bitsToFloat(0x3DCCCCCDu);
                scale(h.part(kBlade)) = h.held() ? c : fsub(c, step); // [fr]
                const float least = bitsToFloat(0x3E4CCCCDu);
                if (flt(scale(h.part(kBlade)), least))
                {
                    scale(h.part(kBlade)) = least;
                    setUnits(0u, 0x1B4860u, 0x1B4874u);
                }
                const float speed = h.flt32(kSpeed), decel = h.flt32(kDecel);
                const float now = h.held() ? speed : fsub(speed, decel); // [fr]
                h.flt32(kSpeed) = now;
                if (fle(now, 0.0f))
                {
                    h.call(0x2CBBA0u, 0x1B48A4u, {word(kSound), word(h.u32(kSe))});
                    h.flt32(kSpeed) = 0.0f;
                    h.u32(kSe) = 0u;
                    obj.mode() = uint8_t{0};
                    obj.phase() = uint8_t{0};
                    obj.step() = uint8_t{0};
                }
            }
            h.call(0x1B51B0u, 0x1B48C0u, {h.s()});
        }

        // ---- func_001B0540 (r505's rolling rock) ---------------------------------------------------------------------------------
        // Its velocity (+0x610) moves it while it rolls (+0x625) or falls (+0x624) and dies down; gravity pulls the velocity's y; it is pushed
        // out of walls and onto the floor (a fall ends with a thud and half the speed there); rolling it hops by the game's frame counter
        // and puffs smoke every 10 updates. [fr] At k > 1 the move, the damping and the gravity are the hooks' (frame_patches.cpp rockStep):
        // one update's share of a 30 FPS frame's, in plain float operators.
        struct RockStep
        {
            float w, rise;
        };
        template <class Env>
        RockStep rockStep(const Om<Env> &h)
        {
            const bool falling = h.u8(0x624u) == 1u, rolling = h.u8(0x625u) == 1u;
            const float k = static_cast<float>(rate::k());
            if (!falling && !rolling)
                return {1.0f / k, 0.0f};
            const float d = falling ? 0.95f : 0.7f, s = rate::root(d), w = (1.0f - s) / (1.0f - d);
            return {w, 0.02f * w * w / (1.0f - s) * (1.0f - 1.0f / (w * k))};
        }
        template <class Env>
        void rollRock(Om<Env> &h)
        {
            constexpr uint32_t kVel = 0x610u, kFalling = 0x624u, kRolling = 0x625u, kSmoke = 0x622u, kDamage = 0x600u, kFrame = 0x7476B0u;
            const bool k1 = rate::k() == 1u;
            h.storeVec(h.localAddress(0u), h.loadVec(h.self + kVel));
            h.loc32(4u) = 0u;
            h.call(kLengthSq, 0x1B056Cu, {word(h.localAddress(0u))});
            const float length = ps2FpuSqrt(h.ctx->fcr31, h.f0()); // the sqrtf call after it needs a NaN, which the EE has none
            if (flt(length, bitsToFloat(0x3CF5C28Fu)))
                h.u8(kRolling) = uint8_t{0};
            if (h.u8(kRolling) == 1u || h.u8(kFalling) == 1u)
            {
                const uint32_t pos = h.u32(0xF0u);
                const __m128 a = h.loadVec(pos), b = h.loadVec(h.self + kVel);
                if (k1)
                    h.storeVec(pos, PS2_VBLEND(a, PS2_VADD(a, b), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)))); // vadd.xyz
                else
                {
                    const RockStep step = rockStep(h); // [fr] km_fps60_rock_move
                    alignas(16) float x[4], y[4];
                    _mm_store_ps(x, a);
                    _mm_store_ps(y, b);
                    for (int i = 0; i < 3; ++i)
                        x[i] += step.w * y[i];
                    x[1] += step.rise;
                    h.storeVec(pos, _mm_load_ps(x));
                }
                const float d = bitsToFloat(h.u8(kFalling) == 1u ? 0x3F733333u : 0x3F333333u);
                const float factor = k1 ? d : rate::root(d); // [fr] km_fps60_rock_damp
                h.scaleXyz(h.self + kVel, factor);
            }
            const float vy = h.flt32(kVel + 4u), pull = bitsToFloat(0xBCA3D70Au);
            h.flt32(kVel + 4u) = k1 ? fadd(vy, pull) : vy + pull * rockStep(h).w; // [fr] km_fps60_rock_gravity
            const uint32_t hit = h.localAddress(0x10u);
            h.storeVec(hit, _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0)));
            if (h.call(0x132DA0u, 0x1B0668u, {h.s(), word(hit), word(0u), word(0u), word(0u), word(0u)}, {bitsToFloat(0x400CCCCDu)}) != 0u)
            {
                h.memf(h.u32(0xF0u)) = h.locf(0x10u);
                const float z = h.locf(0x18u);
                h.memf(h.u32(0xF0u) + 8u) = z;
            }
            h.storeVec(hit, _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0)));
            if (h.call(0x1329C0u, 0x1B06A4u, {h.s(), word(hit), word(0u), word(0u)}, {10.0f}) != 0u)
            {
                if (h.u8(kFalling) != 1u)
                    h.memf(h.u32(0xF0u) + 4u) = fsub(h.locf(0x14u), 0.0f); // retail subtracts a zero
                else if (flt(h.memf(h.u32(0xF0u) + 4u), h.locf(0x14u)))
                {
                    const float half = 0.5f;
                    const float vx = fmul(h.flt32(kVel), half), vz = fmul(h.flt32(kVel + 8u), half);
                    h.u8(kFalling) = uint8_t{0};
                    h.s16(kSmoke) = int16_t{0};
                    h.flt32(kVel) = vx;
                    h.flt32(kVel + 8u) = vz;
                    if (const uint32_t unit = h.u32(kDamage); unit != 0u)
                        h.call(0x1FD668u, 0x1B070Cu, {word(unit), word(1u)});
                    h.call(0x2CB8A0u, 0x1B0734u, {word(kSound), word(2u), word(0x91u), word(0xFFFFFFFFu), word(0xFFFFFFFFu), word(0u), word(0u)});
                    h.call(0x2CB8A0u, 0x1B0754u, {word(kSound), word(2u), word(0x92u), word(0xFFFFFFFFu), word(0xFFFFFFFFu), word(0u), word(0u)});
                }
            }
            if (h.u8(kFalling) != 0u || h.u8(kRolling) != 1u)
                return;
            const float hop = fmul(FPU_CVT_S_W(static_cast<int32_t>(h.m32(kFrame) & 1u)), bitsToFloat(0x3C23D70Au));
            h.memf(h.u32(0xF0u) + 4u) = fadd(h.memf(h.u32(0xF0u) + 4u), hop);
            const auto smoke = h.u16(kSmoke);
            if (h.guardLoad(static_cast<int16_t>(smoke), 1, kSmoke) > 0) // [fr]
                h.countDown(smoke);                                      // [fr]
            else
            {
                h.call(kSetEffect, 0x1B0818u, {word(1u), word(1u), h.s(), word(0u), word(0xFFFFFFFFu), word(0xFFFFFFFFu)});
                smoke = uint16_t{10};
            }
        }

        // ---- cObj_spinAndOfferCut (func_001BF5E0): a prop that turns and offers a cut-scene button -------------------------------------
        // Every update its scale vector's y is turned 6 degrees (3 at 60 FPS) and put back (vtable slots 17 / 15); phase 0 offers the action
        // button (cActionButton_set) when Gene is within 2.5 and faces it, phase 2 waits and goes back to phase 0.
        template <class Env>
        void spinAndOffer(Om<Env> &h)
        {
            constexpr uint32_t kGetScale = 17u, kSetRot = 15u, kLockOn = 16u, kWait = 0x602u, kButton = 0x568288u, kStartCut = 0x1BF7D8u;
            const auto obj = h.obj();
            const uint32_t rot = h.localAddress(0u), arg = h.localAddress(0x10u), diff = h.localAddress(0x20u);
            h.virtualCall(h.self, kGetScale, 0x1BF60Cu);
            h.storeVec(rot, h.loadVec(ee::u32(h.ctx, ee::v0)));
            const float step = rate::perFrame(0x3DD67750u, 0x3D567750u, rate::Per::Div); // [fr] const 0x1BF618
            const float turned = fadd(h.locf(4u), step);
            h.locf(4u) = turned;
            h.call(kAdjustTheta, 0x1BF638u, {}, {turned});
            h.locf(4u) = h.f0();
            h.virtualCall(h.self, kSetRot, 0x1BF654u, {word(rot)});
            switch (obj.phase())
            {
            case 0:
            {
                h.call(kGetPlayer, 0x1BF694u, {});
                h.virtualCall(ee::u32(h.ctx, ee::v0), kLockOn, 0x1BF6A8u);
                const uint32_t playerAt = ee::u32(h.ctx, ee::v0);
                h.virtualCall(h.self, kLockOn, 0x1BF6C0u);
                const uint32_t selfAt = ee::u32(h.ctx, ee::v0);
                h.storeVec(diff, _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0)));
                const __m128 a = h.loadVec(playerAt), d = PS2_VSUB(a, h.loadVec(selfAt));
                const __m128 v = PS2_VBLEND(a, d, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
                h.storeVec(diff, v);
                h.storeVec(arg, v);
                h.call(kLengthSq, 0x1BF6ECu, {word(arg)});
                if (!flt(h.f0(), bitsToFloat(0x40C80000u)))
                    return;
                h.call(kGetPlayer, 0x1BF710u, {});
                h.virtualCall(ee::u32(h.ctx, ee::v0), kLockOn, 0x1BF724u);
                const uint32_t at = ee::u32(h.ctx, ee::v0); // s1 in the original
                h.call(kGetPlayer, 0x1BF72Cu, {});
                h.virtualCall(ee::u32(h.ctx, ee::v0), kGetScale, 0x1BF740u);
                const uint32_t scale = ee::u32(h.ctx, ee::v0);
                h.virtualCall(h.self, kLockOn, 0x1BF758u);
                const uint32_t target = ee::u32(h.ctx, ee::v0);
                const float y = h.memf(scale + 4u);
                if (h.call(0x2DA2D0u, 0x1BF774u, {word(at), word(target)}, {y, bitsToFloat(0x3FB2B8C2u)}) != 0u)
                    h.call(0x1F7858u, 0x1BF7A0u, {word(kButton), word(4u), word(0x28u), word(0u), word(kStartCut), h.s(), word(0u)});
                return;
            }
            case 2:
            {
                const auto wait = h.s16(kWait);
                if (h.guardLoad(wait, 1, kWait) <= 0) // [fr]
                    obj.phase() = uint8_t{0};
                h.countDown(h.u16(kWait)); // [fr]
                return;
            }
            default:
                return;
            }
        }

        // ---- func_001C86E8 (a thrown object): flies by its velocity, falls, stops at what its line hits ------------------------------------
        // Step 0 aims it along its velocity (pitch and yaw into its rotation) and sets its life to 90; step 1 spins child 0, moves it by
        // velocity x the speed rate, pulls the velocity's y down, then traces the line it moved: a hit puts it there (+0.3 up) and ends
        // it (func_001C8DD8), else its life runs down by the rate and ends it at 0. [fr] The pull takes km_fps60_arc_f1f0_s0.
        template <class Env>
        void thrown(Om<Env> &h)
        {
            constexpr uint32_t kVel = 0x610u, kLife = 0x620u, kEnd = 0x1C8DD8u, kWater = 0x1C8E50u;
            const uint32_t to = h.localAddress(0x30u), from = h.localAddress(0x40u), hit = h.localAddress(0x50u), scaled = h.localAddress(0x80u),
                           move = h.localAddress(0x70u);
            const auto obj = h.obj();
            const auto one = _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0));
            h.call(kSpeedRate, 0x1C870Cu, {word(kEmManage)});
            const float rate = h.f0();
            h.storeVec(to, one);
            h.storeVec(from, h.loadVec(h.u32(0xF0u)));
            h.storeVec(hit, one);
            const uint32_t spin = h.obj().partNum() != 0u ? h.at32(h.obj().children()) : 0u;
            const uint32_t step = obj.step();
            if (step > 1u)
                return;
            if (step == 0u)
            {
                const float vx = h.flt32(kVel), vz = h.flt32(kVel + 8u);
                const float len = ps2FpuSqrt(h.ctx->fcr31, fadd(fmul(vx, vx), fmul(vz, vz)));
                h.call(0x1F8180u, 0x1C8784u, {}, {h.flt32(kVel + 4u), len});
                h.flt32(0x100u) = -h.f0();
                h.call(0x1F8180u, 0x1C8798u, {}, {h.flt32(kVel), h.flt32(kVel + 8u)});
                const uint32_t next = static_cast<uint32_t>(obj.step()) + 1u;
                h.flt32(0x104u) = h.f0();
                h.flt32(kLife) = 90.0f;
                h.stepInto(static_cast<uint8_t>(next)); // [fr] F1: runs on into it
                h.u32(0x108u) = 0u;
            }
            if (spin != 0u)
                h.memf(spin + 0x100u) = fadd(h.memf(spin + 0x100u), fmul(rate, bitsToFloat(0x3F5F66F3u)));
            h.storeVec(scaled, h.loadVec(h.self + kVel));
            h.scaleXyz(scaled, rate);
            h.storeVec(move, h.loadVec(scaled));
            h.addXyz(h.u32(0xF0u), move);
            const float g = fmul(rate, bitsToFloat(0x3C54FDF4u));
            const float vy = h.flt32(kVel + 4u);
            const uint32_t pos = h.u32(0xF0u);
            if (rate::k() == 1u)
                h.flt32(kVel + 4u) = fsub(vy, g);
            else // [fr] km_fps60_arc_f1f0_s0 (plain float operators)
            {
                const float lowered = vy - g;
                h.memf(h.u32(0xF0u) + 4u) = h.memf(h.u32(0xF0u) + 4u) + g * rate * static_cast<float>(rate::k() - 1u) * 0.5f;
                h.flt32(kVel + 4u) = lowered;
            }
            if (to != pos)
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.m32(to + i) = h.m32(pos + i);
            h.loc32(0x20u) = 1u;
            h.loc32(0x0u) = 0u;
            h.loc32(0x8u) = 0u;
            h.loc32(0x10u) = 0u;
            h.loc32(0x18u) = 0u;
            if (h.call(kChkLine, 0x1C8898u, {word(from), word(to), word(hit), word(0u), word(7u), word(0x534u), word(0u), word(0u)}) != 0u)
            {
                if (h.u32(0xF0u) != hit)
                    for (uint32_t i = 0; i < 12u; i += 4u)
                        h.m32(h.u32(0xF0u) + i) = h.loc32(0x50u + i);
                const uint32_t at = h.u32(0xF0u);
                h.memf(at + 4u) = fadd(h.memf(at + 4u), bitsToFloat(0x3E99999Au));
                h.call(kEnd, 0x1C88E4u, {h.s()});
                return;
            }
            const float life = fsub(h.flt32(kLife), rate);
            h.flt32(kLife) = life;
            if (fle(life, 0.0f))
                h.call(kEnd, 0x1C890Cu, {h.s()});
            h.call(kWater, 0x1C8914u, {h.s()});
        }

        // ---- func_001BBC08: a thing that is knocked off and falls away ---------------------------------------------------------------
        // Step 0 / 1 sink it 0.1 an update for 14 updates; 2 starts the throw (sound, a sideways speed, up and back); 3 moves it by that speed
        // (cObjBase_MoveByNullSpeed), turns it, slows the speed 0.02, fades it out in the last 14 updates (a sound at the end of +0x56A's
        // 15) and, when the 30 counts (+0x568) are done, ends the mode (mode 1). [fr] consts 0x1BBC6C, 0x1BBD24, 0x1BBD38, 0x1BBD44,
        // 0x1BBD80; the counts step once a 30 FPS frame; the move on the 30 FPS arc.
        template <class Env>
        void fallAway(Om<Env> &h)
        {
            constexpr uint32_t kCount = 0x568u, kBlink = 0x56Au, kNullSpeed = 0x330u, kTintW = 0x24Cu, kObjFlags = 0x250u;
            const auto obj = h.obj();
            const auto count = h.s16(kCount);
            const auto countU = h.u16(kCount);
            const auto blink = h.u16(kBlink);
            const uint32_t step = obj.step();
            if (step > 3u)
                return;
            if (step == 0u)
            {
                count = int16_t{14};
                h.stepInto(static_cast<uint8_t>(step + 1u)); // [fr] F1: runs on into it
            }
            if (step <= 1u)
            {
                const uint32_t pos = h.u32(0xF0u);
                h.memf(pos + 4u) = fsub(h.memf(pos + 4u), rate::perFrame(0x3DCCCCCDu, 0x3D4CCCCDu, rate::Per::Div)); // [fr] const 0x1BBC6C
                if (h.guardLoad(count, 1, kCount) != 0) // [fr]
                    h.countDown(countU);                // [fr]
                else
                    obj.step() = static_cast<uint8_t>(obj.step() + 1u);
                return;
            }
            if (step == 2u)
            {
                count = int16_t{0x1E};
                blink = uint16_t{0xF};
                h.sound(0u, 0x110u, 0x1BBCD8u);
                h.call(kRand, 0x1BBCE0u, {});
                const uint32_t next = static_cast<uint32_t>(obj.step()) + 1u;
                const float x = fmul(h.f0(), bitsToFloat(0x3E4CCCCDu));
                h.flt32(kNullSpeed + 4u) = bitsToFloat(0x3DCCCCCDu);
                h.flt32(kNullSpeed) = x;
                h.flt32(kNullSpeed + 8u) = bitsToFloat(0xBDCCCCCDu);
                h.stepInto(static_cast<uint8_t>(next)); // [fr] F1: runs on into it
            }
            const float yaw = h.flt32(0x104u);
            // [fr] the arc (Dec 9; frame_patches.cpp basinArc): k plain parts of "move by the speed, then slow it by g" fall
            // g (k - 1) / (2k) a frame behind the 30 FPS frame's one move; the move takes the speed + that for its update, then
            // the speed is put back as it was
            uint32_t speed[3] = {};
            if (rate::k() > 1u)
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    speed[i] = h.u32(kNullSpeed + 4u * i);
                    h.flt32(kNullSpeed + 4u * i) = h.flt32(kNullSpeed + 4u * i) + bitsToFloat(0x3CA3D70Au) * rate::arcTerm() * rate::updates();
                }
            h.call(0x14FA60u, 0x1BBD34u, {h.s()}, {yaw, rate::perFrame(0x3F800000u, 0x3F000000u, rate::Per::Div)}); // [fr] const 0x1BBD24
            if (rate::k() > 1u)
                for (uint32_t i = 0; i < 3u; ++i)
                    h.u32(kNullSpeed + 4u * i) = speed[i];
            h.flt32(0x100u) = fadd(h.flt32(0x100u), rate::perFrame(0xBE32B8C2u, 0xBDB2B8C2u, rate::Per::Div));       // [fr] const 0x1BBD38
            {
                const __m128 v = h.loadVec(h.self + kNullSpeed);
                const float slow = rate::perFrame(0x3CA3D70Au, 0x3C23D70Au, rate::Per::Div); // [fr] const 0x1BBD44
                h.storeVec(h.self + kNullSpeed, PS2_VBLEND(v, PS2_VSUB(v, _mm_set1_ps(slow)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
            }
            if (count < 0xF)
            {
                const float tint = fsub(h.flt32(kTintW), rate::perFrame(0x3DCCCCCDu, 0x3D4CCCCDu, rate::Per::Div)); // [fr] const 0x1BBD80
                const uint32_t flags = h.u32(kObjFlags);
                h.u32(kObjFlags) = flags | 0x10u;
                h.flt32(kTintW) = tint;
                if (fle(tint, bitsToFloat(0x3E19999Au)))
                {
                    h.flt32(kTintW) = 0.0f;
                    h.u32(kObjFlags) = (flags | 0x12u) & 0xFFFFFFEFu;
                }
            }
            if (static_cast<int16_t>(blink) != 0)
            {
                h.countDown(blink); // [fr]
                if (static_cast<uint16_t>(blink) << 16 == 0u)
                    h.sound(0u, 0x32u, 0x1BBE10u);
            }
            if (h.guardLoad(count, 1, kCount) != 0) // [fr]
                h.countDown(countU);                // [fr]
            else
            {
                obj.step() = uint8_t{0};
                obj.mode() = uint8_t{1};
            }
        }

        // ---- func_001AC370 (cOmFadeProp): which of its five meshes show, and their colours ---------------------------------------------
        // State 0 shows mesh 1 while inactive, else mesh 2 / 3 / 4 by the damage taken (< 20, < 40, more; mesh 5 in red when dead); state 1
        // fades mesh 2 in over mesh 1 and activates it, state 2 the other way. The colours of 2..4 follow the hp. [fr] The fades' steps
        // (consts 0x1AC59C, 0x1AC66C) are halved at 60.
        template <class Env>
        void fadeMeshes(Om<Env> &h)
        {
            constexpr uint32_t kState = 0x608u, kAlpha = 0x604u, kActive = 0x60Cu, kTake = 0x624u, kDamage = 0x618u;
            constexpr uint32_t kDisp = 0x1B7280u, kAlphaOf = 0x1B7220u, kColor = 0x1B71A0u; // (self, layer, on) / (self, layer, f12) / (self, layer, r, g, b)
            const auto obj = h.obj();
            const auto disp = [&](uint32_t layer, uint32_t on, uint32_t ra) { h.call(kDisp, ra, {h.s(), word(layer), word(on)}); };
            const auto alphaOf = [&](uint32_t layer, float alpha, uint32_t ra) { h.call(kAlphaOf, ra, {h.s(), word(layer)}, {alpha}); };
            const auto color = [&](uint32_t layer, float r, float g, float b, uint32_t ra) { h.call(kColor, ra, {h.s(), word(layer)}, {r, g, b}); };
            const int32_t state = h.s32(kState);
            const uint32_t active = h.u8(kActive);
            if (state == 0)
            {
                if (active == 0u)
                {
                    disp(1u, 1u, 0x1AC3DCu);
                    disp(2u, 0u, 0x1AC3ECu);
                    disp(3u, 0u, 0x1AC3FCu);
                    disp(4u, 0u, 0x1AC4C4u);
                    disp(5u, 0u, 0x1AC4D4u);
                }
                else
                {
                    disp(1u, 0u, 0x1AC418u);
                    if (obj.hp() > 0)
                    {
                        const int32_t taken = h.s32(kDamage);
                        if (taken < 20)
                        {
                            disp(2u, 1u, 0x1AC43Cu);
                            disp(3u, 0u, 0x1AC44Cu);
                            disp(4u, 0u, 0x1AC4C4u);
                        }
                        else if (taken < 40)
                        {
                            disp(2u, 0u, 0x1AC474u);
                            disp(3u, 1u, 0x1AC484u);
                            disp(4u, 0u, 0x1AC4C4u);
                        }
                        else
                        {
                            disp(2u, 0u, 0x1AC4A0u);
                            disp(3u, 0u, 0x1AC4B0u);
                            disp(4u, 1u, 0x1AC4C4u);
                        }
                        disp(5u, 0u, 0x1AC4D4u);
                    }
                    else
                    {
                        disp(2u, 0u, 0x1AC4E8u);
                        disp(3u, 0u, 0x1AC4F8u);
                        disp(4u, 0u, 0x1AC508u);
                        disp(5u, 1u, 0x1AC518u);
                        color(5u, bitsToFloat(0x3F4CCCCDu), bitsToFloat(0x3E4CCCCDu), bitsToFloat(0x3E4CCCCDu), 0x1AC540u);
                    }
                }
            }
            else if (state == 1)
            {
                disp(1u, 1u, 0x1AC558u);
                disp(2u, 1u, 0x1AC568u);
                disp(3u, 0u, 0x1AC578u);
                disp(4u, 0u, 0x1AC588u);
                disp(5u, 0u, 0x1AC598u);
                const float alpha = fadd(h.flt32(kAlpha), rate::perFrame(0x3D4CCCCDu, 0x3CCCCCCDu, rate::Per::Div)); // [fr] const 0x1AC59C
                h.flt32(kAlpha) = alpha;
                if (fle(1.0f, alpha))
                {
                    const uint32_t take = h.u32(kTake);
                    h.flt32(kAlpha) = 1.0f;
                    h.u8(kActive) = static_cast<uint8_t>(state);
                    if (take != 0u)
                        h.call(0x1FD668u, 0x1AC5DCu, {word(take), word(1u)});
                    h.u32(kState) = 0u;
                }
                alphaOf(1u, fsub(1.0f, h.flt32(kAlpha)), 0x1AC5FCu);
                alphaOf(2u, h.flt32(kAlpha), 0x1AC60Cu);
            }
            else if (state == 2)
            {
                disp(1u, 1u, 0x1AC628u);
                disp(2u, 1u, 0x1AC638u);
                disp(3u, 0u, 0x1AC648u);
                disp(4u, 0u, 0x1AC658u);
                disp(5u, 0u, 0x1AC668u);
                const float alpha = fadd(h.flt32(kAlpha), rate::perFrame(0x3CA3D70Au, 0x3C23D70Au, rate::Per::Div)); // [fr] const 0x1AC66C
                h.flt32(kAlpha) = alpha;
                if (fle(1.0f, alpha))
                {
                    h.flt32(kAlpha) = 1.0f;
                    h.u8(kActive) = uint8_t{0};
                    h.u32(kState) = 0u;
                }
                alphaOf(1u, h.flt32(kAlpha), 0x1AC6ACu);
                alphaOf(2u, fsub(1.0f, h.flt32(kAlpha)), 0x1AC6C0u);
            }
            const int32_t hp = obj.hp(), hpMax = obj.hpMax();
            const float ratio = FPU_DIV_S(FPU_CVT_S_W(hp), FPU_CVT_S_W(hpMax));
            const float low = bitsToFloat(0x3F4CCCCDu), base = bitsToFloat(0x3E4CCCCDu); // 0.8, 0.2
            if (fle(bitsToFloat(0x3F333333u), ratio))
            {
                const float g = fadd(fmul(FPU_DIV_S(fsub(1.0f, ratio), bitsToFloat(0x3E99999Au)), low), base);
                const float b = fsub(1.0f, g);
                color(2u, base, g, b, 0x1AC75Cu);
                color(3u, base, g, b, 0x1AC774u);
                color(4u, base, g, b, 0x1AC78Cu);
            }
            else
            {
                const float red = fadd(fmul(FPU_DIV_S(fsub(bitsToFloat(0x3F333333u), ratio), bitsToFloat(0x3F333333u)), low), base);
                const float g = fsub(1.0f, red);
                color(2u, red, g, base, 0x1AC7E4u);
                color(3u, red, g, base, 0x1AC7FCu);
                color(4u, red, g, base, 0x1AC814u);
            }
        }

        // ---- registration ---------------------------------------------------------------------------------------------------
        // ---- func_001AC980: the phase's handler, a regen wait, a hit off the take volume, then the meshes' fade --------------------
        constexpr uint32_t kPhaseTableC = 0x3BDC40u, kFadeMeshesFn = 0x1AC370u, kRaise = 0x1B7EE0u;
        template <class Env>
        void hitMeshes(Om<Env> &h)
        {
            const auto obj = h.obj();
            const uint32_t entry = kPhaseTableC + 8u * obj.phase(); // {s16 adjust, s16 index, s16 tableOff | the handler}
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
            h.indirect(handler, 0x1ACA14u, {word(h.self + static_cast<uint32_t>(delta))});

            const auto setHp = [&](int32_t hp) { obj.hp() = static_cast<int16_t>(hp < obj.hpMax() ? hp : static_cast<int32_t>(obj.hpMax())); };
            const auto wait = h.u8(0x621u);
            const uint8_t left = static_cast<uint8_t>(wait - 1u);
            wait = left;
            if (static_cast<int8_t>(left) <= 0)
            {
                wait = static_cast<uint8_t>(5u * rate::k()); // [fr] const 0x1ACA2C (5 frames: n k)
                setHp(obj.hp() + 1);
            }
            const uint32_t take = h.u32(0x624u);
            if (h.u8(0x60Du) == 0u && take != 0u && (h.at32(take + 0x60u) & 1u) != 0u)
            {
                const uint32_t power = h.at32(take + 0x4Cu);
                obj.hitFlash() = 3.0f;
                setHp(static_cast<int32_t>(static_cast<uint32_t>(static_cast<int32_t>(obj.hp())) - power));
                h.u32(0x618u) = h.u32(0x618u) + power;
                if (obj.hp() <= 0)
                    h.setState(1, 0, 0, 0);
                else
                {
                    h.s16(0x610u) = static_cast<int16_t>(8u * rate::k()); // [fr] const 0x1ACADC (n k)
                    h.u32(0x614u) = h.at32(h.u32(0xF0u) + 4u);
                }
                h.sound(0u, 10u, 0x1ACB18u);
            }
            h.call(kFadeMeshesFn, 0x1ACB20u, {h.s()});
            if (h.u8(0x60Cu) == 1u)
                h.call(kRaise, 0x1ACB40u, {h.s()}, {2.0f});
        }

        // ---- func_001ACB78 (Door-kun's arms swing): wait, wobble, swing out (a hit window), swing back --------------------------------
        // Steps: 0 starts, 1 waits, 2 / 3 wobble the arms (+- 5 degrees, +0x61E times), 4 swings out to 90 degrees (with the hit
        // volume and its sound), 5 swings back, 6 ends the phase. +0x794: the angle (arm 1 = -angle, arm 2 = angle), +0x620: swings.
        constexpr uint32_t kIrand = 0x31CFE0u;     // irand()
        constexpr uint32_t kCollFlashOn = 0x1FD718u; // cDamageUnit_SetDamageCollFlashActive(unit, 1, frames)
        template <class Env>
        void swingArms(Om<Env> &h)
        {
            const auto obj = h.obj();
            const auto angle = h.flt32(0x794u);
            const auto wait = h.u16(0x61Eu);
            const auto swings = h.u8(0x620u);
            const float five = bitsToFloat(0x3DB2B8C2u); // 5 degrees
            const auto arms = [&]() {
                if (const uint32_t arm = h.part(1u); arm != 0u)
                    h.memf(h.part(1u) + 0x104u) = -static_cast<float>(angle);
                if (const uint32_t arm = h.part(2u); arm != 0u)
                    h.memf(h.part(2u) + 0x104u) = static_cast<float>(angle);
            };
            const auto go = [&](uint8_t step) { // step, stepArg = 0
                obj.step() = step;
                obj.stepArg() = uint8_t{0};
            };
            uint8_t step = obj.step();
            if (step > 6u)
                return;
            if ((step == 2u || step == 3u) && h.held()) // [fr] the wobble once a 30 FPS frame (Dec 9; frame_patches.cpp doorKunWobbleHold)
                return;
            if (step == 0u)
            {
                angle = 0.0f;
                const uint32_t r = h.call(kIrand, 0x1ACBB8u, {});
                h.stepInto(uint8_t{1}); // [fr] F1: runs on into it
                // [fr] consts 0x1ACBB8 / 0x1ACBC0: (r & 15) + 15 frames, counted once in this update: ((r & 15) + 14) k + 1 updates
                // (Dec 9; the patches took & 31 + 30 at 60: another number from the same roll; frame_patches.cpp doorKunSwingWait)
                wait = static_cast<uint16_t>(((r & 15u) + 14u) * rate::k() + 1u);
                swings = uint8_t{0};
                obj.stepArg() = uint8_t{0};
                step = 1u;
            }
            switch (step)
            {
            case 1:
            {
                const uint16_t n = static_cast<uint16_t>(wait - 1u);
                wait = n;
                if (static_cast<int16_t>(n) > 0)
                    return;
                wait = uint16_t{8}; // the wobble's 8 passes (once a 30 FPS frame: 0x1ACBEC unpatched since Dec 9)
                obj.step() = uint8_t{2};
                swings = static_cast<uint8_t>(swings + 1u);
                obj.stepArg() = uint8_t{0};
                return;
            }
            case 2:
                angle = fadd(angle, five);
                arms();
                return go(3);
            case 3:
            {
                angle = fsub(angle, five);
                arms();
                const uint16_t n = static_cast<uint16_t>(wait - 1u);
                wait = n;
                return go(static_cast<int16_t>(n) > 0 ? uint8_t{2} : uint8_t{4});
            }
            case 4:
                angle = fadd(angle, rate::perFrame(0x3EB2B8C2u, 0x3E32B8C2u, rate::Per::Div)); // [fr] const 0x1ACDC4
                arms();
                // 90 degrees; [fr] k > 2: 100 - 10 / k (half a step under the fifth frame's 100: the steps' sum lands under 90 at 60
                // by rounding, not above it at 3 / 4 / 8; chat C's census)
                if (fle(rate::k() <= 2u ? bitsToFloat(0x3FC90FDBu) : (100.0f - 10.0f * rate::perUpdate()) * bitsToFloat(0x3C8EFA35u), angle))
                {
                    if (const uint32_t unit = h.u32(0x628u); unit != 0u)
                    {
                        h.call(kCollFlashOn, 0x1ACEB8u, {word(unit), word(1u), word(2u)});
                        h.sound(0u, 0x111u, 0x1ACEE0u);
                    }
                    go(5);
                }
                return;
            case 5:
            {
                angle = fsub(angle, rate::perFrame(0x3DB2B8C2u, 0x3D32B8C2u, rate::Per::Div)); // [fr] const 0x1ACEF0
                arms();
                if (!fle(angle, 0.0f))
                    return;
                h.zeroArms();
                const uint32_t r = h.call(kIrand, 0x1AD06Cu, {});
                if ((r & 1u) != 0u || static_cast<int8_t>(swings) >= 2)
                    return go(6);
                wait = static_cast<uint16_t>(4u * rate::k()); // [fr] const 0x1AD084 (n k)
                obj.step() = uint8_t{1};
                angle = 0.0f;
                obj.stepArg() = uint8_t{0};
                return;
            }
            default:
                h.u32(0x618u) = 0u;
                h.setState(0, 0, 0, 0);
                return;
            }
        }

        // ---- func_001AD0D0 (the door's opening): swing-out wait, hinge wobble that settles, hold, then the move ---------------------
        // Phase 0 starts (and runs on as phase 1 in the same update), 1 swings the arms (parts 1 and 2: +-angle at +0x108, bouncing off
        // 55 degrees), 2 holds, 3 waits for the sub-move (+0x630). The arms' angles are written even when a part is missing (address 0x108).
        constexpr uint32_t kInitMovePos = 0x1C6898u; // cOmSub_initMove1_pos(sub, self, frames, n, &pos, 0.2, 0)
        constexpr uint32_t kSetVibration = 0x1C7D50u; // cOmSub_setVibration(sub, 0, 5, f12, f13, f14)
        constexpr uint32_t kSubMove = 0x1C3F38u;     // cOmSub_move(sub): 0 = there
        template <class Env>
        void openDoor(Om<Env> &h)
        {
            const auto obj = h.obj();
            const auto angle = h.flt32(0x798u);
            const auto timer = h.s16(0x61Cu);
            const uint32_t sub = h.self + 0x630u;
            const float limit = bitsToFloat(0x3F75BE0Bu); // 55 degrees
            const auto armAngle = [&](uint32_t i) { return h.memf(h.part(i) + 0x108u); };
            const auto tick = [&]() { timer = static_cast<int16_t>(static_cast<uint16_t>(timer) - 1u); };
            const uint8_t phase = obj.phase();
            bool swing = phase == 1u;
            if (phase == 0u)
            {
                if (h.u8(0x60Du) == 1u)
                    return;
                h.u8(0x60Eu) = uint8_t{1};
                const bool flipped = h.u32(0x600u) != 0u;
                const float y = flipped ? -static_cast<float>(h.flt32(0x790u)) : static_cast<float>(h.flt32(0x790u));
                h.setLocalVec(0u, 0.0f, y, 0.0f, 1.0f);
                h.call(kInitMovePos, flipped ? 0x1AD20Cu : 0x1AD194u, {word(sub), h.s(), word(0xFFFFFFFFu), word(0x3Cu), word(h.localAddress(0u))}, {0.2f, 0.0f});
                h.call(kSetVibration, flipped ? 0x1AD22Cu : 0x1AD1B4u, {word(sub), word(0u), word(5u)}, {0.0f, 1.0f, 2.0f});
                h.u32(0x5B8u) = h.u32(0x5B8u) & 0xFFFFFEFFu;
                h.zeroArms();
                timer = static_cast<int16_t>(21u * rate::k() - 1u); // [fr] const 0x1AD2E8: 20 frames, ends on n < 0: (20 + 1) k - 1 (Dec 9)
                // [fr] const 0x1AD2DC: the start speed v0 / k + a (k - 1) / (2 k^2) (the speed grows a first): every tick on the arc up to
                // the first bounce (Dec 9; at 60 0x3CD67750 = v0 / 2 + a / 8, v0 / 2 before)
                const uint32_t k = rate::k();
                angle = k == 1u ? bitsToFloat(0x3D20D97Cu) : k == 2u ? bitsToFloat(0x3CD67750u) // the patch's word at 60
                                : bitsToFloat(0x3D20D97Cu) * rate::perUpdate() + bitsToFloat(0x3D567750u) * rate::arcTerm();
                const bool both = h.part(1u) != 0u && h.part(2u) != 0u;
                obj.step() = uint8_t{0};
                obj.phase() = static_cast<uint8_t>(both ? 1u : 2u);
                obj.stepArg() = uint8_t{0};
                swing = true;
            }
            if (swing)
            {
                angle = fadd(angle, rate::perFrame(0x3D567750u, 0x3C567750u, rate::Per::DivSq));    // [fr] const 0x1AD360
                armAngle(1u) = fsub(armAngle(1u), angle);
                armAngle(2u) = fadd(armAngle(2u), angle);
                if (flt(armAngle(1u), -limit))
                {
                    armAngle(1u) = -limit;
                    armAngle(2u) = limit;
                    angle = fmul(angle, -0.5f);
                }
                if (timer < 0)
                {
                    armAngle(1u) = -limit;
                    armAngle(2u) = limit;
                    timer = static_cast<int16_t>(11u * rate::k() - 1u); // [fr] const 0x1AD508: 10 frames, (10 + 1) k - 1 (Dec 9)
                    obj.phase() = uint8_t{2};
                    obj.step() = uint8_t{0};
                    obj.stepArg() = uint8_t{0};
                }
                tick();
                return;
            }
            if (phase == 2u)
            {
                if (timer < 0)
                {
                    h.enter3(3, 0, 0);
                    h.sound(2u, 0x84u, 0x1AD56Cu);
                }
                tick();
            }
            else if (phase == 3u)
            {
                if (h.call(kSubMove, 0x1AD584u, {word(sub)}) == 0u)
                {
                    h.u8(0x60Du) = uint8_t{1};
                    h.u8(0x60Eu) = uint8_t{0};
                    h.setState(3, 0, 0, 0);
                }
            }
        }

        // ---- func_001AB168 (the door-like attacker, cOmOpenClose's attack): wind-up, strike rolls, hit volumes ----------------------
        // Steps: 0 starts the first motion (and the wind-up count), 1 counts it down (flags bit 0x40000000 when out) and, when the motion
        // ends, rolls: the middle motion (2 / 3, +0x9D8 frames long), a repeat of the first, or the last motion (4); 4 switches the
        // volume off 61 updates in (or at the end) and goes back to mode 0 with +0x9D4 = 60. stepArg picks the motion of three.
        constexpr uint32_t kGetGameLevel = 0x1FA010u; // cCoreSave_getGameLevel(&D_00569B70)
        constexpr uint32_t kFlashById = 0x1FD6B8u;    // cDamageUnit_SetDamageCollFlashActiveById(unit, id, on, frames)
        constexpr uint32_t kMoveMotion = 0x157C18u;   // moveMotion(self): 1 = the motion ended
        constexpr uint32_t kLevelChance = 0x1ABB58u;  // Level_rollChance(self, level)
        constexpr uint32_t kRollChance = 0x1ABBE8u;   // cOmBase_rollChance(self, level)
        constexpr uint32_t kPickArg = 0x1AE700u;      // func_001AE700(+0x9A0): the next stepArg
        constexpr uint32_t kStartMotion = 0x2A8578u;  // func_002A8578(self, motion, sequence, 10, 0, 0, f12 = 0)
        constexpr uint32_t kCollActive = 0x1FD668u;   // cDamageUnit_SetDamageCollActive(unit, on)
        constexpr uint32_t kAddNullSpeedRot = 0x14F9F0u, kAddNullSpeed = 0x14F928u; // (self, f12 = 1.0)
        constexpr uint32_t kWindUpTable = 0x427CA8u, kMiddleTable = 0x427C90u;      // by game level (0..5)
        constexpr uint32_t kMot0 = 0x00u, kMot1 = 0x10u, kMot2 = 0x20u, kSeq0 = 0x30u, kSeq1 = 0x40u, kSeq2 = 0x50u; // the frame's pack pointers
        struct PackSlot
        {
            uint32_t frame, pack;
        };
        constexpr PackSlot kPackSlots[] = {
            {kMot0, 0x10u}, {kMot0 + 4u, 0x1Cu}, {kMot0 + 8u, 0x28u}, {kMot1, 0x14u}, {kMot1 + 4u, 0x20u}, {kMot1 + 8u, 0x2Cu},
            {kMot2, 0x18u}, {kMot2 + 4u, 0x24u}, {kMot2 + 8u, 0x30u}, {kSeq0, 0x44u}, {kSeq0 + 4u, 0x48u}, {kSeq0 + 8u, 0x4Cu},
            {kSeq1, 0x5Cu}, {kSeq1 + 4u, 0x60u}, {kSeq1 + 8u, 0x64u}, {kSeq2, 0x50u}, {kSeq2 + 4u, 0x54u}, {kSeq2 + 8u, 0x58u},
        };
        template <class Env>
        void attackOpen(Om<Env> &h)
        {
            const auto obj = h.obj();
            const uint32_t pack = h.u32(0x304u);
            for (const PackSlot &slot : kPackSlots)
                h.loc32(slot.frame) = h.at32(pack + slot.pack) + pack;
            const uint32_t level = h.call(kGetGameLevel, 0x1AB2FCu, {word(0x569B70u)});
            const uint32_t lvl = static_cast<int32_t>(level) < 6 ? level : 5u;
            const uint8_t step = obj.step();
            if (step > 4u)
                return;
            const auto flags = h.u32(0x9D0u);
            const auto windUp = h.s32(0x9DCu), middle = h.s32(0x9D8u);
            const auto startMotion = [&](uint32_t motion, uint32_t sequence, uint32_t ra) {
                const uint32_t arg = obj.stepArg();
                const uint32_t m = h.loc32(motion + 4u * arg), q = h.loc32(sequence + 4u * arg);
                h.call(kStartMotion, ra, {h.s(), word(m), word(q), word(10u), word(0u), word(0u)}, {0.0f});
            };
            const auto volume = [&]() { return h.u32(0x60Cu + 4u * obj.stepArg()); }; // the stepArg's hit volume
            const auto volumeOn = [&](bool on) {
                const uint32_t vol = volume();
                h.m32(vol + 8u) = on ? h.m32(vol + 8u) | 1u : h.m32(vol + 8u) & 0xFFFFFFFEu;
            };
            const auto unitActive = [&](bool on, uint32_t ra) {
                const uint32_t unit = h.u32(0x604u);
                h.call(kCollActive, ra, {word(unit), word(on ? 1u : 0u)});
            };
            const auto addNullSpeed = [&](uint32_t raRotation, uint32_t raSpeed) {
                h.call(kAddNullSpeedRot, raRotation, {h.s()}, {1.0f});
                h.call(kAddNullSpeed, raSpeed, {h.s()}, {1.0f});
            };
            if (step == 0u)
            {
                flags = flags & 0xDFFFFFFFu;
                windUp = static_cast<int32_t>(h.at32(kWindUpTable + 4u * lvl));
                startMotion(kMot0, kSeq0, 0x1AB3F0u);
                h.nextStepInto(); // [fr] F1: runs on into it
            }
            if (step <= 1u)
            {
                h.countDown(windUp); // [fr] hook 0x1AB400
                if (windUp < 0)
                {
                    windUp = 0;
                    flags = flags | 0x40000000u;
                }
                if ((h.u16(0x3ACu) & 1u) != 0u)
                {
                    if (const uint32_t give = h.u32(0x608u); give != 0u)
                    {
                        h.m32(give + 0x4Cu) = 40u;
                        const uint32_t id = h.u32(0x61Cu);
                        h.call(kFlashById, 0x1AB454u, {word(give), word(id), word(1u), word(1u)});
                    }
                }
                if (h.call(kMoveMotion, 0x1AB45Cu, {h.s()}) != 0u)
                {
                    if (h.call(kLevelChance, 0x1AB46Cu, {h.s(), word(lvl)}) != 0u)
                    {
                        obj.step() = uint8_t{2};
                        middle = static_cast<int32_t>(h.at32(kMiddleTable + 4u * lvl));
                    }
                    else if (h.call(kRollChance, 0x1AB498u, {h.s(), word(lvl)}) != 0u)
                    {
                        if (const uint32_t chain = h.u32(0x9A0u); chain != 0u)
                        {
                            const uint32_t next = h.call(kPickArg, 0x1AB4B4u, {word(chain)});
                            obj.stepArg() = static_cast<uint8_t>(next);
                        }
                        flags = (flags | 0x20000000u) & 0xBFFFFFFFu;
                        windUp = static_cast<int32_t>(h.at32(kWindUpTable + 4u * lvl));
                        startMotion(kMot0, kSeq0, 0x1AB514u);
                    }
                    else
                    {
                        unitActive(true, 0x1AB524u);
                        volumeOn(true);
                        startMotion(kMot2, kSeq2, 0x1AB570u);
                        obj.step() = uint8_t{4};
                    }
                }
                addNullSpeed(0x1AB58Cu, 0x1AB598u);
                return;
            }
            if (step == 2u)
            {
                unitActive(true, 0x1AB5ACu);
                volumeOn(true);
                startMotion(kMot1, kSeq1, 0x1AB5F8u);
                h.nextStepInto(); // [fr] F1: runs on into it
            }
            if (step <= 3u)
            {
                h.call(kMoveMotion, 0x1AB614u, {h.s()});
                addNullSpeed(0x1AB620u, 0x1AB62Cu);
                h.countDown(middle); // [fr] hook 0x1AB630
                if (middle < 0)
                {
                    middle = 0;
                    startMotion(kMot2, kSeq2, 0x1AB670u);
                    obj.step() = static_cast<uint8_t>(obj.step() + 1u);
                }
                return;
            }
            const auto held = h.s32(0x9E8u);
            const int32_t old = held;
            h.countUp(held); // [fr] hook 0x1AB688
            if (old >= 0x3D)
            {
                unitActive(false, 0x1AB6A4u);
                volumeOn(false);
            }
            if (h.call(kMoveMotion, 0x1AB6CCu, {h.s()}) != 0u)
            {
                held = 0;
                unitActive(false, 0x1AB6E0u);
                volumeOn(false);
                h.u32(0x9D4u) = 0x3Cu;
                h.setState(0, 0, 0, 0);
            }
        }

        // ---- func_001B6A30 (a shot with an effect and a hit volume): arm, fly, hit / expire, wait ----------------------------------------
        // Phase 0 places the shot (+0x600 -> its position) and runs on as phase 1: it waits for the owner's flag (+0x5B8 bit 0), then
        // starts the effect and the volume and goes to 2; phase 2 moves it by +0x610 x the speed rate, tests the line to its new
        // place and the owner's volume (+0x620), and ends in 4 (a hit: volumes off) or 3 (out of time); 3 / 4 clear things up.
        constexpr uint32_t kSetEffectPos = 0x306838u; // SetEffectPos(kind, effect, 0, &pos, f12 = scale, -1)
        constexpr uint32_t kKillEffect = 0x306200u;   // KillEffect(self, 1, 2)
        constexpr uint32_t kMtxInitRotVec = 0x147728u; // MtxInitRotVec(&matrix, &rotation, 0)
        constexpr uint32_t kApplyMatrix = 0x30A2B0u;  // sceVu0ApplyMatrix(&out, &matrix, &in)
        constexpr uint32_t kSetHitVecDir = 0x1FD338u; // cDamageGive_SetDmgGiveHitVecDir(give, &rotation)
        template <class Env>
        void flyShot(Om<Env> &h)
        {
            const auto obj = h.obj();
            const auto flags = h.u32(0x250u);
            const auto timer = h.u16(0x628u);
            const auto ownerOk = [&]() { return static_cast<int32_t>(h.u32(0x62Cu)) >= 0; };
            const auto stopVolume = [&](uint32_t volume, uint32_t ra) {
                if (volume != 0u)
                    h.call(kCollActive, ra, {word(volume), word(0u)});
            };
            if (ownerOk())
                flags = flags & 0xFFFFFFFDu;
            const uint8_t phase = obj.phase();
            if (phase > 4u)
                return;
            if (phase <= 1u)
            {
                if (phase == 0u)
                {
                    const uint32_t pos = h.u32(0xF0u), home = h.self + 0x600u;
                    if (pos != home)
                        for (uint32_t i = 0; i < 12u; i += 4u)
                            h.m32(pos + i) = h.u32(0x600u + i);
                    timer = uint16_t{0x28};
                    h.enterInto(1, 0, 0); // [fr] F1: runs on into it
                }
                if ((h.u32(0x5B8u) & 1u) == 0u)
                {
                    if (!ownerOk())
                        flags = flags | 2u;
                    return;
                }
                if (h.guardLoad(static_cast<int16_t>(timer), 1, 0x628u) > 0) // [fr] guard at 0x1B6AE4
                {
                    h.countDown(timer); // [fr] hook 0x1B6BE8
                    return;
                }
                h.call(kSetEffectPos, 0x1B6B30u, {word(1u), word(1u), word(0u), word(h.self + 0x600u), word(0xFFFFFFFFu)}, {1.0f});
                h.call(kSetEffect, 0x1B6B54u, {word(1u), word(2u), h.s(), word(0u), word(1u), word(0xFFFFFFFFu)});
                h.u32(0x610u) = 0u;
                h.flt32(0x61Cu) = 1.0f;
                h.u32(0x614u) = 0u;
                h.flt32(0x618u) = 1.0f;
                h.call(kMtxInitRotVec, 0x1B6B74u, {word(h.localAddress(0x30u)), word(h.self + 0x100u), word(0u)});
                h.call(kApplyMatrix, 0x1B6B84u, {word(h.self + 0x610u), word(h.localAddress(0x30u)), word(h.self + 0x610u)});
                if (const uint32_t give = h.u32(0x620u); give != 0u)
                {
                    h.call(kCollActive, 0x1B6B98u, {word(give), word(1u)});
                    const uint32_t again = h.u32(0x620u);
                    h.call(kSetHitVecDir, 0x1B6BA4u, {word(again), word(h.self + 0x100u)});
                }
                h.sound(2u, 0x46u, 0x1B6BCCu);
                timer = uint16_t{0x5A};
                h.enter3(2, 0, 0);
                return;
            }
            if (phase == 2u)
            {
                h.call(kSpeedRate, 0x1B6C00u, {word(kEmManage)});
                const float rate = h.f0();
                const uint32_t scratch = h.localAddress(0x40u), shift = h.localAddress(0x30u);
                h.storeVec(scratch, h.loadVec(h.self + 0x610u));
                h.scaleXyz(scratch, rate);
                h.storeVec(shift, h.loadVec(scratch));
                h.addXyz(h.u32(0xF0u), shift);
                h.countDown(timer); // [fr] hook 0x1B6C48
                if (static_cast<int16_t>(timer) < 0)
                {
                    h.enter3(3, 0, 0);
                    return;
                }
                h.storeVec(shift, _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0)));
                const uint32_t from = h.u32(0xF0u);
                h.loc32(0x20u) = 1u;
                h.loc32(0x0u) = 0u;
                h.loc32(0x8u) = 0u;
                h.loc32(0x10u) = 0u;
                h.loc32(0x18u) = 0u;
                bool hit = false, onLine = false;
                if (h.call(kChkLine, 0x1B6CA0u, {word(h.self + 0x490u), word(from), word(shift), word(0u), word(7u), word(0u), word(0u), word(0u)}) != 0u)
                    hit = onLine = true;
                if (const uint32_t give = h.u32(0x620u); give != 0u)
                {
                    if (const uint32_t other = h.at32(give + 0x34u); other != 0u)
                    {
                        const uint32_t at = h.at32(other + 0xF0u);
                        hit = true;
                        if (shift != at)
                            for (uint32_t i = 0; i < 12u; i += 4u)
                                h.loc32(0x30u + i) = h.at32(at + i);
                        h.locf(0x34u) = h.memf(h.u32(0xF0u) + 4u);
                    }
                }
                if (!hit)
                    return;
                h.call(kKillEffect, 0x1B6D10u, {h.s(), word(1u), word(2u)});
                if (onLine)
                    h.call(kSetEffectPos, 0x1B6D34u, {word(1u), word(3u), word(0u), word(shift), word(0xFFFFFFFFu)}, {1.0f});
                stopVolume(h.u32(0x620u), 0x1B6D48u);
                stopVolume(h.u32(0x624u), 0x1B6D5Cu);
                h.enter3(4, 0, 0);
                return;
            }
            if (phase == 3u)
            {
                h.enter3(0, 0, 0);
                h.call(kKillEffect, 0x1B6D94u, {h.s(), word(1u), word(2u)});
                stopVolume(h.u32(0x620u), 0x1B6DA8u);
                return;
            }
            const uint32_t withBit = flags | 2u;
            flags = withBit;
            h.countDown(timer); // [fr] hook 0x1B6DBC
            if (static_cast<int16_t>(timer) < 0)
            {
                h.enter3(0, 0, 0);
                flags = withBit & 0xFFFFFFFDu;
            }
        }

        // ---- func_001BEBA0 (the treasure box opening): lid up, draw a prize, show it, grant it, wait, close ------------------------------
        // Phases: 0 turns the lid (part 1) to -90 degrees, 1 draws the prize (+0x604) from the table and drops an item at once (-> 10) or
        // goes on (-> 2) for a god reel / skill that is new, 2 shows it (an object over the box), 3 grants it after the timer (+0x60C)
        // and lifts it, 4 releases the object, 10 waits out the timer and ends in mode 3. Phase 3 runs on into phase 4's tick.
        constexpr uint32_t kClearNum = 0x1FA6C0u, kGetSkill = 0x1FAF58u, kClearStage = 0x1FBFD0u, kHasReel = 0x1FB928u; // cCoreSave_*(&D_00569B70, ...)
        constexpr uint32_t kSetGodReel = 0x1FB8B8u, kOnScroll = 0x146978u, kGrantSkill = 0x2C9B78u;
        constexpr uint32_t kCreateItem = 0x2923E8u, kSetSwell = 0x1BE830u, kCreateObj = 0x30FA98u, kReleaseObj = 0x312708u, kDeleteMess = 0x2AEC40u;
        constexpr uint32_t kSaveData = 0x569B70u, kPrizeTable = 0x4295C0u, kCockpit = 0x3BD6E8u, kMessages = 0x3C23A4u, kGameFlags = 0x747A28u, kSkillWork = 0x5FEC58u;
        template <class Env>
        void openChest(Om<Env> &h)
        {
            const auto obj = h.obj();
            const uint8_t phase = obj.phase();
            if (phase > 10u)
                return;
            const auto nextPhase = [&]() { obj.phase() = static_cast<uint8_t>(obj.phase() + 1u); };
            // cOmea_tick: the timer (+0x60C) counted down; true once it has run out
            const auto tick = [&]() {
                const uint32_t left = h.exactLoad(0x60Cu); // [fr] hooks 0x1BF158 / 0x1BF20C / 0x1BF22C / 0x1BF284
                if (left == 0u)
                    return true;
                h.u32(0x60Cu) = left - 1u;
                return false;
            };
            const auto save = [&](uint32_t fn, uint32_t ra, uint32_t arg) { return h.call(fn, ra, {word(kSaveData), word(arg)}); };
            const auto clearNum = [&](uint32_t ra) { return h.call(kClearNum, ra, {word(kSaveData)}); };
            const auto stageDone = [&](uint32_t ra) { return save(kClearStage, ra, 3u) != 0u; };
            const auto lacksSkill = [&](uint32_t ra, uint32_t skill) { return static_cast<int32_t>(save(kGetSkill, ra, skill)) < 0; };
            const auto lacksReel = [&](uint32_t ra, uint32_t reel) { return save(kHasReel, ra, reel) == 0u; };
            const auto flagClear = [&]() { return (h.at32(kGameFlags) & 0x4000000u) == 0u; };
            const auto dropItem = [&](uint32_t id, uint32_t ra) {
                const uint32_t pos = h.u32(0xF0u);
                return h.call(kCreateItem, ra, {word(kEmManage), word(pos), word(id), word(0u)});
            };
            const auto finishDrop = [&](uint32_t frames) { // timer, phase 10
                h.u32(0x60Cu) = frames;
                obj.phase() = uint8_t{10};
            };
            switch (phase)
            {
            case 0:
            {
                if (h.part(1u) == 0u)
                    return;
                const auto rotX = [&]() { return h.memf(h.part(1u) + 0x100u); };
                const float step = rate::perFrame(0xBE32B8C2u, 0xBDB2B8C2u, rate::Per::Div); // [fr] const 0x1BEC48
                rotX() = fadd(rotX(), step);
                const float quarter = bitsToFloat(0xBFC90FDBu);
                if (flt(rotX(), quarter))
                {
                    rotX() = quarter;
                    nextPhase();
                }
                return;
            }
            case 1:
            {
                h.sound(0u, 0xFAu, 0x1BED08u);
                uint32_t t[9];
                for (uint32_t i = 0; i < 9u; ++i)
                    t[i] = h.at32(kPrizeTable + 4u * i);
                const uint32_t roll = h.call(kIrand, 0x1BED60u, {}) % 10u;
                uint32_t prize = t[8];
                if (roll < 5u)
                {
                    bool skillSix = false;
                    if (clearNum(0x1BEDB8u) == 0u && lacksSkill(0x1BEDCCu, t[7] - 0xA00u))
                        prize = t[7];
                    else if (clearNum(0x1BEDE4u) == 0u && stageDone(0x1BEDF8u) && lacksSkill(0x1BEE08u, t[0] - 0xA00u))
                        prize = t[0];
                    else
                    {
                        if (clearNum(0x1BEE24u) != 0u)
                            skillSix = flagClear();
                        if (!skillSix && stageDone(0x1BEE4Cu) && clearNum(0x1BEE5Cu) == 0u)
                            skillSix = flagClear();
                        if (skillSix)
                            prize = t[6];
                        else if (clearNum(0x1BEE84u) == 0u && stageDone(0x1BEE98u) && lacksReel(0x1BEEA8u, t[1] - 0x900u))
                            prize = t[1];
                        else if (clearNum(0x1BEEC4u) == 0u && stageDone(0x1BEED8u) && lacksReel(0x1BEEE8u, t[2] - 0x900u))
                            prize = t[2];
                        else if (clearNum(0x1BEF04u) == 0u && stageDone(0x1BEF18u) && lacksReel(0x1BEF28u, t[3] - 0x900u))
                            prize = t[3];
                    }
                }
                else if (roll >= 7u)
                    prize = roll < 9u ? t[4] : t[5];
                h.u32(0x604u) = prize;

                const int32_t id = static_cast<int32_t>(h.u32(0x604u));
                if (id < 0x900)
                {
                    const uint32_t item = dropItem(static_cast<uint32_t>(id), 0x1BEF88u);
                    if (h.u32(0x604u) == 0x3E9u)
                    {
                        const uint32_t at = h.at32(item + 0xF0u);
                        h.memf(at + 4u) = fadd(h.memf(at + 4u), bitsToFloat(0x3E99999Au));
                        const float turn = h.flt32(0x104u);
                        h.memf(item + 0x110u) = 2.0f;
                        h.memf(item + 0x104u) = turn;
                        h.memf(item + 0x118u) = 2.0f;
                        h.memf(item + 0x114u) = 2.0f;
                        h.call(kSetSwell, 0x1BEFE0u, {word(item)});
                        finishDrop(0x5Au);
                    }
                    else
                        finishDrop(0x3Cu);
                }
                else if (id < 0x940 || id < 0xB00)
                {
                    const bool reel = id < 0x940;
                    const bool owned = reel ? !lacksReel(0x1BF004u, static_cast<uint32_t>(id - 0x900)) : !lacksSkill(0x1BF028u, static_cast<uint32_t>(id - 0xA00));
                    if (owned)
                    {
                        dropItem(0x3D7u, 0x1BF044u);
                        obj.phase() = uint8_t{10};
                        h.u32(0x60Cu) = 0x3Cu;
                    }
                    else
                        nextPhase();
                }
                return;
            }
            case 2:
            {
                h.u32(0x608u) = 0u;
                const uint32_t kind = static_cast<int32_t>(h.u32(0x604u)) < 0x940 ? 0x3C7u : 0x3C6u;
                const uint32_t made = h.call(kCreateObj, 0x1BF080u, {word(kind), word(0xFFFFu)});
                h.u32(0x608u) = made;
                if (const uint32_t item = h.u32(0x608u); item != 0u)
                {
                    h.virtualCall(item, 8u, 0x1BF0A4u);
                    const uint32_t shown = h.u32(0x608u);
                    h.m32(shown + 0x5B8u) = h.m32(shown + 0x5B8u) & 0xFFFFFFBFu;
                    const uint32_t other = h.u32(0x608u);
                    const uint32_t selfTable = h.u32(0x214u), otherTable = h.at32(other + 0x214u);
                    const int32_t selfDelta = h.template mem<int16_t>(selfTable + 0x80u), otherDelta = h.template mem<int16_t>(otherTable + 0x70u);
                    const uint32_t getPos = h.at32(selfTable + 0x84u);
                    h.indirect(getPos, 0x1BF0E0u, {word(h.self + static_cast<uint32_t>(selfDelta))});
                    const uint32_t pos = ee::u32(h.ctx, ee::v0);
                    const uint32_t place = h.at32(otherTable + 0x74u);
                    h.indirect(place, 0x1BF0F0u, {word(other + static_cast<uint32_t>(otherDelta)), word(pos)});
                    if (static_cast<int32_t>(h.u32(0x604u)) < 0x940)
                    {
                        const uint32_t part = h.u32(0x608u);
                        h.memf(part + 0x100u) = bitsToFloat(0x3F490FDBu);
                        const uint32_t again = h.u32(0x608u);
                        h.memf(again + 0x104u) = bitsToFloat(0xBF490FDBu);
                    }
                    else
                    {
                        const uint32_t part = h.u32(0x608u);
                        h.memf(part + 0x100u) = bitsToFloat(0x3FB2B8C2u);
                    }
                }
                h.u32(0x60Cu) = 0x1Eu;
                nextPhase();
                return;
            }
            case 3:
            {
                if (tick())
                {
                    const int32_t id = static_cast<int32_t>(h.u32(0x604u));
                    if (id < 0x940)
                    {
                        const uint32_t no = static_cast<uint32_t>(id - 0x900);
                        h.call(kSetGodReel, 0x1BF1A4u, {word(kSaveData), word(no)});
                        const uint32_t scroll = h.at32(kCockpit) + 0x1CB0u;
                        h.call(kOnScroll, 0x1BF1BCu, {word(scroll), word(no & 0xFFFFu), word(0u)});
                    }
                    else
                    {
                        const uint32_t no = static_cast<uint32_t>(id - 0xA00);
                        h.call(kGrantSkill, 0x1BF1D8u, {word(kSkillWork), word(no), word(1u)});
                        const uint32_t scroll = h.at32(kCockpit) + 0x1CB0u;
                        h.call(kOnScroll, 0x1BF1F0u, {word(scroll), word(no & 0xFFFFu), word(1u)});
                    }
                    h.u32(0x60Cu) = 0x78u;
                    h.phaseInto(static_cast<uint8_t>(obj.phase() + 1u)); // [fr] F1: runs on into it (phase 4)
                }
                if (const uint32_t item = h.u32(0x608u); item != 0u)
                {
                    const uint32_t at = h.at32(item + 0xF0u);
                    h.memf(at + 4u) = fadd(h.memf(at + 4u), rate::perFrame(0x3E3851ECu, 0x3DB851ECu, rate::Per::Div)); // [fr] const 0x1BF214
                }
                [[fallthrough]];
            }
            case 4:
                if (tick())
                {
                    if (const uint32_t item = h.u32(0x608u); item != 0u)
                    {
                        h.call(kReleaseObj, 0x1BF268u, {word(item)});
                        const uint32_t messages = h.at32(kMessages);
                        h.call(kDeleteMess, 0x1BF278u, {word(messages), word(0x30F0u)});
                    }
                    obj.phase() = uint8_t{10};
                }
                return;
            case 10:
                if (tick())
                {
                    obj.phase() = uint8_t{0};
                    obj.mode() = uint8_t{3};
                }
                return;
            default:
                return;
            }
        }

        // ---- func_001C9AF0 (a dropped weapon, cOmWeapon): falls spinning, lands, plays its sound, waits ---------------------------------
        // Steps: 0 / 1 fall (the body, child 0, spins) until the line below is hit within 0.15 of the floor, then 2 waits (kind 0x3AF
        // goes back to mode 1 when +0x674 runs out), 3 rests, 4 / 5 fall for 15 frames and go back to mode 1. A held weapon (+0x600) does nothing.
        constexpr uint32_t kCheckWater = 0x1D0B38u; // LineObj_checkWaterHit(self)
        // The landing sound by actorId - 0x361 (the jump table at 0x42A120, 0x57 entries; out of range: group 0).
        struct Landing
        {
            uint32_t bank, se, ra;
        };
        constexpr Landing kLandings[6] = {{0u, 0x115u, 0x1C9D74u}, {0u, 0x116u, 0x1C9D74u}, {0u, 0x11Eu, 0x1C9D74u},
                                          {0u, 0xEAu, 0x1C9D74u},  {2u, 0x27u, 0x1C9D74u},  {2u, 0xD4u, 0x1C9DA4u}};
        constexpr uint8_t kLandingOf[0x57] = {0, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 1, 1, 5, 0, 0, 0, 0, 1, 0, 0, 4};
        template <class Env>
        void dropWeapon(Om<Env> &h)
        {
            const auto obj = h.obj();
            const bool k1 = rate::k() == 1u;
            h.call(kSpeedRate, 0x1C9B14u, {word(kEmManage)});
            const float rate = h.f0(); // f20
            const uint32_t body = h.part(0u);
            if (h.u32(0x600u) != 0u)
                return;
            const uint32_t to = h.localAddress(0x40u), from = h.localAddress(0x50u), hit = h.localAddress(0x60u);
            const __m128 unit = _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0));
            h.storeVec(to, unit);
            h.storeVec(from, h.loadVec(h.u32(0xF0u)));
            h.storeVec(hit, unit);
            const uint8_t step = obj.step();
            if (step > 5u)
                return;
            const auto speed = h.flt32(0x630u), fuse = h.flt32(0x674u);
            const float pull = fmul(rate, bitsToFloat(0x3C54FDF4u));
            const auto spinBody = [&]() {
                if (body != 0u)
                    h.memf(body + 0x100u) = fadd(h.memf(body + 0x100u), fmul(rate, bitsToFloat(0x3F060A92u)));
            };
            const auto moveY = [&]() { h.memf(h.u32(0xF0u) + 4u) = fadd(h.memf(h.u32(0xF0u) + 4u), fmul(speed, rate)); };
            const auto done = [&]() { h.setState(1, 0, 0, 0); };
            // The line below the weapon; true once it has come down to the floor (it stops there).
            const auto probe = [&](uint32_t ra) {
                const uint32_t pos = h.u32(0xF0u);
                if (to != pos)
                    for (uint32_t i = 0; i < 12u; i += 4u)
                        h.loc32(0x40u + i) = h.m32(pos + i);
                const float toY = h.locf(0x44u), fromY = h.locf(0x54u);
                h.loc32(0x20u) = 1u;
                h.loc32(0x0u) = 0u;
                h.loc32(0x8u) = 0u;
                h.locf(0x44u) = fsub(toY, 1.0f);
                h.loc32(0x10u) = 0u;
                h.locf(0x54u) = fadd(fromY, 0.5f);
                h.loc32(0x18u) = 0u;
                if (h.call(kChkLine, ra, {word(from), word(to), word(hit), word(0u), word(2u), word(0x534u), word(0u), word(0u)}) == 0u)
                    return false;
                const float rest = fadd(h.locf(0x64u), bitsToFloat(0x3E19999Au));
                const uint32_t at = h.u32(0xF0u);
                if (!flt(h.memf(at + 4u), rest))
                    return false;
                h.memf(at + 4u) = rest;
                speed = 0.0f;
                return true;
            };
            const auto enterFall = [&](uint8_t unk531, float time) {
                const uint32_t next = static_cast<uint32_t>(obj.step()) + 1u;
                h.u8(0x531u) = unk531;
                fuse = time;
                h.stepInto(static_cast<uint8_t>(next)); // [fr] F1: runs on into it
                h.u16(0x56Au) = uint16_t{0};
            };
            if (step <= 1u)
            {
                if (step == 0u)
                    enterFall(2u, 450.0f);
                spinBody();
                moveY();
                float lowered;
                if (k1)
                    lowered = fsub(speed, pull);
                else // [fr] km_fps60_arc_f0f2_s0 (plain float operators)
                {
                    lowered = static_cast<float>(speed) - pull;
                    h.memf(h.u32(0xF0u) + 4u) = h.memf(h.u32(0xF0u) + 4u) + pull * rate * static_cast<float>(rate::k() - 1u) * 0.5f;
                }
                speed = lowered;
                if (flt(lowered, bitsToFloat(0xBFF9999Au)))
                    return done();
                if (probe(0x1C9C98u))
                {
                    const uint32_t group = static_cast<uint32_t>(h.u16(0x2FEu)) - 0x361u;
                    const Landing &sound = kLandings[group < 0x57u ? kLandingOf[group] : 0u];
                    h.sound(sound.bank, sound.se, sound.ra);
                    h.call(kSetEffect, 0x1C9DC4u, {word(0u), word(0x2Du), h.s(), word(0u), word(0xFFFFFFFFu), word(0xFFFFFFFFu)});
                    const uint32_t next = static_cast<uint32_t>(obj.step()) + 1u;
                    obj.step() = static_cast<uint8_t>(next);
                    if (body != 0u)
                    {
                        h.m32(body + 0x108u) = 0u;
                        h.m32(body + 0x100u) = 0u;
                        h.m32(body + 0x104u) = 0u;
                    }
                }
                h.call(kCheckWater, 0x1C9DE8u, {h.s()});
                return;
            }
            if (step == 2u)
            {
                const auto count = h.u16(0x56Au);
                h.countDown(count); // [fr] hook 0x1C9DF4
                if (static_cast<int16_t>(count) <= 0)
                {
                    count = uint16_t{0x3C};
                    const uint32_t where = h.u32(0xF0u);
                    h.call(kSetEffectPos, 0x1C9E2Cu, {word(0u), word(0x1Bu), word(0u), word(where), word(0xFFFFFFFFu)}, {1.0f});
                }
                h.u8(0x664u) = uint8_t{1};
                moveY();
                const float lowered = fsub(speed, pull);
                speed = lowered;
                if (flt(lowered, bitsToFloat(0xBFF9999Au)))
                    return done();
                probe(0x1C9F08u);
                if (h.u16(0x2FEu) != 0x3AFu)
                    return;
                const float left = fsub(fuse, rate);
                fuse = left;
                if (fle(left, 0.0f))
                    done();
                return;
            }
            if (step == 3u)
            {
                h.u8(0x664u) = uint8_t{1};
                h.u8(0x665u) = uint8_t{1};
                return;
            }
            if (step == 4u)
                enterFall(0xFFu, 15.0f);
            spinBody();
            moveY();
            const float left = fsub(fuse, rate), lowered = fsub(speed, pull);
            fuse = left;
            speed = lowered;
            if (fle(left, 0.0f))
                done();
        }

        // ---- func_001CA238 (a thrown weapon, cOmWeapon): trail effects, flight along its velocity, burst, wait ---------------------------
        // Steps: 0 starts the trail (kind 0x37E: one effect, others two), turns it along the velocity and gives it 90 frames of life; 1 moves it by
        // velocity x rate, arms the hit volume and ends at a wall or when the life runs out; 2 drops the trail (not for kind 0x3AE), bursts and
        // plays the sound; 3 waits 30 frames (+0x568) and goes back to mode 1.
        constexpr uint32_t kAtan2 = 0x1F8180u;       // capVu0Atan2(y, x)
        constexpr uint32_t kGiveInit = 0x1FD988u, kGiveRadius = 0x1FD7B0u, kGiveHitVec = 0x1FD308u, kNoteWeapon = 0x292F70u;
        template <class Env>
        void throwWeapon(Om<Env> &h)
        {
            const auto obj = h.obj();
            h.call(kSpeedRate, 0x1CA264u, {word(kEmManage)});
            const float rate = h.f0(); // f20
            const uint32_t to = h.localAddress(0x30u), from = h.localAddress(0x40u), hit = h.localAddress(0x50u);
            const __m128 unit = _mm_castsi128_ps(_mm_set_epi32(0x3F800000, 0, 0, 0));
            h.storeVec(to, unit);
            h.storeVec(from, h.loadVec(h.u32(0xF0u)));
            h.storeVec(hit, unit);
            const uint8_t step = obj.step();
            if (step > 3u)
                return;
            const uint32_t vel = h.self + 0x640u;
            const auto life = h.flt32(0x660u);
            if (step == 0u)
            {
                const uint32_t kind = h.u16(0x2FEu);
                if (kind == 0x37Eu)
                    h.call(kSetEffect, 0x1CA2F0u, {word(0xBDu), word(0x1Fu), h.s(), word(0u), word(8u), word(0xFFFFFFFFu)});
                else
                {
                    h.call(kSetEffect, 0x1CA314u, {word(0x58u), word(0x51u), h.s(), word(0u), word(8u), word(0xFFFFFFFFu)});
                    h.call(kSetEffect, 0x1CA334u, {word(0x58u), word(0x53u), h.s(), word(0u), word(8u), word(0xFFFFFFFFu)});
                }
                const float vx = h.flt32(0x640u), vz = h.flt32(0x648u), vy = h.flt32(0x644u);
                const float len = ps2FpuSqrt(h.ctx->fcr31, fadd(fmul(vx, vx), fmul(vz, vz)));
                h.call(kAtan2, 0x1CA35Cu, {}, {vy, len});
                h.flt32(0x100u) = -h.f0();
                const float ax = h.flt32(0x640u), az = h.flt32(0x648u);
                h.call(kAtan2, 0x1CA370u, {}, {ax, az});
                const uint32_t next = static_cast<uint32_t>(obj.step()) + 1u;
                h.flt32(0x104u) = h.f0();
                life = 90.0f;
                h.u8(0x531u) = uint8_t{2};
                h.stepInto(static_cast<uint8_t>(next)); // [fr] F1: runs on into it
                h.u32(0x108u) = 0u;
            }
            if (step <= 1u)
            {
                const uint32_t scaled = h.localAddress(0x70u), shift = h.localAddress(0x60u);
                h.storeVec(scaled, h.loadVec(vel));
                h.scaleXyz(scaled, rate);
                h.storeVec(shift, h.loadVec(scaled));
                h.addXyz(h.u32(0xF0u), shift);
                const uint32_t pos = h.u32(0xF0u);
                if (to != pos)
                    for (uint32_t i = 0; i < 12u; i += 4u)
                        h.loc32(0x30u + i) = h.m32(pos + i);
                h.loc32(0x20u) = 1u;
                h.loc32(0x0u) = 0u;
                h.loc32(0x8u) = 0u;
                h.loc32(0x10u) = 0u;
                h.loc32(0x18u) = 0u;
                if (h.call(kChkLine, 0x1CA440u, {word(from), word(to), word(hit), word(0u), word(7u), word(0x534u), word(0u), word(0u)}) != 0u)
                {
                    const uint32_t at = h.u32(0xF0u);
                    if (at != hit)
                        for (uint32_t i = 0; i < 12u; i += 4u)
                            h.m32(at + i) = h.loc32(0x50u + i);
                    obj.step() = uint8_t{2};
                }
                const uint32_t give0 = h.u32(0x650u);
                h.call(kGiveInit, 0x1CA47Cu, {word(give0), word(1u)});
                const uint32_t give1 = h.u32(0x650u);
                h.template mem<int16_t>(give1 + 0x46u) = int16_t{0x37};
                const uint32_t give2 = h.u32(0x650u);
                h.m32(give2 + 0x4Cu) = 10u;
                const uint32_t give3 = h.u32(0x650u);
                h.call(kCollActive, 0x1CA4A0u, {word(give3), word(1u)});
                const uint32_t give4 = h.u32(0x650u), node = h.u32(0x654u);
                h.call(kGiveRadius, 0x1CA4B8u, {word(give4), word(node)}, {bitsToFloat(0x3E99999Au)});
                const uint32_t give5 = h.u32(0x650u);
                h.template mem<int16_t>(give5 + 0x44u) = int16_t{0xFF};
                h.m32(give5 + 0x40u) = 0u;
                const uint32_t give6 = h.u32(0x650u);
                h.call(kGiveHitVec, 0x1CA4D4u, {word(give6), word(vel)});
                const uint32_t where = h.u32(0xF0u);
                h.call(kNoteWeapon, 0x1CA4E0u, {word(kEmManage), word(where)});
                const float left = fsub(life, rate);
                life = left;
                if (fle(left, 0.0f))
                    obj.step() = uint8_t{2};
                return;
            }
            if (step == 2u)
            {
                if (h.u16(0x2FEu) != 0x3AEu)
                    h.call(kKillEffect, 0x1CA524u, {h.s(), word(8u), word(2u)});
                const uint32_t where = h.u32(0xF0u);
                h.call(kSetEffectPos, 0x1CA544u, {word(0x58u), word(0x52u), word(0u), word(where), word(0xFFFFFFFFu)}, {1.0f});
                h.sound(0u, 0x101u, 0x1CA56Cu);
                h.u16(0x568u) = uint16_t{0x1E};
                h.nextStepInto(); // [fr] F1: runs on into it
            }
            const auto wait = h.u16(0x568u);
            h.countDown(wait); // [fr] hook 0x1CA584
            if (static_cast<int16_t>(wait) <= 0)
                h.setState(1, 0, 0, 0);
        }

        constexpr Function kTopple{"func_00178980", 0x178980u, 0x78u, 0u, 0x604u}, kFade{"func_00172570", 0x172570u, 0x2E0u, 0x60u, 0xD96u},
            kShake{"func_00186398", 0x186398u, 0x200u, 0x60u, 0xE20u}, kGate{"func_001A7A28", 0x1A7A28u, 0x478u, 0xD0u, 0x62Au},
            kBall{"func_001B3548", 0x1B3548u, 0x80u, 0u, 0x2F6u}, kLid{"func_001BF2F0", 0x1BF2F0u, 0x138u, 0u, 0x604u},
            kModel{"func_001B76D8", 0x1B76D8u, 0x230u, 0x50u, 0x5DCu}, kSpin{"func_001CA040", 0x1CA040u, 0x1B8u, 0x50u, 0x688u},
            kBlade{"func_001B4528", 0x1B4528u, 0x3B8u, 0x60u, 0x65Cu},
            kRock{"func_001B0540", 0x1B0540u, 0x2F8u, 0x50u, 0x628u},
            kSpinOffer{"cObj_spinAndOfferCut", 0x1BF5E0u, 0x1F8u, 0x70u, 0x604u},
            kThrown{"func_001C86E8", 0x1C86E8u, 0x248u, 0xD0u, 0x624u},
            kFall{"func_001BBC08", 0x1BBC08u, 0x240u, 0x20u, 0x56Cu},
            kFadeMeshes{"func_001AC370", 0x1AC370u, 0x4C8u, 0x50u, 0x628u},
            kHitMeshes{"func_001AC980", 0x1AC980u, 0x1D0u, 0x20u, 0x628u},
            kSwing{"func_001ACB78", 0x1ACB78u, 0x558u, 0x30u, 0x798u},
            kDoor{"func_001AD0D0", 0x1AD0D0u, 0x4F8u, 0x60u, 0x79Cu},
            kAttack{"func_001AB168", 0x1AB168u, 0x5C8u, 0xF0u, 0x9ECu},
            kShot{"func_001B6A30", 0x1B6A30u, 0x3E0u, 0xD0u, 0x630u},
            kChest{"func_001BEBA0", 0x1BEBA0u, 0x748u, 0xD0u, 0x610u},
            kWeapon{"func_001C9AF0", 0x1C9AF0u, 0x550u, 0xB0u, 0x678u},
            kThrownWeapon{"func_001CA238", 0x1CA238u, 0x390u, 0xE0u, 0x664u};

        template <class Env, const Function &F, void (*Body)(Om<Env> &)>
        bool onObject(Env &env, R5900Context *ctx)
        {
            Om<Env> h(env, ctx, F.frame);
            if (!h.enter(F.object, F.frame))
                return false;
            Body(h);
            return h.leave();
        }
        template <class Env, const Function &F, void (*Body)(Om<Env> &)>
        bool onLeaf(Env &env, R5900Context *ctx)
        {
            Om<Env> h(env, ctx, 0u);
            if (!recordAt(h.self, F.object, h.at))
                return false;
            Body(h);
            return returnToCaller(ctx);
        }
        template <class Env, int T>
        bool rockerOn(Env &env, R5900Context *ctx)
        {
            Om<Env> h(env, ctx, kRockers[T].fn.frame);
            if (!h.enter(kRockers[T].fn.object, kRockers[T].fn.frame))
                return false;
            rock(h, kRockers[T]);
            return h.leave();
        }
        template <int T>
        void addRocker()
        {
            const Function &f = kRockers[T].fn;
            kamite::native::registerFunction(handlerNative(f.name, f.address, f.size, "om_states", true, &guest::onFiber<&rockerOn<RealEnv, T>>, &rockerOn<ShadowEnv, T>));
        }
        template <const Function &F, void (*Real)(Om<RealEnv> &), void (*Shadow)(Om<ShadowEnv> &)>
        void add()
        {
            kamite::native::registerFunction(handlerNative(F.name, F.address, F.size, "om_states", true, &guest::onFiber<&onObject<RealEnv, F, Real>>,
                                                           &onObject<ShadowEnv, F, Shadow>));
        }
        template <const Function &F, void (*Real)(Om<RealEnv> &), void (*Shadow)(Om<ShadowEnv> &)>
        void addLeaf()
        {
            NativeFunction fn{F.name, F.address, "om_states", true, &onLeaf<RealEnv, F, Real>, &onLeaf<ShadowEnv, F, Shadow>, nullptr};
            fn.flags = NativeFunction::kRenderPath;
            fn.returns = 0u;
            fn.size = F.size;
            kamite::native::registerFunction(fn);
        }
    }

    // Family "om_states" (KAMITE_NATIVE_OM_STATES=0 / KAMITE_NATIVE_OFF=om_states: the recompiled functions with their hooks).
    void registerOmMoreNatives()
    {
        addLeaf<kTopple, &topple<RealEnv>, &topple<ShadowEnv>>();
        add<kFade, &fadeByDistance<RealEnv>, &fadeByDistance<ShadowEnv>>();
        add<kShake, &shakePart<RealEnv>, &shakePart<ShadowEnv>>();
        add<kGate, &gate<RealEnv>, &gate<ShadowEnv>>();
        addLeaf<kBall, &settleBall<RealEnv>, &settleBall<ShadowEnv>>();
        addLeaf<kLid, &turnLid<RealEnv>, &turnLid<ShadowEnv>>();
        add<kModel, &modelUpdate<RealEnv>, &modelUpdate<ShadowEnv>>();
        add<kSpin, &spinDown<RealEnv>, &spinDown<ShadowEnv>>();
        add<kBlade, &blade<RealEnv>, &blade<ShadowEnv>>();
        add<kRock, &rollRock<RealEnv>, &rollRock<ShadowEnv>>();
        add<kSpinOffer, &spinAndOffer<RealEnv>, &spinAndOffer<ShadowEnv>>();
        add<kThrown, &thrown<RealEnv>, &thrown<ShadowEnv>>();
        add<kFall, &fallAway<RealEnv>, &fallAway<ShadowEnv>>();
        add<kFadeMeshes, &fadeMeshes<RealEnv>, &fadeMeshes<ShadowEnv>>();
        add<kHitMeshes, &hitMeshes<RealEnv>, &hitMeshes<ShadowEnv>>();
        add<kSwing, &swingArms<RealEnv>, &swingArms<ShadowEnv>>();
        add<kDoor, &openDoor<RealEnv>, &openDoor<ShadowEnv>>();
        add<kAttack, &attackOpen<RealEnv>, &attackOpen<ShadowEnv>>();
        add<kShot, &flyShot<RealEnv>, &flyShot<ShadowEnv>>();
        add<kChest, &openChest<RealEnv>, &openChest<ShadowEnv>>();
        add<kWeapon, &dropWeapon<RealEnv>, &dropWeapon<ShadowEnv>>();
        add<kThrownWeapon, &throwWeapon<RealEnv>, &throwWeapon<ShadowEnv>>();
        addRocker<0>();
        addRocker<1>();
    }
}
