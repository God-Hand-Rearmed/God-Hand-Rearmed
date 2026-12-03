// Playable Olivia at run time (see olivia_player.h).
#include "kamite/olivia_player.h"
#include "kamite/body_detail.h"
#include "kamite/disc_files.h"
#include "kamite/file_layer.h"
#include "kamite/function_hooks.h"
#include "kamite/game_layout.h"
#include "kamite/log.h"
#include "kamite/mot_sample.h"
#include "kamite/olivia_player_build.h"
#include "kamite/olivia_voice.h"
#include "kamite/taunt_voice.h"
#include "kamite/paths.h"
#include "runtime/ee_scheduler.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>

namespace kamite::olivia_player
{
    namespace
    {
        std::atomic<bool> g_active{false};
        std::atomic<float> g_ratio{1.0f};

        // Gene's body files (func_0030D8E0: 0x100 + his costume) and coat files (the table at 0x450590).
        constexpr const char *kBodies[] = {"pl/pl00.dat", "pl/pl02.dat", "pl/pl05.dat", "pl/pl07.dat", "pl/pl09.dat",
                                           "pl/pl0e.dat", "pl/pl0f.dat", "pl/pl10.dat", "pl/pl11.dat"};
        constexpr const char *kCoats[] = {"pl/pl01.dat", "pl/pl06.dat", "pl/pl08.dat", "pl/pl0a.dat", "pl/pl12.dat"};

        // K's picks (Nov 19): the skin's warmth toward cutscene Olivia's (0..1: medium; all the way also reddens her eyes,
        // which share the face sheet's palette), a spread palm made from her open hand for Gene's 02; for 03 an L made
        // from it (K, Nov 30: her taunts; was her fist).
        constexpr float kSkin = 0.65f;
        constexpr int kHand2 = 2, kHand3 = 2;
        // Her taunts (K, Nov 30; tools/models/olivia_taunt.py): in place of Gene's pl00 139 and 551.
        constexpr const char *kTaunts[2] = {"threatening", "loser"};
        // Women's loops off the disc in Gene's pl00 slots (K, Dec 1; claude/olivia-locomotion.md; the slot's SEQ after
        // it). Each source MOT is checked by its FNV-1a (offset to the next entry): another disc keeps his. Ground speed =
        // the root travel x his pace (walk / run 1.3, run 1.6 unleashed or after a dash, back-pedal 1.5) x a rate; with
        // `match` the rate that moves her as Gene's pl00 `match` moves on her (his speeds at her height, K's pick; he
        // never slows down when hurt, so neither does she).
        constexpr size_t kAppend = Inputs::Loop::kAppend;
        struct LoopPick
        {
            size_t slot;
            const char *file;
            uint32_t entry, hash;
            int match;
        };
        constexpr LoopPick kLoops[] = {
            {9, "em/em00.dat", 1065, 0x76CF65C9u, -1},   // idle: the women's (also on the Techniques screen)
            {167, "em/em52.dat", 2362, 0x4520AB56u, -1}, // idle at a full Tension gauge: Shannon's
        };
        // Her own motions (resources/olivia, tools/models/olivia_taunt.py; K's clips and picks, Dec 1), in Gene's slots or
        // added after his entries (picked by motionStart below), with `match` as above (`rate` x the matched one).
        enum class Role
        {
            None,
            GaugeWalk,
            GaugeBack,
            HurtWalk,
            HurtRun,
            HurtBack,
            HurtBackWalk,
            HurtIdle,
            Fidget,
            GaugeFidget,
            UnleashedFidget,
            HurtFidget,
            Taunt3,
        };
        struct OwnPick
        {
            size_t slot;
            const char *name;
            Role role;
            int match;
            float rate;
        };
        constexpr OwnPick kOwn[] = {
            {21, "walk", Role::None, 21, 1.0f},
            {25, "run", Role::None, 25, 1.0f},
            {428, "sprint", Role::None, 25, 1.0f}, // after a dash and every run unleashed (pace 1.6), in the red too
            {23, "back", Role::None, 23, 1.0f},    // her walk backwards, at Gene's one speed (K: no walk / run split)
            {kAppend, "gauge_walk", Role::GaugeWalk, 21, 1.0f},
            {kAppend, "gauge_back", Role::GaugeBack, 23, 1.0f}, // her gauge walk backwards
            {kAppend, "hurt_walk", Role::HurtWalk, 21, 1.0f},
            {kAppend, "hurt_run", Role::HurtRun, 25, 1.0f},
            {kAppend, "hurt_back", Role::HurtBack, 23, 1.0f},
            {kAppend, "hurt_back_walk", Role::HurtBackWalk, 23, 0.5f}, // K: half the back-pedal at a small push
            {kAppend, "injured_idle", Role::HurtIdle, -1, 1.0f},
            {173, "look_around", Role::Fidget, -1, 1.0f},
            {kAppend, "fidget_angry", Role::Fidget, -1, 1.0f},
            {kAppend, "fidget_thinking", Role::Fidget, -1, 1.0f},
            {kAppend, "fidget_excited", Role::Fidget, -1, 1.0f}, // K, Dec 2: back to the normal idle's fidgets
            {kAppend, "gauge_fidget_dance", Role::GaugeFidget, -1, 1.0f},
            {kAppend, "gauge_fidget_jumps", Role::GaugeFidget, -1, 1.0f}, // K's Cross Jumps, the whole clip twice, an
            // added blend in from her idle and out into it (K, Dec 2: no frame of the clip cut)
            {169, "unleashed_idle", Role::None, -1, 1.0f}, // idle unleashed: K's Cross Jumps Rotation, the whole clip as
            // a loop (K, Dec 2; its last frame is its first, so the game's own wrap is seamless)
            {kAppend, "injured_fidget", Role::HurtFidget, -1, 1.0f},
            {kAppend, "crazy_gesture", Role::Taunt3, -1, 1.0f},
            // Her techniques (K's picks, Dec 2) in Gene's slots, each on his clock: his frame count, his root (as the build
            // makes it for her) and his SEQs (his entry + 1 is the file next to hers, + 2 / + 3 stay his), so the hit
            // windows, cancels, speed windows and sounds land where his do; she starts from and settles into her idle.
            {483, "atk_rocket_uppercut", Role::None, -1, 1.0f},
            {177, "atk_backfist_strike", Role::None, -1, 1.0f},
            {282, "atk_pimp_hand", Role::None, -1, 1.0f}, // Pimp Hand / Pimp Smack / Godly Smack
            {200, "atk_high_kick", Role::None, -1, 1.0f},
            {471, "atk_heel_drop_b", Role::None, -1, 1.0f}, // K's disc pick (Dec 3), her own steps; the earlier atk_heel_drop kept in resources
            {336, "atk_reverse_sweep", Role::None, -1, 1.0f},
            {267, "atk_left_roundhouse", Role::None, -1, 1.0f},
            {360, "atk_hand_plant_kick", Role::None, -1, 1.0f},
            {75, "atk_low_kick", Role::None, -1, 1.0f}, // Low Kick / Godly Low Kick
            {394, "atk_reverse_hell_kick", Role::None, -1, 1.0f},
            {332, "atk_somersault", Role::None, -1, 1.0f},
            {40, "atk_haymaker", Role::None, -1, 1.0f},   // Haymaker / Haymaker of God
            {49, "atk_la_bomba", Role::None, -1, 1.0f},   // La Bomba (a roulette move: its SEQ 50; 51 stays his)
            {189, "atk_high_side_kick", Role::None, -1, 1.0f},
            {204, "atk_knee_strike", Role::None, -1, 1.0f},
            // K's disc picks (Dec 3; tools/models/disc_pick.py): motions from the disc in his evades, two hit reactions and two
            // contextual moves, his SEQs on their clocks (his parts camera; resources/olivia/<name>.2 / .3.seq: his
            // glowing / unleashed SEQs where her frame count is her own).
            {13, "evade_left", Role::None, -1, 1.0f},  // his 16 frames, her own (longer) sidestep
            {15, "evade_right", Role::None, -1, 1.0f},
            {19, "evade_back", Role::None, -1, 1.0f},  // his 22 frames: her take-off and landing on his (his dust at 13), then into her idle on her back foot
            {113, "move_113", Role::None, -1, 1.0f},   // her own 52 frames (his 59), hit at 23 (his 16); his camera on her clock
            {326, "move_326", Role::None, -1, 1.0f},   // her own motion (her x1.3 in its 50 frames; his 43) and her hit window 14-24
            {398, "atk_double_snap_kick", Role::None, -1, 1.0f}, // mirrored to his legs, his root
            {259, "atk_triple_side_kick", Role::None, -1, 1.0f}, // her own steps
            {81, "hit_81", Role::None, -1, 1.0f},      // her own 78 frames (his 74), her own knockback
            {92, "hit_92", Role::None, -1, 1.0f},      // his 41 frames
            {63, "move_63", Role::None, -1, 1.0f},     // her own 51 frames (his 42), hit at 16 (his 12)
            {193, "move_193", Role::None, -1, 1.0f},   // his 37 frames, hit at his 15, mirrored to his hand
        };
        // The entries her motions got (0: not made); fidget lists: 0 normal, 1 full gauge, 2 critical health, 3 unleashed.
        struct Her
        {
            uint32_t gaugeWalk = 0u, gaugeBack = 0u, hurtWalk = 0u, hurtRun = 0u, hurtBack = 0u, hurtBackWalk = 0u, hurtIdle = 0u,
                     taunt3 = 0u;
            std::vector<uint32_t> fidgets[4];
            bool any = false; // a loop or fidget that the hooks pick
        };
        Her g_her;

