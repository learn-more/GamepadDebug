// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Merged controller view, drawn from the standard (SDL) gamepad layout
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include "gd_win32.h"
#include "gd_log.h"
#include "resource.h"
#include "fonts/cf_xbox_one.h"
#include "modules/gd_Controllers.h"
#include "modules/gd_XInput.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <math.h>
#include <string.h>
#include <unordered_map>

using namespace GD;

// ---- SDL_GameControllerDB ----

struct Binding
{
    char type = 0;          // 'a'xis, 'b'utton, 'h'at, 0 = unbound
    uint8_t index = 0;
    uint8_t hatMask = 0;
    int8_t half = 0;        // input half axis: +1 / -1
    bool invert = false;
    int8_t outHalf = 0;     // output half axis ("+leftx"): +1 / -1
};

struct Mapping
{
    std::string name;
    Binding buttons[PB_Count];
    Binding axes[PA_Count];
    Binding axesOther[PA_Count];    // second half of a "+leftx" / "-leftx" pair
};

static const char* const s_ButtonNames[PB_Count] = {
    "a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick",
    "leftshoulder", "rightshoulder", "dpup", "dpdown", "dpleft", "dpright",
    "misc1", "paddle1", "paddle2", "paddle3", "paddle4", "touchpad",
};
static const char* const s_AxisNames[PA_Count] = {
    "leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger",
};

static std::unordered_map<uint32_t, Mapping> s_Mappings;

static int HexByte(const char* s)
{
    auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1; };
    int hi = nib(s[0]), lo = nib(s[1]);
    return hi < 0 || lo < 0 ? -1 : hi << 4 | lo;
}

static Binding ParseBinding(const char* v, const char* end)
{
    Binding b;
    if (v < end && (*v == '+' || *v == '-'))
        b.half = *v++ == '+' ? 1 : -1;
    if (v >= end)
        return b;
    char type = *v++;
    char* next = nullptr;
    long index = strtol(v, &next, 10);
    if (next == v || index < 0 || index > 255)
        return b;
    if (type == 'h')
    {
        if (*next != '.')
            return b;
        b.hatMask = (uint8_t)strtol(next + 1, &next, 10);
    }
    else if (type != 'a' && type != 'b')
    {
        return b;
    }
    b.invert = next < end && *next == '~';
    b.index = (uint8_t)index;
    b.type = type;
    return b;
}

// guid,name,key:value,...,platform:Windows,
static void ParseMappingLine(const char* line, const char* end)
{
    const char* comma = (const char*)memchr(line, ',', end - line);
    if (!comma || comma - line != 32)
        return;
    // SDL2 GUID: bus, crc, vid, 0, pid, 0, version, 0 (all little endian)
    int v0 = HexByte(line + 8), v1 = HexByte(line + 10), p0 = HexByte(line + 16), p1 = HexByte(line + 18);
    if (v0 < 0 || v1 < 0 || p0 < 0 || p1 < 0)
        return;
    uint32_t key = (uint32_t)(v1 << 8 | v0) << 16 | (p1 << 8 | p0);
    if (key == 0 || s_Mappings.count(key))
        return;

    Mapping m;
    const char* name = comma + 1;
    comma = (const char*)memchr(name, ',', end - name);
    if (!comma)
        return;
    m.name.assign(name, comma);

    for (const char* field = comma + 1; field < end; )
    {
        const char* fend = (const char*)memchr(field, ',', end - field);
        if (!fend)
            fend = end;
        const char* colon = (const char*)memchr(field, ':', fend - field);
        if (colon)
        {
            int8_t outHalf = 0;
            const char* key_begin = field;
            if (*key_begin == '+' || *key_begin == '-')
                outHalf = *key_begin++ == '+' ? 1 : -1;
            size_t len = colon - key_begin;
            Binding b = ParseBinding(colon + 1, fend);
            b.outHalf = outHalf;
            for (int i = 0; i < PB_Count; ++i)
                if (strlen(s_ButtonNames[i]) == len && !memcmp(s_ButtonNames[i], key_begin, len))
                    m.buttons[i] = b;
            for (int i = 0; i < PA_Count; ++i)
            {
                if (strlen(s_AxisNames[i]) == len && !memcmp(s_AxisNames[i], key_begin, len))
                {
                    (outHalf && m.axes[i].type ? m.axesOther[i] : m.axes[i]) = b;
                }
            }
        }
        field = fend + 1;
    }
    s_Mappings.emplace(key, std::move(m));
}

