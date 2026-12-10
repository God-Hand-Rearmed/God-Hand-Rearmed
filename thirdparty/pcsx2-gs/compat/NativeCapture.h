// Rung 5 build 1e (the tech deck's claude/rung5-map.md "1e map", "1e grilled", K's answers of Dec 3-4): the native draw
// derives everything it borrowed from the GS in 1c (the vertex trace, the source and target lookups' inputs, the values
// derived from what they return, the draw's configuration, the after-draw bookkeeping) with its own code
// (compat/NativeRender.cpp). In shadow it never calls a lookup itself: GSRendererHW::Draw records what it computed and
// what each cache call returned at the capture points below (dev diagnostics, pcsx2gs::g_nativePairOpen only), and the
// native derivation, fed the same cache answers, is compared field by field at the pair's end. Live, the same derivation
// makes the cache calls itself through HW (GSRendererHW's one friend), with the inputs it derived.
#pragma once

#include "GS/Renderers/HW/GSTextureCache.h"
#include "GS/GSDrawingEnvironment.h"

#include <cstdint>
#include <string>

class GSRendererHW;
class GSState;
struct Pcsx2GsNativeVertex; // pcsx2gs_api.h

namespace pcsx2gs::native
{
	// A texture cache target as Draw saw it at a capture point.
	struct TargetView
	{
		const void* id = nullptr; // the Target (nullptr: none)
		GSTexture* texture = nullptr;
		GSVector2i tex_size = {};
		GIFRegTEX0 TEX0 = {};
		GSVector2i unscaled = {};
		float scale = 0.0f;
		int age = 0;
		u32 end_block = 0;
		bool b32 = false;
		int alpha_max = 0, alpha_min = 0;
		bool alpha_range = false, valid_alpha_low = false, valid_alpha_high = false, valid_rgb = false;
		bool rt_alpha_scale = false, downscaled = false;
		u64 last_draw = 0;
		float modxy = 0.0f;
		GSVector4i valid = {}, drawn = {};
		GSDirtyRectList dirty;
	};

	// A texture cache source as LookupSource returned it.
	struct SourceView
	{
		const void* id = nullptr;
		GSTexture* texture = nullptr;
		GSVector2i tex_size = {};
		int tex_mips = 1;
		bool tex_depth_like = false;
		GIFRegTEX0 TEX0 = {};
		GSVector2i unscaled = {};
		float scale = 0.0f;
		bool target = false, target_direct = false, shared_texture = false, b32 = false;
		const void* from_target = nullptr;
		bool valid_alpha_minmax = false;
		u8 alpha_min = 0, alpha_max = 255;
		u64 region = 0;
		GSVector4i valid_rect = {};
		GSTexture* palette = nullptr;
		bool from_hash_cache = false, hash_replacement = false;
	};

	// Draw's capture points, in Draw's order; `site` is the last one passed (where Draw stopped, when it returned early).
	enum Site : u8
	{
		S_NONE, S_ENTRY, S_EARLY, S_MAIN, S_SRC_IN, S_SRC_OUT, S_ALPHA2, S_SCALE, S_DS_IN, S_DS_OUT, S_RT_IN, S_RT_OUT,
		S_POST, S_MID_PRE, S_MID, S_RESIZE, S_PRE_DRAW, S_CONF, S_POST_DRAW, S_INVAL_FB, S_INVAL_ZB,
	};

