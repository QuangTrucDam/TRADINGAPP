#pragma once
#include "Metrics.hpp"
#include "Tape.hpp"
#include "live/SyntheticSession.hpp"
#include <QTemporaryDir>
#include <random>

namespace bench {
// Keep fan-out and GUI commands off the positional, one-dispatch probe path.
// The ordinary binary still validates every dispatch by replay and ledger.
template<class Factory>
QJsonObject mixed(Factory create, unsigned seed, bool quick) {
    QTemporaryDir directory;
    check(directory.isValid(), "mixed temporary directory");
    Configuration c;
    c.provider = Provider::Finnhub;
    c.symbol = "AAPL";
    c.bidask_enabled = c.synthetic = true;
    c.recording_directory = directory.path().toStdString();
    check(std::filesystem::space(c.recording_directory).available > (1ULL << 30), "mixed disk budget");
    std::vector<Envelope> tape;
    std::mt19937 random(seed);
    const unsigned cycles = quick ? 5 : 40;
    const unsigned batches = seed % 2 ? 2 : 8;
    const auto source = syntheticSession(4);
    unsigned raw = 0, extra = 0, observations = 0, tradeRows = 0, quoteRows = 0;
    for (unsigned cycle = 0; cycle < cycles; ++cycle) {
        const auto shift = std::chrono::minutes(6 * cycle);
        auto add = [&](Input in) {
            in.sequence = tape.size() + 1;
            auto bytes = QJsonDocument(inputJson(in)).toJson(QJsonDocument::Compact);
            tape.push_back({in.sequence, in.receipt_ns, in.time, Kind::Normalized, bytes.toStdString()});
        };
        for (auto in : source) {
            if (in.kind == Input::Kind::End) break;
            in.time += shift;
            in.clock_ns = in.receipt_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(shift).count();
            if (in.trade) in.trade->time += shift;
            if (in.quote) {
                *in.quote->source_time += shift;
                in.quote->receipt_ns = in.receipt_ns;
            }
            add(in);
            if (in.trade && in.trade->id == 1) add(in);
        }
        auto end = source.back();
        end.time += shift;
        end.clock_ns = end.receipt_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(shift).count();
        for (unsigned j = 0; j < 10; ++j) {
            const auto time = end.time - 500ms + std::chrono::milliseconds(j);
            const auto ns = end.clock_ns - 500000000 + 1000000LL * j;
            const auto t = std::to_string(time.time_since_epoch().count() / 1000000);
            std::string message;
            if (j < batches) {
                auto row = R"({"s":"AAPL","p":101,"v":)" + std::to_string(1 + random() % 9) + R"(,"t":)" + t + "}";
                message = R"({"type":"trade","data":[)" + row + ",{}," + row + "," + row + "]}";
                extra += 3;
                observations += 4;
                tradeRows += 3;
            } else {
                message = R"({"type":"bidask","s":"AAPL","b":100,"a":101,"t":)" + t + "}";
                ++observations;
                ++quoteRows;
            }
            tape.push_back({tape.size() + 1, ns, time, Kind::Raw, std::move(message)});
            ++raw;
        }
        if (cycle + 1 < cycles) end.kind = Input::Kind::Gap;
        add(end);
    }

    std::atomic<unsigned> sent{};
    constexpr unsigned rate = 1000;
    const auto start = Clock::now() + 20ms;
    auto stream = [&](auto &, auto &queue, auto &stop, auto &, auto origin) {
        for (auto &e : tape) {
            std::this_thread::sleep_until(start + std::chrono::milliseconds(e.sequence - 1));
            if (stop) return;
            e.enqueued_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - origin).count();
            if (!queue.push(std::move(e))) return;
            ++sent;
        }
    };
    auto pipe = create(c, stream);
    unsigned commands = 0;
    Histogram reads;
    while (!pipe->finished()) {
        auto begin = now();
        auto snapshot = pipe->snapshot();
        reads.add(now() - begin);
        if (commands < (quick ? 1u : 8u) && sent >= 50 + commands * 100) {
            auto id = pipe->setIndicatorPeriod(5 + commands);
            check(id == ++commands, "mixed command identity");
        }
        std::this_thread::sleep_for(seed % 2 ? 1ms : 100ms);
    }
    auto s = pipe->snapshot();
    pipe.reset();
    const auto wall = std::chrono::duration<double>(Clock::now() - start).count();
    const auto dispatches = tape.size() + extra + commands;
    const auto &a = s.envelopes;
    const auto &r = s.recording_progress;
    check(a.offered == tape.size() && a.admitted == a.offered && a.processed == a.offered &&
          !a.discarded && !a.rejected && !a.failed && s.processed == dispatches &&
          s.failure == FailureCause::None && s.settlement == Settlement::Settled &&
          s.received == raw && s.duplicates == cycles && s.rejected == cycles * batches &&
          s.gaps == cycles - 1 && s.reconnects == cycles - 1, "mixed conservation");
    check(commands == (quick ? 1u : 8u) && s.command_ack == commands && s.outcomes.size() == commands, "mixed command count");
    for (auto &outcome : s.outcomes) check(outcome.status == CommandStatus::Applied, "mixed command outcome");
    check(r.produced == dispatches && r.admitted == dispatches && r.written == dispatches &&
          r.flushed == dispatches && s.recording_ok && s.replay_eligible && !s.paper.pending &&
          !s.paper.reserved_shares && !s.paper.reserved_cash.units, "mixed settlement");
    const auto archive = loadArchive(s.recording);
    auto replay = decisionReplay(archive);
    auto ledger = ledgerAudit(archive);
    check(archive.complete() && archive.steps == dispatches && archive.gaps == cycles - 1 &&
          archive.segments > 1 && replay.passed && ledger.passed &&
          replay.executions == cycles * 4 && ledger.executions == cycles * 4 &&
          ledger.state.paper.account->cash == s.paper.account->cash, "mixed replay");
    return {{"mode", "mixed"}, {"rate", int(rate)}, {"poll_ms", seed % 2 ? 1 : 100},
            {"processed", int(a.processed)}, {"raw", int(raw)}, {"decoded_rows", int(observations)},
            {"valid_raw_trades", int(tradeRows)}, {"valid_raw_quotes", int(quoteRows)},
            {"duplicates", int(s.duplicates)}, {"invalid", int(s.rejected)}, {"gaps", int(archive.gaps)},
            {"commands", int(commands)}, {"starts", int(cycles)}, {"fills", int(ledger.executions)},
            {"dispatches", int(dispatches)}, {"flushed", int(r.flushed)}, {"segments", int(archive.segments)},
            {"input_high", int(s.queue_high)}, {"recorder_high", int(s.performance.recorder_high)},
            {"wall_s", wall}, {"including_drain_eps", a.processed / wall}, {"snapshot_read", reads.json()},
            {"replay_s", replay.elapsed_seconds}, {"ledger_s", ledger.elapsed_seconds}};
}
}
