"""Allowlisted metadata only. Never copy a path, hostname or arbitrary flags."""
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    return path.read_text() if path.is_file() else ''


def git(*args):
    if shutil.which('git'):
        result = subprocess.run(['git', *args], capture_output=True, text=True)
        if result.returncode == 0:
            return result.stdout.strip()


build = Path(sys.argv[1])
cpu = read(Path('/proc/cpuinfo'))
model = re.search(r'model name\s+: (.+)', cpu)
memory = dict(re.findall(r'(MemTotal|MemAvailable):\s+(\d+)',read(Path('/proc/meminfo'))))
cores = set()
for part in cpu.split('\n\n'):
    ids = re.findall(r'(?:physical id|core id)\s+: (\d+)',part)
    if len(ids) == 2:
        cores.add(tuple(ids))
flags = read(build / 'benchmarks/CMakeFiles/r6_bench.dir/flags.make')
compiler = re.search(r'M3_COMPILER_INFO="([\w.\-]+)"',flags)
status = git('status','--porcelain')
def default_size(header, field):
    match = re.search(r'\b'+field+r'\{(\d+)\}',read(Path(header)))
    return int(match.group(1)) if match else None


result = dict(input_capacity=default_size('src/marketdata/live/LiveTypes.hpp','queue_capacity'),
              recorder_capacity=default_size('src/recording/SessionRecorder.hpp','capacity'),
              revision=git('rev-parse','HEAD'),dirty=None if status is None else bool(status),
              recording_build=read(build/'recording-id').strip(),
              os=platform.system(),kernel=platform.release(),arch=platform.machine(),
              cpu=model.group(1) if model else None,logical=os.cpu_count(),physical=len(cores) or None,
              memory_kib=memory,compiler=compiler.group(1) if compiler else None,
              flags=re.findall(r'(?<!\S)-(?:O[0-3sg]|DNDEBUG|std=c\+\+\w+|fPIC|pthread)(?!\S)',flags),
              binaries={f.name:digest(f) for f in (build/'benchmarks').glob('r6_*') if f.is_file()},
              tools={tool:bool(shutil.which(tool)) for tool in
                     ['perf','time','valgrind','callgrind_annotate','ms_print','heaptrack']},
              perf_event_paranoid=read(Path('/proc/sys/kernel/perf_event_paranoid')).strip(),
              sources={p.name:digest(p) for p in Path(__file__).parent.iterdir()
                       if p.suffix in ['.hpp','.cpp'] or p.name in ['probes.py','CMakeLists.txt']})
print(json.dumps(result,indent=2,sort_keys=True))
