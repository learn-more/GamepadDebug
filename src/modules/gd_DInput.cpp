// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Handle & display DirectInput controllers
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#define INITGUID
#define DIRECTINPUT_VERSION 0x0800
#include "gd_win32.h"
#include "gd_log.h"
#include "modules/gd_DInput.h"
#include "modules/gd_XInput.h"
#include "imgui.h"
#include "objbase.h"
#include <dinput.h>
#include <string>
#include <algorithm>
#include <vector>

struct DIDevice
{
    std::string TypeName;
    std::string ProductName;
    std::string KnownName;
    std::string TypeDesc;

    std::string InstanceGuid;
    std::string ProductGuid;

    uint16_t Vid = 0, Pid = 0;
    IDirectInputDevice8A* Device = nullptr;
    std::vector<DWORD> Axes;    // DIJOYSTATE2 offsets, in SDL order
    DWORD NumButtons = 0;
    DWORD NumPOVs = 0;
    DIJOYSTATE2 State{};
};

static bool s_CoInitialized = false;
static IDirectInput8A* s_DirectInput = nullptr;
static std::vector<DIDevice> s_Devices;

std::string devTypeToStr(DWORD dwDevType)
{
    std::string typeStr;
    BYTE bType = LOBYTE(dwDevType);
    BYTE bSubType = HIBYTE(LOWORD(dwDevType));
    switch (bType)
    {
    case DI8DEVTYPE_JOYSTICK:
        typeStr = "Joystick";
        switch (bSubType)
        {
        case DI8DEVTYPEJOYSTICK_LIMITED:
            typeStr += " (Limited)";
            break;
        case DI8DEVTYPEJOYSTICK_STANDARD:
            typeStr += " (Standard)";
            break;
        default:
            typeStr += " (Unknown):" + std::to_string(bSubType);
            break;
        }
        break;
    case DI8DEVTYPE_GAMEPAD:
        typeStr = "Gamepad";
        switch (bSubType)
        {
        case DI8DEVTYPEGAMEPAD_LIMITED:
            typeStr += " (Limited)";
            break;
        case DI8DEVTYPEGAMEPAD_STANDARD:
            typeStr += " (Standard)";
            break;
        case DI8DEVTYPEGAMEPAD_TILT:
            typeStr += " (Tilt)";
            break;
        default:
            typeStr += " (Unknown):" + std::to_string(bSubType);
            break;
        }
        break;
    case DI8DEVTYPE_1STPERSON:
        typeStr = "1st Person";

        switch (bSubType)
        {
        case DI8DEVTYPE1STPERSON_LIMITED:
            typeStr += " (Limited)";
            break;
        case DI8DEVTYPE1STPERSON_UNKNOWN:
            typeStr += " (Unknown)";
            break;
        case DI8DEVTYPE1STPERSON_SIXDOF:
            typeStr += " (SixDOF)";
            break;
        case DI8DEVTYPE1STPERSON_SHOOTER:
            typeStr += " (Shooter)";
            break;
        default:
            typeStr += " (Unknown):" + std::to_string(bSubType);
            break;
        }
        break;
    default:
        typeStr = "Unknown:" + std::to_string(bType);
        break;
    }
    return typeStr;
}


void GD::DInput::RenderFrame()
{
    ImGui::PushStyleColor(ImGuiCol_TitleBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBgActive));
    ImGui::Begin("DInput devices", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleColor();

    for (const auto& device : s_Devices)
    {
        ImGui::Text("Device: %s", device.TypeName.c_str());
        ImGui::Text("Product name: %s", device.ProductName.c_str());
        ImGui::Text("Known as: %s", device.KnownName.c_str());
        ImGui::Text("Type: %s", device.TypeDesc.c_str());

        ImGui::Text("Instance: %s", device.InstanceGuid.c_str());
        ImGui::Text("Product: %s", device.ProductGuid.c_str());

        ImGui::Separator();
    }


    ImGui::End();
}

void GD::DInput::Update(double)
{
    for (auto& dev : s_Devices)
    {
        if (!dev.Device)
            continue;
        dev.Device->Poll();
        HRESULT hr = dev.Device->GetDeviceState(sizeof(dev.State), &dev.State);
        if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)
            dev.Device->Acquire();
    }
}

void GD::DInput::CollectPads(std::vector<GD::PadSource>& out)
{
    for (const auto& dev : s_Devices)
    {
        if (!dev.Device)
            continue;
        GD::PadSource src;
        src.backend = "DInput";
        src.label = "DInput";
        src.name = dev.ProductName;
        src.vid = dev.Vid;
        src.pid = dev.Pid;
        for (DWORD ofs : dev.Axes)
        {
            LONG v = *(const LONG*)((const BYTE*)&dev.State + ofs);
            src.raw.axes.push_back(v < 0 ? v / 32768.f : v / 32767.f);
        }
        for (DWORD b = 0; b < dev.NumButtons; ++b)
            src.raw.buttons.push_back(dev.State.rgbButtons[b] >> 7);
        for (DWORD h = 0; h < dev.NumPOVs; ++h)
            src.raw.hats.push_back(GD::PovToHat(LOWORD(dev.State.rgdwPOV[h]) == 0xFFFF ? 0xFFFFFFFF : dev.State.rgdwPOV[h]));
        out.push_back(std::move(src));
    }
}

