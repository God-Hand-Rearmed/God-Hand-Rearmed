// The swap's step 2: a frame of our own (runtime/gs/gs_frame_list.h; the tech deck's claude/swap-plan.md "Step 2").
#include "runtime/gs/gs_frame_list.h"

#include "runtime/ps2_native_screen.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>

namespace ps2x::gs::frame
{
    namespace
    {
        // GS register addresses (the GS's A+D map)
        enum : uint8_t
        {
            R_PRIM = 0x00, R_RGBAQ = 0x01, R_ST = 0x02, R_UV = 0x03, R_XYZF2 = 0x04, R_XYZ2 = 0x05, R_TEX0_1 = 0x06,
            R_TEX0_2 = 0x07, R_CLAMP_1 = 0x08, R_CLAMP_2 = 0x09, R_FOG = 0x0A, R_XYZF3 = 0x0C, R_XYZ3 = 0x0D,
            R_TEX1_1 = 0x14, R_TEX1_2 = 0x15, R_TEX2_1 = 0x16, R_TEX2_2 = 0x17, R_XYOFFSET_1 = 0x18, R_XYOFFSET_2 = 0x19,
            R_PRMODECONT = 0x1A, R_PRMODE = 0x1B, R_TEXCLUT = 0x1C, R_SCANMSK = 0x22, R_MIPTBP1_1 = 0x34,
            R_MIPTBP1_2 = 0x35, R_MIPTBP2_1 = 0x36, R_MIPTBP2_2 = 0x37, R_TEXA = 0x3B, R_FOGCOL = 0x3D,
            R_SCISSOR_1 = 0x40, R_SCISSOR_2 = 0x41, R_ALPHA_1 = 0x42, R_ALPHA_2 = 0x43, R_DIMX = 0x44, R_DTHE = 0x45,
            R_COLCLAMP = 0x46, R_TEST_1 = 0x47, R_TEST_2 = 0x48, R_PABE = 0x49, R_FBA_1 = 0x4A, R_FBA_2 = 0x4B,
            R_FRAME_1 = 0x4C, R_FRAME_2 = 0x4D, R_ZBUF_1 = 0x4E, R_ZBUF_2 = 0x4F, R_BITBLTBUF = 0x50, R_TRXPOS = 0x51,
            R_TRXREG = 0x52, R_TRXDIR = 0x53,
        };
        constexpr uint64_t kTex0NoCld = ~(7ull << 61);
        // GSState::GIFRegHandlerZBUF / FRAME: ZBUF's PSM keeps 4 bits; its top two follow FRAME's format (a Z format: 0,
        // else 0x30), set when either is written
        uint64_t zbufAsGs(uint64_t zbuf, uint64_t frame)
        {
            uint64_t psm = (zbuf >> 24) & 0x3Fu;
            psm = (((frame >> 24) & 0x30u) == 0x30u) ? (psm & ~0x30ull) : (psm | 0x30u);
            return (zbuf & ~(0x3Full << 24)) | (psm << 24);
        }
        // TEX2 writes PSM, CBP, CPSM, CSM, CSA and CLD of TEX0
        constexpr uint64_t kTex2Bits = (0x3Full << 20) | (0x3FFFull << 37) | (0xFull << 51) | (1ull << 55) | (0x1Full << 56) | (7ull << 61);
        enum : uint8_t { E_STATE = kEndedState, E_TRANSFER = kEndedTransfer, E_PALETTE = kEndedPalette, E_SCREEN = kEndedScreen,
                         E_VSYNC = kEndedVsync, E_RESET = kEndedReset, E_READ = kEndedRead };

        std::atomic<bool> g_on{false};
        std::atomic<Tap> g_tap{nullptr};

        uint32_t primClass(uint64_t prim)
        {
            switch (prim & 7u)
            {
            case 0: return 0;           // point
            case 1: case 2: return 1;   // line, line strip
            case 3: case 4: case 5: return 2; // triangle, strip, fan
            case 6: return 3;           // sprite
            default: return 7;          // invalid
            }
        }
        uint32_t needed(uint64_t prim)
        {
            static constexpr uint32_t n[8] = {1, 2, 2, 3, 3, 3, 2, 0};
            return n[prim & 7u];
        }

