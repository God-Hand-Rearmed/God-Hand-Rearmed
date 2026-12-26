#include "kamite/native/sun_flare.h"

#include "kamite/function_hooks.h"
#include "kamite/native/screen_draws.h"
#if KAMITE_HAS_GPU
#include "kamite/render/gpu/gpu.h"
#endif

#include "ps2_runtime.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace kamite::native::sun_flare
{
#if KAMITE_HAS_GPU
    namespace
    {
        constexpr uint32_t kFunction = 0x2F1758u;
        // The flare's own update (func_002F12B8) writes the sun's place in the picture (x, y, z; z is used up here), its depth as
        // the depth buffer holds it, that it asks, and how many places beside the sun to look at. It takes back whether the sun is
        // seen and how bright the flare is (0..1; it dims by 0.05 an update itself while the sun isn't seen).
        constexpr uint32_t kPlace = 0x61B660u, kAsks = 0x61B670u, kDepth = 0x61B672u, kBeside = 0x61B674u;
        constexpr uint32_t kSeen = 0x3C3BB0u, kBrightness = 0x3C3BB4u;
        constexpr std::array<int32_t, 6> kOffsets = {-2, 2, -5, 5, -8, 7}; // 0x44EC60: the places beside the sun, in pixels

        template <class T>
        T read(const uint8_t *ram, uint32_t at)
        {
            T v;
            std::memcpy(&v, ram + at, sizeof(v));
            return v;
        }
        template <class T>
        void write(uint8_t *ram, uint32_t at, T v)
        {
            std::memcpy(ram + at, &v, sizeof(v));
        }

        struct Question
        {
            uint32_t asked = 0u;            // as packed; 0: none
            uint32_t frame = 0u;            // the pictures started before it
            int32_t left = 0, sun = 0;      // the first pixel read, the sun's among them (under 0 at the screen's left edge)
            uint32_t depth = 0u;
            float z = 0.0f;
            int32_t beside = 0;
        };
        // The game's thread's own
        std::array<Question, 8> g_questions; // the last ones of the flare that is on, by number
        uint32_t g_number = 0u, g_next = 0u, g_frame = 0u;
        PS2Runtime::RecompiledFunction g_game = nullptr;
        bool g_replaying = false;

        // The game's sum (0x2F1964 - 0x2F1A48). A larger depth is nearer.
        void look(uint8_t *ram, const Question &q, const uint16_t (&depth)[kPixels])
        {
            // The sun in the picture's first 8 pixels: the nearest pixel there is. (The PS2 read what lies before its buffer, its own
            // numbers, as depths: the flare flashed through a wall there.)
            const auto at = [&](int32_t i) -> uint32_t { return depth[std::clamp(i, 0, static_cast<int32_t>(kPixels) - 1)]; };
            if (q.depth < at(q.sun))
                return;
            float brightness = read<float>(ram, kBrightness) + 0.2f;
            if (1.0f < brightness)
                brightness = 1.0f;
            for (int32_t i = 0; i < std::min(q.beside, static_cast<int32_t>(kOffsets.size())); ++i)
            {
                const int32_t pixel = q.sun + kOffsets[static_cast<size_t>(i)], past = q.left - pixel;
                if (past >= 0 && past <= 0x200 && q.z < static_cast<float>(at(pixel)))
                    brightness -= 0.02f;
            }
            write<uint8_t>(ram, kSeen, 1u);
            write(ram, kBrightness, brightness);
        }

        // The newest answer's question, among this flare's; none: nullptr
        const Question *answered(PS2Runtime *runtime, uint16_t (&depth)[kPixels])
        {
            const Question &last = g_questions[g_number % g_questions.size()];
            if (last.asked == 0u || g_frame - last.frame != 1u) // a flare that just came on, or wasn't asked about at the last picture
            {
                g_questions = {};
                return nullptr;
            }
            uint32_t answer = kamite::gpu::SunDepth(depth);
            if (g_replaying && answer != last.asked)
            {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                while (answer != last.asked && std::chrono::steady_clock::now() < until)
                {
                    runtime->gs().consumeLocalToHostBytes(nullptr, 0u); // hands the frame list so far to the renderer
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                    answer = kamite::gpu::SunDepth(depth);
                }
                if (answer != last.asked)
                {
                    std::fprintf(stderr, "[sun-flare] no answer in 20 s: the replay goes on without waiting for them\n");
                    g_replaying = false;
                }
            }
            for (const Question &q : g_questions)
                if (q.asked != 0u && q.asked == answer)
                    return &q;
            return nullptr;
        }

        void entry(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (ctx->pc != kFunction || !screen_draws::drawn()) // (a state saved while the PS2's way waited goes on that way)
                return g_game(rdram, ctx, runtime);
            const float x = read<float>(rdram, kPlace), y = read<float>(rdram, kPlace + 4u), z = read<float>(rdram, kPlace + 8u);
            write<uint8_t>(rdram, kAsks, 0u);
            write<uint8_t>(rdram, kSeen, 0u);
            write(rdram, kPlace + 8u, -1.0f);
            ctx->pc = getRegU32(ctx, 31);
            if (!(1.0f < x && x < 511.0f && 1.0f < y && y < 447.0f && 0.0f < z))
                return;
            uint16_t depth[kPixels] = {};
            if (const Question *const q = answered(runtime, depth))
                look(rdram, *q, depth);
            const int32_t first = static_cast<int32_t>(x - 16.0f);
            Question &q = g_questions[++g_number % g_questions.size()];
            q.left = std::max(first, 0), q.sun = 8 + std::min(first, 0);
            q.asked = g_next = pack(g_number, static_cast<uint32_t>(q.left), static_cast<uint32_t>(y));
            q.frame = g_frame;
            q.depth = read<uint16_t>(rdram, kDepth), q.z = z, q.beside = read<int32_t>(rdram, kBeside);
        }
    }

    void install(bool replaying)
    {
        g_replaying = replaying;
        g_game = FunctionHooks::instance().replaceBehindObservers(kFunction, "func_002F1758 (is the sun hidden)", &entry,
                                                                 ReplacementStatus::Native, "the flare's question goes with the clear");
    }

    uint32_t takeQuestion()
    {
        ++g_frame;
        return std::exchange(g_next, 0u);
    }
#else
    void install(bool) {}
    uint32_t takeQuestion() { return 0u; }
#endif
}
