#pragma once
#include "live/LiveFailure.hpp"
#include "marketdata/live/LiveEventQueue.hpp"
#include "marketdata/live/LiveTypes.hpp"
#include <atomic>
#include <functional>
namespace trading_app_cli::live {
// Optional fixture controls are only accepted with a loopback WS endpoint.
struct ProviderFixture {
    int http_port{};
    std::function<void()> subscribed;
};
void runProviderStream(const Configuration &, LiveEventQueue<Envelope> &, std::atomic<bool> &stop,
                       std::atomic<bool> &overflow, std::chrono::steady_clock::time_point origin,
                       const std::string &loopback_test_endpoint = {},
                       const ProviderFixture *fixture = nullptr, FailureState *failure = nullptr);
} // namespace trading_app_cli::live
