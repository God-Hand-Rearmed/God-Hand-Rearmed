// Enemy classes' state handlers, group A, native (family "em_classes"; src/cod/0027xxxx.c and the shared files named at
// each function): the small step-byte (+0x2F6) machines of the enemies' own kinds. Each starts a motion from the pack's
// record table on an even step, plays it (moveMotion, the null speeds) on the odd step after it, and hands the enemy back
// to its idle phase when the motion ends. One game update a call.
//
// [fr] marks the steps that depend on the frame rate. At k = 1 (30 FPS) every [fr] line is the decomp's plain line; at
// k > 1 it is what the fps60 hooks of the recompiled function did (recomp/kamite.toml): a step store that runs on into
// the next step's code (km_fps60_step_ft_*: nextStepInto), a countdown that steps on the tick only (km_fps60_countdown_self),
// and the conditional constants.
//
// Callees are recompiled guest code (kGuestCalls: a fiber); each call states the original's return address.

#include "kamite/game/enemies/enemy_handler.h"
#include "kamite/game/enemies/hold_native.h"

namespace kamite::game::enemies
{
    namespace
    {
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        constexpr uint32_t kGetPlayer = 0x2DB6B0u;     // Getplayer()
        constexpr uint32_t kRnd = 0x31CEF8u;           // Rnd()
        constexpr uint32_t kSetActive = 0x1351D8u;     // cCollisionSolidManage_SetActive(&D_00462FC0, self, 0)
        constexpr uint32_t kCollision = 0x462FC0u;
        constexpr uint32_t kPosTest = 0x2DDAB0u;       // func_002DDAB0(pos, 0, f12 range): the object found there, or 0
        constexpr uint32_t kMagXZ = 0x1F7EB0u;         // capVu0MagnitudeSqXZ(a, b): f0 = the squared distance in x / z
        constexpr uint32_t kDie = 0x1B79B0u;           // cOmBase_dieCommon(obj)
        constexpr uint32_t kBodyNote = 0x28FB08u;      // func_0028FB08(self)
        constexpr uint32_t kEmManage = 0x5864F0u;      // D_005864F0
        constexpr uint32_t kEmRelease = 0x290770u;     // cEmManage_ReleaseEm(&D_005864F0, self)
        constexpr uint32_t kInitRender = 0x2A8608u;    // InitRenderStruct_2A8608(self, a, b, 0, 2, flags)
        constexpr uint32_t kSetMotionStep = 0x158288u; // SetMotionStep(self, f12)

        constexpr uint32_t kRand11 = 0x31D020u;        // fRand1_1()
        constexpr uint32_t kRand01 = 0x31D000u;        // fRand0_1()
        constexpr uint32_t kApplyMatrix = 0x30A2B0u;   // sceVu0ApplyMatrix(out, mtx, in)
        constexpr uint32_t kSetEffectPos = 0x306838u;  // SetEffectPos(kind, id, 0, &pos, f12 scale, -1)
        constexpr uint32_t kHeatAdd = 0x2A9978u;       // cHeatSys_AddHeatGage(&D_005CB000, 0, f12)
        constexpr uint32_t kHeatSys = 0x5CB000u;

        constexpr uint32_t kUnk1560 = 0x1560u; // cEm00's unnamed flag word
        constexpr uint32_t kUnk568 = 0x568u;   // short: a wait in frames

        // The shared base of these handlers: the pack's motion pairs and the ends.
        template <class Env>
        struct Cls : Enemy<Env>
        {
            using E = Enemy<Env>;
            using E::s;
            Cls(Env &e, R5900Context *c, uint32_t frameSize) : E(e, c, frameSize) {}

            // func_002A8578 with the pack's record pair at two offsets (blend 0, the motion from `start`)
            void motion(uint32_t ra, uint32_t offA, uint32_t offB, uint32_t n, float start = 0.0f, uint32_t blend = 0u)
            {
                this->startMotion(ra, this->record(offA), this->record(offB), n, start, blend);
            }
            // back to the idle: mode 0, the given phase, step 0
            void idle(uint8_t phase) const { this->setState(0, phase, 0, 0); }
            // func_002DDAB0(pos, 0, range) on the object's position
            uint32_t posTest(uint32_t ra, float range) { return this->call(kPosTest, ra, {word(this->em().pos()), word(0u)}, {range}); }
            void collisionOff(uint32_t ra) { this->call(kSetActive, ra, {word(kCollision), s(), word(0u)}); }
            // obj's virtual hit(damage, by, 0, 0): the g++ 2.x entry at its vtable + 0xA8 {delta, index, function}; this = obj + delta
            void hitOther(uint32_t obj, uint32_t ra, uint32_t damage, uint32_t by)
            {
                const uint32_t entry = static_cast<uint32_t>(this->template mem<uint32_t>(obj + 0x214u)) + 0xA8u;
                const int32_t delta = this->template mem<int16_t>(entry);
                const uint32_t target = this->template mem<uint32_t>(entry + 4u);
                ee::setLow64(this->ctx, ee::a0, word(obj + static_cast<uint32_t>(delta)).v);
                ee::setLow64(this->ctx, ee::a1, word(damage).v);
                ee::setLow64(this->ctx, ee::a2, word(by).v);
                ee::setLow64(this->ctx, ee::a3, word(0u).v);
                this->env.callGuest(this->ctx, target, kamite::native::Ra{ra}, true, 4, 0);
            }
            void heat(uint32_t ra, float amount) { this->call(kHeatAdd, ra, {word(kHeatSys), word(0u)}, {amount}); }
            // A spark at a random point of `part`'s matrix, the vector at the frame's `local`: x = rand1_1 x 0.1, y = rand1_1 x 0.1 +
            // 0.1, z = rand0_1 x 0.1 + 0.2 (SetEffectPos kind 0, id 0x4F)
            struct SparkRa
            {
                uint32_t rand0, rand1, rand2, apply, effect;
            };
            void spark(uint32_t local, const SparkRa &ra, uint32_t part)
            {
                const float tenth = bitsToFloat(0x3DCCCCCDu); // 0.1f
                const uint32_t p = this->localAddress(local);
                this->setLocalVec(local, 0.0f, 0.0f, 0.0f, 1.0f); // VU0_SQC2_VF0
                this->call(kRand11, ra.rand0, {});
                this->template local<float>(local) = fmul(this->f0(), tenth);
                this->call(kRand11, ra.rand1, {});
                this->template local<float>(local + 4u) = fadd(fmul(this->f0(), tenth), tenth);
                this->call(kRand01, ra.rand2, {});
                this->template local<float>(local + 8u) = fadd(fmul(this->f0(), tenth), bitsToFloat(0x3E4CCCCDu));
                this->call(kApplyMatrix, ra.apply, {word(p), word(part + 0x80u), word(p)});
                this->call(kSetEffectPos, ra.effect, {word(0u), word(0x4Fu), word(0u), word(p), word(0xFFFFFFFFu)}, {1.0f});
            }
        };

        // ---- the one-motion machines: step 0 starts the motion, step 1 plays it ----

