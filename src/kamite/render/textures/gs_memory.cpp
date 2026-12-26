// The port's own GS memory: see gs_memory.h.
#include "kamite/render/textures/gs_memory.h"

#include <algorithm>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define KAMITE_TEX_SSE2 1
#endif

namespace kamite::tex
{
	namespace
	{
		// Blocks in a page (GS User's Manual; PCSX2's GSTables.cpp has the same). T8 pages use the 32-bit arrangement,
		// T4 pages the 16-bit one.
		constexpr u8 kBlock32[4][8] = {
			{0, 1, 4, 5, 16, 17, 20, 21},
			{2, 3, 6, 7, 18, 19, 22, 23},
			{8, 9, 12, 13, 24, 25, 28, 29},
			{10, 11, 14, 15, 26, 27, 30, 31},
		};
		constexpr u8 kBlock16[8][4] = {
			{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
			{16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31},
		};
		constexpr u8 kBlock16S[8][4] = {
			{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
			{4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31},
		};

		// Texels in a block (GT3 Revisited's tables, MIT): a block is 4 columns of 16 words; the 8 / 4-bit formats
		// interleave rows inside each column and swap the two 4-word halves on alternating row pairs.
		constexpr u8 kColumnWords[2][8] = {
			{0, 1, 4, 5, 8, 9, 12, 13},
			{2, 3, 6, 7, 10, 11, 14, 15},
		};
		struct Tables
		{
			u16 col32[8][8] = {};  // word in the block
			u16 col16[8][16] = {}; // halfword in the block
			u16 col8[16][16] = {}; // byte in the block
			u16 col4[16][32] = {}; // nibble in the block
			constexpr Tables()
			{
				for (u32 y = 0; y < 8; ++y)
					for (u32 x = 0; x < 8; ++x)
						col32[y][x] = static_cast<u16>((y >> 1) * 16 + kColumnWords[y & 1][x]);
				for (u32 y = 0; y < 8; ++y)
					for (u32 x = 0; x < 16; ++x)
						col16[y][x] = static_cast<u16>(((y >> 1) * 16 + kColumnWords[y & 1][x & 7]) * 2 + ((x >> 3) & 1));
				for (u32 y = 0; y < 16; ++y)
				{
					const u32 col = y >> 2, r = y & 3;
					const u32 swap = ((r >> 1) ^ (col & 1)) ? 4 : 0;
					for (u32 x = 0; x < 16; ++x)
					{
						const u32 word = col * 16 + kColumnWords[r & 1][(x & 7) ^ swap];
						col8[y][x] = static_cast<u16>(word * 4 + ((x >> 3) & 1) * 2 + (r >> 1));
					}
					for (u32 x = 0; x < 32; ++x)
					{
						const u32 word = col * 16 + kColumnWords[r & 1][(x & 7) ^ swap];
						col4[y][x] = static_cast<u16>(word * 8 + ((x >> 3) & 3) * 2 + (r >> 1));
					}
				}
			}
		};
		constexpr Tables kTables{};

		constexpr u32 kBlockMask = kBlocks - 1;

		// Block numbers as PCSX2's GSOffset::BNHelper computes them: the page row times the buffer's width in pages
		// (bw >> 1 for the 128-texel-wide T8 / T4 pages), the page column, the block in the page, modulo the memory.
		inline u32 Block32(u32 bp, u32 bw, u32 x, u32 y)
		{
			return (bp + (y >> 5) * 32 * bw + (x >> 6) * 32 + kBlock32[(y >> 3) & 3][(x >> 3) & 7]) & kBlockMask;
		}
		inline u32 Block16(u32 bp, u32 bw, u32 x, u32 y)
		{
			return (bp + (y >> 6) * 32 * bw + (x >> 6) * 32 + kBlock16[(y >> 3) & 7][(x >> 4) & 3]) & kBlockMask;
		}
		inline u32 Block16S(u32 bp, u32 bw, u32 x, u32 y)
		{
			return (bp + (y >> 6) * 32 * bw + (x >> 6) * 32 + kBlock16S[(y >> 3) & 7][(x >> 4) & 3]) & kBlockMask;
		}
		inline u32 Block8(u32 bp, u32 bw, u32 x, u32 y)
		{
			return (bp + (y >> 6) * 32 * (bw >> 1) + (x >> 7) * 32 + kBlock32[(y >> 4) & 3][(x >> 4) & 7]) & kBlockMask;
		}
		inline u32 Block4(u32 bp, u32 bw, u32 x, u32 y)
		{
			return (bp + (y >> 7) * 32 * (bw >> 1) + (x >> 7) * 32 + kBlock16[(y >> 4) & 7][(x >> 5) & 3]) & kBlockMask;
		}

		constexpr Psm MakePsm(u8 bpp, u8 trbpp, u8 bsx, u8 bsy, u16 pal, u32 fmsk)
		{
			Psm p;
			p.known = true;
			p.bpp = bpp;
			p.trbpp = trbpp;
			p.bsx = bsx;
			p.bsy = bsy;
			p.pal = pal;
			p.fmsk = fmsk;
			return p;
		}
		struct PsmTable
		{
			Psm t[64] = {};
			constexpr PsmTable()
			{
				t[PSM_CT32] = MakePsm(32, 32, 8, 8, 0, 0xFFFFFFFFu);
				t[PSM_CT24] = MakePsm(32, 24, 8, 8, 0, 0x00FFFFFFu);
				t[PSM_CT16] = MakePsm(16, 16, 16, 8, 0, 0x80F8F8F8u);
				t[PSM_CT16S] = MakePsm(16, 16, 16, 8, 0, 0x80F8F8F8u);
				t[PSM_T8] = MakePsm(8, 8, 16, 16, 256, 0xFFFFFFFFu);
				t[PSM_T4] = MakePsm(4, 4, 32, 16, 16, 0xFFFFFFFFu);
				t[PSM_T8H] = MakePsm(32, 8, 8, 8, 256, 0xFF000000u);
				t[PSM_T4HL] = MakePsm(32, 4, 8, 8, 16, 0x0F000000u);
				t[PSM_T4HH] = MakePsm(32, 4, 8, 8, 16, 0xF0000000u);
			}
		};
		constexpr PsmTable kPsm{};

		inline u32 Load32(const u8* p)
		{
			u32 v;
			std::memcpy(&v, p, 4);
			return v;
		}
		inline void Store32(u8* p, u32 v) { std::memcpy(p, &v, 4); }
		inline u16 Load16(const u8* p)
		{
			u16 v;
			std::memcpy(&v, p, 2);
			return v;
		}
		inline void Store16(u8* p, u16 v) { std::memcpy(p, &v, 2); }

		// the block's new bytes into out (all 256 of them)
		void PlainBlock(u32 psm, u8* out, const u8* src, std::size_t stride)
		{
			u8* blk = out;
			if (psm == PSM_T8)
			{
				for (int r = 0; r < 16; ++r)
				{
					const u8* row = src + static_cast<std::size_t>(r) * stride;
					const u16* t = kTables.col8[r];
					for (int x = 0; x < 16; ++x)
						blk[t[x]] = row[x];
				}
			}
			else if (psm == PSM_CT32)
			{
				for (int r = 0; r < 8; ++r)
				{
					const u8* row = src + static_cast<std::size_t>(r) * stride;
					const u16* t = kTables.col32[r];
					for (int x = 0; x < 8; ++x)
						std::memcpy(blk + t[x] * 4, row + x * 4, 4);
				}
			}
			else if (psm == PSM_T4) // the whole block is rewritten, so its bytes are built from nothing
			{
				std::memset(out, 0, 256);
				for (int r = 0; r < 16; ++r)
				{
					const u8* row = src + static_cast<std::size_t>(r) * stride;
					const u16* t = kTables.col4[r];
					for (int x = 0; x < 32; ++x)
					{
						const u32 v = (row[x >> 1] >> ((x & 1) << 2)) & 0x0Fu;
						const u32 nib = t[x];
						out[nib >> 1] = static_cast<u8>(out[nib >> 1] | (v << ((nib & 1) << 2)));
					}
				}
			}
		}

#ifdef KAMITE_TEX_SSE2
		// The same blocks 16 bytes at a time. A block is 4 columns of 64 bytes; column c's 16 words take one set of words
		// at 0, 1, 4, 5, 8, 9, 12, 13 and the other at the rest (kColumnWords), two sets interleaved 8 bytes at a time.
		// CT32: column c is rows 2c (first set) and 2c + 1. T8 / T4: column c is rows 4c .. 4c + 3, the first set from
		// rows 4c and 4c + 2, the second from 4c + 1 and 4c + 3; word k of a set holds texel k of each 8 of its two rows
		// (after kTables' 4-texel swap: the second row's in even columns, the first row's in odd ones), the first row's
		// in the low half of each pair (bytes 0 and 2 for T8, the low nibbles for T4).
		inline __m128i Ld(const u8* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
		inline void St(u8* p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
		// a column's 64 bytes, and into diff what differs from the bytes there before
		inline void Column(u8* d, __m128i e03, __m128i e47, __m128i o03, __m128i o47, __m128i& diff)
		{
			const __m128i v0 = _mm_unpacklo_epi64(e03, o03), v1 = _mm_unpackhi_epi64(e03, o03);
			const __m128i v2 = _mm_unpacklo_epi64(e47, o47), v3 = _mm_unpackhi_epi64(e47, o47);
			diff = _mm_or_si128(diff, _mm_or_si128(_mm_or_si128(_mm_xor_si128(v0, Ld(d)), _mm_xor_si128(v1, Ld(d + 16))),
										  _mm_or_si128(_mm_xor_si128(v2, Ld(d + 32)), _mm_xor_si128(v3, Ld(d + 48)))));
			St(d, v0);
			St(d + 16, v1);
			St(d + 32, v2);
			St(d + 48, v3);
		}
		inline __m128i Swap4(__m128i v) { return _mm_shuffle_epi32(v, _MM_SHUFFLE(2, 3, 0, 1)); }

		bool SimdBlock(u32 psm, u8* blk, const u8* src, std::size_t stride)
		{
			__m128i diff = _mm_setzero_si128();
			if (psm == PSM_CT32)
			{
				for (int c = 0; c < 4; ++c)
				{
					const u8* e = src + static_cast<std::size_t>(2 * c) * stride;
					const u8* o = e + stride;
					Column(blk + c * 64, Ld(e), Ld(e + 16), Ld(o), Ld(o + 16), diff);
				}
			}
			else if (psm == PSM_T8)
			{
				for (int c = 0; c < 4; ++c)
				{
					__m128i w[2][2];
					for (int q = 0; q < 2; ++q)
					{
						__m128i a = Ld(src + static_cast<std::size_t>(4 * c + q) * stride);
						__m128i b = Ld(src + static_cast<std::size_t>(4 * c + q + 2) * stride);
						if (c & 1)
							a = Swap4(a);
						else
							b = Swap4(b);
						const __m128i lo = _mm_unpacklo_epi8(a, b), hi = _mm_unpackhi_epi8(a, b);
						w[q][0] = _mm_unpacklo_epi16(lo, hi);
						w[q][1] = _mm_unpackhi_epi16(lo, hi);
					}
					Column(blk + c * 64, w[0][0], w[0][1], w[1][0], w[1][1], diff);
				}
			}
			else if (psm == PSM_T4)
			{
				const __m128i m = _mm_set1_epi8(0x0F);
				for (int c = 0; c < 4; ++c)
				{
					__m128i w[2][2];
					for (int q = 0; q < 2; ++q)
					{
						// both rows' 32 texels a byte each (texel i: byte i / 2, the low nibble first)
						const __m128i pa = Ld(src + static_cast<std::size_t>(4 * c + q) * stride);
						const __m128i pb = Ld(src + static_cast<std::size_t>(4 * c + q + 2) * stride);
						const __m128i la = _mm_and_si128(pa, m), ha = _mm_and_si128(_mm_srli_epi16(pa, 4), m);
						const __m128i lb = _mm_and_si128(pb, m), hb = _mm_and_si128(_mm_srli_epi16(pb, 4), m);
						__m128i a0 = _mm_unpacklo_epi8(la, ha), a1 = _mm_unpackhi_epi8(la, ha);
						__m128i b0 = _mm_unpacklo_epi8(lb, hb), b1 = _mm_unpackhi_epi8(lb, hb);
						if (c & 1)
						{
							a0 = Swap4(a0);
							a1 = Swap4(a1);
						}
						else
						{
							b0 = Swap4(b0);
							b1 = Swap4(b1);
						}
						// texel j of the two rows as one byte: the first row's in the low nibble
						const __m128i c0 = _mm_or_si128(a0, _mm_slli_epi16(b0, 4));
						const __m128i c1 = _mm_or_si128(a1, _mm_slli_epi16(b1, 4));
						// word k: bytes k, 8 + k, 16 + k, 24 + k of those
						const __m128i x0 = _mm_unpacklo_epi8(c0, _mm_srli_si128(c0, 8));
						const __m128i x1 = _mm_unpacklo_epi8(c1, _mm_srli_si128(c1, 8));
						w[q][0] = _mm_unpacklo_epi16(x0, x1);
						w[q][1] = _mm_unpackhi_epi16(x0, x1);
					}
					Column(blk + c * 64, w[0][0], w[0][1], w[1][0], w[1][1], diff);
				}
			}
			return _mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) != 0xFFFF;
		}
#endif
	} // namespace

	bool WriteBlock(u32 psm, u8* blk, const u8* src, std::size_t stride, bool simd)
	{
#ifdef KAMITE_TEX_SSE2
		if (simd)
			return SimdBlock(psm, blk, src, stride);
#else
		(void)simd;
#endif
		u8 out[256];
		PlainBlock(psm, out, src, stride);
		const bool changed = std::memcmp(out, blk, 256) != 0;
		std::memcpy(blk, out, 256);
		return changed;
	}

	const Psm& PsmOf(u32 psm) { return kPsm.t[psm & 63]; }

	u32 Addr32(u32 bp, u32 bw, u32 x, u32 y) { return (Block32(bp, bw, x, y) << 6) + kTables.col32[y & 7][x & 7]; }
	u32 Addr16(u32 bp, u32 bw, u32 x, u32 y) { return (Block16(bp, bw, x, y) << 7) + kTables.col16[y & 7][x & 15]; }
	u32 Addr16S(u32 bp, u32 bw, u32 x, u32 y) { return (Block16S(bp, bw, x, y) << 7) + kTables.col16[y & 7][x & 15]; }
	u32 Addr8(u32 bp, u32 bw, u32 x, u32 y) { return (Block8(bp, bw, x, y) << 8) + kTables.col8[y & 15][x & 15]; }
	u32 Addr4(u32 bp, u32 bw, u32 x, u32 y) { return (Block4(bp, bw, x, y) << 9) + kTables.col4[y & 15][x & 31]; }

	u32 BlockOf(u32 bp, u32 bw, u32 psm, u32 x, u32 y)
	{
		switch (psm)
		{
			case PSM_CT32:
			case PSM_CT24:
			case PSM_T8H:
			case PSM_T4HL:
			case PSM_T4HH:
				return Block32(bp, bw, x, y);
			case PSM_CT16:
				return Block16(bp, bw, x, y);
			case PSM_CT16S:
				return Block16S(bp, bw, x, y);
			case PSM_T8:
				return Block8(bp, bw, x, y);
			case PSM_T4:
				return Block4(bp, bw, x, y);
			default:
				return kBlocks;
		}
	}

	namespace
	{
		template <u32 (*BlockFn)(u32, u32, u32, u32)>
		u32 ScanBlocks(const u32* stamp, const u8* unknown_flags, u32 bp, u32 bw, int bsx, int bsy, int l, int t, int r, int b, bool& unknown)
		{
			u32 newest = 0;
			u8 any = 0;
			for (int y = t & ~(bsy - 1); y < b; y += bsy)
				for (int x = l & ~(bsx - 1); x < r; x += bsx)
				{
					const u32 blk = BlockFn(bp, bw, static_cast<u32>(x), static_cast<u32>(y));
					newest = std::max(newest, stamp[blk]);
					any |= unknown_flags[blk];
				}
			unknown = any != 0;
			return newest;
		}

		template <u32 (*BlockFn)(u32, u32, u32, u32)>
		std::size_t GatherBlocks(const u8* vm, u32 bp, u32 bw, int bsx, int bsy, int l, int t, int r, int b, u8* out)
		{
			u8* o = out;
			for (int y = t & ~(bsy - 1); y < b; y += bsy)
				for (int x = l & ~(bsx - 1); x < r; x += bsx)
				{
					std::memcpy(o, vm + static_cast<std::size_t>(BlockFn(bp, bw, static_cast<u32>(x), static_cast<u32>(y))) * 256, 256);
					o += 256;
				}
			return static_cast<std::size_t>(o - out);
		}
	} // namespace

	std::size_t Memory::Gather(u32 psm, u32 bp, u32 bw, int l, int t, int r, int b, u8* out) const
	{
		const Psm& p = PsmOf(psm);
		const u8* vm = m_vm.get();
		switch (psm)
		{
			case PSM_CT32:
			case PSM_CT24:
			case PSM_T8H:
			case PSM_T4HL:
			case PSM_T4HH:
				return GatherBlocks<Block32>(vm, bp, bw, p.bsx, p.bsy, l, t, r, b, out);
			case PSM_CT16:
				return GatherBlocks<Block16>(vm, bp, bw, p.bsx, p.bsy, l, t, r, b, out);
			case PSM_CT16S:
				return GatherBlocks<Block16S>(vm, bp, bw, p.bsx, p.bsy, l, t, r, b, out);
			case PSM_T8:
				return GatherBlocks<Block8>(vm, bp, bw, p.bsx, p.bsy, l, t, r, b, out);
			case PSM_T4:
				return GatherBlocks<Block4>(vm, bp, bw, p.bsx, p.bsy, l, t, r, b, out);
			default:
				return 0;
		}
	}

	u32 Memory::Scan(u32 psm, u32 bp, u32 bw, int l, int t, int r, int b, bool& unknown) const
	{
		const Psm& p = PsmOf(psm);
		const u32* st = m_stamp.get();
		const u8* un = m_unknown.get();
		switch (psm)
		{
			case PSM_CT32:
			case PSM_CT24:
			case PSM_T8H:
			case PSM_T4HL:
			case PSM_T4HH:
				return ScanBlocks<Block32>(st, un, bp, bw, p.bsx, p.bsy, l, t, r, b, unknown);
			case PSM_CT16:
				return ScanBlocks<Block16>(st, un, bp, bw, p.bsx, p.bsy, l, t, r, b, unknown);
			case PSM_CT16S:
				return ScanBlocks<Block16S>(st, un, bp, bw, p.bsx, p.bsy, l, t, r, b, unknown);
			case PSM_T8:
				return ScanBlocks<Block8>(st, un, bp, bw, p.bsx, p.bsy, l, t, r, b, unknown);
			case PSM_T4:
				return ScanBlocks<Block4>(st, un, bp, bw, p.bsx, p.bsy, l, t, r, b, unknown);
			default:
				unknown = true;
				return 0;
		}
	}

	Memory::Memory()
		: m_vm(new u8[kBytes]())
		, m_stamp(new u32[kBlocks]())
		, m_unknown(new u8[kBlocks]())
	{
	}

	void Memory::WriteZ16S(u32 bp, u32 bw, u32 x, u32 y, u16 v)
	{
		Store16(m_vm.get() + (static_cast<std::size_t>(Addr16S(bp, bw, x, y) ^ (0x18u << 7)) << 1), v);
	}

	void Memory::WriteCT32(u32 bp, u32 bw, u32 x, u32 y, u32 v)
	{
		Store32(m_vm.get() + (static_cast<std::size_t>(Addr32(bp, bw, x, y)) << 2), v);
	}

	void Memory::WriteTexel(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 v)
	{
		u8* vm = m_vm.get();
		u32 blk;  // the block the texel is in (its address over the texels a block holds)
		bool changed;
		switch (psm)
		{
			case PSM_CT32:
			case PSM_CT24:
			case PSM_T8H:
			case PSM_T4HL:
			case PSM_T4HH:
			{
				const u32 a = Addr32(bp, bw, x, y);
				blk = a >> 6;
				const u32 keep = psm == PSM_CT32 ? 0u : psm == PSM_CT24 ? 0xFF000000u : psm == PSM_T8H ? 0x00FFFFFFu : psm == PSM_T4HL ? 0xF0FFFFFFu : 0x0FFFFFFFu;
				const u32 put = psm == PSM_CT32 ? v : psm == PSM_CT24 ? (v & 0x00FFFFFFu) : psm == PSM_T8H ? (v << 24) : psm == PSM_T4HL ? ((v & 0x0Fu) << 24) : ((v & 0x0Fu) << 28);
				u8* p = vm + (static_cast<std::size_t>(a) << 2);
				const u32 old = Load32(p), now = (old & keep) | put;
				changed = now != old;
				Store32(p, now);
				break;
			}
			case PSM_CT16:
			case PSM_CT16S:
			{
				const u32 a = psm == PSM_CT16 ? Addr16(bp, bw, x, y) : Addr16S(bp, bw, x, y);
				blk = a >> 7;
				u8* p = vm + (static_cast<std::size_t>(a) << 1);
				changed = Load16(p) != static_cast<u16>(v);
				Store16(p, static_cast<u16>(v));
				break;
			}
			case PSM_T8:
			{
				const u32 a = Addr8(bp, bw, x, y);
				blk = a >> 8;
				changed = vm[a] != static_cast<u8>(v);
				vm[a] = static_cast<u8>(v);
				break;
			}
			case PSM_T4:
			{
				const u32 a = Addr4(bp, bw, x, y);
				blk = a >> 9;
				const u32 shift = (a & 1) << 2;
				u8& b = vm[a >> 1];
				const u8 now = static_cast<u8>((b & (0xF0u >> shift)) | ((v & 0x0Fu) << shift));
				changed = now != b;
				b = now;
				break;
			}
			default:
				return;
		}
		Wrote(blk, changed);
	}

	u32 Memory::Texel(u32 psm, u32 bp, u32 bw, u32 x, u32 y) const
	{
		const u8* vm = m_vm.get();
		switch (psm)
		{
			case PSM_CT32:
				return Load32(vm + (static_cast<std::size_t>(Addr32(bp, bw, x, y)) << 2));
			case PSM_CT24:
				return Load32(vm + (static_cast<std::size_t>(Addr32(bp, bw, x, y)) << 2)) & 0x00FFFFFFu;
			case PSM_CT16:
				return Load16(vm + (static_cast<std::size_t>(Addr16(bp, bw, x, y)) << 1));
			case PSM_CT16S:
				return Load16(vm + (static_cast<std::size_t>(Addr16S(bp, bw, x, y)) << 1));
			case PSM_T8:
				return vm[Addr8(bp, bw, x, y)];
			case PSM_T4:
			{
				const u32 a = Addr4(bp, bw, x, y);
				return (vm[a >> 1] >> ((a & 1) << 2)) & 0x0Fu;
			}
			case PSM_T8H:
				return Load32(vm + (static_cast<std::size_t>(Addr32(bp, bw, x, y)) << 2)) >> 24;
			case PSM_T4HL:
				return (Load32(vm + (static_cast<std::size_t>(Addr32(bp, bw, x, y)) << 2)) >> 24) & 0x0Fu;
			case PSM_T4HH:
				return Load32(vm + (static_cast<std::size_t>(Addr32(bp, bw, x, y)) << 2)) >> 28;
			default:
				return 0;
		}
	}

	void Memory::Picture32(u32 bp, u32 w, u32 h, u32* out) const
	{
		// x, y < 16 at width 1: the first page's blocks kBlock32[y / 8][x / 8], bp + 0 .. 3
		const u8* vm = m_vm.get();
		const u8* blk[2][2];
		for (u32 by = 0; by < 2; ++by)
			for (u32 bx = 0; bx < 2; ++bx)
				blk[by][bx] = vm + static_cast<std::size_t>(Block32(bp, 1, bx * 8, by * 8)) * 256;
		for (u32 y = 0; y < h; ++y)
			for (u32 x = 0; x < w; ++x)
				*out++ = Load32(blk[y >> 3][x >> 3] + kTables.col32[y & 7][x & 7] * 4u);
	}

	void Memory::Touch(u32 psm, u32 bp, u32 bw, int x0, int y0, int x1, int y1, bool unknown)
	{
		// Every block of [x0, x1] x [y0, y1] (inclusive). A format not laid out here (Z) marks every block of the pages
		// the rectangle reaches unknown (32 blocks from each page's start, offset as bp is).
		const Psm& p = PsmOf(psm);
		++m_clock;
		if (!p.known)
		{
			const u32 ph = (psm == 0x32 || psm == 0x3A) ? 6 : 5; // 16-bit pages are 64 x 64, the others 64 x 32
			const u32 pages_x = (static_cast<u32>(x1) >> 6) - (static_cast<u32>(x0) >> 6) + 1;
			const u32 pages_y = (static_cast<u32>(y1) >> ph) - (static_cast<u32>(y0) >> ph) + 1;
			for (u32 py = 0; py < pages_y; ++py)
				for (u32 px = 0; px < pages_x; ++px)
				{
					const u32 page = bp / 32 + ((static_cast<u32>(y0) >> ph) + py) * bw + (static_cast<u32>(x0) >> 6) + px;
					for (u32 b = 0; b < 32; ++b)
					{
						const u32 blk = (page * 32 + (bp & 31) + b) & kBlockMask;
						m_stamp[blk] = m_clock;
						m_unknown[blk] = 1;
					}
				}
			return;
		}
		const int bx0 = x0 & ~(p.bsx - 1), by0 = y0 & ~(p.bsy - 1);
		for (int y = by0; y <= y1; y += p.bsy)
			for (int x = bx0; x <= x1; x += p.bsx)
			{
				const u32 blk = BlockOf(bp, bw, psm, static_cast<u32>(x), static_cast<u32>(y));
				m_stamp[blk] = m_clock;
				m_unknown[blk] = unknown ? 1 : 0;
			}
	}

	void Memory::WriteImage(u32 psm, int& tx, int& ty, const u8* src, int len, u32 dbp, u32 dbw, int dsax, int dsay, int rrw, int rrh)
	{
		if (len <= 0 || rrw <= 0)
			return;
		const Psm& p = PsmOf(psm);
		++m_counts.writes;
		m_counts.bytes += static_cast<u64>(len);
		if (psm == PSM_T4 && (rrw & 1))
		{
			// PCSX2's odd-width T4 path (GSLocalMemoryFunctions::WriteImage): rows from DSAY + ty, and its stop point
			++m_counts.odd_t4;
			const int t = dsay + ty;
			Touch(PSM_T4, dbp, dbw, dsax, std::min(ty, t), dsax + rrw, std::max(ty, t) + rrh + 1, true);
			const long long n = static_cast<long long>(len) * 2 - 1;
			if (n < static_cast<long long>(rrw) * rrh)
			{
				tx = dsax + static_cast<int>(n % rrw) - dsax;
				ty = t + static_cast<int>(n / rrw) - dsay;
			}
			return;
		}
		const int y_first = ty;
		// A 4-bit transfer from an odd x: PCSX2's block path starts its rows half a byte off (its texel path does not), so
		// what it writes is not the texels; walked as the GS would, nothing written, its blocks marked unknown.
		const bool odd4 = p.known && p.trbpp == 4 && (dsax & 1) != 0;
		if (!p.known || odd4)
			++m_counts.unknown_writes; // walked as the GS would (tx / ty), nothing written: its blocks are marked unknown
		const bool write = p.known && !odd4;
		if (write)
			++m_clock; // the stamp of every block this write changes

		// pixels this call carries, as PCSX2's readWriteHelper counts them (T4 and its high-bit kin: two a byte)
		int pixels;
		int xinc = 1;
		switch (p.trbpp)
		{
			case 32: pixels = len / 4; break;
			case 24: pixels = len / 3; break;
			case 16: pixels = len / 2; break;
			case 8: pixels = len; break;
			case 4:
				pixels = len * 2;
				xinc = 2;
				break;
			default: // a Z format (or an invalid value), walked as PCSX2's WriteImageX walks it
				pixels = (psm == 0x31) ? len / 3 : (psm == 0x32 || psm == 0x3A) ? len / 2 : len / 4;
				break;
		}

		const int ex = dsax + rrw;
		int y = ty;
		int rem_x = ex - tx;
		int x0 = tx;
		const u8* s = src;
		// The source's position for a texel of a whole band (the fast path): texel i of the band's rows from s.
		auto src_byte = [&](int i) -> const u8* { return s + ((static_cast<std::size_t>(i) * p.trbpp) >> 3); };

		while (pixels > 0)
		{
			// whole blocks: a row start on a block row, at least a block's rows left, a plain format with whole-byte rows
			if (write && rem_x == rrw && (y & (p.bsy - 1)) == 0 && pixels >= rrw * p.bsy &&
				(psm == PSM_T8 || psm == PSM_CT32 || (psm == PSM_T4 && (rrw & 1) == 0)))
			{
				u8* vm = m_vm.get();
				const int bx_first = (dsax + p.bsx - 1) & ~(p.bsx - 1);
				const int bx_end = ex & ~(p.bsx - 1);
				for (int r = 0; r < p.bsy; ++r)
				{
					// texels outside whole blocks: one at a time
					for (int x = dsax; x < ex; ++x)
					{
						if (x >= bx_first && x < bx_end)
						{
							x = bx_end - 1;
							continue;
						}
						const int i = r * rrw + (x - dsax);
						u32 v;
						if (psm == PSM_T4)
							v = (*src_byte(i) >> ((i & 1) << 2)) & 0x0Fu;
						else if (psm == PSM_T8)
							v = *src_byte(i);
						else
							v = Load32(src_byte(i));
						WriteTexel(psm, dbp, dbw, static_cast<u32>(x), static_cast<u32>(y + r), v);
						++m_counts.slow_texels;
					}
				}
				// a block's rows in the band, from s (T4: dsax and rrw are even here, so every row starts on a byte)
				const std::size_t stride = (static_cast<std::size_t>(rrw) * p.trbpp) >> 3;
				for (int bx = bx_first; bx < bx_end; bx += p.bsx)
				{
					const u32 blk = BlockOf(dbp, dbw, psm, static_cast<u32>(bx), static_cast<u32>(y));
					Wrote(blk, WriteBlock(psm, vm + static_cast<std::size_t>(blk) * 256, src_byte(bx - dsax), stride));
					++m_counts.fast_blocks;
				}
				const int band = rrw * p.bsy;
				s = src_byte(band);
				pixels -= band;
				y += p.bsy;
				continue;
			}

			// one row (or what is left of it), texel by texel: PCSX2's readWriteHelper
			const int stop = std::min(rem_x, pixels);
			pixels -= stop;
			rem_x -= stop;
			for (int x = 0; write && x < stop; x += xinc)
			{
				const u32 px = static_cast<u32>(x0 + x), py = static_cast<u32>(y);
				switch (p.trbpp)
				{
					case 32:
						WriteTexel(psm, dbp, dbw, px, py, Load32(s));
						s += 4;
						break;
					case 24:
						WriteTexel(psm, dbp, dbw, px, py, static_cast<u32>(s[0]) | (static_cast<u32>(s[1]) << 8) | (static_cast<u32>(s[2]) << 16));
						s += 3;
						break;
					case 16:
						WriteTexel(psm, dbp, dbw, px, py, Load16(s));
						s += 2;
						break;
					case 8:
						WriteTexel(psm, dbp, dbw, px, py, *s);
						s += 1;
						break;
					default:
						WriteTexel(psm, dbp, dbw, px, py, *s & 0x0Fu);
						WriteTexel(psm, dbp, dbw, px + 1, py, *s >> 4);
						s += 1;
						break;
				}
				m_counts.slow_texels += static_cast<u64>(xinc);
			}
			if (rem_x == 0)
			{
				y++;
				rem_x = rrw;
				x0 = dsax;
			}
			else
				x0 += stop;
		}

		// the blocks reached: every row from the first to the last one written (the T4 pair past a row's end included)
		const int y_last = (rem_x == rrw) ? y - 1 : y;
		if (y_last >= y_first)
		{
			// A transfer wider than its buffer: PCSX2's block path and its texel path place the part past the width
			// differently (tools/textures/tex_check.cpp found it), so the pages it may reach are unknown here; so are a
			// 4-bit transfer's from an odd x (above). Inside the first page column the two agree whatever the width, in
			// every format (33,411 random transfers, Dec 9; tex_check's uploads include such): the game's palettes, 16 x 16
			// CT32 at DBW 0, are written and stay known.
			const bool small = p.bpp == 8 || p.bpp == 4;
			const int width = std::max(small ? static_cast<int>(dbw >> 1) * 128 : static_cast<int>(dbw) * 64, small ? 128 : 64);
			if (p.known && (ex > width || odd4))
			{
				++(odd4 ? m_counts.odd_t4 : m_counts.wide);
				const u32 ph = (p.bpp == 32) ? 5 : (p.bpp == 4) ? 7 : 6; // page heights: 32, 64 (16 / 8-bit), 128
				const u32 bwp = small ? (dbw >> 1) : dbw;
				const u32 first = (dbp >> 5) + (static_cast<u32>(y_first) >> ph) * bwp;
				const u32 last = (dbp >> 5) + ((static_cast<u32>(y_last) >> ph) + 1) * bwp + 32; // + the most x can spill
				++m_clock;
				for (u32 pg = first; pg <= last; ++pg)
					for (u32 b = 0; b < 32; ++b)
					{
						const u32 blk = (pg * 32 + (dbp & 31) + b) & kBlockMask;
						m_stamp[blk] = m_clock;
						m_unknown[blk] = 1;
					}
			}
			else if (!p.known)
				Touch(psm, dbp, dbw, dsax, y_first, ex, y_last); // its pages: unknown
			// (the blocks a known format wrote are stamped as they are written, where their bytes changed)
		}
		tx = ex - rem_x;
		ty = y;
	}

	void Memory::Move(u32 /*sbp*/, u32 /*sbw*/, u32 /*spsm*/, int /*sx*/, int /*sy*/, u32 dbp, u32 dbw, u32 dpsm, int dx, int dy,
		int w, int h, bool /*dirx*/, bool /*diry*/)
	{
		// Not copied (no case has one: swap-plan.md's census): the destination's pages are marked unknown, so a texture
		// reading them is left to the GS's cache (counted) until the next load.
		++m_counts.moves;
		if (w <= 0 || h <= 0)
			return;
		Touch(0x3F /*no layout here*/, dbp, dbw, dx, dy, dx + w - 1, dy + h - 1);
		(void)dpsm;
	}

	void Memory::Load(const u8* data, std::size_t size)
	{
		++m_counts.loads;
		std::memcpy(m_vm.get(), data, std::min<std::size_t>(size, kBytes));
		if (size < kBytes)
			std::memset(m_vm.get() + size, 0, kBytes - size);
		++m_clock;
		for (u32 b = 0; b < kBlocks; ++b)
		{
			m_stamp[b] = m_clock;
			m_unknown[b] = 0;
		}
	}
} // namespace kamite::tex
