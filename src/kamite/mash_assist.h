#pragma once

#include <cstdint>

class PS2Runtime;

// Mash Assistic ([Game] MashAssist, OPTIONS > Controls > Controller, off by default, live): the game's mash and waggle
// events take held input. While Gene struggles (an enemy's grab, his own stun mash-out), holding any face button counts
// as 7 presses a second (4 or 5 game frames apart) and holding the left stick off centre at all as a stick flick every fourth game frame; in the
// mash moves (Pummel, Spanking, Stinger, Cobra Twist, the spin and the rest of the eleven), holding Circle (B) does; in
// Azel's hold (the kick exchange), holding Circle counts as 20 presses a second toward breaking it.
//
// How: a hook just before each of those states' read of the pressed-buttons word (GameWork +0x08) adds the press to the
// word, on the game frames it counts. Nothing else is sent: the struggle reads what a fast human would have pressed,
// and every other frame and state is untouched. Research and the sites: the notes' claude/mash-assist.md.
namespace kamite::mash_assist
{
    // Before the game starts: the hooks and the GHR.ini value (KAMITE_MASH_ASSIST).
    void install(PS2Runtime &runtime);

    bool enabled();
    // Before a mash move's read of the pressed word, when on: Circle held adds its press to the word (the native moves in
    // game/gene/mash_moves.cpp call it where the recompiled ones have the hook).
    void beforeMoveRead(uint8_t *rdram);
    // ... and before a struggle's read (game/enemies/act_a.cpp): a held face button and the stick.
    void beforeStruggleRead(uint8_t *rdram);
    // Azel's count of Gene's presses while he holds him (enemy phase 90, func_002383D0 in game/enemies/act_a.cpp; the kick
    // exchange): Circle's bit when on, Circle is held and a press is due at the count's own pace, else 0. The caller ORs
    // it into its own read only: Gene's kicks (the cockpit's mash, a mash move read) keep the mash moves' pace.
    uint32_t pummelCountPress(uint8_t *rdram);
#ifdef KAMITE_RATE_LAB
    void forgetPresses(); // the natives' fuzzer: every run starts alike
#endif
    // Live (the OPTIONS screen): the next read follows; keeps the variable in step for test cases.
    void setEnabled(bool on);
}
