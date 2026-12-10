// pcsx2gs.dll: the C interface of include/pcsx2gs_api.h over PCSX2's GS (docs/GS_PCSX2.md, phase 2).
#include <atomic>
#include <map>
#include <cstring>
#include <mutex>
#include "pcsx2gs_api.h"
#include "pcsx2gs_host.h"

#include "Config.h"
#include "GS/GS.h"
#include "GS/Renderers/Common/GSRenderer.h"
#include "VKDxgiPresent.h" // before DX11, as GS.cpp: g_vkDxgiPresent, the DXGI swap chain under Vulkan
#ifdef _WIN32
#include "GS/Renderers/DX11/GSDevice11.h"
#endif
#include "GS/Renderers/HW/GSTextureReplacements.h"
#include "GS/Renderers/HW/GSTextureCache.h" // g_texture_cache (DllMain)
#include "GS/Renderers/HW/GSRendererHW.h" // rung 5: KamiteNativeNoDraw
#include "NativeRender.h"                 // rung 5: the native rasterizer (NativeRenderVK.cpp)
#include "NativeScreen.h"                 // the screen effects
#include "NativeTextures.h"               // the swap's step 1: the port's own textures
#include "NativeFrame.h"                  // the swap's step 2: the frame list's check

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include <xmmintrin.h>

namespace pcsx2gs
{
    // rung 5 step 6 (below, "Rung 5: native draws"): the record path's packet, dropped at Gif() (6a: it still comes)
    bool NativeDropPacket(const uint8_t *&data, uint32_t &qwc);
}

// The C interface's functions: the DLL's exports on Windows; on Linux the only symbols libpcsx2gs.so exports (the rest
// is compiled with hidden visibility).
#ifdef _WIN32
#define PCSX2GS_EXPORT extern "C" __declspec(dllexport)
#else
#define PCSX2GS_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace pcsx2gs
{
    extern int g_pixelProbeFrame; // the swap's step 3 (dev): KAMITE_GS_PIXEL (compat/NativeRenderVK.cpp)
    void PixelProbe(const char *what);
    extern std::atomic<uint32_t> g_frame; // below; GSRendererHW::ApplyPreciseDepth starts its lines over each frame
    // The draw dump (diagnostic: pcsx2gs_set_option("draw_dump", "<file base>"), Shift+F10 in the port): 1 = armed, starts
    // at the next vsync; 2 = recording the frame (GSRendererHW::KamiteDumpDraw); at the vsync after it,
    // FinishDrawDump saves the frame's colour and depth and closes the file. GS thread only, but for the arming.
    std::atomic<int> g_drawDumpState{0};
    std::FILE *g_drawDumpFile = nullptr;
    std::string g_drawDumpBase;
    std::mutex g_drawDumpMutex;
    std::string g_drawDumpRequest;
    void FinishDrawDump(); // GSRendererHW.cpp
    extern std::mutex g_textureAddMutex;  // below (texture_add)
    extern std::vector<std::string> g_textureAdds;
    // Texture Filtering's crunchy modes (GSRendererHW.cpp; claude/graphics-options.md): 0 = the game's filtering, 1 = the
    // 3D unfiltered, 2 = the 3D and the 2D; screen copies always keep the game's. Options "crunchy" (open and live).
    std::atomic<int> g_crunchy{0};
}

extern Pcsx2Config EmuConfig;

namespace
{
    // PCSX2's renderer runs with the CPU's normal floating-point mode (MXCSR 0x1F80: round to nearest, no
    // flush-to-zero), as on PCSX2's own GS thread. The port's GS thread takes the game thread's mode (round toward
    // zero, denormals flushed: the PS2's FPU), which made the renderer's own maths a hair low: TEXA's TA1 0x80 / 255
    // came out 0.50196075, the shader's * 255 gave 127.99999, and the flashback sepia's CT16 shuffle wrote green's
    // top bit as 0 (every green >= 128 picked the palette's dark end: the splotches, Nov 1). Every entry sets it.
    struct HostFpuMode
    {
        unsigned saved;
        HostFpuMode() : saved(_mm_getcsr()) { _mm_setcsr(0x1F80u); }
        ~HostFpuMode() { _mm_setcsr(saved); }
        HostFpuMode(const HostFpuMode &) = delete;
        HostFpuMode &operator=(const HostFpuMode &) = delete;
    };
}


namespace
{
    // The GS reads its privileged registers (PMODE, DISPFBn, CSR...) from this block, in the PS2 layout.
    alignas(16) u8 g_regs[0x2000] = {};
    bool g_open = false;
    WindowInfo g_window;
#ifndef _WIN32
    void *g_x11Display = nullptr; // pcsx2gs_set_display: the X11 connection the window handles belong to

    // Direct3D 11 is Windows only: on Linux every graphics API name is Vulkan (a GHR.ini from Windows may say dx11).
    bool IsVulkanName(const std::string &name)
    {
        if (name == "vulkan" || name == "vk")
            return true;
        std::fprintf(stderr, "[pcsx2-gs] graphics API \"%s\" is Windows only; Vulkan is used\n", name.c_str());
        return false;
    }
#endif

    // The game's entry in PCSX2's GameIndex.yaml (SLUS-21503, same for SLES-54320, SLPM-66399, SCKA-20084):
    //   gsHWFixes: halfPixelOffset: 2  # Depth of field effect aligned properly + Shifts buildings correctly.
    //              nativeScaling: 2    # Fixes post effects.
    // PCSX2's GameDatabase casts the numbers straight to the enums: 2 = GSHalfPixelOffset::Special,
    // 2 = GSNativeScaling::Aggressive. No other fixes for the game exist upstream (PCSX2 2954ebe); everything else keeps
    // PCSX2's defaults. PCSX2 applies these through its game database; here they are fixed.
    void ApplyGameFixes(Pcsx2Config::GSOptions &options)
    {
        options.UserHacks_HalfPixelOffset = GSHalfPixelOffset::Special;
        options.UserHacks_NativeScaling = GSNativeScaling::Aggressive;
    }

