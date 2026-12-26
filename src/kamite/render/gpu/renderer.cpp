// The new renderer on SDL_GPU (gpu.h; the tech deck's claude/swap-plan.md "Step 3 part 2"): the frame list's records in order,
// on a thread of its own. Draws (draw_plan.h's plans) batched into render passes; the screen effects
// (screen.glsl); the merge as PCSX2's GSRenderer::Merge for this game (one circuit, a copy); every merged
// picture hashed into <base>.gpupic.bin (frame, kind, two sums).
#include "kamite/render/gpu/gpu.h"

#include "kamite/native/sun_flare.h"
#include "kamite/render/gpu/buffers.h"
#include "kamite/render/gpu/census_table.h"
#include "kamite/render/gpu/draw_plan.h"
#include "kamite/render/gpu/present_rect.h"
#include "kamite/render/textures/gs_clut.h"
#include "kamite/render/textures/gs_memory.h"
#include "kamite/render/textures/replacements.h"
#include "kamite/render/textures/texture.h"
#include "runtime/gs/gs_frame_list.h"
#include "runtime/ps2_native_screen.h"
#include "runtime/ps2_display_options.h"
#include "runtime/gs/gs_list_backend.h"
#include "runtime/gs/gs_aspect.h"
#include "ps2_host.h"
#include "kamite/render/ui/host_ui.h"

#include "kamite/render/gpu/gpu_shaders.h" // generated at build time (shaders/shaders.txt, shaderc/gpu_shaderc.cpp)
#include "kamite/render/gpu/gpu_gles.h"	   // KAMITE_GLES: OpenGL ES 3.0 behind SDL_GPU's names (the swap's step 5)

