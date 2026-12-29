#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace mfa
{
// The life sign of one lane's thread, for /livez: the thread beats in every turn of its loop, before every call
// it runs and before every pass, and says what it does.
class Heartbeat
{
public:
    explicit Heartbeat(std::string name)
        : name_(std::move(name))
    {}

    // `task` must be a string literal.
    void beat(char const* task)
    {
        task_.store(task);
        last_.store(now());
    }

    // The thread has not moved for longer than `limit`.
    bool stalled(std::chrono::milliseconds limit) const { return now() - last_.load() > limit.count(); }

    // "flow <id> (<task>)"
    std::string text() const { return name_ + " (" + task_.load() + ")"; }

private:
    static std::int64_t now()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    std::string name_;
    std::atomic<char const*> task_{"start"};
    std::atomic<std::int64_t> last_{now()};
};

// The heartbeats of all lane threads of the process. A thread adds its own when it starts and takes it away when it
// ends, so a thread that hangs while its lane is being removed is still seen.
class Heartbeats
{
public:
    static Heartbeats& all()
    {
        static Heartbeats instance;
        return instance;
    }

    std::shared_ptr<Heartbeat> add(std::string name)
    {
        auto beat = std::make_shared<Heartbeat>(std::move(name));
        std::lock_guard const lock{mu_};
        beats_.push_back(beat);
        return beat;
    }

    void remove(std::shared_ptr<Heartbeat> const& beat)
    {
        std::lock_guard const lock{mu_};
        beats_.erase(std::remove(beats_.begin(), beats_.end(), beat), beats_.end());
    }

    // The threads that have not moved for longer than `limit`, comma-separated; empty when all move.
    std::string stalled(std::chrono::milliseconds limit) const
    {
        std::string out;
        std::lock_guard const lock{mu_};
        for (auto const& beat : beats_)
        {
            if (beat->stalled(limit))
            {
                out += (out.empty() ? "" : ", ") + beat->text();
            }
        }
        return out;
    }

private:
    mutable std::mutex mu_;
    std::vector<std::shared_ptr<Heartbeat>> beats_;
};
} // namespace mfa
