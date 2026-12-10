#pragma once

#include <cstdint>

// cri_adxi.irx (CRI ADX driver 9.67) state in IOP RAM: the module's tables, globals and structure fields by name
// (native audio step 1b, K Dec 10: "data stays in IOP RAM in the module's layout ... read and written through named
// fields"). Facts: the audio kit's find/S1_cri.md section 4 and S1a_c.md, checked against the module's code. Offsets of
// tables and globals are module-relative (add the module's base); fields are offsets into one object. When the port
// moves this state into host structures (beyond-PS2 sound mods), this header is what changes.
namespace kamite::audio::cri_layout
{
    // ---- tables (module-relative) ----
    struct Table
    {
        uint32_t offset, stride, count;
    };
    inline constexpr Table kRpcArgs{0xE390u, 4u, 64u};     // RPC fno 0x400 + n: argument of handler n
    inline constexpr Table kRpcHandlers{0xE490u, 4u, 64u}; // RPC fno 0x400 + n: handler n
    inline constexpr Table kDtx{0xE690u, 0x44u, 16u};      // DTX channels (ch0 SJX, ch1 IOPRNA in this game)
    inline constexpr Table kRna{0xEB70u, 0x1Cu, 16u};      // IOPRNA streams
    inline constexpr Table kPsm{0x10D90u, 0x54u, 16u};     // PSM (one per stream: its slots, mixer slots, levels)
    inline constexpr Table kMix{0x117D0u, 0x198u, 2u};     // PSMMIX (one per SPU2 core)
    inline constexpr Table kOut{0x11B00u, 0xA8u, 2u};      // PSMOUT (one per SPU2 core: the ADMA blocks)
    inline constexpr Table kSlot{0x11C50u, 0x24u, 64u};    // PSMSLT (one per stream channel: its RCV)
    inline constexpr Table kRbf{0x12750u, 0x40u, 128u};    // SJRBF rings
    inline constexpr Table kUni{0x14750u, 0x30u, 64u};     // SJUNI rings
    inline constexpr Table kSjx{0x15350u, 0x14u, 32u};     // SJX entries (EE ring <-> IOP ring pairs)
    inline constexpr Table kRcv{0x155D0u, 0x44u, 32u};     // RCV rate converters

