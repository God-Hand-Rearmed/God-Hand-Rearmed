// SDL_GPU on OpenGL ES 3.0; see gpu_gles.h (after GT3 Revisited's src/render/gpu_gles.cpp, MIT: the notice in gpu_gles.h).
//
// Resources map onto GL objects (textures, buffers, samplers and programs are shared by the device's contexts). Copy passes run
// at once; render passes are recorded and run at SDL_EndGPURenderPass, their uniforms uploaded once. Each thread that calls in
// gets one of the device's two contexts (the one that made the device keeps the first). A submit fences its context's work and
// flushes it; the next command buffer on the other context waits for it on the GPU (glWaitSync): the order of one SDL_GPU
// queue across the two threads. Frame buffers and the vertex array are per context; a released texture's frame buffers go
// from each context at its next call.

#define KAMITE_GLES_IMPL // SDL_GPU by its own names in this file
#include "kamite/render/gpu/gpu_gles.h"

#if KAMITE_GLES

#define GL_GLES_PROTOTYPES 0 // the functions come from the context (LoadGl)
#include <GLES3/gl3.h>		 // thirdparty/khronos
#if defined(__ANDROID__)
#include <EGL/egl.h> // the NDK's
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace
{
	std::recursive_mutex& GlMutex()
	{
		static std::recursive_mutex m;
		return m;
	}
	// ANGLE on Direct3D 11 keeps one state cache for all the contexts of a display (Renderer11's StateManager11: the applied
	// frame buffer, vertex array, program, ...), updated from the calling context's dirty bits and reset only when a context is
	// made current (Context::makeCurrent: every bit dirty, StateManager11::onMakeCurrent; ANGLE d9fc4a3). Our two contexts stay
	// current on their two threads, so without this one context's calls ran against the other's applied state (the suspect for
	// play's flat black pause-screen overlap on ANGLE, Dec 15; replays use one context). eglMakeCurrent skips a context already current (egl_stubs.cpp) and so does
	// SDL_GL_MakeCurrent (SDL 3.4 SDL_video.c), so the context goes through none. Under GlMutex; null until a context is current.
	SDL_GLContext g_last_gl = nullptr; // the context whose GL calls came last
	void TakeTurn()
	{
#if defined(__ANDROID__)
		return; // no Direct3D there, and SDL can't make the render thread's context current again (CurrentWithoutWindow)
#endif
		SDL_GLContext cur = SDL_GL_GetCurrentContext();
		if (!cur || cur == g_last_gl)
			return;
		if (g_last_gl)
		{
			SDL_Window* on = SDL_GL_GetCurrentWindow();
			if (!SDL_GL_MakeCurrent(on, nullptr) || !SDL_GL_MakeCurrent(on, cur))
				std::fprintf(stderr, "[gpu] OpenGL ES: a thread's context can't be made current again: %s\n", SDL_GetError());
		}
		g_last_gl = cur;
	}
	using GlLock = std::lock_guard<std::recursive_mutex>;
	struct GlLockHere : GlLock
	{
		GlLockHere() : GlLock(GlMutex()) { TakeTurn(); }
	};
} // namespace

#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif
#ifndef GL_LOWER_LEFT_EXT // EXT_clip_control
#define GL_LOWER_LEFT_EXT 0x8CA1
#define GL_ZERO_TO_ONE_EXT 0x935F
#endif

namespace
{
	// The OpenGL ES 3.0 functions this file calls, looked up once a context exists (SDL_GL_GetProcAddress: the driver's, or
	// ANGLE's libGLESv2)
#define KAMITE_GL_FUNCTIONS(X) \
	X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
	X(PFNGLATTACHSHADERPROC, glAttachShader) \
	X(PFNGLBINDBUFFERPROC, glBindBuffer) \
	X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange) \
	X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
	X(PFNGLBINDSAMPLERPROC, glBindSampler) \
	X(PFNGLBINDTEXTUREPROC, glBindTexture) \
	X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
	X(PFNGLBLENDCOLORPROC, glBlendColor) \
	X(PFNGLBLENDEQUATIONSEPARATEPROC, glBlendEquationSeparate) \
	X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate) \
	X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer) \
	X(PFNGLBUFFERDATAPROC, glBufferData) \
	X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
	X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
	X(PFNGLCLEARBUFFERFVPROC, glClearBufferfv) \
	X(PFNGLCLEARBUFFERUIVPROC, glClearBufferuiv) \
	X(PFNGLCLIENTWAITSYNCPROC, glClientWaitSync) \
	X(PFNGLCOLORMASKPROC, glColorMask) \
	X(PFNGLCOMPILESHADERPROC, glCompileShader) \
	X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
	X(PFNGLCREATESHADERPROC, glCreateShader) \
	X(PFNGLCULLFACEPROC, glCullFace) \
	X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
	X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers) \
	X(PFNGLDELETEPROGRAMPROC, glDeleteProgram) \
	X(PFNGLDELETESAMPLERSPROC, glDeleteSamplers) \
	X(PFNGLDELETESHADERPROC, glDeleteShader) \
	X(PFNGLDELETESYNCPROC, glDeleteSync) \
	X(PFNGLDELETETEXTURESPROC, glDeleteTextures) \
	X(PFNGLDELETEVERTEXARRAYSPROC, glDeleteVertexArrays) \
	X(PFNGLDEPTHFUNCPROC, glDepthFunc) \
	X(PFNGLDEPTHMASKPROC, glDepthMask) \
	X(PFNGLDEPTHRANGEFPROC, glDepthRangef) \
	X(PFNGLDISABLEPROC, glDisable) \
	X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray) \
	X(PFNGLDRAWARRAYSPROC, glDrawArrays) \
	X(PFNGLDRAWARRAYSINSTANCEDPROC, glDrawArraysInstanced) \
	X(PFNGLDRAWELEMENTSPROC, glDrawElements) \
	X(PFNGLDRAWELEMENTSINSTANCEDPROC, glDrawElementsInstanced) \
	X(PFNGLENABLEPROC, glEnable) \
	X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
	X(PFNGLFENCESYNCPROC, glFenceSync) \
	X(PFNGLFINISHPROC, glFinish) \
	X(PFNGLFLUSHPROC, glFlush) \
	X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
	X(PFNGLFRONTFACEPROC, glFrontFace) \
	X(PFNGLGENBUFFERSPROC, glGenBuffers) \
	X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
	X(PFNGLGENSAMPLERSPROC, glGenSamplers) \
	X(PFNGLGENTEXTURESPROC, glGenTextures) \
	X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
	X(PFNGLGETERRORPROC, glGetError) \
	X(PFNGLGETFLOATVPROC, glGetFloatv) \
	X(PFNGLGETINTEGERVPROC, glGetIntegerv) \
	X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
	X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
	X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
	X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
	X(PFNGLGETSTRINGPROC, glGetString) \
	X(PFNGLGETSTRINGIPROC, glGetStringi) \
	X(PFNGLGETUNIFORMBLOCKINDEXPROC, glGetUniformBlockIndex) \
	X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
	X(PFNGLINVALIDATEFRAMEBUFFERPROC, glInvalidateFramebuffer) \
	X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
	X(PFNGLPIXELSTOREIPROC, glPixelStorei) \
	X(PFNGLREADPIXELSPROC, glReadPixels) \
	X(PFNGLSAMPLERPARAMETERFPROC, glSamplerParameterf) \
	X(PFNGLSAMPLERPARAMETERIPROC, glSamplerParameteri) \
	X(PFNGLSCISSORPROC, glScissor) \
	X(PFNGLSHADERSOURCEPROC, glShaderSource) \
	X(PFNGLTEXPARAMETERIPROC, glTexParameteri) \
	X(PFNGLTEXSTORAGE2DPROC, glTexStorage2D) \
	X(PFNGLTEXSUBIMAGE2DPROC, glTexSubImage2D) \
	X(PFNGLUNIFORM1IPROC, glUniform1i) \
	X(PFNGLUNIFORMBLOCKBINDINGPROC, glUniformBlockBinding) \
	X(PFNGLUSEPROGRAMPROC, glUseProgram) \
	X(PFNGLVERTEXATTRIBIPOINTERPROC, glVertexAttribIPointer) \
	X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer) \
	X(PFNGLVIEWPORTPROC, glViewport) \
	X(PFNGLWAITSYNCPROC, glWaitSync)
#define X(type, name) type name = nullptr;
	KAMITE_GL_FUNCTIONS(X)
