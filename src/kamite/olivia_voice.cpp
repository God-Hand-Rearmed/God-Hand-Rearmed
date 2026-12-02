#include "kamite/olivia_voice.h"
#include "kamite/game_options.h"
#include "kamite/log.h"
#include "kamite/paths.h"
#include "kamite/taunt_voice.h"

#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <mutex>
#include <random>
#include <string>
#include <vector>

namespace kamite::olivia_voice
{
    namespace
    {
        struct Line
        {
            std::string path;
            Sound sound{};
            bool tried = false, loaded = false;
        };
        std::mutex g_lock;
        bool g_scanned = false;
        std::vector<Line> g_lines[3][3];
        int g_last[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}};
        Line *g_playing = nullptr;
        std::minstd_rand g_rng{std::random_device{}()};

        // Gene's taunt lines' loudness when the disc's bank wasn't read: what taunt_voice measures on the NTSC-U disc
        // (ids 218 / 230 / 231 / 232: active RMS 0.316 / 0.290 / 0.355 / 0.344 x record volume 1 / 0.945 / 0.945 / 1).
        constexpr float kGeneLevelFallback = 0.317f;
        constexpr float kCeiling = 0.95f;                 // the limiter's: Gene's lines peak at full scale
        constexpr float kAttack = 0.005f, kRelease = 0.08f; // s

        // A line as it plays (K, Dec 2: they started late and quieter than Gene's): the silence before the voice cut to
        // 30 ms (a 5 ms fade in), then brought to target: Gene's loudness for that line (taunt_voice; his lines are compressed
        // to a full-scale peak, hers peak ~2x higher for the same loudness) under a limiter at kCeiling: gain found in
        // three rounds, as the limiter takes a little of it back. Mono float in and out.
        void shape(std::vector<float> &x, int rate, float target)
        {
            const size_t w = std::max<size_t>(1u, static_cast<size_t>(rate) / 100u);
            float loudest = 0.0f;
            std::vector<float> rms(x.size() / w);
            for (size_t i = 0; i < rms.size(); ++i)
            {
                double s = 0.0;
                for (size_t j = 0; j < w; ++j)
                    s += static_cast<double>(x[i * w + j]) * x[i * w + j];
                rms[i] = static_cast<float>(std::sqrt(s / static_cast<double>(w)));
                loudest = std::max(loudest, rms[i]);
            }
            size_t onset = 0u;
            while (onset < rms.size() && rms[onset] <= loudest * 0.1f)
                ++onset;
            const size_t lead = static_cast<size_t>(rate) * 3u / 100u, from = onset * w > lead ? onset * w - lead : 0u;
            x.erase(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(std::min(from, x.size())));
            const size_t fade = std::min(x.size(), static_cast<size_t>(rate) / 200u);
            for (size_t i = 0; i < fade; ++i)
                x[i] *= static_cast<float>(i) / static_cast<float>(fade);
            if (x.empty())
                return;
            const float rel = 1.0f - std::exp(-1.0f / (kRelease * static_cast<float>(rate)));
            const float att = 1.0f - std::exp(-1.0f / (kAttack * static_cast<float>(rate)));
            std::vector<float> y(x.size()), g(x.size());
            auto limited = [&](float k) {
                for (size_t i = 0; i < x.size(); ++i) // the gain each sample needs, released slowly forwards ...
                {
                    const float a = std::abs(x[i] * k), need = a > kCeiling ? kCeiling / a : 1.0f;
                    g[i] = i == 0u ? need : std::min(need, g[i - 1] + (1.0f - g[i - 1]) * rel);
                }
                for (size_t i = x.size() - 1; i-- > 0;) // ... and taken down ahead of a peak (attack)
                    g[i] = std::min(g[i], g[i + 1] + (1.0f - g[i + 1]) * att);
                for (size_t i = 0; i < x.size(); ++i)
                    y[i] = x[i] * k * g[i];
            };
            const float start = taunt_voice::activeRms(x.data(), x.size(), rate);
            if (start <= 0.0f)
                return;
            float k = target / start;
            for (int round = 0; round < 3; ++round)
            {
                limited(k);
                const float now = taunt_voice::activeRms(y.data(), y.size(), rate);
                if (now > 0.0f)
                    k *= target / now;
            }
            limited(k);
            x.swap(y);
        }

        // A line read and shaped once (lock held); false when it can't be played.
        bool ready(Line &line, float target)
        {
            if (!line.tried)
            {
                line.tried = true;
                Wave wave = LoadWave(line.path.c_str());
                if (wave.frameCount == 0)
                    KM_WARN(Game, "olivia voice: can't read " << line.path);
                else
                {
                    WaveFormat(&wave, static_cast<int>(wave.sampleRate), 32, 1); // mono float
                    const float *data = static_cast<const float *>(wave.data);
                    std::vector<float> x(data, data + wave.frameCount);
                    shape(x, static_cast<int>(wave.sampleRate), target);
                    Wave shaped = wave;
                    shaped.frameCount = static_cast<unsigned int>(x.size());
                    shaped.data = x.data();
                    line.sound = LoadSoundFromWave(shaped); // copies the samples
                    line.loaded = line.sound.frameCount > 0u;
                }
                UnloadWave(wave);
            }
            return line.loaded;
        }

        // Her lines for Gene's other voice ids: id -> files (voices.txt), the last one each played, the line playing.
        std::map<int, std::vector<Line>> g_voices;
        std::map<int, int> g_voiceLast;
        bool g_voicesRead = false;
        Line *g_voicePlaying = nullptr;

