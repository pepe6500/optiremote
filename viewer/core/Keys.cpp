#include "Keys.h"
#include "Wire.h"
#include <array>
#include <string>
#include <utility>

namespace viewer {
namespace {
struct Name { Key key; const char* code; };
// The inverse of scanCode() in windows/host/rtc/Input.cpp.
constexpr Name kNames[] = {
    {0x01, "Escape"}, {0x02, "Digit1"}, {0x03, "Digit2"}, {0x04, "Digit3"}, {0x05, "Digit4"}, {0x06, "Digit5"},
    {0x07, "Digit6"}, {0x08, "Digit7"}, {0x09, "Digit8"}, {0x0A, "Digit9"}, {0x0B, "Digit0"}, {0x0C, "Minus"},
    {0x0D, "Equal"}, {0x0E, "Backspace"}, {0x0F, "Tab"}, {0x10, "KeyQ"}, {0x11, "KeyW"}, {0x12, "KeyE"},
    {0x13, "KeyR"}, {0x14, "KeyT"}, {0x15, "KeyY"}, {0x16, "KeyU"}, {0x17, "KeyI"}, {0x18, "KeyO"}, {0x19, "KeyP"},
    {0x1A, "BracketLeft"}, {0x1B, "BracketRight"}, {0x1C, "Enter"}, {0x1D, "ControlLeft"}, {0x1E, "KeyA"},
    {0x1F, "KeyS"}, {0x20, "KeyD"}, {0x21, "KeyF"}, {0x22, "KeyG"}, {0x23, "KeyH"}, {0x24, "KeyJ"}, {0x25, "KeyK"},
    {0x26, "KeyL"}, {0x27, "Semicolon"}, {0x28, "Quote"}, {0x29, "Backquote"}, {0x2A, "ShiftLeft"},
    {0x2B, "Backslash"}, {0x2C, "KeyZ"}, {0x2D, "KeyX"}, {0x2E, "KeyC"}, {0x2F, "KeyV"}, {0x30, "KeyB"},
    {0x31, "KeyN"}, {0x32, "KeyM"}, {0x33, "Comma"}, {0x34, "Period"}, {0x35, "Slash"}, {0x36, "ShiftRight"},
    {0x37, "NumpadMultiply"}, {0x38, "AltLeft"}, {0x39, "Space"}, {0x3A, "CapsLock"}, {0x3B, "F1"}, {0x3C, "F2"},
    {0x3D, "F3"}, {0x3E, "F4"}, {0x3F, "F5"}, {0x40, "F6"}, {0x41, "F7"}, {0x42, "F8"}, {0x43, "F9"}, {0x44, "F10"},
    {0x45, "Pause"}, {0x46, "ScrollLock"}, {0x47, "Numpad7"}, {0x48, "Numpad8"}, {0x49, "Numpad9"},
    {0x4A, "NumpadSubtract"}, {0x4B, "Numpad4"}, {0x4C, "Numpad5"}, {0x4D, "Numpad6"}, {0x4E, "NumpadAdd"},
    {0x4F, "Numpad1"}, {0x50, "Numpad2"}, {0x51, "Numpad3"}, {0x52, "Numpad0"}, {0x53, "NumpadDecimal"},
    {0x54, "PrintScreen"}, {0x56, "IntlBackslash"}, {0x57, "F11"}, {0x58, "F12"}, {0x59, "NumpadEqual"},
    {0x64, "F13"}, {0x65, "F14"}, {0x66, "F15"}, {0x67, "F16"}, {0x68, "F17"}, {0x69, "F18"}, {0x6A, "F19"},
    {0x6B, "F20"}, {0x6C, "F21"}, {0x6D, "F22"}, {0x6E, "F23"}, {0x70, "KanaMode"}, {0x73, "IntlRo"}, {0x76, "F24"},
    {0x79, "Convert"}, {0x7B, "NonConvert"}, {0x7D, "IntlYen"}, {0x7E, "NumpadComma"},
    {keys::Hanja, "Lang2"}, {keys::Hangul, "Lang1"},
    {0x11C, "NumpadEnter"}, {0x11D, "ControlRight"}, {0x135, "NumpadDivide"}, {0x137, "PrintScreen"},
    {0x138, "AltRight"}, {0x145, "NumLock"}, {0x146, "Pause"}, {0x147, "Home"}, {0x148, "ArrowUp"},
    {0x149, "PageUp"}, {0x14B, "ArrowLeft"}, {0x14D, "ArrowRight"}, {0x14F, "End"}, {0x150, "ArrowDown"},
    {0x151, "PageDown"}, {0x152, "Insert"}, {0x153, "Delete"}, {0x15B, "MetaLeft"}, {0x15C, "MetaRight"},
    {0x15D, "ContextMenu"},
};

const std::array<const char*, kKeys>& table() {
    static const auto all = [] {
        std::array<const char*, kKeys> t{};
        for (const Name& n : kNames) t[n.key] = n.code;
        return t;
    }();
    return all;
}
bool reportsNoRelease(Key key) { return key == keys::Hangul || key == keys::Hanja; }
} // namespace

const char* keyName(Key key) { return key < kKeys ? table()[key] : nullptr; }

uint8_t KeyPolicy::mods() const {
    using namespace keys;
    uint8_t m = 0;
    if (physical_[ShiftLeft] || physical_[ShiftRight]) m |= wire::kShift;
    if (physical_[ControlLeft] || physical_[ControlRight]) m |= wire::kControl;
    if (physical_[AltLeft] || physical_[AltRight]) m |= wire::kAlt;
    if (physical_[MetaLeft] || physical_[MetaRight]) m |= wire::kMeta;
    return m;
}

void KeyPolicy::releaseAll() {
    // Modifiers last, so that the remote PC does not see a bare letter in between.
    for (int pass = 0; pass < 2; ++pass)
        for (Key k = 0; k < kKeys; ++k) {
            using namespace keys;
            const bool modifier = k == ShiftLeft || k == ShiftRight || k == ControlLeft || k == ControlRight ||
                                  k == AltLeft || k == AltRight || k == MetaLeft || k == MetaRight;
            if (!remote_[k] || modifier != (pass == 1)) continue;
            remote_[k] = false;
            sink_.remoteKey(keyName(k), false, false, 0);
        }
}

void KeyPolicy::ignoreHeld() {
    releaseAll();
    ignored_ = physical_;
}

void KeyPolicy::setConnected(bool connected) {
    if (connected_ == connected) return;
    connected_ = connected;
    if (connected) ignored_ |= physical_;
    else ignoreHeld();
}

void KeyPolicy::forgetPressed() {
    releaseAll();
    physical_.reset();
    taken_.reset();
    menuNext_ = false;
}

void KeyPolicy::gainFocus(const std::vector<Key>& held) {
    forgetPressed();
    for (Key k : held) if (k < kKeys && !reportsNoRelease(k)) physical_[k] = true;
    ignored_ = physical_;
}

void KeyPolicy::beginCapture(const std::vector<Key>& held) {
    gainFocus(held);
    captured_ = true;
}

void KeyPolicy::endCapture() {
    if (!captured_) return;
    captured_ = false;
    ignoreHeld();
}

void KeyPolicy::loseFocus() {
    captured_ = false;
    forgetPressed();
    ignored_.reset();
}

bool KeyPolicy::key(Key key, bool down) {
    if (key >= kKeys) return false;
    return down ? press(key) : release(key);
}

bool KeyPolicy::press(Key key) {
    using namespace keys;
    const bool repeat = physical_[key];
    physical_[key] = !reportsNoRelease(key);
    if (ignored_[key]) return captured_ ? taken_[key] : true;
    if (captured_ && repeat && !taken_[key]) return false; // this PC got the press, so it keeps the key until it is let go

    const uint8_t held = mods();
    const bool controlAlt = (held & wire::kControl) && (held & wire::kAlt) && !(held & wire::kMeta);
    if ((key == F || key == S || key == M) && controlAlt && (held & wire::kShift)) {
        taken_[key] = captured_;
        ignoreHeld();
        if (key == F) sink_.toggleFullscreen();
        else if (key == S) sink_.toggleStats();
        else menuNext_ = true;
        return true;
    }
    if (!connected_) return false;
    if (key == End && controlAlt) {
        taken_[key] = captured_;
        ignoreHeld();
        sink_.secureAttention();
        return true;
    }
    if (key == Delete && controlAlt) { // Windows opens its own screen and we never see these keys go up
        ignoreHeld();
        taken_[key] = false;
        return false;
    }
    if (!captured_ && (key == MetaLeft || key == MetaRight ||
                       ((held & wire::kAlt) && (key == Tab || key == Escape || key == F4 || key == Space)))) {
        ignoreHeld();
        return false;
    }
    if (key == Synthetic) { // the remote PC makes up its own
        taken_[key] = captured_;
        return true;
    }
    const char* code = keyName(key);
    if (!code) return false;
    taken_[key] = captured_;
    remote_[key] = !reportsNoRelease(key);
    sink_.remoteKey(code, true, repeat, held);
    if (reportsNoRelease(key)) sink_.remoteKey(code, false, false, held);
    return true;
}

bool KeyPolicy::release(Key key) {
    const bool taken = taken_[key], ignored = ignored_[key], remote = remote_[key];
    physical_[key] = taken_[key] = ignored_[key] = remote_[key] = false;
    if (remote) sink_.remoteKey(keyName(key), false, false, mods());
    if (key == keys::M && std::exchange(menuNext_, false)) sink_.openMenu();
    return captured_ ? taken : (remote || ignored);
}

} // namespace viewer
