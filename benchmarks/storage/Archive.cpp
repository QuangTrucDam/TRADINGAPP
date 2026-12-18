#include "Components.hpp"
#include "Metrics.hpp"
#include "Tape.hpp"
#include "live/SyntheticSession.hpp"
#include "engine/TradingEngine.hpp"
#include "execution/NextBarOpenFillModel.hpp"
#include "marketdata/HistoricalFeed.hpp"
#include "recording/SegmentFormat.hpp"
#include <QDateTime>
#include <QTemporaryDir>
#include <fstream>

namespace bench {
QJsonObject historical(unsigned count) {
    QTemporaryDir dir;
    check(dir.isValid(), "CSV directory");
    const auto path = dir.filePath("AAPL_1min.csv").toStdString();
    std::ofstream csv(path);
    auto date = QDateTime::fromMSecsSinceEpoch(1793613600000, Qt::UTC);
    for (unsigned i = 0; i < count; ++i)
        csv << date.addSecs(i * 60).toString("yyyy-MM-dd hh:mm:ss").toStdString() << ",200,200,200,200,1\n";
    csv.close();
    check(bool(csv), "CSV write");
    RunConfiguration config;
    config.simulation.instrument = {1, "AAPL"};
    config.simulation.initial_cash = {100000000};
    config.strategy = script().strategy;
    auto model = std::make_unique<NextBarOpenFillModel>(ExecutionConfiguration{});
    TradingEngine engine(config, std::move(model));
    const auto start = now();
    HistoricalFeed feed(path, {{1, "AAPL"}, "UTC"});
    auto result = engine.run(feed);
    auto elapsed = now() - start;
    check(result.statistics.completed_bars == count && result.statistics.executions_filled == 2 &&
          result.portfolio.cash.units == 100000000 && result.status == RunStatus::Completed, "backtest");
    return {{"bars", int(count)}, {"elapsed_ns", double(elapsed)}, {"eps", count*1e9 / elapsed}};
}
QJsonObject archive(unsigned count) {
    QJsonObject j;
    LiveProcessor processor("AAPL");
    const auto tape = syntheticSession(20);
    for (const auto &in : tape) {
        const auto result = processor.apply(in);
        if (in.kind != Input::Kind::Trade || !processor.state().ema) continue;
        const auto &state = processor.state();
        auto reference = [&] {
            return QJsonObject{{"kind", "step"}, {"input", inputJson(in)}, {"output", resultJson(result)},
                {"command", "none"}, {"commit", stateJson(state)}, {"processing_ns", "12345"}};
        };
        auto body = reference();
        const auto bytes = segment::encode(body);
        j["input"] = measure(count, [&](auto) { return inputJson(in).size(); });
        j["result"] = measure(count, [&](auto) { return resultJson(result).size(); });
        j["state"] = measure(count, [&](auto) { return stateJson(state).size(); });
        j["compact"] = measure(count, [&](auto) { return segment::encode(body).size(); });
        const QByteArray previous(64, '0');
        j["frame"] = measure(count, [&](auto i) { return segment::frame(bytes, i, previous).bytes.size(); });
        check(encodeStep(in, result, state, 12345) == bytes, "step differential");
        j["step"] = measure(count, [&](auto) { return encodeStep(in, result, state, 12345).size(); });
        j["bytes"] = int(bytes.size());
        return j;
    }
    throw std::logic_error("missing mature archive fixture");
}
}
