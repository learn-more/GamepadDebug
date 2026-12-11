// PROJECT:     Gamepad Debug
// LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
// PURPOSE:     Application interface for the controller font.
// COPYRIGHT:   Copyright 2025 Mark Jansen <mark.jansen@reactos.org>


#define CF_XBOX_DPAD_UP "W"
#define CF_XBOX_DPAD_DOWN "X"
#define CF_XBOX_DPAD_LEFT "A"
#define CF_XBOX_DPAD_RIGHT "D"

#define CF_XBOX_DPAD_UP_LEFT "Q"
#define CF_XBOX_DPAD_UP_RIGHT "E"
#define CF_XBOX_DPAD_DOWN_LEFT "Z"
#define CF_XBOX_DPAD_DOWN_RIGHT "C"
#define CF_XBOX_DPAD "S"

#define CF_XBOX_MENU "m"
#define CF_ICON_XBOX "g"
#define CF_XBOX_VIEW "v"

#define CF_ANALOG_L "<"
#define CF_ANALOG_R ">"

#define CF_XBOX_LEFT_SHOULDER "["
#define CF_XBOX_RIGHT_SHOULDER "]"
#define CF_XBOX_LEFT_TRIGGER "{"
#define CF_XBOX_RIGHT_TRIGGER "}"

#define CF_XBOX_A "a"
#define CF_XBOX_B "b"
#define CF_XBOX_X "x"
#define CF_XBOX_Y "y"


void CF_AddFont(struct ImFontAtlas* atlas);
