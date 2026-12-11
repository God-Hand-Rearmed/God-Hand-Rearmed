#pragma once

// snddrv.irx ("rd9_sound_driver" 1.100) and the libsd.irx accessors it calls: every table, global and field the step 2
// natives use (snd_native.cpp), by module offset (the audio kit's irx/snddrv.irx.s, libsd.irx.s; the tech deck's
// audio-map.md "Step 2: the map", the kit's find/B.md section 4). The data stays in IOP RAM in the module's layout
// through the audio rung (K, Dec 10).

#include <cstdint>

namespace kamite::audio::snd_layout
{
    // ---- snddrv.irx (module-relative) ----
    inline constexpr uint32_t kImageSize = 0x7354u; // .text .. the end of .bss

    // functions the natives replace
    inline constexpr uint32_t kRpcInit = 0x0F48u;      // fno 0: the EE's command / status block addresses
    inline constexpr uint32_t kRpcBankA = 0x118Cu;     // fno 3: a bank record (table A, voice kind 1)
    inline constexpr uint32_t kRpcBankB = 0x12F4u;     // fno 6: a bank record (table B, voice kind 4)
    inline constexpr uint32_t kReverb = 0x0B48u;       // the worker's reverb pass
    inline constexpr uint32_t kPollEnvelopes = 0x2C0Cu; // the worker's ENVX poll
    inline constexpr uint32_t kVoicePass = 0x2D5Cu;    // the worker's voice orders + per-core VMIXE / MMIX / KON / KOFF
    inline constexpr uint32_t kStageStatus = 0x2FFCu;  // the worker's status for the EE
    inline constexpr uint32_t kTakeOrders = 0x3130u;   // the worker's copy of the EE's orders

    // tables and buffers
    inline constexpr uint32_t kState = 0x3E70u;        // the driver's globals (below: State)
    inline constexpr uint32_t kOrders = 0x3FD0u;       // 48 voice orders x 0x20 (Order), copied from the command block
    inline constexpr uint32_t kStatusOut = 0x45D0u;    // the 0x800 status block sent to the EE by fno 2
    inline constexpr uint32_t kCommand = 0x4DD0u;      // the 0x800 command block fno 2 receives from the EE
    inline constexpr uint32_t kRpcBuffer = 0x55D0u;    // the SIF RPC server's buffer (fno at +0, the result at +0x40)
    inline constexpr uint32_t kRpcBufferEnd = 0x5620u;
    inline constexpr uint32_t kBankB = 0x56E0u;        // bank records x 0x20 (fno 6), up to the voice slots
    inline constexpr uint32_t kSlots = 0x5CE0u;        // 48 voice slots x 0x3C (Slot)
    inline constexpr uint32_t kStreams = 0x6820u;      // 2 stream channels x 0x100 (the CD streams: never opened here)
    inline constexpr uint32_t kCoreRecords = 0x6A20u;  // 2 reverb / core records x 0x20 from the command block
    inline constexpr uint32_t kStatus = 0x6B60u;       // 48 voice statuses x 8 {h flags, w id}
    inline constexpr uint32_t kBankA = 0x6CE0u;        // bank records x 0x20 (fno 3), up to the stream orders
    inline constexpr uint32_t kStreamOrders = 0x72E0u; // 2 stream orders x 0x40 from the command block
    inline constexpr uint32_t kVoices = 48u, kOrderSize = 0x20u, kSlotSize = 0x3Cu, kStatusSize = 8u, kBankSize = 0x20u;
    inline constexpr uint32_t kCommandOrders = 0x600u, kCommandStreams = 0x680u, kCommandEnd = 0x6C0u;

    // command block -> status block (fno 2's exchange; the worker stages the status)
    inline constexpr uint32_t kStatusStreams = 0x180u; // the stream channels' state, 0x200 bytes
    inline constexpr uint32_t kStatusWords = 0x3C0u;   // 7 words: pass count, busy us (tick, worker, fno 2: last / max)

    // the driver's globals (offsets from kState; the worker gets kState in $a0)
    struct State
    {
        static constexpr uint32_t passCount = 0x10u;    // the worker's passes
        static constexpr uint32_t tickCount = 0x14u;    // the 240 Hz tick's passes (the tick thread)
        static constexpr uint32_t eeCommand = 0x28u;    // fno 0
        static constexpr uint32_t eeStatus = 0x2Cu;     // fno 0
        static constexpr uint32_t ordersTaken = 0x30u;  // h: 1 once the worker took orders
        static constexpr uint32_t statusStaged = 0x32u; // h: 1 once the worker staged a status
        static constexpr uint32_t voiceLock = 0x34u;    // semaphore id (the worker's loop and fno 2)
        static constexpr uint32_t streamLock = 0x38u;   // semaphore id (the stream state)
        static constexpr uint32_t appliedCore = 0xD4u;  // 2 x 0x20: the core records as applied (h0 reverb mode)
        static constexpr uint32_t appliedCore1Mix = 0xF6u; // h: core 1's applied record +2 (bit 0: core 1 MMIX 0xFCF)
        static constexpr uint32_t coreChanged = 0x114u; // bits: 1 << core (reverb sends to rewrite), 4 (core 1 MMIX)
        static constexpr uint32_t keyOn = 0x118u;       // [2] this pass's KON per core
        static constexpr uint32_t keyOff = 0x120u;      // [2] this pass's KOFF per core
        static constexpr uint32_t reverbSends = 0x128u; // [2] voices sent to reverb (VMIXEL / VMIXER)
        static constexpr uint32_t reverbSendsWere = 0x130u; // [2] the same at the start of the pass
        static constexpr uint32_t tickBusy = 0x140u;    // last / max busy us (the tick thread)
        static constexpr uint32_t workerBusy = 0x148u;  // last / max (the worker's loop)
        static constexpr uint32_t rpcBusy = 0x150u;     // last / max (fno 2)
    };