        int readVoicesLocked()
        {
            if (g_voicesRead)
                return -1;
            g_voicesRead = true;
            const std::filesystem::path dir = paths::resources() / "olivia" / "voice";
            std::ifstream in(dir / "voices.txt");
            std::string row;
            int n = 0;
            while (std::getline(in, row))
            {
                std::istringstream words(row);
                int id = 0;
                if (row.empty() || row[0] == '#' || !(words >> id) || id < 200 || id > 267)
                    continue;
                std::vector<Line> files;
                for (std::string name; words >> name;)
                {
                    std::error_code ec;
                    const std::filesystem::path f = dir / "lines" / name;
                    if (std::filesystem::is_regular_file(f, ec))
                        files.push_back(Line{f.string()});
                    else
                        KM_WARN(Game, "olivia voice: voices.txt names " << name << " (id " << id << "), not in " << (dir / "lines").string());
                }
                if (!files.empty())
                    g_voices[id] = std::move(files), ++n;
            }
            KM_INFO(Game, "olivia voice: " << n << " of Gene's voice ids answered by hers (" << (dir / "voices.txt").string() << ")");
            return n;
        }

        int scanLocked()
        {
            if (g_scanned)
                return -1;
            g_scanned = true;
            const char *taunts[] = {"threat-", "loser-", "crazy-"}, *states[] = {"normal-", "hurt-", "tension-"};
            const std::filesystem::path dir = kamite::paths::resources() / "olivia" / "voice" / "taunts";
            std::error_code ec;
            int n = 0;
            for (const auto &e : std::filesystem::directory_iterator(dir, ec))
            {
                const std::string name = e.path().filename().string(), ext = e.path().extension().string();
                if (!e.is_regular_file() || (ext != ".mp3" && ext != ".ogg" && ext != ".wav"))
                    continue;
                for (int t = 0; t < 3; ++t)
                    for (int s = 0; s < 3; ++s)
                    {
                        const std::string prefix = std::string(taunts[t]) + states[s];
                        if (name.rfind(prefix, 0) == 0)
                            g_lines[t][s].push_back({e.path().string()}), ++n;
                    }
            }
            KM_INFO(Game, "olivia voice: " << n << " taunt lines in " << dir.string());
            return n;
        }
    }

    int load()
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const int n = scanLocked();
        if (n >= 0)
            return n;
        int c = 0;
        for (auto &t : g_lines)
            for (auto &s : t)
                c += static_cast<int>(s.size());
        return c;
    }

    bool playTaunt(int taunt, int state)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        scanLocked();
        if (taunt < 0 || taunt > 2 || state < 0 || state > 2 || !IsAudioDeviceReady())
            return false;
        std::vector<Line> &list = g_lines[taunt][state];
        if (list.empty())
            return false;
        int i = static_cast<int>(g_rng() % list.size());
        if (list.size() > 1 && i == g_last[taunt][state])
            i = (i + 1 + static_cast<int>(g_rng() % (list.size() - 1))) % static_cast<int>(list.size());
        g_last[taunt][state] = i;
        Line &line = list[i];
        if (!ready(line, taunt_voice::geneLevel() > 0.0f ? taunt_voice::geneLevel() : kGeneLevelFallback))
            return false;
        if (g_playing && g_playing->loaded)
            StopAudioStream(g_playing->sound.stream); // a new taunt line cuts the last
        // Not PlaySound (winmm's takes the name in GHR.exe: style_sfx.cpp); raylib's PlaySound is this.
        SetSoundVolume(line.sound, kamite::voicesGain()); // the Voices slider (K, Dec 2)
        PlayAudioStream(line.sound.stream);
        g_playing = &line;
        KM_INFO(Game, "olivia voice: " << std::filesystem::path(line.path).filename().string());
        return true;
    }
}

namespace kamite::olivia_voice
{
    int loadVoices()
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const int n = readVoicesLocked();
        return n >= 0 ? n : static_cast<int>(g_voices.size());
    }

    bool hasVoice(int id)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        readVoicesLocked();
        return g_voices.count(id) != 0u;
    }

    bool playVoice(int id, float level)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        readVoicesLocked();
        auto it = g_voices.find(id);
        if (it == g_voices.end() || !IsAudioDeviceReady())
            return false;
        std::vector<Line> &list = it->second;
        int i = static_cast<int>(g_rng() % list.size());
        int &last = g_voiceLast.emplace(id, -1).first->second;
        if (list.size() > 1 && i == last)
            i = (i + 1 + static_cast<int>(g_rng() % (list.size() - 1))) % static_cast<int>(list.size());
        last = i;
        Line &line = list[static_cast<size_t>(i)];
        const bool first = !line.tried;
        if (!ready(line, level > 0.0f ? level : kGeneLevelFallback))
            return false;
        if (first)
            KM_INFO(Game, "olivia voice: id " << id << " -> " << std::filesystem::path(line.path).filename().string() << " (level " << level << ")");
        if (g_voicePlaying && g_voicePlaying->loaded)
            StopAudioStream(g_voicePlaying->sound.stream); // one voice: a new yell cuts the last, as one throat
        SetSoundVolume(line.sound, kamite::voicesGain());
        PlayAudioStream(line.sound.stream);
        g_voicePlaying = &line;
        return true;
    }
}
