#include "Microstructure.hpp"
#include "LiveTypes.hpp"

namespace trading_app_cli::live {
Wide addWide(Wide a, Wide b) {
    Wide result;
    if (__builtin_add_overflow(a, b, &result))
        throw std::overflow_error("microstructure sum");
    return result;
}

std::optional<std::int64_t> signedVolume(const Trade &t) {
    if (t.quantity_atoms <= 0) throw std::invalid_argument("invalid quantity");
    switch (t.aggressor()) {
    case AggressorSide::Buy: return t.quantity_atoms;
    case AggressorSide::Sell: return -t.quantity_atoms;
    default: return {};
    }
}

Flow flow(const Bar &b) {
    if (!b.classified) return {};
    const auto &v = *b.classified;
    const Wide known = Wide(v.buy_atoms) + v.sell_atoms;
    const Wide count = Wide(v.buy_count) + v.sell_count;
    if (v.buy_atoms < 0 || v.sell_atoms < 0 || v.unknown_atoms < 0 ||
        known + v.unknown_atoms != b.volume_atoms || count + v.unknown_count != b.trade_count)
        throw std::invalid_argument("classified conservation");
    Flow f;
    f.known = static_cast<std::int64_t>(known);
    if (known) {
        f.delta = v.buy_atoms - v.sell_atoms;
        f.volume_imbalance = double(*f.delta) / f.known;
    }
    if (count) f.count_imbalance = double(Wide(v.buy_count) - v.sell_count) / double(count);
    return f;
}

void CumulativeFlow::append(const Bar &b) {
    const auto f = flow(b);
    auto next = *this;
    next.known = addWide(known, f.known);
    next.unknown = addWide(unknown, b.volume_atoms - f.known);
    next.current.reset();
    if (f.delta) next.current = next.sum = addWide(sum, *f.delta);
    *this = next;
}

Wide product(Wide price, Wide quantity) {
    Wide result;
    if (price <= 0 || quantity <= 0) throw std::invalid_argument("non-positive VWAP input");
    if (__builtin_mul_overflow(price, quantity, &result)) throw std::overflow_error("VWAP product");
    return result;
}

void WeightedPrice::insert(WeightedPrice w) {
    if (w.numerator <= 0 || w.quantity <= 0) throw std::invalid_argument("invalid VWAP contribution");
    *this = {addWide(numerator, w.numerator), addWide(quantity, w.quantity)};
}
void WeightedPrice::evict(WeightedPrice w) {
    if (w.numerator <= 0 || w.quantity <= 0 || w.numerator > numerator || w.quantity > quantity)
        throw std::overflow_error("VWAP eviction");
    *this = {numerator - w.numerator, quantity - w.quantity};
}
std::optional<long double> WeightedPrice::atoms() const noexcept {
    if (quantity <= 0) return {};
    return static_cast<long double>(numerator) / quantity;
}

void TradeAnalytics::configure(std::size_t period) {
    if (!period || period > 10000) throw std::invalid_argument("VWAP period outside 1..10000");
    if (period == totals_.period) return;
    std::vector<WeightedPrice> replacement(period);
    ring_.swap(replacement);
    totals_.period = period;
    totals_.samples = totals_.cursor = 0;
    totals_.rolling = {};
    ++totals_.revision;
}

void TradeAnalytics::reset() noexcept {
    auto period = totals_.period;
    totals_ = {};
    totals_.period = period;
}

// The builder can release at most four minutes in one timer. Stage even
// wraparound evictions before writing a single ring slot or sealed result.
void TradeAnalytics::seal(std::vector<Bar> &batch) {
    std::array<TradeTotals,4> staged;
    if (batch.size() > staged.size()) throw std::length_error("bar batch");
    auto next = totals_;
    auto value = [&](std::size_t i) {
        const auto &b = batch[i];
        return WeightedPrice{b.notional.value(), b.volume_atoms};
    };
    for (std::size_t i = 0; i < batch.size(); ++i) {
        next.cvd.append(batch[i]);
        if (next.ready())
            next.rolling.evict(i >= next.period ? value(i-next.period) : ring_[next.cursor]);
        else ++next.samples;
        next.rolling.insert(value(i));
        next.session.insert(value(i));
        next.cursor = (next.cursor + 1) % next.period;
        staged[i] = next;
    }
    for (std::size_t i = 0; i < batch.size(); ++i) {
        ring_[totals_.cursor] = value(i);
        totals_ = staged[i];
        batch[i].finalized = totals_;
    }
}

std::optional<Liquidity> liquidity(const LiveQuote &q) {
    const auto b = q.bid.units, a = q.ask.units;
    if (b <= 0 || a < b) return {};
    Liquidity l;
    l.spread = a-b;
    l.mid = b + l.spread / 2.L;
    l.bps = 10000.L * l.spread / l.mid;
    const auto B = q.bid_size.atoms(), A = q.ask_size.atoms();
    if (B && A) {
        const Wide size = Wide(*B) + *A;
        l.obi = static_cast<long double>(*B - *A) / size;
        l.micro = WeightedPrice{addWide(product(a,*B), product(b,*A)), size}.atoms();
    }
    return l;
}

Wide eventOfi(const LiveQuote &p, const LiveQuote &q) {
    const Wide B0 = p.bid_size.atoms().value(), B1 = q.bid_size.atoms().value();
    const Wide A0 = p.ask_size.atoms().value(), A1 = q.ask_size.atoms().value();
    const Wide bid = q.bid.units > p.bid.units ? B1 : q.bid.units < p.bid.units ? -B0 : B1-B0;
    const Wide ask = q.ask.units < p.ask.units ? -A1 : q.ask.units > p.ask.units ? A0 : A0-A1;
    return addWide(bid, ask);
}

std::optional<QuotePoint> QuoteAnalytics::advance(EventTime receipt) {
    const EventTime minute = std::chrono::floor<std::chrono::minutes>(receipt);
    if (started && minute <= point.interval.start) return {};
    std::optional<QuotePoint> closed;
    if (started) closed = point;
    started = true;
    point.interval = {};
    point.interval.start = minute;
    point.interval.complete = baseline.has_value();
    return closed;
}

void QuoteAnalytics::interrupt(BookStatus reason) {
    if (baseline) {
        ++point.interval.breaks;
        ++point.segment;
    }
    point.interval.complete = false;
    if (reason == BookStatus::Invalid || reason == BookStatus::MissingSize)
        ++point.interval.invalid;
    baseline.reset();
    point.prices.reset();
    point.cumulative.reset();
    event.reset();
    status = reason;
}

void QuoteAnalytics::observe(const LiveQuote &q, EventTime receipt) {
    const auto prices = liquidity(q);
    if (!prices || !started || receipt < point.interval.start || (baseline && receipt < point.observed)) {
        interrupt(BookStatus::Invalid);
        return;
    }
    if (!prices->obi) {
        interrupt(BookStatus::MissingSize);
    } else {
        auto &interval = point.interval;
        if (baseline) {
            const Wide e = eventOfi(*baseline, q);
            const Wide total = addWide(point.cumulative.value_or(0), e);
            interval.ofi = addWide(interval.ofi.value_or(0), e);
            point.cumulative = total;
            event = e;
            ++interval.transitions;
        }
        ++interval.eligible;
        baseline = q;
        status = BookStatus::Valid;
    }
    point.observed = receipt;
    point.prices = prices;
}
}
