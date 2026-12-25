#pragma once
#include <windows.h>

namespace panel_ui {
// The list of devices that may use Direct Network, opened from its card. Only the local API can
// change that list; this is its window.
void openDevicesWindow();
void closeDevicesWindow();
// For the message loop: Tab, Space and Esc inside the window.
bool devicesWindowTakes(MSG *msg);
} // namespace panel_ui
