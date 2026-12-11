// 60 FPS mode and L3 dash: a port of the PCSX2 patch SLUS-21503_6FB69282.pnach ("60 Fps", by Puggsy + Claude Ai +
// Gemini; K's copy, 2026-10-22). PCSX2 writes the patch into the game's code; here the game code is recompiled C++,
// so the code changes are compiled in as switchable patches (recomp/kamite.toml [[patches.conditional]] and
// [[patches.hooks]], flag "fps60") and this file holds the parts that are C++:
//
//   pnach                                         here
//   00747A09 byte 01 (every vblank)               frameStart: the game's frame divider byte = 1 (60 frames/s)
//   302D04/10D694 lui at,0x3F00                   the effect emitter's frame: replaced (Nov 1) by the effects' own
//                                                  slow-motion path at rate 0.5 (km_fps60_effect_world_slow, 20
//                                                  sites; kamite.toml "Effects at 60 FPS"); the Unleash drain is
//                                                  km_fps60_tension_drain; the pnach's 10B7B8 (the sub-screen demo's
//                                                  motion step) is left out: moveMotion halves it already
//   2C81BC hook -> F0000 (hitbox sync)            hitboxCompare replaces c.eq.s f0,f2 at 0x2C81C0: the hitbox logic
//                                                  is skipped when the integer frame (cvt.w.s) of the last and the
//                                                  current position are equal, not only the exact floats
//   15765C nop (dodge sync)                       conditional patch: the add.s in the beql delay slot is not run
//   108FF8 / 108FE8 (ours, stick dash)            conditional patches: the double-tap window 10 -> 20 frames and the
//                                                  "dash requested" flag 2 -> 4 (counted in game frames)
//   mash meter (ours, eleven pl00 states)         +0x15B0 / +0x15B8 count every other frame (countupSelf /
//                                                  countdownLoad; recomp/kamite.toml "Button-mash meter"); the
//                                                  doubled limits of 1f88879 are gone
//   1147CC sw zero,0(at) (roulette time)          conditional patch: nop (the timer store is dropped; the pnach's
//                                                  store to whatever $at holds is left out)
//   29059C lui at,0x3F00 (enemy physics x0.5)     conditional patch
//   290584 hook -> F0038 (enemy animation x2)     conditional patch: mov.s f12,f1 -> add.s f12,f1,f1 (f1 * 2)
//   30ADF4 hook -> D0020 (left stick)             frameStart: a stick axis at full deflection last frame is held
//                                                  there for one more frame (state in g_stick* instead of 0xD0200;
//                                                  without the pnach's input loop, see frameStart)
//   D05E8242 == 2: 005E8147 = 0, 005E81C7 = 0     frameStart with L3Dash: L3 writes Gene's "dash requested" (+0x627)
//   (L3 dash, every vblank)                        as the stick's double tap does; a centred stick is pushed forward
//
// The frame hook runs before the instruction at 0x30ADF4 (lw v0,0x3D84(s3)), right after the main loop's wait for the
// next frame (0x30ADD8..0x30ADF0), where the pnach's stick hook ran; the per-vblank writes run there too, once per
// game frame.
#include "kamite/frame_patches.h"
#include "kamite/game/countdown_notes.h"
#include "kamite/game/frame_rate.h"
#include "kamite/game/guest_call.h" // guest::siteOf: a native's call shows its original site to the caller tests
#include "kamite/game/enemies/enemy_steps.h"
#include "kamite/game/step_hold.h"
#include "kamite/cloth_pace.h"

