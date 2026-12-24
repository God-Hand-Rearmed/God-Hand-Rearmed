#pragma once

// Subtitles and closed captions: timed lines for the cutscenes, the movies and the voices / sounds heard in play,
// drawn over the picture. The lines come from two tab-separated files (the subtitle exporter's output):
//   audio.tsv          id, kind (event / movie / sample / music), first disc sector, sample signature ("-" if none)
//   subtitles_en.tsv   id, start ms, end ms, speaker ("*" a sound, "*music" music, empty unknown), text ("\n" breaks)
// read from <play folder>/subtitles/ when it has them, else resources/subtitles/.
//
// What plays is learned without changing the game: disc reads (IOP and EE), the ADX player's start (0x32DA28, the
// clip's sector from the ADXF partition table), the cutscene's end (cEvent_endPlay 0x297128), the movie stream's start
// and first picture (sceCdStStart / sceMpegGetPicture), and SPU2 key-ons (the first 64 bytes of the sample). Sounds
// from a voice in the world can be placed above the one making them ("Above source": SdeVoiceOrderMake 0x37CE20 gives
// the live voice table and the cSndSeVoice list, projected as cCamera_getScreenPos does).
//
// GHR.ini [Subtitles] (launcher / Options: Interface, Subtitles):
//   Subtitles=1  SpeakerNames=1  Position=bottom|source  TextSize=100 (50..200)  SoundCaptions=0  MusicCaptions=0
//   Background=75 (0..100)

#include "ps2_runtime.h"

#include <filesystem>

namespace kamite
{
    class IniFile;
}

namespace kamite::captions
{
    // After the runtime is initialised (the function hooks attached): the hooks, the settings from exeDir/GHR.ini
    // (exeDir: the play folder, paths.h), the drawing on the overlay.
    void install(PS2Runtime &runtime, const std::filesystem::path &exeDir);
    // A [Subtitles] setting changed (the OPTIONS screen): all of them re-read from `ini`, at once.
    void applySettings(const IniFile &ini);
}