void GD::Controllers::Init()
{
    if (!s_Mappings.empty())
        return;
    HRSRC res = FindResourceW(NULL, MAKEINTRESOURCEW(IDR_GAMECONTROLLERDB), RT_RCDATA);
    HGLOBAL data = res ? LoadResource(NULL, res) : NULL;
    const char* text = data ? (const char*)LockResource(data) : nullptr;
    if (!text)
    {
        GD_Log("SDL_GameControllerDB resource missing\n");
        return;
    }
    const char* end = text + SizeofResource(NULL, res);
    for (const char* line = text; line < end; )
    {
        const char* eol = (const char*)memchr(line, '\n', end - line);
        if (!eol)
            eol = end;
        const char* lend = eol;
        while (lend > line && (lend[-1] == '\r' || lend[-1] == ','))
            --lend;
        if (line < lend && *line != '#')
            ParseMappingLine(line, lend);
        line = eol + 1;
    }
    GD_Log("SDL_GameControllerDB: %u mappings\n", (UINT)s_Mappings.size());
}

static const Mapping* FindMapping(uint16_t vid, uint16_t pid)
{
    auto it = s_Mappings.find((uint32_t)vid << 16 | pid);
    return it == s_Mappings.end() ? nullptr : &it->second;
}

// 0..1 magnitude and -1..1 value of one input
static void ReadBinding(const Binding& b, const RawInput& raw, float& v01, float& vfull)
{
    v01 = 0.f;
    vfull = 0.f;
    if (b.type == 'b')
    {
        v01 = vfull = b.index < raw.buttons.size() && raw.buttons[b.index] ? 1.f : 0.f;
    }
    else if (b.type == 'h')
    {
        v01 = vfull = b.index < raw.hats.size() && (raw.hats[b.index] & b.hatMask) ? 1.f : 0.f;
    }
    else if (b.type == 'a' && b.index < raw.axes.size())
    {
        float v = raw.axes[b.index];
        if (b.invert)
            v = -v;
        if (b.half)
        {
            v01 = ImMax(v * b.half, 0.f) + 0.f;     // + 0 drops -0
            vfull = v01 * 2.f - 1.f;
        }
        else
        {
            v01 = (v + 1.f) * 0.5f;
            vfull = v;
        }
    }
}

static PadState ApplyMapping(const Mapping& m, const RawInput& raw)
{
    PadState pad;
    pad.avail = 0;
    pad.availAxes = 0;
    for (int i = 0; i < PB_Count; ++i)
        pad.avail |= (uint32_t)(m.buttons[i].type != 0) << i;
    for (int i = 0; i < PA_Count; ++i)
        pad.availAxes |= (uint8_t)((m.axes[i].type != 0) << i);
    float v01, vfull;
    for (int i = 0; i < PB_Count; ++i)
    {
        if (!m.buttons[i].type)
            continue;
        ReadBinding(m.buttons[i], raw, v01, vfull);
        // A full axis rests at 0.5
        bool down = m.buttons[i].type == 'a' && !m.buttons[i].half ? v01 > 0.75f : v01 > 0.5f;
        pad.buttons |= (uint32_t)down << i;
    }
    for (int i = 0; i < PA_Count; ++i)
    {
        const Binding& b = m.axes[i];
        if (!b.type)
            continue;
        ReadBinding(b, raw, v01, vfull);
        if (i >= PA_LeftTrigger)
            pad.axes[i] = v01;
        else if (b.outHalf)
        {
            pad.axes[i] = v01 * b.outHalf;
            if (m.axesOther[i].type)
            {
                ReadBinding(m.axesOther[i], raw, v01, vfull);
                pad.axes[i] += v01 * m.axesOther[i].outHalf;
            }
        }
        else
        {
            pad.axes[i] = b.type == 'a' ? vfull : v01;
        }
    }
    return pad;
}

// ---- Drawing ----

namespace
{
    const ImU32 kBodyFill = IM_COL32(28, 42, 61, 255);
    const ImU32 kBodyLine = IM_COL32(58, 80, 112, 255);
    const ImU32 kBtnFill = IM_COL32(20, 23, 28, 255);
    const ImU32 kBtnLine = IM_COL32(63, 85, 116, 255);
    const ImU32 kDim = IM_COL32(170, 182, 198, 255);
    const ImU32 kOnFill = IM_COL32(38, 53, 75, 255);
    const ImU32 kWhite = IM_COL32(242, 245, 249, 255);
    const ImU32 kDeadzone = IM_COL32(90, 111, 142, 255);
    const ImU32 kLightBar = IM_COL32(74, 127, 214, 255);
    const ImU32 kNA = IM_COL32(48, 60, 78, 255);

