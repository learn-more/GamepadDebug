// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Handle & display WinMM (joyGetPosEx) joysticks
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>


namespace GD::WinMM
{
    void RenderFrame();

    void Update(double time);
    void EnumerateDevices();
    void Init();
    void Shutdown();
}
