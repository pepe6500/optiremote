#include "Sound.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace viewer {
namespace {

constexpr size_t kMaxFrameBytes = 1275;

// Reads the length of one Opus frame, one or two bytes. False if the packet ends first.
bool frameLength(const uint8_t*& p, const uint8_t* end, size_t& length) {
    if (p == end) return false;
    length = *p++;
    if (length < 252) return true;
    if (p == end) return false;
    length += size_t(*p++) * 4;
    return true;
}

} // namespace

int opusFrames(const uint8_t* packet, size_t size) {
    if (!packet || !size) return 0;
    const int config = packet[0] >> 3;
    const int each = config < 12 ? std::array{480, 960, 1920, 2880}[size_t(config & 3)]
                   : config < 16 ? std::array{480, 960}[size_t(config & 1)]
                                 : 120 << (config & 3);
    const uint8_t *p = packet + 1, *end = packet + size;
    size_t length = 0;
    switch (packet[0] & 3) {
    case 0: return size_t(end - p) <= kMaxFrameBytes ? each : 0;
    case 1: return (end - p) % 2 == 0 && size_t(end - p) / 2 <= kMaxFrameBytes ? each * 2 : 0;
    case 2: return frameLength(p, end, length) && length <= size_t(end - p) && size_t(end - p) - length <= kMaxFrameBytes ? each * 2 : 0;
    }
    if (p == end) return 0;
    const uint8_t about = *p++;
    const int count = about & 0x3F;
    if (!count || each * count > SoundBuffer::kMaxFrames) return 0;
    if (about & 0x40) { // padding
        size_t padding = 0;
        for (uint8_t more = 255; more == 255;) {
            if (p == end) return 0;
            more = *p++;
            padding += more == 255 ? 254 : more;
        }
        if (padding > size_t(end - p)) return 0;
        end -= padding;
    }
    if (about & 0x80) { // each frame but the last has its own length
        size_t total = 0;
        for (int i = 1; i < count; ++i) {
            if (!frameLength(p, end, length)) return 0;
            total += length;
        }
        return total <= size_t(end - p) && size_t(end - p) - total <= kMaxFrameBytes ? each * count : 0;
    }
    return (end - p) % count == 0 && size_t((end - p) / count) <= kMaxFrameBytes ? each * count : 0;
}

SoundBuffer::SoundBuffer(Decode decode)
    : decode_(std::move(decode)), pcm_((kFront + size_t(kMaxMargin + kPacket + kMaxExtra + 3 * kMaxFrames)) * 2), scratch_(size_t(kMaxFrames) * 2) {
    held_.reserve(8);
}

void SoundBuffer::reset() {
    head_ = tail_ = kFront;
    pad_ = 0;
    held_.clear();
    covered_ = kTail;
    started_ = playing_ = false;
    fadeIn_ = true;
    dryFor_ = lowest_ = INT_MAX;
    watched_ = calm_ = 0;
}

void SoundBuffer::add(const SoundPacket& packet) {
    if (!opusFrames(packet.data.data(), packet.size)) { ++counts_.bad; return; } // leaves a gap like a lost one
    if (!started_) expected_ = packet.sequence;
    started_ = true;
    int ahead = int16_t(uint16_t(packet.sequence - expected_));
    if (ahead < -100 || ahead > 100) { // not a gap: the host started over
        held_.clear();
        expected_ = packet.sequence;
        ahead = 0;
    }
    if (ahead < 0) { ++counts_.late; return; }
    if (ahead == 0) {
        decode(packet);
        ++expected_;
        takeHeld();
    } else {
        const auto at = std::find_if(held_.begin(), held_.end(), [&](const SoundPacket& h) { return int16_t(uint16_t(h.sequence - packet.sequence)) >= 0; });
        if (at != held_.end() && at->sequence == packet.sequence) return;
        held_.insert(at, packet);
        if (held_.size() == 8) bridge();
    }
    if (const int extra = level() - (margin_ + packet_); extra > kMaxExtra) skip(extra);
}

void SoundBuffer::takeHeld() {
    while (!held_.empty() && held_.front().sequence == expected_) {
        decode(held_.front());
        ++expected_;
        held_.erase(held_.begin());
    }
}

// What comes before the first packet held is not waited for any longer.
void SoundBuffer::bridge() {
    const int missing = uint16_t(held_.front().sequence - expected_);
    counts_.lost += uint64_t(missing);
    const int frames = (std::min)(missing, 3) * kPacket;
    cover(scratch_.data(), frames);
    append(scratch_.data(), frames);
    expected_ = held_.front().sequence;
    takeHeld();
}

void SoundBuffer::decode(const SoundPacket& packet) {
    float* out = scratch_.data();
    const int frames = std::clamp(decode_(packet.data.data(), packet.size, out, kMaxFrames), 0, kMaxFrames);
    if (!frames) { ++counts_.bad; return; }
    packet_ = frames;
    for (int i = 0; i < frames * 2; ++i) out[i] = std::isfinite(out[i]) ? std::clamp(out[i], -1.0f, 1.0f) : 0.0f;
    if (fadeIn_)
        for (int i = 0; i < (std::min)(kFade, frames); ++i) { out[i * 2] *= float(i) / kFade; out[i * 2 + 1] *= float(i) / kFade; }
    fadeIn_ = false;
    append(out, frames);
    const int keep = (std::min)(frames, kTail);
    std::copy(last_.begin() + keep * 2, last_.end(), last_.begin());
    std::copy(out + (frames - keep) * 2, out + frames * 2, last_.end() - keep * 2);
    covered_ = 0;
}

