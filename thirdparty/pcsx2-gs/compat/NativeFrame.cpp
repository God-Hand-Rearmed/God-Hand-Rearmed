// The swap's step 2: the frame list's check (compat/NativeFrame.h; the tech deck's claude/swap-plan.md "Step 2").
#include "NativeFrame.h"

#include "NativeRender.h"
#include "NativeScreen.h"
#include "NativeTextures.h"

#include "GS/GSLocalMemory.h"
#include "kamite/render/textures/gs_memory.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <deque>
#include <memory>
#include <vector>

namespace pcsx2gs
{
	bool g_frameCheck = false; // GSState::FlushPrim's call (set on the GS thread: Bridge's FrameCheckApply)
}

namespace pcsx2gs::frame
{
	namespace
	{
		// The list's layout (the port's runtime/gs/gs_frame_list.h: keep the two the same)
		constexpr u64 kMagic = 0x3154534C4D52464Bull; // "KFRMLST1"
		enum Kind : u8 { K_DRAW = 1, K_TRANSFER, K_PALETTE, K_SCREEN, K_VSYNC, K_RESET, K_IMAGE, K_MEMORY };
		struct State
		{
			u64 prim, frame, zbuf, test, alpha, tex0, tex1, clamp, miptbp1, miptbp2, scissor, xyoffset, fba;
			u64 texa, fogcol, pabe, dthe, dimx, colclamp, scanmsk;
		};
		static_assert(sizeof(State) == 160);
		struct Vertex
		{
			u32 s, t, q, rgba;
			u16 x, y;
			u32 z, uv;
			u8 fog, pad[3];
		};
		static_assert(sizeof(Vertex) == 32);
		constexpr const char* kFields[] = {"prim", "frame", "zbuf", "test", "alpha", "tex0", "tex1", "clamp", "miptbp1",
			"miptbp2", "scissor", "xyoffset", "fba", "texa", "fogcol", "pabe", "dthe", "dimx", "colclamp", "scanmsk"};

		struct Prim
		{
			u8 cls = 0;     // 0 point, 1 line, 2 triangle, 3 sprite; kMarker: a screen op
			u8 n = 0;
			u32 kind = 0;   // a marker's screen op
			u64 draw = 0;   // ours: the draw it is in; the GS's: its draw
			u32 reason = 0; // the GS's: why its draw ended (on the draw's last primitive)
			bool last = false;
			u64 frame = 0;
			State st{};
			Vertex v[3]{};
		};
		constexpr u8 kMarker = 0xFE;

		bool g_on = false;
		bool g_fallback = false; // the GS draws a screen op's own packet
		u64 g_fallbackPrims = 0;
		std::vector<u8> g_pending; // our stream, not yet whole records
		std::deque<Prim> g_ours, g_gs;
		u64 g_frame = 0, g_ourDraw = 0, g_gsDraw = 0;
		bool g_boundaryOwed = false; // a GS draw ended for a content change: the next pair must start a new draw of ours
		u64 g_boundaryOurDraw = 0;

		struct Counts
		{
			u64 compared = 0, equal = 0, culled = 0, field[32] = {}, cls = 0, chunks = 0, bytes = 0;
			u64 ourDraws = 0, gsDraws = 0, ourPrims = 0, gsPrims = 0, transfers = 0, palettes = 0, vsyncs = 0, resets = 0;
			u64 screensMatched = 0, screensOut = 0, boundaries = 0, boundariesMerged = 0, overflow = 0, malformed = 0;
			u64 oursExtra = 0, gsExtra = 0; // primitives one side had that the other did not (found again further on)
			u64 ourDrawsKept = 0;          // our draws with a primitive the GS keeps (the others: wholly culled)
		} g_n;
		std::string g_first; // the first differences, a line each
		u32 g_firstCount = 0;

		// Step 3: the GS memory the list alone gives (its transfers, their data, state loads), held against the memory
		// step 1's hooks keep (fed by GSState: pcsx2gs::tex::Own) at every vsync
		struct ListMemory
		{
			std::unique_ptr<kamite::tex::Memory> mem;
			u64 blit = 0, pos = 0, reg = 0;
			int tx = 0, ty = 0, total = 0, done = 0; // the host -> local transfer under way (GSState::GSTransferBuffer)
			bool writing = false;
			u64 images = 0, imageBytes = 0, ignored = 0, moves = 0, loads = 0;
			u64 compared = 0, equal = 0, blocks = 0, unknownDiffer = 0, notOwn = 0;
			std::string first;
			u32 firstCount = 0;
		} g_lm;

		// step 3 probe (strip-list.md): the display registers' sets the vsyncs carried
		struct DisplaySet
		{
			u64 regs[7];
			u64 count;
		};
		DisplaySet g_display[8]{};

