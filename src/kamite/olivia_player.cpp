// Playable Olivia at run time (see olivia_player.h).
#include "kamite/olivia_player.h"
#include "kamite/body_detail.h"
#include "kamite/disc_files.h"
#include "kamite/file_layer.h"
#include "kamite/function_hooks.h"
#include "kamite/game_layout.h"
#include "kamite/log.h"
#include "kamite/olivia_player_build.h"
#include "kamite/paths.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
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
        // Her taunts (K, Nov 30; Mixamo, tools/models/olivia_taunt.py): in place of Gene's pl00 139 and 551.
        constexpr const char *kTaunts[2] = {"threatening", "loser"};
        // Her own loops (K, Dec 1; claude/olivia-locomotion.md): women's motions off the disc in Gene's pl00 slots (the
        // slot's SEQ after it). Each source MOT is checked by its FNV-1a (offset to the next entry): another disc keeps his.
        // Ground speed = the root travel x his pace (walk / run 1.3, run 1.6 unleashed or after a dash, back-pedal 1.5)
        // x `rate`.
        struct LoopPick
        {
            size_t slot;
            const char *file;
            uint32_t entry, hash;
            float rate;
        };
        constexpr LoopPick kLoops[] = {
            {9, "em/em00.dat", 1065, 0x76CF65C9u, 1.0f},     // idle: the women's (also on the Techniques screen)
            {167, "em/em52.dat", 2362, 0x4520AB56u, 1.0f},   // idle at a full Tension gauge: Shannon's
            {169, "em/em00.dat", 1065, 0x76CF65C9u, 1.0f},   // idle unleashed: the women's (K: for now)
            {21, "em/em00.dat", 1067, 0xE1B6696Du, 1.0f},    // walk: 2.03 m/s
            {25, "em/em00.dat", 1071, 0x52836B1Cu, 1.21485f}, // run: 6.9 m/s (K; 4.369 m/s own), 8.5 at pace 1.6
            {428, "em/em00.dat", 1071, 0x52836B1Cu, 1.21485f}, // the run after a dash
            {23, "em/em00.dat", 1069, 0x99EF4D37u, 1.24235f}, // back-pedal: the women's back-walk, 2.42 m/s (K; 1.299 own)
        };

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

        // Her idle never plays a fidget (K, Dec 1: none of the women's idles fits, a Mixamo one maybe later; no fidgets at
        // a full gauge or unleashed either: Gene's slot 169 is both the unleashed idle and a full-gauge fidget). The idle
        // (mode 0 phase 0, func_0010BE18, a0 = the player) picks at step 0 (+0x2F6 == 0) by +0x2F7: 0 rolls irand & 1 for
        // a fidget, 2 forces one, 1 keeps the state's base idle (normal 9, full gauge 167, unleashed 169; ELF 0x10BE9C..
        // 0x10C030). So at step 0 +0x2F7 becomes 1. A weapon or a carried object still picks its own (it sets 3 after).
        constexpr uint32_t kIdlePhase = 0x0010BE18u, kStep = 0x2F6u, kSub = 0x2F7u;
        void baseIdleOnly(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t player = GPR_U32(ctx, 4);
            if (!inRam(player, kSub + 1u))
                return;
            uint8_t *step = rdram + ((player + kStep) & PS2_RAM_MASK), *sub = rdram + ((player + kSub) & PS2_RAM_MASK);
            if (*step == 0u)
                *sub = 1u;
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
            loop.rate = pick.rate;
            if (readPair(pick.file, pick.entry, loop.mot, loop.seq) && fnv(loop.mot) == pick.hash)
                in.loops.push_back(std::move(loop));
            else
                KM_WARN(Boot, "olivia: " << pick.file << " #" << pick.entry << " is not the one her loop expects; Gene's pl00 #"
                                         << pick.slot << " stays");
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
        if (built.loops > 0)
            FunctionHooks::instance().observeEntry(kIdlePhase, "olivia_idle", &baseIdleOnly);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        KM_INFO(Boot, "olivia: playing as Olivia (" << (in.costume == Costume::Bunny ? "bunny suit" : "dress") << "; " << built.nodes
                                                   << " nodes, " << built.body.size() << " bytes, textures " << built.textureBytes / 1024u
                                                   << " KB; her height / Gene's " << built.ratio << ", hips " << built.hipDy << " m, ankles "
                                                   << built.ankleDy << " m; " << built.channels << " channels in " << built.motions
                                                   << " motions; " << built.skinColours << " skin colours; " << built.spreadHands << " spread hands; " << built.lHands << " L hands; " << built.taunts << " of 2 taunts; " << built.loops << " of "
                                                   << std::size(kLoops) << " loops; " << bodies << " body and "
                                                   << coats << " coat files; Money / Cash "
                                                   << ((in.costume == Costume::Bunny ? in.elf4Md : in.ema0Md).empty() ? "off (no rebuilt body)" : "on") << "; " << ms << " ms)");
    }
}