#undef X
	void(GL_APIENTRYP glClipControlEXT)(GLenum origin, GLenum depth) = nullptr;

	bool LoadGl()
	{
#define X(type, name) \
	name = reinterpret_cast<type>(SDL_GL_GetProcAddress(#name)); \
	if (!name) \
		return SDL_SetError("OpenGL ES: the driver has no %s", #name);
		KAMITE_GL_FUNCTIONS(X)
#undef X
		return true;
	}

	constexpr int kSlots = 4;			   // uniform buffers per stage; fragment samplers
	constexpr GLuint kFragmentUboBase = 4; // uniform binding points: vertex 0..3, fragment 4..7

	std::vector<std::string> SplitNames(const char* s)
	{
		// one entry per slot, an empty name where the slot is unused (gpu_shaderc)
		std::vector<std::string> out;
		if (!s || !*s)
			return out;
		std::string cur;
		for (const char* p = s;; ++p)
			if (*p == ',' || *p == 0)
			{
				out.push_back(cur);
				cur.clear();
				if (*p == 0)
					break;
			}
			else
				cur += *p;
		return out;
	}

	struct TexFormat
	{
		GLenum internal = 0, format = 0, type = 0;
		Uint32 bytes = 0;		 // a texel's
		bool depth = false;		 // a depth format (no colour attachment, not filterable)
		bool integer = false;	 // an integer format (not filterable, cleared and read as integers)
		bool filterable = true;	 // ES 3.0 table 3.13
	};

	bool TexFormatOf(SDL_GPUTextureFormat f, TexFormat* out)
	{
		switch (f)
		{
		case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM: *out = {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4}; return true;
		case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT: *out = {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8}; return true;
		case SDL_GPU_TEXTUREFORMAT_R32_UINT: *out = {GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, 4, false, true, false}; return true;
		case SDL_GPU_TEXTUREFORMAT_D32_FLOAT: *out = {GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 4, true, false, false}; return true;
		default: return false; // the BC formats too: the renderer decodes those on the CPU ("unsupported")
		}
	}

	GLenum BlendFactor(SDL_GPUBlendFactor f)
	{
		switch (f)
		{
		case SDL_GPU_BLENDFACTOR_ZERO: return GL_ZERO;
		case SDL_GPU_BLENDFACTOR_ONE: return GL_ONE;
		case SDL_GPU_BLENDFACTOR_SRC_COLOR: return GL_SRC_COLOR;
		case SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR: return GL_ONE_MINUS_SRC_COLOR;
		case SDL_GPU_BLENDFACTOR_DST_COLOR: return GL_DST_COLOR;
		case SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR: return GL_ONE_MINUS_DST_COLOR;
		case SDL_GPU_BLENDFACTOR_SRC_ALPHA: return GL_SRC_ALPHA;
		case SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA: return GL_ONE_MINUS_SRC_ALPHA;
		case SDL_GPU_BLENDFACTOR_DST_ALPHA: return GL_DST_ALPHA;
		case SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA: return GL_ONE_MINUS_DST_ALPHA;
		case SDL_GPU_BLENDFACTOR_CONSTANT_COLOR: return GL_CONSTANT_COLOR;
		case SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR: return GL_ONE_MINUS_CONSTANT_COLOR;
		case SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE: return GL_SRC_ALPHA_SATURATE;
		default: return GL_ONE;
		}
	}

	GLenum BlendOp(SDL_GPUBlendOp op)
	{
		switch (op)
		{
		case SDL_GPU_BLENDOP_SUBTRACT: return GL_FUNC_SUBTRACT;
		case SDL_GPU_BLENDOP_REVERSE_SUBTRACT: return GL_FUNC_REVERSE_SUBTRACT;
		case SDL_GPU_BLENDOP_MIN: return GL_MIN;
		case SDL_GPU_BLENDOP_MAX: return GL_MAX;
		default: return GL_FUNC_ADD;
		}
	}

	GLenum CompareOp(SDL_GPUCompareOp op)
	{
		switch (op)
		{
		case SDL_GPU_COMPAREOP_NEVER: return GL_NEVER;
		case SDL_GPU_COMPAREOP_LESS: return GL_LESS;
		case SDL_GPU_COMPAREOP_EQUAL: return GL_EQUAL;
		case SDL_GPU_COMPAREOP_LESS_OR_EQUAL: return GL_LEQUAL;
		case SDL_GPU_COMPAREOP_GREATER: return GL_GREATER;
		case SDL_GPU_COMPAREOP_NOT_EQUAL: return GL_NOTEQUAL;
		case SDL_GPU_COMPAREOP_GREATER_OR_EQUAL: return GL_GEQUAL;
		default: return GL_ALWAYS;
		}
	}

	GLenum WrapMode(SDL_GPUSamplerAddressMode m)
	{
		switch (m)
		{
		case SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT: return GL_MIRRORED_REPEAT;
		case SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE: return GL_CLAMP_TO_EDGE;
		default: return GL_REPEAT;
		}
	}

	struct VertexFormat
	{
		GLint size;
		GLenum type;
		GLboolean normalized;
		bool integer; // glVertexAttribIPointer (a uint / uvec input)
	};

	bool VertexFormatOf(SDL_GPUVertexElementFormat f, VertexFormat* out)
	{
		switch (f)
		{
		case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT: *out = {1, GL_FLOAT, GL_FALSE, false}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2: *out = {2, GL_FLOAT, GL_FALSE, false}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3: *out = {3, GL_FLOAT, GL_FALSE, false}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4: *out = {4, GL_FLOAT, GL_FALSE, false}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM: *out = {4, GL_UNSIGNED_BYTE, GL_TRUE, false}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4: *out = {4, GL_UNSIGNED_BYTE, GL_FALSE, true}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_USHORT2: *out = {2, GL_UNSIGNED_SHORT, GL_FALSE, true}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_USHORT4: *out = {4, GL_UNSIGNED_SHORT, GL_FALSE, true}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_UINT: *out = {1, GL_UNSIGNED_INT, GL_FALSE, true}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_UINT2: *out = {2, GL_UNSIGNED_INT, GL_FALSE, true}; return true;
		case SDL_GPU_VERTEXELEMENTFORMAT_UINT4: *out = {4, GL_UNSIGNED_INT, GL_FALSE, true}; return true;
		default: return false;
		}
	}

	struct VertexAttr
	{
		GLuint location;
		VertexFormat fmt;
		Uint32 offset;
	};
} // namespace

// ---------------------------------------------------------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------------------------------------------------------

struct SDL_GPUTexture
{
	SDL_GPUTextureCreateInfo info{};
	TexFormat fmt;
	GLuint tex = 0;
	Uint64 serial = 0; // never reused (frame buffers are keyed by it: GL may hand a deleted texture's name out again)
	// a colour target's stand-ins at other sizes (RunPass: a pass whose depth texture has another size; the device's mutex)
	std::vector<SDL_GPUTexture*> twins;
};

struct SDL_GPUBuffer
{
	GLuint buf = 0;
	GLenum target = GL_ARRAY_BUFFER;
	Uint32 size = 0;
};

struct SDL_GPUTransferBuffer
{
	std::vector<Uint8> data;
};

struct SDL_GPUSampler
{
	GLuint smp = 0;
	GLuint nearest = 0; // the same with nearest filtering, for the formats ES 3.0 can't filter (depth, integer)
};

struct SDL_GPUShader
{
	GLuint shader = 0;
	SDL_GPUShaderStage stage = SDL_GPU_SHADERSTAGE_VERTEX;
	std::vector<std::string> blocks, samplers; // names by slot
	Uint32 num_uniform_buffers = 0, num_samplers = 0;
};

struct SDL_GPUFence
{
	GLsync sync = nullptr;
};

struct SDL_GPUGraphicsPipeline
{
	GLuint program = 0;
	GLenum mode = GL_TRIANGLES;
	bool cull = false;
	GLenum cull_face = GL_BACK, front_face = GL_CW;
	bool depth_test = false, depth_write = false;
	GLenum depth_func = GL_LESS;
	bool blend = false;
	GLenum src_rgb = GL_ONE, dst_rgb = GL_ZERO, src_a = GL_ONE, dst_a = GL_ZERO;
	GLenum eq_rgb = GL_FUNC_ADD, eq_a = GL_FUNC_ADD;
	GLboolean mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
	Uint32 pitch = 0;
	std::vector<VertexAttr> attrs;
	Uint32 vs_ubos = 0, fs_ubos = 0, fs_samplers = 0;
};

namespace
{
	// One context's own objects (GL doesn't share frame buffers or vertex arrays between contexts)
	struct Ctx
	{
		SDL_GLContext gl = nullptr;
		std::thread::id owner;
		bool claimed = false;
		GLuint vao = 0, ubo = 0, scratch_read = 0, scratch_draw = 0;
		std::map<std::tuple<Uint64, Uint32, Uint64>, GLuint> fbos; // (colour serial, mip, depth serial)
		std::vector<Uint64> dead;								   // released textures' serials, its frame buffers not yet gone
		GLsync submitted = nullptr;								   // its latest submit (the other context waits for it)
		Uint64 submits = 0, waited_other = 0;
	};
} // namespace

struct SDL_GPUDevice
{
	SDL_Window* window = nullptr;
	bool own_window = false;
	SDL_Window* aux_window = nullptr; // hidden: the second context's surface
	std::string description;
	bool clip_control = false; // EXT_clip_control: zero-to-one depth (else the vertex shaders remap z: not exact)
	GLint ubo_align = 256;
	bool aniso = false, half_float_target = false;
	float max_aniso = 1;
	void(GL_APIENTRYP draw_base_vertex)(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instances,
		GLint base_vertex) = nullptr;
	std::mutex m; // ctx[] claims, programs, dead lists, submitted syncs
	Ctx ctx[2];
	std::map<std::pair<GLuint, GLuint>, GLuint> programs;
	std::atomic<Uint64> serials{0};
	Uint64 generation = 0; // a thread's context belongs to the device of its generation
	// the swapchain: an offscreen picture, top row first, blitted flipped into the window at the present
	SDL_GPUTexture* swap = nullptr;
	int interval = 1;
	bool claimed = false;
};

namespace
{
	SDL_GPUDevice* g_device = nullptr; // while the OpenGL ES device is in use
	SDL_Window* g_window = nullptr;	   // gles::SetWindow
	void (*g_overlay)(int, int) = nullptr;
	Uint64 g_generations = 0;
	thread_local Ctx* t_ctx = nullptr;
	thread_local Uint64 t_generation = 0;

	Uint64 FboKey(const SDL_GPUTexture* t) { return t ? t->serial : 0; }

	// KAMITE_GL_DEBUG=1 (dev, strip-list.md): a context with GL errors kept, each logged where it showed up
	bool GlDebug()
	{
		static const bool on = [] {
			const char* v = std::getenv("KAMITE_GL_DEBUG");
			return v && *v == '1';
		}();
		return on;
	}
	void CheckGl(const char* where)
	{
		if (GlDebug())
			for (GLenum e = glGetError(); e != GL_NO_ERROR; e = glGetError())
				std::fprintf(stderr, "[gpu] OpenGL ES error 0x%x in %s\n", e, where);
	}

	void PurgeDead(Ctx& c)
	{
		for (Uint64 s : c.dead)
			for (auto it = c.fbos.begin(); it != c.fbos.end();)
				if (std::get<0>(it->first) == s || std::get<2>(it->first) == s)
				{
					glDeleteFramebuffers(1, &it->second);
					it = c.fbos.erase(it);
				}
				else
					++it;
		c.dead.clear();
	}

#if defined(__ANDROID__)
	// Android has one window (SDL_androidwindow.c), so no hidden one for the second context, and SDL's MakeCurrent without a
	// window leaves no context current there (SDL_androidgl.c): EGL itself, without a surface where the driver allows it
	// (EGL_KHR_surfaceless_context), else on a small off-screen one. SDL's EGL contexts are EGLContexts.
	bool CurrentWithoutWindow(SDL_GLContext gl)
	{
		const EGLDisplay display = static_cast<EGLDisplay>(SDL_EGL_GetCurrentDisplay());
		const EGLContext context = reinterpret_cast<EGLContext>(gl);
		const char* extensions = eglQueryString(display, EGL_EXTENSIONS);
		EGLSurface surface = EGL_NO_SURFACE;
		if (!extensions || !std::strstr(extensions, "EGL_KHR_surfaceless_context"))
		{
			const EGLint size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
			surface = eglCreatePbufferSurface(display, static_cast<EGLConfig>(SDL_EGL_GetCurrentConfig()), size);
			if (surface == EGL_NO_SURFACE)
				return SDL_SetError("eglCreatePbufferSurface: 0x%x", eglGetError());
		}
		return eglMakeCurrent(display, surface, surface, context) || SDL_SetError("eglMakeCurrent: 0x%x", eglGetError());
	}
#endif

	// This thread's context, made current at its first call (the device's maker has ctx[0], the next thread ctx[1])
	Ctx& C(SDL_GPUDevice* dev)
	{
		if (t_generation != dev->generation)
			t_ctx = nullptr, t_generation = dev->generation;
		if (!t_ctx)
		{
			std::lock_guard<std::mutex> lock(dev->m);
			for (Ctx& c : dev->ctx)
				if (!c.claimed)
				{
					c.claimed = true;
					c.owner = std::this_thread::get_id();
					// the second thread's on a hidden window of its own: a window's surface is current in one thread at a time, and
					// SDL's "no surface" can quietly leave no context current (its offscreen driver; EGL without surfaceless contexts)
					SDL_Window* on = &c == &dev->ctx[0] ? dev->window : dev->aux_window;
#if defined(__ANDROID__)
					const bool current = on ? SDL_GL_MakeCurrent(on, c.gl) : CurrentWithoutWindow(c.gl);
#else
					const bool current = SDL_GL_MakeCurrent(on, c.gl) && SDL_GL_GetCurrentContext() == c.gl;
#endif
					if (!current || !glGetString(GL_VERSION))
						std::fprintf(stderr, "[gpu] OpenGL ES: a thread's context can't be made current: %s\n", SDL_GetError());
					glGenVertexArrays(1, &c.vao);
					glGenBuffers(1, &c.ubo);
					glGenFramebuffers(1, &c.scratch_read);
					glGenFramebuffers(1, &c.scratch_draw);
					if (dev->clip_control)
						glClipControlEXT(GL_LOWER_LEFT_EXT, GL_ZERO_TO_ONE_EXT);
					t_ctx = &c;
					g_last_gl = c.gl; // made current just now (TakeTurn)
					break;
				}
			if (GlDebug() && t_ctx)
				std::fprintf(stderr, "[gpu] OpenGL ES: context %d current on a thread (%s)\n", t_ctx == &dev->ctx[0] ? 0 : 1,
					glGetString(GL_VERSION) ? "a version" : "no version: not current");
			CheckGl("a context made current");
			if (!t_ctx)
			{
				std::fprintf(stderr, "[gpu] OpenGL ES: a third thread called in (two contexts only)\n");
				return dev->ctx[0];
			}
		}
		if (!t_ctx->dead.empty())
		{
			std::lock_guard<std::mutex> lock(dev->m);
			PurgeDead(*t_ctx);
		}
		return *t_ctx;
	}

	void Attach(GLenum fb_target, GLenum attachment, const SDL_GPUTexture* t, Uint32 mip)
	{
		glFramebufferTexture2D(fb_target, attachment, GL_TEXTURE_2D, t ? t->tex : 0, t ? GLint(mip) : 0);
	}

	GLuint PassFbo(Ctx& c, const SDL_GPUTexture* color, Uint32 mip, const SDL_GPUTexture* depth)
	{
		const auto key = std::make_tuple(FboKey(color), mip, FboKey(depth));
		if (auto it = c.fbos.find(key); it != c.fbos.end())
		{
			glBindFramebuffer(GL_FRAMEBUFFER, it->second);
			return it->second;
		}
		GLuint fbo = 0;
		glGenFramebuffers(1, &fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		if (color)
			Attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, color, mip);
		if (depth)
			Attach(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, depth, 0);
		const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		if (status != GL_FRAMEBUFFER_COMPLETE)
			std::fprintf(stderr, "[gpu] OpenGL ES: frame buffer incomplete (0x%x; error 0x%x; colour %u depth %u)\n", status, glGetError(), color ? color->tex : 0u, depth ? depth->tex : 0u);
		c.fbos[key] = fbo;
		return fbo;
	}

	// a texture as a frame buffer's only colour attachment, for reads and blits (scratch frame buffers)
	void ScratchAttach(GLenum target, GLuint fbo, const SDL_GPUTexture* t, Uint32 mip)
	{
		glBindFramebuffer(target, fbo);
		Attach(target, GL_COLOR_ATTACHMENT0, t, mip);
	}
} // namespace

// ---------------------------------------------------------------------------------------------------------------------------
// Command buffers and passes
// ---------------------------------------------------------------------------------------------------------------------------

namespace
{
	struct DrawRec
	{
		SDL_GPUGraphicsPipeline* pipe;
		GLuint vb;
		Uint32 vb_offset;
		GLuint ib;
		Uint32 ib_offset;
		GLenum ib_type;
		bool indexed;
		GLuint tex[kSlots];
		GLuint smp[kSlots];
		Uint32 ubo_offset[2][kSlots];
		Uint32 ubo_size[2][kSlots];
		Uint32 count, first, instances;
		Sint32 base_vertex;
		GLint vp[4], sc[4]; // viewport (w 0: the whole target), scissor (w < 0: off), in target pixels from the top row
		float vp_depth[2];
		float blend_const[4];
	};
} // namespace

struct SDL_GPURenderPass
{
	SDL_GPUCommandBuffer* cmd = nullptr;
	bool open = false;
	bool has_color = false, has_depth = false;
	SDL_GPUColorTargetInfo color{};
	SDL_GPUDepthStencilTargetInfo depth{};
	SDL_GPUGraphicsPipeline* pipe = nullptr;
	GLuint vb = 0;
	Uint32 vb_offset = 0;
	GLuint ib = 0;
	Uint32 ib_offset = 0;
	GLenum ib_type = GL_UNSIGNED_SHORT;
	GLuint tex[kSlots] = {};
	GLuint smp[kSlots] = {};
	std::vector<DrawRec> draws;
	GLint vp[4] = {0, 0, 0, 0}, sc[4] = {0, 0, -1, -1};
	float vp_depth[2] = {0.0f, 1.0f};
	float blend_const[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct SDL_GPUCopyPass
{
	SDL_GPUCommandBuffer* cmd = nullptr;
};

struct SDL_GPUCommandBuffer
{
	SDL_GPUDevice* dev = nullptr;
	SDL_GPURenderPass pass;
	SDL_GPUCopyPass copy;
	bool presents = false; // the swapchain was acquired in it: its submit presents
	struct Uniform
	{
		std::vector<Uint8> data;
		Uint32 offset = 0;
		bool in_arena = false;
	} uniforms[2][kSlots];
	std::vector<Uint8> arena;
};

namespace
{
	void PushUniform(SDL_GPUCommandBuffer* cmd, int stage, Uint32 slot, const void* data, Uint32 length)
	{
		if (!cmd || slot >= kSlots || !data)
			return;
		auto& u = cmd->uniforms[stage][slot];
		if (u.in_arena && u.data.size() == length && std::memcmp(u.data.data(), data, length) == 0)
			return;
		u.data.assign(static_cast<const Uint8*>(data), static_cast<const Uint8*>(data) + length);
		u.in_arena = false;
	}

	Uint32 ArenaPlace(SDL_GPUCommandBuffer* cmd, int stage, Uint32 slot)
	{
		auto& u = cmd->uniforms[stage][slot];
		if (!u.in_arena)
		{
			const size_t align = size_t(std::max(cmd->dev->ubo_align, 16));
			const size_t off = (cmd->arena.size() + align - 1) / align * align;
			const size_t len = (u.data.size() + 15) / 16 * 16; // whole std140 rows
			cmd->arena.resize(off + std::max<size_t>(len, 16), 0);
			if (!u.data.empty())
				std::memcpy(cmd->arena.data() + off, u.data.data(), u.data.size());
			u.offset = Uint32(off);
			u.in_arena = true;
		}
		return u.offset;
	}

	struct ReplayState
	{
		GLuint program = ~0u;
		int cull = -1, depth_test = -1, depth_write = -1, blend = -1, mask = -1, scissor = 0;
		GLenum cull_face = 0, front_face = 0, depth_func = 0;
		GLenum blend_f[4] = {}, blend_eq[2] = {};
		float blend_const[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
		GLuint vb = ~0u;
		Uint64 vb_base = ~Uint64(0);
		const std::vector<VertexAttr>* attrs = nullptr;
		Uint32 pitch = 0, enabled_attribs = 0;
		GLuint ib = ~0u;
		GLuint tex[kSlots] = {~0u, ~0u, ~0u, ~0u};
		GLuint smp[kSlots] = {~0u, ~0u, ~0u, ~0u};
		Uint32 ubo_offset[2][kSlots], ubo_size[2][kSlots];
		GLint vp[4] = {-1, -1, -1, -1}, sc[4] = {-1, -1, -1, -1};
		float vp_depth[2] = {-1.0f, -1.0f};
		ReplayState()
		{
			for (auto& a : ubo_offset)
				for (Uint32& v : a)
					v = ~0u;
			for (auto& a : ubo_size)
				for (Uint32& v : a)
					v = 0;
		}
	};

	void SetCap(GLenum cap, bool on, int& cur)
	{
		if (cur == int(on))
			return;
		if (on)
			glEnable(cap);
		else
			glDisable(cap);
		cur = int(on);
	}

	// area (when not null): the pass's drawable rectangle, every scissor clipped to it (RunPass's colour twin)
	void Replay(SDL_GPUDevice* dev, Ctx& c, const std::vector<DrawRec>& draws, GLsizei w, GLsizei h, const GLint* area = nullptr)
	{
		ReplayState s;
		glBindVertexArray(c.vao);
		for (const DrawRec& d : draws)
		{
			const SDL_GPUGraphicsPipeline* p = d.pipe;
			if (p->program != s.program)
				glUseProgram(s.program = p->program);
			SetCap(GL_CULL_FACE, p->cull, s.cull);
			if (p->cull && s.cull_face != p->cull_face)
				glCullFace(s.cull_face = p->cull_face);
			if (s.front_face != p->front_face)
				glFrontFace(s.front_face = p->front_face);
			SetCap(GL_DEPTH_TEST, p->depth_test, s.depth_test);
			if (p->depth_test && s.depth_func != p->depth_func)
				glDepthFunc(s.depth_func = p->depth_func);
			if (s.depth_write != int(p->depth_write))
				glDepthMask((s.depth_write = int(p->depth_write)) ? GL_TRUE : GL_FALSE);
			SetCap(GL_BLEND, p->blend, s.blend);
			if (p->blend)
			{
				if (s.blend_f[0] != p->src_rgb || s.blend_f[1] != p->dst_rgb || s.blend_f[2] != p->src_a || s.blend_f[3] != p->dst_a)
				{
					glBlendFuncSeparate(p->src_rgb, p->dst_rgb, p->src_a, p->dst_a);
					s.blend_f[0] = p->src_rgb, s.blend_f[1] = p->dst_rgb, s.blend_f[2] = p->src_a, s.blend_f[3] = p->dst_a;
				}
				if (s.blend_eq[0] != p->eq_rgb || s.blend_eq[1] != p->eq_a)
				{
					glBlendEquationSeparate(p->eq_rgb, p->eq_a);
					s.blend_eq[0] = p->eq_rgb, s.blend_eq[1] = p->eq_a;
				}
				if (std::memcmp(s.blend_const, d.blend_const, sizeof(s.blend_const)) != 0)
				{
					glBlendColor(d.blend_const[0], d.blend_const[1], d.blend_const[2], d.blend_const[3]);
					std::memcpy(s.blend_const, d.blend_const, sizeof(s.blend_const));
				}
			}
			const int mask = p->mask[0] | p->mask[1] << 1 | p->mask[2] << 2 | p->mask[3] << 3;
			if (s.mask != mask)
			{
				glColorMask(p->mask[0], p->mask[1], p->mask[2], p->mask[3]);
				s.mask = mask;
			}
			// vertex attributes (moved by an indexed draw's vertex offset where there are no base vertex draws)
			const Sint64 moved = (!d.indexed || dev->draw_base_vertex) ? 0 : Sint64(d.base_vertex) * Sint64(p->pitch);
			const Uint64 base = Uint64(d.vb_offset) + Uint64(moved);
			if (s.vb != d.vb || s.vb_base != base || s.attrs != &p->attrs || s.pitch != p->pitch)
			{
				if (s.vb != d.vb)
					glBindBuffer(GL_ARRAY_BUFFER, d.vb);
				Uint32 want = 0;
				for (const VertexAttr& a : p->attrs)
				{
					want |= 1u << a.location;
					const void* at = reinterpret_cast<const void*>(uintptr_t(base + a.offset));
					if (a.fmt.integer)
						glVertexAttribIPointer(a.location, a.fmt.size, a.fmt.type, GLsizei(p->pitch), at);
					else
						glVertexAttribPointer(a.location, a.fmt.size, a.fmt.type, a.fmt.normalized, GLsizei(p->pitch), at);
				}
				for (GLuint i = 0; i < 16; ++i)
				{
					const Uint32 bit = 1u << i;
					if ((want & bit) && !(s.enabled_attribs & bit))
						glEnableVertexAttribArray(i);
					if (!(want & bit) && (s.enabled_attribs & bit))
						glDisableVertexAttribArray(i);
				}
				s.enabled_attribs = want;
				s.vb = d.vb, s.vb_base = base, s.attrs = &p->attrs, s.pitch = p->pitch;
			}
			if (d.indexed && s.ib != d.ib)
				glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s.ib = d.ib);
			for (Uint32 i = 0; i < p->fs_samplers && i < kSlots; ++i)
			{
				if (s.tex[i] != d.tex[i])
				{
					glActiveTexture(GL_TEXTURE0 + i);
					glBindTexture(GL_TEXTURE_2D, s.tex[i] = d.tex[i]);
				}
				if (s.smp[i] != d.smp[i])
					glBindSampler(i, s.smp[i] = d.smp[i]);
			}
			for (int st = 0; st < 2; ++st)
			{
				const Uint32 n = st == 0 ? p->vs_ubos : p->fs_ubos;
				for (Uint32 k = 0; k < n && k < kSlots; ++k)
				{
					if (s.ubo_offset[st][k] == d.ubo_offset[st][k] && s.ubo_size[st][k] == d.ubo_size[st][k])
						continue;
					glBindBufferRange(GL_UNIFORM_BUFFER, (st == 0 ? 0 : kFragmentUboBase) + k, c.ubo, GLintptr(d.ubo_offset[st][k]),
						GLsizeiptr(d.ubo_size[st][k]));
					s.ubo_offset[st][k] = d.ubo_offset[st][k];
					s.ubo_size[st][k] = d.ubo_size[st][k];
				}
			}
			const GLint vp[4] = {d.vp[0], d.vp[1], d.vp[2] > 0 ? d.vp[2] : w, d.vp[2] > 0 ? d.vp[3] : h};
			if (vp[0] != s.vp[0] || vp[1] != s.vp[1] || vp[2] != s.vp[2] || vp[3] != s.vp[3])
			{
				glViewport(vp[0], vp[1], vp[2], vp[3]);
				for (int i = 0; i < 4; ++i)
					s.vp[i] = vp[i];
			}
			if (s.vp_depth[0] != d.vp_depth[0] || s.vp_depth[1] != d.vp_depth[1])
			{
				glDepthRangef(d.vp_depth[0], d.vp_depth[1]);
				s.vp_depth[0] = d.vp_depth[0], s.vp_depth[1] = d.vp_depth[1];
			}
			GLint sc[4] = {d.sc[0], d.sc[1], d.sc[2], d.sc[3]};
			if (area)
			{
				if (sc[2] < 0)
					sc[0] = 0, sc[1] = 0, sc[2] = area[0], sc[3] = area[1];
				const GLint x0 = std::max(sc[0], 0), y0 = std::max(sc[1], 0);
				const GLint x1 = std::min(sc[0] + sc[2], area[0]), y1 = std::min(sc[1] + sc[3], area[1]);
				sc[0] = x0, sc[1] = y0, sc[2] = std::max(0, x1 - x0), sc[3] = std::max(0, y1 - y0);
			}
			SetCap(GL_SCISSOR_TEST, sc[2] >= 0, s.scissor);
			if (sc[2] >= 0 && (sc[0] != s.sc[0] || sc[1] != s.sc[1] || sc[2] != s.sc[2] || sc[3] != s.sc[3]))
			{
				glScissor(sc[0], sc[1], sc[2], sc[3]);
				for (int i = 0; i < 4; ++i)
					s.sc[i] = sc[i];
			}
			const GLsizei instances = GLsizei(std::max<Uint32>(1, d.instances));
			if (!d.indexed)
			{
				if (instances > 1)
					glDrawArraysInstanced(p->mode, GLint(d.first), GLsizei(d.count), instances);
				else
					glDrawArrays(p->mode, GLint(d.first), GLsizei(d.count));
				continue;
			}
			const Uint32 index_size = d.ib_type == GL_UNSIGNED_INT ? 4 : 2;
			const void* first = reinterpret_cast<const void*>(uintptr_t(d.ib_offset + d.first * index_size));
			if (dev->draw_base_vertex)
				dev->draw_base_vertex(p->mode, GLsizei(d.count), d.ib_type, first, instances, d.base_vertex);
			else if (instances > 1)
				glDrawElementsInstanced(p->mode, GLsizei(d.count), d.ib_type, first, instances);
			else
				glDrawElements(p->mode, GLsizei(d.count), d.ib_type, first);
		}
		SetCap(GL_SCISSOR_TEST, false, s.scissor);
		for (GLuint i = 0; i < 16; ++i)
			if (s.enabled_attribs & (1u << i))
				glDisableVertexAttribArray(i);
		glBindVertexArray(0);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		for (GLuint i = 0; i < kSlots; ++i)
			if (s.smp[i] != ~0u && s.smp[i] != 0)
				glBindSampler(i, 0);
		glActiveTexture(GL_TEXTURE0);
	}

	void RestoreDefaults()
	{
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glDisable(GL_BLEND);
		glDisable(GL_SCISSOR_TEST);
		glDepthMask(GL_TRUE);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glDepthRangef(0.0f, 1.0f);
		glFrontFace(GL_CCW);
		glUseProgram(0);
	}

	void ClearColor(const SDL_GPUTexture* t, const SDL_FColor& c)
	{
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		if (t->fmt.integer)
		{
			const GLuint v[4] = {GLuint(c.r), GLuint(c.g), GLuint(c.b), GLuint(c.a)};
			glClearBufferuiv(GL_COLOR, 0, v);
		}
		else
		{
			const GLfloat v[4] = {c.r, c.g, c.b, c.a};
			glClearBufferfv(GL_COLOR, 0, v);
		}
	}

	// A colour target's overlap copied to / from its twin (the scratch frame buffers, colour only; the rectangle at the origin)
	void BlitColour(Ctx& c, const SDL_GPUTexture* from, Uint32 from_mip, const SDL_GPUTexture* to, Uint32 to_mip, GLint w, GLint h)
	{
		glDisable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		ScratchAttach(GL_READ_FRAMEBUFFER, c.scratch_read, from, from_mip);
		ScratchAttach(GL_DRAW_FRAMEBUFFER, c.scratch_draw, to, to_mip);
		glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		Attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
		Attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
		CheckGl("a colour twin's copy");
	}

	SDL_GPUTexture* NewTexture(SDL_GPUDevice* dev, const SDL_GPUTextureCreateInfo* info);

	// The colour target's twin at the depth texture's size, made at its first use
	SDL_GPUTexture* ColourTwin(SDL_GPUDevice* dev, SDL_GPUTexture* colour, Uint32 w, Uint32 h)
	{
		{
			std::lock_guard<std::mutex> lock(dev->m);
			for (SDL_GPUTexture* t : colour->twins)
				if (t->info.width == w && t->info.height == h)
					return t;
		}
		SDL_GPUTextureCreateInfo info = colour->info;
		info.width = w, info.height = h, info.num_levels = 1;
		SDL_GPUTexture* t = NewTexture(dev, &info);
		if (t)
		{
			std::lock_guard<std::mutex> lock(dev->m);
			colour->twins.push_back(t);
		}
		return t;
	}

	void RunPass(SDL_GPURenderPass* pass)
	{
		SDL_GPUCommandBuffer* cmd = pass->cmd;
		SDL_GPUDevice* dev = cmd->dev;
		Ctx& c = C(dev);
		SDL_GPUTexture* ct = pass->has_color ? pass->color.texture : nullptr;
		SDL_GPUTexture* dt = pass->has_depth ? pass->depth.texture : nullptr;
		const Uint32 mip = ct ? pass->color.mip_level : 0;
		const SDL_GPUTexture* sized = ct ? ct : dt;
		if (!sized)
			return;
		const GLsizei w = GLsizei(std::max<Uint32>(1, sized->info.width >> mip));
		const GLsizei h = GLsizei(std::max<Uint32>(1, sized->info.height >> mip));
		// A colour target and a depth texture of different sizes (the GS's frame buffer wider than its depth buffer: 640 / 512):
		// GL draws to their overlap, as SDL_GPU does, but ANGLE's Direct3D 11 needs equal sizes (FramebufferD3D::checkStatus:
		// GL_FRAMEBUFFER_UNSUPPORTED, every draw of the pass lost; K's PC, Dec 15). So the pass draws into a twin of the colour
		// target at the depth's size, the overlap blitted in (load) and out (store), every clear and scissor kept to the overlap.
		// (A depth twin came first, 82c4fa9: on ANGLE the pause screen's overlap came out one flat colour, so no depth blits.)
		// Every driver takes this path, so the cloud's Mesa proves it.
		SDL_GPUTexture* colour = ct;
		Uint32 cmip = mip;
		GLint area[2] = {w, h};
		if (ct && dt && (Uint32(w) != dt->info.width || Uint32(h) != dt->info.height))
		{
			area[0] = std::min<GLint>(w, GLint(dt->info.width)), area[1] = std::min<GLint>(h, GLint(dt->info.height));
			if (SDL_GPUTexture* t = ColourTwin(dev, ct, dt->info.width, dt->info.height))
			{
				colour = t, cmip = 0;
				if (pass->color.load_op == SDL_GPU_LOADOP_LOAD)
					BlitColour(c, ct, mip, colour, 0, area[0], area[1]);
			}
		}
		const bool twin = colour != ct;
		const GLuint fbo = PassFbo(c, colour, cmip, dt);
		glViewport(0, 0, w, h);
		if (twin)
		{
			glEnable(GL_SCISSOR_TEST);
			glScissor(0, 0, area[0], area[1]);
		}
		else
			glDisable(GL_SCISSOR_TEST);
		if (ct && pass->color.load_op == SDL_GPU_LOADOP_CLEAR)
			ClearColor(colour, pass->color.clear_color);
		if (dt && pass->depth.load_op == SDL_GPU_LOADOP_CLEAR)
		{
			glDepthMask(GL_TRUE);
			glClearBufferfv(GL_DEPTH, 0, &pass->depth.clear_depth);
		}
		if (!pass->draws.empty())
		{
			glBindBuffer(GL_UNIFORM_BUFFER, c.ubo);
			glBufferData(GL_UNIFORM_BUFFER, GLsizeiptr(std::max<size_t>(cmd->arena.size(), 16)), cmd->arena.empty() ? nullptr : cmd->arena.data(),
				GL_STREAM_DRAW);
			Replay(dev, c, pass->draws, w, h, twin ? area : nullptr);
		}
		GLenum discard[2];
		GLsizei nd = 0;
		if (ct && pass->color.store_op == SDL_GPU_STOREOP_DONT_CARE)
			discard[nd++] = GL_COLOR_ATTACHMENT0;
		if (dt && pass->depth.store_op == SDL_GPU_STOREOP_DONT_CARE)
			discard[nd++] = GL_DEPTH_ATTACHMENT;
		if (nd)
			glInvalidateFramebuffer(GL_FRAMEBUFFER, nd, discard);
		(void)fbo;
		RestoreDefaults();
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (twin && pass->color.store_op == SDL_GPU_STOREOP_STORE)
			BlitColour(c, colour, 0, ct, mip, area[0], area[1]);
		CheckGl("a render pass");
	}

	bool HasExtension(const char* name)
	{
		GLint n = 0;
		glGetIntegerv(GL_NUM_EXTENSIONS, &n);
		for (GLint i = 0; i < n; ++i)
		{
			const char* e = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, GLuint(i)));
			if (e && std::strcmp(e, name) == 0)
				return true;
		}
		return false;
	}

#if defined(_WIN32)
	// ANGLE's DLLs next to GHR: OpenGL ES on Direct3D 11, which every Direct3D 10.1 GPU has
	bool AnglePresent()
	{
		const char* base = SDL_GetBasePath();
		if (!base)
			return false;
		for (const char* f : {"libEGL.dll", "libGLESv2.dll"})
		{
			SDL_PathInfo info;
			if (!SDL_GetPathInfo((std::string(base) + f).c_str(), &info))
				return false;
		}
		return true;
	}

	// ANGLE draws straight into the window's swap chain instead of into an image it copies there (EGL_ANGLE_experimental_present_path)
	SDL_EGLint* SDLCALL AngleSurfaceAttribs(void*, SDL_EGLDisplay display, SDL_EGLConfig)
	{
		constexpr SDL_EGLint kExtensions = 0x3055, kPresentPath = 0x33A4, kPresentPathFast = 0x33A9, kNone = 0x3038;
		using QueryString = const char*(KHRONOS_APIENTRY*)(SDL_EGLDisplay, SDL_EGLint);
		auto query = reinterpret_cast<QueryString>(SDL_EGL_GetProcAddress("eglQueryString"));
		const char* ext = query ? query(display, kExtensions) : nullptr;
		auto* a = static_cast<SDL_EGLint*>(SDL_malloc(3 * sizeof(SDL_EGLint))); // SDL frees it
		if (!a)
			return nullptr;
		int n = 0;
		if (ext && std::strstr(ext, "EGL_ANGLE_experimental_present_path"))
			a[n++] = kPresentPath, a[n++] = kPresentPathFast;
		std::fprintf(stderr, "[gpu] OpenGL ES: ANGLE's window surface, %s\n", n ? "the fast present path" : "the usual present (copy)");
		a[n] = kNone;
		return a;
	}
#endif

	void SetAttributes()
	{
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
		// the window only shows the finished picture (blitted in): no depth, stencil or alpha
		SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
		SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
		SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
		SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
	}

	SDL_GPUTexture* NewTexture(SDL_GPUDevice* dev, const SDL_GPUTextureCreateInfo* info);
	void FreeTexture(SDL_GPUDevice* dev, SDL_GPUTexture* t);
} // namespace

// ---------------------------------------------------------------------------------------------------------------------------
// Device
// ---------------------------------------------------------------------------------------------------------------------------

namespace kamite::gpu::gles
{
	void SetWindow(SDL_Window* window) { g_window = window; }

	SDL_WindowFlags Prepare()
	{
		SetAttributes();
#if defined(_WIN32)
		// ANGLE over the driver's own OpenGL ES when it is there (SDL_OPENGL_ES_DRIVER in the environment overrides it)
		if (!SDL_GetHint(SDL_HINT_OPENGL_ES_DRIVER))
			SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, AnglePresent() ? "1" : "0");
		SDL_EGL_SetAttributeCallbacks(nullptr, AngleSurfaceAttribs, nullptr, nullptr);
#else
		// EGL on X11 too (GLX could make OpenGL ES contexts but not current without a surface: the render thread's)
		SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
#endif
		return SDL_WINDOW_OPENGL;
	}

	bool Active() { return g_device != nullptr; }
	bool HasClipControl() { return g_device && g_device->clip_control; }
	const char* Description() { return g_device ? g_device->description.c_str() : ""; }
	void SetOverlayHook(void (*hook)(int w, int h)) { g_overlay = hook; }
	void Lock()
	{
		GlMutex().lock();
		TakeTurn();
	}
	void Unlock() { GlMutex().unlock(); }
} // namespace kamite::gpu::gles

SDL_GPUDevice* kamite_gl_CreateGPUDevice(SDL_GPUShaderFormat formats, bool debug, const char* name)
{
	if (!name || (std::strcmp(name, kamite::gpu::gles::kDriver) != 0 && std::strcmp(name, "gles") != 0))
		return SDL_CreateGPUDevice(formats, debug, name);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (g_device)
	{
		SDL_SetError("OpenGL ES: a device is open already");
		return nullptr;
	}
	if (!(formats & SDL_GPU_SHADERFORMAT_PRIVATE))
	{
		SDL_SetError("OpenGL ES: the shaders are GLSL ES 3.00 (SDL_GPU_SHADERFORMAT_PRIVATE)");
		return nullptr;
	}
	auto* dev = new SDL_GPUDevice();
	dev->window = g_window;
	if (!dev->window)
	{
		kamite::gpu::gles::Prepare();
		dev->window = SDL_CreateWindow("GHR (OpenGL ES)", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
		dev->own_window = dev->window != nullptr;
	}
	if (!dev->window || !(SDL_GetWindowFlags(dev->window) & SDL_WINDOW_OPENGL))
	{
		SDL_SetError("OpenGL ES: %s", dev->window ? "the window wasn't made for OpenGL" : SDL_GetError());
		delete dev;
		return nullptr;
	}
	dev->aux_window = SDL_CreateWindow("GHR (OpenGL ES, render thread)", 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
	SetAttributes();
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_NO_ERROR, debug || GlDebug() ? 0 : 1);
	SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
	dev->ctx[0].gl = SDL_GL_CreateContext(dev->window);
	if (dev->ctx[0].gl)
	{
		SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
		dev->ctx[1].gl = SDL_GL_CreateContext(dev->window); // shares with ctx[0], current now; ctx[0] made current again below
		SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
	}
	const std::string error = SDL_GetError();
	if (!dev->ctx[0].gl || !dev->ctx[1].gl || !SDL_GL_MakeCurrent(dev->window, dev->ctx[0].gl) || !LoadGl())
	{
		SDL_SetError("OpenGL ES 3.0 context: %s", error.c_str());
		for (Ctx& c : dev->ctx)
			if (c.gl)
				SDL_GL_DestroyContext(c.gl);
		if (dev->aux_window)
			SDL_DestroyWindow(dev->aux_window);
		if (dev->own_window)
			SDL_DestroyWindow(dev->window);
		delete dev;
		return nullptr;
	}
	const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
	if (!version || !std::strstr(version, "OpenGL ES 3"))
	{
		SDL_SetError("OpenGL ES 3.0 is not available (%s)", version ? version : "no version");
		SDL_GL_MakeCurrent(dev->window, nullptr);
		for (Ctx& c : dev->ctx)
			SDL_GL_DestroyContext(c.gl);
		if (dev->aux_window)
			SDL_DestroyWindow(dev->aux_window);
		if (dev->own_window)
			SDL_DestroyWindow(dev->window);
		delete dev;
		return nullptr;
	}
	glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &dev->ubo_align);
	dev->aniso = HasExtension("GL_EXT_texture_filter_anisotropic");
	if (dev->aniso)
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &dev->max_aniso);
	dev->half_float_target = HasExtension("GL_EXT_color_buffer_half_float") || HasExtension("GL_EXT_color_buffer_float");
	if (HasExtension("GL_EXT_clip_control"))
	{
		glClipControlEXT = reinterpret_cast<decltype(glClipControlEXT)>(SDL_GL_GetProcAddress("glClipControlEXT"));
		dev->clip_control = glClipControlEXT != nullptr;
	}
	GLint major = 0, minor = 0;
	glGetIntegerv(GL_MAJOR_VERSION, &major);
	glGetIntegerv(GL_MINOR_VERSION, &minor);
	const char* base_vertex = major > 3 || (major == 3 && minor >= 2)			  ? "glDrawElementsInstancedBaseVertex"
							  : HasExtension("GL_OES_draw_elements_base_vertex") ? "glDrawElementsInstancedBaseVertexOES"
							  : HasExtension("GL_EXT_draw_elements_base_vertex") ? "glDrawElementsInstancedBaseVertexEXT"
																				  : nullptr;
	if (base_vertex)
		dev->draw_base_vertex = reinterpret_cast<decltype(dev->draw_base_vertex)>(SDL_GL_GetProcAddress(base_vertex));
	const char* gpu = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
	dev->description = std::string(version) + "; " + (gpu ? gpu : "?");
	std::fprintf(stderr, "[gpu] OpenGL ES: %s%s%s\n", dev->description.c_str(), dev->draw_base_vertex ? "; base vertex draws" : "",
		dev->clip_control ? "; zero-to-one depth" : "; no EXT_clip_control: depth not exact (z remapped in the vertex shaders)");
	dev->generation = ++g_generations;
	g_device = dev;
	(void)C(dev); // this thread: ctx[0]
	return dev;
}

