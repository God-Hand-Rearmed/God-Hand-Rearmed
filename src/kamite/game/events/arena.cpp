// The coliseum's fight, its rings' wave directors, the dog race and three small counters, native (Native 60 FPS, family
// "arena"). From the decomp:
//
//     ColiseumBattle_Update (001eed00.c), ColiseumBattle_StepUiIntro (0017df88.c)       a fight from its opening fade to its end
//     ArenaEm_step*, ColiseumWaveDirectorB, func_001F0A28 .. 1F1EE0                     a ring's director: when the next enemy comes
//     func_001F20F8 (the endless ring's groups), ArenaEm_stepBossIntro (001b0d30.c)     two directors of their own
//     DogRace: func_001EB030 (the result), DogRace_startDogs, func_001ED848 (the 3-2-1)
//     func_001FDFD8 (the damage manager's hit stop), cEm00_stepCountedPause, cEm00_stepHitStun
//
// The object in a0 is a manager (ColiseumBattle, DogRace, cDamageManage), so the fields are read by offset.
// Frame-rate lines are marked [fr] (kamite/game/handler.h has each rule and the hook it stands for): the counters step once
// a 30 FPS frame. At 30 they are the decomp's lines.

#include "kamite/game/handler.h"

namespace kamite::game::events
{
    namespace
    {
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        // The coliseum's callees (the decomp's names).
        constexpr uint32_t kInitPlBar = 0x1434A8u;        // cCockPlBar_initData(&Cockpit->plBar)
        constexpr uint32_t kLayerCollEnable = 0x133330u;  // cCollisionScroll_SetLayerCollEnable(&D_005CAE50, layer, on)
        constexpr uint32_t kDisplayLayer = 0x2DB2B0u;     // displayScrollLayer(layer, on)
        constexpr uint32_t kPlaceEffect = 0x1F0498u;      // func_001F0498(self, id, vec, f12)
        constexpr uint32_t kCreateGives = 0x1EFFF8u;      // GiveOwner_createGiveVolumes(self)
        constexpr uint32_t kFadeStart = 0x307208u;        // classFADE_start(fade, 0, 10, 0, from, to, 15)
        constexpr uint32_t kFadeKill = 0x3076E0u;         // classFADE_kill(fade)
        constexpr uint32_t kHideAll = 0x1F2CF0u;          // CustomIDOwner_hideAll(ui)
        constexpr uint32_t kPlCtrlOff = 0x1EFE70u;        // ColiseumBattle_PlCtrlOff(self, off)
        constexpr uint32_t kCountLive = 0x1EF8B8u;        // ColiseumBattle_CountLiveEnemies(self)
        constexpr uint32_t kShowNumber = 0x1F2B28u;       // CustomID_setNumberAndShow(ui, n, on)
        constexpr uint32_t kGetPlayer = 0x2DB6B0u;        // Getplayer()
        constexpr uint32_t kUpdateCountdown = 0x1EFD70u;  // ColiseumBattle_UpdateCountdown(self, on)
        constexpr uint32_t kFindNearEnemy = 0x1F03E8u;    // ColiseumBattle_findNearEnemy(self)
        constexpr uint32_t kNoOp = 0x1F0490u;             // NoOp_1F0490(self)
        constexpr uint32_t kUiMove = 0x1F28F0u;           // func_001F28F0(ui)
        constexpr uint32_t kUiDraw = 0x1F2990u;           // func_001F2990(ui)
        constexpr uint32_t kUiIntro = 0x1F3260u;          // func_001F3260(ui)
        constexpr uint32_t kDefeatAll = 0x1EF978u;        // ColiseumBattle_DefeatAllEnemies(self)
        constexpr uint32_t kSetEm = 0x2952D0u;            // cEmSetParam_setEm(&D_00586AB0, entry)
        constexpr uint32_t kStartAction = 0x295CE8u;      // cEmWrap_StartAction(wrap)
        constexpr uint32_t kClearDead = 0x2BF078u;        // cRoomSave_clearEmDeadFlag(&D_005E8658, entry)
        constexpr uint32_t kGetVitalMax = 0x295E00u;      // cEmWrap_GetVitalMax(wrap)
        constexpr uint32_t kGetVital = 0x295DC8u;         // cEmWrap_GetVital(wrap)
        constexpr uint32_t kStartSoftEvent = 0x2C39B0u;   // cScenario_startSoftEvent(scenario, 0)
        constexpr uint32_t kEndSoftEvent = 0x2C3C10u;     // cScenario__endSoftEvent(scenario)
        constexpr uint32_t kSetSuspend = 0x295BC0u;       // cEmWrap_setSuspend(wrap, 0)
        constexpr uint32_t kGetEm = 0x290868u;            // cEmManage_GetEm(&D_005864F0, entry)
        constexpr uint32_t kSetSeparate = 0x2761D0u;      // cEm00_setEm65Separate(enemy)
        // The dog race's.
        constexpr uint32_t kAimCamera = 0x1EB718u;        // func_001EB718(self, eye, target)
        constexpr uint32_t kDogWins = 0x1B20A8u;          // cOm71_SetMotion100(dog)
        constexpr uint32_t kDogLoses = 0x1B20E0u;         // cOm71_SetMotion102(dog)
        constexpr uint32_t kDogRuns = 0x1B1F58u;          // cOm71_SetMotionRun(dog)
        constexpr uint32_t kSetMotionStep = 0x158288u;    // SetMotionStep(dog, f12)
        constexpr uint32_t kShowPayout = 0x1EE2A8u;       // func_001EE2A8(list, number)
        constexpr uint32_t kShowGold = 0x1EE2C8u;         // func_001EE2C8(list, number)
        constexpr uint32_t kShowList = 0x1EE2E8u;         // func_001EE2E8(list, 1, won)
        constexpr uint32_t kMarkRow = 0x1EE6C8u;          // func_001EE6C8(list, row)
        constexpr uint32_t kBobMark = 0x1EE730u;          // func_001EE730(list, 1)
        constexpr uint32_t kSetRow = 0x1EE5F0u;           // CustomIDWork_setSlotMessAndPosY(list, row, dog, message)
        constexpr uint32_t kListMove = 0x1EDF80u;         // func_001EDF80(list)
        constexpr uint32_t kListDraw = 0x1EDFD8u;         // func_001EDFD8(list)
        constexpr uint32_t kGetGold = 0x1FA710u;          // cCoreSave_getGold(&D_00569B70)
        constexpr uint32_t kAddGold = 0x1FA750u;          // cCoreSave_addGold(&D_00569B70, gold, 0)
        constexpr uint32_t kInitAddGold = 0x1FA820u;      // cCoreSave_initAddGold(&D_00569B70)
        constexpr uint32_t kBgmEvent = 0x2D1610u;         // cSnd_BgmEventStart(&D_005FEE00, event, 0, 0)
        constexpr uint32_t kSeCall = 0x2CB968u;           // cSnd_SeCall(&D_005FEE00, slot, key, position, 0, 0)
        constexpr uint32_t kColorAnim = 0x2D68D8u;        // CustomIDWork_SetColorAnimNormal_2D68D8(elem, from, to, frames)
        constexpr uint32_t kScaleAnim = 0x2D6968u;        // CustomIDWork_SetScaleAnimNormal(elem, frames, f12 from, f13 to)
        constexpr uint32_t kSetDisp = 0x2D6490u;          // CustomIDWork_SetDisp(elem, on)
        constexpr uint32_t kHideIcons = 0x1ED7E0u;        // Panel_hideIcons(panel)
        // The counters'.
        constexpr uint32_t kSeCallAt = 0x2CBA48u;         // cSnd_SeCall_2CBA48(&D_005FEE00, 2, 8, self, 0, 0, 0, 0)
        constexpr uint32_t kSetMotion = 0x2A8578u;        // func_002A8578(self, motion, 0, 0, 0, 0, f12)
        constexpr uint32_t kMoveMotion = 0x157C18u;       // moveMotion(self): nonzero at the motion's end
        constexpr uint32_t kSnapTrail = 0x1FCEB0u;        // Trail_snapToSources(give)
        constexpr uint32_t kResetFlash = 0x1FD448u;       // FlashDriver_resetFlash(take)
        constexpr uint32_t kMoveGive = 0x1FCF20u;         // func_001FCF20(give)
        constexpr uint32_t kMoveTake = 0x1FD528u;         // NoOp_1FD528(take)
        constexpr uint32_t kUpdateFlash = 0x1FD770u;      // cDamageUnit_UpdateDamageCollFlash(unit)