    std::string lower(std::string text)
    {
        for (char &c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }

    // Every texture_add applied so far, in order (a path given again moves to the end): a reopen of the renderer
    // (pcsx2gs_set_api) starts the replacement list again from the folders, so these go back in after it. GS thread.
    std::vector<std::string> g_textureAdded;

    void RememberTextureAdd(const std::string &path)
    {
        g_textureAdded.erase(std::remove(g_textureAdded.begin(), g_textureAdded.end(), path), g_textureAdded.end());
        g_textureAdded.push_back(path);
    }

    // Pcsx2GsOpenParams::options: "key=value;key=value".
    float g_customAspect = 0.0f; // options "aspect=<width/height>": the image shown in that shape (0 = the open's choice)
    GSRendererType g_graphicsApi = GSRendererType::VK; // options "api=vulkan|dx11" ([Video] GraphicsAPI; Vulkan by default)

    // "native_scaling": the word (or PCSX2's number) as GSNativeScaling.
    GSNativeScaling ParseNativeScaling(const std::string &text)
    {
        const std::string word = lower(text);
        if (word == "off")
            return GSNativeScaling::Off;
        if (word == "ps2" || word == "native")
            return GSNativeScaling::Aggressive;
        if (word == "upscaled")
            return GSNativeScaling::AggressiveUpscaled;
        if (word == "normal")
            return GSNativeScaling::Normal;
        if (word == "normal_upscaled")
            return GSNativeScaling::NormalUpscaled;
        return static_cast<GSNativeScaling>(std::clamp(std::atoi(text.c_str()), 0, 4));
    }

    // Changed while running (pcsx2gs_set_option "native_scaling" / "aspect" from any thread; the OPTIONS screen's Post
    // Effects and Aspect Ratio): applied on the GS thread at the next Vsync.
    std::mutex g_liveMutex;
    std::string g_liveNativeScaling; // empty: none waiting
    // The GRAPHICS options changed while running (fxaa, trilinear, anisotropy, brightness_percent): GSOptions keys,
    // applied together through GSUpdateConfig at the next Vsync. vsync: < 0 = none waiting.
    std::vector<std::pair<std::string, std::string>> g_liveGs;
    int g_liveVsync = -1;
    float g_liveAspect = -1.0f;      // < 0: none waiting; 0 = the PS2's 4:3
    // The replacement textures changed while running (the port's live switch, K Nov 22): texture_first's new folders
    // ('|' between; empty = none: the mods' and packs' textures off), and texture_reload (read every folder again).
    bool g_liveTextureFirstSet = false;
    std::string g_liveTextureFirst;
    bool g_liveTextureReload = false;
    bool g_textureFirstLive = false; // texture_first was changed while running: a reopen keeps that list, not the open's
    bool g_textureSync = false; // open option texture_sync=1 (dev): replacements loaded on the GS thread at first use
    uint32_t g_aspectMode = 0u;      // the last pcsx2gs_set_aspect mode (0 = the game's 4:3, shown in the custom shape)
    bool g_stretch = false;          // the open's stretch (Pcsx2GsOpenParams)

    // pcsx2gs_set_aspect's mode into the presentation's aspect.
    void ApplyAspectMode(uint32_t mode)
    {
        g_aspectMode = mode;
        // 3 = 4:3 even with a custom (widescreen) aspect: the port pillarboxes menus drawn for 4:3.
        EmuConfig.CurrentAspectRatio = mode == 2u ? AspectRatioType::Stretch : mode == 1u ? AspectRatioType::R16_9 : AspectRatioType::R4_3;
        if (mode == 0u && g_customAspect > 0.0f)
            EmuConfig.CurrentAspectRatio = AspectRatioType::RAuto4_3_3_2; // the widescreen shape stays
    }

    // A GRAPHICS option (open and live; claude/graphics-options.md). false: not one of them.
    bool ApplyGraphicsOption(Pcsx2Config::GSOptions &options, std::string_view key, int value)
    {
        if (key == "fxaa")
            options.FXAA = value != 0;
        else if (key == "trilinear")
            options.TriFilter = static_cast<TriFiltering>(std::clamp(value, -1, 2)); // -1 the game's (PS2), 2 forced
        else if (key == "anisotropy")
            options.MaxAnisotropy = static_cast<u8>(std::clamp(value, 0, 16));
        else if (key == "brightness_percent")
        {
            // Brightness: 100 % = unchanged; PCSX2's Shade Boost brightness is 50 for that (1..100).
            options.ShadeBoost_Brightness = static_cast<u8>(std::clamp((value + 1) / 2, 1, 100));
        }
        else
            return false;
        return true;
    }

    // Shade Boost (an extra pass) only while one of its values is off its default.
    void UpdateShadeBoost(Pcsx2Config::GSOptions &options)
    {
        options.ShadeBoost = options.ShadeBoost_Brightness != Pcsx2Config::GSOptions::DEFAULT_SHADEBOOST_BRIGHTNESS ||
                             options.ShadeBoost_Contrast != Pcsx2Config::GSOptions::DEFAULT_SHADEBOOST_CONTRAST ||
                             options.ShadeBoost_Saturation != Pcsx2Config::GSOptions::DEFAULT_SHADEBOOST_SATURATION ||
                             options.ShadeBoost_Gamma != Pcsx2Config::GSOptions::DEFAULT_SHADEBOOST_GAMMA;
    }

    GSVSyncMode VsyncMode(int value)
    {
        return value == 1 ? GSVSyncMode::FIFO : value == 2 ? GSVSyncMode::Mailbox : GSVSyncMode::Disabled;
    }

    // texture_first / texture_reload: the folders listed again (ReloadReplacementMap clears the texture_add images too, so
    // they go back in, in the order they came: the last image of a name wins), and every texture the GS holds dropped, so
    // each comes back from its new replacement (or the game's own art).
    void ApplyLiveTextures(bool setFirst, const std::string &first, bool reload)
    {
        if (!setFirst && !reload)
            return;
        size_t folders = 0;
        if (setFirst)
        {
            g_textureFirstLive = true;
            pcsx2gs::ClearFirstTextureFolders();
            size_t start = 0;
            while (start <= first.size())
            {
                const size_t bar = first.find('|', start);
                const std::string folder = first.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
                if (!folder.empty())
                {
                    pcsx2gs::AddFirstTextureFolder(folder);
                    ++folders;
                }
                if (bar == std::string::npos)
                    break;
                start = bar + 1;
            }
        }
        if (!GSConfig.LoadTextureReplacements)
        {
            if (pcsx2gs::FirstTextureFolders().empty() && pcsx2gs::ExtraTextureFolders().empty())
                return;
            Pcsx2Config::GSOptions options = GSConfig;
            options.LoadTextureReplacements = true;
            options.LoadTextureReplacementsAsync = !g_textureSync;
            EmuConfig.GS = options;
            GSUpdateConfig(options); // starts the loader and lists the folders
        }
        else
            GSTextureReplacements::ReloadReplacementMap();
        for (const std::string &path : g_textureAdded)
            GSTextureReplacements::AddReplacementFile(path);
        if (g_gs_renderer)
            g_gs_renderer->PurgeTextureCache(true, false, true);
        if (setFirst)
            std::fprintf(stderr, "[pcsx2-gs] replacement textures: %zu folder(s) ahead of the extra ones\n", folders);
        else
            std::fprintf(stderr, "[pcsx2-gs] replacement textures read again\n");
    }

    void ApplyLiveOptions()
    {
        std::string scaling;
        float aspect = -1.0f;
        std::vector<std::pair<std::string, std::string>> graphics;
        int vsync = -1;
        bool textureFirstSet = false, textureReload = false;
        std::string textureFirst;
        {
            std::lock_guard<std::mutex> lock(g_liveMutex);
            textureFirstSet = g_liveTextureFirstSet;
            textureFirst.swap(g_liveTextureFirst);
            textureReload = g_liveTextureReload;
            g_liveTextureFirstSet = g_liveTextureReload = false;
            scaling.swap(g_liveNativeScaling);
            aspect = g_liveAspect;
            g_liveAspect = -1.0f;
            graphics.swap(g_liveGs);
            vsync = g_liveVsync;
            g_liveVsync = -1;
        }
        if (!graphics.empty())
        {
            Pcsx2Config::GSOptions options = GSConfig;
            for (const auto &[key, value] : graphics)
                ApplyGraphicsOption(options, key, std::atoi(value.c_str()));
            UpdateShadeBoost(options);
            // (GSOptions' operator!= is not built here: compat/Pcsx2ConfigGS.cpp has only part of Pcsx2Config.)
            if (options.FXAA != GSConfig.FXAA || options.TriFilter != GSConfig.TriFilter ||
                options.MaxAnisotropy != GSConfig.MaxAnisotropy || options.ShadeBoost != GSConfig.ShadeBoost ||
                options.ShadeBoost_Brightness != GSConfig.ShadeBoost_Brightness)
            {
                EmuConfig.GS = options;
                GSUpdateConfig(options); // trilinear empties the texture cache; anisotropy the sampler cache
                std::fprintf(stderr, "[pcsx2-gs] graphics: fxaa %d, trilinear %d, anisotropy %u, brightness %u%s\n",
                             options.FXAA ? 1 : 0, static_cast<int>(options.TriFilter), options.MaxAnisotropy,
                             options.ShadeBoost_Brightness, options.ShadeBoost ? " (shade boost)" : "");
            }
        }
        if (vsync >= 0 && g_gs_device && g_gs_device->GetVSyncMode() != VsyncMode(vsync))
        {
            GSSetVSyncMode(VsyncMode(vsync), false);
            std::fprintf(stderr, "[pcsx2-gs] vsync: %d\n", vsync);
        }
        if (!scaling.empty())
        {
            Pcsx2Config::GSOptions options = GSConfig;
            options.UserHacks_NativeScaling = ParseNativeScaling(scaling);
            if (options.UserHacks_NativeScaling != GSConfig.UserHacks_NativeScaling)
            {
                EmuConfig.GS = options;
                GSUpdateConfig(options);
                // The copies drawn the old way go (as GSUpdateConfig does for the texture cache options).
                if (g_gs_renderer)
                    g_gs_renderer->PurgeTextureCache(true, true, true);
                std::fprintf(stderr, "[pcsx2-gs] post effects: %s\n", scaling.c_str());
            }
        }
        ApplyLiveTextures(textureFirstSet, textureFirst, textureReload);
        if (aspect >= 0.0f && !g_stretch)
        {
            g_customAspect = aspect > 0.5f && aspect < 5.0f ? aspect : 0.0f;
            EmuConfig.CurrentCustomAspectRatio = g_customAspect;
            EmuConfig.GS.AspectRatio = g_customAspect > 0.0f ? AspectRatioType::RAuto4_3_3_2 : AspectRatioType::R4_3;
            ApplyAspectMode(g_aspectMode);
            std::fprintf(stderr, "[pcsx2-gs] aspect: %.4f\n", g_customAspect);
        }
    }

    void ApplyOptions(Pcsx2Config::GSOptions &options, const char *text)
    {
        if (!text)
            return;
        std::string_view rest(text);
        while (!rest.empty())
        {
            const size_t end = rest.find(';');
            const std::string_view item = rest.substr(0, end);
            rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
            const size_t eq = item.find('=');
            if (eq == std::string_view::npos)
                continue;
            const std::string_view key = item.substr(0, eq);
            const std::string text = std::string(item.substr(eq + 1));
            const int value = std::atoi(text.c_str());
            if (key == "aspect")
            {
                // A widescreen game (the port widens the camera itself): PCSX2's patch-driven custom aspect ratio.
                const float aspect = static_cast<float>(std::atof(text.c_str()));
                g_customAspect = aspect > 0.5f && aspect < 5.0f ? aspect : 0.0f;
                continue;
            }
            if (key == "api")
            {
#ifdef _WIN32
                g_graphicsApi = (text == "vulkan" || text == "vk") ? GSRendererType::VK : GSRendererType::DX11;
#else
                IsVulkanName(lower(text));
                g_graphicsApi = GSRendererType::VK;
#endif
                continue;
            }
            if (key == "dxgi_present")
            {
#ifdef _WIN32
                // Vulkan's frames shown through a DXGI swap chain (compat/VKDxgiPresent.h); 0 = Vulkan's own.
                pcsx2gs::g_vkDxgiPresent = value != 0;
#endif
                continue;
            }
            if (key == "texture_sync")
            {
                // Dev (rung5-map.md, the picture noise): a replacement drawn from its first use, loaded on the GS thread,
                // instead of the game's own art until the loader thread is done (when that is varies run to run).
                g_textureSync = value != 0;
                continue;
            }
            if (key == "texture_dir")
            {
                // Replacement textures (PNG/DDS in <dir>/replacements), loaded as the game uses them.
                pcsx2gs::SetTextureFolder(text);
                options.LoadTextureReplacements = !text.empty();
                options.LoadTextureReplacementsAsync = true;
                continue;
            }
            if (key == "texture_extra")
            {
                // More replacement folders (e.g. a character mod's textures), '|' between them; on even without a pack.
                size_t start = 0;
                while (start <= text.size())
                {
                    const size_t bar = text.find('|', start);
                    const std::string folder = text.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
                    if (!folder.empty())
                        pcsx2gs::AddExtraTextureFolder(folder);
                    if (bar == std::string::npos)
                        break;
                    start = bar + 1;
                }
                if (!pcsx2gs::ExtraTextureFolders().empty())
                {
                    options.LoadTextureReplacements = true;
                    options.LoadTextureReplacementsAsync = true;
                }
                continue;
            }
            if (key == "texture_first")
            {
                // Folders searched before the pack's replacements/ (the enabled mods' textures/), '|' between them, the
                // winner first; on even without a pack. After a live change (a reopen: the graphics API) that list stays.
                if (g_textureFirstLive)
                {
                    if (!pcsx2gs::FirstTextureFolders().empty())
                        options.LoadTextureReplacements = options.LoadTextureReplacementsAsync = true;
                    continue;
                }
                size_t start = 0;
                while (start <= text.size())
                {
                    const size_t bar = text.find('|', start);
                    const std::string folder = text.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
                    if (!folder.empty())
                        pcsx2gs::AddFirstTextureFolder(folder);
                    if (bar == std::string::npos)
                        break;
                    start = bar + 1;
                }
                if (!pcsx2gs::FirstTextureFolders().empty())
                {
                    options.LoadTextureReplacements = true;
                    options.LoadTextureReplacementsAsync = true;
                }
                continue;
            }
            const auto clampU8 = [](int v, int lo, int hi) { return static_cast<u8>(std::clamp(v, lo, hi)); };
            if (ApplyGraphicsOption(options, key, value)) // fxaa, trilinear, anisotropy, brightness_percent
                UpdateShadeBoost(options);
            else if (key == "crunchy")
                pcsx2gs::g_crunchy.store(std::clamp(value, 0, 2), std::memory_order_relaxed);
            else if (key == "texture_filtering")
                options.TextureFiltering = static_cast<BiFiltering>(std::clamp(value, 0, 3));
            else if (key == "cas")
                options.CASMode = static_cast<GSCASMode>(std::clamp(value, 0, 2));
            else if (key == "cas_sharpness")
                options.CAS_Sharpness = clampU8(value, 0, 100);
            else if (key == "shadeboost")
                options.ShadeBoost = value != 0;
            else if (key == "brightness")
                options.ShadeBoost_Brightness = clampU8(value, 1, 100);
            else if (key == "contrast")
                options.ShadeBoost_Contrast = clampU8(value, 1, 100);
            else if (key == "saturation")
                options.ShadeBoost_Saturation = clampU8(value, 1, 100);
            else if (key == "gamma")
                options.ShadeBoost_Gamma = clampU8(value, 1, 100);
            else if (key == "tv_shader")
                options.TVShader = clampU8(value, 0, 7);
            else if (key == "present_filter")
                options.LinearPresent = static_cast<GSPostBilinearMode>(std::clamp(value, 0, 2));
            else if (key == "dithering")
                options.Dithering = clampU8(value, 0, 3);
            else if (key == "texture_precache")
                options.PrecacheTextureReplacements = value != 0;
            else if (key == "blending")
                options.AccurateBlendingUnit = static_cast<AccBlendLevel>(std::clamp(value, 0, 5));
            else if (key == "native_scaling")
            {
                // The game's post effects (depth of field, the heat haze) are drawn from downscaled copies of the
                // frame. PCSX2's fix for the game ("ps2", Aggressive) draws those copies at the PS2's resolution, which
                // keeps them aligned but leaves the blur grainy at high internal resolutions; "upscaled"
                // (AggressiveUpscaled) keeps the copies at the internal resolution where the draw is a plain blend;
                // "off" leaves everything upscaled (the effects may misalign). Numbers are PCSX2's own enum.
                options.UserHacks_NativeScaling = ParseNativeScaling(text);
            }
            else if (key == "gpu_palette")
                options.GPUPaletteConversion = value != 0;
            else if (key == "texture_preloading")
                options.TexturePreloading = static_cast<TexturePreloadingLevel>(std::clamp(value, 0, 2));
            else if (key == "partial_invalidation")
                options.UserHacks_DisablePartialInvalidation = value == 0;
            else if (key == "half_pixel_offset")
                options.UserHacks_HalfPixelOffset = static_cast<GSHalfPixelOffset>(std::clamp(value, 0, 5)); // 2 = the game's fix
        }
        if (g_textureSync)
            options.LoadTextureReplacementsAsync = false; // after the texture keys, which turn it on
    }

    int Open(const Pcsx2GsOpenParams *params)
    {
        const HostFpuMode fpu;
        if (g_open || !params || !params->hwnd)
            return 0;
        g_window = {};
#ifdef _WIN32
        g_window.type = WindowInfo::Type::Win32;
#else
        // hwnd is an X11 window id, of the connection pcsx2gs_set_display gave (VK_KHR_xlib_surface needs both).
        if (!g_x11Display)
        {
            std::fprintf(stderr, "[pcsx2-gs] no X11 display (pcsx2gs_set_display): cannot open\n");
            return 0;
        }
        g_window.type = WindowInfo::Type::X11;
        g_window.display_connection = g_x11Display;
#endif
        g_window.window_handle = params->hwnd;
        g_window.surface_width = std::max(1u, params->width);
        g_window.surface_height = std::max(1u, params->height);
        pcsx2gs::SetRenderWindow(g_window);
        pcsx2gs::SetFolders(params->resources ? params->resources : "", params->cache ? params->cache : "");
        // No texture_dir: PCSX2's own pack folder points nowhere (not <cwd>/SLUS-21503); the port hands its packs over
        // as texture_first.
        pcsx2gs::SetTextureFolder(std::string(params->cache ? params->cache : ".") + "/no-texture-pack/SLUS-21503");

        Pcsx2Config::GSOptions options;
        options.UpscaleMultiplier = std::max(1.0f, params->scale);
        options.AspectRatio = params->stretch ? AspectRatioType::Stretch : AspectRatioType::R4_3;
        ApplyGameFixes(options);
        g_customAspect = 0.0f;
        g_stretch = params->stretch != 0;
        g_graphicsApi = GSRendererType::VK;
        ApplyOptions(options, params->options);
        options.Renderer = g_graphicsApi;
        if (g_customAspect > 0.0f && !params->stretch)
            options.AspectRatio = AspectRatioType::RAuto4_3_3_2;
        EmuConfig.CurrentCustomAspectRatio = g_customAspect;
        EmuConfig.GS = options;
        // The presentation reads the current aspect ratio (PCSX2's VMManager copies it from GS.AspectRatio at boot);
        // without it [Video] Stretch=1 still drew 4:3 (PROGRESS §100).
        EmuConfig.CurrentAspectRatio = options.AspectRatio;

        const GSVSyncMode vsync = params->vsync == 1u ? GSVSyncMode::FIFO
                                  : params->vsync == 2u ? GSVSyncMode::Mailbox
                                                        : GSVSyncMode::Disabled;
        bool opened = GSopen(options, options.Renderer, g_regs, vsync, false);
#ifdef _WIN32
        if (!opened && options.Renderer == GSRendererType::VK)
        {
            // Vulkan could not start (no driver, or shaderc_shared.dll missing): Direct3D 11 instead.
            std::fprintf(stderr, "[pcsx2-gs] Vulkan failed to open; falling back to Direct3D 11\n");
            options.Renderer = GSRendererType::DX11;
            EmuConfig.GS.Renderer = GSRendererType::DX11;
            opened = GSopen(options, options.Renderer, g_regs, vsync, false);
        }
#endif
        if (!opened)
        {
            std::fprintf(stderr, "[pcsx2-gs] GSopen failed\n");
            return 0;
        }
        g_open = true;
        int w = 0, h = 0;
        GSgetInternalResolution(&w, &h);
        std::fprintf(stderr, "[pcsx2-gs] %s, scale %.0f (%dx%d), window %ux%u, options: %s\n",
                     options.Renderer == GSRendererType::VK ? "Vulkan" : "DX11", options.UpscaleMultiplier, w, h,
                     g_window.surface_width, g_window.surface_height, params->options ? params->options : "");
        return 1;
    }

    const char *ApiName(RenderAPI api) { return api == RenderAPI::Vulkan ? "Vulkan" : api == RenderAPI::D3D11 ? "DX11" : "?"; }

    // The graphics API while running (pcsx2gs_set_api).
    int ReopenApi(const char *api, void *hwnd, uint32_t width, uint32_t height)
    {
        const HostFpuMode fpu;
        if (!g_open || !api || !g_gs_device || !g_gs_renderer)
            return -1;
        const std::string name = lower(api);
#ifndef _WIN32
        // Vulkan is the only API here and it runs: nothing changes, the new window is not used (the port drops it).
        IsVulkanName(name);
        return 2;
#endif
        const GSRendererType want = (name == "vulkan" || name == "vk") ? GSRendererType::VK : GSRendererType::DX11;
        const RenderAPI wantApi = want == GSRendererType::VK ? RenderAPI::Vulkan : RenderAPI::D3D11;
        if (g_gs_device->GetRenderAPI() == wantApi)
            return 2; // already running (the new window is not used)
        // One window cannot carry both kinds of swap chain (PCSX2 makes a new one for this too): the port's new window.
        if (hwnd)
        {
            g_window.window_handle = hwnd;
            g_window.surface_width = std::max(1u, width);
            g_window.surface_height = std::max(1u, height);
            pcsx2gs::SetRenderWindow(g_window);
        }
        const Pcsx2Config::GSOptions old = GSConfig;
        const GSRendererType had = old.Renderer;
        GSConfig.Renderer = want;
        EmuConfig.GS.Renderer = want;
        // The GS state frozen and thawed round a new device and renderer. If the new device fails, PCSX2 opens the old
        // one again (with the old options) but still makes the renderer for the new type.
        if (!GSreopen(true, true, want, &old))
        {
            std::fprintf(stderr, "[pcsx2-gs] graphics API: the switch to %s failed and the old one did not come back\n",
                         want == GSRendererType::VK ? "Vulkan" : "DX11");
            g_open = false;
            return -1;
        }
        const RenderAPI now = g_gs_device->GetRenderAPI();
        int result = 1;
        if (now != wantApi)
        {
            // Back on the old device: the renderer made again for its type (the texture cache asks which one it is).
            GSConfig.Renderer = had;
            EmuConfig.GS.Renderer = had;
            if (!GSreopen(false, true, had, std::nullopt))
            {
                g_open = false;
                return -1;
            }
            result = 0;
        }
        // The replacement list was read again from the folders: the images the port added while running go back in
        // before anything is drawn (the GS decides a texture's replacement the first time it hashes it).
        for (const std::string &path : g_textureAdded)
            GSTextureReplacements::AddReplacementFile(path);
        int w = 0, h = 0;
        GSgetInternalResolution(&w, &h);
        std::fprintf(stderr, "[pcsx2-gs] graphics API: %s%s (%dx%d), %zu added replacements restored\n", ApiName(now),
                     result ? "" : " (the switch failed; kept)", w, h, g_textureAdded.size());
        return result;
    }

    void Close()
    {
        const HostFpuMode fpu;
        if (!g_open)
            return;
        GSclose();
        g_open = false;
    }

    // the swap's step 2: frame_check as set_option asked (it runs on the caller's thread), applied on the GS thread
    std::atomic<int> g_frameCheckWanted{-1};
    void FrameCheckApply()
    {
        const int want = g_frameCheckWanted.exchange(-1, std::memory_order_relaxed);
        if (want >= 0)
        {
            pcsx2gs::frame::SetOn(want != 0);
            pcsx2gs::g_frameCheck = want != 0;
        }
    }

    void Gif(const uint8_t *data, uint32_t qwc)
    {
        const HostFpuMode fpu;
        FrameCheckApply();
        if (g_open && data && qwc && !pcsx2gs::frame::Chunk(data, qwc) && !pcsx2gs::NativeDropPacket(data, qwc))
            GSgifTransfer(data, qwc);
    }

    // PS2X_PRESENT_STATS=<file>: after each present, the swap chain's frame statistics (which present is on screen
    // and since which monitor refresh): what the monitor really showed, which the present times alone cannot tell
    // with mailbox vsync (tools/present_stats.py).
    void WritePresentStats()
    {
#ifdef _WIN32 // the statistics are a DXGI swap chain's; Linux has none
        static std::FILE *file = []() -> std::FILE *
        {
            const char *path = std::getenv("PS2X_PRESENT_STATS");
            std::FILE *f = (path && *path) ? std::fopen(path, "w") : nullptr;
            if (f)
                std::fputs("qpc,last_present,shown_present,shown_refresh,sync_refresh,sync_qpc\n", f);
            return f;
        }();
        // A DXGI swap chain's frame statistics: Direct3D 11's, or Vulkan's when it presents through DXGI.
        const bool d3d11 = g_gs_device && g_gs_device->GetRenderAPI() == RenderAPI::D3D11;
        GSDevice11 *device = (file && d3d11) ? GSDevice11::GetInstance() : nullptr;
        IDXGISwapChain1 *swapChain = device ? device->GetSwapChain()
                                            : (file && g_gs_device ? pcsx2gs::VKDxgiPresenter::CurrentSwapChain() : nullptr);
        if (!swapChain)
            return;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        UINT last = 0;
        swapChain->GetLastPresentCount(&last);
        DXGI_FRAME_STATISTICS stats{};
        if (FAILED(swapChain->GetFrameStatistics(&stats)))
            stats = {};
        std::fprintf(file, "%lld,%u,%u,%u,%u,%lld\n", static_cast<long long>(now.QuadPart), last, stats.PresentCount,
                     stats.PresentRefreshCount, stats.SyncRefreshCount, static_cast<long long>(stats.SyncQPCTime.QuadPart));
#endif
    }

    // The GS thread's own CPU, read at every Vsync (on the GS thread): Windows QueryThreadCycleTime (the cycles the thread
    // ran), elsewhere CLOCK_THREAD_CPUTIME_ID (ns). Not wall time: waits and other programs stay out (render.txt; the
    // tech deck's rung5-map.md "K's AB run of c4bbf61").
    uint64_t g_gsCpuFirst = 0, g_gsCpuLast = 0;
    uint32_t g_gsCpuFrames = 0;
    uint64_t GsThreadCpu()
    {
#ifdef _WIN32
        ULONG64 cycles = 0;
        QueryThreadCycleTime(GetCurrentThread(), &cycles);
        return cycles;
#else
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
#endif
    }

    void Vsync(const Pcsx2GsPrivRegs *regs)
    {
        const HostFpuMode fpu;
        if (!g_open || !regs)
            return;
        for (u32 i = 0; i < 15u; ++i)
            std::memcpy(g_regs + i * 0x10u, &regs->regset1[i], 8);
        std::memcpy(g_regs + 0x1000, &regs->csr, 8);
        std::memcpy(g_regs + 0x1010, &regs->imr, 8);
        std::memcpy(g_regs + 0x1040, &regs->busdir, 8);
        std::memcpy(g_regs + 0x1080, &regs->siglblid, 8);
        // As PCSX2's MTGS: CSR.FIELD (bit 13) picks the field.
        pcsx2gs::g_frame.fetch_add(1u, std::memory_order_relaxed);
        g_gsCpuLast = GsThreadCpu();
        if (g_gsCpuFrames++ == 0)
            g_gsCpuFirst = g_gsCpuLast;
        // A frame's draws can all land in the other field (the game at 30 frames a second, e.g. every cutscene: two
        // empty dumps from K, Nov 1): the recording goes on until a field had draws, at most 8 fields.
        static int s_dumpFields = 0;
        if (pcsx2gs::g_drawDumpState.load(std::memory_order_relaxed) == 2 && pcsx2gs::g_drawDumpFile &&
            std::ftell(pcsx2gs::g_drawDumpFile) == 0 && ++s_dumpFields < 8)
        {
        }
        else if (pcsx2gs::g_drawDumpState.load(std::memory_order_relaxed) == 2)
        {
            s_dumpFields = 0;
            pcsx2gs::FinishDrawDump();
            std::fprintf(stderr, "[pcsx2-gs] draw dump written: %s.bin, _scene.png, _rt.png, _depth.png\n", pcsx2gs::g_drawDumpBase.c_str());
            pcsx2gs::g_drawDumpState.store(0, std::memory_order_relaxed);
        }
        else if (pcsx2gs::g_drawDumpState.load(std::memory_order_relaxed) == 1)
        {
            std::lock_guard<std::mutex> lock(pcsx2gs::g_drawDumpMutex);
            pcsx2gs::g_drawDumpBase = pcsx2gs::g_drawDumpRequest;
            pcsx2gs::g_drawDumpFile = std::fopen((pcsx2gs::g_drawDumpBase + ".bin").c_str(), "wb");
            pcsx2gs::g_drawDumpState.store(pcsx2gs::g_drawDumpFile ? 2 : 0, std::memory_order_relaxed);
        }
        {
            std::vector<std::string> adds;
            {
                std::lock_guard<std::mutex> lock(pcsx2gs::g_textureAddMutex);
                adds.swap(pcsx2gs::g_textureAdds);
            }
            for (const std::string &path : adds)
            {
                GSTextureReplacements::AddReplacementFile(path);
                RememberTextureAdd(path);
            }
        }
        ApplyLiveOptions();
        pcsx2gs::frame::GsVSync();
        GSvsync((regs->csr & 0x2000u) ? 0u : 1u, true);
        WritePresentStats();
    }

    void Reset()
    {
        const HostFpuMode fpu;
        if (g_open)
            GSreset(false);
    }

    void ReadFifo(uint8_t *dst, uint32_t qwc)
    {
        const HostFpuMode fpu;
        if (g_open && dst && qwc)
            GSInitAndReadFIFO(dst, qwc);
    }

    void Resize(uint32_t width, uint32_t height)
    {
        const HostFpuMode fpu;
        if (!g_open || width == 0u || height == 0u)
            return;
        g_window.surface_width = width;
        g_window.surface_height = height;
        pcsx2gs::SetRenderWindow(g_window);
        GSResizeDisplayWindow(width, height, 1.0f);
    }

    void SetScale(float scale)
    {
        const HostFpuMode fpu;
        if (!g_open)
            return;
        Pcsx2Config::GSOptions options = GSConfig;
        options.UpscaleMultiplier = std::max(1.0f, scale);
        EmuConfig.GS = options;
        GSUpdateConfig(options);
    }

    // As GSState::Defrost: a hardware reset (the HW renderer empties its texture cache and targets), then the memory.
    void LoadVram(const uint8_t *data, uint32_t size)
    {
        const HostFpuMode fpu;
        if (!g_open || !data || !g_gs_renderer)
            return;
        g_gs_renderer->Reset(true);
        std::memcpy(g_gs_renderer->m_mem.m_vm8, data, std::min<size_t>(size, g_gs_renderer->m_mem.m_vmsize));
        pcsx2gs::tex::Load(data, std::min<size_t>(size, g_gs_renderer->m_mem.m_vmsize)); // the swap's step 1: the port's own GS memory
    }

    uint32_t SaveVram(uint8_t *dst, uint32_t size)
    {
        const HostFpuMode fpu;
        if (!g_open || !dst || !g_gs_renderer)
            return 0;
        g_gs_renderer->Flush(GSState::GSFlushReason::SAVESTATE);
        g_gs_renderer->ReadbackTextureCache();
        const uint32_t bytes = std::min<uint32_t>(size, g_gs_renderer->m_mem.m_vmsize);
        std::memcpy(dst, g_gs_renderer->m_mem.m_vm8, bytes);
        return bytes;
    }

    // As GSState::InitReadFIFO, for an arbitrary transfer and leaving m_env/m_tr alone.
    uint32_t ReadLocal(uint8_t *dst, uint32_t size, uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg)
    {
        const HostFpuMode fpu;
        if (!g_open || !dst || !size || !g_gs_renderer)
            return 0;
        GIFRegBITBLTBUF blit{bitbltbuf};
        GIFRegTRXPOS pos{trxpos};
        GIFRegTRXREG reg{trxreg};
        g_gs_renderer->Flush(GSState::DOWNLOADFIFO);
        const GSVector4i rect(pos.SSAX, pos.SSAY, pos.SSAX + reg.RRW, pos.SSAY + reg.RRH);
        g_gs_renderer->InvalidateLocalMem(blit, rect);
        int x = pos.SSAX, y = pos.SSAY;
        g_gs_renderer->m_mem.ReadImageX(x, y, dst, static_cast<int>(size), blit, pos, reg);
        return size;
    }

    int Snapshot(const char *path)
    {
        const HostFpuMode fpu;
        u32 width = 0, height = 0;
        std::vector<u32> pixels;
        if (!g_open || !path || !GSSaveSnapshotToMemory(0, 0, false, false, &width, &height, &pixels) || !width || !height)
            return 0;
        std::FILE *file = std::fopen(path, "wb");
        if (!file)
            return 0;
        const u32 rowBytes = (width * 3u + 3u) & ~3u;
        const u32 imageBytes = rowBytes * height;
        u8 header[54] = {'B', 'M'};
        const auto put32 = [&](u32 offset, u32 value) { std::memcpy(header + offset, &value, 4); };
        put32(2, 54u + imageBytes);
        put32(10, 54u);
        put32(14, 40u);
        put32(18, width);
        put32(22, height);
        header[26] = 1;
        header[28] = 24;
        put32(34, imageBytes);
        std::fwrite(header, 1, sizeof(header), file);
        std::vector<u8> row(rowBytes, 0);
        for (u32 y = height; y-- > 0;)
        {
            for (u32 x = 0; x < width; ++x)
            {
                const u32 c = pixels[static_cast<size_t>(y) * width + x];
                row[x * 3 + 0] = static_cast<u8>(c >> 16);
                row[x * 3 + 1] = static_cast<u8>(c >> 8);
                row[x * 3 + 2] = static_cast<u8>(c);
            }
            std::fwrite(row.data(), 1, rowBytes, file);
        }
        std::fclose(file);
        return 1;
    }

    const Pcsx2GsApi g_api = {PCSX2GS_API_VERSION, Open, Close, Gif, Vsync, Reset, ReadFifo, Resize, SetScale, LoadVram, SaveVram, ReadLocal, pcsx2gs::SetOsd, Snapshot, pcsx2gs::SetMenu, pcsx2gs::MenuInput};
}

#ifndef _WIN32
namespace
{
    // Linux's DllMain detach below: at exit() the GS objects are left to the OS, not destroyed by the library's static
    // destructors in an undefined order. An atexit handler runs before the destructors of the statics constructed
    // before it was registered, and pcsx2gs_get_api registers it after the library has loaded.
    void ReleaseAtExit()
    {
        if (g_texture_cache)
            (void)g_texture_cache.release();
        if (g_gs_renderer)
            (void)g_gs_renderer.release();
        if (g_gs_device)
            (void)g_gs_device.release();
    }
}
#endif

PCSX2GS_EXPORT const Pcsx2GsApi *pcsx2gs_get_api(uint32_t version)
{
#ifndef _WIN32
    static const bool registered = std::atexit(ReleaseAtExit) == 0;
    (void)registered;
#endif
    return version == PCSX2GS_API_VERSION ? &g_api : nullptr;
}

#ifndef _WIN32
// Linux: the X11 connection (a Display *) the window ids given to open and pcsx2gs_set_api belong to, before open.
// Exported on its own so that the API table stays the same; Pcsx2GsOpenParams::hwnd is then the X11 window id.
PCSX2GS_EXPORT void pcsx2gs_set_display(void *display)
{
    g_x11Display = display;
}
#endif

// Options the port changes while the game runs (the in-game menu), any thread; unknown keys are ignored:
//   texture_add=<path> a replacement image written while the game runs (the port's button prompts), added at
//                      the next vsync (GSTextureReplacements::AddReplacementFile)
//   texture_first=<folders> the folders ahead of the pack ('|' between; empty: none), then every folder listed again
//                      at the next vsync (the port's live replacement-textures switch); texture_reload=1 lists them again
//   dof=0/1            the game's depth-of-field composite drawn (1, the default) or skipped (GSRendererHW.cpp)
//   crunchy=0/1/2, fxaa=0/1, trilinear=-1/2, anisotropy=0..16, brightness_percent=50..150, vsync=0/1/2
//                      the GRAPHICS options (claude/graphics-options.md); all but crunchy at the next Vsync
//   precise_depth=0/1  depth from Q for perspective-textured draws (1, the default; GSRendererHW::ApplyPreciseDepth)
//   native_render=shadow/live/0  rung 5's native draws (the port's KAMITE_NATIVE_RENDER as it resolved it): shadow =
//                      the GS draws every pair and the native side is compared (dev); live = a pair's draw is the
//                      native one when it derives whole (GSRendererHW::Draw -> HW::Live), else the GS's
//   native_picture=0/1 rung 5's picture digest (dev replays; compat/NativeRenderVK.cpp Picture): each frame's output
//                      hashed, written by pcsx2gs_native_pictures
//   native_checks=0/1  live's per-draw dev checks (the hand-back cache snapshots, the targets after the bookkeeping):
//                      on in dev replays only (KAMITE_NATIVE_RENDER's report), off in play
//   native_picture_dump=<frames>  dev: those frames' output also saved as <base>.pic.<frame>.png ("566,600-610";
//                      Replay-Picture-Dump.cmd via the port's KAMITE_PIC_DUMP)
//   perspective_shading=0/1  vertex colour interpolated with perspective (1, the default;
//                      GSRendererHW::ApplyPerspectiveShading)
//   see_through=0 | "cx cy rx ry start ramp strength soft ex ey ez mid m00 m01 .. m33"   the see-through oval round
//                      the player, given every frame by the game (GSRendererHW::ApplySeeThrough): centre and radii in
//                      GS pixels (primitive coordinates, the 2048 offset included); the distance from the eye (world
//                      units) where hiding starts and the distance over which it becomes full; strength 0..1; soft
//                      edge as a fraction of the radius; the eye; the height of the player's middle; the inverse of
//                      the camera's world-to-screen matrix, row by row (screen x, y, integer depth, 1 -> world). 0 = off.
namespace pcsx2gs
{
    // At start: PS2X_PCSX2_DOF=0 or PS2X_PCSX2_SKIP_DOF=1 turn it off.
    std::atomic<bool> g_drawDof{[]
    {
        const char *dof = std::getenv("PS2X_PCSX2_DOF");
        const char *skip = std::getenv("PS2X_PCSX2_SKIP_DOF");
        return !((dof && *dof == '0') || (skip && *skip == '1'));
    }()};
    std::atomic<uint32_t> g_frame{0}; // fields presented (Vsync), for GSRendererHW::ApplyPreciseDepth's per-frame lines
    std::atomic<bool> g_nativePicture{false}; // rung 5's picture digest (native_picture=1)
    std::atomic<int> g_nativeMode{0};          // rung 5: 0 none, 1 shadow, 2 live (native_render=)
    std::atomic<bool> g_nativeChecks{false};   // rung 5: live's per-draw dev checks (native_checks=1: dev replays)
    std::atomic<bool> g_nativeNoRt{true};         // rung 5: live draws with no colour target (native_no_rt=0: to the GS)
    std::atomic<bool> g_nativeQuads{false};       // the 2D rung: quads from the screen's origin native too (native_quads=1)
    // Precise depth (GSRendererHW::ApplyPreciseDepth): PS2X_PCSX2_PRECISE_DEPTH=0 turns it off.
    std::atomic<bool> g_preciseDepth{[]
    {
        const char *value = std::getenv("PS2X_PCSX2_PRECISE_DEPTH");
        return !(value && *value == '0');
    }()};
    // Perspective shading (GSRendererHW::ApplyPerspectiveShading): PS2X_PCSX2_PERSPECTIVE_SHADING=0 turns it off.
    std::atomic<bool> g_perspectiveShading{[]
    {
        const char *value = std::getenv("PS2X_PCSX2_PERSPECTIVE_SHADING");
        return !(value && *value == '0');
    }()};
}

namespace pcsx2gs
{
    struct SeeThroughParams
    {
        float cx, cy, rx, ry, start, ramp, strength, soft;
        float eye[3], mid;
        float inverse[16]; // row-major
        float wall;        // the rest of a wall the oval opens: dissolved this much (0..1; K, Nov 16)
    };
    // texture_add (any thread) -> added on the GS thread at the next vsync.
    std::mutex g_textureAddMutex;
    std::vector<std::string> g_textureAdds;
    std::atomic<bool> g_seeThroughOn{false};
    std::atomic<uint32_t> g_seeThroughFrame{0}; // g_frame when it was last given
    std::mutex g_seeThroughMutex;
    SeeThroughParams g_seeThrough{};