#include "ThreadNaming.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace kamite::gpu
{
	namespace
	{
		using namespace ps2x::gs::frame;

		const ShaderBlob* FindShader(const char* name)
		{
			for (const ShaderBlob& b : kShaderBlobs)
				if (std::strcmp(b.name, name) == 0)
					return &b;
			return nullptr;
		}

		// the formats gpu_shaders.h holds: SPIR-V always, GLSL ES 3.00 (PRIVATE: the GLES back end's) always, DXBC (D3D12) where
		// the build compiled it (Windows)
		SDL_GPUShaderFormat BuiltShaderFormats()
		{
			SDL_GPUShaderFormat f = SDL_GPU_SHADERFORMAT_SPIRV;
#if KAMITE_GLES
			f |= SDL_GPU_SHADERFORMAT_PRIVATE;
#endif
			for (const ShaderBlob& b : kShaderBlobs)
				if (!b.dxbc)
					return f;
			return f | SDL_GPU_SHADERFORMAT_DXBC;
		}

		// step 4 E: the SDL_GPU drivers to try, in order. KAMITE_GPU_DRIVER (dev: the replays' check, the picture dump, CI's pipeline
		// check) alone, as asked; otherwise [Video] GraphicsAPI (KAMITE_GRAPHICS_API): on Windows Direct3D 12 (d3d12, the default) or Vulkan (vulkan), the other one the fallback when the first doesn't open (K, Dec 12: D3D12 is
		// Windows' default unless step 5's AB shows it more than 5% slower); elsewhere Vulkan alone
		// The swap's step 5, option C (K, Dec 14; swap-plan.md "Step 5: GLES built, stages 1-2"): before play's window is made,
		// whether a Direct3D 12 / Vulkan device would open on this PC (SDL_GPUSupportsShaderFormats: SDL_CreateGPUDevice's own
		// first check, no window needed); when neither would, the window is made for OpenGL ES and only OpenGL ES is tried
#if KAMITE_GLES
		bool g_onlyGles = false;
#endif

		std::vector<std::string> DriverOrder();

		uint64_t PrepareWindow()
		{
#if KAMITE_GLES
			const std::vector<std::string> order = DriverOrder();
			if (order.size() == 1 && order.front() == gles::kDriver)
			{
				std::fprintf(stderr, "[gpu] OpenGL ES asked for (GraphicsAPI): the window made for it\n");
				return gles::Prepare();
			}
			// dev (strip-list.md): KAMITE_GPU_NO_NATIVE_API=1 answers no for every SDL_GPU driver, so the fallback can be played
			// on a PC (or the cloud) where they would open
			const char* none = std::getenv("KAMITE_GPU_NO_NATIVE_API");
			const bool forced = none && *none == '1';
			const auto t0 = std::chrono::steady_clock::now();
			std::string said;
			bool any = false;
			for (const std::string& driver : order)
			{
				if (driver == gles::kDriver)
					continue;
				const bool ok = !forced && SDL_GPUSupportsShaderFormats(BuiltShaderFormats(), driver.c_str());
				said += (said.empty() ? "" : ", ") + driver + (ok ? " yes" : " no");
				if (ok)
				{
					any = true;
					break; // the first that would open is the one Present opens: the rest need no asking
				}
			}
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			std::fprintf(stderr, "[gpu] before the window: %s%s (%.1f ms)%s\n", said.c_str(), forced ? " (KAMITE_GPU_NO_NATIVE_API=1)" : "", ms,
				any ? "" : ": the window made for OpenGL ES, the last fallback");
			if (any)
				return 0;
			g_onlyGles = true;
			return gles::Prepare();
#else
			return 0;
#endif
		}

		std::vector<std::string> DriverOrder()
		{
			// the swap's step 5: OpenGL ES 3.0 (gpu_gles.h) the last fallback everywhere; "gles" / "opengles" asks for it alone
			const auto gles = [](std::string d) {
				for (char& c : d)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				return d == "gles" || d == "opengles";
			};
			if (const char* d = std::getenv("KAMITE_GPU_DRIVER"); d && *d)
				return {gles(d) ? std::string("opengles") : std::string(d)};
			std::string api = std::getenv("KAMITE_GRAPHICS_API") ? std::getenv("KAMITE_GRAPHICS_API") : "";
			for (char& c : api)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			std::vector<std::string> order;
#if KAMITE_GLES
			if (gles(api) || g_onlyGles)
				return {"opengles"};
#endif
#if defined(_WIN32)
			if (api == "vulkan" || api == "vk")
				order = {"vulkan", "direct3d12"};
			else
				order = {"direct3d12", "vulkan"};
#else
			order = {"vulkan"};
#endif
#if KAMITE_GLES
			order.push_back("opengles");
#endif
			return order;
		}

		// ---- the GS's pcg digest (native_diff.glsl PIC_HASH) ----
		u32 Pcg(u32 v)
		{
			const u32 st = v * 747796405u + 2891336453u;
			const u32 w = ((st >> ((st >> 28u) + 4u)) ^ st) * 277803737u;
			return (w >> 22u) ^ w;
		}

		// ---- the draw pipelines' closed key (swap-plan.md "Step 3 grilled" Q10) ----
		enum FixedBlend : u8 { FB_OFF, FB_MIX_ONE, FB_MIX_CONST, FB_ADD, FB_MUL, FB_SUB, FB_DARK_ONE, FB_DARK_CONST, FB_COUNT };
		enum ColourMode : u8 { CM_MASK0, CM_RGB, CM_RGBA, CM_COUNT };
		struct DrawKey
		{
			u8 write_depth = 0; // the shader writes depth (zfloor / zclamp)
			u8 colour = CM_RGBA;
			u8 blend = FB_OFF;
			u8 ztst = ZTST_ALWAYS; // ALWAYS, GEQUAL, GREATER; kZtstNoDepth: no depth target (a no-depth-target draw)
			u8 zwe = 0;
			u32 Index() const { return (((write_depth * CM_COUNT + colour) * FB_COUNT + blend) * 4u + ztst) * 2u + zwe; }
		};
		constexpr u32 kDrawKeys = 2u * CM_COUNT * FB_COUNT * 4u * 2u;
		// The key's ztst slot 0 (NEVER: such a draw never reaches the renderer) is the pipeline with no depth target, as PCSX2 draws
		// GSRendererHW::Draw's no-depth-target path (m_conf.ds null: a render pass without a depth attachment; llvmpipe rasterizes
		// such a pass another way: vkrepro nods=1, swap-plan.md "Step 3 part 2: the fourth chat")
		constexpr u8 kZtstNoDepth = 0;

		// the screen effects' passes (compat/NativeScreen.cpp Pass, same order)
		enum ScrPass : u32
		{
			P_DEPTH_SMALL, P_DEPTH_BLUR, P_DEPTH_OVER, P_FOCUS_OVER, P_LAST, P_TONE, P_GLOW_PICK, P_GLOW_BLUR, P_GLOW_ADD, P_HAZE_PUFF,
			P_HAZE, P_ZOOM_SMALL, P_ZOOM, P_ZOOM_ADD, P_SHOW, P_FAN, P_FAN_ADD, P_FILL, P_FILL_ADD, P_MOVIE, P_COUNT
		};
		struct ScrPassInfo
		{
			const char* frag;
			bool hdr;
			bool over, add;
		};
		constexpr ScrPassInfo kScrPasses[P_COUNT] = {
			{"screen_SCR_DEPTH_SMALL", true, false, false}, {"screen_SCR_DEPTH_BLUR", true, false, false},
			{"screen_SCR_DEPTH_OVER", false, true, false}, {"screen_SCR_FOCUS_OVER", false, true, false},
			{"screen_SCR_LAST", false, true, false}, {"screen_SCR_TONE", false, false, false},
			{"screen_SCR_GLOW_PICK", false, false, false}, {"screen_SCR_GLOW_BLUR", false, false, false},
			{"screen_SCR_GLOW_ADD", false, false, true}, {"screen_SCR_HAZE_PUFF", false, true, false},
			{"screen_SCR_HAZE", false, true, false}, {"screen_SCR_ZOOM_SMALL", false, false, false},
			{"screen_SCR_ZOOM", false, true, false}, {"screen_SCR_ZOOM_ADD", false, false, true},
			{"screen_SCR_SHOW", false, false, false}, {"screen_SCR_FAN", false, true, false},
			{"screen_SCR_FAN_ADD", false, false, true}, {"screen_SCR_FILL", false, true, false},
			{"screen_SCR_FILL_ADD", false, false, true}, {"screen_SCR_MOVIE", false, false, false},
		};
		struct ScrPC // native_screen.glsl's PC
		{
			float picture[4];
			float value[4];
			u32 taps[16];
		};
		static_assert(sizeof(ScrPC) == 96);

		struct DrawVS
		{
			float vertex_scale[2], vertex_offset[2];
			u32 max_depth;
			float depth_scale;
			u32 persp_color;
			u32 flip_y; // 1: the clip-space y negated once more (SDL_GPU's y-up clip space); 0: Vulkan, drawn with an unflipped viewport
		};
		struct DrawPS
		{
			float fog_aref[4];
			float st_scale[2];
			float max_depth_ps;
			float af;
			u32 tfx, atst, blend, flags;
		};

		struct Target
		{
			SDL_GPUTexture* tex = nullptr;
			int w = 0, h = 0;
			int uw = 0, uh = 0; // the unscaled size it was made for (w, h = that x the scale, up): a scale change remakes it (step 4 C)
			bool depth = false;
			bool drawn = false; // since GS memory last had its bytes (a save state, a read back and a load bring them together)
			bool held = false;  // drawn, or loaded from a state's memory, since it was made
			u64 gen = 0; // every write bumps it (made, drawn, a screen op, a copy, an upload): a view of it is copied again when it moved
		};

		// Ways the renderer leaves a draw out (render.txt "gpu left out"; replay_verdict.py fails a case on any) and ways it draws
		// from a model PCSX2's texture cache doesn't share ("gpu outside the model": the same). The gap-closure map has each.
		enum Left : u8
		{
			LEFT_INDEXED,     // a K_DRAW with indices (none since step 3)
			LEFT_SCREEN,      // a screen op that couldn't run (shorter than its head, a fan op without fans)
			LEFT_MOVIE,       // a movie part of a shape Movie doesn't take
			LEFT_READ,        // a read back not answered
			LEFT_COUNT
		};
		inline constexpr const char* kLeftNames[LEFT_COUNT] = {"draws with indices", "screen ops skipped",
			"movie parts malformed", "read backs not answered"};
		enum Outside : u8
		{
			OUT_TEX_TARGET,    // a texture over a target's pages drawn since its last write back (PCSX2 samples the target)
			OUT_UPLOAD_TARGET, // an upload over a target (PCSX2 invalidates it)
			OUT_MOVE_TARGET,   // a local move touching a target
			OUT_PAGE,          // a frame or depth page outside God Hand's buffer table (buffers.h)
			OUT_TARGET_CLIP,   // a draw past its buffer's size, clipped
			OUT_COUNT
		};
		inline constexpr const char* kOutsideNames[OUT_COUNT] = {"textures over a drawn target", "uploads over a target",
			"local moves over a target", "pages outside God Hand's buffers (buffers.h)",
			"draws past their buffer's size"};

		// The pages a w x h rectangle at x, y of an upload, a move or a texture covers, as blocks (the tripwires' overlap tests)
		bool BlockSpan(u32 bp, u32 bw, u32 psm, int x, int y, int w, int h, u32& b0, u32& b1)
		{
			if (w <= 0 || h <= 0)
				return false;
			bw = std::max(bw, 1u);
			const u32 first = kamite::tex::BlockOf(bp, bw, psm, static_cast<u32>(x), static_cast<u32>(y));
			const u32 last = kamite::tex::BlockOf(bp, bw, psm, static_cast<u32>(x + w - 1), static_cast<u32>(y + h - 1));
			if (first >= kamite::tex::kBlocks || last >= kamite::tex::kBlocks)
				return false;
			b0 = first & ~31u;
			b1 = last < b0 ? kamite::tex::kBlocks - 1u : (last | 31u); // a wrap: to the end
			return true;
		}

		struct CachedTexture
		{
			SDL_GPUTexture* tex = nullptr;
			int w = 0, h = 0; // the texture's size as the GS sizes its source (the unscaled size)
			u8 alpha_min = 0, alpha_max = 255;
			u32 used = 0;
			std::vector<u32> pending; // texels not uploaded yet
			// step 4 B: a replacement (the hash cache's is_replacement): the image's own size, format and levels; its data waits in
			// hd_data / hd_mips until uploaded. hd_wait: the replacement is loading (async): the game's texels for now
			bool hd = false, hd_wait = false, failed = false;
			kamite::tex::replace::Name name;
			kamite::tex::replace::Format fmt = kamite::tex::replace::Format::RGBA8;
			u32 tw = 0, th = 0, levels = 1, pitch = 0;
			bool gen_mips = false;
			std::vector<u8> hd_data;
			std::vector<kamite::tex::replace::Image::Mip> hd_mips;
		};

		// One queued draw of a segment (a run of draws on the same targets in one render pass)
		struct QueuedDraw
		{
			DrawKey key[2];
			DrawPS ps[2];
			u32 npass = 0;
			DrawVS vs;
			CachedTexture* tex = nullptr;
			u8 sampler = 0;
			u32 first_index = 0, nindices = 0, first_vertex = 0;
			int scissor[4];
			int vp_w = 0, vp_h = 0;
			bool under = false;
			bool alt = false; // dev: KAMITE_GPU_ALT
		};

		// What the replay's report reads
		struct Counts
		{
			u64 records = 0, draws = 0, drawn = 0, passes = 0, segments = 0, under_parts = 0, screens[16] = {}, screens_skipped[16] = {};
			u64 vsyncs = 0, pictures = 0, no_picture = 0, transfers = 0, images = 0, palettes = 0, resets = 0, memories = 0;
			u64 textures_made = 0, texture_bytes = 0, unsupported_textures = 0, pipelines_late = 0;
			u64 suns = 0, suns_answered = 0, suns_skipped = 0; // the sun flare's questions (AskSun)
			u64 rescales = 0, shadeboosts = 0, fxaas = 0; // step 4 C: scale changes, the frame's last passes
			double ms_start = 0.0;
			u64 ns_work = 0;
		};

		constexpr u32 kSunPixels = native::sun_flare::kPixels;
		// (defined after Shared) the sun flare's answer to the game's thread; play, not a replay
		void PublishSun(u32 question, const u16 (&depth)[kSunPixels]);
		bool Playing();

		class Renderer
		{
		public:
			void CollectSuns(bool all);
			bool Open(const Settings& set, const std::string& base);
			void Close(std::FILE* report);
			void Records(const u8* p, size_t n); // whole records
			// dev: KAMITE_GPU_PIXEL=<frame>,<x>,<y>: every draw of that frame that changes the picture's pixel there, logged
			int m_traceFrame = -1, m_traceX = 0, m_traceY = 0, m_traceLastFrame = -1; // KAMITE_GPU_PIXEL=<frame>,<x>,<y>[,<last frame>]
			bool Traced() const { return static_cast<int>(m_frame) >= m_traceFrame && static_cast<int>(m_frame) <= m_traceLastFrame; }
			u32 m_traceLast = 0, m_traceShown = 0;
			void TracePixels(u32 out[2]);
			void TraceScreen(u32 kind);
			u32 m_traceDraw = 0;
			void Trace(const Plan& plan);
			void SetSettings(const Settings& set); // the GS's (it opens after the replay's report starts us; F2 changes)
			// step 4 B: the replacement folders and texture_add's files the GS opened with (the option tap), listed as it lists them
			void OpenTextures(const std::vector<std::pair<std::string, std::string>>& options, const std::vector<std::string>& adds);
			const std::string& FirstError() const { return m_firstError; }
			// step 4 D: play: no digests, every shown picture handed to the host thread (PublishShown)
			u32 m_shownLines = 0; // the shown picture's hitbox lines (kScreenShow's pad)
			bool m_play = false;
			// step 4 E: the SDL_GPU driver to open (DriverOrder()'s names); empty = DriverOrder()'s first
			std::string m_driver;
			SDL_GPUDevice* Device() const { return m_dev; }

		private:
			// device
			SDL_GPUDevice* m_dev = nullptr;
			SDL_GPUCommandBuffer* m_cmd = nullptr;
			SDL_GPUShader* m_drawVS = nullptr;
			SDL_GPUShader* m_drawFS[2] = {};
			bool MakeDrawPipeline(const DrawKey& k, SDL_GPUShader* vs = nullptr, SDL_GPUShader* fs = nullptr, SDL_GPUGraphicsPipeline** out = nullptr);
			// dev probe (strip-list.md; swap-plan.md "Step 3 part 2: the fourth chat"): KAMITE_GPU_ALT=<frame>,<draw>,<dir> draws that
			// traced draw (KAMITE_GPU_PIXEL's numbering) with <dir>/vs.spv + pass<N>.spv (the GS's own cached tfx shader, remapped
			// to SDL_GPU's sets: kit gsplay/tfx_find.py, spv_remap.py), its uniforms <dir>/cb.bin; alpha stored as the shader's o_col0.a
			int m_altFrame = -1, m_altDraw = -1;
			std::string m_altDir;
			SDL_GPUShader* m_altVS = nullptr;
			SDL_GPUShader* m_altFS[2] = {};
			SDL_GPUGraphicsPipeline* m_altPipe[2] = {};
			u32 m_flipY = 1; // DrawVS::flip_y: 0 on Vulkan (an unflipped viewport), 1 elsewhere
			std::vector<unsigned char> m_altCb, m_altVcb; // vcb.bin present: vs.spv is the GS's own tfx VS (its cb0, GSVertex's 7 attributes, an unflipped viewport)
			SDL_GPUShader* FileShader(const std::string& path, SDL_GPUShaderStage stage, u32 samplers, u32 uniforms);
			u32 ReadPixel(SDL_GPUTexture* t); // dev: KAMITE_GPU_ALT=...,tri: the traced pixel of a target (colour or depth), 4 bytes
			std::vector<SDL_GPUGraphicsPipeline*> m_drawPipes;
			SDL_GPUGraphicsPipeline* m_scrPipes[P_COUNT] = {};
			SDL_GPUGraphicsPipeline* m_stretch = nullptr; // a target loaded from GS memory, or written back into it: the texels as they are
			std::map<u8, SDL_GPUSampler*> m_samplers;
			SDL_GPUSampler* m_linear = nullptr;
			SDL_GPUSampler* m_point = nullptr;
			SDL_GPUGraphicsPipeline* m_depthRead = nullptr; // step 4, A: ps_convert_depth32_32bits into a 1x R32_UINT texture
			// step 4 C: the frame's last passes (post.glsl: Shade Boost, FXAA)
			SDL_GPUGraphicsPipeline* m_post[2] = {};
			SDL_GPUTexture* m_postTex[2] = {}; // Shade Boost's, and FXAA's after it
			int m_postW = 0, m_postH = 0;
			void Rescale();
			float m_nextScale = 1.0f; // the Internal Resolution asked for (Rescale)
			bool PostPasses(SDL_GPUTexture* from, int ow, int oh, SDL_GPUTexture*& out);
			void StretchOver(SDL_GPURenderPass* rp, float dz, float dw, int tw, int th); // DrawStretchRect (0, 0, 1, 1) onto (0, 0, dz, dw)
			// The sun flare's questions the graphics card hasn't answered yet, oldest first
			struct SunAsk
			{
				u32 question = 0;
				SDL_GPUTexture* tex = nullptr;
				SDL_GPUTransferBuffer* tb = nullptr;
				SDL_GPUFence* fence = nullptr;
			};
			std::deque<SunAsk> m_suns;
			SDL_GPUTexture* m_null = nullptr;
			SDL_GPUBuffer* m_vbuf = nullptr;
			SDL_GPUBuffer* m_ibuf = nullptr;
			u32 m_vcap = 0, m_icap = 0;
			SDL_GPUTransferBuffer* m_up = nullptr;
			u32 m_upcap = 0;
			SDL_GPUTextureFormat m_depthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

			// the world: the GS memory, palette, the transfer under way
			kamite::tex::Memory m_mem;
			kamite::tex::Clut m_clut;
			u64 m_blit = 0, m_pos = 0, m_reg = 0;
			int m_tx = 0, m_ty = 0, m_total = 0, m_done = 0;
			bool m_writing = false;

			// the targets (by their GS base block, colour or depth) and the screen effects' images
			std::map<std::pair<u32, bool>, Target> m_targets;
			SDL_GPUTexture* m_small[3] = {};
			SDL_GPUTexture* m_glow[2] = {};
			SDL_GPUTexture* m_depthTable = nullptr;
			SDL_GPUTexture* m_toneTable = nullptr;
			std::vector<u32> m_depthTableContent, m_toneTableContent;
			SDL_GPUTexture* m_haze = nullptr;
			SDL_GPUTexture* m_zoom = nullptr;
			SDL_GPUTexture* m_movie = nullptr;
			int m_movieW = 0, m_movieH = 0;
			std::vector<u32> m_movieContent;
			std::vector<ScrPC> m_puffs;
			SDL_GPUTexture* m_under = nullptr;
			SDL_GPUTexture* m_copy = nullptr; // a copy of the picture (tone, haze)

			// the textures, as step 1's (compat/NativeTextures.cpp OwnSource): one GPU texture per name (PCSX2's hash cache key: its
			// content), and per draw-side identity (TEX0's shape, the region, TEXA where it counts, the palette) the name last made
			// for it with the newest stamp of the blocks it read: unchanged blocks, no new hash; unused for 30 fields: out
			struct SlotKey
			{
				u64 tex0, region, texa, clut;
				bool operator<(const SlotKey& o) const
				{
					return std::tie(tex0, region, texa, clut) < std::tie(o.tex0, o.region, o.texa, o.clut);
				}
			};
			struct Slot
			{
				kamite::tex::Key key;
				u32 stamp = 0;
			};
			std::map<SlotKey, Slot> m_slots;
			std::unordered_map<kamite::tex::Key, std::unique_ptr<CachedTexture>, kamite::tex::KeyHasher> m_textures;
			u64 m_namesReused = 0, m_namesHashed = 0, m_textureHits = 0, m_texturesAged = 0;
			std::vector<CachedTexture*> m_uploads;
			CachedTexture* m_lastTex = nullptr;
			// God Hand's buffers read as textures (buffers.h kViews, the planner's): a copy of the buffer's target region, made again
			// only when the target was written since (Target::gen)
			struct View
			{
				CachedTexture ct;
				SDL_GPUTexture* from_tex = nullptr;
				u64 gen = ~0ull;
			};
			std::map<u64, View> m_views;
			bool m_lastView = false; // the last TextureFor was served by a view (the tripwire's "textures over a drawn target" skips it)
			u64 m_viewsMade = 0, m_viewCopies = 0, m_viewReads = 0;
			u64 m_genNext = 0; // Target::gen's source (one count for every target: a remade target never repeats a gen)
			void ReleaseViews();
			// the textures the GS replaces and this renderer drew without a replacement (K, Dec 12: such pictures are counted apart;
			// since step 4 B this renderer draws the replacements itself, so only a missing one counts: 0 expected): the last frame a
			// draw named one; per picture: one was named within its frame or the
			// four before (cloud: a prompt's last picture comes 3 vsyncs after its draw at 30 (Azel pummel), 4 at 60 (Conchita
			// 1076)), or the shown picture carries one: the screen ops that read the last shown picture (the motion blur, a fan or
			// zoom of it) carry it on frame after frame (cloud, pickup at 30: a prompt's ghost in the motion blur for 183 pictures, 1 level apart at the end, then
			// equal: the blur's rounding lets it die out while the blur goes on, so the carry ends 300 vsyncs after the last draw
			// that named one). m_picTaint: the picture being drawn has one (a draw named it, or an op read a shown picture that
			// has); m_shownTaint: the shown picture has one (Show hands it over); a Clear starts a picture without
			bool m_picTaint = false, m_shownTaint = false;
			int64_t m_replacedFrame = -100;
			std::vector<u8> m_picReplaced;
			// step 4 B: the replacement textures (packs, the port's own images) as PCSX2 loads them; the GPU's BC support; the
			// textures whose mip chain is made after their upload; the list's settings waiting for their vsync (K_OPTION)
			kamite::tex::replace::Loader m_repl;
			bool m_bc13 = true, m_bc7 = true;
			u64 m_replGen = 0;
			std::vector<CachedTexture*> m_genMips;
			std::vector<std::pair<std::string, std::string>> m_live;
			bool m_liveOwned = false; // the list set crunchy / trilinear / anisotropy (SetSettings keeps them)
			u64 m_hdMade = 0, m_hdBytes = 0, m_hdDecoded = 0, m_hdNotDrawn = 0, m_liveApplied = 0, m_livePurges = 0;
			void ApplyLive();
			void DropTextures();
			void DropMadeWithout(const kamite::tex::replace::Name& n); // the textures of that name made without its replacement
			void GenerateMips();
			bool MakeHd(CachedTexture& ct, const kamite::tex::replace::Image& img);
			SDL_GPUShaderFormat m_shaderFormat = SDL_GPU_SHADERFORMAT_SPIRV;

			// the open segment
			Target* m_segRt = nullptr;
			Target* m_segDs = nullptr;
			std::vector<QueuedDraw> m_draws;
			std::vector<Vtx> m_verts;
			std::vector<u16> m_idx;

			Planner m_planner;
			Plan m_plan;
			std::vector<Vertex> m_kicks;
			u8 m_cls = 0; // the draw's primitive class (K_DRAW: 2 triangle), for MakeDraw
			Settings m_set;
			u32 m_frame = 0; // vsyncs

			// the digest: per vsync {frame, kind, sum1, sum2}; downloads in flight
			struct Pending
			{
				u32 frame;
				SDL_GPUTransferBuffer* tb;
				SDL_GPUFence* fence;
				int w, h;
				bool post = false; // step 4 C: the second digest's (after Shade Boost / FXAA)
			};
			std::deque<Pending> m_pending;
			std::vector<std::array<u32, 4>> m_pic;
			std::vector<std::array<u32, 4>> m_postPic; // step 4 C: kind 4 = neither pass ran (the first digest's picture)
			std::vector<u32> m_dumpFrames;
			std::string m_base;
			Counts m_n;
			struct GapSeen
			{
				u32 frame;
				u8 programs;
				ps2x::gs::frame::State st;
			};
			std::vector<GapSeen> m_gapSeen[G_COUNT]; // the first draws of each gap (render.txt "gpu gap")
			u64 m_left[LEFT_COUNT] = {};
			u64 m_outside[OUT_COUNT] = {};
			// the family table's tripwire (census_table.h): draws outside it, and the first few fields / values with their counts
			u64 m_census = 0;
			std::vector<std::pair<std::string, u64>> m_censusSeen;
			void LeftOut(Left k, const char* what);
			void OutsideCensus(const ps2x::gs::frame::State& st, u32 types, int programs); // the family table (census_table.h)
			void OutsideModel(Outside k, const char* what);
			// a buffer rectangle's blocks against every target (ever: anything it holds; else what's drawn since its write back)
			bool OverTarget(u32 bp, u32 bw, u32 psm, int x, int y, int w, int h, bool loaded);
			std::string m_firstError;

			// helpers
			SDL_GPUShader* Shader(const char* name, SDL_GPUShaderStage stage, u32 samplers, u32 uniforms);
			bool MakePipelines();
			SDL_GPUSampler* Sampler(u8 key);
			Target& TargetAt(u32 tbp0, bool depth, int uw, int uh);
			Target* FindTarget(u32 tbp0, bool depth);
			Target& Buffer(u32 page, bool depth); // God Hand's buffer at a page of buffers.h: always there
			void LoadBuffers();
			void Cmd();
			void Submit(bool wait, bool flush = true);
			void Flush();
			void Upload(SDL_GPUCopyPass* cp);
			void UploadHd(SDL_GPUCopyPass* cp, CachedTexture& t);
			void Draw(const Plan& plan);
			void DrawParts(const Plan& plan, Target& rt, Target* ds, CachedTexture* tex);
			void Screen(const u8* data, u32 bytes);
			void BetweenFrames(const NativeScreenOp& op);
			void MakeDraw(const State& st, u8 programs); // the list's draw in m_kicks
			void Effect(const NativeScreenOp& op);
			void Movie(const NativeScreenOp& op, const u8* pixels, size_t size);
			void ScrDraw(ScrPass pass, SDL_GPUTexture* dst, int w, int h, SDL_GPUTexture* a, SDL_GPUTexture* b, SDL_GPUTexture* table,
				const ScrPC& pc, SDL_GPUTexture* c = nullptr, const int* part = nullptr, size_t count = 0, SDL_GPUTexture* depth = nullptr,
				bool clear_first = false);
			SDL_GPUTexture* Scratch(SDL_GPUTexture*& t, int w, int h, bool hdr);
			SDL_GPUTexture* Table(SDL_GPUTexture*& t, std::vector<u32>& content, const u32* table);
			void UploadTexels(SDL_GPUTexture* tex, int x, int y, int w, int h, const u32* texels);
			void CopyRect(SDL_GPUTexture* from, SDL_GPUTexture* to, int x0, int y0, int x1, int y1, int dx, int dy);
			void ClearTarget(SDL_GPUTexture* tex, bool depth, u32 colour, float z);
			void LoadTarget(Target& t, const u32* texels);
			void VSync(const u64* regs);
			void Collect(bool all);
			Planner::TexInfo TextureFor(u64 tex0, u64 texa, u64 clamp);
			static Planner::TexInfo TexQuery(void* user, u64 tex0, u64 texa, u64 clamp)
			{
				return static_cast<Renderer*>(user)->TextureFor(tex0, texa, clamp);
			}
			void Transfer(u64 blit, u64 pos, u64 reg, u8 dir);
			void AskSun(u32 question);
			// the swap's step 5 item 4, stage A: a target's rectangle (unscaled, inside its dirty one) written back into GS memory as
			// GSTextureCache::Read does; the w x h rectangle of a target downloaded through a pass (StretchRect, nearest, 1x)
			bool StartDownload(Target& t, SDL_GPUGraphicsPipeline* pipe, SDL_GPUTextureFormat fmt, int x, int y, int w, int h, SDL_GPUTexture*& tmp, SDL_GPUTransferBuffer*& tb);
			bool DownloadTarget(Target& t, SDL_GPUGraphicsPipeline* pipe, SDL_GPUTextureFormat fmt, int x, int y, int w, int h, std::vector<u32>& out);
			void WriteBack(u32 tbp0, Target& t);
			void MarkWritten(SDL_GPUTexture* tex); // a target written outside a draw (screen ops, clears, copies): all of it drawn since
		public:
			void Snapshot(std::vector<u8>& out); // a save state's GS memory: every target written back, then the memory (stage A)
		private:
			void Image(const u8* data, u32 bytes);
			void Error(const std::string& e)
			{
				if (m_firstError.empty())
					m_firstError = e;
			}
		};

		// ---------------------------------------------------------------------------------------------------------------
		SDL_GPUShader* Renderer::Shader(const char* name, SDL_GPUShaderStage stage, u32 samplers, u32 uniforms)
		{
			const ShaderBlob* b = FindShader(name);
			if (!b)
			{
				Error(std::string("no shader ") + name);
				return nullptr;
			}
			SDL_GPUShaderCreateInfo ci = {};
			const bool dxbc = m_shaderFormat == SDL_GPU_SHADERFORMAT_DXBC;
			ci.code_size = dxbc ? b->dxbc_size : b->size;
			ci.code = dxbc ? b->dxbc : b->data;
			ci.entrypoint = "main";
			ci.format = m_shaderFormat;
			ci.stage = stage;
			ci.num_samplers = samplers;
			ci.num_uniform_buffers = uniforms;
#if KAMITE_GLES
			if (m_shaderFormat == SDL_GPU_SHADERFORMAT_PRIVATE) // the GLES back end: GLSL ES 3.00 and its names by slot
			{
				ci.code = reinterpret_cast<const Uint8*>(b->gles);
				ci.code_size = std::strlen(b->gles);
				ci.props = SDL_CreateProperties();
				SDL_SetStringProperty(ci.props, KAMITE_GL_PROP_SHADER_UNIFORM_BLOCKS, b->gles_blocks);
				SDL_SetStringProperty(ci.props, KAMITE_GL_PROP_SHADER_SAMPLERS, b->gles_samplers);
			}
#endif
			SDL_GPUShader* s = SDL_CreateGPUShader(m_dev, &ci);
			if (ci.props)
				SDL_DestroyProperties(ci.props);
			if (!s)
				Error(std::string("shader ") + name + ": " + SDL_GetError());
			return s;
		}

		// A draw pipeline of the closed key (swap-plan.md "Step 3 grilled" Q10)
		bool Renderer::MakeDrawPipeline(const DrawKey& k, SDL_GPUShader* vs, SDL_GPUShader* fs, SDL_GPUGraphicsPipeline** out)
		{
			// the vertex: PCSX2's GSVertex (draw_plan.h Vtx)
			SDL_GPUVertexBufferDescription vb = {};
			vb.slot = 0;
			vb.pitch = sizeof(Vtx);
			vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
			const SDL_GPUVertexAttribute attrs[] = {
				{0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 0},        // ST
				{1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, 8},        // RGBA
				{2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 12},        // Q
				{3, 0, SDL_GPU_VERTEXELEMENTFORMAT_USHORT2, 16},      // XY
				{4, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT, 20},         // Z
				{5, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, 28},  // FOG
			};
			const SDL_GPUVertexAttribute gsAttrs[] = {
				{0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 0}, {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, 8}, {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 12},
				{3, 0, SDL_GPU_VERTEXELEMENTFORMAT_USHORT2, 16}, {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT, 20}, {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_USHORT2, 24},
				{6, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, 28}}; // dev: KAMITE_GPU_ALT with the GS's own VS
			const bool gsVs = out && !m_altVcb.empty();
			const u32 wd = k.write_depth, cm = k.colour, fb = k.blend, zt = k.ztst, zwe = k.zwe;
			SDL_GPUColorTargetDescription ctd = {};
			ctd.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
			SDL_GPUColorTargetBlendState& bs = ctd.blend_state;
			bs.enable_color_write_mask = true;
			bs.color_write_mask = cm == CM_MASK0 ? 0 :
								  cm == CM_RGB	? (SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B) :
												  (SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A);
			bs.color_blend_op = SDL_GPU_BLENDOP_ADD;
			bs.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
			bs.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
			bs.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
			bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
			bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
			bs.enable_blend = fb != FB_OFF;
			switch (fb)
			{
				case FB_MIX_ONE:
				case FB_MIX_CONST:
					bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
					bs.src_alpha_blendfactor = fb == FB_MIX_CONST ? SDL_GPU_BLENDFACTOR_CONSTANT_COLOR : SDL_GPU_BLENDFACTOR_ONE;
					break;
				case FB_ADD:
					bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
					break;
				case FB_MUL:
					bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
					bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
					break;
				case FB_SUB:
					bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
					bs.color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
					break;
				case FB_DARK_ONE:
				case FB_DARK_CONST:
					bs.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
					bs.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
					bs.src_alpha_blendfactor = fb == FB_DARK_CONST ? SDL_GPU_BLENDFACTOR_CONSTANT_COLOR : SDL_GPU_BLENDFACTOR_ONE;
					break;
				default:
					break;
			}
			if (out) // dev (KAMITE_GPU_ALT): the shader's own o_col0.a stored, as the GS's dual-source pipeline stores it
			{
				bs.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
				bs.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
			}
			SDL_GPUGraphicsPipelineCreateInfo pi = {};
			pi.vertex_shader = vs ? vs : m_drawVS;
			pi.fragment_shader = fs ? fs : m_drawFS[wd];
			pi.vertex_input_state.vertex_buffer_descriptions = &vb;
			pi.vertex_input_state.num_vertex_buffers = 1;
			pi.vertex_input_state.vertex_attributes = gsVs ? gsAttrs : attrs;
			pi.vertex_input_state.num_vertex_attributes = gsVs ? 7 : 6;
			pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
			pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
			pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
			pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_CLOCKWISE;
			pi.rasterizer_state.enable_depth_clip = true; // PCSX2's pipelines: depthClampEnable off
			pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
			// the hybrid's SetDepthState(ztst != ALWAYS || zwe, zwe, op)
			const bool no_depth = zt == kZtstNoDepth;
			pi.depth_stencil_state.enable_depth_test = !no_depth && (zt != ZTST_ALWAYS || zwe);
			pi.depth_stencil_state.enable_depth_write = !no_depth && zwe != 0;
			pi.depth_stencil_state.compare_op = zt == ZTST_GEQUAL	? SDL_GPU_COMPAREOP_GREATER_OR_EQUAL :
												zt == ZTST_GREATER ? SDL_GPU_COMPAREOP_GREATER :
																	  SDL_GPU_COMPAREOP_ALWAYS;
			pi.target_info.color_target_descriptions = &ctd;
			pi.target_info.num_color_targets = 1;
			pi.target_info.depth_stencil_format = m_depthFormat;
			pi.target_info.has_depth_stencil_target = !no_depth;
			SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(m_dev, &pi);
			if (!p)
			{
				Error(std::string("draw pipeline: ") + SDL_GetError());
				return false;
			}
			(out ? *out : m_drawPipes[k.Index()]) = p;
			return true;
		}

		u32 Renderer::ReadPixel(SDL_GPUTexture* t)
		{
			u32 v = 0;
			Cmd();
			SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, 4, 0};
			SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			SDL_GPUTextureRegion src = {t, 0, 0, static_cast<u32>(m_traceX), static_cast<u32>(m_traceY), 0, 1, 1, 1};
			SDL_GPUTextureTransferInfo dst = {tb, 0, 1, 1};
			SDL_DownloadFromGPUTexture(cp, &src, &dst);
			SDL_EndGPUCopyPass(cp);
			Submit(true, false);
			std::memcpy(&v, SDL_MapGPUTransferBuffer(m_dev, tb, false), 4);
			SDL_UnmapGPUTransferBuffer(m_dev, tb);
			SDL_ReleaseGPUTransferBuffer(m_dev, tb);
			return v;
		}

		SDL_GPUShader* Renderer::FileShader(const std::string& path, SDL_GPUShaderStage stage, u32 samplers, u32 uniforms)
		{
			std::vector<unsigned char> code;
			if (std::FILE* f = std::fopen(path.c_str(), "rb"))
			{
				std::fseek(f, 0, SEEK_END);
				code.resize(static_cast<size_t>(std::ftell(f)));
				std::fseek(f, 0, SEEK_SET);
				code.resize(std::fread(code.data(), 1, code.size(), f));
				std::fclose(f);
			}
			if (code.empty())
			{
				std::fprintf(stderr, "[gpu] alt: can't read %s\n", path.c_str());
				return nullptr;
			}
			SDL_GPUShaderCreateInfo ci = {};
			ci.code_size = code.size();
			ci.code = code.data();
			ci.entrypoint = "main";
			ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
			ci.stage = stage;
			ci.num_samplers = samplers;
			ci.num_uniform_buffers = uniforms;
			SDL_GPUShader* s = SDL_CreateGPUShader(m_dev, &ci);
			if (!s)
				std::fprintf(stderr, "[gpu] alt: shader %s: %s\n", path.c_str(), SDL_GetError());
			return s;
		}

		bool Renderer::MakePipelines()
		{
			m_drawVS = Shader("draw_vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
			m_drawFS[0] = Shader("draw_frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
			m_drawFS[1] = Shader("draw_frag_depth", SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
			if (!m_drawVS || !m_drawFS[0] || !m_drawFS[1])
				return false;
			m_drawPipes.assign(kDrawKeys, nullptr);
			const auto t0 = std::chrono::steady_clock::now();
			u32 made = 0;
			for (u32 wd = 0; wd < 2; wd++)
				for (u32 cm = 0; cm < CM_COUNT; cm++)
					for (u32 fb = 0; fb < FB_COUNT; fb++)
						for (u32 zt = kZtstNoDepth; zt <= ZTST_GREATER; zt++)
							for (u32 zwe = 0; zwe < 2; zwe++)
							{
								if (cm == CM_MASK0 && fb != FB_OFF)
									continue;
								if (zt == kZtstNoDepth && (wd || zwe)) // no depth target: neither tested nor written
									continue;
								DrawKey k;
								k.write_depth = static_cast<u8>(wd), k.colour = static_cast<u8>(cm), k.blend = static_cast<u8>(fb);
								k.ztst = static_cast<u8>(zt), k.zwe = static_cast<u8>(zwe);
								if (!MakeDrawPipeline(k))
									return false;
								++made;
							}
			// the screen effects
			const char* vnames[] = {"screen_vert", "screen_fan_vert", "screen_square_vert", "screen_zoom_vert", "screen_picture_fan_vert",
				"screen_fill_vert"};
			SDL_GPUShader* vs[6] = {};
			for (int i = 0; i < 6; i++)
				if (!(vs[i] = Shader(vnames[i], SDL_GPU_SHADERSTAGE_VERTEX, 0, 1)))
					return false;
			for (u32 i = 0; i < P_COUNT; i++)
			{
				const ScrPassInfo& p = kScrPasses[i];
				SDL_GPUShader* fs = Shader(p.frag, SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 1);
				if (!fs)
					return false;
				SDL_GPUColorTargetDescription ctd = {};
				ctd.format = p.hdr ? SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				SDL_GPUColorTargetBlendState& bs = ctd.blend_state;
				const SDL_GPUColorComponentFlags rgb = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
				bs.enable_blend = p.over || p.add;
				bs.src_color_blendfactor = p.over ? SDL_GPU_BLENDFACTOR_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE;
				bs.dst_color_blendfactor = p.over ? SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA : SDL_GPU_BLENDFACTOR_ONE;
				bs.color_blend_op = SDL_GPU_BLENDOP_ADD;
				bs.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
				bs.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
				bs.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
				bs.enable_color_write_mask = true;
				bs.color_write_mask = (p.over || p.add) ? rgb : (rgb | SDL_GPU_COLORCOMPONENT_A);
				SDL_GPUGraphicsPipelineCreateInfo pi = {};
				pi.vertex_shader = i == P_HAZE_PUFF ? vs[1] : i == P_HAZE ? vs[2] : i >= P_FILL ? vs[5] : i >= P_FAN ? vs[4] :
								   (i == P_ZOOM || i == P_ZOOM_ADD) ? vs[3] : vs[0];
				pi.fragment_shader = fs;
				pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
				pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
				pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
				pi.rasterizer_state.front_face = SDL_GPU_FRONTFACE_CLOCKWISE;
				pi.rasterizer_state.enable_depth_clip = true;
				pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
				if (i >= P_FAN)
				{
					pi.depth_stencil_state.enable_depth_test = true;
					pi.depth_stencil_state.enable_depth_write = i >= P_FILL;
					pi.depth_stencil_state.compare_op = i < P_FILL ? SDL_GPU_COMPAREOP_GREATER_OR_EQUAL : SDL_GPU_COMPAREOP_ALWAYS;
					pi.target_info.depth_stencil_format = m_depthFormat;
					pi.target_info.has_depth_stencil_target = true;
				}
				pi.target_info.color_target_descriptions = &ctd;
				pi.target_info.num_color_targets = 1;
				m_scrPipes[i] = SDL_CreateGPUGraphicsPipeline(m_dev, &pi);
				SDL_ReleaseGPUShader(m_dev, fs);
				if (!m_scrPipes[i])
				{
					Error(std::string("screen pipeline ") + p.frag + ": " + SDL_GetError());
					return false;
				}
				++made;
			}
			for (SDL_GPUShader* s : vs)
				SDL_ReleaseGPUShader(m_dev, s);
			{
				SDL_GPUShader* cv = Shader("convert_vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
				if (!cv)
					return false;
				SDL_GPUColorTargetDescription ctd = {};
				ctd.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				SDL_GPUGraphicsPipelineCreateInfo pi = {};
				pi.vertex_shader = cv;
				pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
				pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
				pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
				pi.rasterizer_state.enable_depth_clip = true;
				pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
				pi.target_info.color_target_descriptions = &ctd;
				pi.target_info.num_color_targets = 1;
				// Target::Update's stretch (GSDeviceVK::DoMultiStretchRects: a triangle strip of four vertices)
				SDL_GPUShader* sv = Shader("convert_stretch_vert", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
				if (!sv)
					return false;
				SDL_GPUGraphicsPipelineCreateInfo si = pi;
				si.vertex_shader = sv;
				si.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
				{
					SDL_GPUShader* rf = Shader("convert_stretch_copy", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
					if (!rf)
						return false;
					si.fragment_shader = rf;
					m_stretch = SDL_CreateGPUGraphicsPipeline(m_dev, &si);
					SDL_ReleaseGPUShader(m_dev, rf);
				}
				{
					// step 4, A: the depth read back's pass (GSTextureCache::Read: StretchRect, nearest, into a 1x integer target)
					SDL_GPUShader* df = Shader("convert_depth_uint", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
					if (!df)
						return false;
					SDL_GPUColorTargetDescription dt = {};
					dt.format = SDL_GPU_TEXTUREFORMAT_R32_UINT;
					SDL_GPUGraphicsPipelineCreateInfo di = si;
					di.fragment_shader = df;
					di.target_info.color_target_descriptions = &dt;
					m_depthRead = SDL_CreateGPUGraphicsPipeline(m_dev, &di);
					SDL_ReleaseGPUShader(m_dev, df);
					if (!m_depthRead)
					{
						Error(std::string("depth read pipeline: ") + SDL_GetError());
						return false;
					}
					++made;
				}
				{
					// step 4 C: Shade Boost and FXAA (GSDeviceVK's m_shadeboost_pipeline / m_fxaa_pipeline: DrawStretchRect into an
					// RGBA8 target, no blend)
					static const char* const kPost[2] = {"post_shadeboost", "post_fxaa"};
					for (int i = 0; i < 2; i++)
					{
						SDL_GPUShader* f = Shader(kPost[i], SDL_GPU_SHADERSTAGE_FRAGMENT, 1, i == 0 ? 1 : 0);
						if (!f)
							return false;
						SDL_GPUGraphicsPipelineCreateInfo pp = si;
						pp.fragment_shader = f;
						m_post[i] = SDL_CreateGPUGraphicsPipeline(m_dev, &pp);
						SDL_ReleaseGPUShader(m_dev, f);
					}
					static const char* const kNames[2] = {"shade boost", "fxaa"};
					for (int i = 0; i < 2; i++)
					{
						if (!m_post[i])
						{
							Error(std::string(kNames[i]) + " pipeline: " + SDL_GetError());
							return false;
						}
					}
					made += 2;
				}
				SDL_ReleaseGPUShader(m_dev, sv);
				SDL_ReleaseGPUShader(m_dev, cv);
				if (!m_stretch)
				{
					Error(std::string("convert pipeline: ") + SDL_GetError());
					return false;
				}
				made += 4;
			}
			m_n.ms_start = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			std::fprintf(stderr, "[gpu] %u pipelines built at start in %.0f ms\n", made, m_n.ms_start);
			return true;
		}

		// PCSX2's GSDeviceVK::GetSampler for a SamplerSelector key
		SDL_GPUSampler* Renderer::Sampler(u8 key)
		{
			if (auto it = m_samplers.find(key); it != m_samplers.end())
				return it->second;
			const bool tau = key & 1, tav = key & 2, biln = key & 4, lodclamp = key & 0x40;
			const u32 triln = (key >> 3) & 7;
			const bool min_linear = triln < 2 ? biln : triln >= 4;
			const bool mip_linear = triln == 3 || triln == 5;
			const bool use_mips = triln >= 2;
			SDL_GPUSamplerCreateInfo ci = {};
			ci.mag_filter = biln ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
			ci.min_filter = min_linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
			ci.mipmap_mode = mip_linear ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
			ci.address_mode_u = tau ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
			ci.address_mode_v = tav ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
			ci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
			ci.max_anisotropy = 1.0f;
			ci.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
			ci.min_lod = 0.0f;
			ci.max_lod = (lodclamp || !use_mips) ? 0.25f : 1000.0f;
			SDL_GPUSampler* s = SDL_CreateGPUSampler(m_dev, &ci);
			m_samplers[key] = s;
			return s;
		}

		Target* Renderer::FindTarget(u32 tbp0, bool depth)
		{
			auto it = m_targets.find({tbp0, depth});
			return it == m_targets.end() ? nullptr : &it->second;
		}

		Target& Renderer::TargetAt(u32 tbp0, bool depth, int uw, int uh)
		{
			Target& t = m_targets[{tbp0, depth}];
			const int w = static_cast<int>(std::ceil(static_cast<float>(uw) * m_set.scale));
			const int h = static_cast<int>(std::ceil(static_cast<float>(uh) * m_set.scale));
			if (!t.tex)
			{
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = depth ? m_depthFormat : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (depth ? SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET : SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
				ci.width = static_cast<u32>(w);
				ci.height = static_cast<u32>(h);
				ci.layer_count_or_depth = 1;
				ci.num_levels = 1;
				t.tex = SDL_CreateGPUTexture(m_dev, &ci);
				t.w = w, t.h = h, t.uw = uw, t.uh = uh, t.depth = depth;
				ClearTarget(t.tex, depth, 0u, 0.0f);
				t.gen = ++m_genNext;
				t.drawn = t.held = false;
			}
			return t;
		}

		// God Hand's buffers exist for as long as the game runs: made at the table's size on first use, 0 all over as the PS2's memory
		// at boot
		Target& Renderer::Buffer(u32 page, bool depth)
		{
			int uw = 0, uh = 0;
			Planner::BufferSize(page * 32u, depth, 8u, &uw, &uh);
			return TargetAt(page * 32u, depth, uw, uh);
		}

		// A save state's memory is in (K_MEMORY): the buffers take their bytes from it, as the game reads each before it draws it again:
		// - the shown picture: on the screen until the next show; the haze, blur and zoom layers read it in the frame (kScreenLastPicture)
		// - the frame: the next show copies it to the shown picture (packet 0x752D80, sent by the main loop 0x30AEC8 or the vblank handler
		//   0x30B148) before sceGsSwapDBuff (0x30CAA0) clears it
		// - the depth: func_002F1758 (the main loop's end, 0x30B080) reads a few pixels back to see whether something hides an effect;
		//   until something is drawn nothing hides or shows it (AskSun). Every draw and pass that tests it comes after the clear (0x30AF30,
		//   then the frame's chain 0x30AF48): its texture starts at 0
		// The glow's and the haze's pages are written before they're read, in the packets that read them.
		void Renderer::LoadBuffers()
		{
			for (const u32 page : {0x000u, 0x070u})
			{
				Target& t = Buffer(page, false);
				std::vector<u32> px(static_cast<size_t>(t.uw) * static_cast<size_t>(t.uh));
				for (int y = 0; y < t.uh; y++)
					for (int x = 0; x < t.uw; x++)
						px[static_cast<size_t>(y) * static_cast<size_t>(t.uw) + static_cast<size_t>(x)] =
							m_mem.Texel(kamite::tex::PSM_CT32, page * 32u, 8u, static_cast<u32>(x), static_cast<u32>(y));
				LoadTarget(t, px.data());
			}
			Target& depth = Buffer(0x0F8u, true);
			ClearTarget(depth.tex, true, 0u, 0.0f);
			depth.drawn = depth.held = false;
		}

		// step 4 D: the shown picture (after Shade Boost / FXAA) copied for the host thread's present (defined after Shared)
		void PublishShown(SDL_GPUDevice* dev, SDL_GPUCommandBuffer*& cmd, SDL_GPUTexture* from, int w, int h, int nw, int nh, u32 lines);

		void Renderer::Cmd()
		{
			if (!m_cmd)
				m_cmd = SDL_AcquireGPUCommandBuffer(m_dev);
		}

		void Renderer::Submit(bool wait, bool flush)
		{
			if (flush)
				Flush();
			if (!m_cmd)
				return;
			if (wait)
			{
				SDL_GPUFence* f = SDL_SubmitGPUCommandBufferAndAcquireFence(m_cmd);
				if (f)
				{
					SDL_WaitForGPUFences(m_dev, true, &f, 1);
					SDL_ReleaseGPUFence(m_dev, f);
				}
			}
			else
				SDL_SubmitGPUCommandBuffer(m_cmd);
			m_cmd = nullptr;
		}

		void Renderer::ClearTarget(SDL_GPUTexture* tex, bool depth, u32 colour, float z)
		{
			MarkWritten(tex);
			Flush();
			Cmd();
			if (depth)
			{
				SDL_GPUDepthStencilTargetInfo di = {};
				di.texture = tex;
				di.clear_depth = z;
				di.load_op = SDL_GPU_LOADOP_CLEAR;
				di.store_op = SDL_GPU_STOREOP_STORE;
				di.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
				di.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
				SDL_EndGPURenderPass(SDL_BeginGPURenderPass(m_cmd, nullptr, 0, &di));
			}
			else
			{
				SDL_GPUColorTargetInfo ci = {};
				ci.texture = tex;
				ci.clear_color = {static_cast<float>(colour & 0xFF) / 255.0f, static_cast<float>((colour >> 8) & 0xFF) / 255.0f,
					static_cast<float>((colour >> 16) & 0xFF) / 255.0f, static_cast<float>(colour >> 24) / 255.0f};
				ci.load_op = SDL_GPU_LOADOP_CLEAR;
				ci.store_op = SDL_GPU_STOREOP_STORE;
				SDL_EndGPURenderPass(SDL_BeginGPURenderPass(m_cmd, &ci, 1, nullptr));
			}
		}

		void Renderer::UploadTexels(SDL_GPUTexture* tex, int x, int y, int w, int h, const u32* texels)
		{
			Flush();
			Cmd();
			const u32 bytes = static_cast<u32>(w) * static_cast<u32>(h) * 4u;
			SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes, 0};
			SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
			void* p = SDL_MapGPUTransferBuffer(m_dev, tb, false);
			std::memcpy(p, texels, bytes);
			SDL_UnmapGPUTransferBuffer(m_dev, tb);
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			SDL_GPUTextureTransferInfo src = {tb, 0, static_cast<u32>(w), static_cast<u32>(h)};
			SDL_GPUTextureRegion dst = {tex, 0, 0, static_cast<u32>(x), static_cast<u32>(y), 0, static_cast<u32>(w), static_cast<u32>(h), 1};
			SDL_UploadToGPUTexture(cp, &src, &dst, false);
			SDL_EndGPUCopyPass(cp);
			SDL_ReleaseGPUTransferBuffer(m_dev, tb);
		}

		void Renderer::CopyRect(SDL_GPUTexture* from, SDL_GPUTexture* to, int x0, int y0, int x1, int y1, int dx, int dy)
		{
			if (x1 <= x0 || y1 <= y0)
				return;
			MarkWritten(to);
			Flush();
			Cmd();
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			SDL_GPUTextureLocation s = {from, 0, 0, static_cast<u32>(x0), static_cast<u32>(y0), 0};
			SDL_GPUTextureLocation d = {to, 0, 0, static_cast<u32>(dx), static_cast<u32>(dy), 0};
			SDL_CopyGPUTextureToTexture(cp, &s, &d, static_cast<u32>(x1 - x0), static_cast<u32>(y1 - y0), 1, false);
			SDL_EndGPUCopyPass(cp);
		}

		SDL_GPUTexture* Renderer::Scratch(SDL_GPUTexture*& t, int w, int h, bool hdr)
		{
			if (!t)
			{
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = hdr ? SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
				ci.width = static_cast<u32>(w), ci.height = static_cast<u32>(h);
				ci.layer_count_or_depth = 1, ci.num_levels = 1;
				t = SDL_CreateGPUTexture(m_dev, &ci);
			}
			return t;
		}

		SDL_GPUTexture* Renderer::Table(SDL_GPUTexture*& t, std::vector<u32>& content, const u32* table)
		{
			if (!t)
			{
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
				ci.width = 256, ci.height = 1, ci.layer_count_or_depth = 1, ci.num_levels = 1;
				t = SDL_CreateGPUTexture(m_dev, &ci);
			}
			else if (content.size() == 256 && std::memcmp(content.data(), table, 1024) == 0)
				return t;
			UploadTexels(t, 0, 0, 256, 1, table);
			content.assign(table, table + 256);
			return t;
		}

		// A buffer's PS2 pixels (its whole unscaled size) into its texture, the alpha byte as it is: scaled up bilinear, 1x as they are.
		// Memory and texture hold the same then: nothing to write back
		void Renderer::LoadTarget(Target& t, const u32* texels)
		{
			const int w = t.uw, h = t.uh;
			t.gen = ++m_genNext;
			t.drawn = false, t.held = true;
			SDL_GPUTextureCreateInfo ci = {};
			ci.type = SDL_GPU_TEXTURETYPE_2D;
			ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
			ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
			ci.width = static_cast<u32>(w), ci.height = static_cast<u32>(h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
			SDL_GPUTexture* src = SDL_CreateGPUTexture(m_dev, &ci);
			if (!src)
			{
				Error(std::string("a buffer's memory upload: ") + SDL_GetError());
				return;
			}
			UploadTexels(src, 0, 0, w, h, texels); // (flushes the draws before)
			Cmd();
			SDL_GPUColorTargetInfo ct = {};
			ct.texture = t.tex;
			ct.load_op = SDL_GPU_LOADOP_LOAD;
			ct.store_op = SDL_GPU_STOREOP_STORE;
			SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ct, 1, nullptr);
			const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(t.w), static_cast<float>(t.h), 0.0f, 1.0f};
			SDL_SetGPUViewport(rp, &vp);
			const SDL_Rect sc = {0, 0, t.w, t.h};
			SDL_SetGPUScissor(rp, &sc);
			SDL_BindGPUGraphicsPipeline(rp, m_stretch);
			const SDL_GPUTextureSamplerBinding sb = {src, m_set.scale != 1.0f ? m_linear : m_point};
			SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
			const float scale = m_set.scale;
			const float right = static_cast<float>(w) * scale * 2.0f / static_cast<float>(t.w), down = static_cast<float>(h) * scale * 2.0f / static_cast<float>(t.h);
			const float u[8] = {-1.0f, 1.0f, right - 1.0f, 1.0f - down, 0.0f, 0.0f, 1.0f, 1.0f};
			SDL_PushGPUVertexUniformData(m_cmd, 0, u, sizeof(u));
			SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
			SDL_EndGPURenderPass(rp);
			SDL_ReleaseGPUTexture(m_dev, src);
		}

		// ---- textures ----
		Planner::TexInfo Renderer::TextureFor(u64 tex0, u64 texa, u64 clamp)
		{
			Planner::TexInfo info;
			m_lastTex = nullptr;
			m_lastView = false;
			// God Hand's buffer read as a texture (buffers.h kViews): the buffer's target as the GS holds it, not GS memory (which
			// lags it until a write back).
			if (const kamite::gpu::buffers::View* v = kamite::gpu::buffers::PlannerView(tex0))
			{
				Target* const t = &Buffer(v->buffer, false);
				const int uw = 1 << std::min(Bits(tex0, 26, 4), 10u), uh = 1 << std::min(Bits(tex0, 30, 4), 10u);
				const int sw = static_cast<int>(std::ceil(static_cast<float>(uw) * m_set.scale)), sh = static_cast<int>(std::ceil(static_cast<float>(uh) * m_set.scale));
				if (t->tex && v->psm == kamite::gpu::buffers::kCT32 && uw <= t->uw && uh <= t->uh && sw <= t->w && sh <= t->h)
				{
					View& view = m_views[tex0 & 0x00000003FFFFFFFFull];
					if (view.ct.tex && (view.ct.tw != static_cast<u32>(sw) || view.ct.th != static_cast<u32>(sh)))
					{
						Flush();
						SDL_ReleaseGPUTexture(m_dev, view.ct.tex);
						view.ct.tex = nullptr;
					}
					if (!view.ct.tex)
					{
						SDL_GPUTextureCreateInfo ci = {};
						ci.type = SDL_GPU_TEXTURETYPE_2D;
						ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; // the targets' own format: the copy is the target's texels
						ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
						ci.width = static_cast<u32>(sw), ci.height = static_cast<u32>(sh);
						ci.layer_count_or_depth = 1, ci.num_levels = 1;
						view.ct.tex = SDL_CreateGPUTexture(m_dev, &ci);
						view.ct.tw = static_cast<u32>(sw), view.ct.th = static_cast<u32>(sh);
						view.ct.w = uw, view.ct.h = uh;
						view.gen = ~0ull;
						++m_viewsMade;
					}
					if (view.ct.tex && (view.gen != t->gen || view.from_tex != t->tex))
					{
						CopyRect(t->tex, view.ct.tex, 0, 0, sw, sh, 0, 0); // flushes first: the draws queued before see the old copy
						view.gen = t->gen, view.from_tex = t->tex;
						++m_viewCopies;
					}
					if (view.ct.tex)
					{
						++m_viewReads;
						view.ct.used = m_frame;
						// the target's stored alpha is not the texel's (RT alpha scaling): the views kept are TCC 0 (buffers.h)
						info.known = true;
						info.alpha_min = 0, info.alpha_max = 255;
						info.w = uw, info.h = uh;
						m_lastTex = &view.ct;
						m_lastView = true;
						return info;
					}
				}
			}
			kamite::tex::Desc d;
			d.tex0 = tex0;
			d.texa = texa;
			d.region = kamite::tex::Region::FromClamp(tex0, clamp);
			const u32 psm = Bits(tex0, 20, 6);
			static thread_local u32 pal[256];
			u32 count = 0;
			const bool paletted = kamite::tex::PsmOf(psm).pal > 0;
			if (paletted && !m_clut.Read32(tex0, pal, count))
			{
				++m_n.unsupported_textures;
				return info;
			}
			u32 stamp = 0;
			if (!kamite::tex::Supported(m_mem, d, paletted, &stamp))
			{
				++m_n.unsupported_textures;
				return info;
			}
			u64 palHash = 0;
			if (paletted)
				for (u32 i = 0; i < count; i++)
					palHash = (palHash ^ pal[i]) * 0x100000001B3ull + i;
			const SlotKey sk{tex0 & 0x00000003FFFFFFFFull, d.region.bits,
				(!paletted && (psm == 0x01 || psm == 0x02 || psm == 0x0A)) ? (texa & 0x000000FF000080FFull) : 0, palHash};
			if (m_slots.size() > 4096 && m_slots.find(sk) == m_slots.end())
				m_slots.clear(); // identities only save a hash; the names stay
			Slot& slot = m_slots[sk];
			if (slot.stamp != stamp || stamp == 0)
			{
				slot.key = kamite::tex::MakeKey(m_mem, d, paletted ? pal : nullptr, count);
				slot.stamp = stamp;
				++m_namesHashed;
			}
			else
				++m_namesReused;
			// step 4 B: the pack name's replacement (a pack's file, the port's own image), as GSTextureCache::LookupHashCache finds it
			const kamite::tex::replace::Name rn = kamite::tex::replace::NameOf(slot.key);
			const bool replaced = m_repl.Has(rn);
			std::unique_ptr<CachedTexture>& entry = m_textures[slot.key];
			if (!entry)
			{
				entry = std::make_unique<CachedTexture>();
				entry->name = rn;
				kamite::tex::Texels t;
				bool decoded = false;
				if (replaced)
				{
					// a palette texture whose alpha is used (TCC): MatchOriginalAlpha with the game texture's own alpha per texel (its
					// cover, up to 1024 square); then the replacement (loaded now, or queued: the game's texels until it is in)
					if (paletted && ((tex0 >> 34) & 1u))
					{
						const int cw = d.Width(), ch = d.Height();
						std::vector<u8> cover;
						if (cw > 0 && ch > 0 && cw <= 1024 && ch <= 1024)
						{
							kamite::tex::Decode(m_mem, d, pal, t);
							decoded = true;
							cover.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch));
							for (size_t i = 0; i < cover.size() && i < t.rgba.size(); i++)
								cover[i] = static_cast<u8>(t.rgba[i] >> 24);
						}
						m_repl.MatchOriginalAlpha(rn, pal, count, cover.empty() ? nullptr : cover.data(), static_cast<u32>(cw), static_cast<u32>(ch));
					}
					bool wait = false;
					const kamite::tex::replace::Image* img = m_repl.Lookup(rn, true, &wait);
					if (img && MakeHd(*entry, *img))
						entry->w = d.Width(), entry->h = d.Height();
					else
						entry->hd_wait = wait;
				}
				if (!entry->hd)
				{
					if (!decoded)
						kamite::tex::Decode(m_mem, d, paletted ? pal : nullptr, t);
					entry->w = t.w, entry->h = t.h;
					entry->alpha_min = t.alpha_min, entry->alpha_max = t.alpha_max;
					entry->pending = std::move(t.rgba);
				}
				++m_n.textures_made;
			}
			else
				++m_textureHits;
			CachedTexture* ct = entry.get();
			ct->used = m_frame;
			if (replaced && (ct->hd_wait || ct->failed))
			{
				// the GS may draw a replacement here and this renderer has none yet (loading) or couldn't make its texture: the picture
				// is counted apart (a file neither can read leaves both with the game's texels: not counted)
				m_replacedFrame = m_frame;
				m_picTaint = true;
				++m_hdNotDrawn;
			}
			info.known = true;
			info.alpha_min = ct->alpha_min;
			info.alpha_max = ct->alpha_max;
			info.w = ct->w;
			info.h = ct->h;
			info.hd = ct->hd;
			info.levels = ct->levels;
			if (paletted)
			{
				info.pal = pal;
				info.pal_count = count;
			}
			m_lastTex = ct;
			return info;
		}

		// ---- step 4 B: replacement textures ----
		// a replacement into the cached texture (CreateReplacementTexture's texture: the image's size, format, its own mips or the
		// generated chain); a BC format this GPU can't sample is decoded on the CPU (PCSX2 leaves such a file out)
		bool Renderer::MakeHd(CachedTexture& ct, const kamite::tex::replace::Image& img)
		{
			namespace rp = kamite::tex::replace;
			if (img.width == 0 || img.height == 0 || img.data.empty())
				return false;
			// more levels than the size has (a malformed DDS's mip count): no texture can hold them, the game's texels stay
			if (img.levels > static_cast<u32>(std::log2(std::max(img.width, img.height))) + 1u)
			{
				Error("replacement texture with more mip levels than its size allows (left out)");
				return false;
			}
			ct.hd = true;
			ct.hd_wait = false;
			ct.fmt = img.format;
			ct.tw = img.width, ct.th = img.height, ct.pitch = img.pitch;
			ct.levels = img.levels;
			ct.gen_mips = img.generate_mips;
			ct.alpha_min = img.alpha_min, ct.alpha_max = img.alpha_max;
			ct.hd_data = img.data;
			ct.hd_mips = img.mips;
			const bool supported = img.format == rp::Format::BC7 ? m_bc7 : (rp::Compressed(img.format) ? m_bc13 : true);
			if (!supported)
			{
				// every level to RGBA8 rows (the levels stay the file's: no chain is generated for a compressed image)
				std::vector<u8> rgba;
				rp::DecodeBC(img.format, img.data.data(), img.pitch, img.width, img.height, rgba);
				ct.hd_data = std::move(rgba);
				ct.pitch = img.width * 4u;
				for (rp::Image::Mip& m : ct.hd_mips)
				{
					rp::DecodeBC(img.format, m.data.data(), m.pitch, m.width, m.height, rgba);
					m.data = std::move(rgba);
					m.pitch = m.width * 4u;
				}
				ct.fmt = rp::Format::RGBA8;
				++m_hdDecoded;
			}
			++m_hdMade;
			return true;
		}

		void Renderer::UploadHd(SDL_GPUCopyPass* cp, CachedTexture& t)
		{
			namespace rp = kamite::tex::replace;
			SDL_GPUTextureCreateInfo ci = {};
			ci.type = SDL_GPU_TEXTURETYPE_2D;
			ci.format = t.fmt == rp::Format::BC1 ? SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM
					  : t.fmt == rp::Format::BC2 ? SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM
					  : t.fmt == rp::Format::BC3 ? SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM
					  : t.fmt == rp::Format::BC7 ? SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM
												 : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
			// the generated chain is blitted level by level (GSTextureVK::GenerateMipmap): a blit's destination is a colour target
			ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (t.gen_mips ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0u);
			ci.width = t.tw, ci.height = t.th, ci.layer_count_or_depth = 1, ci.num_levels = t.levels;
			t.tex = SDL_CreateGPUTexture(m_dev, &ci);
			if (!t.tex)
			{
				Error(std::string("replacement texture: ") + SDL_GetError());
				t.failed = true; // bound as the empty texture (no crash); render.txt's first error names it
				return;
			}
			const bool bc = rp::Compressed(t.fmt);
			const u32 bpb = t.fmt == rp::Format::BC1 ? 8u : 16u;
			const auto level = [&](u32 l, u32 w, u32 h, u32 pitch, const std::vector<u8>& data) {
				if (data.empty())
					return;
				const u32 bytes = static_cast<u32>(data.size());
				SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes, 0};
				SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
				std::memcpy(SDL_MapGPUTransferBuffer(m_dev, tb, false), data.data(), bytes);
				SDL_UnmapGPUTransferBuffer(m_dev, tb);
				// rows of texels (RGBA8: pitch / 4) or of 4x4 blocks (BC: pitch / block bytes x 4)
				const u32 ppr = bc ? (pitch / bpb) * 4u : pitch / 4u;
				const u32 rows = bc ? static_cast<u32>(bytes / pitch) * 4u : bytes / pitch;
				SDL_GPUTextureTransferInfo src = {tb, 0, ppr, rows};
				SDL_GPUTextureRegion dst = {t.tex, l, 0, 0, 0, 0, w, h, 1};
				SDL_UploadToGPUTexture(cp, &src, &dst, false);
				SDL_ReleaseGPUTransferBuffer(m_dev, tb);
				m_n.texture_bytes += bytes;
				m_hdBytes += bytes;
			};
			level(0, t.tw, t.th, t.pitch, t.hd_data);
			for (u32 i = 0; !t.gen_mips && i < t.hd_mips.size() && i + 1 < t.levels; i++) // (made again from level 0 when generated)
				level(i + 1, t.hd_mips[i].width, t.hd_mips[i].height, t.hd_mips[i].pitch, t.hd_mips[i].data);
			if (t.gen_mips && t.levels > 1)
				m_genMips.push_back(&t);
			t.hd_data.clear();
			t.hd_data.shrink_to_fit();
			t.hd_mips.clear();
		}

		// GSTextureVK::GenerateMipmap: each level a linear blit of the one before (max(1, size >> level)), after the upload
		void Renderer::GenerateMips()
		{
			for (CachedTexture* t : m_genMips)
				for (u32 l = 1; l < t->levels && t->tex; l++)
				{
					SDL_GPUBlitInfo bi = {};
					bi.source = {t->tex, l - 1, 0, 0, 0, std::max<u32>(t->tw >> (l - 1), 1u), std::max<u32>(t->th >> (l - 1), 1u)};
					bi.destination = {t->tex, l, 0, 0, 0, std::max<u32>(t->tw >> l, 1u), std::max<u32>(t->th >> l, 1u)};
					bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
					bi.filter = SDL_GPU_FILTER_LINEAR;
					SDL_BlitGPUTexture(m_cmd, &bi);
				}
			m_genMips.clear();
		}

		// PurgeTextureCache(sources, hash cache): every texture goes (each comes back from its replacement, or the game's texels)
		void Renderer::DropMadeWithout(const kamite::tex::replace::Name& n)
		{
			bool flushed = false;
			for (auto it = m_textures.begin(); it != m_textures.end();)
			{
				CachedTexture* t = it->second.get();
				if (t->hd || !(t->name == n))
				{
					++it;
					continue;
				}
				if (!flushed)
					Flush(), flushed = true;
				if (t->tex)
					SDL_ReleaseGPUTexture(m_dev, t->tex);
				if (m_lastTex == t)
					m_lastTex = nullptr;
				it = m_textures.erase(it);
			}
		}

		void Renderer::DropTextures()
		{
			Flush();
			for (auto& t : m_textures)
				if (t.second->tex)
					SDL_ReleaseGPUTexture(m_dev, t.second->tex);
			m_textures.clear();
			m_lastTex = nullptr;
			m_genMips.clear();
			ReleaseViews();
		}

		void Renderer::ReleaseViews()
		{
			Flush();
			for (auto& v : m_views)
				if (v.second.ct.tex)
					SDL_ReleaseGPUTexture(m_dev, v.second.ct.tex);
			m_views.clear();
			m_lastView = false;
		}

		void Renderer::OpenTextures(const std::vector<std::pair<std::string, std::string>>& options, const std::vector<std::string>& adds)
		{
			for (const auto& [k, v] : options)
				m_repl.OpenOption(k, v);
			m_repl.Open(kamite::tex::replace::Caps{m_bc13, m_bc7});
			for (const std::string& path : adds)
				m_repl.AddFile(path);
			m_replGen = m_repl.Generation();
			std::fprintf(stderr, "[gpu] replacement textures: %s", m_repl.Report().c_str());
		}

		// The list's settings at their vsync (K_OPTION; Bridge.cpp Vsync's order): texture_add's files, then the GRAPHICS options
		// (GSUpdateConfig: a new trilinear empties the texture cache, targets too; crunchy and anisotropy reach the next draws),
		// then texture_first / texture_reload (the folders listed again, the sources and hash cache emptied)
		void Renderer::ApplyLive()
		{
			if (m_live.empty())
				return;
			Settings set = m_set;
			bool set_first = false, reload = false;
			std::string first;
			float scale = 0.0f;
			for (const auto& [k, v] : m_live)
			{
				const int i = std::atoi(v.c_str());
				if (k == "scale")
					scale = std::max(1.0f, static_cast<float>(std::atof(v.c_str())));
				else if (k == "fxaa")
					set.fxaa = i != 0;
				else if (k == "brightness_percent")
					set.brightness = i;
				else if (k == "texture_add")
				{
					// AddReplacementFile; the textures made without it (the GS remakes its source and finds the file: here at the
					// next use)
					if (const std::optional<kamite::tex::replace::Name> n = m_repl.AddFile(v))
						DropMadeWithout(*n);
				}
				else if (k == "texture_first")
					set_first = true, first = v;
				else if (k == "texture_reload")
					reload = true;
				else if (k == "crunchy")
					set.crunchy = std::clamp(i, 0, 2);
				else if (k == "trilinear")
					set.trilinear = std::clamp(i, -1, 2);
				else if (k == "anisotropy")
					set.anisotropy = std::clamp(i, 0, 16);
				++m_liveApplied;
			}
			m_live.clear();
			// the Internal Resolution as the game's next frame starts (Rescale), FXAA / Brightness from this vsync's picture on
			if (scale >= 1.0f)
				m_nextScale = scale;
			m_set.fxaa = set.fxaa, m_set.brightness = set.brightness;
			if (set.trilinear != m_set.trilinear)
			{
				// compat/Bridge.cpp ApplyLiveOptions, trilinear (with or without the anisotropy, FXAA, Brightness):
				// PurgeTextureCache(true, false, true): the textures go, the targets stay
				Flush();
				DropTextures();
				++m_livePurges;
			}
			m_set.crunchy = set.crunchy, m_set.trilinear = set.trilinear, m_set.anisotropy = set.anisotropy;
			m_liveOwned = true;
			m_planner.SetSettings(m_set);
			if (set_first || reload)
			{
				m_repl.LiveTextures(set_first, first, reload);
				if (m_repl.Generation() != m_replGen)
				{
					m_replGen = m_repl.Generation();
					DropTextures();
					++m_livePurges;
				}
			}
		}

		// ---- the world ----
		void Renderer::Transfer(u64 blit, u64 pos, u64 reg, u8 dir)
		{
			++m_n.transfers;
			m_blit = blit, m_pos = pos, m_reg = reg;
			m_writing = false;
			const u32 dpsm = static_cast<u32>((blit >> 56) & 0x3Fu);
			const int w = static_cast<int>(reg & 0xFFFu), h = static_cast<int>((reg >> 32) & 0xFFFu);
			if ((dir == 0u || dir == 2u) && w > 0 && h > 0)
			{
				const u32 dbp = static_cast<u32>((blit >> 32) & 0x3FFFu), dbw = static_cast<u32>((blit >> 48) & 0x3Fu);
				const int dx = static_cast<int>((pos >> 32) & 0x7FFu), dy = static_cast<int>((pos >> 48) & 0x7FFu);
				char what[96];
				std::snprintf(what, sizeof(what), "bitbltbuf %llx trxpos %llx", static_cast<unsigned long long>(blit), static_cast<unsigned long long>(pos));
				if (OverTarget(dbp, dbw, dpsm, dx, dy, w, h, true))
					OutsideModel(dir == 0u ? OUT_UPLOAD_TARGET : OUT_MOVE_TARGET, what);
				else if (dir == 2u && OverTarget(static_cast<u32>(blit & 0x3FFFu), static_cast<u32>((blit >> 16) & 0x3Fu), static_cast<u32>((blit >> 24) & 0x3Fu),
										 static_cast<int>(pos & 0x7FFu), static_cast<int>((pos >> 16) & 0x7FFu), w, h, false))
					OutsideModel(OUT_MOVE_TARGET, what);
			}
			if (dir == 0u)
			{
				const int bytes = static_cast<int>((static_cast<int64_t>(w) * h * kamite::tex::PsmOf(dpsm).trbpp + 7) >> 3);
				m_total = std::min(bytes, 4 * 1024 * 1024);
				m_done = 0;
				m_tx = static_cast<int>((pos >> 32) & 0x7FFu);
				m_ty = static_cast<int>((pos >> 48) & 0x7FFu);
				m_writing = m_total > 0;
			}
			else if (dir == 1u)
				LeftOut(LEFT_READ, "a read back (the game's only one is the sun flare's: native/sun_flare.cpp)");
			else if (dir == 2u)
				m_mem.Move(static_cast<u32>(blit & 0x3FFFu), static_cast<u32>((blit >> 16) & 0x3Fu), static_cast<u32>((blit >> 24) & 0x3Fu),
					static_cast<int>(pos & 0x7FFu), static_cast<int>((pos >> 16) & 0x7FFu), static_cast<u32>((blit >> 32) & 0x3FFFu),
					static_cast<u32>((blit >> 48) & 0x3Fu), dpsm, static_cast<int>((pos >> 32) & 0x7FFu), static_cast<int>((pos >> 48) & 0x7FFu),
					w, h, ((pos >> 60) & 1u) != 0u, ((pos >> 59) & 1u) != 0u);
		}

		// The sun's flare asks whether something hides the sun (native/sun_flare.h): 16 pixels of the depth as the finished picture
		// left it, copied on the graphics card and collected when it got there. In a replay, waited for here.
		void Renderer::AskSun(u32 question)
		{
			++m_n.suns;
			Target& t = Buffer(0x0F8u, true);
			Flush();
			SunAsk ask;
			ask.question = question;
			if (!t.held) // a loaded state's first picture: its depth was drawn before the save
			{
				static constexpr u16 kHidden[kSunPixels] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
				PublishSun(question, kHidden);
				++m_n.suns_answered;
				return;
			}
			if (m_suns.size() >= 4 || !StartDownload(t, m_depthRead, SDL_GPU_TEXTUREFORMAT_R32_UINT, static_cast<int>(native::sun_flare::left(question)),
				static_cast<int>(native::sun_flare::row(question)), static_cast<int>(kSunPixels), 1, ask.tex, ask.tb))
			{
				++m_n.suns_skipped; // the flare keeps the answers it has
				return;
			}
			ask.fence = SDL_SubmitGPUCommandBufferAndAcquireFence(m_cmd);
			m_cmd = nullptr;
			if (!ask.fence)
			{
				Error(std::string("the sun flare's question: ") + SDL_GetError());
				SDL_ReleaseGPUTransferBuffer(m_dev, ask.tb);
				SDL_ReleaseGPUTexture(m_dev, ask.tex);
				++m_n.suns_skipped;
				return;
			}
			m_suns.push_back(ask);
			if (!Playing())
				CollectSuns(true);
		}

		// The answers that are there (all: every one, waited for), for the game's thread
		void Renderer::CollectSuns(bool all)
		{
			while (!m_suns.empty())
			{
				const SunAsk ask = m_suns.front();
				if (!all && !SDL_QueryGPUFence(m_dev, ask.fence))
					return;
				SDL_WaitForGPUFences(m_dev, true, &ask.fence, 1);
				SDL_ReleaseGPUFence(m_dev, ask.fence);
				m_suns.pop_front();
				if (const u32* px = static_cast<const u32*>(SDL_MapGPUTransferBuffer(m_dev, ask.tb, false)))
				{
					u16 depth[kSunPixels];
					for (u32 i = 0; i < kSunPixels; i++)
						depth[i] = static_cast<u16>(std::min(px[i], 0xFFFFu));
					SDL_UnmapGPUTransferBuffer(m_dev, ask.tb);
					PublishSun(ask.question, depth);
					++m_n.suns_answered;
				}
				SDL_ReleaseGPUTransferBuffer(m_dev, ask.tb);
				SDL_ReleaseGPUTexture(m_dev, ask.tex);
			}
		}

		// A w x h rectangle of a buffer at the PS2's resolution, its pixels' centres, through pipe, on its way into tb (tmp: what it goes through)
		bool Renderer::StartDownload(Target& t, SDL_GPUGraphicsPipeline* pipe, SDL_GPUTextureFormat fmt, int x, int y, int w, int h,
			SDL_GPUTexture*& tmp, SDL_GPUTransferBuffer*& tb)
		{
			SDL_GPUTextureCreateInfo ci = {};
			ci.type = SDL_GPU_TEXTURETYPE_2D;
			ci.format = fmt;
			ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
			ci.width = static_cast<u32>(w), ci.height = static_cast<u32>(h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
			tmp = SDL_CreateGPUTexture(m_dev, &ci);
			const u32 bytes = static_cast<u32>(w) * static_cast<u32>(h) * 4u;
			SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes, 0};
			tb = tmp ? SDL_CreateGPUTransferBuffer(m_dev, &ti) : nullptr;
			if (!tmp || !tb)
			{
				Error(std::string("write back: ") + SDL_GetError());
				if (tmp)
					SDL_ReleaseGPUTexture(m_dev, tmp);
				return false;
			}
			Cmd();
			SDL_GPUColorTargetInfo ct = {};
			ct.texture = tmp;
			ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
			ct.store_op = SDL_GPU_STOREOP_STORE;
			SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ct, 1, nullptr);
			const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
			SDL_SetGPUViewport(rp, &vp);
			const SDL_Rect sc = {0, 0, w, h};
			SDL_SetGPUScissor(rp, &sc);
			SDL_BindGPUGraphicsPipeline(rp, pipe);
			const SDL_GPUTextureSamplerBinding sb = {t.tex, m_point};
			SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
			// GSTextureCache::Read's StretchRect: the rectangle x the scale / the texture's size into a w x h target, nearest
			const float scale = m_set.scale, tw = static_cast<float>(t.w), th = static_cast<float>(t.h);
			const float u[8] = {-1.0f, 1.0f, 1.0f, -1.0f, static_cast<float>(x) * scale / tw, static_cast<float>(y) * scale / th,
				static_cast<float>(x + w) * scale / tw, static_cast<float>(y + h) * scale / th};
			SDL_PushGPUVertexUniformData(m_cmd, 0, u, sizeof(u));
			SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
			SDL_EndGPURenderPass(rp);
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			SDL_GPUTextureRegion src = {tmp, 0, 0, 0, 0, 0, static_cast<u32>(w), static_cast<u32>(h), 1};
			SDL_GPUTextureTransferInfo dst = {tb, 0, static_cast<u32>(w), static_cast<u32>(h)};
			SDL_DownloadFromGPUTexture(cp, &src, &dst);
			SDL_EndGPUCopyPass(cp);
			return true;
		}

		// The same, waited for
		bool Renderer::DownloadTarget(Target& t, SDL_GPUGraphicsPipeline* pipe, SDL_GPUTextureFormat fmt, int x, int y, int w, int h,
			std::vector<u32>& out)
		{
			SDL_GPUTexture* tmp = nullptr;
			SDL_GPUTransferBuffer* tb = nullptr;
			if (!StartDownload(t, pipe, fmt, x, y, w, h, tmp, tb))
				return false;
			Submit(true);
			const u32* px = static_cast<const u32*>(SDL_MapGPUTransferBuffer(m_dev, tb, false));
			out.assign(px, px + static_cast<size_t>(w) * static_cast<size_t>(h));
			SDL_UnmapGPUTransferBuffer(m_dev, tb);
			SDL_ReleaseGPUTransferBuffer(m_dev, tb);
			SDL_ReleaseGPUTexture(m_dev, tmp);
			return true;
		}

		// A buffer's picture into GS memory, for a save state: the depth as Z16S, the others CT32
		void Renderer::WriteBack(u32 tbp0, Target& t)
		{
			std::vector<u32> px;
			if (!t.tex || !t.drawn ||
				!DownloadTarget(t, t.depth ? m_depthRead : m_stretch, t.depth ? SDL_GPU_TEXTUREFORMAT_R32_UINT : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 0, 0, t.uw, t.uh, px))
				return;
			const u32 bw = static_cast<u32>((t.uw + 63) / 64);
			for (int y = 0, i = 0; y < t.uh; y++)
				for (int x = 0; x < t.uw; x++, i++)
				{
					const u32 v = px[static_cast<size_t>(i)];
					if (t.depth)
						m_mem.WriteZ16S(tbp0, bw, static_cast<u32>(x), static_cast<u32>(y), static_cast<u16>(std::min(v, 0xFFFFu)));
					else
						m_mem.WriteCT32(tbp0, bw, static_cast<u32>(x), static_cast<u32>(y), v);
				}
			t.drawn = false;
		}

		void Renderer::MarkWritten(SDL_GPUTexture* tex)
		{
			if (!tex)
				return;
			for (auto& e : m_targets)
				if (e.second.tex == tex)
				{
					Target& t = e.second;
					t.gen = ++m_genNext;
					t.drawn = t.held = true;
				}
		}

		void Renderer::Snapshot(std::vector<u8>& out)
		{
			Flush();
			for (auto& e : m_targets)
				WriteBack(e.first.first, e.second);
			out.assign(m_mem.Data(), m_mem.Data() + kamite::tex::kBytes);
		}

		void Renderer::Image(const u8* data, u32 bytes)
		{
			++m_n.images;
			if (!m_writing)
				return;
			const int len = std::min(static_cast<int>(bytes), m_total - m_done);
			const u64 b = m_blit, p = m_pos, r = m_reg;
			m_mem.WriteImage(static_cast<u32>((b >> 56) & 0x3Fu), m_tx, m_ty, data, len, static_cast<u32>((b >> 32) & 0x3FFFu),
				static_cast<u32>((b >> 48) & 0x3Fu), static_cast<int>((p >> 32) & 0x7FFu), static_cast<int>((p >> 48) & 0x7FFu),
				static_cast<int>(r & 0xFFFu), static_cast<int>((r >> 32) & 0xFFFu));
			m_done += len;
			if (m_done >= m_total)
				m_writing = false;
		}

		// ---- draws ----
		DrawKey KeyFor(const Plan& plan, const Pass& pass)
		{
			DrawKey k;
			k.write_depth = (plan.zfloor || plan.zclamp) ? 1 : 0;
			k.colour = !pass.color ? CM_MASK0 : plan.keep_alpha ? CM_RGB : CM_RGBA;
			switch (pass.blend)
			{
				case B_MIX: k.blend = pass.blend_const ? FB_MIX_CONST : FB_MIX_ONE; break;
				case B_ADD:
				case B_PLUS: k.blend = FB_ADD; break;
				case B_MUL: k.blend = FB_MUL; break;
				case B_SUB: k.blend = FB_SUB; break;
				case B_DARK: k.blend = pass.blend_const ? FB_DARK_CONST : FB_DARK_ONE; break;
				default: k.blend = FB_OFF; break;
			}
			if (k.colour == CM_MASK0)
				k.blend = FB_OFF;
			k.ztst = static_cast<u8>(plan.ztst);
			k.zwe = pass.zwe ? 1 : 0;
			if (plan.no_ds)
				k.ztst = kZtstNoDepth, k.zwe = 0, k.write_depth = 0;
			return k;
		}

		DrawPS PsFor(const Plan& plan, const Pass& pass)
		{
			DrawPS ps = {};
			std::memcpy(ps.fog_aref, plan.fog_aref, sizeof(ps.fog_aref));
			ps.st_scale[0] = plan.st_scale[0], ps.st_scale[1] = plan.st_scale[1];
			ps.max_depth_ps = plan.max_depth_ps;
			ps.af = static_cast<float>(plan.af);
			ps.tfx = plan.tfx;
			ps.atst = pass.atst;
			// B_PLUS: the fixed function's ONE / ONE alone
			ps.blend = !pass.color || pass.blend == B_PLUS ? 0u : pass.blend | (pass.blend == B_SUM ? plan.sum << 4 : 0u);
			ps.flags = (plan.iip ? 1u : 0u) | (plan.persp ? 2u : 0u) | (plan.zfloor ? 4u : 0u) | (plan.zclamp ? 8u : 0u) |
					   (plan.fog ? 32u : 0u) | (plan.lod ? 64u : 0u);
			return ps;
		}

		void Renderer::Draw(const Plan& plan)
		{
			++m_n.drawn;
			const auto target = [this](const TargetRef& ref, bool depth) -> Target& {
				int uw = 0, uh = 0;
				Planner::BufferSize(ref.tbp0, depth, ref.tbw, &uw, &uh);
				return TargetAt(ref.tbp0, depth, uw, uh);
			};
			// no_ds (the planner: GSRendererHW::Draw's no-depth-target path): no depth target at all, as PCSX2 draws it
			Target* ds = plan.no_ds ? nullptr : &target(plan.ds, true);
			// no colour target: the picture's attached with nothing written (the hybrid keeps its pass's colour target)
			Target& rt = plan.no_rt ? Buffer(0x70u, false) : target(plan.rt, false);
			CachedTexture* tex = plan.textured ? m_lastTex : nullptr;
			{
				const auto wrote = [&](Target& t) {
					t.gen = ++m_genNext;
					t.drawn = t.held = true;
				};
				bool color = false, zwe = false;
				for (u32 i = 0; i < plan.npass; i++)
					color = color || plan.pass[i].color, zwe = zwe || plan.pass[i].zwe;
				if (!plan.no_rt && color)
					wrote(rt);
				if (ds && zwe)
					wrote(*ds);
			}
			if (plan.read[2] > plan.read[0] && plan.read[3] > plan.read[1])
			{
				DrawParts(plan, rt, ds, tex);
				return;
			}
			if (m_segRt != &rt || m_segDs != ds)
				Flush();
			m_segRt = &rt, m_segDs = ds;
			if (tex && tex->tex == nullptr)
				m_uploads.push_back(tex);
			QueuedDraw q;
			q.npass = plan.npass;
			for (u32 i = 0; i < plan.npass; i++)
			{
				q.key[i] = KeyFor(plan, plan.pass[i]);
				q.ps[i] = PsFor(plan, plan.pass[i]);
			}
			q.vs = {{plan.vertex_scale[0], plan.vertex_scale[1]}, {plan.vertex_offset[0], plan.vertex_offset[1]}, plan.max_depth, plan.depth_scale,
				plan.persp ? 1u : 0u, m_flipY};
			q.tex = tex;
			q.sampler = plan.sampler;
			q.first_vertex = static_cast<u32>(m_verts.size());
			q.first_index = static_cast<u32>(m_idx.size());
			q.nindices = static_cast<u32>(plan.idx.size());
			m_verts.insert(m_verts.end(), plan.verts.begin(), plan.verts.end());
			m_idx.insert(m_idx.end(), plan.idx.begin(), plan.idx.end());
			std::memcpy(q.scissor, plan.scissor, sizeof(q.scissor));
			q.vp_w = plan.rt_w, q.vp_h = plan.rt_h;
			q.alt = Traced() && static_cast<int>(m_frame) == m_altFrame && static_cast<int>(m_traceDraw) + 1 == m_altDraw; // dev: KAMITE_GPU_ALT
			m_draws.push_back(q);
		}

		// B_SUM: the shader blends with a copy of the picture made just before; a triangle over another of the same draw
		// sees what that one left (compat/NativeRenderVK.cpp Submit, ApartFrom)
		bool TrianglesMeet(const Vtx* const* a, const Vtx* const* b)
		{
			for (int t = 0; t < 2; t++, std::swap(a, b))
				for (int i = 0; i < 3; i++)
				{
					const int64_t x = a[i]->X(), y = a[i]->Y(), dx = static_cast<int64_t>(a[(i + 1) % 3]->X()) - x,
								  dy = static_cast<int64_t>(a[(i + 1) % 3]->Y()) - y;
					const auto side = [&](const Vtx* v) { return dx * (static_cast<int64_t>(v->Y()) - y) - dy * (static_cast<int64_t>(v->X()) - x); };
					const int64_t own = side(a[(i + 2) % 3]);
					if (own == 0)
						return false;
					if (own > 0 ? side(b[0]) <= 0 && side(b[1]) <= 0 && side(b[2]) <= 0 : side(b[0]) >= 0 && side(b[1]) >= 0 && side(b[2]) >= 0)
						return false;
				}
			return true;
		}
		size_t ApartFrom(const std::vector<Vtx>& verts, const std::vector<u16>& idx, size_t first)
		{
			constexpr size_t kMost = 3 * 1024;
			size_t end = first;
			for (; end + 3 <= idx.size() && end - first < kMost; end += 3)
			{
				const Vtx* const t[3] = {&verts[idx[end]], &verts[idx[end + 1]], &verts[idx[end + 2]]};
				const auto [l, r] = std::minmax({t[0]->X(), t[1]->X(), t[2]->X()});
				const auto [u, d] = std::minmax({t[0]->Y(), t[1]->Y(), t[2]->Y()});
				for (size_t i = first; i < end; i += 3)
				{
					const Vtx* const o[3] = {&verts[idx[i]], &verts[idx[i + 1]], &verts[idx[i + 2]]};
					if ((o[0]->X() <= l && o[1]->X() <= l && o[2]->X() <= l) || (o[0]->X() >= r && o[1]->X() >= r && o[2]->X() >= r) ||
						(o[0]->Y() <= u && o[1]->Y() <= u && o[2]->Y() <= u) || (o[0]->Y() >= d && o[1]->Y() >= d && o[2]->Y() >= d))
						continue;
					if (TrianglesMeet(t, o))
						return end;
				}
			}
			return end;
		}

		void Renderer::DrawParts(const Plan& plan, Target& rt, Target* ds, CachedTexture* tex)
		{
			Flush();
			static int under_w = 0, under_h = 0;
			if (!m_under || under_w != rt.w || under_h != rt.h)
			{
				if (m_under)
					SDL_ReleaseGPUTexture(m_dev, m_under);
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
				ci.width = static_cast<u32>(rt.w), ci.height = static_cast<u32>(rt.h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
				m_under = SDL_CreateGPUTexture(m_dev, &ci);
				under_w = rt.w, under_h = rt.h;
			}
			for (size_t first = 0, end; first < plan.idx.size(); first = end)
			{
				end = std::min(std::max(ApartFrom(plan.verts, plan.idx, first), first + 3), plan.idx.size());
				float x0 = 3.4e38f, y0 = 3.4e38f, x1 = -3.4e38f, y1 = -3.4e38f;
				for (size_t i = first; i < end; i++)
				{
					const Vtx& v = plan.verts[plan.idx[i]];
					const float x = ((static_cast<float>(v.X()) - 0.05f) * plan.vertex_scale[0] - plan.vertex_offset[0] + 1.0f) * 0.5f * static_cast<float>(rt.w);
					const float y = ((static_cast<float>(v.Y()) - 0.05f) * plan.vertex_scale[1] - plan.vertex_offset[1] + 1.0f) * 0.5f * static_cast<float>(rt.h);
					x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
				}
				const int r0 = std::max(plan.read[0], static_cast<int>(std::floor(x0)) - 1), r1 = std::max(plan.read[1], static_cast<int>(std::floor(y0)) - 1);
				const int r2 = std::min(plan.read[2], static_cast<int>(std::ceil(x1)) + 1), r3 = std::min(plan.read[3], static_cast<int>(std::ceil(y1)) + 1);
				if (r0 >= r2 || r1 >= r3)
					continue;
				CopyRect(rt.tex, m_under, r0, r1, r2, r3, r0, r1);
				++m_n.under_parts;
				m_segRt = &rt, m_segDs = ds;
				if (tex && tex->tex == nullptr)
					m_uploads.push_back(tex);
				QueuedDraw q;
				q.npass = plan.npass;
				for (u32 i = 0; i < plan.npass; i++)
				{
					q.key[i] = KeyFor(plan, plan.pass[i]);
					q.ps[i] = PsFor(plan, plan.pass[i]);
				}
				q.vs = {{plan.vertex_scale[0], plan.vertex_scale[1]}, {plan.vertex_offset[0], plan.vertex_offset[1]}, plan.max_depth,
					plan.depth_scale, plan.persp ? 1u : 0u, m_flipY};
				q.tex = tex;
				q.sampler = plan.sampler;
				q.first_vertex = static_cast<u32>(m_verts.size());
				q.first_index = static_cast<u32>(m_idx.size());
				q.nindices = static_cast<u32>(end - first);
				m_verts.insert(m_verts.end(), plan.verts.begin(), plan.verts.end());
				m_idx.insert(m_idx.end(), plan.idx.begin() + static_cast<std::ptrdiff_t>(first), plan.idx.begin() + static_cast<std::ptrdiff_t>(end));
				std::memcpy(q.scissor, plan.scissor, sizeof(q.scissor));
				q.vp_w = plan.rt_w, q.vp_h = plan.rt_h;
				q.under = true;
				m_draws.push_back(q);
				Flush();
			}
		}

		void Renderer::Upload(SDL_GPUCopyPass* cp)
		{
			// textures first used in this segment
			for (CachedTexture* t : m_uploads)
			{
				if (t->tex || t->failed)
					continue;
				if (t->hd)
				{
					UploadHd(cp, *t);
					continue;
				}
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
				ci.width = static_cast<u32>(t->w), ci.height = static_cast<u32>(t->h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
				t->tex = SDL_CreateGPUTexture(m_dev, &ci);
				const u32 bytes = static_cast<u32>(t->pending.size() * 4u);
				SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes, 0};
				SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
				std::memcpy(SDL_MapGPUTransferBuffer(m_dev, tb, false), t->pending.data(), bytes);
				SDL_UnmapGPUTransferBuffer(m_dev, tb);
				SDL_GPUTextureTransferInfo src = {tb, 0, static_cast<u32>(t->w), static_cast<u32>(t->h)};
				SDL_GPUTextureRegion dst = {t->tex, 0, 0, 0, 0, 0, static_cast<u32>(t->w), static_cast<u32>(t->h), 1};
				SDL_UploadToGPUTexture(cp, &src, &dst, false);
				SDL_ReleaseGPUTransferBuffer(m_dev, tb);
				m_n.texture_bytes += bytes;
				t->pending.clear();
				t->pending.shrink_to_fit();
			}
			m_uploads.clear();
			// the segment's vertices and indices
			const u32 vbytes = static_cast<u32>(m_verts.size() * sizeof(Vtx)), ibytes = static_cast<u32>(m_idx.size() * 2u);
			const auto grow = [&](SDL_GPUBuffer*& b, u32& cap, u32 need, SDL_GPUBufferUsageFlags usage) {
				if (cap >= need && b)
					return;
				if (b)
					SDL_ReleaseGPUBuffer(m_dev, b);
				cap = std::max(need, cap * 2u);
				SDL_GPUBufferCreateInfo bi = {usage, cap, 0};
				b = SDL_CreateGPUBuffer(m_dev, &bi);
			};
			grow(m_vbuf, m_vcap, std::max(vbytes, 1u << 20), SDL_GPU_BUFFERUSAGE_VERTEX);
			grow(m_ibuf, m_icap, std::max((ibytes + 3u) & ~3u, 1u << 18), SDL_GPU_BUFFERUSAGE_INDEX);
			const u32 total = vbytes + ((ibytes + 3u) & ~3u);
			if (!m_up || m_upcap < total)
			{
				if (m_up)
					SDL_ReleaseGPUTransferBuffer(m_dev, m_up);
				m_upcap = std::max(total, m_upcap * 2u);
				SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, m_upcap, 0};
				m_up = SDL_CreateGPUTransferBuffer(m_dev, &ti);
			}
			u8* p = static_cast<u8*>(SDL_MapGPUTransferBuffer(m_dev, m_up, true)); // cycled: an earlier segment may still read it
			std::memcpy(p, m_verts.data(), vbytes);
			std::memcpy(p + vbytes, m_idx.data(), ibytes);
			SDL_UnmapGPUTransferBuffer(m_dev, m_up);
			SDL_GPUTransferBufferLocation vs = {m_up, 0};
			SDL_GPUBufferRegion vd = {m_vbuf, 0, vbytes};
			SDL_UploadToGPUBuffer(cp, &vs, &vd, true);
			if (ibytes)
			{
				SDL_GPUTransferBufferLocation is = {m_up, vbytes};
				SDL_GPUBufferRegion id = {m_ibuf, 0, (ibytes + 3u) & ~3u};
				SDL_UploadToGPUBuffer(cp, &is, &id, true);
			}
		}

		void Renderer::Flush()
		{
			if (m_draws.empty())
				return;
			Cmd();
			++m_n.segments;
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			Upload(cp);
			SDL_EndGPUCopyPass(cp);
			GenerateMips();
			SDL_GPUColorTargetInfo ci = {};
			ci.texture = m_segRt->tex;
			ci.load_op = SDL_GPU_LOADOP_LOAD;
			ci.store_op = SDL_GPU_STOREOP_STORE;
			SDL_GPUDepthStencilTargetInfo di = {};
			di.texture = m_segDs ? m_segDs->tex : nullptr;
			di.load_op = SDL_GPU_LOADOP_LOAD;
			di.store_op = SDL_GPU_STOREOP_STORE;
			di.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
			di.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
			const SDL_FColor constants = {0.0f, 0.0f, 0.0f, 128.0f / 255.0f};
			const auto begin = [&]()
			{
				SDL_GPURenderPass* r = SDL_BeginGPURenderPass(m_cmd, &ci, 1, m_segDs ? &di : nullptr);
				SDL_GPUBufferBinding vb = {m_vbuf, 0};
				SDL_BindGPUVertexBuffers(r, 0, &vb, 1);
				SDL_GPUBufferBinding ib = {m_ibuf, 0};
				SDL_BindGPUIndexBuffer(r, &ib, SDL_GPU_INDEXELEMENTSIZE_16BIT);
				SDL_SetGPUBlendConstants(r, constants);
				return r;
			};
			SDL_GPURenderPass* rp = begin();
			const auto drawState = [&](SDL_GPURenderPass* r, const QueuedDraw& q)
			{
				// Vulkan: a negative height undoes SDL_GPU's viewport flip, so the draw reaches the rasterizer exactly as PCSX2's
				// (llvmpipe sets some edges up another way under a flipped viewport: vkrepro, swap-plan.md "the fourth chat")
				const SDL_GPUViewport vp = m_flipY ? SDL_GPUViewport{0.0f, 0.0f, static_cast<float>(q.vp_w), static_cast<float>(q.vp_h), 0.0f, 1.0f} :
													  SDL_GPUViewport{0.0f, static_cast<float>(q.vp_h), static_cast<float>(q.vp_w), -static_cast<float>(q.vp_h), 0.0f, 1.0f};
				SDL_SetGPUViewport(r, &vp);
				const SDL_Rect sc = {q.scissor[0], q.scissor[1], std::max(0, q.scissor[2] - q.scissor[0]), std::max(0, q.scissor[3] - q.scissor[1])};
				SDL_SetGPUScissor(r, &sc);
				const SDL_GPUTextureSamplerBinding sb[2] = {{q.tex && q.tex->tex ? q.tex->tex : m_null, q.tex ? Sampler(q.sampler) : m_point},
					{q.under ? m_under : m_null, m_point}};
				SDL_BindGPUFragmentSamplers(r, 0, sb, 2);
				SDL_PushGPUVertexUniformData(m_cmd, 0, &q.vs, sizeof(q.vs));
			};
			for (const QueuedDraw& q : m_draws)
			{
				drawState(rp, q);
				if (q.alt && m_altDir == "tri") // dev: KAMITE_GPU_ALT=<frame>,<draw>,tri: triangle by triangle, the pixel logged
				{
					SDL_EndGPURenderPass(rp);
					Submit(true, false);
					u32 last[2] = {ReadPixel(m_segRt->tex), (m_segDs ? ReadPixel(m_segDs->tex) : 0u)};
					for (u32 i = 0; i < q.npass; i++)
						for (u32 t = 0; t * 3u < q.nindices; t++)
						{
							Cmd();
							rp = begin();
							drawState(rp, q);
							SDL_BindGPUGraphicsPipeline(rp, m_drawPipes[q.key[i].Index()]);
							SDL_PushGPUFragmentUniformData(m_cmd, 0, &q.ps[i], sizeof(q.ps[i]));
							SDL_DrawGPUIndexedPrimitives(rp, 3, 1, q.first_index + 3u * t, static_cast<Sint32>(q.first_vertex), 0);
							SDL_EndGPURenderPass(rp);
							Submit(true, false);
							const u32 now[2] = {ReadPixel(m_segRt->tex), (m_segDs ? ReadPixel(m_segDs->tex) : 0u)};
							if (now[0] != last[0] || now[1] != last[1])
								std::fprintf(stderr, "[gpu] tri: frame %u pass %u triangle %u -> picture %08x depth %08x (was %08x %08x)\n", m_frame, i, t,
									now[0], now[1], last[0], last[1]);
							last[0] = now[0], last[1] = now[1];
						}
					Cmd();
					rp = begin();
					++m_n.passes;
					continue;
				}
				for (u32 i = 0; i < q.npass; i++)
				{
					SDL_GPUGraphicsPipeline* p = m_drawPipes[q.key[i].Index()];
					if (q.alt && i < 2) // dev: KAMITE_GPU_ALT
					{
						if (!m_altVS)
							m_altVS = FileShader(m_altDir + "/vs.spv", SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
						if (!m_altFS[i])
							m_altFS[i] = FileShader(m_altDir + "/pass" + std::to_string(i) + ".spv", SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
						if (!m_altPipe[i] && m_altVS && m_altFS[i])
							MakeDrawPipeline(q.key[i], m_altVS, m_altFS[i], &m_altPipe[i]);
						if (m_altPipe[i] && !m_altCb.empty())
						{
							SDL_BindGPUGraphicsPipeline(rp, m_altPipe[i]);
							SDL_PushGPUFragmentUniformData(m_cmd, 0, m_altCb.data(), static_cast<u32>(m_altCb.size()));
							if (!m_altVcb.empty()) // the GS's VS: its own cb0, and SDL's viewport flip undone (a negative height)
							{
								SDL_PushGPUVertexUniformData(m_cmd, 0, m_altVcb.data(), static_cast<u32>(m_altVcb.size()));
								const SDL_GPUViewport vp = {0.0f, static_cast<float>(q.vp_h), static_cast<float>(q.vp_w), -static_cast<float>(q.vp_h), 0.0f, 1.0f};
								SDL_SetGPUViewport(rp, &vp);
							}
							SDL_DrawGPUIndexedPrimitives(rp, q.nindices, 1, q.first_index, static_cast<Sint32>(q.first_vertex), 0);
							std::fprintf(stderr, "[gpu] alt: frame %u pass %u drawn with %s\n", m_frame, i, m_altDir.c_str());
							continue;
						}
						std::fprintf(stderr, "[gpu] alt: frame %u pass %u not ready, drawn as usual\n", m_frame, i);
					}
					if (!p)
					{
						++m_n.pipelines_late;
						continue;
					}
					SDL_BindGPUGraphicsPipeline(rp, p);
					SDL_PushGPUFragmentUniformData(m_cmd, 0, &q.ps[i], sizeof(q.ps[i]));
					SDL_DrawGPUIndexedPrimitives(rp, q.nindices, 1, q.first_index, static_cast<Sint32>(q.first_vertex), 0);
					++m_n.passes;
				}
			}
			SDL_EndGPURenderPass(rp);
			m_draws.clear();
			m_verts.clear();
			m_idx.clear();
			m_segRt = m_segDs = nullptr;
		}

		// ---- the screen effects (compat/NativeScreen.cpp) ----
		void Renderer::ScrDraw(ScrPass pass, SDL_GPUTexture* dst, int w, int h, SDL_GPUTexture* a, SDL_GPUTexture* b, SDL_GPUTexture* table,
			const ScrPC& pc, SDL_GPUTexture* c, const int* part, size_t count, SDL_GPUTexture* depth, bool clear_first)
		{
			MarkWritten(dst);
			Flush();
			Cmd();
			a = a ? a : Scratch(m_glow[0], 128, 112, false);
			SDL_GPUTexture* in[4] = {a, b ? b : a, table ? table : a, c ? c : a};
			const bool keeps = kScrPasses[pass].over || kScrPasses[pass].add;
			SDL_GPUColorTargetInfo ci = {};
			ci.texture = dst;
			ci.load_op = keeps || !clear_first ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
			ci.store_op = SDL_GPU_STOREOP_STORE;
			SDL_GPUDepthStencilTargetInfo di = {};
			di.texture = depth;
			di.load_op = SDL_GPU_LOADOP_LOAD;
			di.store_op = SDL_GPU_STOREOP_STORE;
			di.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
			di.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
			SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ci, 1, depth ? &di : nullptr);
			const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
			SDL_SetGPUViewport(rp, &vp);
			const int area[4] = {part ? part[0] : 0, part ? part[1] : 0, part ? part[2] : w, part ? part[3] : h};
			const SDL_Rect sc = {area[0], area[1], area[2] - area[0], area[3] - area[1]};
			SDL_SetGPUScissor(rp, &sc);
			SDL_BindGPUGraphicsPipeline(rp, m_scrPipes[pass]);
			SDL_GPUTextureSamplerBinding sb[4];
			for (int i = 0; i < 4; i++)
				sb[i] = {in[i], m_linear};
			SDL_BindGPUFragmentSamplers(rp, 0, sb, 4);
			for (const ScrPC* p = &pc; p == &pc || p < &pc + count; p++)
			{
				SDL_PushGPUVertexUniformData(m_cmd, 0, p, sizeof(*p));
				SDL_PushGPUFragmentUniformData(m_cmd, 0, p, sizeof(*p));
				SDL_DrawGPUPrimitives(rp, !count ? 3 : pass == P_HAZE ? 6 : 12, 1, 0, 0);
			}
			SDL_EndGPURenderPass(rp);
		}

		// The game's two packets between frames and its full rectangles (screen_draws.cpp betweenFrames, hud_draws.cpp): the show (the
		// frame copied to the shown picture, under a black of (128 - value) / 128), the clear of the frame and the depth, a fill
		void Renderer::BetweenFrames(const NativeScreenOp& op)
		{
			const float scale = m_set.scale;
			Target& picture = Buffer(0x70u, false);
			if (op.kind == kScreenFill)
			{
				Target& depth = Buffer(0xF8u, true);
				const u32* at = op.table + kScreenFillAt;
				const auto edge = [&](u32 v) { return static_cast<int>(std::ceil(static_cast<float>(v & 0xFFFFu) / 16.0f * scale)); };
				const int area[4] = {edge(at[0]), edge(at[0] >> 16), edge(at[1]), edge(at[1] >> 16)};
				if (area[0] >= area[2] || area[1] >= area[3])
					return;
				ScrPC pc = {};
				for (u32 i = 0; i < 4; i++)
					pc.value[i] = static_cast<float>((op.value >> (8 * i)) & 0xFF) / (i < 3 ? 255.0f : 128.0f);
				pc.picture[0] = static_cast<float>(at[2]) * 0x1p-32f;
				ScrDraw((op.pad & 1u) ? P_FILL_ADD : P_FILL, picture.tex, picture.w, picture.h, nullptr, nullptr, nullptr, pc, nullptr, area, 0, depth.tex);
				return;
			}
			if (op.kind == kScreenClear)
			{
				if (op.pad != 0u)
					AskSun(op.pad);
				ClearTarget(picture.tex, false, op.value, 0.0f); // the clear's colour, its alpha byte as it is
				ClearTarget(Buffer(0xF8u, true).tex, true, 0u, 0.0f);
				return;
			}
			Target& shown = Buffer(0x00u, false);
			const int w = static_cast<int>(512.0f * scale), h = static_cast<int>(448.0f * scale);
			if (op.value == 0x80)
			{
				CopyRect(picture.tex, shown.tex, 0, 0, w, h, 0, 0);
				return;
			}
			ScrPC pc = {};
			pc.picture[0] = static_cast<float>(w);
			pc.picture[1] = static_cast<float>(h);
			pc.value[0] = static_cast<float>(op.value) / 128.0f;
			pc.value[1] = static_cast<float>((128u - op.value) / 2u) / 128.0f; // (u32, as the GS's)
			pc.value[2] = scale;
			const int all[4] = {0, 0, w, h};
			ScrDraw(P_SHOW, shown.tex, w, h, picture.tex, nullptr, nullptr, pc, nullptr, all);
		}

		void Renderer::Effect(const NativeScreenOp& op)
		{
			const u32 kind = op.kind & 15u;
			const bool last_picture = op.kind == kScreenLastPicture || (op.kind == kScreenFan && (op.value & 1u)) || (op.kind == kScreenZoom && (op.count & 1u));
			if (op.kind == kScreenDepthBlur && !m_set.dof)
				return;
			Target* const picture = &Buffer(0x70u, false);
			Target* const other = op.kind == kScreenDepthBlur ? &Buffer(0xF8u, true) : last_picture ? &Buffer(0x00u, false) : nullptr;
			SDL_GPUTexture* const rt = picture->tex;
			const float scale = m_set.scale;
			const int w = std::min(static_cast<int>(512.0f * scale), picture->w);
			const int h = std::min(static_cast<int>(448.0f * scale), picture->h);
			ScrPC pc = {};
			pc.picture[0] = static_cast<float>(w);
			pc.picture[1] = static_cast<float>(h);
			bool drawn = true;
			const auto small_copy = [&](ScrPC p) {
				SDL_GPUTexture* to = Scratch(m_zoom, 256, 224, false);
				p.picture[2] = 1.0f / static_cast<float>(picture->w);
				p.picture[3] = 1.0f / static_cast<float>(picture->h);
				ScrDraw(P_ZOOM_SMALL, to, 256, 224, rt, nullptr, nullptr, p);
				return to;
			};
			const auto copy_of_picture = [&]() {
				static int cw = 0, ch = 0;
				if (!m_copy || cw != picture->w || ch != picture->h)
				{
					if (m_copy)
						SDL_ReleaseGPUTexture(m_dev, m_copy);
					m_copy = nullptr;
					SDL_GPUTextureCreateInfo ci = {};
					ci.type = SDL_GPU_TEXTURETYPE_2D;
					ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
					ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
					ci.width = static_cast<u32>(picture->w), ci.height = static_cast<u32>(picture->h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
					m_copy = SDL_CreateGPUTexture(m_dev, &ci);
					cw = picture->w, ch = picture->h;
				}
				return m_copy;
			};
			switch (op.kind)
			{
				case kScreenDepthBlur:
				{
					SDL_GPUTexture* a = Scratch(m_small[0], 256, 256, true);
					SDL_GPUTexture* b = Scratch(m_small[1], 256, 256, true);
					SDL_GPUTexture* table = Table(m_depthTable, m_depthTableContent, op.table);
					int last = 223;
					while (last >= 0 && op.table[last] == 0)
						last--;
					SDL_GPUTexture* front = last < 223 ? Scratch(m_small[2], 256, 256, true) : b;
					if (last < 0)
						return;
					pc.value[0] = static_cast<float>(last);
					ScrDraw(P_DEPTH_SMALL, a, 256, 256, rt, other->tex, table, pc);
					ScrDraw(P_DEPTH_BLUR, b, 256, 256, a, nullptr, nullptr, pc);
					if (last == 223)
					{
						ScrDraw(P_DEPTH_OVER, rt, w, h, b, nullptr, nullptr, pc);
						break;
					}
					pc.value[1] = 1.0f;
					ScrDraw(P_DEPTH_SMALL, a, 256, 256, rt, other->tex, table, pc);
					ScrDraw(P_DEPTH_BLUR, front, 256, 256, a, nullptr, nullptr, pc);
					ScrDraw(P_FOCUS_OVER, rt, w, h, front, other->tex, table, pc, b);
					break;
				}
				case kScreenLastPicture:
					pc.picture[2] = 1.0f / static_cast<float>(other->w);
					pc.picture[3] = 1.0f / static_cast<float>(other->h);
					pc.value[0] = static_cast<float>(op.value) / 128.0f;
					ScrDraw(P_LAST, rt, w, h, other->tex, nullptr, nullptr, pc);
					break;
				case kScreenTone:
				{
					SDL_GPUTexture* table = Table(m_toneTable, m_toneTableContent, op.table);
					SDL_GPUTexture* copy = copy_of_picture();
					CopyRect(rt, copy, 0, 0, w, h, 0, 0);
					ScrDraw(P_TONE, rt, w, h, copy, nullptr, table, pc);
					break;
				}
				case kScreenGlowPick:
				{
					SDL_GPUTexture* to = Scratch(m_glow[0], 128, 112, false);
					pc.value[0] = 255.0f; // the picture's alpha byte as it is
					pc.value[1] = static_cast<float>(op.value);
					ScrDraw(P_GLOW_PICK, to, 128, 112, rt, nullptr, nullptr, pc);
					drawn = false;
					break;
				}
				case kScreenGlowBlurX:
				case kScreenGlowBlurY:
					if (SDL_GPUTexture* to = Scratch(m_glow[1], 128, 112, false); to && m_glow[0])
					{
						const u32 count = std::min(op.count, 32u);
						pc.value[op.kind == kScreenGlowBlurX ? 0 : 1] = 1.0f;
						pc.value[2] = static_cast<float>(count);
						for (u32 i = 0; i < count; i++)
							pc.taps[i >> 1] |= (op.table[i] & 0xFFFFu) << ((i & 1) * 16);
						ScrDraw(P_GLOW_BLUR, to, 128, 112, m_glow[0], nullptr, nullptr, pc);
						std::swap(m_glow[0], m_glow[1]);
					}
					drawn = false;
					break;
				case kScreenGlowAdd:
					if (!m_glow[0])
						return;
					for (u32 i = 0; i < 3; i++)
						pc.value[i] = static_cast<float>((op.value >> (8 * i)) & 0xFF) / 128.0f;
					ScrDraw(P_GLOW_ADD, rt, w, h, m_glow[0], nullptr, nullptr, pc);
					break;
				case kScreenHaze:
				{
					for (u32 i = 0; i < std::min(op.count, 42u); i++)
					{
						const auto at = [&](u32 word, u32 half) { return static_cast<float>(static_cast<std::int16_t>(op.table[i * 6 + word] >> (half * 16))) / 16.0f; };
						ScrPC& puff = m_puffs.emplace_back();
						puff = {};
						puff.value[0] = at(0, 0);
						puff.value[1] = at(0, 1);
						puff.value[2] = static_cast<float>(op.table[i * 6 + 5]) / 128.0f;
						for (u32 v = 0; v < 8; v++)
						{
							const float cv = at(1 + v / 2, v & 1);
							std::memcpy(&puff.taps[v], &cv, 4);
						}
					}
					if (op.value)
						return;
					const std::vector<ScrPC> puffs = std::move(m_puffs);
					m_puffs.clear();
					float left = 512.0f, top = 448.0f, right = 0.0f, bottom = 0.0f;
					for (const ScrPC& puff : puffs)
						for (u32 v = 0; v < 8; v += 2)
						{
							float x, y;
							std::memcpy(&x, &puff.taps[v], 4);
							std::memcpy(&y, &puff.taps[v + 1], 4);
							left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), bottom = std::max(bottom, y);
						}
					const float reach = 9.0f;
					int area[4] = {static_cast<int>(left * scale), static_cast<int>(top * scale), static_cast<int>(right * scale) + 1,
						static_cast<int>(bottom * scale) + 1};
					area[0] = std::max(area[0], 0), area[1] = std::max(area[1], 0), area[2] = std::min(area[2], w), area[3] = std::min(area[3], h);
					int source[4] = {area[0] - static_cast<int>(reach * scale), area[1] - static_cast<int>(reach * scale),
						area[2] + static_cast<int>(reach * scale), area[3] + static_cast<int>(reach * scale)};
					source[0] = std::max(source[0], 0), source[1] = std::max(source[1], 0), source[2] = std::min(source[2], w), source[3] = std::min(source[3], h);
					SDL_GPUTexture* strength = Scratch(m_haze, 256, 224, false);
					if (puffs.empty() || area[0] >= area[2] || area[1] >= area[3])
						return;
					SDL_GPUTexture* copy = copy_of_picture();
					ClearTarget(strength, false, 0u, 0.0f);
					ScrDraw(P_HAZE_PUFF, strength, 256, 224, rt, nullptr, nullptr, puffs[0], nullptr, nullptr, puffs.size());
					CopyRect(rt, copy, source[0], source[1], source[2], source[3], source[0], source[1]);
					pc.picture[2] = 1.0f / static_cast<float>(picture->w);
					pc.picture[3] = 1.0f / static_cast<float>(picture->h);
					const float time = static_cast<float>(op.table[kScreenHazeTime] % 60000u) / 59.94f, bend = static_cast<float>(op.pad) / 65536.0f;
					std::vector<ScrPC> squares;
					for (u32 i = 0; i < 180; i++)
					{
						const auto random = [i](u32 round, u32 what) {
							u32 v = (i * 4u + what) * 0x9E3779B1u ^ round * 0x85EBCA77u;
							v = (v ^ v >> 15) * 0x2C1B3C6Du;
							v = (v ^ v >> 12) * 0x297A2D39u;
							return static_cast<float>((v ^ v >> 15) >> 8) / 16777216.0f;
						};
						const float way = time * (300.0f + 150.0f * random(0, 0)) / 498.0f + random(0, 1), round = std::floor(way);
						const float x = 512.0f * random(static_cast<u32>(round), 2), y = 473.0f - 498.0f * (way - round);
						const float turn = 6.2831853f * random(static_cast<u32>(round), 3);
						if (x < left - 20.0f || x > right + 20.0f || y < top - 25.0f || y > bottom + 25.0f)
							continue;
						ScrPC& square = squares.emplace_back(pc);
						square.value[0] = x;
						square.value[1] = y;
						square.value[2] = bend * std::cos(turn);
						square.value[3] = bend * std::sin(turn);
					}
					if (!squares.empty())
						ScrDraw(P_HAZE, rt, w, h, copy, strength, nullptr, squares[0], nullptr, area, squares.size());
					break;
				}
				case kScreenFan:
				{
					if (op.count == 0)
					{
						++m_n.screens_skipped[kind];
						LeftOut(LEFT_SCREEN, "a fan op with no fans");
						return;
					}
					SDL_GPUTexture* from = last_picture ? other->tex : small_copy(pc);
					pc.picture[2] = last_picture ? static_cast<float>(w) / static_cast<float>(other->w) : 1.0f;
					pc.picture[3] = last_picture ? static_cast<float>(h) / static_cast<float>(other->h) : 1.0f;
					std::vector<ScrPC> fans(std::min(op.count, 256u / kScreenFanWords), pc);
					for (size_t f = 0; f < fans.size(); f++)
						std::memcpy(fans[f].taps, op.table + f * kScreenFanWords, kScreenFanWords * 4);
					ScrDraw((op.value & 2u) ? P_FAN_ADD : P_FAN, rt, w, h, from, nullptr, nullptr, fans[0], nullptr, nullptr, fans.size(), Buffer(0xF8u, true).tex);
					break;
				}
				case kScreenZoom:
				{
					SDL_GPUTexture* from = last_picture ? other->tex : small_copy(pc);
					pc.picture[2] = last_picture ? static_cast<float>(w) / static_cast<float>(other->w) : 1.0f;
					pc.picture[3] = last_picture ? static_cast<float>(h) / static_cast<float>(other->h) : 1.0f;
					for (u32 i = 0; i < 4; i++)
						pc.value[i] = static_cast<float>((op.value >> (8 * i)) & 0xFF) / 128.0f;
					const float point[2] = {static_cast<float>(op.table[0] & 0xFFFFu) / 16.0f, static_cast<float>(op.table[0] >> 16) / 16.0f};
					std::memcpy(pc.taps, point, 8);
					pc.taps[2] = op.table[1];
					ScrDraw((op.count & 2u) ? P_ZOOM_ADD : P_ZOOM, rt, w, h, from, nullptr, nullptr, pc, nullptr, nullptr, 1);
					break;
				}
				default:
					return;
			}
			++m_n.screens[kind];
			(void)drawn;
		}

		void Renderer::Movie(const NativeScreenOp& op, const u8* pixels, size_t size)
		{
			const u32 w = op.value & 0xFFFFu, h = op.value >> 16, first = op.count & 0xFFFFu, columns = op.count >> 16;
			if (w == 0 || h == 0 || (w & 15) != 0 || w > 1024 || h > 1024 || (first + columns) * 16 > w || size < static_cast<size_t>(columns) * h * 64)
			{
				LeftOut(LEFT_MOVIE, "a movie part of a shape Movie doesn't take");
				return;
			}
			m_movieContent.resize(static_cast<size_t>(w) * h);
			for (u32 c = 0; c < columns; c++)
				for (u32 y = 0; y < h; y++, pixels += 64)
					std::memcpy(&m_movieContent[static_cast<size_t>(y) * w + (first + c) * 16], pixels, 64);
			if (!(op.pad >> 31))
				return;
			Target& picture = Buffer(0x70u, false);
			if (m_movie && (m_movieW != static_cast<int>(w) || m_movieH != static_cast<int>(h)))
			{
				Flush();
				SDL_ReleaseGPUTexture(m_dev, m_movie);
				m_movie = nullptr;
			}
			if (!m_movie)
			{
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
				ci.width = w, ci.height = h, ci.layer_count_or_depth = 1, ci.num_levels = 1;
				m_movie = SDL_CreateGPUTexture(m_dev, &ci);
				m_movieW = static_cast<int>(w), m_movieH = static_cast<int>(h);
			}
			UploadTexels(m_movie, 0, 0, static_cast<int>(w), static_cast<int>(h), m_movieContent.data());
			const float scale = m_set.scale;
			ScrPC pc = {};
			pc.picture[0] = static_cast<float>(op.pad & 0xFFFFu) * 0x1p-32f;
			const float shape = static_cast<float>((op.pad >> 16) & 0x7FFFu) / 0x7FFF, rows = std::max(shape, 0.75f), across = std::min(shape / 0.75f, 1.0f);
			pc.value[0] = static_cast<float>(w) / (512.0f * scale * across);
			pc.value[1] = static_cast<float>(h) * rows / (448.0f * scale);
			pc.value[2] = 1.0f / static_cast<float>(w);
			pc.value[3] = 1.0f / static_cast<float>(h);
			pc.picture[2] = static_cast<float>(w) * 0.5f * (1.0f - 1.0f / across);
			pc.picture[3] = static_cast<float>(h) * 0.5f * (1.0f - rows);
			ScrDraw(P_MOVIE, picture.tex, picture.w, picture.h, m_movie, nullptr, nullptr, pc, nullptr, nullptr, 0, Buffer(0xF8u, true).tex);
			++m_n.screens[kScreenMovie & 15u];
		}

		void Renderer::Screen(const u8* data, u32 bytes)
		{
			NativeScreenOp op;
			std::memcpy(&op, data, std::min<size_t>(bytes, sizeof(op)));
			if (bytes < 16)
			{
				LeftOut(LEFT_SCREEN, "a screen op shorter than its head");
				return;
			}
			if (op.kind == kScreenMovie)
			{
				// a movie part: its head (kind, value, count, pad), then its columns (ps2_native_screen.h)
				Movie(op, data + 16, bytes - 16);
				return;
			}
			if (op.kind == kScreenShow)
			{
				m_shownTaint = m_picTaint;
				m_picTaint = false;
				m_shownLines = op.pad;
			}
			else if (op.kind == kScreenClear)
			{
				m_picTaint = false;
				if (m_nextScale != m_set.scale)
					Rescale();
				m_planner.NewFrame(); // sceGsSwapDBuff (0x30CAA0, the main loop alone): the game's next frame starts
			}
			else if (m_shownTaint && (op.kind == kScreenLastPicture || (op.kind == kScreenFan && (op.value & 1u)) || (op.kind == kScreenZoom && (op.count & 1u))))
				m_picTaint = true;
			if (op.kind == kScreenShow || op.kind == kScreenClear || op.kind == kScreenFill)
			{
				BetweenFrames(op);
				++m_n.screens[op.kind & 15u];
				if (Traced())
					TraceScreen(op.kind);
				return;
			}
			Effect(op);
			if (Traced())
				TraceScreen(op.kind);
		}

		// ---- the display's refresh ----
		// What the game shows is page 0, 512 x 448, whole (func_0030CB30 0x30CC30 / 0x30CCA4: both its DISPFBs, sceGsSetDefDBuffDc's
		// 512 x 448) on the GS's second circuit (PMODE 0x66); until it first sets its display, the boot's registers, nothing.
		void Renderer::VSync(const u64* regs)
		{
			++m_n.vsyncs;
			const u64 pmode = regs[0], dispfb2 = regs[9];
			const u32 f = m_frame++;
			if (m_pic.size() <= f)
				m_pic.resize(f + 1, {0u, 0u, 0u, 0u});
			if (m_postPic.size() <= f)
				m_postPic.resize(f + 1, {0u, 0u, 0u, 0u});
			if (m_picReplaced.size() <= f)
				m_picReplaced.resize(f + 1, 0u);
			if (static_cast<int64_t>(f) - m_replacedFrame > 300)
				m_picTaint = m_shownTaint = false;
			m_picReplaced[f] = (static_cast<int64_t>(f) - m_replacedFrame <= 4 || m_shownTaint) ? 1u : 0u;
			// step 4 B: GSRendererHW::VSync's ProcessAsyncLoadedTextures: replacements loaded since (async) go into the textures that
			// waited for them (InjectHashCacheTexture: uploaded again at their next use)
			if (m_repl.Enabled())
				for (const kamite::tex::replace::Name& n : m_repl.TakeLoaded())
					for (auto& [key, ct] : m_textures)
						if (ct->hd_wait && ct->name == n)
						{
							bool wait = false;
							if (const kamite::tex::replace::Image* img = m_repl.Lookup(n, true, &wait))
							{
								Flush();
								const int w = ct->w, h = ct->h;
								if (ct->tex)
									SDL_ReleaseGPUTexture(m_dev, ct->tex);
								ct->tex = nullptr;
								ct->pending.clear();
								if (MakeHd(*ct, *img))
									ct->w = w, ct->h = h, ct->used = m_frame;
							}
						}
			const bool shown = Bits(pmode, 1, 1) != 0; // PMODE.EN2
			if (shown && Bits(dispfb2, 0, 9) != 0u)
			{
				char what[64];
				std::snprintf(what, sizeof(what), "a display of page 0x%x", Bits(dispfb2, 0, 9));
				OutsideModel(OUT_PAGE, what);
			}
			if (!shown)
			{
				m_pic[f] = {f, 1u, 0u, 0u};
				m_postPic[f] = {f, 1u, 0u, 0u};
				++m_n.no_picture;
				if (m_play) // the window black
				{
					Flush();
					Cmd();
					PublishShown(m_dev, m_cmd, nullptr, 0, 0, 0, 0, 0u);
				}
				Submit(false);
				return;
			}
			Flush();
			const Target& page = Buffer(0x000u, false);
			const int ow = page.w, oh = page.h;
			if (m_play)
			{
				// step 4 D: no digests in play; the picture after Shade Boost / FXAA goes to the window
				SDL_GPUTexture* post = nullptr;
				SDL_GPUTexture* last = PostPasses(page.tex, ow, oh, post) ? post : page.tex;
				Cmd();
				PublishShown(m_dev, m_cmd, last, ow, oh, page.uw, page.uh, m_shownLines);
				for (auto it = m_textures.begin(); it != m_textures.end();) // as below (GSTextureCache::AgeHashCache)
				{
					if (m_frame - it->second->used > 30u)
					{
						if (it->second->tex)
							SDL_ReleaseGPUTexture(m_dev, it->second->tex);
						it = m_textures.erase(it);
						++m_texturesAged;
					}
					else
						++it;
				}
				return;
			}
			// the download for the digest
			Cmd();
			const u32 bytes = static_cast<u32>(ow) * static_cast<u32>(oh) * 4u;
			SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes, 0};
			SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			SDL_GPUTextureRegion src = {page.tex, 0, 0, 0, 0, 0, static_cast<u32>(ow), static_cast<u32>(oh), 1};
			SDL_GPUTextureTransferInfo dst = {tb, 0, static_cast<u32>(ow), static_cast<u32>(oh)};
			SDL_DownloadFromGPUTexture(cp, &src, &dst);
			SDL_EndGPUCopyPass(cp);
			SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(m_cmd);
			m_cmd = nullptr;
			m_pending.push_back({f, tb, fence, ow, oh});
			// step 4 C: Shade Boost / FXAA after the digest, and the second digest (dev) of what they leave (kind 4: neither ran)
			SDL_GPUTexture* post = nullptr;
			if (PostPasses(page.tex, ow, oh, post))
			{
				SDL_GPUTransferBuffer* tb2 = SDL_CreateGPUTransferBuffer(m_dev, &ti);
				SDL_GPUCopyPass* cp2 = SDL_BeginGPUCopyPass(m_cmd);
				SDL_GPUTextureRegion src2 = {post, 0, 0, 0, 0, 0, static_cast<u32>(ow), static_cast<u32>(oh), 1};
				SDL_GPUTextureTransferInfo dst2 = {tb2, 0, static_cast<u32>(ow), static_cast<u32>(oh)};
				SDL_DownloadFromGPUTexture(cp2, &src2, &dst2);
				SDL_EndGPUCopyPass(cp2);
				SDL_GPUFence* fence2 = SDL_SubmitGPUCommandBufferAndAcquireFence(m_cmd);
				m_cmd = nullptr;
				m_pending.push_back({f, tb2, fence2, ow, oh, true});
			}
			else
				m_postPic[f] = {f, 4u, 0u, 0u};
			Collect(false);
			// GSTextureCache::AgeHashCache: unused for 30 fields, out (after this frame's draws went: none of them waits)
			for (auto it = m_textures.begin(); it != m_textures.end();)
			{
				if (m_frame - it->second->used > 30u)
				{
					if (it->second->tex)
						SDL_ReleaseGPUTexture(m_dev, it->second->tex);
					it = m_textures.erase(it);
					++m_texturesAged;
				}
				else
					++it;
			}
		}

		// DrawStretchRect's quad (convert.glsl STRETCH_VERTEX_SHADER, as LoadTarget draws it): the source (0, 0, 1, 1) onto
		// (0, 0, dz, dw) of a tw x th target
		void Renderer::StretchOver(SDL_GPURenderPass* rp, float dz, float dw, int tw, int th)
		{
			const float inv_x = 2.0f / static_cast<float>(tw), inv_y = 2.0f / static_cast<float>(th);
			const float u[8] = {-1.0f, 1.0f, dz * inv_x - 1.0f, 1.0f - dw * inv_y, 0.0f, 0.0f, 1.0f, 1.0f};
			SDL_PushGPUVertexUniformData(m_cmd, 0, u, sizeof(u));
			SDL_DrawGPUPrimitives(rp, 4, 1, 0, 0);
		}

		// The Internal Resolution changed while the game runs: taken as a frame starts (kScreenClear), when the shown picture is the one
		// buffer whose contents are still wanted (the screen until the next show, the last picture's effects). It is stretched; the
		// others are made again as they are next used.
		void Renderer::Rescale()
		{
			Flush();
			std::fprintf(stderr, "[gpu] scale %.2f -> %.2f at vsync %u\n", m_set.scale, m_nextScale, m_frame);
			m_set.scale = m_nextScale;
			m_planner.SetSettings(m_set);
			++m_n.rescales;
			for (auto& [at, t] : m_targets)
			{
				SDL_GPUTexture* const was = t.tex;
				const bool drawn = t.drawn, held = t.held;
				t.tex = nullptr;
				if (!was)
					continue;
				if (at.first == 0u && !at.second)
				{
					const Target& now = Buffer(0x000u, false);
					Cmd();
					SDL_GPUColorTargetInfo ct = {};
					ct.texture = now.tex;
					ct.load_op = SDL_GPU_LOADOP_DONT_CARE;
					ct.store_op = SDL_GPU_STOREOP_STORE;
					SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ct, 1, nullptr);
					const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(now.w), static_cast<float>(now.h), 0.0f, 1.0f};
					SDL_SetGPUViewport(rp, &vp);
					const SDL_Rect sc = {0, 0, now.w, now.h};
					SDL_SetGPUScissor(rp, &sc);
					SDL_BindGPUGraphicsPipeline(rp, m_stretch);
					const SDL_GPUTextureSamplerBinding sb = {was, m_linear};
					SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
					StretchOver(rp, static_cast<float>(now.w), static_cast<float>(now.h), now.w, now.h);
					SDL_EndGPURenderPass(rp);
					t.drawn = drawn, t.held = held;
				}
				SDL_ReleaseGPUTexture(m_dev, was);
			}
		}

		// step 4 C: the port's last passes over the shown picture, after the digest: Shade Boost (Brightness off 100 %) into
		// m_postTex[0], then FXAA into the other when Shade Boost ran (they can't share a target), else into the first; out: the
		// last pass's target. false: neither ran.
		bool Renderer::PostPasses(SDL_GPUTexture* from, int ow, int oh, SDL_GPUTexture*& out)
		{
			const int sb_brightness = std::clamp((m_set.brightness + 1) / 2, 1, 100); // Bridge.cpp ApplyGraphicsOption
			const bool shade = sb_brightness != 50, fxaa = m_set.fxaa;
			if (!shade && !fxaa)
				return false;
			if (!m_postTex[0] || m_postW != ow || m_postH != oh)
			{
				Flush();
				for (SDL_GPUTexture*& t : m_postTex)
				{
					if (t)
						SDL_ReleaseGPUTexture(m_dev, t);
					SDL_GPUTextureCreateInfo ci = {};
					ci.type = SDL_GPU_TEXTURETYPE_2D;
					ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
					ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
					ci.width = static_cast<u32>(ow), ci.height = static_cast<u32>(oh), ci.layer_count_or_depth = 1, ci.num_levels = 1;
					t = SDL_CreateGPUTexture(m_dev, &ci);
				}
				m_postW = ow, m_postH = oh;
			}
			SDL_GPUTexture* cur = from;
			const auto pass = [&](int which, SDL_GPUTexture* to) {
				Cmd();
				SDL_GPUColorTargetInfo ct = {};
				ct.texture = to;
				ct.load_op = SDL_GPU_LOADOP_DONT_CARE; // m_utility_color_render_pass_discard
				ct.store_op = SDL_GPU_STOREOP_STORE;
				SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ct, 1, nullptr);
				const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(ow), static_cast<float>(oh), 0.0f, 1.0f};
				SDL_SetGPUViewport(rp, &vp);
				const SDL_Rect sc = {0, 0, ow, oh};
				SDL_SetGPUScissor(rp, &sc);
				SDL_BindGPUGraphicsPipeline(rp, m_post[which]);
				const SDL_GPUTextureSamplerBinding sb = {cur, which == 0 ? m_point : m_linear};
				SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
				if (which == 0)
				{
					// GSDevice::ShadeBoost: brightness, contrast, saturation, gamma / 50 (the port's contrast / saturation / gamma: 50)
					const float params[4] = {static_cast<float>(sb_brightness) * (1.0f / 50.0f), 50.0f * (1.0f / 50.0f),
						50.0f * (1.0f / 50.0f), 50.0f * (1.0f / 50.0f)};
					SDL_PushGPUFragmentUniformData(m_cmd, 0, params, sizeof(params));
				}
				StretchOver(rp, static_cast<float>(ow), static_cast<float>(oh), ow, oh);
				SDL_EndGPURenderPass(rp);
				cur = to;
			};
			if (shade)
			{
				pass(0, m_postTex[0]);
				++m_n.shadeboosts;
			}
			if (fxaa)
			{
				pass(1, cur == m_postTex[0] ? m_postTex[1] : m_postTex[0]);
				++m_n.fxaas;
			}
			out = cur;
			return true;
		}

		void Renderer::Collect(bool all)
		{
			while (!m_pending.empty())
			{
				Pending& p = m_pending.front();
				if (!all && m_pending.size() <= 8 && !SDL_QueryGPUFence(m_dev, p.fence))
					break;
				SDL_WaitForGPUFences(m_dev, true, &p.fence, 1);
				const u8* px = static_cast<const u8*>(SDL_MapGPUTransferBuffer(m_dev, p.tb, false));
				u32 s1 = 0, s2 = 0;
				for (int y = 0; y < p.h; y++)
					for (int x = 0; x < p.w; x++)
					{
						u32 c;
						std::memcpy(&c, px + (static_cast<size_t>(y) * p.w + x) * 4u, 4);
						const u32 h1 = Pcg(c ^ Pcg(static_cast<u32>(x) + Pcg(static_cast<u32>(y))));
						const u32 h2 = Pcg(h1 ^ 0x9E3779B9u);
						s1 += h1, s2 += h2;
					}
				if (std::binary_search(m_dumpFrames.begin(), m_dumpFrames.end(), p.frame))
				{
					// the picture as hashed, as a binary PAM (RGBA); the post picture (after Shade Boost / FXAA, the second
					// digest) as .gpupostpic.<frame>.pam (the swap's step 5, item 1: D3D12's post difference measured)
					const std::string path = m_base + (p.post ? ".gpupostpic." : ".gpupic.") + std::to_string(p.frame) + ".pam";
					if (std::FILE* fp = std::fopen(path.c_str(), "wb"))
					{
						std::fprintf(fp, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", p.w, p.h);
						std::fwrite(px, 1, static_cast<size_t>(p.w) * p.h * 4u, fp);
						std::fclose(fp);
					}
				}
				SDL_UnmapGPUTransferBuffer(m_dev, p.tb);
				SDL_ReleaseGPUTransferBuffer(m_dev, p.tb);
				SDL_ReleaseGPUFence(m_dev, p.fence);
				(p.post ? m_postPic : m_pic)[p.frame] = {p.frame, 2u, s1, s2};
				if (!p.post)
					++m_n.pictures;
				m_pending.pop_front();
			}
		}

		void Renderer::LeftOut(Left k, const char* what)
		{
			if (m_left[k]++ == 0) // in play too: nothing else draws it now (the gap-closure map)
				std::fprintf(stderr, "[gpu] left out (the first of its kind, render.txt \"gpu left out\"): %s at frame %u: %s\n", kLeftNames[k], m_frame, what);
		}

		void Renderer::OutsideCensus(const ps2x::gs::frame::State& st, u32 types, int programs)
		{
			char what[96];
			if (!census::Outside(st, types, what, sizeof(what)))
				return;
			++m_census; // still drawn as today (K, Dec 16): the tripwire counts, it doesn't filter
			for (auto& e : m_censusSeen)
				if (e.first == what)
				{
					++e.second;
					return;
				}
			if (m_censusSeen.size() >= 16)
				return;
			m_censusSeen.emplace_back(what, 1u);
			// in play too: each new field and value once (the census miss to trace in code: the gap-closure map)
			std::fprintf(stderr, "[gpu] outside the census (render.txt \"gpu outside the census\"): %s at frame %u (programs %d): prim %llx frame %llx zbuf %llx test %llx "
								 "alpha %llx tex0 %llx tex1 %llx clamp %llx texa %llx\n", what, m_frame, programs, static_cast<unsigned long long>(st.prim),
				static_cast<unsigned long long>(st.frame), static_cast<unsigned long long>(st.zbuf), static_cast<unsigned long long>(st.test),
				static_cast<unsigned long long>(st.alpha), static_cast<unsigned long long>(st.tex0), static_cast<unsigned long long>(st.tex1),
				static_cast<unsigned long long>(st.clamp), static_cast<unsigned long long>(st.texa));
		}

		void Renderer::OutsideModel(Outside k, const char* what)
		{
			if (m_outside[k]++ == 0)
				std::fprintf(stderr, "[gpu] outside the model (the first of its kind, render.txt \"gpu outside the model\"): %s at frame %u: %s\n",
					kOutsideNames[k], m_frame, what);
		}

		// Whether a rectangle of GS memory reaches into a buffer drawn since memory last had it (loaded: or holding a state's picture)
		bool Renderer::OverTarget(u32 bp, u32 bw, u32 psm, int x, int y, int w, int h, bool loaded)
		{
			u32 a0, a1;
			if (!BlockSpan(bp, bw, psm, x, y, w, h, a0, a1))
				return false;
			for (const auto& [at, t] : m_targets)
			{
				const u32 page = at.first / 32u, pages = static_cast<u32>((t.uw + 63) / 64 * ((t.uh + (t.depth ? 63 : 31)) / (t.depth ? 64 : 32)));
				if ((loaded ? t.held : t.drawn) && a0 < (page + pages) * 32u && page * 32u <= a1)
					return true;
			}
			return false;
		}

		void Renderer::MakeDraw(const State& st, u8 programs)
		{
			const Gap gap = m_planner.Make(st, m_kicks.data(), static_cast<u32>(m_kicks.size()), programs, &Renderer::TexQuery, this, m_plan);
			// the family table (census_table.h): every draw but those FlushPrim drops before any family runs (Plan::culled: its queue
			// kept nothing, or ZTST NEVER); the planner's later "nothing" exits judge by the state, so those are checked
			if (!m_plan.culled)
			{
				u32 types = 0;
				for (const Vertex& k : m_kicks)
					types |= 1u << ((k.pad[0] >> ps2x::gs::frame::kKickTypeShift) & 7u);
				OutsideCensus(st, types, programs);
			}
			if (const u32 lim = m_planner.TakeLimits())
			{
				char what[160];
				std::snprintf(what, sizeof(what), "frame %llx zbuf %llx", static_cast<unsigned long long>(st.frame), static_cast<unsigned long long>(st.zbuf));
				if (lim & Planner::LIM_PAGE)
					OutsideModel(OUT_PAGE, what);
				if (lim & Planner::LIM_TARGET_CLIP)
					OutsideModel(OUT_TARGET_CLIP, what);
			}
			// a texture the draw samples over a target's pages drawn since its last write back: PCSX2 samples the target, this
			// model GS memory (the planner looks a TME draw's texture up before it knows it's used: only drawn ones count)
			if (gap == G_NONE && m_plan.textured && !m_lastView)
			{
				const u64 t0 = m_plan.tex0;
				if (OverTarget(Bits(t0, 0, 14), Bits(t0, 14, 6), Bits(t0, 20, 6), 0, 0, 1 << std::min(Bits(t0, 26, 4), 10u),
						1 << std::min(Bits(t0, 30, 4), 10u), false))
				{
					char what[96];
					std::snprintf(what, sizeof(what), "tex0 %llx", static_cast<unsigned long long>(t0));
					OutsideModel(OUT_TEX_TARGET, what);
				}
			}
			if (gap == G_NONE)
			{
				if (m_play && m_cls == 2u && !m_plan.no_ds) // the hitbox lines' mapping
					kamite::host_ui::NoteSceneOffset(static_cast<float>(st.xyoffset & 0xFFFFu) / 16.0f,
						static_cast<float>((st.xyoffset >> 32) & 0xFFFFu) / 16.0f);
				Draw(m_plan);
				if (Traced())
					Trace(m_plan);
			}
			else
			{
				if (Traced())
				{
					// the kicks' pixel bounds (XY less XYOFFSET, in pixels): where to put a pixel trace
					int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
					for (const Vertex& k : m_kicks)
					{
						const int x = (static_cast<int>(k.x) - static_cast<int>(st.xyoffset & 0xFFFFu)) >> 4;
						const int y = (static_cast<int>(k.y) - static_cast<int>((st.xyoffset >> 32) & 0xFFFFu)) >> 4;
						x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
					}
					std::fprintf(stderr, "[gpu] frame %u: a draw not drawn: %s (frame %llx zbuf %llx; pixels %d,%d-%d,%d)\n", m_frame, kGapNames[gap],
						static_cast<unsigned long long>(st.frame), static_cast<unsigned long long>(st.zbuf), x0, y0, x1, y1);
					if (gap == G_TFX)
						for (const Vertex& k : m_kicks)
							std::fprintf(stderr, "[gpu]   kick %.4f,%.4f rgba %08x flags %02x\n", (static_cast<int>(k.x) - static_cast<int>(st.xyoffset & 0xFFFFu)) / 16.0,
								(static_cast<int>(k.y) - static_cast<int>((st.xyoffset >> 32) & 0xFFFFu)) / 16.0, k.rgba, k.pad[0]);
				}
				if (gap != G_NOTHING && m_gapSeen[gap].empty()) // in play too (the GS no longer draws what this renderer leaves out)
					std::fprintf(stderr, "[gpu] a draw left out (the first of its kind, render.txt \"gpu gap\"): %s at frame %u: frame %llx alpha %llx "
										 "test %llx tex0 %llx\n", kGapNames[gap], m_frame, static_cast<unsigned long long>(st.frame),
						static_cast<unsigned long long>(st.alpha), static_cast<unsigned long long>(st.test), static_cast<unsigned long long>(st.tex0));
				if (gap != G_NOTHING && m_gapSeen[gap].size() < 3)
					m_gapSeen[gap].push_back({m_frame, programs, st});
			}
		}

		// ---- the records ----
		void Renderer::Records(const u8* p, size_t n)
		{
			const auto t0 = std::chrono::steady_clock::now();
			const u8* const end = p + n;
			while (p < end)
			{
				const u8 kind = *p++;
				++m_n.records;
				switch (kind)
				{
					case K_DRAW:
					{
						State st;
						std::memcpy(&st, p, sizeof(st));
						p += sizeof(st);
						const u8 cls = p[0], programs = p[1];
						p += 4;
						u32 nv, ni;
						std::memcpy(&nv, p, 4);
						std::memcpy(&ni, p + 4, 4);
						p += 8;
						const Vertex* v = reinterpret_cast<const Vertex*>(p);
						p += static_cast<size_t>(nv) * sizeof(Vertex) + static_cast<size_t>(ni) * 4u;
						++m_n.draws;
						if (ni != 0)
						{
							LeftOut(LEFT_INDEXED, "a draw with indices (step 2's list)");
							break;
						}
						m_kicks.resize(nv);
						std::memcpy(m_kicks.data(), v, static_cast<size_t>(nv) * sizeof(Vertex));
						m_cls = cls;
						MakeDraw(st, programs);
						break;
					}
					case K_TRANSFER:
					{
						u64 blit, pos, reg;
						std::memcpy(&blit, p, 8), std::memcpy(&pos, p + 8, 8), std::memcpy(&reg, p + 16, 8);
						const u8 dir = p[24];
						p += 25;
						Transfer(blit, pos, reg, dir);
						break;
					}
					case K_IMAGE:
					case K_MEMORY:
					{
						u32 bytes;
						std::memcpy(&bytes, p, 4);
						p += 4;
						if (kind == K_IMAGE)
							Image(p, bytes);
						else
						{
							++m_n.memories;
							m_writing = false;
							m_mem.Load(p, bytes);
							LoadBuffers();
						}
						p += bytes;
						break;
					}
					case K_PALETTE:
					{
						u64 tex0;
						std::memcpy(&tex0, p, 8);
						p += 9;
						++m_n.palettes;
						m_clut.Apply(tex0, 0, m_mem);
						break;
					}
					case K_SCREEN:
					{
						u32 bytes;
						std::memcpy(&bytes, p, 4);
						p += 4;
						Screen(p, bytes);
						p += bytes;
						break;
					}
					case K_OPTION:
					{
						// step 4 B: a setting changed while drawing; applied at the K_VSYNC that follows
						u32 bytes;
						std::memcpy(&bytes, p, 4);
						p += 4;
						const std::string kv(reinterpret_cast<const char*>(p), bytes);
						p += bytes;
						const size_t eq = kv.find('=');
						if (eq != std::string::npos)
							m_live.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
						break;
					}
					case K_VSYNC:
					{
						u64 regs[16];
						std::memcpy(regs, p, sizeof(regs));
						p += sizeof(regs);
						ApplyLive();
						VSync(regs);
						break;
					}
					case K_RESET:
					{
						// the GS's registers start over (a state load, whose memory follows: K_MEMORY; sceGsResetGraph in
						// System_bringUp and func_0030B298, before the first frame). The video memory keeps its bytes, so God Hand's buffers stay as they are
						++m_n.resets;
						m_writing = false;
						m_clut.Reset();
						break;
					}
					default:
						Error("malformed record " + std::to_string(kind));
						p = end;
						break;
				}
			}
			m_n.ns_work += static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
		}

		bool Renderer::Open(const Settings& set, const std::string& base)
		{
			m_set = set;
			m_nextScale = set.scale;
			m_base = base;
			m_planner.SetSettings(set);
			if (const char* px = std::getenv("KAMITE_GPU_PIXEL"))
				if (std::sscanf(px, "%d,%d,%d,%d", &m_traceFrame, &m_traceX, &m_traceY, &m_traceLastFrame) < 4)
					m_traceLastFrame = m_traceFrame;
			if (const char* alt = std::getenv("KAMITE_GPU_ALT")) // dev probe: <frame>,<draw>,<dir>
			{
				char dir[512] = {};
				if (std::sscanf(alt, "%d,%d,%511s", &m_altFrame, &m_altDraw, dir) == 3)
				{
					m_altDir = dir;
					if (std::FILE* f = std::fopen((m_altDir + "/cb.bin").c_str(), "rb"))
					{
						m_altCb.resize(512);
						m_altCb.resize(std::fread(m_altCb.data(), 1, m_altCb.size(), f));
						std::fclose(f);
					}
					if (std::FILE* f = std::fopen((m_altDir + "/vcb.bin").c_str(), "rb"))
					{
						m_altVcb.resize(64);
						m_altVcb.resize(std::fread(m_altVcb.data(), 1, m_altVcb.size(), f));
						std::fclose(f);
					}
				}
			}
			if (const char* d = std::getenv("KAMITE_GPU_DUMP"))
			{
				// "100,200-210": those frames as <base>.gpupic.<frame>.pam
				for (const char* q = d; *q;)
				{
					char* e = nullptr;
					const unsigned long a = std::strtoul(q, &e, 10);
					unsigned long b = a;
					if (e && *e == '-')
						b = std::strtoul(e + 1, &e, 10);
					for (unsigned long i = a; i <= b && i - a < 4096; i++)
						m_dumpFrames.push_back(static_cast<u32>(i));
					q = e;
					while (*q && (*q < '0' || *q > '9'))
						q++;
				}
				std::sort(m_dumpFrames.begin(), m_dumpFrames.end());
			}
#if defined(__linux__) && !defined(__ANDROID__)
			// no window yet (the swap's step 4): SDL3 is built without X11 / Wayland here, its offscreen driver loads Vulkan
			if (!std::getenv("SDL_VIDEO_DRIVER"))
				SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
#endif
			if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO))
			{
				Error(std::string("SDL video: ") + SDL_GetError());
				return false;
			}
			// vulkan or direct3d12 (the swap's step 3 part 3: its shaders are gpu_shaders.h's DXBC, built on Windows only), the names
			// SDL_GPU gives its drivers: DriverOrder()
			if (m_driver.empty())
				m_driver = DriverOrder().front();
			if (m_driver == "direct3d12" && !(BuiltShaderFormats() & SDL_GPU_SHADERFORMAT_DXBC))
			{
				Error("this build has no DXBC shaders for direct3d12 (gpu_shaderc's D3D12 step failed or isn't on this system: the build log)");
				return false;
			}
