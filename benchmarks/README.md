# Offline performance benchmarks

The suite uses synthetic market events, temporary recordings and offscreen Qt
widgets. It requires the project's desktop and live dependencies, C++20,
CMake 3.16 or later and Python 3.8 or later. Python uses the standard library only.
Benchmark targets are disabled by default.

## Build and run

From the repository root, use a separate Release build with a single-configuration
generator such as Makefiles or Ninja.

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release -DTRADING_BUILD_BENCHMARKS=ON
cmake --build build-bench --target benchmarks -j4

python3 benchmarks/scripts/run.py --list
python3 benchmarks/scripts/run.py --benchmark order-book --size quick
python3 benchmarks/scripts/run.py --category analytics --repeat 3 --seed 731 --output analytics.json
python3 benchmarks/scripts/run.py --benchmark equity --size full --output equity.csv
```

The default is one quick `processing` trial with seed 42. Use `--build PATH`
to select a different build. Each trial starts a fresh process. Quick runs
reduce iteration counts or tape lengths for smoke checks. Use full runs for
comparisons. Seeds control randomized inputs. Fixed fixtures stay identical.

The console shows a representative measurement per trial. Optional exports
create a new file under `BUILD/results/` and refuse to overwrite existing files.
JSON preserves individual commands, results, distributions and environment
metadata. CSV has one row per trial with dotted field names and JSON arrays.
The build directories shown here are ignored by Git.

## Categories

| Category | Workloads and measurements |
| --- | --- |
| marketdata | Event generation, decoding, queue transfer, bar construction, trade classification, map and vector operations, production depth updates and projections |
| analytics | Signed volume, cumulative delta, VWAP, liquidity, imbalance, rolling statistics and snapshot costs |
| execution | Filled, rejected and expired order histories, pending order lookup, marks, account copies and fill application |
| pipeline | Equity and crypto throughput, scheduled latency, overload, burst recovery, mixed dispatch and depth synchronization |
| storage | Step encoding, recording, rotation, slow writes, verified replay and a separate historical CSV simulation |
| gui | Depth ladder, cumulative depth, chart rendering and refresh into offscreen images |
| memory | Allocation bytes per set and map node, object sizes and alignment |

Use `--list` for individual names and fixed presets. The storage category
includes the historical simulation. Select `archive` or `depth-replay` to run
only those workloads.

## Reproducible comparisons

```sh
python3 benchmarks/scripts/run.py --preset pulses --rate 5000 --repeat 3
python3 benchmarks/scripts/run.py --preset providers --defer-review
python3 benchmarks/scripts/run.py --benchmark crypto-burst --size full --compare build-baseline --repeat 3
```

[Workload definitions](scripts/workloads.py) specify the rates, warm-ups,
durations and segment sizes. Presets have fixed sizes. The sustained and
pulse plans accept a rate override. The soak and rolling presets default to
seed 731. For mixed traffic, even and odd seeds select different batch sizes
and polling intervals.

Use two compatible builds for paired comparisons. Their order reverses on
even repetitions. Keep the host idle and match compiler options. Allow roughly
4 KiB per scheduled event plus 1 GiB spare for temporary archives. Deferred
review holds all participating archives and processes until the last live
phase drains. Their scans, replays and ledger audits then compete for resources.

## Measurement method

- Steady-clock histograms report nanoseconds unless a field indicates another
  unit. Depth counts queue entries. Snapshot sizes are estimated bytes.
  Percentiles use lower bin edges with 64 subdivisions per doubling. The
  profiled pipeline also computes exact nearest-rank scheduled p99 after drain.
  Compare tails per trial. Timer and loop costs remain in component samples.
- The profiled pipeline measures private copies generated in the build tree
  by [instrument.py](scripts/instrument.py). Each insertion requires a unique
  source match. The control links the ordinary libraries. Profiled envelope
  timings exclude warm-up. Control telemetry and throughput including drain
  cover the entire session. Network and display compositor latency are excluded.
- Allocation counters track ordinary C++ new on measured threads. They exclude
  direct malloc, aligned allocations and Qt's private allocators. Component
  calls and bytes are per sample. Fields prefixed with new_ are totals.
- Event conservation, settlement, book equality, archive integrity and replay
  checks guard the corresponding measurements. Overload rows identify the
  terminal failure and verified prefix. Exclude these from sustained throughput
  comparisons. Standalone fixture checks live in `tests/benchmarks/` and
  register with CTest when both benchmarks and testing are enabled.
