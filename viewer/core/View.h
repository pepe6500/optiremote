#pragma once
#include <algorithm>

// A picture shown pixel for pixel, one direction at a time.
namespace viewer {

inline int scrollLimit(int video, int window) { return (std::max)(0, video - window); }

// Where the picture starts in the window: in the middle if it fits, scrolled otherwise.
inline int placedAt(int video, int window, int scroll) {
    return video <= window ? (window - video) / 2 : -std::clamp(scroll, 0, scrollLimit(video, window));
}

// How many pixels to scroll on while the pointer rests at mouse: 0 unless it is within band of an edge, and more the closer.
inline int scrollStep(int mouse, int window, int band) {
    band = (std::min)(band, window / 6);
    if (band <= 0 || mouse < 0 || mouse >= window) return 0;
    const int before = band - mouse, after = mouse - (window - 1 - band);
    const int depth = (std::max)(before, after);
    if (depth <= 0) return 0;
    const int step = 1 + 23 * depth * depth / (band * band);
    return before > 0 ? -step : step;
}

} // namespace viewer
