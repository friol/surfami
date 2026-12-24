
/*

    surFami
    SNES emulator
    friol 2k23+

*/

#include "imgui.h"
#include "imgui_internal.h" // BeginViewportSideBar, for the status bar
#include "imgui_impl_opengl3.h"
#include "imgui_impl_win32.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <wincodec.h>
#include <GL/GL.h>
#include <tchar.h>
#include <iomanip>
#include <sstream>
#include <iostream>
#include <cstdio>
#include <chrono>
#include <thread>

#include "resource.h"
#include "imfilebrowser.h"
#include "include/BitmapPlusPlus.hpp"

#include "audioSystem.h"
#include "romLoader.h"
#include "romArchive.h"
#include "mmu.h"
#include "ppu.h"
#include "apu.h"
#include "cpu5a22.h"
#include "debugger5a22.h"
#include "logger.h"
#include "cpu65816tester.h"
#include "testMMU.h"
#include "debuggerSPC700.h"
#include "spc700tester.h"
#include "saveState.h"
#include "frameRunner.h"
#include "romTestsEditor.h"
#include "guiUtils.h"

#pragma comment(lib, "windowscodecs.lib")

const  char* g_surfamiVersion = "1.6.0xmas";

struct WGL_WindowData { HDC hDC; };

// Data
static HGLRC            g_hRC;
static WGL_WindowData   g_MainWindow;
static int              g_Width;
static int              g_Height;
static HWND             g_hWnd;
static bool             g_isFullscreen = false;
static WINDOWPLACEMENT  g_prevPlacement = { sizeof(g_prevPlacement) };

typedef BOOL(WINAPI* PFNWGLSWAPINTERVALEXTPROC)(int interval);
static PFNWGLSWAPINTERVALEXTPROC g_wglSwapIntervalEXT = nullptr;
static bool             g_vsync = true;
static bool             g_showFullscreenFps = false;
static bool             g_noThrottle = false;
static bool             g_noThrottleChecked = false; // UI checkbox; the "\" key enables no throttling only while held
static bool             g_paused = false;           // P toggles it: the emulation stops, the UI keeps running
static bool             g_frameStepMode = false;    // F6 pauses in frame step mode: each further F6 emulates one frame, P resumes
static int              g_frameStepRequests = 0;    // frames to step (F6 presses not served yet)
static frameRunner      g_frameRunner;              // runs the emulation one video frame at a time
static unsigned long long g_emuFrames = 0;        // video frames emulated since the ROM or the last state was loaded (shown in the status bar)

// save states: requests from the menu/keys are served between emulated frames
static const int        g_numStateSlots = 4;
static bool             g_resetRequested = false;   // File > Reset: power on again the loaded ROM
static std::string      g_errorMessage;             // shown in the "Error" modal popup, then cleared
static std::string      g_lastRomName, g_lastArchiveEntry; // what was loaded last (for Reset)

// File > ROM info: what the loader found in the cartridge of the game loaded
struct loadedRomInfo
{
    std::string fileName;       // the file (with the archive entry, for a ROM inside an archive)
    romHeaderInfo header;
    bool isHiRom = false;
    int standard = 0;           // 0 NTSC, 1 PAL
    bool regionForced = false;  // the standard comes from Settings > Region, not from the header
    std::string coprocessor;
    bool coprocessorSupported = true;
};
static loadedRomInfo g_romInfo;

// Settings > Aspect ratio, saved in imgui.ini ([surFami][Video] section):
// 0 square pixels (256x224 shown as 8:7), 1 TV (pixels as wide as on a television: 8:7 NTSC, about 1.39 PAL,
// from the region of the game), 2 4:3
enum aspectMode { ASPECT_SQUARE, ASPECT_TV, ASPECT_4_3 };

// Settings > Region, saved in imgui.ini ([surFami][Video] section): the video standard of the emulated SNES, from the ROM
// header (auto) or forced. Applied when a ROM is loaded or reset
enum regionMode { REGION_AUTO, REGION_NTSC, REGION_PAL };
static int g_regionMode = REGION_AUTO;

// Settings > Power-on RAM, saved in imgui.ini ([surFami][Video] section): random bytes (as on the hardware) or zeros, for
// the ROMs that read RAM they never initialized. Applied when a ROM is loaded or reset
static bool g_zeroRam = false;

static int g_aspectMode = ASPECT_SQUARE;

// File > Recent games: the last games loaded, most recent first, saved in imgui.ini ([surFami][RecentGames] section)
struct recentGame { std::string romName, archiveEntry; };
static const size_t      g_maxRecentGames = 5;
static std::vector<recentGame> g_recentGames;
static int               g_recentGameRequested = -1;  // index chosen in the menu, loaded by handleRomLoading

// puts the game at the top of the list (once), keeping the last g_maxRecentGames
static void addRecentGame(const std::string& romName, const std::string& archiveEntry)
{
    g_recentGames.erase(std::remove_if(g_recentGames.begin(), g_recentGames.end(), [&](const recentGame& g)
        { return (_stricmp(g.romName.c_str(), romName.c_str()) == 0) && (g.archiveEntry == archiveEntry); }), g_recentGames.end());
    g_recentGames.insert(g_recentGames.begin(), { romName, archiveEntry });
    if (g_recentGames.size() > g_maxRecentGames) g_recentGames.resize(g_maxRecentGames);
}
static std::string      g_romBaseName;              // rom file name without path and extension, names the state files

// height / width of the picture on screen, for a video of image_width x image_height SNES pixels
static float displayAspectRatio(int image_width, int image_height)
{
    switch (g_aspectMode)
    {
        case ASPECT_TV:
        {
            // pixel aspect = TV square pixel clock / SNES dot clock (master / 4) / 2 (a line is 2 TV lines high):
            // NTSC 12.2727 / 5.3693 / 2 = 8:7, PAL 14.75 / 5.3203 / 2 = 1.386
            const bool pal = !g_romBaseName.empty() && (g_romInfo.standard == 1);
            const float pixelAspect = pal ? 1.3862f : (8.0f / 7.0f);
            return (float)image_height / ((float)image_width * pixelAspect);
        }
        case ASPECT_4_3:
            return 3.0f / 4.0f;
    }
    return (float)image_height / (float)image_width;
}

static int              g_saveStateSlot = -1;
static int              g_loadStateSlot = -1;
static std::string      g_statusMsg;                // shown for a few seconds in the status bar
static std::chrono::steady_clock::time_point g_statusMsgTime;

static bool isStatusMsgVisible()
{
    return !g_statusMsg.empty() && (std::chrono::steady_clock::now() - g_statusMsgTime < std::chrono::seconds(3));
}

// state slots shown as squares side by side (filled = a saved state exists, empty = free) on the SNES TV window and in
// fullscreen: for a few seconds after a game is loaded and after every save/load state (that slot is highlighted)
static bool             g_slotFull[g_numStateSlots] = {};
static bool             g_slotIncompatible[g_numStateSlots] = {}; // saved by another surFami version: can't be loaded
static int              g_slotLast = -1;            // slot used by the last save/load, -1 after loading a game
static std::chrono::steady_clock::time_point g_slotsTime;
static bool             g_slotsRequested = false;
static bool             g_slotsNumbers = true;      // false at game start when no state is saved: empty squares without numbers

static void showStateSlots(int lastSlot)
{
    for (int slot = 1;slot <= g_numStateSlots;slot++)
    {
        std::error_code ec;
        const std::string fileName = "states\\" + g_romBaseName + ".ss" + std::to_string(slot);
        g_slotFull[slot - 1] = std::filesystem::exists(fileName, ec);
        g_slotIncompatible[slot - 1] = g_slotFull[slot - 1] && !isStateFileCompatible(fileName);
    }
    // at game start the slots are shown only if there is a state that can be loaded
    if (lastSlot == -1)
    {
        bool anyLoadable = false;
        for (int i = 0; i < g_numStateSlots; i++) if (g_slotFull[i] && !g_slotIncompatible[i]) anyLoadable = true;
        if (!anyLoadable)
        {
            g_slotsRequested = false;
            g_slotsTime = std::chrono::steady_clock::time_point();
            return;
        }
    }
    g_slotLast = lastSlot;
    g_slotsNumbers = (lastSlot != -1) || (std::find(g_slotFull, g_slotFull + g_numStateSlots, true) != g_slotFull + g_numStateSlots);
    g_slotsTime = std::chrono::steady_clock::now();
    g_slotsRequested = true;
}

static bool areStateSlotsVisible()
{
    return g_slotsRequested && !g_romBaseName.empty() && (std::chrono::steady_clock::now() - g_slotsTime < std::chrono::seconds(4));
}

// draws the slots with their top-left corner at "pos"; returns the size of the row
static ImVec2 drawStateSlots(ImDrawList* drawList, ImVec2 pos, float squareSize)
{
    const float gap = squareSize * 0.3f;
    const float border = (std::max)(1.0f, squareSize * 0.08f);
    ImFont* font = ImGui::GetFont();
    const float fontSize = squareSize * 0.55f;

    // faded out in the last second
    const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_slotsTime).count();
    const float alpha = elapsed < 3.0f ? 1.0f : (std::max)(0.0f, 4.0f - elapsed);
    const auto a = [alpha](int v) { return (int)(v * alpha); };

    // a small caption above the row, so it is clear what the squares are
    const float rowWidth = g_numStateSlots * squareSize + (g_numStateSlots - 1) * gap;
    const char* caption = "save states";
    const float captionSize = squareSize * 0.32f;
    const ImVec2 captionExtent = font->CalcTextSizeA(captionSize, FLT_MAX, 0.0f, caption);
    const ImVec2 captionPos(pos.x + (rowWidth - captionExtent.x) * 0.5f, pos.y - captionExtent.y - squareSize * 0.08f);
    drawList->AddRectFilled(ImVec2(captionPos.x - captionSize * 0.3f, captionPos.y), ImVec2(captionPos.x + captionExtent.x + captionSize * 0.3f, captionPos.y + captionExtent.y),
        IM_COL32(0, 0, 0, a(140)), captionSize * 0.25f);
    drawList->AddText(font, captionSize, captionPos, IM_COL32(230, 230, 230, a(230)), caption);

    for (int i = 0;i < g_numStateSlots;i++)
    {
        const ImVec2 p0(pos.x + i * (squareSize + gap), pos.y);
        const ImVec2 p1(p0.x + squareSize, p0.y + squareSize);
        const bool used = (g_slotLast == i + 1);

        drawList->AddRectFilled(p0, p1, g_slotFull[i] ? IM_COL32(60, 200, 90, a(230)) : IM_COL32(0, 0, 0, a(140)), squareSize * 0.12f);
        drawList->AddRect(p0, p1, used ? IM_COL32(255, 220, 0, a(255)) : IM_COL32(220, 220, 220, a(200)), squareSize * 0.12f, 0, used ? border * 2.0f : border);

        // a state of another surFami version: crossed out, no number
        if (g_slotIncompatible[i])
        {
            const float m = squareSize * 0.22f;
            const ImU32 col = IM_COL32(200, 20, 20, a(255));
            drawList->AddLine(ImVec2(p0.x + m, p0.y + m), ImVec2(p1.x - m, p1.y - m), col, border * 1.5f);
            drawList->AddLine(ImVec2(p1.x - m, p0.y + m), ImVec2(p0.x + m, p1.y - m), col, border * 1.5f);
            continue;
        }

        if (!g_slotsNumbers) continue;
        const std::string label = std::to_string(i + 1);
        const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str());
        drawList->AddText(font, fontSize, ImVec2(p0.x + (squareSize - textSize.x) * 0.5f, p0.y + (squareSize - textSize.y) * 0.5f),
            g_slotFull[i] ? IM_COL32(0, 40, 10, a(255)) : IM_COL32(220, 220, 220, a(220)), label.c_str());
    }
    return ImVec2(g_numStateSlots * squareSize + (g_numStateSlots - 1) * gap, squareSize);
}

// debug windows that can be shown/hidden from the Window menu; visibility is saved in imgui.ini ([surFami][Windows] section)
enum surfamiWindow
{
    WND_REGISTERS, WND_SPC_REGISTERS, WND_CPU_DEBUGGER, WND_SPC_DEBUGGER, WND_PALETTE, WND_MEMORY, WND_LOG, WND_ROM_LOG, WND_COUNT
};

struct surfamiWindowToggle
{
    const char* menuName;
    const char* iniKey;
    bool visible;
};

static surfamiWindowToggle g_windows[WND_COUNT] =
{
    { "Registers window", "Registers", true },
    { "SPC700 Registers window", "SPC700Registers", true },
    { "5A22/65C816 Debuggah", "CPUDebugger", true },
    { "SPC700 Debuggah", "SPC700Debugger", true },
    { "Palette window", "Palette", true },
    { "Memory viewer", "Memory", true },
    { "Log window", "Log", true },
    { "ROM loading log window", "ROMLoadingLog", true },
};

// main window position/size, saved in imgui.ini ([surFami][MainWindow] section)
struct surfamiMainWindowSettings
{
    int x = 0, y = 0, w = 0, h = 0;
    bool maximized = false;
    bool valid = false;
};

static surfamiMainWindowSettings g_iniMainWindow;    // as read from imgui.ini
static WINDOWPLACEMENT g_lastPlacement = { sizeof(WINDOWPLACEMENT) };
static bool g_lastPlacementValid = false;

// remembers the main window placement; called when the window is being destroyed (imgui.ini is written after that)
void captureMainWindowPlacement()
{
    if (g_isFullscreen)
    {
        // the placement to restore is the one before going fullscreen
        g_lastPlacement = g_prevPlacement;
        g_lastPlacementValid = true;
    }
    else if (g_hWnd && ::GetWindowPlacement(g_hWnd, &g_lastPlacement))
    {
        g_lastPlacementValid = true;
    }
}