	struct Capture
	{
		u64 pair = 0; // the native draw's pair (Begin's count) Draw ran in
		u8 site = S_NONE;
		// entry: the vertex trace FlushPrim left (with its texel rounding), the renderer state Draw starts from
		u64 s_n = 0;
		u8 primclass = 0;
		GSVector4i c_min = {}, c_max = {};
		GSVector4 p_min = {}, p_max = {}, t_min = {}, t_max = {};
		u32 eq = 0, filter = 0;
		GSVector2 lod = {};
		bool accurate_stq = false;
		bool channel_shuffle = false, split_clear = false, split_texture_shuffle = false, gsc = false, oi = false, colclip = false;
		int skip = 0;
		// the registers as Draw sees them: *m_draw_env (the flush's), m_env (the next draw's), the flush's reason
		GSDrawingEnvironment draw_env = {}, env = {};
		u32 flush_reason = 0;
		int backed_up_ctx = 0;
		// S_EARLY (past the early skips): the masks after the alpha test try, what Draw writes, its rectangle
		u32 fm = 0, zm = 0;
		bool ate = false, no_rt = false, no_ds = false, texture_shuffle = false;
		u8 ztst = 0;
		GSVector4i r = {}, r_ns = {};
		int ate_amin = 0, ate_amax = 0;
		// S_MAIN
		bool process_texture = false, preserve_depth = false, preserve_rgb = false, preserve_alpha = false, force_preload = false;
		u8 covers = 0;
		// S_SRC_IN: LookupSource's inputs
		bool src_called = false;
		GIFRegTEX0 src_TEX0 = {};
		GIFRegTEXA src_TEXA = {};
		GIFRegCLAMP src_CLAMP = {};
		GSVector4i coverage = {};
		u8 uses_boundary = 0;
		bool hash_lod = false;
		GSVector2i hash_lod_range = {};
		bool possible_shuffle = false, linear = false, req_color = false, req_alpha = false;
		GIFRegFRAME src_FRAME = {};
		// S_SRC_OUT
		SourceView src;
		// S_ALPHA2: after the source's alpha range was tried
		bool ate2_valid = false, ate_after = false, no_rt2 = false, no_ds2 = false;
		int ate2_amin = 0, ate2_amax = 0;
		u32 fm2 = 0, zm2 = 0;
		// GetTargetSize's own call (GSRendererHW::GetTargetSize)
		GSVector2i valid_size = {};
		bool can_expand = false;
		// S_SCALE
		GSVector2i t_size = {};
		float target_scale = 0.0f;
		int scale_draw = 0;
		bool scaled_copy = false, downscale_source = false;
		// S_DS_IN: LookupDrawTarget's inputs for ZBUF
		GIFRegTEX0 ds_TEX0 = {};
		GSVector2i ds_size = {};
		float ds_scale = 0.0f;
		bool ds_used = false, ds_force_preload = false, ds_preserve = false, ds_shuffle = false, ds_clear = false;
		bool ds_preserve_scale = false;
		GSVector4i ds_rect = {};
		const void* ds_src = nullptr;
		// S_DS_OUT
		TargetView ds_pre;
		// S_RT_IN: LookupDrawTarget's inputs for FRAME
		GIFRegTEX0 rt_TEX0 = {};
		GSVector2i rt_size = {};
		float rt_scale = 0.0f;
		u32 rt_fm = 0;
		bool rt_force_preload = false, rt_preserve_rgb = false, rt_preserve_alpha = false, rt_possible_shuffle = false;
		bool rt_clear = false, rt_preserve_scale = false;
		GSVector4i rt_rect = {};
		const void* rt_src = nullptr;
		const void* rt_ds = nullptr;
		int rt_offset = 0;
		// S_RT_OUT (the depth target again: the colour lookup is given it)
		TargetView rt_pre, ds_rt;
		bool tempz = false;
		u32 tempz_zbp = 0;
		// S_POST: after the targets were found
		GSVector4i r_clamped = {};
		float scale_after = 0.0f;
		bool preserve_alpha_final = false;
		// S_MID_PRE / S_MID: the targets before and after CombineAlignedInsideTargets
		TargetView rt_mid_pre, ds_mid_pre, rt_mid, ds_mid;
		// S_RESIZE
		int new_w = 0, new_h = 0;
		bool merge_targets = false;
		// S_PRE_DRAW: the targets and the source just before DrawPrims
		TargetView rt_draw, ds_draw;
		SourceView src_draw;
		// S_CONF: DrawPrims' configuration (what 1c borrows) and the targets after DrawPrims' changes
		GSVector2 vertex_scale = {}, vertex_offset = {}, st_scale = {};
		GSVector4i scissor = {}, drawarea = {};
		u8 sampler = 0, tfx = 0, wms = 0, wmt = 0, aem_fmt = 0, pal_fmt = 0, depth_fmt = 0;
		u32 sw_aniso = 0;
		bool automatic_lod = false, rta_correction = false, ltf = false, adjs = false, adjt = false, tex_is_fb = false;
		bool region_rect = false, point_sampler = false, manual_lod = false, tcoffsethack = false, pal = false;
		bool gen_mips = false; // EmulateTextureSampler's GenerateMipmapsIfNeeded (trilinear_auto; live calls it, not compared)
		int alpha_min = 0, alpha_max = 0;
		GSTexture* conf_tex = nullptr;
		GSTexture* conf_rt = nullptr;
		GSTexture* conf_ds = nullptr;
		TargetView rt_conf, ds_conf;
		// S_POST_DRAW: after the draw's validity update and m_last_draw
		TargetView rt_post, ds_post;
		GSVector4i real_rect = {};
		bool no_rt_draw = false; // live: the draw has no colour target (Draw's no_rt path; the characters' depth-only pass)
		u8 no_texture = 0; // Draw's m_process_texture false: 1 the texture off, 2 not needed (no source; the shader's TFX 4)
		// S_INVAL_FB / S_INVAL_ZB: the invalidations after the draw
		bool inval_fb = false, clut_dirty = false, inval_zb = false;
		u32 inval_fb_mask = 0, inval_zb_mask = 0;
	};

