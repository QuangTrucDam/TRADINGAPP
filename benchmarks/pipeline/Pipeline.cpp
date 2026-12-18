#include <QJsonArray>
#include "Profile.hpp"
#include "Config.hpp"
#include "Tape.hpp"
#ifndef BENCH_PROFILE
#include "Mixed.hpp"
#endif
#include "LiveMarketChart.hpp"
#include <QApplication>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>
#include <fstream>
#include <iostream>
#include <memory>
#ifdef __linux__
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace bench {
struct Plan {
    std::string mode, model;
    unsigned rate, warmMs, ms, seed, limit;
    unsigned count() const { return std::uint64_t(rate) * (warmMs + ms) / 1000; }
    unsigned warm() const { return std::uint64_t(rate) * warmMs / 1000; }
    // Preserve all deadlines, even if the producer wakes late. Recovery sends
    // an extra quarter-second of work immediately, then resumes at baseline.
    unsigned multiplier() const {
        if (model == "pulse125") return 125;
        if (model == "pulse150") return 150;
        if (model == "pulse2") return 200;
        if (model == "pulse5") return 500;
        return 0;
    }
    Tick offset(unsigned pos) const {
        if (model == "max") return 0;
        double i = pos;
        if (pos >= warm()) {
            const unsigned j = pos - warm();
            if (auto factor = multiplier()) {
                // In each one-second cycle compress the first 100 ms of
                // traffic at the requested multiple, then resume base
                // spacing. The unused end of the cycle stays quiet.
                const auto k = j % rate;
                const double high = rate * factor / 1000.;
                i -= std::min<double>(k, high) * (1. - 100. / factor);
            }
            if (model == "burst") i -= j % 128;
            if (model == "variable") {
                const double phase = double(j % rate) / rate;
                i += rate * ((phase < .25 ? 2 * phase : .5 + (phase - .25) / 1.5) - phase);
            }
            if (model == "recovery" && j >= rate) i -= std::min(j - rate, rate / 4);
        }
        return Tick(i * 1e9 / rate);
    }
};
static double rss() {
#ifdef __linux__
    std::ifstream f("/proc/self/statm");
    long size, resident;
    if (f >> size >> resident) return resident * double(sysconf(_SC_PAGESIZE)) / 1024;
#endif
    return -1;
}
struct Usage {
    std::clock_t cpu = std::clock();
#ifdef __linux__
    rusage before{};
    Usage() { getrusage(RUSAGE_SELF, &before); }
#endif
    QJsonObject result() const {
        QJsonObject j{{"cpu_s", double(std::clock() - cpu) / CLOCKS_PER_SEC}};
#ifdef __linux__
        rusage u{};
        getrusage(RUSAGE_SELF, &u);
        j["peak_kib"] = double(u.ru_maxrss);
        j["minor_faults"] = double(u.ru_minflt - before.ru_minflt);
        j["major_faults"] = double(u.ru_majflt - before.ru_majflt);
        j["voluntary"] = double(u.ru_nvcsw - before.ru_nvcsw);
        j["involuntary"] = double(u.ru_nivcsw - before.ru_nivcsw);
        j["output_blocks"] = double(u.ru_oublock - before.ru_oublock);
#endif
        return j;
    }
};

static void validateBinance(const Snapshot &s, unsigned n, unsigned trades, unsigned quotes) {
    const auto repeats = [n](unsigned slot) { return (n - 2 + 255 - slot) / 256; };
    check(s.processed == n && s.envelopes.processed == n && s.received == trades + quotes &&
          s.quote_quality.accepted + repeats(15) == quotes && s.quote_quality.duplicates == repeats(15) &&
          s.duplicates == repeats(9) && !s.trade_conflicts && !s.rejected && !s.gaps && !s.late &&
          !s.channels.clock_fault && !s.paper.account && !s.paper_ready && s.warmup == repeats(254) &&
          s.bars.size() == std::min(2000u, repeats(254)), "Binance quality");
    for (const auto &bar : s.bars) {
        const auto &v = bar.classified.value();
        check(bar.trade_count == 190 && bar.volume_atoms == 190 * 100001 &&
              v.buy_count && v.sell_count && v.unknown_count &&
              v.buy_count + v.sell_count + v.unknown_count == bar.trade_count &&
              v.buy_atoms + v.sell_atoms + v.unknown_atoms == bar.volume_atoms, "Binance conservation");
    }
}
static void validate(const Snapshot &s, unsigned n, unsigned trades, unsigned quotes) {
    auto &p = s.paper;
    const auto &a = p.account.value();
    check(s.processed == n && s.envelopes.processed == n && s.received == trades + quotes &&
          s.quote_quality.accepted == quotes && !s.quote_quality.duplicates && !s.duplicates &&
          !s.rejected && !s.gaps && !s.late && !s.channels.clock_fault, "unexpected market counts");
    const auto bars = (n - 4) / 256;
    check(s.warmup == bars && p.bars == bars && s.bars.size() == std::min(2000u, bars), "bars");
    for (auto &b : s.bars)
        check(b.close.units == (b.sequence == 1 ? 2000000 : 2050000) &&
              b.trade_count == (b.sequence == 1 ? 191 : 190), "bar contents");
    if (bars >= 14) {
        const double ema = 205 - (5. / 14) * std::pow(13. / 15, bars - 14);
        check(s.sma == (bars == 14 ? 205 - 5. / 14 : 205) && s.ema &&
              std::abs(*s.ema - ema) < 1e-9 && (bars == 14 || (s.rsi && (*s.rsi == 100 || *s.rsi == 50))),
              "indicators");
    }
    check(p.state == "Stopped" && p.orders == 2 && p.fills == 2 && !p.expired && !p.rejected &&
          a.cash.units == 100492000 && a.total_fees.units == 2000 && a.equity == a.cash &&
          a.realized_pnl.units == 492000 && a.positions.at(0).quantity == 0, "round trip");
}
}
namespace trading_app_cli::live {
using namespace bench;
struct PipelineProbe {
#ifndef BENCH_PROFILE
    static QJsonObject fanout(unsigned seed, bool quick) {
        return mixed([](const Configuration &c, LivePipeline::StreamRunner stream) {
            LivePipeline::Hooks hooks;
            hooks.recorder.limit = 65536;
            hooks.dispatchClock = [](const Envelope &e) { return std::pair{e.receipt_ns, e.receipt_utc}; };
            return std::unique_ptr<LivePipeline>(new LivePipeline(c, std::move(stream), {}, hooks));
        }, seed, quick);
    }
#endif
    static QJsonObject execute(const Plan &plan, Run &p) {
        QTemporaryDir dir;
        check(dir.isValid(), "temporary directory");
        Configuration c;
        const bool binance = plan.mode == "crypto";
        c.provider = binance ? Provider::Binance : Provider::Finnhub;
        c.symbol = binance ? "BTCUSDT" : "AAPL";
        c.bidask_enabled = !binance;
        c.recording_directory = dir.path().toStdString();
        const auto n = plan.count();
        const auto expected = std::uint64_t(n) * 4096;
        check(std::filesystem::space(c.recording_directory).available > expected + (1ULL << 30), "disk budget");
        p.record = binance || plan.mode == "record" || plan.mode == "equity" || plan.mode == "slow";
        p.telemetry = plan.mode != "core" && plan.mode != "record" && plan.mode != "publish";
        p.publish = plan.mode != "core";
        p.warm = plan.warm();
        p.stamp.resize(n + 1);
        std::vector<Envelope> tape;
        tape.reserve(n);
        unsigned trades = 0, quotes = 0;
        const auto generating = now();
        for (unsigned i = 1; i <= n; ++i) {
            const auto &e = tape.emplace_back(binance ? binanceEvent(i, n, plan.seed) : event(i, n, plan.seed));
            if (e.kind == Kind::Raw) {
                if (e.text.find(binance ? R"("u":)" : "bidask") != std::string::npos) ++quotes;
                else ++trades;
            }
        }
        const auto generation = now() - generating;
        LivePipeline::Hooks hooks;
        hooks.recorder.limit = plan.limit;
        if (plan.mode == "slow") hooks.recorder.beforeWrite = [] { std::this_thread::sleep_for(250us); };
        hooks.dispatchClock = [](const Envelope &e) { return std::pair{e.receipt_ns, e.receipt_utc}; };
        auto send = [&](auto &, auto &q, auto &stop, auto &, auto origin) {
            EndThread cpu{p.producer};
            const auto epoch = std::chrono::duration_cast<std::chrono::nanoseconds>(origin.time_since_epoch()).count();
            for (auto &e : tape) {
                const auto i = e.sequence;
                auto &s = p.stamp[i];
                s.due = p.start + plan.offset(i - 1);
                if (now() < s.due) std::this_thread::sleep_until(Clock::time_point{
                    std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(s.due))});
                if (stop) break;
                s.sent = now();
                e.enqueued_ns = s.sent - epoch;
                const bool admitted = q.push(std::move(e));
                const auto end = now();
                p.lastSent.store(end, std::memory_order_relaxed);
                if (p.active(i)) {
                    p.m.lateness.add(s.sent - s.due);
                    p.m.push.add(end - s.sent);
                }
                if (!admitted) break;
            }
        };
        trading_app_desktop::LiveMarketChart chart;
        chart.select(binance ? 6 : 1, binance ? 4 : 1);
        chart.resize(900, 480);
        QImage canvas(chart.size(), QImage::Format_ARGB32_Premultiplied);
        QJsonArray timeline;
        std::uint64_t version = 0, skipped = 0;
        const auto initialRss = rss();
        const auto usage = Usage{};
        p.start = now() + 10000000;
        const auto measure = p.start + plan.warmMs * 1000000LL;
        auto pipe = std::unique_ptr<LivePipeline>(new LivePipeline(c, send, {}, hooks));
        Tick next = measure, poll = p.start + 200000000, trace = p.start;
        QEventLoop loop;
        QTimer ticker;
        ticker.setTimerType(Qt::PreciseTimer);
        QObject::connect(&ticker, &QTimer::timeout, &loop, [&] {
            const auto t = now();
            if (t >= next) {
                auto depth = pipe->input_.depth();
                auto consumed = p.consumedSteps.load();
                auto produced = p.admittedSteps.load();
                auto backlog = produced > consumed ? produced - consumed : 0;
                p.m.input_depth.add(depth);
#ifdef BENCH_PROFILE
                if (p.record) p.m.recorder_depth.add(backlog);
#endif
                if (t >= trace) {
                    timeline.append(QJsonArray{(t - p.start) / 1e6, int(depth), int(backlog), rss(),
                        double(pipe->input_.admitted()), double(consumed)});
                    trace = t + (plan.multiplier() ? 9000000 : 99000000);
                }
                next = t + 9000000;
            }
            if ((binance || plan.mode == "equity") && t >= poll) {
                p.m.timer_late.add(t - poll);
                poll += 200000000;
                const auto begin = now();
                auto snap = pipe->snapshot();
                const auto read = now();
                p.m.snapshot_read.add(read - begin);
                if (snap.version > version) {
                    skipped += snap.version - version - 1;
                    version = snap.version;
                    p.m.gui_age.add(read - snap.published_ns);
                    if (snap.performance.sampled_ns)
                        p.m.telemetry_age.add(read - snap.performance.sampled_ns);
                    if (snap.processed && snap.processed <= n)
                        p.m.receipt_gui.add(read - p.stamp[snap.processed].sent);
                    p.m.snapshot_bytes.add(sizeof(snap) + snap.bars.size() * sizeof(Bar) +
                        (snap.analytics ? snap.analytics->intervals.size() * sizeof(QuotePoint) : 0) +
                        (snap.paper.recent_orders.size() + snap.paper.pending_orders.size()) * sizeof(PaperOrder) +
                        snap.paper.recent_executions.size() * sizeof(ExecutionReport));
                    chart.setSnapshot(snap);
                    const auto paint = now();
                    p.m.chart_update.add(paint - read);
                    chart.render(&canvas);
                    p.m.render.add(now() - paint);
                }
            }
            if (pipe->finished()) loop.quit();
        });
        ticker.start(2);
        loop.exec();
        ticker.stop();
        auto s = pipe->snapshot();
        pipe.reset();
        const auto end = now();
        auto j = usage.result();
        j["initial_kib"] = initialRss;
        j["end_kib"] = rss();
        const auto &a = s.envelopes;
        const auto &r = s.recording_progress;
        const bool ok = s.failure == FailureCause::None;
        const auto last = p.lastSent.load();
        const auto wall = (end - p.start) / 1e9;
        check(a.offered == a.admitted + a.rejected && a.admitted == a.processed + a.failed + a.discarded &&
              a.offered <= n && s.settlement == Settlement::Settled && !s.paper.pending &&
              !s.paper.reserved_cash.units && !s.paper.reserved_shares, "loss or settlement");
        if (ok) {
            if (binance) validateBinance(s, n, trades, quotes);
            else validate(s, n, trades, quotes);
#ifdef BENCH_PROFILE
            check(p.bars == s.warmup && (binance ? !p.decisions && !p.fills : p.decisions == p.bars && p.fills == 2 && p.holds == 1 && p.released == 1),
                  "strategy and reservations");
#endif
        } else {
            check((s.failure == FailureCause::InputOverflow && a.rejected == 1) ||
                  (s.failure == FailureCause::RecorderFull && s.performance.recorder_overflows == 1),
                  "unexpected terminal cause");
            check(!s.replay_eligible, "failure eligible");
        }
        j["mode"] = QString::fromStdString(plan.mode);
        j["model"] = QString::fromStdString(plan.model);
        j["rate"] = int(plan.rate);
        j["warm_ms"] = int(plan.warmMs);
        j["ms"] = int(plan.ms);
        j["limit"] = int(plan.limit);
        j["generated_ns"] = double(generation);
        j["scheduled"] = int(n);
        j["attempted"] = int(a.offered);
        j["unattempted"] = int(n - a.offered);
        j["admitted"] = int(a.admitted);
        j["rejected"] = int(a.rejected);
        j["processed"] = int(a.processed);
        j["interrupted"] = int(a.failed);
        j["discarded"] = int(a.discarded);
        j["physical_suffix"] = int(s.performance.queue_depth);
        j["raw"] = int(s.received);
        j["invalid"] = int(s.rejected);
        j["duplicate_trades"] = int(s.duplicates);
        j["duplicate_quotes"] = int(s.quote_quality.duplicates);
        j["quotes"] = int(s.quote_quality.accepted);
        j["bars"] = int(s.warmup);
        j["dispatches"] = int(s.processed);
        j["fills"] = int(s.paper.fills);
        j["orders"] = int(s.paper.orders);
        if (s.paper.account) j["cash_units"] = double(s.paper.account->cash.units);
        j["input_high"] = int(s.queue_high);
        j["recorder_high"] = int(s.performance.recorder_high);
        j["recorder_failures"] = int(s.performance.recorder_overflows);
        j["produced"] = int(r.produced);
        j["recorded"] = int(r.admitted);
        j["written"] = int(r.written);
        j["flushed"] = int(r.flushed);
        j["failure"] = description(s.failure);
        j["settled"] = true;
        j["wall_s"] = wall;
        j["including_drain_eps"] = a.processed / wall;
        j["attempt_eps"] = a.offered * 1e9 / std::max<Tick>(1, last - p.start);
        j["terminal_drain_ms"] = (end - last) / 1e6;
        j["versions"] = int(s.version);
        j["terminal_samples"] = double(s.performance.core_processing.count);
        if (p.telemetry && ok)
            check(s.performance.core_processing.count == s.processed &&
                  s.performance.receipt_to_commit.count == n, "terminal telemetry");
        j["coalesced"] = int(skipped);
        j["metrics"] = p.m.json();
        j["timeline"] = timeline;
        j["producer"] = p.producer.json();
#ifdef BENCH_PROFILE
        j["processor"] = p.processor.json();
        j["writer"] = p.disk.json();
        j["reporter"] = p.reporter.json();
        j["process_drain_ms"] = std::max<Tick>(0, p.completed - last) / 1e6;
        j["write_drain_ms"] = std::max<Tick>(0, p.written - last) / 1e6;
        j["completed_eps"] = a.processed * 1e9 / std::max<Tick>(1, p.completed - p.start);
        j["decisions"] = int(p.decisions);
        j["late_25ms"] = int(p.late25);
        j["longest_above_1ms_ms"] = p.longest / 1e6;
        // Preserve the binned histogram for comparisons. Qualify against
        // exact nearest rank from the same timestamps after live timing ends.
        if (ok) {
            std::vector<Tick> completion;
            completion.reserve(n - p.warm);
            for (auto k = p.warm + 1; k <= n; ++k)
                completion.push_back(p.stamp[k].done - p.stamp[k].due);
            const auto rank = completion.size() - completion.size() / 100 - 1;
            std::nth_element(completion.begin(), completion.begin() + rank, completion.end());
            j["exact_p99_ns"] = double(completion[rank]);
        }
        if (plan.model == "burst" && ok) {
            Histogram drain;
            int missed = 0;
            for (auto k = p.warm + 1; k <= n; k += 128) {
                const auto last = std::min(n, k + 127);
                drain.add(p.stamp[last].done - p.stamp[k].due);
                if (last < n && p.stamp[last].done > p.stamp[last + 1].due) ++missed;
            }
            j["burst_drain_ns"] = drain.json();
            j["overlapping_bursts"] = missed;
        }
        if (plan.multiplier()) {
            j["peak_offered_eps"] = plan.rate * plan.multiplier() / 100.;
            QJsonArray returns;
            for (unsigned first = p.warm + 1; first <= a.processed; first += plan.rate) {
                const auto stop = p.stamp[first].due + 100000000;
                unsigned streak = 0;
                Tick recovered = -1;
                for (auto k = first; k < first + plan.rate && k <= a.processed; ++k) {
                    const auto &x = p.stamp[k];
                    if (x.due < stop) continue;
                    streak = x.done - x.due <= 1000000 ? streak + 1 : 0;
                    if (streak == 10) { recovered = x.done - stop; break; }
                }
                returns.append(recovered < 0 ? -1. : recovered / 1e6);
            }
            j["recovery_ms"] = returns;
        }
#else
        j["control_p99_us"] = s.performance.receipt_to_commit.p99_us.value_or(-1);
        j["control_max_us"] = s.performance.receipt_to_commit.maximum_us;
#endif
        if (p.record) {
            std::uint64_t bytes = 0;
            for (auto &f : std::filesystem::directory_iterator(c.recording_directory)) bytes += f.file_size();
            j["bytes"] = double(bytes);
            // Optional batch driver holds only completed trials, after drain.
            // Every archive must still pass all three independent reads.
            if (qEnvironmentVariableIsSet("BENCH_REVIEW_BARRIER")) {
                std::cout << "drained" << std::endl;
                check(std::cin.get() == 'v', "missing review release");
                j["batched_review"] = true;
            }
            auto before = now();
            auto archive = recoverArchive(s.recording);
            j["scan_s"] = (now() - before) / 1e9;
            j["segments"] = int(archive.segments);
            j["integrity"] = int(archive.integrity);
            if (ok) {
                check(s.recording_ok && s.replay_eligible && archive.complete() && archive.steps == n &&
                      r.produced == n && r.admitted == n && r.written == n && r.flushed == n, "incomplete recording");
                auto replay = decisionReplay(archive);
                auto ledger = ledgerAudit(archive);
                check(replay.passed && ledger.passed && replay.state.trades == trades &&
                      replay.state.quotes == quotes && replay.state.sma == s.sma && replay.state.ema == s.ema &&
                      replay.state.rsi == s.rsi && replay.state.bars == s.bars &&
                      s.analytics && replay.state.analytics == s.analytics &&
                      (binance ? !replay.executions && !ledger.executions && !replay.state.paper.account :
                        replay.executions == 2 && ledger.executions == 2 &&
                        ledger.state.paper.account->cash == s.paper.account->cash), "replay/ledger");
                j["trades"] = int(replay.state.trades);
                j["replay_s"] = replay.elapsed_seconds;
                j["ledger_s"] = ledger.elapsed_seconds;
            } else check(!archive.complete() && r.admitted == r.written && r.written == r.flushed &&
                         archive.steps == r.flushed, "failed prefix");
        }
        return j;
    }
};
}
int main(int argc, char **argv) try {
    using namespace bench;
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QJsonObject result;
    unsigned seed = 42;
#ifndef BENCH_PROFILE
    if (argc == 4 && std::string(argv[1]) == "mixed") {
        seed = number(argv[2]);
        result = PipelineProbe::fanout(seed, quickMode(argv[3]));
    } else
#endif
    {
        check(argc >= 6 && argc <= 8, "usage: mode model rate warm_ms measure_ms [seed [segment_bytes]]");
        if (argc > 6) seed = number(argv[6]);
        Plan plan{argv[1], argv[2], number(argv[3]), number(argv[4]), number(argv[5]), seed,
                  argc > 7 ? number(argv[7]) : 67108864};
        check(plan.rate > 0 && plan.rate <= 2000000 && plan.ms > 0 && plan.ms <= 240000 && plan.warmMs <= 10000 &&
              plan.limit >= 16384 && plan.limit <= 67108864 && plan.count() >= 520 && plan.count() <= 1200000 &&
              plan.count() > plan.warm() && (plan.multiplier() || plan.model == "fixed" || plan.model == "variable" ||
              plan.model == "max" || plan.model == "burst" || plan.model == "recovery"), "unsupported plan");
        check(plan.mode == "equity" || plan.mode == "crypto"
#ifdef BENCH_PROFILE
            || plan.mode == "record" || plan.mode == "telemetry" || plan.mode == "publish" || plan.mode == "core" || plan.mode == "slow"
#endif
            , "unsupported configuration");
        auto state = std::make_unique<Run>();
        run = state.get();
        result = PipelineProbe::execute(plan, *state);
        run = nullptr;
    }
    writeResult(result, seed);
}
catch (const std::exception &e) {
    std::cerr << "benchmark failed: " << e.what() << '\n';
    return 1;
}
