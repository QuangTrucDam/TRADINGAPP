#pragma once
#include "live/LiveFailure.hpp"
#include "marketdata/live/LiveEventQueue.hpp"
#include "marketdata/live/LiveTypes.hpp"
#include <atomic>
#include <functional>
namespace trading_app_cli::live {
class RetryBudget {
  public:
    bool retry(std::uint64_t epoch, std::uint64_t verified) {
        if (epoch && epoch == verified && epoch != reset_epoch_) {
            failures_ = 0;
            reset_epoch_ = epoch;
        }
        if (failures_ == 5)
            return false;
        ++failures_;
        return true;
    }
    int delayMs() const { return failures_ ? 1000 << (failures_ - 1) : 0; }
    bool alternate() const { return failures_ % 2; }
  private:
    int failures_{};
    std::uint64_t reset_epoch_{};
};
// Optional fixture controls are only accepted with a loopback WS endpoint.
struct ProviderFixture {
    int http_port{};
    std::function<void()> subscribed;
};
void runProviderStream(const Configuration &, LiveEventQueue<Envelope> &, std::atomic<bool> &stop,
                       std::atomic<bool> &overflow, std::chrono::steady_clock::time_point origin,
                       const std::string &loopback_test_endpoint = {},
                       const ProviderFixture *fixture = nullptr, FailureState *failure = nullptr,
                       const std::atomic<std::uint64_t> *verified_epoch = nullptr,
                       DepthMailbox *depth = nullptr);
} // namespace trading_app_cli::live