// SNES joypad: the keyboard key of every button, configured in Settings > Controller and saved in imgui.ini
// ([surFami][Controller] section, by key name). imgX/imgY: center of the button in controller.png (990x540)
enum snesButton
{
    BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_A, BTN_B, BTN_X, BTN_Y, BTN_L, BTN_R, BTN_START, BTN_SELECT, BTN_COUNT
};

struct snesButtonMapping
{
    const char* name;
    ImGuiKey defaultKey;
    ImGuiKey key;
    float imgX, imgY;
};

static snesButtonMapping g_buttons[BTN_COUNT] =
{
    { "Up",     ImGuiKey_UpArrow,    ImGuiKey_UpArrow,    235, 268 },
    { "Down",   ImGuiKey_DownArrow,  ImGuiKey_DownArrow,  235, 372 },
    { "Left",   ImGuiKey_LeftArrow,  ImGuiKey_LeftArrow,  180, 320 },
    { "Right",  ImGuiKey_RightArrow, ImGuiKey_RightArrow, 290, 320 },
    { "A",      ImGuiKey_Z,          ImGuiKey_Z,          855, 318 },
    { "B",      ImGuiKey_C,          ImGuiKey_C,          772, 388 },
    { "X",      ImGuiKey_X,          ImGuiKey_X,          772, 250 },
    { "Y",      ImGuiKey_V,          ImGuiKey_V,          690, 318 },
    { "L",      ImGuiKey_A,          ImGuiKey_A,          242, 108 },
    { "R",      ImGuiKey_S,          ImGuiKey_S,          760, 108 },
    { "Start",  ImGuiKey_M,          ImGuiKey_M,          518, 348 },
    { "Select", ImGuiKey_N,          ImGuiKey_N,          415, 348 },
};

static void setSnesButton(mmu& theMMU, int button, bool pressed)
{
    switch (button)
    {
        case BTN_UP: theMMU.pressUpKey(pressed); break;
        case BTN_DOWN: theMMU.pressDownKey(pressed); break;
        case BTN_LEFT: theMMU.pressLeftKey(pressed); break;
        case BTN_RIGHT: theMMU.pressRightKey(pressed); break;
        case BTN_A: theMMU.pressAKey(pressed); break;
        case BTN_B: theMMU.pressBKey(pressed); break;
        case BTN_X: theMMU.pressXKey(pressed); break;
        case BTN_Y: theMMU.pressYKey(pressed); break;
        case BTN_L: theMMU.pressLKey(pressed); break;
        case BTN_R: theMMU.pressRKey(pressed); break;
        case BTN_START: theMMU.pressStartKey(pressed); break;
        case BTN_SELECT: theMMU.pressSelectKey(pressed); break;
    }
}

// the keyboard key with that name (as given by ImGui::GetKeyName), ImGuiKey_None if there's none
static ImGuiKey keyFromName(const char* name)
{
    for (int k = ImGuiKey_Tab;k <= ImGuiKey_KeypadEqual;k++)
    {
        if (strcmp(ImGui::GetKeyName((ImGuiKey)k), name) == 0) return (ImGuiKey)k;
    }
    return ImGuiKey_None;
}

// imgui.ini handler for the windows visibility, the main window placement and the controller keys
void registerWindowsSettingsHandler()
{
    ImGuiSettingsHandler handler;
    handler.TypeName = "surFami";
    handler.TypeHash = ImHashStr("surFami");
    handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler*, const char* name) -> void*
    {
        if (strcmp(name, "Windows") == 0) return (void*)g_windows;
        if (strcmp(name, "MainWindow") == 0) return (void*)&g_iniMainWindow;
        if (strcmp(name, "Controller") == 0) return (void*)g_buttons;
        if (strcmp(name, "RecentGames") == 0) return (void*)&g_recentGames;
        if (strcmp(name, "Video") == 0) return (void*)&g_aspectMode;
        return nullptr;
    };
    handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line)
    {
        if (entry == (void*)g_windows)
        {
            for (auto& w : g_windows)
            {
                const size_t keyLen = strlen(w.iniKey);
                if ((strncmp(line, w.iniKey, keyLen) == 0) && (line[keyLen] == '='))
                {
                    w.visible = atoi(line + keyLen + 1) != 0;
                }
            }
        }
        else if (entry == (void*)&g_iniMainWindow)
        {
            int v = 0;
            if (sscanf_s(line, "X=%d", &v) == 1) g_iniMainWindow.x = v;
            else if (sscanf_s(line, "Y=%d", &v) == 1) g_iniMainWindow.y = v;
            else if (sscanf_s(line, "W=%d", &v) == 1) g_iniMainWindow.w = v;
            else if (sscanf_s(line, "H=%d", &v) == 1) g_iniMainWindow.h = v;
            else if (sscanf_s(line, "Maximized=%d", &v) == 1) g_iniMainWindow.maximized = (v != 0);
            g_iniMainWindow.valid = (g_iniMainWindow.w > 0) && (g_iniMainWindow.h > 0);
        }
        else if (entry == (void*)&g_aspectMode)
        {
            int v = 0;
            if ((sscanf_s(line, "AspectRatio=%d", &v) == 1) && (v >= ASPECT_SQUARE) && (v <= ASPECT_4_3)) g_aspectMode = v;
            else if ((sscanf_s(line, "Region=%d", &v) == 1) && (v >= REGION_AUTO) && (v <= REGION_PAL)) g_regionMode = v;
            else if (sscanf_s(line, "ZeroRam=%d", &v) == 1) g_zeroRam = (v != 0);
        }
        else if (entry == (void*)&g_recentGames)
        {
            // Game=path, or Game=archive path|entry in the archive (a Windows path has no '|')
            if ((strncmp(line, "Game=", 5) == 0) && (g_recentGames.size() < g_maxRecentGames))
            {
                const std::string value = line + 5;
                const size_t bar = value.find('|');
                if (bar == std::string::npos) g_recentGames.push_back({ value, "" });
                else g_recentGames.push_back({ value.substr(0, bar), value.substr(bar + 1) });
            }
        }
        else if (entry == (void*)g_buttons)
        {
            // Button=KeyName; unknown names keep the default key
            for (auto& b : g_buttons)
            {
                const size_t len = strlen(b.name);
                if ((strncmp(line, b.name, len) == 0) && (line[len] == '='))
                {
                    const ImGuiKey k = keyFromName(line + len + 1);
                    if (k != ImGuiKey_None) b.key = k;
                }
            }
        }
    };
    handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* buf)
    {
        buf->appendf("[%s][Windows]\n", h->TypeName);
        for (auto& w : g_windows)
        {
            buf->appendf("%s=%d\n", w.iniKey, w.visible ? 1 : 0);
        }
        buf->append("\n");

        buf->appendf("[%s][Video]\nAspectRatio=%d\nRegion=%d\nZeroRam=%d\n\n", h->TypeName, g_aspectMode, g_regionMode, g_zeroRam ? 1 : 0);

        buf->appendf("[%s][RecentGames]\n", h->TypeName);
        for (auto& g : g_recentGames)
        {
            if (g.archiveEntry.empty()) buf->appendf("Game=%s\n", g.romName.c_str());
            else buf->appendf("Game=%s|%s\n", g.romName.c_str(), g.archiveEntry.c_str());
        }
        buf->append("\n");

        buf->appendf("[%s][Controller]\n", h->TypeName);
        for (auto& b : g_buttons)
        {
            buf->appendf("%s=%s\n", b.name, ImGui::GetKeyName(b.key));
        }
        buf->append("\n");

        // while running (periodic saves) the window is alive; at exit the placement was captured in WM_DESTROY
        if (::IsWindow(g_hWnd)) captureMainWindowPlacement();
        if (g_lastPlacementValid)
        {
            const RECT& r = g_lastPlacement.rcNormalPosition;
            const bool maximized = (g_lastPlacement.showCmd == SW_SHOWMAXIMIZED) || ((g_lastPlacement.showCmd == SW_SHOWMINIMIZED) && (g_lastPlacement.flags & WPF_RESTORETOMAXIMIZED));
            buf->appendf("[%s][MainWindow]\nX=%d\nY=%d\nW=%d\nH=%d\nMaximized=%d\n\n", h->TypeName,
                (int)r.left, (int)r.top, (int)(r.right - r.left), (int)(r.bottom - r.top), maximized ? 1 : 0);
        }
    };
    ImGui::AddSettingsHandler(&handler);
}

// shows the main window with the placement saved in imgui.ini (if it's still on a connected monitor), or centered as default
void showMainWindow(HWND hwnd)
{
    if (g_iniMainWindow.valid)
    {
        RECT r = { g_iniMainWindow.x, g_iniMainWindow.y, g_iniMainWindow.x + g_iniMainWindow.w, g_iniMainWindow.y + g_iniMainWindow.h };
        if (::MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != nullptr)
        {
            WINDOWPLACEMENT wp = { sizeof(WINDOWPLACEMENT) };
            wp.rcNormalPosition = r;
            wp.showCmd = g_iniMainWindow.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
            ::SetWindowPlacement(hwnd, &wp);
            return;
        }
    }
    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
}

// asks ImGui to save imgui.ini when a window has been shown or hidden (from the menu or with its close button)
void checkWindowsVisibilityChanged()
{
    static int lastMask = -1;
    int mask = 0;
    for (int i = 0;i < WND_COUNT;i++)
    {
        if (g_windows[i].visible) mask |= 1 << i;
    }
    if ((lastMask != -1) && (mask != lastMask))
    {
        ImGui::MarkIniSettingsDirty();
    }
    lastMask = mask;
}

// Forward declarations of helper functions
bool CreateDeviceWGL(HWND hWnd, WGL_WindowData* data);
void CleanupDeviceWGL(HWND hWnd, WGL_WindowData* data);
void ResetDeviceWGL();
LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

logger glbTheLogger;

// Helper functions
bool CreateDeviceWGL(HWND hWnd, WGL_WindowData* data)
{
    HDC hDc = ::GetDC(hWnd);
    PIXELFORMATDESCRIPTOR pfd = { 0 };
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;

    const int pf = ::ChoosePixelFormat(hDc, &pfd);
    if (pf == 0)
        return false;
    if (::SetPixelFormat(hDc, pf, &pfd) == FALSE)
        return false;
    ::ReleaseDC(hWnd, hDc);

    data->hDC = ::GetDC(hWnd);
    if (!g_hRC)
        g_hRC = wglCreateContext(data->hDC);
    return true;
}

void CleanupDeviceWGL(HWND hWnd, WGL_WindowData* data)
{
    wglMakeCurrent(nullptr, nullptr);
    ::ReleaseDC(hWnd, data->hDC);
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg)
    {
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED)
        {
            g_Width = LOWORD(lParam);
            g_Height = HIWORD(lParam);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) // Disable ALT application menu
            return 0;
        break;
    case WM_DESTROY:
        captureMainWindowPlacement(); // imgui.ini is saved after the window is gone
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}

//
//
//

void prepareVRAMViewerTexture(GLuint& image_texture, int image_width, int image_height, unsigned char* image_data)
{
    // Create a OpenGL texture identifier
    glGenTextures(1, &image_texture);
    glBindTexture(GL_TEXTURE_2D, image_texture);

    // Setup filtering parameters for display
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    // Upload pixels into texture
#if defined(GL_UNPACK_ROW_LENGTH) && !defined(__EMSCRIPTEN__)
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, image_width, image_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, image_data);
}

void setVSync(bool vsync)
{
    // with vsync the display refresh paces the main loop, without it the audio queue does (see the main loop)
    g_vsync = vsync && (g_wglSwapIntervalEXT != nullptr);
    if (g_wglSwapIntervalEXT) g_wglSwapIntervalEXT((g_vsync && !g_noThrottle) ? 1 : 0);
}

void setNoThrottle(bool noThrottle, audioSystem& theAudioSys)
{
    // no throttling: the emulation runs as fast as possible, vsync is suspended and the extra audio is dropped
    g_noThrottle = noThrottle;
    theAudioSys.setFastForward(noThrottle);
    setVSync(g_vsync);
}