        // The globals.
        constexpr uint32_t kLayers = 0x5CAE50u, kFade = 0x747470u, kEmSetParam = 0x586AB0u, kEmManage = 0x5864F0u;
        constexpr uint32_t kRoomSave = 0x5E8658u, kCoreSave = 0x569B70u, kSnd = 0x5FEE00u;
        constexpr uint32_t kCockpit = 0x3BD6E8u;      // the cockpit (cCockPlBar at +0x460)
        constexpr uint32_t kRingStart = 0x3BE570u;    // D_003BE570[ring]: {short delta, short index, function}, the ring's set-up
        constexpr uint32_t kRingDirector = 0x3BE710u; // D_003BE710[ring]: its wave director, every frame of the fight
        constexpr uint32_t kScenario = 0x3C2F84u;     // D_003C2F84
        constexpr uint32_t kEmSetHold = 0x586AA5u;    // D_00586AA5: byte (1 at time up, 0 as func_001F0A28 sends an enemy in)
        constexpr uint32_t kRingFlags = 0x568240u;    // D_00568240
        constexpr uint32_t kShowFlags = 0x747A84u;    // D_00747A84 (bit 6: the enemies-left number is hidden)
        constexpr uint32_t kWorkFlags = 0x747A24u;    // gameWork.flags
        constexpr uint32_t kDispFlags = 0x747A80u;    // D_007474A0.flags5E0
        constexpr uint32_t kMenuTrigger = 0x747640u;  // D_007474A0.trg: the menu keys pressed this frame, 64 bits
        constexpr uint32_t kSubCamera = 0x5CAFF0u;    // D_005CAFF0 (its eye at +0x210)
        constexpr uint32_t kBlack = 0xFF000000u;

        // ColiseumBattle, the same offsets in its ArenaEm views.
        constexpr uint32_t kMode = 0x4u, kState = 0x8u, kSub = 0xCu, kTimer = 0x10u, kFlags = 0x54u, kUi = 0x60u;
        constexpr uint32_t kRingNo = 0xB60u;    // ring.ringNo: short
        constexpr uint32_t kToDefeat = 0xB6Au;  // ring.unk0A: short, the enemies to defeat
        constexpr uint32_t kTimeLimit = 0xB6Cu; // ring.timeLimit
        constexpr uint32_t kDefeated = 0xB88u, kEnemyNum = 0xB8Cu, kGroup = 0xB90u, kWaveStep = 0xB94u;
        constexpr uint32_t kClock = 0xB98u;     // float: the fight's time left
        constexpr uint32_t kWaveTimer = 0xBA0u;
        constexpr uint32_t kColiseumSize = 0xBB0u; // what is read here

        // DogRace (its step / phase / wait are kMode / kState / kTimer).
        constexpr uint32_t kPayoutSteps = 0x58u, kDogs = 0x5Cu, kRank = 0x19Cu, kPicked = 0x1B4u, kBet = 0x1B8u, kPayout = 0x1C0u;
        constexpr uint32_t kCamera = 0x200u, kList = 0x1B90u, kDogNum = 5u, kDogSize = 0x40u;
        constexpr uint32_t kDogNo = 0x4u, kDogMessage = 0x8u, kDogDelay = 0xCu, kDogSpeed = 0x10u, kDogOdds10 = 0x2Cu, kDogFlags = 0x30u; // of a DogRaceDog
        constexpr uint32_t kDogRaceSize = 0x204u;

        template <class Env>
        struct Event : Handler<Env> // PLANTS FROM HERE
        {
            using H = Handler<Env>;
            using H::H, H::call, H::s, H::self, H::env, H::ctx;

            view::Field<Env, int32_t> i32(uint32_t offset) const { return this->template field<int32_t>(offset); }
            view::Field<Env, uint32_t> u32(uint32_t offset) const { return this->template field<uint32_t>(offset); }
            view::Field<Env, int16_t> i16(uint32_t offset) const { return this->template field<int16_t>(offset); }
            view::Field<Env, uint32_t> word32(uint32_t address) const { return this->template mem<uint32_t>(address); }
            Arg part(uint32_t offset) const { return word(self + offset); } // a part of the object
            Arg result() const { return Arg{ee::u64(ctx, ee::v0)}; }        // a callee's result passed on

