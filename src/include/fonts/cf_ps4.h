// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Application interface for the PlayStation controller font.
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>

// Each glyph includes its own ring or pill outline
#define CF_PS_CROSS "x"
#define CF_PS_CIRCLE "c"
#define CF_PS_SQUARE "s"
#define CF_PS_TRIANGLE "t"
#define CF_PS_HOME "h"
#define CF_PS_OPTIONS "o"
#define CF_PS_SHARE "r"
#define CF_PS_L1 "["
#define CF_PS_R1 "]"
#define CF_PS_L2 "{"
#define CF_PS_R2 "}"

void CF_AddFontPS4(struct ImFontAtlas* atlas);