void setFullscreen(bool fullscreen)
{
    if (fullscreen == g_isFullscreen) return;

    DWORD style = ::GetWindowLong(g_hWnd, GWL_STYLE);
    if (fullscreen)
    {
        // borderless window covering the whole monitor
        MONITORINFO mi = { sizeof(mi) };
        if (::GetWindowPlacement(g_hWnd, &g_prevPlacement) && ::GetMonitorInfo(::MonitorFromWindow(g_hWnd, MONITOR_DEFAULTTOPRIMARY), &mi))
        {
            ::SetWindowLong(g_hWnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            ::SetWindowPos(g_hWnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_isFullscreen = true;
        }
    }
    else
    {
        ::SetWindowLong(g_hWnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        ::SetWindowPlacement(g_hWnd, &g_prevPlacement);
        ::SetWindowPos(g_hWnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_isFullscreen = false;
    }
}

// texture_height: height of the texture when the image uses only its top part (e.g. 224 lines in a 239 lines texture)
void renderToTexture(GLuint image_texture,int image_width,int image_height,unsigned char* image_data,ImVec2 displaySize=ImVec2(0,0),int texture_height=0)
{
    const ImVec2 uv1(1.0f, (texture_height > 0) ? (float)image_height / (float)texture_height : 1.0f);

    glBindTexture(GL_TEXTURE_2D, image_texture);

    glTexSubImage2D(
        GL_TEXTURE_2D,
        0,
        0,
        0,
        image_width,
        image_height,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        image_data
    );

    if ((displaySize.x > 0) && (displaySize.y > 0))
    {
        ImGui::Image((void*)(intptr_t)image_texture, displaySize, ImVec2(0, 0), uv1);
    }
    else if (image_width > 256)
    {
        ImGui::Image((void*)(intptr_t)image_texture, ImVec2((float)image_width, (float)image_height), ImVec2(0, 0), uv1);
    }
    else
    {
        ImGui::Image((void*)(intptr_t)image_texture, ImVec2((float)image_width * 2, (float)image_height * 2), ImVec2(0, 0), uv1);
    }
}

//
//
//

void displayRomLoadingLogWindow(std::vector<std::string>& romLoadingLog)
{
    ImGui::Begin("ROM loading log window", &g_windows[WND_ROM_LOG].visible);

    // the log scrolls above the Clear button, which stays at the bottom of the window
    const float footerHeight = ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("RomLogLines", ImVec2(0, -footerHeight), false, ImGuiWindowFlags_HorizontalScrollbar);
    for (auto& log : romLoadingLog)
    {
        ImGui::TextUnformatted(log.c_str());   // not Text: a % in a file name would be read as a format
    }
    // when a load adds lines, they are shown: scroll to the bottom
    static size_t shownLines = 0;
    if (romLoadingLog.size() > shownLines) ImGui::SetScrollHereY(1.0f);
    shownLines = romLoadingLog.size();
    ImGui::EndChild();

    if (ImGui::Button("Clear")) romLoadingLog.clear();

    ImGui::End();
}

void displayRegistersWindow(cpu5a22& theCPU,ppu& thePPU,unsigned long int totCPUCycles)
{
    ImGui::Begin("Registers window", &g_windows[WND_REGISTERS].visible);
    std::vector<std::string> regInfo = theCPU.getRegistersInfo();
    std::vector<std::string> m7regInfo = thePPU.getM7Matrix();

    for (auto& line : regInfo)
    {
        ImGui::Text(line.c_str());
    }

    std::string cycles = "Tot cycles:" + std::to_string(totCPUCycles);
    ImGui::Text(cycles.c_str());

    for (auto& line : m7regInfo)
    {
        ImGui::Text(line.c_str());
    }

    ImGui::End();
}

void displaySPCRegistersWindow(apu& theAPU)
{
    ImGui::Begin("SPC700 Registers window", &g_windows[WND_SPC_REGISTERS].visible);
    std::vector<std::string> regInfo = theAPU.getRegisters();

    for (auto& line : regInfo)
    {
        ImGui::Text(line.c_str());
    }

    ImGui::End();
}

void displaySPCDebugWindow(ppu& thePPU, mmu& theMMU, cpu5a22& pCPU, apu& pAPU, debuggerSPC700& pDbgr, bool& rush, unsigned short int& rushAddress,int& emustatus,audioSystem& theAudioSys)
{
    emustatus = emustatus;

    unsigned short int realPC = pAPU.getPC();
    std::vector<std::string> disasmed = pDbgr.disasmOpcodes(realPC,15,&pAPU);

    ImGui::Begin("SPC700 Debuggah", &g_windows[WND_SPC_DEBUGGER].visible);

    //if (emustatus == 0)
    {
        int iidx = 0;
        for (auto& instr : disasmed)
        {
            instr = instr;
            if (iidx == 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0, 0, 1));
                ImGui::Selectable(disasmed[iidx].c_str(), true);
                ImGui::PopStyleColor();
            }
            else ImGui::Selectable(disasmed[iidx].c_str(), false);

            std::string curAddress = disasmed[iidx].substr(0, 4);
            std::string cmd = "Run to address:" + curAddress;

            std::string curElement = "CtxMenu" + std::to_string(iidx);
            if (ImGui::BeginPopupContextItem(curElement.c_str()))
            {
                if (ImGui::Selectable(cmd.c_str()))
                {
                    unsigned short int iAddr;
                    std::stringstream ss;
                    ss << std::hex << curAddress;
                    ss >> iAddr;
                    rushAddress = iAddr;
                    rush = true;
                }
                ImGui::EndPopup();
            }

            iidx += 1;
        }
    }

    // step button
    ImGui::Text(" ");
    if (ImGui::Button("StepOne"))
    {
        int cycs = pAPU.stepOne();
        if (cycs != -1)
        {
            int cpucycs = 0;
            cpucycs+=pCPU.stepOne();
            cpucycs += pCPU.stepOne();
            cpucycs += pCPU.stepOne();
            thePPU.step(cpucycs, theMMU, pCPU);
        }
        pAPU.step(theAudioSys);
    }

    ImGui::End();
}

void displayDebugWindow(cpu5a22& theCPU, debugger5a22& theDebugger5a22, mmu& theMMU,bool& isDebugWindowFocused,bool& rush,int& rushAddress,char* jumpToAppoBuf,unsigned long int& totCPUCycles,int& emustatus,ppu& thePPU)
{
    unsigned int realPC = (theCPU.getPB() << 16) | theCPU.getPC();
    std::vector<disasmInfoRec> disasmed = theDebugger5a22.debugCode(realPC, 20, &theCPU, &theMMU);

    ImGui::Begin("5A22/65C816 Debuggah", &g_windows[WND_CPU_DEBUGGER].visible);

    if (ImGui::IsWindowFocused())
    {
        isDebugWindowFocused = true;
    }
    else isDebugWindowFocused = false;

    //if (emustatus == 0)
    {
        int iidx = 0;
        for (auto& instr : disasmed)
        {
            if (iidx == 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0, 0, 1));
                ImGui::Selectable(instr.disasmed.c_str(), true);
                ImGui::PopStyleColor();
            }
            else ImGui::Selectable(instr.disasmed.c_str(), false);

            std::string curAddress = instr.disasmed.substr(0, 6);
            std::string cmd = "Run to address:" + curAddress;

            std::string curElement = "CtxMenu" + std::to_string(iidx);
            if (ImGui::BeginPopupContextItem(curElement.c_str()))
            {
                if (ImGui::Selectable(cmd.c_str()))
                {
                    rush = true;

                    int iAddr;
                    std::stringstream ss;
                    ss << std::hex << curAddress;
                    ss >> iAddr;
                    rushAddress = iAddr;
                }
                ImGui::EndPopup();
            }

            iidx += 1;
        }
    }

    ImGui::Text(" ");
    ImGui::Text(" ");

    // jumpto
    ImGui::InputText("Step to", jumpToAppoBuf,256); ImGui::SameLine();
    if (ImGui::Button("StepTo!"))
    {
        if (strlen(jumpToAppoBuf) == 0)
        {
            ImGui::OpenPopup("MsgBox");
        }
        else
        {
            rush = true;

            int iAddr;
            std::stringstream ss;
            ss << std::hex << jumpToAppoBuf;
            ss >> iAddr;
            rushAddress = iAddr;
        }

    }

    // step button
    ImGui::Text(" ");
    if (ImGui::Button("StepOne"))
    {
        int cycs= theCPU.stepOne();
        if (cycs != -1)
        {
            totCPUCycles += cycs;
            thePPU.step(cycs,theMMU,theCPU);
        }
    }
    
    ImGui::SameLine();
    // step until UNK
    if (ImGui::Button("Step to UNK"))
    {
        int res = 0;
        while (res != -1)
        {
            res = theCPU.stepOne();
            if (res != -1)
            {
                totCPUCycles += res;
                thePPU.step(res, theMMU, theCPU);
            }
        }
    }

    ImGui::SameLine();
    // step 100
    if (ImGui::Button("Step 100"))
    {
        int res = 0;
        int cycs;
        while (res <100)
        {
            cycs = theCPU.stepOne();
            if (cycs != -1)
            {
                totCPUCycles += cycs;
                thePPU.step(cycs, theMMU, theCPU);
                res += 1;
            }
            else
            {
                res = 100;
            }
        }
    }

    ImGui::SameLine();
    // step 10k
    if (ImGui::Button("Step 100k"))
    {
        int res = 0;
        int cycs;
        while (res < 100000)
        {
            cycs = theCPU.stepOne();
            if (cycs != -1)
            {
                totCPUCycles += cycs;
                thePPU.step(cycs, theMMU, theCPU);
                res += 1;
            }
            else
            {
                res = 10000;
            }
        }
    }

    int pushedColors = 1;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ImColor(0.6f, 0.1f, 0.1f)));
    ImGui::SameLine();
    // RUN!
    if (ImGui::Button("Go!"))
    {
        emustatus = 1;
    }
    ImGui::PopStyleColor(pushedColors);

    ImGui::SameLine();
    // Stop
    if (ImGui::Button("Stop"))
    {
        emustatus = 0;
    }

    // error message box
    bool open = true;
    centerNextWindow();
    if (ImGui::BeginPopupModal("MsgBox", &open))
    {
        ImGui::Text("Must enter a value");
        if (ImGui::Button("Close"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::End();
}

void displayLogWindow()
{
    ImGui::Begin("Log window", &g_windows[WND_LOG].visible);

    const int nmsgToDisplay = 9;

    if (glbTheLogger.getMessages().size() < nmsgToDisplay)
    {
        for (auto& msg : glbTheLogger.getMessages())
        {
            ImGui::Text(msg.c_str());
        }
    }
    else
    {
        for (int msg = ((int)glbTheLogger.getMessages().size() - nmsgToDisplay);msg < (int)glbTheLogger.getMessages().size();msg++)
        {
            std::string mex = glbTheLogger.getMessages()[msg];
            ImGui::Text(mex.c_str());
        }
    }

    ImGui::End();
}

void displayPaletteWindow(ppu& thePPU)
{
    ImGui::Begin("Palette Window", &g_windows[WND_PALETTE].visible);

    unsigned char palArr[512];
    thePPU.getPalette(palArr);

    ImGui::Text("SNES palette colors");
    int colidx = 0;
    for (int i = 0; i < 64; i++)
    {
        if ((i > 0) && ((i % 16) != 0))
        {
            ImGui::SameLine();
        }
        // palette entry is ?bbbbbgg gggrrrrr
        unsigned int palcol = (((int)(palArr[colidx+1]&0x7f)) << 8) | palArr[colidx];
        int red = palcol & 0x1f; red <<= 3;
        int green = (palcol >> 5) & 0x1f; green <<= 3;
        int blue = (palcol >> 10) & 0x1f; blue <<= 3;

        ImGui::PushID(i);
        ImVec4 colf = ImVec4(((float)(red)) / 255.0f, ((float)((green) & 0xff)) / 255.0f, ((float)((blue) & 0xff)) / 255.0f, 1.0f);

        ImGui::PushStyleColor(ImGuiCol_Button, colf);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colf);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colf);
        ImGui::Button(" ");
        ImGui::PopStyleColor(3);
        ImGui::PopID();

        colidx += 2;
    }

    ImGui::End();
}

void displayVRAMViewerWindow(GLuint renderTexture,int image_width,int image_height,unsigned char* parr,ppu& thePPU)
{
    ImGui::Begin("VRAM viewer");

    thePPU.tileViewerRenderTiles();
    renderToTexture(renderTexture,image_width,image_height,parr);

    ImGui::End();
}

// the status message over the bottom center of the video (pos, size), in fullscreen (in a window it is in the status
// bar): a long one (as a file path) wraps on more lines
void drawStatusMsgOverlay(ImDrawList* drawList, ImVec2 pos, ImVec2 size, float fontSize)
{
    const char* text = g_statusMsg.c_str();
    ImFont* font = ImGui::GetFont();
    const float margin = fontSize * 0.5f;
    const float wrapWidth = (std::max)(size.x - margin * 3.0f, fontSize * 4.0f);
    const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, wrapWidth, text);
    const ImVec2 textPos(pos.x + (size.x - textSize.x) * 0.5f, pos.y + size.y - textSize.y - margin);
    drawList->AddRectFilled(ImVec2(textPos.x - margin * 0.5f, textPos.y - margin * 0.25f), ImVec2(textPos.x + textSize.x + margin * 0.5f, textPos.y + textSize.y + margin * 0.25f), IM_COL32(0, 0, 0, 140), 4.0f);
    drawList->AddText(font, fontSize, textPos, IM_COL32(255, 255, 255, 255), text, nullptr, wrapWidth);
}

