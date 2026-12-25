#pragma once
#include "../core/Settings.h"
#include "HostClient.h"
#include "SoundPlayer.h"
#include <string>
#include <vector>

namespace viewer {

// The commands of the session menu and of the window's system menu. Windows keeps the lowest four bits of those.
enum Command : UINT {
    kMenuFullscreen = 0x1000, kMenuAttention = 0x1010, kMenuStats = 0x1020, kMenuDisconnect = 0x1030,
    kMenuSound = 0x1040, kMenuRemoteSpeaker = 0x1050, kMenuClipboard = 0x1060,
    kMenuBest = 0x1070, kMenuSaver = 0x1080,
    kMenuCodecAuto = 0x1090, kMenuH265 = 0x10A0, kMenuH264 = 0x10B0,
    kMenuFit = 0x10C0, kMenuActual = 0x10D0,
    kMenuSizeHere = 0x10E0, kMenuSizeBefore = 0x10F0,
    kMenuDisplay = 0x1100, // and one more every 0x10
    kMenuAddDisplay = 0x1200, kMenuRemoveDisplay = 0x1210,
    kMenuSize = 0x1300, // and one more every 0x10
};
inline constexpr size_t kMaxMenuDisplays = 16, kMaxMenuSizes = 64;
inline constexpr UINT kMenuEnd = kMenuSize + 0x10 * kMaxMenuSizes;

struct MenuState {
    Settings settings;
    bool connected = false, fullscreen = false, stats = false;
    SoundPlayer::State sound = SoundPlayer::State::Off;
    bool speaker = false;          // the remote PC can silence its own
    bool clipboardRefused = false; // by the host, for this connection
    bool h265 = false, h264 = false; // both sides can
    std::vector<std::wstring> displays;
    size_t display = 0;
    // Of the display that is shown. Sizes are absent as long as the host has not said which it has.
    using Size = HostClient::Size;
    bool resizable = false, canRestore = false, isVirtual = false;
    Size size, here; // here: of the screen this window is on
    std::vector<Size> sizes;
    bool canAdd = false, canRemove = false, changing = false; // a virtual display; changing: one of these is under way
};

void fillMenu(HMENU menu, const MenuState& state, const wchar_t* (*tr)(const wchar_t* ko, const wchar_t* en));

} // namespace viewer
