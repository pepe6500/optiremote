#pragma once
#include <bitset>
#include <cstdint>
#include <vector>

namespace viewer {

// A physical key: the PC scan code, plus 0x100 when it carries the E0 prefix.
using Key = uint16_t;
inline constexpr size_t kKeys = 0x200;
namespace keys {
inline constexpr Key Escape = 0x01, Tab = 0x0F, F = 0x21, M = 0x32, S = 0x1F, Space = 0x39, F4 = 0x3E, End = 0x14F, Delete = 0x153,
                     ControlLeft = 0x1D, ControlRight = 0x11D, ShiftLeft = 0x2A, ShiftRight = 0x36,
                     AltLeft = 0x38, AltRight = 0x138, MetaLeft = 0x15B, MetaRight = 0x15C,
                     Hangul = 0xF2, Hanja = 0xF1, // Korean keys that report a press but never a release
                     Synthetic = 0x1FF;           // modifier presses Windows makes up, such as the Ctrl of AltGr
}
// The KeyboardEvent.code name a host expects, or nullptr for a key it does not know.
const char* keyName(Key key);

// What the remote PC and the window are told to do.
class KeySink {
public:
    virtual void remoteKey(const char* code, bool down, bool repeat, uint8_t mods) = 0;
    virtual void secureAttention() = 0;  // Ctrl+Alt+Del on the remote PC
    virtual void toggleFullscreen() = 0;
    virtual void toggleStats() = 0;
    virtual void openMenu() = 0;

protected:
    ~KeySink() = default;
};

// Decides where each key goes. It knows nothing of hooks or windows, so every combination can be tested directly.
//
// Captured (full screen, in front, connected): everything goes to the remote PC and nothing to this one, except
//   Ctrl+Alt+Shift+F  leaves full screen. Works whether or not anything is connected.
//   Ctrl+Alt+Shift+S  shows or hides the statistics. Works whether or not anything is connected.
//   Ctrl+Alt+Shift+M  opens the menu once M is let go, or the menu would take the key's repeats for a choice.
//   Ctrl+Alt+End      is Ctrl+Alt+Del for the remote PC, because Windows keeps the real one for itself.
//   volume and media keys stay on this PC.
// In a window: the keys that Windows would act on (Alt+Tab, Alt+F4, Alt+Space, Alt+Esc, Win) stay on this PC.
//
// Two rules keep keys from sticking. A release goes to the side that got the press: this PC sees the release of a key
// it saw go down even while captured. And whenever keys are given back, every key the remote PC holds is released
// first, and keys still held down mean nothing until they have been let go.
class KeyPolicy {
public:
    explicit KeyPolicy(KeySink& sink) : sink_(sink) {}

    void setConnected(bool connected);
    // held: keys this PC already sees as pressed when the capture starts.
    void beginCapture(const std::vector<Key>& held);
    void endCapture();
    bool captured() const { return captured_; }
    // The window lost the keyboard: another program sees what happens from now on.
    void loseFocus();
    void gainFocus(const std::vector<Key>& held);
    void releaseAll();

    // Returns true when this PC must not act on the event.
    bool key(Key key, bool down);
    bool anyHeldRemotely() const { return remote_.any(); }

private:
    uint8_t mods() const;
    bool press(Key key);
    bool release(Key key);
    void ignoreHeld();
    void forgetPressed();

    KeySink& sink_;
    bool connected_ = false, captured_ = false, menuNext_ = false;
    std::bitset<kKeys> physical_; // pressed as far as we have seen
    std::bitset<kKeys> remote_;   // the remote PC was told it is down
    std::bitset<kKeys> taken_;    // this PC never saw it go down
    std::bitset<kKeys> ignored_;  // means nothing until it is let go
};

} // namespace viewer
