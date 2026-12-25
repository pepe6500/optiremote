#include "Input.h"

namespace viewer {

void Input::setSender(InputSender* sender) {
    std::lock_guard lock(mutex_);
    if (!sender) {
        policy_.setConnected(false); // releases while the old sender is still there
        paste_.reset();
        releaseButtons();
    }
    sender_ = sender;
    if (sender) {
        policy_.setConnected(true);
        policy_.gainFocus(heldKeys());
    }
}

void Input::focusChanged(bool focused) {
    if (!focused) hook_.stop();
    std::lock_guard lock(mutex_);
    if (focused) policy_.gainFocus(heldKeys());
    else {
        policy_.loseFocus();
        releaseButtons();
    }
}

void Input::capture(bool wanted) {
    hook_.alive();
    if (wanted == hook_.active()) return;
    if (!wanted) {
        hook_.stop(); // not under the lock: the hook may be waiting for it
        return;
    }
    const bool on = hook_.start(
        window_,
        [](void* self, Key key, bool down) {
            auto* input = static_cast<Input*>(self);
            std::lock_guard lock(input->mutex_);
            return input->policy_.captured() && input->policy_.key(key, down);
        },
        [](void* self) {
            auto* input = static_cast<Input*>(self);
            std::lock_guard lock(input->mutex_);
            input->policy_.endCapture();
        },
        this);
    if (!on) return;
    std::lock_guard lock(mutex_);
    policy_.beginCapture(heldKeys());
}

void Input::releaseAll() {
    std::lock_guard lock(mutex_);
    policy_.releaseAll();
    releaseButtons();
}

void Input::holdPastes() {
    std::lock_guard lock(mutex_);
    paste_.close();
}

bool Input::pastes(bool go) {
    std::lock_guard lock(mutex_);
    return paste_.open(go, [this](const char* code, bool down, uint8_t mods) {
        if (sender_) sender_->send(wire::key(down, false, mods, code), false);
    });
}

void Input::refusePaste(bool on) {
    std::lock_guard lock(mutex_);
    paste_.refuseNext(on);
}

bool Input::keyMessage(UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CHAR || message == WM_SYSCHAR || message == WM_DEADCHAR || message == WM_SYSDEADCHAR) return swallowChar_;
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    Key key = toKey(DWORD(w), (l >> 16) & 0xFF, (l >> 24) & 1);
    if (!keyName(key) && key != keys::Synthetic) return false; // volume and media keys work through DefWindowProc
    if (hook_.active()) return true; // the hook has dealt with it already
    if (w == VK_CONTROL && key == keys::ControlLeft) { // AltGr arrives as a made-up left Ctrl followed by the right Alt
        MSG next;
        const LONG time = GetMessageTime();
        if (PeekMessageW(&next, nullptr, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE) && next.wParam == VK_MENU &&
            ((next.lParam >> 24) & 1) && LONG(next.time) == time)
            key = keys::Synthetic;
    }
    std::lock_guard lock(mutex_);
    const bool handled = policy_.key(key, down);
    if (down) swallowChar_ = handled;
    return handled;
}

void Input::menuClosed() {
    std::lock_guard lock(mutex_);
    if (!policy_.captured()) policy_.gainFocus(heldKeys()); // the menu kept the releases to itself
}

void Input::mouseMove(int x, int y, const RECT& r) {
    std::lock_guard lock(mutex_);
    const wire::Point p = wire::toPoint(x, y, r.left, r.top, r.right, r.bottom);
    if (!sender_ || (p.x == at_.x && p.y == at_.y)) return;
    at_ = p;
    sender_->send(wire::move(0, p, nextSequence()), true);
}

void Input::mouseButton(int button, bool down, int x, int y, const RECT& r) {
    std::lock_guard lock(mutex_);
    at_ = wire::toPoint(x, y, r.left, r.top, r.right, r.bottom);
    const unsigned bit = 1u << button;
    if (!sender_ || (!down && !(buttons_ & bit))) return;
    buttons_ = down ? buttons_ | bit : buttons_ & ~bit;
    sender_->send(wire::button(down, 0, uint8_t(button), at_, nextSequence()), false);
}

void Input::mouseWheel(int dx, int dy) {
    std::lock_guard lock(mutex_);
    if (sender_) sender_->send(wire::wheel(0, at_, float(dx), float(-dy)), false);
}

void Input::releaseButtons() {
    for (int i = 0; i < 5; ++i)
        if ((buttons_ & (1u << i)) && sender_) sender_->send(wire::button(false, 0, uint8_t(i), at_, nextSequence()), false);
    buttons_ = 0;
}

void Input::remoteKey(const char* code, bool down, bool repeat, uint8_t mods) {
    const auto verdict = paste_.key(code, down, repeat, mods);
    if (verdict == PasteGate::Verdict::Refused) PostMessageW(window_, kPasteRefused, 0, 0);
    if (verdict == PasteGate::Verdict::Pass && sender_) sender_->send(wire::key(down, repeat, mods, code), false);
}
void Input::secureAttention() {
    if (sender_) sender_->secureAttention();
}
void Input::toggleFullscreen() {
    // Not left to the window alone: if its thread hangs, the keyboard must still come back.
    if (policy_.captured()) hook_.letGo();
    PostMessageW(window_, kToggleFullscreen, 0, 0);
}
void Input::toggleStats() {
    PostMessageW(window_, kToggleStats, 0, 0);
}
void Input::openMenu() {
    PostMessageW(window_, kOpenMenu, 0, 0);
}

} // namespace viewer
