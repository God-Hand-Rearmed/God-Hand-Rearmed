#pragma once

// The player's disc image must match the region of the recompiled code in this build.
// ADAPTED from the Urban Reign port's src/urban/game_disc.h (serial, boot ELF, hash and the disc file list are the game's).

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace kamite
{
#if defined(KAMITE_PAL)
    inline constexpr bool kPalBuild = true;
    inline constexpr const char *kSerial = "SLES-54490";
    inline constexpr const char *kDiscEdition = "Europe (PAL), SLES-54490";
    inline constexpr const char *kBootElfPath = "SLES_544.90";
    inline constexpr const char *kBootElfSha256 = "df003f9b477037d9cc0a6e861e73278c527d14810e5a891d5e2235a027e41ddb";
    inline constexpr uint32_t kDataAfsEntries = 1563u;
#else
    inline constexpr bool kPalBuild = false;
    inline constexpr const char *kSerial = "SLUS-21503";
    inline constexpr const char *kDiscEdition = "USA, SLUS-21503";
    inline constexpr const char *kBootElfPath = "SLUS_215.03";
    inline constexpr const char *kBootElfSha256 = "1742f95bef65bdb2aa57b7a77df4ac7619a092e9646e1ea325bc32ec8a64f3cd";
    inline constexpr uint32_t kDataAfsEntries = 1445u;
#endif
    inline constexpr const char *kGameTitle = "God Hand";
    inline constexpr const char *kWindowTitle = "God Hand: Rearmed";

    struct DiscFile
    {
        const char *path;   // ISO9660 path (PS2CdImage::normalizeKey accepts '/' or '\\', no ";1")
        uint64_t size;      // a different size is reported as a warning
        bool required;
        const char *what;
    };

    inline constexpr DiscFile kDiscFiles[] = {
        {"SYSTEM.CNF", kPalBuild ? 56u : 57u, true, "boot configuration"},
        {kBootElfPath, kPalBuild ? 3626976u : 3607008u, true, "boot ELF"},
        {"MODULES/IRX.IMS", 314304u, true, "IRX module archive"},
        {"MODULES/IOPRP310.IMG", 278353u, true, "IOP replacement (reboot) image"},
        {"_DATA.AFS", kPalBuild ? 2033750016u : 1541885952u, true, "CRI AFS archive"},
        {"GODHAND.FST", kPalBuild ? 36760u : 32944u, true, "file table"},
        {"0FLISTDV.DIR", 23u, false, "file list (\"WOLVES.FST\\r\\n_DATA.AFS\\r\\n\")"},
    };

    struct DiscCheckResult
    {
        bool ok = false;
        std::string error;
        std::filesystem::path bootElfPath;
    };

    // The first *.iso / *.chd in the search roots whose SYSTEM.CNF matches this build (empty path if none).
    std::filesystem::path findDiscImage(const std::vector<std::filesystem::path> &searchRoots);
    // Mounts the image (PS2CdImage singleton), checks SYSTEM.CNF, the disc files above and the boot ELF's SHA-256, and
    // writes the boot ELF under cacheDir for PS2Runtime::loadELF.
    DiscCheckResult verifyDiscAndPrepare(const std::filesystem::path &image, const std::filesystem::path &cacheDir);
}
