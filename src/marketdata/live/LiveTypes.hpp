#pragma once
#include "core/Types.hpp"
#include "Microstructure.hpp"
#include "DepthSync.hpp"
#include "live/LiveSession.hpp"
#include "live/LiveFailure.hpp"
#include "live/Performance.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace trading_app_cli::live {
inline constexpr std::int64_t quantity_scale = market_volume_scale;
struct Trade {
    EventTime time{};
    Price price{};
    std::int64_t quantity_atoms{};
    std::optional<std::uint64_t> id;
    std::optional<EventTime> event_time{}; // Exchange publication clock. time remains execution time.
    BuyerEvidence buyer{BuyerEvidence::Unavailable};
    constexpr AggressorSide aggressor() const noexcept { return classify(buyer); }
};
// Single writer. Copies in published snapshots own their own fixed storage.
class TradeTape {
  public:
    void push(const Trade &t) noexcept {
        rows_[next_] = t;
        next_ = (next_ + 1) % rows_.size();
        if (size_ < rows_.size()) ++size_;
    }
    void clear() noexcept { size_ = next_ = 0; }
    std::size_t size() const noexcept { return size_; }
    const Trade &newest(std::size_t index) const {
        if (index >= size_) throw std::out_of_range("trade tape");
        return rows_[(next_ + rows_.size() - 1 - index) % rows_.size()];
    }
  private:
    std::array<Trade,64> rows_{};
    std::size_t next_{}, size_{};
};
struct ClassifiedVolume {
    std::int64_t buy_atoms{}, sell_atoms{}, unknown_atoms{};
    std::uint64_t buy_count{}, sell_count{}, unknown_count{};
    void add(AggressorSide side, std::int64_t atoms);
    bool operator==(const ClassifiedVolume &) const = default;
};
struct Bar {
    EventTime start{}, end{};
    Price open{}, high{}, low{}, close{};
    std::int64_t volume_atoms{};
    std::uint64_t sequence{}, trade_count{};
    std::optional<ClassifiedVolume> classified{}; // absent for pre-E1 history
    std::optional<Wide> notional{}; // E2, price atoms times quantity atoms
    Flow direction{};
    std::optional<TradeTotals> finalized{};
    std::optional<long double> vwap() const noexcept {
        if (!notional) return {};
        return WeightedPrice{*notional, volume_atoms}.atoms();
    }
    std::optional<double> volumeCoverage() const noexcept {
        if (!classified || !volume_atoms) return {};
        return static_cast<double>(volume_atoms - classified->unknown_atoms) / volume_atoms;
    }
    std::optional<double> countCoverage() const noexcept {
        if (!classified || !trade_count) return {};
        return static_cast<double>(trade_count - classified->unknown_count) / trade_count;
    }
    bool operator==(const Bar &) const = default;
};
inline BarEvent asStrategyBar(const Bar& b, const Instrument& instrument) {
    return {instrument,b.start,b.end,b.open,b.high,b.low,b.close,
            b.volume_atoms / quantity_scale,b.sequence,b.volume_atoms % quantity_scale};
}
inline std::optional<BarEvent> asWholeShareBar(const Bar& b, const Instrument& instrument) {
    if (b.volume_atoms % quantity_scale) return std::nullopt;
    return asStrategyBar(b, instrument);
}
struct Configuration {
    Provider provider{Provider::Binance};
    std::string symbol{"BTCUSDT"};
    std::string recording_directory{"recordings"};
    std::string api_key;
    std::size_t queue_capacity{8192};
    bool bidask_enabled{},synthetic{};
    int bidask_poll_ms{2000};
    DepthConfig depth{};
};
struct Envelope {
    std::uint64_t sequence{};
    std::int64_t receipt_ns{};
    EventTime receipt_utc{};
    enum class Kind { Raw, Connected, Gap, Timer, Rejected, Reference, Heartbeat, Normalized, End, DepthReply } kind{Kind::Raw};
    std::string text;
    std::int64_t enqueued_ns{};
    std::uint64_t epoch{};
    std::size_t queueBytes() const { return text.size(); }
    DepthRequest request{};
    int http{}, retry_seconds{};
};
enum class CommandStatus { Applied, Rejected, Cancelled, Failed };
struct CommandOutcome {
    std::uint64_t id;
    CommandStatus status;
};
struct EnvelopeCounts {
    std::uint64_t offered{}, admitted{}, rejected{}, processed{}, failed{}, discarded{};
};
enum class Settlement { Pending, Settled, Unreconciled };
struct QuoteQuality {
    std::uint64_t epoch{}, accepted{}, duplicates{}, outdated{}, conflicts{}, invalid{},
        invalid_time{}, obsolete{};
    bool blocked{};
};
enum class ChannelStatus { Awaiting, Active, Quiet, Unavailable, Denied, Limited, Disabled };
struct ChannelHealth {
    std::optional<std::int64_t> connected_ns, ack_ns, heartbeat_ns, trade_ns, quote_ns, reference_ns;
    std::optional<EventTime> trade_time;
    std::optional<std::int64_t> first_trade_ns;
    ChannelStatus quote_status{ChannelStatus::Awaiting}, reference_status{ChannelStatus::Awaiting};
    bool require_trade{}, clock_fault{};
    bool tradeActive(EventTime utc, std::int64_t ns) const {
        using namespace std::chrono;
        if (clock_fault) return false;
        return !require_trade || (trade_ns && trade_time && *trade_ns >= 0 && ns >= *trade_ns &&
            nanoseconds(ns - *trade_ns) <= seconds(90) && utc >= EventTime{} && *trade_time >= EventTime{} &&
            *trade_time - utc <= seconds(5) && utc - *trade_time <= seconds(90));
    }
    bool stable(Provider provider, EventTime utc, std::int64_t ns) const {
        using namespace std::chrono;
        return connected_ns && trade_ns && first_trade_ns && *first_trade_ns >= 0 && tradeActive(utc, ns) &&
               *trade_ns >= *first_trade_ns && nanoseconds(*trade_ns - *first_trade_ns) >= seconds(30) &&
               (provider == Provider::Finnhub || (quote_ns && quote_status == ChannelStatus::Active &&
                ns >= *quote_ns && nanoseconds(ns - *quote_ns) <= seconds(30)));
    }
};
struct DepthView;
struct Snapshot {
    std::shared_ptr<const DepthView> depth;
    std::optional<MicrostructureSnapshot> analytics;
    ChannelHealth channels;
    ChannelStatus trade_status{ChannelStatus::Awaiting};
    QuoteQuality quote_quality;
    std::chrono::steady_clock::time_point origin{};
    bool equity_feed{};
    EnvelopeCounts envelopes;
    RecordingProgress recording_progress;
    FailureCause failure{FailureCause::None};
    std::uint32_t secondary_failures{};
    Settlement settlement{Settlement::Pending};
    bool replay_eligible{};
    std::vector<CommandOutcome> outcomes;
    std::string session, state{"Disconnected"}, error, recording, symbol, unit, entitlement;
    std::uint64_t received{}, processed{}, rejected{}, duplicates{}, late{}, gaps{}, reconnects{}, queue_high{};
    std::uint64_t version{};
    std::optional<Trade> last;
    TradeTape tape;
    std::uint64_t trade_conflicts{};
    std::optional<Price> reference_price;
    std::optional<EventTime> reference_time;
    std::optional<Bar> forming;
    std::vector<Bar> earlier_pending; // GUI only, at most three, never sealed history
    std::vector<Bar> bars;
    std::optional<double> sma, ema, rsi;
    std::size_t indicator_period{14}, warmup{};
    bool transport_healthy{}, recording_ok{};
    std::int64_t last_receipt_ns{};
    std::uint64_t command_ack{};
    std::optional<LiveQuote> quote;
    std::optional<EventTime> heartbeat;
    PaperSnapshot paper;
    PerformanceSnapshot performance;
    bool synthetic{},paper_ready{};
    EventTime logical_time{};
    std::int64_t published_ns{};

    bool paperReadyAt(std::chrono::milliseconds age, EventTime utc,
                      std::chrono::steady_clock::time_point steady) const {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(steady - origin).count();
        return equity_feed && transport_healthy && channels.tradeActive(std::max(logical_time, utc), ns) &&
               !quote_quality.blocked && quote &&
               freshQuote(*quote, std::max(logical_time, utc), ns, age);
    }

};
inline EventTime utcNow() { return std::chrono::time_point_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now()); }
}
