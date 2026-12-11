// Mode 0 phase handlers, group A, native (family "em_acts"; the decomp's src/cod/00235db8.c .. 0023a138.c): the states an enemy
// plays while Gene holds, grabs or hits it with a throw or a mash move. Each is a step machine on the step byte (+0x2F6), one
// update a call, two steps a phase (an even step starts a motion and falls into the odd one that plays it). Most of them:
//
//     Getplayer (Gene), the enemy's collision off, the follow counter (+0x56E: the enemy moves with Gene's move for the first
//     15 frames), the motion's end, then back to mode 0 phase 0x6C
//
// plus a counter of button presses (+0x568, lowered by the pad) that decides when Gene breaks free. The near-copies are one
// template with a table of record offsets and return addresses (Hold, Prompt); the rest are written out.
//
// Frame-rate lines are marked [fr]: at k = 1 (30 FPS) they do nothing (the decomp's logic); at k > 1 they are what the fps60
// hooks of the recompiled functions did (recomp/kamite.toml): the countdowns that step once a 30 FPS frame (handler.h
// countDown, guardLoad, exactLoad) and the step stores the step hold reads (stepInto). A step store without a hook is a
// plain store.

#include "kamite/game/enemies/enemy_handler.h"
#include "kamite/mash_assist.h"

namespace kamite::game::enemies
{
    namespace
    {
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names) the shared Enemy base doesn't have.
        constexpr uint32_t kGetPlayer = 0x2DB6B0u;     // Getplayer()
        constexpr uint32_t kSetActive = 0x1351D8u;     // cCollisionSolidManage_SetActive(&D_00462FC0, self, 0)
        constexpr uint32_t kGameLevel = 0x1FA010u;     // cCoreSave_getGameLevel(&D_00569B70)
        constexpr uint32_t kPoll = 0x2DB770u;          // func_002DB770(): the pad's poll
        constexpr uint32_t kRecover = 0x2705D8u;       // func_002705D8(self)
        constexpr uint32_t kRecoverHp = 0x274FE8u;     // func_00274FE8(self)
        constexpr uint32_t kBlendFrames = 0x276468u;   // Obj0000_Get_Byte_17C3_NZ_2_276468(self)
        constexpr uint32_t kMotionParams = 0x2609A8u;  // StoreMotionParamsBoth_2609A8(self, a, 0, b, -1, 0)
        constexpr uint32_t kSetMotionStep = 0x158288u; // SetMotionStep(self, f12)
        constexpr uint32_t kPlayerHold = 0x129718u;    // func_00129718(gene, enemy, phase)
        constexpr uint32_t kActionButton = 0x1F7858u;  // cActionButton_set(&D_00568288, 0xB, 0x25, index, func_002376C0, self, 0)
        constexpr uint32_t kKillEffect = 0x306200u;    // KillEffect(self, 1, 2)
        constexpr uint32_t kApplyMatrix = 0x30A2B0u;   // sceVu0ApplyMatrix(out, mtx, in)

        constexpr uint32_t kCollision = 0x462FC0u;     // D_00462FC0
        constexpr uint32_t kCoreSave = 0x569B70u;      // D_00569B70
        constexpr uint32_t kButtons = 0x7474A8u;       // D_007474A0 + 8: the pad's buttons this frame
        constexpr uint32_t kPrompts = 0x568288u;       // D_00568288
        constexpr uint32_t kPromptFn = 0x2376C0u;      // func_002376C0

        // Gene's fields (pl00).
        constexpr uint32_t kGeneHp = 0x54Au;
        constexpr uint32_t kGeneStep = 0x2F6u;
        constexpr uint32_t kGeneMove = 0x550u; // cVec: his move this frame
        constexpr uint32_t kGenePos = 0xF0u;
        constexpr uint32_t kGeneMtx = 0x80u;

        // cEm00's unnamed fields (decomp unkNNN), read raw: four short counters.
        constexpr uint32_t k568 = 0x568u, k56A = 0x56Au, k56C = 0x56Cu, k56E = 0x56Eu;
        constexpr uint32_t kUnk1864 = 0x1864u;

        // The level's value for the levels 1 .. 5 (any other level: the first)
        KM_NATIVE_INLINE int32_t byLevel(uint32_t level, const int32_t (&values)[5])
        {
            const uint32_t i = level - 1u;
            return values[i < 5u ? i : 0u];
        }

        constexpr int32_t kLevelsF[5] = {0xF, 0x14, 0x19, 0x19, 0x1E}; // the press counter, most states

        template <class Env, uint32_t Frame>
        struct Act : Enemy<Env>
        {
            using E = Enemy<Env>;
            Act(Env &e, R5900Context *c) : E(e, c, Frame) {}

            uint32_t gene = 0; // Getplayer()

            bool begin() { return this->enter(view::cEm00Layout::size, Frame); }

            // ---- the object and Gene ----
            template <class T>
            view::Field<Env, T> raw(uint32_t offset) const { return this->template field<T>(offset); }
            view::Field<Env, int16_t> c568() const { return raw<int16_t>(k568); }
            view::Field<Env, int16_t> c56A() const { return raw<int16_t>(k56A); }
            view::Field<Env, int16_t> c56C() const { return raw<int16_t>(k56C); }
            view::Field<Env, int16_t> c56E() const { return raw<int16_t>(k56E); }
            template <class T>
            view::Field<Env, T> geneField(uint32_t offset) const { return this->template mem<T>(gene + offset); }
            int16_t geneHp() const { return geneField<int16_t>(kGeneHp); }
            void geneStep(uint8_t v) const { geneField<uint8_t>(kGeneStep) = v; }
            bool seq(uint32_t mask) const { return (static_cast<uint32_t>(this->em().seqFlags()) & mask) != 0u; }

            void player(uint32_t ra) { gene = this->call(kGetPlayer, ra, {}); }
            void active(uint32_t ra) { this->call(kSetActive, ra, {word(kCollision), this->s(), word(0u)}); }
            void recover(uint32_t ra) { this->call(kRecover, ra, {this->s()}); }
            void poll(uint32_t ra) { this->call(kPoll, ra, {}); }
            uint32_t level(uint32_t ra) { return this->call(kGameLevel, ra, {word(kCoreSave)}); }
            void clear1864() const { raw<uint8_t>(kUnk1864) = uint8_t{0}; }
            void flash(float v) const { this->em().hitFlash() = v; }
            void idle() const { this->setState(0, 0x6C, 0, 0); } // back to mode 0 phase 0x6C
            // The pair of records at `offset` / `offset + 4` of the pack, started as a motion
            void play(uint32_t ra, uint32_t offset, uint32_t n, uint32_t blend = 0u)
            {
                this->startMotion(ra, this->record(offset), this->record(offset + 4u), n, 0.0f, blend);
            }
            // The enemy follows Gene's move while its follow counter (+0x56E) lasts
            void follow()
            {
                if (c56E() == 0)
                    return;
                this->countDown(c56E()); // [fr]
                this->addXyz(this->em().pos(), gene + kGeneMove);
            }
            // The pad's buttons wear the press counter down: a face button 1, a shoulder button 4
            void pressesWear()
            {
                if constexpr (Handler<Env>::kReal)
                    mash_assist::beforeStruggleRead(this->env.ram); // Mash Assistic: a held button and the stick count as presses
                const uint32_t buttons = this->template mem<uint32_t>(kButtons);
                if ((buttons & 0xF0u) != 0u)
                    c568() -= 1;
                if ((buttons & 0xF00000u) != 0u)
                    c568() -= 4;
            }
            // The enemy's virtual hit (vtable entry +0xA8): (damage, a2, a3, 0); the enemy is never left at 0 life
            void hit(uint32_t ra, uint32_t damage, uint32_t a2 = 0u, uint32_t a3 = 0u)
            {
                this->callEntry(this->em().vtable() + 0xA8u, ra, {word(damage), word(a2), word(a3), word(0u)});
            }
            void hitAndSurvive(uint32_t ra, uint32_t damage, uint32_t a2 = 0u, uint32_t a3 = 0u)
            {
                hit(ra, damage, a2, a3);
                if (this->em().hp() <= 0)
                    this->em().hp() = int16_t{1};
            }
        };

