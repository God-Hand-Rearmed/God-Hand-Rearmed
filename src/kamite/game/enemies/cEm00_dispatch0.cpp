// Mode 0's dispatcher, native (Native 60 FPS batch B, the enemy core; family "em_core"): func_0020F3C0, which the decomp has not
// matched. An enemy in mode 0 (its own actions) runs its phase's handler from the phase table (D_003BF1C8, 174 phases) through
// this dispatcher once a game update. Before the handler it:
//   1. counts the enemies nearer to the player than itself (cEmManage_countEmNearerPlayer, +0x16D8) and bends the count by its
//      kind and by the game level (a lock-out timer +0x1760 and a counter +0x175C at levels 1 and 2);
//   2. picks the spot it walks to (+0x16A0): while it is held (emFlags 0x8000) the slide's end point or the player's
//      position; otherwise, when it thinks (once in 8 updates, its slot; always for the kinds of the second table, and when
//      emFlags2 bit 0 asks), a place on the player's matrix by its slot, or the player's own position when near and level
//      with him, pulled back from a wall that a line from the player to the spot meets (ChkLine), and hands it to the
//      walk code (func_002A74E0, func_002A7CA0);
//   3. runs the phase's handler, and after it the fade-in (as the other dispatchers).
// Frame-rate lines are marked [fr]: at k = 1 (30 FPS) the decomp's logic; at k > 1 what the fps60 hooks did on the recompiled
// function (recomp/kamite.toml): the staggered think (0x20F5D0 km_fps60_think_a0_v0), the step hold before the handler's jalr
// (0x20FAE8 / 0x20FAEC km_fps60_enemy_step_hold, step_hold.h) and the module's record after it (0x20FAF8). The Modern camera's
// enemy view turns the spot round the player's matrix (0x20F834 km_em_spot, kamite/enemy_view.h). The callees are recompiled
// guest code (kGuestCalls, guest_call.h); the hold's repeats are host calls, as the hooks make them.

#include "kamite/enemy_view.h"
#include "kamite/game/enemies/enemy_handler.h"
#include "kamite/game/enemies/hold_native.h"

#include <type_traits>

namespace kamite::game::enemies
{
    namespace
    {
        using kamite::native::NativeFunction;
        using kamite::native::Ra;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        constexpr uint32_t kManage = 0x5864F0u;     // D_005864F0, cEmManage
        constexpr uint32_t kSave = 0x569B70u;       // D_00569B70, cCoreSave
        constexpr uint32_t kThinkClock = 0x7476B0u; // D_007476B0: the 30 FPS frame count the staggered thinks read
        constexpr uint32_t kPhases = 0x3BF1C8u;     // D_003BF1C8: mode 0's phase table (cPmf[174])
        constexpr uint32_t kPhaseCount = 0xAEu;
        constexpr uint32_t kNearerCount = 0x16D8u;  // cEm00 unk16D8: the enemies nearer to the player
        constexpr uint32_t kFlagHeld = 0x8000u;     // emFlags: held by a move (slide / grab)
        constexpr uint32_t kFlagHeldSlide = 0x200000u; // emFlags: cleared at every update of a held enemy
        constexpr uint32_t kFlag2Think = 0x1u;      // emFlags2: think this update
        constexpr uint32_t kFlag2Spot = 0x8000000u; // emFlags2: the walk code has a spot to go to
        constexpr uint32_t kSpotAt = 0x16A0u;       // the spot the enemy walks to (cVec)
        constexpr uint32_t kSlideEnd = 0x16B0u;     // where the slide ends (cVec)
        constexpr float kHalf = 0.5f;