    // GSRendererHW::ApplySeeThrough (GS thread): false = off, or no frame has brought an oval for 8 fields (the game
    // stopped sending: a cutscene, a loading screen).
    bool GetSeeThrough(SeeThroughParams &out)
    {
        if (!g_seeThroughOn.load(std::memory_order_relaxed))
            return false;
        if (g_frame.load(std::memory_order_relaxed) - g_seeThroughFrame.load(std::memory_order_relaxed) > 8u)
            return false;
        std::lock_guard<std::mutex> lock(g_seeThroughMutex);
        out = g_seeThrough;
        return true;
    }
}

PCSX2GS_EXPORT void pcsx2gs_set_option(const char *key, const char *value)
{
    const HostFpuMode fpu;
    if (!key || !value)
        return;
    if (std::strcmp(key, "see_through") == 0)
    {
        pcsx2gs::SeeThroughParams p{};
        float *f[29] = {&p.cx, &p.cy, &p.rx, &p.ry, &p.start, &p.ramp, &p.strength, &p.soft, &p.eye[0], &p.eye[1], &p.eye[2], &p.mid};
        for (int i = 0; i < 16; i++)
            f[12 + i] = &p.inverse[i];
        f[28] = &p.wall; // optional (an older game sends 28)
        int read = 0;
        const char *at = value;
        for (; read < 29; read++)
        {
            char *end = nullptr;
            const float v = std::strtof(at, &end);
            if (end == at || !std::isfinite(v))
                break;
            *f[read] = v;
            at = end;
        }
        const bool on = read >= 28 && p.rx > 0.5f && p.ry > 0.5f && p.strength > 0.0f && p.ramp > 0.0f;
        p.wall = read == 29 ? std::fmin(std::fmax(p.wall, 0.0f), 1.0f) : 0.0f;
        if (on)
        {
            std::lock_guard<std::mutex> lock(pcsx2gs::g_seeThroughMutex);
            pcsx2gs::g_seeThrough = p;
            pcsx2gs::g_seeThroughFrame.store(pcsx2gs::g_frame.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        pcsx2gs::g_seeThroughOn.store(on, std::memory_order_relaxed);
        return;
    }
    if (std::strcmp(key, "texture_add") == 0)
    {
        std::lock_guard<std::mutex> lock(pcsx2gs::g_textureAddMutex);
        pcsx2gs::g_textureAdds.emplace_back(value);
        return;
    }
    if (std::strcmp(key, "texture_first") == 0)
    {
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_liveTextureFirstSet = true;
        g_liveTextureFirst = value;
        return;
    }
    if (std::strcmp(key, "texture_reload") == 0)
    {
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_liveTextureReload = true;
        return;
    }
    if (std::strcmp(key, "native_scaling") == 0)
    {
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_liveNativeScaling = value;
        return;
    }
    if (std::strcmp(key, "aspect") == 0)
    {
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_liveAspect = std::max(0.0f, static_cast<float>(std::atof(value)));
        return;
    }
    // The GRAPHICS options (claude/graphics-options.md).
    if (std::strcmp(key, "fxaa") == 0 || std::strcmp(key, "trilinear") == 0 || std::strcmp(key, "anisotropy") == 0 ||
        std::strcmp(key, "brightness_percent") == 0)
    {
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_liveGs.emplace_back(key, value);
        return;
    }
    if (std::strcmp(key, "vsync") == 0)
    {
        std::lock_guard<std::mutex> lock(g_liveMutex);
        g_liveVsync = std::clamp(std::atoi(value), 0, 2);
        return;
    }
    if (std::strcmp(key, "crunchy") == 0)
    {
        pcsx2gs::g_crunchy.store(std::clamp(std::atoi(value), 0, 2), std::memory_order_relaxed);
        return;
    }
    if (std::strcmp(key, "dof") == 0)
        pcsx2gs::g_drawDof.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "precise_depth") == 0)
        pcsx2gs::g_preciseDepth.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "native_render") == 0)
        pcsx2gs::g_nativeMode.store(std::strcmp(value, "shadow") == 0 ? 1 : std::strcmp(value, "live") == 0 ? 2 : 0,
            std::memory_order_relaxed);
    else if (std::strcmp(key, "native_picture") == 0)
        pcsx2gs::g_nativePicture.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "native_picture_dump") == 0)
        pcsx2gs::native::PictureDump(value);
    else if (std::strcmp(key, "native_checks") == 0)
        pcsx2gs::g_nativeChecks.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "frame_check") == 0) // the swap's step 2 (compat/NativeFrame.h): the frame list's check
        g_frameCheckWanted.store(*value != '0' ? 1 : 0, std::memory_order_relaxed);
    else if (std::strcmp(key, "native_textures") == 0) // the swap's step 1 (compat/NativeTextures.h): 0 off, 1 check, 2 live
        pcsx2gs::tex::g_mode.store(std::clamp(std::atoi(value), 0, 2), std::memory_order_relaxed);
    else if (std::strcmp(key, "native_textures_timed") == 0) // their render.txt timers (dev replays; play pays no clock reads)
        pcsx2gs::tex::g_timed.store(std::atoi(value) != 0, std::memory_order_relaxed);
    else if (std::strcmp(key, "native_no_rt") == 0)
        pcsx2gs::g_nativeNoRt.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "native_quads") == 0)
        pcsx2gs::g_nativeQuads.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "perspective_shading") == 0)
        pcsx2gs::g_perspectiveShading.store(*value != '0', std::memory_order_relaxed);
    else if (std::strcmp(key, "draw_dump") == 0 && *value && pcsx2gs::g_drawDumpState.load(std::memory_order_relaxed) == 0)
    {
        std::lock_guard<std::mutex> lock(pcsx2gs::g_drawDumpMutex);
        pcsx2gs::g_drawDumpRequest = value;
        pcsx2gs::g_drawDumpState.store(1, std::memory_order_relaxed);
    }
}

