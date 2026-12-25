// The sound path without a loudspeaker: what the host's encoder makes goes through the packet check, the buffer and the
// decoder of Windows, over a pretended network and to a pretended device.
#include "OpusDecoder.h"
#include "Sound.h"
#include "SoundPlayer.h"
#include "TailOpus.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using namespace viewer;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            std::exit(1);                                                                            \
        }                                                                                            \
    } while (0)

namespace {

int frames(std::vector<uint8_t> p) {
    // A copy of its exact size, so that a memory checker notices a read past the end.
    std::unique_ptr<uint8_t[]> exact(new uint8_t[p.size() ? p.size() : 1]);
    std::copy(p.begin(), p.end(), exact.get());
    return opusFrames(exact.get(), p.size());
}

void packetLengths() {
    CHECK(frames({}) == 0 && opusFrames(nullptr, 5) == 0);
    CHECK(frames({0xFC}) == 960 && frames({0xFC, 1, 2, 3}) == 960);    // one frame of 20 ms, even an empty one
    CHECK(frames({0xE0, 1}) == 120 && frames({0x18, 1}) == 2880 && frames({0x60, 1}) == 480);
    std::vector<uint8_t> big(1 + 1275, 0xFC);
    CHECK(frames(big) == 960);
    big.push_back(0);
    CHECK(frames(big) == 0);                                           // a frame has at most 1275 bytes
    CHECK(frames({0xFD, 1, 2}) == 1920 && frames({0xFD, 1, 2, 3}) == 0); // two of one size
    CHECK(frames({0xFE, 1, 9, 9}) == 1920 && frames({0xFE, 2, 9, 9}) == 1920);
    CHECK(frames({0xFE, 3, 9, 9}) == 0 && frames({0xFE}) == 0);        // the first is longer than the packet
    CHECK(frames({0xFE, 252, 0, 9}) == 0 && frames({0xFE, 252}) == 0);
    CHECK(frames({0xFF}) == 0 && frames({0xFF, 0}) == 0);              // no frames at all
    CHECK(frames({0xFF, 3, 1, 1, 1}) == 2880 && frames({0xFF, 3, 1, 1}) == 0);
    CHECK(frames({0xFF, 6}) == 5760 && frames({0xFF, 7}) == 0);        // more than 120 ms
    CHECK(frames({0xFF, 0x41, 2, 9, 0, 0}) == 960 && frames({0xFF, 0x41, 4, 9, 0, 0}) == 0); // padding
    CHECK(frames({0xFF, 0x41, 255}) == 0 && frames({0xFF, 0x41}) == 0);
    CHECK(frames({0xFF, 0x82, 1, 9, 9}) == 1920 && frames({0xFF, 0x82, 3, 9, 9}) == 0 && frames({0xFF, 0x82}) == 0);

    std::mt19937 random(5);
    for (int i = 0; i < 200000; ++i) {
        std::vector<uint8_t> junk(random() % 40);
        for (uint8_t& b : junk) b = uint8_t(random());
        if (junk.size() > 1 && i % 2) { junk[0] |= 3; junk[1] = uint8_t(junk[1] & 0xC7); }
        const int n = frames(junk);
        CHECK(n >= 0 && n <= SoundBuffer::kMaxFrames);
    }
}

void ring() {
    auto r = std::make_unique<SoundRing>();
    const std::vector<uint8_t> data(1501, 7);
    CHECK(!r->front() && !r->push(1, data.data(), 0) && !r->push(1, data.data(), 1501) && !r->front());
    for (uint32_t i = 0; i < SoundRing::kSlots; ++i) CHECK(r->push(uint16_t(i), data.data(), 1500));
    CHECK(!r->push(999, data.data(), 10)); // full: the new one is thrown away
    CHECK(r->front()->sequence == 0 && r->front()->size == 1500);
    r->pop();
    CHECK(r->push(64, data.data(), 10) && r->front()->sequence == 1);
    r->clear();
    CHECK(!r->front());

    std::thread writer([&] {
        for (uint32_t i = 0; i < 100000;) {
            uint8_t p[8];
            std::memcpy(p, &i, 4);
            std::memcpy(p + 4, &i, 4);
            if (r->push(uint16_t(i), p, 1 + i % 8)) ++i; else std::this_thread::yield();
        }
    });
    for (uint32_t i = 0; i < 100000;) {
        const SoundPacket* p = r->front();
        if (!p) { std::this_thread::yield(); continue; }
        CHECK(p->sequence == uint16_t(i) && p->size == 1 + i % 8 && p->data[0] == uint8_t(i));
        r->pop();
        ++i;
    }
    writer.join();
}

// Packets that say which 20 ms of an endless tone they hold, a decoder for them, and a clock.
constexpr double kPi = 3.14159265358979323846;
float tone(int64_t frame) { return float(0.5 * std::sin(2 * kPi * 100 * double(frame) / 48000)); }

SoundPacket numbered(uint32_t n) {
    SoundPacket p;
    p.sequence = uint16_t(65500 + n); // wraps early
    p.size = 5;
    p.data[0] = 0xFC;
    std::memcpy(&p.data[1], &n, 4);
    return p;
}

int decodeNumbered(const uint8_t* packet, size_t size, float* out, int maxFrames) {
    CHECK(size == 5 && maxFrames >= 960);
    uint32_t n;
    std::memcpy(&n, packet + 1, 4);
    for (int i = 0; i < 960; ++i) out[i * 2] = out[i * 2 + 1] = tone(int64_t(n) * 960 + i);
    return 960;
}

struct Line {
    SoundBuffer buffer{decodeNumbered};
    std::vector<float> heard; // left only
    float last = 0, largestStep = 0;
    void play(int n) {
        std::vector<float> out(size_t(n) * 2, 99.0f);
        buffer.read(out.data(), n);
        for (int i = 0; i < n; ++i) {
            CHECK(out[size_t(i) * 2] == out[size_t(i) * 2 + 1] && std::fabs(out[size_t(i) * 2]) <= 0.51f);
            largestStep = (std::max)(largestStep, std::fabs(out[size_t(i) * 2] - last));
            last = out[size_t(i) * 2];
            heard.push_back(last);
        }
    }
    // How long ago the frame now being heard was made; packet n is complete at n * 960 + 960. -1 if it is not the tone.
    int64_t delay(int64_t now) const {
        for (int64_t d = 0; d < 480 * 30; ++d) { // the tone repeats every 480 frames, so compare with the level as well
            bool same = true;
            for (int i = 1; i <= 100 && same; ++i) same = std::fabs(heard[heard.size() - size_t(i)] - tone(now - d - i)) < 1e-4f;
            if (same) return d;
        }
        return -1;
    }
};

// Steps larger than the tone's own would be heard as clicks.
constexpr float kNoClick = 0.035f;

void steadyPackets() {
    Line line;
    for (uint32_t n = 0; n < 3000; ++n) {
        line.buffer.add(numbered(n));
        line.play(480);
        line.play(480);
        if (n > 5) CHECK(line.buffer.level() == SoundBuffer::kMinMargin); // 10 ms are left when the next one comes
    }
    CHECK(line.buffer.counts().dry == 0 && line.buffer.counts().lost == 0 && line.buffer.counts().skipped == 0);
    CHECK(line.delay(3000 * 960) == SoundBuffer::kMinMargin % 480 && line.largestStep < kNoClick);
}

void lostAndReordered() {
    Line line;
    for (uint32_t n = 0; n < 500; ++n) {
        if (n % 50 != 20) line.buffer.add(numbered(n)); // two in a hundred are lost
        line.play(480);
        line.play(480);
    }
    // The margin of 10 ms is played before a missing one counts as late, so each loss costs a short gap and no more.
    CHECK(line.buffer.counts().dry <= 10 && line.buffer.level() <= SoundBuffer::kMaxMargin);
    CHECK(line.largestStep < 0.06f);

    Line two;
    two.buffer.add(numbered(0));
    for (uint32_t n = 1; n < 501; n += 2) { // each pair swapped, and both sent twice
        for (const uint32_t k : {n + 1, n, n, n + 1}) two.buffer.add(numbered(k));
        for (int i = 0; i < 4; ++i) two.play(480);
    }
    // Two at a time need a larger margin than there is at first.
    CHECK(two.buffer.counts().lost == 0 && two.buffer.counts().dry <= 3 && two.largestStep < 0.06f);
    CHECK(two.buffer.counts().late > 0);
}

void latePackets() {
    std::mt19937 random(3);
    Line line;
    std::vector<int> due; // when each packet arrives, in units of 1 ms
    int64_t played = 0;
    uint32_t next = 0;
    for (int n = 0; n < 6000; ++n) due.push_back((std::max)(n * 20 + int(random() % 31), due.empty() ? 0 : due.back())); // up to 30 ms late
    uint64_t dryAfterAWhile = 0;
    for (int ms = 0; ms < 6000 * 20; ++ms) {
        while (next < due.size() && due[next] <= ms) line.buffer.add(numbered(next++));
        if (ms % 10 == 0) { line.play(480); played += 480; }
        if (ms == 60000) dryAfterAWhile = line.buffer.counts().dry;
    }
    // It learns how late packets get and then hardly ever runs out; the sound never piles up either.
    CHECK(line.buffer.counts().dry - dryAfterAWhile < 12);
    CHECK(line.buffer.level() < 48 * 120 && line.buffer.margin() <= SoundBuffer::kMaxMargin);
}

void nothingPilesUp() {
    Line line;
    uint32_t n = 0;
    auto steady = [&](int count) { while (count--) { line.buffer.add(numbered(n++)); line.play(480); line.play(480); } };
    steady(100);
    const int before = line.buffer.level();
    for (int i = 0; i < 50; ++i) line.play(480); // the network stands still for half a second
    CHECK(line.buffer.counts().dry == 1 && line.last == 0.0f); // and it becomes silent
    for (int i = 0; i < 25; ++i) line.buffer.add(numbered(n++)); // then everything comes at once
    CHECK(line.buffer.level() <= line.buffer.margin() + SoundBuffer::kPacket + SoundBuffer::kMaxExtra);
    steady(1500);
    CHECK(line.buffer.level() <= before + 480); // back to where it was
    CHECK(line.largestStep < 0.06f);

    // The remote PC plays nothing for a while and sends nothing either. That is no reason to wait longer afterwards.
    const int margin = line.buffer.margin();
    for (int i = 0; i < 1000; ++i) line.play(480);
    steady(10);
    CHECK(line.buffer.margin() == margin);

    // A second connection starts with any number.
    SoundPacket other = numbered(n);
    other.sequence = uint16_t(other.sequence + 20000);
    line.buffer.add(other);
    CHECK(line.buffer.counts().lost == 0);
}

// Two clocks that differ by one part in 2000 (real ones differ less), for ten minutes.
void clocksThatDiffer() {
    for (const double speed : {1.0005, 0.9995}) {
        Line line;
        double made = 0;
        uint32_t n = 0;
        int highest = 0;
        for (int i = 0; i < 60000; ++i) {
            made += 480 * speed;
            while (made >= (n + 1) * 960.0) line.buffer.add(numbered(n++));
            line.play(480);
            if (i > 1000) highest = (std::max)(highest, line.buffer.level());
        }
        CHECK(line.buffer.counts().dry == 0 && highest < 960 + SoundBuffer::kMinMargin + 960);
        CHECK(line.largestStep < 0.06f);
    }
}

void damagedPackets() {
    std::mt19937 random(9);
    int decoded = 0;
    SoundBuffer buffer([&](const uint8_t* packet, size_t size, float* out, int maxFrames) {
        ++decoded;
        const int n = opusFrames(packet, size);
        CHECK(n > 0 && n <= maxFrames); // only valid ones get this far
        for (int i = 0; i < n * 2; ++i) out[i] = i % 7 ? 1e30f : std::nanf(""); // nonsense must not reach the ears
        return random() % 5 ? n : random() % 2 ? 0 : -1;
    });
    std::vector<float> out(480 * 2);
    for (int i = 0; i < 100000; ++i) {
        SoundPacket p;
        p.sequence = uint16_t(random() % 4 ? i : random());
        p.size = uint16_t(random() % (i % 3 ? 30 : SoundPacket::kMaxSize + 1));
        for (size_t k = 0; k < p.size; ++k) p.data[k] = uint8_t(random());
        buffer.add(p);
        buffer.read(out.data(), 1 + int(random() % 480));
        for (float v : out) CHECK(v >= -1.0f && v <= 1.0f);
        CHECK(buffer.level() >= 0 && buffer.level() < 48000);
    }
    CHECK(decoded > 1000 && buffer.counts().bad > 1000);
}

// The host's encoder and the decoder of Windows.
void realPackets() {
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    {
        OpusDecoder decoder;
        float none[2];
        CHECK(decoder.decode(reinterpret_cast<const uint8_t*>("\xFC\1"), 2, none, 1) == 0); // not open yet
        if (!decoder.open()) {
            // Windows without its media features: the program goes on without sound, and so does this test.
            CHECK(decoder.decode(reinterpret_cast<const uint8_t*>("\xFC\1"), 2, none, 1) == 0);
            std::puts("this Windows has no Opus decoder");
        } else {
            TailOpusEncoder* encoder = tailopus_create(48000, 2, 128000);
            CHECK(encoder);
            SoundBuffer buffer([&](const uint8_t* p, size_t n, float* out, int most) { return decoder.decode(p, n, out, most); });
            std::vector<float> heard;
            std::mt19937 random(1);
            for (int n = 0; n < 400; ++n) {
                float pcm[1920];
                for (int i = 0; i < 960; ++i) { pcm[i * 2] = tone(n * 960 + i); pcm[i * 2 + 1] = -pcm[i * 2]; }
                SoundPacket p;
                p.sequence = uint16_t(n);
                const int size = tailopus_encode_float(encoder, pcm, 960, p.data.data(), 1200);
                CHECK(size > 0);
                p.size = uint16_t(size);
                CHECK(opusFrames(p.data.data(), p.size) == 960);
                if (n == 100) for (int k = 1; k < size; ++k) p.data[size_t(k)] = uint8_t(random()); // damaged, but well formed
                if (n == 150) p.size = 1;                                                            // an empty frame
                if (n != 200) buffer.add(p);
                float out[960];
                for (int half = 0; half < 2; ++half) {
                    buffer.read(out, 480);
                    for (int i = 0; i < 480; ++i) {
                        CHECK(std::fabs(out[i * 2]) <= 1.0f && std::fabs(out[i * 2 + 1]) <= 1.0f);
                        heard.push_back(out[i * 2]);
                    }
                }
            }
            tailopus_destroy(encoder);
            double best = 0, energy = 0; // the end of it sounds like what was sent
            const size_t from = heard.size() - 9600;
            for (int d = 0; d < 480; ++d) {
                double sum = 0;
                for (size_t i = from; i < heard.size(); ++i) sum += double(heard[i]) * tone(int64_t(i) + d);
                best = (std::max)(best, sum);
            }
            for (size_t i = from; i < heard.size(); ++i) energy += double(tone(int64_t(i))) * tone(int64_t(i));
            CHECK(best > energy * 0.95 && best < energy * 1.05);
        }
    }
    CoUninitialize();
}

// The real player, which is given nothing to play and so plays silence.
void playerStartsAndStops() {
    using State = SoundPlayer::State;
    auto until = [](SoundPlayer& player, auto wanted) {
        for (int i = 0; i < 500 && !wanted(player.state()); ++i) Sleep(10);
        CHECK(wanted(player.state()));
    };
    auto settled = [](State s) { return s != State::Off; }; // Playing, or this PC has no device or no decoder
    auto off = [](State s) { return s == State::Off; };
    const uint8_t junk[] = {0xFF, 0};
    SoundPlayer player(false);
    player.push(1, junk, sizeof(junk));
    Sleep(50);
    CHECK(player.state() == State::Off);
    for (int i = 0; i < 3; ++i) {
        const ULONGLONG before = GetTickCount64();
        player.setOn(true);
        CHECK(GetTickCount64() - before < 100); // it does not wait for the device
        until(player, settled);
        for (uint16_t n = 0; n < 200; ++n) player.push(n, junk, sizeof(junk)); // damaged ones make no sound
        Sleep(100);
        CHECK(settled(player.state()));
        player.setOn(false);
        until(player, off);
    }
    for (int i = 0; i < 50; ++i) player.setOn(i % 2 != 0);
    SoundPlayer brief(true); // gone before it has begun
    std::puts(player.state() == State::Off ? "player: off" : "player: on");
}

} // namespace

int main() {
    packetLengths();
    ring();
    steadyPackets();
    lostAndReordered();
    latePackets();
    nothingPilesUp();
    clocksThatDiffer();
    damagedPackets();
    realPackets();
    playerStartsAndStops();
    std::puts("test_viewer_sound passed");
}
