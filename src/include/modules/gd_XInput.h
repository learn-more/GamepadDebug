// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Handle & display XInput devices
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include <cstdint>
#include <string>

#include "modules/gd_Controllers.h"

// Known controller name for a USB VID/PID, or "Unknown Device"
std::string GetDeviceType(uint16_t vendorId, uint16_t productId);
bool IsPlayStationDevice(uint16_t vendorId, uint16_t productId);

namespace GD::XInput
{
    void RenderFrame();
    void CollectPads(std::vector<PadSource>& out);

    void Update(double time);
    void EnumerateDevices();
    void Init();
    void Shutdown();
}
