#pragma once
#include "live/LiveProcessor.hpp"
#include "marketdata/live/LiveEventQueue.hpp"
#include "marketdata/live/LiveTypes.hpp"
#include "recording/SessionRecorder.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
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
    Snapshot snapshot(std::chrono::milliseconds age = defaultQuoteAge) const;
    void acknowledge(std::uint64_t through);
    std::uint64_t setRollingPeriod(std::size_t);
    std::uint64_t setIndicatorPeriod(std::size_t);
    std::uint64_t startPaper(SessionConfiguration);
    std::uint64_t stopPaper();

  private:
    friend struct PipelineProbe;
    friend struct FailureProbe;
    friend struct PaperProbe;
    enum class Stage { NetworkStart, Initialize, AfterApply, Record, Cleanup, Finish, Publish };
    struct Hooks {
        RecorderOptions recorder;
        std::function<std::pair<std::int64_t, EventTime>(const Envelope &)> dispatchClock;
        std::function<void(Stage, const ProcessorState *)> point;
    };
    using DispatchHook = std::function<void(const Input &, const ProcessorState &)>;
    LivePipeline(Configuration, StreamRunner, DispatchHook, Hooks = {});
    void checkpoint(Stage stage, const ProcessorState *state = nullptr) {
        if (hooks_.point)
            hooks_.point(stage, state);
    }
    std::uint64_t command(Input);
    void closeAdmission();
    void network() noexcept;
    void process() noexcept;
    void runProcessor();
    void settleRemaining();
    void complete(Snapshot &);
    void waitProducer();
    struct ProducerExit {
        LivePipeline &owner;
        ~ProducerExit() noexcept;
    };
    void publish(Snapshot);
    DepthMailbox depth_;
    Configuration config_;
    StreamRunner stream_;
    DispatchHook beforeDispatch_;
    Hooks hooks_;
    FailureState failure_;
    LiveEventQueue<Envelope> input_;
    static constexpr std::size_t capacity = 32;
    LiveEventQueue<Input> commands_{capacity + 1};
    std::mutex admission_;
    bool closed_{};
    std::uint64_t next_command_{};
    std::atomic<std::uint64_t> consumed_{0}, verified_epoch_{0};
    std::atomic<bool> network_done_{false}, processing_done_{false}, overflow_{false};
    mutable std::mutex mutex_;
    Snapshot snapshot_, work_, fallback_;
    std::uint64_t command_in_flight_{};
    std::thread network_, processor_;
    std::string session_;
    std::chrono::steady_clock::time_point origin_;
};
}
