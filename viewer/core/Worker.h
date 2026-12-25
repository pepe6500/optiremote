#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace viewer {

// Does one thing after another on a thread of its own, so that the window does not wait for the network.
class Worker {
public:
    // Waits for what is being done; the rest is dropped.
    ~Worker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    void run(std::function<void()> work) {
        {
            std::lock_guard lock(mutex_);
            waiting_.push_back(std::move(work));
        }
        changed_.notify_one();
        if (!thread_.joinable()) thread_ = std::thread([this] { loop(); });
    }

private:
    void loop() {
        for (std::unique_lock lock(mutex_);;) {
            changed_.wait(lock, [this] { return stop_ || !waiting_.empty(); });
            if (stop_) return;
            const auto work = std::move(waiting_.front());
            waiting_.pop_front();
            lock.unlock();
            work();
            lock.lock();
        }
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::function<void()>> waiting_;
    bool stop_ = false;
    std::thread thread_;
};

} // namespace viewer
