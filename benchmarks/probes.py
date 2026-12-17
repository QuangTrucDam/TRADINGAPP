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
    return source.name, '#include "Metrics.hpp"\n' + text


pipeline = instrument(live / 'LivePipeline.cpp', [
    ('#include "live/TimingReporter.hpp"', '#include "TimingReporter.hpp"'),
    ('void LivePipeline::process() noexcept {', '@ r6::EndThread cpu{r6::run->processor};'),
    ('auto update = [&](bool terminal = false) {', '@ r6::Scope measure{r6::run->m.update};'),
    ('reporter.publish(s.performance, terminal);',
     'if (r6::run->telemetry) { r6::Scope summary{terminal ? r6::run->m.terminal_summary : r6::run->m.summary}; @ }'),
    ('publish(s);', '{ r6::Scope publication{r6::run->m.publish}; @ }'),
    ('writer->finish(processor.state(), &s);', 'if (r6::run->record) @'),
    ('const auto result = processor.apply(i);', '''
        auto &probe = *r6::run;
        const auto dispatch = r6::now();
        @
        const auto applied = r6::now();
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
            const auto start = r6::now();
            @
            const auto finish = r6::now();
            if (probe.active(index)) {
                probe.m.step.add(finish - start);
                probe.m.receipt_admit.add(finish - probe.stamp[index].sent);
            }
        }
    '''),
    ('++s.envelopes.failed;', 'r6::run->popped(e.sequence); @'),
    ('queue_wait.add(before - e.enqueued_ns);', 'if (r6::run->telemetry) @'),
    ('auto decoded = decode(config_.provider, config_.symbol, e.text, e.receipt_utc);', '''
        const auto parse = r6::now();
        @
        if (r6::run->active(e.sequence)) r6::run->m.decode.add(r6::now() - parse);
    '''),
    ('++s.envelopes.processed;', '@ r6::run->done();'),
    ('receipt_commit.add(elapsed(origin_) - e.enqueued_ns);', 'if (r6::run->telemetry) @'),
    ('if (std::chrono::steady_clock::now() - last_publish',
     'if (r6::run->publish && std::chrono::steady_clock::now() - last_publish'),
    ('checkpoint(Stage::Finish);', '@ r6::Scope finish{r6::run->m.finalize};'),
])
archive = instrument(live / 'SessionArchive.cpp', [
    ('if (closed_ || !recorder_.append({encodeStep(in,result,state,processing_ns),RecordType::Step}))', '''
    const auto start = r6::now();
    auto bytes = encodeStep(in,result,state,processing_ns);
    const auto encoded = r6::now();
    auto &p = *r6::run;
    p.stamp[p.current].recording = encoded;
    if (p.active(p.current)) p.m.encode.add(encoded - start);
    const bool ok = !closed_ && recorder_.append({std::move(bytes),RecordType::Step});
    if (ok) {
        ++p.admittedSteps;
        if (p.active(p.current)) p.m.append.add(r6::now() - encoded);
    }
    if (!ok)
    '''),
])
recorder = instrument(root / 'src/recording/SessionRecorder.cpp', [
    ('point(DiskStage::Write);', '@ const auto begin = r6::now();'),
    ('point(DiskStage::Flush);', '@ const auto flush = r6::now();'),
    ('if (step)\n            ++flushed_;', '''
        if (step) {
            const auto finish = r6::now();
            auto &p = *r6::run;
            const auto index = ++flushed_;
            p.written.store(finish, std::memory_order_relaxed);
            if (p.active(index)) {
                p.m.write.add(flush - begin);
                p.m.flush.add(finish - flush);
                p.m.receipt_write.add(finish - p.stamp[index].sent);
            }
        }
    '''),
    ('seal("continue");', 'r6::Scope rotation{r6::run->m.rotation}; @'),
    ('auto m = cursor_.manifest', 'r6::Scope manifestTime{r6::run->m.manifest}; @'),
    ('SegmentWriter writer(path,options,written_,flushed_);',
     'r6::EndThread cpu{r6::run->disk}; @'),
    ('if (queue_.pop(record))\n                    writer.consume(record);', '''
        if (queue_.pop(record)) {
            auto &p = *r6::run;
            const bool step = record.type == RecordType::Step;
            const auto start = r6::now();
            const auto index = step ? ++p.consumedSteps : 0;
            const auto rotations = p.m.rotation.count;
            writer.consume(record);
            if (step && p.active(index)) {
                const auto elapsed = r6::now() - start;
                p.m.recorder_wait.add(start - p.stamp[index].recording);
                p.m.writer.add(elapsed);
                if (p.m.rotation.count != rotations) p.m.rotated_service.add(elapsed);
            }
        }
    '''),
])
reporter = instrument(root / 'src/live/TimingReporter.hpp', [
    ('#include "Performance.hpp"', '#include "live/Performance.hpp"'),
    ('void consume() noexcept {', '@ r6::EndThread cpu{r6::run->reporter};'),
    ('if (before_sort_) before_sort_();', '@\n            { r6::Scope timing{r6::run->m.sort};'),
    ('signal(State::Idle);', '} @'),
])
for name, data in [pipeline, archive, recorder, reporter]:
    (out / name).write_text(data)
