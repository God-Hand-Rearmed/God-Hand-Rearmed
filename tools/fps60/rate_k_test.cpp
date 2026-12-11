// The frame-rate module's rules at k = 3, 4 and 8 (the k-generic pass, claude/k-generic-map.md "Proof"): the game runs
// only at k = 1 and 2, where the replays prove every rule; this checks what each rule does over the k updates of a 30
// FPS frame, on a fake RAM, against the 30 FPS frame it stands for. Not part of any game build.
//
// Build and run (from the repo root; tools/fps60/rate_k_test.sh does both):
//   g++ -std=c++20 -O1 -msse4.1 <the game's include flags> tools/fps60/rate_k_test.cpp -Wl,--unresolved-symbols=ignore-all
// The module's .cpp files are included whole; what they reference and the tests never reach (the scheduler, save
// states, the logger) is left unresolved.

#include "../../src/kamite/frame_patches.cpp"
#include "../../src/kamite/game/frame_rate.cpp"
#include "../../src/kamite/game/countdown_notes.cpp"
#include "../../src/kamite/game/step_hold.cpp"
#include "../../src/kamite/game/guest_call.cpp"
#include "kamite/cloth_pace.h"

#include <cstdio>
#include <xmmintrin.h>
#include <cstdlib>
#include <vector>

std::atomic<uint32_t> g_ps2xRateK{1u}; // the runtime's (ps2_runtime.cpp), set by rate::setK

namespace
{
    namespace rate = kamite::game::rate;
    namespace GameWork = kamite::game::GameWork;

