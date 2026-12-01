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
        // Her own loops (K, Dec 1; claude/olivia-locomotion.md): women's motions off the disc in Gene's pl00 slots (the
        // slot's SEQ after it), or added after his entries (her critical health loops, picked by motionStart below). Each
        // source MOT is checked by its FNV-1a (offset to the next entry): another disc keeps his. Ground speed = the root
        // travel x his pace (walk / run 1.3, run 1.6 unleashed or after a dash, back-pedal 1.5) x a rate; with `match`
        // the rate that moves her as Gene's pl00 `match` moves on her (his speeds at her height, K's pick; he never slows
        // down when hurt, so neither does she).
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
            {169, "em/em00.dat", 1065, 0x76CF65C9u, -1}, // idle unleashed: the women's (K: for now)
            {21, "em/em00.dat", 1067, 0xE1B6696Du, 21},  // walk
            {25, "em/em00.dat", 1071, 0x52836B1Cu, 25},  // run
            {428, "em/em00.dat", 1071, 0x52836B1Cu, 25}, // the run after a dash
            {23, "em/em00.dat", 1069, 0x99EF4D37u, 23},  // back-pedal: the women's back-walk
            // At critical health (the red corners):
            {kAppend, "em/ema3.dat", 45, 0x9BF2A8DEu, 21}, // walk: the masked dancer's jog
            {kAppend, "em/ema3.dat", 15, 0x15EC326Eu, 25}, // run: her second run
        };
        // Her own motions (resources/olivia, tools/models/olivia_taunt.py; K, Dec 1), put in as they are: her fidget
        // in Gene's slot 173, and added after his entries her hurt idle and hurt fidget and a third taunt.
        enum class Role
        {
            None,
            HurtWalk,
            HurtRun,
            HurtIdle,
            HurtFidget,
            Taunt3,
        };
        struct OwnPick
        {
            size_t slot;
            const char *name;
            Role role;
        };
        constexpr OwnPick kOwn[] = {
            {173, "look_around", Role::None},
            {kAppend, "injured_idle", Role::HurtIdle},
            {kAppend, "injured_fidget", Role::HurtFidget},
            {kAppend, "crazy_gesture", Role::Taunt3},
        };
        // The entries her added motions got (0: not made): hurt walk, run, idle, fidget; the third taunt; and whether her
        // own fidget is in slot 173.
        uint32_t g_hurt[4] = {}, g_taunt3 = 0u;
        bool g_ownFidget = false;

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

        // Her fidgets (K, Dec 1): the game's own rule picks them (the idle, mode 0 phase 0, func_0010BE18, a0 = the player,
        // at step 0 (+0x2F6 == 0) by +0x2F7: 0 rolls irand & 1 for one, 2 forces one, 1 keeps the state's base idle; ELF
        // 0x10BE9C..0x10C030): normal 9 + fidget 173 (hers), in the red her hurt idle + hurt fidget (motionStart). None at a
        // full gauge or unleashed (Gene's 169 is both the unleashed idle and a full-gauge fidget, 11 / 171 fidgets of
        // both), nor where hers isn't there (his would play): there +0x2F7 becomes 1 at step 0. A weapon or a carried object
        // still picks its own (it sets 3 after). The gauge: cHeatSys 0x5CB000, GetHeatLv 0x2A9BC0 (full = +4 >= +0xC),
        // unleashed = its byte +0x10.
        constexpr uint32_t kIdlePhase = 0x0010BE18u, kWalkPhase = 0x0010C300u, kRunPhase = 0x0010C5A8u, kStep = 0x2F6u,
                           kSub = 0x2F7u, kHeat = 0x005CB000u;
        bool critical(const uint8_t *rdram);
        void fidgetRule(uint8_t *rdram, uint32_t player)
        {
            uint8_t *step = rdram + ((player + kStep) & PS2_RAM_MASK), *sub = rdram + ((player + kSub) & PS2_RAM_MASK);
            if (*step != 0u)
                return;
            float gauge, full;
            std::memcpy(&gauge, rdram + kHeat + 4u, 4);
            std::memcpy(&full, rdram + kHeat + 0xCu, 4);
            const bool heat = !(gauge < full) || rdram[kHeat + 0x10u] != 0u;
            if (heat || !(critical(rdram) ? g_hurt[3] != 0u : g_ownFidget))
                *sub = 1u;
        }

        // ---- Critical health (K, Dec 1): her hurt walk / run / idle while the HUD shows the red corners. That test is
        // cCockPlBar's trans (0x143420..0x143458: one more layer when cCoreSave_getVital / getVitalMax < 0.2f; the save
        // *(0x569B70), vital +0x84, max +0x80, 100 each without it). Gene's walk / run / idle never look at health, so:
        // - motionStart (func_002A8578's entry: a0 the object, a1 / a2 the MOT / SEQ, a3 the blend, f12 the start frame;
        //   the walk / run / idle start their loops through it) swaps her loop for the state's own;
        // - stateFlip (the idle / walk / run phases' entry) restarts the loop through func_002A8578 when the state
        //   changes mid-loop (a health pickup, damage without a hit state), not by the phase's step 0 (the run's also
        //   clears the locked target +0x640, func_00124E58);
        // - every switch between her walks and runs starts the new loop where her stride is in the old one (K, Dec 1: all
        //   hers; Gene's stay the game's: frame 0), still with the game's blend.
        constexpr uint32_t kMotionStart = 0x002A8578u, kSave = 0x00569B70u, kVital = 0x84u, kVitalMax = 0x80u;
        constexpr uint32_t kPack = 0x304u, kMotion = 0x428u, kClock = 0x430u, kFidgetBlend = 20u;
        constexpr float kRedCorners = 0.2f;
        bool critical(const uint8_t *rdram)
        {
            const uint32_t save = rd32(rdram, kSave);
            if (save == 0u || !inRam(save, kVital + 4u))
                return false;
            const int32_t vital = static_cast<int32_t>(rd32(rdram, save + kVital)), max = static_cast<int32_t>(rd32(rdram, save + kVitalMax));
            return max != 0 && static_cast<float>(vital) / static_cast<float>(max) < kRedCorners;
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
            Idle,
            Walk,
            Run,
            Fidget,
        };
        struct Slot
        {
            uint32_t entry = 0u;
            Kind kind = Kind::None;
            bool hurt = false;
        };
        // Which of her swappable loops `motion` is.
        Slot slotOf(const uint8_t *rdram, uint32_t pack, uint32_t motion)
        {
            const struct
            {
                uint32_t entry;
                Kind kind;
                bool hurt;
            } kSlots[] = {{9u, Kind::Idle, false},  {21u, Kind::Walk, false},      {25u, Kind::Run, false},
                          {428u, Kind::Run, false}, {173u, Kind::Fidget, false}, {g_hurt[0], Kind::Walk, true},
                          {g_hurt[1], Kind::Run, true}, {g_hurt[2], Kind::Idle, true}, {g_hurt[3], Kind::Fidget, true}};
            if (motion == 0u)
                return {};
            for (const auto &s : kSlots)
                if (s.entry && packEntry(rdram, pack, s.entry) == motion)
                    return {s.entry, s.kind, s.hurt};
            return {};
        }
        // The entry for the state: `from` when it fits, else the same kind hurt or not (the run after a dash comes back
        // as the run: they're the same loop for her).
        uint32_t entryFor(const Slot &from, bool hurt)
        {
            const int k = from.kind == Kind::Walk ? 0 : from.kind == Kind::Run ? 1 : from.kind == Kind::Idle ? 2 : 3;
            const uint32_t injured = g_hurt[k], normal = std::array<uint32_t, 4>{21u, 25u, 9u, 173u}[static_cast<size_t>(k)];
            if (hurt == from.hurt || (hurt && !injured))
                return from.entry;
            return hurt ? injured : normal;
        }
        bool walkOrRun(Kind k) { return k == Kind::Walk || k == Kind::Run; }

        // The start motionStart put a walk / run at, for rootBase (below).
        struct RootBase
        {
            uint32_t obj = 0u, motion = 0u;
            float start = 0.0f;
        };
        RootBase g_rootBase;

        // A loop's gait: where foot targets 20 / 24 land (a target 2 cm over its lowest after 5 cm up, quarter frames),
        // alternating; the stride's phase is 0 at a 20 touchdown, 0.5 at a 24 one, linear between.
        struct Gait
        {
            uint32_t motion = 0u, frames = 0u;
            float loop = 0.0f;
            std::vector<std::pair<float, int>> marks; // (frame, foot 0 = 20 / 1 = 24), by frame
            bool ok = false;
        };
        Gait g_gaits[8];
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
                const float lo = *std::min_element(y.begin(), y.end());
                bool up = false;
                for (int k = 0; k < 2 * n; ++k) // the first lap only sets `up`
                {
                    const float v = y[static_cast<size_t>(k % n)];
                    if (v > lo + 0.05f)
                        up = true;
                    else if (up && v < lo + 0.02f)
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

        void motionStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            if (obj == 0u || obj != playerObj(rdram) || !inRam(obj, kClock + 4u))
                return;
            const uint32_t pack = rd32(rdram, obj + kPack);
            // Her third taunt (K, Dec 1): the game picks Gene's 139 or 551 (irand & 1, mode 0 phase 10 0x114498); one time
            // in three hers instead, so each is 1 in 3 (our own numbers: the game's sequence stays its own).
            if (g_taunt3 && (GPR_U32(ctx, 5) == packEntry(rdram, pack, 139u) || GPR_U32(ctx, 5) == packEntry(rdram, pack, 551u)))
            {
                static std::minstd_rand rng(static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
                const uint32_t m = packEntry(rdram, pack, g_taunt3), q = packEntry(rdram, pack, g_taunt3 + 1u);
                if (m && q && rng() % 3u == 0u)
                {
                    SET_GPR_U32(ctx, 5, m);
                    SET_GPR_U32(ctx, 6, q);
                }
                return;
            }
            const Slot from = slotOf(rdram, pack, GPR_U32(ctx, 5));
            if (from.kind == Kind::None)
                return;
            // Her fidgets blend in and out over 20 frames (K, Dec 1), the game's 10 elsewhere.
            const Slot playing = slotOf(rdram, pack, rd32(rdram, obj + kMotion));
            if (from.kind == Kind::Fidget || (from.kind == Kind::Idle && playing.kind == Kind::Fidget))
                SET_GPR_U32(ctx, 7, kFidgetBlend);
            const uint32_t want = entryFor(from, critical(rdram));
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
            // From one of her walks / runs into another: where her stride is.
            const uint32_t now = rd32(rdram, obj + kMotion);
            const Slot was = slotOf(rdram, pack, now);
            if (!walkOrRun(from.kind) || !walkOrRun(was.kind) || now == mot || ctx->f[12] != 0.0f)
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
            ctx->f[12] = 0.0f;        // motionStart puts a walk / run where the stride is
            ctx->pc = kMotionStart;   // a hooked function finds its hook by the pc (game_options.cpp callGuest)
            runtime->eeScheduler().beginHostCall();
            fn(rdram, ctx, runtime);
            runtime->eeScheduler().endHostCall();
            *ctx = saved;
        }

        // The idle / walk / run phases' entry (a0 = the player): mid-loop (+0x2F6 past step 0), her loop for the state.
        void stateFlip(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            if (obj == 0u || obj != playerObj(rdram) || !inRam(obj, kClock + 4u))
                return;
            if (rdram[(obj + kStep) & PS2_RAM_MASK] == 0u || !(g_hurt[0] | g_hurt[1] | g_hurt[2]))
                return;
            const uint32_t pack = rd32(rdram, obj + kPack), now = rd32(rdram, obj + kMotion);
            const Slot is = slotOf(rdram, pack, now);
            if (is.kind == Kind::None || is.kind == Kind::Fidget) // a fidget plays out: a one-off
                return;
            const uint32_t want = entryFor(is, critical(rdram));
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
        }

        // "21 x1.04, ..." for the log: each matched loop's rate (0: not made).
        std::string rateText(const Built &built)
        {
            std::ostringstream o;
            for (size_t k = 0; k < std::size(kLoops) && k < built.rates.size(); ++k)
                if (kLoops[k].match >= 0)
                    o << (o.tellp() > 0 ? ", " : "") << kLoops[k].file + 3 << " #" << kLoops[k].entry << " x" << built.rates[k];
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
        // Each added motion's role, in the order they're added (Built::appended).
        std::vector<Role> roles;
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
            if (pick.slot == kAppend)
                roles.push_back(pick.match == 21 ? Role::HurtWalk : Role::HurtRun);
            in.loops.push_back(std::move(loop));
        }
        for (const OwnPick &pick : kOwn)
        {
            Inputs::Loop loop;
            loop.slot = pick.slot;
            loop.asIs = true;
            const auto dir = kamite::paths::resources() / "olivia";
            if (!readFile(dir / (std::string(pick.name) + ".mot"), loop.mot) || !readFile(dir / (std::string(pick.name) + ".seq"), loop.seq))
                loop.mot.clear(), loop.seq.clear();
            if (pick.slot == kAppend)
                roles.push_back(pick.role);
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
        for (size_t k = 0; k < built.appended.size() && k < roles.size(); ++k)
            switch (roles[k])
            {
            case Role::HurtWalk: g_hurt[0] = built.appended[k]; break;
            case Role::HurtRun: g_hurt[1] = built.appended[k]; break;
            case Role::HurtIdle: g_hurt[2] = built.appended[k]; break;
            case Role::HurtFidget: g_hurt[3] = built.appended[k]; break;
            case Role::Taunt3: g_taunt3 = built.appended[k]; break;
            case Role::None: break;
            }
        for (size_t k = 0; k < std::size(kOwn); ++k)
            if (kOwn[k].slot == 173u)
                g_ownFidget = built.rates.size() == in.loops.size() && built.rates[std::size(kLoops) + k] > 0.0f;
        if (built.loops > 0)
        {
            FunctionHooks::instance().observeEntry(kIdlePhase, "olivia_idle", &idleEntry);
            FunctionHooks::instance().observeEntry(kWalkPhase, "olivia_walk", &stateFlip);
            FunctionHooks::instance().observeEntry(kRunPhase, "olivia_run", &stateFlip);
            FunctionHooks::instance().observeEntry(kMotionStart, "olivia_motion", &motionStart);
            FunctionHooks::instance().observeEntry(kMoveMotion, "olivia_root", &rootBase);
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        KM_INFO(Boot, "olivia: playing as Olivia (" << (in.costume == Costume::Bunny ? "bunny suit" : "dress") << "; " << built.nodes
                                                   << " nodes, " << built.body.size() << " bytes, textures " << built.textureBytes / 1024u
                                                   << " KB; her height / Gene's " << built.ratio << ", hips " << built.hipDy << " m, ankles "
                                                   << built.ankleDy << " m; " << built.channels << " channels in " << built.motions
                                                   << " motions; " << built.skinColours << " skin colours; " << built.spreadHands << " spread hands; " << built.lHands << " L hands; " << built.taunts << " of 2 taunts; " << built.loops << " of "
                                                   << std::size(kLoops) << " loops (" << rateText(built) << "); " << bodies << " body and "
                                                   << coats << " coat files; Money / Cash "
                                                   << ((in.costume == Costume::Bunny ? in.elf4Md : in.ema0Md).empty() ? "off (no rebuilt body)" : "on") << "; " << ms << " ms)");
    }
}