    // ---- globals (module-relative) ----
    inline constexpr uint32_t kDtxTicks = 0xD6DCu;     // DTX exchanges run (f_0B24 counts every call)
    inline constexpr uint32_t kPsmLockNest = 0xD820u;  // the PSM lock (f_3188 / f_31D4): nest count,
    inline constexpr uint32_t kPsmLockResult = 0xD824u; //   CpuSuspendIntr's result,
    inline constexpr uint32_t kPsmLockSaved = 0xDC14u; //   and the saved interrupt state
    inline constexpr uint32_t kSjLockNest = 0xD8B0u;   // the SJ lock (f_69A8 / f_69F4), the same three
    inline constexpr uint32_t kSjLockResult = 0xD8B4u;
    inline constexpr uint32_t kSjLockSaved = 0xDC2Cu;
    inline constexpr uint32_t kRnaLockNest = 0xD8A0u;  // the lock around an IOPRNA drain (f_6888 / f_68D4), the same three
    inline constexpr uint32_t kRnaLockResult = 0xD8A4u;
    inline constexpr uint32_t kRnaLockSaved = 0xDC28u;
    inline constexpr uint32_t kAccumulator = 0xD840u;  // -> the 256 x s32 mix accumulator (module +0x113D0)
    inline constexpr uint32_t kIsrFlags = 0xD85Cu;     // [core]: the ADMA interrupt sets it (8 bytes)
    inline constexpr uint32_t kMixByCore = 0xDC08u;    // [core] -> PSMMIX
    inline constexpr uint32_t kCallbackStamps = 0xED40u; // [3]: the PSMOUT callback (f_2030) stores f_2028's result (0) there
    inline constexpr uint32_t kPsmoutCallback = 0x2030u; // the PSMOUT callback (PSMOUT +0x20; its argument: the core)
    inline constexpr uint32_t kPanTable = 0xD700u;     // [31] s32 pan factors 255..0, index pan + 15 / 15 - pan
    inline constexpr uint32_t kBalanceTable = 0xD77Cu; // [31] s32 balance factors, index balance + 15 / 15 - balance
    inline constexpr uint32_t kRcvErrorText = 0xDE50u; // the last RCV error message (f_B504: strncpy, n = 0xFF)
    inline constexpr uint32_t kRcvErrorCallback = 0xDB80u, kRcvErrorArg = 0xDB84u; // RCV error callback (0: none)
    // the SIF RPC server's buffer: the EE's sync RPCs write their arguments there between IOP batches
    inline constexpr uint32_t kRpcBuffer = 0xE590u, kRpcBufferEnd = 0xEB00u;
    // step 1b part 3 (the RPC handlers)
    inline constexpr uint32_t kBaseRate = 0xDBF4u;        // the base sample rate (RPC 0x40C stores it; new RCVs and PSMs take it)
    inline constexpr uint32_t kPsmErrorText = 0x112D0u;   // the last PSM error message (f_32B4: strncpy, n = 0xFF)
    inline constexpr uint32_t kPsmErrorCallback = 0xD830u, kPsmErrorArg = 0xD834u; // PSM error callback (0: none)
    inline constexpr uint32_t kBufferCount = 0xDC00u;     // RPC 0x40A's temporary buffers: count,
    inline constexpr uint32_t kBufferBase = 0xDC04u;      //   base (the word before kMixByCore: core -1 reads it),
    inline constexpr uint32_t kBufferSize = 0xDC10u;      //   size
    inline constexpr Table kBuffers{0x12550u, 8u, 64u};   // the temporary buffers (f_678C sets them, 0x400 bytes apart)
    inline constexpr uint32_t kSjxChannel = 0xDC30u;      // RPC 0x403 keeps DTX channel 0 here
    inline constexpr uint32_t kRnaChannel = 0xDBF0u;      // RPC 0x40A keeps DTX channel 1 here
    inline constexpr uint32_t kRbfVtable = 0xD8F0u, kUniVtable = 0xD930u;              // what SJRBF / SJUNI_Create put at +0
    inline constexpr uint32_t kRbfName = 0xCB70u, kUniName = 0xCD50u;                  // ... and at +8
    inline constexpr uint32_t kRbfErrorCallback = 0x6A60u, kUniErrorCallback = 0x7D00u; // ... and as the error callback

    // ---- DTX channel (0x44): a ping-pong exchange of one 0x880-byte work area each way per vblank ----
    struct Dtx
    {
        static constexpr uint32_t used = 0x00u;      // s8: 1 = open
        static constexpr uint32_t state = 0x01u;     // s8: 1 = waiting for the EE, 0 = to send
        static constexpr uint32_t eeFlag = 0x02u;    // s8: set to 1 by the open (the EE's copy of the struct uses it)
        static constexpr uint32_t seq = 0x08u;       // the last sequence number sent or received
        static constexpr uint32_t buffer = 0x0Cu;    // IOP work area (the EE's packets land here, replies leave from here)
        static constexpr uint32_t payload = 0x10u;   // work area length - 0x40 (the callbacks' size argument)
        static constexpr uint32_t header = 0x14u;    // -> the work area's last 0x40 bytes
        static constexpr uint32_t peer = 0x18u;      // EE work area
        static constexpr uint32_t length = 0x1Cu;    // work area length (0x880)
        static constexpr uint32_t recv = 0x20u;      // receive callback (null: skipped), +0x24 its argument
        static constexpr uint32_t recvArg = 0x24u;
        static constexpr uint32_t send = 0x28u;      // send callback, +0x2C its argument
        static constexpr uint32_t sendArg = 0x2Cu;
        static constexpr uint32_t dma = 0x30u;       // the SIF DMA descriptor: source, destination, size, attribute
        static constexpr uint32_t dmaId = 0x40u;     // sceSifSetDma's result
        static constexpr uint32_t headerSeq = 0x3Cu; // in the header: the sender's sequence number
    };