            void next(uint32_t step) { i32(step) += 1; }

            // A g++ 2.x method entry {short delta, short index, function}: function(self + delta)
            void method(uint32_t entry, uint32_t ra)
            {
                const int16_t delta = this->template mem<int16_t>(entry);
                ee::setS32(ctx, ee::a0, self + static_cast<uint32_t>(static_cast<int32_t>(delta)));
                env.callGuest(ctx, word32(entry + 4u), kamite::native::Ra{ra}, true, 1, 0);
            }
            void fadeStart(uint32_t from, uint32_t to, uint32_t ra)
            {
                call(kFadeStart, ra, {word(kFade), word(0u), word(10u), word(0u), word(from), word(to), word(15u)});
            }
            bool fadeDone() const { return (this->template mem<uint8_t>(kFade + 0x1Cu) & 4u) != 0u; }

            // true once the wait is over
            bool waited(uint32_t timer)
            {
                if (i32(timer) == 0)
                    return true;
                this->countDown(i32(timer)); // [fr]
                return false;
            }

            // Enemy `entry` comes in: setEm, then StartAction through a cEmWrap at sp + `wrap`.
            void sendIn(uint32_t entry, uint32_t wrap, uint32_t raSet, uint32_t raStart)
            {
                this->template local<uint8_t>(wrap) = static_cast<uint8_t>(entry);
                call(kSetEm, raSet, {word(kEmSetParam), word(entry)});
                call(kStartAction, raStart, {word(this->localAddress(wrap))});
                i32(kEnemyNum) += 1;
            }
        };

        // ---- the coliseum ----

        // func_001F28F0 / 1F2990 after every state
        template <class Env>
        void coliseumUi(Event<Env> &e, uint32_t ra)
        {
            e.call(kNoOp, ra, {e.s()});
            e.call(kUiMove, ra + 8u, {e.part(kUi)});
            e.call(kUiDraw, ra + 16u, {e.part(kUi)});
        }

        template <class Env>
        void ringSetUp(Event<Env> &e) // state 0
        {
            e.call(kInitPlBar, 0x1EED58u, {word(e.word32(kCockpit) + 0x460u)});
            e.i32(kGroup) = 0;
            for (uint32_t layer = 1u; layer <= 4u; ++layer)
                e.call(kLayerCollEnable, 0x1EED5Cu + 16u * layer, {word(kLayers), word(layer), word(0u)});
            e.call(kDisplayLayer, 0x1EEDA8u, {word(4u), word(0u)});
            e.call(kLayerCollEnable, 0x1EEDB8u, {word(kLayers), word(5u), word(0u)});
            e.call(kLayerCollEnable, 0x1EEDC8u, {word(kLayers), word(6u), word(0u)});
            e.method(kRingStart + 8u * static_cast<uint32_t>(static_cast<int32_t>(e.i16(kRingNo))), 0x1EEDF0u);
            const int32_t ring = e.i16(kRingNo);
            if (ring == 0x16)
            {
                e.setLocalVec(0u, 0.0f, 0.0f, 0.0f, 1.0f);
                e.call(kPlaceEffect, 0x1EEE58u, {e.s(), word(0x37Bu), word(e.localAddress(0u))}, {0.0f});
            }
            else if (ring == 0x12 || ring == 0x2B)
            {
                e.call(kLayerCollEnable, 0x1EEE6Cu, {word(kLayers), word(4u), word(1u)});
                e.call(kDisplayLayer, 0x1EEE78u, {word(4u), word(1u)});
            }
            if ((e.u32(kFlags) & 8u) != 0u)
                e.call(kCreateGives, 0x1EEE94u, {e.s()});
            e.fadeStart(kBlack, 0u, 0x1EEEB8u);
            e.next(kState);
        }

        template <class Env>
        void fight(Event<Env> &e) // state 4
        {
            const uint32_t alive = e.call(kCountLive, 0x1EEF74u, {e.s()});
            e.u32(kDefeated) = e.u32(kEnemyNum) - alive;
            const uint32_t left = static_cast<uint32_t>(static_cast<int32_t>(e.i16(kToDefeat))) - e.u32(kDefeated);
            const bool hidden = (e.word32(kShowFlags) & 0x40u) != 0u;
            e.call(kShowNumber, hidden ? 0x1EEFA8u : 0x1EEFC4u, {e.part(kUi), word(left), word(hidden ? 0u : 1u)});
            e.method(kRingDirector + 8u * static_cast<uint32_t>(static_cast<int32_t>(e.i16(kRingNo))), 0x1EEFECu);
            const uint32_t player = e.call(kGetPlayer, 0x1EEFF4u, {});
            if (player == 0u || e.template mem<int16_t>(player + 0x54Au) == 0) // his health
                return;
            const bool won = e.i32(kDefeated) >= e.i16(kToDefeat);
            const auto hitFlash = e.template mem<float>(player + 0x54Cu);
            if (e.i32(kTimeLimit) == 0)
            {
                if (!won)
                    return;
                e.call(kPlCtrlOff, 0x1EF0BCu, {e.s(), word(1u)});
                hitFlash = 1800.0f;
                e.i32(kTimer) = 60;
                e.next(kState);
            }
            else if (feq(e.template field<float>(kClock), 0.0f)) // time up
            {
                e.call(kPlCtrlOff, 0x1EF078u, {e.s(), word(1u)});
                e.template mem<uint8_t>(kEmSetHold) = uint8_t{1};
                hitFlash = 1800.0f;
                e.i32(kState) += 2;
            }
            else if (won)
            {
                e.call(kPlCtrlOff, 0x1EF050u, {e.s(), word(1u)});
                e.i32(kTimer) = 60;
                e.next(kState);
            }
            else
                e.call(kUpdateCountdown, 0x1EF068u, {e.s(), word(1u)});
        }

        template <class Env>
        void leaveFight(Event<Env> &e, int32_t mode)
        {
            e.i32(kMode) = mode;
            e.u32(kFlags) = e.u32(kFlags) | 4u; // COLISEUM_FLAG_CTRL_OFF
            e.i32(kState) = 0;
            e.i32(kSub) = 0;
        }

