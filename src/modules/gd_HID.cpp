// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Read PlayStation controllers through their raw HID input reports
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include "gd_win32.h"
#include "gd_log.h"
#include "modules/gd_HID.h"
#include "modules/gd_XInput.h"
#include "imgui.h"
#include <hidsdi.h>
#include <setupapi.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

struct HIDDevice
{
    std::string Path;
    uint16_t Vid = 0, Pid = 0;
    bool DualSense = false;
    HANDLE Handle = INVALID_HANDLE_VALUE;
    OVERLAPPED Overlapped{};
    bool Pending = false;
    USHORT ReportLength = 0;
    std::vector<uint8_t> Buffer;    // read in flight
    std::vector<uint8_t> Report;    // last complete report
    GD::PadState Pad;
    std::string Kind;
    std::string Info;
};

static std::vector<std::unique_ptr<HIDDevice>> s_Devices;

static bool IsDualSense(uint16_t pid) { return pid == 0x0ce6 || pid == 0x0df2; }

static bool IsSupported(uint16_t vid, uint16_t pid)
{
    // DS4 v1, DS4 v2, DS4 USB wireless adaptor, DualSense, DualSense Edge
    return vid == 0x054c && (pid == 0x05c4 || pid == 0x09cc || pid == 0x0ba0 || IsDualSense(pid));
}

static uint8_t HatToBits(uint8_t hat)
{
    return GD::PovToHat(hat < 8 ? hat * 4500u : 36000u);
}

static void ParseCommon(GD::PadState& pad, const uint8_t* sticks, uint8_t face, uint8_t shoulders, uint8_t system, uint8_t l2, uint8_t r2)
{
    pad = {};
    for (int i = 0; i < 4; ++i)
        pad.axes[GD::PA_LeftX + i] = (sticks[i] - 127.5f) / 127.5f;
    pad.axes[GD::PA_LeftTrigger] = l2 / 255.f;
    pad.axes[GD::PA_RightTrigger] = r2 / 255.f;

    auto set = [&](GD::PadButton b, bool on) { if (on) pad.buttons |= 1u << b; };
    uint8_t hat = HatToBits(face & 0x0f);
    set(GD::PB_DpadUp, hat & GD::HAT_UP);
    set(GD::PB_DpadRight, hat & GD::HAT_RIGHT);
    set(GD::PB_DpadDown, hat & GD::HAT_DOWN);
    set(GD::PB_DpadLeft, hat & GD::HAT_LEFT);
    set(GD::PB_X, face & 0x10);         // square
    set(GD::PB_A, face & 0x20);         // cross
    set(GD::PB_B, face & 0x40);         // circle
    set(GD::PB_Y, face & 0x80);         // triangle
    set(GD::PB_LeftShoulder, shoulders & 0x01);
    set(GD::PB_RightShoulder, shoulders & 0x02);
    set(GD::PB_Back, shoulders & 0x10);     // share / create
    set(GD::PB_Start, shoulders & 0x20);    // options
    set(GD::PB_LeftStick, shoulders & 0x40);
    set(GD::PB_RightStick, shoulders & 0x80);
    set(GD::PB_Guide, system & 0x01);
    set(GD::PB_Touchpad, system & 0x02);
    set(GD::PB_Misc1, system & 0x04);       // DualSense mute

    pad.avail = (1u << GD::PB_Paddle1) - 1 | 1u << GD::PB_Touchpad;
}

// Gyro then accelerometer, int16 little endian. ponytail: nominal scale, the per-pad calibration feature report is not applied
static void ParseMotion(GD::PadState& pad, const uint8_t* m)
{
    pad.hasMotion = true;
    for (int i = 0; i < 3; ++i)
    {
        pad.gyro[i] = (int16_t)(m[i * 2] | m[i * 2 + 1] << 8) / 16.f;
        pad.accel[i] = (int16_t)(m[6 + i * 2] | m[7 + i * 2] << 8) / 8192.f;
    }
}

// Each touch: bit 7 of the first byte clear while the finger is down, then 12 bit X and Y
static void ParseTouch(GD::PadState& pad, const uint8_t* t, float width, float height)
{
    pad.hasTouch = true;
    for (int i = 0; i < 2; ++i, t += 4)
    {
        if (t[0] & 0x80)
            continue;
        pad.touchDown |= 1 << i;
        pad.touch[i][0] = std::clamp((t[1] | (t[2] & 0x0f) << 8) / width, 0.f, 1.f);
        pad.touch[i][1] = std::clamp((t[2] >> 4 | t[3] << 4) / height, 0.f, 1.f);
    }
}

