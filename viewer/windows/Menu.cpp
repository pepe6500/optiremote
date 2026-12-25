#include "Menu.h"

#include <algorithm>

namespace viewer {

void fillMenu(HMENU menu, const MenuState& s, const wchar_t* (*tr)(const wchar_t*, const wchar_t*)) {
    using State = SoundPlayer::State;
    using Video = Settings::Video;
    auto add = [](HMENU to, UINT id, const std::wstring& text, bool checked = false, bool usable = true, bool one = false) {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE | MIIM_FTYPE;
        item.fType = one ? MFT_RADIOCHECK : MFT_STRING;
        item.fState = (checked ? MFS_CHECKED : MFS_UNCHECKED) | (usable ? MFS_ENABLED : MFS_DISABLED);
        item.wID = id;
        item.dwTypeData = const_cast<wchar_t*>(text.c_str());
        InsertMenuItemW(to, UINT(GetMenuItemCount(to)), TRUE, &item);
    };
    auto line = [](HMENU to) { AppendMenuW(to, MF_SEPARATOR, 0, nullptr); };

    std::wstring sound = tr(L"소리", L"Sound");
    if (s.settings.sound && s.sound == State::NoDevice) sound += tr(L" (재생 장치 없음)", L" (no output device)");
    if (s.sound == State::NoDecoder) sound += tr(L" (이 윈도우에 디코더 없음)", L" (this Windows has no decoder)");
    add(menu, kMenuSound, sound, s.settings.sound && s.sound != State::NoDecoder, s.sound != State::NoDecoder);
    add(menu, kMenuRemoteSpeaker, tr(L"원격 PC에서도 소리 내기", L"Sound on the remote PC too"), s.settings.remoteSpeaker || !s.speaker, s.speaker);
    add(menu, kMenuClipboard, s.clipboardRefused ? tr(L"클립보드 공유 (원격 PC가 막음)", L"Share clipboard (refused by the remote PC)") : tr(L"클립보드 공유", L"Share clipboard"),
        s.settings.clipboard && !s.clipboardRefused, !s.clipboardRefused);
    line(menu);

    const HMENU view = CreatePopupMenu();
    add(view, kMenuBest, tr(L"최고 화질", L"Best quality"), !s.settings.dataSaver, true, true);
    add(view, kMenuSaver, tr(L"데이터 절약 (30fps, 3Mbps)", L"Data saver (30 fps, 3 Mbps)"), s.settings.dataSaver, true, true);
    line(view);
    // One that cannot be used is not in use, whatever was chosen for another host.
    const Video codec = (s.settings.codec == Video::H265 && !s.h265) || (s.settings.codec == Video::H264 && !s.h264) ? Video::Auto : s.settings.codec;
    add(view, kMenuCodecAuto, tr(L"코덱 자동", L"Codec: automatic"), codec == Video::Auto, true, true);
    add(view, kMenuH265, L"H.265", codec == Video::H265, s.h265, true);
    add(view, kMenuH264, L"H.264", codec == Video::H264, s.h264, true);
    line(view);
    add(view, kMenuFit, tr(L"창에 맞춤", L"Fit to window"), !s.settings.actualSize, true, true);
    add(view, kMenuActual, tr(L"1:1 (원래 크기)", L"1:1 (actual size)"), s.settings.actualSize, true, true);
    if (s.displays.size() > 1) {
        line(view);
        for (size_t i = 0; i < s.displays.size() && i < kMaxMenuDisplays; ++i) {
            std::wstring name; // from the host: a tab or an ampersand means something in a menu
            for (wchar_t c : s.displays[i]) { if (c == L'&') name += c; name += c < L' ' ? L' ' : c; }
            add(view, kMenuDisplay + UINT(i) * 0x10, name, i == s.display, true, true);
        }
    }
    if (s.resizable) {
        const HMENU sizes = CreatePopupMenu();
        const auto text = [](MenuState::Size size) { return std::to_wstring(size.width) + L"x" + std::to_wstring(size.height); };
        const bool fits = s.isVirtual || std::find(s.sizes.begin(), s.sizes.end(), s.here) != s.sizes.end();
        add(sizes, kMenuSizeHere, tr(L"이 PC의 화면과 같게 (", L"Same as this PC's screen (") + text(s.here) + L")", s.size == s.here, fits && !s.changing);
        add(sizes, kMenuSizeBefore, tr(L"원래 해상도로", L"Back to the original"), false, s.canRestore && !s.changing);
        if (!s.sizes.empty()) line(sizes);
        for (size_t i = 0; i < s.sizes.size() && i < kMaxMenuSizes; ++i) add(sizes, kMenuSize + UINT(i) * 0x10, text(s.sizes[i]), s.sizes[i] == s.size, !s.changing, true);
        line(view);
        AppendMenuW(view, MF_POPUP, UINT_PTR(sizes), tr(L"원격 화면 해상도", L"Remote resolution"));
    }
    if (s.canAdd) add(view, kMenuAddDisplay, tr(L"가상 디스플레이 추가...", L"Add a virtual display..."), false, !s.changing);
    if (s.canRemove) add(view, kMenuRemoveDisplay, tr(L"가상 디스플레이 제거...", L"Remove the virtual display..."), false, !s.changing && s.displays.size() > 1);
    AppendMenuW(menu, MF_POPUP, UINT_PTR(view), tr(L"화면 설정", L"Display"));
    add(menu, kMenuStats, tr(L"성능 지표\tCtrl+Alt+Shift+S", L"Statistics\tCtrl+Alt+Shift+S"), s.stats);
    add(menu, kMenuFullscreen, tr(L"전체 화면\tCtrl+Alt+Shift+F", L"Full screen\tCtrl+Alt+Shift+F"), s.fullscreen);
    line(menu);
    add(menu, kMenuAttention, tr(L"Ctrl+Alt+Del 보내기\tCtrl+Alt+End", L"Send Ctrl+Alt+Del\tCtrl+Alt+End"), false, s.connected);
    add(menu, kMenuDisconnect, tr(L"연결 끊기", L"Disconnect"));
}

} // namespace viewer
