// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Read controllers through their raw HID input reports: PlayStation pads natively, others via their report descriptor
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

// Raw sensor value to deg/s or g: (raw - bias) * scale
struct MotionCalibration
{
    float gyroBias[3]{}, gyroScale[3] = { 1 / 16.f, 1 / 16.f, 1 / 16.f };
    float accelBias[3]{}, accelScale[3] = { 1 / 8192.f, 1 / 8192.f, 1 / 8192.f };
    bool fromPad = false;
};

// One input value from the report descriptor, with the last raw value seen
struct HIDValue
{
    USAGE Page, Usage;
    LONG Min, Max;
    USHORT Bits;
    LONG Raw = 0;
    bool Seen = false;
};

struct HIDDevice
{
    std::string Path;
    std::string Name;
    uint16_t Vid = 0, Pid = 0;
    bool DualSense = false;
    bool Generic = false;                   // not a PlayStation pad: decoded through the HID parser
    PHIDP_PREPARSED_DATA Preparsed = nullptr;
    std::vector<HIDValue> Values;           // axes in usage order, then hats, then anything else
    std::vector<USAGE> Buttons;             // button page usages, sorted
    std::vector<uint8_t> ButtonState;
    ~HIDDevice() { if (Preparsed) HidD_FreePreparsedData(Preparsed); }
    HANDLE Handle = INVALID_HANDLE_VALUE;
    OVERLAPPED Overlapped{};
    bool Pending = false;
    USHORT ReportLength = 0;
    USHORT OutputLength = 0;
    float Lightbar[3] = { 74 / 255.f, 127 / 255.f, 214 / 255.f };
    uint32_t LightbarSent = 0xFF4A7FD6;     // packed RGB last written; starts at the default above
    bool LightbarSet = false;               // we wrote it, so the drawing may show it
    double NextWrite = 0.0;
    uint16_t Rumble[2]{}, RumbleSent[2]{};  // left/low, right/high motor
    bool WriteFailed = false;
    std::vector<uint8_t> Buffer;    // read in flight
    std::vector<uint8_t> Report;    // last complete report
    GD::PadState Pad;
    std::string Kind;
    std::string Info;
    MotionCalibration Calibration;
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

static int16_t S16(const uint8_t* p) { return (int16_t)(p[0] | p[1] << 8); }

// Gyro then accelerometer, int16 little endian
static void ParseMotion(GD::PadState& pad, const uint8_t* m, const MotionCalibration& cal)
{
    pad.hasMotion = true;
    for (int i = 0; i < 3; ++i)
    {
        pad.gyro[i] = (S16(m + i * 2) - cal.gyroBias[i]) * cal.gyroScale[i];
        pad.accel[i] = (S16(m + 6 + i * 2) - cal.accelBias[i]) * cal.accelScale[i];
    }
}

// Feature report 0x02 (DS4 USB) or 0x05 (DS4 Bluetooth, DualSense), decoded like Linux hid-playstation
static void ReadCalibration(HIDDevice& dev, USHORT featureLength)
{
    bool ds4usb = !dev.DualSense && dev.ReportLength == 64;
    std::vector<uint8_t> buf(std::max<USHORT>(featureLength, 41));
    buf[0] = ds4usb ? 0x02 : 0x05;
    if (!HidD_GetFeature(dev.Handle, buf.data(), (ULONG)buf.size()))
    {
        GD_Log("HID: no motion calibration (feature report 0x%02X, error %lu), using nominal scales\n", buf[0], GetLastError());
        return;
    }
    const uint8_t* b = buf.data() + 1;
    int bias[3] = { S16(b), S16(b + 2), S16(b + 4) };
    int plus[3], minus[3];
    for (int i = 0; i < 3; ++i)
    {
        // DS4 over Bluetooth pairs plus/minus per axis, the others list all plus then all minus
        bool paired = !dev.DualSense && !ds4usb;
        plus[i] = S16(b + 6 + (paired ? i * 4 : i * 2));
        minus[i] = S16(b + 6 + (paired ? i * 4 + 2 : 6 + i * 2));
    }
    int speed2x = S16(b + 18) + S16(b + 20);

    MotionCalibration cal;
    for (int i = 0; i < 3; ++i)
    {
        // The firmware already removes the gyro bias, so only the sensitivity is applied
        int range = std::abs(plus[i] - bias[i]) + std::abs(minus[i] - bias[i]);
        int accPlus = S16(b + 22 + i * 4), accMinus = S16(b + 24 + i * 4);
        int range2g = accPlus - accMinus;
        if (!range || !range2g || !speed2x)
        {
            GD_Log("HID: motion calibration has zero ranges, using nominal scales\n");
            return;
        }
        cal.gyroScale[i] = (float)speed2x / range;
        cal.accelBias[i] = accPlus - range2g / 2.f;
        cal.accelScale[i] = 2.f / range2g;
    }
    cal.fromPad = true;
    dev.Calibration = cal;
    GD_Log("HID: motion calibration read, gyro %.2f %.2f %.2f counts per deg/s, accel %.0f %.0f %.0f counts per g\n",
        1 / cal.gyroScale[0], 1 / cal.gyroScale[1], 1 / cal.gyroScale[2], 1 / cal.accelScale[0], 1 / cal.accelScale[1], 1 / cal.accelScale[2]);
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
        ParseMotion(dev.Pad, r + 13, dev.Calibration);
        ParseTouch(dev.Pad, r + 35, 1920.f, 942.f);
        StringCchPrintfA(info, _countof(info), "Battery %d%%%s", std::min((r[30] & 0x0f) * 10, 100), r[30] & 0x10 ? ", cable" : "");
    }
    else if (!dev.DualSense && r[0] == 0x11 && len >= 45)
    {
        dev.Kind = "DS4 Bluetooth report 0x11";
        r += 2;
        ParseCommon(dev.Pad, r + 1, r[5], r[6], r[7], r[8], r[9]);
        ParseMotion(dev.Pad, r + 13, dev.Calibration);
        ParseTouch(dev.Pad, r + 35, 1920.f, 942.f);
        StringCchPrintfA(info, _countof(info), "Battery %d%%%s", std::min((r[30] & 0x0f) * 10, 100), r[30] & 0x10 ? ", cable" : "");
    }
    else if (dev.DualSense && (r[0] == 0x01 && usb || r[0] == 0x31) && len >= 55)
    {
        dev.Kind = r[0] == 0x31 ? "DualSense Bluetooth report 0x31" : "DualSense USB report 0x01";
        if (r[0] == 0x31)
            ++r;
        ParseCommon(dev.Pad, r + 1, r[8], r[9], r[10], r[5], r[6]);
        ParseMotion(dev.Pad, r + 16, dev.Calibration);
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

// Axes first in usage order (X, Y, Z, Rx, Ry, Rz, slider, dial, wheel), like DirectInput and so SDL mappings
static int ValueOrder(const HIDValue& v)
{
    if (v.Page == HID_USAGE_PAGE_GENERIC && v.Usage >= HID_USAGE_GENERIC_X && v.Usage <= HID_USAGE_GENERIC_WHEEL)
        return v.Usage - HID_USAGE_GENERIC_X;
    if (v.Page == HID_USAGE_PAGE_GENERIC && v.Usage == HID_USAGE_GENERIC_HATSWITCH)
        return 0x100;
    return 0x200 + v.Page * 0x10000 + v.Usage;
}

static bool IsAxis(const HIDValue& v) { return ValueOrder(v) < 0x100; }
static bool IsHat(const HIDValue& v) { return ValueOrder(v) == 0x100; }

static void ReadDescriptor(HIDDevice& dev, const HIDP_CAPS& caps)
{
    std::vector<HIDP_VALUE_CAPS> vcaps(caps.NumberInputValueCaps);
    USHORT n = (USHORT)vcaps.size();
    if (n && HidP_GetValueCaps(HidP_Input, vcaps.data(), &n, dev.Preparsed) == HIDP_STATUS_SUCCESS)
    {
        for (USHORT i = 0; i < n; ++i)
        {
            const auto& c = vcaps[i];
            USAGE first = c.IsRange ? c.Range.UsageMin : c.NotRange.Usage;
            USAGE last = c.IsRange ? c.Range.UsageMax : c.NotRange.Usage;
            for (USAGE u = first; u <= last && u >= first; ++u)
            {
                HIDValue v{ c.UsagePage, u, c.LogicalMin, c.LogicalMax, c.BitSize };
                // A max that overflowed the signed field means an unsigned range
                if (v.Max < v.Min && v.Bits < 32)
                    v.Min = 0, v.Max = (LONG)((1u << v.Bits) - 1);
                dev.Values.push_back(v);
            }
        }
        std::stable_sort(dev.Values.begin(), dev.Values.end(), [](const HIDValue& a, const HIDValue& b) { return ValueOrder(a) < ValueOrder(b); });
    }

    std::vector<HIDP_BUTTON_CAPS> bcaps(caps.NumberInputButtonCaps);
    n = (USHORT)bcaps.size();
    if (n && HidP_GetButtonCaps(HidP_Input, bcaps.data(), &n, dev.Preparsed) == HIDP_STATUS_SUCCESS)
    {
        for (USHORT i = 0; i < n; ++i)
        {
            const auto& c = bcaps[i];
            if (c.UsagePage != HID_USAGE_PAGE_BUTTON)
                continue;
            USAGE first = c.IsRange ? c.Range.UsageMin : c.NotRange.Usage;
            USAGE last = c.IsRange ? c.Range.UsageMax : c.NotRange.Usage;
            for (USAGE u = first; u <= last && u >= first; ++u)
                dev.Buttons.push_back(u);
        }
        std::sort(dev.Buttons.begin(), dev.Buttons.end());
        dev.Buttons.erase(std::unique(dev.Buttons.begin(), dev.Buttons.end()), dev.Buttons.end());
    }
    dev.ButtonState.assign(dev.Buttons.size(), 0);
}

static void ParseGeneric(HIDDevice& dev)
{
    PCHAR report = (PCHAR)dev.Report.data();
    ULONG len = (ULONG)dev.Report.size();
    for (auto& v : dev.Values)
    {
        ULONG raw;
        // Values in another report id keep their last state
        if (HidP_GetUsageValue(HidP_Input, v.Page, 0, v.Usage, &raw, dev.Preparsed, report, len) != HIDP_STATUS_SUCCESS)
            continue;
        LONG value = (LONG)raw;
        if (v.Min < 0 && v.Bits < 32 && (raw >> (v.Bits - 1)) & 1)
            value = (LONG)(raw | ~((1u << v.Bits) - 1));    // sign extend
        v.Raw = value;
        v.Seen = true;
    }

    std::vector<USAGE> down(dev.Buttons.size() + 1);
    ULONG count = (ULONG)down.size();
    if (HidP_GetUsages(HidP_Input, HID_USAGE_PAGE_BUTTON, 0, down.data(), &count, dev.Preparsed, report, len) == HIDP_STATUS_SUCCESS)
    {
        std::fill(dev.ButtonState.begin(), dev.ButtonState.end(), 0);
        for (ULONG i = 0; i < count; ++i)
        {
            auto it = std::lower_bound(dev.Buttons.begin(), dev.Buttons.end(), down[i]);
            if (it != dev.Buttons.end() && *it == down[i])
                dev.ButtonState[it - dev.Buttons.begin()] = 1;
        }
    }
    dev.Kind = "Report descriptor";
}

static const char* UsageName(const HIDValue& v)
{
    static const char* names[] = { "X", "Y", "Z", "Rx", "Ry", "Rz", "Slider", "Dial", "Wheel", "Hat" };
    if (v.Page == HID_USAGE_PAGE_GENERIC && v.Usage >= HID_USAGE_GENERIC_X && v.Usage <= HID_USAGE_GENERIC_HATSWITCH)
        return names[v.Usage - HID_USAGE_GENERIC_X];
    return nullptr;
}

// Known name, else what the device reports
static std::string DisplayName(const HIDDevice& dev)
{
    std::string known = GetDeviceType(dev.Vid, dev.Pid);
    return known != "Unknown Device" || dev.Name.empty() ? known : dev.Name;
}

static void Open(const char* path)
{
    // Shared and read only, so DirectInput and others keep the device
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    HIDD_ATTRIBUTES attr{ sizeof(attr) };
    PHIDP_PREPARSED_DATA pp = nullptr;
    HIDP_CAPS caps{};
    if (!HidD_GetAttributes(h, &attr) || !HidD_GetPreparsedData(h, &pp) || HidP_GetCaps(pp, &caps) != HIDP_STATUS_SUCCESS)
    {
        if (pp)
            HidD_FreePreparsedData(pp);
        CloseHandle(h);
        return;
    }
    bool playstation = IsSupported(attr.VendorID, attr.ProductID);
    bool controller = caps.UsagePage == HID_USAGE_PAGE_GENERIC &&
        (caps.Usage == HID_USAGE_GENERIC_JOYSTICK || caps.Usage == HID_USAGE_GENERIC_GAMEPAD || caps.Usage == HID_USAGE_GENERIC_MULTI_AXIS_CONTROLLER);
    if (!playstation && !controller)
    {
        HidD_FreePreparsedData(pp);
        CloseHandle(h);
        return;
    }

    auto dev = std::make_unique<HIDDevice>();
    dev->Preparsed = pp;
    dev->Generic = !playstation;
    if (dev->Generic)
        ReadDescriptor(*dev, caps);
    dev->Path = path;
    wchar_t name[127] = {};
    if (HidD_GetProductString(h, name, sizeof(name) - sizeof(wchar_t)))
    {
        char utf8[384];
        if (WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr))
        {
            dev->Name = utf8;
            dev->Name.erase(dev->Name.find_last_not_of(' ') + 1);   // some devices pad it with spaces
        }
    }
    dev->Vid = attr.VendorID;
    dev->Pid = attr.ProductID;
    dev->DualSense = IsDualSense(attr.ProductID);
    dev->Handle = h;
    dev->ReportLength = caps.InputReportByteLength;
    dev->OutputLength = caps.OutputReportByteLength;
    dev->Buffer.resize(std::max<USHORT>(caps.InputReportByteLength, 64));
    dev->Overlapped.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    dev->Kind = "Waiting for a report";
    GD_Log("HID: %s %04X:%04X, %u byte reports%s\n", DisplayName(*dev).c_str(), dev->Vid, dev->Pid, dev->ReportLength,
        dev->Generic ? ", decoded from its report descriptor" : "");
    if (!dev->Generic)
        ReadCalibration(*dev, caps.FeatureReportByteLength);
    else
    {
        // Some devices (the Xbox HID layer) only send reports on change; ask for the current state
        std::vector<uint8_t> buf(caps.InputReportByteLength);
        if (!buf.empty() && HidD_GetInputReport(dev->Handle, buf.data(), (ULONG)buf.size()))
        {
            dev->Report = buf;
            ParseGeneric(*dev);
        }
    }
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

static uint32_t Crc32(const uint8_t* data, size_t len, uint32_t crc = 0)
{
    crc = ~crc;
    while (len--)
    {
        crc ^= *data++;
        for (int k = 0; k < 8; ++k)
            crc = crc >> 1 ^ (0xEDB88320u & (0 - (crc & 1)));
    }
    return ~crc;
}

// Output report with the motors and, once picked, the lightbar; laid out like Linux hid-playstation
static void WriteOutput(HIDDevice& dev, bool led, uint8_t r, uint8_t g, uint8_t b)
{
    uint8_t low = dev.Rumble[0] >> 8, high = dev.Rumble[1] >> 8;
    bool usb = dev.ReportLength == 64;
    // WriteFile wants the device's output report length; fall back to the report's own size
    USHORT needed = !usb ? 78 : dev.DualSense ? 48 : 32;
    std::vector<uint8_t> buf(std::max(dev.OutputLength, needed));
    if (!dev.DualSense)
    {
        size_t o = usb ? 1 : 3;
        buf[0] = usb ? 0x05 : 0x11;
        if (!usb)
            buf[1] = 0xC0;              // HID report with CRC
        buf[o] = led ? 0x03 : 0x01;     // valid: motors, lightbar
        buf[o + 3] = high, buf[o + 4] = low;
        buf[o + 5] = r, buf[o + 6] = g, buf[o + 7] = b;
    }
    else
    {
        size_t o = usb ? 1 : 3;
        buf[0] = usb ? 0x02 : 0x31;
        if (!usb)
            buf[2] = 0x10;              // tag
        buf[o] = 0x03;                  // valid: compatible vibration, haptics select
        buf[o + 2] = high, buf[o + 3] = low;
        if (led)
        {
            buf[o + 1] = 0x04;          // valid: lightbar colour
            buf[o + 38] = 0x02;         // valid: lightbar setup
            buf[o + 41] = 0x02;         // setup: turn off the firmware's own pattern
            buf[o + 44] = r, buf[o + 45] = g, buf[o + 46] = b;
        }
    }
    if (!usb)
    {
        // Bluetooth reports end in a CRC32 seeded with the 0xA2 output header
        const uint8_t seed = 0xA2;
        uint32_t crc = Crc32(buf.data(), 74, Crc32(&seed, 1));
        memcpy(&buf[74], &crc, 4);
    }

    HANDLE h = CreateFileA(dev.Path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD written = 0;
    bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, buf.data(), (DWORD)buf.size(), &written, nullptr);
    DWORD err = GetLastError();
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    if (!ok && !dev.WriteFailed)
        GD_Log("HID: writing the output report failed, error %lu\n", err);
    dev.WriteFailed = !ok;
}

void GD::HID::Update(double time)
{
    for (auto& p : s_Devices)
    {
        HIDDevice& dev = *p;
        uint8_t rgb[3];
        for (int i = 0; i < 3; ++i)
            rgb[i] = (uint8_t)(std::clamp(dev.Lightbar[i], 0.f, 1.f) * 255.f + 0.5f);
        uint32_t want = 0xFF000000u | rgb[0] << 16 | rgb[1] << 8 | rgb[2];
        // Picker drags change the colour every frame; write it at most 20 times a second, motors right away
        bool colour = want != dev.LightbarSent && time >= dev.NextWrite;
        bool motors = memcmp(dev.Rumble, dev.RumbleSent, sizeof(dev.Rumble)) != 0;
        if (!dev.Generic && (colour || motors))
        {
            uint8_t sent[3] = { uint8_t(dev.LightbarSent >> 16), uint8_t(dev.LightbarSent >> 8), uint8_t(dev.LightbarSent) };
            const uint8_t* c = colour ? rgb : sent;
            WriteOutput(dev, colour || dev.LightbarSet, c[0], c[1], c[2]);
            memcpy(dev.RumbleSent, dev.Rumble, sizeof(dev.Rumble));
            if (colour)
            {
                dev.LightbarSent = want;
                dev.LightbarSet = true;
                dev.NextWrite = time + 0.05;
            }
        }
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
                if (dev.Generic)
                    ParseGeneric(dev);
                else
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
    for (auto& p : s_Devices)
    {
        HIDDevice& dev = *p;
        GD::PadSource src;
        src.backend = "HID";
        src.label = "HID";
        src.name = dev.Name;
        src.vid = dev.Vid;
        src.pid = dev.Pid;
        src.connected = dev.Handle != INVALID_HANDLE_VALUE;
        if (dev.Generic)
        {
            // Raw joystick data; the controller view applies the SDL mapping, like for DirectInput
            std::string text = dev.Kind + "\n";
            char line[96];
            for (const auto& v : dev.Values)
            {
                // Nothing seen yet: centred
                if (IsAxis(v))
                    src.raw.axes.push_back(v.Seen && v.Max > v.Min ? (v.Raw - v.Min) * 2.f / (v.Max - v.Min) - 1.f : 0.f);
                else if (IsHat(v))
                {
                    LONG steps = v.Max - v.Min + 1;
                    bool centred = !v.Seen || v.Raw < v.Min || v.Raw > v.Max || steps <= 0;
                    src.raw.hats.push_back(GD::PovToHat(centred ? 36000u : (uint32_t)((v.Raw - v.Min) * 36000 / steps)));
                }
                const char* name = UsageName(v);
                if (name)
                    StringCchPrintfA(line, _countof(line), "%s: %ld (%ld..%ld)\n", name, v.Raw, v.Min, v.Max);
                else
                    StringCchPrintfA(line, _countof(line), "Page %02X usage %02X: %ld (%ld..%ld)\n", v.Page, v.Usage, v.Raw, v.Min, v.Max);
                text += line;
            }
            src.raw.buttons = dev.ButtonState;
            text += "Buttons:";
            for (size_t i = 0; i < dev.Buttons.size(); ++i)
                if (dev.ButtonState[i])
                    text += " " + std::to_string(dev.Buttons[i]);
            src.rawText = text + "\n" + HexDump(dev.Report);
            StringCchPrintfA(line, _countof(line), "%u axes, %u hats, %u buttons in the descriptor", (UINT)src.raw.axes.size(), (UINT)src.raw.hats.size(), (UINT)src.raw.buttons.size());
            src.info = line;
            out.push_back(std::move(src));
            continue;
        }
        src.hasPad = !dev.Report.empty();
        src.pad = dev.Pad;
        src.info = dev.Info;
        src.lightbar = dev.Lightbar;
        src.rumble = dev.Rumble;
        if (dev.LightbarSet)
            src.pad.lightbar = IM_COL32(dev.LightbarSent >> 16 & 0xFF, dev.LightbarSent >> 8 & 0xFF, dev.LightbarSent & 0xFF, 255);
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
        ImGui::Text("%s %04X:%04X", DisplayName(dev).c_str(), dev.Vid, dev.Pid);
        ImGui::TextWrapped("%s", dev.Path.c_str());
        ImGui::Text("%s, %u byte reports", dev.Kind.c_str(), dev.ReportLength);
        for (const auto& v : dev.Values)
        {
            if (const char* name = UsageName(v))
                ImGui::Text("%s: %ld (%ld..%ld)", name, v.Raw, v.Min, v.Max);
            else
                ImGui::Text("Page %02X usage %02X: %ld (%ld..%ld)", v.Page, v.Usage, v.Raw, v.Min, v.Max);
        }
        if (dev.Generic)
        {
            ImGui::Text("Buttons:");
            for (size_t i = 0; i < dev.Buttons.size(); ++i)
            {
                ImGui::SameLine();
                if (dev.ButtonState[i])
                    ImGui::Text("%u", dev.Buttons[i]);
                else
                    ImGui::TextDisabled("%u", dev.Buttons[i]);
            }
        }
        if (!dev.Info.empty())
            ImGui::TextUnformatted(dev.Info.c_str());
        for (int i = 0; i < 2 && !dev.Generic; ++i)
        {
            if (dev.Pad.touchDown & (1 << i))
                ImGui::Text("Touch %d: %.3f, %.3f", i, dev.Pad.touch[i][0], dev.Pad.touch[i][1]);
            else
                ImGui::TextDisabled("Touch %d: up", i);
        }
        if (dev.Pad.hasMotion)
        {
            ImGui::TextUnformatted(dev.Calibration.fromPad ? "Motion calibrated from the pad" : "Motion uses nominal scales");
            ImGui::Text("Gyro  %+8.1f %+8.1f %+8.1f deg/s", dev.Pad.gyro[0], dev.Pad.gyro[1], dev.Pad.gyro[2]);
            ImGui::Text("Accel %+8.2f %+8.2f %+8.2f g", dev.Pad.accel[0], dev.Pad.accel[1], dev.Pad.accel[2]);
        }
        ImGui::TextUnformatted(HexDump(dev.Report).c_str());
        ImGui::Separator();
        ImGui::PopID();
    }
    if (s_Devices.empty())
        ImGui::TextDisabled("No HID controllers found");

    ImGui::End();
}

void GD::HID::Init()
{
}

void GD::HID::Shutdown()
{
    for (auto& dev : s_Devices)
    {
        if (!dev->Generic && (dev->RumbleSent[0] || dev->RumbleSent[1]))
        {
            memset(dev->Rumble, 0, sizeof(dev->Rumble));
            WriteOutput(*dev, false, 0, 0, 0);
        }
        Close(*dev);
    }
    s_Devices.clear();
}