void kamite_gl_DestroyGPUDevice(SDL_GPUDevice* device)
{
	if (!device || device != g_device)
		return SDL_DestroyGPUDevice(device);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (device->swap)
		FreeTexture(device, device->swap);
	SDL_GL_MakeCurrent(device->window, nullptr);
	for (Ctx& c : device->ctx)
		if (c.gl)
			SDL_GL_DestroyContext(c.gl); // the GL objects go with the share group
	if (device->aux_window)
		SDL_DestroyWindow(device->aux_window);
	if (device->own_window)
		SDL_DestroyWindow(device->window);
	delete device;
	g_device = nullptr;
	t_ctx = nullptr, t_generation = 0;
	g_last_gl = nullptr;
}

const char* kamite_gl_GetGPUDeviceDriver(SDL_GPUDevice* device)
{
	if (device != g_device || !g_device)
		return SDL_GetGPUDeviceDriver(device);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return kamite::gpu::gles::kDriver;
}

SDL_GPUShaderFormat kamite_gl_GetGPUShaderFormats(SDL_GPUDevice* device)
{
	if (device != g_device || !g_device)
		return SDL_GetGPUShaderFormats(device);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return SDL_GPU_SHADERFORMAT_PRIVATE;
}

bool kamite_gl_GPUTextureSupportsFormat(SDL_GPUDevice* device, SDL_GPUTextureFormat format, SDL_GPUTextureType type,
	SDL_GPUTextureUsageFlags usage)
{
	if (device != g_device || !g_device)
		return SDL_GPUTextureSupportsFormat(device, format, type, usage);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	TexFormat f;
	if (!TexFormatOf(format, &f) || type != SDL_GPU_TEXTURETYPE_2D)
		return false;
	if (format == SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT && (usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) && !device->half_float_target)
		return false;
	if ((usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) && !f.depth)
		return false;
	if ((usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) && f.depth)
		return false;
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Shaders and pipelines
// ---------------------------------------------------------------------------------------------------------------------------

SDL_GPUShader* kamite_gl_CreateGPUShader(SDL_GPUDevice* device, const SDL_GPUShaderCreateInfo* info)
{
	if (device != g_device || !g_device)
		return SDL_CreateGPUShader(device, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!info || info->format != SDL_GPU_SHADERFORMAT_PRIVATE)
	{
		SDL_SetError("OpenGL ES shaders must be GLSL ES 3.00 (SDL_GPU_SHADERFORMAT_PRIVATE)");
		return nullptr;
	}
	(void)C(device);
	const bool vertex = info->stage == SDL_GPU_SHADERSTAGE_VERTEX;
	std::string src(reinterpret_cast<const char*>(info->code), info->code_size);
	while (!src.empty() && src.back() == 0)
		src.pop_back();
	if (vertex && !device->clip_control)
	{
		// no zero-to-one depth: SDL_GPU's [0, w] z remapped to GL's [-w, w] at the end of main (SPIRV-Cross's fixup_clipspace)
		const size_t end = src.rfind('}');
		if (end != std::string::npos)
			src.insert(end, "    gl_Position.z = 2.0 * gl_Position.z - gl_Position.w;\n");
	}
	const GLuint sh = glCreateShader(vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
	const GLchar* text = src.c_str();
	const GLint len = GLint(src.size());
	glShaderSource(sh, 1, &text, &len);
	glCompileShader(sh);
	GLint ok = 0;
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		char log[2048] = {};
		glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
		SDL_SetError("GLSL ES %s shader: %s", vertex ? "vertex" : "fragment", log);
		glDeleteShader(sh);
		return nullptr;
	}
	auto* s = new SDL_GPUShader();
	s->shader = sh;
	s->stage = info->stage;
	s->num_uniform_buffers = info->num_uniform_buffers;
	s->num_samplers = info->num_samplers;
	s->blocks = SplitNames(SDL_GetStringProperty(info->props, KAMITE_GL_PROP_SHADER_UNIFORM_BLOCKS, ""));
	s->samplers = SplitNames(SDL_GetStringProperty(info->props, KAMITE_GL_PROP_SHADER_SAMPLERS, ""));
	return s;
}

void kamite_gl_ReleaseGPUShader(SDL_GPUDevice* device, SDL_GPUShader* shader)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUShader(device, shader);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!shader)
		return;
	(void)C(device);
	glDeleteShader(shader->shader); // a linked program keeps it
	delete shader;
}

