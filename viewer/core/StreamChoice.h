#pragma once

namespace viewer {

// The frame rate to ask for: the same choice as web/stream-fps.js, from the refresh rates of both screens.
inline int refreshTier(double hz) { return hz >= 110 ? 120 : hz >= 82 ? 90 : hz >= 70 ? 75 : 60; }

inline int chooseFps(double remoteHz, double localHz, int remoteWidth, int remoteHeight) {
    const int remote = refreshTier(remoteHz > 0 ? remoteHz : 60), local = refreshTier(localHz > 0 ? localHz : 60);
    const int cap = remote < local ? remote : local;
    const int blocks = ((remoteWidth + 15) / 16) * ((remoteHeight + 15) / 16);
    return cap == 75 && blocks > 2073600 / 75 ? 60 : cap;
}

} // namespace viewer