        template <class Env>
        bool coliseumUpdate(Env &env, R5900Context *ctx) // ColiseumBattle_Update
        {
            Event<Env> e(env, ctx, 0x50u);
            if (!e.enter(kColiseumSize, 0x50u))
                return false;
            switch (e.u32(kState))
            {
            case 0:
                ringSetUp(e);
                break;
            case 1: // the opening fade
                if (e.fadeDone())
                {
                    e.call(kFadeKill, 0x1EEEE4u, {word(kFade)});
                    e.i32(kTimer) = 30;
                    e.next(kState);
                }
                break;
            case 2:
                if (e.waited(kTimer)) // [fr]
                {
                    e.call(kHideAll, 0x1EEF24u, {e.part(kUi)});
                    e.i32(kTimer) = 60;
                    e.next(kState);
                }
                break;
            case 3:
                if (e.waited(kTimer)) // [fr]
                {
                    e.call(kPlCtrlOff, 0x1EEF64u, {e.s(), word(0u)});
                    e.next(kState);
                }
                break;
            case 4:
                fight(e);
                break;
            case 5:
                if (e.waited(kTimer)) // [fr]
                    leaveFight(e, 1);
                break;
            case 6:
                leaveFight(e, 3);
                break;
            default:
                break;
            }
            if ((e.u32(kFlags) & 8u) != 0u)
                e.call(kFindNearEnemy, 0x1EF148u, {e.s()});
            coliseumUi(e, 0x1EF154u);
            return e.leave();
        }

        template <class Env>
        bool coliseumIntro(Env &env, R5900Context *ctx) // ColiseumBattle_StepUiIntro
        {
            Event<Env> e(env, ctx, 0x30u);
            if (!e.enter(kColiseumSize, 0x30u))
                return false;
            const int32_t state = e.i32(kState);
            if (state == 0)
            {
                e.call(kUiIntro, 0x1EF788u, {e.part(kUi)});
                e.i32(kTimer) = 60;
                e.next(kState);
            }
            else if (state == 1 && e.waited(kTimer)) // [fr]
            {
                e.word32(kWorkFlags) = e.word32(kWorkFlags) | 8u;
                e.next(kState);
            }
            coliseumUi(e, 0x1EF7ECu);
            return e.leave();
        }

        // A ring's wave director: step 0 defeats whoever is there and sets the timer; each later step sends one enemy in when its
        // wait is over.
        enum class Until : uint8_t
        {
            TimerOut,     // the timer ran down
            NoneAliveOr,  // nobody is left, or the timer ran down
            TwoDownOr,    // two are defeated, or the timer ran down
            NoneAliveUpTo // nobody is left, or the timer counted up to `limit`
        };
        struct Waves
        {
            uint32_t address, size, frame;
            Until until;
            int32_t start;      // step 0's timer (and each later step's, when `again`)
            int32_t limit;      // NoneAliveUpTo
            int32_t steps;      // the last step that sends an enemy in
            uint32_t entry;     // step 1's enemy entry; the next steps' follow it
            int32_t againUpTo;  // the steps up to this one set the timer again
            bool askAlways;     // the enemies are counted even when the timer is out
            bool clearHold;     // D_00586AA5 = 0 first
            uint32_t defeatRa;  // step 0's call
            uint32_t countRa, countStride; // step 1's CountLiveEnemies call, and the next steps' distance
            uint32_t setRa, setStride;     // ... setEm call (StartAction's is 8 further)
        };
        constexpr Waves kWaves[] = {
            {0x1F0538u, 0xB8u, 0x30u, Until::NoneAliveOr, 300, 0, 1, 2u, 0, true, false, 0x1F056Cu, 0x1F058Cu, 0u, 0x1F05B8u, 0u},
            {0x1F07C0u, 0xB0u, 0x30u, Until::TwoDownOr, 600, 0, 1, 0u, 0, false, false, 0x1F07F4u, 0u, 0u, 0x1F0838u, 0u},
            {0x1F0A28u, 0x1D0u, 0x30u, Until::TimerOut, 240, 0, 7, 1u, 7, false, true, 0x1F0A68u, 0u, 0u, 0x1F0BB8u, 0u},
            {0x1F0E18u, 0x220u, 0x30u, Until::NoneAliveUpTo, 0, 600, 7, 1u, 7, false, false, 0x1F0E58u, 0x1F0E84u, 0x38u, 0x1F0FF8u, 0u},
            {0x1F15C0u, 0x118u, 0x40u, Until::NoneAliveUpTo, 0, 600, 2, 1u, 2, false, false, 0x1F1614u, 0x1F1640u, 0x30u, 0x1F1690u, 0u},
            {0x1F1B20u, 0x128u, 0x40u, Until::NoneAliveUpTo, 0, 750, 2, 1u, 1, false, false, 0x1F1B74u, 0x1F1BA0u, 0x4Cu, 0x1F1BBCu, 0x4Cu},
            {0x1F1C50u, 0xB0u, 0x30u, Until::TwoDownOr, 1800, 0, 1, 1u, 0, false, false, 0x1F1C84u, 0u, 0u, 0x1F1CC8u, 0u},
            {0x1F1EE0u, 0x210u, 0x30u, Until::NoneAliveOr, 360, 0, 7, 1u, 7, false, false, 0x1F1F20u, 0x1F1F4Cu, 0x34u, 0x1F20A8u, 0u},
        };

        // Is step `step`'s wait over? If not, its timer steps.
        template <class Env>
        bool waveDue(Event<Env> &e, const Waves &w, uint32_t step)
        {
            const auto timer = e.i32(kWaveTimer);
            const auto noneAlive = [&] { return e.call(kCountLive, w.countRa + (step - 1u) * w.countStride, {e.s()}) == 0u; };
            bool due = false;
            switch (w.until)
            {
            case Until::TimerOut:
                due = timer == 0;
                break;
            case Until::NoneAliveOr:
                due = w.askAlways ? noneAlive() || timer == 0 : timer == 0 || noneAlive();
                break;
            case Until::TwoDownOr:
                due = e.i32(kDefeated) >= 2 || timer == 0;
                break;
            case Until::NoneAliveUpTo:
                due = timer >= w.limit || noneAlive();
                break;
            }
            if (due)
                return true;
            if (w.until == Until::NoneAliveUpTo)
                e.countUp(timer); // [fr]
            else
                e.countDown(timer); // [fr]
            return false;
        }

