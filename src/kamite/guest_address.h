#pragma once

#include <cstdint>

namespace kamite
{
    // Translate a fixed guest address from the USA version used by the source code.
    // Pointers obtained from guest RAM or the emulated CPU are already regional.
    consteval uint32_t guestAddress(uint32_t usa)
    {
#if defined(KAMITE_PAL)
        switch (usa)
        {
#define X(usaAddress, palAddress) case usaAddress: return palAddress;
#include "pal_guest_addresses.inc"
#undef X
        }
        throw "Missing PAL guest address";
#else
        return usa;
#endif
    }
}