#include <cmath>
#include "kamite/hud_layout.h"
#include "kamite/options_screen.h"
#include "kamite/npc_poses.h"
#include "kamite/debug_tools.h"
#include "kamite/npc_tools.h"
#include "kamite/sprint_traversal.h"
#include "kamite/hitbox_overlay.h"
#include "kamite/bone_tweaks.h"
#include "kamite/call_profile.h"
#include "kamite/counter_finder.h"
#include "kamite/test_mode.h"
#include "kamite/game_options.h"
#include "kamite/function_hooks.h"
#include "kamite/pc_sampler.h"
#include "kamite/log.h"
#include "kamite/game_layout.h"
#include "ps2_runtime_macros.h" // FPU_CVT_W_S (the recompiled CVT.W.S)
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_async_vif.h"
#include "runtime/ps2_display_options.h"
#include "runtime/ps2_save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace kamite
{
    namespace
    {
        constexpr uint32_t kFrameDivider = game::GameWork::address(game::GameWork::kVblankDivider); // GameWork.unk569: 1 = 60 frames/s
        constexpr uint32_t kStickBytes[4] = {0x5E8146u, 0x5E8147u, 0x5E81C6u, 0x5E81C7u}; // left stick X/Y, two pads
        constexpr uint32_t kPadButtons = 0x5E8242u;                                        // 16-bit; 2 = L3
        bool g_fps60 = false;     // the mode in effect this frame (the patch flag, the divider)
        bool g_fps60User = false; // the player's choice (Fps60, F2); off for the frames of a cutscene (frameStart)
        std::atomic<int> g_fps60Request{-1};   // F2 menu: 0 / 1, applied at the next frame start (game thread)
        std::atomic<bool> g_fps60Shown{false}; // for the F2 menu
        std::atomic<bool> g_l3Dash{false};
        std::atomic<bool> g_rouletteSlow{false}; // [Game] RouletteTimer=double
        std::atomic<int> g_rouletteRequest{0};   // F2 menu: the period wants working out again
        uint8_t g_stickHeld[4] = {}; // the axis was at 0 or 0xFF last frame
        uint8_t g_stickLast[4] = {};
        int g_stickInjected[4] = {-1, -1, -1, -1}; // the value written over the game's last frame (-1: none)
        uint8_t g_stickRaw[4] = {0x80u, 0x80u, 0x80u, 0x80u};
        uint64_t g_gameFrame = 0; // every frame hook; at 60 frames/s the odd ones are the extra frames

        bool envOn(const char *name)
        {
            const char *value = std::getenv(name);
            return value && *value && *value != '0';
        }

        uint8_t &ram8(uint8_t *rdram, uint32_t address)
        {
            return rdram[address & PS2_RAM_MASK];
        }

        // The game's own frame counter (GameWork +0x210, +1 each main loop): it lives in RAM, so a save state carries
        // it. The 60 FPS hooks take their every-other-frame cadence from it, not from a host counter: with g_gameFrame a
        // state saved on one parity and loaded on the other ran every hook a frame out of step (a test case replayed
        // unfaithfully at 3.85 s on +0x1603, case 2026-10-29_15-45-23).
        uint32_t gameFrames(uint8_t *rdram)
        {
            uint32_t value = 0;
            std::memcpy(&value, &ram8(rdram, game::GameWork::address(game::GameWork::kFrameCount)), sizeof(value));
            return value;
        }
        // The second half of a 30 FPS frame (frame30 grid below): countdowns step on first halves only, and the step
        // holds (enemyStepHold) hold handlers on second halves only, so a held vblank can never eat a countdown's step.
        // (Until Nov 1 this was the counter's own parity, a grid of its own: when the two disagreed, a held handler
        // skipped the frame its countdowns were due to step.)
        bool thinkSkipped(uint8_t *rdram);
        bool skipFrame(uint8_t *rdram) { return thinkSkipped(rdram); }
        // The 30 FPS frame's last update (at 60: the second half).
        bool lastUpdate(uint8_t *rdram) { return game::rate::subStep(rdram) + 1u == std::max(2u, game::rate::k()); }
        // Records older than this many updates are from an earlier 30 FPS frame and can go.
        uint32_t recordAge() { return std::max(2u, game::rate::k()); }
        // The k-generic forms of the literal rules (claude/k-generic-map.md, batch 2; the sheet's forms). At k = 2 each is the
        // number 60 FPS has always used, bit for bit (0.5, 2, 0.125, sqrt, Step / 2).
        float perUpdate() { return game::rate::perUpdate(); }  // 1 / k
        float updatesF() { return game::rate::updates(); }     // k
        float arcTerm() { return game::rate::arcTerm(); }      // g (k - 1) / (2 k^2)
        int32_t splitPart(int32_t step, uint32_t sub, uint32_t k) { return game::rate::splitPart(step, sub, k); }
        int32_t splitPart(int32_t step, uint8_t *rdram) { return game::rate::splitPart(step, game::rate::subStep(rdram)); }
        float geomSum(float r) { return game::rate::geomSum(r); }     // 1 + r + .. + r^(k - 1)
        float lastPower(float r) { return game::rate::lastPower(r); } // r^(k - 1)

        // KAMITE_CALL_PROFILE=1 with KAMITE_CALL_PROFILE_EVERY=<game frames>: a call count report of every function
        // called in each window of that many frames (finding the code behind something seen on screen: compare the
        // windows where it shows with the others).
        void profileWindow()
        {
            static const uint32_t every = []
            {
                const char *value = std::getenv("KAMITE_CALL_PROFILE_EVERY");
                return value ? static_cast<uint32_t>(std::strtoul(value, nullptr, 10)) : 0u;
            }();
            static uint64_t frames = 0, window = 0;
            if (every == 0u || ++frames % every != 0u)
                return;
            KM_INFO(Game, "call profile window " << ++window << " (game frames " << frames - every << ".." << frames << ")");
            callprofile::report(100000);
        }

        // L3: a dash, the game's own way (Nov 2, K: the old double-tap macro felt less responsive than tapping the stick).
        // The stick's second forward tap only writes Gene +0x627 ("dash requested", 2 at 30, 4 in the 60 FPS mode:
        // the setter at 0x108FE8), and the action chooser (0x124104) turns a non-zero +0x627 into phase 6, the dash.
        // The macro tapped neutral / forward / neutral / forward, 2 frames each: the dash came 5-6 frames after L3 at
        // 30 (11-13 vblanks at 60; case L3_unresponsive) and Gene stopped for the neutral frames when already
        // running. Now L3 going down writes +0x627 itself and keeps it up for the game's tap window (10 frames) until
        // Gene is in phase 6, so a press during a move's last frames still dashes once he can. The stick stays the
        // player's; with the stick centred, L3 pushes it forward while held (a dash straight ahead, as before).
        uint32_t g_dashFrames = 0; // frames since L3 went down (0 = not held)
        bool g_dashArmed = false;
        // A stick value written over the game's: the reading is kept and the next frame puts it back.
        void injectStick(uint8_t *rdram, int axis, uint8_t value)
        {
            if (g_stickInjected[axis] < 0)
                g_stickRaw[axis] = ram8(rdram, kStickBytes[axis]);
            ram8(rdram, kStickBytes[axis]) = value;
            g_stickInjected[axis] = value;
        }

        // At 30 frames/s (the 60 FPS stick hold does this itself): stick values written last frame that the game did
        // not replace go back to the reading.
        void restoreInjected(uint8_t *rdram)
        {
            for (int axis = 0; axis < 4; ++axis)
            {
                if (g_stickInjected[axis] >= 0 && ram8(rdram, kStickBytes[axis]) == static_cast<uint8_t>(g_stickInjected[axis]))
                    ram8(rdram, kStickBytes[axis]) = g_stickRaw[axis];
                g_stickInjected[axis] = -1;
            }
        }

        // The in-game roulette (the move wheel in a fight): its list moves only with the left stick; while it is up, the
        // d-pad's up and down push the stick too. Seen through cCockRoulette move's dial step (0x145308, only while the
        // wheel is up), stamped with the game frame.
        uint64_t g_rouletteSeen = 0;
        bool g_rouletteBack = false; // the last wheel step went up (see rouletteSlideBegin)

        void rouletteSeen(uint8_t *, R5900Context *, PS2Runtime *) { g_rouletteSeen = g_gameFrame; }

        // Replaces addiu v1,v1,1 at 0x1458CC (cCockRoulette, the wheel's move: any of its command bits advances the
        // cursor +0x422 by one, wrapping at the count in $a0). Pushing up (stick or d-pad) goes back one instead (down with
        // Inverse Roulette), so an overshot move is one step away, not a whole lap.
        // The direction comes from the command bit that made the step (GameWork +0x1A0, pressed: 49 = left stick up,
        // the pad code's Y < -0x50; 48 = down; 40 = R1), not from the stick as it is now: a flick up read a stick already
        // on its way back (the live byte past 0x40) and stepped down. The d-pad pushes the stick (rouletteDpad).
        std::atomic<bool> g_rouletteRatchet{false}; // [Sound] RouletteRatchet: the wheel's steps tick
        std::atomic<bool> g_rouletteInvert{false};  // [Game] RouletteInvert: up steps forward, down back (R1 forward)

        void rouletteStep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const int32_t cursor = GPR_S32(ctx, 3), count = GPR_S32(ctx, 4);
            uint16_t buttons = 0;
            std::memcpy(&buttons, &ram8(rdram, kPadButtons), sizeof(buttons));
            uint64_t pressed = 0;
            std::memcpy(&pressed, &ram8(rdram, 0x7474A0u + 0x1A0u), sizeof(pressed));
            const bool stickUp = (pressed & (1ull << 49)) != 0u, stickDown = (pressed & (1ull << 48)) != 0u;
            const bool up = g_rouletteInvert.load(std::memory_order_relaxed)
                                ? stickDown || (!stickUp && (buttons & 0x40u) != 0u)
                                : stickUp || (!stickDown && (buttons & 0x10u) != 0u);
            g_rouletteBack = up && count > 1;
            const int32_t next = up && count > 0 ? (cursor + count - 1) % count : cursor + 1;
            // Roulette Ratchet: the menus' tick on each step (the game's sound call, as the menus make it: (0x5FEE00,
            // 0, id, -1, -1, 0, 0) to 0x2CB8A0), the registers kept.
            if (g_rouletteRatchet.load(std::memory_order_relaxed) && count > 1 && runtime && runtime->hasFunction(0x2CB8A0u))
                if (PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(0x2CB8A0u))
                {
                    const R5900Context saved = *ctx;
                    const uint32_t args[] = {0x5FEE00u, 0u, 0x164u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
                    for (int i = 0; i < 7; ++i)
                        SET_GPR_U32(ctx, 4 + i, args[i]);
                    ctx->pc = 0x2CB8A0u;
                    runtime->eeScheduler().beginHostCall();
                    fn(rdram, ctx, runtime);
                    runtime->eeScheduler().endHostCall();
                    *ctx = saved;
                }
            SET_GPR_S32(ctx, 3, next);
        }

        // The wheel's slide (the rest of that function: progress +0x338 from 1.0 to 0 and a 32.0 offset +0x2A4, both
        // x0.7 a frame) only knows forward steps. A back step to c is drawn as the forward step c -> c+1 played
        // backwards: cursor c+1 and progress 1-p while the slide runs, then put back after the slots are placed.
        bool g_rouletteSwapped = false;
        uint16_t g_rouletteSavedCursor = 0;
        float g_rouletteSavedP = 0.0f, g_rouletteSavedA = 0.0f;

        float ramF32(uint8_t *rdram, uint32_t address)
        {
            float value = 0.0f;
            std::memcpy(&value, &ram8(rdram, address), sizeof(value));
            return value;
        }

        void setRamF32(uint8_t *rdram, uint32_t address, float value) { std::memcpy(&ram8(rdram, address), &value, sizeof(value)); }
        bool isGene(uint8_t *rdram, uint32_t object);
        void forgetClothAfterLoad(uint8_t *rdram);
        bool inEnemyList(uint8_t *rdram, uint32_t obj);

        // Before lwc1 f0,0x2A4(s1) at 0x1458E8 (after the step), s1 = the wheel.
        void rouletteSlideBegin(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            g_rouletteSwapped = false;
            const uint32_t wheel = GPR_U32(ctx, 17);
            const float p = ramF32(rdram, wheel + 0x338u), a = ramF32(rdram, wheel + 0x2A4u);
            if (!g_rouletteBack || !(a > 1.0f))
                return;
            int16_t count = 0;
            uint16_t cursor = 0;
            std::memcpy(&count, &ram8(rdram, wheel + 0x3B2u), sizeof(count));
            std::memcpy(&cursor, &ram8(rdram, wheel + 0x422u), sizeof(cursor));
            if (count <= 1)
                return;
            g_rouletteSavedCursor = cursor;
            g_rouletteSavedP = p;
            g_rouletteSavedA = a;
            g_rouletteSwapped = true;
            const uint16_t next = static_cast<uint16_t>((cursor + 1) % count);
            const float back = 1.0f - p;
            std::memcpy(&ram8(rdram, wheel + 0x422u), &next, sizeof(next));
            setRamF32(rdram, wheel + 0x338u, back);
            setRamF32(rdram, wheel + 0x2A4u, 32.0f * back);
            // The incoming slot (+0xE4) is hidden (+0x2C bit 8) whenever the wheel is at rest; same for the reversed
            // progress, so the first frame shows the old wheel exactly.
            uint32_t incoming = 0, flags = 0;
            std::memcpy(&incoming, &ram8(rdram, wheel + 0xE4u), sizeof(incoming));
            if (incoming == 0u)
                return;
            std::memcpy(&flags, &ram8(rdram, incoming + 0x2Cu), sizeof(flags));
            flags = 32.0f * back > 1.0f ? (flags & ~8u) : (flags | 8u);
            std::memcpy(&ram8(rdram, incoming + 0x2Cu), &flags, sizeof(flags));
        }

        // Before lw v0,0x90(s1) at 0x145C88 (after the slot loop).
        void rouletteSlideEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (!g_rouletteSwapped)
                return;
            g_rouletteSwapped = false;
            const uint32_t wheel = GPR_U32(ctx, 17);
            std::memcpy(&ram8(rdram, wheel + 0x422u), &g_rouletteSavedCursor, sizeof(uint16_t));
            setRamF32(rdram, wheel + 0x338u, g_rouletteSavedP);
            setRamF32(rdram, wheel + 0x2A4u, g_rouletteSavedA);
        }

        void rouletteDpad(uint8_t *rdram)
        {
            if (g_rouletteSeen == 0u || g_gameFrame - g_rouletteSeen > 2u)
                return;
            uint16_t buttons = 0;
            std::memcpy(&buttons, &ram8(rdram, kPadButtons), sizeof(buttons));
            const bool up = (buttons & 0x10u) != 0u, down = (buttons & 0x40u) != 0u;
            if (up == down)
                return;
            injectStick(rdram, 1, up ? 0x00u : 0xFFu);
            injectStick(rdram, 3, up ? 0x00u : 0xFFu);
        }

        void l3Dash(uint8_t *rdram)
        {
            if (!g_l3Dash.load(std::memory_order_relaxed))
                return;
            uint16_t buttons = 0;
            std::memcpy(&buttons, &ram8(rdram, kPadButtons), sizeof(buttons));
            if ((buttons & 2u) == 0u)
            {
                g_dashFrames = 0;
                g_dashArmed = false;
                return;
            }
            const uint32_t perFrame = game::rate::k(); // game frames per 30 FPS frame
            if (g_dashFrames++ == 0u)
                g_dashArmed = true;
            uint32_t gene = 0;
            std::memcpy(&gene, &ram8(rdram, game::GameWork::address(game::GameWork::kPlayerObj)), sizeof(gene));
            if (gene >= 0x100000u && gene < PS2_RDRAM_SIZE - 0x1000u && g_dashArmed)
            {
                if (ram8(rdram, gene + 0x2F5u) == 6u || g_dashFrames > 10u * perFrame)
                    g_dashArmed = false;
                else if (static_cast<int8_t>(ram8(rdram, gene + 0x627u)) < static_cast<int8_t>(2u * perFrame))
                    ram8(rdram, gene + 0x627u) = static_cast<uint8_t>(2u * perFrame);
            }
            const uint8_t x = ram8(rdram, kStickBytes[0]), y = ram8(rdram, kStickBytes[1]);
            const auto centred = [](uint8_t v) { return v >= 0x60u && v <= 0xA0u; };
            if (centred(x) && centred(y))
            {
                injectStick(rdram, 1, 0x00u);
                injectStick(rdram, 3, 0x00u);
            }
        }

        // The roulette's time: one count every g_roulettePeriod game frames. 1 at 30 frames/s, k (2 at 60: the PS2's
        // time); [Game] RouletteTimer=double doubles it (2 at 30, 4 at 60), for the timer and the time to choose.
        std::atomic<uint32_t> g_roulettePeriod{1};

        void applyRoulettePeriod()
        {
            const uint32_t period = game::rate::k() * (g_rouletteSlow.load() ? 2u : 1u); // k: the mode's (setFps60 sets both)
            g_roulettePeriod.store(period);
            ps2xSetPatchFlag("roulette_timer", period > 1u);
        }

        // The 60 FPS mode on or off, between two game frames: the patch bits (every code change of the mode is a
        // runtime flag the recompiled code tests at each patched instruction), the VU1 timing, the roulette period
        // and the stick-hold state. The frame divider byte follows at every frame start (below), in both modes.
        void setFps60(bool on, const char *why = nullptr)
        {
            if (on == g_fps60)
                return;
            g_fps60 = on;
            game::rate::setFps60(on);
            ps2xSetPatchFlag("fps60", on);
            ps2x::asyncvif::setVu1TimingScale(on ? 0.5 : 1.0);
            applyRoulettePeriod();
            for (int axis = 0; axis < 4; ++axis)
            {
                g_stickHeld[axis] = 0u;
                g_stickLast[axis] = 0u;
            }
            KM_INFO(Game, "frame rate switched: " << (on ? "60 FPS mode" : "30 FPS, as on the PS2") << (why ? why : ""));
        }

        // Random rolls made every frame (claude/fps60-notes.md family 8). The game draws from one Mersenne twister
        // (func_30F348) through irand 0x31CFE0 (u32), frand 0x31D000 (0..1) and 0x31D020 (frand - 0.5). Hundreds of AI
        // tests roll a chance once a game frame while they wait (`irand() & 15` == 0 -> attack now, `frand() < p`), so at
        // 60 they fired twice as often per second. The rule, exact for both kinds of roll and blind to how the caller
        // reads the number: a roll at the same call site for the same object on two game frames in a row takes the first
        // frame's number again (its outcome repeats), then the next frame draws a fresh one. A roll made every frame thus
        // gets 30 fresh numbers a second as at 30 (for k: a number stands for k game frames in a row); a one-off roll (a random
        // wait, a choice on entering a state) never has a roll on the frame before and stays fresh. Scope: rolls from Gene's states, the objects and the common enemy
        // code (randSite); the object is the one MoveObj is updating (0 elsewhere: the k-th roll of the site that frame).
        // The table goes into save states ("kamite.rand60"), so test cases replay it exactly; 60 FPS only (flag fps60).
        struct RandSlot
        {
            uint32_t frame = 0, count = 0, fresh = 0, prevFrame = 0, prevCount = 0, prevFresh = 0;
            uint32_t value[4] = {}, prevValue[4] = {};
        };
        constexpr size_t kRandSlotWords = 14;
        // How many game frames the index-th number has stood (0 = drawn this frame): the fresh bit, and from 2 on (k > 2) a
        // nibble above it, so a 60 FPS state keeps its old words.
        uint32_t randAge(uint32_t fresh, uint32_t index)
        {
            return ((fresh >> index) & 1u) != 0u ? 0u : std::max(1u, (fresh >> (8u + 4u * index)) & 0xFu);
        }
        std::unordered_map<uint64_t, RandSlot> g_rand;
        uint32_t g_randObject = 0;
        bool g_randRestored = false;

        bool randSite(uint32_t ra)
        {
            return (ra >= 0x108000u && ra < 0x128000u) || (ra >= 0x160000u && ra < 0x1D0000u) || (ra >= 0x208000u && ra < 0x290000u);
        }

        uint32_t randPaired(uint8_t *rdram, uint32_t site, uint32_t drawn)
        {
            const uint32_t frame = gameFrames(rdram);
            RandSlot &slot = g_rand[(static_cast<uint64_t>(site) << 32) | g_randObject];
            if (slot.frame != frame || slot.count == 0u)
            {
                if (slot.frame != frame)
                {
                    slot.prevFrame = slot.frame;
                    slot.prevCount = slot.count;
                    slot.prevFresh = slot.fresh;
                    std::memcpy(slot.prevValue, slot.value, sizeof(slot.value));
                }
                slot.frame = frame;
                slot.count = 0;
                slot.fresh = 0;
            }
            const uint32_t index = slot.count++;
            if (index >= 4u)
                return drawn;
            uint32_t value = drawn;
            const uint32_t age = randAge(slot.prevFresh, index);
            if (slot.prevFrame + 1u == frame && index < slot.prevCount && age + 1u < std::max(2u, game::rate::k()))
            {
                value = slot.prevValue[index];
                if (age != 0u)
                    slot.fresh |= (age + 1u) << (8u + 4u * index);
            }
            else
                slot.fresh |= 1u << index;
            slot.value[index] = value;
            return value;
        }

        uint32_t callerRa(uint8_t *rdram, R5900Context *ctx) // the wrappers keep the caller's ra at 0(sp)
        {
            uint32_t ra = 0;
            std::memcpy(&ra, &ram8(rdram, GPR_U32(ctx, 29)), sizeof(ra));
            return game::guest::siteOf(ra); // a native's roll: its original site (batch C)
        }
        // Every roll (the hooks are always on): a case's roll track first (test_mode: a replay at the other frame rate
        // takes the recorded value, a recording keeps the value the game gets), the 60 FPS pairing between.
        uint32_t rollValue(uint8_t *rdram, uint32_t ra, uint32_t drawn, bool real = false)
        {
            uint32_t value = test_mode::rollBefore(ra, g_randObject, drawn, real);
            if (ram8(rdram, game::GameWork::address(game::GameWork::kVblankDivider)) == 1u && randSite(ra))
                value = randPaired(rdram, ra, value);
            test_mode::rollAfter(value);
            return value;
        }
        void randInt(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // before ld ra at 0x31CFF0 (v0 = the number)
        {
            SET_GPR_U32(ctx, 2, rollValue(rdram, callerRa(rdram, ctx), GPR_U32(ctx, 2)));
        }
        void randFloat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // 0x31D010 / 0x31D030 (f0 = frand)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &ctx->f[0], sizeof(bits));
            bits = rollValue(rdram, callerRa(rdram, ctx), bits, true);
            std::memcpy(&ctx->f[0], &bits, sizeof(bits));
        }
        void randObjectBegin(uint8_t *, R5900Context *ctx, PS2Runtime *) { g_randObject = GPR_U32(ctx, 5); } // MoveObj 0x30F160
        void randObjectEnd(uint8_t *, R5900Context *, PS2Runtime *) { g_randObject = 0; }                     // MoveObj 0x30F16C

        void forgetRandAfterLoad(uint8_t *rdram)
        {
            static uint32_t loads = 0;
            const uint32_t now = ps2x::savestate::loadCount();
            if (now != loads)
            {
                loads = now;
                if (!g_randRestored)
                    g_rand.clear(); // a state from before this table (or without it)
                g_randRestored = false;
                g_randObject = 0;
            }
            const uint32_t frame = gameFrames(rdram);
            if ((frame & 0x3FFu) == 0u)
                for (auto it = g_rand.begin(); it != g_rand.end();)
                    it = (frame - it->second.frame > recordAge()) ? g_rand.erase(it) : std::next(it);
        }

        void installRandState()
        {
            ps2x::savestate::registerExtension(
                "kamite.rand60",
                [](ps2x::state::Writer &out) {
                    uint32_t version = 1u;
                    std::vector<uint32_t> words;
                    words.reserve(g_rand.size() * (kRandSlotWords + 2u));
                    for (const auto &[key, slot] : g_rand)
                    {
                        words.push_back(static_cast<uint32_t>(key >> 32));
                        words.push_back(static_cast<uint32_t>(key));
                        const uint32_t head[6] = {slot.frame, slot.count, slot.fresh, slot.prevFrame, slot.prevCount, slot.prevFresh};
                        words.insert(words.end(), head, head + 6);
                        words.insert(words.end(), slot.value, slot.value + 4);
                        words.insert(words.end(), slot.prevValue, slot.prevValue + 4);
                    }
                    ps2x::state::fields(out, version, words);
                },
                [](ps2x::state::Reader &in) {
                    uint32_t version = 0u;
                    std::vector<uint32_t> words;
                    ps2x::state::fields(in, version, words);
                    g_rand.clear();
                    for (size_t i = 0; i + kRandSlotWords + 2u <= words.size(); i += kRandSlotWords + 2u)
                    {
                        RandSlot slot;
                        const uint32_t *w = &words[i + 2u];
                        slot.frame = w[0], slot.count = w[1], slot.fresh = w[2], slot.prevFrame = w[3], slot.prevCount = w[4], slot.prevFresh = w[5];
                        std::memcpy(slot.value, w + 6, sizeof(slot.value));
                        std::memcpy(slot.prevValue, w + 10, sizeof(slot.prevValue));
                        g_rand[(static_cast<uint64_t>(words[i]) << 32) | words[i + 1u]] = slot;
                    }
                    g_randRestored = true;
                });
        }

        // A save state was loaded: the stick hold's memory belongs to the frames before it. Without this the hold
        // compared the loaded stick bytes with what it saw before the load (at boot, before the pad was up, the
        // libpad buffer reads 0 = full deflection) and wrote a full push over the first frame after the load: at 60
        // FPS Gene turned or dashed by himself right after a state loaded (the first test-case replays, Oct 29).
        void forgetStickAfterLoad()
        {
            static uint32_t loads = 0;
            const uint32_t now = ps2x::savestate::loadCount();
            if (now == loads)
                return;
            loads = now;
            for (int axis = 0; axis < 4; ++axis)
            {
                g_stickHeld[axis] = 0u;
                g_stickLast[axis] = 0u;
                g_stickInjected[axis] = -1;
                g_stickRaw[axis] = 0x80u;
            }
        }

        // The rate changed under the game: the mode switched (frameStart, before the game's frame) or a save state from
        // the other rate loaded (right after the load: the game resumes before the next frameStart, so the first frame
        // ran with the state's divider and its cEmManage rate, enemy motions x4 at 60 / x1/4 at 30; 66sec and goon
        // cases, Oct 31). Writes the divider and converts cEmManage's rate +0x548 (1.0 at 30, 0.5 at 60: the 0x29059C
        // patch; a slow-motion value halved at 60), the source of every enemy's motion step and speed rate.
        // The enemies' staggered thinking (16 sites in the common enemy code: func_0020FBB8, cEm00's patrol, ...): a test
        // runs only when GameWork +0x210 & 7 is the enemy's slot (+0x17D0, cEm00 +0x2FC), once every 8 frames. At 60
        // that counter counts 60 FPS frames, so every enemy thought twice as often, at other moments than at 30 (66sec
        // case, Oct 31: both goons reacted to Gene 2-4 vblanks early and the fight parted from there). Replaces the
        // counter load: every other frame a value no slot test of this enemy matches, otherwise the 30 FPS frame count,
        // kept across rate changes and in save states ("kamite.frame30") so a state thinks on the same frames at both.
        // The grid itself lives in the frame-rate module (kamite/game/frame_rate.h, Dec 5).
        bool thinkSkipped(uint8_t *rdram) { return game::rate::oddHalf(rdram); }
        uint32_t frame30(uint8_t *rdram) { return game::rate::frame30(rdram); }
        template <int Dst, int Slot>
        void thinkFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_U32(ctx, Dst, thinkSkipped(rdram) ? GPR_U32(ctx, Slot) + 1u : frame30(rdram));
        }
        // The step hold (an object's state change made on a 30 FPS frame's first update takes effect on the next 30 FPS
        // frame, Oct 31 - Nov 29): the frame-rate module, kamite/game/step_hold.{h,cpp} since Dec 6 (Native 60 FPS
        // batch B), with its rules' comments. These are its hooks: the dispatch on Gene's (a2, jalr a3), mode 0's (s1)
        // and the hit reactions' (s0; their natives call the module themselves) dispatchers, the recorders, handlerEnd.
        template <int ObjReg, int FnReg = 6, bool Gene = false>
        void enemyStepHold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            game::rate::hold::dispatchHook(rdram, ctx, runtime, ObjReg, FnReg, Gene);
        }
        template <int Base, int Val>
        void stepFallThrough(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // before sb Val,0x2F6(Base)
        {
            game::rate::hold::fallThroughStored(rdram, GPR_U32(ctx, Base), static_cast<uint8_t>(GPR_U32(ctx, Val)));
        }
        // F1 (Dec 10, claude/f1-map.md): the objects' step hold, the step hold's object half (kamite/game/step_hold.h
        // "objects"). Before a Move's jalr (the object in ObjReg, the handler in FnReg; the generated block in kamite.toml),
        // after it, and the phase stores that run straight on into the new phase (tools/fps60/fallthrough_census.py).
        template <int ObjReg, int FnReg>
        void objectStepHold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            game::rate::hold::objectDispatchHook(rdram, ctx, ObjReg, FnReg);
        }
        void objectHandlerEnd(uint8_t *rdram, R5900Context *, PS2Runtime *) { game::rate::hold::objectHandlerEnd(rdram); }
        // Batch E (Dec 11, claude/f1-map.md "The enemy kinds' step hold"): the enemies' hold at the 8 enemy kinds' mode calls
        // (the object in ObjReg, the mode's function in FnReg; the generated block in kamite.toml), km_fps60_hold_handler_end after.
        template <int ObjReg, int FnReg>
        void kindStepHold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            game::rate::hold::dispatchHook(rdram, ctx, runtime, ObjReg, FnReg, false, true);
        }
        // A held update's tail (step_hold.h tailHandler): the handler's state load `lbu Dst,Offset(Base)` before its switch reads
        // 0xFF (out of range: the switch is skipped, the work after it runs), for this object's held update only.
        template <int Base, uint32_t Offset, int Dst>
        void heldTailLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, Base);
            const uint8_t state = ram8(rdram, (obj + Offset) & PS2_RAM_MASK);
            SET_GPR_U32(ctx, Dst, game::rate::hold::heldTail(obj) ? 0xFFu : state);
        }
        template <int Base, int Val>
        void phaseFallThrough(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // before sb Val,0x2F5(Base)
        {
            game::rate::hold::fallThroughStored(rdram, GPR_U32(ctx, Base), static_cast<uint8_t>(GPR_U32(ctx, Val)), true);
        }
        void moveMotionCalled(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            game::rate::hold::motionCalled(rdram, 0, GPR_U32(ctx, 4), ctx->f[12]);
        }
        bool motionLoops(uint8_t *rdram, uint32_t obj)
        {
            uint32_t motion = 0;
            std::memcpy(&motion, &ram8(rdram, obj + 0x428u), sizeof(motion));
            return (ram8(rdram, motion + 7u) & 1u) != 0u && (ram8(rdram, obj + 0x434u) & 8u) == 0u;
        }
        void moveMotionDone(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // its epilogue: s1 = the object, v0 = the end
        {
            const uint32_t obj = GPR_U32(ctx, 17);
            game::rate::hold::motionMoved(rdram, obj, GPR_U32(ctx, 2) != 0u && !motionLoops(rdram, obj));
        }
        void nullRotationCalled(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            game::rate::hold::motionCalled(rdram, 1, GPR_U32(ctx, 4), ctx->f[12]);
        }
        void turnDestAsked(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // 0x2DA174: the angle wrapped, before the clamp
        {
            game::rate::hold::turnAsked(rdram, ctx->f[23], ctx->f[12], ctx->f[22]);
        }
        void turnDestDirAsked(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // 0x2DA264
        {
            game::rate::hold::turnAsked(rdram, ctx->f[12], ctx->f[13], ctx->f[14]);
        }
        void nullSpeedCalled(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            game::rate::hold::motionCalled(rdram, 2, GPR_U32(ctx, 4), ctx->f[12]);
        }
        void moveByNullCalled(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            game::rate::hold::motionCalled(rdram, 3, GPR_U32(ctx, 4), ctx->f[12]);
        }
        template <uint32_t Fn>
        void actionRequested(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t args[7];
            for (int i = 0; i < 7; ++i)
                args[i] = GPR_U32(ctx, 4 + i);
            game::rate::hold::requestMade(rdram, Fn, args);
        }
        void handlerEnd(uint8_t *rdram, R5900Context *, PS2Runtime *) { game::rate::hold::handlerEnd(rdram); }
        // A guest function run to its end on a copy of the registers (game_options.cpp callGuest).
        void callGuest(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address, uint32_t a0, float f12)
        {
            if (!runtime || !runtime->hasFunction(address))
                return;
            PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(address);
            if (!fn)
                return;
            const R5900Context saved = *ctx;
            SET_GPR_U32(ctx, 4, a0);
            ctx->f[12] = f12;
            ctx->pc = address; // a hooked function finds its hook by the pc (game_options.cpp callGuest)
            runtime->eeScheduler().beginHostCall();
            fn(rdram, ctx, runtime);
            runtime->eeScheduler().endHostCall();
            *ctx = saved;
        }
        // moveMotion (0x157C18), the game's own 60 Hz code, at 60 (family 5b, Nov 1; case shockwave30: Shockwave's slow
        // window ended 2 frames early, the enemies' long motions 2-3 frames short in every Shockwave case).
        // 1. Speed keys: func_2C7FD0 sets +0x440 = 1.0 or the speed of the motion's key span holding frame +0x430 (u16
        //    start, u16 end, float speed; 0x2C8080..0x2C8110), before every step. At 30 a frame steps at the speed
        //    looked up at its start; at 60 a span entered on the first half took over on the second (Gene's E3D8A0:
        //    13.999 + 0.1 = 14.099, then 1.0 from 14.099 where the PS2 still stepped 0.2 to 14.199). The second half
        //    keeps the first half's speed (same object, same motion). Replaces lui v0,0x74 after the call (0x157C70).
        // 2. The snap: a step of exactly 1.0 truncates the frame to a whole number (0x157F4C c.eq.s f21, 1.0, then
        //    trunc(frame + 0.0001)), so at 30 every normal-speed frame wipes the fraction a slow or fast span left. At
        //    60 the step is 0.5 and the fraction lived on: motions ran up to a frame ahead after every speed span or
        //    slow motion (Gene and enemies). Now the second half of a 30 FPS frame stepping 0.5 snaps, the first half
        //    never does, and a 1.0 step (speed 2 at 60) doesn't. Replaces add.s f2,f0,f21 at 0x157F48 (f1 is 1.0 there).
        //    For k: the snap on the frame's last update when the step is 1/k; the speed held over the k-1 updates after the tick.
        struct MotionSpeed
        {
            uint32_t counter;
            uint32_t motion;
            float speed;
            float frame; // posed last (+0x430 before the step)
            bool onTick; // the motion began on a 30 FPS frame's first update
        };
        std::unordered_map<uint32_t, MotionSpeed> g_motionSpeed;
        // moveMotion's own test for its 60 Hz mode (GameWork +0x569 == 1: the advance is halved); cutscenes run at 30.
        bool motion60(uint8_t *rdram) { return ram8(rdram, 0x7474A0u + 0x569u) == 1u; }

        // The motion's seq words seen a frame later (family 15, Nov 1; case shockwave30: Gene's Shockwave slowed the
        // world 1-2 vblanks early, so the whole slow window and every enemy motion in it ran early). Motion_seq_ctr
        // (0x2C7FD0, the top of moveMotion) rewrites +0x3AC (the seq level: bits of the key spans holding the frame;
        // 869 reads in 255 functions, 79 of Gene's states, 164 enemy functions) and the one-shot events +0x3A0 /
        // +0x3A2 / +0x3A4 every call. Handlers mostly read them before their moveMotion, i.e. what the previous frame's
        // step left: at 30 a span entered on frame k is acted on at frame k + 1. At 60 the tick's step sets it and the
        // second half's handler acted on it, half a frame early (Shockwave: +0x3AC & 0x100 -> SetSpeedRate 0.03 at
        // 0x114788). Now the second half sees the words as the tick's handler saw them (the tick's moveMotion changes
        // undone at its start, frameStart), and the next tick sees what the tick's step left (the second half's
        // moveMotion changes undone: a span ending on the tick's frame still shows, as at 30). Code after moveMotion
        // in the same frame sees the fresh words, as at 30. For k: hidden on all k - 1 updates after the tick, and the next
        // tick also sees an event a later update raised. The tick's record is kept even when its own step changed nothing
        // (issue #57, Dec 10: a span [S, E] goes off at the step from E + 1 / k, after the tick's; with no record the next
        // tick saw it gone and a handler reading it lost the span's last 30 FPS frame: room 0x201's claw hit 3 frames, not 4;
        // in the cloud lab the claw's window was the only change across 9 cases, everything else identical at both rates).
        struct SeqWords
        {
            uint16_t w[4] = {}; // +0x3AC, +0x3A0, +0x3A2, +0x3A4
            bool operator==(const SeqWords &o) const { return std::memcmp(w, o.w, sizeof(w)) == 0; }
        };
        constexpr uint32_t kSeqAt[4] = {0x3ACu, 0x3A0u, 0x3A2u, 0x3A4u};
        SeqWords readSeq(uint8_t *rdram, uint32_t obj)
        {
            SeqWords s;
            for (int i = 0; i < 4; ++i)
                std::memcpy(&s.w[i], &ram8(rdram, obj + kSeqAt[i]), sizeof(uint16_t));
            return s;
        }
        void writeSeq(uint8_t *rdram, uint32_t obj, const SeqWords &s)
        {
            for (int i = 0; i < 4; ++i)
                std::memcpy(&ram8(rdram, obj + kSeqAt[i]), &s.w[i], sizeof(uint16_t));
        }
        struct SeqTick
        {
            uint32_t counter = 0, motion = 0;
            SeqWords pre, post, post2; // before / after the tick's moveMotion; after the second half's (the last update's)
            bool hidden = false, stepped2 = false;
            uint16_t event[4] = {}; // k > 2: the events (1..3) the updates before the last raised
        };
        std::unordered_map<uint32_t, SeqTick> g_seqTick;
        uint32_t g_seqPreObj = 0;
        SeqWords g_seqPre;
        // 0x157C64 lw a1,0x42C(s1), before moveMotion's Motion_seq_ctr call (s1 = the object).
        void seqBefore(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, 17);
            if (obj < 0x100000u || obj >= PS2_RDRAM_SIZE - 0x500u)
                return;
            g_seqPreObj = obj;
            g_seqPre = readSeq(rdram, obj);
        }
        // After the call (motionSpeedHold).
        void seqAfter(uint8_t *rdram, uint32_t obj)
        {
            if (g_seqPreObj != obj)
                return;
            g_seqPreObj = 0;
            const uint32_t counter = gameFrames(rdram);
            uint32_t motion = 0;
            std::memcpy(&motion, &ram8(rdram, obj + 0x428u), sizeof(motion));
            const SeqWords now = readSeq(rdram, obj);
            if (!thinkSkipped(rdram))
            {
                SeqTick &t = g_seqTick[obj];
                if (t.counter != counter || t.motion != motion) // the tick's first step of this motion
                    t = SeqTick{counter, motion, g_seqPre, now, now};
                else
                    t.post = now;
                return;
            }
            auto it = g_seqTick.find(obj);
            if (it != g_seqTick.end() && game::rate::earlierThisFrame(it->second.counter, counter) && it->second.motion == motion)
            {
                it->second.post2 = now;
                it->second.stepped2 = true;
            }
        }
        // frameStart, before the game counts the frame up (the frame about to run sees counter + 1).
        void seqFrameStart(uint8_t *rdram)
        {
            if (g_seqTick.empty())
                return;
            const uint32_t next = gameFrames(rdram) + 1u;
            const uint32_t k = game::rate::k(), sub = game::rate::subStepAt(next);
            for (auto it = g_seqTick.begin(); it != g_seqTick.end();)
            {
                const uint32_t obj = it->first;
                SeqTick &t = it->second;
                uint32_t motion = 0;
                std::memcpy(&motion, &ram8(rdram, obj + 0x428u), sizeof(motion));
                SeqWords cur = readSeq(rdram, obj);
                // +0x3AC: flip back the bits a moveMotion changed, when the handler has not touched them since (it may
                // set its own latch bits after the step, e.g. 0x800 at 0x1149C4: kept). Events: put back when untouched.
                const auto undo = [&](const SeqWords &from, const SeqWords &to, bool keepNewerEvents) {
                    const uint16_t d = static_cast<uint16_t>(from.w[0] ^ to.w[0]);
                    if ((cur.w[0] & d) == (from.w[0] & d))
                        cur.w[0] = static_cast<uint16_t>(cur.w[0] ^ d);
                    for (int i = 1; i < 4; ++i)
                        if (cur.w[i] == from.w[i] && !(keepNewerEvents && from.w[i] != 0u))
                            cur.w[i] = to.w[i];
                    writeSeq(rdram, obj, cur);
                };
                if (sub == 1u && t.counter + 1u == next && !t.hidden && motion == t.motion)
                {
                    undo(t.post, t.pre, false); // the second half sees what the tick's handler saw
                    t.hidden = true;
                    ++it;
                    continue;
                }
                if (sub > 1u && t.counter + sub == next && t.hidden && motion == t.motion) // k > 2
                {
                    if (t.stepped2)
                    {
                        for (int i = 1; i < 4; ++i)
                            if (t.post2.w[i] != 0u)
                                t.event[i] = t.post2.w[i];
                        undo(t.post2, t.pre, false);
                        t.stepped2 = false;
                    }
                    ++it;
                    continue;
                }
                if (sub == 0u && t.counter + k == next && t.hidden && motion == t.motion)
                {
                    if (t.stepped2)
                        undo(t.post2, t.post, true); // the tick's step's words; an event of the second half's own stands
                    else
                        undo(t.pre, t.post, false);
                    for (int i = 1; i < 4; ++i)
                        if (t.event[i] != 0u && (!t.stepped2 || t.post2.w[i] == 0u)) // k > 2
                            cur.w[i] = t.event[i], writeSeq(rdram, obj, cur);
                }
                it = g_seqTick.erase(it);
            }
        }

        void motionSpeedHold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_U32(ctx, 2, 0x740000u);
            const uint32_t obj = GPR_U32(ctx, 17);
            if (obj < 0x100000u || obj >= PS2_RDRAM_SIZE - 0x500u || !motion60(rdram))
                return;
            seqAfter(rdram, obj);
            uint32_t motion = 0;
            std::memcpy(&motion, &ram8(rdram, obj + 0x428u), sizeof(motion));
            const uint32_t counter = gameFrames(rdram);
            auto it = g_motionSpeed.find(obj);
            const float frame = ramF32(rdram, obj + 0x430u);
            const bool runsOn = it != g_motionSpeed.end() && counter - it->second.counter <= recordAge() && it->second.motion == motion && frame >= it->second.frame;
            const bool onTick = runsOn ? it->second.onTick : !thinkSkipped(rdram);
            if (it != g_motionSpeed.end() && game::rate::earlierThisFrame(it->second.counter, counter) && it->second.motion == motion)
            {
                setRamF32(rdram, obj + 0x440u, it->second.speed);
                it->second.frame = frame, it->second.onTick = onTick;
                return;
            }
            float speed = 1.0f;
            std::memcpy(&speed, &ram8(rdram, obj + 0x440u), sizeof(speed));
            g_motionSpeed[obj] = MotionSpeed{counter, motion, speed, frame, onTick};
            if ((counter & 0x3FFu) == 0u)
                for (auto e = g_motionSpeed.begin(); e != g_motionSpeed.end();)
                    e = counter - e->second.counter > recordAge() ? g_motionSpeed.erase(e) : std::next(e);
        }
        void motionSnap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const float step = ctx->f[21];
            ctx->f[2] = ctx->f[0] + step;
            if (!motion60(rdram))
                return;
            if (step == game::rate::perUpdate() && lastUpdate(rdram))
                ctx->f[1] = step; // c.eq.s f21, f1: snap
            else if (step == 1.0f)
                ctx->f[1] = -1.0f; // a 2.0 step at 30: no snap
        }

        // The end of a motion that does not loop (enemies; Dec 7, the rate lab): the game ends it on the pose whose next step
        // would pass the last frame, so a motion stepping 2 a frame with 10 frames ends on frame 8. By half steps it went on to
        // 9, and the enemy moved and turned with it: mode 0 phase 99's spin 15 degrees too far, the spinning knock-back (1/7)
        // 19; every motion on the faster difficulty levels, up to half a step. The tick asks with the whole 30 FPS step.
        // Replaces cvt.s.w f0,f0 at 0x158060 (f0 the last frame, f1 the next one, f21 the step; then c.le.s f1,f0).
        void motionEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, 17);
            const float last = static_cast<float>(std::bit_cast<int32_t>(ctx->f[0])), step = ctx->f[21];
            const float next = ctx->f[1] + step * static_cast<float>(game::rate::k() - 1u);
            ctx->f[0] = last;
            if (!motion60(rdram) || thinkSkipped(rdram) || ctx->f[1] > last || next <= last || step == game::rate::perUpdate())
                return;
            if (motionLoops(rdram, obj) || !game::rate::hold::inTickHandler(rdram, obj))
                return;
            if (const auto it = g_motionSpeed.find(obj); it != g_motionSpeed.end() && it->second.onTick)
                ctx->f[1] = next;
        }

        // The launched enemy's flight (mode 1 phase 9 step 1, func_002557F8 0x255AEC / 0x255AF8): y += vy, vy -= 0.026
        // a frame, without the speed rate the other airborne states multiply in, so at 60 the arc ran in half the time
        // (66sec case, Oct 31: 18 vblanks in the air instead of 36, the horizontal speed right). At 60 half steps that
        // meet the 30 FPS arc on every 30 FPS frame: y += vy / 2 + g / 8, vy -= g / 2 (f2 = g).
        // Texture scrolls in the effect code below the forced slow paths (0x2E0000..0x2F5000), stepped once a game frame
        // with no rate: UvScroll_step (0x2EAA0C / 0x2EAA14: +0x2B8 / +0x2BC += +0x2C0 / +0x2C4, a vtable method) and
        // ScrollObj_advanceScroll (0x2EC34C: +0x2D8 += +0x2DC; trails and others). At 60 they scrolled twice as fast
        // (Nov 1, K: the first room's sky clouds and the dust drifting over the ground, the demon's summoning clouds).
        // Visual only: half the step each vblank (k: 1/k).
        template <int Dst, int A, int B>
        void scrollHalf(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->f[Dst] = ctx->f[A] + ctx->f[B] * perUpdate(); }
        // cModel_ScrollTexture (0x14E4D0: the model's texture scroll += its speed x f12, every call) is given the
        // enemies' rate +0x5A8 by enemy code (already half at 60) but a plain 1.0 by cObjSimple_Update (0x2B6974) and
        // func_001B76D8 (0x1B7740), once a game frame: those objects' textures scrolled twice as fast at 60 (Nov 1, K:
        // the first room's sky clouds still fast after the effect scrolls). Replaces mtc1 at,f12 (1.0): 0.5.
        void modelScrollHalf(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->f[12] = perUpdate(); }
        // The map's scroll objects (vtable 0x450CE8: the sky domes and other texture-scrolled map pieces, every room;
        // Nov 2, K: the sky clouds twice as fast at 60 everywhere; found in the standing case's RAM snapshots: the dome's
        // texture-matrix V offset fell 0.06 a second at 30 and 0.12 at 60). Their time step is GameWork +0x574 x the
        // object rate 0x754C48, 1.0 a game frame at either rate (moveMotion halves its own copy, these do not), and
        // some of their phases come from the frame counter GameWork +0x210 directly. At 60: the step halved, the
        // counter read as half the vblanks. Visual only (k: 1/k).
        // func_00319970 (+0x38C / +0x390 += speed x step): mul.s f1,f0,f20 at 0x319A80 and 0x319B54.
        void mapScrollStep(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->f[1] = ctx->f[0] * ctx->f[20] * perUpdate(); }
        // The stage 5 boat ride's scrolling town (r501, func at 0x79A7C0: K, Nov 7, case boat_too_fast: the buildings
        // slid by 0.11 a game frame at both rates, 3.3 m/s at 30 and 6.6 at 60): its step is GameWork +0x574 x the
        // object rate 0x754C48 (1.0 at either rate, as the map scroll objects above), which then moves the scenery
        // (+0x394 -= step x 0.11, wrapped at 550) and its texture phase (+0x2E4 += step x 0.002). The only room-DLL read
        // of 0x754C48 (census of all 79 room DLLs, Nov 7). Replaces mul.s f4,f4,f0 at 0x79A7FC: half while the game
        // runs at 60.
        // Dropped items (func_001C0678, the item object: heals, roulette reels, magazines; T1's case "Item drop speed",
        // Nov 7): substep 1 pops the item up and lets it fall, `pos += vel (+0x610); vel.y -= g (+0x600, 0.02)` once a
        // frame with no rate (spawn func_001C0128: vel.y 0.2), and the settled state pulls it down the same way; at 60
        // both ran twice as fast. Half steps that put every tick on the 30 FPS arc (position first, then the pull):
        // pos += vel / 2 + (0, g / 8, 0) at the vadd (0x1C07FC / 0x1C0ACC), vel.y -= g / 2 at the sub.s (0x1C0838 /
        // 0x1C0B08). s2 = the item. Cutscenes (divider 2) keep the full steps.
        void itemDropMove(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces vadd.xyz vf4,vf4,vf5
        {
            alignas(16) float a[4], b[4];
            _mm_store_ps(a, ctx->vu0_vf[4]);
            _mm_store_ps(b, ctx->vu0_vf[5]);
            const bool half = motion60(rdram);
            for (int i = 0; i < 3; ++i)
                a[i] += half ? perUpdate() * b[i] : b[i];
            if (half)
            {
                float g = 0.0f;
                std::memcpy(&g, &ram8(rdram, GPR_U32(ctx, 18) + 0x600u), sizeof(g));
                a[1] += g * arcTerm();
            }
            ctx->vu0_vf[4] = _mm_load_ps(a);
        }
        void itemDropPull(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces sub.s f0,f0,f1 (f1 = g)
        {
            ctx->f[0] = ctx->f[0] - ctx->f[1] * (motion60(rdram) ? perUpdate() : 1.0f);
        }
        // The falling basin (func_001BBC08 step 3; Dec 9, chat C's census) moves by its speed, then slows it by g: split in
        // k plain parts the position fell g (k - 1) / (2k) a frame behind (0.15 after the 30 frames at 60, on x, y and z). The move takes
        // the speed + g (k - 1) / (2k) for its update, then the speed is put back: every tick on the 30 FPS arc. Before
        // mtc1 at,f13 at 0x1BBD28 (step 3 jumps in at 0x1BBD24, its lwc1 f12 in the beql's delay slot) and before lwc1
        // f0,0x100(s0) at 0x1BBD34 (after the jal); s0 = the basin. The 60 FPS reference (fps60_reference.toml: the lab and
        // fuzz.py) of om_more.cpp's native, which does the same.
        uint32_t g_basinSpeed[3] = {};
        void basinArc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t at = (GPR_U32(ctx, 16) + 0x330u) & PS2_RAM_MASK;
            std::memcpy(g_basinSpeed, rdram + at, sizeof(g_basinSpeed));
            const float lift = 0.02f * arcTerm() * updatesF(); // g (k - 1) / (2k), g = 0.02f (0x3CA3D70A, the step 0x1BBD44)
            for (uint32_t i = 0; i < 3u; ++i)
                setRamF32(rdram, at + 4u * i, ramF32(rdram, at + 4u * i) + lift);
        }
        void basinArcEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            std::memcpy(rdram + ((GPR_U32(ctx, 16) + 0x330u) & PS2_RAM_MASK), g_basinSpeed, sizeof(g_basinSpeed));
        }
        // Door-kun's swing wait (func_001ACB78 step 0, falling through into step 1's count in the same update; Dec 9, chat C's
        // census): N = 15 + (irand & 15) frames is (N - 1) k + 1 updates (at 60 the patches took & 31 + 30: another number from
        // the same roll, up to 8 frames off). Replaces addiu v0,v0,0xF at 0x1ACBC0 (v0 = irand & 15). The 60 FPS reference
        // (fps60_reference.toml) of om_more.cpp's native, as the wobble below.
        void doorKunSwingWait(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_S32(ctx, 2, (GPR_S32(ctx, 2) + 14) * static_cast<int32_t>(game::rate::k()) + 1);
        }
        // Its wobble (steps 2 / 3: +5 degrees, back, 8 times) steps once a 30 FPS frame: on the frame's later updates the arms
        // keep their angle (at 60 they trembled twice as fast). Replaces the step load lbu v1,0x2F6(s0) at 0x1ACB88: those
        // updates read step 7, which the switch leaves at once.
        void doorKunWobbleHold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t step = ram8(rdram, GPR_U32(ctx, 16) + 0x2F6u);
            SET_GPR_U32(ctx, 3, (step == 2u || step == 3u) && skipFrame(rdram) ? 7u : step);
        }
        void r501BoatStep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[4] = ctx->f[4] * ctx->f[0] * (motion60(rdram) ? perUpdate() : 1.0f);
        }

        // Gene's position one 30 FPS frame ago (Dec 7, the rate lab): his update ends with +0x630 = the last update's end
        // position, and func_0012A578 (called only by the enemies' common update, 0x209594) aims at pos + 3 x (pos -
        // +0x630): where he will be in 3 frames, the point behind their "distance to Gene" (+0x1690, +0x618). At 60 an
        // update is half a frame, so they looked 1.5 frames ahead (0.4 m for 0.8 when he runs). +0x630 keeps the position
        // k updates back, so the 30 FPS frame's last update gives the PS2's point. Its other reader, the run's coat wind (|pos - +0x630| x 0.04,
        // 0x10C5D8), gets a whole frame's way too. Whatever places Gene (a warp: his setPos writes +0x490) leaves no way behind
        // him on the PS2: then the game's value stays. Runs after the store, before lw v0,0xF0(s1).
        struct GeneTrail
        {
            using Point = std::array<uint32_t, 3>;
            uint32_t frame = 0xFFFFFFFFu, object = 0;
            Point ended{};            // where his last update ended
            std::vector<Point> ends;  // the updates' ends before that, newest first (k - 1 of them)
        };
        GeneTrail g_geneTrail;
        bool g_geneTrailRestored = false;
        void geneTrail(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            static uint32_t loads = 0;
            if (const uint32_t count = ps2x::savestate::loadCount(); count != loads)
            {
                if (!g_geneTrailRestored) // a state from before this
                    g_geneTrail = GeneTrail{};
                g_geneTrailRestored = false;
                loads = count;
            }
            GeneTrail &trail = g_geneTrail;
            const uint32_t object = GPR_U32(ctx, 17), now = gameFrames(rdram);
            uint8_t *at = rdram + ((object + 0x630u) & PS2_RAM_MASK);
            GeneTrail::Point end; // the last update's end
            std::memcpy(end.data(), at, sizeof(end));
            if (!motion60(rdram) || trail.frame + 1u != now || trail.object != object || trail.ended != end)
                trail.ends.clear();
            if (!trail.ends.empty())
                std::memcpy(at, trail.ends.back().data(), sizeof(end));
            trail.ends.insert(trail.ends.begin(), end);
            trail.ends.resize(std::min<size_t>(trail.ends.size(), std::max(game::rate::k(), 2u) - 1u));
            uint32_t position = 0;
            std::memcpy(&position, rdram + ((object + 0xF0u) & PS2_RAM_MASK), 4);
            std::memcpy(trail.ended.data(), rdram + (position & PS2_RAM_MASK), sizeof(end));
            trail.frame = now, trail.object = object;
        }
        void installGeneTrailState() // "kamite.trail60": into save states, so test cases replay it
        {
            ps2x::savestate::registerExtension(
                "kamite.trail60",
                [](ps2x::state::Writer &out) {
                    uint32_t version = 1u;
                    std::vector<uint32_t> words{g_geneTrail.frame, g_geneTrail.object};
                    words.insert(words.end(), g_geneTrail.ended.begin(), g_geneTrail.ended.end());
                    for (const GeneTrail::Point &p : g_geneTrail.ends)
                        words.insert(words.end(), p.begin(), p.end());
                    ps2x::state::fields(out, version, words);
                },
                [](ps2x::state::Reader &in) {
                    uint32_t version = 0u;
                    std::vector<uint32_t> words;
                    ps2x::state::fields(in, version, words);
                    g_geneTrail = GeneTrail{};
                    if (words.size() >= 5u)
                    {
                        g_geneTrail.frame = words[0], g_geneTrail.object = words[1];
                        std::copy_n(words.begin() + 2, 3, g_geneTrail.ended.begin());
                        for (size_t i = 5; i + 3u <= words.size(); i += 3u)
                            g_geneTrail.ends.push_back({words[i], words[i + 1u], words[i + 2u]});
                    }
                    g_geneTrailRestored = true;
                });
        }

        // Counters in the room scripts' sleep(1) loops the Nov 25 census missed (Dec 7, claude/rate-lab-b.md R2, R3).
        void r204WaitStep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // slt v0,zero,s3 (0x799E04), then s3 -= v0
        {
            SET_GPR_U32(ctx, 2, !skipFrame(rdram) && GPR_S32(ctx, 19) > 0 ? 1u : 0u);
        }
        void r201SecondWave(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // slti v0,v0,0x1C3 (0x79A678; v0 = s7, s7 + 1 in the next delay slot)
        {
            if (skipFrame(rdram))
            {
                SET_GPR_S32(ctx, 23, GPR_S32(ctx, 23) - 1);
                SET_GPR_U32(ctx, 2, 1u);
                return;
            }
            SET_GPR_U32(ctx, 2, GPR_S32(ctx, 2) < 0x1C3 ? 1u : 0u);
        }

        // The kickable rocks (cOm5e, r206; func_001B0540; Dec 7): pos += v; v *= d (0.7 rolling, 0.95 falling); v.y -= g (0.02), a
        // game frame with no rate. An update's share, s = d^(1/k), w = (1 - s) / (1 - d): pos += v w (y while it moves + g w^2 /
        // (1 - s) (1 - 1 / (w k))), v *= s, v.y -= g w: k updates = one 30 FPS frame. At rest only v.y steps (w = 1 / k).
        struct RockStep
        {
            float w = 0.0f, rise = 0.0f;
        };
        RockStep rockStep(uint8_t *rdram, uint32_t object)
        {
            const bool falling = ram8(rdram, object + 0x624u) == 1u, rolling = ram8(rdram, object + 0x625u) == 1u;
            const float k = static_cast<float>(game::rate::k());
            if (!falling && !rolling)
                return {1.0f / k, 0.0f};
            const float d = falling ? 0.95f : 0.7f, s = game::rate::root(d), w = (1.0f - s) / (1.0f - d);
            return {w, 0.02f * w * w / (1.0f - s) * (1.0f - 1.0f / (w * k))};
        }
        void rockMove(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // vadd.xyz vf4,vf4,vf5 (0x1B05DC)
        {
            const RockStep step = rockStep(rdram, GPR_U32(ctx, 17));
            alignas(16) float a[4], b[4];
            _mm_store_ps(a, ctx->vu0_vf[4]);
            _mm_store_ps(b, ctx->vu0_vf[5]);
            for (int i = 0; i < 3; ++i)
                a[i] += step.w * b[i];
            a[1] += step.rise;
            ctx->vu0_vf[4] = _mm_load_ps(a);
        }
        // A hit cOm10's slide (cOmBreakSlide phase 5, func_0018F858: pos += v at the vadd 0x18FA0C, v *= 0.9 through mfc1 t0,f0 at
        // 0x18FA24, once a game frame with no rate: twice as fast at 60). With rockDamp's root on the factor, the move of an
        // update is v / (1 + r + .. + r^(k - 1)), r = 0.9^(1/k): every tick on the 30 FPS path. The 60 FPS reference of
        // om_breaks.cpp's native (Dec 10, claude/suspicions-map.md).
        void slidePush(uint8_t *, R5900Context *ctx, PS2Runtime *) // vadd.xyz vf4,vf4,vf5 (0x18FA0C)
        {
            const float w = 1.0f / game::rate::geomSum(game::rate::root(0.9f));
            alignas(16) float a[4], b[4];
            _mm_store_ps(a, ctx->vu0_vf[4]);
            _mm_store_ps(b, ctx->vu0_vf[5]);
            for (int i = 0; i < 3; ++i)
                a[i] += w * b[i];
            ctx->vu0_vf[4] = _mm_load_ps(a);
        }
        void rockDamp(uint8_t *, R5900Context *ctx, PS2Runtime *) // mfc1 t0,f0 (0x1B060C), t0 = d
        {
            const float s = game::rate::root(ctx->f[0]);
            uint32_t bits = 0;
            std::memcpy(&bits, &s, sizeof(bits));
            SET_GPR_S32(ctx, 8, static_cast<int32_t>(bits));
        }
        void rockGravity(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // add.s f0,f0,f1 (0x1B0630), f1 = -0.02
        {
            ctx->f[0] = ctx->f[0] + ctx->f[1] * rockStep(rdram, GPR_U32(ctx, 17)).w;
        }

        // lwc1 F,Offset(Base) of a step added once an update: 1/k of it (cOm5c's spin, the add.s sits in a jal's delay slot).
        template <int F, int Base, int32_t Offset>
        void floatLoadPerUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            float v = 0.0f;
            std::memcpy(&v, rdram + ((GPR_U32(ctx, Base) + static_cast<uint32_t>(Offset)) & PS2_RAM_MASK), sizeof(v));
            ctx->f[F] = v / static_cast<float>(game::rate::k());
        }

        // mov.s Dst,Src of a push given once an update (the rooms' wind on hanging cloth, Cloth_AddWind's f13): 1/k of it.
        template <int Dst, int Src>
        void floatMovPerUpdate(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Dst] = ctx->f[Src] / static_cast<float>(game::rate::k());
        }



        // Thrown and dropped things (y += v r; v -= g r, r = GetSpeedRate in f20; family 12b): k updates of the frame fell g r^2 k (k - 1)
        // / 2 short of the PS2's arc. Replaces sub.s V,V,G (G = g r), after the y step: y (+0xF0 -> +4) += G r (k - 1) / 2.
        template <int V, int G, int Base>
        void arcFall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const float g = ctx->f[G];
            ctx->f[V] = ctx->f[V] - g;
            uint32_t at = 0;
            std::memcpy(&at, rdram + ((GPR_U32(ctx, Base) + 0xF0u) & PS2_RAM_MASK), sizeof(at));
            float y = 0.0f;
            std::memcpy(&y, rdram + ((at + 4u) & PS2_RAM_MASK), sizeof(y));
            y += g * ctx->f[20] * static_cast<float>(game::rate::k() - 1u) * 0.5f;
            std::memcpy(rdram + ((at + 4u) & PS2_RAM_MASK), &y, sizeof(y));
        }

        // The map's scroll objects under flag 0x10000: mul.s f0,f0,f20 (0x319C5C / 0x319C70), a step an update; 1/k of it.
        void mapScrollPlain(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[0] = ctx->f[0] * ctx->f[20] / static_cast<float>(game::rate::k());
        }

        // sltiu a0,s0,0x14 (0x79D9E0): the cannon game's result screen picks its state; on second halves the states that only
        // roll and wait (0..17) are skipped. Its layout moves and draws after the switch, the press is read in state 19.
        void r501ResultTick(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t state = GPR_U32(ctx, 16);
            SET_GPR_U32(ctx, 4, state < 0x14u && !(state < 0x12u && skipFrame(rdram)) ? 1u : 0u);
        }

        // The map textures' sine sway (func_00319970, flags 0x800 / 0x400): the angle = the game's frame counter (+ 180 for V) mod the period
        // in s3. Replaces cvt.s.w f12,f12 (0x319AF4, 0x319BCC): the counter in 30 FPS frames, the updates between them too.
        template <uint32_t Add>
        void mapSwayAngle(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const double frames = static_cast<double>(gameFrames(rdram)) / game::rate::k() + Add;
            const uint32_t period = GPR_U32(ctx, 19);
            ctx->f[12] = static_cast<float>(period != 0u ? std::fmod(frames, static_cast<double>(period)) : 0.0);
        }

        // The stage 5 cannon minigame at 60 (r501, K Nov 7, case cannon_minigame_too_fast): its tasks sleep(1) and step
        // once a game frame with no rate, so every target, the crosshair and the banner ran at twice the speed. The tasks
        // keep running every vblank (they draw: holding them every other vblank flickered, 68e079a), and each step is
        // made the 60 FPS form of its 30 FPS self, so the values at every even vblank are the 30 FPS ones:
        //   x += c                     -> x += c / 2                     (floatAddHalf / floatSubHalf)
        //   v += a; x += v             -> v += a/2; x += v/2 + a/8       (the cannonballs: r501BallMove)
        //   x += (t - x) k             -> k' = 1 - sqrt(1 - k)           (lerpRoot)
        //   x *= r                     -> r' = sqrt(r)                   (mulRoot)
        //   v += a; x += v; v *= d     -> a/2, x += v / (1 + sqrt d), d' = sqrt d (aim: r501AimDamp; banner: geomAdd)
        //   timers, frame counters     -> every other vblank (the countdown rule)
        template <int Dst, int A, int B>
        void floatSubHalf(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Dst] = ctx->f[A] - ctx->f[B] * perUpdate();
        }
        template <int Dst, int A, int K>
        void lerpRoot(uint8_t *, R5900Context *ctx, PS2Runtime *) // mul.s Dst,A,K: (t - x) x k
        {
            const float k = ctx->f[K];
            ctx->f[Dst] = ctx->f[A] * (k > 0.0f && k < 1.0f ? 1.0f - game::rate::root(1.0f - k) : k);
        }
        template <int Dst, int A, int R>
        void mulRoot(uint8_t *, R5900Context *ctx, PS2Runtime *) // mul.s Dst,A,R: x x r (a decay)
        {
            ctx->f[Dst] = ctx->f[A] * game::rate::root(ctx->f[R]); // r^(1/k) (r <= 0 as it is)
        }
        // x += v ahead of v *= r (R holds r): x += v / (1 + sqrt r).
        template <int Dst, int A, int V, int R>
        void geomAdd(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const float r = ctx->f[R];
            ctx->f[Dst] = ctx->f[A] + ctx->f[V] / geomSum(r > 0.0f ? game::rate::root(r) : 0.0f);
        }
        // Enemy slides that copy their own velocity +0x5C0 into the null speed +0x330 every frame with no speed rate and
        // damp it by a constant each frame (v *= d; null speed = v; addNullSpeed x 1.0): mode 0 phase 25 step 5 (the
        // dash's run-out for the kinds that are not Elvis, d 0.95), mode 1 phase 3 step 3 (the slide along the floor
        // after a knock-back, d 0.92) and mode 1 phase 35 step 3 (d 0.92); the census of every +0x330 write in the ELF
        // found no other. At 60 they ran twice as fast (ROULETTE_SWITCH, kind 0x202: 4.12 m in 0.25 s against 0.47 s
        // at 30). The damping takes mulRoot (sqrt d, at the mul.s) and each component of the copy v x sqrt d / (1 + sqrt d),
        // so every second vblank has the 30 FPS velocity and position whichever half the slide starts in. DampBits =
        // the game's own d (lui / ori at the site).
        template <int F, int Base, uint32_t Offset, uint32_t DampBits>
        void slideCopy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // lwc1 F,Offset(Base): one velocity component
        {
            const uint32_t bits = DampBits;
            float d = 0.0f, v = 0.0f;
            std::memcpy(&d, &bits, sizeof(d));
            std::memcpy(&v, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), sizeof(v));
            // k = 2 as it has always been written: d is the template's constant, so the compiler works r / (1 + r) out
            // (rounded to nearest, where the game thread rounds toward zero: 1 ulp apart for d = 0.92; the native slides
            // do the same, hit_e.cpp / act_b.cpp)
            if (game::rate::k() == 2u)
            {
                const float r = std::sqrt(d);
                ctx->f[F] = v * (r / (1.0f + r));
                return;
            }
            const float r = game::rate::root(d);
            ctx->f[F] = v * (lastPower(r) / geomSum(r)); // r^(k - 1) / (1 + r + .. + r^(k - 1))
        }
        template <int Reg>
        void countupReg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // addiu Reg,Reg,1
        {
            const int32_t value = GPR_S32(ctx, Reg);
            SET_GPR_S32(ctx, Reg, skipFrame(rdram) ? value : value + 1);
        }
        // CannonGame's balls (0x79E168 vy += -0.02, then position += velocity at 0x79E184): with vy += -0.01 a vblank,
        // position += v/2 + (0, g/8, 0) lands on the 30 FPS arc (and the aim predictor's) at every even vblank.
        void r501BallMove(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            alignas(16) float a[4], b[4];
            _mm_store_ps(a, ctx->vu0_vf[4]);
            _mm_store_ps(b, ctx->vu0_vf[5]);
            for (int i = 0; i < 3; ++i)
                a[i] += perUpdate() * b[i];
            a[1] += -0.02f * arcTerm(); // k = 2: -0.02 / 8
            ctx->vu0_vf[4] = _mm_load_ps(a);
        }
        // The hit banner's wobble (0x79EF5C / 0x79EFAC: phase = +0x6C x 0x1C8 / x 0xEA): +0x6C now counts every other
        // vblank (0x79F020, raised at the end of the even vblank), so the odd vblank takes it half a count back.
        template <int Reg>
        void r501BannerPhase(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // mult v0,v0,Reg
        {
            const int32_t step = GPR_S32(ctx, Reg);
            int32_t value = GPR_S32(ctx, 2) * step;
            if (const uint32_t sub = game::rate::subStep(rdram), k = std::max(2u, game::rate::k()); sub != 0u) // (n - 1 + sub / k) x step
                value -= static_cast<int32_t>(static_cast<int64_t>(step) * (k - sub) / static_cast<int64_t>(k));
            SET_GPR_S32(ctx, 2, value);
            ctx->lo = static_cast<uint64_t>(static_cast<int64_t>(value));
            ctx->hi = 0;
        }
        // StateNeutral's aim (0x79F3A8..0x79F410): v -= stick x a, angle += v, v *= d (d 0.8 / 0.92 per axis), per frame.
        float g_aimMove[2] = {1.0f, 1.0f};
        template <int Axis, int Dst, int A, int D>
        void r501AimDamp(uint8_t *, R5900Context *ctx, PS2Runtime *) // mul.s Dst,A,D
        {
            const float root = ctx->f[D] > 0.0f ? game::rate::root(ctx->f[D]) : 0.0f;
            g_aimMove[Axis] = 1.0f / geomSum(root);
            ctx->f[Dst] = ctx->f[A] * root;
        }
        template <int Axis, int Dst, int A, int V>
        void r501AimAdd(uint8_t *, R5900Context *ctx, PS2Runtime *) // add.s Dst,A,V
        {
            ctx->f[Dst] = ctx->f[A] + ctx->f[V] * g_aimMove[Axis];
        }
        // func_00318B58's step f23 (counter x f23 at 0x319470, a vector step at 0x3190B8): mul.s f23,f0,f1 at 0x318BB4.
        void mapScrollStep23(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->f[23] = ctx->f[0] * ctx->f[1] * perUpdate(); }
        // func_00318B58's camera-locked dome: V += (counter & 0xFF) / 256 (mul.s f0,f2,f0 at 0x319088): half the count.
        void mapScrollCounter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[0] = std::fmod(static_cast<float>(gameFrames(rdram)) * perUpdate(), 256.0f) * ctx->f[0];
        }
        // func_00318B58's wobble phase: the counter as a float in f3 (both paths meet at 0x3191A0): half of it.
        void mapScrollPhase(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->f[3] *= perUpdate(); }
        void launchRise(uint8_t *, R5900Context *ctx, PS2Runtime *) // add.s f1,f1,f0
        {
            ctx->f[1] = ctx->f[1] + ctx->f[0] * perUpdate() + ctx->f[2] * arcTerm();
        }
        void launchFall(uint8_t *, R5900Context *ctx, PS2Runtime *) // sub.s f0,f0,f2
        {
            ctx->f[0] = ctx->f[0] - ctx->f[2] * perUpdate();
        }

        // The other airborne states (family 12b, Nov 1; case "Goon jump out of juggle incorrect speed", the juggle
        // mode 1 phase 8): y += vy x rate, then vy -= g x rate. Two half steps at 60 land g x rate^2 / 4 short of
        // the 30 FPS frame's y += vy (the juggle's peak 0.058 m low over an 18-frame rise). This replaces the vy store
        // `swc1 fF, 0x5C4(base)` that follows the y step: store, then y += (vy before - vy after) x rate / 2 (=
        // g x rate^2 / 2), which puts every 30 FPS frame's y back on the 30 FPS arc. Sites: tools in fps60-notes 12b.
        // Gene's fall (Nov 1, static read; his common update func_00108AB0 0x10954C..0x1095E8): once he is 0.4 m or more
        // above the floor, vy (+0x1608) -= g (+0x1604, 0.02 from 0x1088AC), then y += vy, every game frame and without
        // a rate: at 60 he fell with 4x the acceleration. Exact half steps for this order (speed first): vy -= g / 2,
        // y += vy / 2 - g / 8 (k frames per 30 FPS frame: vy -= g / k, y += vy / k - g (k - 1) / (2 k^2)).
        template <int Dst, int V, int G>
        void geneFallSpeed(uint8_t *, R5900Context *ctx, PS2Runtime *) // sub.s Dst, V, G
        {
            ctx->f[Dst] = ctx->f[V] - ctx->f[G] * perUpdate();
        }
        template <int Dst, int V>
        void geneFallY(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // add.s Dst, Dst, V (y + new vy); Gene in s1
        {
            float g = 0.0f;
            std::memcpy(&g, rdram + ((GPR_U32(ctx, 17) + 0x1604u) & PS2_RAM_MASK), 4);
            ctx->f[Dst] = ctx->f[Dst] + ctx->f[V] * perUpdate() - g * arcTerm();
        }

        template <int F, int Base>
        void airStep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, Base);
            const float after = ctx->f[F];
            float before = 0.0f, rate = 0.0f, y = 0.0f;
            uint32_t pos = 0u;
            std::memcpy(&before, rdram + ((obj + 0x5C4u) & PS2_RAM_MASK), 4);
            std::memcpy(&rate, rdram + ((obj + 0x5A8u) & PS2_RAM_MASK), 4);
            std::memcpy(rdram + ((obj + 0x5C4u) & PS2_RAM_MASK), &after, 4);
            std::memcpy(&pos, rdram + ((obj + 0xF0u) & PS2_RAM_MASK), 4);
            if (pos == 0u)
                return;
            std::memcpy(&y, rdram + ((pos + 4u) & PS2_RAM_MASK), 4);
            y += (before - after) * rate * (updatesF() - 1.0f) * 0.5f; // x (k - 1) / 2
            std::memcpy(rdram + ((pos + 4u) & PS2_RAM_MASK), &y, 4);
        }

        // cGameObj_SetTgtTurn (0x2A7498) is 60-aware: the turn per call is f12 x GameWork +0x55C (1.0, or 0.5 when the
        // divider is 1: func_0030AC40 0x30AF14). 182 callers pass f12 = the enemy's speed rate x a turn step, and the
        // rate is 0.5 at 60 too (0x29059C), so those turns ran at a quarter speed (66sec case, Oct 31: the grab lunge,
        // phase 75 step 1, turned 0.065 a vblank against 0.26 a 30 FPS frame and went 0.1 m wide). Replaces the
        // mul.s f13,f12,f0 at 0x2A74B0: x2 for those callers (ra - 8) on an object in cEmManage's list. Nov 6 (T1: Elvis'
        // ring of fire homed poorly at 60): + 12 enemy sites the census window missed, and the objects that pass
        // GetSpeedRate x a step (the homing bullets cOmbe: they turned at a quarter, half per 30 FPS frame).