        namespace C
        {
            constexpr uint32_t cEmManage_countEmNearerPlayer = 0x2917F8u;
            constexpr uint32_t cEmManage_DarkWorldCk = 0x291FC0u;
            constexpr uint32_t cCoreSave_getGameLevel = 0x1FA010u;
            constexpr uint32_t func_0026F328 = 0x26F328u;
            constexpr uint32_t Getplayer = 0x2DB6B0u;
            constexpr uint32_t sceVu0ApplyMatrix = 0x30A2B0u;
            constexpr uint32_t ChkLine = 0x131E10u;
            constexpr uint32_t Tramp_001F7DF8_00101E28 = 0x101E28u; // the length of the vector (xyz) at a0
            constexpr uint32_t func_002A74E0 = 0x2A74E0u;
            constexpr uint32_t func_002A7CA0 = 0x2A7CA0u;
            constexpr uint32_t cEm00_stepFadeIn = 0x26EA50u;
            constexpr uint32_t func_00276478 = 0x276478u;
            constexpr uint32_t func_002A87E8 = 0x2A87E8u;
            constexpr uint32_t func_0028ED78 = 0x28ED78u;
        }

        // jump table D_00432D60 (emNo 0x205..0x27E; out of range: group 1 too): one group a case label
        //   0: 0x205 0x207 0x208 0x224 0x241   1: the rest   2: 0x209 0x220..0x223 0x250..0x252 0x256 0x260 0x264 0x265 0x26A 0x27E
        //   3: 0x20F   4: 0x211
        constexpr uint8_t kCountGroup[0x7A + 1] = {
                0, 1, 0, 0, 2, 1, 1, 1, 1, 1, 3, 1, 4, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 0,
                1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1,
                1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 1, 1, 1, 2,
                2, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 1};
        // jump table D_00432F50 (emNo 0x208..0x27E; out of range: group 1): group 0 always thinks
        constexpr uint8_t kThinkGroup[0x77 + 1] = {
                0, 0, 1, 0, 1, 1, 0, 1, 1, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1,
                1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 0, 0, 1, 1,
                1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1};

        // A jump table's group of an emNo; the table's last entry is the group of an emNo outside it (the switch's default)
        template <size_t N>
        KM_NATIVE_INLINE uint32_t group(const uint8_t (&table)[N], int32_t first, int32_t emNo)
        {
            const uint32_t i = static_cast<uint32_t>(emNo) - static_cast<uint32_t>(first);
            return i < N - 1 ? table[i] : table[N - 1];
        }

        // The walk-to spot's place in the player's frame by the remainder of the slot (jump table D_00433150): x, z (y is 0)
        struct SpotOffset
        {
            float x, z;
        };
        constexpr SpotOffset kSpotOffsets[7] = {{0.0f, 0.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}, {1.5f, 1.5f}, {-1.5f, 1.5f}, {2.0f, 2.0f}, {-2.0f, 2.0f}};

        template <class Env>
        KM_NATIVE_INLINE int16_t read16s(Env &env, uint32_t offset)
        {
            int16_t v;
            std::memcpy(&v, env.at(offset, 2u), 2);
            return v;
        }

        // The phase's handler from the table (cPmf: a direct function, or a virtual one through the vtable at self + delta2), and
        // the object it gets (self + the adjustments). (As cEm00_dispatch.cpp's.)
        template <class Env>
        KM_NATIVE_INLINE void phaseHandler(Env &env, uint32_t self, uint32_t table, uint32_t phase, uint32_t &fn, uint32_t &arg)
        {
            uint32_t e = 0;
            kamite::native::plainRam(table + 8u * phase, 8u, e);
            const int16_t delta = read16s(env, e);
            const int16_t index = read16s(env, e + 2u);
            if (index < 0)
            {
                fn = ee::read32(env, e + 4u);
                arg = self + static_cast<uint32_t>(static_cast<int32_t>(delta));
                return;
            }
            uint32_t slot = 0, entry = 0;
            kamite::native::plainRam(self + static_cast<uint32_t>(static_cast<int32_t>(read16s(env, e + 4u))), 4u, slot);
            const uint32_t vt = ee::read32(env, slot);
            kamite::native::plainRam(vt + (static_cast<uint32_t>(index) << 3) - 8u, 8u, entry); // ld s6, -8(...)
            fn = ee::read32(env, entry + 4u);
            arg = self + static_cast<uint32_t>(static_cast<int32_t>(read16s(env, entry)) + static_cast<int32_t>(delta));
        }

        // The step hold before the handler's jalr: kamite/game/enemies/hold_native.h stepHold (the fps60 hooks' place, 0x20FAE8 / 0x20FAEC).