        template <class Env, int W>
        bool waveDirector(Env &env, R5900Context *ctx)
        {
            constexpr const Waves &w = kWaves[W];
            Event<Env> e(env, ctx, w.frame);
            if (!e.enter(kColiseumSize, w.frame))
                return false;
            const int32_t step = e.i32(kWaveStep);
            if (step == 0)
            {
                e.call(kDefeatAll, w.defeatRa, {e.s()});
                e.i32(kWaveTimer) = w.start;
                e.next(kWaveStep);
            }
            else if (step > 0 && step <= w.steps && waveDue(e, w, static_cast<uint32_t>(step)))
            {
                const uint32_t n = static_cast<uint32_t>(step) - 1u, ra = w.setRa + n * w.setStride;
                if (w.clearHold)
                    e.template mem<uint8_t>(kEmSetHold) = uint8_t{0};
                e.sendIn(w.entry + n, 0u, ra, ra + 8u);
                if (step <= w.againUpTo)
                    e.i32(kWaveTimer) = w.start;
                e.next(kWaveStep);
            }
            return e.leave();
        }

        // func_001F20F8, a ring whose four groups come round until enough are defeated: 45 frames after the last one falls the
        // next group is sent in, its dead flags cleared first.
        struct Group
        {
            uint32_t first, count; // enemy entries
            uint32_t wrap[3];      // each one's cEmWrap on the stack
            uint32_t clearRa, setRa;
        };
        constexpr Group kGroups[4] = {
            {10u, 3u, {0x00u, 0x10u, 0x20u}, 0x1F21F4u, 0x1F2228u},
            {3u, 3u, {0x00u, 0x30u, 0x40u}, 0x1F2294u, 0x1F22C8u},
            {6u, 3u, {0x00u, 0x10u, 0x50u}, 0x1F2334u, 0x1F2368u},
            {9u, 1u, {0x00u, 0x00u, 0x00u}, 0x1F23D0u, 0x1F23E8u},
        };
        constexpr uint32_t kLastStartRa = 0x1F23F4u; // every group's last StartAction is this call

        template <class Env>
        void sendGroup(Event<Env> &e, const Group &g)
        {
            for (uint32_t i = 0u; i < g.count; ++i)
                e.call(kClearDead, g.clearRa + 12u * i, {word(kRoomSave), word(g.first + i)});
            for (uint32_t i = 0u; i < g.count; ++i)
            {
                const uint32_t ra = g.setRa + 0x28u * i;
                e.sendIn(g.first + i, g.wrap[i], ra, i + 1u == g.count ? kLastStartRa : ra + 8u);
            }
        }

        template <class Env>
        bool groupDirector(Env &env, R5900Context *ctx)
        {
            Event<Env> e(env, ctx, 0x90u);
            if (!e.enter(kColiseumSize, 0x90u))
                return false;
            const int32_t step = e.i32(kWaveStep);
            if (step == 0)
            {
                e.call(kDefeatAll, 0x1F2130u, {e.s()});
                e.word32(kRingFlags) = e.word32(kRingFlags) | 6u;
                e.i32(kWaveTimer) = 45;
                e.next(kWaveStep);
            }
            else if (step == 1 && e.i32(kDefeated) < e.i16(kToDefeat) && e.call(kCountLive, 0x1F2170u, {e.s()}) == 0u &&
                     e.waited(kWaveTimer)) // [fr]
            {
                e.i32(kWaveTimer) = 45;
                e.next(kGroup);
                if (e.i32(kGroup) >= 4)
                    e.i32(kGroup) = 0;
                const int32_t group = e.i32(kGroup);
                if (group >= 0)
                    sendGroup(e, kGroups[group]);
            }
            return e.leave();
        }

        // ArenaEm_stepBossIntro: the boss (enemy entry 0) at half its health or less splits in a soft event of 191 frames.
        template <class Env>
        bool bossSplit(Env &env, R5900Context *ctx)
        {
            Event<Env> e(env, ctx, 0x40u);
            if (!e.enter(kColiseumSize, 0x40u))
                return false;
            const auto entry = e.template local<uint8_t>(0u); // a cEmWrap
            const Arg wrap = word(e.localAddress(0u));
            entry = uint8_t{0};
            const int32_t step = e.i32(kWaveStep);
            if (step == 0)
            {
                e.call(kDefeatAll, 0x1F2598u, {e.s()});
                e.next(kWaveStep);
            }
            else if (step == 1)
            {
                const int32_t most = static_cast<int32_t>(e.call(kGetVitalMax, 0x1F25A8u, {wrap}));
                const uint32_t vital = e.call(kGetVital, 0x1F25B4u, {wrap});
                if (static_cast<int32_t>(vital) > 0 && most >= static_cast<int32_t>(vital * 2u))
                {
                    e.call(kStartSoftEvent, 0x1F25D8u, {word(e.word32(kScenario)), word(0u)});
                    e.call(kSetSuspend, 0x1F25E4u, {wrap, word(0u)});
                    e.call(kGetEm, 0x1F25F4u, {word(kEmManage), word(uint32_t{entry})});
                    e.call(kSetSeparate, 0x1F25FCu, {e.result()});
                    e.i32(kWaveTimer) = 191;
                    e.next(kWaveStep);
                }
            }
            else if (step == 2 && e.waited(kWaveTimer)) // [fr]
            {
                e.call(kEndSoftEvent, 0x1F2620u, {word(e.word32(kScenario))});
                e.next(kWaveStep);
            }
            return e.leave();
        }

        // ---- the dog race ----

        template <class Env>
        struct Race : Event<Env>
        {
            using E = Event<Env>;
            using E::E, E::call, E::s, E::self, E::env, E::i32, E::u32, E::word32, E::part, E::result, E::next;

            uint32_t dogObj(uint32_t n) const { return u32(kDogs + n * kDogSize); } // a cOm71, or 0
            uint32_t picked() const { return u32(kPicked); }
            uint32_t dogNo(uint32_t dog) const { return this->template mem<uint8_t>(dog + kDogNo); }
            void orWord(uint32_t address, uint32_t bits) const { word32(address) = word32(address) | bits; }
            void copyXyz(uint32_t to, uint32_t from) const // CVEC_ASSIGN
            {
                if (to != from)
                    for (uint32_t i = 0u; i < 12u; i += 4u)
                        word32(to + i) = uint32_t{word32(from + i)};
            }
            void showGold(uint32_t ra) // and the payout (two calls back from `ra`, the last one's)
            {
                call(kShowPayout, ra - 20u, {part(kList), word(u32(kPayout))});
                call(kGetGold, ra - 12u, {word(kCoreSave)});
                call(kShowGold, ra, {part(kList), result()});
            }