    // st: 0 up, 1 down, 2 not reported by this source
    ImU32 FillCol(int st) { return st == 1 ? kOnFill : st == 2 ? kBodyFill : kBtnFill; }
    ImU32 LineCol(int st) { return st == 1 ? kWhite : st == 2 ? kNA : kBtnLine; }
    ImU32 TextCol(int st) { return st == 1 ? kWhite : st == 2 ? kNA : kDim; }

    // Design space is 400 x 300
    struct Canvas
    {
        ImDrawList* dl;
        ImVec2 o;
        float s;
        ImVec2 p(float x, float y) const { return ImVec2(o.x + x * s, o.y + y * s); }
        float line(bool on) const { return (on ? 2.5f : 1.5f) * ImMax(s, 0.5f); }
    };

    // Centre one glyph on its ink, not its advance and line height
    void Glyph(ImDrawList* dl, ImFont* font, float size, ImVec2 center, ImU32 col, const char* text)
    {
        const ImFontGlyph* g = font->GetFontBaked(size)->FindGlyph((ImWchar)(unsigned char)text[0]);
        // + 0.5: AddText truncates the position, round it instead
        dl->AddText(font, size, ImVec2(center.x - (g->X0 + g->X1) / 2 + 0.5f, center.y - (g->Y0 + g->Y1) / 2 + 0.5f), col, text, text + 1);
    }

