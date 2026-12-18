#include "Components.hpp"
#include "Metrics.hpp"
#include "Tape.hpp"
#include <random>

namespace bench {
QJsonObject microstructure(unsigned size) {
    QJsonObject j;
    Trade trade{base, {1000000000}, 12345, 1, {}, BuyerEvidence::Maker};
    LiveBarBuilder builder;
    builder.add(trade, 1);
    auto batch = builder.advance(base + 62s);
    auto &b = batch.at(0);
    CumulativeFlow cvd;
    WeightedPrice price;
    TradeAnalytics roll;
    LiveQuote x{{999990000}, {1000010000}, {}, 0, 1, DisplaySize::fromAtoms(150000000), DisplaySize::fromAtoms(50000000)};
    auto y = x;
    y.bid_size = DisplaySize::fromAtoms(90000000);
    QuoteAnalytics book;
    book.advance(base);
    j["clock"] = measure(size, [](auto i) { return i; });
    j["signed"] = measure(size, [&](auto) { return *signedVolume(trade); });
    j["delta_and_ratios"] = measure(size, [&](auto) { return *flow(b).delta; });
    j["cvd_with_flow"] = measure(size, [&](auto) { cvd.append(b); return cvd.sum; });
    j["vwap"] = measure(size, [&](auto) {
        price.insert({product(trade.price.units, trade.quantity_atoms), trade.quantity_atoms});
        return price.numerator;
    });
    j["rolling_seal"] = measure(size, [&](auto) { roll.seal(batch); return roll.totals().rolling.numerator; });
    LiveQuote bare{{999990000}, {1000010000}, {}, 0, 1};
    j["spread_mid_bps"] = measure(size, [&](auto) { return liquidity(bare)->spread; });
    j["with_micro_obi"] = measure(size, [&](auto) { return std::uint64_t(*liquidity(x)->micro); });
    j["event_ofi"] = measure(size, [&](auto) { return eventOfi(x, y); });
    j["interval"] = measure(size, [&](auto i) { book.observe(i % 2 ? x : y, base); return book.event.value_or(0); });
    ProcessorState state;
    auto &a = state.analytics.emplace();
    a.trades = roll.totals();
    a.book = book;
    a.intervals.assign(120, book.point);
    Snapshot snapshot;
    j["analytics_copy"] = measure(size, [&](auto) { snapshot.analytics = state.analytics; return snapshot.analytics->intervals.size(); });
    Input in;
    in.kind = Input::Kind::Quote;
    in.quote = x;
    state.quote = x;
    auto without = state;
    without.analytics.reset();
    j["step_control"] = measure(size, [&](auto) { return encodeStep(in, {}, without, {}).size(); });
    j["step_analytics"] = measure(size, [&](auto) { return encodeStep(in, {}, state, {}).size(); });
    j["bytes_delta"] = int(encodeStep(in, {}, state, {}).size() - encodeStep(in, {}, without, {}).size());
    j["bar_bytes"] = int(sizeof(Bar));
    return j;
}

QJsonObject classification(unsigned seed, unsigned size) {
    QJsonObject j;
    const unsigned flagCount = size < 1000 ? 1024 : 65536;
    std::mt19937 rng(seed);
    std::vector<BuyerEvidence> flags(flagCount);
    for (auto &v : flags) v = static_cast<BuyerEvidence>(rng() % 5);
    // Batch tiny operations so the paired loop includes the same timer and indexing.
    for (bool enabled : { false, true }) {
        j[enabled ? "classify256" : "read256"] = measure(size, [&](unsigned i) {
            unsigned sum = 0;
            for (unsigned k = 0; k < 256; ++k) {
                const auto v = flags[(i * 256 + k) % flags.size()];
                sum += enabled ? unsigned(classify(v)) : unsigned(v);
            }
            return sum;
        });
        LiveBarBuilder builder(2s, enabled, false);
        j[enabled ? "classified" : "plain"] = measure(size * 10, [&](unsigned i) {
            Trade t{base, {1000}, 100001, i, {}, flags[i % flags.size()]};
            return builder.add(t, i);
        });
    }
    j["trade_bytes"] = int(sizeof(Trade));
    j["quote_bytes"] = int(sizeof(LiveQuote));
    j["bar_bytes"] = int(sizeof(Bar));
    j["tape_bytes"] = int(sizeof(TradeTape));
    return j;
}
}
