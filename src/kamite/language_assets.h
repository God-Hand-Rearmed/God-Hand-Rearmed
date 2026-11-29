#pragma once

#include "kamite/game_disc.h"

#include <array>
#include <cstdint>

namespace kamite::language_assets
{
    struct Core
    {
        uint32_t icons;
        uint32_t action;
        uint32_t radar;
    };

    // The sheets share pixels and palettes. Their positions in the core file
    // follow the language's text and artwork.
    inline constexpr Core kUsCore{0xBEBD0u, 0xAA410u, kPalBuild ? 0x11CD70u : 0x11C830u};
    inline constexpr std::array kPalCores{
        Core{0xD1440u, 0xBCC80u, 0x12F5E0u}, // Japanese
        kUsCore,
        Core{0xBEDE0u, 0xAA620u, 0x11CF80u}, // English (Europe)
        Core{0xBF090u, 0xAA8D0u, 0x1294F0u}, // French
        Core{0xBEFB0u, 0xAA7F0u, 0x129410u}, // German
        Core{0xBEFC0u, 0xAA800u, 0x127060u}, // Italian
        Core{0xBEF60u, 0xAA7A0u, 0x1293C0u}, // Spanish
    };

    constexpr Core core(uint32_t language)
    {
        return kPalBuild && language < kPalCores.size() ? kPalCores[language] : kUsCore;
    }
}
