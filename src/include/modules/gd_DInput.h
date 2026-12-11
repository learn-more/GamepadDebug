// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Handle & display DirectInput controllers
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>


#include "modules/gd_Controllers.h"

namespace GD::DInput
{
    void RenderFrame();
    void CollectPads(std::vector<PadSource>& out);

    void Update(double time);
    void EnumerateDevices();
    void Init();
    void Shutdown();
}
