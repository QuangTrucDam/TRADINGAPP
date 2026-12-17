# R6 offline benchmarks

Run from the repository root with the usual Qt6 desktop and live dependencies, CMake 3.16+, C++20 and Python 3.8+ standard library. The option defaults off. No test registration or network credentials are needed. The supplied scripts use Bash and a single-configuration Makefiles build. Use a fresh build tree.

~~~bash
set -eu
build=$(mktemp -d)
out=$(mktemp -d)
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DTRADING_BUILD_BENCHMARKS=ON -DBUILD_TESTING=ON
cmake --build "$build" -j4
export QT_QPA_PLATFORM=offscreen
python3 benchmarks/environment.py "$build" > "$out/environment.json"
"$build/benchmarks/r6_bench" K fixed 1000 100 700 42 32768
"$build/benchmarks/r6_control" K fixed 1000 100 700 42 32768
"$build/benchmarks/r6_bench" micro 42
python3 benchmarks/run.py "$build" sweep:1 boundary:1 long1000:3 refine:3 matrix:3 telemetry:3 load:3 mid:3 micro:3 long2000:3 long1500:3 > "$out/runs.jsonl"
python3 benchmarks/analyse.py "$out"
~~~

The last two commands reproduce the complete plan and eight SVGs. Run groups separately to explore. The analyser expects the named matrix including the 1,000/s trials and unique repetition numbers. Each line is a separate process. A failure of a correctness check gives nonzero exit. An accounted overload produces a JSON row with a nonempty failure field. Check that field before comparing throughput. Use the same seed across controls. The metadata script captures an allowlist from Linux and the Makefiles build where available. Qt version is in each run. Record toolchain options separately with other generators.

## Interface

`r6_bench MODE MODEL RATE WARM_MS MEASURE_MS [SEED [SEGMENT_BYTES]]` emits one compact JSON object. The bounds are 520–1,200,000 total envelopes, at most 10 s warm-up and 240 s measurement, and 16 KiB–64 MiB per part. Plan for about 4 KiB per event plus free space for other work. Each session has a private QTemporaryDir. Recovered structure, replay and ledger checks occur before directory destruction on successful recorded runs. Failure runs check the recovered prefix. No file in the project recordings directories is an output.

* G runs the paper worker without per-step recording, telemetry or periodic publication. J adds periodic publication. I adds timing series to J. H adds full recording to J without timing series. K runs the complete injected worker, writer, publication and offscreen chart poll. The slow mode adds 250 µs sleep per writer record to recorded telemetry processing without chart polling. G/I/J leave metadata-only temporary output with no successful archive. Disregard recorder high water for these modes.
* fixed uses periodic deadlines. burst groups 128 positions. variable delivers the first quarter of each second's positions over half a second and the rest over the next half. recovery compresses a quarter second into one burst after the first measured second and resumes normal spacing. max makes every position due immediately. Rate times total requested duration determines the count even for compressed plans. Measure their actual attempt rate separately.
* micro runs the generator, decode, queue, bar, indicator, strategy, hashing, telemetry, copy, order history and CSV cases. Debug shortens history to 100. The positional control executable accepts only K and links the original libraries. It keeps the common driver and GUI sampling. Its existing receipt metric spans the whole run, whereas profiled envelope histograms exclude the warm-up prefix.
* The generated source and header files in the binary tree are disposable. Edit probes.py, never the generated files. It checks unique anchors to catch source drift. Review the generated diff after changes to the dispatcher, recorder or schema. One run per process and exactly one dispatch per envelope are deliberate requirements for the timestamp indices. Multi-row decode and negative cases are separate. Do not mix them into this pipeline tape without adding a mapping for every dispatch.
* Durations in histograms are nanoseconds except depth (positions) and snapshot_bytes (estimated payload). Timeline tuples are elapsed ms, sampled input depth, approximate queued steps, RSS KiB, cumulative admitted envelopes and cumulative dequeued steps. The control lacks recorder sampling. Timelines omit warm-up. CPU and counters span startup through drain. Per-thread allocation coverage is ordinary C++ new. Details and qualifications appear in the [report](../docs/development/remediation/M3_R6AB_performance_baseline_and_profiling.md).

## Correctness

