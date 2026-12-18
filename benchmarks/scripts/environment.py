"""Allowlisted metadata for comparisons without hostnames or absolute paths."""
import hashlib
import os
import platform
import re
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def read(path):
    return path.read_text() if path.is_file() else ""


def git(*args):
    if shutil.which("git"):
        result = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True)
        if result.returncode == 0:
            return result.stdout.strip()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def capacity(header, field):
    match = re.search(r"\b" + field + r"\{(\d+)\}", read(ROOT / header))
    return int(match.group(1)) if match else None


def environment(build, programs):
    cpu = read(Path("/proc/cpuinfo"))
    model = re.search(r"model name\s+: (.+)", cpu)
    cores = set()
    for part in cpu.split("\n\n"):
        ids = re.findall(r"(?:physical id|core id)\s+: (\d+)", part)
        if len(ids) == 2:
            cores.add(tuple(ids))
    status = git("status", "--porcelain")
    source = ROOT / "benchmarks"
    return dict(
        os=platform.system(), kernel=platform.release(), arch=platform.machine(),
        cpu=model.group(1) if model else None, logical=os.cpu_count(), physical=len(cores) or None,
        memory_kib=dict(re.findall(r"(MemTotal|MemAvailable):\s+(\d+)", read(Path("/proc/meminfo")))),
        runner_revision=git("rev-parse", "HEAD"), runner_dirty=None if status is None else bool(status),
        recording_build=read(build / "recording-id").strip(),
        compiler=read(build / "benchmarks/compiler.txt").strip(),
        input_capacity=capacity("src/marketdata/live/LiveTypes.hpp", "queue_capacity"),
        recorder_capacity=capacity("src/recording/SessionRecorder.hpp", "capacity"),
        binaries={p: digest(build / "benchmarks" / p) for p in programs},
        runner_sources={str(p.relative_to(source)): digest(p) for p in source.rglob("*")
                 if p.suffix in (".hpp", ".cpp", ".py") or p.name == "CMakeLists.txt"},
        tools={t: bool(shutil.which(t)) for t in
               ("perf", "time", "valgrind", "callgrind_annotate", "ms_print", "heaptrack")},
        perf_event_paranoid=read(Path("/proc/sys/kernel/perf_event_paranoid")).strip(),
    )