    int g_failures = 0, g_checks = 0;
#define CHECK(cond, ...)                                                                                                    \
    do                                                                                                                      \
    {                                                                                                                       \
        ++g_checks;                                                                                                         \
        if (!(cond))                                                                                                        \
        {                                                                                                                   \
            ++g_failures;                                                                                                   \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);                                                     \
            std::printf(__VA_ARGS__);                                                                                       \
            std::printf("\n");                                                                                              \
        }                                                                                                                   \
    } while (0)

    std::vector<uint8_t> g_ram(PS2_RAM_SIZE + 0x100u);
    uint8_t *ram() { return g_ram.data(); }
    uint32_t rd(uint32_t at)
    {
        uint32_t v;
        std::memcpy(&v, ram() + (at & PS2_RAM_MASK), 4);
        return v;
    }
    void wr(uint32_t at, uint32_t v) { std::memcpy(ram() + (at & PS2_RAM_MASK), &v, 4); }
    constexpr uint32_t kCounter = GameWork::address(GameWork::kFrameCount);

    // The grid restarted so the coming update (counter c0 + 1) is a tick; returns that counter.
    uint32_t startGrid(uint32_t k, uint32_t c0 = 5000u)
    {
        rate::setK(k);
        wr(kCounter, c0);
        rate::restartGrid(ram());
        return c0 + 1u;
    }

    // ---- the grid ----
    void testGrid()
    {
        for (uint32_t k : {1u, 2u, 3u, 4u, 8u})
        {
            const uint32_t first = startGrid(k);
            const uint32_t g = k > 1u ? k : 2u; // the grid's own readers count as at 60 at k = 1
            for (uint32_t u = 0; u < 5u * g + 3u; ++u)
            {
                const uint32_t c = first + u;
                wr(kCounter, c);
                const uint32_t sub = k > 1u ? u % k : 0u;
                CHECK(rate::subStep(ram()) == sub, "k %u u %u sub %u", k, u, rate::subStep(ram()));
                CHECK(rate::tick(ram()) == (sub == 0u), "k %u u %u", k, u);
                CHECK(rate::oddHalf(ram()) == (u % g != 0u), "k %u u %u", k, u);
                for (uint32_t back = 0; back <= 2u * g; ++back)
                {
                    const bool want = back != 0u && back <= sub;
                    CHECK(rate::earlierThisFrame(c - back, c) == want, "k %u u %u back %u", k, u, back);
                }
            }
            // frame30 steps once every k updates (g at k = 1)
            wr(kCounter, first);
            const uint32_t at0 = rate::frame30(ram());
            for (uint32_t u = 0; u < 4u * g; ++u)
            {
                wr(kCounter, first + u);
                CHECK(rate::frame30(ram()) == at0 + u / g, "k %u u %u frame30 %u", k, u, rate::frame30(ram()));
            }
        }
        CHECK(rate::perUpdate() > 0.0f, "x");
        for (uint32_t k : {1u, 2u, 3u, 4u, 8u})
        {
            rate::setK(k);
            CHECK(rate::perUpdate() == 1.0f / static_cast<float>(k), "k %u perUpdate %a", k, static_cast<double>(rate::perUpdate()));
            CHECK(std::bit_cast<uint32_t>(rate::perUpdate()) != 0x3EAAAAAAu, "k %u: 1/3 rounded toward zero", k);
            for (uint32_t sub = 0; sub < k; ++sub) // shareTo: (sub + 1) / k, nearest; the last update's is 1, the first's perUpdate()
                CHECK(rate::shareTo(sub) == static_cast<float>(static_cast<double>(sub + 1u) / static_cast<double>(k)) &&
                          (sub + 1u < k || rate::shareTo(sub) == 1.0f) && (sub != 0u || rate::shareTo(sub) == rate::perUpdate()),
                      "k %u sub %u shareTo %a", k, sub, static_cast<double>(rate::shareTo(sub)));
        }
    }

    // ---- an exact countdown (countdownLoadExact / Handler::exactLoad): `if (n > 0) n--; else act` on every update, the act a
    // state change (the hold keeps the handler from running again in that frame). At 30: frame n0 acts. At k: the same 30 FPS
    // frame acts, on its tick, and n reads the 30 FPS value at every frame's end until then.
    void testExactCountdown()
    {
        constexpr uint32_t kAt = 0x500000u;
        for (uint32_t k : {2u, 3u, 4u, 8u})
            for (uint32_t n0 : {0u, 1u, 2u, 5u})
            {
                rate::countdown::state() = {};
                const uint32_t first = startGrid(k);
                wr(kAt, n0);
                int acted = -1;
                for (uint32_t u = 0; u < 10u * k && acted < 0; ++u)
                {
                    const uint32_t c = first + u;
                    wr(kCounter, c);
                    const bool held = rate::subStep(ram()) != 0u;
                    const uint32_t v = rate::countdown::load(rd(kAt), kAt, c, held, true);
                    if (v > 0u)
                        wr(kAt, v - 1u);
                    else
                    {
                        CHECK(!held, "k %u n0 %u: acted on update %u of frame %u", k, n0, u % k, u / k);
                        acted = static_cast<int>(u / k);
                    }
                    if (u % k == k - 1u && acted < 0) // the frame's end: n as at 30
                        CHECK(rd(kAt) == n0 - (u / k + 1u), "k %u n0 %u: n %u after frame %u", k, n0, rd(kAt), u / k);
                }
                CHECK(acted == static_cast<int>(n0), "k %u n0 %u: acted in frame %d", k, n0, acted);
            }
    }

    // ---- a guard (countdownGuard / Handler::guardLoad): a test `n > 0` of a countdown that steps on the tick after it ----
    void testGuard()
    {
        constexpr uint32_t kAt = 0x500100u;
        for (uint32_t k : {2u, 3u, 4u, 8u})
            for (int n0 : {0, 1, 3})
            {
                rate::countdown::state() = {};
                std::vector<bool> seen30;
                {
                    int n = n0;
                    for (int f = 0; f < 6; ++f)
                    {
                        seen30.push_back(n > 0);
                        if (n > 0)
                            --n;
                    }
                }
                const uint32_t first = startGrid(k);
                wr(kAt, static_cast<uint32_t>(n0));
                for (uint32_t u = 0; u < 6u * k; ++u)
                {
                    const uint32_t c = first + u;
                    wr(kCounter, c);
                    const bool held = rate::subStep(ram()) != 0u;
                    const int32_t v = rate::countdown::guard(static_cast<int32_t>(rd(kAt)), 1, kAt, c, held, true);
                    CHECK((v > 0) == seen30[u / k], "k %u n0 %d update %u of frame %u", k, n0, u % k, u / k);
                    if (!held && static_cast<int32_t>(rd(kAt)) > 0) // the decrement, on the tick, after the test
                        wr(kAt, rd(kAt) - 1u);
                }
            }
    }

    // ---- a toggle (toggleLoad): `if (window) { if (n) { n = 0; act } else n = 1; } else n = 1` ----
    void testToggle()
    {
        constexpr uint32_t kAt = 0x500200u;
        for (uint32_t k : {2u, 3u, 4u, 8u})
        {
            rate::toggle::state() = {};
            std::vector<int> acts30;
            {
                uint32_t n = 1;
                for (int f = 0; f < 12; ++f)
                {
                    const bool window = f >= 2 && f < 9;
                    if (window && n)
                        n = 0, acts30.push_back(f);
                    else
                        n = 1;
                }
            }
            const uint32_t first = startGrid(k);
            wr(kAt, 1u);
            std::vector<int> actsK;
            for (uint32_t u = 0; u < 12u * k; ++u)
            {
                const uint32_t c = first + u;
                wr(kCounter, c);
                const bool held = rate::subStep(ram()) != 0u;
                const int f = static_cast<int>(u / k);
                const bool window = f >= 2 && f < 9;
                if (window)
                {
                    const uint32_t v = rate::toggle::load(rd(kAt), kAt, c, held, true);
                    if (v)
                        wr(kAt, 0u), actsK.push_back(f);
                    else
                        wr(kAt, 1u);
                }
                else
                    wr(kAt, 1u);
            }
            CHECK(actsK == acts30, "k %u: %zu acts for %zu", k, actsK.size(), acts30.size());
        }
    }

    // ---- the step hold: a change the handler makes holds it to the 30 FPS frame's end ----
    struct Obj
    {
        uint32_t at = 0x600000u;
        uint32_t state() const { return rd(at + kamite::game::rate::hold::kState); }
        void setState(uint32_t s) const { wr(at + kamite::game::rate::hold::kState, s); }
    };
    // One dispatch the way the dispatchers make it (decide, begin, the handler or its hold, handlerEnd). `handler` runs
    // when not held and may change the state. Returns whether it was held.
    template <class Handler>
    rate::hold::Plan dispatch(const Obj &o, uint32_t c, Handler handler)
    {
        namespace hold = rate::hold;
        hold::Dispatch d;
        d.obj = o.at, d.state = o.state(), d.motion = 0u, d.counter = c, d.gene = false;
        const hold::Plan p = hold::decide(d);
        hold::begin(d, ram());
        if (!p.held)
            handler();
        hold::handlerEnd(ram());
        return p;
    }
    void testHold()
    {
        for (uint32_t k : {2u, 3u, 4u, 8u})
            for (uint32_t changeSub : {0u, 1u, 2u})
            {
                if (changeSub >= k)
                    continue;
                rate::hold::state() = {};
                const Obj o;
                o.setState(0x00010100u);
                const uint32_t first = startGrid(k);
                // the handler changes the state once, on update `changeSub` of frame 2
                const uint32_t changeAt = 2u * k + changeSub;
                for (uint32_t u = 0; u < 6u * k; ++u)
                {
                    const uint32_t c = first + u;
                    wr(kCounter, c);
                    rate::hold::frameStart(ram());
                    const rate::hold::Plan p = dispatch(o, c, [&] {
                        if (u == changeAt)
                            o.setState(0x00020100u);
                    });
                    const bool held = p.held;
                    // a held update repeats what the handler did on its frame's last update that ran (its record)
                    CHECK(!held || p.fromTick, "k %u change on update %u: update %u held without the record", k, changeSub, u % k);
                    // held: from the update after the change to the frame's end, never on a tick
                    const bool want = u > changeAt && u / k == changeAt / k;
                    CHECK(held == want, "k %u change on update %u: update %u of frame %u held %d", k, changeSub, u % k, u / k, held);
                }
            }
    }

    // ---- the cloth's picture steps (cloth_pace.h): at f = 1 and 0.5 the forms 30 / 60 FPS have always used, bit for bit ----
    void testClothPace()
    {
        namespace cp = kamite::cloth_pace;
        uint32_t seed = 12345u;
        const auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return static_cast<float>(seed >> 8) / 16777216.0f * 4.0f - 2.0f; };
        const auto same = [](float a, float b) { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); };
        for (int i = 0; i < 20000; ++i)
        {
            const float a = rnd(), b = rnd(), d = rnd() * 0.12f + 0.75f, kk = rnd() * 0.12f + 0.75f; // d, kk in (0.51, 0.99)
            for (bool display : {false, true})
            {
                // 60 FPS's forms before the k-generic pass
                const float g0 = a - b * (display ? 0.25f : 1.0f), s0 = (a + b) * (display ? 0.25f : 1.0f), p0 = a + b * (display ? 0.5f : 1.0f);
                const float d0 = display ? std::sqrt(std::max(d, 0.0f)) : d;
                const float k0 = (!display || kk >= 1.0f) ? kk : 1.0f - std::sqrt(std::max(1.0f - kk, 0.0f));
                const cp::Pace pace{true, display, 0.5f};
                CHECK(same(cp::gravity(a, b, display), g0) && same(cp::gravity(a, b, pace), g0), "gravity %d", display);
                CHECK(same(cp::swing(a, b, display), s0) && same(cp::swing(a, b, pace), s0), "swing %d", display);
                CHECK(same(cp::phase(a, b, display), p0) && same(cp::phase(a, b, pace), p0), "phase %d", display);
                CHECK(same(cp::damp(d, display), d0) && same(cp::damp(d, pace), d0), "damp %d", display);
                CHECK(same(cp::spring(kk, display), k0) && same(cp::spring(kk, pace), k0), "spring %d", display);
            }
            // j / k: gravity and swing x f^2, phase x f, damp d^f (k steps of 1 / k multiply to d), spring 1 - (1 - k)^f
            for (uint32_t k : {3u, 4u, 8u})
            {
                const float f = 1.0f / static_cast<float>(k);
                float dk = 1.0f, sk = 0.0f;
                for (uint32_t j = 0; j < k; ++j)
                    dk *= cp::damp(d, f), sk = 1.0f - (1.0f - sk) * (1.0f - cp::spring(kk, f));
                CHECK(std::fabs(dk - d) < 1e-5f, "damp^k %f %f", static_cast<double>(dk), static_cast<double>(d));
                CHECK(kk >= 1.0f || std::fabs(sk - kk) < 1e-5f, "spring k %f %f", static_cast<double>(sk), static_cast<double>(kk));
                CHECK(cp::gravity(0.0f, b, f) == 0.0f - b * (f * f) && cp::phase(a, b, f) == a + b * f, "forms k %u", k);
            }
        }
    }

    // ---- frame_patches.cpp's literal rules (batch 2): the hooks' own functions on a fake context, k updates against the 30
    // FPS frame's one ----
    R5900Context g_ctx{};
    R5900Context *ctx() { return &g_ctx; }
    bool near(float a, float b, float tol = 2e-5f) { return std::fabs(a - b) <= tol * std::max(1.0f, std::fabs(b)); }
    // Runs `update` once per update of `frames` 30 FPS frames at k (the counter on the grid) and once a frame at 30.
    template <class Update>
    void overFrames(uint32_t k, uint32_t frames, Update update)
    {
        const uint32_t first = startGrid(k);
        for (uint32_t u = 0; u < frames * k; ++u)
        {
            wr(kCounter, first + u);
            update(u);
        }
    }
    void testLiteralRules()
    {
        uint32_t seed = 777u;
        const auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return static_cast<float>(seed >> 8) / 16777216.0f; };
        for (uint32_t k : {2u, 3u, 4u, 8u})
            for (int trial = 0; trial < 200; ++trial)
            {
                const float c = rnd() * 4.0f - 2.0f, d = rnd() * 0.4f + 0.55f, t = rnd() * 10.0f - 5.0f, g = rnd() * 0.05f + 0.001f;
                const float x0 = rnd() * 10.0f - 5.0f, v0 = rnd() * 2.0f - 1.0f;
                // x += c (floatAddHalf, floatSubHalf, scrollHalf)
                {
                    float x = x0, y = x0, z = x0;
                    overFrames(k, 1u, [&](uint32_t) {
                        ctx()->f[1] = x, ctx()->f[2] = c, kamite::floatAddHalf<0, 1, 2>(ram(), ctx(), nullptr), x = ctx()->f[0];
                        ctx()->f[1] = y, ctx()->f[2] = c, kamite::floatSubHalf<0, 1, 2>(ram(), ctx(), nullptr), y = ctx()->f[0];
                        ctx()->f[1] = z, ctx()->f[2] = c, kamite::scrollHalf<0, 1, 2>(ram(), ctx(), nullptr), z = ctx()->f[0];
                    });
                    CHECK(near(x, x0 + c) && near(y, x0 - c) && near(z, x0 + c), "k %u add/sub %f %f", k, static_cast<double>(x), static_cast<double>(x0 + c));
                }
                // x *= d (mulRoot), x += (t - x) d (lerpRoot)
                {
                    float x = x0, y = x0;
                    overFrames(k, 3u, [&](uint32_t) {
                        ctx()->f[1] = x, ctx()->f[2] = d, kamite::mulRoot<0, 1, 2>(ram(), ctx(), nullptr), x = ctx()->f[0];
                        ctx()->f[1] = t - y, ctx()->f[2] = d, kamite::lerpRoot<0, 1, 2>(ram(), ctx(), nullptr), y = y + ctx()->f[0];
                    });
                    float x30 = x0, y30 = x0;
                    for (int f = 0; f < 3; ++f)
                        x30 *= d, y30 += (t - y30) * d;
                    CHECK(near(x, x30, 1e-4f) && near(y, y30, 1e-4f), "k %u mulRoot %f %f lerpRoot %f %f", k, static_cast<double>(x), static_cast<double>(x30), static_cast<double>(y), static_cast<double>(y30));
                }
                // x += v; v *= d (geomAdd + mulRoot), and the slide: v *= d; x += v (mulRoot + slideCopy, d a constant)
                {
                    float x = x0, v = v0;
                    overFrames(k, 3u, [&](uint32_t) {
                        ctx()->f[1] = x, ctx()->f[2] = v, ctx()->f[3] = d, kamite::geomAdd<0, 1, 2, 3>(ram(), ctx(), nullptr), x = ctx()->f[0];
                        ctx()->f[1] = v, ctx()->f[2] = d, kamite::mulRoot<0, 1, 2>(ram(), ctx(), nullptr), v = ctx()->f[0];
                    });
                    float x30 = x0, v30 = v0;
                    for (int f = 0; f < 3; ++f)
                        x30 += v30, v30 *= d;
                    CHECK(near(x, x30, 1e-4f) && near(v, v30, 1e-4f), "k %u geomAdd %f %f", k, static_cast<double>(x), static_cast<double>(x30));
                }
                {
                    constexpr uint32_t kD = 0x3F666666u; // 0.9
                    constexpr uint32_t kV = 0x500300u;
                    float x = x0, v = v0;
                    overFrames(k, 3u, [&](uint32_t) {
                        ctx()->f[1] = v, ctx()->f[2] = std::bit_cast<float>(kD), kamite::mulRoot<0, 1, 2>(ram(), ctx(), nullptr), v = ctx()->f[0];
                        wr(kV, std::bit_cast<uint32_t>(v));
                        SET_GPR_U32(ctx(), 4, kV);
                        kamite::slideCopy<5, 4, 0u, kD>(ram(), ctx(), nullptr), x += ctx()->f[5];
                    });
                    float x30 = x0, v30 = v0;
                    for (int f = 0; f < 3; ++f)
                        v30 *= std::bit_cast<float>(kD), x30 += v30;
                    CHECK(near(x, x30, 1e-4f) && near(v, v30, 1e-4f), "k %u slideCopy %f %f", k, static_cast<double>(x), static_cast<double>(x30));
                }
                // Gene's fall: v -= g, then y += v (geneFallSpeed, geneFallY; g at Gene +0x1604)
                {
                    constexpr uint32_t kGene = 0x510000u;
                    wr(kGene + 0x1604u, std::bit_cast<uint32_t>(g));
                    SET_GPR_U32(ctx(), 17, kGene);
                    float y = x0, v = v0;
                    overFrames(k, 4u, [&](uint32_t) {
                        ctx()->f[1] = v, ctx()->f[2] = g, kamite::geneFallSpeed<0, 1, 2>(ram(), ctx(), nullptr), v = ctx()->f[0];
                        ctx()->f[3] = y, ctx()->f[4] = v, kamite::geneFallY<3, 4>(ram(), ctx(), nullptr), y = ctx()->f[3];
                    });
                    float y30 = x0, v30 = v0;
                    for (int f = 0; f < 4; ++f)
                        v30 -= g, y30 += v30;
                    CHECK(near(y, y30, 1e-4f) && near(v, v30, 1e-4f), "k %u gene fall %f %f", k, static_cast<double>(y), static_cast<double>(y30));
                }
                // a launch: y += v, then v -= g (launchRise / launchFall: f1 y, f0 v, f2 g)
                {
                    float y = x0, v = v0;
                    overFrames(k, 4u, [&](uint32_t) {
                        ctx()->f[1] = y, ctx()->f[0] = v, ctx()->f[2] = g, kamite::launchRise(ram(), ctx(), nullptr), y = ctx()->f[1];
                        ctx()->f[0] = v, ctx()->f[2] = g, kamite::launchFall(ram(), ctx(), nullptr), v = ctx()->f[0];
                    });
                    float y30 = x0, v30 = v0;
                    for (int f = 0; f < 4; ++f)
                        y30 += v30, v30 -= g;
                    CHECK(near(y, y30, 1e-4f) && near(v, v30, 1e-4f), "k %u launch %f %f", k, static_cast<double>(y), static_cast<double>(y30));
                }
                // a whole step split over the frame (immSplit's form): the parts add up to the step, the tick the biggest
                for (int32_t step : {1, 2, 3, 5, 16, -3, -16, 255})
                {
                    int32_t sum = 0, tickPart = 0, most = INT32_MIN;
                    for (uint32_t sub = 0; sub < k; ++sub)
                    {
                        const int32_t part = kamite::splitPart(step, sub, k);
                        sum += part;
                        if (sub == 0u)
                            tickPart = part;
                        most = std::max(most, std::abs(part));
                    }
                    CHECK(sum == step && std::abs(tickPart) == most, "k %u split %d: sum %d tick %d", k, step, sum, tickPart);
                }
            }
        // k = 2: the split is Step - Step / 2 on the tick, Step / 2 on the second half (60 FPS's, before)
        for (int32_t step : {1, 3, 16, -3, -17})
            CHECK(kamite::splitPart(step, 0u, 2u) == step - step / 2 && kamite::splitPart(step, 1u, 2u) == step / 2, "k 2 split %d", step);
        // the task sleep: N >= 2 frames -> N k updates
        for (uint32_t k : {2u, 3u, 4u, 8u})
        {
            rate::setK(k);
            SET_GPR_U32(ctx(), 5, 25u);
            kamite::taskSleep(ram(), ctx(), nullptr);
            CHECK(GPR_U32(ctx(), 5) == 25u * k, "k %u sleep %u", k, GPR_U32(ctx(), 5));
        }
    }
}

