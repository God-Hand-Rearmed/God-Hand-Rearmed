// The big props that break into pieces, native (Native 60 FPS, family "om_big_breaks"): the break modes (mode 2) of ten
// map objects that throw their parts as debris (decomp: include/godhand/cOmBreak.h). Eight are one template in the decomp
// (src/cod/001969d8.cc and its twins), so they are one here (Class, kClasses):
//
//     break     phase 0: the hit part breaks; nothing marked broken -> back to mode 0. Else the parts still whole and the
//               core are thrown as debris, effect, sound
//     (bounce)  cOmBreakColl only: until the core drops below where the object stood, where it bounces once
//     fall      a wait, 10 - 33 frames
//     shatter   the parts still whole and the core break
//     rest      25 frames, then the body's damage volume is off
//     fade      15 frames, then (done) mode 3
//
// cOm07 (func_00189818) has two sides instead of a list of parts, cOmPartsBox (func_001BC748) is om_modes.cpp's break with
// its debris by pointer; those two also move their debris here.
//
// Frame-rate lines are marked [fr]: the timers step once a 30 FPS frame (kamite/game/handler.h). At 30 they are the decomp's
// lines. The debris' steps need no rule: they scale with cEmManage's speed rate.

#include "kamite/game/handler.h"

#include <iterator>
#include <utility>

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::Ra;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names).
        constexpr uint32_t kSetEffect = 0x306528u;         // SetEffect(kind, id, owner, param, -1, -1)
        constexpr uint32_t kSetEffectPos = 0x306838u;      // SetEffectPos(kind, id, 0, pos, f12 scale, -1)
        constexpr uint32_t kSeCall = 0x2CBA48u;            // cSnd_SeCall_2CBA48(&D_005FEE00, bank, se, self, 0, 0, 0, 0)
        constexpr uint32_t kBreakFlags = 0x1B7908u;        // SetField5B0Bit2ClearBit8_1B7908(self)
        constexpr uint32_t kReleaseColl = 0x12EC58u;       // func_0012EC58(&D_005CAE50, handle): the stage collision
        constexpr uint32_t kIrand = 0x31CFE0u;             // irand()
        constexpr uint32_t kRand11 = 0x31D020u;            // fRand1_1(): -1 .. 1
        constexpr uint32_t kSetDebrisActive = 0x16F640u;   // Obj0000_Set_Byte_54(rec, on)
        constexpr uint32_t kSetDebrisMtx = 0x173998u;      // Obj0000_Set_Field_50_173998(rec, mtx)
        constexpr uint32_t kMtxPos = 0x147C60u;            // ForwardVec3At30_147C60(out, mtx)
        constexpr uint32_t kMtxRot = 0x147C88u;            // func_00147C88(out, mtx, 0): the Euler angles
        constexpr uint32_t kSetDebrisVel = 0x173908u;      // CopyVec3ToField20_173908(rec, vel)
        constexpr uint32_t kSetDebrisSpin = 0x173938u;     // CopyVec3ToField30_173938(rec, spin)
        constexpr uint32_t kSetDebrisScale = 0x173968u;    // CopyVec3ToField40_173968(rec, scale)
        constexpr uint32_t kSetDamageActive = 0x1FD668u;   // cDamageUnit_SetDamageCollActive(unit, on)
        constexpr uint32_t kReleaseDamage = 0x1FE148u;     // cDamageManage_ReleaseDamageGive(&D_00574380, unit)
        constexpr uint32_t kMtxMultiply = 0x147548u;       // MtxMultiply(dst, a, b)
        constexpr uint32_t kGetDebrisActive = 0x173900u;   // GetField_54_173900(rec)
        constexpr uint32_t kSpeedRate = 0x292F50u;         // cEmManage_GetSpeedRate(&D_005864F0)
        constexpr uint32_t kAdjustThetaVec = 0x1F7DA0u;    // Adjust_theta_vec(rot)
        constexpr uint32_t kMtxInitRotVec = 0x147728u;     // MtxInitRotVec(mtx, rot, 0)
        constexpr uint32_t kSetMtxPos = 0x147C40u;         // CopyVec3ToField30_147C40(mtx, pos)
        constexpr uint32_t kMtxMulScaleVec = 0x147BF8u;    // MtxMulScaleVec(mtx, mtx, scale)
        constexpr uint32_t kMtxCopy = 0x147528u;           // MtxCopy(dst, mtx)
        constexpr uint32_t kBreakSide = 0x18A3E8u;         // func_0018A3E8(self, side, group): cOm07's
        constexpr uint32_t kMarkSide = 0x18A3B8u;          // func_0018A3B8(self, side)
        constexpr uint32_t kPlaceParts = 0x1BCD70u;        // cOmPartsBox_placeParts(self)

        constexpr uint32_t kSoundManager = 0x5FEE00u, kStageColl = 0x5CAE50u, kEmManage = 0x5864F0u, kDamageManage = 0x574380u;
        constexpr uint32_t kMinus1 = 0xFFFFFFFFu;

        // The objects' fields (cOmBase, then the same in every class but cOmPartsBox).
        constexpr uint32_t kFlags2 = 0x5B8u, kKnock = 0x5C0u, kFxId = 0x5ECu, kFxKind = 0x5F0u;
        constexpr uint32_t kTintW = 0x24Cu;        // the fade
        constexpr uint32_t kBreakColl = 0xDA8u;    // cOmBreakColl: the stage collision's handle
        constexpr uint32_t kFloorY = 0xD9Cu;       // cOmBreakColl
        constexpr uint32_t kBrokenNum = 0xD94u;    // cOmPartBreak
        constexpr uint32_t kHitNew = 0xD9Fu;       // cOmPartBreak: 1 while the part the hit landed on breaks

        // cOmBreakDebris, 0x60 bytes
        constexpr uint32_t kDebrisSize = 0x60u;
        constexpr uint32_t kRot = 0x10u, kVel = 0x20u, kSpin = 0x30u, kScale = 0x40u, kMtx = 0x50u, kGravity = 0x58u;
        // cParts: its world matrix, its flags
        constexpr uint32_t kPartMtx = 0x80u, kPartFlags = 0x154u;
        constexpr uint32_t kNoLocalNoParent = 0x18u; // CPARTS_NO_LOCAL | CPARTS_NO_PARENT

        // Where one inlined debris_launch lies: its first return address, its last one (the scale's), the scale's stack slot.
        struct Launch
        {
            uint32_t ra, scaleRa, scaleAt;
        };

        enum class Kind : uint8_t
        {
            Plain,
            Coll,   // cOmBreakColl: stage collision, its own first effect and sound, the bounce
            HitFx,  // cOmBreakPart20: an effect and the sound at the hit part
            Gimmick // cOmPartBreak: its whole parts aren't thrown, no body volume
        };

        template <class Env>
        struct Pieces : Handler<Env> // PLANTS FROM HERE
        {
            using H = Handler<Env>;
            using H::obj, H::s, H::self, H::env, H::ctx, H::call;
            uint32_t debris, timerAt;

            Pieces(Env &e, R5900Context *c, uint32_t frameSize, uint32_t debrisAt, uint32_t timer) : H(e, c, frameSize), debris(debrisAt), timerAt(timer) {}

            view::Field<Env, int16_t> timer() const { return this->template field<int16_t>(timerAt); }
            void phase(uint32_t n) { this->setState(obj().mode(), static_cast<uint8_t>(n), 0, 0); }
            void sound(uint32_t se, uint32_t ra)
            {
                call(kSeCall, ra, {word(kSoundManager), word(2u), word(se), s(), word(0u), word(0u), word(0u), word(0u)});
            }
            uint32_t child(uint32_t i) // childAtRange
            {
                return i < obj().partNum() ? static_cast<uint32_t>(this->template mem<uint32_t>(obj().children() + 4u * i)) : 0u;
            }
            uint32_t virtualPos(uint32_t ra) // vtable slot 16, VT_LOCKON_POS
            {
                const uint32_t slot = obj().vtable() + 0x80u;
                const int32_t delta = this->template mem<int16_t>(slot);
                const uint32_t target = this->template mem<uint32_t>(slot + 4u);
                ee::setLow64(ctx, ee::a0, word(self + static_cast<uint32_t>(delta)).v);
                env.callGuest(ctx, target, Ra{ra}, true, 1, 0);
                return ee::u32(ctx, ee::v0);
            }
            void releaseColl(uint32_t offset, uint32_t ra)
            {
                const auto coll = this->template field<uint32_t>(offset);
                if (coll != 0u)
                {
                    call(kReleaseColl, ra, {word(kStageColl), word(coll)});
                    coll = 0u;
                }
            }
            // The launch's vel (sp + 0): none; its spin: up to 0.01 each way.
            void launchVecs(uint32_t spinAt, const uint32_t (&ra)[3])
            {
                this->setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f);
                this->setLocalVec(spinAt, 0.0f, 0.0f, 0.0f, 1.0f);
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    call(kRand11, ra[i], {});
                    const auto v = this->template local<float>(spinAt + 4u * i);
                    v = fadd(v, fmul(this->f0(), 0.01f));
                }
            }
            // Part i leaves the model and flies as its debris record (debris_launch).
            void launch(uint32_t i, const Launch &l, uint32_t spinAt, float gravity)
            {
                const uint32_t part = child(i), mtx = part + kPartMtx, rec = self + debris + kDebrisSize * i;
                const auto flags = this->template mem<uint32_t>(part + kPartFlags);
                flags = flags | kNoLocalNoParent;
                call(kSetDebrisActive, l.ra, {word(rec), word(1u)});
                call(kSetDebrisMtx, l.ra + 0xCu, {word(rec), word(mtx)});
                call(kMtxPos, l.ra + 0x18u, {word(rec), word(mtx)});
                call(kMtxRot, l.ra + 0x28u, {word(rec + kRot), word(mtx), word(0u)});
                call(kSetDebrisVel, l.ra + 0x34u, {word(rec), word(this->localAddress(0u))});
                call(kSetDebrisSpin, l.ra + 0x40u, {word(rec), word(this->localAddress(spinAt))});
                this->setLocalVec(l.scaleAt, 1.0f, 1.0f, 1.0f, 1.0f);
                call(kSetDebrisScale, l.scaleRa, {word(rec), word(this->localAddress(l.scaleAt))});
                this->template mem<float>(rec + kGravity) = gravity;
            }
            void effectAtOrigin(uint32_t ra) // the class's effect, if it has one: its place is (0, 0, 0)
            {
                const uint32_t id = this->template field<uint32_t>(kFxId);
                if (id == 0u)
                    return;
                this->setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f);
                call(kSetEffectPos, ra, {word(this->template field<uint32_t>(kFxKind)), word(id), word(0u), word(this->localAddress(0u)), word(kMinus1)}, {1.0f});
            }
            void knockUp()
            {
                this->template field<float>(kKnock) = 0.0f;
                this->template field<float>(kKnock + 4u) = 12.0f;
                this->template field<float>(kKnock + 8u) = 0.0f;
            }
            void bodyActive(uint32_t offset, uint32_t on, uint32_t ra)
            {
                const uint32_t unit = this->template field<uint32_t>(offset);
                if (unit != 0u)
                    call(kSetDamageActive, ra, {word(unit), word(on)});
            }
            bool timeUp()
            {
                this->countDown(timer()); // [fr]
                return timer() <= 0;
            }
            void fade(uint32_t next)
            {
                // [fr] once a 30 FPS frame, but a 0 always steps (km_fps60_om_cd_s2_*: countdownLoadAny)
                const int16_t was = timer(), now = static_cast<int16_t>(this->held() && was != 0 ? was : was - 1);
                timer() = now;
                this->template field<float>(kTintW) = FPU_DIV_S(FPU_CVT_S_W(static_cast<int32_t>(now)), 15.0f);
                if (now <= 0)
                    phase(next);
            }
            // debris_update: one flying record moves by its velocity and spin x the speed rate. `mtx`: a stack slot;
            // ra: the first two calls' return addresses, then Adjust_theta_vec's.
            void fly(uint32_t rec, uint32_t mtxAt, const uint32_t (&ra)[3])
            {
                if (call(kGetDebrisActive, ra[0], {word(rec)}) != 1u)
                    return;
                call(kSpeedRate, ra[1], {word(kEmManage)});
                const float rate = this->f0();
                for (const uint32_t v : {0u, kRot}) // pos += vel x rate, rot += spin x rate (w kept)
                {
                    const __m128 at = this->loadVec(rec + v);
                    const __m128 to = PS2_VADD(at, PS2_VMUL(this->loadVec(rec + v + kVel), _mm_set1_ps(rate)));
                    this->storeVec(rec + v, PS2_VBLEND(at, to, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
                }
                const uint32_t mtx = this->localAddress(mtxAt);
                call(kAdjustThetaVec, ra[2], {word(rec + kRot)});
                call(kMtxInitRotVec, ra[2] + 0x10u, {word(mtx), word(rec + kRot), word(0u)});
                call(kSetMtxPos, ra[2] + 0x1Cu, {word(mtx), word(rec)});
                call(kMtxMulScaleVec, ra[2] + 0x2Cu, {word(mtx), word(mtx), word(rec + kScale)});
                call(kMtxCopy, ra[2] + 0x38u, {word(this->template mem<uint32_t>(rec + kMtx)), word(mtx)});
                const auto velY = this->template mem<float>(rec + kVel + 4u);
                velY = fadd(velY, fmul(this->template mem<float>(rec + kGravity), rate));
                if (flt(velY, -1000.0f))
                    call(kSetDebrisActive, ra[2] + 0x64u, {word(rec), word(0u)});
            }
        };

        // ---- the eight of one template -----------------------------------------------------------------------------
        // A class with n parts has 2 n + 2 part groups (cOmPartGroup: first part, count): 0 .. n - 1 its parts, n the core,
        // n + 1 .. 2 n the pieces its parts break into, 2 n + 1 the core's.
        struct Class
        {
            const char *name;
            uint32_t address, size, frame, objectSize;
            Kind kind;
            uint32_t parts, groups;                 // how many, the cOmPartGroup table
            uint32_t broken, timer, lastPart, body; // fields: the bitset (from the top bit), short, signed char, cDamageUnit *
            uint32_t debris;
            bool ownGroups;          // a whole part is thrown by its own group (else by the core's pieces: first + its number)
            bool plainEffect;        // the break's effect through SetEffect, with no place
            int16_t fall;            // the fall's frames
            float coreGravity;
            uint32_t breakPart, mark; // breakPart(self, layer, group); mark(self, part) sets the part's broken bit
            uint32_t spinAt;          // the spin's stack slot
            // the original's return addresses
            uint32_t hitSoundRa, hitRa[4], markRa, flagsRa, randRa[3];
            Launch whole, core;
            uint32_t effectRa, soundRa, bodyOnRa, againRa[4], multiplyRa, coreRa, bodyOffRa;
        };

        template <class Env>
        struct BigBreak : Pieces<Env>
        {
            using P = Pieces<Env>;
            using P::obj, P::s, P::self, P::env, P::call, P::child, P::timer, P::phase;
            const Class &c;

            BigBreak(Env &e, R5900Context *x, const Class &k) : P(e, x, k.frame, k.debris, k.timer), c(k) {}

            uint32_t first(uint32_t group) { return this->template mem<uint8_t>(c.groups + 2u * group); }
            uint32_t count(uint32_t group) { return this->template mem<uint8_t>(c.groups + 2u * group + 1u); }
            bool broken(uint32_t i) { return (this->template field<uint32_t>(c.broken) & (0x80000000u >> i)) != 0u; }
            int32_t lastPart() { return this->template field<int8_t>(c.lastPart); }
            void breakPart(uint32_t i, uint32_t ra) { call(c.breakPart, ra, {s(), word(i), word(c.parts + 1u + i)}); }
            void loopEnd(uint32_t i) // a loop over the parts goes round again
            {
                if (i + 1u < c.parts)
                    backEdge(env);
            }

            // The hit part breaks. The number of parts marked broken.
            uint32_t hit()
            {
                if (c.kind == Kind::Coll)
                {
                    call(kSetEffect, 0x1728D4u, {word(1u), word(0xBu), s(), word(0u), word(kMinus1), word(kMinus1)});
                    this->sound(0x2Eu, c.hitSoundRa);
                    this->template field<float>(kFloorY) = static_cast<float>(this->template mem<float>(this->virtualPos(0x17290Cu) + 4u));
                }
                else if (c.kind != Kind::HitFx)
                    this->sound(4u, c.hitSoundRa);
                if (c.kind == Kind::Gimmick && this->template field<int32_t>(kBrokenNum) == 0)
                    this->template field<uint8_t>(kHitNew) = uint8_t{1};
                uint32_t hitMtx = 0;
                if (const uint32_t i = static_cast<uint32_t>(lastPart()); i < c.parts)
                {
                    breakPart(i, c.hitRa[i]);
                    hitMtx = child(first(i)) + kPartMtx;
                }
                call(c.mark, c.markRa, {s(), word(static_cast<uint32_t>(lastPart()))});
                if (c.kind == Kind::HitFx && hitMtx != 0u)
                {
                    const uint32_t pos = this->localAddress(0x10u);
                    this->setLocalVec(0x10u, 0.0f, 0.0f, 0.0f, 1.0f);
                    call(kMtxPos, 0x1A1938u, {word(pos), word(hitMtx)});
                    call(kSetEffectPos, 0x1A1958u, {word(0u), word(7u), word(0u), word(pos), word(kMinus1)}, {1.0f});
                    this->sound(4u, c.hitSoundRa);
                }
                uint32_t n = 0;
                for (uint32_t i = 0; i < c.parts; ++i)
                {
                    n += broken(i) ? 1u : 0u;
                    loopEnd(i);
                }
                if (c.kind == Kind::Gimmick)
                {
                    this->template field<uint8_t>(kHitNew) = uint8_t{0};
                    this->template field<uint32_t>(kBrokenNum) = n;
                }
                return n;
            }
            void launchAll()
            {
                if (c.kind == Kind::Coll) // one part: it tumbles over its x axis
                {
                    this->setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f);
                    const bool forward = (call(kIrand, 0x1729D4u, {}) & 1u) != 0u;
                    call(kRand11, c.randRa[1], {});
                    const float y = fmul(this->f0(), 0.01f);
                    call(kRand11, c.randRa[2], {});
                    this->setLocalVec(c.spinAt, forward ? 0.04f : -0.04f, y, fmul(this->f0(), 0.02f), 1.0f);
                }
                else
                    this->launchVecs(c.spinAt, c.randRa);
                if (c.kind != Kind::Gimmick)
                    for (uint32_t i = 0; i < c.parts; ++i)
                    {
                        if (!broken(i))
                            this->launch(c.ownGroups ? first(i) : first(2u * c.parts + 1u) + i, c.whole, c.spinAt, -0.02f);
                        loopEnd(i);
                    }
                this->launch(first(c.parts), c.core, c.spinAt, c.coreGravity);
            }
            bool breakUp() // phase 0. false: nothing is broken, back to mode 0
            {
                if (hit() == 0u)
                {
                    this->setState(0, 0, 0, 0);
                    return false;
                }
                call(kBreakFlags, c.flagsRa, {s()});
                if (c.kind == Kind::Coll)
                    this->releaseColl(kBreakColl, 0x1729ACu);
                launchAll();
                if (!c.plainEffect)
                    this->effectAtOrigin(c.effectRa);
                else if (const uint32_t id = this->template field<uint32_t>(kFxId); id != 0u)
                    call(kSetEffect, c.effectRa, {word(this->template field<uint32_t>(kFxKind)), word(id), word(0u), word(0u), word(kMinus1), word(kMinus1)});
                this->sound(4u, c.soundRa);
                this->knockUp();
                timer() = c.fall;
                if (c.kind != Kind::Gimmick)
                    this->bodyActive(c.body, 1u, c.bodyOnRa);
                phase(1u);
                return true;
            }
            void bounce() // cOmBreakColl's phase 1
            {
                this->countDown(timer()); // [fr]
                const uint32_t rec = self + c.debris + kDebrisSize * first(c.parts);
                if (!flt(this->template mem<float>(rec + 4u), this->template field<float>(kFloorY)))
                    return;
                const auto velY = this->template mem<float>(rec + kVel + 4u), spinX = this->template mem<float>(rec + kSpin);
                velY = fmul(velY, -0.5f);
                spinX = flt(0.0f, spinX) ? 0.06f : -0.06f;
                phase(2u);
            }
            void shatter(uint32_t next)
            {
                for (uint32_t i = 0; i < c.parts; ++i)
                {
                    if (!broken(i))
                        breakPart(i, c.againRa[i]);
                    loopEnd(i);
                }
                // the core's pieces stand where the core is: their matrix = the core's x their local one (at + 0)
                const uint32_t group = 2u * c.parts + 1u, coreMtx = child(first(c.parts)) + kPartMtx;
                const uint32_t end = first(group) + count(group);
                for (uint32_t i = first(group); i < end;)
                {
                    const uint32_t piece = child(i);
                    call(kMtxMultiply, c.multiplyRa, {word(piece + kPartMtx), word(coreMtx), word(piece)});
                    if (++i < end)
                        backEdge(env);
                }
                call(c.breakPart, c.coreRa, {s(), word(c.parts), word(group)});
                timer() = int16_t{25};
                phase(next);
            }
            void run()
            {
                const uint32_t fall = c.kind == Kind::Coll ? 2u : 1u; // the fall's phase; the rest follow it
                uint32_t now = obj().phase();
                if (now == 0u)
                {
                    if (!breakUp())
                        return;
                    now = 1u;
                }
                if (now < fall)
                    bounce();
                else if (now == fall)
                {
                    if (this->timeUp())
                        phase(fall + 1u);
                }
                else if (now == fall + 1u)
                {
                    if (!this->held()) // [fr] a one-update phase runs on the tick (km_fps60_once_*; Dec 10, claude/suspicions-map.md)
                        shatter(fall + 2u);
                }
                else if (now == fall + 2u)
                {
                    if (!this->timeUp())
                        return;
                    timer() = int16_t{15};
                    phase(fall + 3u);
                    if (c.kind != Kind::Gimmick)
                        this->bodyActive(c.body, 0u, c.bodyOffRa);
                }
                else if (now == fall + 3u)
                    this->fade(fall + 4u);
                else if (now == fall + 4u)
                {
                    if (!this->held()) // [fr] a one-update phase runs on the tick (km_fps60_once_*; Dec 10, claude/suspicions-map.md)
                        this->setState(3, 0, 0, 0);
                }
            }
        };

        constexpr Class kClasses[] = {
            // cOmBreakColl: one part, 20 debris records
            {"func_00172850", 0x172850u, 0x948u, 0x100u, 0xDB0u, Kind::Coll, 1u, 0x420FA8u, 0xD90u, 0xD94u, 0xD9Au, 0x604u, 0x610u, false, false, 33, -0.016f, 0x1736A8u, 0x173638u, 0x10u,
             0x1728F8u, {0x17292Cu}, 0x17293Cu, 0x172998u, {0u, 0x172A00u, 0x172A40u}, {0x172B7Cu, 0x172BD8u, 0x30u}, {0x172D00u, 0x172D5Cu, 0x20u},
             0x172D88u, 0x172DB0u, 0x172DE4u, {0x172FA0u}, 0x173090u, 0x1730ACu, 0x173100u},
            // cOl12 and cOl13 (cOmBreakPart): two parts, 19 records
            {"func_00175F38", 0x175F38u, 0x800u, 0x110u, 0xD40u, Kind::Plain, 2u, 0x421290u, 0xD30u, 0xD34u, 0xD3Cu, 0x608u, 0x610u, true, true, 20, -0.02f, 0x176A50u, 0x1769E0u, 0x10u,
             0x175FC4u, {0x175FF0u, 0x176004u}, 0x176014u, 0x17607Cu, {0x1760B0u, 0x1760D8u, 0x1760ECu}, {0x176228u, 0x176284u, 0x30u}, {0x1763A8u, 0x17640Cu, 0x20u},
             0x176434u, 0x17645Cu, 0x176490u, {0x176524u, 0x176534u}, 0x176628u, 0x176644u, 0x176698u},
            {"func_001775C0", 0x1775C0u, 0x800u, 0x110u, 0xD40u, Kind::Plain, 2u, 0x4213A0u, 0xD30u, 0xD34u, 0xD3Cu, 0x608u, 0x610u, true, true, 20, -0.02f, 0x1780D8u, 0x178068u, 0x10u,
             0x17764Cu, {0x177678u, 0x17768Cu}, 0x17769Cu, 0x177704u, {0x177738u, 0x177760u, 0x177774u}, {0x1778B0u, 0x17790Cu, 0x30u}, {0x177A30u, 0x177A94u, 0x20u},
             0x177ABCu, 0x177AE4u, 0x177B18u, {0x177BACu, 0x177BBCu}, 0x177CB0u, 0x177CCCu, 0x177D20u},
            // cOm11 (cOmBreakFour): four parts, 25 records
            {"func_00190D28", 0x190D28u, 0x890u, 0x110u, 0xFA0u, Kind::Plain, 4u, 0x424010u, 0xF80u, 0xF84u, 0xF90u, 0x610u, 0x620u, false, false, 19, -0.02f, 0x1918D0u, 0x191860u, 0x10u,
             0x190DB4u, {0x190E00u, 0x190E18u, 0x190E30u, 0x190E44u}, 0x190E54u, 0x190EBCu, {0x190EF0u, 0x190F18u, 0x190F2Cu}, {0x191064u, 0x1910C0u, 0x30u}, {0x1911ECu, 0x191248u, 0x20u},
             0x191274u, 0x19129Cu, 0x1912D0u, {0x19137Cu, 0x191390u, 0x1913A4u, 0x1913B4u}, 0x1914A8u, 0x1914C4u, 0x191518u},
            // cOm22 and cOm23 (cOmBreakOne): one part, 10 records
            {"func_001969D8", 0x1969D8u, 0x7B0u, 0x110u, 0x9E0u, Kind::Plain, 1u, 0x424ED0u, 0x9D0u, 0x9D4u, 0x9DAu, 0x604u, 0x610u, false, false, 18, -0.02f, 0x1974A0u, 0x197430u, 0x10u,
             0x196A64u, {0x196A80u}, 0x196A90u, 0x196AF0u, {0x196B24u, 0x196B4Cu, 0x196B60u}, {0x196C9Cu, 0x196CF8u, 0x30u}, {0x196E20u, 0x196E7Cu, 0x20u},
             0x196EA8u, 0x196ED0u, 0x196F04u, {0x196F88u}, 0x197078u, 0x197094u, 0x1970E8u},
            {"func_00198000", 0x198000u, 0x7B0u, 0x110u, 0x9E0u, Kind::Plain, 1u, 0x424FE0u, 0x9D0u, 0x9D4u, 0x9DAu, 0x604u, 0x610u, false, false, 18, -0.02f, 0x198AC8u, 0x198A58u, 0x10u,
             0x19808Cu, {0x1980A8u}, 0x1980B8u, 0x198118u, {0x19814Cu, 0x198174u, 0x198188u}, {0x1982C4u, 0x198320u, 0x30u}, {0x198448u, 0x1984A4u, 0x20u},
             0x1984D0u, 0x1984F8u, 0x19852Cu, {0x1985B0u}, 0x1986A0u, 0x1986BCu, 0x198710u},
            // cOm46 (cOmBreakPart20): two parts, 20 records
            {"func_001A17C8", 0x1A17C8u, 0x8E0u, 0x120u, 0xDA0u, Kind::HitFx, 2u, 0x426F30u, 0xD90u, 0xD94u, 0xD9Cu, 0x608u, 0x610u, false, false, 19, -0.02f, 0x1A23C0u, 0x1A2350u, 0x20u,
             0x1A1980u, {0x1A1860u, 0x1A18C0u}, 0x1A191Cu, 0x1A19ECu, {0x1A1A20u, 0x1A1A48u, 0x1A1A5Cu}, {0x1A1B94u, 0x1A1BF0u, 0x40u}, {0x1A1D1Cu, 0x1A1D78u, 0x30u},
             0x1A1DA4u, 0x1A1DCCu, 0x1A1E00u, {0x1A1E94u, 0x1A1EA4u}, 0x1A1F98u, 0x1A1FB4u, 0x1A2008u},
            // cOm47 (cOmPartBreak): two parts, 20 records
            {"func_001A2E88", 0x1A2E88u, 0x618u, 0xC0u, 0xDA0u, Kind::Gimmick, 2u, 0x427040u, 0xD90u, 0xD98u, 0xD9Eu, 0u, 0x610u, false, false, 10, -0.02f, 0x1A3860u, 0x1A37F0u, 0x10u,
             0x1A2F08u, {0x1A2F48u, 0x1A2F5Cu}, 0x1A2F68u, 0x1A2FCCu, {0x1A2FFCu, 0x1A3010u, 0x1A3024u}, {0u, 0u, 0u}, {0x1A3154u, 0x1A31B4u, 0x30u},
             0x1A31E0u, 0x1A3204u, 0u, {0x1A32B4u, 0x1A32C4u}, 0x1A33B8u, 0x1A33D4u, 0u},
        };

        // ---- cOm07 (cOmBreakTwo, func_00189818): two sides and a core, 18 debris records -----------------------------
        template <class Env>
        struct TwoSides : Pieces<Env>
        {
            using P = Pieces<Env>;
            using P::obj, P::s, P::self, P::env, P::call, P::timer, P::phase;
            static constexpr uint32_t kFrame = 0x150u, kObjectSize = 0xCE0u;
            static constexpr uint32_t kGroups = 0x4236C0u, kLastPart = 0xCD6u, kBody = 0x608u, kSpinAt = 0x10u, kRecords = 18u;

            TwoSides(Env &e, R5900Context *c) : P(e, c, kFrame, 0x610u, 0xCD0u) {}

            int32_t lastPart() { return this->template field<int8_t>(kLastPart); }
            void breakSide(uint32_t side, uint32_t ra) { call(kBreakSide, ra, {s(), word(side), word(3u + side)}); } // 2: the core
            void markSide(uint32_t side, uint32_t ra) { call(kMarkSide, ra, {s(), word(side)}); }
            void launchGroup(uint32_t group, const Launch &l) { this->launch(this->template mem<uint8_t>(kGroups + 2u * group), l, kSpinAt, -0.02f); }

            void breakUp() // phase 0: the hit side breaks, the other one and the core are thrown
            {
                this->sound(4u, 0x1898A0u);
                call(kBreakFlags, 0x1898A8u, {s()});
                this->launchVecs(kSpinAt, {0x1898D8u, 0x1898ECu, 0x189900u});
                if (lastPart() == 0)
                {
                    breakSide(0u, 0x189928u);
                    launchGroup(1u, {0x189A40u, 0x189AA8u, 0x30u});
                }
                else
                {
                    breakSide(1u, 0x189AC4u);
                    launchGroup(0u, {0x189BD0u, 0x189C3Cu, 0x20u});
                }
                launchGroup(2u, {0x189D58u, 0x189DB4u, 0x20u});
                markSide(static_cast<uint32_t>(lastPart()), 0x189DC4u);
                this->effectAtOrigin(0x189DECu);
                this->sound(4u, 0x189E10u);
                this->knockUp();
                timer() = int16_t{18};
                this->bodyActive(kBody, 1u, 0x189E44u);
                phase(1u);
            }
            void shatter() // phase 2
            {
                if (lastPart() == 0)
                {
                    markSide(1u, 0x189E8Cu);
                    breakSide(1u, 0x189E9Cu);
                }
                else
                {
                    markSide(0u, 0x189EACu);
                    breakSide(0u, 0x189EBCu);
                }
                breakSide(2u, 0x189ECCu);
                timer() = int16_t{30};
                phase(3u);
            }
            void run()
            {
                switch (obj().phase())
                {
                case 0:
                    breakUp();
                    [[fallthrough]];
                case 1:
                    if (this->timeUp())
                        phase(2u);
                    break;
                case 2:
                    if (!this->held()) // [fr] a one-update phase runs on the tick (km_fps60_once_*; Dec 10, claude/suspicions-map.md)
                        shatter();
                    break;
                case 3:
                    if (this->timeUp())
                    {
                        timer() = int16_t{15};
                        phase(4u);
                        const auto body = this->template field<uint32_t>(kBody);
                        if (body != 0u)
                        {
                            call(kReleaseDamage, 0x189F20u, {word(kDamageManage), word(body)});
                            body = 0u;
                        }
                    }
                    break;
                case 4:
                    this->fade(5u);
                    break;
                case 5:
                    if (!this->held()) // [fr] a one-update phase runs on the tick (km_fps60_once_*; Dec 10, claude/suspicions-map.md)
                        this->setState(3, 0, 0, 0);
                    break;
                default:
                    break;
                }
                for (uint32_t i = 0; i < kRecords && obj().partNum() != i; ++i)
                {
                    if (i != 0u)
                        backEdge(env);
                    this->fly(self + this->debris + kDebrisSize * i, 0x60u, {0x189FB8u, 0x189FD0u, 0x18A044u});
                }
            }
        };

        // ---- cOmPartsBox (func_001BC748): its parts are placed by cOmPartsBox_placeParts ------------------------------
        template <class Env>
        struct PartsBox : Pieces<Env>
        {
            using P = Pieces<Env>;
            using P::obj, P::s, P::env, P::call, P::timer, P::phase;
            static constexpr uint32_t kFrame = 0x130u, kObjectSize = 0x648u;
            static constexpr uint32_t kPartCount = 0x624u, kDebrisTable = 0x628u, kColl = 0x644u;

            PartsBox(Env &e, R5900Context *c) : P(e, c, kFrame, 0u, 0x62Cu) {}

            int32_t partCount() { return this->template field<int8_t>(kPartCount); }
            void effectParam() // cEffectParam_init at sp + 0, its flags 2 for flags2's bit 5
            {
                for (const uint32_t v : {0x00u, 0x30u})
                    this->setLocalVec(v, 1.0f, 1.0f, 1.0f, 1.0f);
                for (const uint32_t v : {0x10u, 0x20u, 0x60u})
                    this->setLocalVec(v, 0.0f, 0.0f, 0.0f, 1.0f);
                this->template local<float>(0x40u) = 1.0f;
                this->template local<uint32_t>(0x44u) = 0u;
                this->template local<uint32_t>(0x48u) = (this->template field<uint32_t>(kFlags2) & 0x20u) != 0u ? 2u : 0u;
                this->template local<uint32_t>(0x4Cu) = 0xFF0000FFu; // bytes -1, 0, 0, 255
                this->template local<uint32_t>(0x50u) = 0u;
                this->template local<uint32_t>(0x70u) = 0u; // two shorts
                this->template local<uint8_t>(0x74u) = uint8_t{0};
                this->template local<uint32_t>(0x78u) = 0u;
            }
            void breakUp() // phase 0
            {
                effectParam();
                this->virtualPos(0x1BC860u); // copied to the stack, not used (retail's)
                call(kSetEffect, 0x1BC8A8u, {word(0u), word(0x1Au), s(), word(this->localAddress(0u)), word(kMinus1), word(kMinus1)});
                this->sound(0u, 0x1BC8D0u);
                call(kPlaceParts, 0x1BC8D8u, {s()});
                call(kBreakFlags, 0x1BC8E0u, {s()});
                this->releaseColl(kColl, 0x1BC8F8u);
                timer() = int16_t{30};
                phase(1u);
            }
            void run()
            {
                switch (obj().phase())
                {
                case 0:
                    breakUp();
                    [[fallthrough]];
                case 1:
                    if (this->timeUp())
                    {
                        timer() = int16_t{15};
                        phase(2u);
                    }
                    break;
                case 2:
                    this->fade(3u);
                    break;
                case 3:
                    if (!this->held()) // [fr] a one-update phase runs on the tick (km_fps60_once_*; Dec 10, claude/suspicions-map.md)
                        this->setState(3, 0, 0, 0);
                    break;
                default:
                    break;
                }
                for (int32_t i = 1; i < partCount() && obj().partNum() != i; ++i)
                {
                    if (i != 1)
                        backEdge(env);
                    const uint32_t rec = this->template field<uint32_t>(kDebrisTable) + kDebrisSize * static_cast<uint32_t>(i);
                    this->fly(rec, 0x20u, {0x1BC9CCu, 0x1BC9DCu, 0x1BCA5Cu});
                }
            }
        };

        template <class Env, int I>
        bool bigBreak(Env &env, R5900Context *ctx)
        {
            BigBreak<Env> h(env, ctx, kClasses[I]);
            if (!h.enter(kClasses[I].objectSize, kClasses[I].frame))
                return false;
            h.run();
            return h.leave();
        }
        template <class Env, template <class> class Break>
        bool ownBreak(Env &env, R5900Context *ctx)
        {
            Break<Env> h(env, ctx);
            if (!h.enter(Break<Env>::kObjectSize, Break<Env>::kFrame))
                return false;
            h.run();
            return h.leave();
        }
        template <int... I>
        void addClasses(std::integer_sequence<int, I...>)
        {
            (kamite::native::registerFunction(handlerNative(kClasses[I].name, kClasses[I].address, kClasses[I].size, "om_big_breaks", true,
                                                            &guest::onFiber<&bigBreak<RealEnv, I>>, &bigBreak<ShadowEnv, I>)),
             ...);
        }
    }

    // Family "om_big_breaks" (KAMITE_NATIVE_OM_BIG_BREAKS=0 / KAMITE_NATIVE_OFF=om_big_breaks: the recompiled functions with
    // their hooks). Checked by the fuzzer at both rates (tools/native/fuzz/om_big_breaks.txt).
    void registerOmBigBreakNatives()
    {
        addClasses(std::make_integer_sequence<int, static_cast<int>(std::size(kClasses))>{});
        kamite::native::registerFunction(handlerNative("func_00189818", 0x189818u, 0x8F8u, "om_big_breaks", true, &guest::onFiber<&ownBreak<RealEnv, TwoSides>>,
                                                       &ownBreak<ShadowEnv, TwoSides>));
        kamite::native::registerFunction(handlerNative("func_001BC748", 0x1BC748u, 0x3D0u, "om_big_breaks", true, &guest::onFiber<&ownBreak<RealEnv, PartsBox>>,
                                                       &ownBreak<ShadowEnv, PartsBox>));
    }
}