		void ListTransfer(u64 blit, u64 pos, u64 reg, u8 dir)
		{
			g_lm.blit = blit, g_lm.pos = pos, g_lm.reg = reg;
			g_lm.writing = false;
			const u32 dpsm = static_cast<u32>((blit >> 56) & 0x3Fu);
			const int w = static_cast<int>(reg & 0xFFFu), h = static_cast<int>((reg >> 32) & 0xFFFu);
			if (dir == 0u)
			{
				// GSState::GSTransferBuffer::Init / Update: total = the rectangle's bytes, at most the whole memory
				const int bytes = static_cast<int>((static_cast<s64>(w) * h * GSLocalMemory::m_psm[dpsm].trbpp + 7) >> 3);
				g_lm.total = std::min(bytes, 4 * 1024 * 1024);
				g_lm.done = 0;
				g_lm.tx = static_cast<int>((pos >> 32) & 0x7FFu);
				g_lm.ty = static_cast<int>((pos >> 48) & 0x7FFu);
				g_lm.writing = g_lm.total > 0;
			}
			else if (dir == 2u && g_lm.mem)
			{
				++g_lm.moves;
				g_lm.mem->Move(static_cast<u32>(blit & 0x3FFFu), static_cast<u32>((blit >> 16) & 0x3Fu), static_cast<u32>((blit >> 24) & 0x3Fu),
					static_cast<int>(pos & 0x7FFu), static_cast<int>((pos >> 16) & 0x7FFu), static_cast<u32>((blit >> 32) & 0x3FFFu),
					static_cast<u32>((blit >> 48) & 0x3Fu), dpsm, static_cast<int>((pos >> 32) & 0x7FFu), static_cast<int>((pos >> 48) & 0x7FFu),
					w, h, ((pos >> 60) & 1u) != 0u, ((pos >> 59) & 1u) != 0u);
			}
		}

		void ListImage(const u8* data, u32 bytes)
		{
			++g_lm.images;
			g_lm.imageBytes += bytes;
			if (!g_lm.writing || !g_lm.mem)
			{
				++g_lm.ignored;
				return;
			}
			const int len = std::min(static_cast<int>(bytes), g_lm.total - g_lm.done);
			const u64 b = g_lm.blit, p = g_lm.pos, r = g_lm.reg;
			g_lm.mem->WriteImage(static_cast<u32>((b >> 56) & 0x3Fu), g_lm.tx, g_lm.ty, data, len, static_cast<u32>((b >> 32) & 0x3FFFu),
				static_cast<u32>((b >> 48) & 0x3Fu), static_cast<int>((p >> 32) & 0x7FFu), static_cast<int>((p >> 48) & 0x7FFu),
				static_cast<int>(r & 0xFFFu), static_cast<int>((r >> 32) & 0xFFFu));
			g_lm.done += len;
			if (g_lm.done >= g_lm.total)
				g_lm.writing = false;
		}

		void ListCompare()
		{
			const kamite::tex::Memory* own = pcsx2gs::tex::Own();
			if (!g_lm.mem || !own)
			{
				++g_lm.notOwn;
				return;
			}
			++g_lm.compared;
			u64 differ = 0;
			for (u32 b = 0; b < kamite::tex::kBlocks; b++)
			{
				const bool ud = g_lm.mem->Unknown(b) != own->Unknown(b);
				if (!ud && std::memcmp(g_lm.mem->Block(b), own->Block(b), 256) == 0)
					continue;
				++differ;
				g_lm.unknownDiffer += ud;
				if (g_lm.firstCount < 12)
				{
					++g_lm.firstCount;
					char line[160];
					std::snprintf(line, sizeof(line), "list memory differs: frame %llu, block 0x%x (unknown: list %d, own %d)\n",
						static_cast<unsigned long long>(g_frame), b, g_lm.mem->Unknown(b) ? 1 : 0, own->Unknown(b) ? 1 : 0);
					g_lm.first += line;
				}
			}
			g_lm.blocks += differ;
			g_lm.equal += differ == 0;
		}

		u32 CanonQ(u32 q)
		{
			// what the GS keeps (GIFPackedRegHandlerSTQ / RGBAQ): 0 -> FLT_MIN, NaN -> FLT_MAX
			if ((q & 0x7FFFFFFFu) == 0u)
				q = 0x00800000u;
			else if ((q & 0x7F800000u) == 0x7F800000u && (q & 0x7FFFFFu))
				q = 0x7F7FFFFFu;
			return q;
		}

