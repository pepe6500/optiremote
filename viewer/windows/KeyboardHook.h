#pragma once
#include "../core/Keys.h"
#include <windows.h>
#include <atomic>
#include <thread>
#include <vector>

namespace viewer {

// Sees every key before Windows does, on a thread of its own so that nothing else can hold up the keyboard.
// The hook lets go by itself when the window is no longer in front, when the thread that started it stops
// responding, or when the handler asks. If the whole program dies, Windows removes it.
// This program must not register for raw keyboard input: Windows then never calls the hook.
class KeyboardHook {
public:
    // Returns true to keep the key from this PC. Runs on the hook's thread.
    using Handler = bool (*)(void* context, Key key, bool down);
    // The hook is gone, for whatever reason. Runs on the hook's thread, after its last key.
    using Gone = void (*)(void* context);
    ~KeyboardHook() { stop(); }
    bool start(HWND window, Handler handler, Gone gone, void* context);
    void stop();
    // Lets go after the current key without waiting. For use inside the handler.
    void letGo();
    bool active() const { return active_; }
    // Call at least twice a second from the thread that owns the window.
    void alive() { lastAlive_ = GetTickCount64(); }
    static constexpr ULONGLONG kUnresponsiveMs = 1500;

private:
    static LRESULT CALLBACK hook(int code, WPARAM message, LPARAM data);
    void run(HANDLE ready);

    std::thread thread_;
    std::atomic<DWORD> threadId_ = 0;
    std::atomic<ULONGLONG> lastAlive_ = 0;
    std::atomic<bool> active_ = false, leaving_ = false;
    HWND window_ = nullptr;
    Handler handler_ = nullptr;
    Gone gone_ = nullptr;
    void* context_ = nullptr;
    static KeyboardHook* current_; // used on the hook's thread only
};

// The physical key behind a window message or hook event.
Key toKey(DWORD virtualKey, DWORD scanCode, bool extended);
// Keys Windows considers pressed right now.
std::vector<Key> heldKeys();

} // namespace viewer
