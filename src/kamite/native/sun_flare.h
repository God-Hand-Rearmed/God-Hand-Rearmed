#pragma once

// The sun's lens flare asks whether something hides the sun: func_002F1758, the main loop's last call while a flare is on. The
// PS2 waits for its picture and reads 16 pixels of the depth back. Here the question goes to the renderer with the next clear
// (kScreenClear's pad: the depth is read just before it is cleared, so of the whole picture), and the flare takes the newest
// answer there is. The game never waits for the graphics card: that held it for most of a frame on a handheld, every frame the
// sun was in the picture. The flare answers a frame later, which its brightness, eased over 5 to 20 updates, doesn't show.

#include <cstdint>

class PS2Runtime;

namespace kamite::native::sun_flare
{
    // Our function in func_002F1758's slot. replaying: the answer is always the question before's, waited for if need be, so a
    // replay's memory doesn't depend on how fast the pictures are drawn.
    void install(bool replaying);

    // A question on kScreenClear's pad: asked | number << 18 | the row << 9 | the first of 16 pixels. 0: none
    constexpr uint32_t kAsked = 0x80000000u, kNumbers = 0x2000u, kPixels = 16u;
    constexpr uint32_t pack(uint32_t number, uint32_t left, uint32_t row) { return kAsked | (number % kNumbers) << 18 | row << 9 | left; }
    constexpr uint32_t left(uint32_t question) { return question & 0x1FFu; }
    constexpr uint32_t row(uint32_t question) { return question >> 9 & 0x1FFu; }

    // The game's next picture starts (screen_draws.cpp, the game's thread): the question that goes with its clear, 0: none
    uint32_t takeQuestion();
}
