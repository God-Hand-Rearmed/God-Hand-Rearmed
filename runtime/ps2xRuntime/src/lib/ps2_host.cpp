// The host layer (ps2_host.h): the game's SDL3 window; raylib's for the launcher.
#include "ps2_host.h"
#include "raylib.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>

#if defined(PS2X_HAS_SDL_VIDEO)
#include <SDL3/SDL.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__)
extern "C" void glfwInitHint(int hint, int value); // raylib's GLFW (no headers on the include path)
#endif

namespace ps2x::host
{
    namespace
    {
        Vec2 V(Vector2 v) { return {v.x, v.y}; }
        std::atomic<DeviceEventFn> g_deviceEvents{nullptr};
        std::atomic<PresentFn> g_presenter{nullptr};
        std::atomic<UiFn> g_ui{nullptr};
        std::atomic<DeviceEventFn> g_uiEvents{nullptr};
        std::atomic<WindowPrepFn> g_windowPrep{nullptr};
        std::atomic<WindowReleaseFn> g_windowRelease{nullptr};
    } // namespace

    void SetWindowPrep(WindowPrepFn fn) { g_windowPrep.store(fn, std::memory_order_release); }
    void SetWindowRelease(WindowReleaseFn fn) { g_windowRelease.store(fn, std::memory_order_release); }

    void SetUi(UiFn fn) { g_ui.store(fn, std::memory_order_release); }
    UiFn Ui() { return g_ui.load(std::memory_order_acquire); }
    void SetUiEvents(DeviceEventFn fn) { g_uiEvents.store(fn, std::memory_order_release); }

    void SetDeviceEvents(DeviceEventFn fn) { g_deviceEvents.store(fn, std::memory_order_release); }
    void SetPresenter(PresentFn fn) { g_presenter.store(fn, std::memory_order_release); }
    PresentFn Presenter() { return g_presenter.load(std::memory_order_acquire); }
    namespace
    {
        std::atomic<uint64_t> g_presented{0u};
    }
    void NotePresented() { g_presented.fetch_add(1u, std::memory_order_relaxed); }
    uint64_t Presented() { return g_presented.load(std::memory_order_relaxed); }

    namespace
    {
        std::mutex g_overlaysMutex; // the overlays' arrival against a menu opened before it
        const Overlays *g_overlays = nullptr;
        void *g_menuDraw = nullptr, *g_menuUser = nullptr;
    }
    void SetOverlays(const Overlays *overlays)
    {
        std::lock_guard<std::mutex> lock(g_overlaysMutex);
        g_overlays = overlays;
        if (g_overlays)
            g_overlays->menu(g_menuDraw, g_menuUser);
    }
    void SetOsd(const char *top, uint32_t topRgba, float topAlpha, const char *bottom)
    {
        std::lock_guard<std::mutex> lock(g_overlaysMutex);
        if (g_overlays)
            g_overlays->osd(top, topRgba, topAlpha, bottom);
    }
    void SetMenu(void *draw, void *user)
    {
        std::lock_guard<std::mutex> lock(g_overlaysMutex);
        g_menuDraw = draw, g_menuUser = user;
        if (g_overlays)
            g_overlays->menu(draw, user);
    }
    void SetMenuInput(const void *input)
    {
        std::lock_guard<std::mutex> lock(g_overlaysMutex);
        if (g_overlays && input)
            g_overlays->menuInput(input);
    }

#if defined(__linux__) && !defined(__ANDROID__)
    void PreferX11()
    {
        constexpr int kGlfwPlatform = 0x00050003, kGlfwPlatformX11 = 0x00060004; // GLFW_PLATFORM, GLFW_PLATFORM_X11
        if (const char *display = std::getenv("DISPLAY"); display && *display)
            glfwInitHint(kGlfwPlatform, kGlfwPlatformX11);
    }
#else
    void PreferX11() {}
#endif

#if defined(PS2X_HAS_SDL_VIDEO)
    namespace
    {
        // raylib KeyboardKey (GLFW's codes, 0..348) <-> SDL_Scancode (tools/host/key_table.py)
        constexpr int kKeys = 349;
        struct KeyMaps
        {
            std::array<int16_t, kKeys> toSdl{};
            std::array<int16_t, SDL_SCANCODE_COUNT> toRay{};
            KeyMaps()
            {
                toSdl.fill(-1);
                toRay.fill(0);
#define PS2X_HOST_KEY(ray, rayValue, sdl, sdlValue)                                                                    \
    static_assert(static_cast<int>(ray) == (rayValue) && static_cast<int>(sdl) == (sdlValue), #ray " / " #sdl);        \
    toSdl[rayValue] = static_cast<int16_t>(sdlValue);                                                                  \
    toRay[sdlValue] = static_cast<int16_t>(rayValue);
#include "ps2_host_keys.inc"
#undef PS2X_HOST_KEY
            }
        };
        const KeyMaps &Keys()
        {
            static const KeyMaps maps;
            return maps;
        }

