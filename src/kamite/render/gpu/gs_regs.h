// The GS registers a draw of the frame list carries (runtime/gs/gs_frame_list.h State), read field by field: the new
// renderer's view of them (the swap's step 3, the tech deck's claude/swap-plan.md "Step 3 part 2"). The fields and their
// meaning are the GS's own (the PS2's GS manual; PCSX2's GSRegs.h names them the same way).
#pragma once

#include <cstdint>

namespace kamite::gpu
{
	using u8 = std::uint8_t;
	using u16 = std::uint16_t;
	using u32 = std::uint32_t;
	using u64 = std::uint64_t;
	using s32 = std::int32_t;

	constexpr u32 Bits(u64 v, u32 at, u32 n) { return static_cast<u32>((v >> at) & ((1ull << n) - 1u)); }

	enum : u32
	{
		ATST_NEVER = 0, ATST_ALWAYS, ATST_LESS, ATST_LEQUAL, ATST_EQUAL, ATST_GEQUAL, ATST_GREATER, ATST_NOTEQUAL,
		AFAIL_KEEP = 0, AFAIL_FB_ONLY, AFAIL_ZB_ONLY, AFAIL_RGB_ONLY,
		ZTST_NEVER = 0, ZTST_ALWAYS, ZTST_GEQUAL, ZTST_GREATER,
		TFX_MODULATE = 0, TFX_DECAL, TFX_HIGHLIGHT, TFX_HIGHLIGHT2,
		CLAMP_REPEAT = 0, CLAMP_CLAMP, CLAMP_REGION_CLAMP, CLAMP_REGION_REPEAT,
	};

	struct Prim
	{
		u64 v;
		u32 Type() const { return Bits(v, 0, 3); }
		bool IIP() const { return Bits(v, 3, 1); }
		bool TME() const { return Bits(v, 4, 1); }
		bool FGE() const { return Bits(v, 5, 1); }
		bool ABE() const { return Bits(v, 6, 1); }
		bool AA1() const { return Bits(v, 7, 1); }
		bool FST() const { return Bits(v, 8, 1); }
		u32 CTXT() const { return Bits(v, 9, 1); }
	};
	struct Frame
	{
		u64 v;
		u32 FBP() const { return Bits(v, 0, 9); }
		u32 Block() const { return FBP() << 5; }
		u32 FBW() const { return Bits(v, 16, 6); }
		u32 PSM() const { return Bits(v, 24, 6); }
		u32 FBMSK() const { return static_cast<u32>(v >> 32); }
	};
	struct Zbuf
	{
		u64 v;
		u32 ZBP() const { return Bits(v, 0, 9); }
		u32 Block() const { return ZBP() << 5; }
		u32 PSM() const { return Bits(v, 24, 4) | 0x30u; }
		bool ZMSK() const { return Bits(v, 32, 1); }
	};
	struct Test
	{
		u64 v;
		bool ATE() const { return Bits(v, 0, 1); }
		u32 ATST() const { return Bits(v, 1, 3); }
		u32 AREF() const { return Bits(v, 4, 8); }
		u32 AFAIL() const { return Bits(v, 12, 2); }
		bool DATE() const { return Bits(v, 14, 1); }
		bool DATM() const { return Bits(v, 15, 1); }
		bool ZTE() const { return Bits(v, 16, 1); }
		u32 ZTST() const { return Bits(v, 17, 2); }
		// RGB only is frame only on a frame that isn't 32 bits
		u32 GetAFAIL(u32 fpsm) const { return (AFAIL() == AFAIL_RGB_ONLY && (fpsm & 0xFu) != 0u) ? AFAIL_FB_ONLY : AFAIL(); }
	};
	struct Alpha
	{
		u64 v;
		u32 A() const { return Bits(v, 0, 2); }
		u32 B() const { return Bits(v, 2, 2); }
		u32 C() const { return Bits(v, 4, 2); }
		u32 D() const { return Bits(v, 6, 2); }
		u32 FIX() const { return Bits(v, 32, 8); }
		bool IsOpaque(int amin, int amax) const
		{
			return ((A() == B() || amax == 0) && D() == 0) || (A() == 0 && B() == D() && amin == 0x80 && amax == 0x80);
		}
		bool IsCdInBlend() const { return A() == 1 || B() == 1 || D() == 1; }
		bool IsUsingCs() const { return A() == 0 || B() == 0 || D() == 0; }
		bool IsUsingAs() const { return A() != B() && C() == 0; }
		bool IsBlack() const { return ((C() == 2 && FIX() == 0) || (A() == 2 && A() == B())) && D() == 2; }
	};
	struct Tex0
	{
		u64 v;
		u32 TBP0() const { return Bits(v, 0, 14); }
		u32 TBW() const { return Bits(v, 14, 6); }
		u32 PSM() const { return Bits(v, 20, 6); }
		u32 TW() const { return Bits(v, 26, 4); }
		u32 TH() const { return Bits(v, 30, 4); }
		bool TCC() const { return Bits(v, 34, 1); }
		u32 TFX() const { return Bits(v, 35, 2); }
		u32 CBP() const { return Bits(v, 37, 14); }
		u32 CPSM() const { return Bits(v, 51, 4); }
		bool CSM() const { return Bits(v, 55, 1); }
	};
	struct Tex1
	{
		u64 v;
		bool LCM() const { return Bits(v, 0, 1); }
		u32 MXL() const { return Bits(v, 2, 3); }
		bool MMAG() const { return Bits(v, 5, 1); }
		u32 MMIN() const { return Bits(v, 6, 3); }
		u32 L() const { return Bits(v, 19, 2); }
		u32 K() const { return Bits(v, 32, 12); }
		bool IsMagLinear() const { return MMAG(); }
		bool IsMinLinear() const { return MMIN() == 1 || MMIN() >= 4; }
	};
	struct Clamp
	{
		u64 v;
		u32 WMS() const { return Bits(v, 0, 2); }
		u32 WMT() const { return Bits(v, 2, 2); }
		u32 MINU() const { return Bits(v, 4, 10); }
		u32 MAXU() const { return Bits(v, 14, 10); }
		u32 MINV() const { return Bits(v, 24, 10); }
		u32 MAXV() const { return Bits(v, 34, 10); }
	};
	struct Scissor
	{
		u64 v;
		u32 X0() const { return Bits(v, 0, 11); }
		u32 X1() const { return Bits(v, 16, 11); }
		u32 Y0() const { return Bits(v, 32, 11); }
		u32 Y1() const { return Bits(v, 48, 11); }
	};
	struct Texa
	{
		u64 v;
		u32 TA0() const { return Bits(v, 0, 8); }
		bool AEM() const { return Bits(v, 15, 1); }
		u32 TA1() const { return Bits(v, 32, 8); }
	};