	// GSRendererHW's one friend for rung 5: its capture points (shadow), and the derivation reading its state at the
	// pair's end (compat/NativeRender.cpp). The cache calls of the live step come here too.
	struct HW
	{
		static void Entry(GSRendererHW& r);
		static void Early(GSRendererHW& r, u32 fm, u32 zm, bool no_rt, bool no_ds);
		static void Main(GSRendererHW& r, bool preserve_depth, bool preserve_rgb, bool preserve_alpha, bool force_preload);
		static void SrcIn(GSRendererHW& r, const GIFRegTEX0& TEX0, const GIFRegCLAMP& CLAMP, const GSVector4i& coverage,
			u8 uses_boundary, const GSVector2i* hash_lod_range, bool possible_shuffle, bool req_color, bool req_alpha);
		static void SrcOut(GSRendererHW& r, const GSTextureCache::Source* src);
		static void Alpha2(GSRendererHW& r, u32 fm, u32 zm, bool no_rt, bool no_ds);
		static void Size(GSRendererHW& r, const GSVector2i& valid_size, bool can_expand);
		static void Scale(GSRendererHW& r, const GSVector2i& t_size, float target_scale, int scale_draw, bool scaled_copy);
		static void DsIn(GSRendererHW& r, const GIFRegTEX0& TEX0, const GSVector2i& size, float scale, bool used, bool force_preload,
			bool preserve, const GSVector4i& rect, bool is_shuffle, bool possible_clear, bool preserve_scale,
			const GSTextureCache::Source* src);
		static void DsOut(GSRendererHW& r, const GSTextureCache::Target* ds);
		static void RtIn(GSRendererHW& r, const GIFRegTEX0& TEX0, const GSVector2i& size, float scale, u32 fm, bool force_preload,
			bool preserve_rgb, bool preserve_alpha, const GSVector4i& rect, bool possible_shuffle, bool possible_clear,
			bool preserve_scale, const GSTextureCache::Source* src, const GSTextureCache::Target* ds, int offset);
		static void RtOut(GSRendererHW& r, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds);
		static void Post(GSRendererHW& r, float target_scale, bool preserve_alpha);
		static void Mid(GSRendererHW& r, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds, bool after);
		static void Resize(GSRendererHW& r, int new_w, int new_h, bool merge_targets);
		static void PreDraw(GSRendererHW& r, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
			const GSTextureCache::Source* src);
		static void Conf(GSRendererHW& r, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds);
		static void PostDraw(GSRendererHW& r, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds, const GSVector4i& real_rect);
		static void InvalFb(GSRendererHW& r, bool clut_dirty, u32 fm);
		static void InvalZb(GSRendererHW& r, u32 zm);

		static void Own(GSRendererHW& r); // the pair's end: the native derivation and its comparison (shadow)
		// The swap's step 1 (compat/NativeTextures.cpp): whether any of the GS cache's colour or depth targets overlaps a
		// texture's memory (the cache may then take the texture from the target: the port's own texture is not used)
		static bool TargetOverlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& rect);
		// Batching (GSState::FlushPrim): the pending draw holds exactly the batch's records' triangles
		static bool Gate(GSState& s);
		// Live (GSRendererHW::Draw's entry, a live pair): the native derivation with the real cache calls, the draw's
		// bookkeeping and the native draw. false: declined, the GS's Draw goes on (after a cache call, a dev check that
		// its repeated calls change nothing is armed at its capture site after the same call).
		static bool Live(GSRendererHW& r);
		// B (GSState::GIFPackedRegHandlerSTQRGBAXYZF2, the open record's packet): true = the GS's queue took the record
		// from the batch's running queue, exactly as the handler's loop would leave it (the loop is skipped); false = the
		// GS parses it
		static bool Take(GSState& s, u32 count);
		// Step 6 (rung5-map.md "6a map"): a take copies no vertices (virtual contents, GSState::m_km_virtual);
		// Materialise copies the native queue's part into the GS's buffers (why: M_*); Rebuild: the open record as the
		// packet it stands for (PACKED STQ / RGBAQ / XYZF2: the tag (with_tag) then three qwords a vertex)
		static void Materialise(GSState& s, u8 why);
		static const u8* Rebuild(const u64* tag, const Pcsx2GsNativeVertex* v, u32 count, bool with_tag);
		// B's FlushPrim: the GS's own vertex trace and texel rounding skipped for a live draw (TraceSkip); computed at a
		// hand-back (GSRendererHW::Draw, TraceHandback counts it); a draw that stays native carries the native trace's
		// float-overflow flag into the GS's, what its own trace would have left (TraceDone)
		static bool TraceSkip();
		static void TraceDone(GSState& s);
		static void TraceHandback();
		// the swap's step 3 (dev, KAMITE_GS_PIXEL): the GS's own last draw (m_conf: GSHWDrawConfig::DumpConfig, its vertices and indices)
		static void ConfDump(const char* base);
		static std::string CacheState(); // the texture cache as bytes: every list in order, every object (dev check)
		// The GS's Draw at a capture site after a cache call: an armed hand-back check compares there.
		static void Handback(u8 site, const void* a, const void* b, const GSVector2i* size);

		// The live grill's census (Q9, shadow): the renderer's bytes at Draw's entry and exit, compared at the pair's end
		// for a draw the native side derived whole (what Draw leaves behind that a live native draw must leave too).
		static void CensusBegin(GSRendererHW& r);
		static void CensusEnd(GSRendererHW& r);
	};

	// GSRendererHW::Draw's first line: CensusBegin / CensusEnd around every way out of Draw (shadow pairs only).
	struct CensusGuard
	{
		GSRendererHW& r;
		bool on;
		explicit CensusGuard(GSRendererHW& renderer);
		~CensusGuard();
		CensusGuard(const CensusGuard&) = delete;
		CensusGuard& operator=(const CensusGuard&) = delete;
	};
}