            void placePicked(uint32_t i) // the picked dog on its spot, shown
            {
                const uint32_t v = this->localAddress(0u);
                this->storeVec(v, this->loadVec(0x5681E0u));
                if (dogObj(i) != 0u)
                    copyXyz(word32(dogObj(i) + 0xF0u), v);
                this->storeVec(v, this->loadVec(0x5681F0u));
                if (dogObj(picked()) != 0u)
                    copyXyz(dogObj(picked()) + 0x100u, v);
                if (const uint32_t dog = dogObj(picked()); dog != 0u)
                    word32(dog + 0x250u) = word32(dog + 0x250u) & ~2u;
                if (const uint32_t dog = dogObj(picked()); dog != 0u)
                    orWord(dog + 0x600u, 4u);
                orWord(dogObj(picked()) + 0x600u, 0x80u); // COM71_F_NO_NULL_SPEED
            }
            void winOrLose(uint32_t i)
            {
                if (u32(kRank + 4u * i) == 0u)
                    return;
                const bool won = dogNo(u32(kRank)) == picked();
                const uint32_t dog = dogObj(picked());
                if (dog != 0u)
                    call(won ? kDogWins : kDogLoses, won ? 0x1EB250u : 0x1EB2CCu, {word(dog)});
                i32(kPayout) = won ? static_cast<int32_t>(u32(kDogs + picked() * kDogSize + kDogOdds10) * u32(kBet)) / 10 : 0;
                showGold(won ? 0x1EB29Cu : 0x1EB2F0u);
                call(kShowList, won ? 0x1EB2ACu : 0x1EB300u, {part(kList), word(1u), word(won ? 1u : 0u)});
            }
            void showResult() // phase 0
            {
                orWord(kDispFlags, 0xDE200000u);
                this->storeVec(this->localAddress(0u), this->loadVec(0x568200u));
                this->storeVec(this->localAddress(16u), this->loadVec(0x568210u));
                call(kAimCamera, 0x1EB114u, {s(), word(this->localAddress(0u)), word(this->localAddress(16u))});
                for (uint32_t i = 0u; i < kDogNum; ++i)
                {
                    if (i != 0u)
                        backEdge(env);
                    if (i == picked())
                    {
                        placePicked(i);
                        winOrLose(i);
                    }
                    else if (dogObj(i) != 0u)
                        orWord(dogObj(i) + 0x250u, 2u); // hidden
                }
                for (uint32_t row = 0u; row < kDogNum; ++row)
                {
                    if (dogNo(u32(kRank + 4u * row)) == picked())
                    {
                        call(kMarkRow, 0x1EB370u, {part(kList), word(row)});
                        call(kBobMark, 0x1EB37Cu, {part(kList), word(1u)});
                        break;
                    }
                    backEdge(env);
                }
                for (uint32_t row = 0u; row < kDogNum; ++row)
                {
                    if (row != 0u)
                        backEdge(env);
                    if (const uint32_t dog = u32(kRank + 4u * row); dog != 0u)
                        call(kSetRow, 0x1EB3A4u, {part(kList), word(row), word(dogNo(dog)), word(word32(dog + kDogMessage))});
                }
                this->fadeStart(kBlack, 0u, 0x1EB5D0u);
                next(kState);
            }
            void playResult() // phase 1's end
            {
                if (u32(kRank) != 0u)
                {
                    const bool won = dogNo(u32(kRank)) == picked();
                    call(kBgmEvent, won ? 0x1EB420u : 0x1EB460u, {word(kSnd), word(won ? 0x25u : 0x24u), word(0u), word(0u)});
                    call(kSeCall, won ? 0x1EB440u : 0x1EB480u,
                         {word(kSnd), word(0u), word(won ? 0x35u : 0x38u), word(u32(kCamera) + 0x210u), word(0u), word(0u)});
                }
                i32(kTimer) = 60;
                next(kState);
            }
            bool keyPressed() const { return (word32(kMenuTrigger) & 0x30000000u) != 0u; } // MENU_KEY_OK | MENU_KEY_BACK
            void payOut() // phase 3: 10 gold a 30 FPS frame, the rest at once on a press
            {
                const uint32_t steps = u32(kPayoutSteps);
                if (keyPressed() || steps == 0u)
                {
                    call(kAddGold, 0x1EB524u, {word(kCoreSave), word(steps * 10u), word(0u)});
                    call(kInitAddGold, 0x1EB52Cu, {word(kCoreSave)});
                    i32(kPayout) = 0;
                    next(kState);
                }
                else
                {
                    call(kAddGold, 0x1EB550u, {word(kCoreSave), word(10u), word(0u)});
                    i32(kPayout) -= 10;
                    i32(kPayoutSteps) -= 1;
                }
                showGold(0x1EB590u);
            }
            void run()
            {
                switch (u32(kState))
                {
                case 0:
                    showResult();
                    break;
                case 1:
                    if (this->fadeDone())
                        playResult();
                    break;
                case 2:
                    if (const uint32_t left = this->exactLoad(kTimer); left != 0u) // [fr]
                        u32(kTimer) = left - 1u;
                    else
                    {
                        i32(kPayoutSteps) = i32(kPayout) / 10;
                        next(kState);
                    }
                    break;
                case 3:
                    // [fr] the payout rolls once a 30 FPS frame (km_fps60_dograce_payout_gate); a menu command on another update
                    // still pays the rest at once
                    if (!this->held() || (word32(kMenuTrigger) | word32(kMenuTrigger + 4u)) != 0u)
                        payOut();
                    break;
                case 4:
                    if (keyPressed())
                    {
                        this->fadeStart(0u, kBlack, 0x1EB5D0u);
                        next(kState);
                    }
                    break;
                case 5:
                    if (this->fadeDone()) // back to the menu
                    {
                        i32(kState) = 0;
                        i32(kMode) = 3;
                        i32(kSub) = 0;
                    }
                    break;
                default:
                    break;
                }
                call(kListMove, 0x1EB610u, {part(kList)});
                call(kListDraw, 0x1EB618u, {part(kList)});
            }
        };

        template <class Env>
        bool raceResult(Env &env, R5900Context *ctx) // func_001EB030
        {
            Race<Env> r(env, ctx, 0xC0u);
            if (!r.enter(kDogRaceSize, 0xC0u))
                return false;
            r.run();
            return r.leave();
        }

