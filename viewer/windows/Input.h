#pragma once
#include "../core/Keys.h"
#include "../core/PasteGate.h"
#include "../core/Wire.h"
#include "KeyboardHook.h"
#include <windows.h>
#include <mutex>

namespace viewer {

// Where input goes. Called with Input's lock held, from the window's thread and the hook's.
class InputSender {
public:
    virtual bool send(const wire::Message& message, bool unordered) = 0;
    virtual void secureAttention() = 0;

protected:
    ~InputSender() = default;
};

// The keyboard and mouse of the window: what is pressed on the remote PC, and when the hook may be on.
class Input final : KeySink {
public:
    static constexpr UINT kToggleFullscreen = WM_APP + 20; // posted to the window
    static constexpr UINT kToggleStats = WM_APP + 21;      // likewise
    static constexpr UINT kOpenMenu = WM_APP + 22;         // likewise
    static constexpr UINT kPasteRefused = WM_APP + 23;     // likewise: refusePaste() was right

    void attach(HWND window) { window_ = window; }
    // nullptr when not connected. After it returns, the previous sender is no longer used.
    void setSender(InputSender* sender);
    void focusChanged(bool focused);
    // Turns the hook on or off. Call often: it also tells the hook that this thread is alive.
    void capture(bool wanted);
    bool capturing() const { return hook_.active(); }
    void releaseAll();

    // Between these two a paste waits; other keys do not. pastes() returns whether one had waited.
    void holdPastes();
    bool pastes(bool go);
    // Whether the next paste is to be swallowed, once.
    void refusePaste(bool on);

    // Returns true when the message is dealt with and must not reach DefWindowProc.
    bool keyMessage(UINT message, WPARAM w, LPARAM l);
    void menuClosed();
    void mouseMove(int x, int y, const RECT& video);
    void mouseButton(int button, bool down, int x, int y, const RECT& video);
    void mouseWheel(int dx, int dy);
    bool anyButton() const { return buttons_ != 0; }

private:
    void remoteKey(const char* code, bool down, bool repeat, uint8_t mods) override;
    void secureAttention() override;
    void toggleFullscreen() override;
    void toggleStats() override;
    void openMenu() override;
    void releaseButtons();
    uint32_t nextSequence() { return ++sequence_ ? sequence_ : ++sequence_; } // 0 means "no number" to the host

    std::mutex mutex_;
    KeyPolicy policy_{*this};
    PasteGate paste_;
    KeyboardHook hook_;
    InputSender* sender_ = nullptr;
    HWND window_ = nullptr;
    wire::Point at_{};
    uint32_t sequence_ = 0;
    unsigned buttons_ = 0;
    bool swallowChar_ = false;
};

} // namespace viewer
