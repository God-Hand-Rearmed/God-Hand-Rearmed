// The screen effects' native draws. Apart from ps2_native_draw.h, which the recompiled code's precompiled header takes in:
// a change here doesn't rebuild the game.
#pragma once

#include "runtime/ps2_native_draw.h"

#include <atomic>
#include <cstdint>
#include <vector>

constexpr uint32_t kNativeDrawScreen = 7u; // NativeDraw::program: no vertices, a NativeScreenOp in their place (src/kamite/native/screen_draws.cpp)

// A screen effect (the screen-copies rung, the tech deck's claude/copies-map.md): a full-screen pass over the finished 3D
// picture, as what it does rather than the PS2's draws for it. Travels as a side packet of kNativeDrawScreenUnits
// "vertices" (program 7, no GS packet behind it).
enum : uint32_t
{
    kScreenDepthBlur = 1, // the depth of field: table[distance step] = the blurred picture's share, 0..128. Steps: 223 - (z >> 5) below
                          // z 0x1C00, 224 + ((z >> 5) & 31) from there on
    kScreenLastPicture,   // the motion blur: the last shown picture over this one, its share value / 128
    kScreenTone,          // sepia, black and white: table[the picture's green] = the colour, its share in the high byte (0..128)
    kScreenGlowPick,      // the glow's source: the picture where its alpha is over value, times alpha / 128, 128 x 112
    kScreenGlowBlurX,     // its blur, a pass each way: count taps, table[i] = weight (of 128) | (offset + 128) << 8
    kScreenGlowBlurY,
    kScreenGlowAdd,       // added to the picture, times value (R | G << 8 | B << 16, of 128)
    kScreenHaze,          // the heat haze: count puffs of 6 words each (the middle, 4 corners: x | y << 16 in 1/16 PS2 pixels from the
                          // screen's corner, signed; the middle's strength 0..128, none at the edge). value 1: more puffs follow. The last op's pad:
                          // how much they bend the picture, of 65536 (each a lens: 7% in the town); its table[kScreenHazeTime]: the
                          // game's time, in 60ths of a second
    kScreenZoom,          // a heavy hit's zoom blur, one layer: the picture (count bit 0: the last shown one) drawn larger around a point,
                          // over this one (bit 1: added to it). value R | G << 8 | B << 16 | its share << 24, of 128; table: the
                          // point (x | y << 16, 1/16 PS2 pixels), how far in from the screen's edges it starts (a float, PS2 pixels)
    kScreenShow,          // the finished picture becomes the shown one. value: a row's own weight (of 128; the two next to it share the
                          // rest: the game's flicker filter, 128 without). table: the game's packet, count quadwords. pad: the
                          // number of the hitbox lines that go with it (render/ui/host_ui.h), 0: none
    kScreenClear,         // the new picture starts: colour value, the farthest depth. table, count: the same. pad: the sun flare's
                          // question about the depth before it is cleared (native/sun_flare.h), 0: none
                          // (both: the GS draws the packet itself while it lacks a target they need)
    kScreenFan,           // an afterimage, an impact: count fans of kScreenFanWords, value bit 0: of the last shown picture, else of this
                          // one; bit 1: added, not blended. A fan: the middle and 4 corners as the haze's; how far from each its part of
                          // the picture lies (the same way); the depths, the middle's | the corners' << 16 (behind what is nearer); R | G
                          // << 8 | B << 16, of 128; its share, the middle's | the corners' << 8, of 128; 0
    kScreenFill,          // a plain rectangle of the 2D's (a fade): colour value, its share the high byte of 128; pad 1: added instead. At
                          // table[kScreenFillAt]: left | top << 16, right | bottom << 16 (1/16 PS2 pixels), the depth it leaves. Else
                          // as kScreenClear
    kScreenMovie,         // a movie's frame over the whole picture, part by part. value: its width | height << 16; count: the part's first column
                          // | its columns << 16; pad: the depth it leaves | its shape << 16 | 1 << 31 on the last part, which draws. Shape:
                          // 0x7FFF over the whole picture, less = (4/3) / the picture's aspect ratio, of 0x7FFF: undistorted, its own
                          // bars above and below cut as far as 16:9, black beside it past that. In the table's place the columns'
                          // pixels: RGBA, 16 wide, one below the other (kScreenMovieColumns a part: what a side packet holds)
};
struct NativeScreenOp
{
    uint32_t kind = 0u, value = 0u, count = 0u, pad = 0u;
    uint32_t table[256] = {};
};
constexpr uint32_t kScreenFillAt = 252u, kScreenHazeTime = 252u, kScreenFanWords = 14u, kScreenMovieColumns = 8u;
constexpr uint32_t kNativeDrawScreenUnits = (sizeof(NativeScreenOp) + 27u) / 28u;

// A GIF DMA (PATH3) packet on its way (ps2_memory.cpp, on the game's thread as it is sent): true: out goes in its place. Null: none.
using Path3Filter = bool (*)(const uint8_t *data, uint32_t size, std::vector<uint8_t> &out);
inline std::atomic<Path3Filter> g_path3Filter{nullptr};
