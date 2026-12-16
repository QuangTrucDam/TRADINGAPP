#pragma once
#include "live/LiveFailure.hpp"
#include "marketdata/live/LiveEventQueue.hpp"
#include <filesystem>
#include <thread>

namespace trading_app_cli::live {
struct RecorderOptions {
    std::size_t capacity{4096}, limit{64 * 1024 * 1024};
    std::function<void()> beforeWrite;
};
class SessionRecorder {
  public:
    explicit SessionRecorder(const std::filesystem::path &path, RecorderOptions options = {},
                             FailureState *failure = nullptr);
    ~SessionRecorder();
    bool append(std::string line);
    void close() noexcept { queue_.close(); }
    bool failed() const { return failed_.load(); }
    bool done() const { return done_.load(); }
    std::size_t highWater() const { return queue_.highWater(); }
    std::size_t depth() const { return queue_.depth(); }
    std::uint64_t overflows() const { return queue_.rejected(); }

  private:
    void fail(FailureCause cause) noexcept;
    FailureState *failure_;
    LiveEventQueue<std::string> queue_;
    std::atomic<bool> failed_{false}, done_{false};
    std::thread writer_;
};
}