        // The jalr to the phase's handler (or the held update's NoOp_100318), a0 = the adjusted object; [fr] after it returns
        // (k > 1) the module records what it left (the real run; 0x20FAF8 km_fps60_hold_handler_end).
        template <class Env>
        KM_NATIVE_INLINE void runHandler(Env &env, R5900Context *ctx, uint32_t handler, uint32_t arg, Ra ra)
        {
            call(env, ctx, handler, ra, {arg}, 0, true);
            handlerReturned(env);
        }

        template <class Env>
        struct Dispatch0 : Enemy<Env>
        {
            using E = Enemy<Env>;
            using E::call;
            static constexpr uint32_t kFrame = 0x130u;
            // the frame: the walk-to spot (0x30), the player's position (0x40), the line's end (0x50), ChkLine's hit (0x60), the
            // direction from the hit to the player (0x70), copies (0x80, 0x90)
            static constexpr uint32_t kSpot = 0x30u, kPlayer = 0x40u, kLineTo = 0x50u, kHit = 0x60u, kDir = 0x70u, kCopyA = 0x80u, kCopyB = 0x90u;

            Dispatch0(Env &e, R5900Context *c) : E(e, c, kFrame) {}

            template <class T>
            view::Field<Env, T> f(uint32_t offset) const { return this->template field<T>(offset); }
            template <class T>
            view::Field<Env, T> mem(uint32_t address) const { return this->E::template mem<T>(address); }
            template <class T>
            view::Field<Env, T> local(uint32_t offset) const { return this->E::template local<T>(offset); }

            uint32_t spAt(uint32_t offset) const { return this->localAddress(offset); }
            uint32_t player(uint32_t ra) { return call(C::Getplayer, ra, {}); }
            float callF(uint32_t target, uint32_t ra, std::initializer_list<Arg> args)
            {
                call(target, ra, args);
                return this->f0();
            }
            // a vector's x, y, z (the three words, as lwc1 / swc1 move them)
            void copyXyz(uint32_t to, uint32_t from) const
            {
                for (uint32_t i = 0; i < 12u; i += 4u)
                    mem<uint32_t>(to + i) = mem<uint32_t>(from + i);
            }
            void copyLocalXyz(uint32_t to, uint32_t from) const
            {
                for (uint32_t i = 0; i < 12u; i += 4u)
                    local<uint32_t>(to + i) = local<uint32_t>(from + i);
            }
            void clearVec(uint32_t offset) const { this->setLocalVec(offset, 0.0f, 0.0f, 0.0f, 1.0f); } // sqc2 vf0
            // the three words at a guest address (a position), into the frame's vector
            void setSpotFrom(uint32_t to, uint32_t position) const
            {
                for (uint32_t i = 0; i < 12u; i += 4u)
                    local<uint32_t>(to + i) = mem<uint32_t>(position + i);
            }

            // 1. the count of enemies nearer to the player, bent by the kind and the game level
            void countNearer()
            {
                const uint32_t count = call(C::cEmManage_countEmNearerPlayer, 0x20F3FCu, {word(kManage), this->s()});
                f<uint32_t>(kNearerCount) = count;
                const int32_t no = f<int32_t>(0x564u);
                switch (group(kCountGroup, 0x205, no))
                {
                case 0:
                    if (f<uint32_t>(kNearerCount) - 2u < 4u)
                        f<uint32_t>(kNearerCount) = 6u;
                    break;
                case 1: // the dark world: three more
                {
                    const uint32_t dark = call(C::cEmManage_DarkWorldCk, 0x20F434u, {word(kManage)});
                    if (dark != 0u)
                        f<uint32_t>(kNearerCount) = f<uint32_t>(kNearerCount) + 3u;
                    break;
                }
                case 2:
                    f<uint32_t>(kNearerCount) = 0u;
                    break;
                case 3:
                    if (f<uint32_t>(kNearerCount) < 6u)
                        f<uint32_t>(kNearerCount) = f<uint32_t>(kNearerCount) + 6u;
                    break;
                default: // 4
                    f<uint32_t>(kNearerCount) = 6u;
                    break;
                }
                // levels 1 and 2: while the lock-out runs the count is dropped; else once the count is the level's, a counter
                // (+0x175C, by the speed rate) runs to 150 and starts the lock-out (+0x1760 = 90)
                const uint32_t level = call(C::cCoreSave_getGameLevel, 0x20F4A0u, {word(kSave)});
                if (level != 1u && level != 2u)
                {
                    f<uint32_t>(0x175Cu) = 0u;
                    return;
                }
                if (flt(0.0f, f<float>(0x1760u)))
                {
                    f<uint32_t>(kNearerCount) = 0u;
                    return;
                }
                if (f<uint32_t>(kNearerCount) != level)
                {
                    f<float>(0x175Cu) = 0.0f;
                    return;
                }
                const float counter = fadd(f<float>(0x175Cu), f<float>(0x5A8u));
                f<float>(0x175Cu) = counter;
                if (flt(150.0f, counter))
                {
                    f<float>(0x175Cu) = 0.0f;
                    f<float>(0x1760u) = 90.0f;
                }
            }

