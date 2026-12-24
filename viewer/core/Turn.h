#pragma once
#include <cstdint>
#include <utility>
#include <vector>

namespace viewer {

// Drawing for a monitor that stands on its side. Its electronics still scan the picture out lying down, so Windows
// can only show our buffer as it is, without composing the desktop, if the buffer lies down as well.
// A turn is a number of clockwise quarter turns, 0 to 3.

// How far to turn what we draw. outputRotation is DXGI_MODE_ROTATION, how far Windows turns that monitor's picture:
// 1 not at all, 2, 3 and 4 a quarter more each. Only a window that covers the monitor can skip composing here.
inline int turnFor(int outputRotation, bool coversMonitor, bool gpuCanTurn) {
    if (!coversMonitor || !gpuCanTurn || outputRotation < 2 || outputRotation > 4) return 0;
    return 5 - outputRotation;
}

struct Box {
    int left = 0, top = 0, right = 0, bottom = 0;
    bool operator==(const Box&) const = default;
};

// Where a box in an upright picture of this size ends up after the turn.
inline Box turned(const Box& b, int width, int height, int turn) {
    switch (turn) {
    case 1: return {height - b.bottom, b.left, height - b.top, b.right};
    case 2: return {width - b.right, height - b.bottom, width - b.left, height - b.top};
    case 3: return {b.top, width - b.right, b.bottom, width - b.left};
    default: return b;
    }
}

inline std::vector<uint32_t> turned(const std::vector<uint32_t>& pixels, int width, int height, int turn) {
    if (!turn) return pixels;
    std::vector<uint32_t> out(pixels.size());
    const int outWidth = turn == 2 ? width : height;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const Box to = turned(Box{x, y, x + 1, y + 1}, width, height, turn);
            out[size_t(to.top) * size_t(outWidth) + size_t(to.left)] = pixels[size_t(y) * size_t(width) + size_t(x)];
        }
    return out;
}

} // namespace viewer