static void OpenDevice(DIDevice& dev, const GUID& instance)
{
    if (FAILED(s_DirectInput->CreateDevice(instance, &dev.Device, NULL)))
        return;
    if (FAILED(dev.Device->SetDataFormat(&c_dfDIJoystick2)))
    {
        dev.Device->Release();
        dev.Device = nullptr;
        return;
    }
    dev.Device->SetCooperativeLevel((HWND)ImGui::GetMainViewport()->PlatformHandleRaw, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);

    // SDL orders axes by data offset, so mapping indices count only the axes present
    static const DWORD offsets[] = { DIJOFS_X, DIJOFS_Y, DIJOFS_Z, DIJOFS_RX, DIJOFS_RY, DIJOFS_RZ, DIJOFS_SLIDER(0), DIJOFS_SLIDER(1) };
    for (DWORD ofs : offsets)
    {
        DIDEVICEOBJECTINSTANCEA obj{ sizeof(obj) };
        if (FAILED(dev.Device->GetObjectInfo(&obj, ofs, DIPH_BYOFFSET)))
            continue;
        DIPROPRANGE range{ { sizeof(range), sizeof(DIPROPHEADER), ofs, DIPH_BYOFFSET }, -32768, 32767 };
        dev.Device->SetProperty(DIPROP_RANGE, &range.diph);
        dev.Axes.push_back(ofs);
    }
    DIDEVCAPS caps{ sizeof(caps) };
    if (SUCCEEDED(dev.Device->GetCapabilities(&caps)))
    {
        dev.NumButtons = std::min<DWORD>(caps.dwButtons, _countof(dev.State.rgbButtons));
        dev.NumPOVs = std::min<DWORD>(caps.dwPOVs, _countof(dev.State.rgdwPOV));
    }
    dev.Device->Acquire();
}

static void CloseDevices()
{
    for (auto& dev : s_Devices)
        if (dev.Device)
        {
            dev.Device->Unacquire();
            dev.Device->Release();
        }
    s_Devices.clear();
}


static std::string FormatGuid(const GUID& guid)
{
    char buf[64];
    StringCchPrintfA(buf, _countof(buf), "{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
        guid.Data1, guid.Data2, guid.Data3,
        guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
        guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return buf;
}


static BOOL CALLBACK EnumDeviceCallback(const DIDEVICEINSTANCEA* pDeviceInstance, LPVOID pContext)
{
    if (!(pDeviceInstance->dwDevType & DIDEVTYPE_HID))
    {
        return DIENUM_CONTINUE;
    }

    s_Devices.push_back({});
    auto& dev = s_Devices.back();
    dev.TypeName = pDeviceInstance->tszInstanceName;
    dev.ProductName = pDeviceInstance->tszProductName;
    dev.ProductName.erase(dev.ProductName.find_last_not_of(' ') + 1);  // some devices pad it with spaces
    // HID product GUIDs carry the VID in the low and the PID in the high word of Data1
    DWORD vidpid = pDeviceInstance->guidProduct.Data1;
    dev.Vid = LOWORD(vidpid);
    dev.Pid = HIWORD(vidpid);
    dev.KnownName = GetDeviceType(dev.Vid, dev.Pid);
    char raw[16];
    StringCchPrintfA(raw, _countof(raw), " [0x%08lX]", pDeviceInstance->dwDevType);
    dev.TypeDesc = devTypeToStr(pDeviceInstance->dwDevType) + raw;

    dev.InstanceGuid = FormatGuid(pDeviceInstance->guidInstance);
    dev.ProductGuid = FormatGuid(pDeviceInstance->guidProduct);
    OpenDevice(dev, pDeviceInstance->guidInstance);

    return DIENUM_CONTINUE;
}

void GD::DInput::EnumerateDevices()
{
    CloseDevices();
    if (s_DirectInput)
        s_DirectInput->EnumDevices(DI8DEVCLASS_GAMECTRL, EnumDeviceCallback, NULL, DIEDFL_ATTACHEDONLY);
}

void GD::DInput::Init()
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr))
    {
        GD_Log("CoInitializeEx failed: %08X\n", hr);
        return;
    }
    else
    {
        s_CoInitialized = true;
    }

    hr = CoCreateInstance(CLSID_DirectInput8, NULL, CLSCTX_INPROC_SERVER, IID_IDirectInput8A, (LPVOID*)&s_DirectInput);
    if (FAILED(hr))
    {
        GD_Log("CoCreateInstance failed: %08X\n", hr);
        return GD::DInput::Shutdown();
    }

    hr = s_DirectInput->Initialize(GetModuleHandle(NULL), DIRECTINPUT_VERSION);
    if (FAILED(hr))
    {
        GD_Log("DirectInput Initialize failed: %08X\n", hr);
        return GD::DInput::Shutdown();
    }
    GD_Log("DirectInput initialized\n");
}

void GD::DInput::Shutdown()
{
    CloseDevices();
    if (s_DirectInput)
    {
        s_DirectInput->Release();
        s_DirectInput = nullptr;
    }
    if (s_CoInitialized)
    {
        CoUninitialize();
        s_CoInitialized = false;
    }
}