        SDL_Window *g_window = nullptr;
        std::atomic<bool> g_open{false}; // g_window made (read by other threads' IsKeyDown)
        bool g_quit = false;
        // held keys are read from other threads (the pad sampler); presses are main-thread state of the last poll
        std::array<std::atomic<bool>, kKeys> g_held{};
        std::array<bool, kKeys> g_pressed{};
        std::deque<int> g_pressQueue;
        uint32_t g_mouseHeld = 0u, g_mousePressed = 0u; // bit = raylib's button number
        float g_mouseX = 0.0f, g_mouseY = 0.0f, g_dx = 0.0f, g_dy = 0.0f, g_wheel = 0.0f;
        bool g_cursorHidden = false;
        uint64_t g_lastPoll = 0u;
        float g_frameTime = 1.0f / 60.0f;

        // raylib's mouse buttons (LEFT 0, RIGHT 1, MIDDLE 2, SIDE 3, EXTRA 4) -> SDL's (LEFT 1, MIDDLE 2, RIGHT 3, X1 4, X2 5)
        int RayButton(int sdlButton)
        {
            switch (sdlButton)
            {
            case SDL_BUTTON_LEFT: return MOUSE_BUTTON_LEFT;
            case SDL_BUTTON_RIGHT: return MOUSE_BUTTON_RIGHT;
            case SDL_BUTTON_MIDDLE: return MOUSE_BUTTON_MIDDLE;
            case SDL_BUTTON_X1: return MOUSE_BUTTON_SIDE;
            case SDL_BUTTON_X2: return MOUSE_BUTTON_EXTRA;
            default: return -1;
            }
        }

        void ReleaseAll()
        {
            for (auto &k : g_held)
                k.store(false, std::memory_order_relaxed);
            g_mouseHeld = 0u;
        }

        SDL_DisplayID Display(int monitor)
        {
            int count = 0;
            SDL_DisplayID *ids = SDL_GetDisplays(&count);
            SDL_DisplayID id = 0;
            if (ids && monitor >= 0 && monitor < count)
                id = ids[monitor];
            SDL_free(ids);
            return id;
        }
    } // namespace

    bool sdl() { return true; }

    void *sdlWindow() { return g_window; }
    bool OwnsEventQueue() { return g_window != nullptr; }

