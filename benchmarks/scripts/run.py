"""Run offline benchmarks in isolated processes and optionally export raw results."""
import argparse
import csv
import json
import os
import subprocess
import sys
from contextlib import ExitStack
from pathlib import Path

sys.dont_write_bytecode = True

from environment import ROOT, environment
from workloads import CATEGORIES, command, presets


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build-bench")
    parser.add_argument("--list", action="store_true")
    select = parser.add_mutually_exclusive_group()
    select.add_argument("--benchmark", choices=sum(CATEGORIES.values(), ()))
    select.add_argument("--category", choices=CATEGORIES)
    select.add_argument("--preset", choices=presets(5000))
    parser.add_argument("--size", choices=("quick", "full"))
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--seed", type=int)
    parser.add_argument("--rate", type=int, help="nominal events/s for pulses or sustained")
    parser.add_argument("--compare", type=Path, help="another build to run first on odd trials")
    parser.add_argument("--defer-review", action="store_true",
                        help="hold recorded trials after drain and release reviews together")
    parser.add_argument("--output", type=Path, help="new .json or .csv filename under BUILD/results")
    args = parser.parse_args()
    if args.preset and args.size:
        parser.error("presets have fixed sizes")
    if args.rate is not None and (args.rate <= 0 or args.preset not in ("pulses", "sustained")):
        parser.error("--rate requires a positive rate and --preset pulses or sustained")
    if args.seed is None:
        args.seed = 731 if args.preset in ("soak", "rolling") else 42
    if args.repeat < 1 or not 0 <= args.seed < 2**32:
        parser.error("expected positive repetitions and an unsigned 32-bit seed")
    if args.output and (args.output.name != str(args.output) or args.output.suffix not in (".json", ".csv")):
        parser.error("use a filename ending in .json or .csv")
    args.size = args.size or "quick"
    return args


def trials(args):
    if args.preset:
        for i, plan in enumerate(presets(args.rate or 5000)[args.preset], 1):
            yield f"{args.preset}-{i}", plan.command(args.seed)
    else:
        for name in CATEGORIES.get(args.category, (args.benchmark or "processing",)):
            yield name, command(name, args.size, args.seed)


def run(jobs, deferred):
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
    env.pop("BENCH_REVIEW_BARRIER", None)
    if not deferred:
        for row, cmd in jobs:
            row["result"] = json.loads(subprocess.check_output(cmd, env=env))
            yield row
        return

    # Only live phases run serially. Release the independent archive readers together.
    with ExitStack() as stack:
        pending = []
        for row, cmd in jobs:
            process = stack.enter_context(subprocess.Popen(
                cmd, env=dict(env, BENCH_REVIEW_BARRIER="1"),
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
            if process.stdout.readline().strip() != "drained":
                raise RuntimeError(f"{row['name']} failed before review")
            pending.append((row, process))
        for _, process in pending:
            process.stdin.write("v")
            process.stdin.flush()
        for row, process in pending:
            output = process.stdout.read()
            if process.wait():
                raise RuntimeError(f"{row['name']} review failed")
            row["result"] = json.loads(output)
            yield row


def summary(data, prefix=""):
    if isinstance(data, list):
        return summary(data[0], prefix) if data else ""
    if not isinstance(data, dict):
        return ""
    if "set_bytes" in data:
        return f"set={data['set_bytes']:g} map={data['map_bytes']:g} bytes/node"
    if "Bar" in data:
        return f"Bar={data['Bar']['size']} bytes"
    if data.get("failure"):
        return f"OVERLOAD {data['failure']} processed={data['processed']}"
    for field in ("including_drain_eps", "eps", "queue_eps"):
        if field in data:
            return f"{field}={data[field]:,.0f}"
    if "p99" in data:
        return f"{prefix} p50={data['p50']:g} ns p99={data['p99']:g} ns"
    for key, value in data.items():
        if key != "clock":
            label = summary(value, f"{prefix}.{key}" if prefix else key)
            if label:
                return label
    return ""


def flatten(data, prefix=""):
    for key, value in data.items():
        name = prefix + key
        if isinstance(value, dict):
            yield from flatten(value, name + ".")
        else:
            yield name, json.dumps(value, separators=(",", ":")) if isinstance(value, list) else value


def main():
    args = arguments()
    if args.list:
        for category, names in CATEGORIES.items():
            print(f"{category:12} {' '.join(names)}")
        print(f"{'presets':12} {' '.join(presets(5000))}")
        return
    cases = list(trials(args))
    if args.defer_review and any(cmd[1] not in ("equity", "crypto", "record", "slow") for _, cmd in cases):
        raise ValueError("deferred review requires recorded pipeline plans")
    builds = {"current": args.build.resolve()}
    if args.compare:
        builds = {"baseline": args.compare.resolve(), **builds}
    programs = {cmd[0] for _, cmd in cases}
    metadata = {key: environment(path, programs) for key, path in builds.items()}
    jobs = []
    for rep in range(1, args.repeat + 1):
        for name, cmd in cases:
            for variant in (list(builds) if rep % 2 else reversed(builds)):
                row = dict(name=name, variant=variant, repetition=rep, command=cmd)
                jobs.append((row, [str(builds[variant] / "benchmarks" / cmd[0]), *map(str, cmd[1:])]))
    output = args.build / "results" / args.output if args.output else None
    if output and output.exists():
        raise FileExistsError(output)
    rows = []
    for row in run(jobs, args.defer_review):
        result = row["result"]
        detail = summary(result) or "completed"
        print(f"{row['name']:20} {row['variant']:9} #{row['repetition']}  {detail}", flush=True)
        rows.append(row)
    if output:
        output.parent.mkdir(exist_ok=True)
        with output.open("x", newline="") as stream:
            if output.suffix == ".json":
                json.dump(dict(environment=metadata, trials=rows), stream, indent=2)
            else:
                records = [dict(flatten(dict(row, environment=metadata[row["variant"]]))) for row in rows]
                writer = csv.DictWriter(stream, sorted(set().union(*(r.keys() for r in records))))
                writer.writeheader()
                writer.writerows(records)
        print(output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        raise SystemExit(f"Benchmark failed: {error}")
