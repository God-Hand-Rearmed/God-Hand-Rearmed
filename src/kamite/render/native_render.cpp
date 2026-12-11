#include "kamite/render/native_render.h"

#include "kamite/native/effect_draws.h"
#include "kamite/native/hud_draws.h"
#include "kamite/native/screen_draws.h"

#if KAMITE_HAS_GPU
#include "kamite/render/gpu/gpu.h"
#endif
#include "runtime/gs/gs_frame_list.h"
#include "runtime/gs/gs_pcsx2_backend.h"
#include "runtime/ps2_vu1_hooks.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

bool ps2xGsGifContinuationEnabled(); // gs/gs_frontend.cpp: an IMAGE tag and its data as two GIF packets (the 2D's uploads)

namespace kamite::render::native_render
{
    namespace
    {
        bool g_shadow = false; // the diff (dev builds)
        bool g_live = false;   // the checked classes drawn natively (rung5-map.md "Live grilled" Q10)
#if !defined(KAMITE_RELEASE)
        std::string g_reportPath;
        std::string g_reportBase; // <case>.<rate>: build 1d's PNGs
#endif
    }

    void begin(bool devReplay)
    {
        // KAMITE_NATIVE_RENDER (the live grill's Q10): live or unset = live everywhere (K, Dec 5: play too, from the
        // characters milestone on); shadow = the diff (dev builds); 0 = GS-only. pcsx2gs draws natively only on Vulkan:
        // with Direct3D 11 (PS2X_PCSX2_API=dx11) the GS draws everything and no records are made.
        const char *value = std::getenv("KAMITE_NATIVE_RENDER");
        const std::string mode = value ? value : "";
        const char *api = std::getenv("PS2X_PCSX2_API");
        const bool dx11 = api && std::string(api) == "dx11";
        g_live = (mode == "live" || mode.empty()) && !dx11;
#if !defined(KAMITE_RELEASE)
        g_shadow = mode == "shadow";
#endif
        ps2x::vu1hooks::setNativeDrawTransport(g_shadow || g_live);
        if ((g_shadow || g_live) && GSPcsx2Backend::Requested())
            GSPcsx2Backend::SetOption("native_render", g_shadow ? "shadow" : "live");
        // Step 6 (rung5-map.md "6a map", "6b built"; K's AB of af69ba8 proved it, Dec 6): the side packets go alone and the
        // GS side applies each record itself
        ps2x::vu1hooks::setNativeDrawOmit(g_live && GSPcsx2Backend::Requested());
        // The swap's step 2 (the tech deck's swap-plan.md "Step 2 built"): the AOT's PATH1 packets read into records too,
        // so the GS draws none itself. Off until the native draw of the batches it hands over matches the GS's (the
        // crates in Conchita / Demon Shannon: 1 off in a few pixels); KAMITE_NATIVE_READ=1 turns it on (dev)
        const char *read = std::getenv("KAMITE_NATIVE_READ");
        ps2x::vu1hooks::setNativeDrawRead(g_live && read && *read == '1');
        native::effect_draws::enable((g_shadow || g_live) && GSPcsx2Backend::Requested(), g_live); // the effects rung
        (void)devReplay; // the same in play and dev replays
        // the 2D / HUD rung (K's runs of 621c5a2, eccd961 and 5df29e4 proved it, Dec 7)
        if ((g_shadow || g_live) && GSPcsx2Backend::Requested())
            GSPcsx2Backend::SetOption("native_quads", "1");
        native::hud_draws::enable(ps2xGsGifContinuationEnabled());
        native::screen_draws::enable(g_live); // the screen-copies rung (the tech deck's claude/copies-map.md)
        // The swap's step 1 (the tech deck's claude/swap-plan.md "Step 1's speed"): the live draws' textures from the port's
        // own cache wherever live draws are (K, Dec 9, after his AB of bc3e58c: no measurable cost); its timers only where a
        // render.txt is written (report())
        if (g_live && GSPcsx2Backend::Requested())
            GSPcsx2Backend::SetOption("native_textures", "2");
        if (!mode.empty() || g_live)
            std::fprintf(stderr, "[native] render: %s (KAMITE_NATIVE_RENDER=%s)\n",
                         g_shadow ? "shadow" : g_live ? "live" : "off", mode.empty() ? "unset" : mode.c_str());
#if !defined(KAMITE_RELEASE)
        // The characters' depth-only pass (rung5-map.md "Characters C2"; a GHR.ini [Runtime] line to bisect a picture):
        // KAMITE_NATIVE_NO_RT=0 hands every live draw with no colour target back to the GS
        const char *noRt = std::getenv("KAMITE_NATIVE_NO_RT");
        if (g_live && noRt && *noRt == '0' && GSPcsx2Backend::Requested())
        {
            GSPcsx2Backend::SetOption("native_no_rt", "0");
            std::fprintf(stderr, "[native] no colour target: to the GS (KAMITE_NATIVE_NO_RT=0)\n");
        }
#endif
    }

#if !defined(KAMITE_RELEASE)
    void report(const char *outputBase)
    {
        if (outputBase && *outputBase)
        {
            g_reportBase = outputBase;
            g_reportPath = g_reportBase + ".render.txt";
            // The live grill's picture digest (rung5-map.md "Live grilled" Q5 (c)): every frame's output hashed in a
            // replay, written as <case>.<rate>.pic.bin (end()); GS-only replays too (K, Dec 4: =0 is batching's picture
            // reference and its GS-thread baseline, paying the same digest)
            if (GSPcsx2Backend::Requested())
            {
                GSPcsx2Backend::SetOption("native_picture", "1");
                // live's per-draw dev checks: dev replays only (K, Dec 4); play never pays them. KAMITE_NATIVE_CHECKS=0:
                // off in a replay too, so a speed run measures play's code (Replay-Cases-AB.cmd)
                const char *checks = std::getenv("KAMITE_NATIVE_CHECKS");
                const bool checks_off = checks && *checks == '0';
                GSPcsx2Backend::SetOption("native_checks", g_live && !checks_off ? "1" : "0");
                // The swap's step 2 (the tech deck's claude/swap-plan.md "Step 2"): the frame of our own, built by the
                // GS front end and checked against every primitive the GS draws (render.txt "frame list"); dev replays
                // with live's checks only. KAMITE_FRAME_LIST=0 turns it off.
                const char *frameList = std::getenv("KAMITE_FRAME_LIST");
                const bool frameOn = g_live && !checks_off && !(frameList && *frameList == '0');
                GSPcsx2Backend::SetOption("frame_check", frameOn ? "1" : "0");
                ps2x::gs::frame::enable(frameOn);
                std::fprintf(stderr, "[native] frame list: %s\n", frameOn ? "built + checked" : "off");
#if KAMITE_HAS_GPU
                // The swap's step 3 (claude/swap-plan.md "Step 3 part 2"): the new renderer draws the frame list beside the GS on
                // SDL_GPU, its every picture hashed as the GS's (render.txt "gpu"; <case>.<rate>.gpupic.bin); KAMITE_GPU_CHECK=1
                kamite::gpu::Begin(g_reportBase);
#endif
                // The swap's step 1 (the tech deck's claude/swap-plan.md "Step 1 built"): the live native draws' textures
                // from the port's own cache (render.txt "own textures", timed here only); KAMITE_NATIVE_TEXTURES=0 off, 1 the
                // check against the GS cache's answers, 2 live (the default wherever live draws are, play too: begin())
                const char *textures = std::getenv("KAMITE_NATIVE_TEXTURES");
                const char *texMode = textures && *textures ? textures : (g_live ? "2" : "0");
                GSPcsx2Backend::SetOption("native_textures", texMode);
                GSPcsx2Backend::SetOption("native_textures_timed", "1");
                std::fprintf(stderr, "[native] own textures: %s\n", texMode); // tools/perf/ab.py --textures tells the runs apart by it
                // The picture dump (rung5-map.md "The picture dump"; Replay-Picture-Dump.cmd): KAMITE_PIC_DUMP names a
                // list file of "<case file>.<rate>: frames" lines; this replay's frames are saved as
                // <case>.<rate>.pic.<frame>.png
                const char *list = std::getenv("KAMITE_PIC_DUMP");
                std::FILE *file = list && *list ? std::fopen(list, "r") : nullptr;
                if (file)
                {
                    const std::string name = g_reportBase.substr(g_reportBase.find_last_of("/\\") + 1);
                    const auto lower = [](std::string s)
                    {
                        for (char &c : s)
                            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        return s;
                    };
                    char line[4096];
                    while (std::fgets(line, sizeof(line), file))
                    {
                        line[std::strcspn(line, "\r\n")] = '\0';
                        const char *colon = std::strchr(line, ':');
                        if (line[0] == '#' || !colon || lower(std::string(line, static_cast<size_t>(colon - line))) != lower(name))
                            continue;
                        GSPcsx2Backend::SetOption("native_picture_dump", colon + 1);
                        std::fprintf(stderr, "[native] picture dump: %s:%s\n", name.c_str(), colon + 1);
                        break;
                    }
                    std::fclose(file);
                }
            }
        }
    }