            // [fr] km_fps60_think_a0_v0 (0x20F5D0): D_007476B0 ^ slot, & 7 == 0: at k > 1 the update after the 30 FPS frame's
            // first never thinks (slot + 1 is never the slot), the first reads the 30 FPS frame count.
            bool slotThinks() const
            {
                const uint32_t slot = f<uint32_t>(0x17D0u);
                uint32_t clock = mem<uint32_t>(kThinkClock);
                if (rate::k() > 1u)
                    clock = this->held() ? slot + 1u : rate::frame30At(frameCounter(this->env));
                return ((slot ^ clock) & 7u) == 0u;
            }

            // 2. the spot the enemy walks to
            void chooseSpot()
            {
                const uint32_t flags = f<uint32_t>(0x16D0u);
                if (flags & kFlagHeld) // held: the slide's end or the player's position, and no thinking
                {
                    const float slide = f<float>(0x16C0u);
                    f<uint32_t>(0x16D0u) = flags & ~kFlagHeldSlide;
                    if (flt(0.0f, slide))
                    {
                        copyXyz(this->self + kSpotAt, this->self + kSlideEnd);
                        return;
                    }
                    const uint32_t gene = player(0x20F5A0u);
                    const uint32_t position = mem<uint32_t>(gene + 0xF0u);
                    copyXyz(this->self + kSpotAt, position);
                    return;
                }
                const int32_t no = f<int32_t>(0x564u);
                bool think = slotThinks();
                if (group(kThinkGroup, 0x208, no) == 0u)
                    think = true;
                const uint32_t flags2 = f<uint32_t>(0x16D4u);
                if (flags2 & kFlag2Think)
                    think = true;
                f<uint32_t>(0x16D4u) = flags2 & ~kFlag2Think;
                if (!think)
                    return;
                call(C::func_0026F328, 0x20F640u, {this->s()});
                if (flt(0.0f, f<float>(0x16C0u))) // the slide still runs: go to its end
                {
                    f<uint32_t>(0x16D4u) = f<uint32_t>(0x16D4u) & ~kFlag2Spot;
                    walkTo(this->self + kSlideEnd);
                    return;
                }
                nearPlayerSpot();
            }

            // the walk code: func_002A74E0(self, spot, 1), then func_002A7CA0(self, +0x16A0) sets emFlags2 0x08000000 when it says so
            void walkTo(uint32_t spot)
            {
                call(C::func_002A74E0, 0x20FA44u, {this->s(), word(spot), word(1u)});
                const uint32_t more = call(C::func_002A7CA0, 0x20FA50u, {this->s(), word(this->self + kSpotAt)});
                if (more != 0u)
                    f<uint32_t>(0x16D4u) = f<uint32_t>(0x16D4u) | kFlag2Spot;
            }