// Lines drawn over the image at each present (pcsx2gs_host.h SetOverlay): the port's hitbox overlay. Any thread.
PCSX2GS_EXPORT void pcsx2gs_set_overlay(const float *lines, const uint32_t *colors, uint32_t count)
{
    pcsx2gs::SetOverlay(lines, colors, count);
}

// Labels drawn over the image at each present (pcsx2gs_host.h SetOverlayText): the port's enemy labels. Any thread.
PCSX2GS_EXPORT void pcsx2gs_set_overlay_text(const float *xy, const uint32_t *colors, const char *texts, uint32_t count)
{
    pcsx2gs::SetOverlayText(xy, colors, texts, count);
}

// The port's own screen over the image (pcsx2gs_host.h SetScreen): the OPTIONS screen's text. Any thread.
PCSX2GS_EXPORT void pcsx2gs_set_screen(const Pcsx2GsScreenItem *items, uint32_t count, const char *strings, uint32_t bytes)
{
    pcsx2gs::SetScreen(items, count, strings, bytes);
}

// The frame's place in the window at the last present (x0 y0 x1 y1, client pixels; pcsx2gs_host.h PresentRect).
// Any thread. Returns 0 before the first present.
PCSX2GS_EXPORT int pcsx2gs_get_present_rect(float *out)
{
    return out && pcsx2gs::PresentRect(out) ? 1 : 0;
}

