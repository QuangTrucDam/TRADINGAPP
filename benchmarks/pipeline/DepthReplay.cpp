#include "DepthTape.hpp"
#include "Metrics.hpp"
#include "SessionArchive.hpp"
#include "recording/SegmentFormat.hpp"
#include <QFile>
#include <QTemporaryDir>
#include <map>

using bench::now;
using bench::check;
using namespace std::chrono_literals;

namespace trading_app_cli::live {
struct PipelineProbe {
    static QJsonObject run(bool burst, int ticks) {
        QTemporaryDir dir;
        Configuration c;
        c.depth.enabled = true;
        c.recording_directory = dir.path().toStdString();
        check(dir.isValid(), "temporary directory");
        auto [tape, generation, id, mutations, ms] = bench::depthTape(burst, ticks);
        LivePipeline::Hooks hooks;
        hooks.dispatchClock = [](const Envelope &e) { return std::pair{e.receipt_ns, e.receipt_utc}; };
        bench::Allocations processor;
        hooks.point = [&](LivePipeline::Stage stage, const ProcessorState *) {
            if (stage == LivePipeline::Stage::Finish) processor = bench::alloc;
        };
        auto start = now();
        auto send = [&](auto &, auto &q, auto &stop, auto &, auto origin) {
            auto zero = std::chrono::duration_cast<std::chrono::nanoseconds>(origin.time_since_epoch()).count();
            for (auto &e : tape) {
                auto delay = burst ? ((e.sequence - 1) / 128) * 64000000LL : e.receipt_ns;
                std::this_thread::sleep_until(bench::Clock::time_point(std::chrono::nanoseconds(start + delay)));
                e.enqueued_ns = now() - zero;
                if (stop || !q.push(std::move(e))) break;
            }
        };
        LivePipeline pipe(c, send, {}, hooks);
        bench::Histogram reads;
        while (!pipe.finished()) {
            auto t = now();
            auto s = pipe.snapshot();
            reads.add(now() - t);
            std::this_thread::sleep_for(5ms);
        }
        auto snap = pipe.snapshot();
        double wall = (now() - start) / 1e9;
        QJsonObject j{{"mode", burst ? "burst" : "mixed"}, {"input_high", double(snap.queue_high)},
            {"recorder_high", double(snap.performance.recorder_high)}, {"failure", description(snap.failure)}};
        check(snap.replay_eligible && snap.processed == tape.size() && !snap.paper.account, "settlement");
        j["read_ns"] = reads.json();
        j["queue_p99_us"] = snap.performance.queue_wait.p99_us.value_or(-1);
        j["queue_max_us"] = snap.performance.queue_wait.maximum_us;
        j["commit_p99_us"] = snap.performance.receipt_to_commit.p99_us.value_or(-1);
        j["commit_max_us"] = snap.performance.receipt_to_commit.maximum_us;
        j["core_mean_allocations"] = double(processor.calls) / tape.size();
        j["core_mean_bytes"] = double(processor.bytes) / tape.size();
        j["steps"] = int(tape.size());
        j["wall_s"] = wall;
        j["mutations"] = int(mutations);
        j["eps"] = tape.size() / wall;
        j["levels_s"] = mutations / wall;
        auto mark = now();
        auto a = loadArchive(snap.recording);
        j["scan_verify_s"] = (now() - mark) / 1e9;
        mark = now();
        auto r = decisionReplay(a);
        auto replay = (now() - mark) / 1e9;
        check(r.passed && r.state.depth && r.state.depth->status.recoveries == generation - 1 &&
            r.state.depth->status.local == id && r.state.trades == unsigned(ticks) &&
            r.state.quotes == unsigned(ticks), "depth replay");
        j["recoveries"] = int(generation - 1);
        j["replay_eps"] = a.steps / replay;
        j["replay_levels_s"] = mutations / replay;
        mark = now();
        check(ledgerAudit(a).passed, "ledger");
        j["ledger_s"] = (now() - mark) / 1e9;
        auto root = QString::fromStdString(a.path);
        std::int64_t bytes = QFile(root + ".manifest").size();
        bench::Histogram decode, service, sync, encode, apply, verify, integrity;
        std::map<int, bench::Histogram> sizes;
        segment::Cursor cursor;
        LiveProcessor independent("BTCUSDT", Provider::Binance, PaperPolicy::R5, MarketPolicy::E2, c.depth);
        for (unsigned part = 1; part <= a.segments; ++part) {
            QFile f(segment::path(root, part));
            check(f.open(QIODevice::ReadOnly), "read");
            bytes += f.size();
            mark = now();
            auto data = f.readAll();
            j["file_ns"] = j["file_ns"].toDouble() + double(now() - mark);
            for (auto line : data.split('\n')) {
                if (line.isEmpty()) continue;
                auto begin = now();
                auto step = QJsonDocument::fromJson(line).object()["body"].toObject();
                auto parsed = now();
                auto frame = segment::frame(segment::encode(step), cursor.index, cursor.previous);
                check(frame.bytes == line + '\n', "canonical integrity");
                cursor.advance(frame);
                auto checked = now();
                integrity.add(checked - parsed);
                if (step["kind"] != "step") continue;
                auto i = inputFromJson(step["input"].toObject());
                decode.add((parsed - begin) + (now() - checked));
                if (i.depth && i.depth->kind == DepthKind::Snapshot) {
                    sync.add(step["processing_ns"].toString().toLongLong());
                    j["snapshot_bytes"] = int(line.size() + 1);
                }
                if (i.depth && i.depth->kind == DepthKind::Delta) {
                    const auto duration = step["processing_ns"].toString().toLongLong();
                    service.add(duration);
                    sizes[int(i.depth->bids.size() + i.depth->asks.size())].add(duration);
                }
                begin = now();
                auto out = independent.apply(i);
                auto t = now();
                apply.add(t - begin);
                auto body = encodeStep(i, out, independent.state(), {});
                bench::checksum += body.size();
                encode.add(now() - t);
                t = now();
                check(stateJson(independent.state()) == step["commit"], "analytical evidence");
                verify.add(now() - t);
            }
        }
        j["bytes"] = double(bytes);
        j["bytes_step"] = double(bytes) / a.steps;
        j["bytes_change"] = double(bytes) / mutations;
        j["hour_MB"] = double(bytes) * 3.6 / (ms - 1797508800000LL);
        j["record_MB_s"] = bytes / 1e6 / wall;
        for (auto &[n, h] : sizes) j["delta_" + QString::number(n)] = h.json();
        j["integrity_ns"] = integrity.json();
        j["decode_ns"] = decode.json();
        j["service_ns"] = service.json();
        j["snapshot_ns"] = sync.json();
        j["apply_ns"] = apply.json();
        j["verify_ns"] = verify.json();
        j["encode_ns"] = encode.json();
        return j;
    }
};
}

QJsonObject depthReplay(bool burst, bool quick) {
    return trading_app_cli::live::PipelineProbe::run(burst, quick ? (burst ? 205 : 5) : (burst ? 4000 : 300));
}
