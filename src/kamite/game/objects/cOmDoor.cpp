// The doors' swing, native (Native 60 FPS; claude/native-60-map.md "Doors"). Every door class whose tick is the shared
// door dispatcher (func_001BC0A0: phases from D_00429278) swings with two handlers:
//   phase 1  cGameObjTurnB_stepTurn 0x1BC538: toward openHeading (+0x640), set by cOmDoor_setOpen
//   phase 2  cGameObjTurn_stepTurn  0x1BC610: toward closedHeading (+0x638), set by cOmDoor_setClose
// Step 0 plays the door sound (bank 2, se 3; not for actors 0x314 / 0x354) and falls into step 1; step 1 turns rot.y
// toward the goal by Turn_dest_dir(rot.y, goal, 8 degrees), wraps it (Adjust_theta) and, once there, clears the state
// bytes (back to phase 0). The decomp's source: src/cod/001895d8.c (both are the same C on another goal field).
//
// [fr] The 60 FPS fix (K, Dec 5: "doors open twice as fast at 60", 60NATIVE_DOOR-OPEN_DOOR-BREAK): the turn is
// 8 degrees a 30 FPS frame, so 8 / k a game update (real sub-steps; the arrival lands on the update that reaches the
// goal). At k = 1 the native is the decomp's logic: the shadow proves it at 30 (NativeFunction::kRateFix); at 60 the
// proof is the cases' 30-vs-60 timing.

#include "kamite/game/game_native.h"
#include "kamite/game/guest_call.h"
#include "kamite/game/view/cObj.h"

#include "ps2_runtime_macros.h"

#include <initializer_list>

namespace kamite::game::objects
{
    namespace
    {
        using kamite::native::NativeFunction;
        using kamite::native::Ra;
        using kamite::native::RealEnv;
        using kamite::native::ShadowEnv;

        constexpr uint32_t kSeCall = 0x2CBA48u;       // cSnd_SeCall_2CBA48(&D_005FEE00, bank, se, obj, 0...)
        constexpr uint32_t kSoundManager = 0x5FEE00u; // D_005FEE00
        constexpr uint32_t kTurnDestDir = 0x2DA1F8u;  // Turn_dest_dir(cur, goal, max step): the signed step toward goal
        constexpr uint32_t kAdjustTheta = 0x1F7D48u;  // Adjust_theta(angle): wrapped to (-pi, pi]
        constexpr uint32_t kClosedHeading = 0x638u;   // cOmDoor.closedHeading (view: at the next name import)
        constexpr uint32_t kOpenHeading = 0x640u;     // cOmDoor.openHeading
        constexpr uint32_t kTurnSpeedBits = 0x3E0EFA35u; // 0.13962634f: 8 degrees, the turn of one 30 FPS frame
        constexpr uint16_t kSilentA = 0x314u, kSilentB = 0x354u; // actors that turn without the sound

        KM_NATIVE_INLINE float floatOf(uint32_t bits)
        {
            float f;
            std::memcpy(&f, &bits, 4);
            return f;
        }
        KM_NATIVE_INLINE uint32_t bitsOfFloat(float f)
        {
            uint32_t b;
            std::memcpy(&b, &f, 4);
            return b;
        }