// Where the screen's item `index` was drawn last (x0 y0 x1 y1, client pixels; pcsx2gs_host.h ScreenItemRect): the
// menu mouse on the port's own hints. Any thread. Returns 0 when not drawn.
PCSX2GS_EXPORT int pcsx2gs_get_screen_item_rect(uint32_t index, float *out)
{
    return out && pcsx2gs::ScreenItemRect(index, out) ? 1 : 0;
}

// The graphics API while the game runs ("vulkan" / "dx11"; the OPTIONS screen's Graphics API). GS thread only, between
// vsyncs. hwnd: a new window of width x height for the GS to present into from now on (one window cannot carry both
// kinds of swap chain; the port swaps it in for the old one after this returns). Returns 1 when the API asked for
// runs, 2 when it already ran (nothing changed, the new window is not used), 0 when it could not start and the one
// before runs again (in the new window), -1 when neither runs (nothing is drawn from then on).
PCSX2GS_EXPORT int pcsx2gs_set_api(const char *api, void *hwnd, uint32_t width, uint32_t height)
{
    return ReopenApi(api, hwnd, width, height);
}

// The aspect ratio while the game runs (0 = 4:3, 1 = 16:9, 2 = fill the window), read at every present: the port uses
// it to follow the game's own 4:3 / 16:9 option. Exported on its own so that the API table above stays the same.
PCSX2GS_EXPORT void pcsx2gs_set_aspect(uint32_t mode)
{
    const HostFpuMode fpu;
    ApplyAspectMode(mode);
}

// Process exit without a Close: the GS objects are left to the OS instead of being destroyed by the DLL's static
// destructors, whose order against each other is not defined. ~GSTextureCache ran into a freed hash-cache entry that
// way, and with only the renderer and device left alive its palettes then handed their textures back to a device
// already gone (Oct 26: a crash on every close of the window). The port now ends with TerminateProcess, which skips
// this detach altogether; this stays for any other way out through ExitProcess. The texture cache goes first: it is
// the one whose destructor reaches the others.
#ifdef _WIN32
#include <windows.h>
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_DETACH && reserved != nullptr) // the process is exiting (not a FreeLibrary)
    {
        if (g_texture_cache)
            (void)g_texture_cache.release();
        if (g_gs_renderer)
            (void)g_gs_renderer.release();
        if (g_gs_device)
            (void)g_gs_device.release();
    }
    return TRUE;
}
#endif

