#pragma once
#include "Worker.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace viewer {

// This PC's clipboard, or a pretended one in the tests. Used from two threads.
class LocalClipboard {
public:
    enum class Content { Text, NotSent, TooLarge, Busy }; // NotSent: no text, or marked as nobody else's business
    virtual ~LocalClipboard() = default;
    virtual uint32_t sequence() = 0; // another number after every change
    virtual Content read(std::string& text) = 0;
    virtual bool write(const std::string& text) = 0;
};

// The remote PC's. Both return an HTTP status, 0 if the host was not reached.
class RemoteClipboard {
public:
    virtual ~RemoteClipboard() = default;
    virtual int get(std::string& text) = 0;
    virtual int put(const std::string& text) = 0;
};

// Keeps the text on both clipboards the same while the window is in front, and only then. What was copied last wins;
// if both changed meanwhile, this PC's does. No message, log or file ever holds any of the text.
//
// All but the work itself happens on the window's thread, and nothing there waits.
class ClipboardLink {
public:
    static constexpr uint64_t kGraceMs = 1000; // for a copy made just before leaving the window
    enum class Problem { None, NotSent, TooLarge, Failed, Refused };

    // Called on the window's thread.
    struct Events {
        std::function<void()> sending;            // a paste has to wait from now on
        std::function<void(Problem)> sent;        // it need not wait any longer. A Problem: the remote PC did not get it
        std::function<void()> remoteIsNewer;      // whatever was not sent no longer matters
    };
    // toWindow runs something on the window's thread.
    ClipboardLink(std::unique_ptr<LocalClipboard> local, std::function<void(std::function<void()>)> toWindow, Events events)
        : local_(std::move(local)), toWindow_(std::move(toWindow)), events_(std::move(events)) {}

    void setOn(bool on);
    // nullptr: not connected. fresh: not the same connection coming back.
    void connect(std::shared_ptr<RemoteClipboard> remote, bool fresh);
    void setFront(bool front, uint64_t nowMs);
    void localChanged() { look(); }
    // text: what is on the remote clipboard now; nothing if it has to be asked for.
    void remoteChanged(std::optional<std::string> text, uint64_t nowMs);
    bool refused() const { return refused_; }

private:
    struct Mark { // of the text both have, instead of the text
        size_t size = 0, hash = 0;
        bool operator==(const Mark&) const = default;
    };
    static Mark mark(const std::string& text) { return {text.size(), std::hash<std::string>{}(text)}; }
    void look();
    void send();
    void take(std::optional<std::string> text);
    void refuse();

    std::unique_ptr<LocalClipboard> local_;
    std::function<void(std::function<void()>)> toWindow_;
    Events events_;
    std::shared_ptr<RemoteClipboard> remote_;
    std::atomic<unsigned> connection_ = 0;
    std::atomic<uint32_t> seen_ = 0; // the local change dealt with last; 0 for none
    int sending_ = 0;
    uint64_t leftAt_ = 0;
    bool on_ = true, front_ = false, missed_ = false, refused_ = false, everFront_ = false;
    Mark both_; // on the worker's thread only
    Worker worker_; // last: it uses the others
};

} // namespace viewer
