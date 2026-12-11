// The props' hit recoils, mode ticks and shakes, native (Native 60 FPS, family "om_ticks"). Each has one frame counter:
//   hit recoil   mode 1 of twelve classes: 15 frames, then mode 0 (the func_00173E60 code of om_modes.cpp, the timer
//                elsewhere; src/cod/00173e60.c)
//   phase wait   func_00194CB0: a phase that ends at once and notes itself (src/cod/00194cb0.c)
//   mode tick    an object's update: its timer, then its mode's handler from a table of four (src/cod/0013d698.c,
//                0018ef58.c, 00138358.c); at k > 1 the objects' step hold decides at the handler's call (F1)
//   shakes       a height or an angle jittered by fRand1_1 for a while, then put back (src/cod/00173258.c, 001aef40.c,
//                0017aeb0.c, 001810a0.c)
//
// Frame-rate lines are marked [fr]: the counter steps once a 30 FPS frame (handler.h countDown). Everything else runs on
// every update: at 60 the shakes draw a new jitter (and func_0017AEB0 plays its sound) twice a 30 FPS frame.

#include "kamite/game/handler.h"

#include <iterator>
#include <utility>

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::NativeFunction;
        using kamite::native::Ra;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The callees (the decomp's names).
        constexpr uint32_t kRand = 0x31D020u;       // fRand1_1(): -1 .. 1
        constexpr uint32_t kIsActive = 0x1B76B0u;   // ClearField5B4IfFlagUnset_1B76B0(self): 0 = the object doesn't run
        constexpr uint32_t kPostA = 0x2A87E8u;      // func_002A87E8(self, 0)
        constexpr uint32_t kPostB = 0x1B76D8u;      // func_001B76D8(self)
        constexpr uint32_t kSeCall = 0x2CB8A0u;     // cSnd_SeCall_2CB8A0(&D_005FEE00, bank, se, -1, -1, 0, 0)
        constexpr uint32_t kSoundManager = 0x5FEE00u;

        // ---- the hit recoils: no calls, no stack frame ----
        struct Recoil
        {
            const char *name;
            uint32_t address;
            uint32_t timer; // short
        };
        constexpr Recoil kRecoils[] = {
            {"func_00175ED8", 0x175ED8u, 0xD34u}, {"func_00177560", 0x177560u, 0xD34u}, {"func_00188190", 0x188190u, 0x600u},
            {"func_001897B8", 0x1897B8u, 0xCD0u}, {"func_0018AA00", 0x18AA00u, 0x604u}, {"func_00190CC8", 0x190CC8u, 0xF84u},
            {"func_001926A0", 0x1926A0u, 0x600u}, {"func_00196978", 0x196978u, 0x9D4u}, {"func_00197FA0", 0x197FA0u, 0x9D4u},
            {"func_001A1768", 0x1A1768u, 0xD94u}, {"func_001A2E28", 0x1A2E28u, 0xD98u}, {"func_001BC6E8", 0x1BC6E8u, 0x62Cu},
        };
        constexpr uint32_t kLeafSize = 0x60u;

        template <class Env> // PLANTS FROM HERE
        void stepOnce(Env &env, const view::Field<Env, int16_t> &timer)
        {
            if (tick(env)) // [fr] one step per 30 FPS frame
                timer -= 1;
        }

        template <class Env, int I>
        bool hitRecoil(Env &env, R5900Context *ctx)
        {
            uint32_t at;
            if (!recordAt(ee::u32(ctx, ee::a0), kRecoils[I].timer + 2u, at))
                return false;
            const view::cGameObj<Env> self{env, at};
            const auto timer = view::raw<int16_t>(self, kRecoils[I].timer);
            if (self.phase() > 1u)
                return returnToCaller(ctx);
            if (self.phase() == 0u)
            {
                timer = 15;
                fallInto(env, ee::u32(ctx, ee::a0), uint8_t{1}, true); // [fr] F1: runs on into phase 1
                self.phase() = 1;
                self.step() = 0;
                self.stepArg() = 0;
            }
            stepOnce(env, timer); // [fr]
            if (timer > 0)
            {
                backEdge(env); // the original returns through a backward branch
                return returnToCaller(ctx);
            }
            self.mode() = 0;
            self.phase() = 0;
            self.step() = 0;
            self.stepArg() = 0;
            return returnToCaller(ctx);
        }

        // func_00194CB0: phase 2 as soon as the counter (set to 0) goes below 0; +0xAF2 keeps the phase it came from.
        template <class Env>
        bool phaseWait(Env &env, R5900Context *ctx)
        {
            constexpr uint32_t kTimer = 0xAF0u, kFromPhase = 0xAF2u; // short, u8
            uint32_t at;
            if (!recordAt(ee::u32(ctx, ee::a0), kFromPhase + 1u, at))
                return false;
            const view::cGameObj<Env> self{env, at};
            const auto timer = view::raw<int16_t>(self, kTimer);
            if (self.step() > 1u)
                return returnToCaller(ctx);
            if (self.step() == 0u)
            {
                timer = 0;
                fallInto(env, ee::u32(ctx, ee::a0), uint8_t{1}, false); // [fr] F1: runs on into step 1
                self.step() = 1;
                self.stepArg() = 0;
            }
            stepOnce(env, timer); // [fr]
            if (timer >= 0)
            {
                backEdge(env); // the original returns through a backward branch
                return returnToCaller(ctx);
            }
            view::raw<uint8_t>(self, kFromPhase) = self.phase();
            self.phase() = 2;
            self.step() = 0;
            self.stepArg() = 0;
            return returnToCaller(ctx);
        }

        // ---- the ones that call guest code ----
        template <class Env>
        struct Prop : Handler<Env>
        {
            using H = Handler<Env>;
            using H::obj, H::self, H::env, H::ctx;
            Prop(Env &e, R5900Context *c, uint32_t frameSize) : H(e, c, frameSize) {}

            // jalr target(object) / (object, argument)
            uint32_t callPointer(uint32_t target, uint32_t ra, uint32_t object)
            {
                ee::setS32(ctx, ee::a0, object);
                env.callGuest(ctx, target, Ra{ra}, true, 1, 0);
                return ee::u32(ctx, ee::v0);
            }
            void callPointer(uint32_t target, uint32_t ra, uint32_t object, uint32_t argument)
            {
                ee::setS32(ctx, ee::a0, object);
                ee::setS32(ctx, ee::a1, argument);
                env.callGuest(ctx, target, Ra{ra}, true, 2, 0);
            }
            // A virtual method's entry (cVtEnt): a short added to `this`, the function at + 4.
            uint32_t adjusted(uint32_t entry) const { return self + static_cast<uint32_t>(static_cast<int32_t>(this->template mem<int16_t>(entry))); }
            uint32_t method(uint32_t entry) const { return this->template mem<uint32_t>(entry + 4u); }
        };

        // Mode tick.
        struct ModeTick
        {
            const char *name;
            uint32_t address, size;
            uint32_t table;      // four entries of 8 bytes, by mode
            uint32_t timer;      // short
            uint32_t skipActor;  // the actor that skips func_002A87E8 (0: none does)
            uint32_t raPostA, raPostB;
        };
        constexpr ModeTick kModeTicks[] = {
            {"cOmBase_tickModeTable", 0x187FE8u, 0x130u, 0x423318u, 0x602u, 0u, 0x1880F8u, 0x188100u},
            {"cOmBase_tickModeTableC", 0x192458u, 0x130u, 0x424308u, 0x602u, 0u, 0x192568u, 0x192570u},
            {"cOmBase_tickModeTableSkip381", 0x1C29D0u, 0x138u, 0x429C60u, 0x610u, 0x381u, 0x1C2AECu, 0x1C2AF4u},
        };

        template <class Env, int I>
        bool modeTick(Env &env, R5900Context *ctx)
        {
            constexpr const ModeTick &c = kModeTicks[I];
            Prop<Env> h(env, ctx, 0x50u);
            if (!h.enter(0x614u, 0x50u))
                return false;
            if (h.call(kIsActive, c.address + 0x18u, {h.s()}) == 0u)
                return h.leave();
            const auto timer = h.template field<int16_t>(c.timer);
            if (timer != 0)
                h.countDown(timer); // [fr]

            // The mode's entry, a pointer to a member function: {short delta, short index, then the function (index < 0)
            // or a short: where the object keeps the method table that `index` counts in, from 1}. The game's own
            // twelve are all functions.
            const uint32_t entry = c.table + 8u * h.obj().mode();
            const int32_t index = h.template mem<int16_t>(entry + 2u);
            uint32_t object = h.adjusted(entry), handler = h.method(entry);
            if (index >= 0)
            {
                const uint32_t tableAt = h.self + static_cast<uint32_t>(static_cast<int32_t>(h.template mem<int16_t>(entry + 4u)));
                const uint32_t slot = h.template mem<uint32_t>(tableAt) + 8u * static_cast<uint32_t>(index) - 8u;
                object += static_cast<uint32_t>(static_cast<int32_t>(h.template mem<int16_t>(slot)));
                handler = h.method(slot);
            }
            const bool stepHold = rate::k() > 1u; // [fr] F1: the objects' step hold at the handler's call (kamite/game/step_hold.h)
            if (stepHold)
            {
                const rate::hold::ObjectDispatch d{h.self, h.template field<uint32_t>(rate::hold::kState), frameCounter(env)};
                const bool held = rate::hold::decideObject(d);
                const bool tail = held && rate::hold::tailHandler(handler);
                if constexpr (Prop<Env>::kReal)
                    rate::hold::beginObject(d, held, tail);
                if (held && !tail)
                    handler = rate::hold::kNoOp;
                if constexpr (Prop<Env>::kReal)
                    rate::hold::upkeep(d.counter);
            }
            h.callPointer(handler, c.address + 0x104u, object);
            if constexpr (Prop<Env>::kReal)
                if (stepHold)
                    rate::hold::objectHandlerEnd(env.ram);

            if (c.skipActor == 0u || h.obj().actorId() != c.skipActor)
                h.call(kPostA, c.raPostA, {h.s(), word(0u)});
            h.call(kPostB, c.raPostB, {h.s()});
            return h.leave();
        }

        // The shakes through the object's get / set methods: the position's y (func_00173258), the rotation's z (func_001AEF40).
        struct Shake
        {
            const char *name;
            uint32_t address, objectSize;
            uint32_t timer;             // short: frames left
            uint32_t rest;              // float: the value put back
            uint32_t setEntry, getEntry; // in the vtable
            uint32_t axis;              // 1 y, 2 z
            float amount;
            uint32_t raRand, ra[3];     // a shaken frame's: fRand1_1; get, get, set
            uint32_t raLast[3];         // the last frame's get, get, set
        };
        constexpr Shake kShakes[] = {
            {"func_00173258", 0x173258u, 0xDA8u, 0xDA0u, 0xDA4u, 0x70u, 0x80u, 1u, 0.0261799395f, // (retail's number: 1.5 degrees, for a height)
             0x1732BCu, {0x1732B4u, 0x1732E8u, 0x173318u}, {0x173340u, 0x173358u, 0x17338Cu}},
            {"func_001AEF40", 0x1AEF40u, 0x98Cu, 0x986u, 0x988u, 0x78u, 0x88u, 2u, 0.0349065848f, // 2 degrees
             0x1AEFBCu, {0x1AEF9Cu, 0x1AEFB4u, 0x1AF004u}, {0x1AF02Cu, 0x1AF044u, 0x1AF078u}},
        };

        template <class Env, int I>
        bool shakeVec(Env &env, R5900Context *ctx)
        {
            constexpr const Shake &c = kShakes[I];
            Prop<Env> h(env, ctx, 0x70u);
            if (!h.enter(c.objectSize, 0x70u))
                return false;
            const auto timer = h.template field<int16_t>(c.timer);
            if (timer <= 0)
                return h.leave();
            h.countDown(timer); // [fr]
            const bool last = timer == 0;
            const uint32_t *ra = last ? c.raLast : c.ra;

            const uint32_t setter = h.obj().vtable() + c.setEntry; // chosen before the calls, its function read after
            const uint32_t object = h.adjusted(setter);
            // (kShakes[I] in the lambdas: MSVC finds no constexpr local reference there, C2326)
            const auto get = [&](uint32_t site) {
                const uint32_t getter = h.obj().vtable() + kShakes[I].getEntry;
                return h.callPointer(h.method(getter), site, h.adjusted(getter));
            };
            const auto shaken = [&] {
                h.call(kRand, kShakes[I].raRand, {});
                const float jitter = fmul(h.f0(), kShakes[I].amount);
                return fadd(h.template field<float>(kShakes[I].rest), jitter);
            };
            float value = 0.0f;
            const uint32_t a = get(ra[0]);
            if (!last && c.axis == 1u) // func_00173258 draws between the two gets
                value = shaken();
            const uint32_t b = get(ra[1]);
            if (last)
                value = h.template field<float>(c.rest);
            else if (c.axis == 2u)
                value = shaken();

            const float x = h.template mem<float>(a);
            if (c.axis == 1u)
                h.setLocalVec(0u, x, value, h.template mem<float>(b + 8u), 1.0f);
            else
                h.setLocalVec(0u, x, h.template mem<float>(b + 4u), value, 1.0f);
            h.callPointer(h.method(setter), ra[2], object, h.localAddress(0u));
            return h.leave();
        }

        // func_0017AEB0 (cOl1b's mode 0, a turning gimmick hit): the first part's rot.x shakes by up to 2 degrees with a sound;
        // any mode but 0 ends it. [fr] Once a 30 FPS frame (km_fps60_tick_only_s0_606: the timer reads 0 on the other
        // updates): at 60 it played its sound twice a 30 FPS frame (Dec 10, claude/suspicions-map.md). The jitter itself
        // was right already: the roll pairing gives the second update the tick's number.
        template <class Env>
        bool shakePart(Env &env, R5900Context *ctx)
        {
            constexpr uint32_t kTimer = 0x606u, kRest = 0x608u, kRotX = 0x100u; // short, float; of the part
            Prop<Env> h(env, ctx, 0x40u);
            if (!h.enter(kRest + 4u, 0x40u))
                return false;
            const auto timer = h.template field<int16_t>(kTimer);
            const auto rest = h.template field<float>(kRest);
            if (timer == 0 || h.held()) // [fr]
                return h.leave();
            if (h.obj().mode() == 0u)
            {
                h.countDown(timer); // [fr]
                h.call(kSeCall, 0x17AF08u, {word(kSoundManager), word(2u), word(0x1Eu), word(0xFFFFFFFFu), word(0xFFFFFFFFu), word(0u), word(0u)});
            }
            else
                timer = 0;
            const uint32_t part = h.obj().partNum() != 0u ? h.template mem<uint32_t>(h.obj().children()) : 0u;
            if (part == 0u)
                return h.leave();
            if (timer == 0)
            {
                h.template mem<float>(part + kRotX) = static_cast<float>(rest);
                return h.leave();
            }
            h.call(kRand, 0x17AF58u, {});
            const float jitter = fmul(fadd(h.f0(), h.f0()), 0.0174532924f); // 1 degree
            h.template mem<float>(part + kRotX) = fadd(rest, jitter);
            return h.leave();
        }

        // cOmBase_shakeHeight: pos.y shakes by up to 0.015.
        template <class Env>
        bool shakeHeight(Env &env, R5900Context *ctx)
        {
            constexpr uint32_t kTimer = 0x600u, kRest = 0x604u; // short, float
            Prop<Env> h(env, ctx, 0x20u);
            if (!h.enter(kRest + 4u, 0x20u))
                return false;
            const auto timer = h.template field<int16_t>(kTimer);
            if (timer <= 0)
                return h.leave();
            h.countDown(timer); // [fr]
            float jitter = 0.0f;
            const bool last = timer == 0;
            if (!last)
            {
                h.call(kRand, 0x1810D4u, {});
                jitter = fmul(h.f0(), 0.0149999997f);
            }
            const float rest = h.template field<float>(kRest);
            h.template mem<float>(h.obj().pos() + 4u) = last ? rest : fadd(rest, jitter);
            return h.leave();
        }

        // A leaf: no fiber, sp isn't moved.
        void addLeaf(const char *name, uint32_t address, bool (*real)(RealEnv &, R5900Context *), bool (*shadow)(ShadowEnv &, R5900Context *))
        {
            NativeFunction fn = handlerNative(name, address, kLeafSize, "om_ticks", true, real, shadow);
            fn.flags = NativeFunction::kRenderPath;
            kamite::native::registerFunction(fn);
        }
        void add(const char *name, uint32_t address, uint32_t size, bool (*real)(RealEnv &, R5900Context *), bool (*shadow)(ShadowEnv &, R5900Context *))
        {
            kamite::native::registerFunction(handlerNative(name, address, size, "om_ticks", true, real, shadow));
        }
        template <int... I>
        void addRecoils(std::integer_sequence<int, I...>)
        {
            (addLeaf(kRecoils[I].name, kRecoils[I].address, &hitRecoil<RealEnv, I>, &hitRecoil<ShadowEnv, I>), ...);
        }
        template <int... I>
        void addModeTicks(std::integer_sequence<int, I...>)
        {
            (add(kModeTicks[I].name, kModeTicks[I].address, kModeTicks[I].size, &guest::onFiber<&modeTick<RealEnv, I>>, &modeTick<ShadowEnv, I>), ...);
        }
        template <int... I>
        void addShakes(std::integer_sequence<int, I...>)
        {
            (add(kShakes[I].name, kShakes[I].address, 0x158u, &guest::onFiber<&shakeVec<RealEnv, I>>, &shakeVec<ShadowEnv, I>), ...);
        }
    }

    // Family "om_ticks" (KAMITE_NATIVE_OM_TICKS=0 / KAMITE_NATIVE_OFF=om_ticks: the recompiled functions with their hooks).
    // Checked by the fuzzer at both rates (tools/native/fuzz/om_ticks.txt).
    void registerOmTickNatives()
    {
        addRecoils(std::make_integer_sequence<int, static_cast<int>(std::size(kRecoils))>{});
        addLeaf("func_00194CB0", 0x194CB0u, &phaseWait<RealEnv>, &phaseWait<ShadowEnv>);
        addModeTicks(std::make_integer_sequence<int, static_cast<int>(std::size(kModeTicks))>{});
        addShakes(std::make_integer_sequence<int, static_cast<int>(std::size(kShakes))>{});
        add("func_0017AEB0", 0x17AEB0u, 0x160u, &guest::onFiber<&shakePart<RealEnv>>, &shakePart<ShadowEnv>);
        add("cOmBase_shakeHeight", 0x1810A0u, 0x78u, &guest::onFiber<&shakeHeight<RealEnv>>, &shakeHeight<ShadowEnv>);
    }
}