// ---- Rung 5: native draws (the tech deck's claude/rung5-map.md; build 1b: the hand-off, counted) ------------------------
// The port sends each native draw (a record) just before the GIF packet it stands for and ends it after (one GS
// thread). Batching (K, Dec 4): the GS groups the packets into draws as with =0; a native pair is one GS draw holding
// only records' triangles (NativeDrawGate); shadow: the GS draws it as always, the native side is compared.
namespace
{
    struct NativeDrawStats
    {
        uint64_t draws = 0, vertices = 0, unpaired = 0;
        uint64_t foreign = 0; // batches whose GS draw held other packets' triangles too (the GS's)
        // step 6: records applied by the record path, their packets dropped (6a), records sent as rebuilt packets
        // (no record path, the packet omitted: 6b), dropped bytes that were not the expected packet
        uint64_t recordPath = 0, dropped = 0, sentRebuilt = 0, dropMismatch = 0;
        uint64_t byProgram[8] = {}, verticesBy[8] = {};
    } g_nativeStats;

    // Build 1c's census: the GS state each native draw meets (what the native shader has to reproduce), by program and
    // key (the characters' census, K's grill Dec 5: in live too while the dev checks are on). A packed key per record
    // (no text per record); written out by pcsx2gs_native_report.
    using CensusKey = std::array<uint64_t, 3>;
    std::map<CensusKey, uint64_t> g_nativeCensus;

    void nativeCensus(const Pcsx2GsNativeDraw &draw)
    {
        const GSDrawingEnvironment &env = g_gs_renderer->m_env;
        GIFRegPRIM prim = env.PRIM;
        if (draw.has_prim)
            prim.U64 = draw.prim;
        // AC = 0: the attributes come from PRMODE (the primitive type from PRIM)
        const bool ac = env.PRMODECONT.AC != 0;
        const u64 iip = ac ? prim.IIP : env.PRMODE.IIP, tme = ac ? prim.TME : env.PRMODE.TME, fge = ac ? prim.FGE : env.PRMODE.FGE,
                  abe = ac ? prim.ABE : env.PRMODE.ABE, aa1 = ac ? prim.AA1 : env.PRMODE.AA1, fst = ac ? prim.FST : env.PRMODE.FST,
                  ctxt = ac ? prim.CTXT : env.PRMODE.CTXT;
        const GSDrawingContext &c = env.CTXT[ctxt];
        CensusKey k;
        k[0] = (draw.program & 0xFFu) | static_cast<u64>(prim.PRIM) << 8 | iip << 11 | tme << 12 | fge << 13 | abe << 14 | aa1 << 15 |
               fst << 16 | ctxt << 17 | static_cast<u64>(c.ALPHA.A | c.ALPHA.B << 2 | c.ALPHA.C << 4 | c.ALPHA.D << 6) << 24 |
               static_cast<u64>(c.ALPHA.FIX) << 32 | static_cast<u64>(c.FBA.FBA) << 40 | static_cast<u64>(env.PABE.PABE) << 41 |
               static_cast<u64>(env.DTHE.DTHE) << 42 | static_cast<u64>(env.COLCLAMP.CLAMP) << 43 | static_cast<u64>(c.ZBUF.PSM) << 48 |
               static_cast<u64>(c.ZBUF.ZMSK) << 56;
        k[1] = static_cast<u64>(c.TEX0.PSM) | static_cast<u64>(c.TEX0.TCC) << 8 | static_cast<u64>(c.TEX0.TFX) << 9 |
               static_cast<u64>(c.TEX0.CPSM) << 12 | static_cast<u64>(c.TEX0.CSM) << 16 | static_cast<u64>(c.TEX1.LCM) << 20 |
               static_cast<u64>(c.TEX1.MXL) << 21 | static_cast<u64>(c.TEX1.MMAG) << 24 | static_cast<u64>(c.TEX1.MMIN) << 25 |
               static_cast<u64>(c.CLAMP.WMS) << 28 | static_cast<u64>(c.CLAMP.WMT) << 30 | static_cast<u64>(c.FRAME.PSM) << 32;
        k[2] = (c.TEST.U64 & 0x7FFFFull) | static_cast<u64>(c.FRAME.FBMSK) << 32;
        ++g_nativeCensus[k];
    }

    const char *nativeProgramName(uint32_t program)
    {
        return program == 1u ? "scenery" : program == 2u ? "characters" : program == 3u ? "specular" : program == 4u ? "clip" : program == 5u ? "effects" : program == 6u ? "2D" : "other";
    }

    std::string nativeCensusText(const CensusKey &k)
    {
        const auto f = [&](int w, int at, int bits) { return static_cast<unsigned>((k[w] >> at) & ((1ull << bits) - 1u)); };
        char key[400];
        std::snprintf(key, sizeof(key),
                      "%s | prim %u iip %u tme %u fge %u abe %u aa1 %u fst %u ctxt %u | tex psm %02x tcc %u tfx %u cpsm %u csm %u | "
                      "tex1 lcm %u mxl %u mmag %u mmin %u | clamp %u %u | alpha %u%u%u%u fix %02x | test ate %u atst %u aref %02x "
                      "afail %u date %u datm %u zte %u ztst %u | fba %u pabe %u dthe %u colclamp %u | frame psm %02x fbmsk %08x | "
                      "zbuf psm %02x zmsk %u",
                      nativeProgramName(f(0, 0, 8)), f(0, 8, 3), f(0, 11, 1), f(0, 12, 1), f(0, 13, 1), f(0, 14, 1), f(0, 15, 1),
                      f(0, 16, 1), f(0, 17, 1), f(1, 0, 6), f(1, 8, 1), f(1, 9, 2), f(1, 12, 4), f(1, 16, 1), f(1, 20, 1), f(1, 21, 3),
                      f(1, 24, 1), f(1, 25, 3), f(1, 28, 2), f(1, 30, 2), f(0, 24, 2), f(0, 26, 2), f(0, 28, 2), f(0, 30, 2), f(0, 32, 8),
                      f(2, 0, 1), f(2, 1, 3), f(2, 4, 8), f(2, 12, 2), f(2, 14, 1), f(2, 15, 1), f(2, 16, 1), f(2, 17, 2), f(0, 40, 1),
                      f(0, 41, 1), f(0, 42, 1), f(0, 43, 1), f(1, 32, 6), f(2, 32, 32), f(0, 48, 6), f(0, 56, 1));
        return key;
    }

    // Census 2 (K, Dec 3): what GSRendererHW decided for the draws of each pair's packet (KamiteNativeDecision), by key;
    // how many draws a packet made; and, for pass-then-fail draws, whether the packet's triangles overlap on screen
    // (the one place pcsx2gs's two passes and the PS2's triangle-by-triangle alpha test can differ).
    std::map<std::string, uint64_t> g_nativeDecisions;
    uint64_t g_nativeDrawsPerPair[3] = {}; // 0, 1, 2+
    uint32_t g_nativePairDraws = 0;
    struct NativeXY
    {
        int32_t x, y;
        bool adc;
    };
    std::vector<NativeXY> g_nativeXY; // the open batch's vertices
    size_t g_nativeXYRecord = 0;      // where the open record's begin in it
    int g_nativeOverlap = -1;          // -1: not worked out yet for the open pair

    // The packet's triangles (strip: each non-ADC vertex from the third on kicks the last three) overlap with
    // positive area somewhere: no edge of either separates them (touching or shared edges don't count).
    bool nativeTrianglesOverlap()
    {
        struct Tri
        {
            int64_t x[3], y[3];
            int64_t minx, maxx, miny, maxy;
            int64_t sign;
        };
        std::vector<Tri> tris;
        for (size_t i = 2; i < g_nativeXY.size(); ++i)
        {
            if (g_nativeXY[i].adc)
                continue;
            Tri t;
            for (int k = 0; k < 3; ++k)
            {
                t.x[k] = g_nativeXY[i - 2 + k].x;
                t.y[k] = g_nativeXY[i - 2 + k].y;
            }
            const int64_t area = (t.x[1] - t.x[0]) * (t.y[2] - t.y[0]) - (t.y[1] - t.y[0]) * (t.x[2] - t.x[0]);
            if (area == 0)
                continue;
            t.sign = area > 0 ? 1 : -1;
            t.minx = std::min({t.x[0], t.x[1], t.x[2]});
            t.maxx = std::max({t.x[0], t.x[1], t.x[2]});
            t.miny = std::min({t.y[0], t.y[1], t.y[2]});
            t.maxy = std::max({t.y[0], t.y[1], t.y[2]});
            tris.push_back(t);
        }
        const auto separates = [](const Tri &a, const Tri &b) {
            for (int e = 0; e < 3; ++e)
            {
                const int64_t ex = a.x[(e + 1) % 3] - a.x[e], ey = a.y[(e + 1) % 3] - a.y[e];
                bool outside = true;
                for (int k = 0; k < 3 && outside; ++k)
                    outside = a.sign * (ex * (b.y[k] - a.y[e]) - ey * (b.x[k] - a.x[e])) <= 0;
                if (outside)
                    return true;
            }
            return false;
        };
        for (size_t i = 0; i < tris.size(); ++i)
            for (size_t j = i + 1; j < tris.size(); ++j)
            {
                const Tri &a = tris[i], &b = tris[j];
                if (a.maxx <= b.minx || b.maxx <= a.minx || a.maxy <= b.miny || b.maxy <= a.miny)
                    continue;
                if (!separates(a, b) && !separates(b, a))
                    return true;
            }
        return false;
    }
}

namespace pcsx2gs
{
    bool g_nativeRecordOpen = false; // a native record whose packet has not ended yet (GS thread)
    bool g_nativeBatchOpen = false;  // native records wait in the GS's pending draw (batching; GSState::Transfer / FlushDraw)
    bool g_nativeShadowPair = false; // ... and the batch is shadowed: the GS draws it, the native side is compared (dev)
    bool g_nativeLivePair = false;   // ... and it is live: GSRendererHW::Draw hands it to HW::Live first
    void NativeFlushed(GSState &gs, bool prim_flushed); // GSState::FlushDraw (below)
    void NativeDrawGate(GSState &gs);                    // GSState::FlushPrim (below)
    bool NativeTake(GSState &gs, u32 count);             // B: GSState::GIFPackedRegHandlerSTQRGBAXYZF2 (below)
    bool NativeTraceSkip();                              // B: GSState::FlushPrim (below)
    void NativeTraceDone(GSState &gs);
    bool g_nativeCap = false;        // GSRendererHW::Draw's capture points record (KM_CAP): a shadow pair, or a live
                                     // hand-back whose check is armed (NativeRender.cpp HW::Live)
    // B (rung5-map.md "B grill"): a live record's packet may be taken from the native queue (GSState's handler)
    bool g_nativeTake = false;
    // Step 6 (rung5-map.md "6a map"): the open record's tag; the qwords of its packet still to drop at Gif() (6a)
    uint64_t g_nativeRecordTag[2] = {};
    uint32_t g_nativeSkipQwc = 0;
    const GIFPackedReg *NativeRebuild();
    const GSVertex *NativeQueueVertices();
    void NativeMaterialise(GSState &gs, u8 why);

