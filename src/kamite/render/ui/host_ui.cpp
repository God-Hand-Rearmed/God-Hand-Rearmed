// The new renderer's ImGui on SDL_GPU (host_ui.h; the swap's step 4 D2). Without Dear ImGui in the build
// (KAMITE_HAS_HOST_UI unset: src/CMakeLists.txt) the picture is shown without overlays.
#include "kamite/render/ui/host_ui.h"

#if defined(KAMITE_HAS_HOST_UI)

#include "kamite/render/textures/replacements.h"
#include "kamite/render/ui/overlay_ui.h"
#include "ps2_host.h"

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlgpu3.h"
#if KAMITE_GLES
#include "imgui_impl_opengl3.h"
#include "kamite/render/gpu/gpu_gles.h"
#include "kamite/render/ui/imgui_gl.h"
#endif

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace kamite::host_ui
{
	namespace
	{
		ImGuiContext* g_ctx = nullptr;
		std::atomic<bool> g_open{false}; // the host thread writes, the game layer's calls read
		bool g_gl = false; // the swap's step 5: the device is OpenGL ES's, the overlays drawn by ImGui's OpenGL ES 3 backend
		bool g_failed = false;
		std::atomic<bool> g_raw{false}; // the host UI (F12) open: the window's events go to ImGui (main thread writes, events read)
		std::chrono::steady_clock::time_point g_last;
		std::atomic<float> g_sceneX{2048.0f - 320.0f}, g_sceneY{2048.0f - 224.0f}; // before the first scene draw
		float g_rect[4] = {};
		bool g_rectSet = false;
		uint64_t g_frames = 0;

		// The screen's PNGs: the replacement loader's decode
		bool LoadPng(const char* path, std::vector<uint8_t>& rgba, int& width, int& height)
		{
			std::ifstream file(std::filesystem::path(reinterpret_cast<const char8_t*>(path)), std::ios::binary); // UTF-8 paths
			if (!file)
				return false;
			const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
			kamite::tex::replace::Image image;
			if (!kamite::tex::replace::LoadBytes(path, bytes, false, kamite::tex::replace::Caps{}, image) ||
				image.format != kamite::tex::replace::Format::RGBA8 || image.width == 0 || image.height == 0 || image.pitch < image.width * 4u ||
				image.data.size() < static_cast<size_t>(image.pitch) * image.height)
				return false;
			width = static_cast<int>(image.width), height = static_cast<int>(image.height);
			rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
			for (int y = 0; y < height; ++y)
				std::memcpy(&rgba[static_cast<size_t>(y) * static_cast<size_t>(width) * 4u], image.data.data() + static_cast<size_t>(y) * image.pitch,
					static_cast<size_t>(width) * 4u);
			return true;
		}

		void OnEvent(const void* e)
		{
			if (g_open && g_raw.load(std::memory_order_relaxed))
				ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(e));
		}

		// The runtime's side (ps2x::host::SetOsd, SetMenu, SetMenuInput)
		void Osd(const char* top, uint32_t rgba, float alpha, const char* bottom) { overlay_ui::SetOsd(top, rgba, alpha, bottom); }
		void Menu(void* draw, void* user) { overlay_ui::SetMenu(reinterpret_cast<Ps2xMenuFn>(draw), user); }
		void MenuInput(const void* input) { overlay_ui::MenuInput(static_cast<const Ps2xMenuInput*>(input)); }
		constexpr ps2x::host::Overlays kOverlays = {Osd, Menu, MenuInput};

#if KAMITE_GLES
		// OpenGL ES: the present's last step (gpu_gles.cpp Present, the host thread, the window's own frame buffer bound): the
		// frame's draw data, built by Frame below
		void GlOverlay(int, int)
		{
			if (!g_open || !g_gl)
				return;
			ImGui::SetCurrentContext(g_ctx);
			if (ImDrawData* dd = ImGui::GetDrawData())
				ImGui_ImplOpenGL3_RenderDrawData(dd);
		}
#endif
	} // namespace

	bool Open(SDL_GPUDevice* dev, SDL_Window* win)
	{
		if (g_open || g_failed)
			return g_open;
		IMGUI_CHECKVERSION();
		g_ctx = ImGui::CreateContext();
		ImGui::SetCurrentContext(g_ctx);
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
		overlay_ui::ApplyStyle();
		io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
		// the OSD font: Roboto in resources/fonts (beside GHR), else ImGui's own
		const char* base = SDL_GetBasePath();
		const std::string roboto = std::string(base ? base : "") + "resources/fonts/Roboto-Regular.ttf";
		ImFontConfig config;
		config.Flags |= ImFontFlags_NoLoadError;
		ImFont* osd = io.Fonts->AddFontFromFileTTF(roboto.c_str(), 20.0f, &config);
		overlay_ui::SetOsdFont(osd ? osd : io.Fonts->AddFontDefault());
		overlay_ui::SetImageLoader(&LoadPng);
#if KAMITE_GLES
		if (kamite::gpu::gles::Active())
		{
			// the swap's step 5: the window's OpenGL ES context is current on this thread (the device's claim); ImGui's GL calls
			// taken from it (imgui_gl.cpp), its shaders GLSL ES 3.00, drawn at the present (gles::SetOverlayHook)
			g_gl = true;
			ImGui_ImplSDL3_InitForOpenGL(win, SDL_GL_GetCurrentContext());
			kamite::gpu::gles::Lock(); // GL calls outside the device's functions (gpu_gles.h)
			const bool glOk = kamite::imgui_gl::Load() && ImGui_ImplOpenGL3_Init("#version 300 es") && ImGui_ImplOpenGL3_CreateDeviceObjects();
			kamite::gpu::gles::Unlock();
			if (!glOk)
			{
				std::fprintf(stderr, "[ui] the overlays' ImGui could not start on OpenGL ES: no overlays\n");
				ImGui_ImplSDL3_Shutdown();
				ImGui::DestroyContext(g_ctx);
				g_ctx = nullptr;
				g_failed = true;
				return false;
			}
			kamite::gpu::gles::SetOverlayHook(&GlOverlay);
			ps2x::host::SetUiEvents(&OnEvent);
			g_last = std::chrono::steady_clock::now();
			g_open = true;
			ps2x::host::SetOverlays(&kOverlays);
			std::fprintf(stderr, "[ui] the overlays' ImGui %s on OpenGL ES (font %s)\n", ImGui::GetVersion(), osd ? "Roboto" : "ImGui's own");
			return true;
		}
#endif
		ImGui_ImplSDL3_InitForSDLGPU(win); // its events only (F12): NewFrame's display size, time and input are ours
		ImGui_ImplSDLGPU3_InitInfo info = {};
		info.Device = dev;
		info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(dev, win);
		info.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
		if (!ImGui_ImplSDLGPU3_Init(&info))
		{
			std::fprintf(stderr, "[ui] the overlays' ImGui could not start on SDL_GPU: no overlays\n");
			ImGui_ImplSDL3_Shutdown();
			ImGui::DestroyContext(g_ctx);
			g_ctx = nullptr;
			g_failed = true;
			return false;
		}
		ImGui_ImplSDLGPU3_CreateDeviceObjects(); // its pipeline now, beside SDL's blit pipelines (none while playing)
		ps2x::host::SetUiEvents(&OnEvent);
		g_last = std::chrono::steady_clock::now();
		g_open = true;
		ps2x::host::SetOverlays(&kOverlays);
		std::fprintf(stderr, "[ui] the overlays' ImGui %s on SDL_GPU (font %s)\n", ImGui::GetVersion(), osd ? "Roboto" : "ImGui's own");
		return true;
	}

	void Tick()
	{
		const ps2x::host::UiFn ui = ps2x::host::Ui();
		g_raw.store(g_open && ui && ui(false), std::memory_order_relaxed);
	}

	void Frame(SDL_GPUCommandBuffer* cb, SDL_GPUTexture* swapchain, uint32_t width, uint32_t height, const float rect[4], float native_w,
		float native_h, uint32_t lines)
	{
		if (!g_open)
			return;
		ImGui::SetCurrentContext(g_ctx);
		ImGuiIO& io = ImGui::GetIO();
		const auto now = std::chrono::steady_clock::now();
		io.DeltaTime = std::clamp(std::chrono::duration<float>(now - g_last).count(), 1.0e-4f, 0.25f);
		g_last = now;
		io.DisplaySize = ImVec2(static_cast<float>(std::max(1u, width)), static_cast<float>(std::max(1u, height)));
		if (rect[2] > rect[0] && rect[3] > rect[1])
		{
			std::memcpy(g_rect, rect, sizeof(g_rect));
			g_rectSet = true;
			overlay_ui::SetPresentRect(rect[0], rect[1], rect[2], rect[3], native_w, native_h);
		}
		overlay_ui::SetSceneOffset(g_sceneX.load(std::memory_order_relaxed), g_sceneY.load(std::memory_order_relaxed));
		overlay_ui::SetOverlayPicture(lines);
		const ps2x::host::UiFn ui = ps2x::host::Ui();
		const bool raw = g_raw.load(std::memory_order_relaxed);
		if (!raw)
			overlay_ui::ApplyInput(); // the menu's input (ps2_game_menu.cpp)
#if KAMITE_GLES
		if (g_gl)
		{
			kamite::gpu::gles::Lock();
			ImGui_ImplOpenGL3_NewFrame();
			kamite::gpu::gles::Unlock();
		}
#endif
		ImGui::NewFrame();
		overlay_ui::Render();
		if (ui)
			ui(true);
		ImGui::Render();
		ImDrawData* dd = ImGui::GetDrawData();
		++g_frames;
		if (g_gl)
			return; // OpenGL ES: drawn at the present (GlOverlay)
		if (!dd || (dd->CmdListsCount == 0 && (!dd->Textures || dd->Textures->empty())))
			return;
		ImGui_ImplSDLGPU3_PrepareDrawData(dd, cb); // the vertices and the font atlas's updates (copy passes)
		SDL_GPUColorTargetInfo ct = {};
		ct.texture = swapchain;
		ct.load_op = SDL_GPU_LOADOP_LOAD;
		ct.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPURenderPass* rp = SDL_BeginGPURenderPass(cb, &ct, 1, nullptr);
		if (!rp)
			return;
		ImGui_ImplSDLGPU3_RenderDrawData(dd, cb, rp);
		SDL_EndGPURenderPass(rp);
	}

	void NoteSceneOffset(float ox, float oy)
	{
		g_sceneX.store(ox, std::memory_order_relaxed);
		g_sceneY.store(oy, std::memory_order_relaxed);
	}

	bool SetLines(const float* lines, const uint32_t* colors, uint32_t count)
	{
		if (g_open)
			overlay_ui::SetOverlay(lines, colors, count);
		return g_open;
	}
	bool SetLabels(const float* xy, const uint32_t* colors, const char* texts, uint32_t count)
	{
		if (g_open)
			overlay_ui::SetOverlayText(xy, colors, texts, count);
		return g_open;
	}
	uint32_t LinesForPicture() { return g_open ? overlay_ui::OverlayForPicture() : 0u; }
	bool SetScreen(const void* items, uint32_t count, const char* strings, uint32_t bytes)
	{
		if (g_open)
			overlay_ui::SetScreen(static_cast<const Ps2xScreenItem*>(items), count, strings, bytes);
		return g_open;
	}
	bool PictureRect(float* out) { return g_open && overlay_ui::PresentRect(out); }
	bool ScreenItemRect(uint32_t index, float* out) { return g_open && overlay_ui::ScreenItemRect(index, out); }
	bool SetCaptionDraw(CaptionDraw draw)
	{
		overlay_ui::SetCaptionDraw(draw); // kept until the overlays open
		return true;
	}
} // namespace kamite::host_ui
#else
namespace kamite::host_ui
{
	bool Open(SDL_GPUDevice*, SDL_Window*) { return false; }
	void Tick() {}
	void Frame(SDL_GPUCommandBuffer*, SDL_GPUTexture*, uint32_t, uint32_t, const float*, float, float, uint32_t) {}
	void NoteSceneOffset(float, float) {}
	bool SetLines(const float*, const uint32_t*, uint32_t) { return false; }
	bool SetLabels(const float*, const uint32_t*, const char*, uint32_t) { return false; }
	uint32_t LinesForPicture() { return 0u; }
	bool SetScreen(const void*, uint32_t, const char*, uint32_t) { return false; }
	bool PictureRect(float*) { return false; }
	bool ScreenItemRect(uint32_t, float*) { return false; }
	bool SetCaptionDraw(CaptionDraw) { return false; }
} // namespace kamite::host_ui
#endif
