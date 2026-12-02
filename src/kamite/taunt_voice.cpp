// The taunts' voice lines through the port (see taunt_voice.h).
#include "kamite/taunt_voice.h"
#include "kamite/disc_files.h"
#include "kamite/function_hooks.h"
#include "kamite/game_layout.h"
#include "kamite/game_options.h"
#include "kamite/log.h"
#include "kamite/olivia_voice.h"
#include "kamite/ses_bank.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <vector>

namespace kamite::taunt_voice
{
    namespace
    {
        constexpr uint32_t kSeCall = 0x002CBA48u;     // cSnd_SeCall(snd, bank, id, obj, part, t1..t3)
        constexpr uint32_t kMoveMotion = 0x00157C18u; // moveMotion(obj): every object, every frame
        constexpr uint32_t kPack = 0x304u, kMotion = 0x428u, kClock = 0x430u;
        constexpr uint32_t kThreatening = 139u, kLoser = 551u;
        constexpr int kThreatId = 230, kLoserId = 218, kFirstVoiceId = 200; // bank 3 record = id - 200
        // Gene's taunt lines' records: Threatening's three takes and Loser's one.
        constexpr int kGeneIds[] = {218, 230, 231, 232};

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
        uint32_t playerObj(const uint8_t *rdram) { return rd32(rdram, game::GameWork::address(game::GameWork::kPlayerObj)); }
        // Entry i of the player's motion pack (+0x304: u32 count, u32 offsets); 0 if it isn't there.
        uint32_t packEntry(const uint8_t *rdram, uint32_t pack, uint32_t i)
        {
            if (i == 0u || !inRam(pack, 8u) || i >= rd32(rdram, pack) || !inRam(pack + 4u + 4u * i, 4u))
                return 0u;
            const uint32_t o = rd32(rdram, pack + 4u + 4u * i);
            return o ? pack + o : 0u;
        }

        struct GeneLine
        {
            ses_bank::Sound bank;
            Sound sound{};
            bool loaded = false;
        };
        std::mutex g_lock;
        std::map<int, GeneLine> g_gene; // by id
        GeneLine *g_genePlaying = nullptr;
        std::minstd_rand g_rng{std::random_device{}()};
        float g_geneLevel = 0.0f;
        Her g_her;
        GuestFunction g_seCallInner = nullptr;

        // Gene's line for a taunt's call: the id or, as the game's record says, one of the next randomCount ids.
        bool playGene(int id)
        {
            std::lock_guard<std::mutex> lock(g_lock);
            auto base = g_gene.find(id);
            if (base == g_gene.end() || !IsAudioDeviceReady())
                return false;
            const int pick = id + static_cast<int>(g_rng() % static_cast<unsigned>(base->second.bank.randomCount + 1));
            auto it = g_gene.find(pick);
            GeneLine &line = it != g_gene.end() ? it->second : base->second;
            if (!line.loaded)
            {
                Wave wave{};
                wave.frameCount = static_cast<unsigned int>(line.bank.pcm.size());
                wave.sampleRate = static_cast<unsigned int>(line.bank.rate);
                wave.sampleSize = 16;
                wave.channels = 1;
                wave.data = line.bank.pcm.data();
                line.sound = LoadSoundFromWave(wave); // copies the samples
                line.loaded = line.sound.frameCount > 0u;
                if (!line.loaded)
                    return false;
            }
            if (g_genePlaying && g_genePlaying->loaded)
                StopAudioStream(g_genePlaying->sound.stream);
            // Not PlaySound (winmm's takes the name in GHR.exe: style_sfx.cpp); raylib's PlaySound is this.
            SetSoundVolume(line.sound, line.bank.volume * kamite::voicesGain());
            PlayAudioStream(line.sound.stream);
            g_genePlaying = &line;
            return true;
        }

        // Olivia's taunt in play: its motion and clock, and whether her line started with it.
        struct HerPlay
        {
            uint32_t motion = 0u;
            float clock = 0.0f;
            bool line = false;
        } g_herPlay;

        void seCallWrapped(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t id = GPR_U32(ctx, 6), obj = GPR_U32(ctx, 7), ra = GPR_U32(ctx, 31);
            if (obj != 0u && obj == playerObj(rdram) && inRam(obj, kClock + 4u) &&
                ((id >= static_cast<uint32_t>(kThreatId) && id <= static_cast<uint32_t>(kThreatId) + 2u) || id == static_cast<uint32_t>(kLoserId)))
            {
                const uint32_t pack = rd32(rdram, obj + kPack), motion = rd32(rdram, obj + kMotion);
                const bool taunt = motion != 0u && (id == static_cast<uint32_t>(kLoserId) ? motion == packEntry(rdram, pack, kLoser)
                                                                                           : motion == packEntry(rdram, pack, kThreatening));
                // Hers started with the taunt (herTauntStart); without one of hers, Gene's plays through the port.
                if (taunt && ((g_her.state && g_herPlay.line && g_herPlay.motion == motion) || playGene(static_cast<int>(id))))
                {
                    SET_GPR_U32(ctx, 2, 0u);
                    ctx->pc = ra;
                    return;
                }
            }
            g_seCallInner(rdram, ctx, runtime);
        }

