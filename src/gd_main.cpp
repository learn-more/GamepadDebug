// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Interface between the main loop and the individual modules.
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include "gd_win32.h"
#include "imgui.h"
#include "gd_main.h"
#include "gd_log.h"
#include "modules/Notifications.h"
#include "modules/gd_XInput.h"
#include "modules/gd_DInput.h"
#include "modules/gd_WinMM.h"
#include "modules/gd_HID.h"
#include "modules/gd_Controllers.h"
#include "fonts/sourcecodepro.h"
#include "fonts/cf_xbox_one.h"
#include "fonts/cf_ps4.h"
#include <algorithm>
#include <stdlib.h>
#include <string.h>

struct Backend
{
    const char* name;
    void (*Init)();
    void (*Shutdown)();
    void (*EnumerateDevices)();
    void (*Update)(double time);
    void (*RenderFrame)();
    void (*CollectPads)(std::vector<GD::PadSource>& out);
    bool enabled;
};

#define GD_BACKEND(ns, name) { name, GD::ns::Init, GD::ns::Shutdown, GD::ns::EnumerateDevices, GD::ns::Update, GD::ns::RenderFrame, GD::ns::CollectPads, true }

static Backend s_Backends[] = {
    GD_BACKEND(XInput, "XInput"),
    GD_BACKEND(DInput, "DInput"),
    GD_BACKEND(WinMM, "WinMM"),
    GD_BACKEND(HID, "HID"),
};

static bool s_PerBackend = false;
static float s_ControllersHeight = 0.f;     // last frame's, the log gets the rest
static float s_TopFraction = -1.f;          // share of the height above the log once the split is dragged; until then 60% and shrink to fit

static void SetBackendEnabled(Backend& backend, bool enabled)
{
    if (backend.enabled == enabled)
        return;
    backend.enabled = enabled;
    if (enabled)
    {
        backend.Init();
        backend.EnumerateDevices();
    }
    else
    {
        backend.Shutdown();
    }
    GD_Log("%s backend %s\n", backend.name, enabled ? "enabled" : "disabled");
}

// --backends=xinput,dinput,winmm,hid selects the initially enabled backends
static void ParseCommandLine()
{
    const char prefix[] = "--backends=";
    for (int i = 1; i < __argc; ++i)
    {
        // Handled by WinMain
        if (!_stricmp(__argv[i], "--opengl"))
            continue;
        if (_strnicmp(__argv[i], prefix, _countof(prefix) - 1))
        {
            GD_Log("Unknown argument: %s\n", __argv[i]);
            continue;
        }

        for (auto& backend : s_Backends)
            backend.enabled = false;

        char list[256];
        StringCchCopyA(list, _countof(list), __argv[i] + _countof(prefix) - 1);
        char* context = nullptr;
        for (char* tok = strtok_s(list, ",", &context); tok; tok = strtok_s(nullptr, ",", &context))
        {
            bool found = false;
            for (auto& backend : s_Backends)
            {
                if (!_stricmp(tok, backend.name))
                    backend.enabled = found = true;
            }
            if (!found)
                GD_Log("Unknown backend: %s\n", tok);
        }
    }
}