    void NativeDecisionMet(const char *key, bool pass_then_fail)
    {
        ++g_nativePairDraws;
        std::string k = key;
        if (pass_then_fail)
        {
            if (g_nativeOverlap < 0)
                g_nativeOverlap = nativeTrianglesOverlap() ? 1 : 0;
            k += g_nativeOverlap ? " | tris overlap yes" : " | tris overlap no";
        }
        ++g_nativeDecisions[k];
    }
}

// Census 3 (1e's map, K's grill Dec 3): the branches GSRendererHW::Draw took past its early skips for the pair's packet
// (KM_PATH: their source lines), per line and per whole path; what 1e's own lookups have to mirror (the rest declined).
namespace
{
    std::map<uint16_t, uint64_t> g_nativePathLines;
    std::map<std::string, uint64_t> g_nativePaths;
    uint64_t g_nativePathPairs = 0;

    void nativePathMet(const GSRendererHW &hw)
    {
        uint32_t n = 0;
        const u16 *lines = hw.KamiteNativePath(n);
        if (n == 0)
            return;
        ++g_nativePathPairs;
        std::string key;
        char num[8];
        for (uint32_t i = 0; i < n; ++i)
        {
            ++g_nativePathLines[lines[i]];
            std::snprintf(num, sizeof(num), i ? " %u" : "%u", static_cast<unsigned>(lines[i]));
            key += num;
        }
        ++g_nativePaths[key];
    }
}

namespace
{
    // Batching (K, Dec 4; rung5-map.md "Batching"): without the GS's draw buffering hack (off in pcsx2gs) the GS's
    // pending draw is one run of packets; a native batch is that run's records, closed where the GS flushes it.
    bool nativeBatching() { return !GSConfig.UserHacks_DrawBuffering; }

    void nativeBatchOpen()
    {
        const int mode = pcsx2gs::g_nativeMode.load(std::memory_order_relaxed);
        pcsx2gs::g_nativeLivePair = mode == 2 && g_gs_device && g_gs_device->GetRenderAPI() == RenderAPI::Vulkan;
        pcsx2gs::g_nativeShadowPair = !pcsx2gs::g_nativeLivePair;
        pcsx2gs::g_nativeCap = pcsx2gs::g_nativeShadowPair;
        if (pcsx2gs::g_nativeShadowPair)
        {
            g_nativeXY.clear();
            g_nativeOverlap = -1;
            g_nativePairDraws = 0;
            if (GSRendererHW *hw = dynamic_cast<GSRendererHW *>(g_gs_renderer.get()))
                hw->KamiteNativePathReset(); // census 3: only this batch's Draw is tallied
        }
        pcsx2gs::g_nativeBatchOpen = true;
        pcsx2gs::native::BatchBegin(); // build 1c: the records the native draw is made from
    }

    // The batch's end: its GS draw went (prim_flushed: FlushPrim ran, inside FlushDraw with the draw's context) or it
    // kept no triangle.
    void nativeBatchClose(bool prim_flushed)
    {
        // step 6: taken records still in the native queue (a batch that kept no triangle): the queue kept aside, copied
        // into the GS's buffers only if something reads them before the next record's PRIM restart drops them
        if (g_gs_renderer && g_gs_renderer->m_km_virtual)
            pcsx2gs::native::QueueDetach();
        if (pcsx2gs::g_nativeShadowPair && pcsx2gs::native::BatchRecords() != 0u)
        {
            ++g_nativeDrawsPerPair[g_nativePairDraws < 2u ? g_nativePairDraws : 2u];
            if (GSRendererHW *hw = dynamic_cast<GSRendererHW *>(g_gs_renderer.get()))
            {
                if (g_nativePairDraws == 0u)
                    hw->KamiteNativeNoDraw(prim_flushed); // would the native draw have kept a triangle the GS culled?
                nativePathMet(*hw);
                pcsx2gs::native::HW::Own(*hw); // build 1e: the native derivation against what the GS's Draw computed
            }
        }
        if (pcsx2gs::g_nativeLivePair)
            pcsx2gs::native::LiveEnd();
        pcsx2gs::native::End();
        pcsx2gs::g_nativeBatchOpen = false;
        pcsx2gs::g_nativeShadowPair = false;
        pcsx2gs::g_nativeLivePair = false;
        pcsx2gs::g_nativeCap = false;
    }
}

// GSState::FlushPrim (GS thread): the pending draw is the batch only when it holds exactly the batch's records'
// triangles (the native rebuild = the GS's buffer); else it held other packets' too (merged as with =0) and stays the
// GS's, its native pair dropped.
void pcsx2gs::NativeDrawGate(GSState &gs)
{
    if (!pcsx2gs::g_nativeShadowPair && !pcsx2gs::g_nativeLivePair)
        return;
    if (pcsx2gs::native::HW::Gate(gs))
        return;
    ++g_nativeStats.foreign;
    pcsx2gs::g_nativeShadowPair = false;
    pcsx2gs::g_nativeLivePair = false;
    pcsx2gs::g_nativeCap = false;
}

// B (GS thread; rung5-map.md "B grill"): GSState::GIFPackedRegHandlerSTQRGBAXYZF2 at a live record's packet, after its
// CheckFlushes: the GS takes the record's vertices from the native queue (true), or parses the packet (false; the check
// compares the parse with B's take at the loop's end).
bool pcsx2gs::NativeTake(GSState &gs, u32 count)
{
    if (!pcsx2gs::g_nativeLivePair)
        return false;
    return pcsx2gs::native::HW::Take(gs, count);
}

bool pcsx2gs::NativeTraceSkip() { return pcsx2gs::native::HW::TraceSkip(); }
void pcsx2gs::NativeTraceDone(GSState &gs) { pcsx2gs::native::HW::TraceDone(gs); }

// Step 6 (GS thread; rung5-map.md "6a map"): the open record as its packet's data (GSState's handler when the record
// path sent none and B did not take it), the native queue (FlushPrim's leftover from virtual contents), materialising.
const GIFPackedReg *pcsx2gs::NativeRebuild()
{
    uint32_t n = 0;
    const Pcsx2GsNativeVertex *v = pcsx2gs::native::RecordVertices(n);
    return reinterpret_cast<const GIFPackedReg *>(pcsx2gs::native::HW::Rebuild(g_nativeRecordTag, v, n, false));
}
const GSVertex *pcsx2gs::NativeQueueVertices() { return pcsx2gs::native::QueueVertices(); }
void pcsx2gs::NativeMaterialise(GSState &gs, u8 why) { pcsx2gs::native::HW::Materialise(gs, why); }

// The record path applied the record; its packet, when it still comes (6b sends none unless a PATH1 filter is installed
// or the packet is not the record's shape), is dropped here. True: nothing left of this transfer.
bool pcsx2gs::NativeDropPacket(const uint8_t *&data, uint32_t &qwc)
{
    if (g_nativeSkipQwc == 0)
        return false;
    if (qwc < g_nativeSkipQwc)
    {
        // never seen: the side packet and its packet go as one submit; the GS gets the rest as it would have
        ++g_nativeStats.dropMismatch;
        g_nativeSkipQwc = 0;
        return false;
    }
    ++g_nativeStats.dropped;
    data += static_cast<size_t>(g_nativeSkipQwc) * 16u;
    qwc -= g_nativeSkipQwc;
    g_nativeSkipQwc = 0;
    return qwc == 0;
}

namespace
{
    // A record whose packet was omitted (6b) and that no record path applied: the GS gets the packet rebuilt from it.
    void nativeSendRebuilt(const Pcsx2GsNativeDraw &draw)
    {
        const u8 *p = pcsx2gs::native::HW::Rebuild(draw.tag, draw.vertices, draw.count, true);
        ++g_nativeStats.sentRebuilt;
        GSgifTransfer(p, 1u + 3u * draw.count);
    }
}

// GSState::FlushDraw (GS thread): the GS's pending draw went, or held no triangle; a record whose packet is on its way
// starts the next batch.
void pcsx2gs::NativeFlushed(GSState &, bool prim_flushed)
{
    // the open record's vertices move to the next batch's overlap test
    std::vector<NativeXY> record;
    if (pcsx2gs::g_nativeRecordOpen && pcsx2gs::g_nativeShadowPair && g_nativeXYRecord <= g_nativeXY.size())
        record.assign(g_nativeXY.begin() + static_cast<std::ptrdiff_t>(g_nativeXYRecord), g_nativeXY.end());
    nativeBatchClose(prim_flushed);
    if (pcsx2gs::g_nativeRecordOpen)
    {
        nativeBatchOpen();
        if (pcsx2gs::g_nativeShadowPair)
        {
            g_nativeXY = std::move(record);
            g_nativeXYRecord = 0;
        }
    }
}

// Native draws only on Vulkan with native_render on: anywhere else (Direct3D 11, or Vulkan that fell back to it) the
// records are ignored and the GS parses every packet itself, as with =0.
static bool nativeDrawsOn()
{
    return pcsx2gs::g_nativeMode.load(std::memory_order_relaxed) != 0 && g_gs_device &&
           g_gs_device->GetRenderAPI() == RenderAPI::Vulkan;
}

// 1: native draws are drawn here (Vulkan); the port asks before it sends what only they can draw (the screen effects).
PCSX2GS_EXPORT uint32_t pcsx2gs_native_on(void)
{
    return g_open && nativeDrawsOn() && pcsx2gs::screen::Ready() ? 1u : 0u;
}

static bool g_screenDraw = false; // the draw was a screen effect: nothing to end