namespace
{
	GLuint ProgramFor(SDL_GPUDevice* dev, const SDL_GPUShader* vs, const SDL_GPUShader* fs)
	{
		std::lock_guard<std::mutex> lock(dev->m);
		const auto key = std::make_pair(vs->shader, fs->shader);
		if (auto it = dev->programs.find(key); it != dev->programs.end())
			return it->second;
		const GLuint prog = glCreateProgram();
		glAttachShader(prog, vs->shader);
		glAttachShader(prog, fs->shader);
		glLinkProgram(prog);
		GLint ok = 0;
		glGetProgramiv(prog, GL_LINK_STATUS, &ok);
		if (!ok)
		{
			char log[2048] = {};
			glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
			SDL_SetError("GLSL ES link: %s", log);
			glDeleteProgram(prog);
			return 0;
		}
		// uniform blocks to binding points by slot; samplers to texture units by slot
		for (size_t i = 0; i < vs->blocks.size(); ++i)
			if (!vs->blocks[i].empty())
				if (const GLuint idx = glGetUniformBlockIndex(prog, vs->blocks[i].c_str()); idx != GL_INVALID_INDEX)
					glUniformBlockBinding(prog, idx, GLuint(i));
		for (size_t i = 0; i < fs->blocks.size(); ++i)
			if (!fs->blocks[i].empty())
				if (const GLuint idx = glGetUniformBlockIndex(prog, fs->blocks[i].c_str()); idx != GL_INVALID_INDEX)
					glUniformBlockBinding(prog, idx, kFragmentUboBase + GLuint(i));
		glUseProgram(prog);
		for (size_t i = 0; i < fs->samplers.size(); ++i)
			if (!fs->samplers[i].empty())
				if (const GLint loc = glGetUniformLocation(prog, fs->samplers[i].c_str()); loc >= 0)
					glUniform1i(loc, GLint(i));
		glUseProgram(0);
		dev->programs[key] = prog;
		return prog;
	}
} // namespace