		State Normal(State s)
		{
			// TEX0: no CLD; CPSM as the GS keeps it (ApplyTEX0: CPSM &= 0xa)
			s.tex0 &= ~(7ull << 61);
			s.tex0 &= ~(0x5ull << 51);
			// ZBUF: the GS keeps PSM with 0x30 set (its Z formats' numbers)
			if (s.zbuf)
				s.zbuf |= 0x30ull << 24;
			return s;
		}

		// GSState::VertexKick's test: true when the GS keeps no primitive
		bool Culled(const Prim& p, bool nativeres, bool aa1)
		{
			const u64 sc = p.st.scissor, of = p.st.xyoffset;
			const int x0 = static_cast<int>(sc & 0x7FF), x1 = static_cast<int>((sc >> 16) & 0x7FF);
			const int y0 = static_cast<int>((sc >> 32) & 0x7FF), y1 = static_cast<int>((sc >> 48) & 0x7FF);
			if (x0 > x1 || y0 > y1) // m_scissor_invalid: scissor.in empty
				return true;
			const int cx0 = (x0 << 4) - 8, cy0 = (y0 << 4) - 8, cx1 = (x1 << 4) + 8, cy1 = (y1 << 4) + 8;
			const int ofx = static_cast<int>(of & 0xFFFF), ofy = static_cast<int>((of >> 32) & 0xFFFF);
			int bx0 = INT32_MAX, by0 = INT32_MAX, bx1 = INT32_MIN, by1 = INT32_MIN;
			int vx[3], vy[3];
			for (u32 i = 0; i < p.n; i++)
			{
				vx[i] = static_cast<int>(p.v[i].x) - ofx;
				vy[i] = static_cast<int>(p.v[i].y) - ofy;
				bx0 = std::min(bx0, vx[i]), by0 = std::min(by0, vy[i]);
				bx1 = std::max(bx1, vx[i]), by1 = std::max(by1, vy[i]);
			}
			const bool area = p.cls == 2 || p.cls == 3;
			if (area)
			{
				if (nativeres)
				{
					bx0 = (bx0 + 0xF) & ~0xF, by0 = (by0 + 0xF) & ~0xF;
					bx1 = ((bx1 - 1) & ~0xF) + 1, by1 = ((by1 - 1) & ~0xF) + 1;
				}
				else
				{
					bx1 -= (bx1 & 0xF) == 0 ? 1 : 0;
					by1 -= (by1 & 0xF) == 0 ? 1 : 0;
				}
				if (((p.st.prim >> 7) & 1u) && aa1)
					bx0 -= 0x10, by0 -= 0x10, bx1 += 0x10, by1 += 0x10;
			}
			// !bbox_ex.rintersects(cull): the intersection empty
			const int ix0 = std::max(bx0, cx0), iy0 = std::max(by0, cy0), ix1 = std::min(bx1 + 1, cx1), iy1 = std::min(by1 + 1, cy1);
			bool test = !(ix0 < ix1 && iy0 < iy1);
			if (area)
				test |= !(bx0 < bx1 && by0 < by1);
			if (p.cls == 2)
				test |= (vx[0] == vx[1] && vy[0] == vy[1]) || (vx[1] == vx[2] && vy[1] == vy[2]) || (vx[0] == vx[2] && vy[0] == vy[2]);
			return test;
		}

		void Note(const char* what, const Prim& o, const Prim& g, int field)
		{
			if (g_firstCount++ >= 24)
				return;
			char line[512];
			if (field >= 0 && field < 20)
			{
				const u64* a = &o.st.prim;
				const u64* b = &g.st.prim;
				std::snprintf(line, sizeof(line), "  frame %llu, GS draw %llu: %s %s ours %016llx GS %016llx\n",
					static_cast<unsigned long long>(g.frame), static_cast<unsigned long long>(g.draw), what, kFields[field],
					static_cast<unsigned long long>(a[field]), static_cast<unsigned long long>(b[field]));
			}
			else
			{
				std::snprintf(line, sizeof(line), "  frame %llu, GS draw %llu (prim %llx): %s; ours", static_cast<unsigned long long>(g.frame),
					static_cast<unsigned long long>(g.draw), static_cast<unsigned long long>(g.st.prim), what);
				std::string s = line;
				for (u32 i = 0; i < o.n; i++)
				{
					std::snprintf(line, sizeof(line), " [%04x %04x %08x %08x %08x %08x %08x %08x %02x]", o.v[i].x, o.v[i].y, o.v[i].z,
						o.v[i].rgba, o.v[i].s, o.v[i].t, o.v[i].q, o.v[i].uv, o.v[i].fog);
					s += line;
				}
				s += "; GS";
				for (u32 i = 0; i < g.n; i++)
				{
					std::snprintf(line, sizeof(line), " [%04x %04x %08x %08x %08x %08x %08x %08x %02x]", g.v[i].x, g.v[i].y, g.v[i].z,
						g.v[i].rgba, g.v[i].s, g.v[i].t, g.v[i].q, g.v[i].uv, g.v[i].fog);
					s += line;
				}
				g_first += s + "\n";
				return;
			}
			g_first += line;
		}

