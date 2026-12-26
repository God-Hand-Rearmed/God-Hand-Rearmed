#include "kamite/native/screen_draws.h"

#include "kamite/hud_layout.h"
#include "kamite/native/direct_walk.h"
#include "kamite/native/draw_list.h"
#include "kamite/native/effect_draws.h"
#include "kamite/native/screen_passes.h"
#include "kamite/native/sun_flare.h"
#include "kamite/render/ui/host_ui.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace kamite::native::screen_draws
{
    bool g_enabled = false;

    namespace
    {
        // The records, a ring (the game thread writes, the VU thread reads a frame or two later): about 20 a frame.
        constexpr uint32_t kRecords = 128u;
        struct Record
        {
            std::atomic<uint32_t> serial{0u};
            Packet packet;
        };
        Record g_records[kRecords];
        uint32_t g_serial = 0u;
        // game thread; VU thread
        uint64_t g_queued = 0u, g_read = 0u, g_unread = 0u, g_rebuilt = 0u; // (rebuilt: listed again after a state load)
        uint64_t g_passes = 0u, g_passesLeft = 0u; // the filters' and the glow's calls: ours, the game's own function
        std::atomic<uint64_t> g_sent{0u}, g_late{0u}, g_frames{0u}, g_framesOther{0u};
        // The movie's frames, copied when the chain is walked (the decoder goes on filling its own).
        struct MovieFrame
        {
            std::atomic<uint32_t> serial{0u};
            std::vector<uint8_t> pixels;
        };
        MovieFrame g_movie[4];
        uint32_t g_movieSerial = 0u;
        std::atomic<uint64_t> g_movieSent{0u};
        uint64_t g_puffs = 0u, g_copies = 0u, g_zooms = 0u, g_fans = 0u, g_others = 0u; // haze, game thread
        std::vector<uint32_t> g_taken;              // the haze and zoom packets after the one that took them in, in the chain's order
        size_t g_takenAt = 0u;
        constexpr uint32_t kNothing = kRecord;      // serial 0: a packet already taken in

        constexpr uint32_t kTopLeft = 0x72007000u, kScreen = 0x8E009000u; // 512 x 448 at 1792, 1824
        constexpr uint32_t kHazeDepth = 0xFFF0u;                          // an effect placed on the screen, not in the world (0x2FE8A0)
        constexpr uint64_t kShownPicture = 0x2000000664120000ull; // TEX0: the last shown picture
        constexpr uint64_t kPicture = 0x80070u, kPictureColour = 0xFF00000000080070u; // FRAME; its alpha kept

    }

    // The last shown picture's share (of 128) over this one, for a game that runs more than 30 frames a second: each frame's picture
    // holds what is left of all before it, so the same share fades twice as fast at 60. This one leaves as much of them on the
    // screen over time: g / (1 - g) = f / (1 - f) / step.
    static float frameStep(const uint8_t *ram)
    {
        float step; // GameWork +0x55C: 1 at 30, 0.5 at 60
        std::memcpy(&step, ram + 0x7479FCu, 4);
        return step > 0.0f && step < 1.0f ? step : 1.0f;
    }
    static uint32_t lastShare(uint32_t share, float step)
    {
        const float f = static_cast<float>(share) / 128.0f;
        return share >= 128u || step == 1.0f ? share : static_cast<uint32_t>(128.0f * f / (f + step * (1.0f - f)) + 0.5f);
    }

    bool writer(uint32_t ra)
    {
        switch (ra)
        {
            case 0x2D457Cu: // func_002D4340: a movie's frame
            case 0x2FFA28u: case 0x2FA9E0u: // the heat haze (esp18) and the hits' zoom blur (esp07), the attacks' afterimages through func_002FF8A0: a fan, the copy of the picture before it
                return true;
            default:
                return false;
        }
    }

    void queued(uint32_t head, uint32_t tail, uint64_t headTag, uint32_t half)
    {
        const uint32_t record = draw_list::kScreenAtKick;
        draw_list::listPackets(half, &head, &tail, &headTag, 1u, draw_list::Source::Proven, &record);
        ++g_queued;
    }

    // The tag of the packet after a one-tag packet at: the list's empty links skipped. 0xFFFFFFFF: none to be had.
    static uint32_t nextPacket(const uint8_t *ram, uint32_t at)
    {
        for (uint32_t links = 0u; links < 64u; ++links)
        {
            uint64_t tag;
            std::memcpy(&tag, ram + at, 8);
            at = static_cast<uint32_t>(tag >> 32);
            if (((tag >> 28) & 7u) != 2u || (at & 15u) != 0u || at > 0x02000000u - 16u)
                break;
            std::memcpy(&tag, ram + at, 8);
            if ((tag & 0xFFFFu) != 0u)
                return at;
        }
        return 0xFFFFFFFFu;
    }

    // A packet of func_002FF8A0's (an afterimage, ev40's haze: func_002FF748's). The heat haze: a puff (a fan around its
    // middle, which lays the half-size copy of the picture over it, most in the middle, nothing at the edge), or the copy the game makes of the whole picture before each. Only where and how strong a puff is counts
    // here: the haze itself is our own (native_screen.glsl). A heavy hit's zoom blur (esp07, func_002E9D48): the same fan over the whole
    // screen, one colour, its texture the copy or the last shown picture. Any other fan of either picture, in the world at its own depth
    // or on the screen: an attack's afterimage (the last shown picture, at the same place), an impact that bends what is behind it, the
    // cutscenes' whole-screen ones.
    enum class Haze { No, Puff, Copy, Zoom, Fan, Other };
    static bool zoomLayer(const uint8_t *ram, uint32_t at, NativeScreenOp *op)
    {
        uint64_t q[2];
        const auto is = [&](uint32_t offset, uint64_t low, uint64_t high) { std::memcpy(q, ram + at + offset, 16); return q[0] == low && q[1] == high; };
        const bool last = is(0x80u, kShownPicture, 6u), added = is(0x70u, 0x8000000048ull, 0x42u);
        if ((!last && !is(0x80u, 0x2000000620113C00ull, 6u)) || (!added && !is(0x70u, 0x8000000044ull, 0x42u)) || !is(0x20u, 0u, 8u) ||
            !is(0x30u, 0x5000Cu, 0x47u) || !is(0x40u, 0x13A0000F8ull, 0x4Eu) || !is(0x50u, kPictureColour, 0x4Cu) || !is(0x60u, 0x80u, 0x3Bu) ||
            !is(0x1B0u, 0x3A0000F8u, 0x4Eu) || !is(0x1C0u, kPicture, 0x4Cu))
            return false;
        uint32_t xy[6], colour[6];
        float st[6][2];
        for (uint32_t i = 0u; i < 6u; ++i) // ST, RGBAQ, XYZ2 each: the middle, four corners, the first again
        {
            uint64_t v[6];
            std::memcpy(v, ram + at + 0x90u + i * 0x30u, 48);
            if (v[1] != 2u || v[3] != 1u || v[5] != 5u || v[2] >> 32 != 0x3F800000u || v[4] >> 32 != 0xFFF0u)
                return false;
            std::memcpy(st[i], &v[0], 8);
            colour[i] = static_cast<uint32_t>(v[2]), xy[i] = static_cast<uint32_t>(v[4]);
            if (colour[i] != colour[0])
                return false;
        }
        // The game puts everything a pixel (0.002) down and right, which makes up for its half-size copy sitting a pixel up and left:
        // the middle stays where it is, the edges come from as far inside the picture all around. Kept exactly centred here.
        const float inset = st[1][0] - 0.002f;
        const auto same = [](float a, float b) { return a - b < 0.0005f && b - a < 0.0005f; };
        const uint32_t x = (xy[0] & 0xFFFFu) - (kTopLeft & 0xFFFFu), y = (xy[0] >> 16) - (kTopLeft >> 16);
        if (xy[1] != kTopLeft || xy[2] != ((kTopLeft & 0xFFFF0000u) | (kScreen & 0xFFFFu)) || xy[3] != kScreen ||
            xy[4] != ((kScreen & 0xFFFF0000u) | (kTopLeft & 0xFFFFu)) || xy[5] != xy[1] || x > 512u * 16u || y > 448u * 16u || !(inset > -0.001f && inset < 0.25f) ||
            !same(st[1][1], st[1][0]) || !same(st[2][0], 1.002f - inset) || !same(st[2][1], st[1][1]) || !same(st[3][0], st[2][0]) || !same(st[3][1], 0.877f - inset) ||
            !same(st[4][0], st[1][0]) || !same(st[4][1], st[3][1]) || colour[0] >> 24 > 0x80u || (colour[0] & 0xFFu) > 0x80u || (colour[0] >> 8 & 0xFFu) > 0x80u ||
            (colour[0] >> 16 & 0xFFu) > 0x80u)
            return false;
        // (the middle's own texture place is cut to a whole pixel, or a frame old: within a few pixels of it)
        if (!(st[0][0] * 512.0f - static_cast<float>(x) / 16.0f < 4.0f && st[0][0] * 512.0f - static_cast<float>(x) / 16.0f > -4.0f &&
              st[0][1] * 512.0f - static_cast<float>(y) / 16.0f < 4.0f && st[0][1] * 512.0f - static_cast<float>(y) / 16.0f > -4.0f))
            return false;
        if (op)
        {
            // (the last picture is zoomed again every frame: by less, the streak as long)
            const float step = last && !added ? frameStep(ram) : 1.0f, pixels = std::max(inset, 0.0f) * 512.0f * step;
            op->kind = kScreenZoom, op->value = (colour[0] & 0xFFFFFFu) | lastShare(colour[0] >> 24, step) << 24, op->count = (last ? 1u : 0u) | (added ? 2u : 0u);
            op->table[0] = x | y << 16;
            std::memcpy(&op->table[1], &pixels, 4);
        }
        return true;
    }
    // A fan's corner, from the screen's: the GS's plane is 4096 pixels wide, so one near the camera can lie past 2047 to the right or down.
    static float across(uint32_t x) { return static_cast<float>(static_cast<int32_t>((x + (kTopLeft & 0xFFFFu)) & 0xFFFFu) - static_cast<int32_t>(kTopLeft & 0xFFFFu)) / 16.0f; }
    static float down(uint32_t y) { return static_cast<float>(static_cast<int32_t>((y + (kTopLeft >> 16)) & 0xFFFFu) - static_cast<int32_t>(kTopLeft >> 16)) / 16.0f; }
    // 14 words: ps2_native_screen.h kScreenFan. last: its texture is the last shown picture; added: not blended.
    static bool pictureFan(const uint8_t *ram, uint32_t at, uint32_t *fan, bool &last, bool &added)
    {
        uint64_t q[2];
        const auto is = [&](uint32_t offset, uint64_t low, uint64_t high) { std::memcpy(q, ram + at + offset, 16); return q[0] == low && q[1] == high; };
        last = is(0x80u, kShownPicture, 6u), added = is(0x70u, 0x8000000048ull, 0x42u);
        if ((!last && !is(0x80u, 0x2000000620113C00ull, 6u)) || (!added && !is(0x70u, 0x8000000044ull, 0x42u)) || !is(0x20u, 0u, 8u) ||
            !is(0x30u, 0x5000Cu, 0x47u) || !is(0x40u, 0x13A0000F8ull, 0x4Eu) || !is(0x50u, kPictureColour, 0x4Cu) || !is(0x60u, 0x80u, 0x3Bu) ||
            !is(0x1B0u, 0x3A0000F8u, 0x4Eu) || !is(0x1C0u, kPicture, 0x4Cu))
            return false;
        uint32_t xy[6], z[6], colour[6], from[6], depth[6];
        bool bent = false;
        for (uint32_t i = 0u; i < 6u; ++i) // ST, RGBAQ, XYZ2 each: the middle, four corners, the first again
        {
            uint64_t v[6];
            std::memcpy(v, ram + at + 0x90u + i * 0x30u, 48);
            float st[2], w;
            depth[i] = static_cast<uint32_t>(v[2] >> 32);
            std::memcpy(st, &v[0], 8), std::memcpy(&w, &depth[i], 4);
            const uint32_t x = (static_cast<uint32_t>(v[4]) - (kTopLeft & 0xFFFFu)) & 0xFFFFu, y = static_cast<uint32_t>(v[4] & 0xFFFF0000u) - (kTopLeft & 0xFFFF0000u);
            colour[i] = static_cast<uint32_t>(v[2]), z[i] = static_cast<uint32_t>(v[4] >> 32), xy[i] = x | y;
            if (v[1] != 2u || v[3] != 1u || v[5] != 5u || !(w > 0.0f) || (colour[i] & 0xFFu) > 0x80u || (colour[i] >> 8 & 0xFFu) > 0x80u || (colour[i] >> 16 & 0xFFu) > 0x80u ||
                (colour[i] >> 24) > 0x80u)
                return false;
            // how far from the vertex its part of the picture lies; the game rounds that up to a pixel: half of one taken off
            const float dx = st[0] / w * 512.0f - across(x) - 0.5f;
            const float dy = st[1] / w * 512.0f - down(y >> 16) - 0.5f;
            if (!(dx > -1000.0f && dx < 1000.0f && dy > -1000.0f && dy < 1000.0f))
                return false;
            bent |= dx < -0.75f || dx > 0.75f || dy < -0.75f || dy > 0.75f;
            from[i] = (static_cast<uint32_t>(static_cast<int32_t>(dx * 16.0f)) & 0xFFFFu) | static_cast<uint32_t>(static_cast<int32_t>(dy * 16.0f)) << 16;
        }
        for (uint32_t i = 1u; i < 6u; ++i)
            if (z[i] != z[1] || colour[i] != colour[1] || depth[i] != depth[0])
                return false;
        if (xy[5] != xy[1] || ((colour[0] ^ colour[1]) & 0xFFFFFFu) != 0u || z[0] > 0xFFFFu || z[1] > 0xFFFFu)
            return false;
        if (fan)
        {
            std::memcpy(fan, xy, 20);
            for (uint32_t i = 0u; i < 5u; ++i)
                fan[5u + i] = bent ? from[i] : 0u;
            fan[10] = z[0] | z[1] << 16, fan[11] = colour[0] & 0xFFFFFFu, fan[13] = 0u;
            const float step = last && !added ? frameStep(ram) : 1.0f;
            fan[12] = lastShare(colour[0] >> 24, step) | lastShare(colour[1] >> 24, step) << 8;
        }
        return true;
    }
    bool pictureFan(const uint8_t *packet)
    {
        uint64_t q[4], tex0;
        std::memcpy(q, packet, 32), std::memcpy(&tex0, packet + 0x80u, 8);
        return (q[0] & 0xFFFFu) == 0x1Cu && q[1] == 0x5000001C00000000ull && q[2] == 0x102EC0000000801Bull && q[3] == 0xEu &&
               (tex0 == kShownPicture || tex0 == 0x2000000620113C00ull);
    }
    static Haze puffPacket(const uint8_t *ram, uint32_t at, uint32_t (&puff)[6], float *bend)
    {
        uint64_t q[2];
        const auto qword = [&](uint32_t offset) { std::memcpy(q, ram + at + offset, 16); return q[0]; };
        const auto is = [&](uint32_t offset, uint64_t low, uint64_t high) { qword(offset); return q[0] == low && q[1] == high; };
        if (at > 0x02000000u - 0x3D0u)
            return Haze::No;
        const uint32_t words = static_cast<uint32_t>(qword(0u)) & 0xFFFFu;
        if (words == 0x3Cu && q[1] == 0u) // (a quadword too long, as the glow's: its last one is whatever lies behind it)
            return is(0x20u, 0x1000000000008004ull, 0xEu) && is(0x30u, 0xFF000000000401E0ull, 0x4Cu) && is(0x40u, 0x13A0000F8ull, 0x4Eu) &&
                           is(0x50u, 0x30000u, 0x47u) && is(0x60u, 0x8000000044ull, 0x42u) && is(0x90u, 0x116u, 0x2000000664020E00ull) &&
                           is(0x3A0u, kPicture, 0x4Cu) && is(0x3B0u, 0x3A0000F8u, 0x4Eu) ?
                       Haze::Copy : Haze::No;
        if (words != 0x1Cu || q[1] != 0x5000001C00000000ull || !is(0x10u, 0x102EC0000000801Bull, 0xEu))
            return Haze::No;
        uint32_t edge = 0u;
        for (uint32_t i = 0u; i < 6u; ++i) // ST, RGBAQ, XYZ2 each: the middle, four corners, the first again
        {
            const uint64_t colour = qword(0xA0u + i * 0x30u), rgb = colour & 0xFFFFFFu;
            const bool plain = q[1] == 1u && (rgb == 0x808080u || rgb == 0x7F7F7Fu);
            const uint64_t xyz = qword(0xB0u + i * 0x30u);
            if (!plain || q[1] != 5u || xyz >> 32 != kHazeDepth)
                return Haze::Other;
            if (i == 0u)
                puff[5] = static_cast<uint32_t>(colour >> 24) & 0xFFu;
            else
                edge |= static_cast<uint32_t>(colour >> 24) & 0xFFu;
            const uint32_t x = (static_cast<uint32_t>(xyz) - (kTopLeft & 0xFFFFu)) & 0xFFFFu, y = static_cast<uint32_t>(xyz & 0xFFFF0000u) - (kTopLeft & 0xFFFF0000u);
            if (i < 5u)
                puff[i] = x | y;
        }
        int32_t left = INT16_MAX, right = INT16_MIN;
        for (uint32_t i = 1u; i < 5u; ++i)
            left = std::min<int32_t>(left, static_cast<int16_t>(puff[i])), right = std::max<int32_t>(right, static_cast<int16_t>(puff[i]));
        if (bend) // its first corner's distance from the middle, and how far the copy is shifted there against the middle, in PS2 pixels
        {
            float st[2][2];
            std::memcpy(st[0], ram + at + 0x90u, 8), std::memcpy(st[1], ram + at + 0xC0u, 8);
            const auto half = [](uint32_t v, uint32_t i) { return static_cast<float>(static_cast<int16_t>(v >> (i * 16u))) / 16.0f; };
            const float x = half(puff[1], 0u) - half(puff[0], 0u), y = half(puff[1], 1u) - half(puff[0], 1u);
            bend[0] += std::hypot(x, y);
            bend[1] += std::hypot((st[1][0] - st[0][0]) * 512.0f - x, (st[1][1] - st[0][1]) * 512.0f - y);
        }
        // (the widest haze puff is ~190 pixels, the others 600 and up)
        return edge == 0u && right - left < 300 * 16 && is(0x30u, 0x5000Cu, 0x47u) && is(0x50u, kPictureColour, 0x4Cu) && is(0x70u, 0x8000000044ull, 0x42u) &&
                       (is(0x80u, 0x2000000620113C00ull, 6u) || is(0x80u, kShownPicture, 6u)) && is(0x1C0u, kPicture, 0x4Cu) ?
                   Haze::Puff : Haze::Other;
    }

    static Haze hazePacket(const uint8_t *ram, uint32_t at, uint32_t (&puff)[6], float *bend = nullptr)
    {
        bool last, added;
        const Haze kind = puffPacket(ram, at, puff, bend);
        return kind != Haze::Other ? kind : zoomLayer(ram, at, nullptr) ? Haze::Zoom : pictureFan(ram, at, nullptr, last, added) ? Haze::Fan : Haze::Other;
    }

    // The next haze packet behind one, past a few billboards (dust among the puffs: drawn after the haze then).
    static uint32_t nextHaze(const uint8_t *ram, uint32_t at)
    {
        for (uint32_t billboards = 0u; billboards < 32u; ++billboards)
        {
            at = nextPacket(ram, at);
            uint64_t tag[2] = {};
            if (at <= 0x02000000u - 16u)
                std::memcpy(tag, ram + at, 16);
            if ((tag[0] & 0x7000FFFFu) != 0x20000017u || tag[1] != 0x5000001700000000ull)
                break;
        }
        return at;
    }

    // The registers a fan packet, then a copy behind it (0: none), leave set.
    static void leaveSet(const uint8_t *ram, uint32_t last, uint32_t copy, Packet &out)
    {
        out.after = {0x1000000000008000ull, 0xEull};
        const auto leaves = [&](uint32_t packet, std::initializer_list<uint32_t> offsets) {
            for (const uint32_t offset : offsets)
            {
                uint64_t q[2];
                std::memcpy(q, ram + packet + offset, 16);
                out.after.insert(out.after.end(), {q[0], q[1]});
            }
        };
        out.after.insert(out.after.end(), {0x5Dull, 0ull});
        leaves(last, {0x20u, 0x30u, 0x60u, 0x70u, 0x80u, 0x1B0u, 0x1C0u});
        if (copy != 0u)
        {
            out.after.insert(out.after.end(), {0x116ull, 0ull, 0x2000000664020E00ull, 6ull});
            leaves(copy, {0x50u, 0x60u, 0x3A0u, 0x3B0u});
        }
        out.after[0] |= out.after.size() / 2u - 1u;
    }

    // The packet's puffs and those of every haze packet behind it, as one effect: one copy of the picture for all.
    static bool haze(const uint8_t *ram, uint32_t head, Packet &out)
    {
        out.ops.clear(), out.after.clear();
        g_taken.clear(), g_takenAt = 0u;
        uint32_t last = 0u, copy = 0u, puffs = 0u, puff[6] = {};
        bool copied = false; // the last one taken is a copy
        float bend[2] = {}, one[2];
        for (uint32_t at = head; puffs < 1024u;)
        {
            one[0] = one[1] = 0.0f;
            const Haze kind = hazePacket(ram, at, puff, one);
            if (kind != Haze::Puff && kind != Haze::Copy)
            {
                if (kind != Haze::No && copied) // the next draw's
                    g_taken.pop_back(), copied = false, --g_copies;
                break;
            }
            if (kind == Haze::Puff)
            {
                if (puffs % 42u == 0u)
                {
                    if (puffs != 0u)
                        out.ops.back().value = 1u;
                    out.ops.emplace_back().kind = kScreenHaze;
                }
                std::memcpy(out.ops.back().table + 6u * out.ops.back().count++, puff, 24);
                ++puffs, last = at;
                bend[0] += one[0], bend[1] += one[1];
            }
            else
                ++g_copies, copy = at;
            copied = kind == Haze::Copy;
            if (at != head)
                g_taken.push_back(at);
            else if (copied && hazePacket(ram, nextHaze(ram, at), puff) != Haze::Puff)
            {
                --g_copies;
                return false;
            }
            at = nextHaze(ram, at);
        }
        if (puffs == 0u)
            return false;
        g_puffs += puffs;
        // ev40's puffs only lay the last shown picture over the new one, unbent: they get ev5f's bend (2.17 pixels at 42)
        const float bent = bend[0] > 0.0f ? bend[1] / bend[0] : 0.0f;
        out.ops.back().pad = static_cast<uint32_t>(std::min(bent < 0.01f ? 0.051f : bent, 0.15f) * 65536.0f);
        // how far the squares have risen: the game's own frames (GameWork +0x210, one each main loop), so one moment is one picture
        uint32_t frames;
        std::memcpy(&frames, ram + 0x7476B0u, 4);
        out.ops.back().table[kScreenHazeTime] = static_cast<uint32_t>(static_cast<double>(frames) * 2.0 * static_cast<double>(frameStep(ram)));
        leaveSet(ram, last, copied ? copy : 0u, out);
        return true;
    }

    // The zoom blur's layers and the other fans in a row, each from the picture the one before it left: the copies between them are the
    // passes' own.
    static bool layers(const uint8_t *ram, uint32_t head, Packet &out)
    {
        out.ops.clear(), out.after.clear();
        g_taken.clear(), g_takenAt = 0u;
        uint32_t last = 0u, taken = 0u, puff[6];
        for (uint32_t at = head; taken < 256u; at = nextPacket(ram, at))
        {
            const Haze kind = hazePacket(ram, at, puff);
            if (kind == Haze::Copy)
            {
                // only with the layer it is for (a puff's, or one the GS draws, stays)
                const Haze next = hazePacket(ram, nextPacket(ram, at), puff);
                if (next != Haze::Zoom && next != Haze::Fan)
                    break;
                ++g_copies;
            }
            else if (kind == Haze::Zoom)
            {
                NativeScreenOp &op = out.ops.emplace_back();
                zoomLayer(ram, at, &op);
                if (op.value >> 24 == 0u) // faded out
                    out.ops.pop_back();
                last = at, ++g_zooms;
            }
            else if (kind == Haze::Fan)
            {
                uint32_t fan[kScreenFanWords];
                bool shown, added;
                pictureFan(ram, at, fan, shown, added);
                const uint32_t value = (shown ? 1u : 0u) | (added ? 2u : 0u);
                if (out.ops.empty() || out.ops.back().kind != kScreenFan || !shown || out.ops.back().value != value || out.ops.back().count == 18u)
                    out.ops.emplace_back().kind = kScreenFan, out.ops.back().value = value;
                NativeScreenOp &op = out.ops.back();
                std::memcpy(op.table + kScreenFanWords * op.count++, fan, sizeof(fan));
                last = at, ++g_fans;
            }
            else
                break;
            if (at != head)
                g_taken.push_back(at);
            ++taken;
        }
        if (last == 0u)
            return false;
        leaveSet(ram, last, 0u, out);
        return true;
    }

    // A movie's frame (cMovie's track: func_002D45B0 builds the packet, func_002D4340 points it at the decoder's picture): an upload
    // for every 16 pixels of its width, then one sprite over the whole screen.
    // out null: the shape only (rebuild), nothing copied
    static bool movie(const uint8_t *ram, uint32_t head, uint32_t tail, Packet *out)
    {
        constexpr uint32_t kRamSize = 0x02000000u, kColumn = 0x60u, kSprite = 0x120u;
        if (tail > kRamSize - 16u || tail < head + 0x40u + kColumn + kSprite || (tail - head - 0x40u - kSprite) % kColumn != 0u)
            return false;
        uint32_t at = head;
        uint64_t q[2];
        const auto next = [&] { std::memcpy(q, ram + at, 16), at += 16u; };
        const auto is = [&](uint64_t low, uint64_t high) { next(); return q[0] == low && q[1] == high; };
        const uint32_t columns = (tail - head - 0x40u - kSprite) / kColumn, w = columns * 16u;
        if (!is(0x10000003u, 0x5000000311000000ull) || !is(0x1000000000008002ull, 0xEu) || !is(0x2800ull << 32 | static_cast<uint64_t>(w / 64u) << 48, 0x50u))
            return false;
        next();
        const uint32_t h = static_cast<uint32_t>(q[0] >> 32), quads = h * 4u;
        if (q[1] != 0x52u || static_cast<uint32_t>(q[0]) != 16u || h == 0u || h > 512u || w > 1024u || (w & 63u) != 0u)
            return false;
        uint32_t pixels = 0u;
        for (uint32_t i = 0u; i < columns; ++i)
        {
            if (!is(0x10000004u, 0x5000000411000000ull) || !is(0x1000000000008002ull, 0xEu) || !is(static_cast<uint64_t>(i * 16u) << 32, 0x51u) || !is(0u, 0x53u) ||
                !is(quads | 0x8000u | 2ull << 58, 0u))
                return false;
            next();
            const uint32_t from = static_cast<uint32_t>(q[0] >> 32);
            if (i == 0u)
                pixels = from;
            if (static_cast<uint32_t>(q[0]) != (0x30000000u | quads) || q[1] != static_cast<uint64_t>(0x50000000u | quads) << 32 || from != pixels + i * h * 64u)
                return false;
        }
        if ((pixels & 15u) != 0u || pixels > kRamSize || kRamSize - pixels < w * h * 4u || !is(0x10000002u, 0x5000000200000000ull) || !is(0x1000000000008001ull, 0xEu) ||
            !is(0xFFu, 0x3Fu) || !is(0x1000000Eu, 0x5000000E11000000ull) || !is(0x1000000000000007ull, 0xEu) || !is(0xFFu, 0x3Fu))
            return false;
        std::vector<uint64_t> after = {0x1000000000008009ull, 0xEull, 0x156ull, 0ull};
        constexpr uint64_t kAny = ~0ull, kState[8][2] = {{0x44u, 0x42u}, {0x3000Du, 0x47u}, {5u, 8u}, {kAny, 6u}, {0x60u, 0x14u}, {0x8000u, 0x3Bu}, {0x10AB400000008005ull, 0xEu}, {0x180808080ull, 1u}};
        for (const auto &s : kState)
        {
            next();
            if (q[1] != s[1] || (s[0] != kAny && q[0] != s[0]))
                return false;
            if (s[1] != 0xEu)
                after.insert(after.end(), {q[0], q[1]});
        }
        if (!is(0u, 3u))
            return false;
        next();
        const uint64_t z = q[0] >> 32;
        if (q[1] != 0xDu || static_cast<uint32_t>(q[0]) != kTopLeft || z > 0xFFFFu || !is(w * 16u | static_cast<uint64_t>(h * 16u) << 16, 3u) || !is(kScreen | z << 32, 5u))
            return false;
        if (!out)
            return true;
        after.insert(after.end(), {0ull, 3ull});
        out->ops.clear();
        out->after = std::move(after);
        g_movieSerial = g_movieSerial % 0xFFFFFFFFu + 1u;
        MovieFrame &frame = g_movie[g_movieSerial % 4u];
        frame.serial.store(0u, std::memory_order_release);
        frame.pixels.assign(ram + pixels, ram + pixels + w * h * 4u);
        frame.serial.store(g_movieSerial, std::memory_order_release);
        out->movie = g_movieSerial, out->size = w | h << 16, out->depth = static_cast<uint32_t>(z) | static_cast<uint32_t>(hud::filmShape(ram) * 0x7FFF) << 16;
        return true;
    }
    static void sendMovie(PS2Memory &memory, const Packet &packet)
    {
        const MovieFrame &frame = g_movie[packet.movie % 4u];
        const uint32_t columns = (packet.size & 0xFFFFu) / 16u, bytes = (packet.size >> 16) * 64u;
        thread_local std::vector<uint8_t> side;
        thread_local std::vector<NativeDrawVertex> units;
        for (uint32_t first = 0u; first < columns; first += kScreenMovieColumns)
        {
            if (frame.serial.load(std::memory_order_acquire) != packet.movie)
            {
                g_late.fetch_add(1u, std::memory_order_relaxed);
                return;
            }
            const uint32_t n = std::min(columns - first, kScreenMovieColumns);
            const uint32_t head[4] = {kScreenMovie, packet.size, first | n << 16, packet.depth | (first + n == columns ? 0x80000000u : 0u)};
            NativeDraw draw;
            draw.program = kNativeDrawScreen, draw.packetOmitted = true;
            draw.count = std::max(kNativeDrawScreenUnits, static_cast<uint32_t>((sizeof(head) + n * bytes + sizeof(NativeDrawVertex) - 1u) / sizeof(NativeDrawVertex)));
            units.resize(draw.count);
            std::memcpy(static_cast<void *>(units.data()), head, sizeof(head));
            std::memcpy(reinterpret_cast<uint8_t *>(units.data()) + sizeof(head), frame.pixels.data() + first * bytes, n * bytes);
            draw.vertices = units.data();
            side.clear();
            appendNativeDrawPacket(side, draw);
            memory.submitGifPacket(GifPathId::Path2, side.data(), static_cast<uint32_t>(side.size()));
        }
        g_movieSent.fetch_add(1u, std::memory_order_relaxed);
    }

    bool drawn() { return g_enabled; }
    void notePass(bool ours) { ++(ours ? g_passes : g_passesLeft); }

    static Record &newRecord()
    {
        g_serial = g_serial % 0x3FFFFFFEu + 1u;
        Record &r = g_records[g_serial % kRecords];
        r.serial.store(0u, std::memory_order_release);
        r.packet.movie = 0u;
        return r;
    }
    static uint32_t finished(Record &r, const uint8_t *ram)
    {
        for (NativeScreenOp &op : r.packet.ops)
            if (op.kind == kScreenLastPicture)
                op.value = lastShare(op.value, frameStep(ram));
        r.serial.store(g_serial, std::memory_order_release);
        ++g_read;
        return g_serial | kRecord;
    }

    uint32_t recordAt(const uint8_t *ram, uint32_t head, uint32_t tail)
    {
        if (!ram || !drawn())
            return 0u;
        if (g_takenAt < g_taken.size() && g_taken[g_takenAt] == head)
        {
            ++g_takenAt;
            return kNothing;
        }
        uint32_t puff[6];
        const bool ours = screen_passes::isPacket(ram + head); // the filters, the glow: numbers of our own
        const Haze kind = !ours && head == tail ? hazePacket(ram, head, puff) : Haze::No;
        if (kind == Haze::Other)
        {
            ++g_others;
            return 0u;
        }
        Record &r = newRecord();
        if (head != tail && movie(ram, head, tail, &r.packet))
        {
            // its pixels are copied, its registers noted
        }
        else if (ours)
        {
            if (!screen_passes::ops(ram + head, r.packet))
                return 0u;
        }
        else if (kind != Haze::No)
        {
            const Haze layer = kind == Haze::Copy ? hazePacket(ram, nextPacket(ram, head), puff) : kind;
            if (!(layer == Haze::Zoom || layer == Haze::Fan ? layers(ram, head, r.packet) : haze(ram, head, r.packet)))
                return 0u;
        }
        else
        {
            ++g_unread;
            return 0u;
        }
        return finished(r, ram);
    }

    // Would recordAt read this packet (its branches, nothing kept)? The haze's and the zoom's are taken by their shape alone: haze() /
    // layers() take the packets after them too, so their own checks wait for the kick (a packet they leave runs as it is).
    bool readable(const uint8_t *ram, uint32_t head, uint32_t tail)
    {
        if (!ram || !drawn())
            return false;
        uint64_t tag;
        std::memcpy(&tag, ram + head, 8);
        if (head == tail && (tag & 0xFFFFu) == 0u)
            return false; // an empty link (an order table's, as nextPacket skips): no data, nothing a writer queued
        if (screen_passes::isPacket(ram + head))
            return true;
        uint32_t puff[6];
        const Haze kind = head == tail ? hazePacket(ram, head, puff) : Haze::No;
        return kind != Haze::Other && (kind != Haze::No || (head != tail && movie(ram, head, tail, nullptr)));
    }

    void loaded()
    {
        g_taken.clear(), g_takenAt = 0u; // (the chain before the load's)
    }

    void reloaded(uint32_t head, uint32_t tail, uint64_t headTag, uint32_t half)
    {
        const uint32_t record = draw_list::kScreenAtKick;
        draw_list::listPackets(half, &head, &tail, &headTag, 1u, draw_list::Source::Proven, &record);
        ++g_rebuilt;
    }

    uint32_t beforeOurs(const uint8_t *ram, uint32_t head, uint32_t index)
    {
        uint8_t packet[screen_passes::kPacketBytes];
        const uint32_t kind = drawn() ? screen_passes::beforeOurs(ram, head, index, packet) : 0u;
        if (kind == 0u)
            return 0u;
        ++g_rebuilt;
        if (kind == screen_passes::kGlowRest)
            return kNothing;
        Record &r = newRecord();
        screen_passes::ops(packet, r.packet);
        return finished(r, ram);
    }

    void appendOp(std::vector<uint8_t> &out, const NativeScreenOp &op, bool packetFollows)
    {
        NativeDrawVertex units[kNativeDrawScreenUnits] = {};
        std::memcpy(units, &op, sizeof(op));
        NativeDraw draw;
        draw.program = kNativeDrawScreen, draw.count = kNativeDrawScreenUnits, draw.packetOmitted = !packetFollows, draw.vertices = units;
        appendNativeDrawPacket(out, draw);
    }

    bool replace(PS2Memory &memory, uint32_t record)
    {
        const uint32_t serial = record & ~kRecord;
        if (record == kNothing)
            return true;
        const Record &r = g_records[serial % kRecords];
        if (r.serial.load(std::memory_order_acquire) != serial)
        {
            g_late.fetch_add(1u, std::memory_order_relaxed);
            return false;
        }
        if (r.packet.movie != 0u)
            sendMovie(memory, r.packet);
        thread_local std::vector<uint8_t> side;
        for (const NativeScreenOp &op : r.packet.ops)
        {
            side.clear();
            appendOp(side, op);
            memory.submitGifPacket(GifPathId::Path2, side.data(), static_cast<uint32_t>(side.size()));
        }
        if (!r.packet.after.empty())
            memory.submitGifPacket(GifPathId::Path2, reinterpret_cast<const uint8_t *>(r.packet.after.data()), static_cast<uint32_t>(r.packet.after.size() * 8u));
        g_sent.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    // The game's two packets between frames, always the same but for a colour: func_0030B870's, which copies the finished picture to
    // the shown one (GIF DMA, 0x752D80), and libgs's draw environment with its clear (sceGsSwapDBuff, 0x747710 / 0x747880).
    static bool betweenFrames(const uint8_t *data, uint32_t size, std::vector<uint8_t> &out)
    {
        constexpr uint64_t kAny = ~0ull;
        static constexpr uint64_t kShow[30][2] = {
            {0x100000000000801Dull, 0xEu}, {0x80000u, 0x4Du}, {0u, 0x3Fu}, {0u, 0x15u}, {0u, 0x49u}, {0x8000000029ull, 0x43u}, {0x30000u, 0x48u},
            {0x664020E00ull, 7u}, {0x316u, 0u}, {kAny, 1u}, {0x720000007000ull, 0x19u}, {0x1BF000001FF0000ull, 0x41u}, {0x80008u, 3u},
            {0x10072007000ull, 4u}, {0x1C082008u, 3u}, {0x1008E009000ull, 4u}, {0x356u, 0u}, {kAny, 1u}, {0x1BF000001FF0000ull, 0x41u},
            {0x80008u, 3u}, {0x10071F07000ull, 4u}, {0x1C082008u, 3u}, {0x1008DF09000ull, 4u}, {0x1BF000001FF0000ull, 0x41u}, {0x80008u, 3u},
            {0x10072107000ull, 4u}, {0x1C082008u, 3u}, {0x1008E109000ull, 4u}, {0x50000u, 0x48u}, {0u, 0u}};
        static constexpr uint64_t kClear[23][2] = {
            {0x1000000000008016ull, 0xEu}, {kPicture, 0x4Cu}, {0xA0000F8u, 0x4Eu}, {0x720000007000ull, 0x18u}, {0x1BF000001FF0000ull, 0x40u}, {1u, 0x1Au},
            {1u, 0x46u}, {0u, 0x45u}, {0x50000u, 0x47u}, {kPicture, 0x4Du}, {0xA0000F8u, 0x4Fu}, {0x720000007000ull, 0x19u}, {0x1BF000001FF0000ull, 0x41u},
            {1u, 0x1Au}, {1u, 0x46u}, {0u, 0x45u}, {0x50000u, 0x48u}, {0x30000u, 0x47u}, {6u, 0u}, {kAny, 1u}, {kTopLeft, 5u}, {kScreen, 5u}, {0x50000u, 0x47u}};
        const bool show = size == sizeof(kShow);
        if ((!show && size != sizeof(kClear)) || !drawn())
            return false;
        const uint64_t(*const like)[2] = show ? kShow : kClear;
        uint64_t packet[30][2], after[31][2] = {{0x1000000000008000ull, 0xEu}};
        std::memcpy(packet, data, size);
        uint32_t colours[2] = {}, n = 0u, left = 0u;
        for (uint32_t i = 0u; i < size / 16u; ++i)
        {
            if (packet[i][1] != like[i][1] || (like[i][0] != kAny && packet[i][0] != like[i][0]))
            {
                g_framesOther.fetch_add(1u, std::memory_order_relaxed);
                return false;
            }
            if (like[i][0] == kAny)
                colours[n++] = static_cast<uint32_t>(packet[i][0]);
            if (i != 0u && packet[i][1] != 4u && packet[i][1] != 5u) // the registers it leaves; no vertices
                std::memcpy(after[++left], packet[i], 16);
        }
        NativeScreenOp op;
        op.kind = show ? kScreenShow : kScreenClear, op.value = show ? colours[0] & 0xFFu : colours[0], op.count = size / 16u;
        if (show && (op.value > 0x80u || colours[0] != (0x80000000u | op.value * 0x010101u) || colours[1] != (0x80000000u | (0x80u - op.value) / 2u * 0x010101u)))
        {
            g_framesOther.fetch_add(1u, std::memory_order_relaxed);
            return false;
        }
        std::memcpy(op.table, data, size);
        op.pad = show ? host_ui::LinesForPicture() : sun_flare::takeQuestion();
        after[0][0] |= left;
        out.clear();
        appendOp(out, op, true); // the registers
        out.insert(out.end(), reinterpret_cast<const uint8_t *>(after), reinterpret_cast<const uint8_t *>(after + left + 1u));
        g_frames.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    void enable(bool on)
    {
        g_enabled = on && effect_draws::g_enabled;
        g_path3Filter.store(g_enabled ? betweenFrames : nullptr, std::memory_order_release);
    }

#if !defined(KAMITE_RELEASE)
    void report(std::FILE *file)
    {
        std::fprintf(file, "screen effects: records %s, packets queued %llu, read at the kick %llu, another shape (run as packets) %llu, sent %llu "
                           "(overwritten before they ran %llu), haze puffs %llu, zoom layers %llu (copies left out %llu), other fans %llu (the GS's: %llu), between frames %llu (another shape %llu), movie frames %llu, listed again after a state load %llu, the filters and the glow by our own functions %llu (by the game's: %llu)\n",
                     g_enabled ? "on" : "off", static_cast<unsigned long long>(g_queued), static_cast<unsigned long long>(g_read),
                     static_cast<unsigned long long>(g_unread), static_cast<unsigned long long>(g_sent.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_late.load(std::memory_order_relaxed)), static_cast<unsigned long long>(g_puffs),
                     static_cast<unsigned long long>(g_zooms), static_cast<unsigned long long>(g_copies),
                     static_cast<unsigned long long>(g_fans), static_cast<unsigned long long>(g_others),
                     static_cast<unsigned long long>(g_frames.load(std::memory_order_relaxed)), static_cast<unsigned long long>(g_framesOther.load(std::memory_order_relaxed)), static_cast<unsigned long long>(g_movieSent.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_rebuilt), static_cast<unsigned long long>(g_passes), static_cast<unsigned long long>(g_passesLeft));
    }
#endif
}