static void Parse(HIDDevice& dev)
{
    const uint8_t* r = dev.Report.data();
    size_t len = dev.Report.size();
    char info[64] = "";
    // USB reports are 64 bytes; over Bluetooth the full report has its own id and a bigger buffer
    bool usb = dev.ReportLength == 64;

    if (!dev.DualSense && r[0] == 0x01 && usb && len >= 43)
    {
        dev.Kind = "DS4 USB report 0x01";
        ParseCommon(dev.Pad, r + 1, r[5], r[6], r[7], r[8], r[9]);
        ParseMotion(dev.Pad, r + 13);
        ParseTouch(dev.Pad, r + 35, 1920.f, 942.f);
        StringCchPrintfA(info, _countof(info), "Battery %d%%%s", std::min((r[30] & 0x0f) * 10, 100), r[30] & 0x10 ? ", cable" : "");
    }
    else if (!dev.DualSense && r[0] == 0x11 && len >= 45)
    {
        dev.Kind = "DS4 Bluetooth report 0x11";
        r += 2;
        ParseCommon(dev.Pad, r + 1, r[5], r[6], r[7], r[8], r[9]);
        ParseMotion(dev.Pad, r + 13);
        ParseTouch(dev.Pad, r + 35, 1920.f, 942.f);
        StringCchPrintfA(info, _countof(info), "Battery %d%%%s", std::min((r[30] & 0x0f) * 10, 100), r[30] & 0x10 ? ", cable" : "");
    }
    else if (dev.DualSense && (r[0] == 0x01 && usb || r[0] == 0x31) && len >= 55)
    {
        dev.Kind = r[0] == 0x31 ? "DualSense Bluetooth report 0x31" : "DualSense USB report 0x01";
        if (r[0] == 0x31)
            ++r;
        ParseCommon(dev.Pad, r + 1, r[8], r[9], r[10], r[5], r[6]);
        ParseMotion(dev.Pad, r + 16);
        ParseTouch(dev.Pad, r + 33, 1920.f, 1080.f);
        static const char* charge[] = { "", ", charging", ", full" };
        StringCchPrintfA(info, _countof(info), "Battery %d%%%s", std::min((r[53] & 0x0f) * 10, 100), charge[std::min(r[53] >> 4, 2)]);
        dev.Pad.avail |= 1u << GD::PB_Misc1;
    }
    else if (r[0] == 0x01 && len >= 10)
    {
        // Bluetooth before the full report is enabled: sticks, buttons and triggers only
        dev.Kind = "Bluetooth basic report 0x01 (no touchpad)";
        ParseCommon(dev.Pad, r + 1, r[5], r[6], r[7], r[8], r[9]);
    }
    else
    {
        dev.Kind = "Unknown report";
        return;
    }
    if (!dev.DualSense)
        dev.Pad.avail &= ~(1u << GD::PB_Misc1);
    dev.Info = info;
}

static void Close(HIDDevice& dev)
{
    if (dev.Handle == INVALID_HANDLE_VALUE)
        return;
    if (dev.Pending)
    {
        DWORD n;
        CancelIoEx(dev.Handle, &dev.Overlapped);
        GetOverlappedResult(dev.Handle, &dev.Overlapped, &n, TRUE);
        dev.Pending = false;
    }
    CloseHandle(dev.Handle);
    CloseHandle(dev.Overlapped.hEvent);
    dev.Handle = INVALID_HANDLE_VALUE;
}

static void Open(const char* path)
{
    // Shared and read only, so DirectInput and others keep the device
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    HIDD_ATTRIBUTES attr{ sizeof(attr) };
    if (!HidD_GetAttributes(h, &attr) || !IsSupported(attr.VendorID, attr.ProductID))
    {
        CloseHandle(h);
        return;
    }

    auto dev = std::make_unique<HIDDevice>();
    PHIDP_PREPARSED_DATA pp;
    HIDP_CAPS caps{};
    if (HidD_GetPreparsedData(h, &pp))
    {
        HidP_GetCaps(pp, &caps);
        HidD_FreePreparsedData(pp);
    }
    dev->Path = path;
    dev->Vid = attr.VendorID;
    dev->Pid = attr.ProductID;
    dev->DualSense = IsDualSense(attr.ProductID);
    dev->Handle = h;
    dev->ReportLength = caps.InputReportByteLength;
    dev->Buffer.resize(std::max<USHORT>(caps.InputReportByteLength, 64));
    dev->Overlapped.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    dev->Kind = "Waiting for a report";
    GD_Log("HID: %s %04X:%04X, %u byte reports\n", GetDeviceType(dev->Vid, dev->Pid).c_str(), dev->Vid, dev->Pid, dev->ReportLength);
    s_Devices.push_back(std::move(dev));
}