		// vertex fields: 20 + 0 xy, 1 z, 2 rgba, 3 st, 4 q, 5 uv, 6 fog (render.txt's names below)
		void Compare(const Prim& o, const Prim& g)
		{
			g_n.compared++;
			bool same = true;
			if (o.cls != g.cls || o.n != g.n)
			{
				g_n.cls++;
				Note("class", o, g, -1);
				return;
			}
			const State a = Normal(o.st), b = Normal(g.st);
			const u64* pa = &a.prim;
			const u64* pb = &b.prim;
			for (int f = 0; f < 20; f++)
			{
				const u64 mask = f == 0 ? ~7ull : ~0ull; // PRIM: the type within its class may differ
				if ((pa[f] ^ pb[f]) & mask)
				{
					g_n.field[f]++;
					if (same)
						Note("state", o, g, f);
					same = false;
				}
			}
			const bool tme = (g.st.prim >> 4) & 1u, fst = (g.st.prim >> 8) & 1u, fge = (g.st.prim >> 5) & 1u;
			bool vdiff[7] = {};
			for (u32 i = 0; i < g.n; i++)
			{
				const Vertex& x = o.v[i];
				const Vertex& y = g.v[i];
				vdiff[0] |= x.x != y.x || x.y != y.y;
				vdiff[1] |= x.z != y.z;
				vdiff[2] |= x.rgba != y.rgba;
				vdiff[3] |= tme && !fst && (x.s != y.s || x.t != y.t);
				vdiff[4] |= tme && !fst && CanonQ(x.q) != CanonQ(y.q);
				vdiff[5] |= tme && fst && x.uv != y.uv;
				vdiff[6] |= fge && x.fog != y.fog;
			}
			for (int f = 0; f < 7; f++)
				if (vdiff[f])
				{
					g_n.field[20 + f]++;
					if (same)
						Note("vertices", o, g, -1);
					same = false;
				}
			if (same)
				g_n.equal++;
		}

		bool g_nativeres = true, g_aa1 = false;
		u64 g_lastKeptDraw = 0;

		// the same primitive (position, depth, colour): what the realignment looks for
		bool Same(const Prim& o, const Prim& g)
		{
			if (o.cls != g.cls || o.n != g.n)
				return false;
			for (u32 i = 0; i < o.n; i++)
				if (o.v[i].x != g.v[i].x || o.v[i].y != g.v[i].y || o.v[i].z != g.v[i].z || o.v[i].rgba != g.v[i].rgba)
					return false;
			return true;
		}

		// out of step: the first of the next primitives (up to 256 on either side) that matches the other side's front;
		// the ones before it are counted as the other side's extras. False: none found (compare as they stand)
		bool Realign()
		{
			const Prim& o = g_ours.front();
			const Prim& g = g_gs.front();
			const size_t lookOurs = std::min<size_t>(g_ours.size(), 256), lookGs = std::min<size_t>(g_gs.size(), 256);
			for (size_t k = 1; k < std::max(lookOurs, lookGs); k++)
			{
				if (k < lookOurs && g_ours[k].cls != kMarker && Same(g_ours[k], g))
				{
					for (size_t j = 0; j < k; j++)
					{
						if (g_ours.front().cls != kMarker && !Culled(g_ours.front(), g_nativeres, g_aa1))
						{
							++g_n.oursExtra;
							Note("ours, not the GS's", g_ours.front(), g_ours.front(), -1);
						}
						g_ours.pop_front();
					}
					return true;
				}
				if (k < lookGs && g_gs[k].cls != kMarker && Same(o, g_gs[k]))
				{
					for (size_t j = 0; j < k; j++)
					{
						if (g_gs.front().cls != kMarker)
						{
							++g_n.gsExtra;
							Note("the GS's, not ours", g_gs.front(), g_gs.front(), -1);
						}
						g_gs.pop_front();
					}
					return true;
				}
			}
			return false;
		}

