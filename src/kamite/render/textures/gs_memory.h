// The port's own GS memory (the tech deck's claude/swap-plan.md step 1, "Textures of our own"): the 4 MB the game uploads
// its textures and palettes into, kept in the GS's own layout, so textures can be named (PCSX2's pack names: XXH3 over
// these bytes), decoded and cached without PCSX2's GS. Fed with the same writes the GS got, in the same order (the
// frame list's transfers).
//
// The layout (blocks in pages, columns in blocks) follows GT3 Revisited's src/formats/gs_memory.cpp (MIT,
// github.com/matt-pulsipher/GT3-revisited), extended with the formats it leaves out (CT16S, the high-bit formats); a
// transfer is written as the GS writes it: row by row from where the last part ended, whole blocks at a time where it
// can. Checked byte for byte against PCSX2's memory (render.txt "own textures"; offline: tools/textures).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace kamite::tex
{
	using u8 = std::uint8_t;
	using u16 = std::uint16_t;
	using u32 = std::uint32_t;
	using u64 = std::uint64_t;

	enum : u32
	{
		PSM_CT32 = 0x00,
		PSM_CT24 = 0x01,
		PSM_CT16 = 0x02,
		PSM_CT16S = 0x0A,
		PSM_T8 = 0x13,
		PSM_T4 = 0x14,
		PSM_T8H = 0x1B,
		PSM_T4HL = 0x24,
		PSM_T4HH = 0x2C,
	};

	// What the code needs of a pixel storage format. known false: a format this memory does not lay out (the Z formats,
	// invalid values); writes in it are counted, and the blocks they touch are marked unknown.
	struct Psm
	{
		bool known = false;
		u8 bpp = 0;      // bits a texel occupies in memory (32 for CT24 and the high-bit formats)
		u8 trbpp = 0;    // bits a texel takes in a transfer
		u8 bsx = 0, bsy = 0; // block size in texels
		u16 pal = 0;     // palette entries (0: no palette)
		u32 fmsk = 0;    // the bits of a 32-bit word the format owns (PCSX2's fmsk)
	};
	const Psm& PsmOf(u32 psm);

	constexpr u32 kBytes = 4u << 20;
	constexpr u32 kBlocks = kBytes / 256;

	// Where texel (x, y) of a buffer at bp (in blocks) and bw (in 64-texel units) lives: in words (CT32), halfwords
	// (CT16 / CT16S), bytes (T8) or nibbles (T4) of the whole memory; the high-bit formats use the CT32 word.
	u32 Addr32(u32 bp, u32 bw, u32 x, u32 y);
	u32 Addr16(u32 bp, u32 bw, u32 x, u32 y);
	u32 Addr16S(u32 bp, u32 bw, u32 x, u32 y);
	u32 Addr8(u32 bp, u32 bw, u32 x, u32 y);
	u32 Addr4(u32 bp, u32 bw, u32 x, u32 y);
	// The block (0 .. kBlocks - 1) holding texel (x, y) of a buffer in format psm; kBlocks for an unknown format.
	u32 BlockOf(u32 bp, u32 bw, u32 psm, u32 x, u32 y);

	// One whole block (CT32 8 x 8, T8 16 x 16 or T4 32 x 16 texels) from rows of a transfer `stride` bytes apart, into blk
	// (256 bytes, the block's own layout). simd false: the plain table walk (what platforms without SSE2 run; the offline
	// check holds the two against each other). Other formats: nothing.
	// Returns whether the block's bytes changed.
	bool WriteBlock(u32 psm, u8* blk, const u8* src, std::size_t stride, bool simd = true);

	class Memory
	{
	public:
		Memory();

		// The next `len` bytes of a host -> local transfer (BITBLTBUF dbp / dbw, the destination format psm, TRXPOS.DSAX /
		// DSAY, TRXREG.RRW / RRH), as the GS writes them: from (tx, ty), row by row inside [dsax, dsax + rrw); tx / ty
		// move on (PCSX2's GSLocalMemory::WriteImage / WriteImageX). Two kinds of 4-bit transfer are not written, as PCSX2
		// writes them elsewhere or otherwise than the hardware (tools/textures/tex_check.cpp): an odd width (its own path
		// adds DSAY twice; tx / ty move as PCSX2 moves them) and an odd x (its block path is half a byte off); what they
		// may reach is marked unknown, as is a transfer wider than its buffer (written, but PCSX2's two paths differ).
		void WriteImage(u32 psm, int& tx, int& ty, const u8* src, int len, u32 dbp, u32 dbw, int dsax, int dsay, int rrw, int rrh);
		// A local -> local transfer (TRXDIR 2), as PCSX2's GSState::Move.
		void Move(u32 sbp, u32 sbw, u32 spsm, int sx, int sy, u32 dbp, u32 dbw, u32 dpsm, int dx, int dy, int w, int h,
			bool dirx, bool diry);
		// The whole memory replaced (a save state's load).
		void Load(const u8* data, std::size_t size);

		// A texel's raw value: the palette index (T8 / T4 / the high-bit formats), else the colour word / halfword.
		u32 Texel(u32 psm, u32 bp, u32 bw, u32 x, u32 y) const;
		// The w x h CT32 picture at bp (buffer width 1; w, h <= 16: a palette), row by row: Texel(PSM_CT32, bp, 1, x, y)
		// for every texel, the blocks found once.
		void Picture32(u32 bp, u32 w, u32 h, u32* out) const;
		const u8* Data() const { return m_vm.get(); }
		// A pixel of one of the game's buffers as a save state's memory holds it: the picture CT32, the depth Z16S (the 16S layout
		// with the block address ^ 0x18). No stamp: no texture is read there.
		void WriteCT32(u32 bp, u32 bw, u32 x, u32 y, u32 v);
		void WriteZ16S(u32 bp, u32 bw, u32 x, u32 y, u16 v);
		const u8* Block(u32 b) const { return m_vm.get() + static_cast<std::size_t>(b & (kBlocks - 1)) * 256; }
		// A stamp per block, raised by every write that changes its bytes (a cached texture is stale once any block it
		// reads moved; the same bytes sent again leave it, so the names stay).
		u32 Stamp(u32 b) const { return m_stamp[b & (kBlocks - 1)]; }
		// Blocks written in a format this memory does not lay out (their contents unknown until the next load).
		bool Unknown(u32 b) const { return m_unknown[b & (kBlocks - 1)] != 0; }
		// The blocks of [l, r) x [t, b) of a buffer in format psm (a known one): the newest stamp among them, and
		// whether any is unknown (one pass, the format's block arrangement chosen once).
		u32 Scan(u32 psm, u32 bp, u32 bw, int l, int t, int r, int b, bool& unknown) const;
		// The same blocks' bytes, one after another (rows of blocks top down, each left to right) into out (256 bytes a
		// block); returns the bytes written.
		std::size_t Gather(u32 psm, u32 bp, u32 bw, int l, int t, int r, int b, u8* out) const;

		struct Counts
		{
			u64 writes = 0, bytes = 0, fast_blocks = 0, slow_texels = 0, unknown_writes = 0, odd_t4 = 0, wide = 0, moves = 0, loads = 0;
		};
		const Counts& counts() const { return m_counts; }

	private:
		// stamps the blocks of a rectangle (inclusive); unknown: marks them unknown too (a format without a layout here: its pages)
		void Touch(u32 psm, u32 bp, u32 bw, int x0, int y0, int x1, int y1, bool unknown = false);
		void WriteTexel(u32 psm, u32 bp, u32 bw, u32 x, u32 y, u32 v);
		// a block a known format wrote to: its stamp moves if its bytes changed (or were unknown); it is known from now on
		void Wrote(u32 blk, bool changed)
		{
			blk &= kBlocks - 1;
			if (changed || m_unknown[blk])
				m_stamp[blk] = m_clock;
			m_unknown[blk] = 0;
		}
		std::unique_ptr<u8[]> m_vm;
		std::unique_ptr<u32[]> m_stamp;
		std::unique_ptr<u8[]> m_unknown;
		u32 m_clock = 0;
		Counts m_counts;
	};
} // namespace kamite::tex