    // a voice order (the EE's SndVoiceOut, 0x20)
    struct Order
    {
        static constexpr uint32_t flags = 0x0u;   // h: 0x2 start, 0x10 key off, 0x20 fast release, 0x200 / 0x4000 / 0x8000
        static constexpr uint32_t b2 = 0x2u;      // b
        static constexpr uint32_t kind = 0x3u;    // b: 1 bank A, 2 stream, 4 bank B
        static constexpr uint32_t id = 0x4u;      // w
        static constexpr uint32_t w8 = 0x8u;      // w (a stream's id)
        static constexpr uint32_t bank = 0xCu;    // h
        static constexpr uint32_t hE = 0xEu;      // h
        static constexpr uint32_t program = 0x10u; // h
        static constexpr uint32_t stream = 0x12u; // h: stream channel
        static constexpr uint32_t h14 = 0x14u;    // h: a stream's block index
        static constexpr uint32_t flags2 = 0x16u; // h: bit 0 reverb send
        static constexpr uint32_t note = 0x18u;   // h: 1/128 semitone
        static constexpr uint32_t volL = 0x1Au;   // h: raw VOLL (signed in Pro Logic II)
        static constexpr uint32_t volR = 0x1Cu;   // h
    };

    // a voice slot (0x3C)
    struct Slot
    {
        static constexpr uint32_t flags = 0x0u;   // h: 0x2 keyed on, 0x10 key off sent, 0x20 released, 0x4000, 0x8000
        static constexpr uint32_t b4 = 0x4u, kind = 0x5u;
        static constexpr uint32_t pending6 = 0x6u, pending8 = 0x8u; // h: flags merged into the next order's
        static constexpr uint32_t core = 0xAu;    // h: voice / 24
        static constexpr uint32_t voice = 0xCu;   // h: voice % 24
        static constexpr uint32_t reg = 0xEu;     // h: core | voice << 1 (libsd's register argument)
        static constexpr uint32_t playing = 0x10u; // w: passes with ENVX > 0
        static constexpr uint32_t id = 0x14u;     // w
        static constexpr uint32_t w18 = 0x18u;    // w
        static constexpr uint32_t bank = 0x1Cu, hE = 0x1Eu, program = 0x20u, stream = 0x22u, h24 = 0x24u, flags2 = 0x26u;
        static constexpr uint32_t note = 0x28u, volL = 0x2Au, volR = 0x2Cu, adsr1 = 0x2Eu, adsr2 = 0x30u, pitch = 0x32u;
        static constexpr uint32_t start = 0x34u;  // w: SPU2 address (SSA)
        static constexpr uint32_t rate = 0x38u;   // w: the sample's rate (Hz)
    };

    // a bank record (0x20; fno 3 / 6 copy the EE's 8 words) and its 16-byte entries
    struct Bank
    {
        static constexpr uint32_t entries = 0x8u; // w: IOP address of the entries
        static constexpr uint32_t spuBase = 0xCu; // w: the bank's SPU2 base
    };
    struct BankEntry
    {
        static constexpr uint32_t offset = 0x0u, rate = 0x4u, adsr1 = 0x8u, adsr2 = 0xAu;
    };
    // a stream channel (0x100: the CD streams' state; read by kind-2 voices)
    struct Stream
    {
        static constexpr uint32_t open = 0x0u, id = 0x4u, rate = 0x20u, blockSize = 0x58u, ring = 0x80u;
    };
    // a core record (0x20: the EE's reverb request; applied copy at State::appliedCore)
    struct Core
    {
        static constexpr uint32_t mode = 0x0u, h2 = 0x2u, depthL = 0x4u, depthR = 0x6u, delay = 0x8u, feedback = 0xAu, wC = 0xCu;
    };

    // ---- libsd.irx (module-relative; its base: the import of export 5) ----
    inline constexpr uint32_t kSdSetParam = 0x39A0u;  // export 5
    inline constexpr uint32_t kSdGetParam = 0x39FCu;  // export 6
    inline constexpr uint32_t kSdSetSwitch = 0x3A5Cu; // export 7
    inline constexpr uint32_t kSdSetAddr = 0x3ACCu;   // export 9
    inline constexpr uint32_t kSdGetAddr = 0x3B30u;   // export 10 (the end of the accessors' code)
    inline constexpr uint32_t kSdNote2Pitch = 0x3BD0u; // export 13
    inline constexpr uint32_t kSdRegisters = 0x4CA0u; // [reg >> 8]: the register's address (KSEG1)
    inline constexpr uint32_t kSdNoteTable = 0x54C0u; // h[12]: semitones
    inline constexpr uint32_t kSdFineTable = 0x54D8u; // h[128]: 1/128 semitones
}
