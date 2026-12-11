// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Handle & display XInput devices
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include <cstdint>
#include <string>

// Known controller name for a USB VID/PID, or "Unknown Device"
std::string GetDeviceType(uint16_t vendorId, uint16_t productId);

namespace GD::XInput
{
    void RenderFrame();

    void Update(double time);
    void EnumerateDevices();
    void Init();
    void Shutdown();
}
