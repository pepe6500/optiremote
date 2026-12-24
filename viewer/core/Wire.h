#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

// The input messages a host understands (windows/host/rtc/Input.cpp, web/input-sender.js). All little endian.
namespace viewer::wire {

inline constexpr uint8_t kShift = 1, kControl = 2, kAlt = 4, kMeta = 8;

struct Message {
    std::array<uint8_t, 48> bytes{};
    size_t size = 0;
    void u8(uint8_t v) { bytes[size++] = v; }
    void u16(uint16_t v) { u8(uint8_t(v)); u8(uint8_t(v >> 8)); }
    void u32(uint32_t v) { u16(uint16_t(v)); u16(uint16_t(v >> 16)); }
    void f32(float v) { uint32_t bits; std::memcpy(&bits, &v, 4); u32(bits); }
};

// A place on the remote screen, 0..65535 from its left and top edges.
struct Point { uint16_t x = 0, y = 0; };

// From a position in the window to one on the picture, clamped to its edges.
inline Point toPoint(int x, int y, int left, int top, int right, int bottom) {
    auto scale = [](int at, int from, int to) {
        if (to - from < 2) return uint16_t(0);
        return uint16_t(int64_t(std::clamp(at - from, 0, to - from - 1)) * 65535 / (to - from - 1));
    };
    return {scale(x, left, right), scale(y, top, bottom)};
}

inline Message move(uint8_t mods, Point p, uint32_t seq) {
    Message m; m.u8(0x01); m.u8(mods); m.u16(p.x); m.u16(p.y); m.u32(seq); return m;
}
// button: 0 left, 1 middle, 2 right, 3 back, 4 forward
inline Message button(bool down, uint8_t mods, uint8_t which, Point p, uint32_t seq) {
    Message m; m.u8(down ? 0x02 : 0x03); m.u8(mods); m.u8(which); m.u16(p.x); m.u16(p.y); m.u32(seq); return m;
}
// dx and dy in 1/120 of a notch, right and down positive, as a browser reports them.
inline Message wheel(uint8_t mods, Point p, float dx, float dy) {
    Message m; m.u8(0x04); m.u8(mods); m.u8(0x02); m.u16(p.x); m.u16(p.y); m.f32(dx); m.f32(dy); return m;
}
// code: a KeyboardEvent.code name
inline Message key(bool down, bool repeat, uint8_t mods, std::string_view code) {
    Message m;
    if (code.empty() || code.size() > m.bytes.size() - 4) return m;
    m.u8(down ? 0x05 : 0x06); m.u8(mods); m.u8(repeat); m.u8(uint8_t(code.size()));
    for (char c : code) m.u8(uint8_t(c));
    return m;
}

} // namespace viewer::wire
