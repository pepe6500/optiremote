#pragma once
#include "../core/Sound.h"
#include <windows.h>
#include <atomic>
#include <memory>
#include <thread>

namespace viewer {

// Plays the remote PC's sound on this PC's default device, on a thread of its own. It follows the default device when
// that changes or goes away, and never changes a setting or a volume.
class SoundPlayer {
public:
    enum class State { Off, Playing, NoDevice, NoDecoder };
    explicit SoundPlayer(bool on);
    ~SoundPlayer();
    // Returns at once. Off gives the device back.
    void setOn(bool on);
    State state() const { return state_; }
    // From the network thread. Never waits.
    void push(uint16_t sequence, const uint8_t* packet, size_t size) { if (on_) ring_.push(sequence, packet, size); }

private:
    struct Close {
        void operator()(HANDLE h) const { CloseHandle(h); }
    };
    using Event = std::unique_ptr<void, Close>;
    class Device;

    void run();
    // Until the sound is switched off, the device fails or another one is the default.
    void play(Device& device, SoundBuffer& buffer);

    SoundRing ring_;
    std::atomic<bool> on_;
    std::atomic<State> state_ = State::Off;
    Event stop_, changed_;
    std::thread thread_;
};

} // namespace viewer
