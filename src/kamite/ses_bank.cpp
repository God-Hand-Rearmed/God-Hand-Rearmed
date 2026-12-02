#include "kamite/ses_bank.h"

#include <algorithm>
#include <cstring>

namespace kamite::ses_bank
{
    bool decode(const std::vector<uint8_t> &ses, int record, Sound &out)
    {
        auto u32 = [&](size_t o) -> uint32_t {
            return o + 4 > ses.size() ? 0u : static_cast<uint32_t>(ses[o]) | (static_cast<uint32_t>(ses[o + 1]) << 8) |
                                             (static_cast<uint32_t>(ses[o + 2]) << 16) | (static_cast<uint32_t>(ses[o + 3]) << 24);
        };
        if (ses.size() < 0x40 || std::memcmp(ses.data(), "SES", 4) != 0)
            return false;
        const uint32_t table = u32(0x10), tones = u32(0x20), toneBytes = u32(0x24), data = u32(0x28), dataSize = u32(0x2C);
        if (record < 0 || static_cast<uint32_t>(record) >= u32(table) || data + static_cast<uint64_t>(dataSize) > ses.size())
            return false;
        const size_t entry = table + 0x20 + 0x30 * static_cast<size_t>(record);
        if (entry + 0x30 > ses.size() || (ses[entry + 0xF] & 0x80) != 0)
            return false;
        const uint32_t tone = static_cast<uint32_t>(ses[entry + 4]) | (static_cast<uint32_t>(ses[entry + 5]) << 8);
        if (16ull * (tone + 1) > toneBytes)
            return false;
        const uint32_t offset = u32(tones + 16 * tone);
        out.rate = static_cast<int>(u32(tones + 16 * tone + 4));
        out.volume = std::clamp(static_cast<float>(ses[entry + 0x10]) / 127.0f, 0.0f, 1.0f);
        out.randomCount = ses[entry + 0x21];
        if (out.rate < 4000 || out.rate > 96000 || offset >= dataSize)
            return false;
        // PS-ADPCM: 16-byte frames (shift | filter << 4, flags (bit 0: last frame), 14 bytes = 28 samples).
        static constexpr int kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
        int s1 = 0, s2 = 0;
        out.pcm.clear();
        for (size_t p = data + offset; p + 16 <= data + static_cast<size_t>(dataSize); p += 16)
        {
            const int shift = ses[p] & 15, filter = std::min(ses[p] >> 4, 4);
            for (int i = 0; i < 28; ++i)
            {
                const uint8_t b = ses[p + 2 + i / 2];
                int v = (i & 1) ? (b >> 4) : (b & 15);
                if (v > 7)
                    v -= 16;
                v = shift <= 12 ? (v << 12) >> shift : 0;
                v += (s1 * kFilter[filter][0] + s2 * kFilter[filter][1]) >> 6; // floor, as the SPU2
                v = std::clamp(v, -32768, 32767);
                out.pcm.push_back(static_cast<int16_t>(v));
                s2 = s1;
                s1 = v;
            }
            if ((ses[p + 1] & 1) != 0)
                break;
        }
        return !out.pcm.empty();
    }
}