    // ---- SJX entry (0x14): an EE mirror ring and its IOP ring ----
    struct Sjx
    {
        static constexpr uint32_t used = 0x00u;   // s8
        static constexpr uint32_t xid = 0x02u;    // u16
        static constexpr uint32_t ring = 0x04u;   // IOP SJUNI
        static constexpr uint32_t mirror = 0x08u; // EE ring (the EE's address)
        static constexpr uint32_t line = 0x0Cu;
        static constexpr uint32_t eeObject = 0x10u;
    };
    // a 16-byte record in a SJX packet (either way)
    struct SjxRecord
    {
        static constexpr uint32_t size = 0x10u;
        static constexpr uint32_t kind = 0x00u;   // u8: 0 = a chunk
        static constexpr uint32_t line = 0x01u;   // u8
        static constexpr uint32_t xid = 0x02u;    // u16
        static constexpr uint32_t handle = 0x04u; // to the IOP: the SJX entry; to the EE: the EE object
        static constexpr uint32_t chunk = 0x08u;  // address, length
    };
    inline constexpr uint32_t kPacketCount = 0x00u, kPacketRecords = 0x10u, kPacketMaxRecords = 0x80u;

    // a 16-byte IOPRNA record (EE -> IOP)
    struct RnaRecord
    {
        static constexpr uint32_t size = 0x10u;
        static constexpr uint32_t kind = 0x00u;   // s16 (S1_cri.md section 3)
        static constexpr uint32_t handle = 0x04u; // the RNA
        static constexpr uint32_t arg = 0x08u;
        static constexpr uint32_t arg2 = 0x0Cu;
    };

    // ---- IOPRNA stream (0x1C) ----
    struct Rna
    {
        static constexpr uint32_t used = 0x00u;     // s8
        static constexpr uint32_t drain = 0x01u;    // s8: 1 = drain its inputs every main tick
        static constexpr uint32_t stmType = 0x02u;  // u8
        static constexpr uint32_t core = 0x03u;     // u8
        static constexpr uint32_t maxCh = 0x04u;
        static constexpr uint32_t curCh = 0x08u;
        static constexpr uint32_t psm = 0x0Cu;
        static constexpr uint32_t input = 0x10u;    // [ch] input rings
        static constexpr uint32_t gain = 0x18u;
    };

    // ---- PSM (0x54) ----
    struct Psm
    {
        static constexpr uint32_t used = 0x00u;    // s8
        static constexpr uint32_t started = 0x01u; // s8
        static constexpr uint32_t maxCh = 0x02u;   // s8
        static constexpr uint32_t curCh = 0x03u;   // s8
        static constexpr uint32_t slot = 0x04u;    // [ch] PSMSLT
        static constexpr uint32_t input = 0x0Cu;   // [ch] input rings
        static constexpr uint32_t output = 0x14u;  // [ch] SJRBF (the RCV's 1 KB output)
        static constexpr uint32_t mixSlot = 0x1Cu; // [ch] the mixer slot (-1 none)
        static constexpr uint32_t buffer = 0x24u;  // [ch] its temporary buffer's entry (kBuffers)
        static constexpr uint32_t bufferAddress = 0x2Cu; // [ch] that buffer's address (the SJRBF's memory)
        static constexpr uint32_t rate = 0x34u;    // input sample rate
        static constexpr uint32_t volume = 0x38u;  // [ch] 0..255
        static constexpr uint32_t pan = 0x40u;     // [ch]
        static constexpr uint32_t balance = 0x48u;
        static constexpr uint32_t core = 0x4Cu;    // -1 none
        static constexpr uint32_t stmType = 0x50u;
    };

    // ---- PSMSLT (0x24): one stream channel ----
    struct Slot
    {
        static constexpr uint32_t used = 0x00u;    // s8
        static constexpr uint32_t started = 0x01u; // s8
        static constexpr uint32_t input = 0x04u;
        static constexpr uint32_t output = 0x08u;
        static constexpr uint32_t rate = 0x0Cu;
        static constexpr uint32_t count0 = 0x10u;   // zeroed by the PSMSLT start (readers not traced)
        static constexpr uint32_t count1 = 0x14u;
        static constexpr uint32_t totalIn = 0x18u;  // copied from its RCV after each pass
        static constexpr uint32_t totalOut = 0x1Cu;
        static constexpr uint32_t rcv = 0x20u;
    };

