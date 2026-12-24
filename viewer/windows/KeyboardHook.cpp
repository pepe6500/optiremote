#include "KeyboardHook.h"

namespace viewer {

KeyboardHook* KeyboardHook::current_ = nullptr;

Key toKey(DWORD vk, DWORD scan, bool extended) {
    switch (vk) {
    case VK_PACKET: return Key(kKeys); // a character, not a key
    case VK_SNAPSHOT: return 0x137;
    case VK_PAUSE: return 0x45;
    case VK_CANCEL: return 0x146;
    case VK_NUMLOCK: return 0x145;
    case VK_RSHIFT: return keys::ShiftRight; // the hook marks it as extended, which it is not
    case VK_HANGUL: return scan == 0x38 ? keys::AltRight : keys::Hangul; // on many Korean keyboards it is the right Alt
    case VK_HANJA: return scan == 0x1D ? keys::ControlRight : keys::Hanja;
    }
    if (scan > 0xFF) return keys::Synthetic;
    if (!scan) { // injected by name
        const UINT found = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        if (!found) return Key(kKeys);
        scan = found & 0xFF;
        extended = (found >> 8) == 0xE0 || (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE;
    }
    return Key(scan | (extended ? 0x100u : 0u));
}

std::vector<Key> heldKeys() {
    std::vector<Key> held;
    for (DWORD vk = VK_BACK; vk < 0xFF; ++vk) {
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || !(GetAsyncKeyState(int(vk)) & 0x8000)) continue;
        if (const Key k = toKey(vk, 0, false); k < kKeys) held.push_back(k);
    }
    return held;
}

LRESULT CALLBACK KeyboardHook::hook(int code, WPARAM message, LPARAM data) {
    KeyboardHook* self = current_;
    if (code == HC_ACTION && self && !self->leaving_) {
        if (GetForegroundWindow() != self->window_) self->letGo();
        else {
            const auto& e = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
            const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            if (self->handler_(self->context_, toKey(e.vkCode, e.scanCode, (e.flags & LLKHF_EXTENDED) != 0), down)) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

bool KeyboardHook::start(HWND window, Handler handler, Gone gone, void* context) {
    stop();
    window_ = window;
    handler_ = handler;
    gone_ = gone;
    context_ = context;
    leaving_ = false;
    alive();
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready) return false;
    thread_ = std::thread([this, ready] { run(ready); });
    WaitForSingleObject(ready, INFINITE);
    CloseHandle(ready);
    if (!active_) stop();
    return active_;
}

void KeyboardHook::stop() {
    letGo();
    if (thread_.joinable()) thread_.join();
}

void KeyboardHook::letGo() {
    leaving_ = true;
    if (const DWORD id = threadId_) PostThreadMessageW(id, WM_QUIT, 0, 0);
}

void KeyboardHook::run(HANDLE ready) {
    MSG m;
    PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // creates the queue letGo() posts to
    threadId_ = GetCurrentThreadId();
    current_ = this;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const HHOOK handle = SetWindowsHookExW(WH_KEYBOARD_LL, hook, GetModuleHandleW(nullptr), 0);
    const UINT_PTR timer = handle ? SetTimer(nullptr, 0, 200, nullptr) : 0;
    active_ = handle && timer;
    const bool running = active_;
    SetEvent(ready);
    while (running && !leaving_ && GetMessageW(&m, nullptr, 0, 0) > 0)
        if (m.message == WM_TIMER && (GetTickCount64() - lastAlive_ > kUnresponsiveMs || GetForegroundWindow() != window_)) break;
    if (handle) UnhookWindowsHookEx(handle);
    if (timer) KillTimer(nullptr, timer);
    threadId_ = 0;
    current_ = nullptr;
    active_ = false;
    if (running) gone_(context_);
}

} // namespace viewer