void displaySNESScreenWindowFullscreen(GLuint renderTextureHires, int image_width, int image_height, bool& isWindowFocused, ppu& thePPU)
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 1));
    ImGui::Begin("SNES TV Output Fullscreen", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);

    // the game receives the keyboard input while in fullscreen
    isWindowFocused = true;

    // hide the mouse cursor (the win32 backend calls SetCursor(nullptr) for ImGuiMouseCursor_None)
    ImGui::SetMouseCursor(ImGuiMouseCursor_None);

    // biggest size that fits the screen keeping the SNES aspect ratio, centered
    const float srcH = (float)image_height * 2, srcW = srcH / displayAspectRatio(image_width, image_height);
    const float scale = (std::min)(viewport->Size.x / srcW, viewport->Size.y / srcH);
    const ImVec2 size(srcW * scale, srcH * scale);
    ImGui::SetCursorPos(ImVec2((viewport->Size.x - size.x) * 0.5f, (viewport->Size.y - size.y) * 0.5f));

    renderToTexture(renderTextureHires, image_width * 2, image_height * 2, thePPU.getHiresFramebuffer(), size, thePPU.getPPUMaxResolutionY() * 2);

    // indicators top left, one under the other: no throttle, then pause (or frame step)
    float topLeftY = viewport->Pos.y;

    // no throttle indicator, top left
    if (g_noThrottle)
    {
        const char* text = ">> NO THROTTLE";
        ImFont* font = ImGui::GetFont();
        const float fontSize = (std::max)(ImGui::GetFontSize() * 1.5f, viewport->Size.y / 30.0f);
        const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
        const float margin = fontSize * 0.5f;
        const ImVec2 pos(viewport->Pos.x + margin, topLeftY + margin * 0.5f);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(ImVec2(pos.x - margin * 0.5f, pos.y - margin * 0.25f), ImVec2(pos.x + textSize.x + margin * 0.5f, pos.y + textSize.y + margin * 0.25f), IM_COL32(0, 0, 0, 140), 4.0f);
        drawList->AddText(font, fontSize, pos, IM_COL32(255, 128, 0, 255), text);
        topLeftY = pos.y + textSize.y + margin * 0.25f;
    }

    // fps counter, top right (F9 toggles it)
    if (g_showFullscreenFps)
    {
        char fpsText[32];
        sprintf_s(fpsText, "%.1f fps", ImGui::GetIO().Framerate);
        ImFont* font = ImGui::GetFont();
        const float fontSize = (std::max)(ImGui::GetFontSize() * 1.5f, viewport->Size.y / 30.0f); // scales with the screen
        const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, fpsText);
        const float margin = fontSize * 0.5f;
        const ImVec2 pos(viewport->Pos.x + viewport->Size.x - textSize.x - margin, viewport->Pos.y + margin * 0.5f);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(ImVec2(pos.x - margin * 0.5f, pos.y - margin * 0.25f), ImVec2(pos.x + textSize.x + margin * 0.5f, pos.y + textSize.y + margin * 0.25f), IM_COL32(0, 0, 0, 140), 4.0f);
        drawList->AddText(font, fontSize, pos, IM_COL32(255, 255, 0, 255), fpsText);
    }

    // pause indicator, top left (in frame step mode with the frame number)
    if (g_paused && g_frameStepMode)
    {
        char text[64];
        sprintf_s(text, "FRAME STEP %llu  (F6 next, P resume)", g_emuFrames);
        ImFont* font = ImGui::GetFont();
        const float fontSize = (std::max)(ImGui::GetFontSize(), viewport->Size.y / 40.0f);
        const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
        const float margin = fontSize * 0.5f;
        const ImVec2 pos(viewport->Pos.x + margin, topLeftY + margin * 0.5f);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(ImVec2(pos.x - margin * 0.5f, pos.y - margin * 0.25f), ImVec2(pos.x + textSize.x + margin * 0.5f, pos.y + textSize.y + margin * 0.25f), IM_COL32(0, 0, 0, 140), 4.0f);
        drawList->AddText(font, fontSize, pos, IM_COL32(255, 204, 0, 255), text);
    }
    else if (g_paused)
    {
        const char* text = "|| PAUSED";
        ImFont* font = ImGui::GetFont();
        const float fontSize = (std::max)(ImGui::GetFontSize() * 1.5f, viewport->Size.y / 30.0f);   // as NO THROTTLE
        const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
        const float margin = fontSize * 0.5f;
        const ImVec2 pos(viewport->Pos.x + margin, topLeftY + margin * 0.5f);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(ImVec2(pos.x - margin * 0.5f, pos.y - margin * 0.25f), ImVec2(pos.x + textSize.x + margin * 0.5f, pos.y + textSize.y + margin * 0.25f), IM_COL32(0, 0, 0, 140), 4.0f);
        drawList->AddText(font, fontSize, pos, IM_COL32(255, 204, 0, 255), text);
    }

    // state slots, top center
    if (areStateSlotsVisible())
    {
        const float squareSize = (std::max)(ImGui::GetFontSize() * 2.0f, viewport->Size.y / 20.0f);
        const float rowWidth = g_numStateSlots * squareSize + (g_numStateSlots - 1) * squareSize * 0.3f;
        drawStateSlots(ImGui::GetWindowDrawList(), ImVec2(viewport->Pos.x + (viewport->Size.x - rowWidth) * 0.5f, viewport->Pos.y + squareSize * 0.5f), squareSize);
    }

    // status messages (save states, saved images), bottom center
    if (isStatusMsgVisible()) drawStatusMsgOverlay(ImGui::GetWindowDrawList(), viewport->Pos, viewport->Size, (std::max)(ImGui::GetFontSize() * 1.5f, viewport->Size.y / 30.0f));

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);

    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        setFullscreen(false);
    }
}


struct tvWindowAspect
{
    float videoRatio = 224.0f / 256.0f; // height / width of the emulated video
    float titleBarHeight = 0.0f;
    bool heightDrives = false;          // the user is dragging the top or bottom border
};

// size constraint of the TV window: the content keeps the video proportions. The height drives the width while
// the top or bottom border is dragged, otherwise the width drives the height (sides, corners, no resize).
// The choice depends on what is dragged, not on the mouse movement, so it doesn't change from frame to frame
static void keepTVWindowAspect(ImGuiSizeCallbackData* data)
{
    const tvWindowAspect* aspect = (const tvWindowAspect*)data->UserData;

    if (aspect->heightDrives)
    {
        const float contentHeight = data->DesiredSize.y - aspect->titleBarHeight;
        data->DesiredSize.x = floorf(contentHeight / aspect->videoRatio + 0.5f);
    }
    else
    {
        data->DesiredSize.y = floorf(data->DesiredSize.x * aspect->videoRatio + 0.5f) + aspect->titleBarHeight;
    }
}