PCSX2GS_EXPORT void pcsx2gs_native_draw(const Pcsx2GsNativeDraw *draw)
{
    if (!draw || !g_open || !g_gs_renderer)
        return;
    const HostFpuMode fpu;
    if (!nativeDrawsOn())
    {
        if (draw->packet_omitted && draw->program != PCSX2GS_SCREEN_PROGRAM) // step 6b: no packet follows, and no native draw here (Direct3D 11): the GS parses it
            nativeSendRebuilt(*draw);
        return;
    }
    if (draw->program == PCSX2GS_SCREEN_PROGRAM) // a screen effect: after everything the GS has pending
    {
        Pcsx2GsScreenOp op;
        std::memcpy(&op, draw->vertices, sizeof(op));
        g_screenDraw = true;
        if (op.kind == PCSX2GS_SCREEN_MOVIE)
        {
            const size_t head = offsetof(Pcsx2GsScreenOp, table);
            pcsx2gs::screen::Movie(op, reinterpret_cast<const uint8_t *>(draw->vertices) + head, draw->count * sizeof(Pcsx2GsNativeVertex) - head);
            pcsx2gs::frame::GsScreen(op.kind);
            return;
        }
        g_gs_renderer->Flush(GSState::GSFlushReason::UNKNOWN);
        if (!pcsx2gs::screen::Run(op)) // its own packet, then
        {
            alignas(16) u8 packet[sizeof(op.table)];
            std::memcpy(packet, op.table, sizeof(packet));
            // the frame list's check: the GS's draws of the op's own packet are not in the list (it has the op)
            pcsx2gs::frame::GsFallback(true);
            GSgifTransfer(packet, std::min<u32>(op.count, sizeof(packet) / 16u));
            if (pcsx2gs::frame::On())
                g_gs_renderer->Flush(GSState::GSFlushReason::UNKNOWN);
            pcsx2gs::frame::GsFallback(false);
        }
        if (pcsx2gs::g_pixelProbeFrame >= 0) // the swap's step 3 (dev): KAMITE_GS_PIXEL
            pcsx2gs::PixelProbe("screen op");
        pcsx2gs::frame::GsScreen(op.kind);
        return;
    }
    if (pcsx2gs::g_nativeRecordOpen)
        ++g_nativeStats.unpaired;
    if (!nativeBatching())
    {
        // no batching (the GS's draw buffering hack): every record alone, as before
        if (pcsx2gs::g_nativeBatchOpen)
            nativeBatchClose(false);
        g_gs_renderer->Flush(GSState::GSFlushReason::UNKNOWN);
    }
    else if (pcsx2gs::g_nativeBatchOpen && g_gs_renderer->KamitePendingIndices() == 0u)
        nativeBatchClose(false); // no triangle kept since the GS's last flush: nothing to join
    // Never a flush of ours here (K, Dec 4): the GS groups its draws as with =0; a draw holding other packets'
    // triangles too stays the GS's (NativeDrawGate)
    ++g_nativeStats.draws;
    g_nativeStats.vertices += draw->count;
    ++g_nativeStats.byProgram[draw->program & 7u];
    g_nativeStats.verticesBy[draw->program & 7u] += draw->count;
    if (!pcsx2gs::g_nativeBatchOpen)
        nativeBatchOpen();
    if (pcsx2gs::g_nativeShadowPair || pcsx2gs::g_nativeChecks.load(std::memory_order_relaxed))
        nativeCensus(*draw);
    if (pcsx2gs::g_nativeShadowPair)
    {
        // the batch's vertices for the overlap test, each record's strip restarting (its first two make no triangle)
        const size_t at = g_nativeXY.size();
        g_nativeXYRecord = at;
        g_nativeXY.resize(at + draw->count);
        for (uint32_t i = 0; i < draw->count; ++i)
            g_nativeXY[at + i] = {draw->vertices[i].x, draw->vertices[i].y, i < 2u || draw->vertices[i].adc != 0};
        g_nativeOverlap = -1;
    }
    pcsx2gs::g_nativeRecordOpen = true;
    pcsx2gs::native::RecordBegin(*draw);
    pcsx2gs::g_nativeTake = pcsx2gs::native::QueueOn(); // B: a live batch's record
    // Step 6 (rung5-map.md "6a map"): a live record applied from the record itself (the GS's tag step, then B's take or
    // the GS's loop over the rebuilt packet); its packet, when it still comes (6a), is dropped at Gif()
    pcsx2gs::g_nativeRecordTag[0] = draw->tag[0];
    pcsx2gs::g_nativeRecordTag[1] = draw->tag[1];
    pcsx2gs::g_nativeSkipQwc = 0;
    if (pcsx2gs::g_nativeTake && g_gs_renderer->KamiteRecordPacket(draw->tag, draw->count))
    {
        ++g_nativeStats.recordPath;
        if (!draw->packet_omitted)
            pcsx2gs::g_nativeSkipQwc = 1u + 3u * draw->count;
    }
    else if (draw->packet_omitted)
        nativeSendRebuilt(*draw);
}

PCSX2GS_EXPORT void pcsx2gs_native_draw_end(void)
{
    if (!g_open || !g_gs_renderer || !nativeDrawsOn())
        return;
    if (std::exchange(g_screenDraw, false))
        return;
    const HostFpuMode fpu;
    if (!pcsx2gs::g_nativeRecordOpen)
        ++g_nativeStats.unpaired;
    pcsx2gs::native::RecordEnd();
    pcsx2gs::g_nativeRecordOpen = false;
    pcsx2gs::g_nativeTake = false;
    if (!nativeBatching())
        g_gs_renderer->Flush(GSState::GSFlushReason::UNKNOWN); // FlushDraw closes the batch
}

// Build 1d: the first native draws that differ from the GS's, as <base>.render.<k>.{gs,native,diff}.png; the count.
PCSX2GS_EXPORT uint32_t pcsx2gs_native_evidence(const char *base)
{
    return pcsx2gs::native::Evidence(base);
}

// The live grill's picture digest: <base>.pic.bin (compat/NativeRenderVK.cpp Pictures); the frames written.
PCSX2GS_EXPORT uint32_t pcsx2gs_native_pictures(const char *base)
{
    return pcsx2gs::native::Pictures(base);
}

PCSX2GS_EXPORT uint32_t pcsx2gs_native_report(char *dst, uint32_t size)
{
    std::string text;
    char line[512];
    std::snprintf(line, sizeof(line),
                  "native draws %llu (vertices %llu; scenery %llu (vertices %llu), characters %llu (vertices %llu), specular %llu "
                  "(vertices %llu), clip %llu (vertices %llu), effects %llu (vertices %llu), 2D %llu (vertices %llu)), unpaired %llu\n",
                  static_cast<unsigned long long>(g_nativeStats.draws), static_cast<unsigned long long>(g_nativeStats.vertices),
                  static_cast<unsigned long long>(g_nativeStats.byProgram[1]), static_cast<unsigned long long>(g_nativeStats.verticesBy[1]),
                  static_cast<unsigned long long>(g_nativeStats.byProgram[2]), static_cast<unsigned long long>(g_nativeStats.verticesBy[2]),
                  static_cast<unsigned long long>(g_nativeStats.byProgram[3]), static_cast<unsigned long long>(g_nativeStats.verticesBy[3]),
                  static_cast<unsigned long long>(g_nativeStats.byProgram[4]), static_cast<unsigned long long>(g_nativeStats.verticesBy[4]),
                  static_cast<unsigned long long>(g_nativeStats.byProgram[5]), static_cast<unsigned long long>(g_nativeStats.verticesBy[5]),
                  static_cast<unsigned long long>(g_nativeStats.byProgram[6]), static_cast<unsigned long long>(g_nativeStats.verticesBy[6]),
                  static_cast<unsigned long long>(g_nativeStats.unpaired));
    text += line;
    text += pcsx2gs::screen::Report();
    text += pcsx2gs::frame::Report();
    // batching's check (K, Dec 4): the GS's draws (FlushPrim with triangles) since the start, any mode; live draws as
    // many as =0 but where a native run meets a GS-drawn packet
    std::snprintf(line, sizeof(line), "GS draws %llu; batches the GS drew with other packets' triangles %llu\n",
                  static_cast<unsigned long long>(GSState::s_n), static_cast<unsigned long long>(g_nativeStats.foreign));
    text += line;
    // step 6 (rung5-map.md "6a map")
    std::snprintf(line, sizeof(line), "record path %llu; packets dropped %llu (not the expected packet %llu); sent rebuilt %llu\n",
                  static_cast<unsigned long long>(g_nativeStats.recordPath), static_cast<unsigned long long>(g_nativeStats.dropped),
                  static_cast<unsigned long long>(g_nativeStats.dropMismatch), static_cast<unsigned long long>(g_nativeStats.sentRebuilt));
    text += line;
    if (g_gsCpuFrames > 1)
    {
        const double cpu = static_cast<double>(g_gsCpuLast - g_gsCpuFirst);
#ifdef _WIN32
        std::snprintf(line, sizeof(line), "GS thread CPU: %.1f M cycles over %u frames = %.1f k cycles a frame\n", cpu / 1e6,
                      g_gsCpuFrames - 1, cpu / 1e3 / (g_gsCpuFrames - 1));
#else
        std::snprintf(line, sizeof(line), "GS thread CPU: %.1f ms over %u frames = %.1f us a frame\n", cpu / 1e6,
                      g_gsCpuFrames - 1, cpu / 1e3 / (g_gsCpuFrames - 1));
#endif
        text += line;
    }
    // B (rung5-map.md "B grill" Q4): our records' share of the vertices the GS gets (taken from the native queue, or
    // kicked by the GS's own VertexKick), any mode
    {
        const uint64_t taken = pcsx2gs::native::TakenVertices();
        const uint64_t all = taken + GSState::s_km_vertices;
        std::snprintf(line, sizeof(line),
                      "vertices the GS got %llu: taken from native records %llu (%.1f%%), kicked by the GS %llu (native records' "
                      "%llu of them)\n",
                      static_cast<unsigned long long>(all), static_cast<unsigned long long>(taken),
                      all ? 100.0 * static_cast<double>(taken) / static_cast<double>(all) : 0.0,
                      static_cast<unsigned long long>(GSState::s_km_vertices),
                      static_cast<unsigned long long>(g_nativeStats.vertices > taken ? g_nativeStats.vertices - taken : 0u));
        text += line;
    }
    // the census, by program, most frequent first (shadow; live with the dev checks on)
    {
        std::vector<std::pair<uint64_t, const CensusKey *>> census;
        for (const auto &[key, n] : g_nativeCensus)
            census.emplace_back(n, &key);
        std::sort(census.begin(), census.end(), [](const auto &a, const auto &b) {
            const uint64_t pa = (*a.second)[0] & 0xFFu, pb = (*b.second)[0] & 0xFFu;
            return pa != pb ? pa < pb : a.first > b.first;
        });
        std::snprintf(line, sizeof(line), "GS states met (%zu):\n", census.size());
        text += line;
        for (const auto &[n, key] : census)
        {
            std::snprintf(line, sizeof(line), "  %10llu  ", static_cast<unsigned long long>(n));
            text += line;
            text += nativeCensusText(*key);
            text += '\n';
        }
    }
    std::vector<std::pair<uint64_t, const std::string *>> keys;
    // census 2: the renderer's decisions, most frequent first
    std::snprintf(line, sizeof(line), "GS draws per native draw's packet: 0 %llu, 1 %llu, 2+ %llu\n",
                  static_cast<unsigned long long>(g_nativeDrawsPerPair[0]), static_cast<unsigned long long>(g_nativeDrawsPerPair[1]),
                  static_cast<unsigned long long>(g_nativeDrawsPerPair[2]));
    text += line;
    keys.clear();
    for (const auto &[key, n] : g_nativeDecisions)
        keys.emplace_back(n, &key);
    std::sort(keys.begin(), keys.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    std::snprintf(line, sizeof(line), "GS decisions met (%zu):\n", keys.size());
    text += line;
    for (const auto &[n, key] : keys)
    {
        std::snprintf(line, sizeof(line), "  %10llu  ", static_cast<unsigned long long>(n));
        text += line;
        text += *key;
        text += '\n';
    }
    // census 3: Draw's branches (GSRendererHW.cpp lines) for the pairs whose Draw got past its early skips
    std::snprintf(line, sizeof(line), "Draw's branches past its early skips (census 3; GSRendererHW.cpp lines), %llu pairs:",
                  static_cast<unsigned long long>(g_nativePathPairs));
    text += line;
    for (const auto &[ln, n] : g_nativePathLines)
    {
        std::snprintf(line, sizeof(line), " %u:%llu", static_cast<unsigned>(ln), static_cast<unsigned long long>(n));
        text += line;
    }
    text += '\n';
    keys.clear();
    for (const auto &[key, n] : g_nativePaths)
        keys.emplace_back(n, &key);
    std::sort(keys.begin(), keys.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    std::snprintf(line, sizeof(line), "Draw's paths (%zu, the 40 most frequent):\n", keys.size());
    text += line;
    for (size_t i = 0; i < keys.size() && i < 40; ++i)
    {
        std::snprintf(line, sizeof(line), "  %10llu  ", static_cast<unsigned long long>(keys[i].first));
        text += line;
        text += *keys[i].second;
        text += '\n';
    }
    text += pcsx2gs::native::Report(); // builds 1c / 1d
    text += pcsx2gs::tex::Report();    // the swap's step 1
    const uint32_t len = static_cast<uint32_t>(text.size());
    if (dst && size)
    {
        const uint32_t k = len < size - 1u ? len : size - 1u;
        std::memcpy(dst, text.data(), k);
        dst[k] = '\0';
    }
    return len;
}