        // A conservative span of GS memory pages a buffer's rectangle touches (base in blocks, width in 64 pixels)
        struct Span
        {
            uint32_t first = 0, last = 0; // pages, inclusive
            bool overlaps(const Span &o) const { return first <= o.last && o.first <= last; }
        };
        Span span(uint32_t baseBlock, uint32_t bw, uint32_t psm, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
        {
            // page size in pixels by format: 32-bit 64x32, 16-bit 64x64, 8-bit 128x64, 4-bit 128x128
            uint32_t pw = 64, ph = 32;
            switch (psm)
            {
            case 0x02: case 0x0A: case 0x32: case 0x3A: pw = 64, ph = 64; break;   // CT16 / CT16S / Z16 / Z16S
            case 0x13: pw = 128, ph = 64; break;                                   // T8
            case 0x14: pw = 128, ph = 128; break;                                  // T4
            default: break;                                                        // 32 / 24 bit, 8H / 4HL / 4HH
            }
            const uint32_t perRow = bw ? (bw * 64u + pw - 1u) / pw : 1u;
            Span s;
            s.first = baseBlock / 32u + (y0 / ph) * perRow + x0 / pw;
            s.last = baseBlock / 32u + (y1 / ph) * perRow + x1 / pw + ((baseBlock & 31u) ? 1u : 0u); // a base inside a page
            return s;
        }

        struct Builder
        {
            uint64_t r[0x80] = {};
            uint64_t prim = 0;
            bool ac = true;
            // the vertex being built
            uint64_t st = 0;
            uint32_t mq = 0x3F800000u, q = 0x3F800000u, rgba = 0u, uv = 0u;
            uint8_t fog = 0u;
            // the GS's vertex queue (PCSX2's VertexKick: restarted by every PRIM write)
            Vertex queue[3] = {};
            uint32_t queued = 0;
            bool restart = true;    // a PRIM write since the last kick: the GS's queue starts again there (step 3)
            uint8_t program = 0;    // the native program whose record is being read (0: a packet's vertices)
            bool inRecord = false;
            // the open draw: its kicks (step 3: every vertex the GS's queue takes, Vertex::pad[0] = kKick* flags)
            bool open = false;
            State state{};
            uint32_t cls = 0;
            uint8_t programs = 0;   // bit 1 << program of the records in it (bit 0: a packet's vertices)
            uint64_t prims = 0;
            std::vector<Vertex> vertices;
            Span tex{}, target{}, depth{};
            bool usesTex = false, usesTarget = false, usesDepth = false, paletted = false;
            // the GS's palette (GSClut: a load happens only when it would change what the palette holds)
            uint32_t cbp[2] = {};
            uint64_t clutTex0 = 0, clutTexclut = 0;
            uint32_t nextCbp = 0;
            bool clutDirty = true;

            std::vector<uint8_t> out;
            Stats stats;
            // the buffers drawn to so far (FRAME / ZBUF and their spans): a texture on one is a target's picture
            struct Target
            {
                uint64_t reg;
                Span span;
            };
            std::vector<Target> targets;
            bool fromRecord = false;

            uint64_t ctxReg(uint8_t base) const { return r[base + ((prim >> 9) & 1u)]; }

            State current() const
            {
                State s{};
                s.prim = prim & 0x7FFu;
                const uint64_t test = ctxReg(R_TEST_1);
                s.test = test;
                s.scissor = ctxReg(R_SCISSOR_1);
                s.xyoffset = ctxReg(R_XYOFFSET_1);
                s.scanmsk = r[R_SCANMSK];
                s.dthe = r[R_DTHE];
                if (r[R_DTHE] & 1u)
                    s.dimx = r[R_DIMX];
                if ((prim >> 6) & 1u) // ABE
                {
                    s.alpha = ctxReg(R_ALPHA_1);
                    s.pabe = r[R_PABE];
                }
                if ((prim >> 5) & 1u) // FGE
                    s.fogcol = r[R_FOGCOL];
                // FRAME / COLCLAMP / FBA and ZBUF as the context holds them, also where the frame or the depth isn't written:
                // the GS draws with its context (m_prev_env), and a no-colour draw's depth target takes FRAME's FBW (step 3);
                // sameDraw ignores a change of them where the GS's TestDrawChanged does
                s.frame = ctxReg(R_FRAME_1);
                s.colclamp = r[R_COLCLAMP];
                s.fba = ctxReg(R_FBA_1);
                s.zbuf = ctxReg(R_ZBUF_1);
                if ((prim >> 4) & 1u) // TME
                {
                    s.tex0 = ctxReg(R_TEX0_1) & kTex0NoCld;
                    s.tex1 = ctxReg(R_TEX1_1);
                    s.clamp = ctxReg(R_CLAMP_1);
                    s.texa = r[R_TEXA];
                    if ((s.tex1 >> 2) & 7u) // MXL
                    {
                        s.miptbp1 = ctxReg(R_MIPTBP1_1);
                        s.miptbp2 = ctxReg(R_MIPTBP2_1);
                    }
                }
                return s;
            }

            template <typename T> void put(const T &v)
            {
                const size_t at = out.size();
                out.resize(at + sizeof(T));
                std::memcpy(out.data() + at, &v, sizeof(T));
            }

            // The step-3 census (Stats, Census): what in this draw lies outside the native model
            void census(const State &s, uint32_t c, uint64_t prims)
            {
                uint32_t why = 0;
                const auto mark = [&why](Census k) { why |= 1u << k; };
                if (c == 0u)
                    mark(C_POINT);
                else if (c == 1u)
                    mark(C_LINE);
                else if (c == 3u)
                    mark(C_SPRITE);
                const bool tme = (s.prim >> 4) & 1u;
                if (tme && ((s.prim >> 8) & 1u))
                    mark(C_FST);
                if ((s.prim >> 7) & 1u)
                    mark(C_AA1);
                // colour / depth written: current()'s rule
                const uint64_t ate = s.test & 1u, atst = (s.test >> 1) & 7u, afail = (s.test >> 12) & 3u, date = (s.test >> 14) & 1u;
                if (atst != 0u || !ate || (afail & 1u) || date)
                {
                    if (((s.frame >> 24) & 0x3Fu) != 0u)
                        mark(C_FRAME_PSM);
                    const uint32_t fbmsk = static_cast<uint32_t>(s.frame >> 32);
                    if (fbmsk != 0u && fbmsk != 0xFF000000u && fbmsk != 0xFFFFFFFFu)
                        mark(C_FBMSK);
                    if (!(s.colclamp & 1u))
                        mark(C_NO_COLCLAMP);
                    if (s.fba & 1u)
                        mark(C_FBA);
                    if (date)
                        mark(C_DATE);
                }
                if ((atst != 0u || !ate || afail == 2u) && ((s.zbuf >> 24) & 0xFu) != 0xAu)
                    mark(C_ZBUF_PSM);
                if (s.pabe & 1u)
                    mark(C_PABE);
                if (s.dthe & 1u)
                    mark(C_DTHE);
                if ((s.scanmsk & 3u) >= 2u)
                    mark(C_SCANMSK);
                if ((s.prim >> 6) & 1u) // ABE: the forms native_draw.glsl draws (N_BLEND): 0101 0201 1201 2101 1001 2001
                {
                    const uint32_t abcd = static_cast<uint32_t>(s.alpha & 0xFFu);
                    if (abcd != 0x44u && abcd != 0x48u && abcd != 0x49u && abcd != 0x46u && abcd != 0x41u && abcd != 0x42u)
                    {
                        mark(C_BLEND);
                        const uint32_t key = abcd | static_cast<uint32_t>((s.alpha >> 32) & 0xFFu) << 8 | 1u << 31;
                        for (uint32_t i = 0; i < 8u; ++i)
                            if (stats.blendSeen[i] == key || stats.blendSeen[i] == 0u)
                            {
                                stats.blendSeen[i] = key;
                                ++stats.blendDraws[i];
                                break;
                            }
                    }
                }
                if (tme)
                {
                    const uint32_t psm = static_cast<uint32_t>((s.tex0 >> 20) & 0x3Fu);
                    if (psm != 0x00u && psm != 0x13u && psm != 0x14u)
                        mark(C_TEX_PSM);
                    else if (psm != 0x00u && (((s.tex0 >> 51) & 0xFu) != 0u || ((s.tex0 >> 55) & 1u)))
                        mark(C_PAL_PSM);
                    const uint64_t tfx = (s.tex0 >> 35) & 3u;
                    if (tfx == 1u || tfx == 2u)
                        mark(C_TFX);
                    if (!((s.tex0 >> 34) & 1u))
                        mark(C_TCC0);
                    if ((s.clamp & 3u) >= 2u || ((s.clamp >> 2) & 3u) >= 2u)
                        mark(C_REGION);
                    if ((s.tex1 >> 2) & 7u)
                        mark(C_MIPMAP);
                }
                if (ate && atst != 1u)
                    ++stats.afail[afail];
                if (!why)
                {
                    ++stats.inside;
                    stats.insidePrims += prims;
                    return;
                }
                ++stats.outside;
                stats.outsidePrims += prims;
                for (uint32_t k = 0; k < C_COUNT; ++k)
                    if ((why >> k) & 1u)
                        ++stats.census[k];
            }

            void close(uint8_t why)
            {
                if (!open)
                    return;
                open = false;
                if (prims == 0u) // kicks that made no primitive: the GS draws nothing (step 3)
                {
                    vertices.clear();
                    return;
                }
                ++stats.draws;
                ++stats.endedBy[why & 7u];
                census(state, cls, prims);
                put<uint8_t>(K_DRAW);
                put(state);
                put<uint8_t>(static_cast<uint8_t>(cls));
                put<uint8_t>(programs);
                const uint8_t pad[2] = {why, 0u}; // why it ended (Ended; the renderer: one ended by a vsync may stay the GS's pending draw)
                for (uint8_t b : pad)
                    put(b);
                put<uint32_t>(static_cast<uint32_t>(vertices.size()));
                put<uint32_t>(0u); // step 2's index list: none since step 3 (the kicks say it)
                const size_t at = out.size();
                out.resize(at + vertices.size() * sizeof(Vertex));
                std::memcpy(out.data() + at, vertices.data(), vertices.size() * sizeof(Vertex));
                vertices.clear();
                prims = 0;
            }

            void openDraw(const State &s)
            {
                open = true;
                state = s;
                cls = primClass(s.prim);
                programs = 0;
                prims = 0;
                usesTex = (s.prim >> 4) & 1u;
                const uint64_t t0 = s.tex0;
                const uint32_t psm = static_cast<uint32_t>((t0 >> 20) & 0x3Fu);
                paletted = usesTex && (psm == 0x13 || psm == 0x14 || psm == 0x1B || psm == 0x24 || psm == 0x2C);
                if (usesTex)
                    tex = span(static_cast<uint32_t>(t0 & 0x3FFFu), static_cast<uint32_t>((t0 >> 14) & 0x3Fu), psm, 0, 0,
                               (1u << std::min<uint32_t>((t0 >> 26) & 0xFu, 10u)) - 1u,
                               (1u << std::min<uint32_t>((t0 >> 30) & 0xFu, 10u)) - 1u);
                // the targets: the whole buffer down to the scissor's bottom
                const uint64_t f = ctxReg(R_FRAME_1), z = ctxReg(R_ZBUF_1);
                const uint32_t bottom = static_cast<uint32_t>((s.scissor >> 48) & 0x7FFu);
                const uint32_t right = static_cast<uint32_t>((s.scissor >> 16) & 0x7FFu);
                usesTarget = true;
                target = span(static_cast<uint32_t>(f & 0x1FFu) * 32u, static_cast<uint32_t>((f >> 16) & 0x3Fu),
                              static_cast<uint32_t>((f >> 24) & 0x3Fu), 0, 0, right, bottom);
                usesDepth = true;
                depth = span(static_cast<uint32_t>(z & 0x1FFu) * 32u, static_cast<uint32_t>((f >> 16) & 0x3Fu),
                             static_cast<uint32_t>(((z >> 24) & 0xFu) | 0x30u), 0, 0, right, bottom);
                // render to texture: the texture on a buffer drawn to before
                if (usesTex)
                    for (const Target &t : targets)
                        if (t.span.overlaps(tex))
                        {
                            const uint64_t n = stats.fromTarget++;
                            if (n < 8u)
                            {
                                stats.fromTargetSeen[n][0] = t0;
                                stats.fromTargetSeen[n][1] = t.reg;
                                stats.fromTargetSeen[n][2] = f;
                            }
                            break;
                        }
                const auto remember = [&](uint64_t reg, const Span &sp)
                {
                    for (Target &t : targets)
                        if (t.reg == reg)
                            return;
                    if (targets.size() < 32u)
                        targets.push_back({reg, sp});
                };
                if (s.frameWritten())
                    remember(f & 0x3F3F01FFull, target);
                if (s.zbufUsed())
                    remember((z & 0x0F0001FFull) | (1ull << 63), depth);
            }

            void primitive(const Vertex *v, uint32_t n)
            {
                (void)v, (void)n;
                ++prims;
                ++stats.primitives;
                ++(fromRecord ? stats.fromRecords : stats.fromPackets);
            }

            // PCSX2's VertexKick: the queue, then a primitive unless the vertex is ADC's. The draw takes every kick (step 3):
            // the GS's queue holds them all, its culled triangles' and ADC's too, and Precise Depth reads them.
            void kick(const Vertex &v, bool adc)
            {
                const uint64_t type = prim & 7u;
                const uint32_t n = needed(type);
                if (n == 0u)
                    return;
                ++stats.vertices;
                {
                    const State s = current();
                    if (!open || !s.sameDraw(state))
                    {
                        // a draw that never made a primitive leaves nothing (its kicks would only start the GS's next queue,
                        // and every native packet restarts it)
                        close(E_STATE);
                        openDraw(s);
                    }
                    Vertex k = v;
                    k.pad[0] = static_cast<uint8_t>((adc ? kKickAdc : 0u) | (restart ? kKickRestart : 0u) | (type << kKickTypeShift));
                    restart = false;
                    vertices.push_back(k);
                    programs |= static_cast<uint8_t>(1u << (program & 7u));
                }
                Vertex p[3];
                switch (type)
                {
                case 0: case 1: case 3: case 6: // lists
                    queue[queued++] = v;
                    if (queued < n)
                        return;
                    std::memcpy(p, queue, n * sizeof(Vertex));
                    queued = 0;
                    break;
                case 2: case 4: // strips: the last n
                    if (queued == n)
                    {
                        queue[0] = queue[1];
                        queue[1] = queue[2];
                        --queued;
                    }
                    queue[queued++] = v;
                    if (queued < n)
                        return;
                    std::memcpy(p, queue, n * sizeof(Vertex));
                    if (n == 2u)
                    {
                        queue[0] = queue[1];
                        queued = 1;
                    }
                    break;
                default: // fan: the first, then the last two
                    if (queued == 3u)
                    {
                        queue[1] = queue[2];
                        queued = 2;
                    }
                    queue[queued++] = v;
                    if (queued < 3u)
                        return;
                    p[0] = queue[0], p[1] = queue[1], p[2] = queue[2];
                    break;
                }
                if (!adc)
                {
                    if (type == 6 && !((prim >> 8) & 1u)) // PCSX2 gives a sprite's first vertex the second's Q
                        p[0].q = p[1].q;
                    primitive(p, n);
                }
            }

            Vertex vertex(uint16_t x, uint16_t y, uint32_t z) const
            {
                Vertex v{};
                v.s = static_cast<uint32_t>(st);
                v.t = static_cast<uint32_t>(st >> 32);
                v.q = q;
                v.rgba = rgba;
                v.x = x, v.y = y, v.z = z;
                v.uv = uv;
                v.fog = fog;
                return v;
            }

            void applyPrim(uint64_t value)
            {
                if (ac)
                    prim = value & 0x7FFu;
                else
                    prim = (prim & ~7ull) | (value & 7u);
                queued = 0;
                restart = true;
            }

            static uint32_t paletteSize(uint32_t psm) { return (psm & 7u) == 3u ? 256u : (psm & 7u) >= 4u ? 16u : 0u; }

            // GSState::ApplyTEX0 + GSClut::WriteTest: does this TEX0 load the palette?
            void palette(uint8_t context, uint64_t tex0)
            {
                const uint32_t psm = static_cast<uint32_t>((tex0 >> 20) & 0x3Fu);
                if ((psm & 7u) < 3u)
                    return;
                const uint32_t cld = static_cast<uint32_t>(tex0 >> 61), cbpNew = static_cast<uint32_t>((tex0 >> 37) & 0x3FFFu);
                if (cld != 0u && cld < 6u)
                    nextCbp = cbpNew; // GSClut::SetNextCLUTTEX0 (what an upload must miss)
                switch (cld)
                {
                case 1: break;
                case 2: cbp[0] = cbpNew; break;
                case 3: cbp[1] = cbpNew; break;
                case 4: if (cbp[0] == cbpNew) return; cbp[0] = cbpNew; break;
                case 5: if (cbp[1] == cbpNew) return; cbp[1] = cbpNew; break;
                default: return; // 0, 6, 7
                }
                constexpr uint64_t mask = 0x1FFFFFE000000000ull; // CSA, CSM, CPSM, CBP
                const bool csm2 = ((tex0 >> 55) & 1u) != 0u;
                const bool dirty = clutDirty || ((clutTex0 ^ tex0) & mask) ||
                                   paletteSize(static_cast<uint32_t>((clutTex0 >> 20) & 0x3Fu)) != paletteSize(psm) ||
                                   (csm2 && static_cast<uint32_t>(r[R_TEXCLUT] ^ clutTexclut));
                clutTex0 = tex0;
                clutTexclut = r[R_TEXCLUT];
                if (!dirty)
                    return;
                clutDirty = false;
                if (open && paletted)
                    close(E_PALETTE);
                ++stats.palettes;
                put<uint8_t>(K_PALETTE);
                put(tex0);
                put(context);
            }

            void transfer(uint8_t dir)
            {
                const uint64_t blit = r[R_BITBLTBUF], pos = r[R_TRXPOS], reg = r[R_TRXREG];
                if (dir == 1u)
                {
                    // A read back: the game's one is answered another way (src/kamite/native/sun_flare.cpp), so none is expected; the EE
                    // gets zeros. An empty rectangle reads nothing.
                    ++stats.reads;
                    if ((reg & 0xFFFu) != 0u && ((reg >> 32) & 0xFFFu) != 0u)
                        close(E_READ);
                }
                else if (open && dir != 3u)
                {
                    bool hit = false;
                    const uint32_t w = static_cast<uint32_t>(reg & 0xFFFu), h = static_cast<uint32_t>((reg >> 32) & 0xFFFu);
                    const auto touches = [&](uint32_t bp, uint32_t bw, uint32_t psm, uint32_t x, uint32_t y)
                    {
                        const Span s = span(bp, bw, psm, x, y, x + (w ? w - 1u : 0u), y + (h ? h - 1u : 0u));
                        return (usesTex && s.overlaps(tex)) || (usesTarget && s.overlaps(target)) || (usesDepth && s.overlaps(depth));
                    };
                    // the destination (uploads, copies) and the source (copies)
                    hit = touches(static_cast<uint32_t>((blit >> 32) & 0x3FFFu), static_cast<uint32_t>((blit >> 48) & 0x3Fu),
                                  static_cast<uint32_t>((blit >> 56) & 0x3Fu), static_cast<uint32_t>((pos >> 32) & 0x7FFu),
                                  static_cast<uint32_t>((pos >> 48) & 0x7FFu));
                    if (dir == 2u)
                        hit = hit || touches(static_cast<uint32_t>(blit & 0x3FFFu), static_cast<uint32_t>((blit >> 16) & 0x3Fu),
                                             static_cast<uint32_t>((blit >> 24) & 0x3Fu), static_cast<uint32_t>(pos & 0x7FFu),
                                             static_cast<uint32_t>((pos >> 16) & 0x7FFu));
                    if (hit)
                        close(E_TRANSFER);
                }
                // an upload or copy over the palette's next blocks: the next load reloads it (GSClut::InvalidateRange)
                if (dir == 0u || dir == 2u)
                {
                    const uint32_t w = static_cast<uint32_t>(reg & 0xFFFu), h = static_cast<uint32_t>((reg >> 32) & 0xFFFu);
                    const uint32_t dx = static_cast<uint32_t>((pos >> 32) & 0x7FFu), dy = static_cast<uint32_t>((pos >> 48) & 0x7FFu);
                    const Span s = span(static_cast<uint32_t>((blit >> 32) & 0x3FFFu), static_cast<uint32_t>((blit >> 48) & 0x3Fu),
                                        static_cast<uint32_t>((blit >> 56) & 0x3Fu), dx, dy, dx + (w ? w - 1u : 0u), dy + (h ? h - 1u : 0u));
                    if (s.overlaps(Span{nextCbp / 32u, (nextCbp + 3u) / 32u}))
                        clutDirty = true;
                }
                ++stats.transfers;
                put<uint8_t>(K_TRANSFER);
                put(blit);
                put(pos);
                put(reg);
                put(dir);
            }

            void write(uint8_t addr, uint64_t value)
            {
                switch (addr)
                {
                case R_PRIM: applyPrim(value); return;
                case R_RGBAQ:
                    rgba = static_cast<uint32_t>(value);
                    q = static_cast<uint32_t>(value >> 32);
                    return;
                case R_ST: st = value; return;
                case R_UV: uv = static_cast<uint32_t>(value) & 0x3FFF3FFFu; return;
                case R_FOG: fog = static_cast<uint8_t>(value >> 56); return;
                case R_XYZF2: case R_XYZF3:
                    fog = static_cast<uint8_t>(value >> 56);
                    kick(vertex(static_cast<uint16_t>(value), static_cast<uint16_t>(value >> 16),
                                static_cast<uint32_t>((value >> 32) & 0xFFFFFFu)), addr == R_XYZF3);
                    return;
                case R_XYZ2: case R_XYZ3:
                    kick(vertex(static_cast<uint16_t>(value), static_cast<uint16_t>(value >> 16), static_cast<uint32_t>(value >> 32)),
                         addr == R_XYZ3);
                    return;
                case R_PRMODECONT: ac = (value & 1u) != 0u; break;
                case R_PRMODE:
                    if (!ac)
                        prim = (prim & 7u) | (value & 0x7F8u);
                    break;
                case R_TEX0_1: case R_TEX0_2:
                    r[addr] = value;
                    palette(static_cast<uint8_t>(addr - R_TEX0_1), value);
                    return;
                case R_TEX2_1: case R_TEX2_2:
                {
                    const uint8_t t0 = static_cast<uint8_t>(R_TEX0_1 + (addr - R_TEX2_1));
                    r[t0] = (r[t0] & ~kTex2Bits) | (value & kTex2Bits);
                    palette(static_cast<uint8_t>(addr - R_TEX2_1), r[t0]);
                    break;
                }
                case R_TRXDIR:
                    r[addr] = value;
                    transfer(static_cast<uint8_t>(value & 3u));
                    return;
                // the values the GS keeps (GSState's handlers): the draws' state is the GS's
                case R_ZBUF_1: case R_ZBUF_2:
                    value = zbufAsGs(value, r[R_FRAME_1 + (addr - R_ZBUF_1)]);
                    break;
                case R_FRAME_1: case R_FRAME_2:
                {
                    if (((value >> 16) & 0x3Fu) > 32u) // FBW clamped to 32
                        value = (value & ~(0x3Full << 16)) | (32ull << 16);
                    const uint8_t z = static_cast<uint8_t>(R_ZBUF_1 + (addr - R_FRAME_1));
                    r[z] = zbufAsGs(r[z], value);
                    break;
                }
                case R_XYOFFSET_1: case R_XYOFFSET_2: value &= 0x0000FFFF0000FFFFull; break;
                default: break;
                }
                if (addr < 0x80u)
                    r[addr] = value;
            }
        };
        Builder g;

        struct Timer
        {
            std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
            ~Timer()
            {
                g.stats.nanoseconds += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            }
        };
    }

