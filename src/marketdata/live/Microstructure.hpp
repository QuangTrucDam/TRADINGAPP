#pragma once
#include "live/LiveSession.hpp"
#include <cstdint>
#include <optional>

namespace trading_app_cli::live {
struct Bar;
struct Trade;

// Analytics only. Price and quantity inputs remain positive int64 atoms.
using Wide = __int128_t;
Wide addWide(Wide a, Wide b);
std::optional<std::int64_t> signedVolume(const Trade &);

struct Flow {
    std::int64_t known{};
    std::optional<std::int64_t> delta;
    std::optional<double> volume_imbalance, count_imbalance;
    bool operator==(const Flow &) const = default;
};
Flow flow(const Bar &);

struct CumulativeFlow {
    Wide known{}, unknown{}, sum{};
    std::optional<Wide> current;
    void append(const Bar &);
    bool operator==(const CumulativeFlow &) const = default;
};

Wide product(Wide price, Wide quantity);
struct WeightedPrice {
    Wide numerator{}, quantity{};
    void insert(WeightedPrice);
    void evict(WeightedPrice);
    std::optional<long double> atoms() const noexcept;
    bool operator==(const WeightedPrice &) const = default;
};

struct TradeTotals {
    CumulativeFlow cvd;
    WeightedPrice session, rolling;
    std::size_t period{20}, samples{}, cursor{};
    std::uint64_t revision{};
    bool ready() const noexcept { return samples == period; }
    bool operator==(const TradeTotals &) const = default;
};

class TradeAnalytics {
  public:
    void configure(std::size_t period);
    void reset() noexcept;
    void seal(std::vector<Bar> &batch);
    const TradeTotals &totals() const noexcept { return totals_; }
  private:
    TradeTotals totals_;
    std::vector<WeightedPrice> ring_{totals_.period};
};

struct Liquidity {
    std::int64_t spread{};
    long double mid{}, bps{};
    std::optional<long double> micro, obi;
    bool operator==(const Liquidity &) const = default;
};
std::optional<Liquidity> liquidity(const LiveQuote &);

enum class BookStatus { Waiting, Valid, MissingSize, Invalid, Stale, Disconnected };

struct QuoteInterval {
    EventTime start{};
    std::uint64_t eligible{}, transitions{}, invalid{}, breaks{};
    std::optional<Wide> ofi;
    bool complete{};
    bool operator==(const QuoteInterval &) const = default;
};

struct QuotePoint {
    QuoteInterval interval;
    std::optional<Wide> cumulative;
    std::uint64_t segment{};
    std::optional<Liquidity> prices;
    EventTime observed{};
    bool operator==(const QuotePoint &) const = default;
};

Wide eventOfi(const LiveQuote &previous, const LiveQuote &current);

// The ordering key in LiveProcessor survives a break. The comparable
// baseline here is valid only for the current healthy, sized quote segment.
struct QuoteAnalytics {
    BookStatus status{BookStatus::Waiting};
    std::optional<LiveQuote> baseline;
    std::optional<Wide> event;
    QuotePoint point;
    bool started{};
    std::optional<QuotePoint> advance(EventTime receipt);
    void interrupt(BookStatus reason);
    void observe(const LiveQuote &, EventTime receipt);
    bool operator==(const QuoteAnalytics &) const = default;
};

struct MicrostructureSnapshot {
    TradeTotals trades;
    std::optional<std::int64_t> last_signed;
    QuoteAnalytics book;
    std::vector<QuotePoint> intervals;
    bool operator==(const MicrostructureSnapshot &) const = default;
};
}