SDL_GPUGraphicsPipeline* kamite_gl_CreateGPUGraphicsPipeline(SDL_GPUDevice* device, const SDL_GPUGraphicsPipelineCreateInfo* info)
{
	if (device != g_device || !g_device)
		return SDL_CreateGPUGraphicsPipeline(device, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!info || !info->vertex_shader || !info->fragment_shader)
		return nullptr;
	(void)C(device);
	const GLuint prog = ProgramFor(device, info->vertex_shader, info->fragment_shader);
	if (!prog)
		return nullptr;
	auto* p = new SDL_GPUGraphicsPipeline();
	p->program = prog;
	switch (info->primitive_type)
	{
	case SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP: p->mode = GL_TRIANGLE_STRIP; break;
	case SDL_GPU_PRIMITIVETYPE_LINELIST: p->mode = GL_LINES; break;
	case SDL_GPU_PRIMITIVETYPE_LINESTRIP: p->mode = GL_LINE_STRIP; break;
	case SDL_GPU_PRIMITIVETYPE_POINTLIST: p->mode = GL_POINTS; break;
	default: p->mode = GL_TRIANGLES; break;
	}
	const SDL_GPURasterizerState& rs = info->rasterizer_state;
	if (rs.enable_depth_bias || !rs.enable_depth_clip || rs.fill_mode != SDL_GPU_FILLMODE_FILL)
	{
		SDL_SetError("OpenGL ES: a rasterizer state the renderer doesn't use (depth bias, no depth clip, lines)");
		delete p;
		return nullptr;
	}
	p->cull = rs.cull_mode != SDL_GPU_CULLMODE_NONE;
	p->cull_face = rs.cull_mode == SDL_GPU_CULLMODE_FRONT ? GL_FRONT : GL_BACK;
	p->front_face = rs.front_face == SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE ? GL_CW : GL_CCW; // the shaders flip y: the winding reverses
	const SDL_GPUDepthStencilState& ds = info->depth_stencil_state;
	if (ds.enable_stencil_test)
	{
		SDL_SetError("OpenGL ES: stencil (the renderer uses none)");
		delete p;
		return nullptr;
	}
	p->depth_test = ds.enable_depth_test;
	p->depth_write = ds.enable_depth_test && ds.enable_depth_write;
	p->depth_func = CompareOp(ds.compare_op);
	if (info->target_info.num_color_targets > 0 && info->target_info.color_target_descriptions)
	{
		const SDL_GPUColorTargetBlendState& b = info->target_info.color_target_descriptions[0].blend_state;
		p->blend = b.enable_blend;
		p->src_rgb = BlendFactor(b.src_color_blendfactor);
		p->dst_rgb = BlendFactor(b.dst_color_blendfactor);
		p->src_a = BlendFactor(b.src_alpha_blendfactor);
		p->dst_a = BlendFactor(b.dst_alpha_blendfactor);
		p->eq_rgb = BlendOp(b.color_blend_op);
		p->eq_a = BlendOp(b.alpha_blend_op);
		if (b.enable_color_write_mask)
			for (int i = 0; i < 4; i++)
				p->mask[i] = (b.color_write_mask & (1u << i)) ? GL_TRUE : GL_FALSE; // R G B A: SDL_GPU_COLORCOMPONENT_* bits 0-3
	}
	const SDL_GPUVertexInputState& vi = info->vertex_input_state;
	for (Uint32 i = 0; i < vi.num_vertex_buffers; ++i)
	{
		if (vi.vertex_buffer_descriptions[i].input_rate != SDL_GPU_VERTEXINPUTRATE_VERTEX)
		{
			SDL_SetError("OpenGL ES: per-instance vertex data (the renderer uses none)");
			delete p;
			return nullptr;
		}
		if (vi.vertex_buffer_descriptions[i].slot == 0)
			p->pitch = vi.vertex_buffer_descriptions[i].pitch;
	}
	for (Uint32 i = 0; i < vi.num_vertex_attributes; ++i)
	{
		const SDL_GPUVertexAttribute& a = vi.vertex_attributes[i];
		VertexFormat f;
		if (a.buffer_slot != 0 || !VertexFormatOf(a.format, &f))
		{
			SDL_SetError("OpenGL ES: unsupported vertex attribute %u", a.location);
			delete p;
			return nullptr;
		}
		p->attrs.push_back({a.location, f, a.offset});
	}
	p->vs_ubos = std::min<Uint32>(info->vertex_shader->num_uniform_buffers, kSlots);
	p->fs_ubos = std::min<Uint32>(info->fragment_shader->num_uniform_buffers, kSlots);
	p->fs_samplers = std::min<Uint32>(info->fragment_shader->num_samplers, kSlots);
	if (info->vertex_shader->num_samplers)
	{
		SDL_SetError("OpenGL ES: vertex shader samplers (the renderer uses none)");
		delete p;
		return nullptr;
	}
	return p;
}

