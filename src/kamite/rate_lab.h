#pragma once

#include <cstdint>

class PS2Runtime;
struct R5900Context;

// The rate lab (dev builds made with -DKAMITE_RATE_LAB=ON only; claude/rate-lab.md): a case's state, loaded again and
// again, with one object put into one of its states (mode / phase / step) each time and left alone for a while, the same at
// 30 and at 60 FPS. tools/fps60/lab.py compares the two runs, so every state of Gene and the enemies is checked for rules
// that don't follow the frame rate, without anybody playing it.
namespace kamite::rate_lab
{
#ifdef KAMITE_RATE_LAB
    bool on();                             // KAMITE_LAB=<trials file>
    enum class Next { Continue, Reload, Finish };
    Next frame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime); // a game frame with the state loaded (test_mode's frame hook)
    void pad(uint8_t *status);             // the trial's buttons and stick, over the neutral sample
    void loaded();                         // the state has loaded (again)
    uint32_t roll(uint32_t site, uint32_t object, bool real); // the same roll at both rates: by site, trial and its count in the update
    bool liveRolls();                      // the trial has rolls=1: the game's own numbers (and the 60 FPS pairing), not roll()'s
#else
    constexpr bool on() { return false; }
    enum class Next { Continue, Reload, Finish };
    inline Next frame(uint8_t *, R5900Context *, PS2Runtime *) { return Next::Finish; }
    inline void pad(uint8_t *) {}
    inline void loaded() {}
    inline uint32_t roll(uint32_t, uint32_t, bool) { return 0u; }
    constexpr bool liveRolls() { return false; }
#endif
}
