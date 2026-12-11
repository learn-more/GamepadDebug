// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Merged controller view, drawn from the standard (SDL) gamepad layout
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

#include "gd_win32.h"
#include "gd_log.h"
#include "resource.h"
#include "fonts/cf_xbox_one.h"
#include "fonts/cf_ps4.h"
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
    void SignedBar(float value, float range, const char* fmt, float width);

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

        // Buttons are laid out in a 400 x 212 space; the bodies are squeezed so only x 40..360 is drawn
    const float kPadLeft = 40.f;
    const float kPadWidth = 320.f;
    const float kPadHeight = 214.f;

    struct Canvas
    {
        ImDrawList* dl;
        ImVec2 o;
        float s;
        ImVec2 p(float x, float y) const { return ImVec2(o.x + (x - kPadLeft) * s, o.y + y * s); }
        float line(bool on) const { return (on ? 2.5f : 1.5f) * ImMax(s, 0.5f); }
    };

    // Centre one glyph on its ink, not its advance and line height
    void Glyph(ImDrawList* dl, ImFont* font, float size, ImVec2 center, ImU32 col, const char* text)
    {
        const ImFontGlyph* g = font->GetFontBaked(size)->FindGlyph((ImWchar)(unsigned char)text[0]);
        // + 0.5: AddText truncates the position, round it instead
        dl->AddText(font, size, ImVec2(center.x - (g->X0 + g->X1) / 2 + 0.5f, center.y - (g->Y0 + g->Y1) / 2 + 0.5f), col, text, text + 1);
    }

    // units: font size in design units
    void Label(const Canvas& c, float x, float y, const char* text, ImU32 col, float align = 0.5f, float units = 16.f)
    {
        ImFont* font = ImGui::GetFont();
        float size = ImMax(10.f, units * c.s);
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
            Label(c, x, y, label, TextCol(st), 0.5f, r * 1.4f);
    }

    // Outline as two fills: a thick stroke on a tiny rounded rect folds over itself
    void OutlinedRect(const Canvas& c, ImVec2 a, ImVec2 b, ImU32 fill, ImU32 line, float rounding, float th)
    {
        rounding = ImMin(rounding, ImMin(b.x - a.x, b.y - a.y) / 2);
        c.dl->AddRectFilled(a, b, line, rounding);
        c.dl->AddRectFilled(a + ImVec2(th, th), b - ImVec2(th, th), fill, ImMax(rounding - th, 0.f));
    }

    // Controller font glyph that brings its own outline, scaled so its ink is h design units tall
    void FontGlyph(const Canvas& c, int fontIndex, float x, float y, float h, int st, const char* ch)
    {
        ImFont* font = ImGui::GetIO().Fonts->Fonts[fontIndex];
        // Glyph boxes round out to whole pixels; measure big so that error is tiny
        const ImFontGlyph* g = font->GetFontBaked(128.f)->FindGlyph((ImWchar)ch[0]);
        float size = 128.f * h * c.s / ImMax(g->Y1 - g->Y0, 1.f);
        Glyph(c.dl, font, size, c.p(x, y), TextCol(st), ch);
    }

    // Glyph with no ring to thicken: pressed draws it white and faux bold
    void FontShape(const Canvas& c, int fontIndex, float x, float y, float h, int st, const char* ch)
    {
        FontGlyph(c, fontIndex, x, y, h, st, ch);
        if (st != 1)
            return;
        float d = 0.6f * ImMax(c.s, 0.5f) / c.s;
        FontGlyph(c, fontIndex, x - d, y, h, st, ch);
        FontGlyph(c, fontIndex, x + d, y, h, st, ch);
        FontGlyph(c, fontIndex, x, y - d, h, st, ch);
        FontGlyph(c, fontIndex, x, y + d, h, st, ch);
    }

    // The font has one glyph per hat direction, the pressed arms filled in
    void FontDpad(const Canvas& c, int fontIndex, float x, float y, float h, const PadState& pad, const char* glyphs)
    {
        bool u = pad.pressed(PB_DpadUp), d = pad.pressed(PB_DpadDown), l = pad.pressed(PB_DpadLeft), r = pad.pressed(PB_DpadRight);
        // glyphs: neutral, up, down, left, right, up-left, up-right, down-left, down-right
        int i = u && l ? 5 : u && r ? 6 : d && l ? 7 : d && r ? 8 : u ? 1 : d ? 2 : l ? 3 : r ? 4 : 0;
        char ch[2] = { glyphs[i], 0 };
        FontGlyph(c, fontIndex, x, y, h, i ? 1 : pad.state(PB_DpadUp), ch);
    }

    // Pressed: a thick ring centred on the glyph's thin one
    void FontRound(const Canvas& c, int fontIndex, float x, float y, float r, int st, const char* ch)
    {
        c.dl->AddCircleFilled(c.p(x, y), r * c.s, FillCol(st));
        FontGlyph(c, fontIndex, x, y, r * 2, st, ch);
        if (st == 1)
            c.dl->AddCircle(c.p(x, y), r * c.s, kWhite, 0, c.line(true));
    }

    void FontPill(const Canvas& c, int fontIndex, float x, float y, float w, float h, int st, const char* ch)
    {
        float rounding = w / 2 * c.s;
        if (st == 1)
            OutlinedRect(c, c.p(x, y), c.p(x + w, y + h), FillCol(st), kWhite, rounding, ImMin(c.line(true), w * c.s * 0.18f));   // leave room for the letter
        else
            c.dl->AddRectFilled(c.p(x, y), c.p(x + w, y + h), FillCol(st), rounding);
        FontGlyph(c, fontIndex, x + w / 2, y + h / 2, h, st, ch);
    }

    void Pill(const Canvas& c, float x, float y, float w, float h, float rounding, int st, const char* label = nullptr)
    {
        OutlinedRect(c, c.p(x, y), c.p(x + w, y + h), FillCol(st), LineCol(st), rounding * c.s, c.line(st == 1));
        if (label && c.s > 0.5f)
            Label(c, x + w / 2, y + h / 2, label, TextCol(st), 0.5f, h * 0.9f);
    }

    void TriggerBar(const Canvas& c, float x, float y, float w, float h, float value, int fontIndex, const char* glyph, bool labelLeft, bool na)
    {
        float rounding = h / 2 * c.s;
        c.dl->AddRectFilled(c.p(x, y), c.p(x + w, y + h), na ? kBodyFill : kBtnFill, rounding);
        if (value > 0.f && !na)
            c.dl->AddRectFilled(c.p(x, y), c.p(x + w * ImMin(value, 1.f), y + h), ImGui::GetColorU32(ImGuiCol_PlotHistogram), rounding);
        c.dl->AddRect(c.p(x, y), c.p(x + w, y + h), na ? kNA : kBodyLine, rounding);
        // Lit past XInput's trigger threshold
        int st = na ? 2 : value > 30.f / 255.f ? 1 : 0;
        FontShape(c, fontIndex, labelLeft ? x - 12 : x + w + 12, y + h / 2, 15, st, glyph);
    }

    // pts: start point, then (control, control, end) triples; narrow squeezes x towards the centre
    void Body(const Canvas& c, const float* pts, int count, float narrow)
    {
        auto q = [&](int i) { return c.p(200.f + (pts[i] - 200.f) * narrow, pts[i + 1]); };
        for (int pass = 0; pass < 2; ++pass)
        {
            c.dl->PathLineTo(q(0));
            for (int i = 2; i + 5 < count; i += 6)
                c.dl->PathBezierCubicCurveTo(q(i), q(i + 2), q(i + 4));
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
        float dot = r * 0.33f;
        c.dl->AddCircleFilled(c.p(x + ax * (r - dot), y + ay * (r - dot)), dot * c.s, moved ? kWhite : kDim);
    }

    const float kXboxBody[] = {
        200, 44,
        240, 44, 270, 32, 310, 36,      // top dips between the bumpers
        350, 40, 372, 62, 384, 96,
        394, 124, 398, 160, 394, 186,   // right grip outer
        390, 206, 366, 212, 350, 200,   // grip tip
        338, 190, 326, 172, 300, 166,   // grip inner
        262, 160, 138, 160, 100, 166,   // bottom middle
        74, 172, 62, 190, 50, 200,
        34, 212, 10, 206, 6, 186,
        2, 160, 6, 124, 16, 96,
        28, 62, 50, 40, 90, 36,
        130, 32, 160, 44, 200, 44,
    };
    const float kPlayStationBody[] = {
        200, 44,
        250, 44, 300, 42, 330, 46,      // flat top
        368, 52, 386, 74, 388, 104,     // rounded shoulder
        394, 134, 396, 164, 394, 188,   // right grip outer
        392, 208, 366, 214, 352, 202,   // grip tip
        340, 192, 330, 176, 310, 170,   // grip inner
        286, 164, 114, 164, 90, 170,    // bottom middle
        70, 176, 60, 192, 48, 202,
        34, 214, 8, 208, 6, 188,
        4, 164, 6, 134, 12, 104,
        14, 74, 32, 52, 70, 46,
        100, 42, 150, 44, 200, 44,
    };

    void DrawXbox(const Canvas& c, const PadState& pad)
    {
        TriggerBar(c, 100, 4, 56, 9, pad.axes[PA_LeftTrigger], 1, CF_XBOX_LEFT_TRIGGER, true, !pad.hasAxis(PA_LeftTrigger));
        TriggerBar(c, 244, 4, 56, 9, pad.axes[PA_RightTrigger], 1, CF_XBOX_RIGHT_TRIGGER, false, !pad.hasAxis(PA_RightTrigger));
        FontShape(c, 1, 128, 24, 18, pad.state(PB_LeftShoulder), CF_XBOX_LEFT_SHOULDER);
        FontShape(c, 1, 272, 24, 18, pad.state(PB_RightShoulder), CF_XBOX_RIGHT_SHOULDER);
        Body(c, kXboxBody, IM_ARRAYSIZE(kXboxBody), 0.75f);
        Stick(c, 110, 96, 24, pad.axes[PA_LeftX], pad.axes[PA_LeftY], pad.state(PB_LeftStick), !pad.hasAxis(PA_LeftX));
        Stick(c, 250, 132, 24, pad.axes[PA_RightX], pad.axes[PA_RightY], pad.state(PB_RightStick), !pad.hasAxis(PA_RightX));
        FontDpad(c, 1, 152, 132, 40, pad, "SWXADQEZC");

        int guide = pad.state(PB_Guide);
        Round(c, 200, 66, 11, guide);
        if (c.s > 0.5f)
            Glyph(c.dl, ImGui::GetIO().Fonts->Fonts[1], 17.f * c.s, c.p(200, 66), TextCol(guide), CF_ICON_XBOX);
        Pill(c, 161, 88, 14, 8, 4, pad.state(PB_Back));
        Pill(c, 225, 88, 14, 8, 4, pad.state(PB_Start));
        FontRound(c, 1, 290, 75, 10, pad.state(PB_Y), CF_XBOX_Y);
        FontRound(c, 1, 269, 96, 10, pad.state(PB_X), CF_XBOX_X);
        FontRound(c, 1, 311, 96, 10, pad.state(PB_B), CF_XBOX_B);
        FontRound(c, 1, 290, 117, 10, pad.state(PB_A), CF_XBOX_A);
    }

    void DrawPlayStation(const Canvas& c, const PadState& pad)
    {
        TriggerBar(c, 92, 4, 56, 9, pad.axes[PA_LeftTrigger], 2, CF_PS_L2, true, !pad.hasAxis(PA_LeftTrigger));
        TriggerBar(c, 252, 4, 56, 9, pad.axes[PA_RightTrigger], 2, CF_PS_R2, false, !pad.hasAxis(PA_RightTrigger));
        FontShape(c, 2, 120, 27, 18, pad.state(PB_LeftShoulder), CF_PS_L1);
        FontShape(c, 2, 280, 27, 18, pad.state(PB_RightShoulder), CF_PS_R1);
        Body(c, kPlayStationBody, IM_ARRAYSIZE(kPlayStationBody), 0.8f);

        Pill(c, 150, 50, 100, 50, 6, pad.state(PB_Touchpad));
        c.dl->AddRectFilled(c.p(162, 50), c.p(238, 53), pad.lightbar ? pad.lightbar : kLightBar, 1.5f * c.s);
        for (int i = 0; i < 2; ++i)
            if (pad.touchDown & (1 << i))
                c.dl->AddCircleFilled(c.p(154 + pad.touch[i][0] * 92, 54 + pad.touch[i][1] * 42), 4.f * c.s, kWhite);
        FontPill(c, 2, 120, 58, 8, 14, pad.state(PB_Back), CF_PS_SHARE);
        FontPill(c, 2, 272, 58, 8, 14, pad.state(PB_Start), CF_PS_OPTIONS);
        FontDpad(c, 2, 92, 100, 38, pad, "SWXADQEZC");

        const float sp = 21, r = 10;
        struct { float x, y; PadButton b; const char* ch; } face[] = {
            { 308, 100 - sp, PB_Y, CF_PS_TRIANGLE }, { 308 - sp, 100, PB_X, CF_PS_SQUARE },
            { 308 + sp, 100, PB_B, CF_PS_CIRCLE }, { 308, 100 + sp, PB_A, CF_PS_CROSS },
        };
        for (const auto& f : face)
            FontRound(c, 2, f.x, f.y, r, pad.state(f.b), f.ch);
        Stick(c, 152, 138, 22, pad.axes[PA_LeftX], pad.axes[PA_LeftY], pad.state(PB_LeftStick), !pad.hasAxis(PA_LeftX));
        Stick(c, 248, 138, 22, pad.axes[PA_RightX], pad.axes[PA_RightY], pad.state(PB_RightStick), !pad.hasAxis(PA_RightX));
        FontRound(c, 2, 200, 122, 9, pad.state(PB_Guide), CF_PS_HOME);
    }

    // Hold a grip to run that side's motor
    void RumbleGrips(const Canvas& c, float narrow, uint16_t* rumble)
    {
        for (int i = 0; i < 2; ++i)
        {
            ImVec2 mid = c.p(200.f + (i ? 160.f : -160.f) * narrow, 184);
            float r = 20 * c.s;
            ImGui::SetCursorScreenPos(ImVec2(mid.x - r, mid.y - r));
            ImGui::PushID(i);
            ImGui::InvisibleButton("rumble", ImVec2(r * 2, r * 2));
            ImGui::PopID();
            bool held = ImGui::IsItemActive();
            bool hovered = ImGui::IsItemHovered();
            rumble[i] = held ? 0xFFFF : 0;
            if (hovered || held)
            {
                ImGui::SetTooltip(i ? "Hold for the high frequency (right) motor" : "Hold for the low frequency (left) motor");
                c.dl->AddCircle(mid, r, held ? kWhite : kBtnLine, 0, c.line(held));
            }
            // Waves to the outside of the grip, faint until hovered
            ImU32 col = held || hovered ? kWhite : kDim;
            for (int k = 1; k <= 3; ++k)
            {
                float a = i ? 0.f : IM_PI;
                c.dl->PathArcTo(mid, r * k / 4.f, a - 0.7f, a + 0.7f, 8);
                c.dl->PathStroke(col, c.line(held));
            }
        }
    }

    void DrawPad(bool playstation, const PadState& pad, float width, uint16_t* rumble = nullptr)
    {
        Canvas c{ ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), width / kPadWidth };
        if (playstation)
            DrawPlayStation(c, pad);
        else
            DrawXbox(c, pad);
        if (rumble)
        {
            RumbleGrips(c, playstation ? 0.8f : 0.75f, rumble);
            ImGui::SetCursorScreenPos(c.o);
        }
        ImGui::Dummy(ImVec2(width, kPadHeight * c.s));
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
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Axis %u", (UINT)i);
            ImGui::SameLine();
            SignedBar(raw.axes[i], 1.f, "%+.2f", ImGui::GetContentRegionAvail().x);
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

    // Bar filled from the centre towards value / range, with the value written on it
    void SignedBar(float value, float range, const char* fmt, float width)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 a = ImGui::GetCursorScreenPos();
        ImVec2 b(a.x + width, a.y + ImGui::GetFrameHeight());
        float mid = (float)(int)((a.x + b.x) / 2);
        float end = mid + ImClamp(value / range, -1.f, 1.f) * (b.x - a.x) / 2;
        dl->AddRectFilled(a, b, kBtnFill, ImGui::GetStyle().FrameRounding);     // cards already use FrameBg
        dl->AddRectFilled(ImVec2(ImMin(mid, end), a.y), ImVec2(ImMax(mid, end), b.y), ImGui::GetColorU32(ImGuiCol_PlotHistogram));
        dl->AddLine(ImVec2(mid, a.y), ImVec2(mid, b.y), kBodyLine);
        char text[32];
        snprintf(text, sizeof(text), fmt, value);
        ImVec2 ts = ImGui::CalcTextSize(text);
        ImVec2 tp((float)(int)(mid - ts.x / 2), (float)(int)(a.y + (b.y - a.y - ts.y) / 2));
        dl->AddText(tp + ImVec2(1, 1), IM_COL32(0, 0, 0, 220), text);     // shadow, readable over the fill
        dl->AddText(tp, ImGui::GetColorU32(ImGuiCol_Text), text);
        ImGui::Dummy(ImVec2(width, b.y - a.y));
    }

    // Gyro and accelerometer as signed bars per axis, plus a level showing where gravity points
    void MotionView(const PadState& p)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        float labelW = ImGui::CalcTextSize("Accel").x + style.ItemSpacing.x;
        float level = ImGui::GetFrameHeight() * 2 + style.ItemSpacing.y;
        float barW = ImMax((ImMin(ImGui::GetContentRegionAvail().x, 360.f) - labelW - style.ItemSpacing.x * 2) / 3, 30.f);

        const char* names[] = { "Gyro", "Accel" };
        for (int row = 0; row < 2; ++row)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", names[row]);
            for (int i = 0; i < 3; ++i)
            {
                ImGui::SameLine(i ? 0.f : labelW);
                if (row == 0)
                    SignedBar(p.gyro[i], 360.f, "%+.0f", barW);     // deg/s
                else
                    SignedBar(p.accel[i], 2.f, "%+.2f", barW);      // g
            }
        }

        // Flat pad: gravity along Y, dot in the middle; tilting moves it along X and Z
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Tilt");
        ImGui::SameLine(labelW);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetCursorScreenPos();
        float r = level / 2;
        ImVec2 c(o.x + r, o.y + r);
        dl->AddCircleFilled(c, r, kBtnFill);
        dl->AddCircle(c, r * 0.5f, kBodyLine);
        float x = ImClamp(p.accel[0], -1.f, 1.f), z = ImClamp(p.accel[2], -1.f, 1.f);
        dl->AddCircleFilled(ImVec2(c.x + x * (r - 4), c.y + z * (r - 4)), 4.f, ImGui::GetColorU32(ImGuiCol_PlotHistogram));
        ImGui::Dummy(ImVec2(level, level));
    }

    // column: one value per line, for the stats beside the drawing
    void PadStats(const PadSource& src, bool playstation, bool column)
    {
        const PadState& p = src.pad;
        auto next = [column]() { if (!column) ImGui::SameLine(0, 20); };
        ImGui::TextDisabled("LS"); ImGui::SameLine(); ImGui::Text("%+.2f, %+.2f", p.axes[PA_LeftX], p.axes[PA_LeftY]);
        next();
        ImGui::TextDisabled("RS"); ImGui::SameLine(); ImGui::Text("%+.2f, %+.2f", p.axes[PA_RightX], p.axes[PA_RightY]);
        ImGui::TextDisabled(playstation ? "L2" : "LT"); ImGui::SameLine(); ImGui::Text("%.2f", p.axes[PA_LeftTrigger]);
        ImGui::SameLine(0, 20);
        ImGui::TextDisabled(playstation ? "R2" : "RT"); ImGui::SameLine(); ImGui::Text("%.2f", p.axes[PA_RightTrigger]);
        if (!src.info.empty())
        {
            next();
            ImGui::TextDisabled("%s", src.info.c_str());
        }
        if (p.hasMotion)
            MotionView(p);
        if (p.hasTouch)
        {
            ImGui::TextDisabled("Touch");
            for (int i = 0; i < 2; ++i)
            {
                ImGui::SameLine();
                if (p.touchDown & (1 << i))
                    ImGui::Text("%.2f, %.2f", p.touch[i][0], p.touch[i][1]);
                else
                    ImGui::TextDisabled("up");
            }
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

float GD::Controllers::RenderFrame(std::vector<PadSource>& sources, float maxHeight)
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
            card->name = known != "Unknown Device" ? known : mapping ? mapping->name : "";
        }
        if (card->name.empty())
            card->name = src.name;
        card->sources.push_back(&src);
    }
    for (auto& c : cards)
        if (c.name.empty())
            c.name = "Unknown Device";

    ImGui::PushStyleColor(ImGuiCol_TitleBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBgActive));
    // No scrollbar: its width would change the layout, which changes the height, which toggles the scrollbar
    ImGui::Begin("Controllers", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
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
    // Lay out against the largest height we may get, then report what was used, so the size cannot feed back
    float availY = maxHeight - ImGui::GetCursorPosY() - style.WindowPadding.y;
    const float natural = ImGui::GetFontSize() * 30.f;     // past this the drawing only costs space
    float header = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() + style.FramePadding.y * 2 + style.ItemSpacing.y;
    float below = ImGui::GetTextLineHeightWithSpacing() * 4;   // stats, raw input, a note
    const float sideMin = 240.f;                                // stats column beside the drawing
    const float aspect = kPadWidth / kPadHeight;
    int cardCount = ImMax((int)cards.size(), 1);

    // Pick the column count and stats placement that give the largest drawing within the window
    int columns = 1;
    bool beside = false;
    float width = avail, maxDrawWidth = 140.f;
    if (s_Compact)
    {
        columns = ImClamp((int)((avail + style.ItemSpacing.x) / (300.f + style.ItemSpacing.x)), 1, cardCount);
        width = (float)(int)((avail - style.ItemSpacing.x * (columns - 1)) / columns);
    }
    else
    {
        float best = -1.f, bestTotal = FLT_MAX;
        for (int cols = 1; cols <= cardCount; ++cols)
        {
            int rows = (cardCount + cols - 1) / cols;
            float w = (float)(int)((avail - style.ItemSpacing.x * (cols - 1)) / cols);
            float rowHeight = (availY - style.ItemSpacing.y * (rows - 1)) / rows;
            float inner = w - style.FramePadding.x * 2;
            float stacked = ImMin(inner, (rowHeight - header - below) * aspect);
            float side = ImMin(ImMin(inner - sideMin - style.ItemSpacing.x, inner * 0.62f), (rowHeight - header) * aspect);
            stacked = ImMin(stacked, natural);
            side = ImMin(side, natural);
            float draw = ImMax(stacked, side);
            bool sideBySide = side >= stacked - 1.f;    // same size: beside is shorter
            float total = rows * (header + draw / aspect + (sideBySide ? 0.f : below));
            // Largest drawing first, then the least height
            if (draw > best + 1.f || (draw > best - 1.f && total < bestTotal))
            {
                best = draw;
                bestTotal = total;
                columns = cols;
                width = w;
                beside = sideBySide;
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
            if (beside)
            {
                DrawPad(playstation, selected->pad, drawWidth, selected->rumble);
                ImGui::SameLine();
                ImGui::BeginGroup();
            }
            else
            {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (inner - drawWidth) / 2);
                DrawPad(playstation, selected->pad, drawWidth, selected->rumble);
            }
            PadStats(*selected, playstation, beside);
            if (selected->lightbar)
                ImGui::ColorEdit3("Lightbar", selected->lightbar, ImGuiColorEditFlags_NoInputs);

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
        if (beside && selected->hasPad)
            ImGui::EndGroup();
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::PopID();
    }

    float used = ImGui::GetCursorPosY() - style.ItemSpacing.y + style.WindowPadding.y;
    ImGui::End();
    return used;
}