void kamite_gl_ReleaseGPUGraphicsPipeline(SDL_GPUDevice* device, SDL_GPUGraphicsPipeline* pipeline)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	delete pipeline; // programs are kept with the device (shared by pipelines)
}

SDL_GPUSampler* kamite_gl_CreateGPUSampler(SDL_GPUDevice* device, const SDL_GPUSamplerCreateInfo* info)
{
	if (device != g_device || !g_device)
		return SDL_CreateGPUSampler(device, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!info)
		return nullptr;
	(void)C(device);
	auto* s = new SDL_GPUSampler();
	GLuint both[2];
	glGenSamplers(2, both);
	s->smp = both[0], s->nearest = both[1];
	for (int k = 0; k < 2; k++)
	{
		const GLuint g = both[k];
		const bool lin_min = k == 0 && info->min_filter == SDL_GPU_FILTER_LINEAR;
		const bool lin_mip = k == 0 && info->mipmap_mode == SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
		const GLenum min = lin_min ? (lin_mip ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST)
								   : (lin_mip ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
		glSamplerParameteri(g, GL_TEXTURE_MIN_FILTER, GLint(min));
		glSamplerParameteri(g, GL_TEXTURE_MAG_FILTER, k == 0 && info->mag_filter == SDL_GPU_FILTER_LINEAR ? GL_LINEAR : GL_NEAREST);
		glSamplerParameteri(g, GL_TEXTURE_WRAP_S, GLint(WrapMode(info->address_mode_u)));
		glSamplerParameteri(g, GL_TEXTURE_WRAP_T, GLint(WrapMode(info->address_mode_v)));
		glSamplerParameteri(g, GL_TEXTURE_WRAP_R, GLint(WrapMode(info->address_mode_w)));
		glSamplerParameterf(g, GL_TEXTURE_MIN_LOD, info->min_lod);
		glSamplerParameterf(g, GL_TEXTURE_MAX_LOD, info->max_lod);
		if (k == 0 && info->enable_anisotropy && device->aniso)
			glSamplerParameterf(g, GL_TEXTURE_MAX_ANISOTROPY_EXT, std::clamp(info->max_anisotropy, 1.0f, device->max_aniso));
	}
	return s;
}

void kamite_gl_ReleaseGPUSampler(SDL_GPUDevice* device, SDL_GPUSampler* sampler)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUSampler(device, sampler);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!sampler)
		return;
	(void)C(device);
	const GLuint both[2] = {sampler->smp, sampler->nearest};
	glDeleteSamplers(2, both);
	delete sampler;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Textures and buffers
// ---------------------------------------------------------------------------------------------------------------------------

namespace
{
	SDL_GPUTexture* NewTexture(SDL_GPUDevice* dev, const SDL_GPUTextureCreateInfo* info)
	{
		TexFormat f;
		if (!info || !TexFormatOf(info->format, &f) || info->width == 0 || info->height == 0 || info->type != SDL_GPU_TEXTURETYPE_2D ||
			info->sample_count != SDL_GPU_SAMPLECOUNT_1 || info->layer_count_or_depth > 1)
		{
			SDL_SetError("OpenGL ES: unsupported texture");
			return nullptr;
		}
		(void)C(dev);
		auto* t = new SDL_GPUTexture();
		t->info = *info;
		t->fmt = f;
		t->serial = ++dev->serials;
		const GLsizei levels = GLsizei(std::max<Uint32>(1, info->num_levels));
		glGenTextures(1, &t->tex);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, t->tex);
		glTexStorage2D(GL_TEXTURE_2D, levels, f.internal, GLsizei(info->width), GLsizei(info->height));
		// the texture's own parameters (draws bind samplers, which replace them): complete for every format
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glBindTexture(GL_TEXTURE_2D, 0);
		return t;
	}

	void FreeTexture(SDL_GPUDevice* dev, SDL_GPUTexture* t)
	{
		for (SDL_GPUTexture* twin : t->twins)
			FreeTexture(dev, twin);
		t->twins.clear();
		Ctx& c = C(dev);
		{
			std::lock_guard<std::mutex> lock(dev->m);
			for (Ctx& o : dev->ctx)
				o.dead.push_back(t->serial);
			PurgeDead(c);
		}
		glDeleteTextures(1, &t->tex);
		delete t;
	}
} // namespace

SDL_GPUTexture* kamite_gl_CreateGPUTexture(SDL_GPUDevice* device, const SDL_GPUTextureCreateInfo* info)
{
	if (device != g_device || !g_device)
		return SDL_CreateGPUTexture(device, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return NewTexture(device, info);
}

void kamite_gl_ReleaseGPUTexture(SDL_GPUDevice* device, SDL_GPUTexture* texture)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUTexture(device, texture);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (texture && texture != device->swap)
		FreeTexture(device, texture);
}

SDL_GPUBuffer* kamite_gl_CreateGPUBuffer(SDL_GPUDevice* device, const SDL_GPUBufferCreateInfo* info)
{
	if (device != g_device || !g_device)
		return SDL_CreateGPUBuffer(device, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!info || info->size == 0)
		return nullptr;
	(void)C(device);
	auto* b = new SDL_GPUBuffer();
	b->target = (info->usage & SDL_GPU_BUFFERUSAGE_INDEX) ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
	b->size = info->size;
	glGenBuffers(1, &b->buf);
	glBindBuffer(b->target, b->buf);
	glBufferData(b->target, GLsizeiptr(info->size), nullptr, GL_DYNAMIC_DRAW);
	glBindBuffer(b->target, 0);
	return b;
}

void kamite_gl_ReleaseGPUBuffer(SDL_GPUDevice* device, SDL_GPUBuffer* buffer)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUBuffer(device, buffer);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!buffer)
		return;
	(void)C(device);
	glDeleteBuffers(1, &buffer->buf);
	delete buffer;
}

SDL_GPUTransferBuffer* kamite_gl_CreateGPUTransferBuffer(SDL_GPUDevice* device, const SDL_GPUTransferBufferCreateInfo* info)
{
	if (device != g_device || !g_device)
		return SDL_CreateGPUTransferBuffer(device, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!info)
		return nullptr;
	auto* t = new SDL_GPUTransferBuffer();
	t->data.resize(info->size);
	return t;
}

void kamite_gl_ReleaseGPUTransferBuffer(SDL_GPUDevice* device, SDL_GPUTransferBuffer* transfer_buffer)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUTransferBuffer(device, transfer_buffer);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	delete transfer_buffer;
}

void* kamite_gl_MapGPUTransferBuffer(SDL_GPUDevice* device, SDL_GPUTransferBuffer* t, bool cycle)
{
	if (device != g_device || !g_device)
		return SDL_MapGPUTransferBuffer(device, t, cycle);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return t ? t->data.data() : nullptr; // copies run at once: a download is there when its pass ends
}

void kamite_gl_UnmapGPUTransferBuffer(SDL_GPUDevice* device, SDL_GPUTransferBuffer* transfer_buffer)
{
	if (device != g_device || !g_device)
		return SDL_UnmapGPUTransferBuffer(device, transfer_buffer);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
}