    void Label(const Canvas& c, float x, float y, const char* text, ImU32 col, float align = 0.5f)
    {
        ImFont* font = ImGui::GetFont();
        float size = ImMax(11.f, 16.f * c.s);
        if (text[1] == 0 && align == 0.5f)
            return Glyph(c.dl, font, size, c.p(x, y), col, text);
        ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.f, text);
        ImVec2 pos = c.p(x, y);
        c.dl->AddText(font, size, ImVec2(pos.x - ts.x * align, pos.y - ts.y * 0.5f), col, text);
    }

    void Round(const Canvas& c, float x, float y, float r, int st, const char* label = nullptr)
    {
        c.dl->AddCircleFilled(c.p(x, y), r * c.s, FillCol(st));
        c.dl->AddCircle(c.p(x, y), r * c.s, LineCol(st), 0, c.line(st == 1));
        if (label && c.s > 0.5f)
            Label(c, x, y, label, TextCol(st));
    }

    void Pill(const Canvas& c, float x, float y, float w, float h, float rounding, int st, const char* label = nullptr)
    {
        c.dl->AddRectFilled(c.p(x, y), c.p(x + w, y + h), FillCol(st), rounding * c.s);
        c.dl->AddRect(c.p(x, y), c.p(x + w, y + h), LineCol(st), rounding * c.s, c.line(st == 1));
        if (label && c.s > 0.5f)
            Label(c, x + w / 2, y + h / 2, label, TextCol(st));
    }

    void TriggerBar(const Canvas& c, float x, float y, float value, const char* label, bool labelLeft, bool na)
    {
        c.dl->AddRectFilled(c.p(x, y), c.p(x + 80, y + 10), na ? kBodyFill : kBtnFill, 2 * c.s);
        if (value > 0.f && !na)
            c.dl->AddRectFilled(c.p(x, y), c.p(x + 80 * ImMin(value, 1.f), y + 10), ImGui::GetColorU32(ImGuiCol_PlotHistogram), 2 * c.s);
        c.dl->AddRect(c.p(x, y), c.p(x + 80, y + 10), na ? kNA : kBodyLine, 2 * c.s);
        if (c.s > 0.5f)
            Label(c, labelLeft ? x - 8 : x + 88, y + 5, label, na ? kNA : kDim, labelLeft ? 1.f : 0.f);
    }

    // pts: start point, then (control, control, end) triples
    void Body(const Canvas& c, const float* pts, int count)
    {
        for (int pass = 0; pass < 2; ++pass)
        {
            c.dl->PathLineTo(c.p(pts[0], pts[1]));
            for (int i = 2; i + 5 < count; i += 6)
                c.dl->PathBezierCubicCurveTo(c.p(pts[i], pts[i + 1]), c.p(pts[i + 2], pts[i + 3]), c.p(pts[i + 4], pts[i + 5]));
            c.dl->_Path.pop_back();     // last point repeats the first
            if (pass == 0)
                c.dl->PathFillConcave(kBodyFill);
            else
                c.dl->PathStroke(kBodyLine, 2.f * ImMax(c.s, 0.5f), ImDrawFlags_Closed);
        }
    }

    void Stick(const Canvas& c, float x, float y, float r, float ax, float ay, int click, bool na)
    {
        c.dl->AddCircleFilled(c.p(x, y), r * c.s, FillCol(click));
        c.dl->AddCircle(c.p(x, y), r * c.s, LineCol(click), 0, c.line(click == 1));
        if (na)
            return;
        c.dl->AddCircle(c.p(x, y), r * 0.24f * c.s, kDeadzone, 0, 1.f);
        ax = ImClamp(ax, -1.f, 1.f);
        ay = ImClamp(ay, -1.f, 1.f);
        bool moved = ax * ax + ay * ay > 0.24f * 0.24f;
        float travel = r - 9.f;
        c.dl->AddCircleFilled(c.p(x + ax * travel, y + ay * travel), 9.f * c.s, moved ? kWhite : kDim);
    }

    void Dpad(const Canvas& c, float x, float y, const PadState& pad)
    {
        struct { float x0, y0, x1, y1; PadButton b; } arms[] = {
            { -8, -21, 8, -8, PB_DpadUp }, { -8, 8, 8, 21, PB_DpadDown },
            { -21, -8, -8, 8, PB_DpadLeft }, { 8, -8, 21, 8, PB_DpadRight },
        };
        c.dl->AddRectFilled(c.p(x - 8, y - 8), c.p(x + 8, y + 8), kBtnFill);
        for (const auto& a : arms)
        {
            int st = pad.state(a.b);
            bool on = st == 1;
            c.dl->AddRectFilled(c.p(x + a.x0, y + a.y0), c.p(x + a.x1, y + a.y1), on ? kWhite : FillCol(st), 2 * c.s);
            c.dl->AddRect(c.p(x + a.x0, y + a.y0), c.p(x + a.x1, y + a.y1), on ? kWhite : kBtnLine, 2 * c.s, c.line(false));
        }
    }

    const float kXboxBody[] = {
        200, 44,
        240, 44, 270, 32, 310, 36,      // top dips between the bumpers
        350, 40, 372, 62, 384, 96,
        396, 130, 404, 180, 400, 220,   // right grip outer
        396, 262, 384, 294, 360, 294,   // grip tip
        338, 294, 330, 270, 318, 246,   // grip inner
        306, 224, 296, 212, 282, 206,
        262, 198, 138, 198, 118, 206,   // bottom middle, below sticks and D-pad
        104, 212, 94, 224, 82, 246,
        70, 270, 62, 294, 40, 294,
        16, 294, 4, 262, 0, 220,
        -4, 180, 4, 130, 16, 96,
        28, 62, 50, 40, 90, 36,
        130, 32, 160, 44, 200, 44,
    };
    const float kPlayStationBody[] = {
        200, 44,
        260, 44, 320, 40, 350, 46,      // flat top
        372, 50, 382, 68, 386, 92,      // squarer shoulders
        392, 130, 396, 180, 398, 230,   // right grip outer, long and upright
        400, 272, 392, 298, 368, 298,   // grip tip
        346, 298, 340, 276, 334, 252,   // grip inner
        328, 230, 322, 214, 310, 206,
        290, 196, 110, 196, 90, 206,    // bottom middle
        78, 214, 72, 230, 66, 252,
        60, 276, 54, 298, 32, 298,
        8, 298, 0, 272, 2, 230,
        4, 180, 8, 130, 14, 92,
        18, 68, 28, 50, 50, 46,
        80, 40, 140, 44, 200, 44,
    };

    void DrawXbox(const Canvas& c, const PadState& pad)
    {
        TriggerBar(c, 70, 2, pad.axes[PA_LeftTrigger], "LT", true, !pad.hasAxis(PA_LeftTrigger));
        TriggerBar(c, 250, 2, pad.axes[PA_RightTrigger], "RT", false, !pad.hasAxis(PA_RightTrigger));
        Pill(c, 72, 20, 76, 14, 7, pad.state(PB_LeftShoulder), "LB");
        Pill(c, 252, 20, 76, 14, 7, pad.state(PB_RightShoulder), "RB");
        Body(c, kXboxBody, IM_ARRAYSIZE(kXboxBody));
        Stick(c, 110, 105, 28, pad.axes[PA_LeftX], pad.axes[PA_LeftY], pad.state(PB_LeftStick), !pad.hasAxis(PA_LeftX));
        Stick(c, 245, 165, 28, pad.axes[PA_RightX], pad.axes[PA_RightY], pad.state(PB_RightStick), !pad.hasAxis(PA_RightX));
        Dpad(c, 155, 165, pad);

        int guide = pad.state(PB_Guide);
        Round(c, 200, 72, 13, guide);
        if (c.s > 0.5f)
        {
            Glyph(c.dl, ImGui::GetIO().Fonts->Fonts[1], 20.f * c.s, c.p(200, 72), TextCol(guide), CF_ICON_XBOX);
        }
        Pill(c, 163, 99, 16, 10, 5, pad.state(PB_Back));
        Pill(c, 221, 99, 16, 10, 5, pad.state(PB_Start));
        Round(c, 290, 80, 12, pad.state(PB_Y), "Y");
        Round(c, 266, 104, 12, pad.state(PB_X), "X");
        Round(c, 314, 104, 12, pad.state(PB_B), "B");
        Round(c, 290, 128, 12, pad.state(PB_A), "A");
    }

    void DrawPlayStation(const Canvas& c, const PadState& pad)
    {
        TriggerBar(c, 60, 2, pad.axes[PA_LeftTrigger], "L2", true, !pad.hasAxis(PA_LeftTrigger));
        TriggerBar(c, 260, 2, pad.axes[PA_RightTrigger], "R2", false, !pad.hasAxis(PA_RightTrigger));
        Pill(c, 62, 22, 76, 14, 5, pad.state(PB_LeftShoulder), "L1");
        Pill(c, 262, 22, 76, 14, 5, pad.state(PB_RightShoulder), "R1");
        Body(c, kPlayStationBody, IM_ARRAYSIZE(kPlayStationBody));

        Pill(c, 148, 50, 104, 62, 6, pad.state(PB_Touchpad));
        c.dl->AddRectFilled(c.p(160, 50), c.p(240, 53), kLightBar, 1.5f * c.s);
        Pill(c, 118, 64, 9, 16, 4, pad.state(PB_Back));
        Pill(c, 273, 64, 9, 16, 4, pad.state(PB_Start));
        Dpad(c, 95, 110, pad);

        struct { float x, y; PadButton b; } face[] = {
            { 305, 86, PB_Y }, { 281, 110, PB_X }, { 329, 110, PB_B }, { 305, 134, PB_A },
        };
        for (const auto& f : face)
        {
            int on = pad.state(f.b);
            Round(c, f.x, f.y, 12, on);
            ImU32 col = TextCol(on);
            float th = 1.5f * ImMax(c.s, 0.5f);
            switch (f.b)
            {
            case PB_Y:
                c.dl->AddTriangle(c.p(f.x, f.y - 6), c.p(f.x + 6, f.y + 5), c.p(f.x - 6, f.y + 5), col, th);
                break;
            case PB_X:
                c.dl->AddRect(c.p(f.x - 5, f.y - 5), c.p(f.x + 5, f.y + 5), col, 0.f, th);
                break;
            case PB_B:
                c.dl->AddCircle(c.p(f.x, f.y), 5.5f * c.s, col, 0, th);
                break;
            default:
                c.dl->AddLine(c.p(f.x - 5, f.y - 5), c.p(f.x + 5, f.y + 5), col, th);
                c.dl->AddLine(c.p(f.x + 5, f.y - 5), c.p(f.x - 5, f.y + 5), col, th);
                break;
            }
        }
        Stick(c, 150, 160, 26, pad.axes[PA_LeftX], pad.axes[PA_LeftY], pad.state(PB_LeftStick), !pad.hasAxis(PA_LeftX));
        Stick(c, 250, 160, 26, pad.axes[PA_RightX], pad.axes[PA_RightY], pad.state(PB_RightStick), !pad.hasAxis(PA_RightX));
        Round(c, 200, 140, 9, pad.state(PB_Guide));
    }

    void DrawPad(bool playstation, const PadState& pad, float width)
    {
        Canvas c{ ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), width / 400.f };
        if (playstation)
            DrawPlayStation(c, pad);
        else
            DrawXbox(c, pad);
        ImGui::Dummy(ImVec2(width, 302.f * c.s));
    }

    // No mapping: show what the joystick reports
    void DrawRaw(const RawInput& raw)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float box = 100.f;
        ImVec2 o = ImGui::GetCursorScreenPos();
        if (raw.axes.size() >= 2)
        {
            dl->AddRectFilled(o, o + ImVec2(box, box), kBtnFill, 6.f);
            dl->AddRect(o, o + ImVec2(box, box), kBtnLine, 6.f);
            ImVec2 mid = o + ImVec2(box / 2, box / 2);
            dl->AddLine(ImVec2(mid.x, o.y + 6), ImVec2(mid.x, o.y + box - 6), kBodyLine);
            dl->AddLine(ImVec2(o.x + 6, mid.y), ImVec2(o.x + box - 6, mid.y), kBodyLine);
            ImVec2 dot = mid + ImVec2(ImClamp(raw.axes[0], -1.f, 1.f), ImClamp(raw.axes[1], -1.f, 1.f)) * (box / 2 - 8);
            dl->AddCircleFilled(dot, 7.f, kWhite);
            o.x += box + 12;
        }
        if (!raw.hats.empty())
        {
            const float r = 34.f;
            ImVec2 mid = o + ImVec2(r, box / 2);
            uint8_t hat = raw.hats[0];
            dl->AddCircleFilled(mid, r, kBtnFill);
            dl->AddCircle(mid, r, kBtnLine, 0, 1.5f);
            struct { uint8_t bit; float dx, dy; } dirs[] = { { HAT_UP, 0, -1 }, { HAT_RIGHT, 1, 0 }, { HAT_DOWN, 0, 1 }, { HAT_LEFT, -1, 0 } };
            for (const auto& d : dirs)
            {
                ImVec2 tip = mid + ImVec2(d.dx, d.dy) * (r - 6);
                ImVec2 side(-d.dy * 7, d.dx * 7);
                ImVec2 base = mid + ImVec2(d.dx, d.dy) * (r - 18);
                dl->AddTriangleFilled(tip, base + side, base - side, (hat & d.bit) ? kWhite : kBodyLine);
            }
        }
        ImGui::Dummy(ImVec2(box, box));

        char buf[32];
        for (size_t i = 2; i < raw.axes.size(); ++i)
        {
            sprintf_s(buf, "Axis %u: %+.2f", (UINT)i, raw.axes[i]);
            ImGui::ProgressBar((raw.axes[i] + 1.f) / 2.f, ImVec2(-FLT_MIN, 0), buf);
        }

        float cell = ImGui::GetFrameHeight() * 1.4f;
        float avail = ImGui::GetContentRegionAvail().x;
        int perRow = ImMax(1, (int)(avail / (cell + 4)));
        for (size_t i = 0; i < raw.buttons.size(); ++i)
        {
            if (i % perRow)
                ImGui::SameLine(0, 4);
            ImVec2 p = ImGui::GetCursorScreenPos();
            bool on = raw.buttons[i] != 0;
            ImVec2 q = p + ImVec2(cell, ImGui::GetFrameHeight());
            dl->AddRectFilled(p, q, on ? kOnFill : kBodyFill, 3.f);
            if (on)
                dl->AddRect(p, q, kWhite, 3.f, 2.f);
            sprintf_s(buf, "%u", (UINT)i + 1);
            ImVec2 ts = ImGui::CalcTextSize(buf);
            dl->AddText(p + (q - p - ts) * 0.5f, on ? kWhite : kDim, buf);
            ImGui::Dummy(q - p);
        }
    }

    std::string RawText(const PadSource& src)
    {
        if (!src.rawText.empty())
            return src.rawText;
        std::string text;
        char buf[32];
        for (size_t i = 0; i < src.raw.axes.size(); ++i)
        {
            sprintf_s(buf, "a%u %+.2f  ", (UINT)i, src.raw.axes[i]);
            text += buf;
        }
        text += "\nbuttons down:";
        for (size_t i = 0; i < src.raw.buttons.size(); ++i)
            if (src.raw.buttons[i])
                text += " b" + std::to_string(i);
        for (size_t i = 0; i < src.raw.hats.size(); ++i)
        {
            sprintf_s(buf, "\nh%u 0x%X", (UINT)i, src.raw.hats[i]);
            text += buf;
        }
        return text;
    }

    void PadStats(const PadSource& src, bool playstation)
    {
        const PadState& p = src.pad;
        ImGui::TextDisabled("LS"); ImGui::SameLine(); ImGui::Text("%+.2f, %+.2f", p.axes[PA_LeftX], p.axes[PA_LeftY]);
        ImGui::SameLine(0, 20);
        ImGui::TextDisabled("RS"); ImGui::SameLine(); ImGui::Text("%+.2f, %+.2f", p.axes[PA_RightX], p.axes[PA_RightY]);
        ImGui::TextDisabled(playstation ? "L2" : "LT"); ImGui::SameLine(); ImGui::Text("%.2f", p.axes[PA_LeftTrigger]);
        ImGui::SameLine(0, 20);
        ImGui::TextDisabled(playstation ? "R2" : "RT"); ImGui::SameLine(); ImGui::Text("%.2f", p.axes[PA_RightTrigger]);
        if (!src.info.empty())
        {
            ImGui::SameLine(0, 20);
            ImGui::TextDisabled("%s", src.info.c_str());
        }
    }
}

