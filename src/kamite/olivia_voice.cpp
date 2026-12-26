#include "kamite/olivia_voice.h"
#include "kamite/audio/spu2.h"
#include "kamite/log.h"
#include "kamite/paths.h"
#include "kamite/taunt_voice.h"

#include "raylib.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <numbers>
#include <sstream>
#include <mutex>
#include <random>
#include <string>
#include <atomic>
#include <thread>
#include <vector>

namespace kamite::olivia_voice
{
    namespace
    {
        struct Line
        {
            std::string path;
            std::shared_ptr<const std::vector<int16_t>> pcm; // shaped, 48 kHz mono
            bool tried = false, logged = false;
        };
        std::mutex g_lock;
        bool g_scanned = false;
        std::vector<Line> g_lines[3][3];
        int g_last[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}};
        // her lines' groups on the SPU2 (a new line cuts the group's last): her combat lines, her taunts
        constexpr uint8_t kLineGroup = 1u, kTauntGroup = 2u;
        // a line's save-state key: kind | taunt / id | state | file index
        constexpr uint32_t kTauntKey = 0x01000000u, kVoiceKey = 0x02000000u;
        std::minstd_rand g_rng{std::random_device{}()};

        // Gene's taunt takes' loudness when the disc's bank wasn't read: what taunt_voice measures on the NTSC-U disc
        // (ids 218 / 230 / 231 / 232: active RMS 0.316 / 0.290 / 0.355 / 0.344; the game applies the record's volume).
        constexpr float kGeneLevelFallback = 0.326f;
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

        // x at rate -> 48 kHz (the SPU2's rate): windowed sinc (Kaiser, beta 8, 32 zero crossings a side), cut off at 0.95 x
        // the lower Nyquist; the kernel tabulated once per line (kSteps points an input sample, linear between them).
        std::vector<float> to48k(const std::vector<float> &x, int rate)
        {
            if (rate == 48000 || rate <= 0 || x.empty())
                return x;
            constexpr int kZeros = 32, kSteps = 512;
            constexpr double kBeta = 8.0;
            const double step = static_cast<double>(rate) / 48000.0, cutoff = 0.95 * std::min(1.0, 48000.0 / rate);
            const double halfWidth = kZeros / cutoff; // input samples each side
            const auto bessel0 = [](double v) {
                double sum = 1.0, term = 1.0;
                for (int k = 1; k < 32; ++k)
                    term *= (v / (2.0 * k)) * (v / (2.0 * k)), sum += term;
                return sum;
            };
            const double norm = bessel0(kBeta);
            std::vector<float> kernel(static_cast<size_t>(halfWidth * kSteps) + 2u);
            for (size_t k = 0; k < kernel.size(); ++k)
            {
                const double d = static_cast<double>(k) / kSteps, u = std::min(1.0, d / halfWidth);
                const double arg = std::numbers::pi * cutoff * d;
                kernel[k] = static_cast<float>(cutoff * (d == 0.0 ? 1.0 : std::sin(arg) / arg) * bessel0(kBeta * std::sqrt(1.0 - u * u)) / norm);
            }
            const size_t n = static_cast<size_t>(static_cast<double>(x.size()) / step);
            std::vector<float> y(n);
            for (size_t j = 0; j < n; ++j)
            {
                const double centre = static_cast<double>(j) * step;
                const int64_t first = std::max<int64_t>(static_cast<int64_t>(std::ceil(centre - halfWidth)), 0);
                const int64_t last = std::min<int64_t>(static_cast<int64_t>(std::floor(centre + halfWidth)), static_cast<int64_t>(x.size()) - 1);
                float acc = 0.0f;
                for (int64_t i = first; i <= last; ++i)
                {
                    const double at = std::abs(static_cast<double>(i) - centre) * kSteps;
                    const size_t k = static_cast<size_t>(at);
                    const float t = static_cast<float>(at - static_cast<double>(k));
                    if (k + 1u < kernel.size())
                        acc += x[static_cast<size_t>(i)] * (kernel[k] + (kernel[k + 1u] - kernel[k]) * t);
                }
                y[j] = acc;
            }
            return y;
        }