        // moveMotion's entry, playing as Olivia: her line starts on a taunt's first frame (K: right after the press).
        void herTauntStart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t obj = GPR_U32(ctx, 4);
            if (obj == 0u || obj != playerObj(rdram) || !inRam(obj, kClock + 4u))
                return;
            const uint32_t pack = rd32(rdram, obj + kPack), motion = rd32(rdram, obj + kMotion);
            const int taunt = motion == 0u ? -1
                              : motion == packEntry(rdram, pack, kThreatening)              ? olivia_voice::Threat
                              : motion == packEntry(rdram, pack, kLoser)                    ? olivia_voice::Loser
                              : g_her.taunt3 && motion == packEntry(rdram, pack, g_her.taunt3) ? olivia_voice::Crazy
                                                                                               : -1;
            if (taunt < 0)
            {
                g_herPlay = {};
                return;
            }
            float clock;
            std::memcpy(&clock, rdram + ((obj + kClock) & PS2_RAM_MASK), 4);
            if (g_herPlay.motion != motion || clock < g_herPlay.clock)
                g_herPlay = {motion, clock, olivia_voice::playTaunt(taunt, g_her.state(rdram, obj))}; // a new play of it
            else
                g_herPlay.clock = clock;
        }
    }

    float activeRms(const float *x, size_t n, int rate)
    {
        const size_t w = std::max<size_t>(1u, static_cast<size_t>(rate) / 50u), windows = n / w;
        std::vector<float> rms(windows);
        float loudest = 0.0f;
        for (size_t i = 0; i < windows; ++i)
        {
            double s = 0.0;
            for (size_t j = 0; j < w; ++j)
                s += static_cast<double>(x[i * w + j]) * x[i * w + j];
            rms[i] = static_cast<float>(std::sqrt(s / static_cast<double>(w)));
            loudest = std::max(loudest, rms[i]);
        }
        double sum = 0.0;
        size_t count = 0u;
        for (const float r : rms)
            if (r > loudest * 0.1f)
                sum += static_cast<double>(r) * r, ++count;
        return count ? static_cast<float>(std::sqrt(sum / static_cast<double>(count))) : 0.0f;
    }

    float geneLevel() { return g_geneLevel; }

    void setHer(const Her &her) { g_her = her; }

    void install(PS2Runtime &)
    {
        std::vector<uint8_t> ses;
        const auto file = disc_files::find("se/pl00.ses");
        double level = 0.0;
        if (file && disc_files::read(*file, ses))
            for (const int id : kGeneIds)
            {
                GeneLine line;
                if (!ses_bank::decode(ses, id - kFirstVoiceId, line.bank))
                    continue;
                std::vector<float> x(line.bank.pcm.size());
                std::transform(line.bank.pcm.begin(), line.bank.pcm.end(), x.begin(), [](int16_t v) { return v / 32768.0f; });
                level += activeRms(x.data(), x.size(), line.bank.rate) * line.bank.volume;
                g_gene.emplace(id, std::move(line));
            }
        if (!g_gene.empty())
            g_geneLevel = static_cast<float>(level / static_cast<double>(g_gene.size()));
        const bool her = g_her.state != nullptr && olivia_voice::load() > 0;
        KM_INFO(Boot, "taunt voice: " << g_gene.size() << " of " << std::size(kGeneIds) << " of Gene's taunt lines from se/pl00.ses (level "
                                       << g_geneLevel << ")" << (her ? "; Olivia's lines start with her taunts" : ""));
        if (g_gene.empty() && !her)
            return;
        if (!(g_seCallInner = FunctionHooks::instance().replaceBehindObservers(kSeCall, "cSnd_SeCall (taunt lines at the Voices volume)",
                                                                              &seCallWrapped, ReplacementStatus::Native,
                                                                              "the taunts' lines played by the port at the Voices volume")))
        {
            KM_WARN(Boot, "taunt voice: cSnd_SeCall could not be wrapped: the game's taunt lines stay");
            return;
        }
        if (her)
            FunctionHooks::instance().observeEntry(kMoveMotion, "taunt_voice_her", &herTauntStart);
    }
}
