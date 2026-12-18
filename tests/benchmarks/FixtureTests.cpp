#include "Metrics.hpp"
#include "Tape.hpp"
#include "DepthTape.hpp"
#include "ProviderNormalizer.hpp"
#include "marketdata/HistoricalFeed.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>

using namespace bench;

namespace trading_app_cli::live {
struct PipelineProbe {
    static void saturation(int fault) {
        QTemporaryDir dir;
        check(dir.isValid(), "temporary directory");
        Configuration c;
        c.depth.enabled = true;
        c.recording_directory = dir.path().toStdString();
        if (fault == 1) c.queue_capacity = 1;
        auto fixture = depthTape(true, 100);
        LivePipeline::Hooks hooks;
        hooks.dispatchClock = [](const Envelope &e) { return std::pair{e.receipt_ns, e.receipt_utc}; };
        if (fault == 2) {
            hooks.recorder.capacity = 2;
            hooks.recorder.beforeWrite = [] { std::this_thread::sleep_for(30ms); };
        }
        auto send = [&](auto &, auto &queue, auto &stop, auto &, auto origin) {
            for (auto &event : fixture.events) {
                event.enqueued_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - origin).count();
                if (stop || !queue.push(std::move(event))) break;
            }
        };
        LivePipeline pipe(c, send, {}, hooks);
        while (!pipe.finished()) std::this_thread::sleep_for(5ms);
        auto snap = pipe.snapshot();
        check(!snap.replay_eligible && !snap.depth &&
              snap.failure == (fault == 1 ? FailureCause::InputOverflow : FailureCause::RecorderFull),
              "saturation");
    }
};
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    static_assert(!std::is_move_constructible_v<CsvReader> && !std::is_move_assignable_v<CsvReader>);
    Histogram test;
    for (int i = 1; i <= 1000; ++i) test.add(i);
    check(test.percentile(.5) == 500 && test.percentile(.999) == 992 && test.mean == 500.5, "histogram");
    const auto t = base + 1min;
    const auto ms = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count());
    const std::string raw[] = {
        R"({"e":"trade","s":"BTCUSDT","p":"101","q":"0.001","T":)" + ms + R"(,"t":1})",
        R"({"s":"BTCUSDT","b":"100","a":"102","u":2})"
    };
    LiveProcessor crypto("BTCUSDT");
    Input in;
    auto apply = [&](Input::Kind kind) {
        in.kind = kind;
        ++in.sequence;
        return crypto.apply(in);
    };
    in.epoch = 1;
    in.time = base;
    apply(Input::Kind::Connected);
    in.time = t;
    in.clock_ns = in.receipt_ns = 60000000000LL;
    in.trade = decode(Provider::Binance, "BTCUSDT", raw[0], t).trades.at(0);
    apply(Input::Kind::Trade);
    apply(Input::Kind::Trade);
    in.quote = decode(Provider::Binance, "BTCUSDT", raw[1], t).quotes.at(0);
    in.quote->receipt_ns = in.receipt_ns;
    apply(Input::Kind::Quote);
    apply(Input::Kind::Quote);
    apply(Input::Kind::Reject);
    apply(Input::Kind::Gap);
    ++in.epoch;
    apply(Input::Kind::Connected);
    check(crypto.state().duplicates == 1 && crypto.state().quote_quality.duplicates == 1 &&
          crypto.state().rejected == 1 && crypto.state().reconnects == 1, "negative cases");
    PipelineProbe::saturation(1);
    PipelineProbe::saturation(2);
}
