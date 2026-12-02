#pragma once

#include <cstdint>
#include <vector>

// A sound of the game's SE bank (.ses: "SES\0", f32 version; u32s at +0x10.. = sections: +0x10 the sound table (u32
// count, then from +0x20 0x30-byte records: +4 u16 tone, +6 type, +0xF 0x80 = unused, +0x10 u8 volume 0..127, +0x21 random
// count n: the id plays as id + irand % (n + 1)), +0x20 the tone table (16 bytes each: u32 offset into the sample data,
// u32 sample rate), +0x28 / +0x2C the sample data (PS-ADPCM)) as 16-bit mono PCM. Plain std: the launcher (core.ses's
// menu sounds) and the game (taunt_voice: Gene's taunt lines from pl00.ses).
namespace kamite::ses_bank
{
    struct Sound
    {
        std::vector<int16_t> pcm;
        int rate = 0;
        float volume = 1.0f; // the record's volume / 127
        int randomCount = 0; // +0x21
    };
    // False when the bank or the record is not what the header above describes (or the record is unused).
    bool decode(const std::vector<uint8_t> &ses, int record, Sound &out);
}
