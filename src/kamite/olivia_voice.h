#pragma once

// Playable Olivia's own voice lines (K, Dec 2), played by the port instead of Gene's bank sounds (no bank slots used):
// resources/olivia/voice/taunts/<threat | loser | crazy>-<normal | hurt | tension>-<anything>.mp3 / .ogg / .wav, one
// of a state's lines at random (not the last one again), through raylib's audio device at the Voices volume, the
// silence before the voice cut and brought to Gene's taunt loudness (olivia_voice.cpp shape()). taunt_voice starts
// them with her taunts.
namespace kamite::olivia_voice
{
    enum Taunt { Threat = 0, Loser = 1, Crazy = 2 };
    enum State { Normal = 0, Hurt = 1, Tension = 2 };
    int load();                         // scans the folder (any thread, once); returns the number of lines found
    bool playTaunt(int taunt, int state); // any thread; false when that taunt / state has no line (the game's plays)
}
