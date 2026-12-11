// The other props' breaks, native (Native 60 FPS, family "om_breaks"): twelve mode functions that are om_modes.cpp's break
// with a start of their own, and the crusher's press. The break's phases (src/cod/001881f0.c and the files named below):
//
//     start   effect, sound, damage units off or flashing, the pieces thrown (each class's helper), flags and item drop
//     wait    30 frames (45 and 150: the slide's, the crusher's)
//     fade    15 frames, tint.w = frames left / 15
//     end     the class's next mode
//
// and after the phase, every update, the pieces fly (cOmBreakDebris, include/godhand/objField.h).
//
// Frame-rate lines are marked [fr]; at 30 they are the decomp's lines. The pieces need none: cEmManage_GetSpeedRate is per update.

#include "kamite/game/handler.h"

#include <iterator>
#include <utility>

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names).
        constexpr uint32_t kSetEffectPos = 0x306838u;   // SetEffectPos(kind, id, 0, &pos, scale, -1)
        constexpr uint32_t kSetEffect = 0x306528u;      // SetEffect(kind, id, owner, param, -1, EFFECT_FOLLOW_OWNER)
        constexpr uint32_t kKillEffect = 0x306200u;     // KillEffect(self, 1, 2)
        constexpr uint32_t kSeCall = 0x2CBA48u;         // cSnd_SeCall_2CBA48(&D_005FEE00, bank, se, self, 0, part, 0, 0)
        constexpr uint32_t kSeStop = 0x2CBBA0u;         // cSnd_SeStop(&D_005FEE00, handle)
        constexpr uint32_t kCreateItem = 0x2923E8u;     // cEmManage_CreateItem(&D_005864F0, pos, 0xFFFF, 0)
        constexpr uint32_t kSpeedRate = 0x292F50u;      // cEmManage_GetSpeedRate(&D_005864F0)
        constexpr uint32_t kCollActive = 0x1FD668u;     // cDamageUnit_SetDamageCollActive(unit, 0)
        constexpr uint32_t kCollFlash = 0x1FD718u;      // cDamageUnit_SetDamageCollFlashActive(unit, 1, frames)
        constexpr uint32_t kBreakFlags = 0x1B7908u;     // SetField5B0Bit2ClearBit8_1B7908(self)
        constexpr uint32_t kPieceActive = 0x173900u;    // GetField_54_173900(piece)
        constexpr uint32_t kPieceOff = 0x16F640u;       // Obj0000_Set_Byte_54(piece, 0)
        constexpr uint32_t kAdjustThetaVec = 0x1F7DA0u; // Adjust_theta_vec(rot)
        constexpr uint32_t kMtxInitRotVec = 0x147728u;  // MtxInitRotVec(m, rot, 0)
        constexpr uint32_t kMtxSetPos = 0x147C40u;      // CopyVec3ToField30_147C40(m, pos)
        constexpr uint32_t kMtxGetPos = 0x147C60u;      // ForwardVec3At30_147C60(pos, m)
        constexpr uint32_t kMtxMulScale = 0x147BF8u;    // MtxMulScaleVec(m, m, scale)
        constexpr uint32_t kMtxCopy = 0x147528u;        // MtxCopy(dst, m)
        constexpr uint32_t kAtan2 = 0x1F8180u;          // capVu0Atan2(y, x)
        constexpr uint32_t kRand1_1 = 0x31D020u;        // fRand1_1()
        constexpr uint32_t kSubInitMove = 0x1C6898u;    // cOmSub_initMove1_pos(sub, self, 2, 7, &move, 0.2, 0.0)
        constexpr uint32_t kSubMove = 0x1C3F38u;        // cOmSub_move(sub): 0 = there
        constexpr uint32_t kSubReverse = 0x1C7CA0u;     // cOmSub_setReverse(sub, 1)
        constexpr uint32_t kPressHit = 0x1B7EE0u;       // func_001B7EE0(self, 2.3)

        constexpr uint32_t kSound = 0x5FEE00u;    // D_005FEE00
        constexpr uint32_t kEmManage = 0x5864F0u; // D_005864F0
        constexpr uint32_t kMinusOne = 0xFFFFFFFFu;

        constexpr uint32_t kKnock = 0x5C0u, kFlags2 = 0x5B8u; // cOmBase::knock, flags2
        constexpr uint32_t kTintW = 0x24Cu;                   // the fade
        constexpr uint32_t kSlideVel = 0x660u;                // cOmBreakSlide::slideVel
        constexpr uint32_t kTwinPartState = 0x62Cu;           // cOmTwinPart::state
        constexpr uint32_t kTimesBroken = 0xA92u;             // func_0019B580's: s8
        constexpr uint32_t kPressSub = 0x990u, kPressTimer = 0xAF0u, kPressNext = 0xAF2u, kPressHits = 0xAF3u, kPressRestY = 0xB08u; // the crusher
        // cOmBreakDebris
        constexpr uint32_t kPieceSize = 0x60u, kRot = 0x10u, kVel = 0x20u, kSpin = 0x30u, kScale = 0x40u, kMtx = 0x50u, kGravity = 0x58u;

        enum class Start : uint8_t
        {
            Flash,      // 1881F0
            Plain,      // 18AA60
            Slide,      // 18F858 (cOmBreakSlide)
            OwnPart,    // 1A57A8
            SecondPose, // 1AF870
            Blade,      // 1B4A18 (cOmPathBlade)
            Twin,       // 1B5EA0 (cOmTwin)
            Twice,      // 19B580: whole again after the first break
            Knocked,    // 1BFD28
            Virtual,    // 1C2DA0 (cOmBreakDyn)
            Eight,      // 1BE198 (cOmBreakEight)
            Crusher,    // 195068 cOmBreakable_stepBreak
        };
        struct Pieces
        {
            uint32_t first, end;    // parts first .. end - 1 (and below partNum); end 0: none
            uint32_t at;            // part `first`'s record (Virtual: the pointer to the records; `end` = its count's offset)
            uint32_t mtx;           // the matrix in the stack frame
            uint32_t ra, rateRa, thetaRa; // return addresses: GetField_54, GetSpeedRate, Adjust_theta_vec (the rest follow it)
        };
        struct Break
        {
            const char *name;
            uint32_t address, size, frame;
            Start start;
            uint32_t timer;  // its offset
            bool wide;       // an int (else a short)
            int32_t wait;    // frames
            uint8_t waitPhase; // then the fade's, the end's
            uint8_t nextMode;
            Pieces pieces;
        };

        template <class Env>
        struct Prop : Handler<Env> // PLANTS FROM HERE
        {
            using H = Handler<Env>;
            using H::obj, H::s, H::self, H::env, H::ctx, H::call;
            Prop(Env &e, R5900Context *c, uint32_t frameSize) : H(e, c, frameSize) {}

            // A virtual call through vtable slot `slot` (this + the slot's delta). Returns v0.
            uint32_t callVirtual(uint32_t slot, uint32_t ra)
            {
                const uint32_t entry = obj().vtable() + 8u * slot;
                const int32_t delta = this->template mem<int16_t>(entry);
                const uint32_t target = this->template mem<uint32_t>(entry + 4u);
                ee::setLow64(ctx, ee::a0, word(self + static_cast<uint32_t>(delta)).v);
                env.callGuest(ctx, target, kamite::native::Ra{ra}, true, 1, 0);
                return ee::u32(ctx, ee::v0);
            }
            uint32_t part(uint32_t i) const // children[i], 0 past partNum
            {
                return i < obj().partNum() ? static_cast<uint32_t>(this->template mem<uint32_t>(obj().children() + 4u * i)) : 0u;
            }
            void sound(uint32_t ra, uint32_t bank, uint32_t se, uint32_t from = 0u)
            {
                call(kSeCall, ra, {word(kSound), word(bank), word(se), s(), word(0u), word(from), word(0u), word(0u)});
            }
            void stopSound(uint32_t ra, uint32_t handle)
            {
                call(kSeStop, ra, {word(kSound), word(this->template field<uint32_t>(handle))});
                this->template field<uint32_t>(handle) = 0u;
            }
            void effect(uint32_t ra, uint32_t kind, uint32_t id)
            {
                call(kSetEffect, ra, {word(kind), word(id), s(), word(0u), word(kMinusOne), word(kMinusOne)});
            }
            void unitOff(uint32_t ra, uint32_t unit)
            {
                if (const uint32_t u = this->template field<uint32_t>(unit); u != 0u)
                    call(kCollActive, ra, {word(u), word(0u)});
            }
            void unitFlash(uint32_t ra, uint32_t unit, uint32_t frames)
            {
                if (const uint32_t u = this->template field<uint32_t>(unit); u != 0u)
                    call(kCollFlash, ra, {word(u), word(1u), word(frames)});
            }
            // The local vector at sp = getPos() (vtable slot 16), w = 1.
            void getPos(uint32_t ra)
            {
                const uint32_t p = callVirtual(16u, ra);
                for (uint32_t i = 0; i < 12u; i += 4u)
                    this->template local<uint32_t>(i) = static_cast<uint32_t>(this->template mem<uint32_t>(p + i));
                this->template local<float>(12u) = 1.0f;
            }
            void effectAtPos(uint32_t ra, uint32_t id) // ra: getPos's
            {
                getPos(ra);
                call(kSetEffectPos, ra + 0x40u, {word(0u), word(id), word(0u), word(this->localAddress(0u)), word(kMinusOne)}, {1.0f});
            }

            void phase(uint8_t mode, uint8_t p) const { this->setState(mode, p, 0, 0); }
            void phase(uint8_t p) const { phase(obj().mode(), p); }

            // timer - 1 once a 30 FPS frame [fr]; returns what is left. `zeroSteps`: a timer at 0 also steps on the frame's other
            // updates (km_fps60_om_cd_*, the fade's; the wait has km_fps60_countdown_self).
            int32_t countTimer(uint32_t offset, bool wide, bool zeroSteps) const
            {
                const uint32_t was = wide ? static_cast<uint32_t>(this->template field<uint32_t>(offset)) : static_cast<uint32_t>(this->template field<uint16_t>(offset));
                const bool hold = this->held() && !(zeroSteps && was == 0u); // [fr]
                const uint32_t left = hold ? was : was - 1u;
                setTimer(offset, wide, left);
                return wide ? static_cast<int32_t>(left) : static_cast<int16_t>(static_cast<uint16_t>(left));
            }
            void setTimer(uint32_t offset, bool wide, uint32_t v) const
            {
                if (wide)
                    this->template field<uint32_t>(offset) = v;
                else
                    this->template field<uint16_t>(offset) = static_cast<uint16_t>(v);
            }

            // ---- each class's start: false = it isn't the last break ----
            bool start(const Break &b)
            {
                switch (b.start)
                {
                case Start::Flash:
                    effectAtPos(0x188280u, 7u);
                    sound(0x1882E8u, 2u, 0u);
                    call(0x188798u, 0x1882F0u, {s()});
                    call(kBreakFlags, 0x1882F8u, {s()});
                    unitFlash(0x18830Cu, 0x608u, 1u);
                    break;
                case Start::Plain:
                    effectAtPos(0x18AAF0u, 7u);
                    sound(0x18AB58u, 2u, 0u);
                    call(0x18AFF8u, 0x18AB60u, {s()});
                    call(kBreakFlags, 0x18AB68u, {s()});
                    break;
                case Start::Slide:
                    effectAtPos(0x18F8D0u, 0x12u);
                    sound(0x18F938u, 0u, 2u);
                    call(0x18FE60u, 0x18F940u, {s()});
                    unitFlash(0x18F954u, 0x658u, 2u); // bodyHit
                    call(kBreakFlags, 0x18F95Cu, {s()});
                    break;
                case Start::OwnPart:
                    callVirtual(16u, 0x1A5838u); // getPos: not used
                    effect(0x1A5878u, 1u, 3u);
                    sound(0x1A58C0u, 2u, 0x95u, part(1u));
                    unitOff(0x1A58D4u, 0x620u);
                    call(0x1A5D68u, 0x1A58DCu, {s()});
                    call(kBreakFlags, 0x1A58E4u, {s()});
                    break;
                case Start::SecondPose:
                    effectAtPos(0x1AF900u, 0xCCu);
                    if (this->template field<uint32_t>(0xAF4u) != 0u)
                        stopSound(0x1AF954u, 0xAF4u);
                    sound(0x1AF97Cu, 2u, 0x56u);
                    call(0x1B0150u, 0x1AF984u, {s()}); // cGameObj_pickDropItem
                    call(0x1AFE10u, 0x1AF98Cu, {s()}); // SwitchToSecondPose
                    call(kBreakFlags, 0x1AF994u, {s()});
                    break;
                case Start::Blade:
                    unitOff(0x1B4AA0u, 0x650u); // hit0 .. hit2
                    unitOff(0x1B4AB4u, 0x654u);
                    unitOff(0x1B4AC8u, 0x658u);
                    stopSound(0x1B4AD8u, 0x648u); // se
                    call(0x1B4F48u, 0x1B4AE4u, {s()});
                    call(kBreakFlags, 0x1B4AECu, {s()});
                    break;
                case Start::Twin:
                    for (const uint32_t helper : {0x604u, 0x608u}) // partA, partB
                        if (const uint32_t p = this->template field<uint32_t>(helper); p != 0u)
                        {
                            this->template mem<uint32_t>(p + kTwinPartState) = this->template mem<uint32_t>(p + kTwinPartState) | 0x80000000u; // COMTWIN_PART_LIVE
                            this->template mem<uint32_t>(p + kFlags2) = this->template mem<uint32_t>(p + kFlags2) & ~1u;
                        }
                    effectAtPos(0x1B5F88u, 0x11u);
                    sound(0x1B5FF0u, 2u, 0x87u);
                    call(0x1B6458u, 0x1B5FF8u, {s()});
                    call(kBreakFlags, 0x1B6000u, {s()});
                    break;
                case Start::Twice:
                    effectAtPos(0x19B5ECu, 0xCCu);
                    sound(0x19B654u, 2u, 0u);
                    if (this->template field<int8_t>(kTimesBroken) == 0)
                    {
                        call(0x19BA08u, 0x19B66Cu, {s(), word(0u), word(2u)});
                        call(kCreateItem, 0x19B684u, {word(kEmManage), word(obj().pos()), word(0xFFFFu), word(0u)});
                        obj().hp() = static_cast<int16_t>(obj().hpMax());
                        this->template field<uint8_t>(kTimesBroken) = static_cast<uint8_t>(this->template field<uint8_t>(kTimesBroken) + 1u);
                        phase(0, 0);
                        return false;
                    }
                    call(0x19BA08u, 0x19B6B0u, {s(), word(1u), word(3u)});
                    call(kBreakFlags, 0x19B6B8u, {s()});
                    break;
                case Start::Knocked:
                    knockedEffect();
                    callVirtual(21u, 0x1BFE90u);
                    call(0x1BFF68u, 0x1BFE98u, {s()}); // DamageObj_disableDamage
                    call(kBreakFlags, 0x1BFEA0u, {s()});
                    break;
                case Start::Virtual:
                    callVirtual(22u, 0x1C2E24u);
                    callVirtual(24u, 0x1C2E38u);
                    call(0x1C3540u, 0x1C2E40u, {s()});
                    call(kBreakFlags, 0x1C2E48u, {s()});
                    unitFlash(0x1C2E5Cu, 0x604u, 4u); // bodyHit
                    break;
                case Start::Eight:
                    sound(0x1BE234u, 2u, 9u);
                    call(0x1BE740u, 0x1BE23Cu, {s()});
                    call(kBreakFlags, 0x1BE244u, {s()});
                    setTimer(b.timer, b.wide, static_cast<uint32_t>(b.wait)); // before the effect, as retail
                    effect(0x1BE26Cu, 0x241u, 1u);
                    fallInto(env, this->self, uint8_t{1}, true); // [fr] F1: runs on into the wait
                    phase(1);
                    return true;
                case Start::Crusher:
                    if (this->template field<uint32_t>(0xB20u) != 0u)
                        stopSound(0x1950F0u, 0xB20u);
                    this->setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f);
                    call(kMtxGetPos, 0x195128u, {word(this->localAddress(0u)), word(part(2u) + 0x80u)});
                    effect(0x195148u, 0x177u, 2u);
                    sound(0x19518Cu, 2u, 0x87u, part(2u));
                    call(kKillEffect, 0x19519Cu, {s(), word(1u), word(2u)});
                    call(kCreateItem, 0x1951B4u, {word(kEmManage), word(this->localAddress(0u)), word(0xFFFFu), word(0u)});
                    call(0x195620u, 0x1951BCu, {s()});
                    call(kBreakFlags, 0x1951C4u, {s()});
                    break;
                }
                setTimer(b.timer, b.wide, static_cast<uint32_t>(b.wait));
                if (b.start != Start::Slide)
                    fallInto(env, this->self, uint8_t{1}, true); // [fr] F1: runs on into the wait (a slide's phase 1 waits for the next update)
                phase(1);
                return true;
            }
            // func_001BFD28's effect: at the prop, turned to where the hit knocked it. A cEffectParam at sp + 0x10.
            void knockedEffect()
            {
                call(kAtan2, 0x1BFD88u, {}, {this->template field<float>(kKnock), this->template field<float>(kKnock + 8u)});
                const float angle = this->f0();
                getPos(0x1BFDA4u);
                constexpr uint32_t p = 0x10u;
                this->setLocalVec(p + 0x00u, 1.0f, 1.0f, 1.0f, 1.0f);  // color
                this->setLocalVec(p + 0x10u, 0.0f, angle, 0.0f, 1.0f); // the rotation (the decomp's unk10)
                for (uint32_t i = 0; i < 12u; i += 4u)                 // the position (unk20)
                    this->template local<uint32_t>(p + 0x20u + i) = static_cast<uint32_t>(this->template local<uint32_t>(i));
                this->template local<float>(p + 0x2Cu) = 1.0f;
                this->setLocalVec(p + 0x30u, 1.0f, 1.0f, 1.0f, 1.0f); // scale
                this->template local<float>(p + 0x40u) = 1.0f;        // size
                this->template local<uint32_t>(p + 0x44u) = 0u;
                this->template local<uint32_t>(p + 0x48u) = 0u;          // flags
                this->template local<uint32_t>(p + 0x4Cu) = 0xFF0000FFu; // unk4C = -1, unk4F = 0xFF
                this->template local<uint32_t>(p + 0x50u) = 0u;
                this->setLocalVec(p + 0x60u, 0.0f, 0.0f, 0.0f, 1.0f);
                this->template local<uint32_t>(p + 0x70u) = 0u; // unk70, unk72
                this->template local<uint8_t>(p + 0x74u) = uint8_t{0};
                this->template local<uint32_t>(p + 0x78u) = 0u;
                call(kSetEffect, 0x1BFE7Cu, {word(0u), word(0x1Cu), word(0u), word(this->localAddress(p)), word(kMinusOne), word(kMinusOne)});
            }

            // ---- the phases ----
            void wait(const Break &b)
            {
                if (countTimer(b.timer, b.wide, false) > 0) // [fr]
                    return;
                setTimer(b.timer, b.wide, 15u);
                phase(static_cast<uint8_t>(b.waitPhase + 1u));
            }
            void fade(const Break &b)
            {
                const bool crusher = b.start == Start::Crusher; // doesn't fade, only waits
                const int32_t left = countTimer(b.timer, b.wide, !crusher); // [fr]
                if (!crusher)
                    this->template field<float>(kTintW) = FPU_DIV_S(FPU_CVT_S_W(left), 15.0f);
                if (left <= 0)
                    phase(static_cast<uint8_t>(b.waitPhase + 2u));
            }
            // cOmBreakSlide's phase 5 (hit, not broken): it slides and slows down, then it is whole again. At 30 retail's lines:
            // pos += v, v *= 0.9 a frame. [fr] At k > 1 a decayed push (km_fps60_slide_push / km_fps60_root_t0_f0): v *= r =
            // 0.9^(1/k) an update, the move v / (1 + r + .. + r^(k - 1)), so every tick is on the 30 FPS path (it slid twice
            // as fast before: 0.87 m ahead after 5 frames; Dec 10, claude/suspicions-map.md).
            void slide(const Break &b)
            {
                if (rate::k() == 1u)
                {
                    this->addXyz(obj().pos(), self + kSlideVel);
                    this->storeVec(self + kSlideVel, scaleXyz(this->loadVec(self + kSlideVel), 0.9f));
                }
                else
                {
                    const float r = rate::root(0.9f), w = 1.0f / rate::geomSum(r);
                    const uint32_t pos = obj().pos();
                    alignas(16) float a[4], v[4];
                    _mm_store_ps(a, this->loadVec(pos));
                    _mm_store_ps(v, this->loadVec(self + kSlideVel));
                    for (int i = 0; i < 3; ++i)
                        a[i] += w * v[i];
                    this->storeVec(pos, _mm_load_ps(a));
                    this->storeVec(self + kSlideVel, scaleXyz(this->loadVec(self + kSlideVel), r));
                }
                if (countTimer(b.timer, b.wide, false) > 0) // [fr]
                    return;
                obj().hp() = static_cast<int16_t>(obj().hpMax());
                phase(0, 0);
            }

            // ---- the pieces ----
            static __m128 scaleXyz(__m128 v, float by) // w kept
            {
                return PS2_VBLEND(v, PS2_VMUL(v, _mm_set1_ps(by)), _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
            }
            void addScaled(uint32_t to, uint32_t v, float by) const // to.xyz += v.xyz x by
            {
                const __m128 a = this->loadVec(to), sum = PS2_VADD(a, scaleXyz(this->loadVec(v), by));
                this->storeVec(to, PS2_VBLEND(a, sum, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
            }
            void flyPiece(const Pieces &p, uint32_t piece)
            {
                if (call(kPieceActive, p.ra, {word(piece)}) != 1u)
                    return;
                call(kSpeedRate, p.rateRa, {word(kEmManage)});
                const float rate = this->f0();
                addScaled(piece, piece + kVel, rate);
                addScaled(piece + kRot, piece + kSpin, rate);
                const Arg mtx = word(this->localAddress(p.mtx));
                call(kAdjustThetaVec, p.thetaRa, {word(piece + kRot)});
                call(kMtxInitRotVec, p.thetaRa + 0x10u, {mtx, word(piece + kRot), word(0u)});
                call(kMtxSetPos, p.thetaRa + 0x1Cu, {mtx, word(piece)});
                call(kMtxMulScale, p.thetaRa + 0x2Cu, {mtx, mtx, word(piece + kScale)});
                call(kMtxCopy, p.thetaRa + 0x38u, {word(this->template mem<uint32_t>(piece + kMtx)), mtx});
                const auto velY = this->template mem<float>(piece + kVel + 4u);
                velY = fadd(velY, fmul(this->template mem<float>(piece + kGravity), rate));
                if (flt(velY, -1000.0f)) // fallen away
                    call(kPieceOff, p.thetaRa + 0x64u, {word(piece), word(0u)});
            }
            void flyPieces(const Pieces &p)
            {
                if (p.end == 0u || obj().partNum() == p.first)
                    return;
                for (uint32_t i = p.first;;)
                {
                    flyPiece(p, self + p.at + kPieceSize * (i - p.first));
                    ++i;
                    if (i >= p.end || obj().partNum() == i)
                        return;
                    backEdge(env);
                }
            }
            void flyCountedPieces(const Pieces &p) // cOmBreakDyn: debris (a pointer), debrisCount (s8)
            {
                for (int32_t i = 0; i < this->template field<int8_t>(p.end) && i < obj().partNum(); ++i)
                {
                    if (i != 0)
                        backEdge(env);
                    flyPiece(p, this->template field<uint32_t>(p.at) + kPieceSize * static_cast<uint32_t>(i));
                }
            }

            void run(const Break &b)
            {
                const uint32_t now = dispatchState(self, obj().phase()); // [fr] F1: 0xFF on a held update's tail
                const bool slides = b.start == Start::Slide;
                if (now == 0u)
                {
                    if (start(b) && !slides) // runs on into the wait
                        wait(b);
                }
                else if (slides && now == 1u)
                {
                    phase(2);
                }
                else if (slides && now == 5u)
                    slide(b);
                else if (now == b.waitPhase)
                    wait(b);
                else if (now == b.waitPhase + 1u)
                    fade(b);
                else if (now == b.waitPhase + 2u)
                {
                    phase(b.nextMode, 0);
                }
                if (b.start == Start::Virtual)
                    flyCountedPieces(b.pieces);
                else
                    flyPieces(b.pieces);
            }

            // ---- func_00194D10, the crusher's press (the same class as cOmBreakable_stepBreak) ----
            // step 0 / 1  the part shakes for 30 frames        step 3  it stays down for 60
            // step 2      it comes down (a hit while it moves)  step 4  it goes back up, then step 5: the phase at +0xAF2
            void pressStep(uint8_t step, uint8_t hits) const
            {
                this->template field<uint8_t>(kPressHits) = hits;
                obj().step() = step;
                obj().stepArg() = uint8_t{0};
            }
            view::Field<Env, float> partY(uint32_t p) const { return this->template mem<float>(this->template mem<uint32_t>(p + 0xD0u) + 4u); } // anchor->y
            void shake()
            {
                const auto restY = this->template field<float>(kPressRestY);
                if (const uint32_t p = part(2u); p != 0u)
                {
                    call(kRand1_1, 0x194E10u, {}); // every update: no frame-rate rule
                    const float by = fmul(this->f0(), 0.05f);
                    partY(p) = fadd(restY, by);
                }
                if (countTimer(kPressTimer, false, false) >= 0) // [fr]
                    return;
                partY(part(2u)) = static_cast<float>(restY);
                call(kCollFlash, 0x194E84u, {word(this->template field<uint32_t>(0x608u)), word(1u), word(7u)});
                this->setLocalVec(0x10u, 0.0f, -2.2699999f, 0.0f, 1.0f);
                call(kSubInitMove, 0x194ED4u, {word(self + kPressSub), s(), word(2u), word(7u), word(this->localAddress(0x10u))}, {0.2f, 0.0f});
                pressStep(2, 1);
            }
            void press()
            {
                const auto hits = this->template field<uint8_t>(kPressHits);
                switch (dispatchState(self, obj().step())) // [fr] F1: 0xFF on a held update's tail
                {
                case 0:
                    if (const uint32_t p = part(2u); p != 0u)
                        this->template field<float>(kPressRestY) = static_cast<float>(partY(p));
                    setTimer(kPressTimer, false, 30u);
                    fallInto(env, self, uint8_t{1}, false); // [fr] F1: runs on into step 1
                    pressStep(1, 0);
                    [[fallthrough]];
                case 1:
                    shake();
                    break;
                case 2:
                    if (call(kSubMove, 0x194EF0u, {word(self + kPressSub)}) != 0u)
                        break;
                    effect(0x194F18u, 0x177u, 1u);
                    sound(0x194F60u, 2u, 0xB6u, part(1u));
                    setTimer(kPressTimer, false, 60u);
                    pressStep(3, hits);
                    break;
                case 3:
                    if (countTimer(kPressTimer, false, false) >= 0) // [fr]
                        break;
                    this->template field<float>(kPressSub + 0x30u) = 30.0f;
                    call(kSubReverse, 0x194FA4u, {word(self + kPressSub), word(1u)});
                    sound(0x194FECu, 2u, 0xB7u, part(1u));
                    pressStep(4, hits);
                    break;
                case 4:
                    if (call(kSubMove, 0x195004u, {word(self + kPressSub)}) == 0u)
                        pressStep(5, 0);
                    break;
                case 5:
                    phase(this->template field<uint8_t>(kPressNext));
                    break;
                default:
                    break;
                }
                if (hits == 1u)
                    call(kPressHit, 0x195050u, {s()}, {2.3f});
            }
        };

        // The twelve breaks: the class's numbers, its pieces, where its code is.
        constexpr Break kBreaks[] = {
            {"func_001881F0", 0x1881F0u, 0x338u, 0x120u, Start::Flash, 0x600u, false, 30, 1, 3, {0u, 6u, 0x610u, 0x30u, 0x1883D0u, 0x1883E8u, 0x18845Cu}},
            {"func_0018AA60", 0x18AA60u, 0x328u, 0x120u, Start::Plain, 0x604u, false, 30, 1, 3, {0u, 8u, 0x610u, 0x30u, 0x18AC30u, 0x18AC48u, 0x18ACBCu}},
            {"func_0018F858", 0x18F858u, 0x398u, 0x120u, Start::Slide, 0x650u, false, 45, 2, 3, {1u, 7u, 0x6E0u, 0x30u, 0x18FA98u, 0x18FAB0u, 0x18FB24u}},
            {"func_001A57A8", 0x1A57A8u, 0x360u, 0x130u, Start::OwnPart, 0x628u, false, 30, 1, 2, {1u, 7u, 0x690u, 0x40u, 0x1A59B0u, 0x1A59C8u, 0x1A5A3Cu}},
            {"func_001AF870", 0x1AF870u, 0x340u, 0x120u, Start::SecondPose, 0x608u, false, 30, 1, 2, {2u, 9u, 0x6E0u, 0x30u, 0x1AFA58u, 0x1AFA70u, 0x1AFAE4u}},
            {"func_001B4A18", 0x1B4A18u, 0x2F0u, 0x110u, Start::Blade, 0x960u, false, 30, 1, 4, {1u, 8u, 0x6C0u, 0x20u, 0x1B4BB8u, 0x1B4BCCu, 0x1B4C40u}},
            {"func_001B5EA0", 0x1B5EA0u, 0x378u, 0x120u, Start::Twin, 0x850u, true, 30, 1, 2, {1u, 6u, 0x670u, 0x30u, 0x1B60C0u, 0x1B60D8u, 0x1B614Cu}},
            {"func_0019B580", 0x19B580u, 0x1E0u, 0x40u, Start::Twice, 0xA90u, false, 30, 1, 3, {0u, 0u, 0u, 0u, 0u, 0u, 0u}},
            {"func_001BFD28", 0x1BFD28u, 0x220u, 0xD0u, Start::Knocked, 0x604u, false, 30, 1, 3, {0u, 0u, 0u, 0u, 0u, 0u, 0u}},
            {"func_001C2DA0", 0x1C2DA0u, 0x2D0u, 0x100u, Start::Virtual, 0x60Eu, false, 30, 1, 3, {0u, 0x60Cu, 0x608u, 0x20u, 0x1C2F24u, 0x1C2F34u, 0x1C2FB4u}},
            {"func_001BE198", 0x1BE198u, 0x2E0u, 0x110u, Start::Eight, 0x900u, true, 30, 1, 3, {1u, 8u, 0x660u, 0x20u, 0x1BE328u, 0x1BE33Cu, 0x1BE3B0u}},
            {"cOmBreakable_stepBreak", 0x195068u, 0x360u, 0x130u, Start::Crusher, 0xAF0u, false, 150, 1, 0, {3u, 9u, 0x750u, 0x40u, 0x195270u, 0x195288u, 0x1952FCu}},
        };
        constexpr uint32_t kObjectSize = 0xB24u; // the largest class's last field here

        template <class Env, int I>
        bool breakMode(Env &env, R5900Context *ctx)
        {
            Prop<Env> h(env, ctx, kBreaks[I].frame);
            if (!h.enter(kObjectSize, kBreaks[I].frame))
                return false;
            h.run(kBreaks[I]);
            return h.leave();
        }
        template <class Env>
        bool crusherPress(Env &env, R5900Context *ctx)
        {
            Prop<Env> h(env, ctx, 0x50u);
            if (!h.enter(kObjectSize, 0x50u))
                return false;
            h.press();
            return h.leave();
        }

        template <int I>
        void add()
        {
            kamite::native::registerFunction(handlerNative(kBreaks[I].name, kBreaks[I].address, kBreaks[I].size, "om_breaks", true,
                                                           &guest::onFiber<&breakMode<RealEnv, I>>, &breakMode<ShadowEnv, I>));
        }
        template <int... I>
        void addAll(std::integer_sequence<int, I...>)
        {
            (add<I>(), ...);
        }
    }

    // Family "om_breaks" (KAMITE_NATIVE_OM_BREAKS=0 / KAMITE_NATIVE_OFF=om_breaks: the recompiled functions with their hooks).
    void registerOmBreakNatives()
    {
        addAll(std::make_integer_sequence<int, static_cast<int>(std::size(kBreaks))>{});
        kamite::native::registerFunction(handlerNative("func_00194D10", 0x194D10u, 0x358u, "om_breaks", true, &guest::onFiber<&crusherPress<RealEnv>>,
                                                       &crusherPress<ShadowEnv>));
    }
}
