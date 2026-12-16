#include "strategy/VNMomentumStrategy.hpp"
#include "core/Validation.hpp"

#include <cmath>
#include <stdexcept>
#include <utility>
#include <algorithm>

namespace trading_app_cli {
namespace {
double simpleReturn(Price from, Price to) {
    // Validated prices are positive, so their signed difference fits in int64_t.
    // Subtract before conversion to retain even a one-unit move above 2^53.
    return static_cast<double>(to.units - from.units) / static_cast<double>(from.units);
}

double computeScore(const std::deque<Price>& closes, std::size_t lookback, double volFloor) {
    if (closes.size() != lookback + 1)
        throw std::logic_error("computeScore: incorrect window size");

    // Welford's centered sum of squares avoids subtracting nearly equal moments.
    double mean = 0.0;
    double m2 = 0.0;
    for (std::size_t i = 1; i <= lookback; ++i) {
        const double r = simpleReturn(closes[i - 1], closes[i]);
        const double delta = r - mean;
        mean += delta / static_cast<double>(i);
        m2 += delta * (r - mean);
    }

    const double variance = m2 / static_cast<double>(lookback - 1);
    const double sigma = std::max(std::sqrt(variance), volFloor);
    return simpleReturn(closes.front(), closes.back()) / sigma;
}
} //namespace

VNMomentumStrategy::VNMomentumStrategy(Instrument instrument, StrategyId id,
    std::size_t lookback, Quantity buyQuantity, double threshold, double volFloor):
    instrument_(std::move(instrument)),
    id_(std::move(id)),
    lookback_(lookback),
    buy_quantity_(buyQuantity),
    threshold_(threshold),
    vol_floor_(volFloor)
{
    validateInstrument(instrument_);
    if (id_.empty()
    || lookback_ < 2
    || buy_quantity_ <= 0
    || lookback_ == std::numeric_limits<std::size_t>::max()
    || lookback_ + 1 > closes_.max_size()
    || !std::isfinite(threshold_) || threshold_ < 0.0
    || !std::isfinite(vol_floor_) || vol_floor_ <= 0.0)
        throw std::invalid_argument("Invalid risk-adjusted momentum configuration");
}

OrderRequest VNMomentumStrategy::makeRequest(Side side, Quantity quantity) const{
    return {instrument_, id_, side, quantity, OrderType::Market};
}

std::vector<OrderRequest> VNMomentumStrategy::onBar(const BarEvent& bar, const PortfolioSnapshot& portfolio,
        const PendingOrderView& pending)
{
    validateHistoricalBar(bar, instrument_);
    closes_.push_back(bar.close);

    if (closes_.size() > lookback_ + 1) 
        closes_.pop_front();
    if (closes_.size() < lookback_ + 1 || pending.hasPending(instrument_.id)) 
        return {};
    Quantity held = 0;
    for (const auto& position : portfolio.positions) {
        if (position.instrument.id == instrument_.id) {
            if (position.instrument != instrument_ || position.quantity < 0)
                throw std::logic_error("Invalid strategy portfolio observation");
            held = position.quantity;
            break;
        }
    }
    const double S = computeScore(closes_, lookback_, vol_floor_);

    if (S > threshold_ && held == 0)
        return {makeRequest(Side::Buy, buy_quantity_)};

    if (S < -threshold_ && held > 0)
        return {makeRequest(Side::Sell, held)};

    return {};
}
void VNMomentumStrategy::reset()
{
    closes_.clear();
}

} // namespace trading_app_cli