    bool OpenSdlWindow(const char *title, int width, int height, bool hidden)
    {
        if (g_window)
            return true;
#if defined(__ANDROID__)
        // before SDL's video starts: landscape either way round, and Back is the game's, not the activity's end
        SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
        SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
#elif defined(__linux__)
        // SDL3 is built without Wayland (CMakeLists.txt); GLFW's launcher window is put on X11 too (PreferX11)
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
#endif
        if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO))
        {
            std::fprintf(stderr, "[window] SDL's video didn't start: %s\n", SDL_GetError());
            return false;
        }
        SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
        if (const WindowPrepFn prep = g_windowPrep.load(std::memory_order_acquire))
            flags |= static_cast<SDL_WindowFlags>(prep()); // the new renderer: OpenGL ES's window when nothing else would open
        if (hidden)
            flags |= SDL_WINDOW_HIDDEN;
        g_window = SDL_CreateWindow(title, width, height, flags);
        if (!g_window)
        {
            std::fprintf(stderr, "[window] SDL_CreateWindow failed: %s\n", SDL_GetError());
            return false;
        }
        (void)Keys();
        g_open.store(true, std::memory_order_release);
        g_lastPoll = SDL_GetTicksNS();
        std::fprintf(stderr, "[window] SDL window %dx%d (%s)\n", width, height, SDL_GetCurrentVideoDriver());
        return true;
    }

    // The calls below go to SDL with the switch on, except while the port's launcher has raylib's window and the SDL one
    // is not made yet (the launcher stays raylib's until step 4 F; it crashed on raylib calls without raylib's window)
    static bool routed() { return sdl() && (g_window || !::IsWindowReady()); }

    void *NativeWindow()
    {
        if (!g_window)
            return nullptr;
        const SDL_PropertiesID props = SDL_GetWindowProperties(g_window);
#if defined(_WIN32)
        return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(__ANDROID__)
        return SDL_GetPointerProperty(props, SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr);
#else
        return reinterpret_cast<void *>(static_cast<uintptr_t>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)));