        template <class Env>
        bool startDogs(Env &env, R5900Context *ctx) // DogRace_startDogs: each dog runs once its start delay is over
        {
            Event<Env> e(env, ctx, 0x60u);
            if (!e.enter(kDogRaceSize, 0x60u))
                return false;
            for (uint32_t i = 0u; i < kDogNum; ++i)
            {
                if (i != 0u)
                    backEdge(env);
                const uint32_t dog = kDogs + i * kDogSize;
                if ((e.u32(dog + kDogFlags) & 2u) != 0u) // running
                    continue;
                if (const uint32_t left = e.exactLoad(dog + kDogDelay); left != 0u) // [fr]
                {
                    e.u32(dog + kDogDelay) = left - 1u;
                    continue;
                }
                const float speed = e.template field<float>(dog + kDogSpeed);
                e.u32(dog + kDogFlags) = e.u32(dog + kDogFlags) | 2u;
                e.call(kDogRuns, 0x1EBC28u, {word(e.u32(dog))});
                e.call(kSetMotionStep, 0x1EBC34u, {word(e.u32(dog))}, {speed});
            }
            return e.leave();
        }

        // func_001ED848, the race's 3-2-1 (the panel at DogRace +0x1840): 3, 2, 1 and the start sign, each shown for 30 frames with
        // its sound on the way.
        constexpr uint32_t kPanelStep = 0x348u, kPanelTimer = 0x34Cu, kPanelSize = 0x350u;
        constexpr uint32_t kElem = 0x60u, kElemSize = 0x7Cu;                 // CustomIDWork elem[]
        constexpr uint32_t kClear = 0x00808080u, kShown = 0x80808080u;       // its colour: no alpha, full

        template <class Env>
        struct Panel : Event<Env>
        {
            using E = Event<Env>;
            using E::E, E::call, E::i32, E::word32, E::part, E::next;

            Arg elem(uint32_t n) const { return part(kElem + n * kElemSize); }
            void wait(int32_t frames)
            {
                next(kPanelStep);
                i32(kPanelTimer) = frames;
            }
            void number(uint32_t n, uint32_t ra) // zooms in; `ra`: the first of the three calls'
            {
                call(kColorAnim, ra, {elem(n), word(kClear), word(kShown), word(20u)});
                call(kScaleAnim, ra + 0x1Cu, {elem(n), word(10u)}, {6.0f, 1.5f});
                call(kSetDisp, ra + 0x28u, {elem(n), word(1u)});
                wait(30);
            }
            // false: the wait is over; else a frame of it, with the sound at `soundAt`
            bool counting(int32_t soundAt, uint32_t key)
            {
                if (i32(kPanelTimer) == 0)
                    return false;
                if (i32(kPanelTimer) == soundAt)
                {
                    if (key == 0xB1u)
                        backEdge(this->env); // the call is step 1's
                    call(kSeCall, 0x1EDA34u, {word(kSnd), word(2u), word(key), word(word32(kSubCamera) + 0x210u), word(0u), word(0u)});
                }
                i32(kPanelTimer) -= 1;
                return true;
            }
            bool countingBack() // steps 2 and 3 use step 1's code
            {
                if (i32(kPanelTimer) != 0)
                    backEdge(this->env);
                return counting(15, 0xB0u);
            }
            void run()
            {
                if (this->held() || (this->u32(0u) & 1u) == 0u) // [fr] the whole panel runs once a 30 FPS frame
                    return;
                switch (this->u32(kPanelStep))
                {
                case 0:
                    number(0u, 0x1ED914u);
                    break;
                case 1:
                    if (counting(15, 0xB0u))
                        break;
                    call(kSetDisp, 0x1ED960u, {elem(0u), word(0u)});
                    number(1u, 0x1ED9D0u);
                    break;
                case 2:
                    if (countingBack())
                        break;
                    call(kSetDisp, 0x1EDA54u, {elem(1u), word(0u)});
                    number(2u, 0x1EDAC4u);
                    break;
                case 3:
                    if (countingBack())
                        break;
                    call(kSetDisp, 0x1EDB10u, {elem(2u), word(0u)});
                    call(kSetDisp, 0x1EDB1Cu, {elem(3u), word(1u)});
                    wait(30);
                    break;
                case 4:
                    if (counting(20, 0xB1u))
                        break;
                    call(kColorAnim, 0x1EDBA0u, {elem(3u), word(kShown), word(kClear), word(10u)});
                    wait(10);
                    break;
                case 5:
                    if (i32(kPanelTimer) != 0)
                        i32(kPanelTimer) -= 1;
                    else
                        call(kHideIcons, 0x1EDBF0u, {this->s()});
                    break;
                default:
                    break;
                }
            }
        };

        template <class Env>
        bool raceCountdown(Env &env, R5900Context *ctx)
        {
            Panel<Env> p(env, ctx, 0x70u);
            if (!p.enter(kPanelSize, 0x70u))
                return false;
            p.run();
            return p.leave();
        }

        // ---- the counters ----

        // cEm00_stepCountedPause (cOme9's mode 1, the prize of a treasure chest): plays a motion, waits about 10 frames,
        // goes to mode 2. The count's rule is its load (exactLoad: one more on the updates that don't count), so the
        // decrement in its bgez's delay slot is plain: with a rule there too the count held at 60 and it never broke
        // (Dec 10, claude/suspicions-map.md).
        template <class Env>
        bool countedPause(Env &env, R5900Context *ctx)
        {
            constexpr uint32_t kWait = 0x900u;
            Event<Env> e(env, ctx, 0x30u);
            if (!e.enter(kWait + 4u, 0x30u))
                return false;
            const auto o = e.obj();
            const auto phase = [&](uint8_t n) { e.setState(o.mode(), n, 0, 0); };
            switch (dispatchState(e.self, o.phase())) // [fr] F1: 0xFF on a held update's tail
            {
            case 0:
            {
                e.call(kSeCallAt, 0x1BE0E0u, {word(kSnd), word(2u), word(8u), e.s(), word(0u), word(0u), word(0u), word(0u)});
                const uint32_t res = e.u32(0x304u); // EM_RES: the record's offset at +0xC
                e.call(kSetMotion, 0x1BE108u, {e.s(), word(e.word32(res + 0xCu) + res), word(0u), word(0u), word(0u), word(0u)}, {0.0f});
                fallInto(env, e.self, uint8_t{1}, true); // [fr] F1: runs on into it
                phase(1);
            }
                [[fallthrough]];
            case 1:
                if (e.call(kMoveMotion, 0x1BE11Cu, {e.s()}) != 0u)
                {
                    e.i32(kWait) = 10;
                    phase(2);
                }
                break;
            case 2:
            {
                const uint32_t left = e.exactLoad(kWait); // [fr]
                if (static_cast<int32_t>(left) >= 0)
                {
                    e.u32(kWait) = left - 1u; // the delay slot's decrement: the load above is its rule
                    break;
                }
                phase(3);
                e.countDown(e.i32(kWait)); // [fr]
                break;
            }
            case 3:
                e.setState(2, 0, 0, 0);
                e.u32(0x5B0u) = e.u32(0x5B0u) | 1u;
                break;
            default:
                break;
            }
            return e.leave();
        }

