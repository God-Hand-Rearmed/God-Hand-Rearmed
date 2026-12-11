#pragma once

// The swap's step 2 (the tech deck's claude/swap-plan.md "Step 2"): a frame of our own. The port's GS front end
// (gs_frontend.cpp) turns the GIF stream it already reads into a renderer-neutral list in the game's order: draws (our
// batching: a run of primitives with the same GPU state, ended by a state change, a transfer or palette load over what
// the draw uses, a screen op, a read back or the frame's end), transfers, palette loads, screen ops, the vsync's display
// registers, resets. Step 2 builds it in dev replays only (render.txt) and hands it to the GS inside the GIF stream as
// GIF NOP packets (any GS ignores them), where pcsx2gs's check (compat/NativeFrame.cpp) holds every primitive the GS
// draws against it. Not in the precompiled header's includes (keep it so: the cloud lab's cache).
#include "runtime/ps2_native_draw.h"

#include <cstdint>
#include <vector>

namespace ps2x::gs::frame
{
    // A chunk of the list: a GIF packet (REGLIST, one register: NOP; NLOOP = its words) whose first data word is kMagic,
    // then the payload's size in bytes, then the payload (records, padded to 8 bytes).
    constexpr uint64_t kMagic = 0x3154534C4D52464Bull; // "KFRMLST1"

    // A record: its kind (one byte), then its body.
    // why the list ended a draw (K_DRAW's byte after its programs): a draw the GS's FlushDraw may leave pending past a vsync
    enum Ended : uint8_t { kEndedState, kEndedTransfer, kEndedPalette, kEndedScreen, kEndedVsync, kEndedReset, kEndedRead };
    enum Kind : uint8_t
    {
        K_DRAW = 1,  // State, u8 primitive class (0 point, 1 line, 2 triangle, 3 sprite), u8 programs (bit 1 << the native
                     // program of each record in it, bit 0: a packet's vertices), u8 why it ended (kEnded*), u8 pad, u32 kicks, u32 0 (step 2's index
                     // count, none since step 3), Vertex[kicks]: every vertex the GS's queue took, in order, its pad[0] the
                     // kKick* flags (the primitives follow from them as the GS's VertexKick makes them)
        K_TRANSFER,  // u64 BITBLTBUF, TRXPOS, TRXREG, u8 TRXDIR (0 upload, 1 download, 2 local copy, 3 off)
        K_PALETTE,   // u64 TEX0 (or TEX2 merged into the context's TEX0) whose CLD loads the palette, u8 context
        K_SCREEN,    // u32 bytes, the screen op's data whole (runtime/ps2_native_screen.h: NativeScreenOp; a movie part: its head and columns);
                     // the ops the GS may draw from their own packet (show, clear, fill) end with a ScreenRegs: the GS's registers
                     // the packet starts from
        K_VSYNC,     // u64 the privileged registers PMODE .. BGCOLOR (15), then CSR
        K_RESET,     // a GS reset or a state load: the GS's registers start over (a load's memory follows: K_MEMORY)
        K_IMAGE,     // u32 bytes, the bytes: the next data of the host -> local transfer the last K_TRANSFER began (step 3)
        K_MEMORY,    // u32 bytes, the bytes: the whole GS memory (a state load) (step 3)
    };

    // The GS's registers before a screen op's own packet (K_SCREEN's last bytes for show, clear and fill): PRMODECONT.AC, PRIM
    // as it applies (PRMODE's bits when AC is 0), every A+D register by its address (step 3: a packet drawn as the GS would)
    struct ScreenRegs
    {
        uint32_t magic; // kScreenRegsMagic
        uint32_t ac;
        uint64_t prim;
        uint64_t r[0x80];
    };
    constexpr uint32_t kScreenRegsMagic = 0x4745524Bu; // "KREG"

    // A draw's GPU state: the registers that decide how it draws, each zero where the draw does not use it (the GS's own
    // rule for when a change matters, GSState::TestDrawChanged). TEX0 without CLD. The context's registers are the
    // one PRIM.CTXT picks.
    struct State
    {
        uint64_t prim; // PRIM's bits 0-10 (PRMODE's when PRMODECONT.AC is 0), the type left in
        uint64_t frame, zbuf, test, alpha, tex0, tex1, clamp, miptbp1, miptbp2, scissor, xyoffset, fba;
        uint64_t texa, fogcol, pabe, dthe, dimx, colclamp, scanmsk;
        bool operator==(const State &o) const;
        bool sameDraw(const State &o) const; // the same GPU state: PRIM's type may differ within its class
        bool frameWritten() const;           // GSState::TestDrawChanged's rules: FRAME matters
        bool zbufUsed() const;               // ZBUF matters
    };
    static_assert(sizeof(State) == 20 * 8, "State layout");

    // A vertex as the GS takes it (every field raw): ST and Q as written (Q: PACKED STQ's or RGBAQ's), RGBA, X and Y
    // (12.4, XYOFFSET not removed), Z (32 bits: XYZ2's; XYZF2's 24), UV (U bits 0-13, V 16-29), F.
    struct Vertex
    {
        uint32_t s, t, q; // float bits
        uint32_t rgba;
        uint16_t x, y;
        uint32_t z;
        uint32_t uv;
        uint8_t fog;
        uint8_t pad[3];
    };
    static_assert(sizeof(Vertex) == 32, "Vertex layout");
    // A kick's flags (Vertex::pad[0]): the vertex makes no primitive (XYZ3 / XYZF3, ADC); a PRIM write came before it (the
    // GS's queue starts again: GSState::ApplyPRIM); the primitive type it was kicked under (PRIM's bits 0-2).
    constexpr uint8_t kKickAdc = 1u, kKickRestart = 2u, kKickTypeShift = 2u;