	// The pixel formats a draw meets (PCSX2's GSLocalMemory::m_psm: the columns the derivation reads).
	struct PsmInfo
	{
		u8 bpp = 32, trbpp = 32, fmt = 0, depth = 0;
		u16 pal = 0;
		u32 fmsk = 0xFFFFFFFFu;
		u8 pgsx = 64, pgsy = 32; // page size in pixels
		u8 chmask = 0xF;         // GSUtil::GetChannelMask: RGBA channels the format holds
	};
	inline PsmInfo Psm(u32 psm)
	{
		PsmInfo p;
		switch (psm)
		{
			case 0x00: break;                                                                    // CT32
			case 0x01: p.trbpp = 24, p.fmt = 1, p.fmsk = 0x00FFFFFFu, p.chmask = 0x7; break;     // CT24
			case 0x02: case 0x0A: p.bpp = 16, p.trbpp = 16, p.fmt = 2, p.fmsk = 0x80F8F8F8u, p.pgsy = 64; break; // CT16(S)
			case 0x13: p.bpp = 8, p.trbpp = 8, p.fmt = 3, p.pal = 256, p.pgsx = 128, p.pgsy = 64; break;          // T8
			case 0x14: p.bpp = 4, p.trbpp = 4, p.fmt = 3, p.pal = 16, p.pgsx = 128, p.pgsy = 128; break;          // T4
			case 0x1B: p.trbpp = 8, p.fmt = 3, p.pal = 256; break;                               // T8H
			case 0x24: case 0x2C: p.trbpp = 4, p.fmt = 3, p.pal = 16; break;                     // T4HL / T4HH
			case 0x30: p.depth = 1; break;                                                       // Z32
			case 0x31: p.trbpp = 24, p.fmt = 1, p.depth = 1, p.fmsk = 0x00FFFFFFu, p.chmask = 0x7; break; // Z24
			case 0x32: case 0x3A: p.bpp = 16, p.trbpp = 16, p.fmt = 2, p.depth = 1, p.fmsk = 0x0000FFFFu, p.pgsy = 64; break; // Z16(S)
			default: break;
		}
		return p;
	}
} // namespace kamite::gpu