        // func_0027C620 (mode 5 record 0x28 / 0x2C): the motion and a render struct, then idle phase 0
        template <class Env>
        bool func27C620(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(0x27C678u, 0x28u, 0x2Cu, 5u);
                h.call(kInitRender, 0x27C694u, {h.s(), word(0xBCu), word(0x1Cu), word(0u), word(2u), word(static_cast<uint32_t>(em.gotoFlags()))});
                h.nextStepInto(); // [fr] step_ft 0x27C69C
            }
            if (step <= 1u && h.moveMotion(0x27C6A8u))
                h.idle(0);
            return h.leave();
        }

        // func_0027C6D0 (record 0x30 / 0x34): a sound, the motion, then idle phase 0
        template <class Env>
        bool func27C6D0(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.sound(0x27C724u, 1u, 0u);
                h.motion(0x27C750u, 0x30u, 0x34u, 5u);
                h.nextStepInto(); // [fr] step_ft 0x27C758
            }
            if (step <= 1u && h.moveMotion(0x27C764u))
                h.idle(0);
            return h.leave();
        }

        // func_0027C790 (record 0x40 / 0x44 or 0x38 / 0x3C by stepArg): a sound, the motion, then idle phase 0
        template <class Env>
        bool func27C790(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.sound(0x27C7E4u, 1u, 12u);
                if (em.stepArg() != 0u)
                    h.motion(0x27C818u, 0x40u, 0x44u, 0u);
                else
                    h.motion(0x27C848u, 0x38u, 0x3Cu, 0u);
                h.nextStepInto(); // [fr] step_ft 0x27C850
            }
            if (step <= 1u && h.moveMotion(0x27C85Cu))
                h.idle(0);
            return h.leave();
        }

        // func_0027CF40 (mode 3, record 0xB0 / 0xB4 or 0xB8 / 0xBC by stepArg): the motion only
        template <class Env>
        bool func27CF40(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step == 0u)
            {
                if (em.stepArg() != 0u)
                    h.motion(0x27CFA0u, 0xB0u, 0xB4u, 3u);
                else
                    h.motion(0x27CFD0u, 0xB8u, 0xBCu, 3u);
                h.nextStepInto(); // [fr] step_ft 0x27CFD8
            }
            if (step <= 1u)
                h.moveMotion(0x27CFE4u);
            return h.leave();
        }

        // func_0027CE70 (record 0x78 / 0x7C): one motion whatever stepArg is (the original has a call site per arm: stepArg 2
        // is the second one), partYaw (+0x15D4) cleared, then the motion plays
        template <class Env>
        bool func27CE70(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(em.stepArg() == 2u ? 0x27CF18u : 0x27CEE8u, 0x78u, 0x7Cu, 0u);
                em.partYaw() = 0.0f;
                h.nextStepInto(); // [fr] step_ft 0x27CF24
            }
            if (step <= 1u)
                h.moveMotion(0x27CF30u);
            return h.leave();
        }

        // func_0027CA50 (record 0x90..0xA4, three motions at steps 0, 2, 4): idle phase 0 when the last ends
        template <class Env>
        bool func27CA50(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const uint32_t step = h.em().step();
            if (step >= 6u)
                return h.leave();
            if (step == 0u || step == 2u)
            {
                if (step == 0u)
                    h.motion(0x27CAD4u, 0x90u, 0x94u, 5u);
                else
                    h.motion(0x27CAD4u, 0x98u, 0x9Cu, 5u);
                h.nextStepInto(); // [fr] step_ft 0x27CADC
                h.moveMotion(0x27CAE8u);
            }
            else if (step == 4u)
            {
                h.motion(0x27CB1Cu, 0xA0u, 0xA4u, 5u);
                h.nextStepInto(); // [fr] step_ft 0x27CB24
                if (h.moveMotion(0x27CB30u))
                    h.idle(0);
            }
            else if (step == 5u)
            {
                if (h.moveMotion(0x27CB30u))
                    h.idle(0);
            }
            else // 1, 3
                h.moveMotion(0x27CAE8u);
            return h.leave();
        }

        // func_0027C888 (record 0x48..0x74; stepArg picks the second set): a sound, then three motions at steps 0, 2, 4
        template <class Env>
        bool func27C888(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step >= 6u)
                return h.leave();
            if (step == 0u)
            {
                h.sound(0x27C8E8u, 1u, 12u);
                if (em.stepArg() != 0u)
                    h.motion(0x27C960u, 0x60u, 0x64u, 0u);
                else
                    h.motion(0x27C990u, 0x48u, 0x4Cu, 0u);
                h.nextStepInto(); // [fr] step_ft 0x27C998
            }
            else if (step == 2u)
            {
                if (em.stepArg() != 0u)
                    h.motion(0x27C960u, 0x68u, 0x6Cu, 3u);
                else
                    h.motion(0x27C990u, 0x50u, 0x54u, 3u);
                h.nextStepInto(); // [fr] step_ft 0x27C998
            }
            else if (step == 4u)
            {
                if (em.stepArg() != 0u)
                    h.motion(0x27C9E0u, 0x70u, 0x74u, 3u);
                else
                    h.motion(0x27CA10u, 0x58u, 0x5Cu, 3u);
                h.nextStepInto(); // [fr] step_ft 0x27CA18
            }
            if (step >= 4u)
            {
                if (h.moveMotion(0x27CA24u))
                    h.idle(0);
            }
            else
                h.moveMotion(0x27C9A4u);
            return h.leave();
        }

        // func_00277A48 (mode 3, record 0x54 / 0x58): the motion with the null speeds, and every update the test of the
        // position's object (range 10): when it answers, idle phase 2
        template <class Env>
        bool func277A48(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x30u);
            if (!h.enter(view::cEm00Layout::size, 0x30u))
                return false;
            const uint32_t step = h.em().step();
            if (step == 0u)
            {
                h.motion(0x277AA4u, 0x54u, 0x58u, 3u);
                h.nextStepInto(); // [fr] step_ft 0x277AAC
            }
            if (step <= 1u)
            {
                h.moveMotion(0x277AC0u);
                h.nullSpeeds(0x277ACCu, 0x277AD8u);
            }
            if (h.posTest(0x277AECu, 10.0f) != 0u)
                h.idle(2);
            return h.leave();
        }

        // func_00277858 (records 0x64 / 0x68 and 0xC / 0x10): walk toward Gene, a random end of each motion (Rnd & 1) moves
        // on to the other; the position test (range 10) hands the enemy to idle phase 2
        template <class Env>
        bool func277858(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x30u);
            if (!h.enter(view::cEm00Layout::size, 0x30u))
                return false;
            const auto em = h.em();
            const uint32_t step = em.step();
            constexpr float kTurn = 0.09817477f; // pi / 32
            const auto walk = [&](uint32_t raPlayer, uint32_t raTurn, uint32_t raMove, uint32_t raRnd, uint32_t raRot, uint32_t raSpeed, uint8_t after)
            {
                const uint32_t player = h.call(kGetPlayer, raPlayer, {});
                h.call(fn::kSetTgtTurn, raTurn, {h.s(), word(static_cast<uint32_t>(h.template mem<uint32_t>(player + 0xF0u)))}, {fmul(em.speedRate(), kTurn)});
                if (h.moveMotion(raMove) && (h.call(kRnd, raRnd, {}) & 1u) != 0u)
                {
                    if (after == 0xFFu)
                        em.step() = static_cast<uint8_t>(em.step() + 1u);
                    else
                        em.step() = after;
                }
                h.nullSpeeds(raRot, raSpeed);
            };
            if (step == 0u)
            {
                h.motion(0x2778D4u, 0x64u, 0x68u, 3u);
                h.nextStepInto(); // [fr] step_ft 0x2778DC
            }
            if (step <= 1u)
                walk(0x2778E8u, 0x277908u, 0x277910u, 0x277920u, 0x27794Cu, 0x277958u, 0xFFu);
            else if (step == 2u || step == 3u)
            {
                if (step == 2u)
                {
                    h.motion(0x27798Cu, 0xCu, 0x10u, 3u);
                    h.nextStepInto(); // [fr] step_ft 0x277994
                }
                walk(0x2779A0u, 0x2779C0u, 0x2779C8u, 0x2779D8u, 0x2779F8u, 0x277A04u, 0u);
            }
            if (h.posTest(0x277A18u, 10.0f) != 0u)
                h.setState(0, 2, 0, 0);
            return h.leave();
        }

        // func_00277B18 (record 0x14 / 0x18): the object found in range 15 is the one to walk to; at 0.25 (squared) from it:
        // idle phase 3; none found: idle phase 0
        template <class Env>
        bool func277B18(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x40u);
            if (!h.enter(view::cEm00Layout::size, 0x40u))
                return false;
            const auto em = h.em();
            const uint32_t found = h.posTest(0x277B44u, 15.0f);
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(0x277B90u, 0x14u, 0x18u, 3u);
                h.nextStepInto(); // [fr] step_ft 0x277B98
            }
            if (step <= 1u)
            {
                if (found != 0u)
                {
                    const float rate = em.speedRate();
                    h.call(fn::kSetTgtTurn, 0x277BC0u, {h.s(), word(h.template mem<uint32_t>(found + 0xF0u))}, {fmul(rate, bitsToFloat(0x3EC90FDBu))}); // pi / 8
                    h.call(kMagXZ, 0x277BCCu, {word(h.template mem<uint32_t>(found + 0xF0u)), word(em.pos())});
                    if (flt(h.f0(), 0.25f))
                        h.setState(0, 3, 0, 0);
                }
                else
                    h.setState(0, 0, 0, 0);
                h.moveMotion(0x277C14u);
                h.nullSpeeds(0x277C20u, 0x277C2Cu);
            }
            return h.leave();
        }

        // func_00277C48 (record 0x5C / 0x60): the motion; when it ends the object found in range 15 dies and the enemy
        // goes idle
        template <class Env>
        bool func277C48(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x40u);
            if (!h.enter(view::cEm00Layout::size, 0x40u))
                return false;
            const uint32_t found = h.posTest(0x277C74u, 15.0f);
            const uint32_t step = h.em().step();
            if (step == 0u)
            {
                h.motion(0x277CC0u, 0x5Cu, 0x60u, 3u);
                h.nextStepInto(); // [fr] step_ft 0x277CC8
            }
            if (step <= 1u)
            {
                if (h.moveMotion(0x277CD4u))
                {
                    if (found != 0u)
                        h.call(kDie, 0x277CECu, {word(found)});
                    h.idle(0);
                }
                h.nullSpeeds(0x277D10u, 0x277D1Cu);
            }
            return h.leave();
        }

        // func_00277D38 (record 0xC / 0x10, then 0x6C / 0x70): the enemy is put at a fixed spot, plays a motion for 60 updates
        // (the wait +0x568), then a second one, and is released when it ends
        template <class Env>
        bool func277D38(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x30u);
            if (!h.enter(view::cEm00Layout::size, 0x30u))
                return false;
            const auto em = h.em();
            h.template field<uint32_t>(kUnk1560) = static_cast<uint32_t>(h.template field<uint32_t>(kUnk1560)) | 1u;
            const uint32_t step = em.step();
            if (step == 0u)
            {
                em.rot().y() = bitsToFloat(0x4025E047u);
                h.template mem<float>(em.pos()) = bitsToFloat(0xC2A0A7E3u);
                h.template mem<float>(em.pos() + 4u) = bitsToFloat(0xC1D33439u);
                h.template mem<float>(em.pos() + 8u) = bitsToFloat(0xC1B28241u);
                h.motion(0x277E0Cu, 0xCu, 0x10u, 0u);
                h.template field<int16_t>(kUnk568) = int16_t{0x3C};
                h.nextStepInto(); // [fr] step_ft 0x277E1C
            }
            if (step <= 1u)
            {
                h.moveMotion(0x277E30u);
                h.nullSpeeds(0x277E3Cu, 0x277E48u);
                const auto wait = h.template field<int16_t>(kUnk568);
                h.countDown(wait); // [fr] countdown_self 0x277E4C
                if (static_cast<int16_t>(wait) <= 0)
                    h.nextStep();
            }
            else if (step == 2u || step == 3u)
            {
                if (step == 2u)
                {
                    h.motion(0x277E98u, 0x6Cu, 0x70u, 3u);
                    h.nextStepInto(); // [fr] step_ft 0x277EA0
                }
                if (h.moveMotion(0x277EACu))
                {
                    h.call(kBodyNote, 0x277EBCu, {h.s()});
                    h.call(kEmRelease, 0x277ECCu, {word(kEmManage), h.s()});
                }
                else
                    h.nullSpeeds(0x277EE4u, 0x277EF0u);
            }
            return h.leave();
        }

        // func_00278690 / func_00278C30 (record 0xC / 0x10 and 0x14 / 0x18): two idle motions that follow each other when a
        // random bit says so (the first starts at a random frame while stepArg is 0); they differ at the end
        struct WanderSites
        {
            uint32_t raRnd0, raMotion0, raMove0, raRnd1, raRot0, raSpeed0, raMotion1, raMove1, raRnd2, raRot1, raSpeed1;
        };
        template <class Env>
        void wander(Cls<Env> &h, const WanderSites &ra)
        {
            const auto em = h.em();
            const uint32_t step = em.step();
            if (step == 0u)
            {
                float start = 0.0f;
                if (em.stepArg() == 0u)
                    start = static_cast<float>(static_cast<int32_t>(h.call(kRnd, ra.raRnd0, {}) % 0xF0u));
                em.stepArg() = uint8_t{1};
                h.motion(ra.raMotion0, 0xCu, 0x10u, 5u, start);
                h.nextStepInto(); // [fr] step_ft
            }
            if (step <= 1u)
            {
                if (h.moveMotion(ra.raMove0) && (h.call(kRnd, ra.raRnd1, {}) & 1u) != 0u)
                    em.step() = uint8_t{2};
                h.nullSpeeds(ra.raRot0, ra.raSpeed0);
            }
            else if (step == 2u || step == 3u)
            {
                if (step == 2u)
                {
                    h.motion(ra.raMotion1, 0x14u, 0x18u, 5u);
                    h.nextStepInto(); // [fr] step_ft
                }
                if (h.moveMotion(ra.raMove1) && (h.call(kRnd, ra.raRnd2, {}) & 1u) != 0u)
                    em.step() = uint8_t{0};
                h.nullSpeeds(ra.raRot1, ra.raSpeed1);
            }
        }

        // func_00278690: ... and back to idle phase 1 when Gene is within 15 m (squared 225) or the flag +0x1560 & 4 is up
        template <class Env>
        bool func278690(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x40u);
            if (!h.enter(view::cEm00Layout::size, 0x40u))
                return false;
            const auto em = h.em();
            constexpr WanderSites kSites = {0x2786FCu, 0x278748u, 0x27875Cu, 0x27876Cu, 0x278790u, 0x27879Cu, 0x2787D0u, 0x2787E4u, 0x2787F4u, 0x278814u, 0x278820u};
            wander(h, kSites);
            if (flt(em.playerDist(), 225.0f) || (h.template field<uint32_t>(kUnk1560) & 4u) != 0u)
                h.setState(0, 1, 0, 0);
            return h.leave();
        }

        // func_00278C30: ... and to idle phase 5 when the object D_00586A7C is in its mode 1 (func_00279C20 first)
        template <class Env>
        bool func278C30(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x50u);
            if (!h.enter(view::cEm00Layout::size, 0x50u))
                return false;
            constexpr uint32_t kWatched = 0x586A7Cu; // D_00586A7C: an object pointer
            const uint32_t other = h.template mem<uint32_t>(kWatched);
            constexpr WanderSites kSites = {0x278CA8u, 0x278CF4u, 0x278D08u, 0x278D18u, 0x278D3Cu, 0x278D48u, 0x278D7Cu, 0x278D90u, 0x278DA0u, 0x278DC0u, 0x278DCCu};
            wander(h, kSites);
            if (other != 0u && h.template mem<uint8_t>(other + 0x2F4u) == 1u)
            {
                h.call(0x279C20u, 0x278DE8u, {h.s()}); // func_00279C20(self)
                h.setState(0, 5, 0, 0);
            }
            return h.leave();
        }

        // func_0027C460 (record 0xC0 / 0xC4): flags |= 3, the motion; a timer of 15 runs down by the speed rate every update and
        // plays one of five sounds when it ends
        template <class Env>
        bool func27C460(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            h.template field<uint32_t>(kUnk1560) = static_cast<uint32_t>(h.template field<uint32_t>(kUnk1560)) | 3u;
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(0x27C4C4u, 0xC0u, 0xC4u, 5u);
                em.timer() = 15.0f;
                h.nextStepInto(); // [fr] step_ft 0x27C4D8
            }
            if (step <= 1u)
            {
                if (h.moveMotion(0x27C4E4u))
                    h.idle(0);
                const float timer = em.timer();
                if (flt(0.0f, timer))
                {
                    const float left = fsub(timer, em.speedRate());
                    em.timer() = left;
                    if (fle(left, 0.0f))
                    {
                        static constexpr uint8_t kSe[5] = {0xA, 0xB, 0xE, 0xF, 0x10};
                        const uint32_t pick = h.irand(0x27C538u) % 5u;
                        h.sound(pick == 4u ? 0x27C610u : 0x27C5E0u, 1u, kSe[pick]);
                    }
                }
            }
            return h.leave();
        }

        // func_0027C2B8 (mode 5, record 0x18 / 0x1C or 0x20 / 0x24 by a random stepArg): the motion with a render struct; on
        // the motion's effect bit the timer (6, by the speed rate) calls func_0027D670 for stepArg
        template <class Env>
        bool func27C2B8(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            h.template field<uint32_t>(kUnk1560) = static_cast<uint32_t>(h.template field<uint32_t>(kUnk1560)) | 3u;
            const uint32_t step = em.step();
            if (step == 0u)
            {
                em.stepArg() = static_cast<uint8_t>(h.irand(0x27C2F8u) & 1u);
                if (em.stepArg() != 0u)
                {
                    h.motion(0x27C334u, 0x18u, 0x1Cu, 5u);
                    h.call(kInitRender, 0x27C350u, {h.s(), word(0xBCu), word(0x1Eu), word(0u), word(2u), word(static_cast<uint32_t>(em.gotoFlags()))});
                }
                else
                {
                    h.motion(0x27C384u, 0x20u, 0x24u, 5u);
                    h.call(kInitRender, 0x27C3A0u, {h.s(), word(0xBCu), word(0x1Fu), word(0u), word(2u), word(static_cast<uint32_t>(em.gotoFlags()))});
                }
                em.timerA() = 1;
                em.timer() = 0.0f;
                h.nextStepInto(); // [fr] step_ft 0x27C3B4
            }
            if (step <= 1u && h.moveMotion(0x27C3C0u))
                h.idle(0);
            if ((em.seqFlags() & 1u) != 0u)
            {
                if (em.stepArg() != 0u)
                {
                    const float left = fsub(em.timer(), em.speedRate());
                    em.timer() = left;
                    if (fle(left, 0.0f))
                    {
                        em.timer() = 6.0f;
                        h.call(0x27D670u, 0x27C444u, {h.s(), word(em.stepArg()), word(0u)}); // func_0027D670(self, stepArg, 0)
                    }
                }
                else if (em.timerA() != 0)
                {
                    em.timerA() = 0;
                    h.call(0x27D670u, 0x27C444u, {h.s(), word(em.stepArg()), word(0u)});
                }
            }
            else
                em.timerA() = 1;
            return h.leave();
        }

        // func_00278940 (record 0x24 / 0x28; kind-dependent numbers from the byte +0x2FC): hit flash, then a walk that turns toward
        // Gene while he is further than 30 m (squared 900); the null speed is the vector +0x580 scaled by the speed rate and
        // the timer, its y part switched on when the enemy is more than timer2 above Gene
        template <class Env>
        bool func278940(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x50u);
            if (!h.enter(view::cEm00Layout::size, 0x50u))
                return false;
            const auto em = h.em();
            em.hitFlash() = 3.0f;
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(0x2789ACu, 0x24u, 0x28u, 0u);
                const uint32_t kind = h.template field<uint8_t>(0x2FCu);
                // timer2 by kind & 7 (the original's jump table), timer3 by kind % 3
                static constexpr uint32_t kTimer2[8] = {0x41800000u, 0x41400000u, 0x41900000u, 0x41600000u, 0x41300000u, 0x41500000u, 0x41880000u, 0x41700000u};
                static constexpr uint32_t kTimer3[3] = {0x3C490FDBu, 0x3C834E46u, 0x3CAB92A6u};
                h.template field<float>(0x580u) = 0.0f;
                em.timer() = 1.0f;
                h.template field<float>(0x588u) = bitsToFloat(0x3DCCCCCDu);
                h.template field<float>(0x584u) = bitsToFloat(0x3DCCCCCDu);
                em.timer2() = bitsToFloat(kTimer2[kind & 7u]);
                em.timer3() = bitsToFloat(kTimer3[static_cast<uint8_t>(h.template field<uint8_t>(0x2FCu)) % 3u]);
                h.nextStepInto(); // [fr] step_ft 0x278AF8
            }
            if (step <= 1u)
            {
                const float dist = em.playerDist();
                if (flt(900.0f, dist))
                {
                    const uint32_t player = h.call(kGetPlayer, 0x278B24u, {});
                    const float timer3 = em.timer3();
                    h.call(fn::kSetTgtTurn, 0x278B3Cu, {h.s(), word(static_cast<uint32_t>(h.template mem<uint32_t>(player + 0xF0u)))}, {fmul(timer3, em.speedRate())});
                }
                h.call(kSetMotionStep, 0x278B50u, {h.s()}, {fmul(em.speedRate(), em.timer())});
                h.moveMotion(0x278B58u);
                const uint32_t player = h.call(kGetPlayer, 0x278B60u, {});
                const float up = fsub(h.template mem<float>(em.pos() + 4u), h.template mem<float>(h.template mem<uint32_t>(player + 0xF0u) + 4u));
                h.template field<float>(0x584u) = flt(em.timer2(), up) ? 0.0f : bitsToFloat(0x3DCCCCCDu);
                // nullSpeed.xyz = +0x580.xyz x (speedRate x timer): vmulx.xyz through the frame at sp + 0x10, copied to sp + 0
                const float by = fmul(em.speedRate(), em.timer());
                const __m128 v = h.loadVec(h.self + 0x580u);
                const __m128 scaled = PS2_VBLEND(v, PS2_VMUL(v, _mm_set1_ps(by)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
                h.storeVec(h.localAddress(0x10u), scaled);
                h.storeVec(h.localAddress(0u), scaled);
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.template field<uint32_t>(0x330u + i) = static_cast<uint32_t>(h.template local<uint32_t>(i));
                h.nullSpeeds(0x278C10u, 0x278C1Cu);
            }
            return h.leave();
        }

        // func_0027CB58 (records 0xC8..0xDC and 0xA8 / 0xAC): four motions at steps 0, 2, 4, 6; the motion's effect bits (+0x3AC)
        // make a spark on child 6 and hit the watched enemy (+0x1580) for 10 (bit 0) and 30 (bit 1), each with 0.5 heat
        template <class Env>
        bool func27CB58(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x70u);
            if (!h.enter(view::cEm00Layout::size, 0x70u))
                return false;
            const auto em = h.em();
            const uint32_t target = em.target();
            const uint32_t step = em.step();
            if (step < 8u)
            {
                if (step == 0u)
                {
                    h.motion(0x27CBD0u, 0xC8u, 0xCCu, 0u);
                    em.partYaw() = 0.0f;
                }
                else if (step == 2u)
                    h.motion(0x27CC08u, 0xD0u, 0xD4u, 5u);
                else if (step == 4u)
                    h.motion(0x27CC50u, 0xD8u, 0xDCu, 5u);
                else if (step == 6u)
                    h.motion(0x27CCB4u, 0xA8u, 0xACu, 5u);
                if ((step & 1u) == 0u)
                    h.nextStepInto(); // [fr] step_ft 0x27CC10 (steps 0, 2), 0x27CC58, 0x27CCBC
                if (step < 4u)
                    h.moveMotion(0x27CC1Cu);
                else if (step < 6u)
                {
                    if (h.moveMotion(0x27CC64u) && target != 0u && static_cast<int16_t>(h.template mem<int16_t>(target + 0x54Au)) > 0)
                        h.idle(0);
                }
                else if (h.moveMotion(0x27CCC8u))
                    h.idle(0);
            }
            if ((em.seqFlags() & 3u) != 0u)
            {
                if (h.template field<int16_t>(0x56Au) != 0)
                {
                    const uint32_t parts = em.partNum();
                    h.template local<uint32_t>(0u) = parts;
                    const uint32_t part = parts > 6u ? static_cast<uint32_t>(h.template mem<uint32_t>(em.children() + 0x18u)) : 0u;
                    if (part != 0u)
                        h.spark(0x10u, {0x27CD3Cu, 0x27CD48u, 0x27CD58u, 0x27CD80u, 0x27CDA0u}, part);
                }
                if (target != 0u)
                {
                    const uint32_t player = h.call(kGetPlayer, 0x27CDB0u, {});
                    if ((em.seqFlags() & 1u) != 0u)
                    {
                        h.hitOther(target, 0x27CDE4u, 10u, player);
                        h.heat(0x27CDFCu, 0.5f);
                    }
                    if ((em.seqFlags() & 2u) != 0u)
                    {
                        h.hitOther(target, 0x27CE2Cu, 30u, player);
                        h.heat(0x27CE44u, 0.5f);
                    }
                }
                h.template field<int16_t>(0x56Au) = int16_t{0};
            }
            else
                h.template field<int16_t>(0x56Au) = int16_t{1};
            return h.leave();
        }

        // func_00277568 (cEm30 and the civilians' update): run the handler of the current mode from the table D_003BFAC0, solve the
        // body, then push the enemy out of walls and let it fall to the floor unless it stands on one (flag +0x1560 & 1)
        template <class Env>
        bool func277568(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x90u);
            if (!h.enter(view::cEm00Layout::size, 0x90u))
                return false;
            constexpr uint32_t kBlocked = 0x747A78u;  // D_00747A78: bit 0x40000000 stops the update
            constexpr uint32_t kModeTable = 0x3BFAC0u; // D_003BFAC0: 8-byte entries {delta, index, delta2 / function}
            constexpr uint32_t kWallTest = 0x132DA0u;  // ChkCollScrWall(self, &wall, 0, &info, 0, 0), f12 = radius
            constexpr uint32_t kFloorTest = 0x1329C0u; // func_001329C0(self, &floor, 0, &info), f12 = range
            const auto em = h.em();
            if ((static_cast<uint32_t>(h.template mem<uint32_t>(kBlocked)) & 0x40000000u) != 0u)
                return h.leave();
            const uint32_t player = h.call(kGetPlayer, 0x2775A4u, {});
            h.call(kMagXZ, 0x2775B4u, {word(h.template mem<uint32_t>(player + 0xF0u)), word(em.pos())});
            const float dist = h.f0();
            h.template field<uint32_t>(kUnk1560) = static_cast<uint32_t>(h.template field<uint32_t>(kUnk1560)) & 0xFFFFFFFEu;
            em.playerDist() = dist;
            h.collisionOff(0x2775DCu);
            // the mode's handler: an entry with index >= 0 takes it from a method table in the object, else it is inline
            {
                const uint32_t entry = kModeTable + 8u * static_cast<uint32_t>(em.mode());
                const int32_t index = h.template mem<int16_t>(entry + 2u);
                const int32_t delta = h.template mem<int16_t>(entry);
                uint32_t target = 0u;
                int32_t shift = delta;
                if (index >= 0)
                {
                    const int32_t at = h.template mem<int16_t>(entry + 4u);
                    const uint32_t table = h.template mem<uint32_t>(h.self + static_cast<uint32_t>(at));
                    const uint64_t slot = h.template mem<uint64_t>(table + static_cast<uint32_t>(index) * 8u - 8u);
                    target = static_cast<uint32_t>(slot >> 32);
                    shift = static_cast<int16_t>(static_cast<uint16_t>(slot & 0xFFFFu)) + delta;
                }
                else
                    target = h.template mem<uint32_t>(entry + 4u);
                stepHold(env, ctx, h.self, h.at, target, true); // [fr] batch E: the enemies' step hold at the mode's call (km_fps60_kind_hold_s1_a2)
                ee::setLow64(ctx, ee::a0, word(h.self + static_cast<uint32_t>(shift)).v);
                env.callGuest(ctx, target, kamite::native::Ra{0x277660u}, true, 1, 0);
                handlerReturned(env); // [fr] (km_fps60_hold_handler_end 0x277664)
            }
            h.call(0x14FB48u, 0x277668u, {h.s()});                          // cObjBase_SetSeqEffect
            h.call(0x149EB8u, 0x277670u, {h.s()});                          // cModel_calcParts
            h.call(0x152A20u, 0x27767Cu, {word(h.self + 0x448u), h.s()});   // IK_InverseKinematics(self->ik, self)
            h.call(0x14A038u, 0x277684u, {h.s()});                          // cModel_calcWorldParts
            h.call(0x1348E8u, 0x277690u, {word(kCollision), h.s()});        // cCollisionSolidManage_ChkHit
            if ((static_cast<uint32_t>(h.template field<uint32_t>(kUnk1560)) & 1u) == 0u)
            {
                h.setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f); // the wall point
                if (h.call(kWallTest, 0x2776D0u, {h.s(), word(h.localAddress(0u)), word(0u), word(h.localAddress(0x20u)), word(0u), word(0u)}, {bitsToFloat(0x3ECCCCCDu)}) != 0u)
                {
                    h.template mem<float>(em.pos()) = h.template local<float>(0u);
                    h.template mem<float>(em.pos() + 8u) = h.template local<float>(8u);
                }
                float floorY = h.template mem<float>(em.pos() + 4u);
                h.setLocalVec(0x10u, 0.0f, 0.0f, 0.0f, 1.0f); // the floor point
                if (h.call(kFloorTest, 0x277714u, {h.s(), word(h.localAddress(0x10u)), word(0u), word(h.localAddress(0x20u))}, {10.0f}) != 0u)
                    floorY = h.template local<float>(0x14u);
                // the fall: velocity -= gravity, y += velocity [fr] (km_rate_em_sub_f1f1f0 0x277728, km_rate_em_fall_1564 0x277734)
                const auto gravity = h.template field<float>(0x1564u);
                const auto velocity = h.template field<float>(0x1568u);
                const float v = static_cast<float>(velocity), g = gravity;
                const uint32_t posAt = em.pos();
                const float v2 = Cls<Env>::subShare(v, g);
                velocity = v2;
                const float y = h.template mem<float>(posAt + 4u);
                if (rate::k() == 1u)
                    h.template mem<float>(posAt + 4u) = fadd(y, v2);
                else
                {
                    const float p = rate::perUpdate();
                    h.template mem<float>(posAt + 4u) = y + v2 * p - static_cast<float>(gravity) * (1.0f - p) * p * 0.5f;
                }
                if (flt(h.template mem<float>(em.pos() + 4u), floorY))
                {
                    h.template mem<float>(em.pos() + 4u) = floorY;
                    velocity = 0.0f;
                }
            }
            // cVec_copy3(&posA, pos)
            if (h.self + 0x490u != em.pos())
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.template field<uint32_t>(0x490u + i) = static_cast<uint32_t>(h.template mem<uint32_t>(em.pos() + i));
            return h.leave();
        }

        // cEm00_stepWatchTargetAttack (record 0x10 / 0x14, mode 3): a fighter that watches another enemy (+0x1580). When its motion
        // has ended, Gene is alive, the wait +0x15B4 is over and the watched enemy is alive and far off, hurt or hit by
        // the level, it checks that its own first child is aimed within 30 degrees of Gene and then attacks (idle phase 2: a charge, or
        // phase 1 with the wait set to 450)
        template <class Env>
        bool funcWatchTargetAttack(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x90u);
            if (!h.enter(view::cEm00Layout::size, 0x90u))
                return false;
            constexpr uint32_t kGameLevel = 0x1FA010u; // cCoreSave_getGameLevel(&D_00569B70)
            constexpr uint32_t kCoreSave = 0x569B70u;
            constexpr uint32_t kAtan2 = 0x1F8180u;     // capVu0Atan2(x, z)
            constexpr uint32_t kTurnDest = 0x2DA038u;  // Turn_dest(from, yaw, to, f13 = pi): the angle still to turn
            constexpr uint32_t kWait = 0x15B4u;        // float: the wait before the next attack
            constexpr uint32_t kTargetAngle = 0x760u;  // float of the watched enemy
            const auto em = h.em();
            const uint32_t player = h.call(kGetPlayer, 0x27BFD0u, {});
            const uint32_t step = em.step();
            const uint32_t target = em.target();
            h.template field<uint32_t>(kUnk1560) = static_cast<uint32_t>(h.template field<uint32_t>(kUnk1560)) | 2u;
            if (step == 0u)
            {
                h.motion(0x27C02Cu, 0x10u, 0x14u, 5u);
                h.nextStepInto(); // [fr] step_ft 0x27C034
            }
            if (step > 1u)
                return h.leave();
            if (!h.moveMotion(0x27C040u) || h.template mem<int16_t>(player + 0x54Au) <= 0)
                return h.leave();
            if (flt(0.0f, h.template field<float>(kWait)) || target == 0u || h.template mem<int16_t>(target + 0x54Au) <= 0)
                return h.leave();
            bool go = false;
            if (flt(36.0f, h.template mem<float>(target + 0x618u)))
                go = true;
            if (flt(bitsToFloat(0x3F060A92u), h.template mem<float>(target + kTargetAngle))) // pi / 6
                go = true;
            if (static_cast<int32_t>(h.call(kGameLevel, 0x27C0E0u, {word(kCoreSave)})) >= 3)
            {
                const int32_t hpMax = h.template mem<int16_t>(target + 0x548u);
                if (hpMax / 2 >= static_cast<int32_t>(h.template mem<int16_t>(target + 0x54Au)))
                    go = true;
            }
            if (static_cast<int32_t>(h.call(kGameLevel, 0x27C118u, {word(kCoreSave)})) >= 5)
                go = true;
            if (!go)
                return h.leave();
            // childAt(self, frame, 0)
            const uint32_t parts = em.partNum();
            h.template local<uint32_t>(0u) = parts;
            const uint32_t child = parts != 0u ? static_cast<uint32_t>(h.template mem<uint32_t>(em.children())) : 0u;
            if (child == 0u)
                return h.leave();
            h.setLocalVec(0x10u, 0.0f, 0.0f, 0.0f, 1.0f);
            h.template local<float>(0x10u) = 0.0f;
            h.template local<float>(0x18u) = 1.0f;
            h.template local<float>(0x14u) = 0.0f;
            h.call(kApplyMatrix, 0x27C178u, {word(h.localAddress(0x10u)), word(child + 0x80u), word(h.localAddress(0x10u))});
            // the child's forward vector relative to its position
            const uint32_t childPos = h.template mem<uint32_t>(child + 0xF0u);
            const __m128 forward = h.loadVec(h.localAddress(0x10u));
            const __m128 relative = PS2_VBLEND(forward, PS2_VSUB(forward, h.loadVec(childPos)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
            h.storeVec(h.localAddress(0x10u), relative);
            h.call(kAtan2, 0x27C198u, {}, {h.template local<float>(0x10u), h.template local<float>(0x18u)});
            const float yaw = h.f0();
            const uint32_t playerAgain = h.call(kGetPlayer, 0x27C1A4u, {});
            h.call(kTurnDest, 0x27C1C0u, {word(childPos), word(h.template mem<uint32_t>(playerAgain + 0xF0u))}, {yaw, bitsToFloat(0x40490FDBu)});
            const float d = h.f0();
            const float ad = flt(d, 0.0f) ? -d : d;
            if (!flt(ad, bitsToFloat(0x3F060A92u)))
                return h.leave();
            bool charge = false;
            if (flt(100.0f, h.template mem<float>(target + 0x618u)) && (h.irand(0x27C228u) & 1u) != 0u &&
                static_cast<int32_t>(h.call(kGameLevel, 0x27C23Cu, {word(kCoreSave)})) < 3)
                charge = true;
            if (!charge)
                charge = static_cast<int32_t>(h.call(kGameLevel, 0x27C250u, {word(kCoreSave)})) == 1;
            if (charge)
                h.setState(0, 2, 0, 0);
            else
            {
                em.phase() = uint8_t{1};
                h.template field<float>(kWait) = 450.0f;
                h.setState(0, 1, 0, 0);
            }
            return h.leave();
        }

        // cEm00_stepCirclePlayer (record 0x1C / 0x20 and 0x24 / 0x28): the enemy that circles Gene (the object D_00586A7C). Steps 0, 1: a
        // motion; 2, 3: turn toward Gene and rise to 2.5 above his height along the vector +0x580 (scaled by the speed
        // rate) until the timer +0x604 is out; 4, 5: turn, sink to 2.0 above him and leave to idle phase 4 when he is within 0.5 m
        // (0.25 squared). Every update the timer +0x608 runs down and a sound of six plays when it ends. The steps by the speed rate need no
        // [fr] rule: the enemies' speed rate is already 1 / k.
        template <class Env>
        bool funcCirclePlayer(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x60u);
            if (!h.enter(view::cEm00Layout::size, 0x60u))
                return false;
            constexpr uint32_t kWatched = 0x586A7Cu; // D_00586A7C: Gene's object, 0 when none
            const auto em = h.em();
            const uint32_t gene = h.template mem<uint32_t>(kWatched);
            float dist = bitsToFloat(0x5A0E1BCAu); // 1.0e16
            if (gene != 0u)
            {
                h.call(kMagXZ, 0x278E58u, {word(h.template mem<uint32_t>(gene + 0xF0u)), word(em.pos())});
                dist = h.f0();
            }
            // nullSpeed.xyz = +0x580.xyz x the speed rate (vmulx.xyz through the frame at sp + 0x10, copied to sp + 0)
            const auto driftSpeed = [&]()
            {
                const float by = em.speedRate();
                const __m128 v = h.loadVec(h.self + 0x580u);
                const __m128 scaled = PS2_VBLEND(v, PS2_VMUL(v, _mm_set1_ps(by)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
                h.storeVec(h.localAddress(0x10u), scaled);
                h.storeVec(h.localAddress(0u), scaled);
                for (uint32_t i = 0; i < 12u; i += 4u)
                    h.template field<uint32_t>(0x330u + i) = static_cast<uint32_t>(h.template local<uint32_t>(i));
            };
            const uint32_t step = em.step();
            if (step < 6u)
            {
                if (step == 0u)
                {
                    h.motion(0x278EB0u, 0x1Cu, 0x20u, 2u);
                    em.timer3() = 30.0f;
                    h.nextStepInto(); // [fr] step_ft 0x278EC4
                }
                if (step <= 1u)
                {
                    if (h.moveMotion(0x278ED0u))
                        h.nextStep();
                    h.nullSpeeds(0x278EF8u, 0x278F04u);
                }
                else if (step == 2u || step == 3u)
                {
                    if (step == 2u)
                    {
                        h.motion(0x278F3Cu, 0x24u, 0x28u, 0u);
                        em.timer() = 1.0f;
                        h.template field<float>(0x584u) = 0.0f;
                        h.template field<float>(0x588u) = bitsToFloat(0x3DCCCCCDu);
                        em.timer2() = 450.0f;
                        h.nextStepInto(); // [fr] step_ft 0x278F70
                        h.template field<float>(0x580u) = 0.0f;
                    }
                    if (gene != 0u)
                    {
                        if (flt(16.0f, dist))
                            h.call(fn::kSetTgtTurn, 0x278FB8u, {h.s(), word(h.template mem<uint32_t>(gene + 0xF0u))}, {fmul(em.speedRate(), bitsToFloat(0x3CC90FDBu))});
                        const float limit = fadd(h.template mem<float>(h.template mem<uint32_t>(gene + 0xF0u) + 4u), 2.5f);
                        const uint32_t pos = em.pos();
                        const float y = h.template mem<float>(pos + 4u);
                        if (flt(y, limit))
                            h.template mem<float>(pos + 4u) = fadd(y, fmul(em.speedRate(), bitsToFloat(0x3D4CCCCDu)));
                    }
                    h.moveMotion(0x27900Cu);
                    driftSpeed();
                    h.nullSpeeds(0x279070u, 0x27907Cu);
                    const float left = fsub(em.timer2(), em.speedRate());
                    em.timer2() = left;
                    if (fle(left, 0.0f))
                        h.nextStep();
                }
                else // 4, 5
                {
                    if (step == 4u)
                    {
                        h.motion(0x2790D4u, 0x24u, 0x28u, 0u);
                        em.timer() = 1.0f;
                        h.nextStepInto(); // [fr] step_ft 0x2790E8
                    }
                    if (gene != 0u)
                    {
                        if (flt(4.0f, dist))
                            h.call(fn::kSetTgtTurn, 0x27912Cu, {h.s(), word(h.template mem<uint32_t>(gene + 0xF0u))}, {fmul(em.speedRate(), bitsToFloat(0x3DC90FDBu))});
                        const float limit = fadd(h.template mem<float>(h.template mem<uint32_t>(gene + 0xF0u) + 4u), 2.0f);
                        const uint32_t pos = em.pos();
                        const float y = h.template mem<float>(pos + 4u);
                        if (flt(limit, y))
                            h.template mem<float>(pos + 4u) = fsub(y, fmul(em.speedRate(), bitsToFloat(0x3D4CCCCDu)));
                    }
                    h.moveMotion(0x279180u);
                    driftSpeed();
                    h.nullSpeeds(0x2791E4u, 0x2791F0u);
                    if (flt(dist, 0.25f))
                        h.setState(0, 4, 0, 0);
                    if (gene != 0u && h.template mem<uint8_t>(gene + 0x2F4u) == 1u)
                        em.step() = uint8_t{2};
                }
            }
            // the sound timer
            const float left = fsub(em.timer3(), em.speedRate());
            em.timer3() = left;
            if (fle(left, 0.0f))
            {
                h.call(kRand11, 0x279260u, {});
                em.timer3() = fadd(fmul(h.f0(), 150.0f), 150.0f);
                const uint32_t pick = h.call(kRnd, 0x27927Cu, {}) % 6u;
                h.sound(pick == 5u ? 0x279370u : 0x279340u, 1u, pick);
            }
            return h.leave();
        }

        // func_00278878 (mode 2, record 0x1C / 0x20): hit flash, the motion, then idle phase 2; the null speeds every update
        template <class Env>
        bool func278878(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x30u);
            if (!h.enter(view::cEm00Layout::size, 0x30u))
                return false;
            const auto em = h.em();
            em.hitFlash() = 3.0f;
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(0x2788E0u, 0x1Cu, 0x20u, 2u);
                h.nextStepInto(); // [fr] step_ft 0x2788E8
            }
            if (step <= 1u)
            {
                if (h.moveMotion(0x2788F4u))
                    h.idle(2);
                h.nullSpeeds(0x278920u, 0x27892Cu);
            }
            return h.leave();
        }

        // func_00279750 (record 0xC / 0x10): the body switched off, hit flash, the motion, then mode 2 phase 1
        template <class Env>
        bool func279750(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x30u);
            if (!h.enter(view::cEm00Layout::size, 0x30u))
                return false;
            const auto em = h.em();
            h.collisionOff(0x279778u);
            em.hitFlash() = 3.0f;
            const uint32_t step = em.step();
            if (step == 0u)
            {
                h.motion(0x2797CCu, 0xCu, 0x10u, 0u);
                h.nextStepInto(); // [fr] step_ft 0x2797D4
            }
            if (step <= 1u)
            {
                if (h.moveMotion(0x2797E0u))
                    h.setState(2, 1, 0, 0);
                else
                    h.nullSpeeds(0x279814u, 0x279820u);
            }
            return h.leave();
        }

        // cEm00_stepFadeOutAndReleaseNoStart: hit flash, then fade the tint's alpha out and release the enemy
        template <class Env>
        bool funcFadeOutNoStart(Env &env, R5900Context *ctx)
        {
            Cls<Env> h(env, ctx, 0x20u);
            if (!h.enter(view::cEm00Layout::size, 0x20u))
                return false;
            const auto em = h.em();
            em.hitFlash() = 3.0f;
            const uint32_t step = em.step();
            if (step == 0u)
                h.nextStepInto(); // [fr] step_ft 0x279870 (step = 1)
            if (step <= 1u)
            {
                // [fr] the fade's step: 0.1; 0.05 at 60 (the conditional patch at 0x279878)
                const float fade = rate::perFrame(0x3DCCCCCDu, 0x3D4CCCCDu, rate::Per::Div);
                const float alpha = fsub(em.tint().w(), fade);
                em.tint().w() = alpha;
                if (fle(alpha, 0.0f))
                {
                    em.tint().w() = 0.0f;
                    h.call(kEmRelease, 0x2798B0u, {word(kEmManage), h.s()});
                    h.nextStep();
                }
            }
            return h.leave();
        }
    }

    // Family "em_classes" (KAMITE_NATIVE_OFF=em_classes: the recompiled functions with their hooks).
    void registerClsANatives()
    {
        const auto add = [](const char *name, uint32_t address, uint32_t size, bool (*real)(RealEnv &, R5900Context *), bool (*shadow)(ShadowEnv &, R5900Context *))
        { kamite::native::registerFunction(handlerNative(name, address, size, "em_classes", true, real, shadow)); };
        add("func_0027C620", 0x27C620u, 0xB0u, &guest::onFiber<&func27C620<RealEnv>>, &func27C620<ShadowEnv>);
        add("func_0027C6D0", 0x27C6D0u, 0xC0u, &guest::onFiber<&func27C6D0<RealEnv>>, &func27C6D0<ShadowEnv>);
        add("func_0027C790", 0x27C790u, 0xF8u, &guest::onFiber<&func27C790<RealEnv>>, &func27C790<ShadowEnv>);
        add("func_0027CF40", 0x27CF40u, 0xB8u, &guest::onFiber<&func27CF40<RealEnv>>, &func27CF40<ShadowEnv>);
        add("func_0027CE70", 0x27CE70u, 0xD0u, &guest::onFiber<&func27CE70<RealEnv>>, &func27CE70<ShadowEnv>);
        add("func_0027CA50", 0x27CA50u, 0x108u, &guest::onFiber<&func27CA50<RealEnv>>, &func27CA50<ShadowEnv>);
        add("func_0027C888", 0x27C888u, 0x1C8u, &guest::onFiber<&func27C888<RealEnv>>, &func27C888<ShadowEnv>);
        add("func_00277A48", 0x277A48u, 0xD0u, &guest::onFiber<&func277A48<RealEnv>>, &func277A48<ShadowEnv>);
        add("func_00277858", 0x277858u, 0x1F0u, &guest::onFiber<&func277858<RealEnv>>, &func277858<ShadowEnv>);
        add("func_00277B18", 0x277B18u, 0x130u, &guest::onFiber<&func277B18<RealEnv>>, &func277B18<ShadowEnv>);
        add("func_00277C48", 0x277C48u, 0xF0u, &guest::onFiber<&func277C48<RealEnv>>, &func277C48<ShadowEnv>);
        add("func_00277D38", 0x277D38u, 0x1D0u, &guest::onFiber<&func277D38<RealEnv>>, &func277D38<ShadowEnv>);
        add("func_00278690", 0x278690u, 0x1E8u, &guest::onFiber<&func278690<RealEnv>>, &func278690<ShadowEnv>);
        add("func_00278C30", 0x278C30u, 0x1E8u, &guest::onFiber<&func278C30<RealEnv>>, &func278C30<ShadowEnv>);
        add("func_0027C460", 0x27C460u, 0x1C0u, &guest::onFiber<&func27C460<RealEnv>>, &func27C460<ShadowEnv>);
        add("func_0027C2B8", 0x27C2B8u, 0x1A8u, &guest::onFiber<&func27C2B8<RealEnv>>, &func27C2B8<ShadowEnv>);
        add("func_00278940", 0x278940u, 0x2F0u, &guest::onFiber<&func278940<RealEnv>>, &func278940<ShadowEnv>);
        add("func_0027CB58", 0x27CB58u, 0x318u, &guest::onFiber<&func27CB58<RealEnv>>, &func27CB58<ShadowEnv>);
        add("func_00277568", 0x277568u, 0x240u, &guest::onFiber<&func277568<RealEnv>>, &func277568<ShadowEnv>);
        add("cEm00_stepWatchTargetAttack", 0x27BFA8u, 0x310u, &guest::onFiber<&funcWatchTargetAttack<RealEnv>>, &funcWatchTargetAttack<ShadowEnv>);
        add("cEm00_stepCirclePlayer", 0x278E18u, 0x578u, &guest::onFiber<&funcCirclePlayer<RealEnv>>, &funcCirclePlayer<ShadowEnv>);
        add("func_00278878", 0x278878u, 0xC8u, &guest::onFiber<&func278878<RealEnv>>, &func278878<ShadowEnv>);
        add("func_00279750", 0x279750u, 0xE8u, &guest::onFiber<&func279750<RealEnv>>, &func279750<ShadowEnv>);
        add("cEm00_stepFadeOutAndReleaseNoStart", 0x279838u, 0x98u, &guest::onFiber<&funcFadeOutNoStart<RealEnv>>, &funcFadeOutNoStart<ShadowEnv>);
    }
}
