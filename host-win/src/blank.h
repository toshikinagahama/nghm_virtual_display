// "Turn the PC screens off" while mirroring: a black, click-through, always-on-top window on every
// monitor that is excluded from screen capture (WDA_EXCLUDEFROMCAPTURE, Windows 10 2004+), so the
// Quest still sees the real desktop. Closing the app removes the windows (nothing persists).
#pragma once
namespace ScreenBlanker {
void blank();
void restore();
}