    bool State::operator==(const State &o) const { return std::memcmp(this, &o, sizeof(State)) == 0; }
    // GSState::TestDrawChanged: FRAME / COLCLAMP / FBA split a draw only when its frame may be written, ZBUF only when its
    // depth may be (the draw's TEST: a change of TEST itself always splits)
    bool State::frameWritten() const
    {
        const uint64_t ate = test & 1u, atst = (test >> 1) & 7u, afail = (test >> 12) & 3u, date = (test >> 14) & 1u;
        return atst != 0u || !ate || (afail & 1u) || date;
    }
    bool State::zbufUsed() const
    {
        const uint64_t ate = test & 1u, atst = (test >> 1) & 7u, afail = (test >> 12) & 3u;
        return atst != 0u || !ate || afail == 2u;
    }
    bool State::sameDraw(const State &o) const
    {
        if (primClass(prim) != primClass(o.prim) || ((prim ^ o.prim) & ~7ull))
            return false;
        State a = *this, b = o;
        if (!frameWritten())
            a.frame = b.frame = a.colclamp = b.colclamp = a.fba = b.fba = 0u;
        if (!zbufUsed())
            a.zbuf = b.zbuf = 0u;
        // each register under the GS's own dirty mask (GSState.h *_REG_MASK; the handlers' tests): bits it doesn't keep
        // or doesn't draw with change no draw (a game's junk in ZBUF's unused bits split a draw the GS kept whole)
        const uint64_t tex0 = 0x1FFFFFFFFFull | (((a.tex0 >> 20) & 7u) >= 3u ? 0x1F78000000000000ull : 0u); // CBP, CSM, CLD not
        const uint64_t mask[19] = {0xFFFFFFFF3F3F01FFull, 0x10F0001FFull, 0x7FFFFull, 0xFF000000FFull, tex0, 0xFFF001803FDull,
                                   (1ull << 44) - 1u, (1ull << 60) - 1u, (1ull << 60) - 1u, 0x7FF07FF07FF07FFull, 0x0000FFFF0000FFFFull,
                                   1u, 0xFF000080FFull, 0xFFFFFFu, 1u, 1u, 0x7777777777777777ull, 1u, 3u};
        const uint64_t *x = &a.frame, *y = &b.frame;
        for (int i = 0; i < 19; ++i)
            if ((x[i] ^ y[i]) & mask[i])
                return false;
        return true;
    }