// ---------------------------------------------------------------------------------------------------------------------------
// Command buffers, fences
// ---------------------------------------------------------------------------------------------------------------------------

SDL_GPUCommandBuffer* kamite_gl_AcquireGPUCommandBuffer(SDL_GPUDevice* device)
{
	if (device != g_device || !g_device)
		return SDL_AcquireGPUCommandBuffer(device);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	Ctx& c = C(device);
	{
		// the other context's work submitted so far comes first (one queue): a GPU-side wait
		std::lock_guard<std::mutex> lock(device->m);
		Ctx& o = device->ctx[&c == &device->ctx[0] ? 1 : 0];
		if (o.submitted && o.submits != c.waited_other)
		{
			glWaitSync(o.submitted, 0, GL_TIMEOUT_IGNORED);
			c.waited_other = o.submits;
		}
	}
	auto* cmd = new SDL_GPUCommandBuffer();
	cmd->dev = device;
	cmd->pass.cmd = cmd;
	cmd->copy.cmd = cmd;
	return cmd;
}

namespace
{
	// the swapchain picture into the window (flipped: GL's window is bottom row first), the overlays, the swap
	void Present(SDL_GPUDevice* dev, Ctx& c)
	{
		SDL_GPUTexture* t = dev->swap;
		if (!t)
			return;
		const GLint w = GLint(t->info.width), h = GLint(t->info.height);
		ScratchAttach(GL_READ_FRAMEBUFFER, c.scratch_read, t, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
		glBlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		Attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (g_overlay)
		{
			g_overlay(w, h);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
			RestoreDefaults();
		}
		SDL_GL_SwapWindow(dev->window);
	}

	GLsync Submit(SDL_GPUCommandBuffer* cmd)
	{
		SDL_GPUDevice* dev = cmd->dev;
		Ctx& c = C(dev);
		if (cmd->pass.open)
			RunPass(&cmd->pass);
		if (cmd->presents)
			Present(dev, c);
		const GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		{
			std::lock_guard<std::mutex> lock(dev->m);
			if (c.submitted)
				glDeleteSync(c.submitted);
			c.submitted = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
			++c.submits;
		}
		glFlush();
		delete cmd;
		return s;
	}
} // namespace

bool kamite_gl_SubmitGPUCommandBuffer(SDL_GPUCommandBuffer* cmd)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_SubmitGPUCommandBuffer(cmd);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	glDeleteSync(Submit(cmd));
	return true;
}

SDL_GPUFence* kamite_gl_SubmitGPUCommandBufferAndAcquireFence(SDL_GPUCommandBuffer* cmd)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	auto* f = new SDL_GPUFence();
	f->sync = Submit(cmd);
	return f;
}

bool kamite_gl_CancelGPUCommandBuffer(SDL_GPUCommandBuffer* cmd)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_CancelGPUCommandBuffer(cmd);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	delete cmd; // copy passes already ran (as on SDL_GPU, a cancel after one is the caller's mistake); a recorded pass is dropped
	return true;
}

bool kamite_gl_QueryGPUFence(SDL_GPUDevice* device, SDL_GPUFence* fence)
{
	if (device != g_device || !g_device)
		return SDL_QueryGPUFence(device, fence);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!fence || !fence->sync)
		return true;
	(void)C(device);
	const GLenum r = glClientWaitSync(fence->sync, 0, 0);
	return r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
}

bool kamite_gl_WaitForGPUFences(SDL_GPUDevice* device, bool wait_all, SDL_GPUFence* const* fences, Uint32 num_fences)
{
	if (device != g_device || !g_device)
		return SDL_WaitForGPUFences(device, wait_all, fences, num_fences);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	(void)C(device);
	for (Uint32 i = 0; i < num_fences; i++)
	{
		if (!fences[i] || !fences[i]->sync)
			continue;
		for (;;)
		{
			const GLenum r = glClientWaitSync(fences[i]->sync, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
			if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED)
				break;
			if (r == GL_WAIT_FAILED)
				return SDL_SetError("OpenGL ES: a fence wait failed");
		}
		if (!wait_all)
			return true;
	}
	return true;
}

void kamite_gl_ReleaseGPUFence(SDL_GPUDevice* device, SDL_GPUFence* fence)
{
	if (device != g_device || !g_device)
		return SDL_ReleaseGPUFence(device, fence);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!fence)
		return;
	(void)C(device);
	if (fence->sync)
		glDeleteSync(fence->sync);
	delete fence;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Copies (run at once)
// ---------------------------------------------------------------------------------------------------------------------------

SDL_GPUCopyPass* kamite_gl_BeginGPUCopyPass(SDL_GPUCommandBuffer* cmd)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_BeginGPUCopyPass(cmd);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return &cmd->copy;
}

void kamite_gl_EndGPUCopyPass(SDL_GPUCopyPass* copy_pass)
{
	if (!g_device || !copy_pass || copy_pass->cmd->dev != g_device)
		return SDL_EndGPUCopyPass(copy_pass);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
}

void kamite_gl_UploadToGPUBuffer(SDL_GPUCopyPass* copy, const SDL_GPUTransferBufferLocation* src, const SDL_GPUBufferRegion* dst, bool cycle)
{
	if (!g_device || !copy || copy->cmd->dev != g_device)
		return SDL_UploadToGPUBuffer(copy, src, dst, cycle);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!src || !dst || !src->transfer_buffer || !dst->buffer)
		return;
	SDL_GPUBuffer* b = dst->buffer;
	if (size_t(src->offset) + dst->size > src->transfer_buffer->data.size() || dst->offset + dst->size > b->size)
		return;
	(void)C(copy->cmd->dev);
	glBindBuffer(b->target, b->buf);
	const Uint8* data = src->transfer_buffer->data.data() + src->offset;
	if (dst->offset == 0 && dst->size == b->size) // the whole buffer: new storage, no wait on the draws that used the old
		glBufferData(b->target, GLsizeiptr(b->size), data, GL_DYNAMIC_DRAW);
	else
		glBufferSubData(b->target, GLintptr(dst->offset), GLsizeiptr(dst->size), data);
	glBindBuffer(b->target, 0);
}

void kamite_gl_UploadToGPUTexture(SDL_GPUCopyPass* copy, const SDL_GPUTextureTransferInfo* src, const SDL_GPUTextureRegion* dst, bool cycle)
{
	if (!g_device || !copy || copy->cmd->dev != g_device)
		return SDL_UploadToGPUTexture(copy, src, dst, cycle);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!src || !dst || !src->transfer_buffer || !dst->texture || dst->texture->fmt.depth)
		return;
	SDL_GPUTexture* t = dst->texture;
	const Uint32 row = src->pixels_per_row ? src->pixels_per_row : dst->w;
	if (dst->h && size_t(src->offset) + (size_t(row) * (dst->h - 1) + dst->w) * t->fmt.bytes > src->transfer_buffer->data.size())
		return;
	(void)C(copy->cmd->dev);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, t->tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	if (row != dst->w)
		glPixelStorei(GL_UNPACK_ROW_LENGTH, GLint(row));
	glTexSubImage2D(GL_TEXTURE_2D, GLint(dst->mip_level), GLint(dst->x), GLint(dst->y), GLsizei(dst->w), GLsizei(dst->h), t->fmt.format,
		t->fmt.type, src->transfer_buffer->data.data() + src->offset);
	if (row != dst->w)
		glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glBindTexture(GL_TEXTURE_2D, 0);
}

void kamite_gl_DownloadFromGPUTexture(SDL_GPUCopyPass* copy, const SDL_GPUTextureRegion* src, const SDL_GPUTextureTransferInfo* dst)
{
	if (!g_device || !copy || copy->cmd->dev != g_device)
		return SDL_DownloadFromGPUTexture(copy, src, dst);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!src || !dst || !src->texture || !dst->transfer_buffer)
		return;
	SDL_GPUTexture* t = src->texture;
	if (t->fmt.depth || t->info.format == SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT)
	{
		std::fprintf(stderr, "[gpu] OpenGL ES: a download from a format it can't read (%d)\n", static_cast<int>(t->info.format));
		return;
	}
	const Uint32 row = dst->pixels_per_row ? dst->pixels_per_row : src->w;
	const size_t bytes = (size_t(row) * (src->h ? src->h - 1 : 0) + src->w) * t->fmt.bytes;
	if (size_t(dst->offset) + bytes > dst->transfer_buffer->data.size())
		return;
	SDL_GPUDevice* dev = copy->cmd->dev;
	Ctx& c = C(dev);
	ScratchAttach(GL_FRAMEBUFFER, c.scratch_read, t, src->mip_level);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	Uint8* out = dst->transfer_buffer->data.data() + dst->offset;
	if (t->fmt.integer)
	{
		// ES 3.0 reads an integer target as RGBA_INTEGER (its one guaranteed pair): the red channel kept
		std::vector<GLuint> rgba(size_t(src->w) * src->h * 4);
		glReadPixels(GLint(src->x), GLint(src->y), GLsizei(src->w), GLsizei(src->h), GL_RGBA_INTEGER, GL_UNSIGNED_INT, rgba.data());
		for (Uint32 y = 0; y < src->h; y++)
			for (Uint32 x = 0; x < src->w; x++)
				std::memcpy(out + (size_t(y) * row + x) * 4, &rgba[(size_t(y) * src->w + x) * 4], 4);
	}
	else
	{
		if (row != src->w)
			glPixelStorei(GL_PACK_ROW_LENGTH, GLint(row));
		glReadPixels(GLint(src->x), GLint(src->y), GLsizei(src->w), GLsizei(src->h), GL_RGBA, GL_UNSIGNED_BYTE, out);
		if (row != src->w)
			glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	}
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	Attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	CheckGl("a download");
}

void kamite_gl_CopyGPUTextureToTexture(SDL_GPUCopyPass* copy, const SDL_GPUTextureLocation* src, const SDL_GPUTextureLocation* dst, Uint32 w,
	Uint32 h, Uint32 d, bool cycle)
{
	if (!g_device || !copy || copy->cmd->dev != g_device)
		return SDL_CopyGPUTextureToTexture(copy, src, dst, w, h, d, cycle);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!src || !dst || !src->texture || !dst->texture || src->texture->fmt.depth || dst->texture->fmt.depth)
		return;
	Ctx& c = C(copy->cmd->dev);
	ScratchAttach(GL_READ_FRAMEBUFFER, c.scratch_read, src->texture, src->mip_level);
	ScratchAttach(GL_DRAW_FRAMEBUFFER, c.scratch_draw, dst->texture, dst->mip_level);
	glDisable(GL_SCISSOR_TEST);
	glBlitFramebuffer(GLint(src->x), GLint(src->y), GLint(src->x + w), GLint(src->y + h), GLint(dst->x), GLint(dst->y), GLint(dst->x + w),
		GLint(dst->y + h), GL_COLOR_BUFFER_BIT, GL_NEAREST);
	Attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
	Attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void kamite_gl_BlitGPUTexture(SDL_GPUCommandBuffer* cmd, const SDL_GPUBlitInfo* info)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_BlitGPUTexture(cmd, info);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!info || !info->source.texture || !info->destination.texture)
		return;
	const SDL_GPUBlitRegion &src = info->source, &dst = info->destination;
	if (info->flip_mode != SDL_FLIP_NONE)
		std::fprintf(stderr, "[gpu] OpenGL ES: a flipped blit drawn unflipped (the renderer uses none)\n");
	Ctx& c = C(cmd->dev);
	ScratchAttach(GL_READ_FRAMEBUFFER, c.scratch_read, src.texture, src.mip_level);
	ScratchAttach(GL_DRAW_FRAMEBUFFER, c.scratch_draw, dst.texture, dst.mip_level);
	glDisable(GL_SCISSOR_TEST);
	if (info->load_op == SDL_GPU_LOADOP_CLEAR) // the whole destination first, as SDL_GPU's blit render pass clears it
		ClearColor(dst.texture, info->clear_color);
	glBlitFramebuffer(GLint(src.x), GLint(src.y), GLint(src.x + src.w), GLint(src.y + src.h), GLint(dst.x), GLint(dst.y), GLint(dst.x + dst.w),
		GLint(dst.y + dst.h), GL_COLOR_BUFFER_BIT, info->filter == SDL_GPU_FILTER_LINEAR ? GL_LINEAR : GL_NEAREST);
	Attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
	Attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, nullptr, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// ---------------------------------------------------------------------------------------------------------------------------