void displaySNESScreenWindow(GLuint renderTextureHires, int image_width, int image_height,bool& isWindowFocused,ppu& thePPU)
{
    if (g_isFullscreen)
    {
        displaySNESScreenWindowFullscreen(renderTextureHires, image_width, image_height, isWindowFocused, thePPU);
        return;
    }

    // The video fills the whole window and the window always keeps the proportions of the emulated video:
    // the constraint is applied every frame, so it also fits the window at startup and when the video
    // changes lines (224/239 with overscan)
    static tvWindowAspect aspect;
    aspect.videoRatio = displayAspectRatio(image_width, image_height);
    aspect.titleBarHeight = ImGui::GetFrameHeight();
    aspect.heightDrives = false;
    if (ImGuiWindow* tvWindow = ImGui::FindWindowByName("SNES TV Output"))
    {
        const ImGuiID active = ImGui::GetActiveID();
        aspect.heightDrives = (active != 0) &&
            ((active == ImGui::GetWindowResizeBorderID(tvWindow, ImGuiDir_Up)) || (active == ImGui::GetWindowResizeBorderID(tvWindow, ImGuiDir_Down)));
    }

    ImGui::SetNextWindowSize(ImVec2((float)image_height * 2 / aspect.videoRatio, (float)image_height * 2 + aspect.titleBarHeight), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2((float)image_height / aspect.videoRatio, (float)image_height + aspect.titleBarHeight), ImVec2(FLT_MAX, FLT_MAX), keepTVWindowAspect, &aspect);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("SNES TV Output", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();

    if (ImGui::IsWindowFocused())
    {
        isWindowFocused = true;
    }
    else isWindowFocused = false;

    const ImVec2 contentSize = ImGui::GetContentRegionAvail();

    const ImVec2 videoTopLeft = ImGui::GetCursorScreenPos();
    unsigned char* parrHires = thePPU.getHiresFramebuffer();
    renderToTexture(renderTextureHires, image_width*2, image_height*2, parrHires,
        ImVec2((std::max)(contentSize.x, 1.0f), (std::max)(contentSize.y, 1.0f)), thePPU.getPPUMaxResolutionY() * 2);

    // state slots, over the bottom left corner of the video
    if (areStateSlotsVisible())
    {
        const float squareSize = (std::max)(14.0f, (std::min)(contentSize.x / 14.0f, 40.0f));
        drawStateSlots(ImGui::GetWindowDrawList(), ImVec2(videoTopLeft.x + squareSize * 0.5f, videoTopLeft.y + contentSize.y - squareSize * 1.5f), squareSize);
    }

    ImGui::End();
}

void displayMemoryWindow(mmu& theMMU,ppu& thePPU,int& baseAddress)
{
    ImGui::Begin("Memory viewer", &g_windows[WND_MEMORY].visible);

    int hSteps = 16;
    int rows = 40;
    int bgmode = thePPU.getCurrentBGMode();
    bgmode++;

    const char* items[] = {"VRAM","Memory","OAM","CGRAM"};
    static const char* current_item = "VRAM";

    if (ImGui::BeginCombo("##combo", current_item))
    {
        for (int n = 0; n < IM_ARRAYSIZE(items); n++)
        {
            bool is_selected = (current_item == items[n]);
            if (ImGui::Selectable(items[n], is_selected))
            {
                current_item = items[n];
            }
            if (is_selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    if (strcmp(current_item,"VRAM")==0)
    {
        int curAddr = 0x0000;

        for (int r = 0;r < rows;r++)
        {
            std::string sRow;
            std::stringstream strr;
            strr << std::hex << std::setw(6) << std::setfill('0') << curAddr;
            sRow += strr.str() + "  ";

            for (int x = 0;x < hSteps;x += 2)
            {
                unsigned char byteSized0 = thePPU.getVRAMPtr()[curAddr]&0xff;
                unsigned char byteSized1 = thePPU.getVRAMPtr()[curAddr]>>8;

                std::stringstream strrloc;
                strrloc << std::hex << std::setw(2) << std::setfill('0') << (int)byteSized0;
                sRow += strrloc.str() + " ";

                std::stringstream strr2;
                strr2 << std::hex << std::setw(2) << std::setfill('0') << (int)byteSized1;
                sRow += strr2.str() + " ";

                curAddr += 1;
            }

            ImGui::Text(sRow.c_str());
        }
    }
    else if (strcmp(current_item, "CGRAM") == 0)
    {
        int curAddr = 0x0000;

        for (int r = 0;r < 32;r++)
        {
            std::string sRow;
            std::stringstream strr;
            strr << std::hex << std::setw(6) << std::setfill('0') << curAddr;
            sRow += strr.str() + "  ";

            for (int x = 0;x < hSteps;x += 1)
            {
                unsigned char byteSized0 = thePPU.getCGRAMPtr()[curAddr] & 0xff;

                std::stringstream strrloc;
                strrloc << std::hex << std::setw(2) << std::setfill('0') << (int)byteSized0;
                sRow += strrloc.str() + " ";

                curAddr += 1;
            }

            ImGui::Text(sRow.c_str());
        }
    }
    else if (strcmp(current_item, "OAM") == 0)
    {
        int curAddr = 0;
        unsigned char* pOAM = thePPU.getOAMPtr();
        for (int r = 0;r < rows;r++)
        {
            std::string sRow;
            std::stringstream strr;
            strr << std::hex << std::setw(6) << std::setfill('0') << curAddr;
            sRow += strr.str() + "  ";

            for (int x = 0;x < hSteps;x += 1)
            {
                unsigned char byteSized0 = *pOAM;
                //unsigned char byteSized0 = theMMU.read8(curAddr);

                std::stringstream strrloc;
                strrloc << std::hex << std::setw(2) << std::setfill('0') << (int)byteSized0;
                sRow += strrloc.str() + " ";

                curAddr += 1;
                pOAM++;
            }

            ImGui::Text(sRow.c_str());
        }
    }
    else
    {
        int curAddr = baseAddress;

        for (int r = 0;r < rows;r++)
        {
            std::string sRow;
            std::stringstream strr;
            strr << std::hex << std::setw(6) << std::setfill('0') << curAddr;
            sRow += strr.str() + "  ";

            for (int x = 0;x < hSteps;x += 1)
            {
                //unsigned char byteSized0 = *pOAM;
                //pOAM++;
                unsigned char byteSized0 = theMMU.read8(curAddr);
                //unsigned char byteSized0 = thePPU.getVRAMPtr()[curAddr]&0xff;
                //unsigned char byteSized1 = thePPU.getVRAMPtr()[curAddr]>>8;

                std::stringstream strrloc;
                strrloc << std::hex << std::setw(2) << std::setfill('0') << (int)byteSized0;
                sRow += strrloc.str() + " ";

                /*std::stringstream strr2;
                strr2 << std::hex << std::setw(2) << std::setfill('0') << (int)byteSized1;
                sRow += strr2.str() + " ";*/

                curAddr += 1;
            }

            ImGui::Text(sRow.c_str());
        }
    }


    ImGui::End();
}

void runCpuTests(debugger5a22& theDebugger5a22)
{
    std::vector<debugInfoRec>* pOpcodeList = theDebugger5a22.getOpcodesList();
    for (auto& testCase : *pOpcodeList)
    {
        if (testCase.validatedTomHarte == false)
        {
            testMMU testMMU;
            cpu5a22 testCPU(&testMMU, true);
            cpu65816tester cpuTester(testMMU, testCPU);

            std::stringstream strr;
            strr << std::hex << std::setw(2) << std::setfill('0') << (int)testCase.opcode;
            std::string curOpcode = strr.str();

            cpuTester.loadTest("D:\\prova\\snes\\ProcessorTests-main\\65816\\v1\\" + curOpcode + ".n.json");
            if (cpuTester.executeTest() != 0) return;
        }
    }
}

void runSpcTests(debuggerSPC700& theDebuggerSPC)
{
    std::vector<dbgSPC700info>* pSPCOpcodeList = theDebuggerSPC.getOpcodesList();
    for (auto& testCase : *pSPCOpcodeList)
    {
        if (testCase.isValidatedTomHarte == false)
        {
            testMMU tstMMU;
            apu testAPU;
            spc700tester cpuTester(tstMMU, testAPU);

            std::stringstream strr;
            strr << std::hex << std::setw(2) << std::setfill('0') << (int)testCase.opcode;
            std::string curOpcode = strr.str();

            cpuTester.loadTest("D:\\prova\\snes\\ProcessorTests-main\\spc700\\v1\\" + curOpcode + ".json");
            if (cpuTester.executeTest() != 0) return;
        }
    }
}

// TV static, shown in the SNES TV Output window when no ROM is loaded.
// framebuffer is the RGBA hires buffer (2x the SNES resolution): the noise is drawn in 2x2 blocks, at SNES resolution
void renderTvNoise(unsigned char* framebuffer, int width, int height)
{
    static unsigned int seed = 0x9e3779b9;
    static auto lastUpdate = std::chrono::steady_clock::time_point();
    static int lastWidth = 0, lastHeight = 0;
    static float bandPhase = 0.0f;

    // the static changes slowly (about 10 times a second); between two updates the previous noise stays in the framebuffer
    const auto now = std::chrono::steady_clock::now();
    if ((width == lastWidth) && (height == lastHeight) && (now - lastUpdate < std::chrono::milliseconds(50))) return;
    lastUpdate = now;
    lastWidth = width;
    lastHeight = height;

    // the hum bar (a wide darker band) rolls slowly up the screen
    bandPhase += 0.012f;
    if (bandPhase > 1.0f) bandPhase -= 1.0f;

    const float halfW = width * 0.5f;
    const float halfH = height * 0.5f;
    auto next = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };

    for (int y = 0;y < height;y += 2)
    {
        // each line slightly brighter or darker, like an analog signal
        const int lineBias = (int)(next() % 36) - 18;
        const float ny = (y - halfH) / halfH;

        // hum bar
        const float band = 0.5f + 0.5f * sinf(6.2831853f * ((float)y / height * 1.3f + bandPhase));
        const float bandGain = 1.0f - 0.22f * band;

        // now and then a line is smeared horizontally: a streak of grain stretched along the line
        const bool streak = (next() % 90) == 0;
        const int streakStart = streak ? (int)(next() % (unsigned)(width / 2)) : 0;
        const int streakEnd = streak ? streakStart + (int)(next() % (unsigned)(width / 2)) : 0;

        float prev = 128.0f;
        for (int x = 0;x < width;x += 2)
        {
            float v = (float)(int)(next() >> 24);
            // analog grain is a bit smeared along the line
            const bool inStreak = streak && (x >= streakStart) && (x < streakEnd);
            v = prev + (v - prev) * (inStreak ? 0.12f : 0.7f);
            prev = v;
            v += (float)lineBias + (inStreak ? 60.0f : 0.0f);

            // light vignette: slightly darker towards the corners
            const float nx = (x - halfW) / halfW;
            float vignette = 1.0f - 0.22f * (nx * nx + ny * ny);
            if (vignette < 0.5f) vignette = 0.5f;
            v *= vignette * bandGain;

            int iv = (int)v;
            if (iv < 0) iv = 0;
            if (iv > 255) iv = 255;

            for (int dy = 0;dy < 2;dy++)
            {
                // the second pixel row of each pair is a bit darker: scanlines
                const int rowV = dy ? (iv * 85) / 100 : iv;
                unsigned char* p = &framebuffer[(((y + dy) * width) + x) * 4];
                for (int dx = 0;dx < 2;dx++)
                {
                    p[0] = (unsigned char)rowV; p[1] = (unsigned char)rowV; p[2] = (unsigned char)rowV; p[3] = 0xff;
                    p += 4;
                }
            }
        }
    }
}

void setStatusMsg(const std::string& msg);

// puts an RGBA picture (top row first) in the Windows clipboard, as a 24 bit DIB
bool copyImageToClipboard(const unsigned char* rgba, int width, int height)
{
    const size_t stride = (((size_t)width * 3) + 3) & ~(size_t)3;
    HGLOBAL hMem = ::GlobalAlloc(GHND, sizeof(BITMAPINFOHEADER) + (stride * height));
    if (!hMem) return false;
    unsigned char* mem = (unsigned char*)::GlobalLock(hMem);
    if (!mem) { ::GlobalFree(hMem); return false; }

    BITMAPINFOHEADER header = {};
    header.biSize = sizeof(header);
    header.biWidth = width;
    header.biHeight = height;   // positive: bottom row first
    header.biPlanes = 1;
    header.biBitCount = 24;
    header.biCompression = BI_RGB;
    header.biSizeImage = (DWORD)(stride * height);
    memcpy(mem, &header, sizeof(header));

    for (int y = 0;y < height;y++)
    {
        const unsigned char* src = rgba + ((size_t)(height - 1 - y) * width * 4);
        unsigned char* dst = mem + sizeof(header) + (stride * y);
        for (int x = 0;x < width;x++, src += 4, dst += 3)
        {
            dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0];
        }
    }
    ::GlobalUnlock(hMem);

    // another program can keep the clipboard open for a moment
    bool opened = false;
    for (int i = 0;(i < 5) && !opened;i++)
    {
        opened = ::OpenClipboard(g_hWnd) != 0;
        if (!opened) ::Sleep(10);
    }
    bool ok = false;
    if (opened)
    {
        ok = ::EmptyClipboard() && ::SetClipboardData(CF_DIB, hMem);
        ::CloseClipboard();
    }
    if (!ok) ::GlobalFree(hMem);   // otherwise the memory belongs to the clipboard
    return ok;
}

void saveScreenshot(ppu& thePPU)
{
    const bool copied = copyImageToClipboard(thePPU.getHiresFramebuffer(), thePPU.getPPUResolutionX() * 2, thePPU.getPPUResolutionY() * 2);

    bmp::Bitmap image(thePPU.getPPUResolutionX() * 2, thePPU.getPPUResolutionY() * 2);
    unsigned char* pfb = thePPU.getHiresFramebuffer();

    for (bmp::Pixel& pixel : image)
    {
        bmp::Pixel color{};
        color.r = *pfb; pfb++;
        color.g = *pfb; pfb++;
        color.b = *pfb; pfb++;
        pfb++;
        pixel = color;
    }

    // the library doesn't report a failed write: check first that the file can be written
    const std::filesystem::path fileName = std::filesystem::absolute("screenshotHires.bmp");
    if (!std::ofstream(fileName, std::ios::binary | std::ios::app))
    {
        setStatusMsg("Cannot save the image to " + fileName.u8string() + (copied ? " (copied to the clipboard)" : ""));
        return;
    }
    image.save(fileName.string());
    setStatusMsg("Image saved to " + fileName.u8string() + (copied ? " and copied to the clipboard" : " (cannot copy it to the clipboard)"));
}

// ROM file dialog: setup, opening at startup, loading the selected ROM
void handleRomLoading(cpu5a22& theCPU, mmu& ourMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys, unsigned long int& totCPUCycles, ImGui::FileBrowser& fileDialog, std::vector<std::string>& romLoadingLog, int& emustatus, bool& isInitialOpening)
{
    static bool fileDialogInited = false;
    if (!fileDialogInited)
    {
        // only once, otherwise the browser would be reset every frame
        fileDialogInited = true;
        fileDialog.SetTitle("Load SNES ROM");
        fileDialog.SetTypeFilters({ ".smc", ".sfc", ".zip", ".7z" });
        // save data folders of other emulators, eg. "Prince of Persia (E) [!].data.szsnes"
        fileDialog.SetHiddenDirExtensions({ ".szsnes" });
        fileDialog.SetPwd("D:\\romz\\nintendo\\snes\\");

        // double-clicking a .zip/.7z shows the ROMs inside it (all the files if there's no ROM)
        fileDialog.SetArchiveLister({ ".zip", ".7z" }, [](const std::filesystem::path& archive, std::vector<std::string>& entries)
        {
            std::vector<std::string> allEntries;
            std::string errorMsg;
            if (!listArchiveEntries(archive.string(), allEntries, errorMsg)) return false;

            entries.clear();
            for (auto& e : allEntries) if (isRomFileName(e)) entries.push_back(e);
            if (entries.empty()) entries = allEntries;
            return true;
        });
    }

    if (isInitialOpening)
    {
        fileDialog.Open();
        isInitialOpening = false;
    }

    // opaque background: the game behind it would make the file list hard to read. The browser is a modal popup,
    // drawn with the popup background color (the window one if it is opened as a normal window)
    ImVec4 opaqueBg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    opaqueBg.w = 1.0f;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, opaqueBg);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, opaqueBg);
    fileDialog.Display();
    ImGui::PopStyleColor(2);

    bool loadRequested = false;
    std::string romName, archiveEntry;
    if (fileDialog.HasSelected())
    {
        romName = fileDialog.GetSelected().string();
        archiveEntry = fileDialog.GetSelectedArchiveEntry();
        loadRequested = true;
    }
    else if (g_recentGameRequested >= 0)
    {
        // File > Recent games: a file that is not there anymore is taken off the list
        const int index = g_recentGameRequested;
        g_recentGameRequested = -1;
        if (index < (int)g_recentGames.size())
        {
            const recentGame game = g_recentGames[index];
            std::error_code ec;
            if (std::filesystem::exists(game.romName, ec))
            {
                romName = game.romName;
                archiveEntry = game.archiveEntry;
                loadRequested = true;
            }
            else
            {
                g_recentGames.erase(g_recentGames.begin() + index);
                ImGui::MarkIniSettingsDirty();
                setStatusMsg("File not found: " + game.romName);
            }
        }
    }
    else if (g_resetRequested)
    {
        // Reset: the same ROM is loaded again, with the whole machine powered on from scratch
        g_resetRequested = false;
        if (!g_lastRomName.empty())
        {
            romName = g_lastRomName;
            archiveEntry = g_lastArchiveEntry;
            loadRequested = true;
        }
    }

    if (loadRequested)
    {
        glbTheLogger.logMsg("Ok, trying to load rom:" + romName + (archiveEntry.empty() ? "" : " [" + archiveEntry + "]"));

        // the previous game's SRAM goes to its .srm file, then the whole machine is powered on again from scratch
        ourMMU.saveSram();
        thePPU.powerOn();
        theAPU.powerOn();
        theAPU.reset();
        mmu::ramPowerOnZeros = g_zeroRam;
        ourMMU.powerOn();
        theCPU.powerOn();
        theAudioSys.flush();
        g_frameRunner.reset();
        g_emuFrames = 0;
        totCPUCycles = 0;
        // the log of the earlier loads stays (the window has a Clear button): an empty line separates them
        if (!romLoadingLog.empty()) romLoadingLog.push_back("");
        g_romBaseName.clear();
        g_saveStateSlot = g_loadStateSlot = -1;

        bool isHiRom = false;
        int snesStandard = 0;
        romLoader theRomLoader;
        if (theRomLoader.loadRom(romName, ourMMU, romLoadingLog, isHiRom, snesStandard, archiveEntry)==0)
        {
            // Settings > Region can force the standard
            const int headerStandard = snesStandard;
            if (g_regionMode == REGION_NTSC) snesStandard = 0;
            else if (g_regionMode == REGION_PAL) snesStandard = 1;
            if (g_regionMode != REGION_AUTO) romLoadingLog.push_back(std::string("Region forced to ") + (snesStandard ? "PAL" : "NTSC") + " (Settings > Region)");
            ourMMU.setStandard(snesStandard);
            ourMMU.setHiRom(isHiRom);
            // PAL games run at 50 frames per second
            audioSystem::setVideoStandard(snesStandard);

            theCPU.reset();
            ourMMU.setCPU(theCPU);

            g_romBaseName = std::filesystem::path(romName).stem().string();
            g_lastRomName = romName;
            g_lastArchiveEntry = archiveEntry;
            addRecentGame(romName, archiveEntry);
            ImGui::MarkIniSettingsDirty();
            emustatus = 1;

            // window title: the file name of the ROM (of the archive entry, for a ROM inside an archive)
            if (g_hWnd)
            {
                const std::wstring fileName = std::filesystem::path(archiveEntry.empty() ? romName : archiveEntry).filename().wstring();
                ::SetWindowTextW(g_hWnd, (L"surFami - " + fileName).c_str());
            }
            g_paused = false;
            showStateSlots(-1);

            g_romInfo.fileName = std::filesystem::path(romName).filename().u8string() + (archiveEntry.empty() ? "" : " [" + archiveEntry + "]");
            g_romInfo.header = theRomLoader.getHeaderInfo();
            g_romInfo.isHiRom = isHiRom;
            g_romInfo.standard = snesStandard;
            g_romInfo.regionForced = (g_regionMode != REGION_AUTO) && (snesStandard != headerStandard);
            g_romInfo.coprocessor = theRomLoader.getCoprocessor();
            g_romInfo.coprocessorSupported = theRomLoader.isCoprocessorSupported();

            // games with a coprocessor surFami doesn't emulate (or whose firmware is missing) won't work: say why
            if (!theRomLoader.isCoprocessorSupported())
            {
                const std::string chip = theRomLoader.getCoprocessor();
                if (chip == "DSP-1")
                {
                    // the firmware is missing: the game can't run, say so before anything else
                    g_errorMessage = "This game uses the DSP-1 coprocessor, whose firmware is missing.\n\n"
                        "Put dsp1b.rom (8192 bytes) in the roms folder, then load the game again.";
                    g_paused = true;
                }
                else setStatusMsg("This game uses the " + chip + " coprocessor, not supported by surFami");
            }
        }
        else
        {
            // nothing to run: back to the TV static, and say why
            emustatus = -1;
            const std::string shownName = std::filesystem::path(archiveEntry.empty() ? romName : archiveEntry).filename().u8string();
            g_errorMessage = "Cannot load " + shownName + ":\n\n" + theRomLoader.getLastError();
        }

        fileDialog.ClearSelected();
    }
}