        template <class Env>
        bool hitStun(Env &env, R5900Context *ctx) // cEm00_stepHitStun: two methods, then 3 frames to the neutral state
        {
            constexpr uint32_t kVtable = 0x214u, kCount = 0x60Eu;
            Event<Env> e(env, ctx, 0x20u);
            if (!e.enter(kCount + 2u, 0x20u))
                return false;
            const uint32_t phase = e.obj().phase();
            if (phase == 0u)
            {
                e.method(e.u32(kVtable) + 0xA8u, 0x1C2C80u);
                e.method(e.u32(kVtable) + 0xB8u, 0x1C2C94u);
                e.i16(kCount) = int16_t{3};
                fallInto(env, e.self, uint8_t{1}, true); // [fr] F1: runs on into it
                e.setState(e.obj().mode(), 1, 0, 0);
            }
            if (phase <= 1u)
            {
                e.countDown(e.i16(kCount)); // [fr]
                if (e.i16(kCount) <= 0)
                    e.setState(0, 0, 0, 0);
            }
            return e.leave();
        }

        // func_001FDFD8, the damage manager's update: during a hit stop it only counts it down.
        template <class Env>
        struct DamageManager : Event<Env>
        {
            using E = Event<Env>;
            using E::E, E::call, E::part, E::u32;

            static constexpr uint32_t kTakes = 0x3C00u, kHitStop = 0xACD0u, kSize = 0xACD4u;

            // Every live give (0xA0 of 0x60 bytes) / take (0x100 of 0x70, after them) runs `fn`, and the flash after it when asked.
            void each(uint32_t first, uint32_t count, uint32_t size, uint32_t fn, uint32_t ra, bool flash)
            {
                for (uint32_t i = 0u; i < count; ++i)
                {
                    if (i != 0u)
                        backEdge(this->env);
                    const uint32_t unit = first + i * size;
                    if (this->template field<uint8_t>(unit + 0x4Au) == 0u) // live
                        continue;
                    call(fn, ra, {part(unit)});
                    if (flash)
                        call(kUpdateFlash, ra + 8u, {part(unit)});
                }
            }
            void run()
            {
                if (const uint32_t left = this->exactLoad(kHitStop); left != 0u) // [fr]
                {
                    u32(kHitStop) = left - 1u;
                    return;
                }
                each(0u, 0xA0u, 0x60u, kSnapTrail, 0x1FE028u, false);
                each(kTakes, 0x100u, 0x70u, kResetFlash, 0x1FE054u, false);
                each(0u, 0xA0u, 0x60u, kMoveGive, 0x1FE080u, true);
                each(kTakes, 0x100u, 0x70u, kMoveTake, 0x1FE0B4u, true);
            }
        };

        template <class Env>
        bool damageUpdate(Env &env, R5900Context *ctx)
        {
            DamageManager<Env> d(env, ctx, 0x40u);
            if (!d.enter(DamageManager<Env>::kSize, 0x40u))
                return false;
            d.run();
            return d.leave();
        }

        template <bool (*Real)(RealEnv &, R5900Context *), bool (*Shadow)(ShadowEnv &, R5900Context *)>
        void add(const char *name, uint32_t address, uint32_t size)
        {
            kamite::native::registerFunction(handlerNative(name, address, size, "arena", true, &guest::onFiber<Real>, Shadow));
        }
        template <int W>
        void addWaves(const char *name)
        {
            add<&waveDirector<RealEnv, W>, &waveDirector<ShadowEnv, W>>(name, kWaves[W].address, kWaves[W].size);
        }
    }

    // Family "arena" (KAMITE_NATIVE_ARENA=0 / KAMITE_NATIVE_OFF=arena: the recompiled functions with their hooks).
    void registerArenaNatives()
    {
        add<&coliseumUpdate<RealEnv>, &coliseumUpdate<ShadowEnv>>("ColiseumBattle_Update", 0x1EED00u, 0x480u);
        add<&coliseumIntro<RealEnv>, &coliseumIntro<ShadowEnv>>("ColiseumBattle_StepUiIntro", 0x1EF748u, 0xC8u);
        addWaves<0>("ArenaEm_stepWave");
        addWaves<1>("ArenaEm_stepFirstWave");
        addWaves<2>("func_001F0A28");
        addWaves<3>("func_001F0E18");
        addWaves<4>("func_001F15C0");
        addWaves<5>("ColiseumWaveDirectorB");
        addWaves<6>("ArenaEm_stepSecondWave");
        addWaves<7>("func_001F1EE0");
        add<&groupDirector<RealEnv>, &groupDirector<ShadowEnv>>("func_001F20F8", 0x1F20F8u, 0x328u);
        add<&bossSplit<RealEnv>, &bossSplit<ShadowEnv>>("ArenaEm_stepBossIntro", 0x1F2540u, 0x108u);
        add<&raceResult<RealEnv>, &raceResult<ShadowEnv>>("func_001EB030", 0x1EB030u, 0x618u);
        add<&startDogs<RealEnv>, &startDogs<ShadowEnv>>("func_001EBB78", 0x1EBB78u, 0xE0u);
        add<&raceCountdown<RealEnv>, &raceCountdown<ShadowEnv>>("func_001ED848", 0x1ED848u, 0x3E0u);
        add<&countedPause<RealEnv>, &countedPause<ShadowEnv>>("cEm00_stepCountedPause", 0x1BE068u, 0x130u);
        add<&hitStun<RealEnv>, &hitStun<ShadowEnv>>("cEm00_stepHitStun", 0x1C2C40u, 0xA0u);
        add<&damageUpdate<RealEnv>, &damageUpdate<ShadowEnv>>("func_001FDFD8", 0x1FDFD8u, 0x110u);
    }
}