        uint32_t fnv(const std::vector<uint8_t> &bytes)
        {
            uint32_t h = 0x811C9DC5u;
            for (const uint8_t b : bytes)
                h = (h ^ b) * 0x01000193u;
            return h;
        }

        // Entry `index` of a .dat on the disc and the one after it (a MOT and its SEQ), each from its offset to the next
        // entry's; only the table and the two entries are read.
        bool readPair(const char *path, uint32_t index, std::vector<uint8_t> &first, std::vector<uint8_t> &second)
        {
            const auto file = disc_files::find(path);
            std::vector<uint8_t> head;
            if (!file || !disc_files::readRange(*file, 0u, 4u, head))
                return false;
            uint32_t count;
            std::memcpy(&count, head.data(), 4);
            if (count == 0u || count > 0x10000u || index + 1u >= count || !disc_files::readRange(*file, 4u, 4u * count, head))
                return false;
            std::vector<uint32_t> ends{file->size};
            for (uint32_t i = 0; i < count; ++i)
            {
                uint32_t o;
                std::memcpy(&o, head.data() + 4u * i, 4);
                if (o)
                    ends.push_back(o);
            }
            std::sort(ends.begin(), ends.end());
            const auto entry = [&](uint32_t i, std::vector<uint8_t> &out) {
                uint32_t o;
                std::memcpy(&o, head.data() + 4u * i, 4);
                const auto end = std::upper_bound(ends.begin(), ends.end(), o);
                return o != 0u && end != ends.end() && disc_files::readRange(*file, o, *end - o, out);
            };
            return entry(index, first) && entry(index + 1u, second);
        }

        bool readFile(const std::filesystem::path &path, std::vector<uint8_t> &out)
        {
            std::ifstream f(path, std::ios::binary);
            out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            return !out.empty();
        }