void GD::HID::EnumerateDevices()
{
    for (auto& dev : s_Devices)
        Close(*dev);
    s_Devices.clear();

    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsA(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return;
    SP_DEVICE_INTERFACE_DATA iface{ sizeof(iface) };
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &iface); ++i)
    {
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &iface, nullptr, 0, &size, nullptr);
        std::vector<uint8_t> buf(size);
        auto detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)buf.data();
        detail->cbSize = sizeof(*detail);
        if (SetupDiGetDeviceInterfaceDetailA(set, &iface, detail, size, nullptr, nullptr))
            Open(detail->DevicePath);
    }
    SetupDiDestroyDeviceInfoList(set);
}

void GD::HID::Update(double)
{
    for (auto& p : s_Devices)
    {
        HIDDevice& dev = *p;
        // Drain what is queued, so we show the latest report
        for (int i = 0; i < 64 && dev.Handle != INVALID_HANDLE_VALUE; ++i)
        {
            DWORD n = 0;
            if (!dev.Pending)
            {
                ResetEvent(dev.Overlapped.hEvent);
                if (!ReadFile(dev.Handle, dev.Buffer.data(), (DWORD)dev.Buffer.size(), nullptr, &dev.Overlapped) && GetLastError() != ERROR_IO_PENDING)
                {
                    Close(dev);
                    break;
                }
                dev.Pending = true;
            }
            if (!GetOverlappedResult(dev.Handle, &dev.Overlapped, &n, FALSE))
            {
                if (GetLastError() != ERROR_IO_INCOMPLETE)
                {
                    dev.Pending = false;
                    Close(dev);
                }
                break;
            }
            dev.Pending = false;
            if (n)
            {
                dev.Report.assign(dev.Buffer.begin(), dev.Buffer.begin() + n);
                Parse(dev);
            }
        }
    }
}

static std::string HexDump(const std::vector<uint8_t>& report)
{
    std::string text;
    char buf[8];
    for (size_t i = 0; i < report.size() && i < 64; ++i)
    {
        StringCchPrintfA(buf, _countof(buf), i % 16 == 15 ? "%02X\n" : "%02X ", report[i]);
        text += buf;
    }
    return text;
}

void GD::HID::CollectPads(std::vector<GD::PadSource>& out)
{
    for (const auto& p : s_Devices)
    {
        const HIDDevice& dev = *p;
        GD::PadSource src;
        src.backend = "HID";
        src.label = "HID";
        src.vid = dev.Vid;
        src.pid = dev.Pid;
        src.connected = dev.Handle != INVALID_HANDLE_VALUE;
        src.hasPad = !dev.Report.empty();
        src.pad = dev.Pad;
        src.info = dev.Info;
        src.rawText = dev.Kind + "\n" + HexDump(dev.Report);
        if (!src.connected)
            src.notes.push_back("Read failed, device closed");
        out.push_back(std::move(src));
    }
}

void GD::HID::RenderFrame()
{
    ImGui::PushStyleColor(ImGuiCol_TitleBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBgActive));
    ImGui::Begin("HID devices", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleColor();

    for (const auto& p : s_Devices)
    {
        const HIDDevice& dev = *p;
        ImGui::PushID(p.get());
        ImGui::Text("%s %04X:%04X", GetDeviceType(dev.Vid, dev.Pid).c_str(), dev.Vid, dev.Pid);
        ImGui::TextWrapped("%s", dev.Path.c_str());
        ImGui::Text("%s, %u byte reports", dev.Kind.c_str(), dev.ReportLength);
        if (!dev.Info.empty())
            ImGui::TextUnformatted(dev.Info.c_str());
        for (int i = 0; i < 2; ++i)
        {
            if (dev.Pad.touchDown & (1 << i))
                ImGui::Text("Touch %d: %.3f, %.3f", i, dev.Pad.touch[i][0], dev.Pad.touch[i][1]);
            else
                ImGui::TextDisabled("Touch %d: up", i);
        }
        if (dev.Pad.hasMotion)
        {
            ImGui::Text("Gyro  %+8.1f %+8.1f %+8.1f deg/s", dev.Pad.gyro[0], dev.Pad.gyro[1], dev.Pad.gyro[2]);
            ImGui::Text("Accel %+8.2f %+8.2f %+8.2f g", dev.Pad.accel[0], dev.Pad.accel[1], dev.Pad.accel[2]);
        }
        ImGui::TextUnformatted(HexDump(dev.Report).c_str());
        ImGui::Separator();
        ImGui::PopID();
    }
    if (s_Devices.empty())
        ImGui::TextDisabled("No DualShock 4 or DualSense found");

    ImGui::End();
}

void GD::HID::Init()
{
}

void GD::HID::Shutdown()
{
    for (auto& dev : s_Devices)
        Close(*dev);
    s_Devices.clear();
}
