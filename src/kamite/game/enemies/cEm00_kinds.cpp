// The enemy kinds' own code, native (family "em_kinds"). The decomp has not matched any of these functions; they are written
// from the disassembly.
//   func_00279390  a step machine that walks the enemy to a point of Gene's body (his part 6), turns it toward him, then plays a motion
//   func_002890A0  the swing of the part 0x1D for the kinds 0x2A7 / 0x2AB (the bust of the first class)
//   func_0028AE18  the same swing for the second class (its own swing vector, speed and arm)
//   func_0028A780  a one-motion step machine: a random motion and a sound, ten updates of turning toward whoever hit the enemy
// Frame-rate lines are marked [fr]: at k = 1 (30 FPS) they do nothing (the decomp's logic); at k > 1 they are what the fps60 hooks of
// the recompiled functions did (recomp/kamite.toml, enemy_steps.cpp, frame_patches.cpp).

#include "kamite/game/enemies/enemy_handler.h"
#include "kamite/game/enemies/hold_native.h"

#include <bit>

namespace kamite::game::enemies
{
    namespace
    {
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The decomp's callees (names and addresses).
        namespace C
        {
            constexpr uint32_t sceVu0ApplyMatrix = 0x30A2B0u;
            constexpr uint32_t MtxInverse = 0x147568u;
            constexpr uint32_t capVu0Atan2 = 0x1F8180u;
            constexpr uint32_t capVu0MagnitudeSqXZ = 0x1F7EB0u;
            constexpr uint32_t Turn_dest_dir = 0x2DA1F8u;
            constexpr uint32_t Adjust_theta = 0x1F7D48u;
            constexpr uint32_t func_002799B8 = 0x2799B8u;
            constexpr uint32_t Getplayer = 0x2DB6B0u;
            constexpr uint32_t Rnd = 0x31CEF8u;
            constexpr uint32_t cModel_calcNullPart = 0x14A2B0u;
            constexpr uint32_t Add_nullspeed = 0x2DA9B8u;
        } // namespace C

        constexpr float kPi8 = std::bit_cast<float>(0x3EC90FDBu);        // pi / 8
        constexpr float kPi32 = std::bit_cast<float>(0x3DC90FDBu);       // pi / 32
        constexpr float kLimit = std::bit_cast<float>(0x3F060A92u);      // 30 degrees
        constexpr float kTenth = std::bit_cast<float>(0x3DCCCCCDu);      // 0.1
        constexpr float kFifth = std::bit_cast<float>(0x3E4CCCCDu);      // 0.2

        template <class Env>
        struct Kind : Enemy<Env>
        {
            using E = Enemy<Env>;
            Kind(Env &e, R5900Context *c, uint32_t frame) : E(e, c, frame) {}

            // cEm00's fields, raw (the decomp's names where it has them)
            view::Field<Env, uint8_t> u8(uint32_t offset) const { return this->template field<uint8_t>(offset); }
            view::Field<Env, uint16_t> u16(uint32_t offset) const { return this->template field<uint16_t>(offset); }
            view::Field<Env, int32_t> i32(uint32_t offset) const { return this->template field<int32_t>(offset); }
            view::Field<Env, uint32_t> u32(uint32_t offset) const { return this->template field<uint32_t>(offset); }
            view::Field<Env, float> f32(uint32_t offset) const { return this->template field<float>(offset); }
            template <class T>
            view::Field<Env, T> mem(uint32_t address) const { return this->E::template mem<T>(address); }
            template <class T>
            view::Field<Env, T> local(uint32_t offset) const { return this->E::template local<T>(offset); }
            uint32_t spAt(uint32_t offset) const { return this->localAddress(offset); }

            float callF(uint32_t target, uint32_t ra, std::initializer_list<Arg> args, std::initializer_list<float> floats)
            {
                this->call(target, ra, args, floats);
                return this->f0();
            }

