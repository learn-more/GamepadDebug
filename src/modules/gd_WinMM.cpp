// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Handle & display WinMM (joyGetPosEx) joysticks
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include "gd_win32.h"
#include "gd_log.h"
#include "modules/gd_WinMM.h"
#include "modules/gd_XInput.h"
#include "imgui.h"
#include <mmsystem.h>
#include <string>
#include <vector>

struct WinMMDevice
{
    UINT id;
    JOYCAPSA caps;
    JOYINFOEX info;
};

static std::vector<WinMMDevice> s_Devices;

static float normalize(DWORD value, UINT min, UINT max)
{
    return max > min ? float(value - min) / float(max - min) : 0.f;
}

static void axis_row(const char* name, DWORD value, UINT min, UINT max)
{
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(name);
    ImGui::TableNextColumn();
    char buf[32];
    StringCchPrintfA(buf, _countof(buf), "%lu", value);
    ImGui::ProgressBar(normalize(value, min, max), ImVec2(-FLT_MIN, 0), buf);
}

void GD::WinMM::RenderFrame()
{
    ImGui::PushStyleColor(ImGuiCol_TitleBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBgActive));
    ImGui::Begin("WinMM devices", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleColor();

    for (const auto& dev : s_Devices)
    {
        const auto& c = dev.caps;
        const auto& j = dev.info;
        ImGui::PushID(dev.id);
        ImGui::Text("Joystick %u: %s", dev.id, GetDeviceType(c.wMid, c.wPid).c_str());
        ImGui::Text("Name: %s", c.szPname);
        ImGui::Text("VID/PID: %04X:%04X  Axes: %u  Buttons: %u", c.wMid, c.wPid, c.wNumAxes, c.wNumButtons);
        ImGui::Text("Driver: %s", c.szOEMVxD);

        if (ImGui::BeginTable("axes", 2, ImGuiTableFlags_BordersInner))
        {
            ImGui::TableSetupColumn("desc", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
            axis_row("X", j.dwXpos, c.wXmin, c.wXmax);
            axis_row("Y", j.dwYpos, c.wYmin, c.wYmax);
            if (c.wCaps & JOYCAPS_HASZ)
                axis_row("Z", j.dwZpos, c.wZmin, c.wZmax);
            if (c.wCaps & JOYCAPS_HASR)
                axis_row("R", j.dwRpos, c.wRmin, c.wRmax);
            if (c.wCaps & JOYCAPS_HASU)
                axis_row("U", j.dwUpos, c.wUmin, c.wUmax);
            if (c.wCaps & JOYCAPS_HASV)
                axis_row("V", j.dwVpos, c.wVmin, c.wVmax);
            ImGui::EndTable();
        }

        if (c.wCaps & JOYCAPS_HASPOV)
        {
            if (j.dwPOV == JOY_POVCENTERED)
                ImGui::Text("POV: centered");
            else
                ImGui::Text("POV: %lu.%02lu deg", j.dwPOV / 100, j.dwPOV % 100);
        }

        ImGui::Text("Buttons:");
        for (UINT b = 0; b < c.wNumButtons && b < 32; ++b)
        {
            ImGui::SameLine();
            if (j.dwButtons & (1u << b))
                ImGui::Text("%u", b + 1);
            else
                ImGui::TextDisabled("%u", b + 1);
        }

        ImGui::Separator();
        ImGui::PopID();
    }

    ImGui::End();
}

void GD::WinMM::CollectPads(std::vector<GD::PadSource>& out)
{
    for (const auto& dev : s_Devices)
    {
        const auto& c = dev.caps;
        const auto& j = dev.info;
        GD::PadSource src;
        src.backend = "WinMM";
        src.label = "WinMM #" + std::to_string(dev.id);
        src.vid = c.wMid;
        src.pid = c.wPid;

        // ponytail: R is the last DirectInput axis (Rz, or Ry without Rz), U/V the ones before it; holds for Xbox and DS4 pads
        auto axis = [&](DWORD v, UINT min, UINT max) { src.raw.axes.push_back(normalize(v, min, max) * 2.f - 1.f); };
        axis(j.dwXpos, c.wXmin, c.wXmax);
        axis(j.dwYpos, c.wYmin, c.wYmax);
        if (c.wCaps & JOYCAPS_HASZ)
            axis(j.dwZpos, c.wZmin, c.wZmax);
        if (c.wCaps & JOYCAPS_HASU)
            axis(j.dwUpos, c.wUmin, c.wUmax);
        if (c.wCaps & JOYCAPS_HASV)
            axis(j.dwVpos, c.wVmin, c.wVmax);
        if (c.wCaps & JOYCAPS_HASR)
            axis(j.dwRpos, c.wRmin, c.wRmax);

        for (UINT b = 0; b < c.wNumButtons && b < 32; ++b)
            src.raw.buttons.push_back((j.dwButtons >> b) & 1);
        if (c.wCaps & JOYCAPS_HASPOV)
            src.raw.hats.push_back(GD::PovToHat(j.dwPOV));
        out.push_back(std::move(src));
    }
}

static void Scan(bool hotplug)
{
    size_t before = s_Devices.size();
    s_Devices.clear();
    // winmm caches its device list; force a refresh after hotplug.
    // Not on the follow-up rescans: each reset briefly reports default caps (U/V axes at center).
    if (hotplug)
        joyConfigChanged(0);

    UINT count = joyGetNumDevs();
    for (UINT id = 0; id < count; ++id)
    {
        WinMMDevice dev{ id };
        dev.info = { sizeof(dev.info), JOY_RETURNALL };
        if (joyGetPosEx(id, &dev.info) != JOYERR_NOERROR)
            continue;
        if (joyGetDevCapsA(id, &dev.caps, sizeof(dev.caps)) != JOYERR_NOERROR)
            continue;
        s_Devices.push_back(dev);
    }
    if (hotplug || s_Devices.size() != before)
        GD_Log("WinMM: %u of %u joystick slots connected\n", (UINT)s_Devices.size(), count);
}

// winmm updates its device list some time after the HID interface notification, so keep rescanning for a while
static double s_RescanUntil = 0.0;
static double s_NextRescan = 0.0;

void GD::WinMM::Update(double time)
{
    if (time < s_RescanUntil && time >= s_NextRescan)
    {
        s_NextRescan = time + 0.5;
        Scan(false);
    }

    for (auto& dev : s_Devices)
    {
        JOYINFOEX info{ sizeof(info), JOY_RETURNALL };
        if (joyGetPosEx(dev.id, &info) == JOYERR_NOERROR)
            dev.info = info;
    }
}

void GD::WinMM::EnumerateDevices()
{
    Scan(true);
    s_RescanUntil = ImGui::GetTime() + 5.0;
    s_NextRescan = 0.0;
}

void GD::WinMM::Init()
{
}

void GD::WinMM::Shutdown()
{
    s_Devices.clear();
    s_RescanUntil = 0.0;
}
