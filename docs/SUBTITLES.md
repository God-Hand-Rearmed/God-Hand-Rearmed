# Subtitles and closed captions

Timed English lines for the cutscenes, the movies and the voices heard in play, drawn over the picture. Settings are
under Interface > Subtitles, in the launcher and in game. They are saved in GHR.ini `[Subtitles]` and take effect at
once.

| Setting | Key | Default |
|---|---|---|
| Subtitles | `Subtitles` | on |
| Speaker Names (shown when Subtitles is on) | `SpeakerNames` | on |
| Position: Bottom, or Above the speaker (shown when Subtitles is on) | `Position` = `bottom` / `source` | bottom |
| Text Size (shown when Subtitles is on) | `TextSize` (50 to 200) | 100 |
| Sound Captions | `SoundCaptions` | off |
| Music Captions | `MusicCaptions` | off |
| Background | `Background` (0 to 100) | 75 |

## The data

Two tab-separated files with no header row, shipped in `resources/subtitles/`. A `subtitles/` folder in the play folder
that holds both files is used instead, so a newer or corrected set can be dropped in without a rebuild.

- `audio.tsv`: `id`, `kind`, `sector`, `signature`. The kind is `event` (a cutscene's ADX), `movie`, `sample` (an SPU2
  sound) or `music`. The sector is the stream's first disc sector on the USA disc. The signature is the sample's
  first 64 bytes after its leading ADPCM block, written as 128 hex digits (`-` when there is none).
- `subtitles_en.tsv`: `id`, `start_ms`, `end_ms`, `speaker`, `text`. In `text`, a literal `\n` starts a new line. The
  speaker is empty when unknown, `*` for a sound and `*music` for music.

The lines were made by speech recognition on the disc's audio. For the cutscenes, movies and voice streams the voices
were separated from the music and effects first (Demucs htdemucs), then transcribed with Whisper large-v3 with a glossary
of the game's names, and filtered (Whisper's own silence rule, known hallucinations, lines copied from the prompt,
repetition). A proofreading pass fixed clear mishearings from context. They have not all been checked by ear.

## How it knows what is playing

The game itself is not changed. The captions only watch:

- Disc reads by the IOP (`iop_cdvd.cpp`) and the EE (`CD.cpp`: `sceCdRead`, `sceCdReadChain`, `sceCdStRead`).
  These are a fallback for cutscene audio.
- `func_0032DA28`: an ADX started from a registered disc partition. Its sector comes from the ADXF partition table, read
  the same way as `adxf_GetFnameRangeEx` (0x324640). This is the exact start of a cutscene line.
- `cEvent_endPlay` (0x297128): the cutscene ended or was skipped.
- `sceCdStStart`, then the first picture from `sceMpegGetPicture`, starts a movie's lines. `sceCdStStop` or
  `sceMpegDelete` ends them.
- SPU2 key-on (`audio/spu2.cpp`): the sample's signature.
- Above the speaker: `SdeVoiceOrderMake` (0x37CE20) gives the sound driver's live voice table and the `cSndSeVoice`
  list. Each voice's position is projected as `cCamera_getScreenPos` (0x138470) does. A sound whose source can't be
  placed stays at the bottom.

The drawing is `captions.cpp`, through `host_ui::SetCaptionDraw` on the ImGui overlay. It sits under the port's screens,
the F2 menu and the OSD. It uses the shipped Roboto and Archivo Narrow fonts.

## Limits

- USA disc (SLUS-21503) only, like the rest of the port.
- The clock runs on host time from the line's start event. It is not locked to the audio's playback position.
- Speakers in mixed cutscene recordings are not placed on screen. Only voices heard in play can be.