#if KAMITE_GLES
			// OpenGL ES draws for play's window (made with gles::Prepare()'s flags), elsewhere for a hidden window of its own
			gles::SetWindow(m_play ? static_cast<SDL_Window*>(ps2x::host::sdlWindow()) : nullptr);
#endif
			m_dev = SDL_CreateGPUDevice(BuiltShaderFormats(), false, m_driver.c_str());
			if (!m_dev)
			{
				Error(std::string("SDL_GPU device: ") + SDL_GetError());
				return false;
			}
			const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(m_dev) & BuiltShaderFormats();
			m_shaderFormat = (formats & SDL_GPU_SHADERFORMAT_SPIRV) ? SDL_GPU_SHADERFORMAT_SPIRV
							 : (formats & SDL_GPU_SHADERFORMAT_DXBC) ? SDL_GPU_SHADERFORMAT_DXBC
																	 : SDL_GPU_SHADERFORMAT_PRIVATE;
			if (!(formats & m_shaderFormat))
			{
				Error(std::string("no shaders built for ") + SDL_GetGPUDeviceDriver(m_dev));
				return false;
			}
			// step 4 B: the BC formats this GPU samples (a replacement in one it lacks is decoded on the CPU); KAMITE_GPU_NO_BC=1 (dev,
			// strip-list.md): as if it had none
			{
				const auto has = [&](SDL_GPUTextureFormat f) {
					return SDL_GPUTextureSupportsFormat(m_dev, f, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
				};
				const char* no_bc = std::getenv("KAMITE_GPU_NO_BC");
				const bool off = no_bc && *no_bc == '1';
				m_bc13 = !off && has(SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM) && has(SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM) &&
						 has(SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM);
				m_bc7 = !off && has(SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM);
			}
			if (!SDL_GPUTextureSupportsFormat(m_dev, m_depthFormat, SDL_GPU_TEXTURETYPE_2D,
					SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER))
			{
				Error("D32_FLOAT depth (sampled) not supported");
				return false;
			}
			SDL_GPUSamplerCreateInfo li = {};
			li.min_filter = li.mag_filter = SDL_GPU_FILTER_LINEAR;
			li.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
			li.address_mode_u = li.address_mode_v = li.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
			li.max_anisotropy = 1.0f;
			li.max_lod = 0.25f;
			m_linear = SDL_CreateGPUSampler(m_dev, &li);
			li.min_filter = li.mag_filter = SDL_GPU_FILTER_NEAREST;
			m_point = SDL_CreateGPUSampler(m_dev, &li);
			SDL_GPUTextureCreateInfo ni = {};
			ni.type = SDL_GPU_TEXTURETYPE_2D;
			ni.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
			ni.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
			ni.width = ni.height = 1, ni.layer_count_or_depth = 1, ni.num_levels = 1;
			m_null = SDL_CreateGPUTexture(m_dev, &ni);
			ClearTarget(m_null, false, 0u, 0.0f);
			if (!MakePipelines())
				return false;
			std::fprintf(stderr, "[gpu] the renderer: SDL_GPU on %s\n", SDL_GetGPUDeviceDriver(m_dev));
			m_flipY = std::strcmp(SDL_GetGPUDeviceDriver(m_dev), "vulkan") == 0 ? 0u : 1u;
			return true;
		}

		void Renderer::Close(std::FILE* report)
		{
			if (m_dev)
			{
				Submit(true);
				CollectSuns(true);
				Collect(true);
			}
			if (report)
			{
				std::fprintf(report, "gpu (step 3): %s; %llu records, %llu draws (drawn %llu, %llu passes, %llu segments, B_SUM parts %llu), "
									 "vsyncs %llu (pictures %llu, none %llu); textures: names reused %llu / hashed %llu, cache hits %llu, made %llu (%.1f MB uploaded), aged out %llu, held %zu, not supported %llu; "
									 "pipelines built at start in %.0f ms, after it %llu; transfers %llu, images %llu, palettes %llu, "
									 "memory loads %llu, resets %llu; %.2f ms a frame on its thread\n",
					m_firstError.empty() ? "ok" : m_firstError.c_str(), static_cast<unsigned long long>(m_n.records),
					static_cast<unsigned long long>(m_n.draws), static_cast<unsigned long long>(m_n.drawn),
					static_cast<unsigned long long>(m_n.passes), static_cast<unsigned long long>(m_n.segments),
					static_cast<unsigned long long>(m_n.under_parts), static_cast<unsigned long long>(m_n.vsyncs),
					static_cast<unsigned long long>(m_n.pictures), static_cast<unsigned long long>(m_n.no_picture),
					static_cast<unsigned long long>(m_namesReused),
					static_cast<unsigned long long>(m_namesHashed), static_cast<unsigned long long>(m_textureHits),
					static_cast<unsigned long long>(m_n.textures_made), static_cast<double>(m_n.texture_bytes) / 1048576.0,
					static_cast<unsigned long long>(m_texturesAged), m_textures.size(), static_cast<unsigned long long>(m_n.unsupported_textures),
					m_n.ms_start,
					static_cast<unsigned long long>(m_n.pipelines_late),
					static_cast<unsigned long long>(m_n.transfers), static_cast<unsigned long long>(m_n.images),
					static_cast<unsigned long long>(m_n.palettes), static_cast<unsigned long long>(m_n.memories),
					static_cast<unsigned long long>(m_n.resets),
					m_n.vsyncs ? static_cast<double>(m_n.ns_work) / 1e6 / static_cast<double>(m_n.vsyncs) : 0.0);
				std::fputs(m_planner.Report().c_str(), report);
				{
					// the gap-closure map's tripwires: replay_verdict.py fails a case on either total
					u64 gaps = 0;
					for (u32 g = G_PRIM; g < G_COUNT; g++)
						gaps += m_planner.Gaps(static_cast<Gap>(g));
					u64 left = gaps, outside = 0;
					for (u64 v : m_left)
						left += v;
					for (u64 v : m_outside)
						outside += v;
					std::fprintf(report, "gpu left out (0 expected): %llu (planner gaps %llu", static_cast<unsigned long long>(left),
						static_cast<unsigned long long>(gaps));
					for (u32 k = 0; k < LEFT_COUNT; k++)
						std::fprintf(report, ", %s %llu", kLeftNames[k], static_cast<unsigned long long>(m_left[k]));
					std::fprintf(report, ")\ngpu outside the model (0 expected): %llu (", static_cast<unsigned long long>(outside));
					for (u32 k = 0; k < OUT_COUNT; k++)
						std::fprintf(report, "%s%s %llu", k ? ", " : "", kOutsideNames[k], static_cast<unsigned long long>(m_outside[k]));
					std::fputs(")\n", report);
					// the family table (census_table.h): draws holding a value the census never found in code
					std::fprintf(report, "gpu outside the census (0 expected): %llu (", static_cast<unsigned long long>(m_census));
					for (size_t k = 0; k < m_censusSeen.size(); k++)
						std::fprintf(report, "%s%s %llu", k ? ", " : "", m_censusSeen[k].first.c_str(), static_cast<unsigned long long>(m_censusSeen[k].second));
					std::fputs(")\n", report);
					std::fprintf(report, "gpu God Hand's buffers read as textures (buffers.h): reads %llu, copies %llu, views made %llu\n",
						static_cast<unsigned long long>(m_viewReads), static_cast<unsigned long long>(m_viewCopies), static_cast<unsigned long long>(m_viewsMade));
				}
				std::fprintf(report, "gpu the sun's flare: asked %llu, answered %llu, skipped %llu (the graphics card too far behind)\n",
					static_cast<unsigned long long>(m_n.suns), static_cast<unsigned long long>(m_n.suns_answered),
					static_cast<unsigned long long>(m_n.suns_skipped));
				// the first draws of each gap (dev: where the renderer's model ends; strip-list.md)
				for (u32 g = 0; g < G_COUNT; g++)
					for (const GapSeen& e : m_gapSeen[g])
						std::fprintf(report, "gpu gap %s: frame %u programs %02x prim %llx frame %llx zbuf %llx test %llx alpha %llx tex0 %llx tex1 %llx clamp %llx\n",
							kGapNames[g], e.frame, e.programs, static_cast<unsigned long long>(e.st.prim), static_cast<unsigned long long>(e.st.frame),
							static_cast<unsigned long long>(e.st.zbuf), static_cast<unsigned long long>(e.st.test),
							static_cast<unsigned long long>(e.st.alpha), static_cast<unsigned long long>(e.st.tex0),
							static_cast<unsigned long long>(e.st.tex1), static_cast<unsigned long long>(e.st.clamp));
				std::fprintf(report, "gpu screen ops (kind: ran / skipped):");
				for (u32 k = 1; k < 16; k++)
					if (m_n.screens[k] || m_n.screens_skipped[k])
						std::fprintf(report, " %u: %llu / %llu", k, static_cast<unsigned long long>(m_n.screens[k]),
							static_cast<unsigned long long>(m_n.screens_skipped[k]));
				std::fputc('\n', report);
			}
			// the digest; kind bit 0x100: a replacement texture not there yet was drawn for that picture
			u64 replaced = 0;
			std::FILE* file = m_base.empty() ? nullptr : std::fopen((m_base + ".gpupic.bin").c_str(), "wb");
			if (file)
				std::fwrite("GHRPIC1\0", 1, 8, file);
			for (size_t i = 0; i < m_pic.size() && m_pic[i][1] != 0u; i++)
			{
				std::array<u32, 4> r = m_pic[i];
				if (r[1] == 2u && i < m_picReplaced.size() && m_picReplaced[i])
				{
					r[1] |= 0x100u;
					++replaced;
				}
				if (file)
					std::fwrite(r.data(), 4, 4, file);
			}
			if (file)
				std::fclose(file);
			if (report)
			{
				std::fprintf(report, "gpu pictures with a texture the GS replaces and this renderer drew without (step 4 B: 0 expected): %llu; shaders %s\n",
					static_cast<unsigned long long>(replaced), m_shaderFormat == SDL_GPU_SHADERFORMAT_DXBC	   ? "DXBC (D3D12)"
					: m_shaderFormat == SDL_GPU_SHADERFORMAT_PRIVATE ? "GLSL ES 3.00 (OpenGL ES)"
																	 : "SPIR-V");
				std::fputs(m_repl.Report().c_str(), report);
				std::fprintf(report,
					"gpu replacement textures drawn: made %llu (%llu decoded from BC on the CPU; BC1-3 %s, BC7 %s), %llu bytes uploaded, draws "
					"without one the GS has %llu; list settings applied %llu, texture cache emptied by them %llu\n",
					static_cast<unsigned long long>(m_hdMade), static_cast<unsigned long long>(m_hdDecoded), m_bc13 ? "on the GPU" : "decoded",
					m_bc7 ? "on the GPU" : "decoded", static_cast<unsigned long long>(m_hdBytes), static_cast<unsigned long long>(m_hdNotDrawn),
					static_cast<unsigned long long>(m_liveApplied), static_cast<unsigned long long>(m_livePurges));
			}
			// step 4 C: the second digest, after Shade Boost / FXAA (kind 4: neither ran); its
			// replaced flag is the first's
			if (std::FILE* post = m_base.empty() ? nullptr : std::fopen((m_base + ".gpupostpic.bin").c_str(), "wb"))
			{
				std::fwrite("GHRPIC1\0", 1, 8, post);
				for (size_t i = 0; i < m_postPic.size() && m_postPic[i][1] != 0u; i++)
				{
					std::array<u32, 4> r = m_postPic[i];
					if (r[1] == 2u && i < m_picReplaced.size() && m_picReplaced[i])
						r[1] |= 0x100u;
					std::fwrite(r.data(), 4, 4, post);
				}
				std::fclose(post);
			}
			if (report)
				std::fprintf(report,
					"gpu last passes (step 4 C): fxaa %d, brightness %d%%: shade boost %llu, fxaa %llu pictures; scale changes %llu, now %.2f%s\n",
					m_set.fxaa ? 1 : 0, m_set.brightness, static_cast<unsigned long long>(m_n.shadeboosts), static_cast<unsigned long long>(m_n.fxaas),
					static_cast<unsigned long long>(m_n.rescales), m_set.scale,
					m_set.raw_shadeboost ? "; the GS's dev Shade Boost values (contrast / saturation / gamma env) are not followed" : "");
		}

		// KAMITE_GPU_PIXEL's read: the picture's (page 0x70) and the shown picture's (page 0) pixel, 0 where the target isn't kept
		void Renderer::TracePixels(u32 out[2])
		{
			out[0] = out[1] = 0;
			Flush();
			for (int k = 0; k < 2; k++)
			{
				Target* t = FindTarget(k == 0 ? 0x70u * 32u : 0u, false);
				if (!t)
					continue;
				Cmd();
				SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, 4, 0};
				SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
				SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
				SDL_GPUTextureRegion src = {t->tex, 0, 0, static_cast<u32>(m_traceX), static_cast<u32>(m_traceY), 0, 1, 1, 1};
				SDL_GPUTextureTransferInfo dst = {tb, 0, 1, 1};
				SDL_DownloadFromGPUTexture(cp, &src, &dst);
				SDL_EndGPUCopyPass(cp);
				Submit(true);
				std::memcpy(&out[k], SDL_MapGPUTransferBuffer(m_dev, tb, false), 4);
				SDL_UnmapGPUTransferBuffer(m_dev, tb);
				SDL_ReleaseGPUTransferBuffer(m_dev, tb);
			}
		}

		// after a screen op of the traced frame (the GS's side: compat/NativeRenderVK.cpp PixelProbe, KAMITE_GS_PIXEL)
		void Renderer::TraceScreen(u32 kind)
		{
			u32 v[2];
			TracePixels(v);
			if (v[0] != m_traceLast || v[1] != m_traceShown)
				std::fprintf(stderr, "[gpu] pixel %d,%d frame %u: screen op %u -> picture %08x shown %08x\n", m_traceX, m_traceY, m_frame,
					kind, v[0], v[1]);
			m_traceLast = v[0], m_traceShown = v[1];
		}

		void Renderer::Trace(const Plan& plan)
		{
			++m_traceDraw;
			u32 v[2];
			TracePixels(v);
			if (v[0] != m_traceLast || v[1] != m_traceShown)
			{
				std::fprintf(stderr,
					"[gpu] pixel %d,%d frame %u: draw %u to %x -> picture %08x shown %08x (was %08x %08x): tfx %u iip %d persp %d fog %d lod %d "
					"zfloor %d zclamp %d af %u, passes %u [atst %u blend %u const %d zwe %d colour %d] [atst %u blend %u const %d zwe %d colour %d], "
					"ztst %u, keep alpha %d, sampler %02x, tex0 %016llx, prims %zu, read %d,%d-%d,%d\n",
					m_traceX, m_traceY, m_frame, m_traceDraw, plan.rt.tbp0, v[0], v[1], m_traceLast, m_traceShown, plan.tfx, plan.iip, plan.persp,
					plan.fog, plan.lod, plan.zfloor, plan.zclamp, plan.af, plan.npass, plan.pass[0].atst, plan.pass[0].blend,
					plan.pass[0].blend_const ? 1 : 0, plan.pass[0].zwe ? 1 : 0, plan.pass[0].color ? 1 : 0, plan.pass[1].atst, plan.pass[1].blend,
					plan.pass[1].blend_const ? 1 : 0, plan.pass[1].zwe ? 1 : 0, plan.pass[1].color ? 1 : 0, plan.ztst, plan.keep_alpha ? 1 : 0,
					plan.sampler, static_cast<unsigned long long>(plan.tex0), plan.idx.size() / 3, plan.read[0], plan.read[1], plan.read[2],
					plan.read[3]);
				m_traceLast = v[0], m_traceShown = v[1];
				// the draw's inputs, laid out as the GS's side writes its live draw's (NativeRenderVK.cpp g_probeDraw): the push
				// constants (64 bytes), counts, vertices, indices: gpu_draw_<frame>_<draw>.bin in the working folder
				char name[64];
				std::snprintf(name, sizeof(name), "gpu_draw_%u_%u.bin", m_frame, m_traceDraw);
				if (std::FILE* file = std::fopen(name, "wb"))
				{
					float pc[16] = {plan.vertex_scale[0], plan.vertex_scale[1], plan.vertex_offset[0], plan.vertex_offset[1], plan.st_scale[0],
						plan.st_scale[1], 0.0f, plan.depth_scale, plan.fog_aref[0], plan.fog_aref[1], plan.fog_aref[2], plan.fog_aref[3],
						plan.max_depth_ps, 0.0f, 0.0f, 0.0f};
					std::memcpy(&pc[6], &plan.max_depth, 4);
					const u32 counts[4] = {static_cast<u32>(plan.verts.size()), static_cast<u32>(plan.idx.size()), plan.sampler,
						m_lastTex ? static_cast<u32>(m_lastTex->w | (m_lastTex->h << 16)) : 0u};
					std::fwrite(pc, 4, 16, file);
					std::fwrite(counts, 4, 4, file);
					std::fwrite(plan.verts.data(), sizeof(Vtx), plan.verts.size(), file);
					std::fwrite(plan.idx.data(), 2, plan.idx.size(), file);
					std::fclose(file);
				}
				// the texture it sampled (RGBA8): gpu_draw_<frame>_<draw>.tex
				if (m_lastTex && m_lastTex->tex)
				{
					const u32 w = static_cast<u32>(m_lastTex->w), h = static_cast<u32>(m_lastTex->h);
					Cmd();
					SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * 4u, 0};
					SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
					SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
					SDL_GPUTextureRegion src = {m_lastTex->tex, 0, 0, 0, 0, 0, w, h, 1};
					SDL_GPUTextureTransferInfo dst = {tb, 0, w, h};
					SDL_DownloadFromGPUTexture(cp, &src, &dst);
					SDL_EndGPUCopyPass(cp);
					Submit(true);
					std::snprintf(name, sizeof(name), "gpu_draw_%u_%u.tex", m_frame, m_traceDraw);
					if (std::FILE* file = std::fopen(name, "wb"))
					{
						const u32 wh[2] = {w, h};
						std::fwrite(wh, 4, 2, file);
						std::fwrite(SDL_MapGPUTransferBuffer(m_dev, tb, false), 4, w * h, file);
						SDL_UnmapGPUTransferBuffer(m_dev, tb);
						std::fclose(file);
					}
					SDL_ReleaseGPUTransferBuffer(m_dev, tb);
				}
			}
		}

		void Renderer::SetSettings(const Settings& set)
		{
			if (set.scale != m_set.scale && !m_targets.empty() && !m_liveOwned)
				Error("the scale changed while drawing (not followed)");
			const Settings live = m_set;
			m_set = set;
			if (m_liveOwned)
			{
				// step 4 B: once the list carried a texture option (K_OPTION), the list's value stands (the tap's is the open's)
				m_set.crunchy = live.crunchy, m_set.trilinear = live.trilinear, m_set.anisotropy = live.anisotropy;
				m_set.fxaa = live.fxaa, m_set.brightness = live.brightness, m_set.scale = live.scale; // step 4 C
			}
			else
				m_nextScale = m_set.scale;
			m_planner.SetSettings(m_set);
			std::fprintf(stderr,
				"[gpu] settings: scale %.2f, crunchy %d, trilinear %d, anisotropy %d, precise depth %d, perspective shading %d, "
				"depth of field %d, fxaa %d, brightness %d\n",
				m_set.scale, m_set.crunchy, m_set.trilinear, m_set.anisotropy, m_set.precise_depth ? 1 : 0,
				m_set.perspective_shading ? 1 : 0, m_set.dof ? 1 : 0, m_set.fxaa ? 1 : 0, m_set.brightness);
		}

		// ---- the thread ----
		struct Shared
		{
			std::mutex m;
			std::condition_variable cv;
			std::deque<std::vector<u8>> chunks;
			bool stop = false;
			std::vector<u8> pending; // the render thread's: bytes of a record not whole yet
			std::unique_ptr<Renderer> renderer;
			std::thread thread;
			bool on = false;
			bool open_ok = false;
			std::mutex settings_m;
			Settings settings;
			u32 settings_gen = 0; // changed by the option tap
			// step 4 B: the replacement folders the GS opened with (texture_dir / _extra / _first / _sync / _precache) and the files
			// texture_add handed it before the list carried them (boot), for the render thread's Renderer::OpenTextures
			std::vector<std::pair<std::string, std::string>> tex_open;
			std::vector<std::string> tex_adds;
			bool tex_opened = false;
			bool settled = false; // (under m) the GS gave the settings it opens with ("settled"): records wait for it
			// stage A (under m): a save state's GS memory asked of the render thread once the list so far is drawn (SnapshotHook)
			bool snap_req = false, snap_done = false;
			std::vector<u8> snap_out;
			std::condition_variable snap_cv;
			std::condition_variable room_cv; // stage A: Tap waits on it while the render thread is kMaxChunks behind
			u64 tap_waits = 0;
			// The sun flare's newest answer, from the render thread to the game's (SunDepth)
			std::mutex sun_m;
			u32 sun_question = 0;
			u16 sun_depth[kSunPixels] = {};
			// step 4 D, play (BeginPlay): the shown pictures, from the render thread to the host thread's
			// present (three: the latest, the one a present may still read, one to copy into); the GS's present settings
			bool play = false;
			struct Shown
			{
				SDL_GPUTexture* tex = nullptr;
				int w = 0, h = 0;
				bool blank = false;	  // Merge had nothing: black
				int nw = 0, nh = 0;	  // its size in GS pixels (the overlays' mapping)
				u32 lines = 0;		  // its hitbox lines (host_ui LinesForPicture)
				SDL_GPUFence* fence = nullptr; // the last present that read it
			};
			std::mutex shown_m;
			std::condition_variable shown_cv;
			std::array<Shown, 3> shown;
			int shown_latest = -1;
			u64 shown_seq = 0, shown_dropped = 0;
			std::atomic<float> custom_aspect{0.0f}; // options "aspect" (Bridge.cpp g_customAspect)
			std::atomic<int> present_filter{2};		// options "present_filter" (PCSX2's LinearPresent: 0 off = nearest)
			bool present_failed = false;			// (host thread) our device / window failed: the GS shown instead
		};
		Shared& S()
		{
			static Shared s;
			return s;
		}
		bool Playing() { return S().play; }
		void PublishSun(u32 question, const u16 (&depth)[kSunPixels])
		{
			Shared& s = S();
			std::lock_guard<std::mutex> lock(s.sun_m);
			s.sun_question = question;
			std::copy(std::begin(depth), std::end(depth), std::begin(s.sun_depth));
		}
		constexpr size_t kMaxChunks = 64; // the list's chunks (64-200 KB each) the render thread may be behind

		void PublishShown(SDL_GPUDevice* dev, SDL_GPUCommandBuffer*& cmd, SDL_GPUTexture* from, int w, int h, int nw, int nh, u32 lines)
		{
			Shared& s = S();
			std::unique_lock<std::mutex> lock(s.shown_m);
			int pick = -1;
			for (int i = 0; i < 3 && pick < 0; i++)
			{
				Shared::Shown& slot = s.shown[static_cast<size_t>(i)];
				if (i == s.shown_latest)
					continue;
				if (slot.fence && SDL_QueryGPUFence(dev, slot.fence))
				{
					SDL_ReleaseGPUFence(dev, slot.fence);
					slot.fence = nullptr;
				}
				if (!slot.fence)
					pick = i;
			}
			if (pick < 0) // both others still read by presents in flight: this picture is skipped
			{
				++s.shown_dropped;
				return;
			}
			Shared::Shown& slot = s.shown[static_cast<size_t>(pick)];
			slot.blank = from == nullptr;
			slot.nw = nw, slot.nh = nh;
			slot.lines = lines;
			if (from)
			{
				if (!slot.tex || slot.w != w || slot.h != h)
				{
					if (slot.tex)
						SDL_ReleaseGPUTexture(dev, slot.tex);
					SDL_GPUTextureCreateInfo ci = {};
					ci.type = SDL_GPU_TEXTURETYPE_2D;
					ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
					ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
					ci.width = static_cast<u32>(w), ci.height = static_cast<u32>(h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
					slot.tex = SDL_CreateGPUTexture(dev, &ci);
					slot.w = w, slot.h = h;
				}
				if (!slot.tex)
					return;
				lock.unlock(); // the slot is neither the latest nor read: the host thread doesn't touch it
				SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
				SDL_GPUTextureLocation a = {from, 0, 0, 0, 0, 0};
				SDL_GPUTextureLocation b = {slot.tex, 0, 0, 0, 0, 0};
				SDL_CopyGPUTextureToTexture(cp, &a, &b, static_cast<u32>(w), static_cast<u32>(h), 1, false);
				SDL_EndGPUCopyPass(cp);
				SDL_SubmitGPUCommandBuffer(cmd); // before the host's present that reads it is submitted (one queue, in order)
				cmd = nullptr;
				lock.lock();
			}
			s.shown_latest = pick;
			++s.shown_seq;
			s.shown_cv.notify_one();
		}

		void Run(); // the render thread (below)
		std::atomic<const char*> g_apiName{"none yet"}; // ApiName

		// the host thread (ps2x::host presenter): our device opened and the render thread started at the first call, the window
		// The host thread: the window is the device's (SDL_ClaimWindowForGPUDevice), until ReleaseWindow gives it back
		bool g_windowClaimed = false;

		// claimed, then each call presents the latest shown picture once (waiting a little for a new one)
		void PresentOnHost()
		{
			Shared& s = S();
			if (!s.play || s.present_failed)
				return;
			SDL_Window* win = static_cast<SDL_Window*>(ps2x::host::sdlWindow());
			if (!win)
				return;
			kamite::host_ui::Tick(); // the host UI's hotkeys, whether this call presents or not
			bool& claimed = g_windowClaimed;
			static SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
			static bool modeSet = false;
			static u64 presentedSeq = 0;
			static auto lastPresent = std::chrono::steady_clock::now();
			static std::array<SDL_GPUFence*, 4> inFlight{};
			const auto fail = [&](const std::string& why) {
				s.present_failed = true;
				// K's Q6: nothing else draws: the requirement named, the reason logged, exit
				std::fprintf(stderr, "[gpu] the renderer can't present (%s): no graphics API works on this PC; exiting\n", why.c_str());
				std::fflush(stderr);
				const char* headless = std::getenv("KAMITE_HEADLESS");
				if (!(headless && *headless == '1'))
					SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "God Hand: Rearmed",
						("God Hand: Rearmed needs a graphics card with Direct3D 12, Vulkan 1.0 or OpenGL ES 3.0 and a "
						 "current driver; none of them could start on this PC.\n\nThe reason is in logs\\godhand.log:\n" + why).c_str(),
						win);
				std::_Exit(1);
			};
			if (!s.renderer)
			{
				Settings set;
				{
					std::lock_guard<std::mutex> lock(s.settings_m);
					set = s.settings;
				}
				// step 4 E: GraphicsAPI's driver, the other one when it doesn't open (DriverOrder)
				std::string why;
				for (const std::string& driver : DriverOrder())
				{
					s.renderer = std::make_unique<Renderer>();
					s.renderer->m_play = true;
					s.renderer->m_driver = driver;
					s.open_ok = s.renderer->Open(set, "");
					if (s.open_ok)
						break;
					why += (why.empty() ? "" : "; ") + driver + ": " + s.renderer->FirstError();
					std::fprintf(stderr, "[gpu] the new renderer can't open on %s (%s)\n", driver.c_str(), s.renderer->FirstError().c_str());
					s.renderer->Close(nullptr);
				}
				if (!s.open_ok)
					return fail("device: " + why);
				s.thread = std::thread(Run);
				const char* driver = SDL_GetGPUDeviceDriver(s.renderer->Device());
				g_apiName = std::strcmp(driver, "direct3d12") == 0 ? "Direct3D 12" : std::strcmp(driver, "vulkan") == 0 ? "Vulkan" : "OpenGL ES";
				std::fprintf(stderr, "[gpu] the renderer draws and presents on %s\n", driver);
			}
			SDL_GPUDevice* dev = s.renderer->Device();
			if (!claimed)
			{
				if (!SDL_ClaimWindowForGPUDevice(dev, win))
					return fail(std::string("window: ") + SDL_GetError());
				claimed = true;
				// SDL's blit pipeline for the swapchain's format built now, not at the first picture (no pipeline while playing)
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GetGPUSwapchainTextureFormat(dev, win);
				ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
				ci.width = ci.height = 4, ci.layer_count_or_depth = 1, ci.num_levels = 1;
				SDL_GPUTexture* dst = SDL_CreateGPUTexture(dev, &ci);
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
				SDL_GPUTexture* src = SDL_CreateGPUTexture(dev, &ci);
				if (dst && src)
				{
					SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(dev);
					for (SDL_GPUFilter filter : {SDL_GPU_FILTER_LINEAR, SDL_GPU_FILTER_NEAREST})
					{
						SDL_GPUBlitInfo bi = {};
						bi.source = {src, 0, 0, 0, 0, 4, 4};
						bi.destination = {dst, 0, 0, 0, 0, 4, 4};
						bi.load_op = SDL_GPU_LOADOP_CLEAR;
						bi.filter = filter;
						SDL_BlitGPUTexture(cb, &bi);
					}
					SDL_GPUFence* f = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
					if (f)
					{
						SDL_WaitForGPUFences(dev, true, &f, 1);
						SDL_ReleaseGPUFence(dev, f);
					}
				}
				if (dst)
					SDL_ReleaseGPUTexture(dev, dst);
				if (src)
					SDL_ReleaseGPUTexture(dev, src);
				kamite::host_ui::Open(dev, win); // the overlays' ImGui and its pipeline (step 4 D2)
			}
			// VSync (Display): ON = mailbox (no tearing, no wait: the GS's mode 2), VSYNC where there is none; OFF = immediate
			const bool vsync = ps2_host_display::vsyncEnabled();
			SDL_GPUPresentMode want = vsync ? SDL_GPU_PRESENTMODE_MAILBOX : SDL_GPU_PRESENTMODE_IMMEDIATE;
			if (!SDL_WindowSupportsGPUPresentMode(dev, win, want))
				want = !vsync && SDL_WindowSupportsGPUPresentMode(dev, win, SDL_GPU_PRESENTMODE_MAILBOX) ? SDL_GPU_PRESENTMODE_MAILBOX
																										  : SDL_GPU_PRESENTMODE_VSYNC;
			if (!modeSet || want != mode)
			{
				if (SDL_SetGPUSwapchainParameters(dev, win, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, want))
				{
					mode = want, modeSet = true;
					std::fprintf(stderr, "[gpu] present mode: %s (VSync %s)\n",
						want == SDL_GPU_PRESENTMODE_MAILBOX ? "mailbox" : want == SDL_GPU_PRESENTMODE_IMMEDIATE ? "immediate" : "vsync",
						vsync ? "on" : "off");
				}
			}
			for (SDL_GPUFence*& f : inFlight)
				if (f && SDL_QueryGPUFence(dev, f))
				{
					SDL_ReleaseGPUFence(dev, f);
					f = nullptr;
				}
			// a new picture, or the old one again after 100 ms (a resize, the window shown again)
			int slotIndex = -1;
			Shared::Shown slot;
			{
				std::unique_lock<std::mutex> lock(s.shown_m);
				s.shown_cv.wait_for(lock, std::chrono::milliseconds(20), [&] { return s.shown_seq != presentedSeq; });
				const bool fresh = s.shown_seq != presentedSeq;
				if (!fresh && std::chrono::steady_clock::now() - lastPresent < std::chrono::milliseconds(100))
					return;
				presentedSeq = s.shown_seq;
				slotIndex = s.shown_latest;
				if (slotIndex >= 0)
					slot = s.shown[static_cast<size_t>(slotIndex)];
			}
			SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(dev);
			if (!cb)
				return;
			SDL_GPUTexture* sc = nullptr;
			Uint32 sw = 0, sh = 0;
			if (!SDL_WaitAndAcquireGPUSwapchainTexture(cb, win, &sc, &sw, &sh) || !sc)
			{
				SDL_CancelGPUCommandBuffer(cb); // minimised: no swapchain texture
				return;
			}
			float r[4] = {0.0f, 0.0f, 0.0f, 0.0f};
			if (slotIndex >= 0 && !slot.blank && slot.tex)
				PresentRect(static_cast<float>(sw), static_cast<float>(sh), ps2x::gs::aspectMode(),
					s.custom_aspect.load(std::memory_order_relaxed), r);
			const int x0 = std::max(0, static_cast<int>(r[0])), y0 = std::max(0, static_cast<int>(r[1]));
			const int x1 = std::min(static_cast<int>(sw), static_cast<int>(r[2])), y1 = std::min(static_cast<int>(sh), static_cast<int>(r[3]));
			if (x1 > x0 && y1 > y0)
			{
				SDL_GPUBlitInfo bi = {};
				bi.source = {slot.tex, 0, 0, 0, 0, static_cast<u32>(slot.w), static_cast<u32>(slot.h)};
				bi.destination = {sc, 0, 0, static_cast<u32>(x0), static_cast<u32>(y0), static_cast<u32>(x1 - x0), static_cast<u32>(y1 - y0)};
				bi.load_op = SDL_GPU_LOADOP_CLEAR;
				bi.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
				bi.filter = s.present_filter.load(std::memory_order_relaxed) == 0 ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
				SDL_BlitGPUTexture(cb, &bi);
			}
			else
			{
				SDL_GPUColorTargetInfo ct = {};
				ct.texture = sc;
				ct.load_op = SDL_GPU_LOADOP_CLEAR;
				ct.store_op = SDL_GPU_STOREOP_STORE;
				ct.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
				SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &ct, 1, nullptr));
			}
			kamite::host_ui::Frame(cb, sc, sw, sh, r, static_cast<float>(slot.nw), static_cast<float>(slot.nh), slot.lines); // the overlays over it
			SDL_GPUFence* f = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
			lastPresent = std::chrono::steady_clock::now();
			ps2x::host::NotePresented(); // F3's "Screen" (stage A: the GS's presents are gone)
			if (f && slotIndex >= 0)
			{
				std::lock_guard<std::mutex> lock(s.shown_m);
				Shared::Shown& held = s.shown[static_cast<size_t>(slotIndex)];
				if (held.fence)
					SDL_ReleaseGPUFence(dev, held.fence);
				held.fence = f; // PublishShown leaves this slot alone until the present has read it
			}
			else if (f)
			{
				bool kept = false;
				for (SDL_GPUFence*& slotFence : inFlight)
					if (!slotFence)
					{
						slotFence = f, kept = true;
						break;
					}
				if (!kept)
				{
					SDL_WaitForGPUFences(dev, true, &f, 1);
					SDL_ReleaseGPUFence(dev, f);
				}
			}
		}

		// whole records at the start of bytes (the frame list's layout); the rest stays pending
		size_t WholeRecords(const std::vector<u8>& b)
		{
			size_t at = 0;
			for (;;)
			{
				const size_t start = at;
				if (at >= b.size())
					return at;
				const u8 kind = b[at++];
				size_t need = 0;
				const auto has = [&](size_t n) { return b.size() - at >= n; };
				switch (kind)
				{
					case K_DRAW:
					{
						if (!has(sizeof(State) + 12))
							return start;
						u32 nv, ni;
						std::memcpy(&nv, &b[at + sizeof(State) + 4], 4);
						std::memcpy(&ni, &b[at + sizeof(State) + 8], 4);
						need = sizeof(State) + 12 + static_cast<size_t>(nv) * sizeof(Vertex) + static_cast<size_t>(ni) * 4u;
						break;
					}
					case K_TRANSFER: need = 25; break;
					case K_PALETTE: need = 9; break;
					case K_VSYNC: need = 128; break;
					case K_RESET: need = 0; break;
					case K_SCREEN:
					case K_IMAGE:
					case K_MEMORY:
					case K_OPTION:
					{
						if (!has(4))
							return start;
						u32 bytes;
						std::memcpy(&bytes, &b[at], 4);
						need = 4u + bytes;
						break;
					}
					default:
						return b.size(); // malformed: the renderer reports it
				}
				if (!has(need))
					return start;
				at += need;
			}
		}

		void Tap(const uint8_t* bytes, size_t size)
		{
			Shared& s = S();
			std::unique_lock<std::mutex> lock(s.m);
			if (!s.on)
				return;
			s.chunks.emplace_back(bytes, bytes + size);
			s.cv.notify_one();
			// the swap's step 5 item 4, stage A: no GS thread's queue holds the game back any more: a
			// render thread behind waits the front end here, so the list can't pile up (ELVIS_1MINUTE on lavapipe: 3.9 GB, killed).
			// Not before the settings: records wait for them (Run), and the first chunk comes before them (gs_list_backend.cpp)
			if (s.settled && s.chunks.size() >= kMaxChunks)
			{
				++s.tap_waits;
				s.room_cv.wait(lock, [&] { return s.stop || !s.on || s.chunks.size() < kMaxChunks / 2; });
			}
		}

		void OptionTap(const char* key, const char* value)
		{
			Shared& s = S();
			if (std::strcmp(key, "settled") == 0)
			{
				// every setting is given (gs_settings.cpp settleRenderer): the render thread may draw
				std::lock_guard<std::mutex> lock(s.m);
				s.settled = true;
				s.cv.notify_one();
				return;
			}
			std::lock_guard<std::mutex> lock(s.settings_m);
			const std::string k = key;
			if (k == "texture_dir" || k == "texture_extra" || k == "texture_first" || k == "texture_sync" || k == "texture_precache")
			{
				// the open's (a later one reaches the list as K_OPTION: gs_frame_list.h liveOption)
				if (!s.tex_opened)
					s.tex_open.emplace_back(k, value);
				return;
			}
			if (k == "texture_add")
			{
				s.tex_adds.emplace_back(value);
				return;
			}
			if (k == "aspect") // the present rect's (step 4 D): Bridge.cpp's range
			{
				const float a = static_cast<float>(std::atof(value));
				s.custom_aspect.store(a > 0.5f && a < 5.0f ? a : 0.0f, std::memory_order_relaxed);
				return;
			}
			if (k == "present_filter")
			{
				s.present_filter.store(std::clamp(std::atoi(value), 0, 2), std::memory_order_relaxed);
				return;
			}
			static const bool log = [] {
				const char* on = std::getenv("KAMITE_GPU_CHECK");
				return on && *on == '1';
			}();
			if (log)
				std::fprintf(stderr, "[gpu] option %s=%s\n", key, value);
			const float f = static_cast<float>(std::atof(value));
			const int i = std::atoi(value);
			if (k == "scale")
				s.settings.scale = std::max(1.0f, f);
			else if (k == "crunchy")
				s.settings.crunchy = std::clamp(i, 0, 2);
			else if (k == "trilinear")
				s.settings.trilinear = std::clamp(i, -1, 2);
			else if (k == "anisotropy")
				s.settings.anisotropy = std::clamp(i, 0, 16);
			else if (k == "precise_depth")
				s.settings.precise_depth = i != 0;
			else if (k == "perspective_shading")
				s.settings.perspective_shading = i != 0;
			else if (k == "dof")
				s.settings.dof = i != 0;
			else if (k == "fxaa") // step 4 C
				s.settings.fxaa = i != 0;
			else if (k == "brightness_percent")
				s.settings.brightness = i;
			else if (k == "shadeboost" || k == "brightness" || k == "contrast" || k == "saturation" || k == "gamma")
				s.settings.raw_shadeboost = true; // the GS's dev env Shade Boost: the second digest will differ (render.txt says so)
			else
				return;
			++s.settings_gen;
		}

		// the GS's settings: the image options at its open (the option tap), and three it reads from the environment itself at
		// start (depth of field, precise depth, perspective shading); a change while playing (the F2
		// menu) reaches the tap but not a renderer already drawing (replays don't change them)
		const bool g_optionTapInstalled = [] {
			ps2x::gs::frame::setOptionTap(&OptionTap);
			const auto off = [](const char* name, char value) {
				const char* v = std::getenv(name);
				return v && *v == value;
			};
			Settings& set = S().settings;
			set.dof = !off("KAMITE_DEPTH_OF_FIELD", '0');
			set.precise_depth = !off("KAMITE_PRECISE_DEPTH", '0');
			set.perspective_shading = !off("KAMITE_PERSPECTIVE_SHADING", '0');
			return true;
		}();

		void Run()
		{
			ThreadNaming::SetCurrentThreadName("RenderThread"); // profilers; thread_policy.cpp places it by this name
			Shared& s = S();
			u32 gen = 0;
			{
				std::lock_guard<std::mutex> lock(s.settings_m);
				gen = s.settings_gen;
			}
			bool unsettled = false;
			for (;;)
			{
				// The GS opens at its first packet, after the frame list handed that chunk here (gs_frontend.cpp: take() taps it,
				// then RawGif): its settings ("scale" and the rest, then "settled") come after the first records, so records wait
				// for them (KICK_ROCKS at 2x: pictures 0 / 1 drawn at 1x when the thread got there first). A GS that never says
				// (no GS process): drawn with the defaults once 4096 chunks wait, or at the end.
				std::vector<u8> chunk;
				{
					std::unique_lock<std::mutex> lock(s.m);
					s.cv.wait(lock, [&] {
						return s.stop || (s.snap_req && s.chunks.empty()) || (!s.chunks.empty() && (s.settled || s.chunks.size() >= 4096u));
					});
					if (s.snap_req && s.chunks.empty())
					{
						// stage A: a save state's GS memory, every chunk before the request drawn
						lock.unlock();
						std::vector<u8> out;
						if (s.open_ok)
							s.renderer->Snapshot(out);
						lock.lock();
						s.snap_out = std::move(out);
						s.snap_req = false;
						s.snap_done = true;
						s.snap_cv.notify_all();
						continue;
					}
					if (s.chunks.empty())
						return;
					if (!s.settled && !unsettled)
					{
						unsettled = true;
						std::fprintf(stderr, "[gpu] the GS gave no settings: drawn with the defaults\n");
					}
					chunk = std::move(s.chunks.front());
					s.chunks.pop_front();
					if (s.chunks.size() < kMaxChunks / 2)
						s.room_cv.notify_all();
				}
				{
					std::lock_guard<std::mutex> lock(s.settings_m);
					if (gen != s.settings_gen && s.open_ok)
						s.renderer->SetSettings(s.settings);
					gen = s.settings_gen;
					if (!s.tex_opened && s.open_ok)
					{
						// the GS has opened (or never will): its replacement folders listed as its open lists them, before any draw
						s.tex_opened = true;
						s.renderer->OpenTextures(s.tex_open, s.tex_adds);
					}
				}
				s.pending.insert(s.pending.end(), chunk.begin(), chunk.end());
				const size_t whole = WholeRecords(s.pending);
				if (whole && s.open_ok)
				{
					s.renderer->Records(s.pending.data(), whole);
				}
				if (s.open_ok)
					s.renderer->CollectSuns(false);
				s.pending.erase(s.pending.begin(), s.pending.begin() + static_cast<std::ptrdiff_t>(whole));
			}
		}
		// Stage A (gs_list_backend.h SnapshotFn; the EE thread, the front end's lock held, the list handed on): the render thread
		// draws what came before, writes every target back into its GS memory and hands a copy over
		bool SnapshotHook(std::vector<uint8_t>& out)
		{
			Shared& s = S();
			std::unique_lock<std::mutex> lock(s.m);
			if (!s.on || !s.open_ok || !s.thread.joinable())
				return false;
			s.snap_req = true;
			s.snap_done = false;
			s.cv.notify_one();
			if (!s.snap_cv.wait_for(lock, std::chrono::seconds(30), [&] { return s.snap_done; }))
			{
				s.snap_req = false;
				std::fprintf(stderr, "[gpu] save state: the render thread didn't hand its GS memory over in 30 s\n");
				return false;
			}
			s.snap_done = false;
			out = std::move(s.snap_out);
			return !out.empty();
		}
	} // namespace

	bool Begin(const std::string& reportBase)
	{
		(void)g_optionTapInstalled;
		if (!ps2x::gs::frame::on())
			return false;
		Shared& s = S();
		Settings set;
		{
			std::lock_guard<std::mutex> lock(s.settings_m);
			set = s.settings;
		}
		s.renderer = std::make_unique<Renderer>();
		// the device is opened on the render thread's behalf here (SDL wants its video subsystem on the main thread's side of
		// things only for windows; offscreen it doesn't care): the thread owns it from now on
		s.open_ok = s.renderer->Open(set, reportBase);
		{
			std::lock_guard<std::mutex> lock(s.m);
			s.on = true;
			s.stop = false;
		}
		ps2x::gs::frame::setTap(&Tap);
		GSListBackend::SetSnapshotHook(&SnapshotHook);
		s.thread = std::thread(Run);
		std::fprintf(stderr, "[gpu] the renderer in a replay: %s\n", s.open_ok ? "drawing" : "the device didn't open");
		return s.open_ok;
	}

	bool BeginPlay()
	{
		(void)g_optionTapInstalled;
		Shared& s = S();
		if (s.play || s.renderer)
			return false;
		s.play = true;
		{
			std::lock_guard<std::mutex> lock(s.m);
			s.on = true;
			s.stop = false;
		}
		ps2x::gs::frame::setTap(&Tap);
		GSListBackend::SetSnapshotHook(&SnapshotHook);
		ps2x::host::SetPresenter(&PresentOnHost); // the device opens at the first present (the window's thread)
		std::fprintf(stderr, "[gpu] play: the frame list taken from the start\n");
		return true;
	}

	uint32_t SunDepth(uint16_t (&depth)[16])
	{
		Shared& s = S();
		std::lock_guard<std::mutex> lock(s.sun_m);
		std::copy(std::begin(s.sun_depth), std::end(s.sun_depth), std::begin(depth));
		return s.sun_question;
	}

	const char* ApiName() { return g_apiName; }

	// At exit (ps2x::host::CloseHostWindow, the host thread, after the game thread has stopped): the render thread stopped and
	// the window's swap chain given back to Windows before the process is ended. Ended with the swap chain still claimed, a
	// full-screen flip-model swap chain on an HDR display could leave the desktop dark (its SDR brightness wrong) until HDR
	// was switched off and on again in Windows' settings.
	void ReleaseWindow()
	{
		Shared& s = S();
		if (!s.renderer)
			return;
		{
			std::lock_guard<std::mutex> lock(s.m);
			s.stop = true;
			s.on = false;
			s.cv.notify_one();
			s.room_cv.notify_all();
		}
		if (s.thread.joinable())
			s.thread.join();
		s.present_failed = true; // no present after this one
		SDL_Window* win = static_cast<SDL_Window*>(ps2x::host::sdlWindow());
		SDL_GPUDevice* dev = s.renderer->Device();
		if (!g_windowClaimed || !win || !dev || std::strcmp(g_apiName, "OpenGL ES") == 0)
			return;
		SDL_WaitForGPUIdle(dev);
		SDL_ReleaseWindowFromGPUDevice(dev, win);
		g_windowClaimed = false;
		std::fprintf(stderr, "[gpu] the window's swap chain released at exit\n");
	}

	void InstallWindowPrep()
	{
		ps2x::host::SetWindowPrep(&PrepareWindow);
		ps2x::host::SetWindowRelease(&ReleaseWindow);
	}

	void End(std::FILE* report)
	{
		Shared& s = S();
		if (!s.renderer)
			return;
		GSListBackend::SetSnapshotHook(nullptr);
		ps2x::gs::frame::setTap(nullptr);
		{
			std::lock_guard<std::mutex> lock(s.m);
			s.stop = true;
			s.on = false;
			s.cv.notify_one();
			s.room_cv.notify_all();
		}
		if (s.thread.joinable())
			s.thread.join();
		s.renderer->Close(report);
		if (report)
		{
			std::fprintf(report, "gpu the list's back pressure: the front end waited %llu times for the render thread (%zu chunks behind)\n",
				static_cast<unsigned long long>(s.tap_waits), kMaxChunks);
		}
		s.renderer.reset();
	}

	int PipelineCheck(const char* driver)
	{
#if defined(_WIN32)
		_putenv_s("KAMITE_GPU_DRIVER", driver);
#else
		setenv("KAMITE_GPU_DRIVER", driver, 1);
#endif
		Renderer r;
		const bool ok = r.Open(Settings{}, "");
		r.Close(nullptr);
		std::fprintf(stderr, "[gpu] pipeline check on %s: %s\n", driver, ok ? "every pipeline built" : r.FirstError().c_str());
		return ok ? 0 : 1;
	}
} // namespace kamite::gpu