namespace
{
    // ---- rate::perFrame, frames, between (batch 4: the natives' constants) ----
    uint32_t bitsOf(float f)
    {
        uint32_t b;
        std::memcpy(&b, &f, 4);
        return b;
    }
    void testPerFrame()
    {
        using rate::Per;
        struct Case
        {
            uint32_t c;
            Per rule;
            uint32_t at[6]; // k = 3..8: tools/fps60/k_constants.py's apply (Python, correctly rounded)
        };
        static const Case cases[] = {
            {0x3F800000u, Per::Div, {0x3EAAAAABu, 0x3E800000u, 0x3E4CCCCDu, 0x3E2AAAABu, 0x3E124925u, 0x3E000000u}},
            {0x3DCCCCCDu, Per::Div, {0x3D088889u, 0x3CCCCCCDu, 0x3CA3D70Au, 0x3C888889u, 0x3C6A0EA1u, 0x3C4CCCCDu}},
            {0x3D8F5C29u, Per::Pull, {0x3CC3C9EBu, 0x3C9348E0u, 0x3C6C150Eu, 0x3C44F907u, 0x3C28FABDu, 0x3C13F3E4u}},
            {0x3E99999Au, Per::Root, {0x3F2B5FF5u, 0x3F3D7611u, 0x3F493780u, 0x3F5174D3u, 0x3F578C29u, 0x3F5C3B5Au}},
            {0x3F333333u, Per::Root, {0x3F634DADu, 0x3F6A2934u, 0x3F6E5FD7u, 0x3F7139B1u, 0x3F73485Bu, 0x3F74D64Cu}},
            {0x40400000u, Per::Mul, {0x41100000u, 0x41400000u, 0x41700000u, 0x41900000u, 0x41A80000u, 0x41C00000u}},
            {0x3D567750u, Per::DivSq, {0x3BBEA2F2u, 0x3B567750u, 0x3B09421Fu, 0x3ABEA2F2u, 0x3A8C0F39u, 0x3A567750u}},
            {0x3EB33333u, Per::Pull, {0x3E08F89Eu, 0x3DD11968u, 0x3DA90FAEu, 0x3D8DE2D8u, 0x3D747852u, 0x3D56BA47u}},
            {0xBE32B8C2u, Per::Div, {0xBD6E4BADu, 0xBD32B8C2u, 0xBD0EFA35u, 0xBCEE4BADu, 0xBCCC40DEu, 0xBCB2B8C2u}},
            {0x3F666666u, Per::Root, {0x3F772A50u, 0x3F79584Fu, 0x3F7AA977u, 0x3F7B8B3Au, 0x3F7C2CF9u, 0x3F7CA68Cu}},
            {0x3C23D70Au, Per::Div, {0x3B5A740Du, 0x3B23D70Au, 0x3B03126Eu, 0x3ADA740Du, 0x3ABB3EE7u, 0x3AA3D70Au}},
        };
        const uint32_t saved = _mm_getcsr();
        for (const uint32_t csr : {saved, 0xFFC0u}) // the default rounding and the game thread's (toward zero, FTZ / DAZ)
        {
            _mm_setcsr(csr);
            for (const Case &c : cases)
            {
                rate::setK(1u);
                CHECK(bitsOf(rate::perFrame(c.c, 0x12345678u, c.rule)) == c.c, "k = 1 keeps the 30 FPS bits");
                rate::setK(2u);
                CHECK(bitsOf(rate::perFrame(c.c, 0x12345678u, c.rule)) == 0x12345678u, "k = 2 keeps the 60 FPS bits");
                for (uint32_t k = 3u; k <= 8u; ++k)
                {
                    rate::setK(k);
                    const uint32_t got = bitsOf(rate::perFrame(c.c, 0u, c.rule));
                    CHECK(got == c.at[k - 3u], "%08X rule %d k %u: %08X, want %08X (csr %04X)", c.c, static_cast<int>(c.rule), k, got, c.at[k - 3u], csr);
                }
            }
            for (uint32_t k = 1u; k <= 8u; ++k)
            {
                rate::setK(k);
                CHECK(rate::frames(0x24) == (0x24 - 1) * static_cast<int32_t>(k) + 1, "frames k %u", k);
                if (k >= 2u)
                {
                    // between: k updates from a reach b (as factors), k = 2 the square root of the product
                    const float a = 128.0f, b = 96.0f;
                    float x = a;
                    for (uint32_t u = 0; u < k; ++u)
                        x = x * std::pow(b / a, 1.0f / static_cast<float>(k)) * (1.0f + 0.0f);
                    CHECK(near(rate::between(a, b) / a, std::pow(b / a, 1.0f / static_cast<float>(k))), "between k %u", k);
                    CHECK(near(x, b, 1e-4f), "between composes k %u", k);
                    if (k == 2u)
                        CHECK(bitsOf(rate::between(a, b)) == bitsOf(std::sqrt(a * b)), "between k = 2");
                    // the alpha split: the k parts of a frame's 0x20 add up to it, the tick the biggest
                    int32_t sum = 0;
                    for (uint32_t sub = 0; sub < k; ++sub)
                        sum += rate::splitPart(0x20, sub);
                    CHECK(sum == 0x20 && rate::splitPart(0x20, 0u) >= rate::splitPart(0x20, k - 1u), "split k %u", k);
                }
            }
        }
        _mm_setcsr(saved);
        rate::setK(1u);
    }
}

int main()
{
    testPerFrame();
    testLiteralRules();
    testClothPace();
    testGrid();
    testExactCountdown();
    testGuard();
    testToggle();
    testHold();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
