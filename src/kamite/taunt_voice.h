#pragma once

#include <cstddef>
#include <cstdint>

class PS2Runtime;

// The taunts' voice lines through the port, at the Voices volume (K, Dec 2; the game plays them as bank sounds on the
// SPU2, which follow Sound Effects). Gene's two taunts call their line from their SEQ (cSnd_SeCall 0x2CBA48 (snd, bank,
// id, obj, ...) from Motion_seq_ctr): Threatening (pl00 entry 139) id 230 at frame 24, 230-232 at random (the record's
// random count); Loser (551) id 218 at frame 19 (218 is also his motions 539 / 547-549: only while a taunt plays).
// Those are decoded from the player's disc at boot (se/pl00.ses, bank 3, record = id - 200; never shipped) and played
// by raylib at the record's volume x Voices; the game's call returns 0 (no handle, as a refused sound). Playing as
// Olivia (setHer), her own lines (olivia_voice) start with the taunt instead and Gene's calls during it are refused,
// and the rest of his voice (ids 200-267 for the player) is answered by hers where K mapped one (olivia_voice::playVoice),
// shaped to the loudness of his line for that id (measured from the same bank at boot).
namespace kamite::taunt_voice
{
    // main.cpp, after the disc's files are open (and after olivia_player::install, which calls setHer).
    void install(PS2Runtime &runtime);

    // Playing as Olivia: her third taunt's pack entry (0 = none) and her voice state (olivia_voice::State) for the player.
    struct Her
    {
        uint32_t taunt3 = 0u;
        int (*state)(const uint8_t *rdram, uint32_t player) = nullptr;
    };
    void setHer(const Her &her);

    // The loudness her lines are brought to: Gene's taunt lines' active RMS x their record volume, averaged (0 before
    // install or when the disc's bank wasn't read; olivia_voice then uses its own fallback).
    float geneLevel();
    // RMS over the 20 ms windows louder than a tenth of the loudest one (the speech, not its pauses), samples -1..1.
    float activeRms(const float *x, size_t n, int rate);
}
