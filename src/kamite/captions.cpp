#include "kamite/captions.h"
#include "kamite/caption_adx.h"
#include "kamite/caption_spatial.h"
#include "kamite/function_hooks.h"
#include "kamite/ini_file.h"
#include "kamite/log.h"
#include "kamite/paths.h"
#include "kamite/render/ui/host_ui.h"
#include "ps2x/caption_events.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace kamite::captions
{
    namespace
    {
        namespace fs = std::filesystem;

        // ---- settings (any thread writes, the drawing reads) ------------------------------------------------------
        std::atomic<bool> g_subtitles{true}, g_names{true}, g_aboveSource{false}, g_effects{false}, g_music{false};
        std::atomic<int> g_textSize{100}, g_background{75};
        fs::path g_exeDir;

        int clampedInt(const IniFile &ini, const char *key, int fallback, int lo, int hi)
        {
            const std::string text = ini.get("Subtitles", key, "");
            return text.empty() ? fallback : std::clamp(std::atoi(text.c_str()), lo, hi);
        }

        // ---- the cue files ----------------------------------------------------------------------------------------
        struct Cue
        {
            int begin = 0, end = 0;
            std::string speaker, text;
        };
        struct Track
        {
            std::string kind;
            std::vector<Cue> cues;
        };
        struct Library
        {
            std::map<std::string, Track> tracks;
            std::map<unsigned, Track *> streams;      // by first disc sector
            std::map<std::string, Track *> samples;   // by the sample's signature (128 hex digits)

            void load(const fs::path &dir)
            {
                std::ifstream index(dir / "audio.tsv");
                std::string key, kind, signature;
                unsigned sector = 0;
                while (index >> key >> kind >> sector >> signature)
                {
                    Track &track = tracks[key];
                    track.kind = kind;
                    if (kind == "sample")
                    {
                        if (signature.size() == 128)
                            samples[signature] = &track;
                    }
                    else
                        streams[sector] = &track;
                }
                std::ifstream input(dir / "subtitles_en.tsv");
                for (std::string line; std::getline(input, line);)
                {
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    std::istringstream fields(line);
                    Cue cue;
                    if (!std::getline(fields, key, '\t') || !(fields >> cue.begin >> cue.end) || fields.get() != '\t' ||
                        !std::getline(fields, cue.speaker, '\t') || !std::getline(fields, cue.text))
                        continue;
                    for (size_t pos; (pos = cue.text.find("\\n")) != std::string::npos;)
                        cue.text.replace(pos, 2, "\n");
                    auto it = tracks.find(key);
                    if (it != tracks.end() && cue.end > cue.begin)
                        it->second.cues.push_back(std::move(cue));
                }
                unsigned eventTracks = 0, movieTracks = 0, eventCues = 0, movieCues = 0, sampleCues = 0;
                for (auto &[id, t] : tracks)
                {
                    std::sort(t.cues.begin(), t.cues.end(), [](const Cue &a, const Cue &b) { return a.begin < b.begin; });
                    if (t.kind == "event")
                        ++eventTracks, eventCues += unsigned(t.cues.size());
                    else if (t.kind == "movie")
                        ++movieTracks, movieCues += unsigned(t.cues.size());
                    else if (t.kind == "sample")
                        sampleCues += unsigned(t.cues.size());
                }
                KM_INFO(Game, "subtitles: " << dir.string() << ": " << tracks.size() << " tracks; cutscenes " << eventTracks << "/"
                                            << eventCues << " cues, movies " << movieTracks << "/" << movieCues << ", sounds "
                                            << samples.size() << "/" << sampleCues);
            }
        };

        // The play folder's subtitles/ (the player's own, or a newer export) wins over the shipped ones.
        Library &library()
        {
            static Library lib = []
            {
                Library l;
                for (const fs::path &dir : {g_exeDir / "subtitles", paths::resources() / "subtitles"})
                {
                    std::error_code ec;
                    if (!dir.empty() && fs::exists(dir / "audio.tsv", ec) && fs::exists(dir / "subtitles_en.tsv", ec))
                    {
                        l.load(dir);
                        return l;
                    }
                }
                KM_WARN(Game, "subtitles: no audio.tsv / subtitles_en.tsv in subtitles/ or resources/subtitles/");
                return l;
            }();
            return lib;
        }

        // ---- playing and drawing (the render thread, at each present) --------------------------------------------
        struct Playing
        {
            Track *track;
            double start;
            uint32_t spatialHandle;
            bool authoritative = false;
        };
        struct Rect
        {
            float x, y, width, height;
        };

        constexpr uint32_t rgba(int r, int g, int b, float a)
        {
            return uint32_t(r) | uint32_t(g) << 8 | uint32_t(b) << 16 | uint32_t(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f) << 24;
        }

        bool cinematic(const Track *t) { return t->kind == "event" || t->kind == "movie"; }

        void draw(const host_ui::CaptionCanvas &canvas)
        {
            Library &lib = library();
            static std::vector<Playing> playing;
            static std::vector<ps2x::captions::Event> events;
            static auto last = std::chrono::steady_clock::now();
            static double clock = 0;
            const auto now = std::chrono::steady_clock::now();
            // A stall (a loading hitch, the window dragged) doesn't run the lines ahead of the voices.
            clock += std::min(std::chrono::duration<double, std::milli>(now - last).count(), 250.0);
            last = now;

            events.clear();
            ps2x::captions::Anchors anchors;
            {
                std::lock_guard lock(ps2x::captions::guard);
                events.swap(ps2x::captions::pending);
                if (g_aboveSource && ps2x::captions::SpatialClock::now() - ps2x::captions::spatialUpdated < std::chrono::milliseconds(500))
                    anchors = ps2x::captions::anchors;
            }
            using ps2x::captions::Origin;
            std::erase_if(playing, [&](const Playing &p) { return clock - p.start >= p.track->cues.back().end; });

            // The cutscene track picked last, kept after its last line: the disc's buffered reads of it again must not
            // start a finished line over or restart its clock.
            static Track *activeEvent = nullptr;
            static bool directEvent = false, activeMovie = false;
            for (const auto &e : events)
            {
                Track *track = nullptr;
                if (e.stopMovie || e.origin == Origin::EventStop)
                {
                    if (e.stopMovie)
                        activeMovie = false;
                    else
                        activeEvent = nullptr, directEvent = false;
                    std::erase_if(playing, [&](const Playing &p) { return p.track->kind == (e.stopMovie ? "movie" : "event"); });
                    continue;
                }
                if (e.sectors)
                {
                    auto it = lib.streams.lower_bound(e.lba);
                    if (it == lib.streams.end() || it->first - e.lba >= e.sectors)
                    {
                        if (e.origin != Origin::Read)
                            KM_INFO(Game, "subtitles: no track at the " << (e.origin == Origin::MovieStart ? "movie" : "ADX")
                                                                         << " start, sector " << e.lba);
                        continue;
                    }
                    if (e.origin == Origin::Read && std::next(it) != lib.streams.end() && std::next(it)->first - e.lba < e.sectors)
                        continue; // a bulk read spanning several tracks
                    track = it->second;
                    if (e.origin == Origin::MovieStart && track->kind != "movie")
                        continue;
                    if (e.origin == Origin::AdxStart && track->kind == "movie")
                        continue;
                    // A movie's buffering is not its playback: the first picture starts its clock.
                    if (e.origin == Origin::Read && track->kind == "movie")
                        continue;
                    if (track->kind == "event")
                    {
                        if (e.origin == Origin::Read)
                        {
                            if (activeMovie || directEvent || activeEvent == track || it->first != e.lba)
                                continue;
                        }
                        else if (activeMovie)
                            continue;
                        activeEvent = track;
                        directEvent = e.origin == Origin::AdxStart;
                    }
                    if (e.origin == Origin::MovieStart)
                        activeMovie = true, activeEvent = nullptr, directEvent = false;
                    if (cinematic(track))
                        KM_INFO(Game, "subtitles: " << track->kind << " at sector " << e.lba << ", " << track->cues.size() << " lines ("
                                                    << (e.origin == Origin::Read ? "disc read" : "playback start") << ")");
                }
                else
                {
                    std::string signature;
                    signature.reserve(128);
                    for (unsigned char byte : e.sample)
                    {
                        constexpr char digits[] = "0123456789abcdef";
                        signature += digits[byte >> 4];
                        signature += digits[byte & 15];
                    }
                    auto it = lib.samples.find(signature);
                    if (it == lib.samples.end())
                        continue;
                    track = it->second;
                }
                const auto sameSource = [&](const Playing &p) { return p.track == track && p.spatialHandle == e.spatialHandle; };
                if (e.origin == Origin::Read && std::any_of(playing.begin(), playing.end(), [&](const Playing &p) {
                        return sameSource(p) && (p.authoritative || clock - p.start < 1200 || track->kind != "sample");
                    }))
                    continue;
                std::erase_if(playing, [&](const Playing &p) {
                    return sameSource(p) || (cinematic(track) && cinematic(p.track)) || (track->kind == "music" && p.track->kind == "music");
                });
                if (!track->cues.empty())
                    playing.push_back({track, clock, e.spatialHandle, e.origin != Origin::Read});
            }

            const float vx = canvas.x0, vy = canvas.y0, vw = canvas.x1 - canvas.x0, vh = canvas.y1 - canvas.y0;
            if (vw < 20 || vh < 20)
                return;
            const std::string body = (paths::resources() / "fonts" / "Roboto-Regular.ttf").string();
            const std::string heading = (paths::resources() / "fonts" / "ArchivoNarrow-SemiBold.ttf").string();
            const float top = vy + vh * .025f;
            float bottom = vy + vh * .91f;
            std::vector<Rect> occupied;
            const auto overlaps = [](Rect a, Rect b) {
                return a.x < b.x + b.width && a.x + a.width > b.x && a.y < b.y + b.height && a.y + a.height > b.y;
            };
            const auto avoidOverlap = [&](float x, float y, float half, float height, float gap) {
                // Each collision moves y strictly up, so occupied.size() moves at most.
                for (size_t attempt = 0; attempt < occupied.size(); ++attempt)
                {
                    auto it = std::find_if(occupied.begin(), occupied.end(),
                                           [&](Rect r) { return overlaps({x - half, y, 2 * half, height}, r); });
                    if (it == occupied.end())
                        break;
                    y = it->y - height - gap;
                }
                return y;
            };
            const int ivory[3] = {255, 235, 199}, ember[3] = {255, 143, 66};
            int shown = 0;
            // Dialogue goes first, then the voices heard in play, then sounds and music.
            for (int priority = 0; priority < 3; priority++)
                for (auto it = playing.rbegin(); it != playing.rend(); ++it)
                {
                    const int elapsed = int(clock - it->start);
                    for (const Cue &cue : it->track->cues)
                    {
                        if (elapsed < cue.begin || elapsed >= cue.end)
                            continue;
                        const bool music = cue.speaker == "*music", fx = cue.speaker == "*";
                        if (priority != (music || fx ? 2 : cinematic(it->track) ? 0 : 1))
                            continue;
                        if (!(music ? g_music.load() : fx ? g_effects.load() : g_subtitles.load()))
                            continue;
                        const std::string name = (!music && !fx && g_names) ? cue.speaker : std::string{};
                        float size = std::max(16.f, vh * .032f) * float(g_textSize) / 100.f;
                        float width = std::max(canvas.measure(body.c_str(), cue.text.c_str(), size),
                                               name.empty() ? 0.f : canvas.measure(heading.c_str(), name.c_str(), size * .85f));
                        if (width > vw * .85f)
                        {
                            size *= vw * .85f / width;
                            width = vw * .85f;
                        }
                        const float label = name.empty() ? 0.f : size;
                        const float height = size * (1.5f + 1.15f * float(std::count(cue.text.begin(), cue.text.end(), '\n'))) + label;
                        const float half = std::min(vw * .49f, width * .5f + size * .65f);
                        float x = vx + vw * .5f, y = bottom - height;
                        bool anchored = false;
                        const auto anchor = anchors.find(it->spatialHandle);
                        if (!music && it->track->kind == "sample" && anchor != anchors.end())
                        {
                            x = std::clamp(vx + anchor->second.x * vw, vx + half, vx + vw - half);
                            y = vy + anchor->second.y * vh - height - size * .35f;
                            // Overlapping callouts stack upward rather than cover each other.
                            y = avoidOverlap(x, y, half, height, size * .2f);
                            anchored = y >= top;
                        }
                        if (!anchored)
                        {
                            x = vx + vw * .5f;
                            y = avoidOverlap(x, bottom - height, half, height, size * .2f);
                            if (y < top)
                                continue;
                            bottom = y - size * .2f;
                        }
                        occupied.push_back({x - half, y, 2 * half, height});
                        const float alpha = std::min({1.f, (elapsed - cue.begin) / 85.f, (cue.end - elapsed) / 150.f});
                        canvas.rect(x - half, y, x + half, y + height, rgba(27, 3, 3, alpha * float(g_background) / 100.f));
                        canvas.rect(x - half, y, x - half + 3.f, y + height, rgba(ember[0], ember[1], ember[2], alpha));
                        const auto centre = [&](const std::string &font, const std::string &text, float fontSize, const int *colour) {
                            const float left = x - canvas.measure(font.c_str(), text.c_str(), fontSize) * .5f;
                            canvas.text(font.c_str(), text.c_str(), left + 1, y + size * .2f + 2, fontSize, rgba(0, 0, 0, alpha));
                            canvas.text(font.c_str(), text.c_str(), left, y + size * .2f, fontSize,
                                        rgba(colour[0], colour[1], colour[2], alpha));
                        };
                        if (!name.empty())
                        {
                            centre(heading, name, size * .85f, ember);
                            y += label;
                        }
                        std::istringstream lines(cue.text);
                        for (std::string line; std::getline(lines, line); y += size * 1.15f)
                            centre(body, line, size, music || fx ? ember : ivory);
                        if (++shown == 3)
                            return;
                    }
                }
        }
    } // namespace

    void applySettings(const IniFile &ini)
    {
        g_subtitles = ini.getBool("Subtitles", "Subtitles", true);
        g_names = ini.getBool("Subtitles", "SpeakerNames", true);
        g_aboveSource = ini.get("Subtitles", "Position", "bottom") == "source";
        g_effects = ini.getBool("Subtitles", "SoundCaptions", false);
        g_music = ini.getBool("Subtitles", "MusicCaptions", false);
        g_textSize = clampedInt(ini, "TextSize", 100, 50, 200);
        g_background = clampedInt(ini, "Background", 75, 0, 100);
    }

    void install(PS2Runtime &runtime, const fs::path &exeDir)
    {
        g_exeDir = exeDir;
        IniFile ini;
        if (ini.load(exeDir / "GHR.ini"))
            applySettings(ini);
        library(); // read the files now, not at the first present

        FunctionHooks &hooks = FunctionHooks::instance();
        // SdeVoiceOrderMake: the sound driver's voice table goes to the IOP; the voices' places in the world with it.
        if (runtime.hasFunction(0x37ce20))
            hooks.observeEntry(0x37ce20, "captions_world_emitters",
                               [](uint8_t *ram, R5900Context *, PS2Runtime *) { caption_spatial::publish(ram); });
        // An ADX from a registered disc partition (a1 partition, a2 file): the game asking for that clip, unlike the
        // disc's read-ahead.
        if (runtime.hasFunction(0x32da28))
            hooks.observeEntry(0x32da28, "captions_adx_start", [](uint8_t *ram, R5900Context *ctx, PS2Runtime *) {
                const uint32_t handle = getRegU32(ctx, 4), partition = getRegU32(ctx, 5), file = getRegU32(ctx, 6);
                const auto lba = handle ? caption_adx::resolve(ram, partition, file) : std::nullopt;
                KM_INFO(Game, "subtitles: ADX start (handle 0x" << std::hex << handle << std::dec << ", partition " << partition
                                                               << ", file " << file << ") -> "
                                                               << (lba ? "sector " + std::to_string(*lba) : std::string("unresolved")));
                if (lba)
                {
                    ps2x::captions::Event e{*lba, 1};
                    e.origin = ps2x::captions::Origin::AdxStart;
                    ps2x::captions::push(e);
                }
            });
        // cEvent_endPlay: the cutscene is over (or skipped).
        if (runtime.hasFunction(0x297128))
            hooks.observeEntry(0x297128, "captions_event_end", [](uint8_t *, R5900Context *, PS2Runtime *) {
                KM_INFO(Game, "subtitles: cutscene end");
                ps2x::captions::Event e;
                e.origin = ps2x::captions::Origin::EventStop;
                ps2x::captions::push(e);
            });
        KM_INFO(Game, "subtitles: hooks: voice table " << runtime.hasFunction(0x37ce20) << ", ADX start "
                                                       << runtime.hasFunction(0x32da28) << ", cutscene end " << runtime.hasFunction(0x297128));
        host_ui::SetCaptionDraw(&draw);
    }
} // namespace kamite::captions