    void enable(bool on)
    {
        g_on.store(on, std::memory_order_relaxed);
        g = Builder{};
    }
    bool on() { return g_on.load(std::memory_order_relaxed); }

    void tag(uint64_t tagLo)
    {
        if (!on() || g.inRecord)
            return;
        (void)tagLo; // PRE's PRIM reaches reg() (the front end writes it)
        g.mq = 0x3F800000u;
    }

    void reg(uint8_t addr, uint64_t value)
    {
        if (!on())
            return;
        if (g.inRecord)
            return;
        Timer t;
        g.fromRecord = false;
        g.write(addr, value);
    }

    void packed(uint8_t desc, uint64_t lo, uint64_t hi)
    {
        if (!on() || g.inRecord)
            return;
        Timer t;
        g.fromRecord = false;
        switch (desc)
        {
        case 0x1: // RGBA: four low bytes; Q from the last STQ
            g.rgba = static_cast<uint32_t>(lo & 0xFFu) | static_cast<uint32_t>((lo >> 32) & 0xFFu) << 8 |
                     static_cast<uint32_t>(hi & 0xFFu) << 16 | static_cast<uint32_t>((hi >> 32) & 0xFFu) << 24;
            g.q = g.mq;
            break;
        case 0x2: // STQ
            g.st = lo;
            g.mq = static_cast<uint32_t>(hi);
            break;
        case 0x3: g.uv = static_cast<uint32_t>(lo & 0x3FFFu) | static_cast<uint32_t>((lo >> 32) & 0x3FFFu) << 16; break;
        case 0x4: case 0xC: // XYZF2 / XYZF3
            g.fog = static_cast<uint8_t>(hi >> 36);
            g.kick(g.vertex(static_cast<uint16_t>(lo), static_cast<uint16_t>(lo >> 32), static_cast<uint32_t>((hi >> 4) & 0xFFFFFFu)),
                   desc == 0xC || ((hi >> 47) & 1u));
            break;
        case 0x5: case 0xD: // XYZ2 / XYZ3
            g.kick(g.vertex(static_cast<uint16_t>(lo), static_cast<uint16_t>(lo >> 32), static_cast<uint32_t>(hi)),
                   desc == 0xD || ((hi >> 47) & 1u));
            break;
        case 0xA: g.fog = static_cast<uint8_t>(hi >> 36); break;
        default: break;
        }
    }

