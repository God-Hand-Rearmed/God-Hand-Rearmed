#pragma once

// Native audio step 1a (the tech deck's native-next.md item 6; audio-map.md "Step 1 design"): the work of CRI's PSMOUT
// callback as IOP natives inside the running cri_adxi.irx (CRI ADX driver 9.67, the IOP side of the game's streams):
//   +0x6398  the RCV pass: every started stream's rate converter (48k copy or 24k -> 48k) into its 1 KB ring;
//   +0x50EC  the mixer of one SPU2 core: the streams' rings mixed (per-slot gain, int32 sum, clamp) into the ADMA blocks.
// +0x2030 (the callback itself) stays interpreted; step 1b part 2 runs it inside +0x55F8 (the PSMOUT thread's period). The natives are exact to the module (the reference: the audio kit's
// find/S1a_tree.c, proven against the original words) and leave the lock globals as a balanced lock / unlock leaves
// them. They run at the call, at once: no IOP time is charged (K, Dec 9). A native that meets anything the module could
// not finish (an unknown ring type or converter, an error callback, a division trap, a loop that would never end) puts
// back what it wrote and lets the interpreted function run.
namespace kamite::audio::cri_native
{
    // native.cpp installFromEnvironment, before the guest boots. KAMITE_NATIVE_AUDIO (hidden, GHR.ini [Runtime]):
    //   unset      = live (play, replays, releases);
    //   shadow     = the native runs, its writes are kept aside and put back, the interpreted function runs, and at its
    //                return both are compared over what the native wrote and the module's image (dev builds; all IOP
    //                RAM is no use: other IOP threads, interrupts, DMA and the EE's RPCs write it while the module's code
    //                runs; in the image they write the ADMA interrupt's flags and the RPC server's buffer, left out);
    //   live (1)   = the native instead of the interpreted function;
    //   0          = off.
    // output: <output>.iopnative.txt takes the shadow's summary (the .native.txt format); header: its first line.
    // KAMITE_NATIVE_AUDIO_TICK (hidden, step 1b part 1: the main tick f_11B4): unset = live (K's go, Dec 10); shadow /
    // live (1) / 0 as above; its shadow also compares every SIF DMA reply.
    // KAMITE_NATIVE_AUDIO_PSMOUT (hidden, step 1b part 2: the PSMOUT thread's period f_55F8: libsd's half, the finished
    // half's ADMA blocks DATA -> FREE, then the callback's work, the RCV pass and the core's mixer, as above): unset =
    // live (K's go, Dec 10); shadow / live (1) / 0; off whenever KAMITE_NATIVE_AUDIO is.
    // KAMITE_NATIVE_AUDIO_RPC (hidden, step 1b part 3: the SIF RPC server f_0720 and the handlers the game calls that stay
    // in the module's memory: DTX open / close, SJX create / destroy / init, IOPRNA create / destroy / init, SJUNI create,
    // ring destroy; 0x40C..0x40F (kernel / libsd) run the module's code): unset = shadow in dev replays (replaying), off
    // in play; shadow / live (1) / 0; its shadow also compares the reply (the RPC buffer).
    void install(const char *output, const char *header, bool replaying);

    // At exit (native::flush): the shadow summary, and a line per native in the log.
    void end();
}
