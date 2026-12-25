#pragma once
#include <atomic>
#include <cstdint>
#include <functional>

namespace tv {

// Decides whether a temporary-share guest may see and touch the screen right now.
// The lock screen and administrator (UAC) prompts belong to the owner: while one is up,
// nothing is captured for the guest and nothing the guest sends is typed or clicked.
class DesktopGuard {
public:
    struct Probe {
        std::function<bool()> usersDesktop;   // asked every time
        std::function<bool()> ownersPrompt;   // locked, or an administrator prompt; asked every 150 ms
        std::function<uint64_t()> nowMs;
    };
    DesktopGuard();
    explicit DesktopGuard(Probe probe);

    bool open();

private:
    Probe probe_;
    std::atomic<uint64_t> nextSlowMs_{0};
    std::atomic_bool prompt_{true};
};

} // namespace tv