		void Drain()
		{
			while (!g_ours.empty() && !g_gs.empty())
			{
				Prim& o = g_ours.front();
				Prim& g = g_gs.front();
				if (o.cls == kMarker || g.cls == kMarker)
				{
					if (o.cls == kMarker && g.cls == kMarker)
					{
						++(o.kind == g.kind ? g_n.screensMatched : g_n.screensOut);
						g_ours.pop_front();
						g_gs.pop_front();
					}
					else if (o.cls == kMarker)
					{
						++g_n.screensOut;
						g_ours.pop_front();
					}
					else
					{
						// ours may still hold primitives the GS culled before its screen op
						if (Culled(o, g_nativeres, g_aa1))
						{
							++g_n.culled;
							g_ours.pop_front();
							continue;
						}
						++g_n.screensOut;
						g_gs.pop_front();
					}
					continue;
				}
				if (Culled(o, g_nativeres, g_aa1))
				{
					++g_n.culled;
					g_ours.pop_front();
					continue;
				}
				if (!Same(o, g) && Realign())
					continue;
				if (g_boundaryOwed)
				{
					g_boundaryOwed = false;
					++g_n.boundaries;
					if (o.draw == g_boundaryOurDraw)
						++g_n.boundariesMerged;
				}
				if (o.draw != g_lastKeptDraw)
				{
					g_lastKeptDraw = o.draw;
					++g_n.ourDrawsKept;
				}
				Compare(o, g);
				// a GS draw ended for a content change (uploads, copies, read backs, palettes) after this primitive
				if (g.last && (g.reason & ((1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9))))
				{
					g_boundaryOwed = true;
					g_boundaryOurDraw = o.draw;
				}
				g_ours.pop_front();
				g_gs.pop_front();
			}
			if (g_ours.size() > (4u << 20) || g_gs.size() > (4u << 20)) // out of step: start again
			{
				++g_n.overflow;
				g_ours.clear();
				g_gs.clear();
			}
		}

		template <typename T>
		bool Read(const u8*& p, const u8* end, T& out)
		{
			if (static_cast<size_t>(end - p) < sizeof(T))
				return false;
			std::memcpy(&out, p, sizeof(T));
			p += sizeof(T);
			return true;
		}

