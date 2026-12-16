#pragma once
#include "live/LiveProcessor.hpp"
#include "marketdata/live/LiveEventQueue.hpp"
#include "marketdata/live/LiveTypes.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
namespace trading_app_cli::live {
class LivePipeline {
  public:
    using StreamRunner =
        std::function<void(const Configuration &, LiveEventQueue<Envelope> &, std::atomic<bool> &,
                           std::atomic<bool> &, std::chrono::steady_clock::time_point)>;
    explicit LivePipeline(Configuration configuration, StreamRunner stream = {});
    ~LivePipeline();
    LivePipeline(const LivePipeline &) = delete;
    LivePipeline &operator=(const LivePipeline &) = delete;
    void requestStop();
    bool finished() const { return network_done_ && processing_done_; }
    Snapshot snapshot() const;
    // Sole GUI consumer releases capacity after copying a published batch.
    void acknowledge(std::uint64_t through);
    // Submit only from the GUI thread. FIFO settlement relies on one queue producer.
    std::uint64_t setIndicatorPeriod(std::size_t);
    std::uint64_t startPaper(SessionConfiguration);
    std::uint64_t stopPaper();

  private:
    friend struct PipelineProbe;
    using DispatchHook = std::function<void(const Input &, const ProcessorState &)>;
    LivePipeline(Configuration, StreamRunner, DispatchHook);
    std::uint64_t command(Input);
    void closeAdmission();
    void network();
    void process();
    void publish(Snapshot);
    Configuration config_;
    StreamRunner stream_;
    DispatchHook beforeDispatch_;
    LiveEventQueue<Envelope> input_;
    static constexpr std::size_t capacity = 32;
    LiveEventQueue<Input> commands_{capacity + 1}; // reserve the last slot for Stop
    std::mutex admission_;
    bool closed_{};
    std::uint64_t next_command_{};
    std::atomic<std::uint64_t> consumed_{0};
    std::atomic<bool> stop_{false}, network_done_{false}, processing_done_{false}, overflow_{false};
    mutable std::mutex mutex_;
    Snapshot snapshot_;
    std::thread network_, processor_;
    std::string session_;
    std::chrono::steady_clock::time_point origin_;
};
} // namespace trading_app_cli::live