// texture from a png embedded as RCDATA (about banner, controller picture): WIC decodes it and scales it to targetWidth
bool loadResourceTexture(int resourceId, GLuint& texture, int targetWidth, int& outWidth, int& outHeight)
{
    HRSRC hRes = FindResource(GetModuleHandle(nullptr), MAKEINTRESOURCE(resourceId), RT_RCDATA);
    if (!hRes) return false;
    HGLOBAL hData = LoadResource(GetModuleHandle(nullptr), hRes);
    if (!hData) return false;
    BYTE* pngData = (BYTE*)LockResource(hData);
    DWORD pngSize = SizeofResource(GetModuleHandle(nullptr), hRes);

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;

    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
        && SUCCEEDED(factory->CreateStream(&stream))
        && SUCCEEDED(stream->InitializeFromMemory(pngData, pngSize))
        && SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder))
        && SUCCEEDED(decoder->GetFrame(0, &frame)))
    {
        UINT w = 0, h = 0;
        frame->GetSize(&w, &h);
        outWidth = targetWidth;
        outHeight = (int)((h * (UINT)targetWidth) / w);

        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler))
            && SUCCEEDED(scaler->Initialize(frame, outWidth, outHeight, WICBitmapInterpolationModeFant))
            && SUCCEEDED(factory->CreateFormatConverter(&converter))
            && SUCCEEDED(converter->Initialize(scaler, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        {
            std::vector<unsigned char> pixels(outWidth * outHeight * 4);
            if (SUCCEEDED(converter->CopyPixels(nullptr, outWidth * 4, (UINT)pixels.size(), pixels.data())))
            {
                glGenTextures(1, &texture);
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
#if defined(GL_UNPACK_ROW_LENGTH) && !defined(__EMSCRIPTEN__)
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, outWidth, outHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                ok = true;
            }
        }
    }

    if (converter) converter->Release();
    if (scaler) scaler->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(hrCom)) CoUninitialize();

    return ok;
}

// keys used by surFami itself: they can't be assigned to the joypad
static const char* reservedKeyUse(ImGuiKey k)
{
    switch (k)
    {
        case ImGuiKey_P: return "pause";
        case ImGuiKey_F6: return "frame step";
        case ImGuiKey_F1: case ImGuiKey_F2: case ImGuiKey_F3: case ImGuiKey_F4: return "save states";
        case ImGuiKey_F9: return "fps counter";
        case ImGuiKey_F11: return "fullscreen";
        case ImGuiKey_Escape: return "exit fullscreen";
        case ImGuiKey_Backslash: return "no throttle";
        case ImGuiKey_1: case ImGuiKey_2: case ImGuiKey_3: case ImGuiKey_4: return "BG layers on/off";
        default: return nullptr;
    }
}

static bool g_showControllerWindow = false;
static bool g_showRomTestsEditor = false;
static bool g_showRomInfoWindow = false;


static const char* countryName(unsigned char code)
{
    static const char* names[] = { "Japan", "USA/Canada", "Europe", "Scandinavia", "Finland", "Denmark", "France", "Holland",
        "Spain", "Germany", "Italy", "China/Hong Kong", "Indonesia", "South Korea", "Common", "Canada", "Brazil", "Australia" };
    return (code < sizeof(names) / sizeof(names[0])) ? names[code] : "unknown";
}