            // ---- vectors (VU0), in memory ----
            static __m128 xyzMask() { return _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)); }
            // dst = (a - b).xyz, a's w (vsub.xyz)
            void subXyz(uint32_t dst, uint32_t a, uint32_t b) const
            {
                const __m128 x = this->loadVec(a), y = this->loadVec(b);
                this->storeVec(dst, PS2_VBLEND(x, PS2_VSUB(x, y), xyzMask()));
            }
            // v.xyz = v.xyz x k, w kept (vmulx.xyz)
            void scaleXyz(uint32_t v, float k) const
            {
                const __m128 x = this->loadVec(v);
                this->storeVec(v, PS2_VBLEND(x, PS2_VMUL(x, _mm_set1_ps(k)), xyzMask()));
            }
            // the three words x, y, z of a vector copied as they are (cVec_copy3: nothing when it is the same vector)
            void copy3(uint32_t to, uint32_t from) const
            {
                if (to == from)
                    return;
                for (uint32_t i = 0; i < 12u; i += 4u)
                    mem<uint32_t>(to + i) = static_cast<uint32_t>(mem<uint32_t>(from + i));
            }
        };

        // ================================================================================================================
        // func_00279390: step 0 starts a motion, step 1 draws the enemy to a point of Gene's body and turns it toward him
        // while the motion plays; the motion's end hands over to func_002799B8. Gene (D_00586A7C) in his mode 1, or farther than
        // 1.0 (squared) from the enemy's own start point, resets the enemy to idle phase 5.
        // ================================================================================================================
        template <class Env>
        struct S279390 : Kind<Env>
        {
            using B = Kind<Env>;
            using B::B;
            static constexpr uint32_t kFrame = 0xB0u;
            static constexpr uint32_t kGene = 0x586A7Cu; // D_00586A7C: Gene's object, 0 when none
            static constexpr uint32_t kPoint = 0x00u;    // the point (a vector on the frame; w stays 1)
            static constexpr uint32_t kBody = 0x20u;     // the offset in Gene's part space
            static constexpr uint32_t kWork = 0x50u;     // the offset in the enemy's space

            // the point to walk to: Gene's part 6 matrix x (-0.04, 0.08, 0) (stays the enemy's own position without him)
            void findPoint(uint32_t gene)
            {
                this->setLocalVec(kBody, bitsToFloat(0xBD23D70Au), bitsToFloat(0x3DA3D70Au), 0.0f, 1.0f);
                const uint32_t parts = this->template mem<uint8_t>(gene + 0x2B4u);
                uint32_t part = 0u;
                if (6u < parts)
                {
                    const uint32_t children = this->template mem<uint32_t>(gene + 0x278u);
                    part = this->template mem<uint32_t>(children + 0x18u);
                }
                if (part == 0u)
                    return;
                this->storeVec(this->spAt(kWork), this->loadVec(this->spAt(kBody)));
                this->call(C::sceVu0ApplyMatrix, 0x279460u, {word(this->spAt(kWork)), word(part + 0x80u), word(this->spAt(kWork))});
                this->copy3(this->spAt(kPoint), this->spAt(kWork));
            }

            // the step toward the point: a tenth of the way x the speed rate, and the turn toward Gene's yaw
            void follow(uint32_t gene)
            {
                const uint32_t pos = this->u32(0xF0u);
                const uint32_t toward = this->spAt(0x30u);
                this->setLocalVec(0x30u, 0.0f, 0.0f, 0.0f, 1.0f);
                this->subXyz(toward, this->spAt(kPoint), pos);
                this->storeVec(this->spAt(0x20u), this->loadVec(toward));
                this->template local<float>(0x10u) = this->template local<float>(0x20u);
                this->template local<float>(0x14u) = this->template local<float>(0x24u);
                this->template local<float>(0x18u) = this->template local<float>(0x28u);
                this->storeVec(this->spAt(0x40u), this->loadVec(this->spAt(0x10u)));
                this->scaleXyz(this->spAt(0x40u), kTenth);
                this->storeVec(this->spAt(0x30u), this->loadVec(this->spAt(0x40u)));
                const float rate = this->f32(0x5A8u);
                this->storeVec(this->spAt(0x40u), this->loadVec(this->spAt(0x30u)));
                this->scaleXyz(this->spAt(0x40u), rate);
                this->storeVec(this->spAt(0x20u), this->loadVec(this->spAt(0x40u)));
                this->addXyz(pos, this->spAt(0x20u));
                const float rate2 = this->f32(0x5A8u);
                const float limit = fmul(rate2, kPi32);
                const float geneYaw = this->template mem<float>(gene + 0x104u);
                const float ownYaw = this->f32(0x104u);
                const float turn = this->callF(C::Turn_dest_dir, 0x2795B0u, {}, {ownYaw, geneYaw, limit});
                const float sum = fadd(this->f32(0x104u), turn);
                this->f32(0x104u) = sum;
                const float adjusted = this->callF(C::Adjust_theta, 0x2795C4u, {}, {sum});
                this->f32(0x104u) = adjusted;
            }

            // 0x279604: Gene hit or the enemy too far from its start point: back to idle phase 5
            void tail(uint32_t gene)
            {
                if (gene == 0u)
                    return;
                bool reset = this->template mem<uint8_t>(gene + 0x2F4u) == 1u;
                if (!reset)
                {
                    const uint32_t pos = this->u32(0xF0u);
                    const float distance = this->callF(C::capVu0MagnitudeSqXZ, 0x279624u, {word(pos), word(this->spAt(kPoint))}, {});
                    reset = flt(1.0f, distance);
                }
                if (reset)
                    this->setState(0u, 5u, 0u, 0u);
            }

            void run()
            {
                const uint32_t gene = this->template mem<uint32_t>(kGene);
                this->setLocalVec(kPoint, 0.0f, 0.0f, 0.0f, 1.0f);
                this->setLocalVec(0x10u, 0.0f, 0.0f, 0.0f, 1.0f);
                this->copy3(this->spAt(kPoint), this->u32(0xF0u));
                if (gene != 0u)
                    findPoint(gene);
                const uint32_t step = this->u8(0x2F6u);
                if (step > 1u)
                {
                    tail(gene);
                    return;
                }
                if (step == 0u)
                {
                    this->startMotion(0x2794D0u, this->record(0x34u), this->record(0x38u), 5u, 0.0f, 0u);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s1_v0 0x2794D8
                }
                if (gene != 0u)
                    follow(gene);
                if (this->moveMotion(0x2795D0u))
                {
                    this->call(C::func_002799B8, 0x2795E0u, {this->s()});
                    return;
                }
                this->nullSpeeds(0x2795F8u, 0x279604u);
                tail(gene);
            }
        };

        // ================================================================================================================
        // func_002890A0 / func_0028AE18: the swing of the part 0x1D of the kinds 0x2A7 and 0x2AB. The push on the part is the angle,
        // over a short arm, of the point the bone left behind since the last update (in the bone's own space), x 0.5 x the speed
        // rate; the part's pitch (+0x100) takes it and the swing's speed adds to it. The two functions differ in where they keep
        // the swing (a cVec, and its speed) and in the arm (a float of the class's data).
        // ================================================================================================================
        struct SwingFirst
        {
            static constexpr uint32_t kSwing = 0x15F0u, kSpeed = 0x1600u, kArm = 0x3C0460u;
            static constexpr uint32_t raInverse = 0x289178u, raApply = 0x289190u, raAtan = 0x2891D0u, raPush = 0x2892E0u;
        };
        struct SwingSecond
        {
            static constexpr uint32_t kSwing = 0x15E0u, kSpeed = 0x15F0u, kArm = 0x3C0488u;
            static constexpr uint32_t raInverse = 0x28AEF0u, raApply = 0x28AF08u, raAtan = 0x28AF48u, raPush = 0x28B058u;
        };

        template <class Env, class P>
        struct Swing : Kind<Env>
        {
            using B = Kind<Env>;
            using B::B;
            static constexpr uint32_t kFrame = 0x100u;
            static constexpr uint32_t kPartIndex = 0x1Du;
            static constexpr uint32_t kPush = 0x50u, kPoint = 0x60u, kInverse = 0x10u, kWork = 0x70u; // the frame

            void run()
            {
                const int32_t no = this->i32(0x564u);
                if (no != 0x2A7 && no != 0x2AB)
                    return;
                const uint32_t n = this->u8(0x2B4u); // partNum
                uint32_t part = 0u;
                if (kPartIndex < n)
                {
                    const uint32_t children = this->u32(0x278u);
                    part = this->template mem<uint32_t>(children + 4u * kPartIndex);
                }
                if (part == 0u)
                    return;
                this->setLocalVec(kPush, 0.0f, 0.0f, 0.0f, 1.0f);
                this->setLocalVec(kWork, 0.0f, 0.0f, 0.0f, 1.0f);
                // the enemy's move since the last update (position - posA): x and z go to the push
                const uint32_t pos = this->u32(0xF0u);
                this->subXyz(this->spAt(kWork), pos, this->self + 0x490u);
                this->storeVec(this->spAt(kPoint), this->loadVec(this->spAt(kWork)));
                const float x = this->template local<float>(kPoint), z = this->template local<float>(kPoint + 8u);
                this->template local<float>(kPush) = x;
                this->template local<float>(kPush + 8u) = z;
                this->template local<uint32_t>(kPush + 4u) = 0u;
                // the swing takes the push, then goes through the bone's inverse matrix (part + 0x80)
                this->addXyz(this->self + P::kSwing, this->spAt(kPush));
                const uint32_t matrix = part + 0x80u;
                this->call(C::MtxInverse, P::raInverse, {word(this->spAt(kInverse)), word(matrix)});
                this->storeVec(this->spAt(kWork), this->loadVec(this->self + P::kSwing));
                this->call(C::sceVu0ApplyMatrix, P::raApply, {word(this->spAt(kWork)), word(this->spAt(kInverse)), word(this->spAt(kWork))});
                this->storeVec(this->spAt(kPoint), this->loadVec(this->spAt(kWork)));
                if (rate::k() > 1u) // [fr] km_rate_em_swing_point_a2 / _a5: the point the bone left behind, as the whole 30 FPS frame's move
                {
                    const float k = static_cast<float>(rate::k());
                    const float arm = this->template mem<float>(P::kArm);
                    const float px = this->template local<float>(kPoint), py = this->template local<float>(kPoint + 4u);
                    const float pz = this->template local<float>(kPoint + 8u);
                    this->template local<float>(kPoint) = px * k;
                    this->template local<float>(kPoint + 4u) = py * k;
                    this->template local<float>(kPoint + 8u) = arm + (pz - arm) * k;
                }
                const float f0 = this->template local<float>(kPoint), f1 = this->template local<float>(kPoint + 8u);
                float f13 = fmul(f0, f0);
                const float f12 = this->template local<float>(kPoint + 4u);
                const float f2s = fmul(f1, f1);
                this->template local<float>(kPush) = f0;
                this->template local<float>(kPush + 4u) = f12;
                this->template local<float>(kPush + 8u) = f1;
                f13 = fadd(f13, f2s);
                f13 = ps2FpuSqrt(this->ctx->fcr31, f13);
                // the push's pitch (negated), within +-30 degrees, x 0.5 x the speed rate: added to the part's pitch (+0x100), and
                // the swing's speed x the rate too; past the limit the pitch stays at it and the speed stops
                float lean = -this->callF(C::capVu0Atan2, P::raAtan, {}, {f12, f13});
                if (flt(kLimit, lean))
                    lean = kLimit;
                if (flt(lean, -kLimit))
                    lean = -kLimit;
                const float rate = this->f32(0x5A8u);
                lean = fmul(lean, 0.5f);
                const auto pitch = this->template mem<float>(part + 0x100u);
                const auto speed = this->f32(P::kSpeed);
                float turned = pitch;
                turned = fadd(turned, fmul(lean, rate));
                pitch = turned;
                const float speedNow = speed, rate2 = this->f32(0x5A8u);
                turned = fadd(turned, fmul(speedNow, rate2));
                pitch = turned;
                if (flt(kLimit, turned))
                {
                    pitch = kLimit;
                    speed = 0.0f;
                }
                const float pitchNow = pitch;
                if (flt(pitchNow, -kLimit))
                {
                    pitch = -kLimit;
                    speed = 0.0f;
                }
                // the speed fades (1 - 0.2 rate) and is pushed back by the pitch; the push goes to the bone's space
                const float rate3 = this->f32(0x5A8u);
                const float fade = fsub(1.0f, fmul(rate3, kFifth));
                const float speedLeft = speed;
                float v = fmul(speedLeft, fade);
                speed = v;
                const float pitchLast = pitch;
                this->template local<uint32_t>(kPush) = 0u;
                this->template local<uint32_t>(kPush + 4u) = 0u;
                v = fadd(v, fmul(fmul(-pitchLast, 0.5f), rate3));
                speed = v;
                this->template local<float>(kPush + 8u) = this->template mem<float>(P::kArm);
                this->call(C::sceVu0ApplyMatrix, P::raPush, {word(this->spAt(kPush)), word(matrix), word(this->spAt(kPush))});
                // the push, in the enemy's space again, is the swing (a copy onto itself never happens: sp != the swing)
                this->copy3(this->self + P::kSwing, this->spAt(kPush));
            }
        };

        // ================================================================================================================
        // func_0028A780: step 0 starts one of two motions (a coin toss; the kinds 0x2A7 / 0x2AB skip the first of the two rolls) with
        // a sound and sets the turn timer (+0x5F0) to 10; step 1 (and 0 on) turns toward the one who hit the enemy (+0x670's +0x34)
        // while the timer runs, plays the motion, and goes idle (phase 0) when it ends.
        // ================================================================================================================
        template <class Env>
        struct S28A780 : Kind<Env>
        {
            using B = Kind<Env>;
            using B::B;
            static constexpr uint32_t kFrame = 0x20u;

            void run()
            {
                const uint32_t step = this->u8(0x2F6u);
                if (step > 1u)
                    return;
                if (step == 0u)
                {
                    const int32_t no = this->i32(0x564u);
                    if (no != 0x2A7 && no != 0x2AB)
                        this->call(C::Rnd, 0x28A7CCu, {});
                    const uint32_t roll = this->call(C::Rnd, 0x28A7D8u, {});
                    const uint32_t offset = (roll & 1u) != 0u ? 0x80u : 0x88u;
                    this->startMotion(0x28A818u, this->record(offset), this->record(offset + 4u), 5u, 0.0f, 0u);
                    this->sound(0x28A840u, 1u, 0x5Cu);
                    this->em().timerA() = 10;
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s0_v1 0x28A850
                }
                const uint32_t left = this->exactLoad(view::cEm00Layout::timerA); // [fr] km_fps60_em_cd_s0_5f0 (0x28A7A0, 0x28A854)
                if (left != 0u)
                {
                    this->em().timerA() = static_cast<int32_t>(left - 1u);
                    const uint32_t hurt = this->em().damageTake();
                    const uint32_t by = this->template mem<uint32_t>(hurt + 0x34u);
                    if (by != 0u)
                    {
                        const uint32_t where = this->template mem<uint32_t>(by + 0xF0u);
                        this->turnTo(0x28A890u, where, kPi8);
                    }
                }
                if (this->moveMotion(0x28A898u))
                    this->setState(0u, 0u, 0u, 0u);
                this->call(C::cModel_calcNullPart, 0x28A8B8u, {this->s()});
                this->call(C::Add_nullspeed, 0x28A8C0u, {this->s()});
            }
        };

        // ================================================================================================================
        // func_002856C0 / func_00289E38: the update of the two classes' enemies (cEm00's update through the class's own code): the
        // distance to Gene (+0x618), the class's pre-step, the collision on, the waits counted down, the mode's handler out of the
        // class's table, the fade (alpha at +0x24C, flag 0x10 of +0x250 when it is not opaque), then the body: the sequence's effects,
        // the parts, IK, the swing of the bust, the hit test, the push out of walls and the fall to the floor; the move since the
        // start of the update goes to +0x550 and the position to posA (+0x490). The first class (A) also keeps a second wait (+0x15C0,
        // set to 150 when the point is in front of the camera) and some more flags; the second (B) is the shorter one.
        // ================================================================================================================
        struct KindA
        {
            static constexpr uint32_t kFrame = 0xA0u;
            static constexpr bool kFirst = true;
            static constexpr uint32_t kFlags = 0x15B0u, kClear = 0xFFFEFFDDu, kShown = 0x1604u, kWallOff = 0x30u;
            static constexpr uint32_t kWait = 0x15BCu, kWait2 = 0x15C0u, kGravity = 0x15B4u, kFall = 0x15B8u;
            static constexpr uint32_t kTable = 0x3C03E0u;
            static constexpr uint64_t kModePhase = 0x0000020200000000ull; // mode 2, phase 2: the fade is left as it is
            static constexpr uint32_t kPre = 0x285C58u, kSwing = 0x2890A0u;
            static constexpr uint32_t raGetplayer = 0x2856FCu, raDistance = 0x28570Cu, raPre = 0x285718u, raActiveOn = 0x28573Cu, raFront = 0x2857C4u,
                                      raMode = 0x285874u, raActiveOff = 0x285AB0u, raEffects = 0x285AC0u, raParts = 0x285AC8u, raIk = 0x285AD4u,
                                      raWorld = 0x285ADCu, raSwing = 0x285AE4u, raHit = 0x285AF0u, raWall = 0x285B2Cu, raFloor = 0x285B84u;
        };
        struct KindB
        {
            static constexpr uint32_t kFrame = 0xA0u;
            static constexpr bool kFirst = false;
            static constexpr uint32_t kFlags = 0x15A0u, kClear = 0xFFFEFFDFu, kShown = 0x15F4u, kWallOff = 0x20u;
            static constexpr uint32_t kWait = 0x15ACu, kWait2 = 0u, kGravity = 0x15A4u, kFall = 0x15A8u;
            static constexpr uint32_t kTable = 0x3C0468u;
            static constexpr uint64_t kModePhase = 0x0000010200000000ull; // mode 2, phase 1
            static constexpr uint32_t kPre = 0x28A2E8u, kSwing = 0x28AE18u;
            static constexpr uint32_t raGetplayer = 0x289E74u, raDistance = 0x289E84u, raPre = 0x289E90u, raActiveOn = 0x289EB4u, raFront = 0u,
                                      raMode = 0x289F5Cu, raActiveOff = 0x28A13Cu, raEffects = 0x28A14Cu, raParts = 0x28A154u, raIk = 0x28A160u,
                                      raWorld = 0x28A168u, raSwing = 0x28A170u, raHit = 0x28A17Cu, raWall = 0x28A1B8u, raFloor = 0x28A210u;
        };

        template <class Env, class P>
        struct KindUpdate : Kind<Env>
        {
            using B = Kind<Env>;
            using B::B;
            static constexpr uint32_t kFrame = P::kFrame;
            static constexpr uint32_t kTalk = 0x747A78u;      // D_00747A78: bit 0x40000000 stops the update
            static constexpr uint32_t kCollision = 0x462FC0u; // D_00462FC0
            static constexpr uint32_t kEmManage = 0x5864F0u;  // D_005864F0
            static constexpr uint32_t kFar = 0x44610000u;     // 900.0: the squared distance past which the enemy fades
            static constexpr uint32_t kStart = 0x00u, kWork = 0x10u, kDiff = 0x20u; // the frame's vectors

            void setActive(uint32_t ra, uint32_t on) { this->call(0x1351D8u, ra, {word(kCollision), this->s(), word(on)}); }

            // [fr] the fade's step: 0.1 a 30 FPS frame (the conditional constants 0x285910 / 0x2859A0 / 0x285958 and 0x289FF0 / 0x28A038 /
            // 0x28A07C)
            static float step() { return rate::perFrame(0x3DCCCCCDu, 0x3D4CCCCDu, rate::Per::Div); }

            // the mode's handler: the class's table of 8-byte entries {delta, index, offset / function}: an index >= 0 takes it from a
            // table of the object (at +offset), else it is inline
            void modeHandler()
            {
                const uint32_t mode = this->u8(0x2F4u);
                const uint32_t entry = P::kTable + 8u * mode;
                const int32_t index = this->template mem<int16_t>(entry + 2u);
                uint32_t target = 0u;
                if (index >= 0)
                {
                    const int32_t at = this->template mem<int16_t>(entry + 4u);
                    const uint32_t table = this->template mem<uint32_t>(this->self + static_cast<uint32_t>(at));
                    const uint64_t slot = this->template mem<uint64_t>(table + static_cast<uint32_t>(index) * 8u - 8u);
                    target = static_cast<uint32_t>(slot >> 32);
                    const int32_t delta = this->template mem<int16_t>(entry);
                    const int32_t shift = static_cast<int16_t>(static_cast<uint16_t>(slot & 0xFFFFu)) + delta;
                    this->virtualCall(target, shift);
                    return;
                }
                target = this->template mem<uint32_t>(entry + 4u);
                const int32_t delta = this->template mem<int16_t>(entry);
                this->virtualCall(target, delta);
            }
            // [fr] batch E (claude/f1-map.md "The enemy kinds' step hold"): the enemies' step hold at the mode's call, as the fps60
            // hooks before the original's jalr and after it (km_fps60_kind_hold_*, km_fps60_hold_handler_end at raMode)
            void virtualCall(uint32_t target, int32_t shift)
            {
                stepHold(this->env, this->ctx, this->self, this->at, target, true); // [fr]
                ee::setLow64(this->ctx, ee::a0, word(this->self + static_cast<uint32_t>(shift)).v);
                this->env.callGuest(this->ctx, target, kamite::native::Ra{P::raMode}, true, 1, 0);
                handlerReturned(this->env); // [fr]
            }

            // the fade out (past 900 and not "always shown"): alpha -= step, hidden (flag 0x10) while it is more than 0.15; the fade in
            // otherwise: alpha += step up to 1.0
            void fade(bool out)
            {
                if (out)
                {
                    float alpha = this->f32(0x24Cu);
                    if (flt(1.0f, alpha))
                    {
                        this->f32(0x24Cu) = 1.0f;
                        alpha = this->f32(0x24Cu);
                    }
                    alpha = fsub(alpha, step()); // [fr]
                    const uint32_t before = this->u32(0x250u);
                    this->u32(0x250u) = before | 0x10u;
                    this->f32(0x24Cu) = alpha;
                    if (fle(alpha, bitsToFloat(0x3E19999Au)))
                    {
                        this->u32(0x24Cu) = 0u;
                        this->u32(0x250u) = (before | 0x12u) & 0xFFFFFFEFu;
                    }
                    return;
                }
                float alpha = this->f32(0x24Cu);
                alpha = fadd(alpha, step()); // [fr]
                this->f32(0x24Cu) = alpha;
                if (!fle(1.0f, alpha))
                    this->u32(0x250u) = this->u32(0x250u) | 0x10u;
                else
                {
                    const uint32_t before = this->u32(0x250u);
                    this->f32(0x24Cu) = 1.0f;
                    this->u32(0x250u) = before & 0xFFFFFFEFu;
                }
            }

            // the flags that fade the enemy out when it is past 900: the flag 1 of the class's flags, its "shown" byte and (class A) not the
            // flag 0x10
            bool fadesOut()
            {
                const uint32_t flags = this->u32(P::kFlags);
                if ((flags & 1u) == 0u || this->u8(P::kShown) == 0u)
                    return false;
                if constexpr (P::kFirst)
                    return (flags & 0x10u) == 0u;
                return true;
            }
            // past 900 with those: held off the collision and not simulated
            bool offscreen(float dist) { return flt(bitsToFloat(kFar), dist) && fadesOut(); }

            void run()
            {
                if ((static_cast<uint32_t>(this->template mem<uint32_t>(kTalk)) & 0x40000000u) != 0u)
                    return;
                const uint32_t gene = this->call(C::Getplayer, P::raGetplayer, {});
                const uint32_t genePos = this->template mem<uint32_t>(gene + 0xF0u);
                const uint32_t ownPos = this->u32(0xF0u);
                this->call(C::capVu0MagnitudeSqXZ, P::raDistance, {word(genePos), word(ownPos)});
                this->f32(0x618u) = this->f0();
                this->call(P::kPre, P::raPre, {this->s()});
                this->u32(P::kFlags) = this->u32(P::kFlags) & P::kClear;
                setActive(P::raActiveOn, 1u);
                // the waits count down by the speed rate
                {
                    const float wait = this->f32(P::kWait);
                    if (flt(0.0f, wait))
                    {
                        const float rate = this->f32(0x5A8u);
                        this->f32(P::kWait) = fsub(wait, rate);
                    }
                }
                if constexpr (P::kFirst)
                {
                    const float wait2 = this->f32(P::kWait2);
                    if (flt(0.0f, wait2))
                    {
                        const float rate = this->f32(0x5A8u);
                        this->f32(P::kWait2) = fsub(wait2, rate);
                    }
                    // a point in front of the camera's view keeps the second wait at 150
                    this->storeVec(this->spAt(kStart), this->loadVec(this->u32(0xF0u)));
                    const float yaw = this->f32(0x104u);
                    const uint32_t found = this->call(0x291010u, P::raFront, {word(kEmManage), word(this->spAt(kStart)), word(0u), word(1u), word(0u)},
                                                      {yaw, 10.0f, bitsToFloat(0x40490FDBu)});
                    if (found != 0u)
                        this->f32(P::kWait2) = 150.0f;
                }
                if constexpr (P::kFirst)
                    this->u32(0x258u) = this->u32(0x258u) & 0x7FFFFFFFu; // drawn
                modeHandler();
                const uint32_t shown = this->u32(0x250u) & 0xFFFFFFFDu;
                const uint64_t modePhase = static_cast<uint64_t>(this->template field<uint64_t>(0x2F0u)) & 0x0000FFFF00000000ull;
                this->u32(0x250u) = shown;
                if (modePhase != P::kModePhase)
                {
                    const float dist = this->f32(0x618u);
                    fade(offscreen(dist));
                    if constexpr (P::kFirst)
                        if ((this->u32(P::kFlags) & 0x10u) != 0u)
                        {
                            const uint32_t flags = this->u32(0x250u);
                            this->f32(0x24Cu) = 1.0f;
                            this->u32(0x250u) = flags & 0xFFFFFFEFu;
                        }
                }
                if constexpr (P::kFirst)
                    if (this->u8(0x623u) != 0u)
                        this->u32(0x250u) = this->u32(0x250u) | 2u;
                this->setLocalVec(kStart, 0.0f, 0.0f, 0.0f, 1.0f);
                this->copy3(this->spAt(kStart), this->u32(0xF0u));
                if (offscreen(this->f32(0x618u)))
                {
                    setActive(P::raActiveOff, 0u);
                    finish();
                    return;
                }
                body();
                finish();
            }
            void body()
            {
                this->call(0x14FB48u, P::raEffects, {this->s()});                          // cObjBase_SetSeqEffect
                this->call(0x149EB8u, P::raParts, {this->s()});                            // cModel_calcParts
                this->call(0x152A20u, P::raIk, {word(this->self + 0x448u), this->s()});    // IK_InverseKinematics(self->ik, self)
                this->call(0x14A038u, P::raWorld, {this->s()});                            // cModel_calcWorldParts
                this->call(P::kSwing, P::raSwing, {this->s()});                            // the bust's swing
                this->call(0x1348E8u, P::raHit, {word(kCollision), this->s()});           // cCollisionSolidManage_ChkHit
                if ((this->u32(P::kFlags) & P::kWallOff) == 0u)
                {
                    // pushed out of a wall
                    this->setLocalVec(kWork, 0.0f, 0.0f, 0.0f, 1.0f);
                    const uint32_t hit = this->call(0x132DA0u, P::raWall,
                                                    {this->s(), word(this->spAt(kWork)), word(0u), word(this->spAt(0x30u)), word(0u), word(0u)},
                                                    {bitsToFloat(0x3ECCCCCDu)});
                    if (hit != 0u)
                    {
                        const float x = this->template local<float>(kWork);
                        this->template mem<float>(this->u32(0xF0u)) = x;
                        const float z = this->template local<float>(kWork + 8u);
                        this->template mem<float>(this->u32(0xF0u) + 8u) = z;
                    }
                }
                if ((this->u32(P::kFlags) & 0x10000u) != 0u)
                    return;
                // the fall to the floor: vy -= gravity, y += vy [fr]
                float floorY = this->template mem<float>(this->u32(0xF0u) + 4u);
                this->setLocalVec(kWork, 0.0f, 0.0f, 0.0f, 1.0f);
                if (this->call(0x1329C0u, P::raFloor, {this->s(), word(this->spAt(kWork)), word(0u), word(this->spAt(0x34u))}, {10.0f}) != 0u)
                    floorY = this->template local<float>(kWork + 4u);
                const float vy = this->f32(P::kFall);
                const float gravity = this->f32(P::kGravity);
                const uint32_t pos = this->u32(0xF0u);
                const float vy2 = B::subShare(vy, gravity); // [fr] km_rate_em_sub_f1f1f0 (0x285B98 / 0x28A224)
                this->f32(P::kFall) = vy2;
                const float y = this->template mem<float>(pos + 4u);
                float y2;
                if (rate::k() == 1u)
                    y2 = fadd(y, vy2);
                else // [fr] km_rate_em_fall_15B4 / _15A4 (0x285BA4 / 0x28A230)
                {
                    const float p = rate::perUpdate();
                    y2 = y + vy2 * p - static_cast<float>(this->f32(P::kGravity)) * (1.0f - p) * p * 0.5f;
                }
                this->template mem<float>(pos + 4u) = y2;
                const uint32_t pos2 = this->u32(0xF0u);
                const float y3 = this->template mem<float>(pos2 + 4u);
                if (flt(y3, floorY))
                {
                    this->template mem<float>(pos2 + 4u) = floorY;
                    this->u32(P::kFall) = 0u;
                }
            }

            // the move since the start of the update is the enemy's speed (+0x550), the position the next update's posA (+0x490)
            void finish()
            {
                const uint32_t pos = this->u32(0xF0u);
                this->setLocalVec(kDiff, 0.0f, 0.0f, 0.0f, 1.0f);
                this->subXyz(this->spAt(kDiff), pos, this->spAt(kStart));
                this->storeVec(this->spAt(kWork), this->loadVec(this->spAt(kDiff)));
                this->copy3(this->self + 0x550u, this->spAt(kWork));
                this->copy3(this->self + 0x490u, this->u32(0xF0u));
            }
        };
        template <class Env>
        using KindAFn = KindUpdate<Env, KindA>;
        template <class Env>
        using KindBFn = KindUpdate<Env, KindB>;

        // ================================================================================================================
        // func_002873B8: the first class's mode 10 handler (a step machine on +0x2F6, 22 steps): it walks the enemy to a goal point,
        // turns toward Gene, plays its moves, and goes on to the next step when each ends. Even steps start a motion (a pair of the
        // pack's records) and run on into the odd step that plays it. Steps 2 / 8 pick the attack motion by the enemy's health and a
        // roll; 3 and 9 close in on a point (+0x15A0) and face Gene (+0x1570); 10 / 11 grab Gene (a timer of 15, Gene's speed added to
        // the enemy's position); 16 / 17 hold a pose that keeps its sound (+0x15BC) going; 18 / 19 count down 15 while a point in
        // front is near; 20 / 21 are the end.
        // ================================================================================================================
        template <class Env>
        struct S2873B8 : Kind<Env>
        {
            using B = Kind<Env>;
            using B::B;
            static constexpr uint32_t kFrame = 0x60u;
            static constexpr uint32_t kCollision = 0x462FC0u; // D_00462FC0
            static constexpr uint32_t kEmManage = 0x5864F0u;  // D_005864F0
            static constexpr float kPi64 = std::bit_cast<float>(0x3D490FDBu);
            static constexpr float kPi = std::bit_cast<float>(0x40490FDBu);
            static constexpr uint32_t kHere = 0x1590u;  // the enemy's last position (a cVec; +0x1594 is its y)
            static constexpr uint32_t kGoal = 0x15A0u;  // the point it walks to
            static constexpr uint32_t kFace = 0x1570u;  // the point it faces
            static constexpr uint32_t kFlags = 0x15B0u;

            uint32_t gene = 0u;

            void startPair(uint32_t ra, uint32_t offsetA, uint32_t offsetB, uint32_t count)
            {
                this->startMotion(ra, this->record(offsetA), this->record(offsetB), count, 0.0f, 0u);
            }
            // a plain step + 1 (no hook)
            void advance() const { this->u8(0x2F6u) = static_cast<uint8_t>(static_cast<uint32_t>(this->u8(0x2F6u)) + 1u); }
            void nullParts(uint32_t raCalc, uint32_t raAdd)
            {
                this->call(C::cModel_calcNullPart, raCalc, {this->s()});
                this->call(C::Add_nullspeed, raAdd, {this->s()});
            }
            // the turn of the steps that do not scale it by the speed rate (SetTgtTurn with pi / 32)
            void turnRaw(uint32_t ra, uint32_t where) { this->call(0x2A7498u, ra, {this->s(), word(where)}, {kPi32}); }
            // |goal y - the enemy's y|
            float heightGap()
            {
                const float goal = this->f32(kHere + 4u);
                const float y = this->template mem<float>(this->u32(0xF0u) + 4u);
                const float d = fsub(goal, y);
                return flt(d, 0.0f) ? -d : d;
            }
            // the sound of the pose, again when its wait has run out: the next wait is 90 .. 180 updates
            void poseSound()
            {
                const float wait = this->f32(0x15BCu);
                if (!fle(wait, 0.0f))
                    return;
                this->call(0x31D000u, 0x287D90u, {});
                const float next = fadd(fmul(this->f0(), 90.0f), 90.0f);
                this->f32(0x15BCu) = next;
                this->sound(0x287DCCu, 1u, 0x5Au);
            }
            // the point in front of the camera test (func_00291010 with 100.0): the found object, 0 when none
            uint32_t inFront(uint32_t ra)
            {
                this->storeVec(this->spAt(0u), this->loadVec(this->u32(0xF0u)));
                const float yaw = this->f32(0x104u);
                return this->call(0x291010u, ra, {word(kEmManage), word(this->spAt(0u)), word(0u), word(4u), word(0u)}, {yaw, 100.0f, kPi});
            }

            struct PickRa
            {
                uint32_t roll, first, second;
            };
            // the attack motion (steps 2 and 8): hurt: the pair 0x40 for the kinds 0x2A7 / 0x2AB, 0xB8 for the rest; whole: 0x38 for those
            // two kinds, else a roll picks 0x40 (even) or 0x38 (odd). Two call sites: the common one and the whole kinds' own.
            void pickMotion(const PickRa &ra)
            {
                const int32_t no = this->i32(0x564u);
                const int32_t hp = this->template field<int16_t>(0x54Au);
                const int32_t hpMax = this->template field<int16_t>(0x548u);
                const bool special = no == 0x2A7 || no == 0x2AB;
                if (hp < hpMax)
                {
                    if (special)
                        startPair(ra.first, 0x40u, 0x44u, 0xAu);
                    else
                        startPair(ra.first, 0xB8u, 0xBCu, 0xAu);
                    return;
                }
                if (special)
                {
                    startPair(ra.second, 0x38u, 0x3Cu, 0xAu);
                    return;
                }
                const uint32_t roll = this->irand(ra.roll);
                if ((roll & 1u) == 0u)
                    startPair(ra.first, 0x40u, 0x44u, 0xAu);
                else
                    startPair(ra.first, 0x38u, 0x3Cu, 0xAu);
            }

            void run()
            {
                gene = this->call(C::Getplayer, 0x2873E0u, {});
                this->call(0x1351D8u, 0x2873F4u, {word(kCollision), this->s(), word(0u)});
                this->u8(0x1604u) = 0;
                this->copy3(this->self + kHere, this->u32(0xF0u));
                const uint32_t step = this->u8(0x2F6u);
                if (step >= 0x16u)
                    return;
                switch (step)
                {
                case 0:
                    startPair(0x287470u, 0x140u, 0x144u, 0xAu);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287478
                    [[fallthrough]];
                case 1:
                    this->moveMotion(0x287484u);
                    nullParts(0x28748Cu, 0x287494u);
                    if ((this->u32(kFlags) & 0x80u) != 0u)
                        advance();
                    return;
                case 2:
                {
                    pickMotion({0x28750Cu, 0x287560u, 0x287594u});
                    this->sound(0x2875BCu, 1u, 0x5Au);
                    this->call(0x31D000u, 0x2875C4u, {});
                    const float scaled = fmul(this->f0(), 90.0f);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x2875D8
                    this->f32(0x15BCu) = fadd(scaled, 90.0f);
                }
                    [[fallthrough]];
                case 3:
                {
                    this->call(0x2A74E0u, 0x2875F8u, {this->s(), word(this->self + kGoal), word(1u)});
                    this->call(0x2A7CA0u, 0x287608u, {this->s(), word(this->self + kFace)});
                    turnRaw(0x287620u, this->self + kFace);
                    this->moveMotion(0x287628u);
                    nullParts(0x287630u, 0x287638u);
                    const uint32_t ownPos = this->u32(0xF0u);
                    this->call(C::capVu0MagnitudeSqXZ, 0x287644u, {word(this->self + kGoal), word(ownPos)});
                    if (flt(this->f0(), 1.0f))
                    {
                        const float gap = heightGap();
                        if (flt(gap, 1.0f))
                            this->u8(0x2F6u) = 4;
                    }
                    const uint32_t found = inFront(0x2876D8u);
                    if (found == 0u)
                        return;
                    const uint32_t foundPos = this->template mem<uint32_t>(found + 0xF0u);
                    const float x = this->template mem<float>(foundPos);
                    if (flt(0.0f, x))
                        return;
                    this->u8(0x2F6u) = 0x10;
                    return;
                }
                case 4:
                    startPair(0x28773Cu, 0x138u, 0x13Cu, 3u);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287744
                    [[fallthrough]];
                case 5:
                    this->f32(0x5C0u) = bitsToFloat(0xC118ED91u);
                    this->f32(0x5C4u) = 1.0f;
                    this->f32(0x5C8u) = bitsToFloat(0x41C9D2F2u);
                    turnRaw(0x28778Cu, this->self + 0x5C0u);
                    if (this->moveMotion(0x287794u))
                    {
                        const uint32_t flags = this->u32(kFlags) & 0xFFFFFF7Fu;
                        const uint32_t next = static_cast<uint32_t>(this->u8(0x2F6u)) + 1u;
                        this->u32(kFlags) = flags;
                        this->u8(0x2F6u) = static_cast<uint8_t>(next);
                    }
                    nullParts(0x287BDCu, 0x287BE4u);
                    return;
                case 6:
                    startPair(0x2877ECu, 0x140u, 0x144u, 0xAu);
                    this->f32(0x600u) = 90.0f;
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287800
                    [[fallthrough]];
                case 7:
                {
                    this->moveMotion(0x28780Cu);
                    nullParts(0x287814u, 0x28781Cu);
                    const float timer = this->f32(0x600u);
                    const float rate = this->f32(0x5A8u);
                    const float left = fsub(timer, rate);
                    this->f32(0x600u) = left;
                    if (fle(left, 0.0f))
                        advance();
                    return;
                }
                case 8:
                    pickMotion({0x2878A4u, 0x2878F8u, 0x28792Cu});
                    this->sound(0x287954u, 1u, 0x5Au);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v1 0x28795C
                    [[fallthrough]];
                case 9:
                {
                    const uint32_t player = this->call(C::Getplayer, 0x287968u, {});
                    const uint32_t playerPos = this->template mem<uint32_t>(player + 0xF0u);
                    this->call(0x2A74E0u, 0x287978u, {this->s(), word(playerPos), word(1u)});
                    this->call(0x2A7CA0u, 0x287984u, {this->s(), word(this->self + kFace)});
                    turnRaw(0x28799Cu, this->self + kFace);
                    this->moveMotion(0x2879A4u);
                    nullParts(0x2879ACu, 0x2879B4u);
                    if (!flt(this->f32(0x618u), 4.0f))
                        return;
                    const float gap = heightGap();
                    if (!flt(gap, 0.5f))
                        return;
                    if (this->call(0x2894B8u, 0x287A20u, {this->s()}) == 0u)
                        return;
                    this->call(0x129718u, 0x287A34u, {word(gene), this->s(), word(0x28u)});
                    advance();
                    return;
                }
                case 10:
                {
                    startPair(0x287A70u, 0x150u, 0x154u, 3u);
                    const uint32_t flags = this->u32(kFlags);
                    this->u16(0x56Eu) = 0xF;
                    this->u32(kFlags) = flags | 0x100u;
                    this->sound(0x287AACu, 2u, 0x33u);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v1 0x287AB4
                }
                    [[fallthrough]];
                case 11:
                    if (static_cast<int16_t>(this->template field<int16_t>(0x56Eu)) != 0)
                    {
                        this->countDown(this->u16(0x56Eu)); // [fr] km_fps60_countdown 0x287AC4
                        this->addXyz(this->u32(0xF0u), gene + 0x550u);
                    }
                    if (this->moveMotion(0x287AECu))
                        advance();
                    nullParts(0x287BDCu, 0x287BE4u);
                    return;
                case 12:
                    startPair(0x287B30u, 0x158u, 0x15Cu, 3u);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287B38
                    [[fallthrough]];
                case 13:
                    if (this->moveMotion(0x287B44u))
                        advance();
                    nullParts(0x287BDCu, 0x287BE4u);
                    return;
                case 14:
                    startPair(0x287B88u, 0xE0u, 0xE4u, 0xAu);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287B90
                    [[fallthrough]];
                case 15:
                {
                    const uint32_t player = this->call(C::Getplayer, 0x287B9Cu, {});
                    const uint32_t playerPos = this->template mem<uint32_t>(player + 0xF0u);
                    this->turnTo(0x287BBCu, playerPos, kPi64);
                    this->call(0x1351D8u, 0x287BCCu, {word(kCollision), this->s(), word(1u)});
                    this->moveMotion(0x287BD4u);
                    nullParts(0x287BDCu, 0x287BE4u);
                    return;
                }
                case 16:
                    startPair(0x287C18u, 0x48u, 0x4Cu, 0xAu);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287C20
                    [[fallthrough]];
                case 17:
                {
                    const uint32_t flags = this->u32(kFlags) | 1u;
                    this->f32(0x54Cu) = 3.0f;
                    this->u32(kFlags) = flags;
                    if (this->moveMotion(0x287C44u))
                        advance();
                    nullParts(0x287C60u, 0x287C68u);
                    poseSound();
                    return;
                }
                case 18:
                    startPair(0x287C9Cu, 0x28u, 0x2Cu, 0xAu);
                    this->u16(0x568u) = 0xF;
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287CAC
                    [[fallthrough]];
                case 19:
                {
                    this->f32(0x54Cu) = 3.0f;
                    this->moveMotion(0x287CC4u);
                    nullParts(0x287CCCu, 0x287CD4u);
                    const uint32_t found = inFront(0x287D14u);
                    bool refill = false;
                    if (found != 0u)
                    {
                        const uint32_t foundPos = this->template mem<uint32_t>(found + 0xF0u);
                        const float x = this->template mem<float>(foundPos);
                        refill = !flt(0.0f, x);
                    }
                    if (refill)
                        this->u16(0x568u) = 0xF;
                    else
                    {
                        const uint32_t left = this->u16(0x568u);
                        const uint32_t counted = this->held() ? left : left - 1u; // [fr] km_fps60_countdown_self 0x287D48
                        this->u16(0x568u) = static_cast<uint16_t>(counted);
                        if (static_cast<int16_t>(static_cast<uint16_t>(counted)) <= 0)
                            advance();
                    }
                    poseSound();
                    return;
                }
                case 20:
                    startPair(0x287E00u, 0x30u, 0x34u, 0xAu);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s2_v0 0x287E08
                    [[fallthrough]];
                default: // 21
                    if (this->moveMotion(0x287E14u))
                        this->u8(0x2F6u) = 2;
                    nullParts(0x287E28u, 0x287E30u);
                    return;
                }
            }
        };

        template <class Env, template <class> class Fn>
        bool runKind(Env &env, R5900Context *ctx)
        {
            Fn<Env> h(env, ctx, Fn<Env>::kFrame);
            if (!h.enter(view::cEm00Layout::size, Fn<Env>::kFrame))
                return false;
            h.run();
            return h.leave();
        }
        template <template <class> class Fn>
        void add(const char *name, uint32_t address, uint32_t size)
        {
            kamite::native::registerFunction(
                handlerNative(name, address, size, "em_kinds", true, &guest::onFiber<&runKind<RealEnv, Fn>>, &runKind<ShadowEnv, Fn>));
        }
        template <class Env>
        using SwingFirstFn = Swing<Env, SwingFirst>;
        template <class Env>
        using SwingSecondFn = Swing<Env, SwingSecond>;
    }

    // Family "em_kinds" (KAMITE_NATIVE_OFF=em_kinds: the recompiled functions with their hooks).
    void registerKindsNatives()
    {
        add<S279390>("func_00279390", 0x279390u, 0x2E0u);
        add<SwingFirstFn>("func_002890A0", 0x2890A0u, 0x288u);
        add<SwingSecondFn>("func_0028AE18", 0x28AE18u, 0x288u);
        add<S28A780>("func_0028A780", 0x28A780u, 0x150u);
        add<KindAFn>("func_002856C0", 0x2856C0u, 0x598u);
        add<KindBFn>("func_00289E38", 0x289E38u, 0x4B0u);
        add<S2873B8>("func_002873B8", 0x2873B8u, 0xA98u);
    }
}