void SoundBuffer::append(const float* frames, int count) {
    if ((tail_ + size_t(count)) * 2 > pcm_.size()) {
        if (head_ > kFront) {
            std::memmove(pcm_.data() + kFront * 2, pcm_.data() + head_ * 2, (tail_ - head_) * 2 * sizeof(float));
            tail_ = kFront + (tail_ - head_);
            head_ = kFront;
        }
        if ((tail_ + size_t(count)) * 2 > pcm_.size()) return; // more than anyone would want to hear late
    }
    std::copy(frames, frames + count * 2, pcm_.begin() + ptrdiff_t(tail_ * 2));
    tail_ += size_t(count);
}

// The last thing heard, backwards and fading out, then silence: it joins without a click and does not sound like an echo.
void SoundBuffer::cover(float* out, int frames) {
    for (int i = 0; i < frames; ++i) {
        const int at = covered_ < kTail ? covered_++ : kTail;
        const float gain = float(kTail - at) / kTail;
        out[i * 2] = at < kTail ? last_[size_t(kTail - 1 - at) * 2] * gain : 0.0f;
        out[i * 2 + 1] = at < kTail ? last_[size_t(kTail - 1 - at) * 2 + 1] * gain : 0.0f;
    }
    fadeIn_ = true;
}

// Silence, but not at once.
void SoundBuffer::padding(float* out, int frames) {
    for (int i = 0; i < frames * 2; ++i) out[i] = edge_[size_t(i % 2)] *= 0.96f;
}

void SoundBuffer::read(float* out, int frames) {
    if (frames <= 0) return;
    struct Edge {
        std::array<float, 2>& to;
        const float* last;
        ~Edge() { to = {last[0], last[1]}; }
    } edge{edge_, out + (frames - 1) * 2};
    if (!playing_) {
        if (!level() && !held_.empty()) bridge();
        if (!level()) {
            cover(out, frames);
            if (dryFor_ < INT_MAX - frames) dryFor_ += frames;
            return;
        }
        // Silence for a while means that nothing played on the remote PC. A short gap means that a packet was too late.
        if (dryFor_ < kFewLeft) { margin_ = (std::min)(margin_ + kPacket / 2, kMaxMargin); calm_ = 0; }
        playing_ = true;
        pad_ = (std::max)(0, margin_ + packet_ - level());
        lowest_ = INT_MAX;
        watched_ = 0;
    }
    int done = 0;
    while (done < frames) {
        if (pad_) {
            const int n = (std::min)(pad_, frames - done);
            padding(out + done * 2, n);
            pad_ -= n;
            done += n;
        } else if (tail_ > head_) {
            const int n = (std::min)(int(tail_ - head_), frames - done);
            std::copy_n(pcm_.begin() + ptrdiff_t(head_ * 2), n * 2, out + done * 2);
            head_ += size_t(n);
            done += n;
        } else if (!held_.empty()) {
            bridge();
        } else {
            break;
        }
    }
    if (done < frames) {
        cover(out + done * 2, frames - done);
        playing_ = false;
        dryFor_ = frames - done;
        ++counts_.dry;
        return;
    }
    watch(frames);
}

// The lowest level in two seconds says how much sound there was to spare.
void SoundBuffer::watch(int frames) {
    lowest_ = (std::min)(lowest_, level());
    if ((watched_ += frames) < kWindow) return;
    const int spare = lowest_ - margin_;
    if (spare > 240) skip((std::min)(spare, 480));
    else if (lowest_ <= margin_ / 2 && !stretch()) return; // too little is decoded right now: try again next time
    if (++calm_ == 5) { margin_ = (std::max)(kMinMargin, margin_ - 240); calm_ = 0; }
    lowest_ = INT_MAX;
    watched_ = 0;
}

void SoundBuffer::skip(int frames) {
    const int silence = (std::min)(pad_, frames);
    pad_ -= silence;
    frames = (std::min)(frames - silence, int(tail_ - head_) - kFade);
    counts_.skipped += uint64_t(silence);
    if (frames <= 0) return;
    float *from = pcm_.data() + head_ * 2, *to = from + frames * 2;
    for (int i = 0; i < kFade * 2; ++i) {
        const float t = float(i / 2) / kFade;
        to[i] = from[i] * (1 - t) + to[i] * t;
    }
    head_ += size_t(frames);
    counts_.skipped += uint64_t(frames);
}

// Plays the next 5 ms twice.
bool SoundBuffer::stretch() {
    constexpr int n = 240;
    if (pad_ || int(tail_ - head_) < n + kFade || head_ < size_t(n)) return false;
    float* x = pcm_.data() + head_ * 2;
    std::copy(x, x + n * 2, x - n * 2);
    for (int i = 0; i < kFade * 2; ++i) {
        const float t = float(i / 2) / kFade;
        x[i] = x[i + n * 2] * (1 - t) + x[i] * t;
    }
    head_ -= size_t(n);
    return true;
}

} // namespace viewer