            // the player's frame's place for this slot (or his own position, level with him within 9), checked for a wall
            void nearPlayerSpot()
            {
                clearVec(kSpot);
                const uint32_t gene = player(0x20F67Cu);
                const uint32_t geneAt = mem<uint32_t>(gene + 0xF0u);
                const uint32_t ownAt = f<uint32_t>(0xF0u);
                float dy = fsub(mem<float>(geneAt + 4u), mem<float>(ownAt + 4u));
                if (flt(dy, 0.0f))
                    dy = -dy;
                const bool near = flt(f<float>(0x618u), 9.0f);
                if (near && flt(dy, 1.5f)) // level with him: his own position
                {
                    const uint32_t gene2 = player(0x20F6E4u);
                    const uint32_t position = mem<uint32_t>(gene2 + 0xF0u);
                    setSpotFrom(kSpot, position);
                    finishSpot();
                    return;
                }
                local<uint32_t>(kSpot + 4u) = 0u;
                local<uint32_t>(kSpot + 8u) = 0u;
                // the offset by the remainder of the slot (the game level picks the divisor)
                const uint32_t level = call(C::cCoreSave_getGameLevel, 0x20F718u, {word(kSave)});
                const uint32_t divisor = (level == 3u || level == 4u) ? 5u : level == 5u ? 7u : 3u;
                const uint32_t part = f<uint32_t>(0x17D0u) % divisor;
                local<float>(kSpot) = kSpotOffsets[part].x;
                local<float>(kSpot + 8u) = kSpotOffsets[part].z;
                const uint32_t gene3 = player(0x20F824u);
                this->call(C::sceVu0ApplyMatrix, 0x20F834u, {word(spAt(kSpot)), word(gene3 + 0x80u), word(spAt(kSpot))});
                turnedSpot();
                clearVec(kPlayer);
                clearVec(kLineTo);
                clearVec(kHit);
                const uint32_t gene4 = player(0x20F848u);
                const uint32_t position4 = mem<uint32_t>(gene4 + 0xF0u);
                setSpotFrom(kPlayer, position4);
                copyLocalXyz(kLineTo, kSpot);
                const float playerY = local<float>(kPlayer + 4u), spotY = local<float>(kLineTo + 4u);
                local<float>(kPlayer + 4u) = fadd(playerY, kHalf);
                local<float>(kLineTo + 4u) = fadd(spotY, kHalf);
                for (const uint32_t o : {0x00u, 0x08u, 0x10u, 0x18u})
                    local<uint32_t>(o) = 0u;
                local<uint32_t>(0x20u) = 1u;
                const uint32_t hit = call(C::ChkLine, 0x20F8E8u,
                                          {word(spAt(kPlayer)), word(spAt(kLineTo)), word(spAt(kHit)), word(0u), word(7u), word(0u), word(0u), word(0u)});
                if (hit == 1u)
                    pullFromWall();
                finishSpot();
            }

            // [enemy_view] km_em_spot (0x20F834): the spot turned by the free camera's yaw less the player's
            void turnedSpot()
            {
                const auto read32 = [this](uint32_t address) { return static_cast<uint32_t>(this->template mem<uint32_t>(address)); };
                float out[2];
                if (kamite::enemy_view::spotTurned(kamite::enemy_view::view(), read32, spAt(kSpot), out))
                {
                    local<float>(kSpot) = out[0];
                    local<float>(kSpot + 8u) = out[1];
                }
            }

