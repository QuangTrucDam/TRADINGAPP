"""Regenerate report figures and per-run tables from the full run matrix."""
import csv
import json
from functools import partial
import sys
from pathlib import Path
from statistics import median
from plots import plot as draw

root = Path(sys.argv[1])
rows = [json.loads(line) for line in (root/'runs.jsonl').read_text().splitlines()]
live = [r for r in rows if 'metrics' in r]
micro = [r for r in rows if 'components' in r]
for r in live:
    m = r['metrics']
    assert r['settled'] and r['attempted'] == r['rejected']+r['admitted']
    assert r['scheduled'] == r['attempted']+r['unattempted']
    assert r['admitted'] == r['processed']+r['discarded']+r['interrupted']
    assert r['recorded'] == r['written'] == r['flushed']
    if not r['failure']:
        assert r['processed'] == r['scheduled'] == r['dispatches']
        assert r['fills']==2 and r['cash_units']==100492000 and not r['invalid']
        if r['mode'] in ['K','H']:
            assert r['dispatches']==r['recorded'] and r['ledger_s']>0 and r['replay_s']>0
            assert r['trades']+r['quotes']==r['raw']
        if not r['control']:
            assert m['scheduled_completion']['n']==r['scheduled']-r['warm_ms']*r['rate']//1000
    else:
        assert r['integrity']!=0 and r['failure'] in ['Input queue overflow','Recording queue full']
        assert r['produced']==r['recorded']+r['recorder_failures']
    r['run']=f"{r['group']}-{r['rep']}-{r['mode']}-{r['rate']}-{r['model']}"
    if r['control']:
        r['run']+='-control'
    elif r['limit']!=67108864:
        r['run']+='-rotate'
assert len({r['run'] for r in live})==len(live)
with (root/'summary.csv').open('w',newline='') as f:
    fields=['run','failure','scheduled','attempted','unattempted','admitted','processed','interrupted',
            'discarded','rejected','raw','trades','quotes','dispatches','produced','recorded','flushed',
            'input_high','recorder_high','attempt_eps','completed_eps','including_drain_eps','wall_s',
            'terminal_drain_ms','cpu_s','peak_kib','bytes','segments','scan_s','replay_s','ledger_s']
    keys=['n','mean','p50','p90','p95','p99','p999','max','sd']
    w=csv.writer(f)
    w.writerow(fields+['scheduled_'+k+('_ns' if k!='n' else '') for k in keys])
    for r in live:
        w.writerow([r.get(k,'') for k in fields]+[r['metrics'].get('scheduled_completion',{}).get(k,'') for k in keys])

plot=partial(draw,root)

sweep=sorted([r for r in live if r['group'] in ('sweep','boundary')],key=lambda r:r['rate'])
plot('rate','Offered load and completed work','Envelopes/s including drain · x labels in thousands/s · last three runs failed',
     [str(r['rate']/1000) for r in sweep],
     [('Scheduled',[r['rate'] for r in sweep]),('Completed',[r['including_drain_eps'] for r in sweep])],True)
good=[r for r in sweep if not r['failure']]
plot('latency','Latency rises before the input queue fills','Scheduled to completion in ms · logarithmic · x labels in thousands of envelopes/s',
     [str(r['rate']/1000) for r in good],
     [(k,[r['metrics']['scheduled_completion'][k]/1e6 for r in good]) for k in ['p50','p95','p99']],True)
def trace(name,r,title,unit,lines):
    plot(name,title,unit,[t[0]/1000 for t in r['timeline']],
         [(label,[t[index]/scale for t in r['timeline']]) for label,index,scale in lines])
slow=next(r for r in live if r['mode']=='slow')
trace('queues',slow,'Injected writer delay and fail-stop drain','Queued positions vs elapsed seconds · sampled about every 100 ms',
      [('Input',1,1),('Recorder steps',2,1)])
long=[r for r in live if r['group']=='long1000']
trace('memory',long[0],'Resident memory during the 1,000/s run','MiB vs elapsed seconds · repetition 1 after warm-up',[('Resident MiB',3,1024)])
labels=['0','10','100','1000','10000']
plot('history','History retained and time per operation','Mean microseconds · log scale · median of run means · x labels count records',
     labels,[(label,[median(r[k][n][metric]['mean'] for r in micro)/1000 for n in labels])
             for label,k,metric in [('Timer + view','filled','timer_snapshot'),('Snapshot','filled','snapshot'),('Fill','account','apply_fill')]],True)
for name,group,modes,title,metric,stat,scale,unit in [
    ('record','matrix','JH','Recording cost at 1,500/s','service','mean',1000,'Mean envelope service in µs'),
    ('telemetry','telemetry','JI','Distribution work at 25,000/s','scheduled_completion','p99',1e6,'Scheduled p99 in ms')]:
    plot(name,title,unit+' by repetition',['Run 1','Run 2','Run 3'],
         [(label,[r['metrics'][metric][stat]/scale for r in live if r['group']==group and r['mode']==mode])
          for label,mode in zip(['Off','On'],modes)])
plot('cpu','Thread CPU cost at 1,000/s','CPU seconds over warm-up, measurement and drain by repetition',['Run 1','Run 2','Run 3'],
     [(k,[r[k]['cpu_ns']/1e9 for r in long]) for k in ['processor','writer','producer']])
print(len(live),'live runs,',len(micro),'micro suites,',sum(bool(r.get('replay_s')) for r in live),'replay + ledger pairs')