    void end()
    {
        if (g_reportPath.empty())
            return;
        std::FILE *file = std::fopen(g_reportPath.c_str(), "w");
        if (!file)
            return;
        using namespace ps2x::vu1hooks;
        std::fprintf(file, "sent %llu (scenery %llu, characters %llu, specular %llu, clip %llu), cut by the near-geometry filter %llu "
                           "(scenery %llu, characters %llu, specular %llu, clip %llu)\n",
                     static_cast<unsigned long long>(nativeDrawsSent()), static_cast<unsigned long long>(nativeDrawsSentBy(kNativeDrawScenery)),
                     static_cast<unsigned long long>(nativeDrawsSentBy(kNativeDrawCharacter)),
                     static_cast<unsigned long long>(nativeDrawsSentBy(kNativeDrawCharacterSpecular)),
                     static_cast<unsigned long long>(nativeDrawsSentBy(kNativeDrawClipScenery)),
                     static_cast<unsigned long long>(nativeDrawsCut()), static_cast<unsigned long long>(nativeDrawsCutBy(kNativeDrawScenery)),
                     static_cast<unsigned long long>(nativeDrawsCutBy(kNativeDrawCharacter)),
                     static_cast<unsigned long long>(nativeDrawsCutBy(kNativeDrawCharacterSpecular)),
                     static_cast<unsigned long long>(nativeDrawsCutBy(kNativeDrawClipScenery)));
        std::fprintf(file, "packets omitted (step 6b: the record alone) %llu\n", static_cast<unsigned long long>(nativeDrawsOmitted()));
        std::fputs(nativeDrawsReport().c_str(), file);
        if (ps2x::gs::frame::on())
        {
            const ps2x::gs::frame::Stats f = ps2x::gs::frame::stats();
            std::fprintf(file, "frame list (step 2): %llu frames, draws %llu (ended by state %llu, transfer %llu, palette %llu, "
                               "screen op %llu, vsync %llu, reset %llu, read back %llu), primitives %llu (from records %llu, "
                               "packets %llu), vertices %llu; transfers %llu, palette loads %llu, screen ops %llu, resets %llu; "
                               "%llu bytes in %llu chunks; built in %.3f ms a frame\n",
                         static_cast<unsigned long long>(f.frames), static_cast<unsigned long long>(f.draws),
                         static_cast<unsigned long long>(f.endedBy[0]), static_cast<unsigned long long>(f.endedBy[1]),
                         static_cast<unsigned long long>(f.endedBy[2]), static_cast<unsigned long long>(f.endedBy[3]),
                         static_cast<unsigned long long>(f.endedBy[4]), static_cast<unsigned long long>(f.endedBy[5]),
                         static_cast<unsigned long long>(f.endedBy[6]), static_cast<unsigned long long>(f.primitives),
                         static_cast<unsigned long long>(f.fromRecords), static_cast<unsigned long long>(f.fromPackets),
                         static_cast<unsigned long long>(f.vertices), static_cast<unsigned long long>(f.transfers),
                         static_cast<unsigned long long>(f.palettes), static_cast<unsigned long long>(f.screens),
                         static_cast<unsigned long long>(f.resets), static_cast<unsigned long long>(f.bytes),
                         static_cast<unsigned long long>(f.chunks),
                         f.frames ? static_cast<double>(f.nanoseconds) / 1e6 / static_cast<double>(f.frames) : 0.0);
            std::fprintf(file, "frame list: read backs recorded where the GS reaches them: at the EE's read %llu, at the TRXDIR "
                               "(cached) %llu, never read from the GS %llu\n",
                         static_cast<unsigned long long>(f.readsAt[0]), static_cast<unsigned long long>(f.readsAt[1]),
                         static_cast<unsigned long long>(f.readsAt[2]));
            std::fprintf(file, "frame list: draws textured from a buffer drawn to before (render to texture) %llu",
                         static_cast<unsigned long long>(f.fromTarget));
            for (uint64_t i = 0; i < f.fromTarget && i < 8u; ++i)
                std::fprintf(file, "%s TEX0 %016llx on %s %016llx, drawing to FRAME %016llx", i ? ";" : ":",
                             static_cast<unsigned long long>(f.fromTargetSeen[i][0]),
                             (f.fromTargetSeen[i][1] >> 63) ? "ZBUF" : "FRAME",
                             static_cast<unsigned long long>(f.fromTargetSeen[i][1] & ~(1ull << 63)),
                             static_cast<unsigned long long>(f.fromTargetSeen[i][2]));
            std::fputc('\n', file);
            // step 3: the transfers' data and state loads the list carries; the census against the native model
            std::fprintf(file, "frame list (step 3): transfer data %llu pieces, %llu bytes; GS memory loads %llu\n",
                         static_cast<unsigned long long>(f.images), static_cast<unsigned long long>(f.imageBytes),
                         static_cast<unsigned long long>(f.memories));
            std::fprintf(file, "frame list census (step 3): draws inside the native model %llu (%llu primitives), outside %llu (%llu primitives)",
                         static_cast<unsigned long long>(f.inside), static_cast<unsigned long long>(f.insidePrims),
                         static_cast<unsigned long long>(f.outside), static_cast<unsigned long long>(f.outsidePrims));
            for (uint32_t k = 0; k < ps2x::gs::frame::C_COUNT; ++k)
                if (f.census[k])
                    std::fprintf(file, ", %s %llu", ps2x::gs::frame::kCensusNames[k], static_cast<unsigned long long>(f.census[k]));
            for (uint32_t i = 0; i < 8u && f.blendSeen[i]; ++i)
                std::fprintf(file, "%s ALPHA %u%u%u%u FIX %u: %llu", i ? ";" : "; blends outside:", f.blendSeen[i] & 3u,
                             (f.blendSeen[i] >> 2) & 3u, (f.blendSeen[i] >> 4) & 3u, (f.blendSeen[i] >> 6) & 3u,
                             (f.blendSeen[i] >> 8) & 0xFFu, static_cast<unsigned long long>(f.blendDraws[i]));
            std::fprintf(file, "; alpha-tested draws by AFAIL: keep %llu, frame only %llu, depth only %llu, RGB only %llu\n",
                         static_cast<unsigned long long>(f.afail[0]), static_cast<unsigned long long>(f.afail[1]),
                         static_cast<unsigned long long>(f.afail[2]), static_cast<unsigned long long>(f.afail[3]));
        }
        native::effect_draws::report(file);
        native::hud_draws::report(file);
        native::screen_draws::report(file);
        std::string text(size_t(1) << 20, '\0'); // the census can be long
        if (const uint32_t n = gsPcsx2NativeReport(text.data(), static_cast<uint32_t>(text.size())); n != 0u)
        {
            std::fwrite(text.data(), 1, n < text.size() ? n : text.size() - 1u, file);
            // the GS thread's CPU in the log too: an AB run's second replay rewrites render.txt (tools/perf/ab.py)
            const size_t at = text.find("GS thread CPU: ");
            if (at != std::string::npos)
                std::fprintf(stderr, "[native] %.*s\n", static_cast<int>(text.find('\n', at) - at), text.c_str() + at);
        }
        else
            std::fputs("pcsx2gs: no native draw report\n", file);
        // build 1d: the first native draws that differ from the GS's, as <case>.<rate>.render.<k>.{gs,native,diff}.png
        if (const uint32_t pngs = gsPcsx2NativeEvidence(g_reportBase.c_str()); pngs != 0u)
            std::fprintf(file, "evidence PNGs: %u (%s.render.<k>.gs / native / diff.png)\n", pngs, g_reportBase.c_str());
        std::fprintf(file, "picture digest: %u frames (%s.pic.bin)\n", gsPcsx2NativePictures(g_reportBase.c_str()),
                     g_reportBase.c_str());
#if KAMITE_HAS_GPU
        kamite::gpu::End(file);
#endif
        std::fclose(file);
    }
#endif
}