    void record(const NativeDraw &draw)
    {
        if (!on())
            return;
        Timer t;
        g.fromRecord = true;
        g.program = static_cast<uint8_t>(draw.program & 7u);
        // the record's packet: its tag (Q = 1, PRE's PRIM), then PACKED ST, RGBAQ, XYZF2 per vertex
        g.mq = 0x3F800000u;
        if (draw.hasPrim)
            g.applyPrim(draw.prim);
        for (uint32_t i = 0; i < draw.count; ++i)
        {
            const NativeDrawVertex &r = draw.vertices[i];
            std::memcpy(&g.st, &r.s, 4);
            uint32_t tb, qb;
            std::memcpy(&tb, &r.t, 4);
            std::memcpy(&qb, &r.q, 4);
            g.st = (g.st & 0xFFFFFFFFull) | static_cast<uint64_t>(tb) << 32;
            g.mq = qb;
            g.rgba = r.rgba;
            g.q = g.mq;
            g.fog = r.fog;
            Vertex v = g.vertex(r.x, r.y, r.z & 0xFFFFFFu);
            std::memcpy(&v.pad[1], &r.zFraction, 2); // the depth's part below 1 (native/vu_vec.h depthFraction)
            g.kick(v, r.adc != 0u);
        }
        g.fromRecord = false;
        g.program = 0;
    }

