#include "LiveBarBuilder.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace trading_app_cli::live {
void ClassifiedVolume::add(AggressorSide side, std::int64_t atoms) {
    auto credit = [atoms](std::int64_t &volume, std::uint64_t &count) {
        if (atoms <= 0) throw std::invalid_argument("invalid quantity");
        if (volume > INT64_MAX - atoms || count == UINT64_MAX)
            throw std::overflow_error("classified volume or count overflow");
        volume += atoms;
        ++count;
    };
    switch (side) {
    case AggressorSide::Buy: return credit(buy_atoms, buy_count);
    case AggressorSide::Sell: return credit(sell_atoms, sell_count);
    default: return credit(unknown_atoms, unknown_count);
    }
}
LiveBarBuilder::LiveBarBuilder(std::chrono::milliseconds grace, bool classifyTrades, bool analytics)
    : grace_(grace), classify_(classifyTrades), analytics_(analytics && classifyTrades) {
    if (grace.count() < 0) throw std::invalid_argument("negative bar grace");
}
bool LiveBarBuilder::add(const Trade& t, std::uint64_t ingest) {
    if (t.time < watermark_ || t.time < skip_until_) { ++late_; return false; }
    if (t.price.units <= 0 || t.quantity_atoms <= 0) throw std::invalid_argument("invalid trade");
    auto start = std::chrono::floor<std::chrono::minutes>(t.time);
    const auto it = pending_.find(start);
    if (it == pending_.end() && pending_.size() >= 4) throw std::runtime_error("bar window exceeded");
    // All checks operate on a local candidate. A failed node allocation leaves no empty minute.
    Pending p = it == pending_.end() ? Pending{} : it->second;
    auto key = std::tuple{t.time,ingest};
    if (!p.bar.trade_count) {
        p.bar = Bar{start,start+std::chrono::minutes(1),t.price,t.price,t.price,t.price,0,0};
        if (classify_) p.bar.classified.emplace();
        p.first = p.last = key;
    }
    if (p.bar.trade_count >= 1'000'000) throw std::runtime_error("bar trade count limit");
    if (t.quantity_atoms > std::numeric_limits<std::int64_t>::max() - p.bar.volume_atoms)
        throw std::overflow_error("bar volume overflow");
    if (p.bar.classified) p.bar.classified->add(t.aggressor(), t.quantity_atoms);
    if (analytics_)
        p.bar.notional = addWide(p.bar.notional.value_or(0), product(t.price.units, t.quantity_atoms));
    p.bar.volume_atoms += t.quantity_atoms;
    p.bar.high.units = std::max(p.bar.high.units,t.price.units);
    p.bar.low.units = std::min(p.bar.low.units,t.price.units);
    if (key < p.first) { p.first=key; p.bar.open=t.price; }
    if (key >= p.last) { p.last=key; p.bar.close=t.price; }
    ++p.bar.trade_count;
    if (analytics_) p.bar.direction = flow(p.bar);
    if (it == pending_.end()) pending_.emplace(start,p);
    else it->second = p;
    return true;
}
std::vector<Bar> LiveBarBuilder::advance(EventTime now, TradeAnalytics *analytics) {
    std::vector<Bar> out;
    if (!pending_.empty() && pending_.begin()->second.bar.end <= now - grace_)
        out.reserve(pending_.size());
    // Advancing to complete UTC minute boundaries also seals empty intervals.
    const auto through = std::max(sealed_through_, EventTime{std::chrono::floor<std::chrono::minutes>(now-grace_)});
    const auto watermark = std::max(watermark_, through);
    auto end = pending_.begin();
    while (end != pending_.end() && end->second.bar.end <= watermark) {
        out.push_back(end++->second.bar);
        out.back().sequence = sequence_ + out.size();
    }
    if (analytics && !out.empty()) analytics->seal(out);
    sealed_through_ = through;
    watermark_ = watermark;
    sequence_ += out.size();
    pending_.erase(pending_.begin(), end);
    return out;
}
void LiveBarBuilder::invalidate(EventTime now) {
    pending_.clear(); skip_until_=std::chrono::floor<std::chrono::minutes>(now)+std::chrono::minutes(1);
    watermark_=std::max(watermark_,skip_until_);
}
void LiveBarBuilder::inspect(PendingEvidence &out) const noexcept {
    std::size_t n = 0;
    for (const auto &[start,p] : pending_) {
        if (p.bar.notional) out[n++] = {start, *p.bar.notional, *p.bar.classified};
    }
    while (n < out.size() && out[n].notional) out[n++] = {};
}
std::optional<Bar> LiveBarBuilder::forming() const {
    if (pending_.empty()) return std::nullopt;
    return pending_.rbegin()->second.bar;
}
}