~~~bash
sha256sum recordings/*.jsonl build/recordings/*.jsonl > "$out/before.sha"
(cd "$build" && ctest -j3 --output-on-failure)
"$build/M3SessionTests" recordings/*.jsonl build/recordings/*.jsonl
bash benchmarks/check.sh "$(mktemp -d)"
sha256sum --check "$out/before.sha"
~~~

The local corpus command assumes the same 32+2 inventory. Two CTest fixtures need loopback listener access. LeakSanitizer needs permission to inspect its own process. For timing use only the Release binaries. The prior [R5 record](../docs/development/remediation/M3_R5_paper_trading_validation.md) describes the full regression environment.

## R6C/D comparisons and stress

Use these targets to identify where a complete offline session spends time, then confirm a change under the same arrival deadlines. They remain opt-in. The Qt desktop never starts a benchmark. All generated recordings live in disposable private temporary directories. The network, provider latency, compositor and physical display are outside the measurement. Run one Release process at a time after builds and correctness tests have finished. The original R6AB data and report are read-only controls.

The extended interface accepts measurements up to 240 seconds within the same 1.2 million position limit. For a single paired experiment, `before` and `build` below are two independent Release build directories. Preserve the unmodified source tree, including local tests, before making changes. Save each executable, the source diff and `environment.py` output. Rebuild the old tree using its own probes. Generated translation units depend on exact implementation sites. The [R6CD report](../docs/development/remediation/M3_R6CD_performance_optimization_and_validation.md) identifies the frozen inputs used here.

~~~bash
export QT_QPA_PLATFORM=offscreen
python3 benchmarks/compare.py "$out/example.jsonl" "$before/benchmarks/r6_bench" "$build/benchmarks/r6_bench" 3 'K fixed 2000 200 1200 42'
"$build/benchmarks/r6_bench" archive 42
"$build/benchmarks/r6_bench" orders 42
"$build/benchmarks/r6_bench" fills 42
"$build/benchmarks/r6_control" mixed 731
~~~

`compare.py` creates an exclusive new file and reverses the order on even repetitions. The original targets understand the unchanged positional interface and `micro`. For component comparisons the baseline must also have the corresponding benchmark-only extension. `archive` measures a mature state from the scripted fixture. It times the Qt reference fields, canonical encoding, complete step and frame separately. `orders` uses real Momentum sessions through the 20,000 record limit, collecting timings in bands ending at each labeled count. A band includes records after the previous point. `fills` isolates accounting from the setup copy. Debug and sanitizer histories are shorter.

Run the original suite above and the following extended groups for stress. Set `capacity` from successful repeated qualification runs. Choose further `longRATE:3` trials around any observed boundary. Keep the output root separate from `r6`. For a conservative storage estimate allow 4 KiB per scheduled position and at least 1 GiB spare. The largest simultaneous archive in this example is bounded by the largest individual plan. Check free space and available memory again on a different host.

~~~bash
mkdir -p "$out/stress"
python3 benchmarks/run.py "$build" fixed:1 load:1 mixed:1 roll:1 > "$out/stress/explore.jsonl"
python3 benchmarks/run.py "$build" long5000:3 > "$out/stress/long5000.jsonl"
capacity=5000  # example only, check every repetition first
python3 benchmarks/run.py "$build" "pulses$capacity:1" soak:1 > "$out/stress/recovery.jsonl"
~~~

* The fixed sweep is exploratory. For capacity require three independent 5 s + 30 s recorded K successes at the same rate. Check exact scheduled p99 ≤25 ms, maximum ≤100 ms, repeated queue recovery, complete settlement, zero loss, scan, replay and ledger in **each** run. A fast partial prefix is a failed session. Compare individual tails, means, CPU seconds per completion, allocations per dispatch and queue traces against local paired controls. Re-run a persistent drift with matching flags, seed, chart, segment limit and similar host load. Avoid timing builds, sanitizers or verification concurrently.
* `pulse125`, `pulse150`, `pulse2` and `pulse5` start each measured second with 100 ms at 1.25×, 1.5×, 2× and 5× the nominal rate. Base spacing resumes, then the remaining time stays quiet. `recovery_ms` measures time from burst end through ten consecutive post-burst completions within 1 ms of schedule. −1 indicates no such streak. `late_25ms` counts exact budget misses and `longest_above_1ms_ms` spans the first deadline to last completion in the longest consecutive slow interval. These are latency measures. The sampled queue timeline measures physical backlog.
* `mixed` runs in the uninstrumented control with separate counters for raw rows, synthetic normalized messages, dispatches, commands and frames. It alternates 40 scripted sessions with gaps, duplicate observations, deliberately invalid rows and Finnhub-style batches. Even and odd seeds select different mixes and polling frequencies. It does not infer a per-row deadline from an envelope index. `roll` exercises several telemetry windows. `soak` uses three measured minutes with recording.
* In the profiled build `encode` covers the fused step encoder. The old `json_build` plus `encode` means describe the comparable prior boundary. `step` also includes recorder admission. `summary` is the live handoff, `sort` the reporter, `terminal_summary` the final synchronization. `telemetry_age` measures sample cutoff to GUI observation. RSS includes the generated tape, timestamp array, offscreen canvas and queues. Allocation counters only see ordinary C++ new on instrumented threads. The histogram reports lower bin edges. `exact_p99_ns` uses post-run nearest rank over the original scheduled completion timestamps.
* JSONL preserves distributions, counters and timelines. CSV flattens nested fields by joining names with underscores. A blank cell indicates an inapplicable or unavailable measurement. `source` and one-based `line` identify the raw row. A percentile is for that process only. Neither summing component tails nor averaging trial percentiles describes a combined population.

The measured baseline can also be reconstructed in a **disposable** source copy using the stage patches and [command record](../docs/development/remediation/r6cd/commands.md). Keep your live worktree untouched. The report's `micro.csv` lists one timed operation or allocation count per row. The original JSONL also contains checksums, type layouts and non-distribution measurements.

Regenerate the ten comparison figures and tables with `python3 benchmarks/analyse_cd.py docs/development/remediation/r6cd` or point it at a complete copy of that directory. The script expects the staged pairs in `serialization`, `telemetry`, `orders`, `accounting` and `integrated` under `pairs.jsonl`, plus `stress` JSONL groups. Use the same names for new comparisons. An isolated command can be inspected directly without running the full report generator. Original R6AB results remain reproducible with `analyse.py` in a fresh directory.