    // Switched on by the dev replays' report (src/kamite/render/native_render.cpp); off: every call returns at once.
    void enable(bool on);
    bool on();

    // The front end's calls, in stream order (its state mutex held).
    void tag(uint64_t tagLo);                         // a GIF tag starts (Q = 1)
    void reg(uint8_t addr, uint64_t value);           // a register write (A+D, REGLIST, PACKED's register descriptors)
    void packed(uint8_t desc, uint64_t lo, uint64_t hi); // a PACKED vertex descriptor (RGBA, STQ, UV, XYZF2, XYZ2, FOG, XYZF3, XYZ3)
    void record(const NativeDraw &draw);              // a native draw's record (programs 0-6): its primitives
    void recordPacket(bool inside);                   // the packet behind a record: the record stands for it
    void screen(const NativeDraw &draw);              // a screen op (program 7)
    void vsync(const uint64_t *regset1, uint64_t csr); // the frame ends
    // A read back reaches the GS: the EE's first read of the FIFO (GSState::InitReadFIFO flushes the GS's pending draw
    // there; the GIF stage parsed the TRXDIR earlier, and a vsync can come in between) or, cached = true, a read the async
    // readback serves from its cache (the refresh the threaded back end queues at the TRXDIR flushes it there). The list
    // ends its open draw and records the read (K_TRANSFER, TRXDIR 1) here, as the GS has them, not at the TRXDIR.
    void readStarts(bool cached);
    void reset();
    void image(const uint8_t *data, uint32_t bytes);  // a transfer's data (IMAGE, HWREG)
    void memory(const uint8_t *data, uint32_t bytes); // the whole GS memory, after reset() (a state load)

    // The bytes to hand the back end as a GIF packet now (a chunk), if any; whole = take everything (the frame's end).
    bool take(std::vector<uint8_t> &out, bool whole);

    // Totals for render.txt: draws, primitives, vertices, records by kind, bytes sent, the builder's time.
    struct Stats
    {
        uint64_t frames = 0, draws = 0, primitives = 0, vertices = 0, transfers = 0, palettes = 0, screens = 0,
                 resets = 0, bytes = 0, chunks = 0, nanoseconds = 0;
        uint64_t fromRecords = 0, fromPackets = 0; // primitives
        uint64_t endedBy[8] = {}; // why a draw ended: 0 state, 1 transfer, 2 palette, 3 screen, 4 vsync, 5 reset, 6 read back
        uint64_t readsAt[3] = {}; // read backs recorded: 0 at the EE's read, 1 at the TRXDIR (cached), 2 never read from the GS
        // draws whose texture lies on a buffer drawn to before (a target: render to texture); the first few: TEX0, the
        // target's FRAME / ZBUF, the draw's FRAME
        uint64_t fromTarget = 0;
        uint64_t fromTargetSeen[8][3] = {};
        uint64_t images = 0, imageBytes = 0, memories = 0;
        // The step-3 census: draws (and their primitives) by what lies outside the native model the new renderer
        // starts from (Census below); a draw counts once in every reason it has. blends: the first ALPHA (A B C D) values
        // outside it, with their draws.
        uint64_t inside = 0, insidePrims = 0, outside = 0, outsidePrims = 0;
        uint64_t census[32] = {};
        uint64_t afail[4] = {}; // alpha-tested draws (ATE, ATST not ALWAYS) by AFAIL
        uint32_t blendSeen[8] = {};
        uint64_t blendDraws[8] = {};
    };
    // The census's reasons (Stats::census), in order
    enum Census : uint8_t
    {
        C_POINT, C_LINE, C_SPRITE, C_FST, C_AA1, C_FRAME_PSM, C_FBMSK, C_ZBUF_PSM, C_DATE, C_PABE, C_DTHE, C_FBA,
        C_NO_COLCLAMP, C_BLEND, C_TEX_PSM, C_PAL_PSM, C_TFX, C_TCC0, C_REGION, C_MIPMAP, C_SCANMSK, C_COUNT
    };
    inline constexpr const char *kCensusNames[C_COUNT] = {
        "point", "line", "sprite", "UV (FST)", "AA1", "frame not CT32", "FBMSK other", "depth not Z16S", "DATE", "PABE",
        "dither", "FBA", "COLCLAMP off", "blend other", "texture format", "palette format", "TFX DECAL / HIGHLIGHT", "TCC 0",
        "region clamp / repeat", "mipmaps", "SCANMSK"};
    Stats stats();

    // The swap's step 3: the list's bytes as they leave (whole records in order, any split between calls), for the new
    // renderer beside the GS (src/kamite/render/gpu). Called with the builder's lock held: copy and return.
    using Tap = void (*)(const uint8_t *bytes, size_t size);
    void setTap(Tap tap);
    // ... and the GS's settings as the port gives them (the open's options, scale, SetOption): key, value
    using OptionTap = void (*)(const char *key, const char *value);
    void setOptionTap(OptionTap tap);
    void option(const char *key, const char *value);
}