    void recordPacket(bool inside) { g.inRecord = inside && on(); }

    void screen(const NativeDraw &draw)
    {
        if (!on())
            return;
        Timer t;
        g.close(E_SCREEN);
        ++g.stats.screens;
        uint32_t kind = 0u, value = 0u;
        if (draw.count && draw.vertices)
        {
            std::memcpy(&kind, draw.vertices, 4);
            std::memcpy(&value, reinterpret_cast<const uint8_t *>(draw.vertices) + 4, 4);
        }
        // step 3: the op's data whole (NativeScreenOp: its tables, fans, haze puffs; a movie part: its head, then its columns)
        const uint32_t bytes = draw.vertices ? static_cast<uint32_t>(draw.count * sizeof(NativeDrawVertex)) : 0u;
        g.put<uint8_t>(K_SCREEN);
        if (bytes < 8u)
        {
            g.put<uint32_t>(8u);
            g.put(kind);
            g.put(value);
            return;
        }
        g.put(bytes);
        const size_t at = g.out.size();
        g.out.resize(at + bytes);
        std::memcpy(g.out.data() + at, draw.vertices, bytes);
    }

    namespace
    {
        // step 4 B: settings waiting for the next K_VSYNC (any thread puts them; vsync() takes them, the front end's lock held)
        std::mutex g_liveMutex;
        std::vector<std::string> g_live; // "key=value"