		// Whole records from g_pending into g_ours
		void Parse()
		{
			const u8* p = g_pending.data();
			const u8* const end = p + g_pending.size();
			for (;;)
			{
				const u8* at = p;
				u8 kind;
				if (!Read(p, end, kind))
					break;
				bool whole = true;
				switch (kind)
				{
					case K_DRAW:
					{
						State st;
						u8 cls, pad[3];
						u32 nv, ni;
						if (!Read(p, end, st) || !Read(p, end, cls) || !Read(p, end, pad) || !Read(p, end, nv) || !Read(p, end, ni) ||
							static_cast<size_t>(end - p) < static_cast<size_t>(nv) * sizeof(Vertex) + static_cast<size_t>(ni) * 4u)
						{
							whole = false;
							break;
						}
						const Vertex* v = reinterpret_cast<const Vertex*>(p);
						const u8* ip = p + static_cast<size_t>(nv) * sizeof(Vertex);
						static constexpr u8 per[4] = {1, 2, 3, 2};
						const u8 n = per[cls & 3];
						++g_ourDraw;
						++g_n.ourDraws;
						const auto push = [&](const Vertex* pv) {
							Prim pr;
							pr.cls = cls, pr.n = n, pr.draw = g_ourDraw, pr.st = st, pr.frame = g_frame;
							for (u32 k = 0; k < n; k++)
							{
								pr.v[k] = pv[k];
								pr.v[k].pad[0] = 0;
							}
							g_ours.push_back(pr);
							++g_n.ourPrims;
						};
						if (ni == 0)
						{
							// step 3: the GS's kicks (gs_frame_list.h kKick*), into primitives as its VertexKick makes them
							Vertex q[3] = {};
							u32 queued = 0;
							for (u32 i = 0; i < nv; i++)
							{
								const u8 flags = v[i].pad[0];
								const u32 type = (flags >> 2) & 7u;
								static constexpr u32 need[8] = {1, 2, 2, 3, 3, 3, 2, 0};
								const u32 k = need[type];
								if (i == 0 || (flags & 2u))
									queued = 0;
								if (k == 0)
									continue;
								Vertex pv[3];
								bool made = false;
								if (type == 0 || type == 1 || type == 3 || type == 6)
								{
									q[queued++] = v[i];
									if (queued == k)
									{
										std::memcpy(pv, q, k * sizeof(Vertex));
										queued = 0;
										made = true;
									}
								}
								else if (type == 2 || type == 4)
								{
									if (queued == k)
									{
										q[0] = q[1], q[1] = q[2];
										--queued;
									}
									q[queued++] = v[i];
									if (queued == k)
									{
										std::memcpy(pv, q, k * sizeof(Vertex));
										if (k == 2)
										{
											q[0] = q[1];
											queued = 1;
										}
										made = true;
									}
								}
								else
								{
									if (queued == 3)
									{
										q[1] = q[2];
										queued = 2;
									}
									q[queued++] = v[i];
									if (queued == 3)
									{
										pv[0] = q[0], pv[1] = q[1], pv[2] = q[2];
										made = true;
									}
								}
								if (!made || (flags & 1u))
									continue;
								if (type == 6 && !((st.prim >> 8) & 1u)) // PCSX2 gives a sprite's first vertex the second's Q
									pv[0].q = pv[1].q;
								push(pv);
							}
						}
						for (u32 i = 0; i + n <= ni; i += n)
						{
							Vertex pv[3] = {};
							for (u32 k = 0; k < n; k++)
							{
								u32 index;
								std::memcpy(&index, ip + 4u * (i + k), 4);
								if (index < nv)
									std::memcpy(&pv[k], &v[index], sizeof(Vertex));
								else
									++g_n.malformed;
							}
							push(pv);
						}
						p = ip + static_cast<size_t>(ni) * 4u;
						break;
					}
					case K_TRANSFER:
					{
						if (static_cast<size_t>(end - p) < 25u) { whole = false; break; }
						u64 blit, pos, reg;
						u8 dir;
						Read(p, end, blit), Read(p, end, pos), Read(p, end, reg), Read(p, end, dir);
						ListTransfer(blit, pos, reg, dir);
						++g_n.transfers;
						break;
					}
					case K_IMAGE:
					case K_MEMORY:
					{
						u32 bytes;
						if (!Read(p, end, bytes) || static_cast<size_t>(end - p) < bytes) { whole = false; break; }
						if (kind == K_IMAGE)
							ListImage(p, bytes);
						else if (g_lm.mem)
						{
							++g_lm.loads;
							g_lm.writing = false;
							g_lm.mem->Load(p, bytes);
						}
						p += bytes;
						break;
					}
					case K_PALETTE:
						if (static_cast<size_t>(end - p) < 9u) { whole = false; break; }
						p += 9;
						++g_n.palettes;
						break;
					case K_SCREEN:
					{
						u32 bytes, k, value;
						if (!Read(p, end, bytes) || bytes < 8u || static_cast<size_t>(end - p) < bytes) { whole = false; break; }
						Read(p, end, k), Read(p, end, value);
						p += bytes - 8u;
						Prim m;
						m.cls = kMarker, m.kind = k, m.frame = g_frame;
						g_ours.push_back(m);
						break;
					}
					case K_VSYNC:
					{
						if (static_cast<size_t>(end - p) < 16u * 8u) { whole = false; break; }
						u64 regs[16];
						std::memcpy(regs, p, sizeof(regs));
						p += 16 * 8;
						++g_n.vsyncs;
						// step 3 probe: the display registers' sets (PMODE, SMODE2, DISPFB1, DISPLAY1, DISPFB2, DISPLAY2, BGCOLOR)
						const u64 key[7] = {regs[0], regs[2], regs[7], regs[8], regs[9], regs[10], regs[14]};
						for (DisplaySet& d : g_display)
							if (d.count == 0 || std::memcmp(d.regs, key, sizeof(key)) == 0)
							{
								std::memcpy(d.regs, key, sizeof(key));
								++d.count;
								break;
							}
						break;
					}
					case K_RESET:
						++g_n.resets;
						g_lm.writing = false;
						break;
					default:
						++g_n.malformed;
						g_pending.clear();
						return;
				}
				if (!whole)
				{
					p = at;
					break;
				}
			}
			g_pending.erase(g_pending.begin(), g_pending.begin() + (p - g_pending.data()));
			Drain();
		}
	}

	void SetOn(bool on)
	{
		g_on = on;
		g_pending.clear();
		g_ours.clear();
		g_gs.clear();
		g_n = {};
		g_first.clear();
		g_firstCount = 0;
		g_frame = g_ourDraw = g_gsDraw = 0;
		g_boundaryOwed = false;
		g_fallback = false;
		g_fallbackPrims = 0;
		g_lastKeptDraw = 0;
		g_lm = ListMemory{};
		std::memset(g_display, 0, sizeof(g_display));
		if (on)
			g_lm.mem = std::make_unique<kamite::tex::Memory>();
	}
	bool On() { return g_on; }

	bool Chunk(const u8* data, u32 qwc)
	{
		if (qwc < 3)
			return false;
		u64 lo, hi, magic, size;
		std::memcpy(&lo, data, 8);
		std::memcpy(&hi, data + 8, 8);
		std::memcpy(&magic, data + 16, 8);
		if (magic != kMagic || ((lo >> 58) & 3u) != 1u || ((lo >> 60) & 0xFu) != 1u || (hi & 0xFu) != 0xFu)
			return false;
		std::memcpy(&size, data + 24, 8);
		if (size > static_cast<u64>(qwc) * 16u - 32u)
			return false;
		if (g_on)
		{
			g_pending.insert(g_pending.end(), data + 32, data + 32 + size);
			++g_n.chunks;
			g_n.bytes += size;
			Parse();
		}
		return true;
	}

