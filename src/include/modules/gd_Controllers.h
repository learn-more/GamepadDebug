// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Merged controller view, drawn from the standard (SDL) gamepad layout
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace GD
{
    // Same order as SDL_GameControllerButton
    enum PadButton
    {
        PB_A, PB_B, PB_X, PB_Y, PB_Back, PB_Guide, PB_Start, PB_LeftStick, PB_RightStick,
        PB_LeftShoulder, PB_RightShoulder, PB_DpadUp, PB_DpadDown, PB_DpadLeft, PB_DpadRight,
        PB_Misc1, PB_Paddle1, PB_Paddle2, PB_Paddle3, PB_Paddle4, PB_Touchpad, PB_Count
    };

    // Sticks -1..1 (Y positive is down, like SDL), triggers 0..1
    enum PadAxis
    {
        PA_LeftX, PA_LeftY, PA_RightX, PA_RightY, PA_LeftTrigger, PA_RightTrigger, PA_Count
    };

    // SDL hat bits
    enum : uint8_t { HAT_UP = 1, HAT_RIGHT = 2, HAT_DOWN = 4, HAT_LEFT = 8 };

    // POV in hundredths of a degree (DirectInput / WinMM) to HAT_* bits
    inline uint8_t PovToHat(uint32_t pov)
    {
        if (pov >= 36000)
            return 0;
        static const uint8_t hats[8] = { HAT_UP, HAT_UP | HAT_RIGHT, HAT_RIGHT, HAT_RIGHT | HAT_DOWN, HAT_DOWN, HAT_DOWN | HAT_LEFT, HAT_LEFT, HAT_LEFT | HAT_UP };
        return hats[((pov + 2250) / 4500) % 8];
    }

    struct PadState
    {
        uint32_t buttons = 0;
        float axes[PA_Count]{};
        uint32_t avail = ~0u;           // controls this source reports
        uint8_t availAxes = 0xFF;
        bool hasTouch = false;          // touchpad fingers reported
        uint8_t touchDown = 0;          // bit per finger
        float touch[2][2]{};            // 0..1 across the touchpad
        bool hasMotion = false;
        float gyro[3]{};                // deg/s, uncalibrated
        float accel[3]{};               // g, uncalibrated
        uint32_t lightbar = 0;          // ImU32 colour we set, 0 when unknown
        bool pressed(PadButton b) const { return (buttons >> b) & 1; }
        int state(PadButton b) const { return (avail >> b) & 1 ? pressed(b) : 2; }   // 0 up, 1 down, 2 not reported
        bool hasAxis(PadAxis a) const { return (availAxes >> a) & 1; }
    };

    // Joystick data in SDL's DirectInput object order, so SDL_GameControllerDB mappings apply
    struct RawInput
    {
        std::vector<float> axes;        // -1..1
        std::vector<uint8_t> buttons;
        std::vector<uint8_t> hats;      // HAT_* bits
    };

    struct PadSource
    {
        const char* backend = "";
        std::string label;              // "XUser 0", "WinMM #1"
        std::string name;               // product name the device reports, if any
        uint16_t vid = 0, pid = 0;
        bool connected = true;
        bool hasPad = false;            // pad is valid (native, or mapped from raw)
        PadState pad;
        RawInput raw;
        std::string info;               // extra line, e.g. battery
        std::string rawText;            // native state, when raw is unused
        float* lightbar = nullptr;      // RGB 0..1 the source can send to the pad
        uint16_t* rumble = nullptr;     // low (left) and high (right) frequency motor, the source sends changes
        std::vector<std::string> notes;
    };

    namespace Controllers
    {
        void Init();
        // Pads are sized to fit maxHeight; returns the window height the cards need
        float RenderFrame(std::vector<PadSource>& sources, float maxHeight);
    }
}