    // ---- RCV (0x44): a rate converter from a stream ring to its 1 KB ring ----
    struct Rcv
    {
        static constexpr uint32_t used = 0x00u;      // s8
        static constexpr uint32_t started = 0x04u;
        static constexpr uint32_t input = 0x08u;
        static constexpr uint32_t output = 0x0Cu;
        static constexpr uint32_t phase = 0x10u;
        static constexpr uint32_t half = 0x14u;      // the 2x converter's carried half pair
        static constexpr uint32_t last = 0x18u;      // ... and its last sample
        static constexpr uint32_t work = 0x1Cu;      // 8 bytes zeroed by the RCV reset (f_9A50)
        static constexpr uint32_t most = 0x24u;      // samples per pass, at most (0x200)
        static constexpr uint32_t least = 0x28u;     // ... and at least (0x20)
        static constexpr uint32_t totalIn = 0x2Cu;
        static constexpr uint32_t totalOut = 0x30u;
        static constexpr uint32_t inRate = 0x34u;
        static constexpr uint32_t outRate = 0x38u;
        static constexpr uint32_t mult = 0x3Cu;
        static constexpr uint32_t converter = 0x40u; // the conversion function
    };

    // ---- PSMMIX (0x198): the mixer of one SPU2 core ----
    struct Mix
    {
        static constexpr uint32_t used = 0x00u;
        static constexpr uint32_t running = 0x01u;  // s8
        static constexpr uint32_t core = 0x02u;
        static constexpr uint32_t digital = 0x03u;  // core 0 only: one stream straight to the digital out
        static constexpr uint32_t channels = 0x04u; // 2
        static constexpr uint32_t active = 0x08u;   // mixer slots in use (f_5490 adds 1, f_54EC takes 1)
        static constexpr uint32_t total = 0x0Cu;    // the output rings' sizes together (0x1000)
        static constexpr uint32_t ring = 0x10u;     // [32] input rings (0 = slot unused)
        static constexpr uint32_t output = 0x90u;   // [2] output SJUNI (left, right)
        static constexpr uint32_t gain = 0x98u;     // [32][2] 0..255
        static constexpr uint32_t kSlots = 32u;
    };

    // ---- PSMOUT (0xA8): the ADMA blocks of one SPU2 core ----
    struct Out
    {
        static constexpr uint32_t used = 0x00u;
        static constexpr uint32_t started = 0x01u;
        static constexpr uint32_t core = 0x02u;
        static constexpr uint32_t output = 0x08u;   // [2] SJUNI (left, right): the blocks' FREE / DATA lists
        static constexpr uint32_t buffer = 0x10u;
        static constexpr uint32_t blocks = 0x18u;
        static constexpr uint32_t lastHalf = 0x1Cu;
        static constexpr uint32_t callback = 0x20u;
        static constexpr uint32_t callbackArg = 0x24u;
    };

    // ---- SJRBF (0x40): a strict FIFO ring buffer ----
    struct Rbf
    {
        static constexpr uint32_t vtable = 0x00u;
        static constexpr uint32_t valid = 0x04u;
        static constexpr uint32_t name = 0x08u;
        static constexpr uint32_t data = 0x0Cu;     // DATA bytes
        static constexpr uint32_t free = 0x10u;     // FREE bytes
        static constexpr uint32_t writePos = 0x14u; // the FREE line's position
        static constexpr uint32_t readPos = 0x18u;  // the DATA line's position
        static constexpr uint32_t buffer = 0x1Cu;
        static constexpr uint32_t size = 0x20u;
        static constexpr uint32_t extra = 0x24u;
        static constexpr uint32_t takenFree = 0x28u;
        static constexpr uint32_t putFree = 0x2Cu;
        static constexpr uint32_t takenData = 0x30u;
        static constexpr uint32_t putData = 0x34u;
        static constexpr uint32_t errorCallback = 0x38u;
        static constexpr uint32_t errorArg = 0x3Cu;
    };

