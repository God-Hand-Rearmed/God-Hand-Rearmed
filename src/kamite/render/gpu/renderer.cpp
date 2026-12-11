// The new renderer on SDL_GPU (gpu.h; the tech deck's claude/swap-plan.md "Step 3 part 2"): the frame list's records in order,
// on a thread of its own. Draws (draw_plan.h's plans) batched into render passes; the screen effects as pcsx2gs's
// compat/NativeScreen.cpp makes them; the merge as PCSX2's GSRenderer::Merge for this game (one circuit, a copy); every merged
// picture hashed as pcsx2gs's PIC_HASH (native_diff.glsl) into <base>.gpupic.bin, the same records as <base>.pic.bin.
#include "kamite/render/gpu/gpu.h"

#include "kamite/render/gpu/draw_plan.h"
#include "kamite/render/textures/gs_clut.h"
#include "kamite/render/textures/gs_memory.h"
#include "kamite/render/textures/texture.h"
#include "runtime/gs/gs_frame_list.h"
#include "runtime/ps2_native_screen.h"

#include "kamite/render/gpu/gpu_shaders.h" // generated at build time (shaders/shaders.txt, shaderc/gpu_shaderc.cpp)

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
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
			{"screen_SCR_LAST", false, true, false}, {"screen_SCR_TONE", false, true, false},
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
			bool depth = false;
		};

		struct CachedTexture
		{
			SDL_GPUTexture* tex = nullptr;
			int w = 0, h = 0;
			u8 alpha_min = 0, alpha_max = 255;
			u32 used = 0;
			std::vector<u32> pending; // texels not uploaded yet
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
			u64 textures_made = 0, texture_bytes = 0, unsupported_textures = 0, merge_other = 0, pipelines_late = 0, unscales = 0, corrections = 0, from_memory = 0, fallbacks = 0;
			u64 own_memory_clears = 0, own_memory_draws = 0, own_culled = 0, own_outside = 0; // OwnPacket's memory clears, ShowFromMemory
			u64 vsync_ended = 0, vsync_kept = 0, vsync_outside = 0, vsync_merged = 0; // draws a vsync ended: kept past it as the GS (VsyncKeeps)
			double ms_start = 0.0;
			u64 ns_work = 0;
		};

		class Renderer
		{
		public:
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
			SDL_GPUGraphicsPipeline* m_rtaDecorrection = nullptr;
			SDL_GPUGraphicsPipeline* m_rtaCorrection = nullptr; // Target::Update's RTA_CORRECTION (a target loaded from GS memory)
			SDL_GPUGraphicsPipeline* m_merge = nullptr;
			SDL_GPUTexture* m_rtaCopy = nullptr;
			int m_rtaW = 0, m_rtaH = 0;
			std::map<u8, SDL_GPUSampler*> m_samplers;
			SDL_GPUSampler* m_linear = nullptr;
			SDL_GPUSampler* m_point = nullptr;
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
			SDL_GPUTexture* m_output = nullptr;
			int m_outW = 0, m_outH = 0;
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

			// the open segment
			Target* m_segRt = nullptr;
			Target* m_segDs = nullptr;
			std::vector<QueuedDraw> m_draws;
			std::vector<Vtx> m_verts;
			std::vector<u16> m_idx;

			Planner m_planner;
			Plan m_plan;
			Plan m_showPlan; // ShowFromMemory's
			ps2x::gs::frame::ScreenRegs m_screenRegs{}; // the GS's registers before the screen op being run (magic 0: none came)
			std::vector<Vertex> m_kicks;
			// GSState::FlushDraw at VSYNC leaves the pending draw pending unless a shown display reads its frame: a draw the list
			// ended at a vsync waits here (drawn before the next record that isn't a vsync: PD's frame then the GS's g_frame)
			bool m_held = false;
			State m_heldState{};
			u8 m_heldPrograms = 0;
			std::vector<Vertex> m_heldKicks;
			Settings m_set;
			u32 m_frame = 0; // vsyncs
			u64 m_regs[16] = {};

			// the digest: per vsync {frame, kind, sum1, sum2}; downloads in flight
			struct Pending
			{
				u32 frame;
				SDL_GPUTransferBuffer* tb;
				SDL_GPUFence* fence;
				int w, h;
			};
			std::deque<Pending> m_pending;
			std::vector<std::array<u32, 4>> m_pic;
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
			std::string m_firstError;

			// helpers
			SDL_GPUShader* Shader(const char* name, SDL_GPUShaderStage stage, u32 samplers, u32 uniforms);
			bool MakePipelines();
			SDL_GPUSampler* Sampler(u8 key);
			Target& TargetAt(u32 tbp0, bool depth, int uw, int uh);
			Target* FindTarget(u32 tbp0, bool depth);
			void Cmd();
			void Submit(bool wait, bool flush = true);
			void Flush();
			void Upload(SDL_GPUCopyPass* cp);
			void Draw(const Plan& plan);
			void DrawParts(const Plan& plan, Target& rt, Target* ds, CachedTexture* tex);
			void Screen(const u8* data, u32 bytes);
			bool BetweenFrames(const NativeScreenOp& op);
			void OwnPacket(const NativeScreenOp& op);
			bool MemoryClear(const NativeScreenOp& op);
			void MakeDraw(const State& st, u8 programs); // the list's draw in m_kicks
			void DrawHeld();
			bool VsyncKeeps(const u64* regs); // GSState::FlushDraw at VSYNC: the held draw stays pending (counted if not decided)
			void ShowFromMemory(const NativeScreenOp& op);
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
			void UnscaleRTAlpha(Target& rt, const int* valid, bool correct = false);
			void MergeOver(SDL_GPUTexture* from, const int* fb, const int* disp, bool mmod, u32 alp);
			void VSync(const u64* regs);
			void Collect(bool all);
			Planner::TexInfo TextureFor(u64 tex0, u64 texa, u64 clamp);
			static Planner::TexInfo TexQuery(void* user, u64 tex0, u64 texa, u64 clamp)
			{
				return static_cast<Renderer*>(user)->TextureFor(tex0, texa, clamp);
			}
			void Transfer(u64 blit, u64 pos, u64 reg, u8 dir);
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
			ci.code_size = b->size;
			ci.code = b->data;
			ci.entrypoint = "main";
			ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
			ci.stage = stage;
			ci.num_samplers = samplers;
			ci.num_uniform_buffers = uniforms;
			SDL_GPUShader* s = SDL_CreateGPUShader(m_dev, &ci);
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
				SDL_GPUShader* cf = Shader("convert_rta_decorrection", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
				if (!cv || !cf)
					return false;
				SDL_GPUColorTargetDescription ctd = {};
				ctd.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				SDL_GPUGraphicsPipelineCreateInfo pi = {};
				pi.vertex_shader = cv;
				pi.fragment_shader = cf;
				pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
				pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
				pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
				pi.rasterizer_state.enable_depth_clip = true;
				pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
				pi.target_info.color_target_descriptions = &ctd;
				pi.target_info.num_color_targets = 1;
				m_rtaDecorrection = SDL_CreateGPUGraphicsPipeline(m_dev, &pi);
				SDL_ReleaseGPUShader(m_dev, cf);
				SDL_GPUShader* rf = Shader("convert_rta_correction", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
				if (!rf)
					return false;
				pi.fragment_shader = rf;
				m_rtaCorrection = SDL_CreateGPUGraphicsPipeline(m_dev, &pi);
				SDL_ReleaseGPUShader(m_dev, rf);
				SDL_GPUShader* mf = Shader("convert_merge", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
				if (!mf)
					return false;
				pi.fragment_shader = mf;
				SDL_GPUColorTargetBlendState& mb = ctd.blend_state;
				mb.enable_blend = true;
				mb.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
				mb.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
				mb.color_blend_op = SDL_GPU_BLENDOP_ADD;
				mb.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
				mb.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
				mb.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
				m_merge = SDL_CreateGPUGraphicsPipeline(m_dev, &pi);
				SDL_ReleaseGPUShader(m_dev, mf);
				SDL_ReleaseGPUShader(m_dev, cv);
				if (!m_rtaDecorrection || !m_rtaCorrection || !m_merge)
				{
					Error(std::string("convert pipeline: ") + SDL_GetError());
					return false;
				}
				made += 3;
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
			if (t.tex && (t.w < w || t.h < h))
			{
				Flush();
				SDL_ReleaseGPUTexture(m_dev, t.tex);
				t.tex = nullptr;
			}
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
				t.w = w, t.h = h, t.depth = depth;
				ClearTarget(t.tex, depth, 0u, 0.0f);
			}
			return t;
		}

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

		// PCSX2's Target::UnscaleRTAlpha: the stored alpha (x 2 while rt_alpha_scale) halved back by RTA_DECORRECTION over the valid
		// rectangle; a new texture (CreateCompatible): cleared where the valid rectangle doesn't reach, when it doesn't cover it all.
		// correct: the other way, RTA_CORRECTION (Target::Update's upload of a target's memory with alpha max <= 128)
		void Renderer::UnscaleRTAlpha(Target& rt, const int* valid, bool correct)
		{
			Flush();
			const float scale = m_set.scale;
			int r[4] = {static_cast<int>(static_cast<float>(valid[0]) * scale), static_cast<int>(static_cast<float>(valid[1]) * scale),
				static_cast<int>(static_cast<float>(valid[2]) * scale), static_cast<int>(static_cast<float>(valid[3]) * scale)};
			const bool whole = r[0] == 0 && r[1] == 0 && r[2] == rt.w && r[3] == rt.h;
			r[0] = std::max(r[0], 0), r[1] = std::max(r[1], 0), r[2] = std::min(r[2], rt.w), r[3] = std::min(r[3], rt.h);
			if (!m_rtaCopy || m_rtaW != rt.w || m_rtaH != rt.h)
			{
				if (m_rtaCopy)
					SDL_ReleaseGPUTexture(m_dev, m_rtaCopy);
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
				ci.width = static_cast<u32>(rt.w), ci.height = static_cast<u32>(rt.h), ci.layer_count_or_depth = 1, ci.num_levels = 1;
				m_rtaCopy = SDL_CreateGPUTexture(m_dev, &ci);
				m_rtaW = rt.w, m_rtaH = rt.h;
			}
			CopyRect(rt.tex, m_rtaCopy, 0, 0, rt.w, rt.h, 0, 0);
			Cmd();
			SDL_GPUColorTargetInfo ci = {};
			ci.texture = rt.tex;
			ci.load_op = whole ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
			ci.clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
			ci.store_op = SDL_GPU_STOREOP_STORE;
			SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ci, 1, nullptr);
			if (r[0] < r[2] && r[1] < r[3])
			{
				const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(rt.w), static_cast<float>(rt.h), 0.0f, 1.0f};
				SDL_SetGPUViewport(rp, &vp);
				const SDL_Rect sc = {r[0], r[1], r[2] - r[0], r[3] - r[1]};
				SDL_SetGPUScissor(rp, &sc);
				SDL_BindGPUGraphicsPipeline(rp, correct ? m_rtaCorrection : m_rtaDecorrection);
				const SDL_GPUTextureSamplerBinding sb = {m_rtaCopy, m_point};
				SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
				SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
			}
			SDL_EndGPURenderPass(rp);
			++(correct ? m_n.corrections : m_n.unscales);
		}

		// ---- textures ----
		Planner::TexInfo Renderer::TextureFor(u64 tex0, u64 texa, u64 clamp)
		{
			Planner::TexInfo info;
			m_lastTex = nullptr;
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
			std::unique_ptr<CachedTexture>& entry = m_textures[slot.key];
			if (!entry)
			{
				kamite::tex::Texels t;
				kamite::tex::Decode(m_mem, d, paletted ? pal : nullptr, t);
				entry = std::make_unique<CachedTexture>();
				entry->w = t.w, entry->h = t.h;
				entry->alpha_min = t.alpha_min, entry->alpha_max = t.alpha_max;
				entry->pending = std::move(t.rgba);
				++m_n.textures_made;
			}
			else
				++m_textureHits;
			CachedTexture* ct = entry.get();
			ct->used = m_frame;
			info.known = true;
			info.alpha_min = ct->alpha_min;
			info.alpha_max = ct->alpha_max;
			info.w = ct->w;
			info.h = ct->h;
			if (paletted)
			{
				info.pal = pal;
				info.pal_count = count;
			}
			m_lastTex = ct;
			return info;
		}

		// ---- the world ----
		void Renderer::Transfer(u64 blit, u64 pos, u64 reg, u8 dir)
		{
			++m_n.transfers;
			m_blit = blit, m_pos = pos, m_reg = reg;
			m_writing = false;
			const u32 dpsm = static_cast<u32>((blit >> 56) & 0x3Fu);
			const int w = static_cast<int>(reg & 0xFFFu), h = static_cast<int>((reg >> 32) & 0xFFFu);
			if (dir == 0u)
			{
				const int bytes = static_cast<int>((static_cast<int64_t>(w) * h * kamite::tex::PsmOf(dpsm).trbpp + 7) >> 3);
				m_total = std::min(bytes, 4 * 1024 * 1024);
				m_done = 0;
				m_tx = static_cast<int>((pos >> 32) & 0x7FFu);
				m_ty = static_cast<int>((pos >> 48) & 0x7FFu);
				m_writing = m_total > 0;
			}
			else if (dir == 2u)
				m_mem.Move(static_cast<u32>(blit & 0x3FFFu), static_cast<u32>((blit >> 16) & 0x3Fu), static_cast<u32>((blit >> 24) & 0x3Fu),
					static_cast<int>(pos & 0x7FFu), static_cast<int>((pos >> 16) & 0x7FFu), static_cast<u32>((blit >> 32) & 0x3FFFu),
					static_cast<u32>((blit >> 48) & 0x3Fu), dpsm, static_cast<int>((pos >> 32) & 0x7FFu), static_cast<int>((pos >> 48) & 0x7FFu),
					w, h, ((pos >> 60) & 1u) != 0u, ((pos >> 59) & 1u) != 0u);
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
			static constexpr u32 kShaderBlend[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 0}; // B_PLUS: the fixed function's ONE / ONE alone
			ps.blend = pass.color ? kShaderBlend[pass.blend] : 0u;
			const bool rta = pass.color && plan.rta;
			ps.flags = (plan.iip ? 1u : 0u) | (plan.persp ? 2u : 0u) | (plan.zfloor ? 4u : 0u) | (plan.zclamp ? 8u : 0u) | (rta ? 16u : 0u) |
					   (plan.fog ? 32u : 0u) | (plan.lod ? 64u : 0u) | (plan.fst ? 128u : 0u);
			return ps;
		}

		void Renderer::Draw(const Plan& plan)
		{
			++m_n.drawn;
			const TargetBook& rtb = m_planner.Book(plan.rt.tbp0, false);
			// no_ds (the planner: GSRendererHW::Draw's no-depth-target path): no depth target at all, as PCSX2 draws it
			const TargetBook& dsb = plan.no_ds ? rtb : m_planner.Book(plan.ds.tbp0, true);
			Target* ds = plan.no_ds ? nullptr : &TargetAt(plan.ds.tbp0, true, dsb.uw, dsb.uh);
			// no colour target: the picture's attached with nothing written (the hybrid keeps its pass's colour target)
			Target& rt = plan.no_rt ? TargetAt(0x70u * 32u, false, dsb.uw, dsb.uh) : TargetAt(plan.rt.tbp0, false, rtb.uw, rtb.uh);
			CachedTexture* tex = plan.textured ? m_lastTex : nullptr;
			if (plan.unscale_rt)
				UnscaleRTAlpha(rt, plan.unscale_valid);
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

		// B_OVER, B_BACK: the shader blends with a copy of the picture made just before; a triangle over another of the same draw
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
				if (t->tex)
					continue;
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
				const SDL_GPUTextureSamplerBinding sb[2] = {{q.tex ? q.tex->tex : m_null, q.tex ? Sampler(q.sampler) : m_point},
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

		// compat/NativeScreen.cpp BetweenFrames: false when a target isn't there as it has to be (then the GS draws the op's own
		// packet: counted, not drawn here yet)
		bool Renderer::BetweenFrames(const NativeScreenOp& op)
		{
			// Targets::Whole: 512 wide, up to date, drawn 512 x 448
			const auto whole = [this](u32 tbp0, bool depth) -> Target* {
				Target* t = FindTarget(tbp0, depth);
				const TargetBook& b = m_planner.Book(tbp0, depth);
				return t && b.exists && b.valid[0] == 0 && b.valid[1] == 0 && b.valid[2] == 512 && b.valid[3] == 448 ? t : nullptr;
			};
			const auto drawn = [this](u32 tbp0, bool depth) { m_planner.ScreenDrawn(tbp0 / 32u, depth); }; // (UpdateDrawn: valid as it was)
			const float scale = m_set.scale;
			Target* const picture = whole(0x70u * 32u, false);
			if (!picture)
				return false;
			TargetBook& pb = m_planner.Book(0x70u * 32u, false);
			if (op.kind == kScreenFill)
			{
				Target* const depth = whole(0xF8u * 32u, true);
				if (!depth || depth->w != picture->w || depth->h != picture->h)
					return false;
				const u32* at = op.table + kScreenFillAt;
				const auto edge = [&](u32 v) { return static_cast<int>(std::ceil(static_cast<float>(v & 0xFFFFu) / 16.0f * scale)); };
				const int area[4] = {edge(at[0]), edge(at[0] >> 16), edge(at[1]), edge(at[1] >> 16)};
				m_planner.ShowCounted();
				if (area[0] >= area[2] || area[1] >= area[3])
					return true;
				ScrPC pc = {};
				for (u32 i = 0; i < 4; i++)
					pc.value[i] = static_cast<float>((op.value >> (8 * i)) & 0xFF) / (i < 3 ? 255.0f : 128.0f);
				pc.picture[0] = static_cast<float>(at[2]) * 0x1p-32f;
				ScrDraw((op.pad & 1u) ? P_FILL_ADD : P_FILL, picture->tex, picture->w, picture->h, nullptr, nullptr, nullptr, pc, nullptr, area, 0, depth->tex);
				drawn(0x70u * 32u, false);
				drawn(0xF8u * 32u, true);
				return true;
			}
			if (op.kind == kScreenClear)
			{
				Target* const depth = whole(0xF8u * 32u, true);
				const u32 alpha = op.value >> 24;
				if (!depth || alpha > 0x80)
					return false;
				// as GSRendererHW::TryTargetClear
				ClearTarget(picture->tex, false, (op.value & 0xFFFFFFu) | std::min(alpha * 2u, 255u) << 24, 0.0f);
				pb.rt_alpha_scale = true;
				pb.alpha_min = pb.alpha_max = static_cast<int>(alpha);
				pb.alpha_range = false;
				ClearTarget(depth->tex, true, 0u, 0.0f);
				TargetBook& db = m_planner.Book(0xF8u * 32u, true);
				db.alpha_min = db.alpha_max = 0;
				m_planner.ShowCounted();
				drawn(0x70u * 32u, false);
				drawn(0xF8u * 32u, true);
				return true;
			}
			Target* const shown = whole(0u, false);
			if (!shown)
				return false;
			const int w = static_cast<int>(512.0f * scale), h = static_cast<int>(448.0f * scale);
			if (std::min(shown->w, picture->w) < w || std::min(shown->h, picture->h) < h)
				return false;
			if (op.value == 0x80)
				CopyRect(picture->tex, shown->tex, 0, 0, w, h, 0, 0);
			else
			{
				ScrPC pc = {};
				pc.picture[0] = static_cast<float>(w);
				pc.picture[1] = static_cast<float>(h);
				pc.value[0] = static_cast<float>(op.value) / 128.0f;
				pc.value[1] = static_cast<float>((128u - op.value) / 2u) / 128.0f; // (u32, as the GS's)
				pc.value[2] = scale;
				const int all[4] = {0, 0, w, h};
				ScrDraw(P_SHOW, shown->tex, w, h, picture->tex, nullptr, nullptr, pc, nullptr, all);
			}
			TargetBook& sb = m_planner.Book(0u, false);
			sb.rt_alpha_scale = pb.rt_alpha_scale;
			sb.alpha_min = pb.alpha_min;
			sb.alpha_max = pb.alpha_max;
			sb.alpha_range = pb.alpha_range;
			m_planner.ShowCounted(); // (a vsync with no draw before it isn't shown)
			drawn(0u, false);
			return true;
		}

		// The GS draws the op's own packet (screen_draws.cpp betweenFrames: the game's own between-frames packets; hud_draws.cpp's
		// rectangle): its sprites over the picture and depth (the clear: one at 0, 0 - 512, 448, TryTargetClear's clear), over the
		// shown picture (the show: the copy, as the op's pass), a rectangle; the targets made if not there, their valid
		// rectangles the sprites'. The GS's draws of them counted as one each (s_n).
		void Renderer::OwnPacket(const NativeScreenOp& op)
		{
			++m_n.fallbacks;
			// No picture target (after a reset: a state load): the GS takes the clear as a memory clear and makes no target, and
			// draws the show's packet from GS memory (MemoryClear, ShowFromMemory)
			const bool no_picture = !FindTarget(0x70u * 32u, false) || !m_planner.Book(0x70u * 32u, false).exists;
			if (no_picture && op.kind == kScreenClear && MemoryClear(op))
				return;
			if (no_picture && op.kind == kScreenShow)
			{
				ShowFromMemory(op);
				return;
			}
			const float scale = m_set.scale;
			const auto made = [this](u32 tbp0, bool depth) -> Target& {
				TargetBook& b = m_planner.Book(tbp0, depth);
				if (!b.exists)
					b = TargetBook{}, b.exists = true, b.uw = 512, b.uh = 448;
				b.valid[0] = 0, b.valid[1] = 0, b.valid[2] = std::max(b.valid[2], 512), b.valid[3] = std::max(b.valid[3], 448);
				return TargetAt(tbp0, depth, b.uw, b.uh);
			};
			if (op.kind == kScreenClear)
			{
				Target& picture = made(0x70u * 32u, false);
				Target& depth = made(0xF8u * 32u, true);
				const u32 alpha = op.value >> 24;
				TargetBook& pb = m_planner.Book(0x70u * 32u, false);
				ClearTarget(picture.tex, false, (op.value & 0xFFFFFFu) | std::min(alpha * 2u, 255u) << 24, 0.0f);
				pb.rt_alpha_scale = true;
				pb.alpha_min = pb.alpha_max = static_cast<int>(alpha);
				pb.alpha_range = false;
				ClearTarget(depth.tex, true, 0u, 0.0f);
				TargetBook& db = m_planner.Book(0xF8u * 32u, true);
				db.alpha_min = db.alpha_max = 0;
				m_planner.ShowCounted();
				m_planner.ScreenDrawn(0x70u, false);
				m_planner.ScreenDrawn(0xF8u, true);
				return;
			}
			if (op.kind == kScreenShow)
			{
				Target* picture = FindTarget(0x70u * 32u, false);
				if (!picture)
					return;
				Target& shown = made(0u, false);
				const int w = static_cast<int>(512.0f * scale), h = static_cast<int>(448.0f * scale);
				if (op.value == 0x80)
					CopyRect(picture->tex, shown.tex, 0, 0, std::min(w, picture->w), std::min(h, picture->h), 0, 0);
				else
				{
					ScrPC pc = {};
					pc.picture[0] = static_cast<float>(w);
					pc.picture[1] = static_cast<float>(h);
					pc.value[0] = static_cast<float>(op.value) / 128.0f;
					pc.value[1] = static_cast<float>((128u - op.value) / 2u) / 128.0f;
					pc.value[2] = scale;
					const int all[4] = {0, 0, w, h};
					ScrDraw(P_SHOW, shown.tex, w, h, picture->tex, nullptr, nullptr, pc, nullptr, all);
				}
				TargetBook& pb = m_planner.Book(0x70u * 32u, false);
				TargetBook& sb = m_planner.Book(0u, false);
				sb.rt_alpha_scale = pb.rt_alpha_scale;
				sb.alpha_min = pb.alpha_min;
				sb.alpha_max = pb.alpha_max;
				sb.alpha_range = pb.alpha_range;
				m_planner.ShowCounted();
				m_planner.ScreenDrawn(0u, false);
				return;
			}
			// a rectangle (kScreenFill): drawn as the op's pass with the targets made
			Target& picture = made(0x70u * 32u, false);
			Target& depth = made(0xF8u * 32u, true);
			const u32* at = op.table + kScreenFillAt;
			const auto edge = [&](u32 v) { return static_cast<int>(std::ceil(static_cast<float>(v & 0xFFFFu) / 16.0f * scale)); };
			const int area[4] = {edge(at[0]), edge(at[0] >> 16), edge(at[1]), edge(at[1] >> 16)};
			m_planner.ShowCounted();
			if (area[0] >= area[2] || area[1] >= area[3])
				return;
			ScrPC pc = {};
			for (u32 i = 0; i < 4; i++)
				pc.value[i] = static_cast<float>((op.value >> (8 * i)) & 0xFF) / (i < 3 ? 255.0f : 128.0f);
			pc.picture[0] = static_cast<float>(at[2]) * 0x1p-32f;
			ScrDraw((op.pad & 1u) ? P_FILL_ADD : P_FILL, picture.tex, picture.w, picture.h, nullptr, nullptr, nullptr, pc, nullptr, area, 0, depth.tex);
			m_planner.ScreenDrawn(0x70u, false);
			m_planner.ScreenDrawn(0xF8u, true);
		}

		// The clear's packet with no picture target: GSRendererHW::Draw's zero clear (IsConstantDirectWriteMemClear, a sprite of
		// colour 0 over the whole picture, Z 0: TryGSMemClear): GS memory written over the clear's rectangle (ClearGSLocalMemory),
		// the targets inside it gone (InvalidateContainedTargets), none made. False: not that case (the old path draws it).
		bool Renderer::MemoryClear(const NativeScreenOp& op)
		{
			// GetConstantDirectWriteMemClearColor: the sprite's colour (CT32, FBA 0). Not 0: the GS clears memory and still draws the
			// colour into a new target (no case reaches it: the old path)
			if (op.value != 0u)
				return false;
			// overwriting_whole_ds: a depth target the clear's rectangle doesn't cover would keep its memory
			TargetBook& db = m_planner.Book(0xF8u * 32u, true);
			if (db.exists && (db.valid[0] < 0 || db.valid[1] < 0 || db.valid[2] > 512 || db.valid[3] > 448))
				return false;
			// the picture's memory (CT32 at 0xE00, 8 wide; m_r 0,0-512,448). The depth's (Z16S at 0xF8: Z 0) is a format our
			// memory doesn't lay out; nothing reads it (a depth target starts at 0, as that memory)
			static const std::vector<u8> zeros(512u * 448u * 4u, 0u);
			int tx = 0, ty = 0;
			m_mem.WriteImage(kamite::tex::PSM_CT32, tx, ty, zeros.data(), static_cast<int>(zeros.size()), 0x70u * 32u, 8u, 0, 0, 512, 448);
			// The targets a later draw makes there come from this memory (the picture's 0 all over: alpha 0, so RTA_CORRECTION and
			// rt_alpha_scale; the whole 512 x 448 valid; the depth's 0): the books the GS's then hold (its dev print at Elvis
			// grab's boot: the first draw's targets valid 0,0-512,448, the picture scaled with alpha 0 .. 0)
			TargetBook pic{};
			pic.exists = true, pic.uw = 512, pic.uh = 448;
			pic.valid[2] = 512, pic.valid[3] = 448;
			pic.alpha_min = pic.alpha_max = 0;
			pic.rt_alpha_scale = true;
			TargetBook dep{};
			dep.exists = true, dep.uw = 512, dep.uh = 448;
			dep.valid[2] = 512, dep.valid[3] = 448;
			m_planner.FromMemory(0x70u * 32u, false, pic);
			m_planner.FromMemory(0xF8u * 32u, true, dep);
			// InvalidateContainedTargets: a depth target the clear covers goes (the show's Z made one), and our picture texture
			// (none: the picture had no target); the next draw makes them afresh, 0 as the memory
			for (const bool depth : {false, true})
				if (Target* t = FindTarget((depth ? 0xF8u : 0x70u) * 32u, depth))
				{
					Flush();
					if (t->tex)
						SDL_ReleaseGPUTexture(m_dev, t->tex);
					m_targets.erase({(depth ? 0xF8u : 0x70u) * 32u, depth});
				}
			++m_n.own_memory_clears;
			m_planner.ShowCounted();
			return true;
		}

		// The show's packet (screen_draws.cpp kShow) with no picture target: the GS draws it from GS memory, as two draws (pass 1;
		// passes 2 + 3, no PRIM between them): sprites of UVs (FST), expanded by its vertex shader (VS_EXPAND_SPRITE: four
		// vertices, two triangles), the source decoded from memory (TEX0_2: 0xE00, 512 x 512), into the shown picture with the
		// depth attached (TEST_2 ALWAYS, Z written: ZBUF_2 is the clear's, 0xF8). Pass 1 MODULATE (v, v, v, 128), no blend;
		// passes 2 + 3 a row up and down, (128 - v) / 2, ALPHA_2 (Cd - 0) FIX + Cs with FIX 128: Cd + Cs (B_PLUS; at v = 128 the
		// GS writes their alpha alone, the same bits). The GS's dumps of Elvis grab's boot (swap-plan.md "Step 3 part 2: the
		// seventh chat"): pass 1 tfx DECAL (= MODULATE at 128), biln 1 triln 5, automatic LOD, RTA correction, samplearea to row 449.
		void Renderer::ShowFromMemory(const NativeScreenOp& op)
		{
			// The GS's registers the packet starts from (gs_frame_list.h ScreenRegs; none: PRMODECONT on, the rest 0), then the
			// packet's writes as the GS takes them: PRIM's bits other than the type from PRMODE while PRMODECONT.AC is 0 (after a
			// state load GSState::Reset leaves it 0 until the game's clear sets it: the first show after a load draws in context 1
			// with its registers 0, so its sprites are culled)
			u64 r[0x80] = {};
			bool ac = true;
			u64 prim = 0;
			if (m_screenRegs.magic == ps2x::gs::frame::kScreenRegsMagic)
			{
				std::memcpy(r, m_screenRegs.r, sizeof(r));
				ac = m_screenRegs.ac != 0u;
				prim = m_screenRegs.prim;
			}
			struct Kick
			{
				u32 xy, z, uv, rgba;
			};
			struct Group
			{
				u64 prim = 0;
				u64 reg[0x80] = {};
				std::vector<Kick> kicks;
			};
			std::vector<Group> groups;
			Group cur;
			bool open = false;
			u64 rgbaq = 0, uv = 0;
			const auto close = [&]() {
				if (open && !cur.kicks.empty())
					groups.push_back(cur);
				open = false;
				cur.kicks.clear();
			};
			// the registers a draw's state is made of (GSState::TestDrawChanged's, both contexts): a different value ends the draw
			static constexpr u8 kState[] = {0x06, 0x07, 0x08, 0x09, 0x14, 0x15, 0x18, 0x19, 0x3B, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
				0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x22};
			const u64* q = reinterpret_cast<const u64*>(op.table);
			const u32 count = std::min<u32>(op.count, static_cast<u32>(sizeof(op.table) / 16u));
			for (u32 i = 1; i < count; i++)
			{
				const u64 data = q[2 * i];
				const u8 reg = static_cast<u8>(q[2 * i + 1] & 0xFFu);
				switch (reg)
				{
					case 0x00: // PRIM (gs_frame_list.cpp applyPrim)
						close();
						prim = ac ? (data & 0x7FFu) : ((prim & ~7ull) | (data & 7u));
						break;
					case 0x01: rgbaq = data; break;
					case 0x03: uv = data & 0x3FFF3FFFull; break;
					case 0x04: // XYZF2
					case 0x05: // XYZ2
						if (!open)
						{
							cur.prim = prim;
							std::memcpy(cur.reg, r, sizeof(r));
							open = true;
						}
						cur.kicks.push_back({static_cast<u32>(data), reg == 0x04 ? Bits(data, 32, 24) : static_cast<u32>(data >> 32),
							static_cast<u32>(uv), static_cast<u32>(rgbaq)});
						break;
					case 0x1A: // PRMODECONT
						ac = (data & 1u) != 0u;
						r[reg] = data;
						break;
					case 0x1B: // PRMODE
						if (!ac)
							prim = (prim & 7u) | (data & 0x7F8u);
						r[reg] = data;
						break;
					default:
						if (reg < 0x80u)
						{
							if (open && r[reg] != data && std::find(std::begin(kState), std::end(kState), reg) != std::end(kState))
							{
								const u64 keep = prim;
								close();
								prim = keep;
							}
							r[reg] = data;
						}
						break;
				}
			}
			close();

			const float scale = m_set.scale;
			const bool nativeres = scale == 1.0f;
			for (const Group& g : groups)
			{
				const Prim pr{g.prim};
				const u32 c = pr.CTXT();
				const u64 frame = g.reg[0x4C + c], zbuf = g.reg[0x4E + c], test = g.reg[0x47 + c], alpha = g.reg[0x42 + c];
				const u64 tex0 = g.reg[0x06 + c], tex1 = g.reg[0x14 + c], clamp = g.reg[0x08 + c], xyoffset = g.reg[0x18 + c], scissor = g.reg[0x40 + c];
				if (pr.Type() != 6)
				{
					++m_n.own_outside;
					continue;
				}
				// GSState::VertexKick's culling of a sprite (compat/NativeFrame.cpp Culled; AA1 not in the packets)
				std::vector<std::array<Kick, 2>> kept;
				const int sx0 = static_cast<int>(Bits(scissor, 0, 11)), sx1 = static_cast<int>(Bits(scissor, 16, 11));
				const int sy0 = static_cast<int>(Bits(scissor, 32, 11)), sy1 = static_cast<int>(Bits(scissor, 48, 11));
				const int ofx = static_cast<int>(xyoffset & 0xFFFFu), ofy = static_cast<int>((xyoffset >> 32) & 0xFFFFu);
				for (size_t k = 0; k + 1 < g.kicks.size(); k += 2)
				{
					bool culled = sx0 > sx1 || sy0 > sy1;
					if (!culled)
					{
						const int cx0 = (sx0 << 4) - 8, cy0 = (sy0 << 4) - 8, cx1 = (sx1 << 4) + 8, cy1 = (sy1 << 4) + 8;
						int bx0 = INT32_MAX, by0 = INT32_MAX, bx1 = INT32_MIN, by1 = INT32_MIN;
						for (size_t v = k; v < k + 2; v++)
						{
							const int x = static_cast<int>(g.kicks[v].xy & 0xFFFFu) - ofx, y = static_cast<int>(g.kicks[v].xy >> 16) - ofy;
							bx0 = std::min(bx0, x), by0 = std::min(by0, y), bx1 = std::max(bx1, x), by1 = std::max(by1, y);
						}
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
						const int ix0 = std::max(bx0, cx0), iy0 = std::max(by0, cy0), ix1 = std::min(bx1 + 1, cx1), iy1 = std::min(by1 + 1, cy1);
						culled = !(ix0 < ix1 && iy0 < iy1) || !(bx0 < bx1 && by0 < by1);
					}
					if (culled)
						++m_n.own_culled;
					else
						kept.push_back({g.kicks[k], g.kicks[k + 1]});
				}
				if (kept.empty())
					continue;
				// The model: textured sprites of UVs into the shown picture (page 0, 8 wide, CT32) from a CT32 texture, the depth
				// test ALWAYS, no alpha test, no blend or 1220 with FIX 128, REPEAT / CLAMP. Anything else is counted, not drawn.
				const u32 wms = Bits(clamp, 0, 2), wmt = Bits(clamp, 2, 2);
				const bool plus = Bits(alpha, 0, 2) == 1 && Bits(alpha, 2, 2) == 2 && Bits(alpha, 4, 2) == 2 && Bits(alpha, 6, 2) == 0 && Bits(alpha, 32, 8) == 0x80;
				if (!pr.TME() || !pr.FST() || Bits(frame, 0, 9) != 0 || Bits(frame, 16, 6) != 8 || Bits(frame, 24, 6) != 0 || Bits(frame, 32, 32) != 0 ||
					Bits(tex0, 20, 6) != 0 || Bits(tex0, 35, 2) != 0 || Bits(test, 0, 1) || (Bits(test, 16, 1) && Bits(test, 17, 2) != ZTST_ALWAYS) ||
					Bits(test, 14, 1) || (pr.ABE() && !plus) || wms > 1 || wmt > 1 || pr.FGE() || pr.AA1() || Bits(zbuf, 24, 4) != 0xA)
				{
					++m_n.own_outside;
					continue;
				}
				const u32 tw = Bits(tex0, 26, 4), th = Bits(tex0, 30, 4);
				const Planner::TexInfo info = TextureFor(tex0, g.reg[0x3B], clamp);
				if (!info.known)
				{
					++m_n.own_outside;
					continue;
				}
				TargetBook& sb = m_planner.Book(0u, false);
				if (!sb.exists)
					sb = TargetBook{}, sb.exists = true, sb.uw = 512, sb.uh = 448;
				const u32 zbp = Bits(zbuf, 0, 9) * 32u;
				const bool zwe = Bits(test, 16, 1) && !Bits(zbuf, 32, 1);
				TargetBook& db = m_planner.Book(zbp, true);
				if (!db.exists)
					db = TargetBook{}, db.exists = true, db.uw = 512, db.uh = 448;
				Plan& p = m_showPlan;
				p = Plan{};
				const float ts[2] = {1.0f / static_cast<float>(16 << tw), 1.0f / static_cast<float>(16 << th)}; // TextureScale
				for (const auto& sp : kept)
				{
					const Kick& lt = sp[0];
					const Kick& rb = sp[1];
					const u16 base = static_cast<u16>(p.verts.size());
					for (u32 vid = 0; vid < 4; vid++)
					{
						// load_vertex + VS_EXPAND_SPRITE: rb's, x / u from lt when vid & 1, y / v from lt when vid & 2
						const Kick& xs = (vid & 1u) ? lt : rb;
						const Kick& ys = (vid & 2u) ? lt : rb;
						Vtx v = {};
						v.s = static_cast<float>(xs.uv & 0x3FFFu) * ts[0];
						v.t = static_cast<float>(ys.uv >> 16) * ts[1];
						v.rgba = rb.rgba;
						v.q = 1.0f;
						v.xy = (xs.xy & 0xFFFFu) | (ys.xy & 0xFFFF0000u);
						v.z = rb.z;
						v.uv = (xs.uv & 0x3FFFu) | (ys.uv & 0x3FFF0000u);
						p.verts.push_back(v);
					}
					for (const u16 i : {0, 1, 2, 1, 2, 3}) // GSDevice::GenerateExpansionIndexBuffer
						p.idx.push_back(static_cast<u16>(base + i));
				}
				VsTransform(scale, sb.uw, sb.uh, static_cast<s32>(xyoffset & 0xFFFFu), static_cast<s32>((xyoffset >> 32) & 0xFFFFu), p.vertex_scale,
					p.vertex_offset);
				// EmulateTextureSampler for a sprite: GSVertexTrace (FST: LOD = K, TEX1's signed 7.4; LOD <= 0 the magnification's
				// filter, else the minification's), BiFiltering (0 nearest, 1 forced, 2 PS2, 3 forced but sprites: a sprite gets
				// PS2's), crunchy only at 2 (it unfilters triangles), forced trilinear: bilinear, Linear_Mipmap_Linear, automatic LOD
				const Tex1 t1{tex1};
				const int k = static_cast<int>(t1.K() << 20) >> 20;
				const bool linear = k <= 0 ? t1.IsMagLinear() : t1.IsMinLinear();
				bool bilinear = m_set.texture_filtering == 1 ? true : m_set.texture_filtering == 0 ? false : linear;
				const bool crunch = m_set.crunchy >= 2;
				if (crunch)
					bilinear = false;
				u32 triln = 0;
				bool lod_auto = false;
				if (m_set.trilinear == 2)
				{
					bilinear = !crunch;
					triln = crunch ? 3u : 5u; // (crunchy: Nearest_Mipmap_Linear)
					lod_auto = true;
				}
				p.sampler = static_cast<u8>((wms == CLAMP_REPEAT ? 1u : 0u) | (wmt == CLAMP_REPEAT ? 2u : 0u) | (bilinear ? 4u : 0u) | (triln << 3) |
											(lod_auto ? 0u : 0x40u));
				p.lod = lod_auto;
				p.st_scale[0] = static_cast<float>(1 << tw) / static_cast<float>(info.w);
				p.st_scale[1] = static_cast<float>(1 << th) / static_cast<float>(info.h);
				p.max_depth_ps = static_cast<float>(0xFFFFu) * 0x1p-32f;
				p.fst = true;
				p.textured = true;
				p.tex0 = tex0;
				p.tfx = static_cast<u8>(Bits(tex0, 34, 1) ? 0u : 8u); // MODULATE; TCC 0: the vertex alpha
				// the alpha it writes (CalcAlphaMinMax: the texture's times the vertex alpha) and DetermineAlphaScaling: without a
				// blend it covers the picture opaque (its alpha replaces the target's); with one it adds the same texture's
				const int va = static_cast<int>(kept[0][1].rgba >> 24);
				const int amin = Bits(tex0, 34, 1) ? std::min(255, info.alpha_min * va / 128) : va;
				const int amax = Bits(tex0, 34, 1) ? std::min(255, info.alpha_max * va / 128) : va;
				const bool overwritten = !pr.ABE() && sb.valid[0] >= 0 && sb.valid[1] >= 0 && sb.valid[2] <= 512 && sb.valid[3] <= 448;
				const int new_max = overwritten ? amax : std::max(amax, sb.alpha_max);
				const int new_min = overwritten ? amin : std::min(amin, sb.alpha_min);
				sb.alpha_range = overwritten ? amax != amin : (sb.alpha_range || amax != amin);
				if (new_max <= 128)
					sb.rt_alpha_scale = sb.rt_alpha_scale || overwritten;
				else
				{
					p.unscale_rt = sb.rt_alpha_scale && sb.alpha_max > 0;
					std::memcpy(p.unscale_valid, sb.valid, sizeof(p.unscale_valid));
					sb.rt_alpha_scale = false;
				}
				sb.alpha_max = new_max, sb.alpha_min = new_min;
				p.rta = sb.rt_alpha_scale;
				p.ztst = ZTST_ALWAYS;
				p.npass = 1;
				p.pass[0].zwe = zwe;
				p.pass[0].blend = pr.ABE() ? B_PLUS : B_NONE;
				p.rt = TargetRef{0u, 8u, 0u};
				p.ds = TargetRef{zbp, 8u, 0x3Au};
				p.rt_w = static_cast<int>(std::ceil(static_cast<float>(sb.uw) * scale));
				p.rt_h = static_cast<int>(std::ceil(static_cast<float>(sb.uh) * scale));
				p.scissor[0] = std::max(static_cast<int>(scale * static_cast<float>(sx0)), 0);
				p.scissor[1] = std::max(static_cast<int>(scale * static_cast<float>(sy0)), 0);
				p.scissor[2] = std::min(static_cast<int>(scale * static_cast<float>(sx1 + 1)), p.rt_w);
				p.scissor[3] = std::min(static_cast<int>(scale * static_cast<float>(sy1 + 1)), p.rt_h);
				sb.valid[0] = std::min(sb.valid[0], 0), sb.valid[1] = std::min(sb.valid[1], 0);
				sb.valid[2] = std::max(sb.valid[2], 512), sb.valid[3] = std::max(sb.valid[3], 448);
				m_planner.PreciseTouch(); // (the GS's Draw of it reaches ApplyPreciseDepth)
				Draw(p);
				++m_n.own_memory_draws;
				if (Traced())
					Trace(p);
			}
			m_planner.ShowCounted();
			m_planner.ScreenDrawn(0u, false);
		}

		void Renderer::Effect(const NativeScreenOp& op)
		{
			const u32 kind = op.kind & 15u;
			const bool last_picture = op.kind == kScreenLastPicture || (op.kind == kScreenFan && (op.value & 1u)) || (op.kind == kScreenZoom && (op.count & 1u));
			if (op.kind == kScreenDepthBlur && !m_set.dof)
				return;
			Target* picture = FindTarget(0x70u * 32u, false);
			Target* other = op.kind == kScreenDepthBlur ? FindTarget(0xF8u * 32u, true) : last_picture ? FindTarget(0u, false) : nullptr;
			const bool pair = op.kind == kScreenDepthBlur || last_picture;
			if (!picture || (pair && !other))
			{
				++m_n.screens_skipped[kind];
				return;
			}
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
					pc.value[0] = m_planner.Book(0x70u * 32u, false).rt_alpha_scale ? 128.0f : 255.0f;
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
					// (the GS's g_perfmon frame: the vsyncs so far)
					const float time = static_cast<float>(m_frame % 60000) / 59.94f, bend = static_cast<float>(op.pad) / 65536.0f;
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
					Target* depth = FindTarget(0xF8u * 32u, true);
					if (!depth || op.count == 0)
					{
						++m_n.screens_skipped[kind];
						return;
					}
					SDL_GPUTexture* from = last_picture ? other->tex : small_copy(pc);
					pc.picture[2] = last_picture ? static_cast<float>(w) / static_cast<float>(other->w) : 1.0f;
					pc.picture[3] = last_picture ? static_cast<float>(h) / static_cast<float>(other->h) : 1.0f;
					std::vector<ScrPC> fans(std::min(op.count, 256u / kScreenFanWords), pc);
					for (size_t f = 0; f < fans.size(); f++)
						std::memcpy(fans[f].taps, op.table + f * kScreenFanWords, kScreenFanWords * 4);
					ScrDraw((op.value & 2u) ? P_FAN_ADD : P_FAN, rt, w, h, from, nullptr, nullptr, fans[0], nullptr, nullptr, fans.size(), depth->tex);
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
				return;
			m_movieContent.resize(static_cast<size_t>(w) * h);
			for (u32 c = 0; c < columns; c++)
				for (u32 y = 0; y < h; y++, pixels += 64)
					std::memcpy(&m_movieContent[static_cast<size_t>(y) * w + (first + c) * 16], pixels, 64);
			if (!(op.pad >> 31))
				return;
			Target* picture = FindTarget(0x70u * 32u, false);
			Target* depth = FindTarget(0xF8u * 32u, true);
			if (!picture || !depth)
			{
				++m_n.screens_skipped[kScreenMovie & 15u];
				return;
			}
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
			ScrDraw(P_MOVIE, picture->tex, picture->w, picture->h, m_movie, nullptr, nullptr, pc, nullptr, nullptr, 0, depth->tex);
			TargetBook& pb = m_planner.Book(0x70u * 32u, false);
			pb.rt_alpha_scale = true;
			pb.alpha_min = pb.alpha_max = 0x80;
			pb.alpha_range = false;
			m_planner.ShowCounted();
			m_planner.ScreenDrawn(0x70u, false);
			m_planner.ScreenDrawn(0xF8u, true);
			++m_n.screens[kScreenMovie & 15u];
		}

		void Renderer::Screen(const u8* data, u32 bytes)
		{
			NativeScreenOp op;
			std::memcpy(&op, data, std::min<size_t>(bytes, sizeof(op)));
			if (bytes < 16)
				return;
			// show, clear, fill: the GS's registers their own packet starts from, at the end (gs_frame_list.h ScreenRegs)
			m_screenRegs = {};
			if (bytes >= sizeof(NativeScreenOp) + sizeof(m_screenRegs))
			{
				std::memcpy(&m_screenRegs, data + bytes - sizeof(m_screenRegs), sizeof(m_screenRegs));
				if (m_screenRegs.magic != ps2x::gs::frame::kScreenRegsMagic)
					m_screenRegs = {};
			}
			if (op.kind == kScreenMovie)
			{
				// a movie part: its head (kind, value, count, pad), then its columns (ps2_native_screen.h)
				Movie(op, data + 16, bytes - 16);
				return;
			}
			if (op.kind == kScreenShow || op.kind == kScreenClear || op.kind == kScreenFill)
			{
				const bool ran = BetweenFrames(op);
				if (m_n.screens[op.kind & 15u] + m_n.screens_skipped[op.kind & 15u] < 8 && m_traceFrame >= 0)
					std::fprintf(stderr, "[gpu] frame %u: screen op %u value %08x: %s\n", m_frame, op.kind, op.value, ran ? "ran" : "its own packet");
				if (ran)
					++m_n.screens[op.kind & 15u];
				else
				{
					++m_n.screens_skipped[op.kind & 15u];
					OwnPacket(op);
				}
				if (Traced())
					TraceScreen(op.kind);
				return;
			}
			Effect(op);
			if (Traced())
				TraceScreen(op.kind);
		}

		// ---- the frame's end: PCSX2's GSRenderer::Merge for one circuit (a copy of its frame buffer), the digest ----
		// GSvsync's PCRTCDisplays (PCRTCOffsets / PCRTCOverscan off, as K's settings): the video mode, the two displays' rectangles
		struct Pcrtc
		{
			int vm = 0;
			bool interlaced = false, toggling = false, unknown_mode = false;
			struct Display
			{
				bool enabled;
				u32 fbp, fbw, psm;
				int fb[4], disp[4];
				int dbx, dby; // DISPFB's DBX / DBY (CalculateFramebufferOffset)
			} dsp[2];
		};
		static Pcrtc PcrtcOf(const u64* regs)
		{
			const u64 pmode = regs[0], smode1 = regs[1], smode2 = regs[2], syncv = regs[6];
			static constexpr int kDividers[6][2] = {{3, 0}, {3, 0}, {1, 0}, {1, 0}, {0, 0}, {0, 0}};
			const u32 cmod = Bits(smode1, 13, 2), lc = Bits(smode1, 3, 7);
			const bool smode_int = Bits(smode2, 0, 1) != 0, ffmd = Bits(smode2, 1, 1) != 0;
			int vm; // GSState::GetVideoMode - 1
			if (cmod == 0)
				vm = smode_int && lc == 22 ? 5 : !smode_int && lc == 22 ? 4 : !smode_int && lc == 32 ? 3 : 2;
			else
				vm = cmod == 2 ? 0 : cmod == 3 ? 1 : 0; // (Unknown: PCSX2 indexes -1; counted)
			const bool analogue = vm == 0 || vm == 1 || vm == 5;
			const bool really_interlaced = (syncv & 1u) && cmod != 0;
			const bool interlaced = smode_int && analogue, toggling = really_interlaced && analogue;
			Pcrtc c{};
			c.vm = vm, c.interlaced = interlaced, c.toggling = toggling, c.unknown_mode = cmod == 1;
			Pcrtc::Display* const dsp = c.dsp;
			for (int i = 0; i < 2; i++)
			{
				const u64 dispfb = regs[7 + 2 * i], display = regs[8 + 2 * i];
				Pcrtc::Display& d = dsp[i];
				d.enabled = ((pmode >> i) & 1u) != 0;
				d.fbp = Bits(dispfb, 0, 9), d.fbw = Bits(dispfb, 9, 6), d.psm = Bits(dispfb, 15, 5);
				const u32 dw = Bits(display, 32, 12) + 1, dh = Bits(display, 44, 11) + 1, magh = Bits(display, 23, 4) + 1, magv = Bits(display, 27, 2) + 1;
				if (d.fbw == 0 && Bits(display, 32, 12) == 0 && Bits(display, 44, 11) == 0 && Bits(display, 23, 4) == 0)
				{
					d.enabled = false;
					continue;
				}
				const int rw = static_cast<int>(dw / magh), rh = static_cast<int>(dh / magv);
				int w = std::min(rw, static_cast<int>(dw) / (kDividers[vm][0] + 1)), h = std::min(rh, static_cast<int>(dh) / (kDividers[vm][1] + 1));
				if ((interlaced || toggling) && !interlaced)
					h *= 2;
				const int fbh = ffmd && interlaced ? (rh + 1) >> 1 : rh;
				d.fb[0] = 0, d.fb[1] = 0, d.fb[2] = rw, d.fb[3] = fbh;
				d.disp[0] = 0, d.disp[1] = 0, d.disp[2] = w, d.disp[3] = h;
				d.dbx = static_cast<int>(Bits(dispfb, 32, 11)), d.dby = static_cast<int>(Bits(dispfb, 43, 11));
			}
			return c;
		}

		// GSState::FlushDraw at VSYNC (GSvsync's Flush, after compat/Bridge.cpp's Vsync raised g_frame): the pending draw is flushed
		// only if a display GSvsync just set up (PCRTCDisplays: PcrtcOf, then CalculateFramebufferOffset) reads blocks of its frame
		// (GSLocalMemory::GetStart / GetEndBlockAddress over temp_draw_rect); else it stays pending, flushed after the vsync by the
		// next state change, transfer, palette load, screen op or reset. temp_draw_rect: the GS's kept primitives' union inside
		// the scissor, never raised by B's takes (zero after a flush). Kept here only where every such rectangle keeps it (the
		// frame's first block past every enabled display's last one, no wrap); false for the rest (the caller counts them)
		bool Renderer::VsyncKeeps(const u64* regs)
		{
			// GSLocalMemory's block numbers (GSOffset::BNHelper; the block swizzles of GSTables.cpp) of the display formats
			static constexpr u8 kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
				{8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
			static constexpr u8 kBlock16[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
				{16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
			static constexpr u8 kBlock16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
				{4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
			const Pcrtc pc = PcrtcOf(regs);
			const Pcrtc::Display* const d = pc.dsp;
			// CalculateFramebufferOffset's anti-blur (PCRTCAntiBlur on) moves a rectangle only when both circuits read one buffer
			// (CheckSameSource): not modelled
			if (d[0].enabled && d[1].enabled && d[0].fbp == d[1].fbp && d[0].fbw == d[1].fbw)
				return false;
			const u64 frame = m_heldState.frame;
			const int bp = static_cast<int>(Bits(frame, 0, 9)) << 5, bw = static_cast<int>(Bits(frame, 16, 6));
			const u32 fpsm = Bits(frame, 24, 6);
			int page_y; // the frame format's page height, 32 or 64
			if (fpsm == 0x00 || fpsm == 0x01 || fpsm == 0x30 || fpsm == 0x31)
				page_y = 32;
			else if (fpsm == 0x02 || fpsm == 0x0A || fpsm == 0x32 || fpsm == 0x3A)
				page_y = 64;
			else
				return false;
			// the largest first block any rectangle can give (x <= SCAX1, y <= SCAY1: the kept primitives meet scissor.cull)
			const u64 sc = m_heldState.scissor;
			const int max_x = static_cast<int>(Bits(sc, 16, 11)), max_y = static_cast<int>(Bits(sc, 48, 11));
			if (bp + ((max_y >> (page_y == 32 ? 0 : 1)) & ~0x1f) * bw + ((max_x >> 1) & ~0x1f) + 31 >= 16384)
				return false;
			for (int i = 0; i < 2; i++)
			{
				if (!d[i].enabled)
					continue;
				int x = d[i].dbx, y = d[i].dby;
				if (x + d[i].disp[2] > 2048)
					x -= 2048;
				if (y + d[i].disp[3] > 2048)
					y -= 2048;
				const int z = d[i].fb[2] + x, w = d[i].fb[3] + y; // framebufferRect's right / bottom
				const int ex = z - 1, ey = w - 1, dbp = static_cast<int>(d[i].fbp) << 5, dbw = static_cast<int>(d[i].fbw);
				u32 end;
				bool aligned;
				if (d[i].psm == 0x00 || d[i].psm == 0x01)
				{
					end = static_cast<u32>(dbp + (ey & ~0x1f) * dbw + ((ex >> 1) & ~0x1f) + kBlock32[(ey >> 3) & 3][(ex >> 3) & 7]) % 16384u;
					aligned = (z & 63) == 0 && (w & 31) == 0;
				}
				else if (d[i].psm == 0x02 || d[i].psm == 0x0A)
				{
					const u8 b = d[i].psm == 0x02 ? kBlock16[(ey >> 3) & 7][(ex >> 4) & 3] : kBlock16S[(ey >> 3) & 7][(ex >> 4) & 3];
					end = static_cast<u32>(dbp + ((ey >> 1) & ~0x1f) * dbw + ((ex >> 1) & ~0x1f) + b) % 16384u;
					aligned = (z & 63) == 0 && (w & 63) == 0;
				}
				else
					return false;
				if (aligned)
					end = ((end + 31u) & ~31u) - 1u;
				if (end >= static_cast<u32>(bp))
					return false;
			}
			return true;
		}

		void Renderer::VSync(const u64* regs)
		{
			++m_n.vsyncs;
			std::memcpy(m_regs, regs, sizeof(m_regs));
			const u64 pmode = regs[0];
			const u32 f = m_frame++;
			if (m_pic.size() <= f)
				m_pic.resize(f + 1, {0u, 0u, 0u, 0u});
			const u64 bgcolor = regs[14];
			static constexpr int kOffsets[6][2] = {{640, 224}, {640, 256}, {640, 480}, {720, 480}, {1280, 720}, {1920, 540}};
			const Pcrtc pc = PcrtcOf(regs);
			if (pc.unknown_mode)
				++m_n.merge_other;
			const int vm = pc.vm;
			const bool interlaced = pc.interlaced, toggling = pc.toggling;
			const Pcrtc::Display* const dsp = pc.dsp;
			int fw, fh;
			if (!dsp[0].enabled && !dsp[1].enabled)
				fw = kOffsets[vm][0], fh = kOffsets[vm][1] << ((interlaced || toggling) ? 1 : 0);
			else if (dsp[0].enabled && dsp[1].enabled)
			{
				fw = std::max(dsp[0].disp[2], dsp[1].disp[2]) - std::min(dsp[0].disp[0], dsp[1].disp[0]);
				fh = std::max(dsp[0].disp[3], dsp[1].disp[3]) - std::min(dsp[0].disp[1], dsp[1].disp[1]);
				++m_n.merge_other;
			}
			else
			{
				const Pcrtc::Display& d = dsp[dsp[0].enabled ? 0 : 1];
				fw = d.disp[2] - d.disp[0], fh = d.disp[3] - d.disp[1];
			}
			// GSRenderer::Merge: which circuits it reads (one alone here: PCRTCSameSrc is false)
			const bool mmod = Bits(pmode, 5, 1) != 0, amod = Bits(pmode, 6, 1) != 0, slbg = Bits(pmode, 7, 1) != 0;
			const u32 alp = Bits(pmode, 8, 8);
			const bool use_rc1 = dsp[0].enabled && (!(mmod && alp == 0) || !amod);
			const bool rc1_overwrites = use_rc1 && dsp[1].enabled && mmod && alp == 255; // (both: the display rectangles as above)
			const bool use_rc2 = dsp[1].enabled && ((!slbg && !rc1_overwrites) || amod);
			Target* tex[2] = {};
			for (int i = 0; i < 2; i++)
			{
				const Pcrtc::Display& d = dsp[i];
				if (!(i == 0 ? use_rc1 : use_rc2) || d.fb[2] <= d.fb[0] || d.fb[3] <= d.fb[1] || d.fbw == 0)
					continue;
				Target* t = FindTarget(d.fbp << 5, false);
				if (!t)
				{
					// LookupDisplayTarget makes one from GS memory, then Target::Update loads it (its one dirty rectangle = the valid
					// one): the alpha range read from the data; alpha max <= 128: uploaded through RTA_CORRECTION, rt_alpha_scale on
					const int w = static_cast<int>(d.fbw) * 64, h = d.fb[3];
					Target& made = TargetAt(d.fbp << 5, false, w, h);
					TargetBook& b = m_planner.Book(d.fbp << 5, false);
					b.exists = true, b.uw = w, b.uh = h;
					b.valid[0] = 0, b.valid[1] = 0, b.valid[2] = w, b.valid[3] = h;
					std::vector<u32> px(static_cast<size_t>(w) * static_cast<size_t>(h));
					int amin = 255, amax = 0;
					for (u32 y = 0; y < static_cast<u32>(h); y++)
						for (u32 x = 0; x < static_cast<u32>(w); x++)
						{
							const u32 v = m_mem.Texel(kamite::tex::PSM_CT32, d.fbp << 5, d.fbw, x, y);
							px[y * static_cast<u32>(w) + x] = v;
							amin = std::min(amin, static_cast<int>(v >> 24)), amax = std::max(amax, static_cast<int>(v >> 24));
						}
					UploadTexels(made.tex, 0, 0, w, h, px.data());
					b.alpha_min = amin, b.alpha_max = amax;
					b.alpha_range = b.alpha_range || amin != amax;
					b.rt_alpha_scale = amax <= 128;
					if (b.rt_alpha_scale)
						UnscaleRTAlpha(made, b.valid, true);
					t = &made;
					++m_n.from_memory;
				}
				tex[i] = t;
			}
			if (!tex[0] && !tex[1] && (dsp[0].enabled || dsp[1].enabled))
			{
				m_pic[f] = {f, 1u, 0u, 0u}; // Merge had nothing to show
				++m_n.no_picture;
				m_planner.VSync(false);
				Submit(false);
				return;
			}
			// the output: GetResolution x the scale; DoMerge: BGCOLOR (and PMODE.ALP) all over, circuit 2 copied, circuit 1 blended over
			const int ow = static_cast<int>(static_cast<float>(fw) * m_set.scale), oh = static_cast<int>(static_cast<float>(fh) * m_set.scale);
			if (!m_output || m_outW != ow || m_outH != oh)
			{
				Flush();
				if (m_output)
					SDL_ReleaseGPUTexture(m_dev, m_output);
				SDL_GPUTextureCreateInfo ci = {};
				ci.type = SDL_GPU_TEXTURETYPE_2D;
				ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
				ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
				ci.width = static_cast<u32>(ow), ci.height = static_cast<u32>(oh), ci.layer_count_or_depth = 1, ci.num_levels = 1;
				m_output = SDL_CreateGPUTexture(m_dev, &ci);
				m_outW = ow, m_outH = oh;
			}
			const u32 bg = static_cast<u32>(bgcolor & 0x00FFFFFFu) | (alp << 24);
			ClearTarget(m_output, false, bg, 0.0f);
			const float sc = m_set.scale;
			if (tex[1] && !slbg)
			{
				const Pcrtc::Display& d = dsp[1];
				CopyRect(tex[1]->tex, m_output, static_cast<int>(static_cast<float>(d.fb[0]) * sc), static_cast<int>(static_cast<float>(d.fb[1]) * sc),
					std::min(static_cast<int>(static_cast<float>(d.fb[2]) * sc), tex[1]->w), std::min(static_cast<int>(static_cast<float>(d.fb[3]) * sc), tex[1]->h),
					static_cast<int>(static_cast<float>(d.disp[0]) * sc), static_cast<int>(static_cast<float>(d.disp[1]) * sc));
			}
			if (tex[0])
				MergeOver(tex[0]->tex, dsp[0].fb, dsp[0].disp, mmod, alp);
			// the download for the digest
			Cmd();
			const u32 bytes = static_cast<u32>(ow) * static_cast<u32>(oh) * 4u;
			SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes, 0};
			SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(m_dev, &ti);
			SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(m_cmd);
			SDL_GPUTextureRegion src = {m_output, 0, 0, 0, 0, 0, static_cast<u32>(ow), static_cast<u32>(oh), 1};
			SDL_GPUTextureTransferInfo dst = {tb, 0, static_cast<u32>(ow), static_cast<u32>(oh)};
			SDL_DownloadFromGPUTexture(cp, &src, &dst);
			SDL_EndGPUCopyPass(cp);
			SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(m_cmd);
			m_cmd = nullptr;
			m_pending.push_back({f, tb, fence, ow, oh});
			m_planner.VSync(true); // GSRenderer::Merge counts a draw (IncDraw)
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

		// DoMerge's circuit 1: merge.glsl's ps_main0 (its alpha x 2) or ps_main1 (PMODE.ALP), blended SRC_ALPHA / 1 - SRC_ALPHA, the
		// alpha ONE / ZERO; a nearest read 1:1 (PCRTCOffsets off: the frame buffer's rectangle onto the display's, the same size)
		void Renderer::MergeOver(SDL_GPUTexture* from, const int* fb, const int* disp, bool mmod, u32 alp)
		{
			Flush();
			Cmd();
			const float sc = m_set.scale;
			struct
			{
				int offset[2]; // source pixel = destination pixel + offset
				float bg_alpha;
				u32 mode;
			} pc = {{static_cast<int>(static_cast<float>(fb[0] - disp[0]) * sc), static_cast<int>(static_cast<float>(fb[1] - disp[1]) * sc)},
				static_cast<float>(alp) / 255.0f, mmod ? 1u : 0u};
			SDL_GPUColorTargetInfo ci = {};
			ci.texture = m_output;
			ci.load_op = SDL_GPU_LOADOP_LOAD;
			ci.store_op = SDL_GPU_STOREOP_STORE;
			SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(m_cmd, &ci, 1, nullptr);
			const SDL_GPUViewport vp = {0.0f, 0.0f, static_cast<float>(m_outW), static_cast<float>(m_outH), 0.0f, 1.0f};
			SDL_SetGPUViewport(rp, &vp);
			const int x0 = std::max(0, static_cast<int>(static_cast<float>(disp[0]) * sc)), y0 = std::max(0, static_cast<int>(static_cast<float>(disp[1]) * sc));
			const int x1 = std::min(m_outW, static_cast<int>(static_cast<float>(disp[2]) * sc)), y1 = std::min(m_outH, static_cast<int>(static_cast<float>(disp[3]) * sc));
			if (x0 < x1 && y0 < y1)
			{
				const SDL_Rect r = {x0, y0, x1 - x0, y1 - y0};
				SDL_SetGPUScissor(rp, &r);
				SDL_BindGPUGraphicsPipeline(rp, m_merge);
				const SDL_GPUTextureSamplerBinding sb = {from, m_point};
				SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
				SDL_PushGPUFragmentUniformData(m_cmd, 0, &pc, sizeof(pc));
				SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
			}
			SDL_EndGPURenderPass(rp);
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
					// the picture as hashed, as a binary PAM (RGBA)
					const std::string path = m_base + ".gpupic." + std::to_string(p.frame) + ".pam";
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
				m_pic[p.frame] = {p.frame, 2u, s1, s2};
				++m_n.pictures;
				m_pending.pop_front();
			}
		}

		void Renderer::MakeDraw(const State& st, u8 programs)
		{
			const Gap gap = m_planner.Make(st, m_kicks.data(), static_cast<u32>(m_kicks.size()), programs, &Renderer::TexQuery, this, m_plan);
			if (gap == G_NONE)
			{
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
					if (gap == G_TFX || gap == G_ALPHA_OVER)
						for (const Vertex& k : m_kicks)
							std::fprintf(stderr, "[gpu]   kick %.4f,%.4f rgba %08x flags %02x\n", (static_cast<int>(k.x) - static_cast<int>(st.xyoffset & 0xFFFFu)) / 16.0,
								(static_cast<int>(k.y) - static_cast<int>((st.xyoffset >> 32) & 0xFFFFu)) / 16.0, k.rgba, k.pad[0]);
				}
				if (gap != G_NOTHING && m_gapSeen[gap].size() < 3)
					m_gapSeen[gap].push_back({m_frame, programs, st});
			}
		}

		void Renderer::DrawHeld()
		{
			m_held = false;
			m_kicks.swap(m_heldKicks);
			MakeDraw(m_heldState, m_heldPrograms);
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
				if (m_held && kind != K_DRAW && kind != K_VSYNC)
					DrawHeld(); // GSState's flush of its pending draw (the list ended it here: transfer, palette, screen op, reset)
				switch (kind)
				{
					case K_DRAW:
					{
						State st;
						std::memcpy(&st, p, sizeof(st));
						p += sizeof(st);
						const u8 cls = p[0], programs = p[1], ended = p[2];
						p += 4;
						u32 nv, ni;
						std::memcpy(&nv, p, 4);
						std::memcpy(&ni, p + 4, 4);
						p += 8;
						const Vertex* v = reinterpret_cast<const Vertex*>(p);
						p += static_cast<size_t>(nv) * sizeof(Vertex) + static_cast<size_t>(ni) * 4u;
						++m_n.draws;
						(void)cls;
						if (ni != 0)
							break; // step 2's list (no kicks): not drawn
						if (m_held)
						{
							if (st.sameDraw(m_heldState))
								++m_n.vsync_merged; // the GS would have joined them (one draw): outside the model
							DrawHeld();
						}
						m_kicks.resize(nv);
						std::memcpy(m_kicks.data(), v, static_cast<size_t>(nv) * sizeof(Vertex));
						if (ended == ps2x::gs::frame::kEndedVsync)
						{
							++m_n.vsync_ended;
							m_held = true;
							m_heldState = st;
							m_heldPrograms = programs;
							m_heldKicks.swap(m_kicks);
							break;
						}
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
					case K_VSYNC:
					{
						u64 regs[16];
						std::memcpy(regs, p, sizeof(regs));
						p += sizeof(regs);
						if (m_held)
						{
							if (VsyncKeeps(regs))
								++m_n.vsync_kept;
							else
							{
								++m_n.vsync_outside; // flushed by the GS or not decided here: drawn before the vsync, as the list has it
								DrawHeld();
							}
						}
						VSync(regs);
						break;
					}
					case K_RESET:
					{
						// GSState::Reset / Defrost -> GSRendererHW::Reset: the texture cache's targets and sources all gone (a state
						// load: the shown picture comes from its memory next, LookupDisplayTarget)
						++m_n.resets;
						m_writing = false;
						m_clut.Reset();
						Flush();
						for (auto& t : m_targets)
							if (t.second.tex)
								SDL_ReleaseGPUTexture(m_dev, t.second.tex);
						m_targets.clear();
						m_planner.ResetTargets();
						for (auto& t : m_textures)
							if (t.second->tex)
								SDL_ReleaseGPUTexture(m_dev, t.second->tex);
						m_textures.clear();
						m_slots.clear();
						m_lastTex = nullptr;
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
#if defined(__linux__)
			// no window yet (the swap's step 4): SDL3 is built without X11 / Wayland here, its offscreen driver loads Vulkan
			if (!std::getenv("SDL_VIDEO_DRIVER"))
				SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
#endif
			if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO))
			{
				Error(std::string("SDL video: ") + SDL_GetError());
				return false;
			}
			const char* driver = std::getenv("KAMITE_GPU_DRIVER"); // vulkan (default), direct3d12 (step 3 part 3)
			m_dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, driver && *driver ? driver : "vulkan");
			if (!m_dev)
			{
				Error(std::string("SDL_GPU device: ") + SDL_GetError());
				return false;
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
			std::fprintf(stderr, "[gpu] the new renderer beside the GS: SDL_GPU on %s\n", SDL_GetGPUDeviceDriver(m_dev));
			m_flipY = std::strcmp(SDL_GetGPUDeviceDriver(m_dev), "vulkan") == 0 ? 0u : 1u;
			return true;
		}

		void Renderer::Close(std::FILE* report)
		{
			if (m_dev)
			{
				Submit(true);
				Collect(true);
			}
			if (report)
			{
				std::fprintf(report, "gpu (step 3): %s; %llu records, %llu draws (drawn %llu, %llu passes, %llu segments, B_OVER / B_BACK parts %llu), "
									 "vsyncs %llu (pictures %llu, none %llu, both circuits %llu, frame buffers read from memory %llu); screen ops' own packets %llu (memory clears %llu, draws from memory %llu, culled %llu, outside the model %llu); textures: names reused %llu / hashed %llu, cache hits %llu, made %llu (%.1f MB uploaded), aged out %llu, held %zu, not supported %llu; "
									 "pipelines built at start in %.0f ms, after it %llu; unscales %llu, corrections %llu; transfers %llu, images %llu, palettes %llu, "
									 "memory loads %llu, resets %llu; %.2f ms a frame on its thread\n",
					m_firstError.empty() ? "ok" : m_firstError.c_str(), static_cast<unsigned long long>(m_n.records),
					static_cast<unsigned long long>(m_n.draws), static_cast<unsigned long long>(m_n.drawn),
					static_cast<unsigned long long>(m_n.passes), static_cast<unsigned long long>(m_n.segments),
					static_cast<unsigned long long>(m_n.under_parts), static_cast<unsigned long long>(m_n.vsyncs),
					static_cast<unsigned long long>(m_n.pictures), static_cast<unsigned long long>(m_n.no_picture),
					static_cast<unsigned long long>(m_n.merge_other), static_cast<unsigned long long>(m_n.from_memory),
					static_cast<unsigned long long>(m_n.fallbacks), static_cast<unsigned long long>(m_n.own_memory_clears),
					static_cast<unsigned long long>(m_n.own_memory_draws), static_cast<unsigned long long>(m_n.own_culled),
					static_cast<unsigned long long>(m_n.own_outside), static_cast<unsigned long long>(m_namesReused),
					static_cast<unsigned long long>(m_namesHashed), static_cast<unsigned long long>(m_textureHits),
					static_cast<unsigned long long>(m_n.textures_made), static_cast<double>(m_n.texture_bytes) / 1048576.0,
					static_cast<unsigned long long>(m_texturesAged), m_textures.size(), static_cast<unsigned long long>(m_n.unsupported_textures),
					m_n.ms_start,
					static_cast<unsigned long long>(m_n.pipelines_late), static_cast<unsigned long long>(m_n.unscales), static_cast<unsigned long long>(m_n.corrections),
					static_cast<unsigned long long>(m_n.transfers), static_cast<unsigned long long>(m_n.images),
					static_cast<unsigned long long>(m_n.palettes), static_cast<unsigned long long>(m_n.memories),
					static_cast<unsigned long long>(m_n.resets),
					m_n.vsyncs ? static_cast<double>(m_n.ns_work) / 1e6 / static_cast<double>(m_n.vsyncs) : 0.0);
				std::fputs(m_planner.Report().c_str(), report);
				std::fprintf(report, "gpu draws a vsync ended %llu: kept past it as the GS's pending draw %llu (outside the model %llu, joined by the GS %llu)\n",
					static_cast<unsigned long long>(m_n.vsync_ended), static_cast<unsigned long long>(m_n.vsync_kept),
					static_cast<unsigned long long>(m_n.vsync_outside), static_cast<unsigned long long>(m_n.vsync_merged));
				// the first draws of each gap (dev: where the renderer's model ends; strip-list.md)
				for (u32 g = 0; g < G_COUNT; g++)
					for (const GapSeen& e : m_gapSeen[g])
						std::fprintf(report, "gpu gap %s: frame %u programs %02x prim %llx frame %llx zbuf %llx test %llx alpha %llx tex0 %llx tex1 %llx clamp %llx\n",
							kGapNames[g], e.frame, e.programs, static_cast<unsigned long long>(e.st.prim), static_cast<unsigned long long>(e.st.frame),
							static_cast<unsigned long long>(e.st.zbuf), static_cast<unsigned long long>(e.st.test),
							static_cast<unsigned long long>(e.st.alpha), static_cast<unsigned long long>(e.st.tex0),
							static_cast<unsigned long long>(e.st.tex1), static_cast<unsigned long long>(e.st.clamp));
				std::fprintf(report, "gpu screen ops (kind: ran / the GS would draw its packet):");
				for (u32 k = 1; k < 16; k++)
					if (m_n.screens[k] || m_n.screens_skipped[k])
						std::fprintf(report, " %u: %llu / %llu", k, static_cast<unsigned long long>(m_n.screens[k]),
							static_cast<unsigned long long>(m_n.screens_skipped[k]));
				std::fputc('\n', report);
			}
			// the digest, as pcsx2gs writes <base>.pic.bin
			if (std::FILE* file = std::fopen((m_base + ".gpupic.bin").c_str(), "wb"))
			{
				std::fwrite("GHRPIC1\0", 1, 8, file);
				for (const auto& r : m_pic)
				{
					if (r[1] == 0u)
						break;
					std::fwrite(r.data(), 4, 4, file);
				}
				std::fclose(file);
			}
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
					"[gpu] pixel %d,%d frame %u: draw %u to %x -> picture %08x shown %08x (was %08x %08x): tfx %u iip %d persp %d fog %d lod %d rta %d "
					"zfloor %d zclamp %d af %u, passes %u [atst %u blend %u const %d zwe %d colour %d] [atst %u blend %u const %d zwe %d colour %d], "
					"ztst %u, keep alpha %d, sampler %02x, tex0 %016llx, prims %zu, read %d,%d-%d,%d\n",
					m_traceX, m_traceY, m_frame, m_traceDraw, plan.rt.tbp0, v[0], v[1], m_traceLast, m_traceShown, plan.tfx, plan.iip, plan.persp,
					plan.fog, plan.lod, plan.rta, plan.zfloor, plan.zclamp, plan.af, plan.npass, plan.pass[0].atst, plan.pass[0].blend,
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
			if (set.scale != m_set.scale && !m_targets.empty())
				Error("the scale changed while drawing (not followed)");
			m_set = set;
			m_planner.SetSettings(set);
			std::fprintf(stderr,
				"[gpu] settings: scale %.2f, crunchy %d, trilinear %d, anisotropy %d, texture filtering %d, precise depth %d, perspective shading %d, "
				"depth of field %d\n",
				set.scale, set.crunchy, set.trilinear, set.anisotropy, set.texture_filtering, set.precise_depth ? 1 : 0, set.perspective_shading ? 1 : 0,
				set.dof ? 1 : 0);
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
		};
		Shared& S()
		{
			static Shared s;
			return s;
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
			std::lock_guard<std::mutex> lock(s.m);
			if (!s.on)
				return;
			s.chunks.emplace_back(bytes, bytes + size);
			s.cv.notify_one();
		}

		void OptionTap(const char* key, const char* value)
		{
			Shared& s = S();
			std::lock_guard<std::mutex> lock(s.settings_m);
			const std::string k = key;
			static const bool log = [] {
				const char* on = std::getenv("KAMITE_GPU_CHECK");
				return on && *on == '1';
			}();
			if (log)
				std::fprintf(stderr, "[gpu] the GS's option %s=%s\n", key, value);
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
			else if (k == "texture_filtering")
				s.settings.texture_filtering = std::clamp(i, 0, 3);
			else if (k == "precise_depth")
				s.settings.precise_depth = i != 0;
			else if (k == "perspective_shading")
				s.settings.perspective_shading = i != 0;
			else if (k == "dof")
				s.settings.dof = i != 0;
			else
				return;
			++s.settings_gen;
		}

		// the GS's settings: the image options at its open (the option tap), and three it reads from the environment itself at
		// start, as pcsx2gs's Bridge.cpp does (g_drawDof, g_preciseDepth, g_perspectiveShading); a change while playing (the F2
		// menu) reaches the tap but not a renderer already drawing (replays don't change them)
		const bool g_optionTapInstalled = [] {
			ps2x::gs::frame::setOptionTap(&OptionTap);
			const auto off = [](const char* name, char value) {
				const char* v = std::getenv(name);
				return v && *v == value;
			};
			Settings& set = S().settings;
			set.dof = !(off("PS2X_PCSX2_DOF", '0') || off("PS2X_PCSX2_SKIP_DOF", '1'));
			set.precise_depth = !off("PS2X_PCSX2_PRECISE_DEPTH", '0');
			set.perspective_shading = !off("PS2X_PCSX2_PERSPECTIVE_SHADING", '0');
			return true;
		}();

		void Run()
		{
			Shared& s = S();
			u32 gen = 0;
			{
				std::lock_guard<std::mutex> lock(s.settings_m);
				gen = s.settings_gen;
			}
			for (;;)
			{
				{
					std::lock_guard<std::mutex> lock(s.settings_m);
					if (gen != s.settings_gen && s.open_ok)
						s.renderer->SetSettings(s.settings);
					gen = s.settings_gen;
				}
				std::vector<u8> chunk;
				{
					std::unique_lock<std::mutex> lock(s.m);
					s.cv.wait(lock, [&] { return s.stop || !s.chunks.empty(); });
					if (s.chunks.empty() && s.stop)
						return;
					chunk = std::move(s.chunks.front());
					s.chunks.pop_front();
				}
				s.pending.insert(s.pending.end(), chunk.begin(), chunk.end());
				const size_t whole = WholeRecords(s.pending);
				if (whole && s.open_ok)
					s.renderer->Records(s.pending.data(), whole);
				s.pending.erase(s.pending.begin(), s.pending.begin() + static_cast<std::ptrdiff_t>(whole));
			}
		}
	} // namespace

	bool Begin(const std::string& reportBase)
	{
		(void)g_optionTapInstalled;
		const char* on = std::getenv("KAMITE_GPU_CHECK");
		if (!on || *on != '1' || !ps2x::gs::frame::on())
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
		s.thread = std::thread(Run);
		std::fprintf(stderr, "[gpu] check on (KAMITE_GPU_CHECK=1): %s\n", s.open_ok ? "drawing beside the GS" : "the device didn't open");
		return s.open_ok;
	}

	void End(std::FILE* report)
	{
		Shared& s = S();
		if (!s.renderer)
			return;
		ps2x::gs::frame::setTap(nullptr);
		{
			std::lock_guard<std::mutex> lock(s.m);
			s.stop = true;
			s.on = false;
			s.cv.notify_one();
		}
		if (s.thread.joinable())
			s.thread.join();
		s.renderer->Close(report);
		s.renderer.reset();
	}
} // namespace kamite::gpu