        bool LiveKey(const char *key)
        {
            // step 4 C: fxaa / brightness_percent (Bridge's GRAPHICS options) and scale (the Internal Resolution) too
            static constexpr const char *kKeys[] = {"crunchy",     "trilinear", "anisotropy", "texture_first", "texture_reload",
                                                    "texture_add", "fxaa",      "brightness_percent", "scale"};
            for (const char *k : kKeys)
                if (std::strcmp(key, k) == 0)
                    return true;
            return false;
        }
    }

    bool liveOption(const char *key, const char *value)
    {
        if (!on() || !key || !value || !LiveKey(key))
            return false;
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_live.push_back(std::string(key) + "=" + value);
        return true;
    }

    void vsync(const uint64_t *regset1, uint64_t csr)
    {
        if (!on())
            return;
        Timer t;
        // The vblank is the display's clock, not the game's frame: it shows the shown picture and ends nothing that is being
        // drawn. Only a draw into a displayed buffer must be in it.
        if (g.open && regset1)
            for (int i = 0; i < 2; ++i)
                if ((regset1[0] >> i) & 1u) // PMODE: the circuit is on; its DISPFB's FBP
                {
                    const uint32_t page = static_cast<uint32_t>(regset1[7 + 2 * i] & 0x1FFu);
                    if (g.target.first <= page && page <= g.target.last)
                        g.close(E_VSYNC);
                }
        ++g.stats.frames;
        {
            std::vector<std::string> live;
            {
                std::lock_guard<std::mutex> lock(g_liveMutex);
                live.swap(g_live);
            }
            for (const std::string &kv : live)
            {
                g.put<uint8_t>(K_OPTION);
                g.put(static_cast<uint32_t>(kv.size()));
                const size_t at = g.out.size();
                g.out.resize(at + kv.size());
                std::memcpy(g.out.data() + at, kv.data(), kv.size());
            }
        }
        g.put<uint8_t>(K_VSYNC);
        for (int i = 0; i < 15; ++i)
            g.put(regset1 ? regset1[i] : 0ull);
        g.put(csr);
    }