        // A file read, shaped to target and resampled to 48 kHz 16-bit (no lock: the preload thread or ready); nullptr when
        // it can't be read.
        std::shared_ptr<const std::vector<int16_t>> decode(const std::string &path, float target)
        {
            std::shared_ptr<std::vector<int16_t>> pcm;
            Wave wave = LoadWave(path.c_str()); // decoding only: no audio device needed
            if (wave.frameCount == 0)
                KM_WARN(Game, "olivia voice: can't read " << path);
            else
            {
                WaveFormat(&wave, static_cast<int>(wave.sampleRate), 32, 1); // mono float
                const float *data = static_cast<const float *>(wave.data);
                std::vector<float> x(data, data + wave.frameCount);
                shape(x, static_cast<int>(wave.sampleRate), target);
                const std::vector<float> y = to48k(x, static_cast<int>(wave.sampleRate));
                pcm = std::make_shared<std::vector<int16_t>>(y.size());
                std::transform(y.begin(), y.end(), pcm->begin(), [](float v) {
                    return static_cast<int16_t>(std::clamp(std::lround(v * 32767.0f), -32768L, 32767L));
                });
                if (pcm->empty())
                    pcm.reset();
            }
            UnloadWave(wave);
            return pcm;
        }

        // A line's PCM (lock held): the preload's, else read now (in the game's call: the stutter preload avoids).
        std::shared_ptr<const std::vector<int16_t>> ready(Line &line, float target)
        {
            if (!line.tried)
            {
                line.tried = true;
                line.pcm = decode(line.path, target);
            }
            return line.pcm;
        }

        // one of list's lines at random, never the last one again (last: its index, updated)
        int pick(size_t size, int &last)
        {
            int i = static_cast<int>(g_rng() % size);
            if (size > 1 && i == last)
                i = (i + 1 + static_cast<int>(g_rng() % (size - 1))) % static_cast<int>(size);
            last = i;
            return i;
        }

        // Her lines for Gene's other voice ids: id -> files (voices.txt), the last one each played, the line playing.
        std::map<int, std::vector<Line>> g_voices;
        std::map<int, int> g_voiceLast;
        bool g_voicesRead = false;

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