// Render passes (recorded; run at the end)
// ---------------------------------------------------------------------------------------------------------------------------

SDL_GPURenderPass* kamite_gl_BeginGPURenderPass(SDL_GPUCommandBuffer* cmd, const SDL_GPUColorTargetInfo* colors, Uint32 num_colors,
	const SDL_GPUDepthStencilTargetInfo* depth)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_BeginGPURenderPass(cmd, colors, num_colors, depth);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	SDL_GPURenderPass& p = cmd->pass;
	p.open = true;
	p.has_color = num_colors > 0 && colors && colors[0].texture;
	if (p.has_color)
		p.color = colors[0];
	p.has_depth = depth && depth->texture;
	if (p.has_depth)
		p.depth = *depth;
	p.pipe = nullptr;
	p.vb = p.ib = 0;
	p.vb_offset = p.ib_offset = 0;
	for (int i = 0; i < kSlots; ++i)
		p.tex[i] = p.smp[i] = 0;
	p.draws.clear();
	p.vp[2] = 0, p.sc[2] = -1; // a pass starts with the whole target
	p.vp_depth[0] = 0.0f, p.vp_depth[1] = 1.0f;
	cmd->arena.clear();
	for (auto& stage : cmd->uniforms)
		for (auto& u : stage)
			u.in_arena = false;
	return &p;
}

void kamite_gl_EndGPURenderPass(SDL_GPURenderPass* pass)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_EndGPURenderPass(pass);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!pass->open)
		return;
	RunPass(pass);
	pass->open = false;
	pass->draws.clear();
}

void kamite_gl_BindGPUGraphicsPipeline(SDL_GPURenderPass* pass, SDL_GPUGraphicsPipeline* pipeline)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_BindGPUGraphicsPipeline(pass, pipeline);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	pass->pipe = pipeline;
}

void kamite_gl_BindGPUVertexBuffers(SDL_GPURenderPass* pass, Uint32 first_slot, const SDL_GPUBufferBinding* b, Uint32 n)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_BindGPUVertexBuffers(pass, first_slot, b, n);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!b || n == 0 || first_slot != 0) // one vertex buffer (slot 0)
		return;
	pass->vb = b[0].buffer ? b[0].buffer->buf : 0;
	pass->vb_offset = b[0].offset;
}

void kamite_gl_BindGPUIndexBuffer(SDL_GPURenderPass* pass, const SDL_GPUBufferBinding* b, SDL_GPUIndexElementSize size)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_BindGPUIndexBuffer(pass, b, size);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!b)
		return;
	pass->ib = b->buffer ? b->buffer->buf : 0;
	pass->ib_offset = b->offset;
	pass->ib_type = size == SDL_GPU_INDEXELEMENTSIZE_32BIT ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
}

void kamite_gl_BindGPUFragmentSamplers(SDL_GPURenderPass* pass, Uint32 first_slot, const SDL_GPUTextureSamplerBinding* b, Uint32 n)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_BindGPUFragmentSamplers(pass, first_slot, b, n);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!b)
		return;
	SDL_GPUDevice* dev = pass->cmd->dev;
	for (Uint32 i = 0; i < n && first_slot + i < kSlots; ++i)
	{
		const Uint32 k = first_slot + i;
		SDL_GPUTexture* t = b[i].texture;
		pass->tex[k] = t ? t->tex : 0;
		pass->smp[k] = b[i].sampler ? (t && !t->fmt.filterable ? b[i].sampler->nearest : b[i].sampler->smp) : 0;
	}
	(void)dev;
}

void kamite_gl_PushGPUVertexUniformData(SDL_GPUCommandBuffer* cmd, Uint32 slot, const void* data, Uint32 length)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_PushGPUVertexUniformData(cmd, slot, data, length);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	PushUniform(cmd, 0, slot, data, length);
}

void kamite_gl_PushGPUFragmentUniformData(SDL_GPUCommandBuffer* cmd, Uint32 slot, const void* data, Uint32 length)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_PushGPUFragmentUniformData(cmd, slot, data, length);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	PushUniform(cmd, 1, slot, data, length);
}

void kamite_gl_SetGPUViewport(SDL_GPURenderPass* pass, const SDL_GPUViewport* v)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_SetGPUViewport(pass, v);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!pass->open || !v)
		return;
	pass->vp[0] = GLint(std::lround(v->x)), pass->vp[1] = GLint(std::lround(v->y));
	pass->vp[2] = std::max(1, GLint(std::lround(v->w))), pass->vp[3] = std::max(1, GLint(std::lround(v->h)));
	pass->vp_depth[0] = v->min_depth, pass->vp_depth[1] = v->max_depth;
}

void kamite_gl_SetGPUScissor(SDL_GPURenderPass* pass, const SDL_Rect* r)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_SetGPUScissor(pass, r);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!pass->open || !r)
		return;
	pass->sc[0] = r->x, pass->sc[1] = r->y, pass->sc[2] = std::max(0, r->w), pass->sc[3] = std::max(0, r->h);
}

void kamite_gl_SetGPUBlendConstants(SDL_GPURenderPass* pass, SDL_FColor c)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_SetGPUBlendConstants(pass, c);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	pass->blend_const[0] = c.r, pass->blend_const[1] = c.g, pass->blend_const[2] = c.b, pass->blend_const[3] = c.a;
}

namespace
{
	DrawRec Record(SDL_GPURenderPass* pass)
	{
		SDL_GPUCommandBuffer* cmd = pass->cmd;
		DrawRec d{};
		d.pipe = pass->pipe;
		d.vb = pass->vb;
		d.vb_offset = pass->vb_offset;
		d.ib = pass->ib;
		d.ib_offset = pass->ib_offset;
		d.ib_type = pass->ib_type;
		for (int i = 0; i < kSlots; ++i)
			d.tex[i] = pass->tex[i], d.smp[i] = pass->smp[i];
		for (int st = 0; st < 2; ++st)
		{
			const Uint32 n = st == 0 ? pass->pipe->vs_ubos : pass->pipe->fs_ubos;
			for (Uint32 k = 0; k < n; ++k)
			{
				d.ubo_offset[st][k] = ArenaPlace(cmd, st, k);
				d.ubo_size[st][k] = Uint32(std::max<size_t>(16, (cmd->uniforms[st][k].data.size() + 15) / 16 * 16));
			}
		}
		for (int i = 0; i < 4; ++i)
			d.vp[i] = pass->vp[i], d.sc[i] = pass->sc[i], d.blend_const[i] = pass->blend_const[i];
		d.vp_depth[0] = pass->vp_depth[0], d.vp_depth[1] = pass->vp_depth[1];
		return d;
	}
} // namespace

void kamite_gl_DrawGPUIndexedPrimitives(SDL_GPURenderPass* pass, Uint32 num_indices, Uint32 num_instances, Uint32 first_index,
	Sint32 vertex_offset, Uint32 first_instance)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_DrawGPUIndexedPrimitives(pass, num_indices, num_instances, first_index, vertex_offset, first_instance);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!pass->open || !pass->pipe || (!pass->vb && !pass->pipe->attrs.empty()) || !pass->ib || num_indices == 0)
		return;
	DrawRec d = Record(pass);
	d.indexed = true;
	d.count = num_indices;
	d.first = first_index;
	d.instances = num_instances;
	d.base_vertex = vertex_offset;
	pass->draws.push_back(d);
}

void kamite_gl_DrawGPUPrimitives(SDL_GPURenderPass* pass, Uint32 num_vertices, Uint32 num_instances, Uint32 first_vertex, Uint32 first_instance)
{
	if (!g_device || !pass || pass->cmd->dev != g_device)
		return SDL_DrawGPUPrimitives(pass, num_vertices, num_instances, first_vertex, first_instance);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (!pass->open || !pass->pipe || (!pass->vb && !pass->pipe->attrs.empty()) || num_vertices == 0)
		return;
	DrawRec d = Record(pass);
	d.indexed = false;
	d.count = num_vertices;
	d.first = first_vertex;
	d.instances = num_instances;
	pass->draws.push_back(d);
}

// ---------------------------------------------------------------------------------------------------------------------------
// The swapchain: an offscreen picture of the window's size, presented by the submit of the command buffer that acquired it
// ---------------------------------------------------------------------------------------------------------------------------

bool kamite_gl_ClaimWindowForGPUDevice(SDL_GPUDevice* device, SDL_Window* window)
{
	if (device != g_device || !g_device)
		return SDL_ClaimWindowForGPUDevice(device, window);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (window != device->window)
		return SDL_SetError("OpenGL ES: the device draws for another window");
	device->claimed = true;
	return true;
}

bool kamite_gl_WindowSupportsGPUPresentMode(SDL_GPUDevice* device, SDL_Window* window, SDL_GPUPresentMode mode)
{
	if (device != g_device || !g_device)
		return SDL_WindowSupportsGPUPresentMode(device, window, mode);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return mode == SDL_GPU_PRESENTMODE_VSYNC || mode == SDL_GPU_PRESENTMODE_IMMEDIATE; // swap interval 1 / 0; no mailbox in GL
}

bool kamite_gl_SetGPUSwapchainParameters(SDL_GPUDevice* device, SDL_Window* window, SDL_GPUSwapchainComposition composition,
	SDL_GPUPresentMode mode)
{
	if (device != g_device || !g_device)
		return SDL_SetGPUSwapchainParameters(device, window, composition, mode);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	if (composition != SDL_GPU_SWAPCHAINCOMPOSITION_SDR || mode == SDL_GPU_PRESENTMODE_MAILBOX)
		return SDL_SetError("OpenGL ES: SDR, vsync or immediate only");
	(void)C(device); // the presenting thread's context
	device->interval = mode == SDL_GPU_PRESENTMODE_IMMEDIATE ? 0 : 1;
	return SDL_GL_SetSwapInterval(device->interval);
}

SDL_GPUTextureFormat kamite_gl_GetGPUSwapchainTextureFormat(SDL_GPUDevice* device, SDL_Window* window)
{
	if (device != g_device || !g_device)
		return SDL_GetGPUSwapchainTextureFormat(device, window);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
}

bool kamite_gl_WaitAndAcquireGPUSwapchainTexture(SDL_GPUCommandBuffer* cmd, SDL_Window* window, SDL_GPUTexture** tex, Uint32* w, Uint32* h)
{
	if (!g_device || !cmd || cmd->dev != g_device)
		return SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, tex, w, h);
	const GlLockHere gl_lock; // one thread in GL at a time (gpu_gles.h Lock)
	SDL_GPUDevice* dev = cmd->dev;
	*tex = nullptr;
	int pw = 0, ph = 0;
	if (!dev->claimed || !SDL_GetWindowSizeInPixels(window, &pw, &ph) || pw <= 0 || ph <= 0 ||
		(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED))
		return dev->claimed; // minimised: none, as SDL_GPU
	if (!dev->swap || dev->swap->info.width != Uint32(pw) || dev->swap->info.height != Uint32(ph))
	{
		if (dev->swap)
			FreeTexture(dev, dev->swap);
		SDL_GPUTextureCreateInfo ci = {};
		ci.type = SDL_GPU_TEXTURETYPE_2D;
		ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
		ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
		ci.width = Uint32(pw), ci.height = Uint32(ph), ci.layer_count_or_depth = 1, ci.num_levels = 1;
		dev->swap = NewTexture(dev, &ci);
		if (!dev->swap)
			return false;
	}
	cmd->presents = true;
	*tex = dev->swap;
	if (w)
		*w = Uint32(pw);
	if (h)
		*h = Uint32(ph);
	return true;
}

#endif // KAMITE_GLES
