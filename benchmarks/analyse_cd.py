"""Audit R6CD ledgers, flatten per-process distributions, and draw measured series."""
import csv
import json
from pathlib import Path
from statistics import median
import sys
from plots import plot

root = Path(sys.argv[1])
fig = root / 'figures'
fig.mkdir(exist_ok=True)
runs = []
for path in sorted(root.glob('*/*.jsonl')):
    for line, text in enumerate(path.read_text().splitlines(), 1):
        row = json.loads(text)
        assert row.get('exit_code', 0) == 0, (path, line)
        row.update(stage=path.parent.name, source=path.name, line=line)
        runs.append(row)


def flatten(d, prefix=''):
    for k, v in d.items():
        name = prefix+k
        if isinstance(v, dict):
            yield from flatten(v, name+'_')
        elif k != 'timeline':
            yield name, v


def table(name, rows):
    rows = [dict(flatten(r)) for r in rows]
    fields = ['stage', 'source', 'line', 'variant', 'group', 'rep', 'mode', 'model', 'rate']
    fields += sorted(set().union(*(r.keys() for r in rows))-set(fields))
    with (root/name).open('w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=fields, lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


live = [r for r in runs if 'metrics' in r]
for r in live:
    assert r['attempted'] == r['admitted'] + r['rejected']
    assert r['admitted'] == r['processed'] + r['discarded'] + r['interrupted']
    assert r['scheduled'] == r['attempted'] + r['unattempted'] and r['settled']
    assert r['recorded'] == r['written'] == r['flushed']
    if r['failure']:
        assert r['integrity'] != 0 and not r.get('replay_s')
        assert r['produced'] == r['recorded'] + r['recorder_failures']
        continue
    assert r['scheduled'] == r['processed'] == r['dispatches']
    assert r['cash_units'] == 100492000 and r['fills'] == 2
    if r['mode'] in ('H', 'K', 'slow'):
        assert r['dispatches'] == r['recorded'] and r['replay_s'] and r['ledger_s']
        assert r['trades'] + r['quotes'] == r['raw']
    if 'processor' in r:
        m = r['metrics']
        assert m['scheduled_completion']['n'] == r['scheduled'] - r['rate']*r['warm_ms']//1000
        for key in ('new_calls', 'new_bytes'):
            r[key+'_per_dispatch'] = r['processor'][key]/r['dispatches']
        if 'encode' in m:
            r['serialization_mean_ns'] = m['encode']['mean'] + m.get('json_build',{}).get('mean',0)
    if 'initial_kib' in r:
        r['rss_change_kib'] = r['end_kib']-r['initial_kib']
table('summary.csv', [r for r in runs if 'mode' in r])
# One row per timed operation and history point keeps the sheet narrow.
def components(d, path=''):
    if 'mean' in d and 'n' in d:
        yield dict(component=path, **d)
        return
    for key, value in d.items():
        name = path + '.' + key if path else key
        if isinstance(value,dict):
            yield from components(value,name)
        elif key in ('calls_per_fill','bytes_per_fill','session_bytes'):
            yield dict(component=name,value=value)


table('micro.csv', [dict(stage=r['stage'], source=r['source'], line=r['line'],
                         variant=r.get('variant'), rep=r.get('rep'), **measurement)
                    for r in runs if 'mode' not in r for measurement in components(r)])


def draw(name, title, unit, labels, lines, log=False):
    plot(fig, name, title, unit, labels, lines, log)


def pairs(stage, mode=None):
    rows = [r for r in runs if r['stage']==stage and r['source']=='pairs.jsonl' and r.get('variant') and r.get('mode')==mode]
    return [(v, [r for r in rows if r['variant']==v]) for v in ['before','after']]


labels = ['0','10','100','1000','10000']
draw('allocations','Allocation requests per fill','Ordinary new calls · x axis counts prior executions · log scale',
     labels, [(v,[median(r[k]['calls_per_fill'] for r in rows) for k in labels])
              for v,rows in pairs('accounting')],True)
labels.append('20000')
draw('history','Timer and paper snapshot','Filled history · median of run means in µs · log scale',
     labels, [(v,[median(r['filled'][k]['timer_snapshot']['mean'] for r in rows)/1000 for k in labels])
              for v,rows in pairs('orders')],True)
for name,stage,mode,title,unit,value in [
        ('serialization','serialization',None,'Encoding one 2,298-byte dispatch','Mean µs per step',
         lambda r:r['step']['mean']/1000),
        ('telemetry','telemetry','I','25,000/s with timing collection','Scheduled p99 in ms · log scale',
         lambda r:r['metrics']['scheduled_completion']['p99']/1e6)]:
    draw(name,title,unit,['Trial 1','Trial 2','Trial 3'],
         [(v,[value(r) for r in rows]) for v,rows in pairs(stage,mode)],name=='telemetry')

paired = pairs('integrated','K')
rates = sorted({r['rate'] for _,rows in paired for r in rows})
for name,title,unit,value,log in [
        ('throughput','Recorded throughput including drain','Completed envelopes/s',
         lambda r:r['including_drain_eps'],False),
        ('queues','Input queue high water','Envelopes · log scale',lambda r:r['input_high'],True),
        ('memory','Peak live resident memory','MiB · includes generator and chart',lambda r:r['peak_kib']/1024,False)]:
    draw(name,title,unit+' · median by offered rate',
         [str(x) for x in rates],[(v,[median(value(r) for r in rows if r['rate']==x and not r['failure'])
                                      for x in rates]) for v,rows in paired],log)
draw('latency','Latency at the highest paired rate','Scheduled completion in ms · median of per-run percentiles · log scale',
     ['p50','p95','p99'],[(v,[median(r['metrics']['scheduled_completion'][k] for r in rows
                                   if r['rate']==rates[-1])/1e6 for k in ['p50','p95','p99']]) for v,rows in paired],True)

def meets_gates(row):
    if (row['failure'] or row['mode']!='K' or row['model']!='fixed' or
            not row.get('ledger_s') or not row.get('replay_s') or row['physical_suffix'] or
            row['recorder_failures'] or row['rejected'] or row['interrupted'] or row['discarded']):
        return False
    t = row['timeline']
    # Use the sampled trace as a screen, then inspect the full time series.
    stable = all(any(i<=2 and w<=2 for _,i,w,*_ in t[k*len(t)//3:(k+1)*len(t)//3]) for k in range(3))
    return (stable and row['exact_p99_ns']<=25000000 and
            row['metrics']['scheduled_completion']['max']<=100000000)


long = [r for r in live if r['stage']=='stress' and r['warm_ms']>=5000 and r['ms']==30000]
for rate in sorted({r['rate'] for r in long}):
    trials = [r for r in long if r['rate']==rate]
    qualified = len({r['rep'] for r in trials})>=3 and all(map(meets_gates,trials))
    print(rate, 'passes screen' if qualified else 'unqualified', len(trials), 'trials')
passed = [r for r in long if not r['failure']]
draw('capacity','Sustained runs with complete recordings','Scheduled ms · each label gives offered rate and trial',
     [str(r['rate'])+'/'+str(r['rep']) for r in passed],
     [('Exact p99',[r['exact_p99_ns']/1e6 for r in passed]),
      ('Maximum',[r['metrics']['scheduled_completion']['max']/1e6 for r in passed]),
      ('p99 limit',[25]*len(passed)),('Max limit',[100]*len(passed))])
pulse = next(r for r in live if r['stage']=='stress' and r['model']=='pulse5')
trace = pulse['timeline']
draw('burst','Fivefold arrival pulses','Queued positions vs elapsed seconds · sampled depths',
     [t[0]/1000 for t in trace],[('Input',[t[1] for t in trace]),('Recorder',[t[2] for t in trace])])
print(len(runs),'rows,',len(live),'positional tapes,',sum(bool(r.get('replay_s')) for r in runs),'verified pairs')
