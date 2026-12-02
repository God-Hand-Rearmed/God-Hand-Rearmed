#include "kamite/olivia_voice.h"
#include "kamite/game_options.h"
#include "kamite/log.h"
#include "kamite/paths.h"

#include "raylib.h"

#include <filesystem>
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
        if (!line.tried)
        {
            line.tried = true;
            Wave wave = LoadWave(line.path.c_str());
            if (wave.frameCount == 0)
                KM_WARN(Game, "olivia voice: can't read " << line.path);
            else
            {
                line.sound = LoadSoundFromWave(wave);
                line.loaded = true;
            }
            UnloadWave(wave);
        }
        if (!line.loaded)
            return false;
        if (g_playing && g_playing->loaded)
            StopAudioStream(g_playing->sound.stream); // a new taunt line cuts the last
        // Not PlaySound (winmm's takes the name in GHR.exe: style_sfx.cpp); raylib's PlaySound is this.
        SetSoundVolume(line.sound, kamite::effectsGain());
        PlayAudioStream(line.sound.stream);
        g_playing = &line;
        KM_INFO(Game, "olivia voice: " << std::filesystem::path(line.path).filename().string());
        return true;
    }
}
