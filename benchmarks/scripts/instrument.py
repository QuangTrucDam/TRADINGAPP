"""Generate private benchmark translation units. Fail on missing/ambiguous sites."""
import sys
from pathlib import Path

root, out = map(Path, sys.argv[1:])
live = root / 'apps/gui/live'


def instrument(source, changes):
    text = source.read_text()
    for site, replacement in changes:
        if text.count(site) != 1:
            raise ValueError(f"review benchmark probe in {source.name}: {site}")
        text = text.replace(site, replacement.replace('@', site))
    return source.name, '#include "Profile.hpp"\n' + text


pipeline = instrument(live / 'LivePipeline.cpp', [
    ('#include "live/TimingReporter.hpp"', '#include "TimingReporter.hpp"'),
    ('void LivePipeline::process() noexcept {', '@ bench::EndThread cpu{bench::run->processor};'),
    ('auto update = [&](bool terminal = false) {', '@ bench::Scope measure{bench::run->m.update};'),
    ('reporter.publish(s.performance, terminal);',
     'if (bench::run->telemetry) { bench::Scope summary{terminal ? bench::run->m.terminal_summary : bench::run->m.summary}; @ }'),
    ('publish(s);', '{ bench::Scope publication{bench::run->m.publish}; @ }'),
    ('writer->finish(processor.state(), &s);', 'if (bench::run->record) @'),
    ('const auto result = processor.apply(i);', '''
        auto &probe = *bench::run;
        const auto dispatch = bench::now();
        @
        const auto applied = bench::now();
        const auto index = i.sequence;
        if (probe.active(index)) {
            probe.m.dispatch.add(dispatch - probe.stamp[index].sent);
            probe.m.apply.add(applied - dispatch);
        }
        probe.bars += result.bars.size();
        for (const auto &event : result.transitions) {
            probe.decisions += event.kind == "decision";
            if (event.kind == "fill") {
                ++probe.fills;
                probe.m.fill_commit.add(applied - probe.stamp[index].sent);
            }
        }
        auto &paper = processor.state().paper;
        if (paper.pending == 1 && paper.reserved_cash.units == 20201000) ++probe.holds;
        if (paper.pending == 1 && paper.reserved_shares == 10) ++probe.released;
    '''),
    ('core.add(ns);', 'if (probe.telemetry) @'),
    ('if (t.decision_to_submit_ns)', 'if (probe.telemetry && t.decision_to_submit_ns)'),
    ('archive.step(i, result, processor.state(), ns);', '''
        if (probe.record) {
            const auto start = bench::now();
            @
            const auto finish = bench::now();
            if (probe.active(index)) {
                probe.m.step.add(finish - start);
                probe.m.receipt_admit.add(finish - probe.stamp[index].sent);
            }
        }
    '''),
    ('++s.envelopes.failed;', 'bench::run->popped(e.sequence); @'),
    ('queue_wait.add(before - e.enqueued_ns);', 'if (bench::run->telemetry) @'),
    ('auto decoded = decode(config_.provider, config_.symbol, e.text, e.receipt_utc);', '''
        const auto parse = bench::now();
        @
        if (bench::run->active(e.sequence)) bench::run->m.decode.add(bench::now() - parse);
    '''),
    ('++s.envelopes.processed;', '@ bench::run->done();'),
    ('receipt_commit.add(elapsed(origin_) - e.enqueued_ns);', 'if (bench::run->telemetry) @'),
    ('if (std::chrono::steady_clock::now() - last_publish',
     'if (bench::run->publish && std::chrono::steady_clock::now() - last_publish'),
    ('checkpoint(Stage::Finish);', '@ bench::Scope finish{bench::run->m.finalize};'),
])
archive = instrument(live / 'SessionArchive.cpp', [
    ('if (closed_ || !recorder_.append({encodeStep(in,result,state,processing_ns),RecordType::Step}))', '''
    const auto start = bench::now();
    auto bytes = encodeStep(in,result,state,processing_ns);
    const auto encoded = bench::now();
    auto &p = *bench::run;
    p.stamp[p.current].recording = encoded;
    if (p.active(p.current)) p.m.encode.add(encoded - start);
    const bool ok = !closed_ && recorder_.append({std::move(bytes),RecordType::Step});
    if (ok) {
        ++p.admittedSteps;
        if (p.active(p.current)) p.m.append.add(bench::now() - encoded);
    }
    if (!ok)
    '''),
])
recorder = instrument(root / 'src/recording/SessionRecorder.cpp', [
    ('point(DiskStage::Write);', '@ const auto begin = bench::now();'),
    ('point(DiskStage::Flush);', '@ const auto flush = bench::now();'),
    ('if (step)\n            ++flushed_;', '''
        if (step) {
            const auto finish = bench::now();
            auto &p = *bench::run;
            const auto index = ++flushed_;
            p.written.store(finish, std::memory_order_relaxed);
            if (p.active(index)) {
                p.m.write.add(flush - begin);
                p.m.flush.add(finish - flush);
                p.m.receipt_write.add(finish - p.stamp[index].sent);
            }
        }
    '''),
    ('seal("continue");', 'bench::Scope rotation{bench::run->m.rotation}; @'),
    ('auto m = cursor_.manifest', 'bench::Scope manifestTime{bench::run->m.manifest}; @'),
    ('SegmentWriter writer(path,options,written_,flushed_);',
     'bench::EndThread cpu{bench::run->disk}; @'),
    ('if (queue_.pop(record))\n                    writer.consume(record);', '''
        if (queue_.pop(record)) {
            auto &p = *bench::run;
            const bool step = record.type == RecordType::Step;
            const auto start = bench::now();
            const auto index = step ? ++p.consumedSteps : 0;
            const auto rotations = p.m.rotation.count;
            writer.consume(record);
            if (step && p.active(index)) {
                const auto elapsed = bench::now() - start;
                p.m.recorder_wait.add(start - p.stamp[index].recording);
                p.m.writer.add(elapsed);
                if (p.m.rotation.count != rotations) p.m.rotated_service.add(elapsed);
            }
        }
    '''),
])
reporter = instrument(root / 'src/live/TimingReporter.hpp', [
    ('#include "Performance.hpp"', '#include "live/Performance.hpp"'),
    ('void consume() noexcept {', '@ bench::EndThread cpu{bench::run->reporter};'),
    ('if (before_sort_) before_sort_();', '@\n            { bench::Scope timing{bench::run->m.sort};'),
    ('signal(State::Idle);', '} @'),
])
for name, data in [pipeline, archive, recorder, reporter]:
    (out / name).write_text(data)