#endif
    }

    void PollInputEvents()
    {
        if (!routed() || !g_window)
            return ::PollInputEvents();
        g_pressed.fill(false);
        g_pressQueue.clear();
        g_mousePressed = 0u;
        g_dx = g_dy = g_wheel = 0.0f;
        const uint64_t now = SDL_GetTicksNS();
        g_frameTime = static_cast<float>(static_cast<double>(now - g_lastPoll) * 1e-9);
        g_lastPoll = now;
        const DeviceEventFn devices = g_deviceEvents.load(std::memory_order_acquire);
        const DeviceEventFn ui = g_uiEvents.load(std::memory_order_acquire);
        SDL_Event e;
        while (SDL_PollEvent(&e))
        {
            if (ui)
                ui(&e);
            switch (e.type)
            {
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
            {
                const int key = e.key.scancode < SDL_SCANCODE_COUNT ? Keys().toRay[e.key.scancode] : 0;
                if (key <= 0 || key >= kKeys)
                    break;
                const bool down = e.type == SDL_EVENT_KEY_DOWN;
                if (down && !e.key.repeat && !g_held[key].load(std::memory_order_relaxed))
                {
                    g_pressed[key] = true;
                    g_pressQueue.push_back(key);
                }
                g_held[key].store(down, std::memory_order_relaxed);
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
            {
                const int b = RayButton(e.button.button);
                if (b < 0)
                    break;
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
                    g_mouseHeld |= 1u << b, g_mousePressed |= 1u << b;
                else
                    g_mouseHeld &= ~(1u << b);
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
                g_mouseX = e.motion.x, g_mouseY = e.motion.y;
                g_dx += e.motion.xrel, g_dy += e.motion.yrel;
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                g_wheel += e.wheel.y;
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                ReleaseAll();
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            case SDL_EVENT_QUIT:
                g_quit = true;
                break;
            default:
                if (devices && e.type >= SDL_EVENT_JOYSTICK_AXIS_MOTION && e.type < SDL_EVENT_FINGER_DOWN)
                    devices(&e);
                break;
            }
        }
    }

    bool WindowShouldClose() { return routed() && g_window ? g_quit : ::WindowShouldClose(); }

    bool IsKeyDown(int key)
    {
        if (!routed() || !g_open.load(std::memory_order_acquire))
            return ::IsKeyDown(key);
        return key > 0 && key < kKeys && g_held[key].load(std::memory_order_relaxed);
    }
    bool IsKeyPressed(int key)
    {
        if (!routed() || !g_window)
            return ::IsKeyPressed(key);
        return key > 0 && key < kKeys && g_pressed[key];
    }
    int GetKeyPressed()
    {
        if (!routed() || !g_window)
            return ::GetKeyPressed();
        if (g_pressQueue.empty())
            return 0;
        const int key = g_pressQueue.front();
        g_pressQueue.pop_front();
        return key;
    }
    bool IsMouseButtonDown(int b) { return routed() && g_window ? b >= 0 && b < 32 && (g_mouseHeld >> b & 1u) : ::IsMouseButtonDown(b); }
    bool IsMouseButtonPressed(int b) { return routed() && g_window ? b >= 0 && b < 32 && (g_mousePressed >> b & 1u) : ::IsMouseButtonPressed(b); }
    Vec2 GetMousePosition() { return routed() && g_window ? Vec2{g_mouseX, g_mouseY} : V(::GetMousePosition()); }
    Vec2 GetMouseDelta() { return routed() && g_window ? Vec2{g_dx, g_dy} : V(::GetMouseDelta()); }
    float GetMouseWheelMove() { return routed() && g_window ? g_wheel : ::GetMouseWheelMove(); }
    float GetFrameTime() { return routed() && g_window ? g_frameTime : ::GetFrameTime(); }

    void EnableCursor()
    {
        if (!routed() || !g_window)
            return ::EnableCursor();
        SDL_SetWindowRelativeMouseMode(g_window, false);
        SDL_ShowCursor();
        g_cursorHidden = false;
    }
    void DisableCursor()
    {
        if (!routed() || !g_window)
            return ::DisableCursor();
        SDL_SetWindowRelativeMouseMode(g_window, true);
        g_cursorHidden = true;
    }
    bool IsCursorHidden() { return routed() && g_window ? g_cursorHidden : ::IsCursorHidden(); }
    void ShowCursor()
    {
        if (!routed() || !g_window)
            return ::ShowCursor();
        SDL_ShowCursor();
        g_cursorHidden = false;
    }
    void HideCursor()
    {
        if (!routed() || !g_window)
            return ::HideCursor();
        SDL_HideCursor();
        g_cursorHidden = true;
    }

    bool IsWindowReady() { return routed() ? g_window != nullptr : ::IsWindowReady(); }
    void CloseHostWindow()
    {
        if (!routed())
            return ::CloseWindow();
        if (g_window)
        {
            // The swap chain given back and full screen left before the window goes, so Windows composes the desktop
            // itself again (and an HDR display gets its SDR brightness back) before the process is ended.
            if (const WindowReleaseFn release = g_windowRelease.exchange(nullptr, std::memory_order_acq_rel))
                release();
            if (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN)
            {
                SDL_SetWindowFullscreen(g_window, false);
                SDL_SyncWindow(g_window);
            }
            SDL_HideWindow(g_window);
            SDL_SyncWindow(g_window);
        }
    }
    bool IsWindowFocused() { return routed() ? g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) : ::IsWindowFocused(); }
    bool IsWindowHidden() { return routed() ? !g_window || (SDL_GetWindowFlags(g_window) & SDL_WINDOW_HIDDEN) : ::IsWindowHidden(); }
    bool IsWindowMinimized() { return routed() ? g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MINIMIZED) : ::IsWindowMinimized(); }
    bool IsWindowMaximized() { return routed() ? g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MAXIMIZED) : ::IsWindowMaximized(); }

    bool IsWindowState(unsigned int flag)
    {
        if (!routed())
            return ::IsWindowState(flag);
        if (!g_window)
            return false;
        const SDL_WindowFlags f = SDL_GetWindowFlags(g_window);
        switch (flag)
        {
        case FLAG_BORDERLESS_WINDOWED_MODE: return (f & SDL_WINDOW_FULLSCREEN) != 0; // the desktop's mode (no exclusive mode set)
        case FLAG_WINDOW_TOPMOST: return (f & SDL_WINDOW_ALWAYS_ON_TOP) != 0;
        case FLAG_WINDOW_HIDDEN: return (f & SDL_WINDOW_HIDDEN) != 0;
        case FLAG_WINDOW_MAXIMIZED: return (f & SDL_WINDOW_MAXIMIZED) != 0;
        case FLAG_WINDOW_MINIMIZED: return (f & SDL_WINDOW_MINIMIZED) != 0;
        case FLAG_WINDOW_RESIZABLE: return (f & SDL_WINDOW_RESIZABLE) != 0;
        default: return false;
        }
    }
    void SetWindowState(unsigned int flag)
    {
        if (!routed())
            return ::SetWindowState(flag);
        if (!g_window)
            return;
        if (flag & FLAG_WINDOW_HIDDEN)
            SDL_HideWindow(g_window);
        if (flag & FLAG_WINDOW_TOPMOST)
            SDL_SetWindowAlwaysOnTop(g_window, true);
        if (flag & FLAG_WINDOW_MAXIMIZED)
            SDL_MaximizeWindow(g_window);
    }
    void ClearWindowState(unsigned int flag)
    {
        if (!routed())
            return ::ClearWindowState(flag);
        if (!g_window)
            return;
        if (flag & FLAG_WINDOW_HIDDEN)
            SDL_ShowWindow(g_window);
        if (flag & FLAG_WINDOW_TOPMOST)
            SDL_SetWindowAlwaysOnTop(g_window, false);
        if (flag & FLAG_WINDOW_MAXIMIZED)
            SDL_RestoreWindow(g_window);
    }
    void ToggleBorderlessWindowed()
    {
        if (!routed())
            return ::ToggleBorderlessWindowed();
        if (!g_window)
            return;
        // no exclusive mode set: SDL's full screen is the desktop's, borderless (as raylib's borderless windowed mode)
        SDL_SetWindowFullscreenMode(g_window, nullptr);
        SDL_SetWindowFullscreen(g_window, (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) == 0);
        SDL_SyncWindow(g_window);
    }
    void MaximizeWindow() { routed() ? (void)(g_window && SDL_MaximizeWindow(g_window)) : ::MaximizeWindow(); }
    void RestoreWindow() { routed() ? (void)(g_window && SDL_RestoreWindow(g_window)) : ::RestoreWindow(); }
    void SetWindowFocused() { routed() ? (void)(g_window && SDL_RaiseWindow(g_window)) : ::SetWindowFocused(); }
    void SetWindowTitle(const char *title) { routed() ? (void)(g_window && SDL_SetWindowTitle(g_window, title)) : ::SetWindowTitle(title); }
    void SetWindowSize(int w, int h) { routed() ? (void)(g_window && SDL_SetWindowSize(g_window, w, h)) : ::SetWindowSize(w, h); }
    void SetWindowPosition(int x, int y) { routed() ? (void)(g_window && SDL_SetWindowPosition(g_window, x, y)) : ::SetWindowPosition(x, y); }

    int GetScreenWidth()
    {
        if (!routed())
            return ::GetScreenWidth();
        int w = 0, h = 0;
        if (g_window)
            SDL_GetWindowSize(g_window, &w, &h);
        return w;
    }
    int GetScreenHeight()
    {
        if (!routed())
            return ::GetScreenHeight();
        int w = 0, h = 0;
        if (g_window)
            SDL_GetWindowSize(g_window, &w, &h);
        return h;
    }
    int GetRenderWidth()
    {
        if (!routed())
            return ::GetRenderWidth();
        int w = 0, h = 0;
        if (g_window)
            SDL_GetWindowSizeInPixels(g_window, &w, &h);
        return w;
    }
    int GetRenderHeight()
    {
        if (!routed())
            return ::GetRenderHeight();
        int w = 0, h = 0;
        if (g_window)
            SDL_GetWindowSizeInPixels(g_window, &w, &h);
        return h;
    }
    void *GetWindowHandle() { return routed() ? NativeWindow() : ::GetWindowHandle(); }

    int GetCurrentMonitor()
    {
        if (!routed())
            return ::GetCurrentMonitor();
        if (!g_window)
            return 0;
        const SDL_DisplayID id = SDL_GetDisplayForWindow(g_window);
        int count = 0;
        SDL_DisplayID *ids = SDL_GetDisplays(&count);
        int index = 0;
        for (int i = 0; ids && i < count; i++)
            if (ids[i] == id)
                index = i;
        SDL_free(ids);
        return index;
    }
    int GetMonitorWidth(int monitor)
    {
        if (!routed())
            return ::GetMonitorWidth(monitor);
        SDL_Rect r{};
        return SDL_GetDisplayBounds(Display(monitor), &r) ? r.w : 0;
    }
    int GetMonitorHeight(int monitor)
    {
        if (!routed())
            return ::GetMonitorHeight(monitor);
        SDL_Rect r{};
        return SDL_GetDisplayBounds(Display(monitor), &r) ? r.h : 0;
    }
    Vec2 GetMonitorPosition(int monitor)
    {
        if (!routed())
            return V(::GetMonitorPosition(monitor));
        SDL_Rect r{};
        return SDL_GetDisplayBounds(Display(monitor), &r) ? Vec2{static_cast<float>(r.x), static_cast<float>(r.y)} : Vec2{0.0f, 0.0f};
    }
    void SetClipboardText(const char *text) { routed() ? (void)SDL_SetClipboardText(text) : ::SetClipboardText(text); }