        // ================================================================================================================
        // The plain holds: func_00236C60, func_00236D98, func_00239570, func_00239698, func_0023A010
        //   step 0: the held motion, the follow counter; step 1: follow, play to the end, back to the neutral state
        // ================================================================================================================
        struct Hold
        {
            uint32_t record;                                                    // the motion's records (+4)
            uint32_t raPlayer, raActive, raMotion, raMove, raRotation, raSpeed; // the original's return addresses
            bool flashFirst;                                                    // the hit flash before the switch (else after the follow)
            bool marked;                                                        // objFlags |= 0x40000 in step 1
        };
        constexpr Hold kHold236C60 = {0x1D98u, 0x236C7Cu, 0x236C94u, 0x236CECu, 0x236D44u, 0x236D70u, 0x236D7Cu, true, true};
        constexpr Hold kHold236D98 = {0x2EF8u, 0x236DB4u, 0x236DCCu, 0x236E24u, 0x236E7Cu, 0x236EA8u, 0x236EB4u, true, true};
        constexpr Hold kHold239570 = {0x3B38u, 0x23958Cu, 0x2395A4u, 0x2395F0u, 0x239644u, 0x239670u, 0x23967Cu, false, false};
        constexpr Hold kHold239698 = {0x1484u, 0x2396B4u, 0x2396CCu, 0x239718u, 0x23976Cu, 0x239798u, 0x2397A4u, false, false};
        constexpr Hold kHold23A010 = {0x1054u, 0x23A02Cu, 0x23A044u, 0x23A09Cu, 0x23A0E4u, 0x23A110u, 0x23A11Cu, true, false};

