#pragma once
#include "LiveSession.hpp"
#include "indicators/IndicatorSeries.hpp"
#include "marketdata/live/LiveBarBuilder.hpp"
#include "marketdata/live/DepthAnalytics.hpp"
#include <deque>
#include <map>
namespace trading_app_cli::live {
struct Input {
    enum class Kind {
        Connected,
        Subscribed,
        Heartbeat,
        Trade,
        Quote,
        Timer,
        Gap,
        Reject,
        Start,
        Stop,
        Indicator,
        Rolling,
        End,
        Failure,
        Depth
    } kind{Kind::Timer};
    std::uint64_t sequence{}, command_id{};
    EventTime time{};
    std::int64_t clock_ns{}, receipt_ns{};
    std::string reason, session_id;
    std::optional<Trade> trade;
    std::optional<LiveQuote> quote;
    std::optional<SessionConfiguration> configuration;
    std::size_t period{14};
    std::uint64_t epoch{}, envelope_sequence{}, observation_index{};
    std::optional<EventTime> receipt_utc, dispatch_utc;
    bool discarded_batch{};
    DepthMessage depth{};
};
struct ProcessingResult {
    std::vector<Bar> bars;
    std::vector<SessionTransition> transitions;
    std::string quality;
    std::optional<QuotePoint> closed_interval;
};
enum class MarketPolicy { R3D, E1, E2 };
struct DepthCheckpoint {
    std::vector<DepthLevel> bids,asks;
};
struct ProcessorState {
    std::shared_ptr<const DepthView> depth;
    std::shared_ptr<const DepthCheckpoint> checkpoint;
    std::optional<MicrostructureSnapshot> analytics;
    LiveBarBuilder::PendingEvidence pending{};
    ChannelHealth channels;
    QuoteQuality quote_quality;
    std::string feed_state{"Disconnected"}, error;
    bool connected{}, subscribed{}, failed{};
    std::uint64_t processed{}, trades{}, quotes{}, rejected{}, duplicates{}, gaps{}, reconnects{}, late{},
        command_ack{};
    EventTime now{}, watermark{}, sealed_through{};
    std::uint64_t indicator_resets{}, discarded_batches{};
    std::int64_t clock_ns{};
    std::optional<Trade> last;
    TradeTape tape;
    std::uint64_t trade_conflicts{};
    std::optional<LiveQuote> quote;
    std::optional<EventTime> heartbeat;
    std::optional<Bar> forming;
    std::vector<Bar> bars;
    std::size_t indicator_period{14}, warmup{};
    std::optional<double> sma, ema, rsi;
    PaperSnapshot paper;
};
class LiveProcessor {
  public:
    explicit LiveProcessor(std::string symbol);
    LiveProcessor(std::string symbol, Provider provider, PaperPolicy policy = PaperPolicy::R5,
                  MarketPolicy market = MarketPolicy::E2, DepthConfig depth = {});
    DepthRequest pendingDepth() const { return sync_ ? sync_->pending() : DepthRequest{}; }
    void projectEarlier(std::vector<Bar> &out) const { builder_.projectEarlier(out); }
    void abortSession();
    ProcessingResult apply(const Input &);
    const ProcessorState &state() const { return state_; }

  private:
    std::optional<DepthSync> sync_;
    DepthBook depth_;
    std::uint64_t revisions_{};
    void updateDepth(const Input &);
    void invalidate(EventTime now);
    void collect(ProcessingResult &);
    std::string symbol_;
    Provider provider_;
    PaperPolicy policy_;
    MarketPolicy market_;
    bool admit(const Trade &, std::uint64_t sequence);
    ProcessorState state_;
    LiveBarBuilder builder_;
    TradeAnalytics trades_;
    void updateBook(const Input &, ProcessingResult &);
    IndicatorSeries indicators_;
    std::unique_ptr<LiveSession> session_;
    std::map<std::uint64_t, std::uint64_t> ids_;
    std::deque<std::pair<std::uint64_t, EventTime>> id_order_;
    // The sequence baseline survives temporary loss of display eligibility.
    std::optional<LiveQuote> baseline_;
    bool tagged_epoch_{};
    std::int64_t connected_ns_{};
    std::optional<EventTime> receipt_origin_, dispatch_origin_;
    bool checkClocks(const Input &);
    EventTime eventFrontier(const Input &) const;
};
}