#else // no SDL video in this build: raylib only

    bool sdl() { return false; }
    void *sdlWindow() { return nullptr; }
    bool OwnsEventQueue() { return false; }
    bool OpenSdlWindow(const char *, int, int, bool) { return false; }
    void *NativeWindow() { return nullptr; }
    void PollInputEvents() { ::PollInputEvents(); }
    bool WindowShouldClose() { return ::WindowShouldClose(); }
    bool IsKeyDown(int key) { return ::IsKeyDown(key); }
    bool IsKeyPressed(int key) { return ::IsKeyPressed(key); }
    int GetKeyPressed() { return ::GetKeyPressed(); }
    bool IsMouseButtonDown(int b) { return ::IsMouseButtonDown(b); }
    bool IsMouseButtonPressed(int b) { return ::IsMouseButtonPressed(b); }
    Vec2 GetMousePosition() { return V(::GetMousePosition()); }
    Vec2 GetMouseDelta() { return V(::GetMouseDelta()); }
    float GetMouseWheelMove() { return ::GetMouseWheelMove(); }
    float GetFrameTime() { return ::GetFrameTime(); }
    void EnableCursor() { ::EnableCursor(); }
    void DisableCursor() { ::DisableCursor(); }
    bool IsCursorHidden() { return ::IsCursorHidden(); }
    void ShowCursor() { ::ShowCursor(); }
    void HideCursor() { ::HideCursor(); }
    bool IsWindowReady() { return ::IsWindowReady(); }
    void CloseHostWindow() { ::CloseWindow(); }
    bool IsWindowFocused() { return ::IsWindowFocused(); }
    bool IsWindowHidden() { return ::IsWindowHidden(); }
    bool IsWindowMinimized() { return ::IsWindowMinimized(); }
    bool IsWindowMaximized() { return ::IsWindowMaximized(); }
    bool IsWindowState(unsigned int flag) { return ::IsWindowState(flag); }
    void SetWindowState(unsigned int flag) { ::SetWindowState(flag); }
    void ClearWindowState(unsigned int flag) { ::ClearWindowState(flag); }
    void ToggleBorderlessWindowed() { ::ToggleBorderlessWindowed(); }
    void MaximizeWindow() { ::MaximizeWindow(); }
    void RestoreWindow() { ::RestoreWindow(); }
    void SetWindowFocused() { ::SetWindowFocused(); }
    void SetWindowTitle(const char *title) { ::SetWindowTitle(title); }
    void SetWindowSize(int w, int h) { ::SetWindowSize(w, h); }
    void SetWindowPosition(int x, int y) { ::SetWindowPosition(x, y); }
    int GetScreenWidth() { return ::GetScreenWidth(); }
    int GetScreenHeight() { return ::GetScreenHeight(); }
    int GetRenderWidth() { return ::GetRenderWidth(); }
    int GetRenderHeight() { return ::GetRenderHeight(); }
    void *GetWindowHandle() { return ::GetWindowHandle(); }
    int GetCurrentMonitor() { return ::GetCurrentMonitor(); }
    int GetMonitorWidth(int monitor) { return ::GetMonitorWidth(monitor); }
    int GetMonitorHeight(int monitor) { return ::GetMonitorHeight(monitor); }
    Vec2 GetMonitorPosition(int monitor) { return V(::GetMonitorPosition(monitor)); }
    void SetClipboardText(const char *text) { ::SetClipboardText(text); }
#endif
} // namespace ps2x::host