        template <class Env, const Hold &P>
        struct HoldFn : Act<Env, 0x40u>
        {
            using B = Act<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(P.raPlayer);
                this->active(P.raActive);
                if (P.flashFirst)
                    this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(P.raMotion, P.record, 0u);
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    if (P.marked)
                        this->em().objFlags() = this->em().objFlags() | 0x40000;
                    this->follow();
                    if (!P.flashFirst)
                        this->flash(3.0f);
                    if (this->moveMotion(P.raMove))
                        this->idle();
                    this->nullSpeeds(P.raRotation, P.raSpeed);
                }
            }
        };
        template <class Env> using F236C60 = HoldFn<Env, kHold236C60>;
        template <class Env> using F236D98 = HoldFn<Env, kHold236D98>;
        template <class Env> using F239570 = HoldFn<Env, kHold239570>;
        template <class Env> using F239698 = HoldFn<Env, kHold239698>;
        template <class Env> using F23A010 = HoldFn<Env, kHold23A010>;

        // ================================================================================================================
        // The button prompts: func_002376D0, func_00237AB0 (the same code 0x3E0 apart)
        //   step 1: the prompt of a random button (+0x56C) is shown once its wait (+0x56A) is out; the grab ends when the
        //   motion's mark 0x10 comes and Gene is free (or the press counter is still 0)
        // ================================================================================================================
        template <class Env, uint32_t Base, uint32_t Record0, uint32_t Record2>
        struct PromptFn : Act<Env, 0x40u>
        {
            using B = Act<Env, 0x40u>;
            using B::B;
            static constexpr uint32_t at(uint32_t offset) { return Base + offset; } // the return address of the call at `offset` in the function

            void run()
            {
                this->player(at(0x1Cu));
                this->active(at(0x34u));
                this->em().emFlags() = this->em().emFlags() | 0x21000;
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(at(0xC0u), Record0, 0u);
                    this->c568() = int16_t{0};
                    this->c56E() = int16_t{0x3C};
                    static constexpr int32_t kWaits[5] = {0x39, 0x3E, 0x43, 0x43, 0x48}; // the wait before the prompt
                    this->c56A() = static_cast<int16_t>(byLevel(this->level(at(0xD8u)), kWaits));
                    this->c56C() = static_cast<int16_t>(this->irand(at(0x12Cu)) & 3u);
                    this->nextStepInto(); // [fr] km_fps60_step_ft_s0_v1
                }
                if (step <= 1u)
                {
                    if (this->moveMotion(at(0x148u)))
                    {
                        this->call(kRecoverHp, at(0x158u), {this->s()});
                        return;
                    }
                    this->nullSpeeds(at(0x170u), at(0x17Cu));
                    if (this->guardLoad(this->c56A(), 1, k56A) != 0) // [fr]
                        this->countDown(this->c56A());                // [fr]
                    else if (this->geneHp() > 0 && this->c568() == 0)
                        prompt();
                    if (this->seq(0x10u))
                    {
                        this->c56A() = int16_t{0x3E7};
                        if (this->c568() == 0 || this->geneHp() <= 0)
                        {
                            this->geneStep(static_cast<uint8_t>(this->template geneField<uint8_t>(kGeneStep) + 1u));
                            this->em().step() = static_cast<uint8_t>(this->em().step() + 1u);
                        }
                    }
                    if (this->seq(1u))
                        this->hitAndSurvive(at(0x328u), 0x32u);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(at(0x370u), Record2, 0u);
                    this->c56E() = int16_t{0x3C};
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    if (this->moveMotion(at(0x38Cu)))
                        this->idle();
                    this->nullSpeeds(at(0x3B8u), at(0x3C4u));
                }
            }
            // The prompt of the button the counter names (+0x56C: 1, 2, 3, else 0); a press of any other face button clears the wait
            void prompt()
            {
                static constexpr uint32_t kMasks[4] = {0xD0u, 0xE0u, 0xB0u, 0x70u}; // the buttons the prompt's own one leaves
                const int32_t which = this->c56C();
                const uint32_t index = which >= 1 && which <= 3 ? static_cast<uint32_t>(which) : 0u;
                if ((this->template mem<uint32_t>(kButtons) & kMasks[index]) != 0u)
                    this->c56A() = int16_t{0};
                this->call(kActionButton, at(index == 3u ? 0x2B8u : 0x278u),
                           {word(kPrompts), word(0xBu), word(0x25u), word(index), word(kPromptFn), this->s(), word(0u)});
            }
        };
        template <class Env> using F2376D0 = PromptFn<Env, 0x2376D0u, 0x20FCu, 0x2104u>;
        template <class Env> using F237AB0 = PromptFn<Env, 0x237AB0u, 0x2118u, 0x2120u>;

        // ================================================================================================================
        // The one-motion states with a get-up in the middle (no counters): func_00236ED0, func_00237E90, func_00237F98,
        // func_002387B8, func_0023A138
        // ================================================================================================================

        // func_00236ED0: two motions in a row of the same kind (steps 0 / 1 and 2 / 3), each back to the neutral state
        template <class Env>
        struct F236ED0 : Act<Env, 0x30u>
        {
            using B = Act<Env, 0x30u>;
            using B::B;
            void run()
            {
                this->active(0x236EF8u);
                this->em().emFlags() = this->em().emFlags() | 0x20000;
                this->flash(3.0f);
                this->em().objFlags() = this->em().objFlags() | 0x10000;
                const uint32_t step = this->em().step();
                if (step == 0u || step == 2u)
                {
                    this->clear1864();
                    this->play(step == 0u ? 0x236F90u : 0x237014u, step == 0u ? 0x1BA0u : 0x1BA8u, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step <= 3u)
                {
                    if (this->moveMotion(step <= 1u ? 0x236FA4u : 0x237028u))
                        this->idle();
                    if (step <= 1u)
                        this->nullSpeeds(0x236FD0u, 0x236FDCu);
                    else
                        this->nullSpeeds(0x237054u, 0x237060u);
                }
            }
        };

        // func_00237E90: the same, one motion; a weapon the enemy holds is let go
        template <class Env>
        struct F237E90 : Act<Env, 0x30u>
        {
            using B = Act<Env, 0x30u>;
            using B::B;
            void run()
            {
                this->active(0x237EB8u);
                this->em().emFlags() = this->em().emFlags() | 0x20000;
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x237F20u, 0x1550u, 0u);
                    if (this->em().weapon366() != 0u)
                        this->call(0x1D0580u, 0x237F34u, {word(this->em().weapon366())}); // Obj1D00_SetState_6_A(weapon)
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    if (this->moveMotion(0x237F48u))
                        this->idle();
                    this->nullSpeeds(0x237F74u, 0x237F80u);
                }
            }
        };

        // func_00237F98: the enemy is put down by its height (pos.y -= (scale.y - 1) * 1.6), flag 0x10000 of emFlags while the motion plays
        template <class Env>
        struct F237F98 : Act<Env, 0x30u>
        {
            using B = Act<Env, 0x30u>;
            using B::B;
            void run()
            {
                this->active(0x237FC0u);
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x238018u, 0x146Cu, 0u);
                    const float drop = fmul(fsub(this->em().scale().y(), 1.0f), bitsToFloat(0x3FCCCCCDu));
                    const uint32_t y = this->em().pos() + 4u;
                    this->template mem<float>(y) = fsub(this->template mem<float>(y), drop);
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->em().emFlags() = this->em().emFlags() | 0x10000;
                    if (this->moveMotion(0x23806Cu))
                    {
                        this->em().emFlags() = this->em().emFlags() & static_cast<int32_t>(0xFFFEFFFFu);
                        this->setState(0, 0x6C, 0, 0);
                    }
                    this->nullSpeeds(0x2380ACu, 0x2380B8u);
                }
            }
        };

        // func_002387B8
        template <class Env>
        struct F2387B8 : Act<Env, 0x30u>
        {
            using B = Act<Env, 0x30u>;
            using B::B;
            void run()
            {
                this->active(0x2387E0u);
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x238838u, 0x36D0u, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    if (this->moveMotion(0x23884Cu))
                        this->idle();
                    this->nullSpeeds(0x238878u, 0x238884u);
                }
            }
        };

        // func_0023A138: three motions in a row (steps 0 / 1, 2 / 3, 4 / 5, each on to the next), then a last one (6 / 7)
        template <class Env>
        struct F23A138 : Act<Env, 0x30u>
        {
            using B = Act<Env, 0x30u>;
            using B::B;
            void run()
            {
                this->active(0x23A160u);
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u || step == 2u || step == 4u)
                {
                    this->clear1864();
                    this->play(0x23A214u, step == 0u ? 0x2C8Cu : step == 2u ? 0x2C94u : 0x2C9Cu, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step <= 5u)
                {
                    if (this->moveMotion(0x23A228u))
                        this->nextStep();
                    this->nullSpeeds(0x23A250u, 0x23A25Cu);
                    return;
                }
                if (step == 6u)
                {
                    this->clear1864();
                    this->play(0x23A294u, 0x2CA4u, 0u);
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step == 6u || step == 7u)
                {
                    if (this->moveMotion(0x23A2B0u))
                        this->idle();
                    this->nullSpeeds(0x23A2DCu, 0x23A2E8u);
                }
            }
        };

        // ================================================================================================================
        // The throws: func_00235DB8, func_00236190, func_002363E8, func_002367C0
        //   Gene holds the enemy and plays his side of it; the press counter (+0x568) and the pad decide whether he breaks free
        // ================================================================================================================

        // func_00235DB8 (the two enemies 0x250 / 0x251 use other records)
        template <class Env>
        struct F235DB8 : Act<Env, 0x40u>
        {
            using B = Act<Env, 0x40u>;
            using B::B;
            uint32_t records(uint32_t normal, uint32_t other) const
            {
                const int32_t emNo = this->em().emNo();
                return emNo < 0x252 && emNo >= 0x250 ? other : normal;
            }
            void run()
            {
                this->player(0x235DD4u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x235E54u, records(0xC68u, 0x1A64u), 0u);
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x235E60u), kLevelsF));
                    if (this->geneHp() < 2)
                        this->c568() = int16_t{0x3C};
                    this->c56E() = int16_t{0xF};
                    this->c56A() = int16_t{0x1E};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->active(0x235EECu);
                    this->follow();
                    this->flash(3.0f);
                    if (this->moveMotion(0x235F2Cu))
                        this->em().step() = uint8_t{2};
                    this->nullSpeeds(0x235F4Cu, 0x235F58u);
                    if (this->guardLoad(this->c56A(), 1, k56A) > 0) // [fr]
                    {
                        this->countDown(this->c56A()); // [fr]
                        this->poll(0x235F70u);
                        this->pressesWear();
                        if (this->c568() <= 0)
                        {
                            this->em().step() = uint8_t{4};
                            this->geneStep(4);
                        }
                    }
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x236024u, records(0xC70u, 0x1A6Cu), 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->active(0x236044u);
                    this->flash(3.0f);
                    if (this->moveMotion(0x236058u))
                        this->idle();
                    this->nullSpeeds(0x236084u, 0x236090u);
                    return;
                }
                if (step == 4u)
                {
                    this->clear1864();
                    this->play(0x2360ECu, records(0xC78u, 0x1A74u), 3u);
                    this->c568() = int16_t{0x1E};
                    this->nextStepInto(); // [fr]
                }
                if (step == 4u || step == 5u)
                {
                    if (this->c568() != 0)
                    {
                        this->countDown(this->c568()); // [fr]
                        this->active(0x236128u);
                        this->flash(3.0f);
                    }
                    if (this->moveMotion(0x236140u))
                    {
                        this->recover(0x236150u);
                        return;
                    }
                    this->nullSpeeds(0x236168u, 0x236174u);
                }
            }
        };

        // func_00236190: Gene holds the enemy until the mark 0x10, then (counter out) hands over to mode 1 phase 0x1D
        template <class Env>
        struct F236190 : Act<Env, 0x60u>
        {
            using B = Act<Env, 0x60u>;
            using B::B;
            void run()
            {
                this->player(0x2361BCu);
                this->active(0x2361D0u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x23621Cu, 0x518u, 0u);
                    static constexpr int32_t kPresses[5] = {0x5, 0xA, 0xF, 0xF, 0x14};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x236228u), kPresses));
                    this->c56A() = int16_t{4};
                    this->c56E() = int16_t{0xF};
                    this->c56C() = int16_t{1};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->follow();
                    this->pressesWear();
                    this->flash(3.0f);
                    if (this->moveMotion(0x236318u))
                    {
                        this->recover(0x236328u);
                        return;
                    }
                    this->nullSpeeds(0x236340u, 0x23634Cu);
                    if (this->seq(0x10u))
                    {
                        if (this->c568() <= 0)
                        {
                            this->setState(1, 0x1D, 0, static_cast<uint8_t>(this->em().stepArg() + 1u));
                            this->active(0x236394u);
                            this->call(kPlayerHold, 0x2363A4u, {word(this->gene), this->s(), word(0x1Du)});
                        }
                        this->poll(0x2363ACu);
                        this->c56C() = int16_t{0};
                    }
                    else if (this->c56C() != 0)
                        this->poll(0x2363C4u);
                }
            }
        };

        // the enemy's and Gene's step both to `step` (plain stores)
        template <class Env, uint32_t Frame>
        struct Throw : Act<Env, Frame>
        {
            using B = Act<Env, Frame>;
            using B::B;
            void go(uint8_t step) const
            {
                this->em().step() = step;
                this->geneStep(step);
            }
        };

        // func_002363E8: Gene presses the enemy down; the press counter decides how it ends (steps 4 / 5 or 6 / 7)
        template <class Env>
        struct F2363E8 : Throw<Env, 0x40u>
        {
            using B = Throw<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x236404u);
                this->active(0x23641Cu);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x236474u, 0x7E8u, 0u);
                    static constexpr int32_t kPresses[5] = {0x14, 0x1E, 0x28, 0x28, 0x32};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x236480u), kPresses));
                    this->c56A() = int16_t{4};
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->poll(0x2364ECu);
                    this->follow();
                    this->pressesWear();
                    this->flash(3.0f);
                    if (this->moveMotion(0x236570u))
                        this->nextStep();
                    this->nullSpeeds(0x23670Cu, 0x236718u);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x2365B8u, 0x7D8u, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->poll(0x2365CCu);
                    this->pressesWear();
                    this->flash(3.0f);
                    if (this->moveMotion(0x236624u))
                    {
                        if (this->c568() <= 0)
                            this->go(6);
                        this->c56A() -= 1;
                        if (this->c56A() <= 0)
                            this->go(6);
                        if (this->geneHp() <= 0)
                            this->go(4);
                    }
                    this->nullSpeeds(0x23670Cu, 0x236718u);
                    return;
                }
                if (step == 4u)
                {
                    this->clear1864();
                    this->play(0x2366C0u, this->geneHp() <= 0 ? 0x7F0u : 0x7E0u, 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 4u || step == 5u)
                {
                    this->flash(3.0f);
                    if (this->moveMotion(0x2366E0u))
                        this->idle();
                    this->nullSpeeds(0x23670Cu, 0x236718u);
                    return;
                }
                if (step == 6u)
                {
                    this->clear1864();
                    this->play(0x236750u, 0x7E0u, 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 6u || step == 7u)
                {
                    this->flash(3.0f);
                    if (this->moveMotion(0x236770u))
                    {
                        this->recover(0x236780u);
                        return;
                    }
                    this->nullSpeeds(0x236798u, 0x2367A4u);
                }
            }
        };

        // func_002367C0: like func_002363E8, with a hit of Gene's own at the end (steps 6 / 7: the enemy loses life, or dies)
        template <class Env>
        struct F2367C0 : Throw<Env, 0x50u>
        {
            using B = Throw<Env, 0x50u>;
            using B::B;
            void run()
            {
                this->player(0x2367E0u);
                this->active(0x2367F8u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x236850u, 0x100Cu, 0u);
                    static constexpr int32_t kPresses[5] = {0x14, 0x1E, 0x28, 0x28, 0x32};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x23685Cu), kPresses));
                    this->c56A() = int16_t{4};
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->addXyz(this->em().pos(), this->gene + kGeneMove);
                    this->flash(3.0f);
                    if (this->moveMotion(0x2368ECu))
                        this->em().step() = uint8_t{2};
                    this->nullSpeeds(0x23690Cu, 0x236918u);
                    this->poll(0x236920u);
                    this->pressesWear();
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x236998u, 0xFF4u, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->follow();
                    this->poll(0x2369D8u);
                    this->pressesWear();
                    this->flash(3.0f);
                    if (this->moveMotion(0x236A30u))
                    {
                        this->em().step() = uint8_t{4};
                        if (this->geneHp() > 0)
                            this->geneStep(4);
                        else
                        {
                            this->template geneField<uint8_t>(0x2F5u) = uint8_t{0};
                            this->template geneField<uint8_t>(0x2F4u) = uint8_t{2};
                            this->template geneField<uint8_t>(0x2F6u) = uint8_t{0};
                            this->template geneField<uint8_t>(0x2F7u) = uint8_t{0};
                        }
                    }
                    this->nullSpeeds(0x236A74u, 0x236A80u);
                    if (this->geneHp() > 0 && this->c568() <= 0)
                        this->go(6);
                    return;
                }
                if (step == 4u)
                {
                    this->clear1864();
                    this->play(0x236AD8u, 0x1004u, 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 4u || step == 5u)
                {
                    this->flash(3.0f);
                    if (this->moveMotion(0x236AF8u))
                        this->idle();
                    this->nullSpeeds(0x236B24u, 0x236B30u);
                    return;
                }
                if (step == 6u)
                {
                    this->clear1864();
                    this->play(0x236B68u, 0xFFCu, 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 6u || step == 7u)
                {
                    this->flash(3.0f);
                    if (this->moveMotion(0x236B88u))
                    {
                        int32_t hp = this->em().hp(); // read before the level call
                        const uint32_t level = this->level(0x236BA0u);
                        hp -= level == 4u ? 0x12 : level == 5u ? 0xF : 0x14;
                        if (hp <= 0)
                            hp = 0;
                        const int32_t max = this->em().hpMax();
                        this->em().hp() = static_cast<int16_t>(hp >= max ? max : hp);
                        if (hp <= 0)
                            this->setState(2, 1, 0, 0);
                        else
                            this->call(kRecoverHp, 0x236C20u, {this->s()});
                    }
                    this->nullSpeeds(0x236C34u, 0x236C40u);
                }
            }
        };

        // ================================================================================================================
        // The holds with a press counter that ends them: func_00237078, func_002373B0, func_002380D0, func_00238F10,
        // func_00239240. Step 1 follows Gene while the counter (+0x568, worn down by the pad every update after the wait +0x56A)
        // lasts; when the motion's mark 0x10 comes and it is out Gene moves on (step 2 / 3: the finish).
        // ================================================================================================================

        // func_00237078
        template <class Env>
        struct F237078 : Throw<Env, 0x40u>
        {
            using B = Throw<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x237094u);
                this->active(0x2370ACu);
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x237124u, 0x240Cu, 0u);
                    this->c56E() = int16_t{0x3C};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x237138u), kLevelsF));
                    if (this->geneHp() < 2)
                        this->c568() = int16_t{0x3C};
                    this->c56A() = int16_t{0x14};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->follow();
                    if (this->moveMotion(0x2371DCu))
                        this->idle();
                    this->nullSpeeds(0x237208u, 0x237214u);
                    if (this->guardLoad(this->c56A(), 1, k56A) != 0) // [fr]
                        this->countDown(this->c56A());                // [fr]
                    else
                    {
                        this->poll(0x237234u);
                        this->pressesWear();
                    }
                    if (this->seq(0x10u))
                    {
                        if (this->c568() <= 0)
                            this->go(2);
                        this->c56A() = int16_t{0x3E7};
                    }
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x2372DCu, 0x2420u, 0u);
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->follow();
                    if (this->moveMotion(0x237324u))
                        this->recover(0x237334u);
                    this->nullSpeeds(0x237348u, 0x237354u);
                    if (this->seq(1u))
                        this->hitAndSurvive(0x237384u, 0x14u);
                }
            }
        };

        // func_002373B0: the wait is longer (0x5A), a counter out of Gene's own life ends it; the finish hits for 0x32 and
        // sends the enemy to mode 1 phase 0x15
        template <class Env>
        struct F2373B0 : Throw<Env, 0x40u>
        {
            using B = Throw<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x2373CCu);
                this->active(0x2373E4u);
                this->flash(3.0f);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x23745Cu, 0x20D8u, 0u);
                    this->c56E() = int16_t{0x3C};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x237470u), kLevelsF));
                    if (this->geneHp() < 2)
                        this->c568() = int16_t{0x19};
                    this->c56A() = int16_t{0x5A};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->follow();
                    if (this->moveMotion(0x237514u))
                        this->idle();
                    this->nullSpeeds(0x237540u, 0x23754Cu);
                    if (this->geneHp() > 0)
                    {
                        if (this->guardLoad(this->c56A(), 1, k56A) != 0) // [fr]
                            this->countDown(this->c56A());                // [fr]
                        else
                        {
                            this->poll(0x237578u);
                            this->pressesWear();
                        }
                        if (this->seq(0x10u))
                        {
                            if (this->geneHp() > 0 && this->c568() <= 0)
                            {
                                this->geneStep(static_cast<uint8_t>(this->template geneField<uint8_t>(kGeneStep) + 1u));
                                this->nextStep();
                            }
                            this->c56A() = int16_t{0x3E7};
                        }
                    }
                    return;
                }
                if (step == 2u)
                    this->stepInto(3); // [fr]
                if (step == 2u || step == 3u)
                {
                    if (this->moveMotion(0x237614u))
                        this->idle();
                    this->nullSpeeds(0x237640u, 0x23764Cu);
                    if (this->seq(1u))
                    {
                        this->hitAndSurvive(0x23767Cu, 0x32u);
                        this->setState(1, 0x15, 0, 0);
                    }
                }
            }
        };

        // func_002380D0
        template <class Env>
        struct F2380D0 : Throw<Env, 0x40u>
        {
            using B = Throw<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x2380ECu);
                this->active(0x238104u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x238170u, 0x14A0u, 0u);
                    this->c56E() = int16_t{0xF};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x238184u), kLevelsF));
                    if (this->geneHp() < 2)
                        this->c568() = int16_t{0x19};
                    this->c56A() = int16_t{0};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->follow();
                    this->flash(3.0f);
                    if (this->moveMotion(0x238230u))
                        this->idle();
                    this->nullSpeeds(0x23825Cu, 0x238268u);
                    if (this->guardLoad(this->c56A(), 1, k56A) > 0) // [fr]
                        this->countDown(this->c56A());               // [fr]
                    else
                    {
                        this->poll(0x238288u);
                        this->pressesWear();
                    }
                    if (this->seq(0x10u))
                    {
                        if (this->c568() <= 0)
                            this->go(2);
                        this->c56A() = int16_t{0x3E7};
                    }
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x238330u, 0x14A8u, 0u);
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->follow();
                    this->flash(3.0f);
                    if (this->moveMotion(0x238384u))
                        this->recover(0x238394u);
                    this->nullSpeeds(0x2383A8u, 0x2383B4u);
                }
            }
        };

        // func_00238F10: no follow; the finish drops the effect flag and ends the enemy if it has < 2 life
        template <class Env>
        struct F238F10 : Throw<Env, 0x50u>
        {
            using B = Throw<Env, 0x50u>;
            using B::B;
            void run()
            {
                this->player(0x238F34u);
                this->active(0x238F4Cu);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x238FB4u, 0x39DCu, 0u);
                    this->c56E() = int16_t{0xF};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x238FC8u), kLevelsF));
                    this->c56A() = int16_t{0};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    if (this->moveMotion(0x239028u))
                        this->idle();
                    this->nullSpeeds(0x239054u, 0x239060u);
                    if (this->guardLoad(this->c56A(), 1, k56A) != 0) // [fr]
                        this->countDown(this->c56A());                // [fr]
                    else
                    {
                        this->poll(0x239080u);
                        this->pressesWear();
                    }
                    if (this->seq(0x10u))
                    {
                        if (this->c568() <= 0)
                            this->go(2);
                        this->c56A() = int16_t{0x3E7};
                    }
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x239128u, 0x39E4u, 0u);
                    this->em().emFlags2() = this->em().emFlags2() & 0xDFFFFFFFu;
                    this->call(kKillEffect, 0x23914Cu, {this->s(), word(1u), word(2u)});
                    this->c568() = int16_t{1};
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    if (this->moveMotion(0x23916Cu))
                    {
                        if (this->em().hp() < 2)
                        {
                            this->em().mode() = uint8_t{2};
                            this->em().hp() = int16_t{0};
                            this->setState(2, 0, 0, 0);
                            return;
                        }
                        this->recover(0x2391A4u);
                    }
                    this->nullSpeeds(0x2391B8u, 0x2391C4u);
                    if (this->seq(1u))
                    {
                        if (this->c568() != 0)
                        {
                            this->hitAndSurvive(0x239200u, 0x32u);
                            this->c568() = int16_t{0};
                        }
                    }
                    else
                        this->c568() = int16_t{1};
                }
            }
        };

        // func_00239240: the counter is out after the wait (+0x56A, 30 updates), then step 2 / 3: a hit of 10 with Gene as the attacker
        template <class Env>
        struct F239240 : Throw<Env, 0x50u>
        {
            using B = Throw<Env, 0x50u>;
            using B::B;
            void run()
            {
                this->player(0x239264u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x2392D0u, 0x3BD8u, 0u);
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x2392DCu), kLevelsF));
                    this->c56A() = int16_t{0x1E};
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->active(0x239354u);
                    this->follow();
                    this->flash(3.0f);
                    if (this->moveMotion(0x239394u))
                        this->idle();
                    this->nullSpeeds(0x2393C0u, 0x2393CCu);
                    if (this->guardLoad(this->c56A(), 1, k56A) > 0) // [fr]
                    {
                        this->countDown(this->c56A()); // [fr]
                        this->poll(0x2393E4u);
                        this->pressesWear();
                    }
                    else if (this->c568() <= 0)
                        this->go(2);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x239478u, 0x3BE0u, 3u);
                    this->em().timerA() = 1;
                    this->flash(15.0f);
                    this->c568() = int16_t{0x28};
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    if (this->c568() != 0)
                    {
                        this->countDown(this->c568()); // [fr]
                        this->active(0x2394C4u);
                    }
                    if (this->moveMotion(0x2394CCu))
                    {
                        this->recover(0x2394DCu);
                        return;
                    }
                    this->nullSpeeds(0x2394F4u, 0x239500u);
                    if (this->seq(1u) && this->em().timerA() != 0)
                        this->hitAndSurvive(0x23953Cu, 0xAu, this->gene, 1u);
                }
            }
        };

        // ================================================================================================================
        // The longer throws and holds: func_00238898, func_00238C50, func_002397C0
        // ================================================================================================================

        // func_00238898: like the throws, the press counter wears down in step 3 while Gene lives; step 5 only plays
        template <class Env>
        struct F238898 : Throw<Env, 0x40u>
        {
            using B = Throw<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x2388B4u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x238910u, 0x3224u, 0u);
                    static constexpr int32_t kPresses[5] = {0x1E, 0x23, 0x28, 0x28, 0x2D};
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x23891Cu), kPresses));
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->active(0x23898Cu);
                    this->follow();
                    this->flash(3.0f);
                    if (this->moveMotion(0x2389CCu))
                        this->em().step() = uint8_t{2};
                    this->nullSpeeds(0x238B70u, 0x238B7Cu);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x238A18u, 0x322Cu, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->active(0x238A38u);
                    this->flash(3.0f);
                    if (this->moveMotion(0x238A4Cu))
                        this->go(4);
                    this->nullSpeeds(0x238A70u, 0x238A7Cu);
                    if (this->geneHp() > 0)
                    {
                        this->poll(0x238A90u);
                        this->pressesWear();
                        if (this->c568() <= 0)
                            this->go(6);
                    }
                    return;
                }
                if (step == 4u)
                {
                    this->play(0x238B1Cu, 0x3234u, 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 4u || step == 5u)
                {
                    this->active(0x238B3Cu);
                    this->em().motionFlags() = static_cast<uint16_t>(this->em().motionFlags() | 8u);
                    this->flash(3.0f);
                    this->moveMotion(0x238B64u);
                    this->nullSpeeds(0x238B70u, 0x238B7Cu);
                    return;
                }
                if (step == 6u)
                {
                    this->play(0x238BB0u, 0x323Cu, 3u);
                    this->c568() = int16_t{0x1E};
                    this->nextStepInto(); // [fr]
                }
                if (step == 6u || step == 7u)
                {
                    if (this->c568() != 0)
                    {
                        this->countDown(this->c568()); // [fr]
                        this->active(0x238BECu);
                        this->flash(3.0f);
                    }
                    if (this->moveMotion(0x238C04u))
                    {
                        this->recover(0x238C14u);
                        return;
                    }
                    this->nullSpeeds(0x238C2Cu, 0x238C38u);
                }
            }
        };

        // func_00238C50: the second motion sets the enemy's idle timer by the level and ends in the neutral state below level 3
        template <class Env>
        struct F238C50 : Act<Env, 0x40u>
        {
            using B = Act<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x238C6Cu);
                this->active(0x238C84u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x238CF0u, 0x33CCu, 0u);
                    if (this->em().subA() != 0)
                        this->call(0x27DCE8u, 0x238D04u, {word(static_cast<uint32_t>(this->em().subA()))}); // Obj0000_Set_Bytes_2F4_2F5_2F6_2F7_27DCE8
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->flash(3.0f);
                    this->follow();
                    if (this->moveMotion(0x238D58u))
                        this->idle();
                    this->nullSpeeds(0x238D84u, 0x238D90u);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x238DC8u, 0x33D4u, 0u);
                    this->c56E() = int16_t{0xF};
                    this->flash(5.0f);
                    static constexpr float kIdle[5] = {180.0f, 150.0f, 120.0f, 120.0f, 90.0f};
                    const uint32_t i = this->level(0x238DE8u) - 1u;
                    this->em().idleTimer() = kIdle[i < 5u ? i : 0u];
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->follow();
                    if (this->moveMotion(0x238EA0u))
                    {
                        if (static_cast<int32_t>(this->level(0x238EB0u)) < 3)
                            this->idle();
                        else
                            this->recover(0x238ED8u);
                    }
                    this->nullSpeeds(0x238EECu, 0x238EF8u);
                }
            }
        };

        // func_002397C0: a throw (steps 0 .. 5), then a last blow of Gene's (6 / 7: a hit of 10 with Gene as the attacker)
        template <class Env>
        struct F2397C0 : Throw<Env, 0x40u>
        {
            using B = Throw<Env, 0x40u>;
            using B::B;
            void run()
            {
                this->player(0x2397DCu);
                this->active(0x2397F4u);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    this->play(0x23984Cu, 0x3C44u, 0u);
                    this->c568() = static_cast<int16_t>(byLevel(this->level(0x239858u), kLevelsF));
                    this->c56A() = int16_t{4};
                    this->c56E() = int16_t{0xF};
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->follow();
                    this->flash(3.0f);
                    if (this->moveMotion(0x2398FCu))
                        this->nextStep();
                    this->nullSpeeds(0x239A84u, 0x239A90u);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    this->play(0x239944u, 0x3C4Cu, 0u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->poll(0x239958u);
                    this->pressesWear();
                    this->flash(3.0f);
                    if (this->moveMotion(0x2399B0u))
                    {
                        if (this->c568() <= 0)
                            this->go(6);
                        this->c56A() -= 1;
                        if (this->c56A() <= 0)
                            this->go(4);
                        if (this->geneHp() <= 0)
                            this->go(4);
                    }
                    this->nullSpeeds(0x239A84u, 0x239A90u);
                    return;
                }
                if (step == 4u)
                {
                    this->clear1864();
                    this->play(0x239A38u, 0x3C54u, 3u);
                    this->nextStepInto(); // [fr]
                }
                if (step == 4u || step == 5u)
                {
                    this->flash(3.0f);
                    if (this->moveMotion(0x239A58u))
                        this->idle();
                    this->nullSpeeds(0x239A84u, 0x239A90u);
                    return;
                }
                if (step == 6u)
                {
                    this->play(0x239AC4u, 0x3C5Cu, 3u);
                    this->em().timerA() = 1;
                    this->flash(5.0f);
                    this->nextStepInto(); // [fr]
                }
                if (step == 6u || step == 7u)
                {
                    if (this->moveMotion(0x239AECu))
                        this->recover(0x239AFCu);
                    this->nullSpeeds(0x239B10u, 0x239B1Cu);
                    if (this->seq(1u) && this->em().timerA() != 0)
                    {
                        this->em().timerA() = 0;
                        this->hitAndSurvive(0x239B5Cu, 0xAu, this->gene, 1u);
                    }
                }
            }
        };

        // ================================================================================================================
        // func_002383D0: Gene is hit by the enemy (a charge): the enemy runs the motion at 2 or 3 times its speed while a press
        // counter (+0x568, a frame count) runs out; Gene's presses (+0x56A) decide who wins (+0x56C). Ends with func_00260B30.
        // ================================================================================================================
        template <class Env>
        struct F2383D0 : Act<Env, 0x60u>
        {
            using B = Act<Env, 0x60u>;
            using B::B;
            static constexpr uint32_t kFast = 0x4000000u; // emFlags2: the fast variant
            // the follow of Gene's move for the first 15 updates (timerA)
            void followTimer()
            {
                const uint32_t left = this->exactLoad(view::cEm00Layout::timerA); // [fr] km_fps60_em_cd_s0_5f0
                if (left == 0u)
                    return;
                this->em().timerA() = static_cast<int32_t>(left - 1u);
                this->addXyz(this->em().pos(), this->gene + kGeneMove);
            }
            // Mash Assistic: a held Circle at the count's own pace, for this read alone (km_mash_assist_count)
            uint32_t assisted()
            {
                if constexpr (Handler<Env>::kReal)
                    return mash_assist::pummelCountPress(this->env.ram);
                else
                    return 0u;
            }
            void run()
            {
                body();
                this->call(0x260B30u, 0x238794u, {this->s()}); // func_00260B30(self)
            }
            void body()
            {
                this->player(0x2383F4u);
                this->active(0x23840Cu);
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    const uint32_t blend = this->call(kBlendFrames, 0x238454u, {this->s()}) & 0xFFFFu;
                    this->play(0x23849Cu, this->em().stepArg() != 0u ? 0x2B24u : 0x2B40u, 0u, blend);
                    this->call(kMotionParams, 0x2384B8u, {this->s(), word(4u), word(0u), word(0x3Du), word(0xFFFFFFFFu), word(0u)});
                    this->c56A() = int16_t{0};
                    this->c56C() = int16_t{0};
                    this->c568() = int16_t{0x3C};
                    int32_t n = byLevel(this->level(0x2384D4u), kLevelsF);
                    if ((this->em().emFlags2() & kFast) != 0u)
                        n += 5;
                    if (n >= 0x24)
                        n = 0x23;
                    this->em().timerA() = 0xF;
                    this->c56E() = static_cast<int16_t>(n);
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    followTimer();
                    this->flash(5.0f);
                    if ((this->em().emFlags2() & kFast) != 0u)
                        this->call(kSetMotionStep, 0x2385ACu, {this->s()}, {fmul(this->em().speedRate(), 3.0f)});
                    else
                        this->call(kSetMotionStep, 0x2385C4u, {this->s()}, {fadd(this->em().speedRate(), this->em().speedRate())});
                    this->moveMotion(0x2385D4u);
                    this->nullSpeeds(0x2385E0u, 0x2385ECu);
                    this->countDown(this->c568()); // [fr] km_fps60_countdown_self
                    if (this->c568() <= 0)
                    {
                        this->em().step() = uint8_t{2};
                        this->geneStep(4);
                        if (this->c56A() >= this->c56E())
                            this->template geneField<int16_t>(k56C) = int16_t{1};
                        else
                            this->c56C() = int16_t{1};
                    }
                    else if (this->geneHp() > 0 && ((this->template mem<uint32_t>(kButtons) | assisted()) & 0xF0u) != 0u)
                    {
                        this->c56A() = static_cast<int16_t>(this->c56A() + 1);
                        if (this->c56A() == 5)
                        {
                            this->geneStep(2);
                            this->c568() = int16_t{0x3C};
                        }
                    }
                    return;
                }
                if (step == 2u)
                {
                    const uint32_t offset = this->em().stepArg() != 0u ? 0x2B2Cu : 0x2B48u;
                    const uint32_t a = this->record(offset), b = this->record(offset + 4u);
                    const uint32_t blend = this->call(kBlendFrames, 0x2386ACu, {this->s()}) & 0xFFFFu;
                    this->startMotion(0x2386CCu, a, b, 0u, 0.0f, blend);
                    this->call(kMotionParams, 0x2386E8u, {this->s(), word(0x3Cu), word(0u), word(0x41u), word(0xFFFFFFFFu), word(0u)});
                    this->em().timerA() = 0xF;
                    this->flash(2.0f);
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    followTimer();
                    if (this->c56C() != 0)
                        this->flash(5.0f);
                    if (this->moveMotion(0x238754u))
                        this->idle();
                    this->nullSpeeds(0x238780u, 0x23878Cu);
                }
            }
        };

        // ================================================================================================================
        // cEm00_stepChargePlayer: the enemy turns toward Gene (steps 0 / 1), runs at where he was (2 / 3: the run's vector is
        // fixed on entering, 5 time units long), a hit motion (4 / 5), then turns again and either holds Gene (mode 0 phase 100)
        // or recovers (6 / 7)
        // ================================================================================================================
        template <class Env>
        struct FChargePlayer : Act<Env, 0x60u>
        {
            using B = Act<Env, 0x60u>;
            using B::B;
            static constexpr uint32_t kRun = 0x580u, kRunStep = 0x590u; // the aim point, and the move a time unit
            void turnToPlayer(uint32_t ra)
            {
                this->turnTo(ra, this->template mem<uint32_t>(this->gene + kGenePos), bitsToFloat(0x3E490FDBu)); // pi / 16
            }
            uint32_t blend(uint32_t ra) { return this->call(kBlendFrames, ra, {this->s()}) & 0xFFFFu; }
            void run()
            {
                this->setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f); // sqc2 vf0
                const uint32_t step = this->em().step();
                if (step == 0u)
                {
                    this->clear1864();
                    const uint32_t b = blend(0x239BD4u);
                    this->play(0x239C00u, 0x1034u, 5u, b);
                    this->nextStepInto(); // [fr]
                }
                if (step <= 1u)
                {
                    this->player(0x239C14u);
                    turnToPlayer(0x239C34u);
                    if (this->moveMotion(0x239C3Cu))
                        this->nextStep();
                    this->nullSpeeds(0x239E38u, 0x239E44u);
                    return;
                }
                if (step == 2u)
                {
                    this->clear1864();
                    const uint32_t b = blend(0x239C5Cu);
                    this->play(0x239C88u, 0x103Cu, 3u, b);
                    this->em().timer() = 5.0f;
                    // va = (0, 0, -0.6): Gene's matrix turns it to the run's direction (his back), into the aim point
                    this->template local<float>(0u) = 0.0f;
                    this->template local<float>(4u) = 0.0f;
                    this->template local<float>(8u) = bitsToFloat(0xBF19999Au);
                    this->player(0x239CB0u);
                    this->call(kApplyMatrix, 0x239CC0u, {word(this->frame.sp), word(this->gene + kGeneMtx), word(this->frame.sp)});
                    for (uint32_t i = 0; i < 12u; i += 4u)
                        this->template field<uint32_t>(kRun + i) = static_cast<uint32_t>(this->template local<uint32_t>(i));
                    // the run's step: (aim - pos).xyz, y = 0, divided over the 5 time units
                    const __m128 d = PS2_VSUB(this->loadVec(this->self + kRun), this->loadVec(this->em().pos()));
                    this->storeVec(this->localAddress(0x20u), d);
                    for (uint32_t i = 0; i < 12u; i += 4u)
                        this->template field<uint32_t>(kRunStep + i) = static_cast<uint32_t>(this->template local<uint32_t>(0x20u + i));
                    this->template field<float>(kRunStep + 4u) = 0.0f;
                    const float k = FPU_DIV_S(1.0f, this->em().timer());
                    this->scaleXyz(this->self + kRunStep, k);
                    this->call(fn::kSetTgtTurn, 0x239D6Cu, {this->s(), word(this->self + kRun)}, {bitsToFloat(0x40490FDBu)});
                    this->nextStepInto(); // [fr]
                }
                if (step == 2u || step == 3u)
                {
                    this->active(0x239D8Cu);
                    this->moveMotion(0x239D94u);
                    const float rate = this->em().speedRate();
                    this->scaleXyz(this->self + kRunStep, rate, this->localAddress(0u));
                    this->addXyz(this->em().pos(), this->localAddress(0u));
                    const float left = fsub(this->em().timer(), this->em().speedRate());
                    this->em().timer() = left;
                    if (fle(left, 0.0f))
                        this->nextStep();
                    this->nullSpeeds(0x239E38u, 0x239E44u);
                    return;
                }
                if (step == 4u)
                {
                    this->clear1864();
                    const uint32_t b = blend(0x239E58u);
                    this->play(0x239E84u, 0x1044u, 3u, b);
                    this->nextStepInto(); // [fr]
                }
                if (step == 4u || step == 5u)
                {
                    this->active(0x239EA4u);
                    if (this->moveMotion(0x239EACu))
                        this->nextStep();
                    this->nullSpeeds(0x239ED4u, 0x239EE0u);
                    this->call(0x271148u, 0x239EE8u, {this->s()}); // func_00271148(self)
                    return;
                }
                if (step == 6u)
                {
                    this->clear1864();
                    const uint32_t b = blend(0x239EFCu);
                    this->play(0x239F28u, 0x104Cu, 3u, b);
                    this->nextStepInto(); // [fr]
                }
                if (step == 6u || step == 7u)
                {
                    this->active(0x239F48u);
                    this->player(0x239F50u);
                    turnToPlayer(0x239F70u);
                    if (this->moveMotion(0x239F78u))
                    {
                        if (this->call(0x270DB0u, 0x239F88u, {this->s()}) != 0u) // func_00270DB0(self)
                        {
                            this->player(0x239F98u);
                            this->setState(0, 100, 0, 0);
                            this->call(kPlayerHold, 0x239FBCu, {word(this->gene), this->s(), word(9u)});
                        }
                        else
                            this->recover(0x239FCCu);
                        return;
                    }
                    this->nullSpeeds(0x239FE4u, 0x239FF0u);
                    this->call(0x271148u, 0x239FF8u, {this->s()});
                }
            }
            // v.xyz = v.xyz * k (vmulx.xyz; w kept), stored at `to` (the vector itself when to is 0)
            void scaleXyz(uint32_t v, float k, uint32_t to = 0u)
            {
                const __m128 a = this->loadVec(v);
                const __m128 scaled = PS2_VBLEND(a, PS2_VMUL(a, _mm_set1_ps(k)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
                this->storeVec(to != 0u ? to : v, scaled);
            }
        };

        template <class Env, template <class> class Fn>
        bool act(Env &env, R5900Context *ctx)
        {
            Fn<Env> h(env, ctx);
            if (!h.begin())
                return false;
            h.run();
            return h.leave();
        }
        template <template <class> class Fn>
        void add(const char *name, uint32_t address, uint32_t size)
        {
            kamite::native::registerFunction(
                handlerNative(name, address, size, "em_acts", true, &guest::onFiber<&act<RealEnv, Fn>>, &act<ShadowEnv, Fn>));
        }
    }

    // Family "em_acts" (KAMITE_NATIVE_OFF=em_acts: the recompiled functions with their hooks).
    void registerActANatives()
    {
        add<F236C60>("func_00236C60", 0x236C60u, 0x138u);
        add<F236D98>("func_00236D98", 0x236D98u, 0x138u);
        add<F239570>("func_00239570", 0x239570u, 0x128u);
        add<F239698>("func_00239698", 0x239698u, 0x128u);
        add<F23A010>("func_0023A010", 0x23A010u, 0x128u);
        add<F2376D0>("func_002376D0", 0x2376D0u, 0x3E0u);
        add<F237AB0>("func_00237AB0", 0x237AB0u, 0x3E0u);
        add<F236ED0>("func_00236ED0", 0x236ED0u, 0x1A8u);
        add<F237E90>("func_00237E90", 0x237E90u, 0x108u);
        add<F237F98>("func_00237F98", 0x237F98u, 0x138u);
        add<F2387B8>("func_002387B8", 0x2387B8u, 0xE0u);
        add<F23A138>("func_0023A138", 0x23A138u, 0x1C8u);
        add<F235DB8>("func_00235DB8", 0x235DB8u, 0x3D8u);
        add<F236190>("func_00236190", 0x236190u, 0x258u);
        add<F2363E8>("func_002363E8", 0x2363E8u, 0x3D8u);
        add<F2367C0>("func_002367C0", 0x2367C0u, 0x4A0u);
        add<F237078>("func_00237078", 0x237078u, 0x338u);
        add<F2373B0>("func_002373B0", 0x2373B0u, 0x310u);
        add<F2380D0>("func_002380D0", 0x2380D0u, 0x300u);
        add<F238F10>("func_00238F10", 0x238F10u, 0x330u);
        add<F239240>("func_00239240", 0x239240u, 0x330u);
        add<F238898>("func_00238898", 0x238898u, 0x3B8u);
        add<F238C50>("func_00238C50", 0x238C50u, 0x2C0u);
        add<F2397C0>("func_002397C0", 0x2397C0u, 0x3C8u);
        add<F2383D0>("func_002383D0", 0x2383D0u, 0x3E8u);
        add<FChargePlayer>("cEm00_stepChargePlayer", 0x239B88u, 0x488u);
    }
}
