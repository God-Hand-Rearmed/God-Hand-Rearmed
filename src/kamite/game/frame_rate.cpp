// The frame-rate module: frame_rate.h says what it is. The grid's state and its save-state chunk moved here unchanged
// from frame_patches.cpp (Dec 5, Native 60 FPS pilot): same values, same chunk, same order of upkeep.

#include "kamite/game/frame_rate.h"

#include "kamite/game_layout.h"
#include "ps2_rate_k.h"
#include "ps2_runtime.h"
#include "runtime/ps2_save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace kamite::game::rate
{
    namespace
    {
        constexpr uint32_t kFrameCount = GameWork::address(GameWork::kFrameCount);
        constexpr uint32_t kFrameDivider = GameWork::address(GameWork::kVblankDivider); // 1 = 60 frames/s

        uint32_t g_k = 1u;
        // The grid (frame_patches.cpp's comments, Oct 31 - Nov 1): a 30 FPS frame's first update (the first half at 60) is
        // (counter - g_counterBase) a multiple of k; g_frame30Base is the 30 FPS frame count at the base.
        uint32_t g_frame30Base = 0, g_counterBase = 0, g_frame30Saved = 0, g_frame30Half = 0;
        uint32_t g_savedK = 0, g_savedSub = 0; // version 3: the rate the state was saved at and its update's sub-step
        bool g_frame30Loaded = false;
        uint8_t *g_rdram = nullptr;

        uint32_t counter(const uint8_t *rdram)
        {
            uint32_t value = 0;
            std::memcpy(&value, rdram + (kFrameCount & PS2_RAM_MASK), sizeof(value));
            return value;
        }
        // At 30 the grid's own readers (oddHalf, frame30) go on counting as at 60, as they always have.
        uint32_t gridK() { return g_k > 1u ? g_k : 2u; }
        uint32_t gridStep(uint32_t value) { return (value - g_counterBase) % gridK(); }
    }

    uint32_t k()
    {
        return g_k;
    }

    float perUpdate()
    {
        static constexpr float kShare[9] = {1.0f, 1.0f, 1.0f / 2.0f, 1.0f / 3.0f, 1.0f / 4.0f, 1.0f / 5.0f, 1.0f / 6.0f, 1.0f / 7.0f, 1.0f / 8.0f};
        return g_k < 9u ? kShare[g_k] : 1.0f / static_cast<float>(g_k);
    }

    float shareTo(uint32_t sub)
    {
        // (n / k) folded at build time, as perUpdate's table (the game thread rounds toward zero at run time)
        static constexpr auto kShares = [] {
            std::array<std::array<float, 9>, 9> t{};
            for (uint32_t k = 1; k < 9u; ++k)
                for (uint32_t n = 1; n <= k; ++n)
                    t[k][n] = static_cast<float>(static_cast<double>(n) / static_cast<double>(k));
            return t;
        }();
        const uint32_t n = sub + 1u < g_k ? sub + 1u : g_k;
        return n == g_k ? 1.0f : g_k < 9u ? kShares[g_k][n] : static_cast<float>(n) / static_cast<float>(g_k);
    }

    float root(float f)
    {
        const uint32_t n = k();
        if (n == 1u || f <= 0.0f)
            return f;
        return n == 2u ? std::sqrt(f) : std::pow(f, 1.0f / static_cast<float>(n));
    }

    float pull(float a)
    {
        return a < 1.0f ? (k() == 1u ? a : 1.0f - root(1.0f - a)) : a;
    }

    float updates() { return static_cast<float>(k()); }
    float arcTerm()
    {
        const float n = updates();
        return (n - 1.0f) / (2.0f * n * n);
    }
    int32_t splitPart(int32_t step, uint32_t sub, uint32_t n)
    {
        if (n < 2u)
            return step;
        const int64_t a = static_cast<int64_t>(step) * (n - sub), b = static_cast<int64_t>(step) * (n - sub - 1u);
        return static_cast<int32_t>(a / static_cast<int64_t>(n) - b / static_cast<int64_t>(n));
    }
    int32_t splitPart(int32_t step, uint32_t sub) { return splitPart(step, sub, std::max(2u, k())); }
    float geomSum(float r)
    {
        const uint32_t n = std::max(2u, k());
        if (n == 2u)
            return 1.0f + r;
        float sum = 1.0f, power = 1.0f;
        for (uint32_t i = 1; i < n; ++i)
            sum += power *= r;
        return sum;
    }
    float lastPower(float r)
    {
        float power = 1.0f;
        for (uint32_t i = 1; i < std::max(2u, k()); ++i)
            power *= r;
        return power;
    }
    float between(float a, float b)
    {
        const uint32_t n = std::max(2u, k());
        return n == 2u ? std::sqrt(a * b) : a * std::pow(b / a, 1.0f / static_cast<float>(n));
    }

    namespace
    {
        // A double rounded to the nearest float, ties to even, whatever the thread's rounding mode (the game thread
        // rounds toward zero): the conversion's float and its neighbours, the nearest by exact differences (Sterbenz).
        float nearest(double d)
        {
            const float f = static_cast<float>(d);
            float best = f;
            double gap = std::fabs(d - static_cast<double>(f));
            for (const float g : {std::nextafter(f, -INFINITY), std::nextafter(f, INFINITY)})
            {
                const double e = std::fabs(d - static_cast<double>(g));
                uint32_t gb = 0u, bb = 0u;
                std::memcpy(&gb, &g, 4);
                std::memcpy(&bb, &best, 4);
                if (e < gap || (e == gap && (gb & 1u) == 0u && (bb & 1u) != 0u))
                    best = g, gap = e;
            }
            return best;
        }
    }

    float perFrame(uint32_t bits30, uint32_t bits60, Per rule)
    {
        const uint32_t n = k();
        float c = 0.0f;
        std::memcpy(&c, n == 2u ? &bits60 : &bits30, 4);
        if (n <= 2u)
            return c;
        const double v = c, kd = n;
        switch (rule)
        {
        case Per::Div: return nearest(v / kd);
        case Per::DivSq: return nearest(v / (kd * kd));
        case Per::Mul: return nearest(v * kd);
        case Per::Root: return v > 0.0 ? nearest(std::pow(v, 1.0 / kd)) : c;
        case Per::Pull: return v > 0.0 && v < 1.0 ? nearest(1.0 - std::pow(1.0 - v, 1.0 / kd)) : c;
        }
        return c;
    }

    int32_t frames(int32_t n) { return (n - 1) * static_cast<int32_t>(k()) + 1; }

    uint32_t subStepAt(uint32_t value)
    {
        return g_k > 1u ? gridStep(value) : 0u;
    }

    uint32_t subStep(const uint8_t *rdram)
    {
        return subStepAt(counter(rdram));
    }

    bool tick(const uint8_t *rdram)
    {
        return subStep(rdram) == 0u;
    }

    bool oddHalf(const uint8_t *rdram)
    {
        return gridStep(counter(rdram)) != 0u;
    }

    uint32_t frame30(const uint8_t *rdram)
    {
        return frame30At(counter(rdram));
    }

    uint32_t frame30At(uint32_t counter)
    {
        return g_frame30Base + (counter - g_counterBase) / gridK();
    }

    uint32_t counterBase()
    {
        return g_counterBase;
    }

    bool earlierThisFrame(uint32_t at, uint32_t value)
    {
        const uint32_t ago = value - at;
        return ago != 0u && ago <= subStepAt(value);
    }

    // cEmManage's rate (moved here unchanged from frame_patches.cpp's managerRateRead / Reset, Dec 6: the native reads
    // it too). Not in save states, as before.
    namespace
    {
        uint32_t g_enemyRateAt = ~0u;
        float g_enemyRate = 0.5f; // the tick's rate as handed out (set on every tick before it is read)
    }

    bool enemyRateHeld(bool tick, uint32_t counter, float &rate)
    {
        if (tick || !earlierThisFrame(g_enemyRateAt, counter))
            return false;
        rate = g_enemyRate;
        return true;
    }

    void enemyRateTick(bool tick, uint32_t counter, float rate)
    {
        if (tick)
            g_enemyRate = rate, g_enemyRateAt = counter;
    }

    namespace
    {
        float g_effectSlowRate = 0.5f; // set again at every MoveEffect: not in save states
    }

    float effectSlowRate()
    {
        return g_effectSlowRate;
    }

    void setEffectSlowRate(float rate)
    {
        g_effectSlowRate = rate < perUpdate() ? rate : perUpdate();
    }

    void setK(uint32_t updates)
    {
        g_k = updates > 1u ? updates : 1u;
        g_ps2xRateK.store(g_k, std::memory_order_relaxed); // the recompiled code's per-k constants (kamite.toml `k = [...]`)
    }

    void restartGrid(const uint8_t *rdram)
    {
        g_frame30Base = counter(rdram) + 1u, g_counterBase = counter(rdram) + 1u;
    }

    void installSaveState(uint8_t *rdram)
    {
        g_rdram = rdram;
        ps2x::savestate::registerExtension(
            "kamite.frame30",
            [](ps2x::state::Writer &out) {
                // version 2 adds the half: 1 when the saved frame was the first half of its 30 FPS frame (the next
                // update is that frame's second half), so a load resumes on the same grid as the run that saved it
                // (the test cases' live runs never reload their state: without it about half of all 60 FPS
                // recordings replayed every hold and staggered think a vblank off the live run's grid).
                // Version 3 adds the rate and the saved update's sub-step (k > 2: which of its k updates); `half` stays
                // version 2's (1 = the saved update was its frame's first), so an older build reads it as before.
                uint32_t version = 3u, frame = g_rdram ? (g_k > 1u ? frame30(g_rdram) : counter(g_rdram)) : 0u;
                uint32_t half = g_rdram && g_k > 1u ? (gridStep(counter(g_rdram)) == 0u ? 1u : 0u) : 0u;
                uint32_t rate = g_k, sub = g_rdram && g_k > 1u ? gridStep(counter(g_rdram)) : 0u;
                ps2x::state::fields(out, version, frame, half, rate, sub);
            },
            [](ps2x::state::Reader &in) {
                uint32_t version = 0u;
                ps2x::state::fields(in, version, g_frame30Saved);
                g_frame30Half = 0u, g_savedK = 0u, g_savedSub = 0u;
                if (version >= 2u)
                    ps2x::state::fields(in, g_frame30Half);
                if (version >= 3u)
                    ps2x::state::fields(in, g_savedK, g_savedSub);
                g_frame30Loaded = true;
            });
    }

    // At 60 the state's frame count is the base; at 30 a state saved at 60 gets it as the game's counter.
    void afterLoad(uint8_t *rdram)
    {
        const uint32_t now = counter(rdram);
        const uint32_t frame = g_frame30Loaded ? g_frame30Saved : now;
        // The game counts the frame up before its update: the first update after the load sees counter + 1. A state
        // saved on a first half resumes on that 30 FPS frame's second half (same 30 FPS frame, base one earlier).
        const uint32_t half = g_frame30Loaded ? g_frame30Half : 0u;
        if (g_k > 2u && g_frame30Loaded && g_savedK == g_k) // k > 2: on to the saved update's next sub-step
        {
            const uint32_t next = (g_savedSub + 1u) % g_k;
            g_frame30Base = next != 0u ? frame : frame + 1u, g_counterBase = now + 1u - next;
        }
        else if (g_k > 1u)
            g_frame30Base = half ? frame : frame + 1u, g_counterBase = now + 1u - half;
        else if (g_frame30Loaded && rdram[kFrameDivider & PS2_RAM_MASK] == 1u)
            std::memcpy(rdram + (kFrameCount & PS2_RAM_MASK), &frame, sizeof(frame));
        g_frame30Loaded = false;
    }
}
