#include "Components.hpp"
#include "Metrics.hpp"
#include "Tape.hpp"
#include "ProviderNormalizer.hpp"
#include "strategy/StrategyFactory.hpp"
#include <QCryptographicHash>
#include <random>

namespace bench {
QJsonObject processing(unsigned seed, unsigned count) {
    QJsonObject j;
    j["clock"] = measure(count, [](auto) { return 1u; });
    j["generate"] = measure(count, [&](auto i) { return event(i + 1, count, seed).text.size(); });
    std::vector<Envelope> tape;
    for (unsigned i = 1; i <= count; ++i) {
        auto e = event(i, count, seed);
        if (e.kind == Kind::Raw) tape.push_back(std::move(e));
    }
    j["equity"] = measure(tape.size(), [&](auto i) {
        const auto &e = tape[i];
        const auto d = decode(Provider::Finnhub, "AAPL", e.text, e.receipt_utc);
        check(d.trades.size() + d.quotes.size() == 1 && d.reasons.empty(), "equity decode");
        return d.trades.size();
    });
    const auto t = base + 1min;
    const auto ms = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count());
    const auto row = R"({"s":"AAPL","p":200,"v":1,"t":)" + ms + "}";
    const auto batch = R"({"type":"trade","data":[)" + row + "," + row + "," + row + "," + row + "]}";
    j["batch4"] = measure(count, [&](auto) {
        auto d = decode(Provider::Finnhub, "AAPL", batch, t);
        check(d.trades.size() == 4 && d.reasons.empty(), "batch decode");
        return d.trades.size();
    });
    std::vector<std::string> raw;
    for (unsigned i = 0; i < count; ++i) {
        auto id = std::to_string(i + 1);
        raw.push_back(i % 2 ? R"({"s":"BTCUSDT","b":"100","a":"102","u":)" + id + "}" :
            R"({"e":"trade","s":"BTCUSDT","p":"101","q":"0.001","T":)" + ms + R"(,"t":)" + id + "}");
    }
    j["binance"] = measure(count, [&](auto i) {
        const auto d = decode(Provider::Binance, "BTCUSDT", raw[i], t);
        check(d.trades.size() + d.quotes.size() == 1 && d.reasons.empty(), "Binance decode");
        return d.trades.size();
    });
    LiveEventQueue<Envelope> queue(8192);
    unsigned consumed = 0;
    const auto begin = now();
    std::thread consumer([&] {
        Envelope e;
        while (!queue.drained()) if (queue.pop(e)) ++consumed;
    });
    for (auto &e : tape) {
        while (queue.depth() == 8192) std::this_thread::yield();
        check(queue.push(std::move(e)), "queue transfer");
    }
    queue.close();
    consumer.join();
    const auto elapsed = now() - begin;
    check(consumed == tape.size(), "queue conservation");
    j["queue_eps"] = consumed * 1e9 / elapsed;
    j["queue_count"] = int(consumed);
    j["queue_high"] = int(queue.highWater());
    for (int with = 0; with < 2; ++with) {
        LiveBarBuilder builder;
        IndicatorSeries indicator;
        j[with ? "bar_indicator" : "bar"] = measure(count, [&](auto i) {
            const auto time = base + std::chrono::minutes(i);
            check(builder.add(Trade{time, {2000000}, quantity_scale, {}}, i + 1), "bar add");
            auto bars = builder.advance(time + 62s);
            if (with) indicator.add(bars.at(0).close.units / 10000.);
            return bars.at(0).sequence;
        });
        if (with) check(indicator.sma == 200 && indicator.ema == 200 && indicator.rsi == 50, "indicator");
    }
    IndicatorSeries series;
    j["indicator"] = measure(count, [&](auto i) { series.add(200 + (i % 2)); return series.count(); });
    auto strategy = createStrategy({StrategyKind::VNMomentum, "default", {}, 20, 1, 0.1, 1e-8}, {1, "AAPL"});
    PortfolioSnapshot portfolio;
    PendingOrderView pending;
    j["vn20"] = measure(count, [&](auto i) {
        return strategy->onBar(bar(i, 2000000 + i), portfolio, pending).size();
    });
    const QByteArray payload(2500, 'x');
    j["sha256_2500"] = measure(count, [&](auto) {
        return QCryptographicHash::hash(payload, QCryptographicHash::Sha256).size();
    });
    TimingSeries telemetry;
    std::mt19937 rng(seed);
    j["timing_add"] = measure(count * 5, [&](auto) { telemetry.add(rng() % 1000000); return 1u; });
    j["timing_summary"] = measure(20, [&](auto) { return telemetry.summary().p95_us > 0; });
    return j;
}

}
