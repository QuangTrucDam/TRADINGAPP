"""Run named groups in independent processes, write one JSON object per line."""
import json
import subprocess
import sys
from pathlib import Path

build, *groups = sys.argv[1:]
binaries = Path(build).resolve() / 'benchmarks'


def trials(group):
    if group == 'sweep':
        for rate in [100,1000,5000,10000,25000,50000,100000]:
            yield f'K fixed {rate} 100 {max(500, 530000//rate)}'
    elif group == 'refine':
        for rate in [1500,2000,2500,3500]:
            yield f'K fixed {rate} 200 1000'
    elif group == 'boundary':
        for rate in [3000,4000,4500,5500,6500]:
            yield f'K fixed {rate} 200 800'
    elif group == 'mid':
        yield 'K fixed 2000 2000 8000'
    elif group == 'matrix':
        for mode in ['G','H','I','J','K','control']:
            yield f'{mode} fixed 1500 200 1200'
        yield 'K fixed 1500 200 1200 42 32768'
    elif group == 'load':
        for model in ['burst','variable','recovery']:
            yield f'K {model} 1000 200 2050'
        yield 'K max 100000 0 300'
        yield 'slow fixed 5000 0 3000'
    elif group == 'telemetry':
        for mode in ['I','J']:
            yield f'{mode} fixed 25000 500 4500'
    elif group == 'fixed':
        for rate in [100,1000,1500,2000,3000,4000,5000,6000,7000,8000,9000,10000,25000,50000,100000]:
            yield f'K fixed {rate} 100 {max(500,530000//rate)} 42'
    elif group.startswith('pulses'):
        for multiplier in [125,150,2,5]:
            yield f'K pulse{multiplier} {int(group[6:])} 500 3000 42'
    elif group == 'soak':
        yield 'K fixed 1200 5000 180000 731'
    elif group == 'roll':
        yield 'I fixed 25000 500 12000 731'
    elif group == 'mixed':
        for seed in [42,731]:
            yield f'mixed {seed}'
    elif group == 'micro':
        yield 'micro'
    elif group.startswith('long'):
        yield f'K fixed {int(group[4:])} 5000 30000'
    else:
        raise ValueError(group)


for item in groups:
    group, repeat = item.split(':')
    for rep in range(1,int(repeat)+1):
        for command in trials(group):
            control = command.startswith(('control','mixed'))
            program = binaries / ('r6_control' if control else 'r6_bench')
            args = command.replace('control','K').split()
            print(group, rep, command, file=sys.stderr, flush=True)
            data = json.loads(subprocess.check_output([str(program), *args]))
            data.update(group=group, rep=rep, control=control)
            print(json.dumps(data,separators=(',',':')),flush=True)