// ---- Window ----

struct Card
{
    uint32_t key;
    int occurrence = 0;     // nth card with this key
    std::string name;
    std::vector<PadSource*> sources;
};

static bool s_Compact = false;

static bool ToggleButton(const char* label, bool active)
{
    if (active)
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    bool pressed = ImGui::Button(label);
    if (active)
        ImGui::PopStyleColor();
    return pressed;
}

void GD::Controllers::RenderFrame(std::vector<PadSource>& sources)
{
    std::vector<Card> cards;
    std::string disconnected;
    for (size_t i = 0; i < sources.size(); ++i)
    {
        PadSource& src = sources[i];
        if (!src.connected)
        {
            disconnected += disconnected.empty() ? src.label : ", " + src.label;
            continue;
        }
        const Mapping* mapping = src.vid || src.pid ? FindMapping(src.vid, src.pid) : nullptr;
        if (!src.hasPad && mapping)
        {
            src.pad = ApplyMapping(*mapping, src.raw);
            src.hasPad = true;
            const Binding& lt = mapping->axes[PA_LeftTrigger];
            const Binding& rt = mapping->axes[PA_RightTrigger];
            if (lt.type == 'a' && rt.type == 'a' && lt.index == rt.index)
                src.notes.push_back("Triggers share axis " + std::to_string(lt.index) + ": pressing both cancels out");
        }

        // ponytail: identical controllers pair up by order per backend; exact pairing needs device paths
        uint32_t key = src.vid || src.pid ? (uint32_t)src.vid << 16 | src.pid : 0xFFFF0000u + (uint32_t)i;
        Card* card = nullptr;
        for (auto& c : cards)
        {
            if (c.key != key)
                continue;
            bool taken = false;
            for (auto* s : c.sources)
                taken |= !strcmp(s->backend, src.backend);
            if (!taken)
            {
                card = &c;
                break;
            }
        }
        if (!card)
        {
            int occurrence = 0;
            for (const auto& c : cards)
                occurrence += c.key == key;
            cards.push_back({ key, occurrence });
            card = &cards.back();
            std::string known = GetDeviceType(src.vid, src.pid);
            card->name = known != "Unknown Device" ? known : mapping ? mapping->name : src.label;
        }
        card->sources.push_back(&src);
    }

    ImGui::PushStyleColor(ImGuiCol_TitleBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBgActive));
    ImGui::Begin("Controllers", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleColor();

    if (ToggleButton("Large", !s_Compact))
        s_Compact = false;
    ImGui::SameLine(0, 0);
    if (ToggleButton("Compact", s_Compact))
        s_Compact = true;
    if (!disconnected.empty())
    {
        ImGui::SameLine(0, 20);
        ImGui::TextDisabled("Disconnected: %s", disconnected.c_str());
    }
    if (cards.empty())
        ImGui::TextDisabled("No controllers found");

    const ImGuiStyle& style = ImGui::GetStyle();
    float avail = ImGui::GetContentRegionAvail().x;
    float availY = ImGui::GetContentRegionAvail().y;
    float textLines = ImGui::GetTextLineHeightWithSpacing() * 5 + ImGui::GetFrameHeightWithSpacing() * 2 + style.FramePadding.y * 2;
    int cardCount = ImMax((int)cards.size(), 1);

    // Pick the column count that gives the largest drawing within the window
    int columns = 1;
    float width = avail, maxDrawWidth = 140.f;
    if (s_Compact)
    {
        columns = ImClamp((int)((avail + style.ItemSpacing.x) / (300.f + style.ItemSpacing.x)), 1, cardCount);
        width = (float)(int)((avail - style.ItemSpacing.x * (columns - 1)) / columns);
    }
    else
    {
        float best = -1.f;
        for (int cols = 1; cols <= cardCount; ++cols)
        {
            int rows = (cardCount + cols - 1) / cols;
            float w = (float)(int)((avail - style.ItemSpacing.x * (cols - 1)) / cols);
            float rowHeight = (availY - style.ItemSpacing.y * (rows - 1)) / rows;
            float draw = ImMin(w - style.FramePadding.x * 2, (rowHeight - textLines) * 400.f / 302.f);
            if (draw > best + 1.f)
            {
                best = draw;
                columns = cols;
                width = w;
            }
        }
        maxDrawWidth = ImMax(140.f, best);
    }

    for (size_t ci = 0; ci < cards.size(); ++ci)
    {
        Card& card = cards[ci];
        PadSource& first = *card.sources[0];
        bool playstation = IsPlayStationDevice(first.vid, first.pid);
        if (ci % columns)
            ImGui::SameLine();
        // Stable across hotplug, so a card keeps its own selected tab
        ImGui::PushID((int)card.key);
        ImGui::PushID(card.occurrence);

        if (s_Compact)
        {
            ImGui::BeginChild("card", ImVec2(width, ImGui::GetTextLineHeightWithSpacing() * 3.5f), ImGuiChildFlags_FrameStyle, ImGuiWindowFlags_NoScrollbar);
            ImVec2 start = ImGui::GetCursorPos();
            const PadSource* shown = nullptr;
            for (auto* s : card.sources)
                if (s->hasPad && !shown)
                    shown = s;
            float mini = 84.f;
            if (shown)
                DrawPad(playstation, shown->pad, mini);
            ImGui::SetCursorPos(ImVec2(start.x + mini + style.ItemSpacing.x, start.y));
            ImGui::BeginGroup();
            ImGui::TextUnformatted(card.name.c_str());
            for (auto* s : card.sources)
            {
                ImGui::TextDisabled("%s", s == card.sources[0] ? s->label.c_str() : s->backend);
                ImGui::SameLine();
            }
            ImGui::NewLine();
            ImGui::EndGroup();
            ImGui::EndChild();
            ImGui::PopID();
            ImGui::PopID();
            continue;
        }

        ImGui::BeginChild("card", ImVec2(width, 0), ImGuiChildFlags_FrameStyle | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar);
        ImGui::TextUnformatted(card.name.c_str());
        if (first.vid || first.pid)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%04X:%04X", first.vid, first.pid);
        }

        const PadSource* selected = card.sources[0];
        if (ImGui::BeginTabBar("sources"))
        {
            for (auto* s : card.sources)
            {
                char tab[96];
                sprintf_s(tab, "%s###%s", s->label.c_str(), s->backend);
                if (ImGui::BeginTabItem(tab))
                {
                    selected = s;
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }

        float inner = ImGui::GetContentRegionAvail().x;
        float drawWidth = ImMin(inner, maxDrawWidth);
        if (selected->hasPad)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (inner - drawWidth) / 2);
            DrawPad(playstation, selected->pad, drawWidth);
            PadStats(*selected, playstation);

            std::string missing;
            for (int b = 0; b <= PB_DpadRight; ++b)
                if (selected->pad.state((PadButton)b) == 2)
                    missing += missing.empty() ? s_ButtonNames[b] : std::string(", ") + s_ButtonNames[b];
            for (int a = 0; a < PA_Count; ++a)
                if (!selected->pad.hasAxis((PadAxis)a))
                    missing += missing.empty() ? s_AxisNames[a] : std::string(", ") + s_AxisNames[a];
            if (playstation && selected->pad.state(PB_Touchpad) == 2)
                missing += missing.empty() ? "touchpad" : ", touchpad";
            if (!missing.empty())
                ImGui::TextWrapped("Not reported: %s", missing.c_str());
        }
        else
        {
            DrawRaw(selected->raw);
            ImGui::TextDisabled("No SDL_GameControllerDB mapping for this device");
            if (!selected->info.empty())
                ImGui::TextWrapped("%s", selected->info.c_str());
        }
        for (const auto& note : selected->notes)
            ImGui::TextWrapped("%s", note.c_str());
        if (ImGui::TreeNode("Raw input"))
        {
            ImGui::TextWrapped("%s", RawText(*selected).c_str());
            ImGui::TreePop();
        }
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::PopID();
    }

    ImGui::End();
}