void GD_Frame()
{
    if (Notifications_DevicesChanged())
    {
        for (auto& backend : s_Backends)
            if (backend.enabled)
                backend.EnumerateDevices();
    }

    for (auto& backend : s_Backends)
        if (backend.enabled)
            backend.Update(ImGui::GetTime());

    if (ImGui::BeginMainMenuBar())
    {
        if (ImGui::BeginMenu("Backends"))
        {
            for (auto& backend : s_Backends)
            {
                bool enabled = backend.enabled;
                if (ImGui::MenuItem(backend.name, nullptr, &enabled))
                    SetBackendEnabled(backend, enabled);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View"))
        {
            if (ImGui::MenuItem("Controllers", nullptr, !s_PerBackend))
                s_PerBackend = false;
            if (ImGui::MenuItem("Per backend", nullptr, s_PerBackend))
                s_PerBackend = true;
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }

#if !defined(IMGUI_DISABLE_DEMO_WINDOWS)
    static bool show_demo_window = false;

    if (ImGui::IsKeyPressed(ImGuiKey_F1))
        show_demo_window = true;

    if (show_demo_window)
    {
        ImGui::ShowDemoWindow(&show_demo_window);
    }
#endif

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    auto pos = viewport->WorkPos;
    auto split_height = viewport->WorkSize;
    // A collapsed log keeps only its title bar
    split_height.y = GD_LogCollapsed() ? split_height.y - ImGui::GetFrameHeight() : (float)(int)(split_height.y * (s_TopFraction < 0 ? .6f : s_TopFraction));
    const ImGuiStyle& style = ImGui::GetStyle();
    float logMin = ImGui::GetFrameHeight() * 2 + ImGui::GetTextLineHeightWithSpacing() * 4 + style.WindowPadding.y * 2 + style.ItemSpacing.y;

    int enabledCount = 0;
    for (const auto& backend : s_Backends)
        enabledCount += backend.enabled;

    if (enabledCount && !s_PerBackend)
    {
        std::vector<GD::PadSource> sources;
        for (auto& backend : s_Backends)
            if (backend.enabled)
                backend.CollectPads(sources);
        // Pads are sized to fit maxHeight; expanded content may push the log down to its title, buttons and a few lines
        float maxHeight = split_height.y;
        if (!GD_LogCollapsed() && s_ControllersHeight > 0.f)
            split_height.y = std::min(viewport->WorkSize.y - logMin, s_TopFraction < 0 ? s_ControllersHeight : std::max(split_height.y, s_ControllersHeight));
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(split_height, ImGuiCond_Always);
        s_ControllersHeight = GD::Controllers::RenderFrame(sources, maxHeight);
    }
    else if (enabledCount)
    {
        auto panel_pos = pos;
        auto panel_size = split_height;
        panel_size.x = (float)(int)(split_height.x / enabledCount);

        int index = 0;
        for (auto& backend : s_Backends)
        {
            if (!backend.enabled)
                continue;
            // Last panel takes the rounding remainder
            if (++index == enabledCount)
                panel_size.x = pos.x + split_height.x - panel_pos.x;
            ImGui::SetNextWindowPos(panel_pos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(panel_size, ImGuiCond_Always);
            backend.RenderFrame();
            panel_pos.x += panel_size.x;
        }
    }
    else
    {
        // Nothing to show on top, give the log the whole area
        split_height.y = 0;
    }

    pos.y += split_height.y;
    float top = split_height.y;
    split_height.y = viewport->WorkSize.y - split_height.y;
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(split_height, ImGuiCond_Always);
    GD_FrameLogger();

    if (top > 0 && !GD_LogCollapsed())
    {
        // Drag handle over the seam, last so it is on top of both
        const float grab = 6.f;
        ImGui::SetNextWindowPos(ImVec2(pos.x, pos.y - grab / 2), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, grab), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
        ImGui::Begin("##LogSplit", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleVar(2);
        ImGui::InvisibleButton("split", ImVec2(viewport->WorkSize.x, grab));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive())
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive())
        {
            float minFraction = ImGui::GetFrameHeight() * 3 / viewport->WorkSize.y;
            float maxFraction = 1.f - logMin / viewport->WorkSize.y;
            s_TopFraction = std::clamp((ImGui::GetIO().MousePos.y - viewport->WorkPos.y) / viewport->WorkSize.y, minFraction, std::max(minFraction, maxFraction));
        }
        ImGui::End();
    }
}

void GD_Init()
{
    ImGuiIO& io = ImGui::GetIO();
    SC_AddFont(io.Fonts);

    ParseCommandLine();
    Notifications_Init();
    GD::Controllers::Init();
    for (auto& backend : s_Backends)
        if (backend.enabled)
            backend.Init();
    CF_AddFont(io.Fonts);
    CF_AddFontPS4(io.Fonts);    // Fonts[2]
}

void GD_Shutdown()
{
    for (int i = _countof(s_Backends) - 1; i >= 0; --i)
        if (s_Backends[i].enabled)
            s_Backends[i].Shutdown();
    Notifications_Shutdown();
}
