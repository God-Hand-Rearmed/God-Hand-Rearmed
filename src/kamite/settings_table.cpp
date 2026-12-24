#include "kamite/settings_table.h"

#include "kamite/camera_presets.h"
#include "kamite/ini_file.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace kamite::settings
{
    namespace
    {
        // ---- choices --------------------------------------------------------------------------------------------
        constexpr Choice kMenuButtons[] = {{"western", "Western", "WESTERN"}, {"japanese", "Japanese", "JAPANESE"},
                                           {"classic", "Classic", "CLASSIC"}};
        constexpr Choice kButtonPrompts[] = {{"auto", "Automatic (follows your controller)", "AUTOMATIC"},
                                             {"xbox", "Xbox", "XBOX"},
                                             {"playstation", "PlayStation (the game's own)", "PLAYSTATION"},
                                             {"nintendo", "Nintendo Switch", "NINTENDO"},
                                             {"steam", "Steam", "STEAM"}};
        constexpr Choice kDisplayModes[] = {{"fullscreen", "Fullscreen (Borderless)", "FULLSCREEN"},
                                            {"maximized", "Maximized Window", "MAXIMIZED"},
                                            {"window", "Window", "WINDOW"}};
        constexpr Choice kWindowSizes[] = {{"auto", "Automatic (follows internal resolution)", "AUTOMATIC"},
                                           {"native", "PS2 size", "PS2 SIZE"}};
        constexpr Choice kAspects[] = {{"4:3", "4:3 (the PS2's)", "4:3"},    {"16:9", "16:9", "16:9"},
                                       {"16:10", "16:10", "16:10"},         {"21:9", "21:9", "21:9"},
                                       {"32:9", "32:9", "32:9"},            {"auto", "Match the screen", "MATCH SCREEN"}};
        // Camera & FOV: camera_presets.h's presets in their order, then Custom (the four values as set).
        constexpr Choice kCameraPresetChoices[] = {{"ps2", "As on the PS2", "AS ON THE PS2"}, {"wider", "Wider", "WIDER"},
                                                   {"widest", "Widest", "WIDEST"},              {"action", "Action", "ACTION"},
                                                   {"custom", "Custom", "CUSTOM"}};
        static_assert(std::size(kCameraPresetChoices) == std::size(kCameraPresets) + 1);
        constexpr Choice kFovs[] = {{"100", "100%: as on the PS2", "100"}, {"110", "110%", "110"}, {"120", "120%", "120"},
                                    {"130", "130%", "130"},                {"140", "140%", "140"}, {"150", "150%", "150"}};
        constexpr Choice kCameraDistances[] = {{"0", "0%: Gene keeps his size", "0"},
                                               {"50", "50%: halfway out", "50"},
                                               {"100", "100%: wider view looks zoomed out", "100"}};
        constexpr Choice kCameraTilts[] = {{"0", "None", "0"}, {"5", "5 degrees", "5"}, {"10", "10 degrees", "10"},
                                           {"15", "15 degrees", "15"}};
        constexpr Choice kHudLayouts[] = {{"16:9", "16:9: HUD at the screen edges", "16:9"},
                                          {"4:3", "4:3: HUD where the PS2 had it", "4:3"}};
        constexpr Choice kMenuLayouts[] = {{"4:3", "4:3: as on the PS2, with side bars", "4:3"},
                                           {"stretch", "Stretched to the screen", "STRETCHED"}};
#if defined(_WIN32) || defined(KAMITE_WINDOWS_SETTINGS) // the second: tools/recomplauncher's, wherever it runs
        // d3d12 (K, Dec 12): the default, Vulkan its fallback; gles (K, Dec 14): OpenGL ES 3.0 (ANGLE on Windows), the last
        // automatic fallback too.
        constexpr Choice kGraphicsApis[] = {{"d3d12", "Direct3D 12", "D3D12"},
                                            {"vulkan", "Vulkan", "VULKAN"},
                                            {"gles", "OpenGL ES (compatibility)", "OPENGL ES"}};
        constexpr const char *kGraphicsApiHelp = "Default: Direct3D 12 | Fallback: Vulkan, then OpenGL ES";
        constexpr const char *kGraphicsApiDefault = "d3d12";
#else
        // (a GHR.ini copied from Windows that says d3d12 gets Vulkan)
        constexpr Choice kGraphicsApis[] = {{"vulkan", "Vulkan", "VULKAN"}, {"gles", "OpenGL ES (compatibility)", "OPENGL ES"}};
        constexpr const char *kGraphicsApiHelp = "Default: Vulkan | Fallback: OpenGL ES";
        constexpr const char *kGraphicsApiDefault = "vulkan";
#endif
        constexpr Choice kResolutions[] = {{"1", "1x  native (512x448)", "1X"}, {"2", "2x  1024x896", "2X"},
                                           {"3", "3x  1536x1344", "3X"},        {"4", "4x  2048x1792", "4X"},
                                           {"5", "5x  2560x2240", "5X"},        {"6", "6x  3072x2688", "6X"},
                                           {"8", "8x  4096x3584", "8X"}};
        // GRAPHICS (K, Nov 15; claude/graphics-options.md). The values are the renderer's own (gs_settings.h).
        constexpr Choice kTextureFilters[] = {{"0", "PS2 (Bilinear)", "PS2"},
                                              {"1", "Crunchy (Unfiltered 3D)", "CRUNCHY"},
                                              {"2", "Dangerously Crunchy (3D+UI)", "CRUNCHY+UI"}};
        constexpr Choice kTrilinears[] = {{"-1", "PS2", "PS2"}, {"2", "Forced", "FORCED"}};
        constexpr Choice kAnisotropies[] = {{"0", "Off", "OFF"}, {"2", "2x", "2X"}, {"4", "4x", "4X"},
                                            {"8", "8x", "8X"},   {"16", "16x", "16X"}};
        constexpr Choice kAntiAliasings[] = {{"1", "FXAA", "FXAA"}, {"0", "Off", "OFF"}};
        constexpr Choice kVsyncs[] = {{"2", "On", "ON"}, {"0", "Off", "OFF"}}; // KAMITE_VSYNC: 2 mailbox, 0 tearing
        // Brightness: 5 % steps round the game's own 100 %.
        constexpr int kBrightnesses[] = {50, 55, 60, 65, 70, 75, 80, 85, 90, 95, 100, 105, 110,
                                         115, 120, 125, 130, 135, 140, 145, 150};
        // The controller's: Modern is Toggle (R3) or Hold (L1; K, Nov 19: the alpha's Hold to Brawl back); the keyboard &
        // mouse's Modern is Toggle only (its Dodge Modifier is its hold).
        // [Game] ControlStyle's values (the hidden data row; the rows shown are Control Style + Switching below).
        constexpr Choice kControlStyles[] = {{"classic", "Classic", "CLASSIC"},
                                             {"modern", "Modern: Toggle", "MODERN: TOGGLE"},
                                             {"hold", "Modern: Hold", "MODERN: HOLD"}};
        // The control styles (K, Nov 25-26; later.md "Control styles redesign"): per device Classic Brawler / Modern
        // Rambler / Strafing Tiger (K, Nov 29: in). The controller's Rambler = ControlStyle modern or hold (Switching);
        // its Tiger the same plus [Game] PadStrafingTiger=1 (Tiger shares Rambler's rows and values: later.md round 2).
        // Keyboard & mouse: KbmControlStyle=tiger (older builds read it as Modern).
        constexpr Choice kPadStyles[] = {{"classic", "Classic Brawler", "CLASSIC BRAWLER"},
                                         {"modern", "Modern Rambler", "MODERN RAMBLER"},
                                         {"tiger", "Strafing Tiger", "STRAFING TIGER"}};
        constexpr Choice kKbmControlStyles[] = {{"classic", "Classic Brawler", "CLASSIC BRAWLER"},
                                                {"modern", "Modern Rambler", "MODERN RAMBLER"},
                                                {"tiger", "Strafing Tiger", "STRAFING TIGER"}};
        // Modern Rambler's switching (the controller): ControlStyle modern = Toggle, hold + HoldMode brawl / cam.
        constexpr Choice kSwitching[] = {{"toggle", "Toggle (R3)", "TOGGLE (R3)"},
                                         {"brawl", "Hold to Brawl (L1)", "HOLD TO BRAWL (L1)"},
                                         {"cam", "Hold to Cam (L1)", "HOLD TO CAM (L1)"}};
        // Modern: Hold's two ways round (K, Nov 20): L1 held brawls (the alpha's), or L1 held is the free camera.
        constexpr Choice kHoldModes[] = {{"brawl", "Hold to Brawl", "HOLD TO BRAWL"}, {"cam", "Hold to Cam", "HOLD TO CAM"}};
        constexpr Choice kRouletteTimers[] = {{"normal", "Normal", "NORMAL"}, {"double", "Double time", "DOUBLE"}};
        constexpr Choice kSoundModes[] = {{"mono", "Mono", "MONO"}, {"stereo", "Stereo", "STEREO"},
                                          {"prologic2", "Dolby Pro Logic II", "PRO LOGIC II"}};
        // Money: F2's range in 5 % steps.
        constexpr int kMoneys[] = {85, 90, 95, 100, 105, 110, 115, 120, 125, 130};
        // Cash: F2's range in 5 % steps (100 % = the women's own seats, above it the detailed seat, body_detail).
        constexpr int kCashes[] = {100, 105, 110, 115, 120, 125, 130};
        // The volumes: 5 % steps, except 65 -> 69 -> 70 (K).
        constexpr int kVolumes[] = {0, 5, 10, 15, 20, 25, 30, 35, 40, 45, 50, 55, 60, 65, 69, 70, 75, 80, 85, 90, 95, 100};
        // Stick deadzones (K, Nov 20: stick drift): 0-50% of the stick's reach in 5s.
        constexpr int kDeadzones[] = {0, 5, 10, 15, 20, 25, 30, 35, 40, 45, 50};
        // Subtitles (captions.cpp): where a voice's line goes, its size and the box's darkness.
        constexpr Choice kSubtitlePositions[] = {{"bottom", "Bottom of the screen", "BOTTOM"},
                                                 {"source", "Above the speaker", "ABOVE SPEAKER"}};
        constexpr int kSubtitleSizes[] = {50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150, 160, 170, 180, 190, 200};
        constexpr int kSubtitleBackgrounds[] = {0, 10, 20, 30, 40, 50, 60, 70, 75, 80, 90, 100};

        // ---- builders -------------------------------------------------------------------------------------------
        constexpr Setting base(const char *id, Tab tab, const char *category, const char *name, const char *description,
                               const char *section, const char *key, const char *fallback, Kind kind)
        {
            Setting s;
            s.id = id, s.tab = tab, s.category = category, s.name = name, s.description = description;
            s.section = section, s.key = key, s.fallback = fallback, s.kind = kind;
            return s;
        }
        constexpr Setting toggle(Tab tab, const char *category, const char *name, const char *description,
                                 const char *section, const char *key, bool on)
        {
            return base(key, tab, category, name, description, section, key, on ? "1" : "0", Kind::Toggle);
        }
        template <size_t N>
        constexpr Setting choice(Tab tab, const char *category, const char *name, const char *description,
                                 const char *section, const char *key, const char *fallback, const Choice (&choices)[N])
        {
            Setting s = base(key, tab, category, name, description, section, key, fallback, Kind::Choice);
            s.choices = choices, s.choiceCount = static_cast<int>(N);
            return s;
        }
        constexpr Setting volume(const char *name, const char *description, const char *key)
        {
            Setting s = base(key, Tab::Sound, "Volume", name, description, "Sound", key, "100", Kind::Slider);
            s.values = kVolumes, s.valueCount = static_cast<int>(std::size(kVolumes)), s.unit = "%";
            return s;
        }
        constexpr Setting deadzone(const char *name, const char *description, const char *key)
        {
            Setting s = base(key, Tab::Controls, "Controller", name, description, "Game", key, "0", Kind::Slider);
            s.values = kDeadzones, s.valueCount = static_cast<int>(std::size(kDeadzones)), s.unit = "%";
            return s;
        }
        template <size_t N>
        constexpr Setting subtitleSlider(const char *name, const char *description, const char *key, const char *fallback,
                                         const int (&values)[N])
        {
            Setting s = base(key, Tab::Interface, "Subtitles", name, description, "Subtitles", key, fallback, Kind::Slider);
            s.values = values, s.valueCount = static_cast<int>(N), s.unit = "%";
            return s;
        }
        constexpr Setting brightness(const char *description)
        {
            Setting s = base("Brightness", Tab::Graphics, "Effects", "Brightness", description, "Video", "Brightness", "100",
                             Kind::Slider);
            s.values = kBrightnesses, s.valueCount = static_cast<int>(std::size(kBrightnesses)), s.unit = "%";
            return s;
        }
        constexpr const char *kMisque = "Misqu\xC3\xA9 & Risqu\xC3\xA9";
        constexpr Setting money()
        {
            Setting s = base("Money", Tab::Gameplay, kMisque, "Money",
                               "Don't grow on trees! So if you got it, flaunt it,\nor grow your assets and let 'em work for you!", // K, Dec 1
                               "Game", "Money", "100", Kind::Slider);
            s.values = kMoneys, s.valueCount = static_cast<int>(std::size(kMoneys)), s.unit = "%";
            return s;
        }
        constexpr Setting cash()
        {
            Setting s = base("Cash", Tab::Gameplay, kMisque, "Cash",
                               "Baby booty, juicy fruity, truck stop cutie,\nroadside beauty shake that moneymaker!", // K, Dec 1
                               "Game", "Cash", "100", Kind::Slider);
            s.values = kCashes, s.valueCount = static_cast<int>(std::size(kCashes)), s.unit = "%";
            return s;
        }
        constexpr Setting custom(const char *id, Tab tab, const char *category, const char *name, const char *description)
        {
            return base(id, tab, category, name, description, "", "", "", Kind::Custom);
        }
        // Modifiers.
        constexpr Setting live(Setting s) { return s.live = true, s; }
        constexpr Setting gameList(Setting s) { return s.gameList = true, s; }
        constexpr Setting gameOnly(Setting s) { return s.gameOnly = true, s; }
        // A second row for one key (its own id), e.g. a sub-option whose text differs by its parent's value.
        constexpr Setting withId(Setting s, const char *id) { return s.id = id, s; }
        constexpr Setting hidden(Setting s) { return s.hidden = true, s; }
        constexpr Setting note(Setting s, const char *text) { return s.note = text, s; }
        constexpr Setting gameNote(Setting s, const char *text) { return s.gameNote = text, s; }
        constexpr Setting sub(Setting s, const char *parent, const char *value = nullptr)
        {
            return s.parent = parent, s.parentValue = value, s;
        }
        constexpr Setting greyed(Setting s) { return s.greyed = true, s; }
        constexpr Setting onLeave(Setting s) { return s.applyOnLeave = true, s; }
        // The in-game help's second line for the rows applied when the cursor leaves them (K, Nov 13); the launcher
        // shows the description alone.
        constexpr const char *kOnLeaveNote = "\nChanges when you leave this line.";
        constexpr Setting withChoices(Setting s, const Choice *choices, int count, const char *fallback)
        {
            return s.choices = choices, s.choiceCount = count, s.fallback = fallback, s;
        }
        constexpr Setting wideOnly(Setting s) { return s.wideOnly = true, s; }
        constexpr Setting freeCamera(Setting s) { return s.freeCamera = true, s; }
        constexpr Setting slider(Setting s, const char *unit) { return s.gameSlider = true, s.unit = unit, s; }
        // In game only while that device is in use, under its in-game name (nullptr: the launcher's).
        constexpr Setting onDevice(Setting s, int8_t device, const char *gameName = nullptr)
        {
            return s.device = device, s.gameName = gameName, s;
        }

        constexpr const char *kDegrees = "\xC2\xB0";
    }

    // The order is the launcher's and the game's.
    const Setting kSettings[] = {
        // ---- Controls -------------------------------------------------------------------------------------------
        // ---- Control Style (K, Nov 26: its own category, first in Controls; later.md "Control styles redesign") -------
        // In game the device in use's rows (K, Nov 16); the launcher lists both. Rows a choice makes irrelevant are
        // hidden (K, Nov 26). The controller's Control Style and Switching read and write [Game] ControlStyle /
        // HoldMode (the hidden data rows after them; settings::value / write).
        live(onDevice(withId(gameList(choice(Tab::Controls, "Control Style", "Control Style: Pad",
                                             "Classic tank controls, modern freecam, or strafing.\n"
                                             "NOTE: If not Classic, Switching is important! READ!!!",
                                             "", "", "classic", kPadStyles)),
                             "PadStyle"),
                      kPad, "Control Style")),
        live(onDevice(sub(withId(gameList(choice(Tab::Controls, "Control Style", "Switching",
                                                 "Toggle: R3 flips freecam & brawl mode.\n"
                                                 "Hold to Brawl / Hold to Cam: hold L1 for that one.",
                                                 "", "", "toggle", kSwitching)),
                                 "Switching"),
                          "PadStyle", "modern|tiger"),
                      kPad)),
        live(onDevice(sub(toggle(Tab::Controls, "Control Style", "Auto Brawl",
                                 "Brawling starts when dealing or taking damage.\nPress the stick (rebindable) to go back to freecam.",
                                 "Game", "ModernAuto", true),
                          "Switching", "toggle"),
                      kPad)),
        // The same [Game] ModernAuto under Hold to Brawl, where Auto also ends brawl mode (K, Nov 19); none under
        // Hold to Cam (brawl mode is its rest state; K, Nov 20).
        live(onDevice(sub(withId(toggle(Tab::Controls, "Control Style", "Auto Brawl",
                                        "Brawling starts when dealing or taking damage.\nIt stops once no enemy is near.",
                                        "Game", "ModernAuto", true),
                                 "ModernAutoHold"),
                          "Switching", "brawl"),
                      kPad)),
        // Trackpad Tango (K, Nov 25-26); the touchpad's speed is F2's / GHR.ini's.
        live(onDevice(note(sub(toggle(Tab::Controls, "Control Style", "Trackpad Tango",
                                      "Trackpad or mouse turns the freecam & RS dodges.\n"
                                      "For Steam pads, Steam Deck & PlayStation touchpads.",
                                      "Game", "TrackpadTango", false),
                               "PadStyle", "modern|tiger"),
                           "F2 > Controls sets the touchpad speed."),
                      kPad)),
        live(onDevice(gameList(choice(Tab::Controls, "Control Style", "Control Style: KBM",
                                      "Classic tank controls, modern freecam, or strafing.\n"
                                      "NOTE: If not Classic, Switching is important! READ!!!",
                                      "Game", "KbmControlStyle", "modern", kKbmControlStyles)),
                      kKeyboard, "Control Style")),
        live(onDevice(sub(toggle(Tab::Controls, "Control Style", "Auto Brawl",
                                 "Brawling starts when dealing or taking damage.\nMiddle-click (rebindable) to go back to freecam.",
                                 "Game", "KbmModernAuto", false),
                          "KbmControlStyle", "modern|tiger"),
                      kKeyboard)),
        // The data rows (drawn nowhere): applied, restored and counted by the presets by these ids.
        live(hidden(choice(Tab::Controls, "Control Style", "Control Style (data)", "", "Game", "ControlStyle", "classic",
                           kControlStyles))),
        live(hidden(choice(Tab::Controls, "Control Style", "Hold Mode (data)", "", "Game", "HoldMode", "brawl", kHoldModes))),
        live(hidden(toggle(Tab::Controls, "Control Style", "Strafing Tiger (data)", "", "Game", "PadStrafingTiger", false))),
        // Camera first (K, Nov 13: the camera's behaviour sits with the controls).
        live(note(choice(Tab::Controls, "Camera", "Camera & FOV",
                         "How far you see to the side.\nWorks with Aspect Ratio; enemies adapt.",
                         "Video", "CameraPreset", "ps2", kCameraPresetChoices),
                  "F2 while playing tunes it live.")),
        live(sub(slider(choice(Tab::Controls, "Camera", "Field of View",
                               "How much the camera shows, both ways, outside fights.", "Video", "FieldOfView", "100", kFovs),
                        "%"),
                 "CameraPreset", "custom")),
        live(sub(slider(choice(Tab::Controls, "Camera", "Field of View in Fights",
                               "The same while the game's battle camera is on (Gene has an enemy targeted). 100% frames "
                               "fights as on the PS2.",
                               "Video", "FightFieldOfView", "100", kFovs),
                        "%"),
                 "CameraPreset", "custom")),
        live(sub(slider(choice(Tab::Controls, "Camera", "Camera Distance",
                               "At a wider field of view, how far back the camera stays. 0% keeps Gene the size he is at "
                               "100%; 100% shows more round him.",
                               "Video", "CameraZoomOut", "0", kCameraDistances),
                        "%"),
                 "CameraPreset", "custom")),
        live(sub(slider(choice(Tab::Controls, "Camera", "Camera Tilt",
                               "At a wider field of view, the camera also rises & looks down at Gene by this much: more "
                               "of the floor ahead, less sky.",
                               "Video", "CameraTilt", "0", kCameraTilts),
                        kDegrees),
                 "CameraPreset", "custom")),
        live(note(toggle(Tab::Controls, "Camera", "Steady Idle Cam",
                         "Whether the camera bobs with Gene.", "Video",
                         "SteadyIdleCamera", false),
                  "F2 > Camera switches it while playing.")),
        // hidden (the swap's step 5 item 4, K's Q10, Dec 15): PCSX2's GS drew it; back once See Through is native
        live(hidden(note(toggle(Tab::Controls, "Camera", "See Through",
                                "Instead of removing walls, the camera sees\nthrough them around Gene & enemies.",
                                "Video", "SeeThrough", false), // off by default until the native renderer is done (K, Dec 4)
                         "F2 > Camera sizes it while playing."))),
        // The free camera's up / down, stick and mouse alike (F2 > Controls' Invert up/down; brawl mode's dodges keep the
        // stick as it is). Listed under Modern only (K, Nov 21).
        live(freeCamera(toggle(Tab::Controls, "Camera", "Invert Camera Y-Axis",
                               "Freecam: push up or move the mouse up to look down.\nBrawling dodges stay as they are.",
                               "Game", "CameraInvertY", false))),
        // Button Mapping (options_pages.cpp: a link row, not a setting) comes first, then Menu Controls (K, Nov 22).
        live(choice(Tab::Controls, "Controller", "Menu Controls",
                    "Western: bottom button confirms; right cancels.\nJapanese: right button confirms; bottom cancels.",
                    "Game", "MenuButtons", "western", kMenuButtons)),
        live(toggle(Tab::Controls, "Controller", "Vibration", "Controller rumble.\nGirls know what it's for.", "Game",
                    "Vibration", true)),
        live(deadzone("Left Stick Deadzone", "How far the left stick must move before it counts.\nRaise it if Gene walks on his own.",
                      "LeftStickDeadzone")),
        live(deadzone("Right Stick Deadzone",
                      "How far the right stick must move before it counts.\nRaise it if the camera drifts or Gene dodges on his own.",
                      "RightStickDeadzone")),
        // Left-handed play (K, Nov 21; help text a placeholder for K): the controller's sticks trade jobs.
        live(toggle(Tab::Controls, "Controller", "Swap Sticks",
                    "For leftists: RS moves Gene, LS dodges & freecams.\nStick presses: swap them in Button Mapping yourself.",
                    "Game", "SwapSticks", false)),
        live(toggle(Tab::Controls, "Controller", "Mash Assistic", "Are ya winning, dad?\nEasy stick waggles & hold to auto-mash.",
                    "Game", "MashAssist", false)),

        // ---- Display --------------------------------------------------------------------------------------------
        live(withChoices(custom("DisplayMode", Tab::Display, "Game Window", "Display Mode",
                                "Window, max window, or borderless fullscreen.\nYou can also use F11, if you're into that."),
                         kDisplayModes, static_cast<int>(std::size(kDisplayModes)), "fullscreen")),
        greyed(sub(choice(Tab::Display, "Game Window", "Window Size",
                          "The window's size when it opens (not maximized or fullscreen).", "Video", "WindowSize", "auto",
                          kWindowSizes),
                   "DisplayMode", "window")),
        live(onLeave(gameNote(choice(Tab::Display, "Game Window", "Aspect Ratio",
                                     "Screen width from 4:3 to wider than yo momma!", "Video", "AspectRatio", "16:9",
                                     kAspects),
                              kOnLeaveNote))),
        // Help texts: K's (Nov 17).
        live(choice(Tab::Display, "Game Window", "VSync",
                    "On: no screen tearing.\nOff: for G-Sync | FreeSync. The rest get torn up.", "Video", "VSync", "2",
                    kVsyncs)),

        // ---- Graphics (K, Nov 15: its own tab; claude/graphics-options.md) ---------------------------------------
        live(onLeave(gameNote(choice(Tab::Graphics, "Renderer", "Graphics API", kGraphicsApiHelp, "Video",
                                     "GraphicsAPI", kGraphicsApiDefault, kGraphicsApis),
                              kOnLeaveNote))),
        live(onLeave(gameNote(choice(Tab::Graphics, "Renderer", "Internal Resolution",
                                     "1x: 448p | 2x: 896p | 3x: 1344p | 4x: 1792p", "Video", "InternalResolution", "3",
                                     kResolutions),
                              kOnLeaveNote))),
        // The mods' and texture packs' textures, switched live (K, Nov 22; the T hotkey: "[T]" shows its binding). The
        // launcher keeps it on its Mods tab, with the Texture Pack Folder.
        live(gameOnly(withId(toggle(Tab::Graphics, "Textures", "Replacement Textures",
                                    "Textures from your mods & texture packs.\nPress [T] in game to switch them on or off.",
                                    "Runtime", "KAMITE_TEXTURES", true),
                             "ReplacementTextures"))),
        // Help texts: K's (Nov 17).
        live(gameList(choice(Tab::Graphics, "Textures", "Texture Filtering",
                             "PS2: the game's original texture smoothing.\nCrunchy: unfiltered 3D. | Dangerously Crunchy: the UI too.",
                             "Video", "TextureFiltering", "0", kTextureFilters))),
        live(choice(Tab::Graphics, "Textures", "Trilinear Filtering",
                    "PS2: the game's original texture smoothing.\nForced: textures blend smoothly into the distance.", "Video",
                    "TrilinearFiltering", "-1", kTrilinears)),
        live(choice(Tab::Graphics, "Textures", "Anisotropic Filtering",
                    "Keeps floors & walls sharp at a slant.\nCosts next to nothing. Max it out.",
                    "Video", "AnisotropicFiltering", "16", kAnisotropies)),
        live(choice(Tab::Graphics, "Effects", "Anti-Aliasing", "FXAA smooths jagged edges.\nMakes the picture a little softer. Like you.",
                    "Video", "AntiAliasing", "1", kAntiAliasings)),
        live(brightness("100% is the game as it was.\nTurn it up if you can't see who's kicking you.")),
        live(note(toggle(Tab::Graphics, "Effects", "Depth of Field",
                         "Blur in the distance.\nIt can't hurt you.",
                         "Video", "DepthOfField", true),
                  "F2 switches it while playing.")),

        // ---- Interface ------------------------------------------------------------------------------------------
        // HUD Layout first, Enemy Life Gauge under it (K, Nov 14).
        live(wideOnly(note(choice(Tab::Interface, "HUD", "HUD Layout",
                                  "Where the health bar, radar & the rest of the in-game HUD go on a wide screen. Wider "
                                  "than 16:9 keeps them at the edges of a 16:9 area.",
                                  "Video", "HudLayout", "16:9", kHudLayouts),
                           "F7 switches it while playing."))),
        live(toggle(Tab::Interface, "HUD", "Enemy Life Gauge", "Select whether to display\nan enemy's life gauge.", "Game",
                    "EnemyLifeGauge", true)), // the game's own help
        live(toggle(Tab::Interface, "HUD", "Sway Bar",
                    "Stun gauge for enemies & bosses.\nFills up till they're stunned, then drains.",
                    "Game", "SwayBar", false)),
        live(wideOnly(choice(Tab::Interface, "Menus & Prompts", "Menu Width",
                             "Menus & screens (pause, options, roulette setup) are drawn for 4:3: shown 4:3 with side "
                             "bars, or stretched to the screen.",
                             "Video", "MenuLayout", "4:3", kMenuLayouts))),
        live(choice(Tab::Interface, "Menus & Prompts", "Button Prompts",
                    "Controller button hint style.\nThis choice reflects your value as a person.",
                    "Game", "ButtonPrompts", "auto", kButtonPrompts)),
        // F3 switches it too (and saves it).
        live(toggle(Tab::Interface, "Overlays", "FPS Counter", "Framerate & game speed statistics.", "Video",
                    "FpsCounter", false)),
        // Subtitles & closed captions (captions.cpp; [Subtitles] in GHR.ini).
        live(toggle(Tab::Interface, "Subtitles", "Subtitles", "Timed lines for cutscenes, movies\n& voices heard in play.",
                    "Subtitles", "Subtitles", true)),
        live(sub(toggle(Tab::Interface, "Subtitles", "Speaker Names", "The speaker's name over the line,\nwhere it's known.",
                        "Subtitles", "SpeakerNames", true),
                 "Subtitles")),
        live(sub(choice(Tab::Interface, "Subtitles", "Position",
                        "Voices heard in play can sit over whoever says them.\nCutscenes & the rest stay at the bottom.",
                        "Subtitles", "Position", "bottom", kSubtitlePositions),
                 "Subtitles")),
        live(sub(subtitleSlider("Text Size", "How big the subtitles are.", "TextSize", "100", kSubtitleSizes), "Subtitles")),
        live(toggle(Tab::Interface, "Subtitles", "Sound Captions", "Describes sounds & grunts:\n[glass breaks], [groans].",
                    "Subtitles", "SoundCaptions", false)),
        live(toggle(Tab::Interface, "Subtitles", "Music Captions", "Names the music when a track starts.", "Subtitles",
                    "MusicCaptions", false)),
        live(subtitleSlider("Background", "How dark the box behind each line is.", "Background", "75", kSubtitleBackgrounds)),

        // ---- Gameplay -------------------------------------------------------------------------------------------
        live(toggle(Tab::Gameplay, "Speed & Feed", "60 FPS",
                    "Play at a smooth sexy silky 60FPS.\nLeave OFF if you want the OG experience.", "Game",
                    "Fps60", false)),
        // One Control Style per device (K, Nov 16): the one in effect is the device used last.
        live(toggle(Tab::Gameplay, "Move & Groove", "Click-Stick Dash",
                    "Press & hold the stick to dash.\nRebindable in Controls.", "Game", "L3Dash", false)),
        live(note(toggle(Tab::Gameplay, "Move & Groove", "Busta-Chan Jive",
                         "Sprint attacks go through 99% of obstacles.\nSlide right through, swooce right over.",
                         "Game", "SprintTraversal", false),
                  "F2 > Debug > Stage collision marks them.")),
        live(toggle(Tab::Gameplay, "Style Shuffle", "Moveset Presets",
                    "Configure up to 4 styles; switch with the d-pad.\nLetters around the radar show your sweet sexy styles.",
                    "Game", "StyleSwitching", false)),
        live(sub(toggle(Tab::Gameplay, "Style Shuffle", "Signal Style Switch",
                        "Gene calls out each style as you switch to it & his God Hand flashes.", "Game", "StyleSignal",
                        true),
                 "StyleSwitching")),
        live(toggle(Tab::Gameplay, "Style Shuffle", "Buck Breaker",
                    "Pick how to punish stunned enemies.\nWorks with Moveset Presets. Some restrictions apply.",
                    "Game", "BuckBreaker", false)),
        live(toggle(Tab::Gameplay, "Fightin' Excitement", "Cunt Punter",
                    "Ball Buster works on women. Name changes on target.\nThis also works IRL, though your mileage may vary.", "Game", "BallBusterWomen", false)),
        live(toggle(Tab::Gameplay, "Fightin' Excitement", "Tension is Placable",
                    "After unleashing the God Hand, pull the trigger again\nto leash it early & keep your remaining Tension.",
                    "Game", "TensionPlacable", false)),
        live(sub(toggle(Tab::Gameplay, "Fightin' Excitement", "Off the Cuff",
                        "Unleash the God Hand with any Tension, not just full.\nGene is invulnerable only when unleashing at full Tension.",
                        "Game", "OffTheCuff", false),
                 "TensionPlacable")),
        live(toggle(Tab::Gameplay, "Fightin' Excitement", "Wild Curry Funk",
                    "Carry & throw more types of objects. Mostly chairs.\nIf it's not obvious, this makes the game "
                    "easier.",
                    "Game", "LiftChairs", false)),
        live(choice(Tab::Gameplay, "Roulette Charrette", "Roulette Timer",
                    "Time limit to select a move after opening the Roulette.\nTechniques fire off automatically at the end of the timer.",
                    "Game", "RouletteTimer", "normal", kRouletteTimers)),
        live(toggle(Tab::Gameplay, "Roulette Charrette", "Target Select",
                    "Switch Roulette targets with the right stick & the d-pad.\nHINT: You can also use the d-pad to cycle Roulette moves.",
                    "Game", "RouletteTargetCycle", false)),
        live(toggle(Tab::Gameplay, "Roulette Charrette", "Inverse Roulette",
                    "Reverse the direction of the roulette,\nso up goes up & down goes down.",
                    "Game", "RouletteInvert", false)),
        live(toggle(Tab::Gameplay, "Roulette Charrette", "Dry Spinning",
                    "You can open the Roulette even when you don't have balls.\nHINT: You can use the Roulette camera for targeting.",
                    "Game", "RouletteNoOrbs", false)),
        toggle(Tab::Gameplay, "Skip Poker", "Intro Skipper",
               "Start at the main menu: no Capcom & Clover logos & no \"Press Start\" screen.", "Game", "SkipIntro",
               false),
        toggle(Tab::Gameplay, "Skip Poker", "Hard-On",
               "Hard can be picked from the start instead of after a clear. Your save is not changed.", "Game",
               "UnlockHard", false),
        live(note(toggle(Tab::Gameplay, kMisque, "Better Shop & Casino Poses",
                         "Give the shop & casino people better poses.\nNot sure what else you were expecting...",
                         "Game", "NpcPoses", false),
                  "F2 > NPCs sets the poses.")),
        // Money (K, Nov 14): out of F2 into Options, no help text; F2 > NPCs keeps its slider (any whole percent).
        live(cash()), // Cash (K, Nov 16): above Money
        live(money()),

        // ---- Sound ----------------------------------------------------------------------------------------------
        live(choice(Tab::Sound, "Sound", "Mode", "Select between monaural,\nstereo, or surround sound.", "Sound", "Mode",
                    "stereo", kSoundModes)), // the game's own help (its SOUND row)
        live(toggle(Tab::Sound, "Sound", "Roulette Ratchet", "When you flick, it clicks.", "Sound", "RouletteRatchet", false)),
        live(volume("Music", "Set stage, boss, menu & minigame music volume.", "MusicVolume")),
        live(volume("Sound Effects", "Set the volume of ingame sound effects.", "EffectsVolume")),
        live(volume("Voices",
                    "Set the volume of ingame voice lines.\nCutscene music & voices are one track.",
                    "VoicesVolume")),

        // ---- Mods (the launcher only) ---------------------------------------------------------------------------
        custom("Character", Tab::Mods, "Character", "Character",
               "Who you play as. Currently, other characters use Gene's moves & his God Hand."),
        custom("Costume", Tab::Mods, "Character", "Costume", "What your character wears."),
        custom("Textures", Tab::Mods, "Texture Packs", "Replacement Textures",
               "Textures from your mods & texture packs.\nPress [T] in game to switch them on or off."),
    };
    const size_t kSettingCount = std::size(kSettings);

    const char *tabName(Tab tab)
    {
        switch (tab)
        {
        case Tab::Controls:
            return "Controls";
        case Tab::Display:
            return "Display";
        case Tab::Graphics:
            return "Graphics";
        case Tab::Interface:
            return "Interface";
        case Tab::Gameplay:
            return "Gameplay";
        case Tab::Sound:
            return "Sound";
        case Tab::Mods:
            return "Mods";
        }
        return "";
    }

    const Setting *find(const char *id)
    {
        for (const Setting &s : kSettings)
            if (std::strcmp(s.id, id) == 0)
                return &s;
        return nullptr;
    }

    namespace
    {
        bool same(const std::string &a, const char *b)
        {
            if (a.size() != std::strlen(b))
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            return true;
        }
    }

    std::string value(const IniFile &ini, const Setting &setting)
    {
        // The controller's Control Style and Switching: what [Game] ControlStyle / HoldMode say (K, Nov 26).
        if (std::strcmp(setting.id, "PadStyle") == 0 || std::strcmp(setting.id, "Switching") == 0)
        {
            const Setting *style = find("ControlStyle"), *mode = find("HoldMode");
            const std::string s = style ? value(ini, *style) : std::string("classic");
            if (std::strcmp(setting.id, "PadStyle") == 0)
            {
                if (!same(s, "modern") && !same(s, "hold"))
                    return "classic";
                const Setting *tiger = find("PadStrafingTiger");
                return tiger && on(ini, *tiger) ? "tiger" : "modern";
            }
            if (!same(s, "hold"))
                return "toggle";
            return mode && same(value(ini, *mode), "cam") ? "cam" : "brawl";
        }
        if (std::strcmp(setting.id, "DisplayMode") == 0) // two keys
            return ini.getBool("Video", "StartFullscreen", true)    ? "fullscreen"
                   : ini.getBool("Video", "StartMaximized", false) ? "maximized"
                                                                   : "window";
        if (!*setting.key)
            return {};
        std::string text = ini.get(setting.section, setting.key, "");
        if (std::strcmp(setting.key, "MenuButtons") == 0 && same(text, "modern"))
            return "western"; // the name before Oct 31
        if (!text.empty())
            return text;
        if (std::strcmp(setting.key, "MusicVolume") == 0 && ini.getBool("Sound", "MuteMusic", false))
            return "0"; // Music 0 replaces Mute Music (K, Nov 12)
        if (std::strcmp(setting.key, "CameraPreset") == 0) // before Nov 13 the preset was the four values' match
        {
            const auto number = [&](const char *key, float fallback) {
                const std::string v = ini.get("Video", key, "");
                return v.empty() ? fallback : static_cast<float>(std::atof(v.c_str()));
            };
            return cameraPresetId(number("FieldOfView", 100.0f), number("FightFieldOfView", 100.0f),
                                  number("CameraZoomOut", 0.0f), number("CameraTilt", 0.0f));
        }
        return setting.fallback;
    }

    bool on(const IniFile &ini, const Setting &setting)
    {
        const std::string text = value(ini, setting);
        return !text.empty() && text != "0";
    }

    int choiceIndex(const Setting &setting, const std::string &text)
    {
        for (int i = 0; i < setting.choiceCount; ++i)
            if (same(text, setting.choices[i].value))
                return i;
        return -1;
    }

    bool modernStyle(const IniFile &ini, int8_t device)
    {
        const Setting *pad = find("ControlStyle"), *kbm = find("KbmControlStyle");
        const bool padModern = pad && !same(value(ini, *pad), "classic");
        const bool kbmModern = kbm && (same(value(ini, *kbm), "modern") || same(value(ini, *kbm), "tiger"));
        return device == kPad ? padModern : device == kKeyboard ? kbmModern : padModern || kbmModern;
    }

    bool parentAllows(const IniFile &ini, const Setting &setting)
    {
        if (setting.freeCamera && !modernStyle(ini, -1))
            return false;
        if (!setting.parent)
            return true;
        if (std::strcmp(setting.parent, "DisplayMode") == 0) // two keys in GHR.ini (StartFullscreen, StartMaximized)
            return !ini.getBool("Video", "StartFullscreen", true) && !ini.getBool("Video", "StartMaximized", false);
        const Setting *parent = find(setting.parent);
        if (!parent)
            return true;
        if (!parentAllows(ini, *parent))
            return false; // a hidden row hides its own (K, Nov 26: Auto Brawl under a Switching that Classic hides)
        if (setting.parentValue)
            return parentValueIs(value(ini, *parent), setting.parentValue);
        return on(ini, *parent);
    }

    bool parentValueIs(const std::string &value, const char *parentValue)
    {
        for (const char *at = parentValue;;)
        {
            const char *bar = std::strchr(at, '|');
            const size_t n = bar ? static_cast<size_t>(bar - at) : std::strlen(at);
            if (n == value.size() && same(value, std::string(at, n).c_str()))
                return true;
            if (!bar)
                return false;
            at = bar + 1;
        }
    }

    void write(IniFile &ini, const Setting &setting, const std::string &value)
    {
        for (int i = 0; i < setting.choiceCount; ++i)
            if (setting.choices[i].planned && same(value, setting.choices[i].value))
                return; // coming later: not a pick yet
        if (std::strcmp(setting.key, "CameraPreset") == 0)
            return writeCameraPreset(ini, value); // its four values (Custom: from Action's)
        if (std::strcmp(setting.id, "DisplayMode") == 0)
            return writeDisplayMode(ini, value);
        if (std::strcmp(setting.id, "PadStyle") == 0)
        {
            // Modern Rambler and Strafing Tiger keep the switching they had; from Classic they start on Hold to Brawl
            // (the controller's default Modern; K, Nov 19).
            const Setting *style = find("ControlStyle");
            const std::string now = style ? settings::value(ini, *style) : std::string("classic");
            if (same(value, "classic"))
                ini.set("Game", "ControlStyle", "classic");
            else if (!same(now, "modern") && !same(now, "hold"))
            {
                ini.set("Game", "ControlStyle", "hold");
                ini.set("Game", "HoldMode", "brawl");
            }
            ini.setBool("Game", "PadStrafingTiger", same(value, "tiger"));
            return;
        }
        if (std::strcmp(setting.id, "Switching") == 0)
        {
            if (same(value, "toggle"))
                ini.set("Game", "ControlStyle", "modern");
            else
            {
                ini.set("Game", "ControlStyle", "hold");
                ini.set("Game", "HoldMode", same(value, "cam") ? "cam" : "brawl");
            }
            return;
        }
        if (*setting.key)
            ini.set(setting.section, setting.key, value);
    }

    const char *cameraPresetId(float fov, float fight, float zoomOut, float tilt)
    {
        const auto same = [](float a, float b) { return std::fabs(a - b) < 0.05f; };
        for (size_t i = 0; i < std::size(kCameraPresets); ++i)
        {
            const CameraPreset &p = kCameraPresets[i];
            if (same(fov, p.fieldOfView) && same(fight, p.fightFieldOfView) && same(zoomOut, p.cameraZoomOut) &&
                same(tilt, p.cameraTilt))
                return kCameraPresetChoices[i].value;
        }
        return "custom";
    }

    void writeDisplayMode(IniFile &ini, const std::string &mode)
    {
        ini.setBool("Video", "StartFullscreen", mode == "fullscreen");
        ini.setBool("Video", "StartMaximized", mode == "maximized");
    }

    void writeCameraPreset(IniFile &ini, const std::string &id)
    {
        // A preset writes its four values; Custom starts from Action's (K, Nov 13).
        size_t index = std::size(kCameraPresets) - 1; // Action
        for (size_t i = 0; i < std::size(kCameraPresets); ++i)
            if (same(id, kCameraPresetChoices[i].value))
                index = i;
        const CameraPreset &p = kCameraPresets[index];
        const auto text = [](float v) {
            char out[32];
            std::snprintf(out, sizeof(out), "%g", std::round(v * 100.0f) / 100.0f);
            return std::string(out);
        };
        ini.set("Video", "CameraPreset", id);
        ini.set("Video", "FieldOfView", text(p.fieldOfView));
        ini.set("Video", "FightFieldOfView", text(p.fightFieldOfView));
        ini.set("Video", "CameraZoomOut", text(p.cameraZoomOut));
        ini.set("Video", "CameraTilt", text(p.cameraTilt));
    }
}