            // The line from the player to the spot met a wall: the spot is the hit point, 0.3 back toward the player, 0.5 lower
            void pullFromWall()
            {
                this->setLocalVec(kDir, 0.0f, 0.0f, 0.0f, 1.0f);
                clearVec(kCopyB);
                const __m128 a = this->loadVec(spAt(kPlayer)), diff = PS2_VSUB(a, this->loadVec(spAt(kHit)));
                this->storeVec(spAt(kCopyB), PS2_VBLEND(a, diff, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
                this->storeVec(spAt(kCopyA), this->loadVec(spAt(kCopyB)));
                copyLocalXyz(kDir, kCopyA);
                clearVec(kCopyB);
                const float length = callF(C::Tramp_001F7DF8_00101E28, 0x20F93Cu, {word(spAt(kDir))});
                if (flt(0.0f, length))
                {
                    const float inverse = ps2FpuDivide(this->ctx->fcr31, 1.0f, length);
                    const float x = local<float>(kDir), y = local<float>(kDir + 4u), z = local<float>(kDir + 8u);
                    local<uint32_t>(kCopyB + 12u) = local<uint32_t>(kDir + 12u);
                    local<float>(kCopyB + 8u) = fmul(z, inverse);
                    local<float>(kCopyB) = fmul(x, inverse);
                    local<float>(kCopyB + 4u) = fmul(y, inverse);
                }
                this->storeVec(spAt(kCopyA), this->loadVec(spAt(kCopyB)));
                copyLocalXyz(kDir, kCopyA);
                const __m128 scaled = PS2_VMUL(this->loadVec(spAt(kDir)), _mm_set1_ps(0.3f));
                const __m128 d = this->loadVec(spAt(kDir));
                this->storeVec(spAt(kDir), PS2_VBLEND(d, scaled, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1))));
                this->storeVec(spAt(kCopyB), this->loadVec(spAt(kHit)));
                this->addXyz(spAt(kCopyB), spAt(kDir));
                this->storeVec(spAt(kCopyA), this->loadVec(spAt(kCopyB)));
                copyLocalXyz(kSpot, kCopyA);
                local<float>(kSpot + 4u) = fsub(local<float>(kSpot + 4u), kHalf);
            }

            // the spot is set: no spot flag, and the walk code gets it
            void finishSpot()
            {
                f<uint32_t>(0x16D4u) = f<uint32_t>(0x16D4u) & ~kFlag2Spot;
                walkTo(spAt(kSpot));
            }

            // 3. the phase's handler, and the fade-in after it
            void dispatch()
            {
                if (f<uint8_t>(0x2F5u) >= kPhaseCount)
                    f<uint8_t>(0x2F5u) = uint8_t{0};
                const uint32_t phase = f<uint8_t>(0x2F5u);
                uint32_t handler = 0, arg = 0;
                phaseHandler(this->env, this->self, kPhases, phase, handler, arg);
                stepHold(this->env, this->ctx, this->self, this->at, handler); // [fr]
                runHandler(this->env, this->ctx, handler, arg, Ra{0x20FAF8u});
            }

            void fadeIn()
            {
                if (f<uint32_t>(0x16D0u) & (kFlagHeld | 0x8000000u)) // held (0x8000) or 0x08000000: no fade-in step, a near one is shown
                {
                    if (flt(f<float>(0x618u), 400.0f))
                        call(C::func_002A87E8, 0x20FB38u, {this->s(), word(0u)});
                    f<uint8_t>(0x1866u) = uint8_t{0};
                    return;
                }
                call(C::cEm00_stepFadeIn, 0x20FB48u, {this->s()});
                if (ee::u64(this->ctx, ee::v0) == 0u)
                {
                    if (f<int32_t>(0x564u) == 0x26A)
                        call(C::func_00276478, 0x20FB68u, {this->s()});
                    else
                        call(C::func_002A87E8, 0x20FB78u, {this->s(), word(0u)});
                }
                f<uint8_t>(0x1866u) = uint8_t{0};
            }

            void run()
            {
                countNearer();
                chooseSpot();
                dispatch();
                fadeIn();
                f<uint8_t>(0x1867u) = uint8_t{0};
                call(C::func_0028ED78, 0x20FB88u, {this->s()});
            }
        };

        template <class Env>
        bool dispatch0(Env &env, R5900Context *ctx)
        {
            Dispatch0<Env> h(env, ctx);
            if (!h.enter(view::cEm00Layout::size, Dispatch0<Env>::kFrame))
                return false;
            h.run();
            return h.leave();
        }
    }

    // Native 60 FPS family "em_core" (KAMITE_NATIVE_EM_CORE; KAMITE_NATIVE_OFF=em_core: the recompiled function with its hooks).
    void registerDispatch0Natives()
    {
        NativeFunction fn = handlerNative("func_0020F3C0", 0x20F3C0u, 0x7F8u, "em_core", true, &guest::onFiber<&dispatch0<RealEnv>>, &dispatch0<ShadowEnv>);
        fn.returns = 0u;
        kamite::native::registerFunction(fn);
    }
}
