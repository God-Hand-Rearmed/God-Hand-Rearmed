#pragma once

// Native audio step 2 (the tech deck's native-next.md item 6; audio-map.md "Step 2: the map", "Grilled (K, Dec 11):
// step 2"): the sound-effect side's IOP work as IOP natives inside the running snddrv.irx ("rd9_sound_driver" 1.100),
// in place, the step 1 recipe:
//   +0x2C0C  the worker's ENVX poll (which keyed-on voices ended: the EE's status flags);
//   +0x2FFC  the worker's status for the EE (voices, streams, its 7 counter words);
//   +0x3130  the worker's copy of the EE's orders (voice orders, stream orders, core records);
//   +0x0B48  the worker's reverb pass (a reverb change declines: libsd's SetEffectAttr clears the work area by DMA);
//   +0x2D5C  the worker's voice pass (new voices, key on / off, volumes, pitch, release) and per core the reverb sends,
//            core 1's MMIX, KON and KOFF;
//   +0x0F48 / +0x118C / +0x12F4  fno 0 / 3 / 6 (module memory only).
// libsd's accessors the worker calls (SetParam, GetParam, SetSwitch, SetAddr, Note2Pitch) run inside the natives as
// the guest's code does them, its register table read from libsd's memory; the SPU2 registers through the IOP memory
// (NativeServices::spu2Read16 / spu2Write16), its writes applied in the guest's order once the native cannot decline.
// The worker's loop (sleep, the voice lock, its busy counters), fno 1 / 2, the 240 Hz tick, SDRDRV and libsd's own
// DMA / interrupt / boot code stay the module's until the IOP-off step (K, Dec 11). No IOP time is charged (K, Dec 10).
namespace kamite::audio::snd_native
{
    // native.cpp installFromEnvironment, before the guest boots. KAMITE_NATIVE_AUDIO_SE (hidden, GHR.ini [Runtime]):
    //   unset      = shadow in dev replays (replaying), off in play;
    //   shadow     = the native runs, its RAM writes are put back and its SPU2 writes kept aside, the interpreted
    //                function runs, and at its return both are compared: the module image (less the regions other
    //                threads write: the command block, the RPC buffer, the tick's and fno 2's counters) and every SPU2
    //                access the function made through libsd's accessors (address, value, order); a register that read
    //                differently (an envelope that moved between the native's read and the module's) skips the call;
    //   live (1)   = the native instead of the interpreted function;
    //   0          = off; also off whenever KAMITE_NATIVE_AUDIO is 0.
    // output: <output>.iopnative.txt takes its rows (iop_report.h, with CRI's).
    void install(const char *output, const char *header, bool replaying);

    // At exit (native::flush): the shadow summary, and a line per native in the log.
    void end();
}