    bool hasTaunt(int taunt, int state)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        scanLocked();
        return taunt >= 0 && taunt <= 2 && state >= 0 && state <= 2 && !g_lines[taunt][state].empty();
    }

    bool bindTaunt(uint32_t handle, int taunt, int state)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        scanLocked();
        if (taunt < 0 || taunt > 2 || state < 0 || state > 2 || g_lines[taunt][state].empty())
            return false;
        std::vector<Line> &list = g_lines[taunt][state];
        const int i = pick(list.size(), g_last[taunt][state]);
        Line &line = list[static_cast<size_t>(i)];
        auto pcm = ready(line, taunt_voice::geneLevel() > 0.0f ? taunt_voice::geneLevel() : kGeneLevelFallback);
        if (!pcm)
            return false;
        const uint32_t key = kTauntKey | static_cast<uint32_t>(taunt) << 16 | static_cast<uint32_t>(state) << 8 | static_cast<uint32_t>(i);
        audio::bindPortLine(handle, {std::move(pcm), key, kTauntGroup}); // a new taunt line cuts her last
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

    bool bindVoice(uint32_t handle, int id, float level)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        readVoicesLocked();
        auto it = g_voices.find(id);
        if (it == g_voices.end())
            return false;
        std::vector<Line> &list = it->second;
        const int i = pick(list.size(), g_voiceLast.emplace(id, -1).first->second);
        Line &line = list[static_cast<size_t>(i)];
        const bool first = !line.logged;
        line.logged = true;
        auto pcm = ready(line, level > 0.0f ? level : kGeneLevelFallback);
        if (!pcm)
            return false;
        if (first)
            KM_INFO(Game, "olivia voice: id " << id << " -> " << std::filesystem::path(line.path).filename().string() << " (level " << level << ")");
        const uint32_t key = kVoiceKey | static_cast<uint32_t>(id) << 8 | static_cast<uint32_t>(i);
        audio::bindPortLine(handle, {std::move(pcm), key, kLineGroup}); // one voice: a new yell cuts the last, as one throat
        return true;
    }

    void install()
    {
        // a saved line again: the same file, shaped to the same loudness (the same PCM: shaping is deterministic)
        audio::setPortLineResolver([](uint32_t key) -> std::shared_ptr<const std::vector<int16_t>> {
            std::lock_guard<std::mutex> lock(g_lock);
            const uint32_t index = key & 0xFFu;
            if ((key & 0xFF000000u) == kTauntKey)
            {
                scanLocked();
                const uint32_t taunt = (key >> 16) & 0xFFu, state = (key >> 8) & 0xFFu;
                if (taunt > 2u || state > 2u || index >= g_lines[taunt][state].size())
                    return nullptr;
                return ready(g_lines[taunt][state][index], taunt_voice::geneLevel() > 0.0f ? taunt_voice::geneLevel() : kGeneLevelFallback);
            }
            if ((key & 0xFF000000u) == kVoiceKey)
            {
                readVoicesLocked();
                const int id = static_cast<int>((key >> 8) & 0xFFFFu);
                auto it = g_voices.find(id);
                if (it == g_voices.end() || index >= it->second.size())
                    return nullptr;
                const float level = taunt_voice::voiceLevel(id);
                return ready(it->second[index], level > 0.0f ? level : kGeneLevelFallback);
            }
            return nullptr;
        });
    }

    namespace
    {
        // After the lines (destroyed first: asked to stop, joined). std::jthread by hand: the Android NDK's libc++ has none.
        struct Preload
        {
            std::atomic<bool> stop{false};
            std::thread thread;
            ~Preload()
            {
                stop.store(true);
                if (thread.joinable())
                    thread.join();
            }
        } g_preload;
    }

    void preload()
    {
        // Every line read, shaped and resampled now, off the game's thread: in the game's call (the first time a line
        // played) that took tens of ms, a stutter (K, Dec 14). A line asked for before its turn is read there, as before.
        std::vector<std::pair<Line *, float>> work;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            scanLocked();
            readVoicesLocked();
            const float taunt = taunt_voice::geneLevel() > 0.0f ? taunt_voice::geneLevel() : kGeneLevelFallback;
            for (auto &states : g_lines)
                for (auto &list : states)
                    for (Line &line : list)
                        work.emplace_back(&line, taunt);
            for (auto &[id, list] : g_voices)
            {
                const float level = taunt_voice::voiceLevel(id) > 0.0f ? taunt_voice::voiceLevel(id) : kGeneLevelFallback;
                for (Line &line : list)
                    work.emplace_back(&line, level);
            }
        }
        if (work.empty() || g_preload.thread.joinable())
            return;
        g_preload.thread = std::thread([work = std::move(work)] {
            const auto start = std::chrono::steady_clock::now();
            int done = 0;
            for (const auto &[line, target] : work)
            {
                if (g_preload.stop.load())
                    return;
                {
                    std::lock_guard<std::mutex> lock(g_lock);
                    if (line->tried)
                        continue;
                }
                auto pcm = decode(line->path, target); // the lines never move after the scan: the pointer stays good
                std::lock_guard<std::mutex> lock(g_lock);
                if (!line->tried)
                    line->tried = true, line->pcm = std::move(pcm), ++done;
            }
            KM_INFO(Game, "olivia voice: " << done << " of " << work.size() << " lines ready in "
                                           << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()
                                           << " ms (in the background)");
        });
    }
}
