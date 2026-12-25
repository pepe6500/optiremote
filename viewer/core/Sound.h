#pragma once
#include <array>
#include <atomic>
#include <climits>
#include <cstdint>
#include <functional>
#include <vector>

// The sound of the remote PC between the network and the loudspeakers: 48 kHz stereo, one frame is a left and a right sample.
namespace viewer {

// How many frames an Opus packet holds, 0 if it is not a valid one (RFC 6716, section 3). Every length written in the
// packet is checked against its real size, because it comes from the other computer.
int opusFrames(const uint8_t* packet, size_t size);

struct SoundPacket {
    static constexpr size_t kMaxSize = 1500;
    uint16_t sequence = 0, size = 0;
    std::array<uint8_t, kMaxSize> data;
};

// Hands packets from the network thread to the sound thread. Neither ever waits for the other: if the sound thread
// does not keep up, new packets are thrown away.
class SoundRing {
public:
    static constexpr uint32_t kSlots = 64; // more than a second
    bool push(uint16_t sequence, const uint8_t* data, size_t size) {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        if (!size || size > SoundPacket::kMaxSize || head - tail_.load(std::memory_order_acquire) >= kSlots) return false;
        SoundPacket& slot = slots_[head % kSlots];
        slot.sequence = sequence;
        slot.size = uint16_t(size);
        std::copy(data, data + size, slot.data.begin());
        head_.store(head + 1, std::memory_order_release);
        return true;
    }
    // The other thread: the oldest packet, or nullptr. It stays valid until pop().
    const SoundPacket* front() const {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        return tail == head_.load(std::memory_order_acquire) ? nullptr : &slots_[tail % kSlots];
    }
    void pop() { tail_.store(tail_.load(std::memory_order_relaxed) + 1, std::memory_order_release); }
    void clear() { tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release); }

private:
    std::array<SoundPacket, kSlots> slots_;
    std::atomic<uint32_t> head_ = 0, tail_ = 0;
};

// Puts packets in order, decodes them, and always has something to play.
//
// It keeps a small margin of decoded sound for packets that arrive a little late, and makes it larger only when one
// came too late. What is missing is covered with a short fade. Sound that piles up is skipped, not played late: a lot
// at once, a little every two seconds. The same small steps make up for the clocks of two PCs not running equally fast.
class SoundBuffer {
public:
    static constexpr int kPacket = 960;                      // the 20 ms a TailRemote host puts in a packet
    static constexpr int kMinMargin = 480, kMaxMargin = 3840; // 10 and 80 ms
    static constexpr int kMaxExtra = 2880;                   // 60 ms more than wanted are skipped at once
    static constexpr int kMaxFrames = 5760;                  // the longest packet Opus allows

    // Writes the packet's frames, interleaved, and returns how many; 0 if it could not.
    using Decode = std::function<int(const uint8_t* packet, size_t size, float* out, int maxFrames)>;
    explicit SoundBuffer(Decode decode);

    void add(const SoundPacket& packet);
    // Fills out completely.
    void read(float* out, int frames);
    void reset();

    int level() const { return pad_ + int(tail_ - head_); } // frames waiting to be played
    int margin() const { return margin_; }
    struct Counts {
        uint64_t lost = 0, late = 0, bad = 0; // packets
        uint64_t dry = 0;                     // times there was nothing left to play
        uint64_t skipped = 0;                 // frames
    };
    const Counts& counts() const { return counts_; }

private:
    static constexpr size_t kFront = 960; // free room before the first frame, for stretch()
    static constexpr int kFade = 120, kTail = 960, kFewLeft = 9600, kWindow = 96000;

    void decode(const SoundPacket& packet);
    void takeHeld();
    void bridge();
    void append(const float* frames, int count);
    void cover(float* out, int frames);
    void padding(float* out, int frames);
    void skip(int frames);
    bool stretch();
    void watch(int frames);

    Decode decode_;
    std::vector<float> pcm_, scratch_;
    size_t head_ = kFront, tail_ = kFront; // in frames
    int pad_ = 0;                          // frames of silence before head_
    std::vector<SoundPacket> held_;        // arrived before one that is still missing, in order
    std::array<float, kTail * 2> last_{};  // the end of what was decoded, to cover a gap with
    int covered_ = kTail;                  // how much of it has been used up
    bool started_ = false, playing_ = false, fadeIn_ = true;
    std::array<float, 2> edge_{};          // the last frame that was played
    uint16_t expected_ = 0;
    int packet_ = kPacket;                 // frames in the newest packet
    int margin_ = kMinMargin, dryFor_ = INT_MAX, lowest_ = INT_MAX, watched_ = 0, calm_ = 0;
    Counts counts_;
};

} // namespace viewer
