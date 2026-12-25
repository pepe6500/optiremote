#pragma once
// The panel's part in a temporary share: the button that opens the share window, and the lock.
// A guest moves this PC's mouse, so while one is in control the panel shows no code, link or QR
// and takes no setting. The host refuses the same calls on its own.
#include <windows.h>

namespace panel_ui {

// Sent to the panel right before a request is allowed. The answer is kPanelLocked once its codes are gone.
constexpr UINT lockForShare = WM_APP + 24;
constexpr UINT shareEnded = WM_APP + 25;
constexpr LRESULT kPanelLocked = 0x4F52;

void openShareWindow();
void endShareFromPanel();
void lockPanelForShare();
// False while a status read before the lock would bring the codes back.
bool lockLetsThrough(bool nextIsLocked);

// For the share window, which is another process. False when an open panel did not answer.
void markPanelPort(HWND panel);
bool lockOpenPanel();

} // namespace panel_ui
