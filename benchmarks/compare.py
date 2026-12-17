"""Interleave independent processes. Arguments are unchanged R6 CLI workloads."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
parser.add_argument("before", type=Path)
parser.add_argument("after", type=Path)
parser.add_argument("repeat", type=int)
parser.add_argument("workloads", nargs="+")
args = parser.parse_args()
with args.output.open("x") as out:
    for rep in range(1, args.repeat + 1):
        for command in args.workloads:
            variants = [("before", args.before), ("after", args.after)]
            if rep % 2 == 0:
                variants.reverse()
            for variant, program in variants:
                print(rep, variant, command, file=sys.stderr, flush=True)
                result = subprocess.run([str(program.resolve()), *command.split()], stdout=subprocess.PIPE)
                row = json.loads(result.stdout) if result.returncode == 0 else {}
                row.update(variant=variant, rep=rep, command=command, exit_code=result.returncode)
                print(json.dumps(row, separators=(",", ":")), file=out, flush=True)
                result.check_returncode()