	void GsDraw(const GSVertex* v, const u16* idx, u32 count, bool virt, u32 virt_v, u32 virt_i, u32 prim,
		const GSDrawingEnvironment& env, const GSDrawingContext& ctx, bool nativeres, bool aa1, u32 reason)
	{
		if (!g_on || !count)
			return;
		if (g_fallback)
		{
			g_fallbackPrims += count;
			return;
		}
		g_nativeres = nativeres;
		g_aa1 = aa1;
		const GSVertex* qv = virt ? pcsx2gs::native::QueueVertices() : nullptr;
		u32 qcount = 0;
		const u16* qi = virt ? pcsx2gs::native::QueueIndices(qcount) : nullptr;
		State st{};
		st.prim = prim & 0x7FFu;
		st.test = ctx.TEST.U64;
		st.scissor = ctx.SCISSOR.U64;
		st.xyoffset = ctx.XYOFFSET.U64;
		st.scanmsk = env.SCANMSK.U64;
		st.dthe = env.DTHE.U64;
		if (env.DTHE.DTHE)
			st.dimx = env.DIMX.U64;
		if ((prim >> 6) & 1u)
		{
			st.alpha = ctx.ALPHA.U64;
			st.pabe = env.PABE.U64;
		}
		if ((prim >> 5) & 1u)
			st.fogcol = env.FOGCOL.U64;
		const GIFRegTEST& t = ctx.TEST;
		if (t.ATST != 0 || !t.ATE || (t.AFAIL & 1) || t.DATE)
		{
			st.frame = ctx.FRAME.U64;
			st.colclamp = env.COLCLAMP.U64;
			st.fba = ctx.FBA.U64;
		}
		if (t.ATST != 0 || !t.ATE || t.AFAIL == 2)
			st.zbuf = ctx.ZBUF.U64;
		if ((prim >> 4) & 1u)
		{
			st.tex0 = ctx.TEX0.U64;
			st.tex1 = ctx.TEX1.U64;
			st.clamp = ctx.CLAMP.U64;
			st.texa = env.TEXA.U64;
			if (ctx.TEX1.MXL)
			{
				st.miptbp1 = ctx.MIPTBP1.U64;
				st.miptbp2 = ctx.MIPTBP2.U64;
			}
		}
		static constexpr u8 clsOf[8] = {0, 1, 1, 2, 2, 2, 3, 0};
		static constexpr u8 per[4] = {1, 2, 3, 2};
		const u8 cls = clsOf[prim & 7u];
		const u8 n = per[cls];
		++g_gsDraw;
		++g_n.gsDraws;
		for (u32 i = 0; i + n <= count; i += n)
		{
			Prim pr;
			pr.cls = cls, pr.n = n, pr.draw = g_gsDraw, pr.st = st, pr.frame = g_frame;
			for (u32 k = 0; k < n; k++)
			{
				const u32 at = i + k;
				const u16 index = (virt && qi && at >= virt_i && at < qcount) ? qi[at] : idx[at];
				const GSVertex& x = (virt && qv && index >= virt_v) ? qv[index] : v[index];
				Vertex& y = pr.v[k];
				std::memcpy(&y.s, &x.ST.S, 4);
				std::memcpy(&y.t, &x.ST.T, 4);
				std::memcpy(&y.q, &x.RGBAQ.Q, 4);
				y.rgba = x.RGBAQ.U32[0];
				y.x = x.XYZ.X, y.y = x.XYZ.Y, y.z = x.XYZ.Z;
				y.uv = x.UV;
				y.fog = static_cast<u8>(x.FOG);
			}
			pr.last = i + 2 * n > count;
			pr.reason = pr.last ? reason : 0u;
			g_gs.push_back(pr);
			++g_n.gsPrims;
		}
		Drain();
	}

	void GsScreen(u32 kind)
	{
		if (!g_on)
			return;
		Prim m;
		m.cls = kMarker, m.kind = kind, m.frame = g_frame;
		g_gs.push_back(m);
		Drain();
	}

	void GsFallback(bool on) { g_fallback = on && g_on; }

	void GsVSync()
	{
		if (!g_on)
			return;
		ListCompare(); // every list record up to this vsync is in (the port takes the whole list before the vsync)
		pcsx2gs::screen::NoteTargets(); // step 3 probe
		++g_frame;
	}

