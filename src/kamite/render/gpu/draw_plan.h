// A draw of the frame list made into GPU work (the swap's step 3, part 2; the tech deck's claude/swap-plan.md "Step 3 part
// 2: design"): the GS's own vertex queue rebuilt from the list's kicks, its vertex trace, and every decision of the live
// native draw inside pcsx2gs (compat/NativeRender.cpp Derive, compat/NativeRenderVK.cpp Draw), so the picture is today's to
// the bit. API-neutral: the renderer (renderer.cpp) turns a Plan into passes on the device.
//
// Parts of it follow PCSX2's GS (GPL-3.0+, as the port): GSState::VertexKick / FlushPrim, GSVertexTrace, GSRendererHW's
// predicates and Precise Depth (the port's own, in its GSRendererHW.cpp), named where they are.
#pragma once

#include "kamite/render/gpu/gs_regs.h"
#include "runtime/gs/gs_frame_list.h"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace kamite::gpu
{
	// A vertex as the GS's queue holds it and the draw shader reads it (PCSX2's GSVertex: 32 bytes): ST, RGBA, Q, XY (12.4,
	// XYOFFSET not removed), Z, UV, FOG.
	struct Vtx
	{
		float s, t;
		u32 rgba;
		float q;
		u32 xy; // x | y << 16
		u32 z;
		u32 uv;
		u32 fog;
		u16 X() const { return static_cast<u16>(xy); }
		u16 Y() const { return static_cast<u16>(xy >> 16); }
	};
	static_assert(sizeof(Vtx) == 32, "Vtx layout");

	// The settings the GS was given (the port's options, through runtime/gs/gs_frame_list.h's option tap).
	struct Settings
	{
		float scale = 1.0f;       // the internal resolution's multiplier
		int crunchy = 0;          // Texture Filtering: 0 the game's, 1 the 3D unfiltered, 2 the 2D too
		int trilinear = -1;       // -1 the game's (PCSX2's Automatic), 0 off, 1 PS2, 2 forced
		int anisotropy = 16;      // 0 .. 16
		int texture_filtering = 2; // PCSX2's BiFiltering: 0 nearest, 1 forced, 2 PS2, 3 forced but sprites
		bool precise_depth = true;
		bool perspective_shading = true;
		bool dof = true;
	};

	// The blends the draw shader and the fixed-function blend make (compat/NativeRenderVK.cpp Blend)
	enum Blend : u8
	{
		B_NONE,
		B_MIX,   // 0101 (Cs - Cd) As + Cd
		B_ADD,   // 0201 Cs As + Cd
		B_MUL,   // 1201 Cd As + Cd
		B_DARK,  // 2101 Cd - Cd As
		B_OVER,  // 0101 with As over 128: in the shader, Cd from a copy of the picture
		B_BACK,  // 1001 (Cd - Cs) As + Cs: in the shader
		B_SUB,   // 2001 Cd - Cs As
		B_MULO,  // 1201 with As over 128 and no primitive overlap: in the shader, Cd from a copy (the GS's barrier sw blend)
		B_PLUS,  // 1220 with FIX 128: Cd + Cs (the show packet's rows above and below; renderer.cpp ShowFromMemory)
	};

	// One pass of a draw: what its pipeline and shader switches differ in (the closed key is made from it).
	struct Pass
	{
		u8 atst = 0;     // 0 none, 1 keep what passes, 2 keep what fails
		bool zwe = false;
		bool color = true;
		Blend blend = B_NONE;
		bool blend_const = false; // the stored alpha through the blend constant (128 / 255)
	};

	// The target a draw writes, by the GS memory it stands for.
	struct TargetRef
	{
		u32 tbp0 = 0, tbw = 0, psm = 0;
	};

	struct Plan
	{
		std::vector<Vtx> verts;
		std::vector<u16> idx;
		// the vertex shader
		float vertex_scale[2] = {}, vertex_offset[2] = {};
		u32 max_depth = 0xFFFFFFFFu;
		float depth_scale = 1.0f;
		// the pixel shader
		float st_scale[2] = {};
		float fog_aref[4] = {};
		float max_depth_ps = 0.0f;
		bool iip = false, persp = false, zfloor = false, zclamp = false, rta = false, fog = false, lod = false;
		bool fst = false; // the vertices' ST are UV x TextureScale (a sprite of the show's packet: ShowFromMemory)
		u32 af = 0;    // software anisotropy (0 / 1 none)
		u8 tfx = 0;    // 0 MODULATE, 3 HIGHLIGHT2, 4 no texture; + 8: TCC 0 (the vertex alpha)
		// fixed function
		u32 ztst = ZTST_ALWAYS;
		bool keep_alpha = false;
		bool no_rt = false;
		bool no_ds = false; // GSRendererHW::Draw's no-depth-target path: no depth target, test or write (the renderer binds a scratch depth)
		Pass pass[2];
		u32 npass = 0;
		// the texture (tme) and its sampler (PCSX2's GSHWDrawConfig::SamplerSelector bits)
		bool textured = false;
		u64 tex0 = 0, texa = 0, clamp = 0;
		u8 sampler = 0;
		bool gen_mips = false;
		// the targets, their sizes in render-target pixels, the scissor; the rectangle a B_OVER / B_BACK draw reads
		TargetRef rt, ds;
		int rt_w = 0, rt_h = 0;
		int scissor[4] = {};
		int read[4] = {}; // empty: none
		bool unscale_rt = false; // the target's stored alpha unscaled first (PCSX2's Target::UnscaleRTAlpha)
		int unscale_valid[4] = {}; // its valid rectangle then (unscaled)
	};

	// Why a draw went no further (render.txt "gpu" lines). The renderer's own model covers every draw of the cases
	// (swap-plan.md "Step 3 part 1 built": the census); anything here is a gap, counted.
	enum Gap : u8
	{
		G_NONE,
		G_NOTHING,     // no triangle kept, or nothing written (the GS draws nothing either)
		G_CLASS,       // not triangles (points, lines, sprites)
		G_PRIM,        // FST, AA1, a triangle list
		G_STATE,       // PABE, dither, FBA, COLCLAMP off, DATE, a 16-bit frame
		G_FRAME,       // a frame mask other than none / the alpha kept, a frame not CT32
		G_DEPTH,       // a depth buffer not 16-bit, no depth test, ZTST NEVER
		G_TFX,         // DECAL / HIGHLIGHT, TCC 0
		G_TEXTURE,     // a texture this renderer can't name (format, palette, region repeat, mipmaps)
		G_ALPHA_OVER,  // As over 128 in a blend other than the ones the shader has
		G_BLEND,       // a blend outside the native model
		G_ALPHA_TEST,  // an alpha test outside it
		G_FLAT,        // flat shading with triangles of several colours
		G_BLEND_AD,    // blending by Ad
		G_TARGET,      // a target this renderer doesn't keep
		G_COUNT
	};
	inline constexpr const char* kGapNames[G_COUNT] = {"drawn", "nothing", "class", "prim", "state", "frame", "depth", "tfx",
		"texture", "As over 1", "blend", "alpha test", "flat", "blend by Ad", "target"};

	// DetermineVSConfig's transform (the special half-pixel offset; the unscaled form at 1x): the vertex shader's scale and offset
	// for a target uw x uh (unscaled) at scale, XYOFFSET's OFX / OFY (12.4)
	void VsTransform(float scale, int uw, int uh, s32 ofx, s32 ofy, float vs[2], float vo[2]);

	// The renderer's model of a GS target's bookkeeping (PCSX2's GSTextureCache::Target fields the derivation reads)
	struct TargetBook
	{
		bool exists = false;
		int uw = 0, uh = 0; // unscaled size
		int alpha_min = 0, alpha_max = 0;
		bool alpha_range = false;
		bool rt_alpha_scale = false;
		int valid[4] = {}; // the valid rectangle (unscaled), {0,0,0,0} none
		u64 last_draw = 0;
	};

	// Per-frame state the derivation keeps (Precise Depth's lines, the draw counter, the targets' books).
	class Planner
	{
	public:
		Planner();
		void SetSettings(const Settings& s) { m_set = s; }
		const Settings& settings() const { return m_set; }

		// A draw of the list: the state, its kicks, the programs its records came from. Fills plan, returns why not drawn.
		// tex_alpha: the texture's alpha range (the renderer's decode: kamite::tex::Texels' alpha_min / max), -1: unknown;
		// pal: the palette the texture reads (16 / 256 entries), null without one.
		struct TexInfo
		{
			bool known = false;
			int alpha_min = 0, alpha_max = 255;
			int w = 0, h = 0; // its size (the source's unscaled size)
			const u32* pal = nullptr;
			u32 pal_count = 0;
		};
		using TexQuery = TexInfo (*)(void* user, u64 tex0, u64 texa, u64 clamp);
		Gap Make(const ps2x::gs::frame::State& st, const ps2x::gs::frame::Vertex* kicks, u32 nkicks, u8 programs,
			TexQuery tex, void* user, Plan& plan);

		// The frame's end (Precise Depth learns per frame; GSRenderer::Merge counts a draw)
		void VSync(bool merged);
		// A draw of the GS's that Precise Depth sees without planning it (GSRendererHW::ApplyPreciseDepth: a new frame starts its
		// lines over at the first draw of the frame, whatever the draw)
		void PreciseTouch();
		// A screen op drew (its targets' books, PCSX2 compat/NativeScreen.cpp) or counts as a draw
		void ScreenDrawn(u32 page, bool depth);
		void ShowCounted() { ++m_sn; }
		// GSRendererHW::Reset (a GS reset, a state load): the texture cache's targets all gone (RemoveAll)
		void ResetTargets()
		{
			for (TargetBook& b : m_books)
				b = TargetBook{};
			for (bool& p : m_fromMemory)
				p = false;
		}
		// After a memory clear with no target (renderer.cpp MemoryClear): the GS makes the target when a draw first needs it,
		// loaded from that memory (LookupTarget's preload, Target::Update): this book is what it then holds
		void FromMemory(u32 tbp0, bool depth, const TargetBook& book)
		{
			TargetBook& b = Book(tbp0, depth);
			b = TargetBook{};
			m_fromMemory[&b - m_books.data()] = true;
			m_fromMemoryBook[&b - m_books.data()] = book;
		}
		TargetBook& Book(u32 tbp0, bool depth);
		u64 Sn() const { return m_sn; }

		std::string Report() const;

	private:
		Settings m_set;
		u64 m_sn = 1;
		u32 m_frame = 0;
		std::array<TargetBook, 4> m_books{}; // picture, depth, shown, other
		std::array<bool, 4> m_fromMemory{};
		std::array<TargetBook, 4> m_fromMemoryBook{};
		void Made(TargetBook& b, int uw, int uh) // a draw makes the target (FromMemory's book if one waits)
		{
			const size_t i = static_cast<size_t>(&b - m_books.data());
			if (i < m_books.size() && m_fromMemory[i])
			{
				b = m_fromMemoryBook[i];
				m_fromMemory[i] = false;
				return;
			}
			b.exists = true;
			b.uw = uw, b.uh = uh;
		}
		std::array<u32, 4> m_bookPage{};
		u64 m_gaps[G_COUNT] = {};
		u64 m_passes[3] = {};
		u64 m_precise[8] = {};
		bool m_accurate_stq = false; // GSVertexTrace's float-overflow flag: once on, on for good
	};
} // namespace kamite::gpu
