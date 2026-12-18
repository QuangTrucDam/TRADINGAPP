#include "LiveFeedController.hpp"
#include "marketdata/live/LiveConfiguration.hpp"
#include <stdexcept>
namespace trading_app_desktop {
using namespace trading_app_cli::live;
void LiveFeedController::connectFeed(const QString &symbol, bool enable_bidask, DepthConfig depth) {
    if (busy())
        throw std::logic_error("Previous connection is still active/cleaning up");
    auto env = readDotEnv(".env");
    Configuration c;
    c.symbol = symbol.toStdString();
    c.depth=depth;
    if (c.symbol != "BTCUSDT") {
        c.provider = Provider::Finnhub;
        c.api_key = configuredValue(env, "FINNHUB_API_KEY");
        c.bidask_enabled = enable_bidask || configuredValue(env, "FINNHUB_BIDASK_ENABLED") == "true";
        auto polling = configuredValue(env, "FINNHUB_BIDASK_POLL_MS");
        if (!polling.empty()) {
            try {
                c.bidask_poll_ms = std::stoi(polling);
            } catch (...) {
                throw std::invalid_argument("Invalid FINNHUB_BIDASK_POLL_MS");
            }
        }
    }
    auto dir = configuredValue(env, "LIVE_RECORDING_DIR");
    if (!dir.empty())
        c.recording_directory = dir;
    pending_command_ = 0;
    last_ = {};
    pipeline_ = std::make_unique<LivePipeline>(std::move(c));
    if (rolling_ != 20) pipeline_->setRollingPeriod(rolling_);
    if (period_ != 14)
        pipeline_->setIndicatorPeriod(period_);
}
void LiveFeedController::connectDemo() {
    if (busy())
        throw std::logic_error("Disconnect current feed before starting demo");
    Configuration c;
    c.provider = Provider::Finnhub;
    c.symbol = "AAPL";
    c.synthetic = true;
    auto env = readDotEnv(".env");
    auto dir = configuredValue(env, "LIVE_RECORDING_DIR");
    if (!dir.empty())
        c.recording_directory = dir;
    pending_command_ = 0;
    last_ = {};
    pipeline_ = std::make_unique<LivePipeline>(std::move(c));
    if (rolling_ != 20) pipeline_->setRollingPeriod(rolling_);
}
void LiveFeedController::disconnectFeed() {
    if (pipeline_)
        pipeline_->requestStop();
}
std::uint64_t LiveFeedController::setRollingPeriod(std::size_t n) {
    if (!n || n > 10000) throw std::invalid_argument("VWAP period outside 1..10000");
    const auto id = pipeline_ ? pipeline_->setRollingPeriod(n) : 0;
    rolling_ = n;
    return id;
}
std::uint64_t LiveFeedController::setIndicatorPeriod(std::size_t n) {
    period_ = n;
    if (pipeline_)
        return pipeline_->setIndicatorPeriod(n);
    return 0;
}
std::uint64_t LiveFeedController::startPaper(SessionConfiguration c) {
    if (!pipeline_)
        throw std::logic_error("Connect a feed first");
    if (pendingCommand())
        throw std::logic_error("Previous session command pending");
    pending_command_ = pipeline_->startPaper(std::move(c));
    return pending_command_;
}
std::uint64_t LiveFeedController::stopPaper() {
    if (!pipeline_)
        return 0;
    pending_command_ = pipeline_->stopPaper();
    return pending_command_;
}
Snapshot LiveFeedController::poll(std::chrono::milliseconds age) {
    return pollImpl({}, age);
}
Snapshot LiveFeedController::pollImpl(const std::function<void()> &afterCopy, std::chrono::milliseconds age) {
    if (pipeline_) {
        last_ = pipeline_->snapshot(age);
        if (afterCopy)
            afterCopy();
        if (pipeline_->finished()) {
            last_ = pipeline_->snapshot(age);
            pipeline_.reset();
            pending_command_ = 0;
        } else if (!last_.outcomes.empty()) {
            pipeline_->acknowledge(last_.command_ack);
        }
    }
    return last_;
}
}