        template <class Env>
        bool stepTurn(Env &env, R5900Context *ctx, uint32_t goalOffset, uint32_t fnAddress)
        {
            const uint32_t selfAddr = ee::u32(ctx, ee::a0);
            uint32_t at, spRam;
            if (!recordAt(selfAddr, kOpenHeading + 4u, at))
                return false;
            const uint32_t entrySp = ee::u32(ctx, ee::sp), entryRa = ee::u32(ctx, ee::ra), sp = entrySp - 0x20u;
            if (!kamite::native::plainRam(sp, 0x20u, spRam))
                return false;
            const view::cObj<Env> self{env, at};
            auto leave = [&] {
                ee::setS32(ctx, ee::sp, entrySp);
                ee::setS32(ctx, ee::ra, entryRa);
                return returnToCaller(ctx);
            };
            ee::setS32(ctx, ee::sp, sp);

            switch (self.step())
            {
            case 0:
                if (self.actorId() != kSilentA && self.actorId() != kSilentB)
                {
                    for (int r = ee::a0; const uint32_t v : {kSoundManager, 2u, 3u, selfAddr, 0u, 0u, 0u, 0u})
                        ee::setS32(ctx, r++, v);
                    env.callGuest(ctx, kSeCall, Ra{fnAddress + 0x68u}, false, 8, 0);
                }
                self.stepArg() = 0;
                fallInto(env, selfAddr, uint8_t{1}, false); // [fr] F1: runs on into it
                self.step() = 1;
                [[fallthrough]];
            case 1:
                break;
            default:
                return leave();
            }

            const auto rotY = self.rot().y();
            const auto goal = view::raw<float>(self, goalOffset);
            // [fr] 8 degrees a 30 FPS frame: 8 / k an update (k = 1: the original's constant)
            const uint32_t k = rate::k();
            const float speed = k == 1u ? floatOf(kTurnSpeedBits) : FPU_DIV_S(floatOf(kTurnSpeedBits), static_cast<float>(k));
            ee::setFBits(ctx, 12, bitsOfFloat(rotY));
            ee::setFBits(ctx, 13, bitsOfFloat(goal));
            ee::setFBits(ctx, 14, bitsOfFloat(speed));
            env.callGuest(ctx, kTurnDestDir, Ra{fnAddress + 0x8Cu}, false, 0, 3);
            const float turned = FPU_ADD_S(static_cast<float>(rotY), floatOf(ee::fBits(ctx, 0)));
            rotY = turned;
            ee::setFBits(ctx, 12, bitsOfFloat(turned));
            env.callGuest(ctx, kAdjustTheta, Ra{fnAddress + 0xA0u}, false, 0, 1);
            const uint32_t wrapped = ee::fBits(ctx, 0);
            rotY = floatOf(wrapped);
            if (ee::fpuKey(wrapped) == ee::fpuKey(bitsOfFloat(goal))) // c.eq.s: there
            {
                self.stepArg() = 0;
                self.mode() = 0;
                self.phase() = 0;
                self.step() = 0;
            }
            return leave();
        }

        template <class Env>
        bool turnOpen(Env &env, R5900Context *ctx) { return stepTurn(env, ctx, kOpenHeading, 0x1BC538u); }
        template <class Env>
        bool turnClose(Env &env, R5900Context *ctx) { return stepTurn(env, ctx, kClosedHeading, 0x1BC610u); }

        void add(const char *name, uint32_t address, guest::Body real, bool (*shadow)(ShadowEnv &, R5900Context *))
        {
            NativeFunction fn{name, address, "om_doors", true, real, shadow, nullptr};
            fn.flags = NativeFunction::kRenderPath | NativeFunction::kGuestCalls | NativeFunction::kRateFix;
            fn.returns = 0u;
            fn.size = 0xD8u;
            kamite::native::registerFunction(fn);
        }
    }

    // Native 60 FPS family "om_doors" (KAMITE_NATIVE_OM_DOORS; KAMITE_NATIVE_OFF=om_doors: the recompiled swing, at
    // twice the speed at 60). Checked (K's AB of b910eec: 0 mismatches at 30): on by default, the doors swing at the
    // 30 FPS speed at 60.
    void registerDoorNatives()
    {
        add("cGameObjTurnB_stepTurn", 0x1BC538u, &guest::onFiber<&turnOpen<RealEnv>>, &turnOpen<ShadowEnv>);
        add("cGameObjTurn_stepTurn", 0x1BC610u, &guest::onFiber<&turnClose<RealEnv>>, &turnClose<ShadowEnv>);
    }
}
