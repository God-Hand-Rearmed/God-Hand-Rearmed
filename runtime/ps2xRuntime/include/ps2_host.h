#pragma once

// The host layer (the SDL_GPU swap, step 4 D: the tech deck's claude/swap-plan.md "Step 4 D"): the game window, keys, mouse,
// cursor and monitors behind one API: an SDL3 window drawn by the renderer (raylib's for the launcher). The calls keep raylib's names, key codes
// (KeyboardKey: controls.ini's names), mouse button numbers and window flags, so a call site only gains the namespace; at
// step 5 raylib goes and these stay. The launcher (step 4 F) still calls raylib itself.

#include <cstdint>

namespace ps2x::host
{
    // raylib's Vec2 without raylib.h (windows.h and raylib.h clash): converts to it, or any {x, y} struct
    struct Vec2
    {
        float x, y;
        template <class T>
        operator T() const
        {
            return T{x, y};
        }
    };

    // The game's window is SDL's: this build has SDL's video subsystem.
    bool sdl();
    // The SDL window (SDL_Window*), nullptr before OpenSdlWindow or without sdl().
    void *sdlWindow();
    // Main thread. Makes the game window (hidden: shown by ClearWindowState(FLAG_WINDOW_HIDDEN)). false: no window.
    bool OpenSdlWindow(const char *title, int width, int height, bool hidden);
    // Linux, before raylib's GLFW starts (the launcher's window, a monitor's size): X11 (Xwayland under a Wayland session) when
    // there is an X11 display, as the packages expect (tools/package.py). Nothing elsewhere.
    void PreferX11();
    // The native window under the SDL window: an HWND on Windows, the X11 window id on Linux (0 on Wayland).
    void *NativeWindow();

    // Raylib's calls (raylib.h), the same meaning. Main thread unless said otherwise.
    bool IsKeyDown(int key);    // any thread (a sampled state)
    bool IsKeyPressed(int key); // since the last PollInputEvents
    int GetKeyPressed();        // the next key pressed since the last poll, 0 when none (KeyboardKey)
    bool IsMouseButtonDown(int button);
    bool IsMouseButtonPressed(int button);
    Vec2 GetMousePosition(); // client pixels
    Vec2 GetMouseDelta();
    float GetMouseWheelMove();
    void EnableCursor();  // shown, free
    void DisableCursor(); // hidden, held in the window (relative)
    bool IsCursorHidden();
    void ShowCursor();
    void HideCursor();

    bool IsWindowReady();
    bool IsWindowFocused();
    bool IsWindowHidden();
    bool IsWindowMinimized();
    bool IsWindowMaximized();
    bool IsWindowState(unsigned int flag); // FLAG_BORDERLESS_WINDOWED_MODE, FLAG_WINDOW_TOPMOST, _HIDDEN, _MAXIMIZED
    void SetWindowState(unsigned int flag);
    void ClearWindowState(unsigned int flag);
    void ToggleBorderlessWindowed();
    void MaximizeWindow();
    void RestoreWindow();
    void SetWindowFocused();
    void SetWindowTitle(const char *title);
    void SetWindowSize(int width, int height);
    void SetWindowPosition(int x, int y);
    int GetScreenWidth(); // client size
    int GetScreenHeight();
    int GetRenderWidth(); // in pixels (high DPI)
    int GetRenderHeight();
    void *GetWindowHandle(); // raylib's (an HWND on Windows, the GLFWwindow* elsewhere) or NativeWindow()
    int GetCurrentMonitor();
    int GetMonitorWidth(int monitor);
    int GetMonitorHeight(int monitor);
    Vec2 GetMonitorPosition(int monitor);
    void PollInputEvents();
    bool WindowShouldClose();
    // At exit: raylib's CloseWindow, or the SDL window hidden (its GPU device's swap chain may still be in use; the process
    // ends right after: main's _Exit). raylib's CloseWindow without its window crashed at exit (step 4 D2's first run)
    void CloseHostWindow();
    void SetClipboardText(const char *text);
    float GetFrameTime(); // seconds since the previous PollInputEvents (raylib: since the previous frame)

    // The SDL window's events go here (main thread); the controllers' module takes the device events this way when the host
    // reads SDL's queue (ps2_host_gamepads.cpp reads it itself otherwise).
    using DeviceEventFn = void (*)(const void *sdlEvent);
    void SetDeviceEvents(DeviceEventFn fn);
    bool OwnsEventQueue(); // sdl() and the window is open: nobody else may call SDL_PollEvent

    // The present (the new renderer, src/kamite/render/gpu): drawn by the host loop each frame instead of raylib's, once set.
    using PresentFn = void (*)();
    void SetPresenter(PresentFn fn);
    PresentFn Presenter();
    // The presenter counts the pictures it put on screen (the F3 counter's "Screen"; the swap's step 5 item 4, stage A)
    void NotePresented();
    uint64_t Presented();
    // The swap's step 5 (OpenGL ES, option C): called by OpenSdlWindow after SDL's video starts, before the window is made;
    // returns the SDL_WindowFlags to add (SDL_WINDOW_OPENGL when the window must take OpenGL ES, 0 for today's window)
    using WindowPrepFn = uint64_t (*)();
    void SetWindowPrep(WindowPrepFn fn);
    // Called once by CloseHostWindow before the window is hidden (the host thread): the renderer gives the window's swap
    // chain back (an HDR desktop stayed dark after the game ended with it still claimed)
    using WindowReleaseFn = void (*)();
    void SetWindowRelease(WindowReleaseFn fn);

    // The host UI over the new renderer's picture (the swap's step 4 D2: the F12 debugger): draw = false every present
    // call (its hotkeys), true inside the overlays' ImGui frame (draw it). Returns whether it is open: its ImGui then takes
    // the window's own keyboard and mouse events (SetUiEvents), else the menu's input.
    using UiFn = bool (*)(bool draw);
    void SetUi(UiFn fn);
    UiFn Ui();
    // Every SDL event of the window, before the host reads it (main thread): the overlays' ImGui
    void SetUiEvents(DeviceEventFn fn);

    // What the host loop and the F2 menu draw over the picture: src/kamite/render/ui/host_ui.cpp gives these once its ImGui is
    // up; nothing shows before. Any thread.
    struct Overlays
    {
        // A message box at the top left (background rgba, fade) and the FPS line at the bottom left; empty: none
        void (*osd)(const char *top, uint32_t topRgba, float topAlpha, const char *bottom);
        void (*menu)(void *draw, void *user);  // the F2 menu (a Ps2xMenuFn; nullptr hides it)
        void (*menuInput)(const void *input);  // a Ps2xMenuInput
    };
    void SetOverlays(const Overlays *overlays);
    void SetOsd(const char *top, uint32_t topRgba, float topAlpha, const char *bottom);
    void SetMenu(void *draw, void *user);
    void SetMenuInput(const void *input);
} // namespace ps2x::host
