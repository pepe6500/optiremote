#pragma once

namespace viewer {

// Decides when to hand a decoded frame to the display, for a screen that shows at most one frame per refresh.
// Times are milliseconds on any steady clock.
//
// Presenting every frame as it arrives lets the system queue them, and because a remote screen sends about as many
// frames as this screen shows, a queue that forms once never drains: every later frame is a whole refresh late.
// So at most one frame is queued. A frame that had to wait is held until just before the next refresh, and if a newer
// one arrives by then the older one is dropped, which empties the queue at the cost of one frame.
class Pacer {
public:
    explicit Pacer(double marginMs = 3.0) : margin_(marginMs) {}

    void setRefresh(double lastRefresh, double period) {
        last_ = lastRefresh;
        period_ = period;
    }
    // A decoded frame is waiting. Replaces the one that was waiting before, if any.
    void frameArrived() {
        if (pending_) ++dropped_;
        pending_ = true;
        arrivedReady_ = ready_;
    }
    // The previously presented frame has reached the screen, so another may be queued.
    void displayReady(double now) {
        if (ready_) return;
        ready_ = true;
        if (pending_ && !arrivedReady_) holdUntil_ = nextRefresh(now) - margin_;
    }
    bool shouldPresent(double now) const { return pending_ && ready_ && (arrivedReady_ || now >= holdUntil_); }
    void presented() {
        pending_ = false;
        ready_ = false;
    }
    bool waitingForDisplay() const { return !ready_; }
    bool hasFrame() const { return pending_; }
    // When shouldPresent() turns true by itself. Only meaningful while a frame is waiting and the display is ready.
    double holdUntil() const { return holdUntil_; }
    unsigned dropped() const { return dropped_; }

private:
    double nextRefresh(double now) const {
        if (period_ <= 0) return now;
        double next = last_ + period_ * double(static_cast<long long>((now - last_) / period_));
        while (next <= now) next += period_;
        return next;
    }

    double margin_, last_ = 0, period_ = 0, holdUntil_ = 0;
    bool ready_ = false, pending_ = false, arrivedReady_ = false;
    unsigned dropped_ = 0;
};

} // namespace viewer