// File > ROM info window
static void displayRomInfoWindow()
{
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (!ImGui::Begin("ROM info", &g_showRomInfoWindow, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }
    if (g_romBaseName.empty())
    {
        ImGui::TextUnformatted("No ROM loaded.");
        ImGui::End();
        return;
    }

    const romHeaderInfo& h = g_romInfo.header;
    auto row = [](const char* name, const std::string& value)
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", name);
        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(value.c_str());
    };
    auto hex = [](unsigned int v, int digits)
    {
        char buf[16];
        snprintf(buf, sizeof(buf), "$%0*X", digits, v);
        return std::string(buf);
    };
    auto kb = [](size_t bytes)
    {
        return (bytes >= 1024 * 1024) && ((bytes % (1024 * 1024)) == 0) ? std::to_string(bytes / (1024 * 1024)) + " MB" : std::to_string(bytes / 1024) + " KB";
    };

    if (ImGui::BeginTable("rominfo", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
    {
        row("File", g_romInfo.fileName);
        if (h.valid)
        {
            row("Title", h.title);
            row("Mapping", std::string(g_romInfo.isHiRom ? "HiROM" : "LoROM") + ((h.mapMode & 0x10) ? ", FastROM" : ", SlowROM") + " (map mode " + hex(h.mapMode, 2) + ")");
            row("Header at", hex(h.headerAddress, 4));
            row("Region", std::string(countryName(h.country)) + " (" + hex(h.country, 2) + "), " + (g_romInfo.standard ? "PAL 50Hz" : "NTSC 60Hz") + (g_romInfo.regionForced ? " (forced in Settings)" : ""));
            row("Version", "1." + std::to_string(h.version));
            row("Developer", hex(h.developer, 2));
            row("ROM size", kb(h.romBytes) + ((h.romSizeCode < 16) ? " (header: " + kb((size_t)1024 << h.romSizeCode) + ")" : ""));
            row("SRAM size", (h.sramSizeCode == 0) ? std::string("none") : ((h.sramSizeCode < 16) ? kb((size_t)1024 << h.sramSizeCode) : hex(h.sramSizeCode, 2)));
            row("Chipset", hex(h.chipset, 2));
            row("Coprocessor", g_romInfo.coprocessor.empty() ? std::string("none") : g_romInfo.coprocessor + (g_romInfo.coprocessorSupported ? "" : " (not supported)"));

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("Checksum");
            ImGui::TableSetColumnIndex(1);
            const bool complementOk = ((h.checksum ^ h.complement) == 0xffff);
            const bool checksumOk = (h.checksum == h.computedChecksum);
            ImGui::Text("%s (complement %s)", hex(h.checksum, 4).c_str(), hex(h.complement, 4).c_str());
            ImGui::SameLine();
            if (checksumOk && complementOk) ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "OK");
            else ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f), "computed %s: the ROM may be a bad dump or modified", hex(h.computedChecksum, 4).c_str());
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

// Help > Keyboard shortcuts: the emulator's hotkeys
static bool g_showHotkeysWindow = false;
static void displayHotkeysWindow()
{
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (!ImGui::Begin("Keyboard shortcuts", &g_showHotkeysWindow, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }

    auto table = [](const char* id, const char* const (*rows)[2], int count)
    {
        if (ImGui::BeginTable(id, 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, 150.0f);
            ImGui::TableSetupColumn("action", ImGuiTableColumnFlags_WidthFixed, 300.0f);
            for (int i = 0;i < count;i++)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", rows[i][0]);
                ImGui::TableNextColumn(); ImGui::TextUnformatted(rows[i][1]);
            }
            ImGui::EndTable();
        }
    };

    static const char* const emulator[][2] = {
        { "P", "Pause / resume" },
        { "F6", "Frame step: pause, then one frame per press" },
        { "\\ (hold)", "Run at full speed (no throttle)" },
        { "F1 - F4", "Load state from slot 1-4" },
        { "Shift + F1 - F4", "Save state to slot 1-4" },
        { "F9", "Show/hide the fps counter in fullscreen" },
        { "F11", "Fullscreen on/off" },
        { "Esc", "Exit fullscreen" },
    };
    static const char* const debug[][2] = {
        { "1 - 4", "BG layer 1-4 on/off (game window focused)" },
        { "S", "Step one CPU instruction" },
    };

    ImGui::SeparatorText("Emulator");
    table("emu", emulator, IM_ARRAYSIZE(emulator));
    ImGui::SeparatorText("Debug");
    table("dbg", debug, IM_ARRAYSIZE(debug));

    ImGui::End();
}
static romTestsEditor g_romTestsEditor;

// Settings > Controller: the SNES joypad picture with the key of every button. Clicking a button waits for a key
// (Esc cancels); a key already used by another button is swapped with it
void displayControllerWindow()
{
    static GLuint texture = 0;
    static int texWidth = 0, texHeight = 0;
    static bool loaded = false, triedLoading = false;
    static int capturing = -1;      // button waiting for its key
    static std::string message;

    const float imgWidth = 660.0f;  // controller.png is 990x540
    const float scale = imgWidth / 990.0f;
    if (!triedLoading)
    {
        loaded = loadResourceTexture(IDR_CONTROLLER, texture, (int)imgWidth, texWidth, texHeight);
        triedLoading = true;
    }

    if (!ImGui::Begin("Controller", &g_showControllerWindow, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::End();
        return;
    }

    // key capture
    if (capturing >= 0)
    {
        for (int k = ImGuiKey_Tab;k <= ImGuiKey_KeypadEqual;k++)
        {
            const ImGuiKey key = (ImGuiKey)k;
            if (!ImGui::IsKeyPressed(key, false)) continue;

            if (key == ImGuiKey_Escape)
            {
                message = "";
            }
            else if (const char* use = reservedKeyUse(key))
            {
                message = std::string(ImGui::GetKeyName(key)) + " is used by surFami (" + use + ")";
                break; // still waiting
            }
            else
            {
                // the button that had this key gets the old one of the button being set
                for (auto& other : g_buttons) if (other.key == key) other.key = g_buttons[capturing].key;
                g_buttons[capturing].key = key;
                message = std::string(g_buttons[capturing].name) + " = " + ImGui::GetKeyName(key);
                ImGui::MarkIniSettingsDirty();
            }
            capturing = -1;
            break;
        }
    }

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    if (loaded) ImGui::Image((void*)(intptr_t)texture, ImVec2((float)texWidth, (float)texHeight));
    else ImGui::Dummy(ImVec2(imgWidth, 540.0f * scale));
    const ImVec2 afterImage = ImGui::GetCursorScreenPos();

    // a label with the key on every button, clickable
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    for (int b = 0;b < BTN_COUNT;b++)
    {
        std::string keyName = ImGui::GetKeyName(g_buttons[b].key);
        const size_t arrow = keyName.find("Arrow");
        if (arrow != std::string::npos) keyName.erase(arrow); // "UpArrow" -> "Up"
        const std::string label = (capturing == b) ? "press a key" : keyName;

        const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
        const ImVec2 center(origin.x + g_buttons[b].imgX * scale, origin.y + g_buttons[b].imgY * scale);
        const ImVec2 boxMin(center.x - textSize.x * 0.5f - 5.0f, center.y - textSize.y * 0.5f - 3.0f);
        const ImVec2 boxMax(center.x + textSize.x * 0.5f + 5.0f, center.y + textSize.y * 0.5f + 3.0f);

        ImGui::SetCursorScreenPos(boxMin);
        ImGui::PushID(b);
        if (ImGui::InvisibleButton("##key", ImVec2(boxMax.x - boxMin.x, boxMax.y - boxMin.y)))
        {
            capturing = b;
            message = "";
        }
        const bool hovered = ImGui::IsItemHovered();
        if (hovered && (capturing != b)) ImGui::SetTooltip("%s button: click, then press the key", g_buttons[b].name);
        ImGui::PopID();

        ImU32 boxColor = IM_COL32(25, 30, 45, 235), textColor = IM_COL32(255, 255, 255, 255);
        if (capturing == b) { boxColor = IM_COL32(255, 205, 0, 255); textColor = IM_COL32(0, 0, 0, 255); }
        else if (hovered) boxColor = IM_COL32(40, 110, 200, 255);
        drawList->AddRectFilled(boxMin, boxMax, boxColor, 4.0f);
        drawList->AddText(ImVec2(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f), textColor, label.c_str());
    }

    ImGui::SetCursorScreenPos(afterImage);
    ImGui::TextDisabled("Click a button on the controller, then press the key to assign (Esc cancels).");
    if (!message.empty()) ImGui::Text("%s", message.c_str());
    if (ImGui::Button("Reset to defaults"))
    {
        for (auto& b : g_buttons) b.key = b.defaultKey;
        capturing = -1;
        message = "default keys restored";
        ImGui::MarkIniSettingsDirty();
    }

    ImGui::End();

    // closing the window cancels a pending capture
    if (!g_showControllerWindow) capturing = -1;
}

void displayMainMenuBar(ppu& thePPU, debugger5a22& theDebugger5a22, debuggerSPC700& theDebuggerSPC, ImGui::FileBrowser& fileDialog, bool& isMusicOn)
{
    static GLuint bannerTexture = 0;
    static int bannerWidth = 0, bannerHeight = 0;
    static bool bannerLoaded = false;

    bool openAbout = false;
    bool openResetConfirm = false;

    if (ImGui::BeginMainMenuBar())
    {
        if (ImGui::BeginMenu("File"))
        {
            if (ImGui::MenuItem("Load rom!")) fileDialog.Open();
            if (ImGui::BeginMenu("Recent games", !g_recentGames.empty()))
            {
                for (int i = 0;i < (int)g_recentGames.size();i++)
                {
                    // the file name (of the entry, for a ROM inside an archive); the full path in the tooltip
                    const recentGame& g = g_recentGames[i];
                    const std::string label = std::to_string(i + 1) + "  " +
                        std::filesystem::path(g.archiveEntry.empty() ? g.romName : g.archiveEntry).filename().u8string() + "##recent" + std::to_string(i);
                    if (ImGui::MenuItem(label.c_str())) g_recentGameRequested = i;
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", (g.romName + (g.archiveEntry.empty() ? "" : " [" + g.archiveEntry + "]")).c_str());
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Clear list"))
                {
                    g_recentGames.clear();
                    ImGui::MarkIniSettingsDirty();
                }
                ImGui::EndMenu();
            }
            const bool romLoaded = !g_romBaseName.empty();
            // the reset powers the machine on again: what wasn't saved is lost, so it is confirmed first
            if (ImGui::MenuItem("Reset", nullptr, false, romLoaded)) openResetConfirm = true;
            ImGui::Separator();
            if (ImGui::BeginMenu("Save state", romLoaded))
            {
                for (int slot = 1;slot <= g_numStateSlots;slot++)
                {
                    std::string shortcut = "Shift+F" + std::to_string(slot);
                    if (ImGui::MenuItem(("Slot " + std::to_string(slot)).c_str(), shortcut.c_str())) g_saveStateSlot = slot;
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Load state", romLoaded))
            {
                for (int slot = 1;slot <= g_numStateSlots;slot++)
                {
                    std::string shortcut = "F" + std::to_string(slot);
                    if (ImGui::MenuItem(("Slot " + std::to_string(slot)).c_str(), shortcut.c_str())) g_loadStateSlot = slot;
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("ROM info...", nullptr, false, romLoaded)) g_showRomInfoWindow = true;
            if (ImGui::MenuItem("Save Image")) saveScreenshot(thePPU);
            ImGui::Separator();
            if (ImGui::MenuItem("Exit")) ::PostMessage(g_hWnd, WM_CLOSE, 0, 0);
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Settings"))
        {
            ImGui::MenuItem("Music", nullptr, &isMusicOn);

            bool vsync = g_vsync;
            if (ImGui::MenuItem("VSync", nullptr, &vsync)) setVSync(vsync);

            ImGui::MenuItem("No throttle", "hold \\", &g_noThrottleChecked);
            ImGui::MenuItem("Pause", "P", &g_paused, !g_romBaseName.empty());
            if (ImGui::MenuItem("Frame step", "F6", false, !g_romBaseName.empty()))
            {
                if (g_paused && g_frameStepMode) g_frameStepRequests++;
                g_paused = true;
                g_frameStepMode = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Controller...")) g_showControllerWindow = true;

            ImGui::Separator();
            if (ImGui::BeginMenu("Aspect ratio"))
            {
                const char* names[] = { "Square pixels", "TV (8:7 NTSC, 1.39 PAL)", "4:3" };
                for (int m = ASPECT_SQUARE;m <= ASPECT_4_3;m++)
                {
                    if (ImGui::MenuItem(names[m], nullptr, g_aspectMode == m))
                    {
                        g_aspectMode = m;
                        ImGui::MarkIniSettingsDirty();
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Region"))
            {
                const char* names[] = { "Auto (from the ROM header)", "NTSC (60 Hz)", "PAL (50 Hz)" };
                for (int m = REGION_AUTO;m <= REGION_PAL;m++)
                {
                    if (ImGui::MenuItem(names[m], nullptr, g_regionMode == m) && (g_regionMode != m))
                    {
                        g_regionMode = m;
                        ImGui::MarkIniSettingsDirty();
                        // the machine can't change standard while it runs
                        if (!g_romBaseName.empty()) setStatusMsg("Region: applied at the next reset or ROM load");
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Power-on RAM"))
            {
                const char* names[] = { "Random (as on the hardware)", "Zeros" };
                for (int m = 0;m < 2;m++)
                {
                    if (ImGui::MenuItem(names[m], nullptr, g_zeroRam == (m == 1)) && (g_zeroRam != (m == 1)))
                    {
                        g_zeroRam = (m == 1);
                        ImGui::MarkIniSettingsDirty();
                        if (!g_romBaseName.empty()) setStatusMsg("Power-on RAM: applied at the next reset or ROM load");
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Fullscreen", "F11")) setFullscreen(true);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("F11 toggles fullscreen, Esc exits\nF9 shows/hides the fps counter");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Window"))
        {
            for (auto& w : g_windows)
            {
                ImGui::MenuItem(w.menuName, nullptr, &w.visible);
            }
            ImGui::EndMenu();
        }

        // development tools
        if (ImGui::BeginMenu("Debug"))
        {
            if (ImGui::MenuItem("Start 65816 test", nullptr, false, false)) runCpuTests(theDebugger5a22);
            if (ImGui::MenuItem("Start SPC700 test", nullptr, false, false)) runSpcTests(theDebuggerSPC);
            ImGui::Separator();
            if (ImGui::MenuItem("Edit ROM tests...")) g_showRomTestsEditor = true;
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Help"))
        {
            if (ImGui::MenuItem("Keyboard shortcuts...")) g_showHotkeysWindow = true;
            ImGui::Separator();
            if (ImGui::MenuItem("About surFami...")) openAbout = true;
            ImGui::EndMenu();
        }

        ImGui::EndMainMenuBar();
    }

    if (openResetConfirm) ImGui::OpenPopup("Reset");
    centerNextWindow();
    if (ImGui::BeginPopupModal("Reset", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("Reset the emulated SNES? Progress not saved will be lost.");
        ImGui::Separator();
        centerButtonRow(2, 120);
        if (ImGui::Button("Yes", ImVec2(120, 0)))
        {
            g_resetRequested = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        // "No" is the default: Enter or Escape don't reset by mistake
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("No", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (!g_errorMessage.empty() && !ImGui::IsPopupOpen("Error")) ImGui::OpenPopup("Error");
    ImGui::SetNextWindowBgAlpha(1.0f);
    centerNextWindow();
    if (ImGui::BeginPopupModal("Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextUnformatted(g_errorMessage.c_str());
        ImGui::Spacing();
        centerButtonRow(1, 120);
        if (ImGui::Button("OK", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            g_errorMessage.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::EndPopup();
    }

    if (openAbout)
    {
        // the banner texture is created the first time the about box is opened
        if (!bannerLoaded) bannerLoaded = loadResourceTexture(IDR_BANNER, bannerTexture, 480, bannerWidth, bannerHeight);
        ImGui::OpenPopup("About surFami");
    }
    centerNextWindow();
    if (ImGui::BeginPopupModal("About surFami", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        if (bannerLoaded) ImGui::Image((void*)(intptr_t)bannerTexture, ImVec2((float)bannerWidth, (float)bannerHeight));
        ImGui::Text("surFami - SNES emulator - v%s - friol 2k23+", g_surfamiVersion);
        ImGui::Separator();
        ImGui::Text("Dear ImGui %s", IMGUI_VERSION);
        centerButtonRow(1, 120);
        if (ImGui::Button("Ok", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void displayStatusBar()
{
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar;

    // opaque background, so the windows below don't show through
    ImVec4 barColor = ImGui::GetStyle().Colors[ImGuiCol_MenuBarBg];
    barColor.w = 1.0f;
    ImGui::PushStyleColor(ImGuiCol_MenuBarBg, barColor);

    if (ImGui::BeginViewportSideBar("##StatusBar", ImGui::GetMainViewport(), ImGuiDir_Down, ImGui::GetFrameHeight(), flags))
    {
        // keep the status bar above the other windows (but below popups like the file dialog)
        if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
        {
            ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        }

        if (ImGui::BeginMenuBar())
        {
            if (isStatusMsgVisible())
            {
                ImGui::Text("%s", g_statusMsg.c_str());
            }
            else if (g_paused && g_frameStepMode)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.0f, 1.0f), "Frame step (F6 next frame, P to resume)");
            }
            else if (g_paused)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.0f, 1.0f), "Paused (P to resume)");
            }
            else
            {
                ImGui::Text("surFami emu: Super Nintendo lives");
            }

            // fps right-aligned
            char fpsText[64];
            sprintf_s(fpsText, "frame %llu   %.1f fps", g_emuFrames, ImGui::GetIO().Framerate);
            const float textWidth = ImGui::CalcTextSize(fpsText).x;
            ImGui::SameLine(ImGui::GetWindowWidth() - textWidth - ImGui::GetStyle().WindowPadding.x * 2.0f);
            ImGui::Text("%s", fpsText);

            ImGui::EndMenuBar();
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
}

void setStatusMsg(const std::string& msg)
{
    g_statusMsg = msg;
    g_statusMsgTime = std::chrono::steady_clock::now();
    glbTheLogger.logMsg(msg);
}

// save/load requested states; called between emulated frames, never in the middle of one
void handleStateRequests(cpu5a22& theCPU, mmu& theMMU, ppu& thePPU, apu& theAPU, audioSystem& theAudioSys, unsigned long int& totCPUCycles)
{
    if (g_romBaseName.empty())
    {
        g_saveStateSlot = g_loadStateSlot = -1;
        return;
    }

    if (g_saveStateSlot != -1)
    {
        std::string fileName = "states\\" + g_romBaseName + ".ss" + std::to_string(g_saveStateSlot);
        std::string errorMsg;
        if (saveStateToFile(fileName, theCPU, theMMU, thePPU, theAPU, totCPUCycles, errorMsg)) { setStatusMsg("State saved to slot " + std::to_string(g_saveStateSlot)); showStateSlots(g_saveStateSlot); }
        else setStatusMsg("Save state failed: " + errorMsg);
        g_saveStateSlot = -1;
    }

    if (g_loadStateSlot != -1)
    {
        std::string fileName = "states\\" + g_romBaseName + ".ss" + std::to_string(g_loadStateSlot);
        std::string errorMsg;
        if (loadStateFromFile(fileName, theCPU, theMMU, thePPU, theAPU, totCPUCycles, errorMsg))
        {
            theAudioSys.flush();
            g_emuFrames = 0; // the frame counter restarts from the loaded state
            g_frameRunner.stateLoaded();
            setStatusMsg("State loaded from slot " + std::to_string(g_loadStateSlot));
            showStateSlots(g_loadStateSlot);
        }
        else setStatusMsg("Load state failed: " + errorMsg);
        g_loadStateSlot = -1;
    }
}

//
// main!
//

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,PSTR lpCmdLine, int nCmdShow)
{
    // stupid visual studio warnings
    hInstance = hInstance;
    hPrevInstance = hPrevInstance;
    lpCmdLine = lpCmdLine;
    nCmdShow = nCmdShow;

    glbTheLogger.logMsg("surFami starting...");

    // Create application window
    WNDCLASSEXW wc = { sizeof(wc), CS_OWNDC, WndProc, 0L, 0L, GetModuleHandle(nullptr), nullptr, nullptr, nullptr, nullptr, L"surFami", nullptr };
    ::RegisterClassExW(&wc);
    // center the window in the work area of the primary monitor (taskbar excluded), shrinking it if the screen is smaller
    RECT workArea = { 0, 0, 1920, 1080 };
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int windowWidth = (std::min)(1520, (int)(workArea.right - workArea.left));
    const int windowHeight = (std::min)(800, (int)(workArea.bottom - workArea.top));
    const int windowX = workArea.left + ((workArea.right - workArea.left) - windowWidth) / 2;
    const int windowY = workArea.top + ((workArea.bottom - workArea.top) - windowHeight) / 2;
    HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"surFami", WS_OVERLAPPEDWINDOW, windowX, windowY, windowWidth, windowHeight, nullptr, nullptr, wc.hInstance, nullptr);
    g_hWnd = hwnd;

    // Initialize OpenGL
    if (!CreateDeviceWGL(hwnd, &g_MainWindow))
    {
        CleanupDeviceWGL(hwnd, &g_MainWindow);
        ::DestroyWindow(hwnd);
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    wglMakeCurrent(g_MainWindow.hDC, g_hRC);

    HICON hIcon = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_ICON1));
    SendMessage(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIcon);
    SendMessage(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIcon);

    // Setup Dear ImGui context
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    registerWindowsSettingsHandler();
    ImGuiIO& io = ImGui::GetIO(); (void)io;

    // imgui.ini is loaded now (instead of at the first NewFrame) to show the window directly with the saved size and position
    if (io.IniFilename) ImGui::LoadIniSettingsFromDisk(io.IniFilename);

    // Show the window
    showMainWindow(hwnd);
    ::UpdateWindow(hwnd);

    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    //ImGui::StyleColorsDark();
    ImGui::StyleColorsClassic();
    ImGui_ImplWin32_InitForOpenGL(hwnd);
    ImGui_ImplOpenGL3_Init();

    g_wglSwapIntervalEXT = (PFNWGLSWAPINTERVALEXTPROC)wglGetProcAddress("wglSwapIntervalEXT");
    setVSync(g_vsync);

    //

    ppu thePPU;
    apu theAPU;
    if (!theAPU.isBootRomLoaded())
    {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();

        CleanupDeviceWGL(hwnd, &g_MainWindow);
        wglDeleteContext(g_hRC);
        ::DestroyWindow(hwnd);
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);

        return 1;
    }
    theAPU.reset();

    mmu theMMU(thePPU,theAPU);
    std::vector<std::string> romLoadingLog;

    //

    debugger5a22 theDebugger5a22;
    debuggerSPC700 theDebuggerSPC700;
    cpu5a22 theCPU(&theMMU,false);

    audioSystem theAudioSys;
    if (!theAudioSys.audioSystemInited)
    {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();

        CleanupDeviceWGL(hwnd, &g_MainWindow);
        wglDeleteContext(g_hRC);
        ::DestroyWindow(hwnd);
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);

        return 1;
    }

    //

    GLuint vramRenderTexture;
    prepareVRAMViewerTexture(vramRenderTexture,thePPU.getVRAMViewerXsize(), thePPU.getVRAMViewerYsize(), thePPU.getVRAMViewerBitmap());
    //GLuint screenRenderTexture;
    //prepareVRAMViewerTexture(screenRenderTexture, thePPU.getPPUResolutionX(), thePPU.getPPUResolutionY(), thePPU.getPPUFramebuffer());
    GLuint screenRenderTextureHires;
    // texture big enough for the overscan frames (239 lines); the 224 lines frames use its top part
    prepareVRAMViewerTexture(screenRenderTextureHires, thePPU.getPPUResolutionX()*2, thePPU.getPPUMaxResolutionY()*2, thePPU.getHiresFramebuffer());

    // 
    // main emu cycle
    //

    bool done = false;
    bool isMusicOn = true;
    bool isDebugWindowFocused = false;
    bool isTVWindowFocused = false;
    char jumpToAppoBuf[256];
    jumpToAppoBuf[0] = '\0';
    int baseMemoryAddress = 0x800;
    unsigned long int totCPUCycles = 0;
    int emustatus = -1; // 0 debugging, 1 running, -1 no rom loaded
    ImGui::FileBrowser fileDialog;
    bool isInitialOpening = true;

    std::chrono::system_clock::time_point t0 = std::chrono::system_clock::now();
    std::chrono::system_clock::time_point t1 = std::chrono::system_clock::now();

    while (!done)
    {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE))
        {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT)
            {
                done = true;
            }
        }

        if (done)
        {
            break;
        }

        if (ImGui::IsKeyPressed(ImGuiKey_S))
        {
            if (isDebugWindowFocused)
            {
                int cycs= theCPU.stepOne();
                if (cycs != -1)
                {
                    totCPUCycles += cycs;
                    thePPU.step(cycs, theMMU, theCPU);
                }
            }
        }

        // SNES joypad: the keys configured in Settings > Controller, only while the TV window has the focus
        // (a button held when the focus goes elsewhere is released)
        for (int b = 0;b < BTN_COUNT;b++)
        {
            setSnesButton(theMMU, b, isTVWindowFocused && ImGui::IsKeyDown(g_buttons[b].key));
        }

        if (isTVWindowFocused)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_1)) thePPU.toggleBgActive(0);
            if (ImGui::IsKeyPressed(ImGuiKey_2)) thePPU.toggleBgActive(1);
            if (ImGui::IsKeyPressed(ImGuiKey_3)) thePPU.toggleBgActive(2);
            if (ImGui::IsKeyPressed(ImGuiKey_4)) thePPU.toggleBgActive(3);
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // F11 toggles fullscreen
        if (ImGui::IsKeyPressed(ImGuiKey_F11, false))
        {
            setFullscreen(!g_isFullscreen);
        }

        // F9 toggles the fullscreen fps counter
        if (ImGui::IsKeyPressed(ImGuiKey_F9, false))
        {
            g_showFullscreenFps = !g_showFullscreenFps;
        }

        // P pauses/resumes the emulation (ignored while typing in a text field)
        if (ImGui::IsKeyPressed(ImGuiKey_P, false) && !ImGui::GetIO().WantTextInput && !g_romBaseName.empty())
        {
            g_paused = !g_paused;
        }

        // F6: the first press pauses in frame step mode, each further press emulates one frame (held: repeats).
        // P (or Settings > Pause) resumes the normal run
        if (ImGui::IsKeyPressed(ImGuiKey_F6, true) && !ImGui::GetIO().WantTextInput && !g_romBaseName.empty())
        {
            if (!g_paused) g_paused = true;
            else if (g_frameStepMode) g_frameStepRequests++;
            g_frameStepMode = true;
        }
        if (!g_paused)
        {
            g_frameStepMode = false;
            g_frameStepRequests = 0;
        }

        // F1-F4 load a state, Shift+F1-F4 save it
        for (int slot = 1;slot <= g_numStateSlots;slot++)
        {
            if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_F1 + slot - 1), false))
            {
                if (ImGui::GetIO().KeyShift) g_saveStateSlot = slot;
                else g_loadStateSlot = slot;
            }
        }

        // no throttling while "\" (top left key on italian keyboards) is held, or while the checkbox is set;
        // the key is ignored while typing in a text field
        const bool noThrottleKeyHeld = ImGui::IsKeyDown(ImGuiKey_Backslash) && !ImGui::GetIO().WantTextInput;

        bool rush = false;
        int rushToAddress = 0;

        bool rushSPC = false;
        unsigned short int rushToSPCAddress = 0;

        if (!g_isFullscreen)
        {
            displayMainMenuBar(thePPU, theDebugger5a22, theDebuggerSPC700, fileDialog, isMusicOn);
            displayStatusBar();
            handleRomLoading(theCPU, theMMU, thePPU, theAPU, theAudioSys, totCPUCycles, fileDialog, romLoadingLog, emustatus, isInitialOpening);
            if (g_windows[WND_ROM_LOG].visible) displayRomLoadingLogWindow(romLoadingLog);
            if (g_windows[WND_CPU_DEBUGGER].visible) displayDebugWindow(theCPU, theDebugger5a22, theMMU, isDebugWindowFocused, rush, rushToAddress, jumpToAppoBuf, totCPUCycles, emustatus, thePPU);
            else isDebugWindowFocused = false;
            if (g_windows[WND_SPC_DEBUGGER].visible) displaySPCDebugWindow(thePPU, theMMU, theCPU, theAPU, theDebuggerSPC700, rushSPC, rushToSPCAddress, emustatus, theAudioSys);
            if (g_windows[WND_REGISTERS].visible) displayRegistersWindow(theCPU, thePPU, totCPUCycles);
            if (g_windows[WND_SPC_REGISTERS].visible) displaySPCRegistersWindow(theAPU);
            if (g_windows[WND_PALETTE].visible) displayPaletteWindow(thePPU);
            if (g_windows[WND_LOG].visible) displayLogWindow();
            if (g_showControllerWindow) displayControllerWindow();
            if (g_showRomInfoWindow) displayRomInfoWindow();
            if (g_showHotkeysWindow) displayHotkeysWindow();
            g_romTestsEditor.draw(g_showRomTestsEditor);
            //displayVRAMViewerWindow(vramRenderTexture, thePPU.getVRAMViewerXsize(), thePPU.getVRAMViewerYsize(), thePPU.getVRAMViewerBitmap(),thePPU);
        }
        if (emustatus == -1)
        {
            // no ROM loaded yet: TV static
            renderTvNoise(thePPU.getHiresFramebuffer(), thePPU.getPPUResolutionX() * 2, thePPU.getPPUResolutionY() * 2);
        }
        displaySNESScreenWindow(screenRenderTextureHires,thePPU.getPPUResolutionX(), thePPU.getPPUResolutionY(), isTVWindowFocused,thePPU);
        if (!g_isFullscreen && g_windows[WND_MEMORY].visible) displayMemoryWindow(theMMU,thePPU,baseMemoryAddress);
        checkWindowsVisibilityChanged();

        theAudioSys.setAudioOutput(isMusicOn);


        const bool noThrottle = g_noThrottleChecked || noThrottleKeyHeld;
        if (noThrottle != g_noThrottle)
        {
            setNoThrottle(noThrottle, theAudioSys);
        }

        // How many frames to emulate in this loop.
        // Without vsync: one, the loop is paced on the audio queue after SwapBuffers.
        // With vsync the display refresh paces the loop:
        // - ~60Hz monitors: exactly one frame per refresh (more only if refreshes were really missed). The small drift between
        //   the monitor and sound card clocks is absorbed by the audio queue, corrected only when it leaves a wide band.
        //   Reacting to its instantaneous level (which jitters, BASS drains it in chunks) would alternate 0 and 2 frames per refresh
        // - other refresh rates: the frames due for the real time elapsed (60 per second), i.e. a regular cadence
        // The APU/DSP ratio stays fixed in both cases, so the music tempo is steady.
        static double emuFrameCredit = 0.5;
        static double avgRefreshPeriod = 1.0 / 60.0;
        static auto lastLoopTime = std::chrono::steady_clock::now();
        const auto loopTime = std::chrono::steady_clock::now();
        const double elapsedSecs = (std::min)(std::chrono::duration<double>(loopTime - lastLoopTime).count(), 0.1);
        lastLoopTime = loopTime;

        int framesToRun = 1;
        if (g_noThrottle)
        {
            // as many frames as fit in ~16ms, so that the UI stays responsive (the loop below stops on time)
            framesToRun = 60;
        }
        else if (g_vsync && (emustatus == 1) && !g_paused)
        {
            const double samplesPerFrame = theAudioSys.sampleRate / audioSystem::framesPerSecond;
            const double queuedFrames = theAudioSys.getQueuedFrames() / samplesPerFrame;

            // refresh period estimate; missed refreshes (long loops) are kept out of it
            if (elapsedSecs < avgRefreshPeriod * 1.5) avgRefreshPeriod += (elapsedSecs - avgRefreshPeriod) * 0.05;
            const double refreshesPerEmuFrame = avgRefreshPeriod * audioSystem::framesPerSecond;

            if (fabs(refreshesPerEmuFrame - 1.0) < 0.05)
            {
                framesToRun = (int)(elapsedSecs / avgRefreshPeriod + 0.5);
                if (framesToRun < 1) framesToRun = 1;
                if (queuedFrames < 1.0) framesToRun++;
                else if (queuedFrames > 5.5) framesToRun--;
                emuFrameCredit = 0.5;
            }
            else
            {
                emuFrameCredit += elapsedSecs * audioSystem::framesPerSecond + 0.002 * (3.0 - queuedFrames);
                if (queuedFrames < 1.0) emuFrameCredit += 1.0; // (almost) underrun, e.g. at startup: refill quickly
                framesToRun = (int)emuFrameCredit;
                emuFrameCredit -= framesToRun;
                emuFrameCredit = (std::max)(-1.0, (std::min)(2.0, emuFrameCredit));
            }
            framesToRun = (std::max)(0, (std::min)(3, framesToRun));
        }

        for (int framesRun = 0;(emustatus == 1) && !g_paused && (framesRun < framesToRun);framesRun++)
        {
            if (g_noThrottle && (framesRun > 0) && (std::chrono::steady_clock::now() - loopTime > std::chrono::milliseconds(16))) break;

            // one video frame, CPU, PPU and APU on the master clock (see frameRunner)
            if (!g_frameRunner.runFrame(theCPU, theMMU, thePPU, theAPU, theAudioSys, totCPUCycles))
            {
                emustatus = 0;
            }
            else g_emuFrames++;
        }

        // frame step: one frame per F6 press, at most one per loop (so each stepped frame is shown)
        if ((emustatus == 1) && g_paused && g_frameStepMode && (g_frameStepRequests > 0))
        {
            g_frameStepRequests = 0;
            if (!g_frameRunner.runFrame(theCPU, theMMU, thePPU, theAPU, theAudioSys, totCPUCycles)) emustatus = 0;
            else g_emuFrames++;
        }

        if (emustatus != -1) handleStateRequests(theCPU, theMMU, thePPU, theAPU, theAudioSys, totCPUCycles);

        // rush there if needed
        while (rush)
        {
            int curPC = (theCPU.getPB()<<16) | theCPU.getPC();
            if ((curPC&0xffff) == rushToAddress)
            {
                rush = false;
            }
            else
            {
                totCPUCycles+=theCPU.stepOne();
            }
        }

        // rush there for SPC too
        while (rushSPC)
        {
            unsigned short int curPC = theAPU.getPC();
            if (curPC == rushToSPCAddress)
            {
                rushSPC = false;
            }
            else
            {
                totCPUCycles += theCPU.stepOne();
                totCPUCycles += theCPU.stepOne();
                totCPUCycles += theCPU.stepOne();
                theAPU.stepOne();
                theAPU.step(theAudioSys);
            }
        }

        // Rendering
        ImGui::Render();

        glViewport(0, 0, g_Width, g_Height);
        ImVec4 clear_color = ImVec4(0.45f, 0.55f, 0.60f, 1.00f);
        glClearColor(clear_color.x, clear_color.y, clear_color.z, clear_color.w);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        // Present
        ::SwapBuffers(g_MainWindow.hDC);

        // throttle
        t0 = std::chrono::system_clock::now();
        std::chrono::duration<double, std::milli> work_time = t0 - t1;
        const float targetMsPerFrame = 1000.0f / audioSystem::framesPerSecond;

        if (g_noThrottle && !g_paused)
        {
            // no waiting at all
        }
        else if (g_vsync)
        {
            // SwapBuffers already waited for the refresh; this only avoids spinning if the driver ignores the swap interval
            if (work_time.count() < 2.0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        else if ((emustatus == 1) && !g_paused)
        {
            // pace the emulation on the audio clock: wait until the audio queue drops below a few frames of samples.
            // This keeps the APU/DSP ratio fixed (steady music tempo) and the audio latency low
            const unsigned int maxQueuedFrames = (unsigned int)(theAudioSys.sampleRate / audioSystem::framesPerSecond * 4);
            int waitedMs = 0;
            while ((theAudioSys.getQueuedFrames() > maxQueuedFrames) && (waitedMs < 100))
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                waitedMs++;
            }
        }
        else if (work_time.count() < targetMsPerFrame)
        {
            std::chrono::duration<double, std::milli> delta_ms(targetMsPerFrame - work_time.count());
            auto delta_ms_duration = std::chrono::duration_cast<std::chrono::milliseconds>(delta_ms);
            std::this_thread::sleep_for(std::chrono::milliseconds(delta_ms_duration.count()));
        }

        t1 = std::chrono::system_clock::now();
        std::chrono::duration<double, std::milli> sleep_time = t1 - t0;
    }

    // ending 

    glbTheLogger.logMsg("surFami shutting down.");

    // dispose everything

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceWGL(hwnd, &g_MainWindow);
    wglDeleteContext(g_hRC);
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return 0;
}