    void finish()
    {
        if (!on())
            return;
        Timer t;
        g.close(E_RESET);
    }

    void reset()
    {
        if (!on())
            return;
        g.close(E_RESET);
        ++g.stats.resets;
        g.put<uint8_t>(K_RESET);
        std::memset(g.r, 0, sizeof(g.r));
        g.prim = 0;
        g.ac = false; // GSState::Reset: GSDrawingEnvironment::Reset zeroes PRMODECONT too (only the GS's constructor sets AC)
        g.queued = 0;
        g.restart = true;
        g.cbp[0] = g.cbp[1] = 0u; // GSClut::Reset
        g.clutTex0 = g.clutTexclut = 0u;
        g.nextCbp = 0u;
        g.clutDirty = true;
    }

    // step 3: what the new renderer needs to keep its own GS memory (the transfers' data; a state load's memory)
    void image(const uint8_t *data, uint32_t bytes)
    {
        if (!on() || !data || !bytes)
            return;
        Timer t;
        ++g.stats.images;
        g.stats.imageBytes += bytes;
        g.put<uint8_t>(K_IMAGE);
        g.put(bytes);
        const size_t at = g.out.size();
        g.out.resize(at + bytes);
        std::memcpy(g.out.data() + at, data, bytes);
    }

    void memory(const uint8_t *data, uint32_t bytes)
    {
        if (!on() || !data || !bytes)
            return;
        ++g.stats.memories;
        g.put<uint8_t>(K_MEMORY);
        g.put(bytes);
        const size_t at = g.out.size();
        g.out.resize(at + bytes);
        std::memcpy(g.out.data() + at, data, bytes);
    }

    bool take(std::vector<uint8_t> &out, bool whole)
    {
        // A GIF tag's NLOOP holds 15 bits: a chunk carries at most kChunk bytes of the stream; the check joins them.
        constexpr size_t kChunk = 200u << 10;
        if (!on() || g.out.empty() || (!whole && g.out.size() < (64u << 10)))
            return false;
        const size_t bytes = std::min(g.out.size(), kChunk);
        const size_t payload = (bytes + 7u) / 8u * 8u;
        const uint64_t words = 2u + payload / 8u; // magic, size, payload
        out.assign(16u + ((words * 8u + 15u) / 16u) * 16u, 0u);
        const uint64_t lo = words | (1ull << 58) | (1ull << 60); // NLOOP, FLG REGLIST, NREG 1 (EOP clear, as the side packets)
        const uint64_t hi = 0xFull;                              // NOP
        std::memcpy(out.data(), &lo, 8);
        std::memcpy(out.data() + 8, &hi, 8);
        const uint64_t size = bytes;
        std::memcpy(out.data() + 16, &kMagic, 8);
        std::memcpy(out.data() + 24, &size, 8);
        std::memcpy(out.data() + 32, g.out.data(), bytes);
        if (const Tap tap = g_tap.load(std::memory_order_acquire))
            tap(g.out.data(), bytes);
        g.out.erase(g.out.begin(), g.out.begin() + static_cast<std::ptrdiff_t>(bytes));
        g.stats.bytes += bytes;
        ++g.stats.chunks;
        return true;
    }

    Stats stats() { return g.stats; }

    void setTap(Tap tap) { g_tap.store(tap, std::memory_order_release); }

    namespace
    {
        std::atomic<OptionTap> g_optionTap{nullptr};
    }
    void setOptionTap(OptionTap tap) { g_optionTap.store(tap, std::memory_order_release); }

    void option(const char *key, const char *value)
    {
        if (const OptionTap tap = g_optionTap.load(std::memory_order_acquire); tap && key && value)
            tap(key, value);
    }
}