        std::string lower(const char *s)
        {
            std::string out = s ? s : "";
            for (char &c : out)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }

        bool readDisc(const char *path, std::vector<uint8_t> &out)
        {
            const auto file = disc_files::find(path);
            return file && disc_files::read(*file, out) && !out.empty();
        }

        // Gene's coat (the player's +0x68C, pl01 ...): every mesh node hidden each time it is packed for drawing. Her
        // coat files are empty already, but a coat built from Gene's file stays (K, Nov 19: the dress run showed his coat
        // after a save state and a memory card load), so it is hidden where it is drawn too.
        constexpr uint32_t kGetMeshPtr = 0x0014B6F8u, kTransCallSite = 0x0014A4C0u, kCoat = 0x68Cu;
        constexpr uint32_t kMeshHead = 0x25Cu, kNodeNext = 0x404u, kNodeFlags = 0x380u;
        uint32_t rd32(const uint8_t *rdram, uint32_t a)
        {
            uint32_t v;
            std::memcpy(&v, rdram + (a & (PS2_RAM_MASK & ~3u)), 4);
            return v;
        }
        bool inRam(uint32_t a, uint32_t size)
        {
            a &= PS2_RAM_MASK;
            return a >= 0x100000u && size <= PS2_RDRAM_SIZE - a;
        }
        void hideCoatNodes(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 31) != kTransCallSite)
                return;
            const uint32_t player = rd32(rdram, game::GameWork::address(game::GameWork::kPlayerObj));
            if (!inRam(player, kCoat + 4u))
                return;
            const uint32_t coat = rd32(rdram, player + kCoat);
            if (coat == 0u || GPR_U32(ctx, 4) != coat || !inRam(coat, 0x2E4u))
                return;
            uint32_t node = rd32(rdram, coat + kMeshHead);
            for (int i = 0; i < 64 && inRam(node, 0x418u); ++i)
            {
                uint32_t flags = rd32(rdram, node + kNodeFlags);
                flags |= 1u;
                std::memcpy(rdram + ((node + kNodeFlags) & PS2_RAM_MASK), &flags, 4);
                node = rd32(rdram, node + kNodeNext);
            }
        }

        // lwc1 $f1,0x404($s1) where the camera adds its look height to Gene's feet (func_00139FF8 0x13A3E4,
        // func_0013AD90 0x13B25C; s1 = cPlCamera): her ratio times it.
        void lookHeight(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            float v;
            std::memcpy(&v, rdram + ((GPR_U32(ctx, 17) + 0x404u) & PS2_RAM_MASK), 4);
            ctx->f[1] = v * g_ratio.load(std::memory_order_relaxed);
        }

        // ---- Which of her motions plays (K, Dec 1). Gene's idle / walk / run / back-pedal start their loops through
        // func_002A8578 (a0 the object, a1 / a2 the MOT / SEQ, a3 the blend, f12 the start frame); his never look at
        // health, and his walk / back-pedal not at the gauge, so:
        // - motionStart (its entry) swaps the loop the game asks for for hers in the state: critical health = the HUD's
        //   red corners (cCockPlBar's trans 0x143420..0x143458: cCoreSave_getVital / getVitalMax < 0.2f; the save
        //   *(0x569B70), vital +0x84, max +0x80, 100 each without it); the gauge = cHeatSys 0x5CB000 (full: +4 >= +0xC,
        //   GetHeatLv 0x2A9BC0; unleashed: its byte +0x10). K's priority: unleashed > critical health > full gauge (her
        //   gauge walk / back-pedal unleashed even in the red, the hurt ones in the red, the gauge ones at a full gauge);
        //   the run has no gauge one, so only the red swaps it (not while unleashed); the sprint has no hurt one yet
        //   (K: her sprint in the red for now). Her back-pedals outside the red are one speed at any push, as Gene's
        //   (K); in the red, her back-walk at a small push, the back-run at a full one: the stick's +0x60C under
        //   10000.0f, the game's own walk / run line (the walk 0x10C550, the run 0x10C8B4, the chooser 0x1243CC);
        // - her fidgets: when the idle's step 0 starts one for the player (+0x2F7 == 2 at its call, ra 0x10C0E4; the game
        //   rolls when, as for Gene: 1 in 2 on entering the idle, two loops without after one, then 1 in 4 a loop end;
        //   ELF 0x10BE9C..0x10C030, 0x10C1D0..0x10C234), one of the state's list at random (ours; the game's rolls are its
        //   own), not the last one again. Gene's slot doesn't matter (at a full gauge his 169 / 171 / 11, unleashed 11 /
        //   171), so 169 is the unleashed idle only;
        // - stateFlip (the idle / walk / run / back-pedal phases' entry) restarts the loop through func_002A8578 when the
        //   state changes mid-loop (a health pickup, damage without a hit state, the gauge, the stick), not by the phase's
        //   step 0 (the run's also clears the locked target +0x640, func_00124E58);
        // - every switch between her walks and runs, and between her back-pedals, starts the new loop where her stride
        //   is in the old one (K, Dec 1; Gene's stay the game's: frame 0), still with the game's blend.
        constexpr uint32_t kIdlePhase = 0x0010BE18u, kWalkPhase = 0x0010C300u, kRunPhase = 0x0010C5A8u, kBackPhase = 0x0010C930u,
                           kIdleCall = 0x0010C0E4u, kStep = 0x2F6u, kSub = 0x2F7u, kStick = 0x60Cu, kHeat = 0x005CB000u;
        constexpr uint32_t kMotionStart = 0x002A8578u, kSave = 0x00569B70u, kVital = 0x84u, kVitalMax = 0x80u;
        constexpr uint32_t kPack = 0x304u, kMotion = 0x428u, kClock = 0x430u, kFidgetBlend = 20u;
        constexpr float kRedCorners = 0.2f, kRunStick = 10000.0f;
        bool critical(const uint8_t *rdram)
        {
            const uint32_t save = rd32(rdram, kSave);
            if (save == 0u || !inRam(save, kVital + 4u))
                return false;
            const int32_t vital = static_cast<int32_t>(rd32(rdram, save + kVital)), max = static_cast<int32_t>(rd32(rdram, save + kVitalMax));
            return max != 0 && static_cast<float>(vital) / static_cast<float>(max) < kRedCorners;
        }
        struct State
        {
            bool unleashed = false, full = false, red = false, small = false;
        };
        State stateOf(const uint8_t *rdram, uint32_t player)
        {
            State s;
            float gauge, full, stick;
            std::memcpy(&gauge, rdram + kHeat + 4u, 4);
            std::memcpy(&full, rdram + kHeat + 0xCu, 4);
            std::memcpy(&stick, rdram + ((player + kStick) & PS2_RAM_MASK), 4);
            s.unleashed = rdram[kHeat + 0x10u] != 0u;
            s.full = !(gauge < full);
            s.red = critical(rdram);
            s.small = stick < kRunStick;
            return s;
        }
        // The state's fidget list: 0 normal, 1 full gauge, 2 critical health (only from the normal idle), 3 unleashed.
        const std::vector<uint32_t> &fidgetsFor(const State &s)
        {
            return g_her.fidgets[s.unleashed ? 3 : s.full ? 1 : s.red ? 2 : 0];
        }
        // At the idle's step 0 (a0 = the player): where the state has none of hers, no fidget (+0x2F7 = 1: the state's
        // base idle; Gene's would play). A weapon or a carried object still picks its own (it sets 3 after).
        void fidgetRule(uint8_t *rdram, uint32_t player)
        {
            if (rdram[(player + kStep) & PS2_RAM_MASK] == 0u && fidgetsFor(stateOf(rdram, player)).empty())
                rdram[(player + kSub) & PS2_RAM_MASK] = 1u;
        }

        uint32_t playerObj(const uint8_t *rdram) { return rd32(rdram, game::GameWork::address(game::GameWork::kPlayerObj)); }
        // Entry i of the player's motion pack (+0x304: u32 count, u32 offsets); 0 if it isn't there.
        uint32_t packEntry(const uint8_t *rdram, uint32_t pack, uint32_t i)
        {
            if (i == 0u || !inRam(pack, 8u) || i >= rd32(rdram, pack) || !inRam(pack + 4u + 4u * i, 4u))
                return 0u;
            const uint32_t o = rd32(rdram, pack + 4u + 4u * i);
            return o ? pack + o : 0u;
        }
        enum class Kind
        {
            None,
            Idle,      // Gene's 9 or her hurt idle: swapped by health
            StateIdle, // 167 / 169: the gauge's idles, kept
            Walk,
            Run,
            Sprint,
            Back,
            Fidget,
        };
        struct Slot
        {
            uint32_t entry = 0u;
            Kind kind = Kind::None;
        };
        // Which of her swappable motions `motion` is.
        Slot slotOf(const uint8_t *rdram, uint32_t pack, uint32_t motion)
        {
            if (motion == 0u)
                return {};
            const std::pair<uint32_t, Kind> fixed[] = {{9u, Kind::Idle},
                                                       {167u, Kind::StateIdle},
                                                       {169u, Kind::StateIdle},
                                                       {21u, Kind::Walk},
                                                       {25u, Kind::Run},
                                                       {428u, Kind::Sprint},
                                                       {23u, Kind::Back},
                                                       {g_her.hurtIdle, Kind::Idle},
                                                       {g_her.gaugeWalk, Kind::Walk},
                                                       {g_her.gaugeBack, Kind::Back},
                                                       {g_her.hurtWalk, Kind::Walk},
                                                       {g_her.hurtRun, Kind::Run},
                                                       {g_her.hurtBack, Kind::Back},
                                                       {g_her.hurtBackWalk, Kind::Back}};
            for (const auto &[e, k] : fixed)
                if (e && packEntry(rdram, pack, e) == motion)
                    return {e, k};
            for (const auto &list : g_her.fidgets)
                for (const uint32_t e : list)
                    if (packEntry(rdram, pack, e) == motion)
                        return {e, Kind::Fidget};
            return {};
        }
        // Her entry for a kind in the state (Gene's slot where she has none). Fidgets are picked apart.
        uint32_t entryFor(const Slot &from, const State &s)
        {
            const bool red = s.red && !s.unleashed;
            const auto or_ = [](uint32_t e, uint32_t gene) { return e ? e : gene; };
            switch (from.kind)
            {
            case Kind::Idle:
                return red ? or_(g_her.hurtIdle, 9u) : 9u;
            case Kind::Walk:
                if (s.unleashed || (!red && s.full))
                    return or_(g_her.gaugeWalk, 21u);
                return red ? or_(g_her.hurtWalk, 21u) : 21u;
            case Kind::Run:
                return red ? or_(g_her.hurtRun, 25u) : 25u;
            case Kind::Back:
                if (!red)
                    return s.unleashed || s.full ? or_(g_her.gaugeBack, 23u) : 23u;
                return s.small && g_her.hurtBackWalk ? g_her.hurtBackWalk : or_(g_her.hurtBack, 23u);
            default:
                return from.entry;
            }
        }
        // Strides carry over within a family: forward (walk / run / sprint) or back.
        int family(Kind k) { return k == Kind::Walk || k == Kind::Run || k == Kind::Sprint ? 1 : k == Kind::Back ? 2 : 0; }

        // The start motionStart put a walk / run at, for rootBase (below).
        struct RootBase
        {
            uint32_t obj = 0u, motion = 0u;
            float start = 0.0f;
        };
        RootBase g_rootBase;

        // A loop's gait: where foot targets 20 / 24 land (quarter frames; a target near its lowest after it rose: 2 / 5
        // cm, or 30 / 40% of its range for a shuffle that lifts less), alternating; the stride's phase is 0 at a 20
        // touchdown, 0.5 at a 24 one, linear between.
        struct Gait
        {
            uint32_t motion = 0u, frames = 0u;
            float loop = 0.0f;
            std::vector<std::pair<float, int>> marks; // (frame, foot 0 = 20 / 1 = 24), by frame
            bool ok = false;
        };
        Gait g_gaits[12];
        size_t g_nextGait = 0;
        const Gait &gaitOf(const uint8_t *rdram, uint32_t motion)
        {
            const uint8_t *m = rdram + (motion & PS2_RAM_MASK);
            const size_t size = PS2_RDRAM_SIZE - (motion & PS2_RAM_MASK);
            const uint32_t frames = mot_sample::valid(m, size) ? mot_sample::frames(m) : 0u;
            for (const Gait &g : g_gaits)
                if (g.motion == motion && g.frames == frames)
                    return g;
            Gait &g = g_gaits[g_nextGait++ % std::size(g_gaits)];
            g = Gait{};
            g.motion = motion;
            g.frames = frames;
            if (frames < 3u)
                return g;
            g.loop = static_cast<float>(frames - 1u);
            const int n = static_cast<int>(4u * (frames - 1u));
            for (int foot = 0; foot < 2; ++foot)
            {
                std::vector<float> y(static_cast<size_t>(n));
                for (int k = 0; k < n; ++k)
                    if (!mot_sample::sample(m, size, foot ? 24u : 20u, 1u, static_cast<float>(k) / 4.0f, y[static_cast<size_t>(k)]))
                        return g;
                const float lo = *std::min_element(y.begin(), y.end()), range = *std::max_element(y.begin(), y.end()) - lo;
                const float rise = std::min(0.05f, 0.4f * range), near = std::min(0.02f, 0.3f * range);
                bool up = false;
                for (int k = 0; k < 2 * n; ++k) // the first lap only sets `up`
                {
                    const float v = y[static_cast<size_t>(k % n)];
                    if (v > lo + rise)
                        up = true;
                    else if (up && v < lo + near)
                    {
                        up = false;
                        if (k >= n)
                            g.marks.emplace_back(static_cast<float>(k - n) / 4.0f, foot);
                    }
                }
            }
            std::sort(g.marks.begin(), g.marks.end());
            g.ok = g.marks.size() >= 2u && g.marks.size() % 2u == 0u;
            for (size_t i = 0; g.ok && i < g.marks.size(); ++i)
                g.ok = g.marks[i].second != g.marks[(i + 1) % g.marks.size()].second;
            return g;
        }
        // The stride's phase (0..1) at frame t.
        float phaseAt(const Gait &g, float t)
        {
            const size_t n = g.marks.size();
            size_t i = n - 1;
            for (size_t k = 0; k < n; ++k)
                if (g.marks[k].first <= t)
                    i = k;
            const float t0 = g.marks[i].first;
            float t1 = g.marks[(i + 1) % n].first, at = t;
            if (i + 1 == n)
                t1 += g.loop;
            if (at < t0)
                at += g.loop;
            const float u = t1 > t0 ? (at - t0) / (t1 - t0) : 0.0f;
            return std::fmod(0.5f * static_cast<float>(g.marks[i].second) + 0.5f * u, 1.0f);
        }
        // The first frame of the loop at that phase.
        float frameAt(const Gait &g, float phase)
        {
            const size_t n = g.marks.size();
            for (size_t i = 0; i < n; ++i)
            {
                const float q = 0.5f * static_cast<float>(g.marks[i].second);
                if (phase < q || phase >= q + 0.5f)
                    continue;
                const float t0 = g.marks[i].first, t1 = g.marks[(i + 1) % n].first + (i + 1 == n ? g.loop : 0.0f);
                return std::fmod(t0 + (phase - q) / 0.5f * (t1 - t0), g.loop);
            }
            return 0.0f;
        }

        // One of the list at random (our own numbers), not `last` again when there's another.
        std::minstd_rand &rng()
        {
            static std::minstd_rand r(static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
            return r;
        }
        uint32_t g_lastFidget = 0u;
        uint32_t pickFidget(const std::vector<uint32_t> &list)
        {
            if (list.empty())
                return 0u;
            uint32_t e = list[rng()() % list.size()];
            for (int tries = 0; list.size() > 1u && e == g_lastFidget && tries < 8; ++tries)
                e = list[rng()() % list.size()];
            if (e == g_lastFidget && list.size() > 1u)
                e = list[(std::find(list.begin(), list.end(), e) - list.begin() + 1) % list.size()];
            g_lastFidget = e;
            return e;
        }

        void motionStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            if (obj == 0u || obj != playerObj(rdram) || !inRam(obj, kClock + 4u))
                return;
            const uint32_t pack = rd32(rdram, obj + kPack);
            // Her third taunt (K, Dec 1): the game picks Gene's 139 or 551 (irand & 1, mode 0 phase 10 0x114498); one time
            // in three hers instead, so each is 1 in 3 (our own numbers: the game's sequence stays its own).
            if (g_her.taunt3 && (GPR_U32(ctx, 5) == packEntry(rdram, pack, 139u) || GPR_U32(ctx, 5) == packEntry(rdram, pack, 551u)))
            {
                const uint32_t m = packEntry(rdram, pack, g_her.taunt3), q = packEntry(rdram, pack, g_her.taunt3 + 1u);
                if (m && q && rng()() % 3u == 0u)
                {
                    SET_GPR_U32(ctx, 5, m);
                    SET_GPR_U32(ctx, 6, q);
                }
                return;
            }
            const State st = stateOf(rdram, obj);
            const Slot playing = slotOf(rdram, pack, rd32(rdram, obj + kMotion));
            // A fidget the idle starts: one of the state's, blended in over 20 frames (K, Dec 1; the game's 10 elsewhere).
            if (GPR_U32(ctx, 31) == kIdleCall && rdram[(obj + kSub) & PS2_RAM_MASK] == 2u)
            {
                const uint32_t e = pickFidget(fidgetsFor(st));
                const uint32_t m = packEntry(rdram, pack, e), q = packEntry(rdram, pack, e + 1u);
                if (m && q)
                {
                    SET_GPR_U32(ctx, 5, m);
                    SET_GPR_U32(ctx, 6, q);
                    SET_GPR_U32(ctx, 7, kFidgetBlend);
                }
                return;
            }
            const Slot from = slotOf(rdram, pack, GPR_U32(ctx, 5));
            if (from.kind == Kind::None || from.kind == Kind::Fidget)
                return;
            if ((from.kind == Kind::Idle || from.kind == Kind::StateIdle) && playing.kind == Kind::Fidget)
                SET_GPR_U32(ctx, 7, kFidgetBlend); // and out of one
            const uint32_t want = entryFor(from, st);
            uint32_t mot = GPR_U32(ctx, 5);
            if (want != from.entry)
            {
                const uint32_t m = packEntry(rdram, pack, want), q = packEntry(rdram, pack, want + 1u);
                if (!m || !q)
                    return;
                SET_GPR_U32(ctx, 5, m);
                SET_GPR_U32(ctx, 6, q);
                mot = m;
            }
            // From one of her walks / runs into another (or back-pedal into back-pedal): where her stride is.
            const uint32_t now = rd32(rdram, obj + kMotion);
            if (family(from.kind) == 0 || family(from.kind) != family(playing.kind) || now == mot || ctx->f[12] != 0.0f)
                return;
            const Gait &a = gaitOf(rdram, now);
            if (!a.ok)
                return;
            float clock;
            std::memcpy(&clock, rdram + ((obj + kClock) & PS2_RAM_MASK), 4);
            const float phase = phaseAt(a, std::fmod(std::max(clock, 0.0f), a.loop));
            const Gait &b = gaitOf(rdram, mot);
            if (!b.ok)
                return;
            ctx->f[12] = frameAt(b, phase);
            g_rootBase = {obj, mot, ctx->f[12]};
        }

        // A loop started mid-way moves its root delta's base with it (K, Dec 1: she teleported forward at walk <-> run;
        // the lesson of Strafing Tiger's 42b74d3): moveMotion's delta is the pose's root +0x310 less the last one
        // +0x320, which setMotionInfo zeroes, so the first step went from frame 0 to the start in one frame. At
        // moveMotion's entry (0x157C18, a0 the object), while the motion is still the one started and its clock still at
        // the start: +0x320 = the root there (x negated in a mirrored motion, +0x434 bit 1).
        constexpr uint32_t kMoveMotion = 0x00157C18u, kRootLast = 0x320u, kMotionFlags = 0x434u;

        // ---------- her taunt lines (K, Dec 2): taunt_voice plays them; the state as her loops pick theirs (K's priority):
        // unleashed = tension, else critical health = hurt, else a full gauge = tension.
        int voiceState(const uint8_t *rdram, uint32_t player)
        {
            const State s = stateOf(rdram, player);
            return s.unleashed ? olivia_voice::Tension : s.red ? olivia_voice::Hurt : s.full ? olivia_voice::Tension : olivia_voice::Normal;
        }

        // Her unleashed idle (slot 169, K's Cross Jumps Rotation) loops on without a restart (K, Dec 2: looping
        // cleanly): at a loop's end the idle rolls for a fidget (1 in 4 once its count +0x15B4 is spent, ELF
        // 0x10C1D0..0x10C228) and, with none of hers unleashed, its step 0 started the base again (func_002A8578: a
        // 10-frame blend from wherever she was to frame 0). While it plays unleashed, the count stays 2.
        constexpr uint32_t kUnleashedIdle = 169u, kFidgetCount = 0x15B4u;
        void unleashedHold(uint8_t *rdram, uint32_t player)
        {
            if (rdram[(player + kStep) & PS2_RAM_MASK] == 0u || !inRam(player, kFidgetCount + 4u))
                return;
            const State st = stateOf(rdram, player);
            if (!st.unleashed || !fidgetsFor(st).empty())
                return;
            const uint32_t motion = rd32(rdram, player + kMotion);
            if (motion == 0u || motion != packEntry(rdram, rd32(rdram, player + kPack), kUnleashedIdle))
                return;
            const uint32_t two = 2u;
            std::memcpy(rdram + ((player + kFidgetCount) & PS2_RAM_MASK), &two, 4);
        }

        void rootBase(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const RootBase r = g_rootBase;
            if (r.obj == 0u || GPR_U32(ctx, 4) != r.obj)
                return;
            g_rootBase = {};
            float clock;
            std::memcpy(&clock, rdram + ((r.obj + kClock) & PS2_RAM_MASK), 4);
            if (rd32(rdram, r.obj + kMotion) != r.motion || clock != r.start)
                return;
            uint16_t flags = 0;
            std::memcpy(&flags, rdram + ((r.obj + kMotionFlags) & PS2_RAM_MASK), 2);
            const uint8_t *m = rdram + (r.motion & PS2_RAM_MASK);
            const size_t size = PS2_RDRAM_SIZE - (r.motion & PS2_RAM_MASK);
            for (uint32_t c = 0; c < 3u; ++c)
            {
                float v = 0.0f;
                mot_sample::sample(m, size, 255u, c, r.start, v);
                if (c == 0u && ((flags >> 1) & 1u))
                    v = -v;
                std::memcpy(rdram + ((r.obj + kRootLast + 4u * c) & PS2_RAM_MASK), &v, 4);
            }
        }

        // func_002A8578 run on a copy of the registers (buck_breaker / frame_patches' callGuest).
        void restartLoop(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t obj, uint32_t mot, uint32_t seq)
        {
            if (!runtime || !runtime->hasFunction(kMotionStart))
                return;
            PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(kMotionStart);
            if (!fn)
                return;
            const R5900Context saved = *ctx;
            SET_GPR_U32(ctx, 4, obj);
            SET_GPR_U32(ctx, 5, mot);
            SET_GPR_U32(ctx, 6, seq);
            SET_GPR_U32(ctx, 7, 10u); // the blend the walk / run / idle start theirs with
            SET_GPR_U32(ctx, 8, 0u);
            SET_GPR_U32(ctx, 9, 0u);
            SET_GPR_U32(ctx, 31, 0u); // not the idle's fidget call
            ctx->f[12] = 0.0f;        // motionStart puts a walk / run where the stride is
            ctx->pc = kMotionStart;   // a hooked function finds its hook by the pc (game_options.cpp callGuest)
            runtime->eeScheduler().beginHostCall();
            fn(rdram, ctx, runtime);
            runtime->eeScheduler().endHostCall();
            *ctx = saved;
        }

        // The idle / walk / run / back-pedal phases' entry (a0 = the player): mid-loop (+0x2F6 past step 0), her loop for
        // the state.
        void stateFlip(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            if (obj == 0u || obj != playerObj(rdram) || !inRam(obj, kClock + 4u))
                return;
            if (rdram[(obj + kStep) & PS2_RAM_MASK] == 0u || !g_her.any)
                return;
            const uint32_t pack = rd32(rdram, obj + kPack), now = rd32(rdram, obj + kMotion);
            const Slot is = slotOf(rdram, pack, now);
            if (is.kind == Kind::None || is.kind == Kind::Fidget || is.kind == Kind::StateIdle) // a fidget plays out
                return;
            const uint32_t want = entryFor(is, stateOf(rdram, obj));
            if (want == is.entry)
                return;
            const uint32_t m = packEntry(rdram, pack, want), q = packEntry(rdram, pack, want + 1u);
            if (m && q)
                restartLoop(rdram, ctx, runtime, obj, m, q);
        }
        void idleEntry(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            if (obj == 0u || obj != playerObj(rdram) || !inRam(obj, kClock + 4u))
                return;
            fidgetRule(rdram, obj);
            stateFlip(rdram, ctx, runtime);
            unleashedHold(rdram, obj);
        }

        // "walk x1.6, run x2.16, ..." for the log: each matched loop's rate (0: not made).
        std::string rateText(const Built &built)
        {
            std::ostringstream o;
            for (size_t k = 0; k < std::size(kLoops) && k < built.rates.size(); ++k)
                if (kLoops[k].match >= 0)
                    o << (o.tellp() > 0 ? ", " : "") << kLoops[k].file + 3 << " #" << kLoops[k].entry << " x" << built.rates[k];
            for (size_t k = 0; k < std::size(kOwn) && std::size(kLoops) + k < built.rates.size(); ++k)
                if (kOwn[k].match >= 0)
                    o << (o.tellp() > 0 ? ", " : "") << kOwn[k].name << " x" << built.rates[std::size(kLoops) + k];
            return o.str();
        }
    }

    bool active() { return g_active.load(std::memory_order_relaxed); }
    float ratio() { return g_ratio.load(std::memory_order_relaxed); }

    void install(PS2Runtime &)
    {
        ps2xRegisterHostHook("km_cam_look_height", &lookHeight); // flag "fov" (always on): Gene's ratio is 1
        if (lower(std::getenv("KAMITE_CHARACTER")) != "olivia")
            return;
        const auto start = std::chrono::steady_clock::now();
        if (!disc_files::open())
        {
            KM_WARN(Boot, "olivia: the disc image has no file archive; playing as Gene");
            return;
        }
        Inputs in;
        in.costume = lower(std::getenv("KAMITE_COSTUME")) == "bunny" ? Costume::Bunny : Costume::Dress;
        in.skin = kSkin;
        in.hand2 = kHand2;
        in.hand3 = kHand3;
        for (int k = 0; k < 2; ++k)
        {
            const auto dir = kamite::paths::resources() / "olivia";
            if (!readFile(dir / (std::string(kTaunts[k]) + ".mot"), in.tauntMot[k]) || !readFile(dir / (std::string(kTaunts[k]) + ".seq"), in.tauntSeq[k]))
                in.tauntMot[k].clear(), in.tauntSeq[k].clear();
        }
        for (const LoopPick &pick : kLoops)
        {
            Inputs::Loop loop;
            loop.slot = pick.slot;
            loop.match = pick.match;
            if (!readPair(pick.file, pick.entry, loop.mot, loop.seq) || fnv(loop.mot) != pick.hash)
            {
                KM_WARN(Boot, "olivia: " << pick.file << " #" << pick.entry << " is not the one her loop expects; left out");
                loop.mot.clear(); // an empty one isn't made
            }
            in.loops.push_back(std::move(loop));
        }
        for (const OwnPick &pick : kOwn)
        {
            Inputs::Loop loop;
            loop.slot = pick.slot;
            loop.asIs = true;
            loop.match = pick.match;
            loop.rate = pick.rate;
            const auto dir = kamite::paths::resources() / "olivia";
            if (!readFile(dir / (std::string(pick.name) + ".mot"), loop.mot) || !readFile(dir / (std::string(pick.name) + ".seq"), loop.seq))
            {
                KM_WARN(Boot, "olivia: resources/olivia/" << pick.name << " is missing; left out");
                loop.mot.clear(), loop.seq.clear();
            }
            else
                for (int k = 0; k < 2; ++k) // optional: his glowing / unleashed SEQs on her clock
                    if (std::filesystem::exists(dir / (std::string(pick.name) + "." + std::to_string(k + 2) + ".seq")))
                        readFile(dir / (std::string(pick.name) + "." + std::to_string(k + 2) + ".seq"), loop.more[k]);
            in.loops.push_back(std::move(loop));
        }
        if (!readDisc("pl/pl00.dat", in.pl00) || !readDisc("em/ema0.dat", in.ema0) ||
            (in.costume == Costume::Bunny && !readDisc("el/elf4.dat", in.elf4)))
        {
            KM_WARN(Boot, "olivia: her files could not be read from the disc; playing as Gene");
            return;
        }
        in.ema0Md = body_detail::grownBlock("em/ema0.dat");
        in.elf4Md = body_detail::grownBlock("el/elf4.dat");
        Built built;
        if (!build(in, built))
        {
            KM_WARN(Boot, "olivia: " << built.error << "; playing as Gene");
            return;
        }
        int bodies = 0, coats = 0;
        for (const char *path : kBodies)
            if (disc_files::find(path) && file_layer::replace(path, built.body))
                ++bodies;
        for (const char *path : kCoats)
        {
            std::vector<uint8_t> coat, hidden;
            if (readDisc(path, coat) && hideCoat(coat, hidden) && file_layer::replace(path, std::move(hidden)))
                ++coats;
        }
        if (bodies == 0)
        {
            KM_WARN(Boot, "olivia: none of Gene's body files could be replaced; playing as Gene");
            return;
        }
        g_ratio = built.ratio;
        g_active = true;
        FunctionHooks::instance().observeEntry(kGetMeshPtr, "olivia_coat", &hideCoatNodes);
        // Where each of hers went (Built::appended: per added one, in order; rates: per loop, 0 = not made).
        size_t added = 0;
        for (size_t k = 0; k < std::size(kOwn); ++k)
        {
            const OwnPick &pick = kOwn[k];
            uint32_t e = pick.slot == kAppend ? (added < built.appended.size() ? built.appended[added] : 0u) : static_cast<uint32_t>(pick.slot);
            added += pick.slot == kAppend ? 1u : 0u;
            if (built.rates.size() != in.loops.size() || !(built.rates[std::size(kLoops) + k] > 0.0f))
                e = 0u;
            if (e == 0u)
                continue;
            switch (pick.role)
            {
            case Role::GaugeWalk: g_her.gaugeWalk = e; break;
            case Role::GaugeBack: g_her.gaugeBack = e; break;
            case Role::HurtWalk: g_her.hurtWalk = e; break;
            case Role::HurtRun: g_her.hurtRun = e; break;
            case Role::HurtBack: g_her.hurtBack = e; break;
            case Role::HurtBackWalk: g_her.hurtBackWalk = e; break;
            case Role::HurtIdle: g_her.hurtIdle = e; break;
            case Role::Fidget: g_her.fidgets[0].push_back(e); break;
            case Role::GaugeFidget: g_her.fidgets[1].push_back(e); break;
            case Role::HurtFidget: g_her.fidgets[2].push_back(e); break;
            case Role::UnleashedFidget: g_her.fidgets[3].push_back(e); break;
            case Role::Taunt3: g_her.taunt3 = e; break;
            case Role::None: break;
            }
        }
        g_her.any = built.loops > 0;
        if (built.loops > 0)
        {
            FunctionHooks::instance().observeEntry(kIdlePhase, "olivia_idle", &idleEntry);
            FunctionHooks::instance().observeEntry(kWalkPhase, "olivia_walk", &stateFlip);
            FunctionHooks::instance().observeEntry(kRunPhase, "olivia_run", &stateFlip);
            FunctionHooks::instance().observeEntry(kBackPhase, "olivia_back", &stateFlip);
            FunctionHooks::instance().observeEntry(kMotionStart, "olivia_motion", &motionStart);
            FunctionHooks::instance().observeEntry(kMoveMotion, "olivia_root", &rootBase);
        }
        taunt_voice::setHer({g_her.taunt3, &voiceState}); // taunt_voice::install (main.cpp, next) wraps the calls
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        KM_INFO(Boot, "olivia: playing as Olivia (" << (in.costume == Costume::Bunny ? "bunny suit" : "dress") << "; " << built.nodes
                                                   << " nodes, " << built.body.size() << " bytes, textures " << built.textureBytes / 1024u
                                                   << " KB; her height / Gene's " << built.ratio << ", hips " << built.hipDy << " m, ankles "
                                                   << built.ankleDy << " m; " << built.channels << " channels in " << built.motions
                                                   << " motions; " << built.skinColours << " skin colours; " << built.spreadHands << " spread hands; " << built.lHands << " L hands; " << built.taunts << " of 2 taunts; " << built.loops << " of "
                                                   << std::size(kLoops) + std::size(kOwn) << " motions of hers (" << rateText(built) << "); " << bodies << " body and "
                                                   << coats << " coat files; Money / Cash "
                                                   << ((in.costume == Costume::Bunny ? in.elf4Md : in.ema0Md).empty() ? "off (no rebuilt body)" : "on") << "; " << ms << " ms)");
    }
}