#include "kamite/fps60_turn_sites.inc"
        void tgtTurnRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            float step = ctx->f[12] * ctx->f[0];
            const uint32_t site = game::guest::siteOf(GPR_U32(ctx, 31)) - 8u;
            if ((std::binary_search(std::begin(kTgtTurnRateSites), std::end(kTgtTurnRateSites), site) &&
                 inEnemyList(rdram, GPR_U32(ctx, 16))) ||
                std::binary_search(std::begin(kTgtTurnObjectSites), std::end(kTgtTurnObjectSites), site))
                step *= updatesF();
            // A snap (pi a frame at 30: the knock-backs' set-ups 0x252174 / 0x253130 / 0x253EB0, 0x218508, 0x239D64, Gene's
            // 0x114B3C): most run once, so half a snap left him up to 90 degrees short.
            if (step * static_cast<float>(game::rate::k()) > 3.1415f)
                step = 3.1415927f;
            ctx->f[13] = step;
        }

        // SetMotionStep (0x158288) from enemy handlers with a step made of the enemy's own rate (+0x5A8, 0.5 at 60) or
        // cEmManage_GetSpeedRate (also 0.5): moveMotion already halves every advance at 60, so these motions ran at
        // half the PS2's speed (Nov 3, T1's "Azel pummel logic": phase 90 func_002383D0, SetMotionStep(rate x 2) at
        // 0x2385BC, 2 motion frames per 30 FPS frame at 30, 1 at 60). The manager's own call for every enemy is
        // doubled at 0x290584; these are the handlers' own calls (census of the 57 callers: Gene's pass his rate,
        // which stays the 30 FPS value; the mode 1 grab reactions 0x25C1FC.. copy Gene's; objects not checked).
        constexpr uint32_t kMotionStepRateSites[] = {
            0x22C984u, 0x22D3E0u, 0x2385A4u, 0x2385BCu, 0x2452A4u, 0x278B48u, // the enemy's +0x5A8 x a factor
        };
        // Nov 8 (T1's Demon Shannon case, room 0x602): cEmManage_GetSpeedRate is the halved rate for every caller, so
        // these are doubled whether or not the object is in cEmManage's list. Shannon's familiar (kind 0x263, update
        // func_0027BB78) is not in the list: it takes its owner's (+0x1580) +0x5A8, else GetSpeedRate, and its motion
        // ran at a quarter of the PS2's speed (motion frames 15 a second at 60), so its volley's fire window (seq bit 0,
        // a shot every 6 / rate frames) lasted twice as long: twice the projectiles. 0x280900 / 0x282BD8 (the sync states
        // func_002808D8 / 00282BB0) are gone from the list: they copy Gene's +0x5A8, which is the 30 FPS value.
        constexpr uint32_t kMotionStepGetSpeedRateSites[] = {0x27E0ECu, 0x27F1F0u, 0x2819A8u};
        constexpr uint32_t kMotionStepOwnerRateSite = 0x27BBCCu, kMotionStepOwnerOffset = 0x1580u;
        // Objects (Nov 6, T1's "Conchita and possibly whip ladies broken whip physics"): the weapons cOmWeapon (the whip
        // ladies' whips: object em +0x6F0, state 6) set their motion step from cEmManage_GetSpeedRate (0.5 at 60) or
        // copy their holder's +0x5A8: the whip's motion ran at +0x444 0.5 at 60 (1.0 at 30), so it unfolded and folded
        // back slowly. x2 where the rate is the halved kind: GetSpeedRate always; a holder's rate only when the holder is
        // an enemy (Gene's rate stays the 30 FPS value). Holder offset 0 = GetSpeedRate only.
        struct MotionStepObjectSite
        {
            uint32_t site, holder;
        };
        constexpr MotionStepObjectSite kMotionStepObjectSites[] = {
            {0x1C80C0u, 0x644u}, // func_001C8020: the holder's +0x5A8 (always a holder)
            {0x1CB060u, 0x600u}, // func_001CB030: the holder's (+0x600) +0x5A8, else GetSpeedRate
            {0x1CB430u, 0x600u}, // func_001CB400: same
            {0x1CB84Cu, 0u},     // func_001CB828 / 001CB8C0 / 001CB990 / 001CEF28: GetSpeedRate
            {0x1CB8E4u, 0u},
            {0x1CB9B4u, 0u},
            {0x1CEF58u, 0u},
            // Nov 7 (K's case 2026-11-07_15-41-10, r601: the rolling boulders at half speed, motion frames 15 a second
            // at 60 against 30): the census of every other object caller of SetMotionStep, GetSpeedRate in f12.
            {0x1A5570u, 0u}, // func_001A5540: cOm50 (the boulder) state 0
            {0x1AA1F8u, 0u}, // func_001AA188: GetSpeedRate x GameWork +0x7A14
            {0x1AF0C0u, 0u}, // func_001AF098
            {0x1B8380u, 0u}, // func_001B8338
        };
        void motionStepRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // at SetMotionStep's entry
        {
            const uint32_t site = game::guest::siteOf(GPR_U32(ctx, 31)) - 8u;
            if (std::binary_search(std::begin(kMotionStepRateSites), std::end(kMotionStepRateSites), site) &&
                inEnemyList(rdram, GPR_U32(ctx, 4)))
            {
                ctx->f[12] *= updatesF();
                return;
            }
            if (std::find(std::begin(kMotionStepGetSpeedRateSites), std::end(kMotionStepGetSpeedRateSites), site) !=
                std::end(kMotionStepGetSpeedRateSites))
            {
                ctx->f[12] *= updatesF();
                return;
            }
            if (site == kMotionStepOwnerRateSite)
            {
                uint32_t owner = 0;
                std::memcpy(&owner, &ram8(rdram, GPR_U32(ctx, 4) + kMotionStepOwnerOffset), sizeof(owner));
                if (owner == 0u || inEnemyList(rdram, owner))
                    ctx->f[12] *= updatesF();
                return;
            }
            for (const MotionStepObjectSite &s : kMotionStepObjectSites)
            {
                if (s.site != site)
                    continue;
                uint32_t holder = 0;
                if (s.holder != 0u)
                    std::memcpy(&holder, &ram8(rdram, GPR_U32(ctx, 4) + s.holder), sizeof(holder));
                if (holder == 0u ? s.site != 0x1C80C0u : inEnemyList(rdram, holder))
                    ctx->f[12] *= updatesF();
                return;
            }
        }

        // The body push (Nov 3, T1's lunge cases: Gene's running attack no longer went through Azel at 60, the Elite
        // Robot Dude's lunges no longer went through Gene). cCollisionSolidManage_ChkHit (0x1348E8, a1 = the owner)
        // moves its owner out of every other active body sphere by the whole overlap (func_00134CB0). A sphere sits on
        // its owner's matrix +0x80, which Gene's update rebuilds only after the push (cModel_calcParts 0x1097BC after
        // ChkHit 0x109464) and an enemy's before it (0x209AAC / 0x209B54, ChkHit 0x209C2C). So at 30 each enemy is
        // pushed out of where Gene stood at the start of the frame, and Gene out of the enemies' last spheres: a lunge's
        // 0.3-0.5 m steps carry him past the enemy's centre and through (case Square lunge: Azel ends each frame 0.84 m
        // from Gene's start position, frame 27 -> 28 Gene's start is past him). At 60 the same push every vblank on
        // half steps holds him at 0.84 m minus half a step: never through. Here the characters' pushes run on the
        // second half only (for k: the last update), Gene's with the matrix he had at the tick (the 30 FPS frame's start): one push per 30 FPS
        // frame from the same positions as the PS2. The tick's overlap of up to half a step is visible for a vblank.
        // Objects (MoveObj's own ChkHit callers) push before they move: left as they are.
        GuestFunction g_origChkHit = nullptr;
        struct BodyMatrix
        {
            uint32_t counter = 0;
            uint8_t m[64] = {};
        };
        std::unordered_map<uint32_t, BodyMatrix> g_bodyMatrix;
        // The callers by return address: the player updates rebuild the matrix after the push (stale = true), the
        // enemy updates before it.
        bool bodyPushSite(uint32_t ra, bool &stale)
        {
            switch (ra)
            {
            case 0x10946Cu: // Gene, func_00108AB0
            case 0x102260u: // func_00102150 (calcParts 0x102350)
                stale = true;
                return true;
            case 0x209C34u: // enemies, func_00208BE0
            case 0x277690u: // func_00277568
            case 0x285AF0u: // func_002856C0
            case 0x28A17Cu: // func_00289E38
                stale = false;
                return true;
            default:
                return false;
            }
        }
        void bodyPush(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t owner = GPR_U32(ctx, 5), ra = GPR_U32(ctx, 31); // ra: where it returns
            bool stale = false;
            if (!g_fps60 || ctx->pc != 0x1348E8u || owner < 0x100000u || owner >= PS2_RDRAM_SIZE - 0x100u ||
                !bodyPushSite(game::guest::siteOf(ra), stale))
                return g_origChkHit(rdram, ctx, runtime);
            const uint32_t counter = gameFrames(rdram);
            if (!lastUpdate(rdram))
            {
                if (stale && !thinkSkipped(rdram))
                {
                    BodyMatrix &b = g_bodyMatrix[owner];
                    b.counter = counter;
                    std::memcpy(b.m, &ram8(rdram, owner + 0x80u), sizeof(b.m));
                }
                if ((counter & 0x3FFu) == 0u)
                    for (auto it = g_bodyMatrix.begin(); it != g_bodyMatrix.end();)
                        it = counter - it->second.counter > recordAge() ? g_bodyMatrix.erase(it) : std::next(it);
                SET_GPR_U32(ctx, 2, 0u); // the callers ignore it
                ctx->pc = ra;
                return;
            }
            const auto it = stale ? g_bodyMatrix.find(owner) : g_bodyMatrix.end();
            if (it == g_bodyMatrix.end() || !game::rate::earlierThisFrame(it->second.counter, counter)) // no tick seen (a load): as it is
                return g_origChkHit(rdram, ctx, runtime);
            // The position (+0xF0) points at the matrix's translation row (Gene: +0xF0 -> +0xB0): the swap moves him to
            // the tick's position too, and the push lands there. Restore the matrix, then add what the push moved
            // (Nov 3, T1's "Square lunge 2.0" on ac80751: restoring wiped Gene's push, so at 60 enemies never pushed
            // Gene at all; his contact steps equalled his free running-attack steps, 0.381 / 0.381 m at motion frame 7,
            // against 0.21 / 0.37 at 30, and his running attack went through a blocking Azel).
            uint32_t pos = 0;
            std::memcpy(&pos, &ram8(rdram, owner + 0xF0u), sizeof(pos));
            const bool posInMatrix = pos >= owner + 0x80u && pos + 12u <= owner + 0xC0u;
            uint8_t now[64];
            std::memcpy(now, &ram8(rdram, owner + 0x80u), sizeof(now));
            std::memcpy(&ram8(rdram, owner + 0x80u), it->second.m, sizeof(now));
            float before[3] = {}, after[3] = {};
            if (posInMatrix)
                std::memcpy(before, &ram8(rdram, pos), sizeof(before));
            g_origChkHit(rdram, ctx, runtime);
            if (posInMatrix)
                std::memcpy(after, &ram8(rdram, pos), sizeof(after));
            std::memcpy(&ram8(rdram, owner + 0x80u), now, sizeof(now));
            if (posInMatrix)
            {
                float p[3];
                std::memcpy(p, &ram8(rdram, pos), sizeof(p));
                for (int i = 0; i < 3; ++i)
                    p[i] += after[i] - before[i];
                std::memcpy(&ram8(rdram, pos), p, sizeof(p));
            }
        }

        // CustomIDWork_Main (0x2D5DE0): the per-frame animator of the "custom ID" UI pieces (slides, pulses, sine
        // bobs, colour pulses, timed shows) used by the fighting ring's menus and banners, the casino games (blackjack,
        // slots, the Chihuahua race) and a few HUD bars. Each call steps every animation by one frame, so at 60 they
        // all ran double (T1, Nov 13: the ring list's scroll arrows). Run on the 30 FPS frames only; the results stay
        // in the pieces, so they are drawn as they are on the frames between.
        GuestFunction g_origCustomIdMain = nullptr;
        void customIdMain(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (g_fps60 && ctx->pc == 0x2D5DE0u && thinkSkipped(rdram))
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            g_origCustomIdMain(rdram, ctx, runtime);
        }

        // cObjSimple_MoveBust (0x2B6A40, a0 = the object; from cObjSimple_Update every update): the women's bust jiggle, a
        // spring on part 29's rot.x with per-frame constants and no time factor (claude/cash.md), so at 60 it bounced
        // twice as fast and settled twice as quickly. Stepped on the 30 FPS frames only: the PS2's pace exactly (the
        // root's move on the frame between is carried in the next step's delta, its previous position +0x2FE0 being
        // written only by the step). On the frames between, the bone holds the last step's angle (written back in case
        // the motion rewrote it).
        GuestFunction g_origMoveBust = nullptr;
        struct BustHold
        {
            float angle = 0.0f;
            uint32_t frame = 0; // frame30 of the step
        };
        std::unordered_map<uint32_t, BustHold> g_bustHold; // object -> its last step (game thread)
        uint32_t bustPart(uint8_t *rdram, uint32_t obj)
        {
            if (ram8(rdram, obj + 0x2B4u) <= 29u)
                return 0u;
            uint32_t parts = 0, part = 0;
            std::memcpy(&parts, &ram8(rdram, obj + 0x278u), 4);
            if (parts < 0x100000u || parts >= PS2_RDRAM_SIZE - 0x80u)
                return 0u;
            std::memcpy(&part, &ram8(rdram, parts + 0x74u), 4);
            return part >= 0x100000u && part < PS2_RDRAM_SIZE - 0x110u ? part : 0u;
        }
        void moveBust(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            const bool live = g_fps60 && ctx->pc == 0x2B6A40u && obj >= 0x100000u && obj < PS2_RDRAM_SIZE - 0x3000u;
            if (live && thinkSkipped(rdram))
            {
                const auto it = g_bustHold.find(obj);
                if (const uint32_t part = bustPart(rdram, obj); part && it != g_bustHold.end() && it->second.frame == frame30(rdram))
                    std::memcpy(&ram8(rdram, part + 0x100u), &it->second.angle, 4);
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            g_origMoveBust(rdram, ctx, runtime);
            if (live)
                if (const uint32_t part = bustPart(rdram, obj))
                {
                    BustHold &h = g_bustHold[obj];
                    std::memcpy(&h.angle, &ram8(rdram, part + 0x100u), 4);
                    h.frame = frame30(rdram);
                }
        }

        // ColiseumBattle_StepResult (0x1EF180, a0 = the ring's battle object, +0x8 its sub-step): the round's end (the
        // CLEAR banner's holds, the prize tally of 1000 gold a frame with a tick sound, the waits before the fade). Its
        // sub-steps 0..9 are frame-counted, so on the frames between the 30 FPS ones only the common tail runs
        // (NoOp_1F0490, the UI's move 0x1F28F0 and trans 0x1F2990 on +0x60): the UI is still drawn every frame. The
        // tally (5) still runs at once when its skip buttons (GameWork +0x1A0 trg, the mask at 0x1EF494) are pressed,
        // so no press is lost; 10 waits for a press, so it runs every frame.
        GuestFunction g_origRingResult = nullptr;
        void ringResult(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t self = GPR_U32(ctx, 4);
            if (g_fps60 && ctx->pc == 0x1EF180u && self >= 0x100000u && self < PS2_RDRAM_SIZE - 0x100u && thinkSkipped(rdram))
            {
                uint32_t step = 0;
                std::memcpy(&step, &ram8(rdram, self + 0x8u), sizeof(step));
                uint64_t trg = 0;
                std::memcpy(&trg, &ram8(rdram, 0x747640u), sizeof(trg));
                const bool skipPressed = step == 5u && (trg & (0xF000ull << 20)) != 0u;
                if (step < 10u && !skipPressed)
                {
                    callGuest(rdram, ctx, runtime, 0x1F0490u, self, 0.0f);
                    callGuest(rdram, ctx, runtime, 0x1F28F0u, self + 0x60u, 0.0f);
                    callGuest(rdram, ctx, runtime, 0x1F2990u, self + 0x60u, 0.0f);
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
            }
            g_origRingResult(rdram, ctx, runtime);
        }

        // 60 FPS half-frame poses (Nov 8; Buck Breaker's checks: Gene's elbow in the Stinger's slam, em00 motion 815
        // bone 14 at frame 54.5, 31.6 deg off its path). The motions key each bone as three Euler angles (R = Rz Ry
        // Rx) with Hermite curves fitted only at whole frames: near y = +-90 deg x and z swing by tens of degrees
        // in opposite directions and agree only at whole frames (815 bone 14: x + z = 2 deg at frames 54 and 55, 34
        // at 54.5). The PS2 at 30 samples whole frames only; at 60 every other vblank is a half frame. Gene's own
        // motions (pl00): 161 of 205 wobble > 10 deg somewhere, the worst 77. func_00158328 (moveMotion's pose of the
        // motion at +0x430 into the parts' Euler +0x100..+0x108) is run at the two whole frames around a fractional
        // frame too, and each part's rotation that strays more than 2 deg from the arc between them (quaternion
        // slerp) is eased onto it (fully past 6 deg), written back as the Euler nearest the game's. Last, the pose at
        // the real frame, so root motion, translations, scales and the decode caches are the game's. Not touched:
        // whole frames, frame steps over 120 deg (spins: the arc could take the other way round), a motion's last
        // frame, the root's rotation. KAMITE_MOTION_SMOOTH=0 turns it off (to compare).
        GuestFunction g_origMotionPose = nullptr;
        constexpr uint32_t kMotionPose = 0x158328u;
        const bool g_motionSmooth = [] {
            const char *setting = std::getenv("KAMITE_MOTION_SMOOTH");
            return !setting || std::string_view(setting) != "0";
        }();

        struct Quat
        {
            float w, x, y, z;
        };
        void eulerMatrix(const float e[3], float r[3][3]) // Rz Ry Rx
        {
            const float cx = std::cos(e[0]), sx = std::sin(e[0]), cy = std::cos(e[1]), sy = std::sin(e[1]),
                        cz = std::cos(e[2]), sz = std::sin(e[2]);
            r[0][0] = cy * cz, r[0][1] = sx * sy * cz - cx * sz, r[0][2] = cx * sy * cz + sx * sz;
            r[1][0] = cy * sz, r[1][1] = sx * sy * sz + cx * cz, r[1][2] = cx * sy * sz - sx * cz;
            r[2][0] = -sy, r[2][1] = sx * cy, r[2][2] = cx * cy;
        }
        Quat matrixQuat(const float r[3][3])
        {
            Quat q;
            q.w = std::sqrt(std::max(0.0f, 1.0f + r[0][0] + r[1][1] + r[2][2])) * 0.5f;
            q.x = std::copysign(std::sqrt(std::max(0.0f, 1.0f + r[0][0] - r[1][1] - r[2][2])) * 0.5f, r[2][1] - r[1][2]);
            q.y = std::copysign(std::sqrt(std::max(0.0f, 1.0f - r[0][0] + r[1][1] - r[2][2])) * 0.5f, r[0][2] - r[2][0]);
            q.z = std::copysign(std::sqrt(std::max(0.0f, 1.0f - r[0][0] - r[1][1] + r[2][2])) * 0.5f, r[1][0] - r[0][1]);
            const float n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
            return n > 0.0f ? Quat{q.w / n, q.x / n, q.y / n, q.z / n} : Quat{1.0f, 0.0f, 0.0f, 0.0f};
        }
        void quatMatrix(const Quat &q, float r[3][3])
        {
            const float w = q.w, x = q.x, y = q.y, z = q.z;
            r[0][0] = 1 - 2 * (y * y + z * z), r[0][1] = 2 * (x * y - w * z), r[0][2] = 2 * (x * z + w * y);
            r[1][0] = 2 * (x * y + w * z), r[1][1] = 1 - 2 * (x * x + z * z), r[1][2] = 2 * (y * z - w * x);
            r[2][0] = 2 * (x * z - w * y), r[2][1] = 2 * (y * z + w * x), r[2][2] = 1 - 2 * (x * x + y * y);
        }
        float quatDot(const Quat &a, const Quat &b) { return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z; }
        float quatAngleDeg(const Quat &a, const Quat &b)
        {
            return 2.0f * std::acos(std::min(1.0f, std::fabs(quatDot(a, b)))) * 57.29578f;
        }
        Quat quatSlerp(const Quat &a, Quat b, float u)
        {
            float d = quatDot(a, b);
            if (d < 0.0f)
                b = {-b.w, -b.x, -b.y, -b.z}, d = -d;
            float ka = 1.0f - u, kb = u;
            if (d < 0.9995f)
            {
                const float th = std::acos(d), s = std::sin(th);
                ka = std::sin((1.0f - u) * th) / s, kb = std::sin(u * th) / s;
            }
            Quat q{ka * a.w + kb * b.w, ka * a.x + kb * b.x, ka * a.y + kb * b.y, ka * a.z + kb * b.z};
            const float n = std::sqrt(quatDot(q, q));
            return Quat{q.w / n, q.x / n, q.y / n, q.z / n};
        }
        float windNear(float a, float near)
        {
            constexpr float kTurn = 6.2831853f;
            return a + kTurn * std::round((near - a) / kTurn);
        }
        // The Euler angles (Rz Ry Rx) of r nearest `near` (each angle wound within half a turn of it); false if none
        // rebuilds r.
        bool eulerNear(const float r[3][3], const float near[3], float out[3])
        {
            const float x0 = std::atan2(r[2][1], r[2][2]);
            const float xs[3] = {x0, x0 + 3.14159265f, near[0]}; // the two branches; at y = +-90 deg any x
            float best = 1e30f;
            for (const float x : xs)
            {
                const float c = std::cos(x), s = std::sin(x);
                // r Rx(-x) = Rz Ry: y and z from it
                const float p01 = r[0][1] * c - r[0][2] * s, p11 = r[1][1] * c - r[1][2] * s;
                const float p20 = r[2][0], p22 = r[2][1] * s + r[2][2] * c;
                const float e[3] = {windNear(x, near[0]), windNear(std::atan2(-p20, p22), near[1]),
                                    windNear(std::atan2(-p01, p11), near[2])};
                float check[3][3];
                eulerMatrix(e, check);
                float err = 0.0f;
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        err = std::max(err, std::fabs(check[i][j] - r[i][j]));
                const float distance = std::fabs(e[0] - near[0]) + std::fabs(e[1] - near[1]) + std::fabs(e[2] - near[2]);
                if (err < 1e-3f && distance < best)
                {
                    best = distance;
                    std::copy(e, e + 3, out);
                }
            }
            return best < 1e30f;
        }

        void motionPoseSmooth(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            constexpr uint32_t kMaxParts = 256u;
            const uint32_t obj = GPR_U32(ctx, 4);
            auto inRam = [](uint32_t a, uint32_t size) { return a >= 0x100000u && a + size <= PS2_RDRAM_SIZE; };
            if (!g_fps60 || !g_motionSmooth || ctx->pc != kMotionPose || !inRam(obj, 0x440u))
                return g_origMotionPose(rdram, ctx, runtime);
            const float t = ramF32(rdram, obj + 0x430u);
            auto rd32 = [rdram](uint32_t a) {
                uint32_t v = 0;
                std::memcpy(&v, &ram8(rdram, a), sizeof(v));
                return v;
            };
            const uint32_t mot = rd32(obj + 0x428u), parts = rd32(obj + 0x278u);
            const uint32_t count = rdram[obj + 0x2B4u];
            if (!(t > 0.0f) || !inRam(mot, 8u) || std::memcmp(rdram + mot, "mtb3", 4) != 0 || count == 0u ||
                !inRam(parts, 4u * count))
                return g_origMotionPose(rdram, ctx, runtime);
            uint16_t frames = 0;
            std::memcpy(&frames, rdram + mot + 4u, sizeof(frames));
            const float f0 = std::floor(t), u = t - f0;
            if (u < 0.01f || u > 0.99f || f0 + 1.0f > static_cast<float>(frames) - 1.0f)
                return g_origMotionPose(rdram, ctx, runtime);
            uint32_t part[kMaxParts];
            for (uint32_t i = 0; i < count; ++i)
            {
                part[i] = rd32(parts + 4u * i);
                if (!inRam(part[i], 0x10Cu))
                    return g_origMotionPose(rdram, ctx, runtime);
            }
            static float whole[2][kMaxParts][3];
            const R5900Context saved = *ctx;
            EeScheduler &scheduler = runtime->eeScheduler();
            scheduler.beginHostCall(); // the three calls run to their end (a thread switch can't unwind between them)
            for (int k = 0; k < 2; ++k)
            {
                setRamF32(rdram, obj + 0x430u, f0 + static_cast<float>(k));
                g_origMotionPose(rdram, ctx, runtime);
                for (uint32_t i = 0; i < count; ++i)
                    std::memcpy(whole[k][i], &ram8(rdram, part[i] + 0x100u), 12);
                *ctx = saved;
            }
            setRamF32(rdram, obj + 0x430u, t);
            g_origMotionPose(rdram, ctx, runtime); // the game's pose, root motion and caches at the real frame
            scheduler.endHostCall();
            for (uint32_t i = 0; i < count; ++i)
            {
                float e[3];
                std::memcpy(e, &ram8(rdram, part[i] + 0x100u), 12);
                if (!std::isfinite(e[0]) || !std::isfinite(e[1]) || !std::isfinite(e[2]))
                    continue;
                float r0[3][3], r1[3][3], rh[3][3];
                eulerMatrix(whole[0][i], r0);
                eulerMatrix(whole[1][i], r1);
                eulerMatrix(e, rh);
                const Quat q0 = matrixQuat(r0), q1 = matrixQuat(r1), qh = matrixQuat(rh);
                if (quatAngleDeg(q0, q1) > 120.0f)
                    continue;
                const Quat arc = quatSlerp(q0, q1, u);
                const float off = quatAngleDeg(qh, arc);
                if (!(off > 2.0f))
                    continue;
                float rc[3][3], ec[3];
                quatMatrix(quatSlerp(qh, arc, std::min(1.0f, (off - 2.0f) / 4.0f)), rc);
                if (eulerNear(rc, e, ec))
                    std::memcpy(&ram8(rdram, part[i] + 0x100u), ec, 12);
            }
        }

        void rateChange(uint8_t *rdram, uint32_t was, uint32_t now)
        {
            if (was == now || (was != 1u && was != 2u))
                return;
            ram8(rdram, kFrameDivider) = static_cast<uint8_t>(now);
            if (now == 1u)
                game::rate::restartGrid(rdram);
            const uint32_t at = 0x5864F0u + 0x548u; // cEmManage D_005864F0
            float rate = 0.0f;
            std::memcpy(&rate, &ram8(rdram, at), sizeof(rate));
            if (!(rate > 0.0f && rate <= 2.0f))
                return;
            rate = now == 1u ? rate * 0.5f : rate * 2.0f;
            std::memcpy(&ram8(rdram, at), &rate, sizeof(rate));
        }

        // What the last update left for the next one (the step hold's and the countdowns' records, the motions' speed and seq
        // words, the bodies' and the busts' halves) belongs to the game before a load: a state loaded over and over (the rate
        // lab, a quickload) has the same frame counter, and its first frames took the old run's notes (Dec 7: a turn of a
        // countdown that stood at 0).
        void forgetHalvesAfterLoad()
        {
            static uint32_t loads = 0;
            const uint32_t now = ps2x::savestate::loadCount();
            if (now == loads)
                return;
            loads = now;
            game::rate::hold::state() = {};
            game::rate::countdown::state() = {};
            g_motionSpeed.clear();
            g_seqTick.clear();
            g_bodyMatrix.clear();
            g_bustHold.clear();
        }

        // The casino's games run at 60 on the PS2 (K, Dec 7): blackjack, poker and both slot machines write the divider 1 when they
        // start and 2 when they end (0x1DFED8 / 0x1E0154, 0x1E4A68 / 0x1E4C8C, r007 0x79960C / 799790, 799918 / 799A98: sb v0). While one
        // runs the divider is 1 at every setting and the 60 FPS mode stands down, as for a cutscene: the game's own 60, its
        // 30 FPS rules unpatched. Over when its room is left; in save states ("kamite.own60").
        uint32_t g_ownDivider1Room = 0xFFFFFFFFu; // the room of the game that set it, none: 0xFFFFFFFF
        uint32_t roomNow(const uint8_t *rdram)
        {
            uint16_t room = 0;
            std::memcpy(&room, rdram + game::GameWork::address(game::GameWork::kRoom), sizeof(room));
            return room;
        }
        void ownDivider(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // before sb v0,(the divider)
        {
            g_ownDivider1Room = (GPR_U32(ctx, 2) & 0xFFu) == 1u ? roomNow(rdram) : 0xFFFFFFFFu;
        }
        void installOwnDividerState()
        {
            ps2x::savestate::registerExtension(
                "kamite.own60",
                [](ps2x::state::Writer &out) {
                    uint32_t version = 1u;
                    ps2x::state::fields(out, version, g_ownDivider1Room);
                },
                [](ps2x::state::Reader &in) {
                    uint32_t version = 0u;
                    ps2x::state::fields(in, version, g_ownDivider1Room);
                });
        }

        void frameStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            pcsampler::noteMainContext(ctx);
            ++g_gameFrame;
            game::rate::hold::frameStart(rdram); // no dispatcher's handler spans a frame (a load or a rate switch left one open)
            forgetStickAfterLoad();
            forgetHalvesAfterLoad();
            forgetRandAfterLoad(rdram);
            forgetClothAfterLoad(rdram);
            deadPanFrame(rdram, ctx, runtime);
            swayBarFrame(rdram);
            rouletteTargetFrame(rdram, ctx, runtime);
            if (const int request = g_fps60Request.exchange(-1); request >= 0)
            {
                g_fps60User = request != 0;
                g_fps60Shown.store(g_fps60User);
            }
            // Cutscenes run at the PS2's 30 FPS whatever the divider: while GameWork flags5E4 has EVENT (a cutscene is
            // running) the main loop waits GameWork +0x570 vblanks a frame (0x30AD70 / 0x30AE14), and the setter
            // 0x30D168 never stores less than 2. The 60 FPS mode's fixes assume one vblank a frame, so in a cutscene
            // they halved 33 ms frames: the cloth took its real step every other frame with a half step between (Gene's
            // coat and Olivia's hair jittered in the hotel cutscene, K Nov 1, overlay "Game 30 FPS"). The mode stands
            // down for the cutscene's frames (as when the player switches it), exactly the PS2's cutscene.
            {
                uint32_t sta = 0;
                std::memcpy(&sta, &ram8(rdram, game::GameWork::address(game::GameWork::kFlags5E4)), sizeof(sta));
                const bool cutscene = (sta & game::Sta::kEvent) != 0u;
                if (g_ownDivider1Room != roomNow(rdram))
                    g_ownDivider1Room = 0xFFFFFFFFu;
                const bool own = g_ownDivider1Room != 0xFFFFFFFFu;
                const bool want = g_fps60User && !cutscene && !own;
                if (want != g_fps60)
                    setFps60(want, cutscene ? " (cutscene: the game's own 30 FPS wait)" : own ? " (a casino game: the game's own 60)" : (g_fps60User ? " (cutscene over)" : ""));
            }
            if (g_rouletteRequest.exchange(0) != 0)
                applyRoulettePeriod();
            ps2_host_display::noteGameFrame();
            profileWindow();
            counterfinder::onFrame(rdram);
            hud::onFrame(rdram);
            options_screen::onFrame(rdram, ctx, runtime); // the game's own options from GHR.ini, the volumes
            npc_poses::onFrame(rdram, ctx, runtime);
            debug_tools::onFrame(rdram, ctx, runtime);
            sprint_traversal::onFrame(rdram, ctx, runtime); // Busta-Chan Jive: a window with a room jump starts it
            npc_tools::onFrame(rdram, ctx, runtime);
            hitbox_overlay::onFrame();
            bone_tweaks::onFrame(rdram, ctx, runtime);
            test_mode::onFrame(rdram, ctx, runtime); // KAMITE_TEST: the scripted run (dev-only)
            // The game's frame divider: 2 (the PS2's, written once at boot by func_0030B298) or 1 for 60 frames a
            // second. Written in both modes: a save state made at 60 carries a 1, and loaded at 30 nothing put the 2
            // back, so the game ran at 60 with none of the mode's fixes ("the old broken 60 FPS", Thinso, Oct 27).
            if (g_ownDivider1Room == 0xFFFFFFFFu)
                rateChange(rdram, ram8(rdram, kFrameDivider), g_fps60 ? 1u : 2u);
            ram8(rdram, kFrameDivider) = g_fps60 || g_ownDivider1Room != 0xFFFFFFFFu ? 1u : 2u;
            if (!g_fps60)
            {
                restoreInjected(rdram);
                l3Dash(rdram);
                rouletteDpad(rdram);
                return;
            }
            seqFrameStart(rdram);
            // The pnach writes the held value over the game's and reads it back the next frame as if it came from the
            // pad. The game does not rewrite these bytes every frame here, so a written 0xFF came back as a new full
            // deflection and was held again, forever (stick stuck at full right/left; the pnach's "input loop" with
            // PCSX2 overclock). A byte that still holds what was written last frame is the game's earlier reading:
            // it is put back and used as the reading. A held value is written only when it differs from the reading.
            for (int axis = 0; axis < 4; ++axis)
            {
                uint8_t &value = ram8(rdram, kStickBytes[axis]);
                if (g_stickInjected[axis] >= 0 && value == static_cast<uint8_t>(g_stickInjected[axis]))
                    value = g_stickRaw[axis];
                g_stickInjected[axis] = -1;
                const uint8_t raw = value;
                g_stickRaw[axis] = raw;
                const bool wasHeld = g_stickHeld[axis] != 0u;
                const uint8_t last = g_stickLast[axis];
                if (raw == 0u || raw == 0xFFu)
                {
                    g_stickHeld[axis] = 1u;
                    g_stickLast[axis] = raw;
                }
                else
                    g_stickHeld[axis] = 0u;
                if (wasHeld && raw != last)
                {
                    value = last;
                    g_stickInjected[axis] = last;
                }
            }
            l3Dash(rdram);
            rouletteDpad(rdram);
        }

        // Replaces c.eq.s f0,f2 at 0x2C81C0: the condition is "same integer frame" (cvt.w.s of both).
        void hitboxCompare(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t last = FPU_CVT_W_S(ctx->f[0]);
            const int32_t current = FPU_CVT_W_S(ctx->f[2]);
            ctx->fcr31 = last == current ? (ctx->fcr31 | 0x800000u) : (ctx->fcr31 & ~0x800000u);
        }

        // Replaces sw v0,0x15B0(s1) at 0x1147CC (the player's roulette timer, decremented once per game frame): the
        // store happens once every g_roulettePeriod calls.
        void rouletteTimer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (gameFrames(rdram) % g_roulettePeriod.load(std::memory_order_relaxed) != 0u)
                return;
            const uint32_t value = GPR_U32(ctx, 2), address = GPR_U32(ctx, 17) + 0x15B0u;
            std::memcpy(&ram8(rdram, address), &value, sizeof(value));
        }

        // Replaces swc1 f20,0x5A8(s1) at 0x11481C in Gene's roulette state (func_00114608): while the timer counts,
        // the world runs at 0.03 (cEmManage_SetSpeedRate) and Gene's rate and motion step get the same 0.03 (f20; the
        // SetMotionStep call's delay slot passes it on). The cast pose's hold (seq +0x3AC & 0x100) lasts a fixed stretch
        // of motion frames, about 102 game frames at that step: with the double timer it ran out with half the time
        // left, the state ended by its motion (0x114954) and the wheel closed without the hovered move (K, Oct 30).
        // Double timer: Gene's step halves too, so the hold lasts as long as the timer.
        void rouletteCastRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (g_rouletteSlow.load(std::memory_order_relaxed))
                ctx->f[20] *= 0.5f;
            setRamF32(rdram, GPR_U32(ctx, 17) + 0x5A8u, ctx->f[20]);
        }

        // Replaces lbu v0,0x1C(s1) at 0x2AAA88 in cIDBase_move (0 = the layout's animations do not step): every
        // other frame the animations of all HUD and menu layouts (button prompts, the stick-wiggle prompt, pulses,
        // slides) are not stepped, so they play at the PS2's speed; positions are still worked out every frame.
        void uiAnimStep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint8_t value = skipFrame(rdram) ? 0u : ram8(rdram, GPR_U32(ctx, 17) + 0x1Cu);
            SET_GPR_U32(ctx, 2, value);
        }

        // Before slti v1,v0,1 at 0x3038BC in func_003035D0 (an effect emitter's emission count for this frame): the
        // every-frame emitters (mode 0, interval 0; the beql at 0x303880 lands here with $v1 = 0) emit on even game
        // frames only, so they emit once a PS2 frame like the others now that the children's frames step by 0.5
        // (recomp/kamite.toml, the fps60 effect patches). The slow-motion path arrives with $v1 != 0 and keeps its count.
        // Replaces `and v1,v1,a0` after each effect test of STA_WORLD_SLOW (a0 = 0x20000): at 60 every effect takes its
        // slow-motion path, which steps by the effect rate (0.5 at 60, below) instead of a whole PS2 frame
        // (recomp/kamite.toml "Effects at 60 FPS").
        // The effect lights' spin (Nov 24, K: the roulette target's flash flashed twice as fast at 60): the light
        // particle (vtable 0x44E640, its move 0x2E7E10) turns its offset round the owner by +0x2CC degrees every frame
        // with no rate (+0x304 += deg x pi/180), so the light sweeps across the model twice as often at 60. Replaces
        // mul.s f12,f12,f1 at 0x2E7E80: half the step a vblank.
        void effectLightSpin(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[12] = ctx->f[12] * ctx->f[1] * perUpdate();
        }

        void effectWorldSlow(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_U32(ctx, 3, (GPR_U32(ctx, 3) | 0x20000u) & GPR_U32(ctx, 4));
        }
        // The effects' colour fade at 60 (Nov 1; kamite.toml at 0x2FC7F0): RGBA x a per-frame factor each PS2 frame, so
        // the square root of each factor a vblank (two vblanks = one 30 FPS frame). Replaces mul.s f0,f0,f4 (R, with G
        // f6 and B f7 already loaded) and mul.s f3,f3,f5 (A).
        float fadeRoot(float factor) { return game::rate::root(factor); } // k = 2: sqrt (factor <= 0 as it is)
        void effectFadeRgb(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[4] = fadeRoot(ctx->f[4]);
            ctx->f[6] = fadeRoot(ctx->f[6]);
            ctx->f[7] = fadeRoot(ctx->f[7]);
            ctx->f[0] = ctx->f[0] * ctx->f[4];
        }
        void effectFadeA(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[3] = ctx->f[3] * fadeRoot(ctx->f[5]);
        }
        // Replaces sw zero,0x3BB8(v1) at 0x30F254, at the top of MoveEffect (before the effects step; Nov 1, the
        // Shockwave case shockwave30 / shockwave60). Gene's roulette moves call cEmManage_SetSpeedRate (0.1 / 0.05) to
        // slow the enemies, which also writes the effect rate 0x741DC0; at 30 the effects read that rate only on their
        // slow path, i.e. while GameWork flags5E4 STA_WORLD_SLOW (0x20000) is set. At 60 every effect takes the slow
        // path, so with the flag clear they ran at the enemies' slow rate (Gene's brace pieces in slow motion, the wave
        // late against its sound, the glow's growth stalled while its fade ran). Flag clear: the effect rate is the
        // plain 60 FPS step (1/k of a PS2 frame); flag set: the slowed rate stands (already x0.5, effectSlowRate).
        // The particles and emitters that follow the game's slow motion by their own flag read the rate kept here
        // (Dec 7, game/effects: at 30 they are slowed in the roulette, at 60 they ran on at full speed).
        // The bullets cOmbe (func_001B93E8), Gene's subtypes 0x29..0x2F (Nov 6): `vadd.xyz vf4,vf4,vf5` = position +
        // velocity once a game frame with no rate (the enemies' bullets scale it by GetSpeedRate): half the velocity a
        // vblank at 60. For k: 1/k.
        void bulletVaddHalf(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            alignas(16) float a[4], b[4];
            _mm_store_ps(a, ctx->vu0_vf[4]);
            _mm_store_ps(b, ctx->vu0_vf[5]);
            for (int i = 0; i < 3; ++i)
                a[i] += perUpdate() * b[i];
            ctx->vu0_vf[4] = _mm_load_ps(a);
        }

        void effectRateForFlag(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t zero = 0;
            std::memcpy(&ram8(rdram, GPR_U32(ctx, 3) + 0x3BB8u), &zero, sizeof(zero));
            uint32_t flags = 0;
            std::memcpy(&flags, &ram8(rdram, 0x747A84u), sizeof(flags));
            float slowed = perUpdate();
            std::memcpy(&slowed, &ram8(rdram, 0x741DC0u), sizeof(slowed));
            game::rate::setEffectSlowRate(slowed);
            if ((flags & 0x20000u) == 0u)
                setRamF32(rdram, 0x741DC0u, perUpdate());
        }
        // Replaces swc1 f12,0x1DC0(v1) in cEmManage_SetSpeedRate: the effects' slow-motion rate, half at 60.
        void effectSlowRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const float value = ctx->f[12] * perUpdate();
            std::memcpy(&ram8(rdram, GPR_U32(ctx, 3) + 0x1DC0u), &value, sizeof(value));
        }

        // Replaces addiu v0,v1,-1 at 0x1F6F8C in TimedButton_tick (an action button prompt's time, +0x32): counts
        // down every other frame, so timed prompts (grab escapes and the like) last as long as on the PS2.
        void buttonTimer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t value = GPR_S32(ctx, 3);
            SET_GPR_S32(ctx, 2, skipFrame(rdram) ? value : value - 1);
        }

        // Gene's timer block (the player update func_00108AB0, 0x108D08..0x10917C): every countdown he keeps is lowered
        // by 1 each game frame, so at 60 FPS every one of them ran in half the time (upper-body dodge +0x1603 10 frames
        // -> its head/chest hurt volumes back after 1/6 s instead of 1/3; dodge timer +0x1618; combo timer +0x1616;
        // +0x648 10..90; the stick windows +0x621..0x628 / +0x1600..0x1602; +0x5F8, +0x5FC, float +0x15D0). They now
        // count every other frame: the `addiu v0,v1,-1` sites take km_fps60_button_timer's rule (km_fps60_countdown),
        // the three other forms are below. claude/fps60-notes.md "Families".
        void countdownSelf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // addiu v0,v0,-1 (+0x5FC at 0x108DFC)
        {
            const int32_t value = GPR_S32(ctx, 2);
            SET_GPR_S32(ctx, 2, skipFrame(rdram) ? value : value - 1);
        }
        // addiu rN,rN,-1 on another register (the dodge state's +0x15B4 at 0x10D2CC: a0).
        template <int Reg>
        void countdownReg(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t value = GPR_S32(ctx, Reg);
            SET_GPR_S32(ctx, Reg, skipFrame(rdram) ? value : value - 1);
        }
        // Gene's charged attacks (func_0010D3A8 / func_0010E5B8, case charged_punch): while the button is held the
        // charge +0x15C4 (4.0 or 1.0) drains 0.1 / 0.025 a frame with his rate held at that same value (the slow wind-up),
        // and the power +0x15C0 grows 0.05 a frame (sound 0x11B at 1.1, +1.0 once the charge is out). Per-frame float
        // steps: at 60 the hold lasted half as long (1.33 -> 0.67 s for the charged punch, id 0x55) and the wind-up got
        // two thirds as far. The sub.s / add.s take the full step every other frame (the countdown rule), so the
        // floats run through the same values as at 30 (half steps rounded the charge to -0 one step early: power 4.00
        // against 4.05); the step register keeps its value (it is also the rate stored after the sub.s).
        template <int Dst, int A, int B>
        void floatSubParity(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Dst] = skipFrame(rdram) ? ctx->f[A] : ctx->f[A] - ctx->f[B];
        }
        template <int Dst, int A, int B>
        void floatAddParity(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Dst] = skipFrame(rdram) ? ctx->f[A] : ctx->f[A] + ctx->f[B];
        }
        // A per-frame phase step taken at half size (an oscillation, smooth at 60 where the parity form would hold
        // each value for two frames): Gene's coat wind in the roulette (cPartner_moveHover, phase 0x3BC740 += 0.8 a frame) and
        // the cloth step's swing phase (func_00104010, work +0x48 += frand x 1.2, and x work +0x70 in the wind).
        template <int Dst, int A, int B>
        void floatAddHalf(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Dst] = ctx->f[A] + ctx->f[B] * perUpdate();
        }
        // The cloth step func_00104010 (Gene's coat, the enemies' cloth) is a Verlet solver with no time factor: per node
        // vel.y -= gravity, pos += vel + the wind push, spring corrections x k, vel = (pos - old) x damp, every frame. At 60
        // it ran on a doubled clock (the coat swung out twice as fast and harder). The half step that keeps the same pose
        // and the same motion per second: accelerations (gravity, push) x 1/4, damp -> sqrt(damp), k -> 1 - sqrt(1 - k).
        //
        // Those constants alone were not enough (the coat still moved 1.4-1.6x as much per second, Oct 31): the springs
        // are position corrections that become velocity, which no constant change makes equal over two steps. So the
        // cloth runs at the 30 FPS pace (K, Oct 31: look correct, interpolated if it has to be): on even game frames
        // the game's own step (these hooks pass the original values) from the state the last even step left, on odd
        // frames a half step for the picture only (these hooks scale), which the next even step undoes (clothBegin).
        bool g_clothDisplay = false; // this call of the cloth step is a picture-only step (an odd frame's half step at 60)
        float g_clothFraction = 0.5f; // its share of the 30 FPS frame: update j of k shows the cloth at j / k
        cloth_pace::Pace clothPace() { return {true, g_clothDisplay, g_clothFraction}; }
        template <int Dst, int A, int B>
        void clothSubQuarter(uint8_t *, R5900Context *ctx, PS2Runtime *) // sub.s Dst,A,B: the gravity step
        {
            ctx->f[Dst] = cloth_pace::gravity(ctx->f[A], ctx->f[B], clothPace());
        }
        template <int Dst, int A, int B>
        void clothAddQuarter(uint8_t *, R5900Context *ctx, PS2Runtime *) // add.s Dst,A,B: a push's swing factor
        {
            ctx->f[Dst] = cloth_pace::swing(ctx->f[A], ctx->f[B], clothPace());
        }
        template <int Dst, int A, int B>
        void clothAddHalf(uint8_t *, R5900Context *ctx, PS2Runtime *) // add.s Dst,A,B: the swing phase steps
        {
            ctx->f[Dst] = cloth_pace::phase(ctx->f[A], ctx->f[B], clothPace());
        }
        void clothDamp(uint8_t *, R5900Context *ctx, PS2Runtime *) // mfc1 t0,f20 at 0x105F24: the velocity's damping
        {
            const float damp = cloth_pace::damp(ctx->f[20], clothPace());
            uint32_t bits = 0;
            std::memcpy(&bits, &damp, sizeof(bits));
            SET_GPR_U32(ctx, 8, bits);
        }
        template <int Dst>
        void clothSpring(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // lwc1 Dst,0x4C(s4): the springs' k
        {
            float k = 0.0f;
            std::memcpy(&k, &ram8(rdram, GPR_U32(ctx, 20) + 0x4Cu), sizeof(k));
            ctx->f[Dst] = cloth_pace::spring(k, clothPace());
        }

        // The state an even step left, kept over the odd frame's half step (per cloth, by its work block): each node's
        // velocity, position and previous position (+0x30..+0x5F of 0xA0; its anchor +0x80 is written by the owner every
        // frame and stays), the swing phase (work +0x48), and the owner's move that frame (Gene's +0x650, which the step
        // adds to every node: the even step must carry both frames' moves, as the 30 FPS step does).
        struct ClothSnap
        {
            uint32_t frame = 0, nodes = 0, count = 0, phase = 0;
            float shift[3] = {};
            std::vector<uint32_t> words; // count x 12
        };
        constexpr uint32_t kClothNode = 0xA0u, kClothKept = 0x30u, kClothKeptWords = 12u;
        std::unordered_map<uint32_t, ClothSnap> g_cloth;
        bool g_clothRestored = false;

        uint32_t clothNodes(uint8_t *rdram, uint32_t work)
        {
            uint32_t count = 0, list = 0, top = 0;
            std::memcpy(&count, &ram8(rdram, work), sizeof(count));
            std::memcpy(&list, &ram8(rdram, work + 4u), sizeof(list));
            for (uint32_t i = 0; i < std::min(count, 256u); ++i)
                top = std::max<uint32_t>(top, ram8(rdram, list + i) + 1u);
            return top;
        }

        // The entry observer of the cloth step func_00104010 (a0 the cloth object, a1 its work block, a2 its nodes; K2,
        // Dec 2: was a hook before sqc2 vf0,0x70(sp) at 0x104064, where s4 = a1 and only the prologue's frame stores lie
        // between), so it runs once before the recompiled step or its native. Odd frame: keep the state. Even frame: put
        // back the state the last even step left (if the odd frame kept it), moved by the owner's odd-frame move.
        void clothBegin(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            // Grill 13 (K2, Dec 2): a cloth without work+0x5C's 0x100 (the floor path: kinds 0x223 / 0x266) runs the
            // recompiled step in play (its native declines it, the shadow harness checks it) until a case covers it; the
            // first one of each kind to step names its room and kind (the owner's +0x564) in the log.
            {
                uint32_t flags = 0, count = 0;
                std::memcpy(&flags, &ram8(rdram, GPR_U32(ctx, 5) + 0x5Cu), sizeof(flags));
                std::memcpy(&count, &ram8(rdram, GPR_U32(ctx, 5)), sizeof(count));
                if (count != 0u && (flags & 0x100u) == 0u)
                {
                    static std::vector<uint16_t> logged;
                    uint16_t kind = 0, room = 0;
                    std::memcpy(&kind, &ram8(rdram, GPR_U32(ctx, 4) + 0x564u), sizeof(kind));
                    std::memcpy(&room, &ram8(rdram, game::GameWork::address(game::GameWork::kRoom)), sizeof(room));
                    if (std::find(logged.begin(), logged.end(), kind) == logged.end())
                    {
                        logged.push_back(kind);
                        KM_INFO(Game, "cloth step: a floor-path cloth (flags 0x" << std::hex << flags << ", kind 0x" << kind
                                << ") steps in room 0x" << room << std::dec << " (its native declines it: grill 13)");
                    }
                }
            }
            static const uint32_t fps60 = ps2xPatchFlagMask("fps60");
            if ((g_ps2xPatchFlags.load(std::memory_order_relaxed) & fps60) == 0u)
                return;
            const uint32_t cloth = GPR_U32(ctx, 4), work = GPR_U32(ctx, 5), nodes = GPR_U32(ctx, 6);
            const uint32_t frame = gameFrames(rdram), k = std::max(2u, game::rate::k()), sub = game::rate::subStep(rdram);
            g_clothDisplay = skipFrame(rdram);
            g_clothFraction = sub == 1u || k == 2u ? 1.0f / static_cast<float>(k) : static_cast<float>(sub) / static_cast<float>(k);
            if (k > 2u && g_clothDisplay && sub > 1u)
            {
                // k > 2: the frame's later pictures start again from the state the tick's step left, moved by the owner's
                // moves since, the kept velocity at this update's share (j / k of the frame).
                const auto it = g_cloth.find(work);
                if (it != g_cloth.end() && it->second.frame + sub - 1u == frame && it->second.nodes == nodes &&
                    clothNodes(rdram, work) == it->second.count)
                {
                    ClothSnap &snap = it->second;
                    for (uint32_t i = 0; i < snap.count; ++i)
                    {
                        const uint32_t node = nodes + i * kClothNode;
                        std::memcpy(&ram8(rdram, node + kClothKept), &snap.words[i * kClothKeptWords], kClothKeptWords * 4u);
                        for (int axis = 0; axis < 3; ++axis)
                        {
                            setRamF32(rdram, node + 0x40u + axis * 4u, ramF32(rdram, node + 0x40u + axis * 4u) + snap.shift[axis]);
                            setRamF32(rdram, node + 0x30u + axis * 4u, ramF32(rdram, node + 0x30u + axis * 4u) * g_clothFraction);
                        }
                    }
                    std::memcpy(&ram8(rdram, work + 0x48u), &snap.phase, sizeof(snap.phase));
                    uint32_t owner = 0;
                    std::memcpy(&owner, &ram8(rdram, work + 0x58u), sizeof(owner));
                    if (owner == 0u)
                        owner = cloth;
                    for (int axis = 0; axis < 3; ++axis) // this update's move: the next picture (or the tick) carries it too
                        snap.shift[axis] += isGene(rdram, owner) ? ramF32(rdram, owner + 0x650u + axis * 4u) : 0.0f;
                }
                return;
            }
            if (!g_clothDisplay)
            {
                const auto it = g_cloth.find(work);
                if (it == g_cloth.end())
                    return;
                const ClothSnap &snap = it->second;
                if (snap.frame + (k - 1u) == frame && snap.nodes == nodes && clothNodes(rdram, work) == snap.count)
                {
                    for (uint32_t i = 0; i < snap.count; ++i)
                    {
                        const uint32_t node = nodes + i * kClothNode;
                        std::memcpy(&ram8(rdram, node + kClothKept), &snap.words[i * kClothKeptWords], kClothKeptWords * 4u);
                        for (int axis = 0; axis < 3; ++axis)
                            setRamF32(rdram, node + 0x40u + axis * 4u, ramF32(rdram, node + 0x40u + axis * 4u) + snap.shift[axis]);
                    }
                    std::memcpy(&ram8(rdram, work + 0x48u), &snap.phase, sizeof(snap.phase));
                }
                g_cloth.erase(it);
                return;
            }
            ClothSnap &snap = g_cloth[work];
            snap.frame = frame;
            snap.nodes = nodes;
            snap.count = clothNodes(rdram, work);
            std::memcpy(&snap.phase, &ram8(rdram, work + 0x48u), sizeof(snap.phase));
            uint32_t owner = 0;
            std::memcpy(&owner, &ram8(rdram, work + 0x58u), sizeof(owner));
            if (owner == 0u)
                owner = cloth;
            for (int axis = 0; axis < 3; ++axis) // the step adds +0x650 for the player (pl00) only
                snap.shift[axis] = isGene(rdram, owner) ? ramF32(rdram, owner + 0x650u + axis * 4u) : 0.0f;
            snap.words.resize(static_cast<size_t>(snap.count) * kClothKeptWords);
            for (uint32_t i = 0; i < snap.count; ++i)
            {
                const uint32_t node = nodes + i * kClothNode;
                std::memcpy(&snap.words[i * kClothKeptWords], &ram8(rdram, node + kClothKept), kClothKeptWords * 4u);
                // The kept velocity is a whole 30 FPS step's; the half step moves by half of it (pos += vel / 2 +
                // gravity / 4). With the whole velocity the odd frame showed a full step ahead and the even frame
                // pulled the coat back: the jitter K filmed (b971051).
                for (int axis = 0; axis < 3; ++axis)
                    setRamF32(rdram, node + 0x30u + axis * 4u, ramF32(rdram, node + 0x30u + axis * 4u) * g_clothFraction);
            }
        }

        void forgetClothAfterLoad(uint8_t *rdram)
        {
            static uint32_t loads = 0;
            const uint32_t now = ps2x::savestate::loadCount();
            if (now != loads)
            {
                loads = now;
                if (!g_clothRestored)
                    g_cloth.clear();
                g_clothRestored = false;
            }
            const uint32_t frame = gameFrames(rdram);
            for (auto it = g_cloth.begin(); it != g_cloth.end();)
                it = (frame - it->second.frame > recordAge()) ? g_cloth.erase(it) : std::next(it);
        }

        void installClothState() // "kamite.cloth60": the kept states go into save states, so test cases replay them
        {
            ps2x::savestate::registerExtension(
                "kamite.cloth60",
                [](ps2x::state::Writer &out) {
                    uint32_t version = 1u;
                    std::vector<uint32_t> words;
                    for (const auto &[work, snap] : g_cloth)
                    {
                        uint32_t shift[3] = {};
                        std::memcpy(shift, snap.shift, sizeof(shift));
                        const uint32_t head[8] = {work, snap.frame, snap.nodes, snap.count, snap.phase, shift[0], shift[1], shift[2]};
                        words.insert(words.end(), head, head + 8);
                        words.insert(words.end(), snap.words.begin(), snap.words.end());
                    }
                    ps2x::state::fields(out, version, words);
                },
                [](ps2x::state::Reader &in) {
                    uint32_t version = 0u;
                    std::vector<uint32_t> words;
                    ps2x::state::fields(in, version, words);
                    g_cloth.clear();
                    for (size_t i = 0; i + 8u <= words.size();)
                    {
                        ClothSnap snap;
                        const uint32_t work = words[i];
                        snap.frame = words[i + 1u], snap.nodes = words[i + 2u], snap.count = words[i + 3u], snap.phase = words[i + 4u];
                        std::memcpy(snap.shift, &words[i + 5u], sizeof(snap.shift));
                        i += 8u;
                        const size_t n = static_cast<size_t>(snap.count) * kClothKeptWords;
                        if (snap.count > 256u || i + n > words.size())
                            break;
                        snap.words.assign(words.begin() + static_cast<std::ptrdiff_t>(i), words.begin() + static_cast<std::ptrdiff_t>(i + n));
                        i += n;
                        g_cloth[work] = std::move(snap);
                    }
                    g_clothRestored = true;
                });
        }

        // A countdown whose load and decrement both sit in delay slots, stored by a plain sh (Gene's grab finishers and
        // mash roulette moves, +0x56E: the 15 / 30 frames Gene follows the held enemy's per-frame move +0x550, phases
        // 57..107; case 2026-10-31_11-18-03): replaces the sh, storing the old value on skipped frames.
        template <int Base, int New, int Old, uint32_t Offset>
        void countdownStore16(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint16_t value = static_cast<uint16_t>(skipFrame(rdram) ? GPR_U32(ctx, Old) : GPR_U32(ctx, New));
            std::memcpy(&ram8(rdram, GPR_U32(ctx, Base) + Offset), &value, sizeof(value));
        }
        // addiu Dst,Src,-1 (the enemy countdowns, generated hooks in kamite.toml).
        template <int Dst, int Src>
        void countdownPair(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t value = GPR_S32(ctx, Src);
            SET_GPR_S32(ctx, Dst, skipFrame(rdram) ? value : value - 1);
        }
        void countdownFloat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // sub.s f0,f1,f0 (+0x15D0 -= 1.0 at 0x108DE8)
        {
            ctx->f[0] = skipFrame(rdram) ? ctx->f[1] : ctx->f[1] - ctx->f[0];
        }
        // Gene's speed rate +0x5A8 (1.0 / 1.3 / 1.5 / 1.6 / 0.1, set by his states; 1.0..2.5 by level in the mash states)
        // is the 30 FPS value at both rates: the game hands it to SetMotionStep, and moveMotion already halves every
        // motion's advance at 60, so it must stay unscaled. Every per-frame use of it is halved at its reader instead
        // (claude/fps60-notes.md family 2). Enemies and objects on cEmManage's rate have 0.5 at 60 already.
        bool isGene(uint8_t *rdram, uint32_t object)
        {
            uint32_t gene = 0;
            std::memcpy(&gene, &ram8(rdram, game::GameWork::address(game::GameWork::kPlayerObj)), sizeof(gene));
            return object != 0u && object == gene;
        }
        // The flash windows (claude/fps60-notes.md family 4, native-60-map.md F4, K Dec 5): the two setters
        // (cDamageUnit_SetDamageCollFlashActive 0x1FD718, ...ById 0x1FD6B8) store how many damage-manager frames a
        // damage volume stays live (node +0x30, func_001FCCC0 counts it down); at k updates a 30 FPS frame n becomes
        // (n - 1) k + 1, the frames that span the 30 FPS window's samples (Door-kun's hand-tuned 2 -> 3 in general: a
        // moving volume covers the same arc). The hook is the setter's first instruction, `sll Reg,Reg,16`.
        template <int Reg>
        void flashFrames(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            int32_t n = static_cast<int16_t>(GPR_U32(ctx, Reg) & 0xFFFFu);
            const int32_t k = static_cast<int32_t>(game::rate::k());
            if (n > 0 && k > 1)
                n = std::min<int32_t>((n - 1) * k + 1, 0x7FFF);
            SET_GPR_S32(ctx, Reg, static_cast<int32_t>(static_cast<uint32_t>(n) << 16));
        }
        // The post-hit guard (FlashDriver_resetFlash 0x1FD4F8 mul.s f1,f1,f0: +0x54C -= +0x5A8 x 0x747A14, a frame; the
        // hit loop func_001FCF20 skips a target while it is > 0). Gene's rate is halved whatever it is; every class
        // whose update never writes +0x5A8 keeps 1.0 and takes 0.5 (Door-kun's second roundhouse contact); objects on
        // the speed rate are 0.5 at 60 already.
        void flashGuardRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            float rate = ctx->f[1];
            if (isGene(rdram, GPR_U32(ctx, 2)) || rate == 1.0f)
                rate *= perUpdate();
            ctx->f[1] = rate * ctx->f[0];
        }
        // The God Hand (tension) drain: pl00 0x123550 calls the gauge helper func_2A9AD0(D_005CB000, 1) with
        // f12 = drain x Gene's speed rate +0x5A8 (loaded at 0x123538, multiplied in the call's delay slot). Hook before
        // the addiu at 0x12354C (plain; f12 still holds the rate): halved at 60. K timed the meter: 12 s at 30, 6 s at
        // 60 before the hook (Oct 29).
        void tensionDrainRate(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[12] *= perUpdate();
        }
        // Gene's rate just loaded into f0 for a per-frame step (the spin mash state func_001162C0: its turn toward the
        // target, rate x 22.5 degrees a frame, and its float timer +0x15C0 -= rate): halved at 60. Hook before the
        // instruction after the lwc1.
        void geneRateHalfF0(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[0] *= perUpdate();
        }
        // The same state's null speed z, (rate - 1.5) x 0.1 a frame (f21, before its swc1 at 0x11677C): halved at 60.
        void halfF21(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[21] *= perUpdate();
        }
        // Gene's stick turn step (f1) at the heading's load in mode 0 phases 0-3 (kamite.toml): a fixed step a frame,
        // halved at 60.
        void stickTurnHalfF1(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[1] *= perUpdate();
        }
        // An enemy's speed rate +0x5A8 read as a state ("slowed": below 1.0) rather than a step. Enemies on cEmManage's
        // rate are 0.5 at 60 (the 0x29059C patch), so every such test fired all the time: the devil (kind 0x220) only
        // taunted within 3 m (func_002705D8 0x2707F8, case 2026-10-30_19-36-08), func_0020CAC8 / 0020CD00 (the guard /
        // evade checks) always said no, func_00217980 0x218B9C took the slowed branch, func_00256898 never saw its rate
        // back at 1.0, and cSndSeVoice_Play / _Update lowered the owner's voice. Hook after the load: the rate the 30 FPS
        // game would see (x2 for an object in cEmManage's list; Gene and objects off the manager's rate are left alone).
        bool inEnemyList(uint8_t *rdram, uint32_t obj)
        {
            uint32_t slot = 0;
            std::memcpy(&slot, &ram8(rdram, 0x5864F0u + 0x500u), sizeof(slot));
            for (int guard = 0; guard < 128 && slot >= 0x100000u && slot < PS2_RDRAM_SIZE - 16u; ++guard)
            {
                uint32_t object = 0, next = 0;
                std::memcpy(&object, &ram8(rdram, slot + 8u), sizeof(object));
                std::memcpy(&next, &ram8(rdram, slot + 4u), sizeof(next));
                if (object == obj)
                    return obj != 0u;
                slot = next;
            }
            return false;
        }
        // cEmManage_SetSpeedRate (0x292F38, called every frame by Gene's slow-motion states: the dodge's slow-mo, his
        // techniques' slow parts): manager +0x548 = f12 (0.1, 0.05, 0.029...), then every enemy's rate = +0x548 x
        // GameWork +0x574 and +0x548 back to 1.0 (0.5 at 60, the 0x29059C patch). The slow value replaced the 0.5, so at
        // 60 slowed enemies (and the manager's +0x544 timer) ran twice as fast as at 30 (case 2026-10-30_21-59-10: 0.029
        // at both rates). Replaces the swc1: half at 60. The effect and object rates it also sets stay 1.0-based.
        void enemySlowRate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t caller = game::guest::siteOf(GPR_U32(ctx, 31));
            if (caller >= 0x108000u && caller < 0x128000u) // Gene's states (pl00)
            {
                game::rate::hold::slowRateCalled(rdram, GPR_U32(ctx, 4), ctx->f[12]);
            }
            const float value = ctx->f[12] * perUpdate();
            std::memcpy(&ram8(rdram, GPR_U32(ctx, 4) + 0x548u), &value, sizeof(value));
        }
        // cEmManage's update (func_00290250) hands every enemy the manager's rate (+0x5A8 = +0x548 x GameWork +0x574,
        // 0x290578) and then resets it (+0x548 = 1.0, 0.5 at 60: 0x2905AC); a slow-motion state keeps calling
        // cEmManage_SetSpeedRate every frame. It runs before Gene, so at 30 a rate he sets in frame k reaches the enemies
        // in frame k + 1. At 60 a rate set on the tick reached them on the second half, a vblank early (shockwave30,
        // Nov 1: the enemies slowed one vblank after Gene instead of one 30 FPS frame). The second half hands out what
        // the tick did and leaves +0x548 alone, so the tick's and the second half's calls reach the next tick, as the
        // 30 FPS frame's call reaches the next frame. For k: hold on the k-1 frames after the tick. The rule's state
        // lives in the frame-rate module (rate::enemyRateHeld / enemyRateTick), shared with the native
        // (game/enemies/cEmManage.cpp, Native 60 FPS batch A).
        void managerRateRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces lwc1 f1,0x548(s0)
        {
            const uint32_t counter = gameFrames(rdram);
            const bool tick = !thinkSkipped(rdram);
            float held;
            if (game::rate::enemyRateHeld(tick, counter, held))
            {
                ctx->f[1] = held;
                return;
            }
            ctx->f[1] = ramF32(rdram, GPR_U32(ctx, 16) + 0x548u);
            game::rate::enemyRateTick(tick, counter, ctx->f[1]);
        }
        void managerRateReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces swc1 f0,0x548(s0)
        {
            float held;
            if (game::rate::enemyRateHeld(!thinkSkipped(rdram), gameFrames(rdram), held))
                return;
            setRamF32(rdram, GPR_U32(ctx, 16) + 0x548u, ctx->f[0]);
        }
        // The grab reactions Gene's finishers and mash moves hold the enemy in (mode 1 phases 31 / 33 / 34 / 36 / 37 / 38 /
        // 39: func_0025C1D0 .. func_0025E248) copy Gene's +0x5A8 into the enemy's every frame and pass it to
        // SetMotionStep. Gene's rate is the 30 FPS value at 60; an enemy's +0x5A8 is half of it (cEmManage, family 2).
        // SetMotion's hook (0x2A85CC, x2 for enemies) then gave the motion each of these states sets a double step on
        // its first frame (Nov 4, mash case 2026-11-03_14-53-38: the held enemy 0.7 a vblank into the phase 59 loop, a
        // 30 FPS frame ahead of Gene's from there). Replaces the swc1 f0,0x5A8(s0) in SetMotionStep's delay slot (f12
        // already holds the 30 FPS value for the step): the enemy keeps half, as every other enemy.
        void grabRateCopy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            setRamF32(rdram, GPR_U32(ctx, 16) + 0x5A8u, ctx->f[0] * perUpdate());
        }
        // Gene held and pummelled (mode 1 phase 24, func_0011FD10 step 1: Azel's pummel, phase 90): each frame he reads
        // the holder's seq level (+0x3AC & 3, the holder's blow span) and, while it is set, rolls a new reaction motion,
        // sets it and steps it. The span lasts one 30 FPS frame at 30; at 60 Gene saw it on two vblanks, so every
        // reaction was set twice and started a 30 FPS frame late (case "Azel pummel logic": mframe 0, 0, 0, 0.5 where 30
        // shows 0, 1; all 11 reactions, Nov 4). The only pl00 read of another object's seq word. Replaces andi v0,v0,0x3
        // at 0x11FF00: zero on second halves (the holder's word is read once per 30 FPS frame, on the tick).
        void pummelHolderSeq(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_U32(ctx, 2, skipFrame(rdram) ? 0u : (GPR_U32(ctx, 2) & 3u));
        }
        // The same state's feedback (Dec 8): an effect on his chest, a sound and a rumble every game frame while the holder (s1) is there,
        // twice as many at 60. Replaces mov.s f12,f20 (0x11FEE8): on second halves no holder, so beql s1 skips them. s1's only later use in
        // this step is the blow's damage, which comes on the tick.
        void pummelFeedback(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[12] = ctx->f[20];
            if (skipFrame(rdram))
                SET_GPR_U32(ctx, 17, 0u);
        }
        template <int ObjReg, int FReg>
        void enemyRate30(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (inEnemyList(rdram, GPR_U32(ctx, ObjReg)))
                ctx->f[FReg] *= updatesF();
        }
        // func_00256898 step 1 (a flung enemy's knock-down start, 0x257238 / 0x257260): the step leaves once the enemy is
        // not slowed (1.0 <= rate), after one 30 FPS frame of fall at the PS2's speed. Read on the frame's first update, it
        // left half a frame early at 60 with half the fall (lab em0_1_11: 0.16 m up against 0.33 m at 30, kept through the
        // knock-down's wait) and the dust and the wait began on a second half. As enemyRate30, and a listed enemy leaves on
        // its 30 FPS frame's last update only (Dec 10: two halves of fall = the 30 FPS frame's, storeVy's arc included).
        template <int ObjReg, int FReg>
        void enemyRate30Last(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            enemyRate30<ObjReg, FReg>(rdram, ctx, runtime);
            if (inEnemyList(rdram, GPR_U32(ctx, ObjReg)) && !lastUpdate(rdram))
                ctx->f[FReg] = 0.0f;
        }
        // addiu v0,v0,1 on a counter that counts game frames up (the mash states' +0x15B0: frames since the last
        // press): every other frame at 60, the mirror of km_fps60_countdown.
        void countupSelf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t value = GPR_S32(ctx, 2);
            SET_GPR_S32(ctx, 2, skipFrame(rdram) ? value : value + 1);
        }
        // addu Dst,A,B where B is a whole per-frame step (an integer phase): the tick adds B - B/2, the second half B/2,
        // so a 30 FPS frame adds B as on the PS2 and the phase still moves every vblank (the world lights' rotation
        // byte, cWorldLight_Move 0x2D7DF4). For k: B split into k parts.
        template <int Dst, int A, int B>
        void stepSplit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_S32(ctx, Dst, GPR_S32(ctx, A) + splitPart(GPR_S32(ctx, B), rdram));
        }
        // addiu Reg,Reg,Step with a whole per-frame step (an integer the game shows, no rate): the same split as
        // stepSplit with the step in the instruction, so a fade lasts as many vblanks as the PS2's frames x 2 and still
        // moves every vblank. The tension bar's glow (cCockPlBar's move func_00142060, alpha +0x26E going 0 -> 76 -> 0
        // by 3 a frame while the bar fills, +0x26F = up: 2 / 1, the 52-frame cycle); the menus' fades (the pause menu's
        // picture cover +48 / -32, cSubScrMenu's update func_00165638; the shop entrance +-16, func_001680D8). For k:
        // Step split into k parts.
        template <int Reg, int Step>
        void immSplit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_S32(ctx, Reg, GPR_S32(ctx, Reg) + splitPart(Step, rdram));
        }
        // The money counter (cCockPrintData's move func_00143670): the shown number +0x84 (of the object at a2) rolls
        // toward the gold by 1000 / 100 / 10 / 1 a frame. Replaces lw v1,0x84(a2) at 0x1436BC: on second halves v1 =
        // value - 1 and the target a0 = 0, so every step test fails and the +1 fallback stores the value back (the
        // roll steps once a 30 FPS frame; a0 is reloaded right after). For k: hold on the k-1 frames after the tick.
        void moneyRoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + ((GPR_U32(ctx, 6) + 0x84u) & PS2_RAM_MASK), 4);
            if (skipFrame(rdram))
            {
                SET_GPR_U32(ctx, 3, value - 1u);
                SET_GPR_U32(ctx, 4, 0u);
            }
            else
                SET_GPR_U32(ctx, 3, value);
        }
        // The point pop-ups (cCockGetPoint's move func_0013E0B0): each slot's frame +0x33C[i] counts vblanks at 60
        // (its end test is 71, conditional 0x13E2B4), and its key lookups read it halved, so each 30 FPS frame's rise
        // is spread over the two vblanks after the pop-up appeared, whichever half that was. Replaces lb v0,0(a0) at
        // 0x13E148 / 0x13E180. For k: the frame / k, the end 36k - 1.
        void pointFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int8_t frame = static_cast<int8_t>(ram8(rdram, GPR_U32(ctx, 4)));
            SET_GPR_S32(ctx, 2, frame / static_cast<int32_t>(std::max(2u, game::rate::k())));
        }
        // `l[w|hu|bu] Dst,Offset(Base)` of a count-up whose ++ sits in a branch delay slot: `if (n) { n++; if (n == N)
        // act }`. On second halves a non-zero n reads one less, so the ++ stores it back unchanged and the test can't
        // fire (the level meter's follow-up wait 0x3BD6F0, cCockPlBar's move 0x142CCC).
        template <int Base, uint32_t Offset, int Dst, int Bytes>
        void countupLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), Bytes);
            SET_GPR_U32(ctx, Dst, skipFrame(rdram) && value != 0u ? value - 1u : value);
        }
        // `lw v0,X(base)` before a countdown whose `addiu v0,v0,-1` sits in a branch delay slot (no hook there): on the
        // skipped frames the loaded value is raised by one and the decrement stores it back unchanged (the zero test
        // is not affected: a non-zero value stays non-zero). Gene's +0x5F8 (0x108D08), cEmManage +0x510/+0x514/+0x530, the
        // damage manager's hit stop (0x1FDFF8).
        template <int Base, uint32_t Offset>
        void countdownLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), 4);
            SET_GPR_U32(ctx, 2, skipFrame(rdram) && value != 0u ? value + 1u : value);
        }

        // countdownLoad also raising a 0 on the skipped frames, for `if (n > 0) n--; else { action; n = reload }`: the
        // action then waits for the 30 FPS frame too (r505's spark pattern).
        template <int Base, uint32_t Offset>
        void countdownLoadAll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), 4);
            SET_GPR_U32(ctx, 2, skipFrame(rdram) ? value + 1u : value);
        }

        // countdownLoad for any load: `l[w|hu|bu] Dst,Offset(Base)` (Bytes 4 / 2 / 1) before a decrement in a delay slot.
        template <int Base, uint32_t Offset, int Dst, int Bytes>
        void countdownLoadAny(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), Bytes);
            SET_GPR_U32(ctx, Dst, skipFrame(rdram) && value != 0u ? value + 1u : value);
        }

        // ---- the menus in the room DLLs and McPort.rel (Nov 19: the title, the memory-card screens, the results) ----
        // `lw Dst,Offset(Base)` of a count-up that stores the loaded value + Step back every frame (the title's logos,
        // cR020::MoveLogo +8: it stores a0 + 1, tests it against 121, then stores a0 + 2): on second halves Dst reads
        // Step less, so the frame stores the value back and the logo holds as many vblanks as the PS2's frames x 2.
        // For k: the same on the k-1 frames after the tick.
        template <int Base, uint32_t Offset, int Dst, int Step>
        void countupLoadBy(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            int32_t value = 0;
            std::memcpy(&value, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), sizeof(value));
            SET_GPR_S32(ctx, Dst, skipFrame(rdram) ? value - Step : value);
        }
        // addiu Dst,Src,1 of a frame count-up into another register (McPort.rel's +0xE8 in readFile / formatProc,
        // a0 = v0 + 1): Dst = Src on second halves.
        template <int Dst, int Src>
        void countupTo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t value = GPR_S32(ctx, Src);
            SET_GPR_S32(ctx, Dst, skipFrame(rdram) ? value : value + 1);
        }
        // immSplit into another register: addiu Dst,Src,Step.
        template <int Dst, int Src, int Step>
        void immSplitTo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            SET_GPR_S32(ctx, Dst, GPR_S32(ctx, Src) + splitPart(Step, rdram));
        }
        // div.s Dst,A,B where the quotient is a step added once a frame (McPort.rel's save progress bar,
        // cMcSys::setProgressSave 0x7C7C30: the stage's share / its weight in frames, 30..100): 1/k of it a vblank.
        template <int Dst, int A, int B>
        void floatDivPerVblank(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Dst] = ctx->f[A] / ctx->f[B] * perUpdate();
        }
        // cMcSys::Sleep(n)'s loop count (move s0,a1 at 0x7C8B54, McPort.rel): n frames of the memory-card screen's move
        // and draw, each a cTaskWork_sleep(1) poll. Sleep(1) is the screens' own per-frame step and stays one vblank;
        // longer waits (the boot check's minimum 30 frames, 0x7C05DC / 0x7C0618) last n x k vblanks, the task sleep's
        // rule (family 17).
        template <int Dst, int Src>
        void sleepCount(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t n = GPR_S32(ctx, Src);
            SET_GPR_S32(ctx, Dst, n >= 2 ? n * static_cast<int32_t>(std::max(2u, game::rate::k())) : n);
        }
        // The results screens' rolls (r021 / r022, cR02x::move_ClearTime / EM_LV / Continue / Dead_man / Gold): `lh
        // Dst,2(Base)` loads a section's sub-step for its five-case jump table. On second halves a sub-step in Mask
        // reads 0x7FFF (out of range: the switch is skipped, the press test after it still runs), unless a menu command
        // is down this vblank (GameWork +0x1A0 trg), so a skip press is never lost. The counts rolling toward the totals
        // (+1 / +2 / +5 a frame) and the gold roll (CuntGold: a power-of-ten step and a tick sound a call) then run once
        // per 30 FPS frame, sounds included. For k: skipped on the k-1 frames after the tick.
        template <int Base, int Dst, uint32_t Mask>
        void substepTickGate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            int16_t sub = 0;
            std::memcpy(&sub, rdram + ((GPR_U32(ctx, Base) + 2u) & PS2_RAM_MASK), sizeof(sub));
            uint64_t trg = 0;
            std::memcpy(&trg, &ram8(rdram, game::GameWork::address(game::GameWork::kTrg)), sizeof(trg));
            const bool gated = sub >= 0 && sub < 32 && ((Mask >> sub) & 1u) != 0u && trg == 0u && skipFrame(rdram);
            SET_GPR_S32(ctx, Dst, gated ? 0x7FFF : sub);
        }
        // The same gate for a state word `lw Dst,Offset(Base)` before a jump table (the dog race's results, func_001EB030
        // +0x8: state 3 pays the winnings out 10 gold a call and shows the count, so at 60 it ran out in half the time; Dec
        // 10, claude/suspicions-map.md). A state in Mask reads 0x7FFF on the updates after the tick unless a menu command
        // is down (the press that pays the rest at once is never lost); the 60 FPS reference of arena.cpp's native.
        template <int Base, uint32_t Offset, int Dst, uint32_t Mask>
        void stateTickGate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t state = 0;
            std::memcpy(&state, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), sizeof(state));
            uint64_t trg = 0;
            std::memcpy(&trg, &ram8(rdram, game::GameWork::address(game::GameWork::kTrg)), sizeof(trg));
            const bool gated = state < 32u && ((Mask >> state) & 1u) != 0u && trg == 0u && skipFrame(rdram);
            SET_GPR_U32(ctx, Dst, gated ? 0x7FFFu : state);
        }

        // A countdown's signed test `l[h|b] Dst,Offset(Base)` (`if (n == 0) return`) that reads 0 on the updates after the tick, so
        // the whole function runs once a 30 FPS frame: cOl1b's shake (func_0017AEB0, +0x606), whose SeCall played twice a 30
        // FPS frame at 60 (Dec 10, claude/suspicions-map.md). The 60 FPS reference of om_ticks.cpp's native.
        template <int Base, uint32_t Offset, int Dst, int Bytes>
        void tickOnlyLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            int32_t value = 0;
            if constexpr (Bytes == 2)
            {
                int16_t v = 0;
                std::memcpy(&v, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), 2);
                value = v;
            }
            else
                std::memcpy(&value, rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), 4);
            SET_GPR_S32(ctx, Dst, skipFrame(rdram) ? 0 : value);
        }

        // F5 (Dec 10, claude/f1-map.md): the rockers (func_0018F618 cOmRocker, func_001A6310 cOmRockerLow) with real sub-steps,
        // the 60 FPS reference of om_more.cpp's rock(): the swing's angle takes vel / k every update, the frame's discrete work
        // (the decay x 0.9, the timer, the turn round or the end) is the frame's last update's. Before, the whole swing ran
        // every update (~1.8x as far at 60).
        // The swing's first update (phase 0 ran this update and fell through into the swing: its phase_ft observer's record) takes
        // the frame's share so far (rate::shareTo).
        void rockerSwing(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces add.s f12,f0,f12 (the object in s0)
        {
            const auto &ft = game::rate::hold::state().fallThrough;
            const auto it = ft.find(GPR_U32(ctx, 16));
            const bool entry = it != ft.end() && it->second.phase && it->second.step == 1u &&
                               it->second.counter == game::rate::hold::counterNow(rdram);
            const float share = entry ? game::rate::shareTo(game::rate::subStep(rdram)) : game::rate::perUpdate();
            const float add = game::rate::k() > 1u ? FPU_MUL_S(ctx->f[12], share) : ctx->f[12];
            ctx->f[12] = FPU_ADD_S(ctx->f[0], add);
        }
        void rockerDecay(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces mul.s f2,f2,f1
        {
            if (lastUpdate(rdram))
                ctx->f[2] = FPU_MUL_S(ctx->f[2], ctx->f[1]);
        }
        void rockerTimer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *) // replaces addiu v0,v0,-1
        {
            const int32_t v = static_cast<int32_t>(GPR_U32(ctx, 2));
            SET_GPR_S32(ctx, 2, lastUpdate(rdram) ? static_cast<int32_t>(static_cast<uint32_t>(v) - 1u) : v);
        }

        // The 1 -> 0 step (Nov 7 census of the 472 countdown hooks, claude/countdown-step.md): the frame-rate module's
        // since Dec 6 (kamite/game/countdown_notes.h, batch C: natives read it too); these are its hooks.
        // countdownLoadAny (unsigned loads) plus the 1 -> 0 step: a 0 the tick left behind is raised too.
        template <int Base, uint32_t Offset, int Dst, int Bytes>
        void countdownLoadExact(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t addr = (GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK;
            uint32_t value = 0;
            std::memcpy(&value, rdram + addr, Bytes);
            SET_GPR_U32(ctx, Dst, game::rate::countdown::load(value, addr, gameFrames(rdram), skipFrame(rdram), true));
        }
        // A signed load (lw / lh / lb) that only tests a countdown whose decrement is hooked separately (`lh v0; beqz v0;
        // lhu v1; addiu v0,v1,-1`): Threshold 1 for beqz / blez / bgtz guards, 0 for bgez (`if (n < 0) act; n--`).
        // On the second half after the tick stepped it from the threshold, the guard sees the threshold again.
        template <int Base, uint32_t Offset, int Dst, int Bytes, int Threshold>
        void countdownGuard(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t addr = (GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK;
            int32_t value = 0;
            if constexpr (Bytes == 4)
                std::memcpy(&value, rdram + addr, 4);
            else if constexpr (Bytes == 2)
            {
                int16_t v = 0;
                std::memcpy(&v, rdram + addr, 2);
                value = v;
            }
            else
            {
                int8_t v = 0;
                std::memcpy(&v, rdram + addr, 1);
                value = v;
            }
            SET_GPR_S32(ctx, Dst, game::rate::countdown::guard(value, Threshold, addr, gameFrames(rdram), skipFrame(rdram), true));
        }

        // A toggle flipped every game frame while a SEQ window is open (Nov 8, T1's "Elvis grab munch munch" case, room
        // 0x504: the demon's bite in Gene's grabbed state, mode 1 phase 28): `if (seq & 1) { if (n) { n = 0; act } else
        // n = 1; } else n = 1` acts every other game frame while the window lasts (bites on motion frames 7 and 9 at
        // 30). At 60 it flipped every vblank, so it acted every 30 FPS frame (7, 8 and 9: three bites for two). Replaces
        // the `lw Dst,Offset(Base)` of n inside the window: on a second half the code sees 0 (it stores 1 and does not
        // act) and the value n had is noted; the next tick sees the noted value, so n flips once a 30 FPS frame. A tick
        // with the window closed never reaches the load and stores 1 as the PS2 does. Gene's grabbed states 21, 24, 25
        // and 28 (claude/fps60-notes.md family 20).
        // The notes live in the frame-rate module (rate::toggle, kamite/game/countdown_notes.h), shared with the natives.
        template <int Base, uint32_t Offset, int Dst, int Bytes = 4> // Bytes 2: an lh of a 0 / 1 toggle
        void toggleLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t addr = (GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK;
            uint32_t value = 0;
            std::memcpy(&value, rdram + addr, Bytes);
            SET_GPR_U32(ctx, Dst, game::rate::toggle::load(value, addr, gameFrames(rdram), skipFrame(rdram), true));
        }

        // Scripted waits (task family, Nov 2): cTaskWork_sleep(task, frames) (0x2D5AA0) stores the game frames a script
        // task sleeps (task +0xE, `sh a1,0xE(a0)` at 0x2D5AAC); cTaskWork_step (0x2D5838) counts it down once a game
        // frame and wakes the task on the frame it reaches 0. Room scripts, soft events and the scenario wait this way
        // (r301's lever: sleep 25 + 55 before the cannon game may stop the world; at 60 it ran ahead of the event
        // camera, the camera froze, waitCam never returned and the soft event's key stop locked the game). A duration
        // (2 or more) becomes 2N vblanks = N 30 FPS frames (k: N x k). sleep(1) stays one game frame: the scripts use it
        // as "poll again next frame" (r301: all 13 are wait-until loops), so a condition or a press is seen on the
        // vblank it happens; a counted sleep(1) loop would run at 2x.
        // Scroll-layer fades in room scripts (Nov 7 census of the 79 room DLLs: r101 x5, r103, r104, r403, r604, r607 x2,
        // r701 x4, r803, r804, r805): `alpha -/+= step; setAlphaScrollLayer(layer, alpha); sleep(1); while (alpha <
        // end)` - a counted loop, so the fade ran in half the time at 60. Its shape: jal setAlphaScrollLayer (0x2DB318)
        // 0x18 before the return address, a float compare (c.cond.s) at it. Wait-until polls after a fade are not this
        // shape (r104 / r403: jal 0x295CA8 after the sleep).
        bool fadeLoopSleep(uint8_t *rdram, uint32_t ra)
        {
            if (ra < 0x100018u || ra >= 0x2000000u)
                return false;
            uint32_t before = 0, after = 0;
            std::memcpy(&before, rdram + ra - 0x18u, 4);
            std::memcpy(&after, rdram + ra, 4);
            return before == (0x0C000000u | (0x2DB318u >> 2)) && (after >> 21) == 0x230u && (after & 0x30u) == 0x30u;
        }
        void taskSleep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t frames = GPR_U32(ctx, 5) & 0xFFFFu;
            if (frames >= 2u)
                SET_GPR_U32(ctx, 5, std::min(frames * std::max(2u, game::rate::k()), 0xFFFFu));
            else if (frames == 1u && motion60(rdram) && fadeLoopSleep(rdram, game::guest::siteOf(GPR_U32(ctx, 31))))
                SET_GPR_U32(ctx, 5, std::max(2u, game::rate::k()) - game::rate::subStep(rdram)); // to the next tick
        }

        // r206's spawner (the building that sends out enemies; recomp/modules/r206.toml, K's case MADHOUSE, Nov 24): a
        // sleep(1) loop counts s0 down once a poll in bgez's delay slot. Replaces slti v0,v0,8 (fewer than 8 alive): on
        // second halves s0 + 1 first, which the delay slot takes back, so it counts once a PS2 frame.
        void r206SpawnGate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const bool fewer = GPR_S32(ctx, 2) < 8;
            SET_GPR_U32(ctx, 2, fewer ? 1u : 0u);
            if (fewer && skipFrame(rdram))
                SET_GPR_S32(ctx, 16, GPR_S32(ctx, 16) + 1);
        }

        // Counters kept in saved registers across sleep(1) in room tasks (tools/fps60/sleep_loop_census.py; census Nov 25):
        // the coroutine keeps the register and sleep(1) stays one vblank, so a step a poll counts twice as fast at 60.
        // Replaces addiu Reg,Reg,Delta: no step on second halves.
        template <int Reg, int Delta>
        void regStepFirstHalf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const int32_t value = GPR_S32(ctx, Reg);
            SET_GPR_S32(ctx, Reg, skipFrame(rdram) ? value : value + Delta);
        }
        // Where the step sits in a delay slot (no hook there): runs before an instruction on the step's own path, ahead
        // of its test; on second halves it takes the step back first, so the test sees the first half's value (as
        // r206SpawnGate).
        template <int Reg, int Delta>
        void regStepUndo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (skipFrame(rdram))
                SET_GPR_S32(ctx, Reg, GPR_S32(ctx, Reg) - Delta);
        }
        // Replaces sub.s Fd,Fs,Ft: no step on second halves.
        template <int Fd, int Fs, int Ft>
        void floatSubFirstHalf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[Fd] = skipFrame(rdram) ? ctx->f[Fs] : ctx->f[Fs] - ctx->f[Ft];
        }

        // Drivers that step a phase and a timer once a game frame and act on timer values (a beep at 30, a sound at 10),
        // so halving the timer would fire those twice (room DLLs, Nov 2): their "running" bit test `lwu v0,0(Base)`
        // reads the bits in Mask clear on second halves, so the whole driver runs once per 30 FPS frame (the ID anims it
        // starts run at their own rate). r301's start countdown (r301CannonGameId::ExecCountDownAnim, K: the 3-2-1 ran
        // twice as fast), r040's FIGHT / YOU WIN / TIME UP banners (PetitDevilId::ExecFight / ExecYouWin / ExecTimeUp),
        // the dog race's 3-2-1 (func_001ED848, the object at DogRace +0x1840; K Nov 29).
        template <int Base, uint32_t Mask>
        void tickOnlyGate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + (GPR_U32(ctx, Base) & PS2_RAM_MASK), 4);
            SET_GPR_U32(ctx, 2, skipFrame(rdram) ? (value & ~Mask) : value);
        }

        // A countdown whose load and decrement both sit in delay slots: its store `sw Src,Offset(Base)` (Src = old - 1 on
        // every path to it) keeps the old value on second halves (r501 +0x14 at 0x79F354).
        template <int Base, uint32_t Offset, int Src>
        void countdownStore(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t value = GPR_U32(ctx, Src) + (skipFrame(rdram) ? 1u : 0u);
            std::memcpy(rdram + ((GPR_U32(ctx, Base) + Offset) & PS2_RAM_MASK), &value, 4);
        }

        // The stick-wiggle button prompt (cCockActButton move, type 4, 0x13BF08..0x13C020) swings its stick icon a
        // fixed 30 degrees and 5 units per frame (a 4-frame cycle). At 60 frames/s the swing of every other frame is
        // undone: the icon's angle (+0x48) and x (+0x38) of the entry at +0xD8 and the swing direction (0x3BD6E0).
        constexpr uint32_t kWiggleDirection = 0x3BD6E0u;
        uint32_t g_wiggleEntry = 0, g_wiggleAngle = 0, g_wiggleX = 0;
        uint8_t g_wiggleDirection = 0;

        uint32_t ram32(uint8_t *rdram, uint32_t address)
        {
            uint32_t value;
            std::memcpy(&value, &ram8(rdram, address), sizeof(value));
            return value;
        }

        void wiggleBegin(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            g_wiggleEntry = ram32(rdram, GPR_U32(ctx, 6) + 0xD8u);
            g_wiggleAngle = ram32(rdram, g_wiggleEntry + 0x48u);
            g_wiggleX = ram32(rdram, g_wiggleEntry + 0x38u);
            g_wiggleDirection = ram8(rdram, kWiggleDirection);
        }

        void wiggleEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (!skipFrame(rdram) || g_wiggleEntry == 0u || ram32(rdram, GPR_U32(ctx, 6) + 0xD8u) != g_wiggleEntry)
                return;
            std::memcpy(&ram8(rdram, g_wiggleEntry + 0x48u), &g_wiggleAngle, sizeof(g_wiggleAngle));
            std::memcpy(&ram8(rdram, g_wiggleEntry + 0x38u), &g_wiggleX, sizeof(g_wiggleX));
            ram8(rdram, kWiggleDirection) = g_wiggleDirection;
        }

        // Replaces addiu v0,v0,-1 at 0x14530C (the roulette TIME dial, cCockRoulette +0x4D0): every other frame.
        void rouletteDial(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (gameFrames(rdram) % g_roulettePeriod.load(std::memory_order_relaxed) == 0u)
                SET_GPR_S32(ctx, 2, GPR_S32(ctx, 2) - 1);
        }
    }

    void installFramePatches(PS2Runtime &runtime)
    {
        counterfinder::install(runtime);
        g_fps60 = envOn("KAMITE_FPS60");
        game::rate::setFps60(g_fps60);
        g_fps60User = g_fps60;
        g_fps60Shown.store(g_fps60);
        // 60 FPS: the emulated VU1 gets half the time per program (ps2_async_vif.h setVu1TimingScale), so a view the
        // PS2 itself draws in two fields still fits one.
        if (g_fps60)
            ps2x::asyncvif::setVu1TimingScale(0.5);
        g_l3Dash = envOn("KAMITE_L3_DASH");
        g_rouletteRatchet = envOn("KAMITE_ROULETTE_RATCHET");
        g_rouletteInvert = envOn("KAMITE_ROULETTE_INVERT");
        ps2xRegisterHostHook("km_frame_start", &frameStart);
        ps2xRegisterHostHook("km_fps60_hitbox_compare", &hitboxCompare);
        ps2xRegisterHostHook("km_fps60_roulette_timer", &rouletteTimer);
        ps2xRegisterHostHook("km_fps60_roulette_dial", &rouletteDial);
        ps2xRegisterHostHook("km_roulette_cast_rate", &rouletteCastRate);
        ps2xRegisterHostHook("km_roulette_seen", &rouletteSeen);
        ps2xRegisterHostHook("km_roulette_step", &rouletteStep);
        ps2xRegisterHostHook("km_roulette_slide_begin", &rouletteSlideBegin);
        ps2xRegisterHostHook("km_roulette_slide_end", &rouletteSlideEnd);
        ps2xRegisterHostHook("km_fps60_ui_anim", &uiAnimStep);
        ps2xRegisterHostHook("km_fps60_button_timer", &buttonTimer);
        ps2xRegisterHostHook("km_fps60_countdown", &buttonTimer);
        ps2xRegisterHostHook("km_fps60_countdown_self", &countdownSelf);
        ps2xRegisterHostHook("km_fps60_countdown_float", &countdownFloat);
        ps2xRegisterHostHook("km_fps60_task_sleep", &taskSleep);
        // r301 (the cannon game, recomp/modules/r301.toml): ExecStart's wait before the explanation, ExecGame's
        // cannonball interval, ChkMastCannonBallHit's +0x70.
        ps2xRegisterHostHook("km_fps60_r301_cd_s1_a0", &countdownLoadExact<17, 0xA0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_r301_cd_s1_78", &countdownLoadExact<17, 0x78u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_r301_cd_s2_70", &countdownLoadExact<18, 0x70u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_r301_countdown_tick", &tickOnlyGate<17, 1u>);
        ps2xRegisterHostHook("km_fps60_dograce_countdown_tick", &tickOnlyGate<17, 1u>); // the dog race's 3-2-1 (kamite.toml)
        ps2xRegisterHostHook("km_fps60_r206_spawn_gate", &r206SpawnGate);
        // Saved-register counters in sleep(1) loops (census Nov 25, claude/room-dll-census.md; recomp/modules/r*.toml).
        // Spawn waits: r206's second spawner (s0, 30 s), r700 (s5, 25 s), r701 (s5, 15 s), r201 (s5 up, 15 s).
        ps2xRegisterHostHook("km_fps60_sleep_undo_s0_down", &regStepUndo<16, -1>);
        ps2xRegisterHostHook("km_fps60_sleep_undo_s5_down", &regStepUndo<21, -1>);
        ps2xRegisterHostHook("km_fps60_sleep_undo_s5_up", &regStepUndo<21, 1>);
        // r103's timed fight (fp: the 60 s first phase; s7: the 95 s total), r000's message pages (s0), r604's camera
        // hold (s0), r601's looping sound timer (f22 -= 0.01).
        ps2xRegisterHostHook("km_fps60_sleep_fp_up", &regStepFirstHalf<30, 1>);
        ps2xRegisterHostHook("km_fps60_sleep_s7_up", &regStepFirstHalf<23, 1>);
        ps2xRegisterHostHook("km_fps60_sleep_s0_up", &regStepFirstHalf<16, 1>);
        ps2xRegisterHostHook("km_fps60_sleep_s0_down", &regStepFirstHalf<16, -1>);
        ps2xRegisterHostHook("km_fps60_r601_se_timer", &floatSubFirstHalf<22, 22, 0>);
        // The other room DLLs' countdowns (recomp/modules/r*.toml, census Nov 2).
        ps2xRegisterHostHook("km_fps60_countdown_a0v0", &countdownPair<4, 2>); // addiu a0,v0,-1
        ps2xRegisterHostHook("km_fps60_r040_fight_tick", &tickOnlyGate<19, 2u>);
        ps2xRegisterHostHook("km_fps60_r040_youwin_tick", &tickOnlyGate<16, 4u>);
        ps2xRegisterHostHook("km_fps60_r040_timeup_tick", &tickOnlyGate<16, 8u>);
        ps2xRegisterHostHook("km_fps60_r305_cd_s0_c", &countdownLoadExact<16, 0xCu, 2, 4>);
        // The casino's Chihuahua race (main ELF): each dog's start delay and the race's waits.
        ps2xRegisterHostHook("km_fps60_dograce_cd_s0_c", &countdownLoadExact<16, 0xCu, 2, 4>);
        ps2xRegisterHostHook("km_fps60_dograce_cd_s1_10", &countdownLoadExact<17, 0x10u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_dograce_payout_gate", &stateTickGate<17, 0x8u, 3, 0x8u>); // the results' payout: lw v1,8(s1)
        ps2xRegisterHostHook("km_fps60_tick_only_s0_606", &tickOnlyLoad<16, 0x606u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_rocker_swing", &rockerSwing);
        ps2xRegisterHostHook("km_fps60_rocker_decay", &rockerDecay);
        ps2xRegisterHostHook("km_fps60_rocker_timer", &rockerTimer); // cOl1b's shake: lh v0,0x606(s0) at 0x17AEC4
        ps2xRegisterHostHook("km_fps60_r505_cd_s2_0", &countdownLoadAll<18, 0x0u>); // raised at 0 too
        ps2xRegisterHostHook("km_fps60_r501_cd_s1_18", &countdownLoadExact<17, 0x18u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_r501_cd_s0_70", &countdownLoadExact<16, 0x70u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_r501_store_s1_14", &countdownStore<17, 0x14u, 2>);
        // The menus in the room DLLs and McPort.rel (Nov 19): the title (r020.toml), the memory-card screens
        // (mcport.toml), the results screens (r021.toml / r022.toml).
        ps2xRegisterHostHook("km_fps60_r020_logo_hold", &countupLoadBy<17, 0x8u, 4, 2>);
        ps2xRegisterHostHook("km_fps60_countup_a0v0", &countupTo<4, 2>); // addiu a0,v0,1
        ps2xRegisterHostHook("km_fps60_mc_wait_s1_e8_a1", &countdownLoadExact<17, 0xE8u, 5, 4>);
        ps2xRegisterHostHook("km_fps60_mc_wait_s1_e8_v0", &countdownLoadExact<17, 0xE8u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_mc_sleep", &sleepCount<16, 5>);              // move s0,a1
        ps2xRegisterHostHook("km_fps60_mc_filter_up", &immSplit<16, 3>);            // addiu s0,s0,3
        ps2xRegisterHostHook("km_fps60_mc_filter_down", &immSplitTo<2, 16, -3>);    // addiu v0,s0,-3
        ps2xRegisterHostHook("km_fps60_mc_progress_step", &floatDivPerVblank<0, 0, 1>); // div.s f0,f0,f1
        ps2xRegisterHostHook("km_fps60_result_gate_s0_2", &substepTickGate<16, 3, 0x4u>);
        ps2xRegisterHostHook("km_fps60_result_gate_s1_2", &substepTickGate<17, 3, 0x4u>);
        ps2xRegisterHostHook("km_fps60_result_gate_s1_23", &substepTickGate<17, 3, 0xCu>);
        ps2xRegisterHostHook("km_fps60_result_gate_s4_23", &substepTickGate<20, 3, 0xCu>);
        ps2xRegisterHostHook("km_fps60_result_gate_s5_23", &substepTickGate<21, 3, 0xCu>);
        ps2xRegisterHostHook("km_fps60_flash_guard_rate", &flashGuardRate);
        ps2xRegisterHostHook("km_fps60_flash_frames_a3", &flashFrames<7>); // ...ById: a3 = frames
        ps2xRegisterHostHook("km_fps60_flash_frames_a2", &flashFrames<6>); // SetDamageCollFlashActive: a2 = frames
        ps2xRegisterHostHook("km_fps60_tension_drain", &tensionDrainRate);
        ps2xRegisterHostHook("km_fps60_enemy_slow_rate", &enemySlowRate);
        ps2xRegisterHostHook("km_fps60_countdown_a0", &countdownReg<4>);
        ps2xRegisterHostHook("km_fps60_charge_sub_f0", &floatSubParity<0, 0, 1>); // sub.s f0,f0,f1
        ps2xRegisterHostHook("km_fps60_charge_sub_f1", &floatSubParity<1, 1, 0>); // sub.s f1,f1,f0
        ps2xRegisterHostHook("km_fps60_charge_add_f2f1", &floatAddParity<2, 2, 1>); // add.s f2,f2,f1
        ps2xRegisterHostHook("km_fps60_charge_add_f2f0", &floatAddParity<2, 2, 0>); // add.s f2,f2,f0
        ps2xRegisterHostHook("km_fps60_add_f2f1f0", &floatAddParity<2, 1, 0>);      // add.s f2,f1,f0
        ps2xRegisterHostHook("km_fps60_r501_boat_step", &r501BoatStep);
        ps2xRegisterHostHook("km_fps60_item_drop_move", &itemDropMove);
        ps2xRegisterHostHook("km_fps60_item_drop_pull", &itemDropPull);
        // The cannon minigame (r501.toml, Nov 7).
        ps2xRegisterHostHook("km_fps60_add_half_f0f0f1", &floatAddHalf<0, 0, 1>);
        ps2xRegisterHostHook("km_fps60_add_half_f0f0f2", &floatAddHalf<0, 0, 2>);
        ps2xRegisterHostHook("km_fps60_add_half_f0f0f3", &floatAddHalf<0, 0, 3>);
        ps2xRegisterHostHook("km_fps60_add_half_f1f1f0", &floatAddHalf<1, 1, 0>);
        ps2xRegisterHostHook("km_fps60_add_half_f1f1f2", &floatAddHalf<1, 1, 2>);
        ps2xRegisterHostHook("km_fps60_add_half_f2f2f3", &floatAddHalf<2, 2, 3>);
        ps2xRegisterHostHook("km_fps60_sub_half_f1f1f2", &floatSubHalf<1, 1, 2>);
        ps2xRegisterHostHook("km_fps60_sub_half_f2f2f3", &floatSubHalf<2, 2, 3>);
        ps2xRegisterHostHook("km_fps60_sub_half_f2f2f4", &floatSubHalf<2, 2, 4>);
        ps2xRegisterHostHook("km_fps60_sub_parity_f0f0f1", &floatSubParity<0, 0, 1>);
        ps2xRegisterHostHook("km_fps60_sub_parity_f0f0f5", &floatSubParity<0, 0, 5>);
        ps2xRegisterHostHook("km_fps60_sub_parity_f0f0f12", &floatSubParity<0, 0, 12>);
        ps2xRegisterHostHook("km_fps60_lerp_root_f0f0f3", &lerpRoot<0, 0, 3>);
        ps2xRegisterHostHook("km_fps60_lerp_root_f1f1f2", &lerpRoot<1, 1, 2>);
        ps2xRegisterHostHook("km_fps60_lerp_root_f1f1f6", &lerpRoot<1, 1, 6>);
        ps2xRegisterHostHook("km_fps60_mul_root_f0f0f2", &mulRoot<0, 0, 2>);
        ps2xRegisterHostHook("km_fps60_mul_root_f0f0f4", &mulRoot<0, 0, 4>);
        // The enemy slides (slideCopy, Nov 29): the damping mul.s f0,f0,f1 and the three loads of the copy.
        ps2xRegisterHostHook("km_fps60_mul_root_f0f0f1", &mulRoot<0, 0, 1>);
        ps2xRegisterHostHook("km_fps60_slide95_f0_s1", &slideCopy<0, 17, 0x5C0u, 0x3F733333u>); // lwc1 f0,0x5C0(s1)
        ps2xRegisterHostHook("km_fps60_slide95_f1_v0", &slideCopy<1, 2, 0x4u, 0x3F733333u>);    // lwc1 f1,0x4(v0)
        ps2xRegisterHostHook("km_fps60_slide95_f0_v0", &slideCopy<0, 2, 0x8u, 0x3F733333u>);    // lwc1 f0,0x8(v0)
        ps2xRegisterHostHook("km_fps60_slide92_f0_s1", &slideCopy<0, 17, 0x5C0u, 0x3F6B851Fu>); // lwc1 f0,0x5C0(s1)
        ps2xRegisterHostHook("km_fps60_slide92_f0_s2", &slideCopy<0, 18, 0x5C0u, 0x3F6B851Fu>); // lwc1 f0,0x5C0(s2)
        ps2xRegisterHostHook("km_fps60_slide92_f1_v0", &slideCopy<1, 2, 0x4u, 0x3F6B851Fu>);    // lwc1 f1,0x4(v0)
        ps2xRegisterHostHook("km_fps60_slide92_f0_v0", &slideCopy<0, 2, 0x8u, 0x3F6B851Fu>);    // lwc1 f0,0x8(v0)
        ps2xRegisterHostHook("km_fps60_geom_add_f1f1f2f4", &geomAdd<1, 1, 2, 4>);
        // Gene's lunge toward his target (+0x1588, technique 99's +0x1598): null speed z += v; v *= 0.9 a frame.
        ps2xRegisterHostHook("km_fps60_lunge_add_f2f1f0", &geomAdd<2, 1, 0, 3>);
        ps2xRegisterHostHook("km_fps60_lunge_add_f0f2f0", &geomAdd<0, 2, 0, 3>);
        ps2xRegisterHostHook("km_fps60_lunge_add_f0f0f1", &geomAdd<0, 0, 1, 2>);
        ps2xRegisterHostHook("km_fps60_lunge_add_f1f1f0", &geomAdd<1, 1, 0, 2>);
        ps2xRegisterHostHook("km_fps60_mul_root_f0f0f3", &mulRoot<0, 0, 3>);
        ps2xRegisterHostHook("km_fps60_mul_root_f1f0f3", &mulRoot<1, 0, 3>);
        ps2xRegisterHostHook("km_fps60_mul_root_f1f1f2", &mulRoot<1, 1, 2>);
        ps2xRegisterHostHook("km_fps60_half_f21", &halfF21); // room 700's pit: Gene's pull / escape speed
        ps2xRegisterHostHook("km_fps60_countup_a0", &countupReg<4>);
        ps2xRegisterHostHook("km_fps60_map_sway_u", &mapSwayAngle<0u>);
        ps2xRegisterHostHook("km_fps60_map_sway_v", &mapSwayAngle<0xB4u>);
        ps2xRegisterHostHook("km_fps60_r501_result_tick", &r501ResultTick);
        ps2xRegisterHostHook("km_fps60_map_scroll_plain", &mapScrollPlain);
        ps2xRegisterHostHook("km_fps60_arc_f3f2_s1", &arcFall<3, 2, 17>);
        ps2xRegisterHostHook("km_fps60_arc_f1f0_s0", &arcFall<1, 0, 16>);
        ps2xRegisterHostHook("km_fps60_arc_f2f1_s0", &arcFall<2, 1, 16>);
        ps2xRegisterHostHook("km_fps60_pummel_feedback", &pummelFeedback);
        ps2xRegisterHostHook("km_fps60_arc_f0f2_s0", &arcFall<0, 2, 16>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s2_568", &countdownGuard<18, 0x568u, 2, 2, 1>);
        ps2xRegisterHostHook("km_own_divider", &ownDivider);
        ps2xRegisterHostHook("km_fps60_spark_toggle_s1", &toggleLoad<17, 0x56Au, 2, 2>);
        ps2xRegisterHostHook("km_fps60_sleep_undo_s0_up", &regStepUndo<16, 1>);
        ps2xRegisterHostHook("km_fps60_cloth_solver_dt", &floatDivPerVblank<20, 12, 0>);
        ps2xRegisterHostHook("km_fps60_cloth_addwind", &floatMovPerUpdate<21, 13>);
        ps2xRegisterHostHook("km_fps60_sub_half_f0f0f22", &floatSubHalf<0, 0, 22>);
        ps2xRegisterHostHook("km_fps60_om5c_spin", &floatLoadPerUpdate<12, 2, -0x7FE8>);
        ps2xRegisterHostHook("km_fps60_rock_move", &rockMove);
        ps2xRegisterHostHook("km_fps60_rock_damp", &rockDamp);
        ps2xRegisterHostHook("km_fps60_slide_push", &slidePush);
        ps2xRegisterHostHook("km_fps60_root_t0_f0", &rockDamp); // mfc1 t0,f0 of a factor a frame: its k-th root
        ps2xRegisterHostHook("km_fps60_rock_gravity", &rockGravity);
        ps2xRegisterHostHook("km_fps60_countup_v1", &countupReg<3>);
        ps2xRegisterHostHook("km_fps60_r204_wait", &r204WaitStep);
        ps2xRegisterHostHook("km_fps60_r201_second_wave", &r201SecondWave);
        ps2xRegisterHostHook("km_fps60_r301_cd_s1_74", &countdownLoadExact<17, 0x74u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_gene_trail", &geneTrail);
        ps2xRegisterHostHook("km_fps60_r501_ball_move", &r501BallMove);
        ps2xRegisterHostHook("km_fps60_r501_banner_phase_a1", &r501BannerPhase<5>);
        ps2xRegisterHostHook("km_fps60_r501_banner_phase_a0", &r501BannerPhase<4>);
        ps2xRegisterHostHook("km_fps60_r501_aim_damp_x", &r501AimDamp<0, 5, 1, 5>); // mul.s f5,f1,f5
        ps2xRegisterHostHook("km_fps60_r501_aim_damp_z", &r501AimDamp<1, 4, 0, 4>); // mul.s f4,f0,f4
        ps2xRegisterHostHook("km_fps60_r501_aim_add_x", &r501AimAdd<0, 2, 2, 1>);   // add.s f2,f2,f1
        ps2xRegisterHostHook("km_fps60_r501_aim_add_z", &r501AimAdd<1, 3, 3, 0>);   // add.s f3,f3,f0
        // The objects' countdowns (kamite.toml, generated Oct 30).
        ps2xRegisterHostHook("km_fps60_om_cd_a0_9e0", &countdownLoadAny<4, 0x9E0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_600_2", &countdownLoadAny<16, 0x600u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_604_2", &countdownLoadAny<16, 0x604u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_60a_2", &countdownLoadExact<16, 0x60Au, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_900", &countdownLoadExact<16, 0x900u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_9d4", &countdownLoadExact<16, 0x9D4u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_a90_2", &countdownLoadAny<16, 0xA90u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_af4", &countdownLoadAny<16, 0xAF4u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s0_f15_1", &countdownLoadAny<16, 0xF15u, 2, 1>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_600_2", &countdownLoadAny<17, 0x600u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_604_2", &countdownLoadAny<17, 0x604u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_608_2", &countdownLoadAny<17, 0x608u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_628_2", &countdownLoadAny<17, 0x628u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_650_2", &countdownLoadAny<17, 0x650u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_654_2", &countdownLoadAny<17, 0x654u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_850", &countdownLoadAny<17, 0x850u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_900", &countdownLoadAny<17, 0x900u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s1_960_2", &countdownLoadAny<17, 0x960u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_60c", &countdownLoadExact<18, 0x60Cu, 2, 4>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_60e_2", &countdownLoadAny<18, 0x60Eu, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_62c_2", &countdownLoadAny<18, 0x62Cu, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_9d4_2", &countdownLoadAny<18, 0x9D4u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_cd0_2", &countdownLoadAny<18, 0xCD0u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_d34_2", &countdownLoadAny<18, 0xD34u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_d94_2", &countdownLoadAny<18, 0xD94u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_d98_2", &countdownLoadAny<18, 0xD98u, 2, 2>);
        ps2xRegisterHostHook("km_fps60_om_cd_s2_f84_2", &countdownLoadAny<18, 0xF84u, 2, 2>);
        // The common enemy code's countdowns (kamite.toml, generated Oct 30).
        ps2xRegisterHostHook("km_fps60_countdown_v0a0", &countdownPair<2, 4>);
        ps2xRegisterHostHook("km_fps60_countdown_v1", &countdownPair<3, 3>);
        ps2xRegisterHostHook("km_fps60_em_cd_s0_5f0", &countdownLoadExact<16, 0x5F0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s0_5f0_post", &countdownLoadAny<16, 0x5F0u, 2, 4>); // a test of the new value follows
        ps2xRegisterHostHook("km_fps60_em_cd_s0_5f8", &countdownLoadExact<16, 0x5F8u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s1_5f0", &countdownLoadExact<17, 0x5F0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s1_5f0_post", &countdownLoadAny<17, 0x5F0u, 2, 4>); // a test of the new value follows
        ps2xRegisterHostHook("km_fps60_em_cd_s1_5f4", &countdownLoadExact<17, 0x5F4u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_16dc", &countdownLoadExact<18, 0x16DCu, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_16e0", &countdownLoadExact<18, 0x16E0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_16ec", &countdownLoadExact<18, 0x16ECu, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_16f8_v1", &countdownLoadExact<18, 0x16F8u, 3, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_17b0_1", &countdownLoadExact<18, 0x17B0u, 2, 1>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_5f0", &countdownLoadExact<18, 0x5F0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_5f4", &countdownLoadExact<18, 0x5F4u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_5f8", &countdownLoadAny<18, 0x5F8u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s2_5fc", &countdownLoadExact<18, 0x5FCu, 2, 4>);
        ps2xRegisterHostHook("km_fps60_em_cd_s3_5f0", &countdownLoadExact<19, 0x5F0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_countdown_5f8", &countdownLoad<17, 0x5F8u>);
        ps2xRegisterHostHook("km_fps60_countdown_em510", &countdownLoad<16, 0x510u>);
        ps2xRegisterHostHook("km_fps60_countdown_em514", &countdownLoad<16, 0x514u>);
        ps2xRegisterHostHook("km_fps60_countdown_em530", &countdownLoad<16, 0x530u>);
        ps2xRegisterHostHook("km_fps60_countdown_hitstop", &countdownLoadExact<3, 0x2CD0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_countdown_pl1658", &countdownLoad<16, 0x1658u>); // Gene's 15-frame cooldown, 0x126840
        ps2xRegisterHostHook("km_fps60_countdown_pl15b8", &countdownLoad<17, 0x15B8u>);    // the mash states' decay (s1)
        ps2xRegisterHostHook("km_fps60_countdown_pl15b0", &countdownLoadExact<17, 0x15B0u, 2, 4>);    // Dead Pan's wait (s1)
        ps2xRegisterHostHook("km_fps60_float_add_f0f1", &floatAddParity<0, 0, 1>);         // add.s f0,f0,f1
        ps2xRegisterHostHook("km_fps60_coat_wind", &floatAddHalf<0, 0, 3>);                // add.s f0,f0,f3
        FunctionHooks::instance().observeEntry(0x104010u, "cloth step pace (clothBegin)", &clothBegin);
        ps2xRegisterHostHook("km_fps60_cloth_wind", &clothAddHalf<2, 2, 0>);               // add.s f2,f2,f0 (cloth step)
        ps2xRegisterHostHook("km_fps60_cloth_sway", &clothAddHalf<1, 1, 0>);               // add.s f1,f1,f0 (cloth step)
        ps2xRegisterHostHook("km_fps60_cloth_global_wind", &clothAddQuarter<22, 0, 21>);
        ps2xRegisterHostHook("km_fps60_cloth_gravity_table", &clothSubQuarter<1, 1, 0>);
        ps2xRegisterHostHook("km_fps60_cloth_gravity", &clothSubQuarter<0, 0, 1>);
        ps2xRegisterHostHook("km_fps60_cloth_push", &clothAddQuarter<22, 0, 21>);
        ps2xRegisterHostHook("km_fps60_cloth_flare", &clothAddQuarter<22, 0, 1>);
        ps2xRegisterHostHook("km_fps60_cloth_damp", &clothDamp);
        ps2xRegisterHostHook("km_fps60_cloth_spring_f2", &clothSpring<2>);
        ps2xRegisterHostHook("km_fps60_cloth_spring_f1", &clothSpring<1>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b8_s0", &countdownLoad<16, 0x15B8u>); // the same in func_0011FD10 (s0)
        // Gene's grabbed states: the bite toggles (family 20) and state 17's bite interval (+0x15B4, 5 frames).
        ps2xRegisterHostHook("km_fps60_grab_toggle_s0", &toggleLoad<16, 0x15B4u, 2>);
        ps2xRegisterHostHook("km_fps60_grab_toggle_s1", &toggleLoad<17, 0x15B4u, 2>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b4_s0", &countdownLoad<16, 0x15B4u>);
        // Gene's state timers the Oct 31 census left (pl00 states; kamite.toml "Gene's state timers").
        ps2xRegisterHostHook("km_fps60_countdown_pl15b4_s1", &countdownLoad<17, 0x15B4u>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b0_s1_once", &countdownLoad<17, 0x15B0u>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b0_s0_once", &countdownLoad<16, 0x15B0u>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b0_s1_a0", &countdownLoadAny<17, 0x15B0u, 4, 4>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b0_s3", &countdownLoadExact<19, 0x15B0u, 2, 4>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15b0_s0_v1", &countdownLoadExact<16, 0x15B0u, 3, 4>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15bc", &countdownLoad<17, 0x15BCu>);
        ps2xRegisterHostHook("km_fps60_countdown_pl15bc_exact", &countdownLoadExact<17, 0x15BCu, 2, 4>);
        // The world lights (cWorldLight_Move; kamite.toml "World lights").
        ps2xRegisterHostHook("km_fps60_light_flicker_cd", &countdownLoadAny<16, 0x12u, 2, 1>);
        ps2xRegisterHostHook("km_fps60_light_phase_split", &stepSplit<3, 3, 2>);
        ps2xRegisterHostHook("km_fps60_tension_flash_up", &immSplit<2, 3>);
        ps2xRegisterHostHook("km_fps60_tension_flash_down", &immSplit<2, -3>);
        ps2xRegisterHostHook("km_fps60_pause_cover_in", &immSplit<2, 48>);
        ps2xRegisterHostHook("km_fps60_pause_cover_out", &immSplit<2, -32>);
        ps2xRegisterHostHook("km_fps60_shop_fade_in", &immSplit<2, 16>);
        ps2xRegisterHostHook("km_fps60_shop_fade_out", &immSplit<2, -16>);
        ps2xRegisterHostHook("km_fps60_money_roll", &moneyRoll);
        ps2xRegisterHostHook("km_fps60_point_frame", &pointFrame);
        ps2xRegisterHostHook("km_fps60_level_flash_wait", &countupLoad<30, static_cast<uint32_t>(-0x2910), 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s1_23be", &countdownGuard<17, 0x23BEu, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_countup_self", &countupSelf);
        // The 1 -> 0 step's guards (countdownGuard): the signed test loads in front of hooked decrements.
        ps2xRegisterHostHook("km_fps60_cd_guard_s1_568", &countdownGuard<17, 0x568u, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s0_568", &countdownGuard<16, 0x568u, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s1_56a", &countdownGuard<17, 0x56Au, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s0_56a", &countdownGuard<16, 0x56Au, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s0_644", &countdownGuard<16, 0x644u, 2, 2, 1>); // the blade machine's hit jitter (0x1B550C)
        ps2xRegisterHostHook("km_fps60_cd_guard_a0_63c", &countdownGuard<4, 0x63Cu, 2, 4, 1>); // the blade machine's yaw shake (lw 0x1B44A8)
        ps2xRegisterHostHook("km_fps60_cd_guard_s2_186c_b", &countdownGuard<18, 0x186Cu, 2, 1, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s1_616", &countdownGuard<17, 0x616u, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s0_984_v1", &countdownGuard<16, 0x984u, 3, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s1_622", &countdownGuard<17, 0x622u, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s1_628", &countdownGuard<17, 0x628u, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_s2_602", &countdownGuard<18, 0x602u, 2, 2, 1>);
        ps2xRegisterHostHook("km_fps60_cd_guard_neg_s1_604", &countdownGuard<17, 0x604u, 2, 2, 0>);
        ps2xRegisterHostHook("km_fps60_cd_guard_neg_s1_602", &countdownGuard<17, 0x602u, 2, 2, 0>);
        ps2xRegisterHostHook("km_fps60_cd_guard_neg_s1_608", &countdownGuard<17, 0x608u, 2, 2, 0>); // cOl2c's throw wait (0x181320)
        ps2xRegisterHostHook("km_fps60_cd_guard_neg_s1_79c", &countdownGuard<17, 0x79Cu, 2, 2, 0>);
        ps2xRegisterHostHook("km_fps60_cd_guard_neg_s2_568", &countdownGuard<18, 0x568u, 2, 2, 0>);
        ps2xRegisterHostHook("km_fps60_basin_arc", &basinArc);
        ps2xRegisterHostHook("km_fps60_basin_arc_end", &basinArcEnd);
        ps2xRegisterHostHook("km_fps60_doorkun_swing_wait", &doorKunSwingWait);
        ps2xRegisterHostHook("km_fps60_doorkun_wobble_hold", &doorKunWobbleHold);
        ps2xRegisterHostHook("km_fps60_gene_rate_half", &geneRateHalfF0);
        ps2xRegisterHostHook("km_fps60_stick_turn_half", &stickTurnHalfF1);
        ps2xRegisterHostHook("km_fps60_em_rate_f1_s0", &enemyRate30<16, 1>);
        ps2xRegisterHostHook("km_fps60_em_rate_f1_s1", &enemyRate30<17, 1>);
        ps2xRegisterHostHook("km_fps60_em_rate_f0_s2", &enemyRate30Last<18, 0>); // its two sites: func_00256898's step 1
        ps2xRegisterHostHook("km_fps60_em_rate_f1_v0", &enemyRate30<2, 1>);
        ps2xRegisterHostHook("km_fps60_effect_world_slow", &effectWorldSlow);
        ps2xRegisterHostHook("km_fps60_effect_slow_rate", &effectSlowRate);
        ps2xRegisterHostHook("km_fps60_effect_rate_for_flag", &effectRateForFlag);
        ps2xRegisterHostHook("km_fps60_effect_light_spin", &effectLightSpin);
        ps2xRegisterHostHook("km_fps60_bullet_vadd_half", &bulletVaddHalf);
        ps2xRegisterHostHook("km_fps60_wiggle_begin", &wiggleBegin);
        ps2xRegisterHostHook("km_fps60_wiggle_end", &wiggleEnd);
        ps2xRegisterHostHook("km_fps60_pl56e_store_s0", &countdownStore16<16, 2, 3, 0x56Eu>);
        ps2xRegisterHostHook("km_fps60_pl56e_store_s1", &countdownStore16<17, 2, 3, 0x56Eu>);
        ps2xRegisterHostHook("km_fps60_rand_int", &randInt);
        ps2xRegisterHostHook("km_fps60_rand_float", &randFloat);
        ps2xRegisterHostHook("km_fps60_enemy_step_hold", &enemyStepHold<17>);
        ps2xRegisterHostHook("km_fps60_enemy_step_hold_s0", &enemyStepHold<16>);
        ps2xRegisterHostHook("km_fps60_gene_step_hold", &enemyStepHold<6, 7, true>);
        ps2xRegisterHostHook("km_fps60_gene_step_hold_s0", &enemyStepHold<16, 6, true>);
        ps2xRegisterHostHook("km_fps60_motion_speed_hold", &motionSpeedHold);
        ps2xRegisterHostHook("km_fps60_hold_move_motion", &moveMotionCalled);
        ps2xRegisterHostHook("km_fps60_hold_move_motion_done", &moveMotionDone);
        ps2xRegisterHostHook("km_fps60_step_ft_s0_v0", &stepFallThrough<16, 2>);
        ps2xRegisterHostHook("km_fps60_step_ft_s0_v1", &stepFallThrough<16, 3>);
        ps2xRegisterHostHook("km_fps60_step_ft_s0_a0", &stepFallThrough<16, 4>);
        ps2xRegisterHostHook("km_fps60_step_ft_s0_a1", &stepFallThrough<16, 5>);
        ps2xRegisterHostHook("km_fps60_step_ft_s1_v0", &stepFallThrough<17, 2>);
        ps2xRegisterHostHook("km_fps60_step_ft_s1_v1", &stepFallThrough<17, 3>);
        ps2xRegisterHostHook("km_fps60_step_ft_s2_v0", &stepFallThrough<18, 2>);
        ps2xRegisterHostHook("km_fps60_step_ft_s2_v1", &stepFallThrough<18, 3>);
        ps2xRegisterHostHook("km_fps60_step_ft_s3_v0", &stepFallThrough<19, 2>);
        ps2xRegisterHostHook("km_fps60_step_ft_s3_v1", &stepFallThrough<19, 3>);
        ps2xRegisterHostHook("km_fps60_step_ft_a0_v0", &stepFallThrough<4, 2>);
        ps2xRegisterHostHook("km_fps60_step_ft_s1_s0", &stepFallThrough<17, 16>);
        ps2xRegisterHostHook("km_fps60_step_ft_s1_zero", &stepFallThrough<17, 0>);
        ps2xRegisterHostHook("km_fps60_obj_hold_s0_a2", &objectStepHold<16, 6>);
        ps2xRegisterHostHook("km_fps60_obj_hold_s0_a1", &objectStepHold<16, 5>);
        ps2xRegisterHostHook("km_fps60_obj_hold_s1_a2", &objectStepHold<17, 6>);
        ps2xRegisterHostHook("km_fps60_obj_hold_s2_a2", &objectStepHold<18, 6>);
        ps2xRegisterHostHook("km_fps60_obj_hold_end", &objectHandlerEnd);
        ps2xRegisterHostHook("km_fps60_held_tail_s0_2f5", &heldTailLoad<16, 0x2F5u, 3>);
        ps2xRegisterHostHook("km_fps60_held_tail_s1_2f5", &heldTailLoad<17, 0x2F5u, 3>);
        ps2xRegisterHostHook("km_fps60_held_tail_s2_2f5", &heldTailLoad<18, 0x2F5u, 3>);
        ps2xRegisterHostHook("km_fps60_held_tail_a0_2f5", &heldTailLoad<4, 0x2F5u, 3>);
        ps2xRegisterHostHook("km_fps60_held_tail_s0_2f6", &heldTailLoad<16, 0x2F6u, 3>);
        ps2xRegisterHostHook("km_fps60_held_tail_s1_2f6", &heldTailLoad<17, 0x2F6u, 3>);
        ps2xRegisterHostHook("km_fps60_kind_hold_s0_a1", &kindStepHold<16, 5>);
        ps2xRegisterHostHook("km_fps60_kind_hold_s0_a2", &kindStepHold<16, 6>);
        ps2xRegisterHostHook("km_fps60_kind_hold_s1_a1", &kindStepHold<17, 5>);
        ps2xRegisterHostHook("km_fps60_kind_hold_s1_a2", &kindStepHold<17, 6>);
        ps2xRegisterHostHook("km_fps60_phase_ft_a2_zero", &phaseFallThrough<6, 0>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s0_zero", &phaseFallThrough<16, 0>);
        ps2xRegisterHostHook("km_fps60_phase_ft_a0_a1", &phaseFallThrough<4, 5>);
        ps2xRegisterHostHook("km_fps60_phase_ft_a0_v1", &phaseFallThrough<4, 3>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s0_s1", &phaseFallThrough<16, 17>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s0_v0", &phaseFallThrough<16, 2>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s0_v1", &phaseFallThrough<16, 3>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s1_a1", &phaseFallThrough<17, 5>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s1_s0", &phaseFallThrough<17, 16>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s1_s2", &phaseFallThrough<17, 18>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s1_v0", &phaseFallThrough<17, 2>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s1_v1", &phaseFallThrough<17, 3>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s2_s0", &phaseFallThrough<18, 16>);
        ps2xRegisterHostHook("km_fps60_phase_ft_s2_v0", &phaseFallThrough<18, 2>);
        game::enemies::registerEnemySteps();
        ps2xRegisterHostHook("km_fps60_hold_null_rotation", &nullRotationCalled);
        ps2xRegisterHostHook("km_fps60_hold_null_speed", &nullSpeedCalled);
        ps2xRegisterHostHook("km_fps60_hold_turn_dest", &turnDestAsked);
        ps2xRegisterHostHook("km_fps60_hold_turn_dest_dir", &turnDestDirAsked);
        ps2xRegisterHostHook("km_fps60_hold_move_by_null", &moveByNullCalled);
        ps2xRegisterHostHook("km_fps60_hold_handler_end", &handlerEnd);
        ps2xRegisterHostHook("km_fps60_hold_action_request", &actionRequested<0x1F7858u>);
        ps2xRegisterHostHook("km_fps60_hold_action_request2", &actionRequested<0x1F7900u>);
        ps2xRegisterHostHook("km_fps60_hold_body_switch", &actionRequested<0x1351D8u>);
        ps2xRegisterHostHook("km_fps60_motion_step_rate", &motionStepRate);
        ps2xRegisterHostHook("km_fps60_seq_before", &seqBefore);
        ps2xRegisterHostHook("km_fps60_map_scroll_step", &mapScrollStep);
        ps2xRegisterHostHook("km_fps60_map_scroll_step23", &mapScrollStep23);
        ps2xRegisterHostHook("km_fps60_map_scroll_counter", &mapScrollCounter);
        ps2xRegisterHostHook("km_fps60_map_scroll_phase", &mapScrollPhase);
        ps2xRegisterHostHook("km_fps60_model_scroll", &modelScrollHalf);
        ps2xRegisterHostHook("km_fps60_uvscroll_u", &scrollHalf<3, 3, 2>);
        ps2xRegisterHostHook("km_fps60_uvscroll_v", &scrollHalf<1, 1, 0>);
        ps2xRegisterHostHook("km_fps60_scrollobj", &scrollHalf<0, 0, 1>);
        ps2xRegisterHostHook("km_fps60_em_rate_read", &managerRateRead);
        ps2xRegisterHostHook("km_fps60_em_rate_reset", &managerRateReset);
        ps2xRegisterHostHook("km_fps60_motion_snap", &motionSnap);
        ps2xRegisterHostHook("km_fps60_motion_end", &motionEnd);
        ps2xRegisterHostHook("km_fps60_tgt_turn_rate", &tgtTurnRate);
        ps2xRegisterHostHook("km_fps60_launch_rise", &launchRise);
        ps2xRegisterHostHook("km_fps60_launch_fall", &launchFall);
        ps2xRegisterHostHook("km_fps60_air_step_f0_s1", &airStep<0, 17>);
        ps2xRegisterHostHook("km_fps60_effect_fade_rgb", &effectFadeRgb);
        ps2xRegisterHostHook("km_fps60_effect_fade_a", &effectFadeA);
        ps2xRegisterHostHook("km_fps60_gene_fall_v_f1", &geneFallSpeed<1, 2, 1>);
        ps2xRegisterHostHook("km_fps60_gene_fall_y_f0", &geneFallY<0, 1>);
        ps2xRegisterHostHook("km_fps60_gene_fall_v_f0", &geneFallSpeed<0, 2, 0>);
        ps2xRegisterHostHook("km_fps60_gene_fall_y_f1", &geneFallY<1, 0>);
        ps2xRegisterHostHook("km_fps60_air_step_f0_s2", &airStep<0, 18>);
        ps2xRegisterHostHook("km_fps60_air_step_f2_s2", &airStep<2, 18>);
        ps2xRegisterHostHook("km_fps60_em_rate_f12_a0", &enemyRate30<4, 12>);
        ps2xRegisterHostHook("km_fps60_grab_rate_copy", &grabRateCopy);
        ps2xRegisterHostHook("km_fps60_pummel_holder_seq", &pummelHolderSeq);
        ps2xRegisterHostHook("km_fps60_think_a0_v0", &thinkFrame<4, 2>);
        ps2xRegisterHostHook("km_fps60_think_v1_a0", &thinkFrame<3, 4>);
        ps2xRegisterHostHook("km_fps60_think_v0_v1", &thinkFrame<2, 3>);
        ps2xRegisterHostHook("km_fps60_think_v0_a0", &thinkFrame<2, 4>);
        ps2xRegisterHostHook("km_fps60_rand_object_begin", &randObjectBegin);
        ps2xRegisterHostHook("km_fps60_rand_object_end", &randObjectEnd);
        installRandState();
        installClothState();
        installOwnDividerState();
        installGeneTrailState();
        // The body push on the 30 FPS grid (bodyPush): a replacement, so it follows the F2 60 FPS switch.
        if (!runtime.hasFunction(0x1348E8u) || !(g_origChkHit = runtime.lookupFunction(0x1348E8u)) ||
            !FunctionHooks::instance().replace(0x1348E8u, "cCollisionSolidManage_ChkHit (60 FPS body push)", &bodyPush,
                                               ReplacementStatus::Native, "60 FPS: one body push per 30 FPS frame"))
        {
            g_origChkHit = nullptr;
            KM_WARN(Game, "fps60: cCollisionSolidManage_ChkHit is not hookable");
        }
        // The custom ID UI animator and the ring's round end on the 30 FPS grid (customIdMain, ringResult).
        if (!runtime.hasFunction(0x2D5DE0u) || !(g_origCustomIdMain = runtime.lookupFunction(0x2D5DE0u)) ||
            !FunctionHooks::instance().replace(0x2D5DE0u, "CustomIDWork_Main (60 FPS UI animations)", &customIdMain,
                                               ReplacementStatus::Native, "60 FPS: one animation step per 30 FPS frame"))
        {
            g_origCustomIdMain = nullptr;
            KM_WARN(Game, "fps60: CustomIDWork_Main is not hookable");
        }
        if (!runtime.hasFunction(0x2B6A40u) || !(g_origMoveBust = runtime.lookupFunction(0x2B6A40u)) ||
            !FunctionHooks::instance().replace(0x2B6A40u, "cObjSimple_MoveBust (60 FPS bust jiggle)", &moveBust,
                                               ReplacementStatus::Native, "60 FPS: one jiggle step per 30 FPS frame"))
        {
            g_origMoveBust = nullptr;
            KM_WARN(Game, "fps60: cObjSimple_MoveBust is not hookable");
        }
        game::enemies::installEnemySteps(runtime);
        if (!runtime.hasFunction(0x1EF180u) || !(g_origRingResult = runtime.lookupFunction(0x1EF180u)) ||
            !FunctionHooks::instance().replace(0x1EF180u, "ColiseumBattle_StepResult (60 FPS round end)", &ringResult,
                                               ReplacementStatus::Native, "60 FPS: the round end's steps per 30 FPS frame"))
        {
            g_origRingResult = nullptr;
            KM_WARN(Game, "fps60: ColiseumBattle_StepResult is not hookable");
        }
        // Half-frame poses on the arc between whole frames (motionPoseSmooth). Chains with game_options' wrapper of the
        // same function (the roulette's replayed opening), whichever installs first.
        if (!runtime.hasFunction(kMotionPose) || !(g_origMotionPose = runtime.lookupFunction(kMotionPose)) ||
            !FunctionHooks::instance().replace(kMotionPose, "motion pose (60 FPS half frames)", &motionPoseSmooth,
                                               ReplacementStatus::Native, "60 FPS: half-frame poses on the whole frames' arc"))
        {
            g_origMotionPose = nullptr;
            KM_WARN(Game, "fps60: func_00158328 (motion pose) is not hookable");
        }
        game::rate::installSaveState(runtime.memory().getRDRAM());
        ps2x::savestate::onLoaded([rdram = runtime.memory().getRDRAM()] {
            game::rate::afterLoad(rdram);
            rateChange(rdram, ram8(rdram, kFrameDivider), g_fps60 ? 1u : 2u);
        });
        ps2xSetPatchFlag("frame_hook", true); // always: it also counts game frames for the F3 overlay
        ps2xSetPatchFlag("fps60", g_fps60);
        {
            const char *timer = std::getenv("KAMITE_ROULETTE_TIMER");
            const std::string value = timer ? timer : "";
            const bool slow = value == "double" || value == "Double" || value == "2";
            g_rouletteSlow.store(slow);
            applyRoulettePeriod();
            KM_INFO(Game, "roulette timer: " << (slow ? "double" : "normal") << " (one count every " << g_roulettePeriod.load() << " frames)");
        }
        KM_INFO(Game, "frame rate: " << (g_fps60 ? "60 FPS mode (Fps60=1)" : "30 FPS, as on the PS2") << "; L3 dash: "
                                     << (g_l3Dash.load() ? "on" : "off"));
    }

    bool fps60()
    {
        return g_fps60Shown.load(std::memory_order_relaxed);
    }

    cloth_pace::Pace cloth_pace::current()
    {
        static const uint32_t fps60 = ps2xPatchFlagMask("fps60");
        return {(g_ps2xPatchFlags.load(std::memory_order_relaxed) & fps60) != 0u, g_clothDisplay, g_clothFraction};
    }

    void requestFps60(bool on)
    {
        g_fps60Request.store(on ? 1 : 0, std::memory_order_relaxed);
    }

    bool l3Dash()
    {
        return g_l3Dash.load(std::memory_order_relaxed);
    }

    void setL3Dash(bool on)
    {
        g_l3Dash.store(on, std::memory_order_relaxed);
    }

    bool rouletteUp()
    {
        return g_rouletteSeen != 0u && g_gameFrame - g_rouletteSeen <= 2u;
    }

    bool rouletteTimerDouble()
    {
        return g_rouletteSlow.load(std::memory_order_relaxed);
    }

    void setRouletteTimerDouble(bool on)
    {
        g_rouletteSlow.store(on, std::memory_order_relaxed);
        g_rouletteRequest.store(1, std::memory_order_relaxed);
    }

    void setRouletteRatchet(bool on)
    {
        g_rouletteRatchet.store(on, std::memory_order_relaxed);
    }

    void setRouletteInvert(bool on)
    {
        g_rouletteInvert.store(on, std::memory_order_relaxed);
    }
}