    // ---- SJUNI (0x30): chunk lists per line ----
    struct Uni
    {
        static constexpr uint32_t vtable = 0x00u;
        static constexpr uint32_t valid = 0x04u;    // s8
        static constexpr uint32_t merge = 0x05u;    // s8: 1 = merge contiguous chunks, split on request
        static constexpr uint32_t name = 0x08u;
        static constexpr uint32_t pool = 0x0Cu;
        static constexpr uint32_t nodes = 0x10u;
        static constexpr uint32_t freeNodes = 0x14u;
        static constexpr uint32_t lines = 0x18u;    // [4] node lists
        static constexpr uint32_t errorCallback = 0x28u;
        static constexpr uint32_t errorArg = 0x2Cu;
    };
    struct Tbuf // a temporary buffer entry (kBuffers)
    {
        static constexpr uint32_t taken = 0x00u;
        static constexpr uint32_t address = 0x04u;
    };
    struct UniNode
    {
        static constexpr uint32_t next = 0x00u;
        static constexpr uint32_t addr = 0x08u;
        static constexpr uint32_t len = 0x0Cu;
    };
    // ring vtables: the four entries every ring answers (S1a_c.md section 3)
    struct RingVtable
    {
        static constexpr uint32_t get = 0x18u, unget = 0x1Cu, put = 0x20u, num = 0x24u;
    };
    inline constexpr uint32_t kFree = 0u, kData = 1u; // ring lines

    // ---- libsd.irx (the SPU2 library, its own module): what the PSMOUT period reads of it ----
    // sceSdBlockTransStatus (libsd export 20 = libsd +0x2024) narrows the core to s16 (sll / sra 16) and calls +0x2EB8,
    // which returns (half[core] << 24) | (the core's ADMA MADR & 0xFFFFFF, 0 when ADMAS & 7 == 0); half[] is libsd's word
    // pair (+0x5CA0) its ADMA interrupt flips 0 <-> 1. Both functions' words with no relocation are checked (the audio
    // kit's libsd.irx listing and reloc table); the call's target and half[]'s address are decoded from the relocated
    // words (the jal; the second lui / lw pair of +0x2EB8).
    struct Libsd
    {
        static constexpr const char *library = "libsd";
        static constexpr uint16_t blockTransStatus = 20u;
        // the export (+0x2024): words, 0 = not checked (the jal at +0xC, relocated: its opcode checked, its target decoded;
        // the nop)
        static constexpr uint32_t exportWords = 9u, exportCall = 0x0Cu;
        static constexpr uint32_t exportCode[exportWords] = {0x27BDFFE8u, 0x00042400u, 0xAFBF0010u, 0u,         0x00042403u,
                                                             0x8FBF0010u, 0x00000000u, 0x03E00008u, 0x27BD0018u};
        // the function it calls (+0x2EB8): words, 0 = not checked (the two lui / lw pairs, relocated: their opcode and
        // registers checked below; the nops)
        static constexpr uint32_t words = 37u;
        static constexpr uint32_t code[words] = {
            0x3C05BF80u, 0x34A510C0u, 0x00041880u, 0x00041100u, 0x00441021u, 0x00021180u, 0x00451021u, 0u,
            0x00A32821u, 0u,          0x8C470000u, 0u,          0x01034021u, 0u,          0x00041A40u, 0x8C460000u,
            0x14A80005u, 0x3C02BF90u, 0x10E60004u, 0x344201B0u, 0x00E03021u, 0x3C02BF90u, 0x344201B0u, 0x00031840u,
            0x00621821u, 0x94620000u, 0x00000000u, 0x30420007u, 0x14400002u, 0x00000000u, 0x00003021u, 0x3C0200FFu,
            0x3442FFFFu, 0x00081E00u, 0x00C21024u, 0x03E00008u, 0x00621025u};
        static constexpr uint32_t relocated[4][2] = {{0x1Cu, 0x3C05u}, {0x24u, 0x8CA5u}, {0x2Cu, 0x3C08u}, {0x34u, 0x8D08u}};
        static constexpr uint32_t halfHi = 0x2Cu, halfLo = 0x34u; // lui $t0, hi / lw $t0, lo($t0): the half the result takes
    };
}
