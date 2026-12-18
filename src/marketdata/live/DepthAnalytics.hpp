#pragma once
#include "DepthBook.hpp"
#include "Microstructure.hpp"

namespace trading_app_cli::live {
struct DepthRow {
    DepthLevel level;
    Wide cumulative{}, notional{};
};
struct DepthView {
    DepthStatus status;
    DepthCoverage bid,ask;
    std::vector<DepthRow> bids,asks;
    bool valid(std::int64_t now) const { return status.fresh(now) && !bids.empty() && !asks.empty(); }
};
struct DepthMetrics {
    Wide bids{},asks{};
    WeightedPrice bid,ask;
    std::optional<long double> obi,bid_share,ask_share;
    bool complete{};
};
struct DepthBand {
    Wide bids{},asks{};
    bool bid_complete{},ask_complete{};
};
enum class EstimateStatus { InvalidBook, InvalidQuantity, Incomplete, Partial, Full };
struct DepthEstimate {
    EstimateStatus status{};
    std::uint64_t epoch{},generation{},update{};
    bool valid{},covered{};
    std::int64_t requested{},filled{},remaining{};
    std::size_t levels{};
    Price reference{},worst{};
    Wide notional{},cost{};
    std::optional<long double> vwap,slippage,bps,ratio;
};
DepthView project(const DepthBook &,const DepthStatus &,std::size_t n,std::int64_t now);
DepthMetrics metrics(const DepthView &,std::size_t n,std::int64_t now);
std::optional<DepthBand> band(const DepthBook &,const DepthStatus &,int bps,std::int64_t now);
DepthEstimate estimate(const DepthView &,bool buy,std::int64_t atoms,std::size_t n,std::int64_t now);
DepthEstimate estimate(const DepthBook &,const DepthStatus &,bool buy,std::int64_t atoms,std::int64_t now);
}
