#pragma once
#include "Turn.h"
#include <algorithm>

namespace viewer {

// A short notice drawn into the picture itself. In a window of its own it can make Windows compose the whole desktop
// again for as long as it is up, which shows every frame a refresh later.
struct Label {
    std::vector<uint32_t> pixels; // BGRA, rows from top to bottom
    int width = 0, height = 0;
    explicit operator bool() const { return width > 0 && height > 0 && pixels.size() == size_t(width) * size_t(height); }
};

// Where a label goes in a picture of this size: centred, one label height below the top edge. Empty if it does not fit.
inline Box placeLabel(int labelWidth, int labelHeight, int width, int height) {
    if (labelWidth <= 0 || labelHeight <= 0 || labelWidth > width || labelHeight > height) return {};
    const int x = (width - labelWidth) / 2, y = (std::min)(labelHeight, height - labelHeight);
    return {x, y, x + labelWidth, y + labelHeight};
}

// Where the statistics go: the top left corner, or below the notice if that is in the way. Empty if they do not fit.
inline Box placeStats(int statsWidth, int statsHeight, const Box& notice, int width, int height) {
    constexpr int margin = 8;
    if (statsWidth <= 0 || statsHeight <= 0 || statsWidth > width - margin || statsHeight > height - margin) return {};
    Box at{margin, margin, margin + statsWidth, margin + statsHeight};
    if (at.left < notice.right && notice.left < at.right && at.top < notice.bottom && notice.top < at.bottom)
        at = {margin, notice.bottom + margin, margin + statsWidth, notice.bottom + margin + statsHeight};
    return at.bottom <= height ? at : Box{};
}

} // namespace viewer