	std::string Report()
	{
		if (!g_on)
			return {};
		static constexpr const char* vnames[7] = {"xy", "z", "rgba", "st", "q", "uv", "fog"};
		std::string s;
		char line[1024];
		std::snprintf(line, sizeof(line),
			"frame check (step 2): %llu chunks, %llu bytes; primitives compared %llu, equal %llu, of ours the GS culled %llu; "
			"ours %llu in %llu draws, the GS's %llu in %llu draws; left at the end: ours %llu, the GS's %llu; screen ops in "
			"place %llu, out of place %llu; content splits %llu (merged across by ours %llu); class differs %llu; malformed %llu, "
			"out of step %llu; transfers %llu, palette loads %llu, vsyncs %llu, resets %llu\n",
			static_cast<unsigned long long>(g_n.chunks), static_cast<unsigned long long>(g_n.bytes),
			static_cast<unsigned long long>(g_n.compared), static_cast<unsigned long long>(g_n.equal),
			static_cast<unsigned long long>(g_n.culled), static_cast<unsigned long long>(g_n.ourPrims),
			static_cast<unsigned long long>(g_n.ourDraws), static_cast<unsigned long long>(g_n.gsPrims),
			static_cast<unsigned long long>(g_n.gsDraws), static_cast<unsigned long long>(g_ours.size()),
			static_cast<unsigned long long>(g_gs.size()), static_cast<unsigned long long>(g_n.screensMatched),
			static_cast<unsigned long long>(g_n.screensOut), static_cast<unsigned long long>(g_n.boundaries),
			static_cast<unsigned long long>(g_n.boundariesMerged), static_cast<unsigned long long>(g_n.cls),
			static_cast<unsigned long long>(g_n.malformed), static_cast<unsigned long long>(g_n.overflow),
			static_cast<unsigned long long>(g_n.transfers), static_cast<unsigned long long>(g_n.palettes),
			static_cast<unsigned long long>(g_n.vsyncs), static_cast<unsigned long long>(g_n.resets));
		s += line;
		std::string fields;
		for (int f = 0; f < 27; f++)
			if (g_n.field[f])
			{
				std::snprintf(line, sizeof(line), "%s%s %llu", fields.empty() ? "" : ", ", f < 20 ? kFields[f] : vnames[f - 20],
					static_cast<unsigned long long>(g_n.field[f]));
				fields += line;
			}
		std::snprintf(line, sizeof(line), "frame check realigned: ours not the GS's %llu, the GS's not ours %llu; the GS's draws of screen ops' own packets %llu (indices); our draws with a primitive the GS keeps %llu\n",
			static_cast<unsigned long long>(g_n.oursExtra), static_cast<unsigned long long>(g_n.gsExtra),
			static_cast<unsigned long long>(g_fallbackPrims), static_cast<unsigned long long>(g_n.ourDrawsKept));
		s += line;
		s += "frame check differences by field: " + (fields.empty() ? std::string("none") : fields) + "\n";
		s += g_first;
		std::snprintf(line, sizeof(line),
			"frame check, the list's GS memory (step 3): vsyncs compared %llu, equal %llu, blocks differing %llu (unknown marks %llu), "
			"no own memory %llu; transfer data %llu pieces, %llu bytes (no transfer under way %llu), moves %llu, loads %llu\n",
			static_cast<unsigned long long>(g_lm.compared), static_cast<unsigned long long>(g_lm.equal),
			static_cast<unsigned long long>(g_lm.blocks), static_cast<unsigned long long>(g_lm.unknownDiffer),
			static_cast<unsigned long long>(g_lm.notOwn), static_cast<unsigned long long>(g_lm.images),
			static_cast<unsigned long long>(g_lm.imageBytes), static_cast<unsigned long long>(g_lm.ignored),
			static_cast<unsigned long long>(g_lm.moves), static_cast<unsigned long long>(g_lm.loads));
		s += line;
		s += g_lm.first;
		for (const DisplaySet& d : g_display)
			if (d.count)
			{
				std::snprintf(line, sizeof(line), "probe (step 3): display PMODE %llx SMODE2 %llx DISPFB1 %llx DISPLAY1 %llx DISPFB2 %llx DISPLAY2 %llx BGCOLOR %llx: %llu vsyncs\n",
					static_cast<unsigned long long>(d.regs[0]), static_cast<unsigned long long>(d.regs[1]), static_cast<unsigned long long>(d.regs[2]),
					static_cast<unsigned long long>(d.regs[3]), static_cast<unsigned long long>(d.regs[4]), static_cast<unsigned long long>(d.regs[5]),
					static_cast<unsigned long long>(d.regs[6]), static_cast<unsigned long long>(d.count));
				s += line;
			}
		s += pcsx2gs::screen::TargetsReport();
		return s;
	}
}
