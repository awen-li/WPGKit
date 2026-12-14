#!/usr/bin/env python3
import collections,json,pathlib,statistics,sys
root=pathlib.Path(sys.argv[1]);rows=[json.loads(x) for x in (root/'runs.jsonl').read_text().splitlines()]
pairs=collections.defaultdict(dict);groups=collections.defaultdict(list)
for r in rows:
    assert r['exit_code']==0,r
    pairs[(r['family'],r['n'],r['repeat'])][r['mode']]=r['result']
    if r['repeat']>=0:groups[(r['family'],r['n'],r['mode'])].append(r['result'])
for key,p in pairs.items():
    a,b=p['off'],p['on']
    for k in ['graph_fingerprint','constraints','processed_constraints','pta_nodes','pta_targets']:
        assert a[k]==b[k],(key,k)
    assert a['query']['ids']==b['query']['ids'],key
    assert a['projection_capacity_bytes']==0 and all(a[k]==0 for k in ['V','P','T','O'])
def distribution(v):return {'median':statistics.median(v),'min':min(v),'max':max(v)}
summary=[]
for family,n,mode in sorted(groups):
    data=groups[family,n,mode]
    row={'family':family,'n':n,'mode':mode,'repetitions':len(data)}
    for key in ['elapsed_ns','peak_rss_kib','projection_capacity_bytes','added_node_bytes','graph_node_capacity_bytes','V','P','T','O']:
        row[key]=distribution([x[key] for x in data])
    for phase in ['fact_extraction','cg_pta','dfg','pointer_projection']:
        row[phase+'_ns']=distribution([x['phases_ns'].get(phase,0) for x in data])
    row['dfg_without_projection_ns']=distribution([x['phases_ns']['dfg']-x['phases_ns'].get('pointer_projection',0) for x in data])
    for measure in ['lookup_ns','enumeration_ns']:
        row['per_query_'+measure]=distribution([x['query'][measure]/x['query']['queries_per_measurement'] for x in data])
    summary.append(row)
result={'runs':len(rows),'measured_runs':sum(x['repeat']>=0 for x in rows),
        'warmup_runs':sum(x['repeat']<0 for x in rows),'paired_equivalence_checks':len(pairs),
        'failures':0,'summary':summary}
(root/'summary.json').write_text(json.dumps(result,indent=2))
print('| Family / size | Analysis ms off → on | Projection ms | Retained projection KiB | Peak RSS MiB off → on | Public lookup ns on |')
print('|---|---:|---:|---:|---:|---:|')
for b in summary:
    if b['mode']!='on':continue
    a=next(x for x in summary if (x['family'],x['n'],x['mode'])==(b['family'],b['n'],'off'))
    m=lambda x,k:x[k]['median']
    print(f"| {b['family']} / {b['n']} | {m(a,'elapsed_ns')/1e6:.2f} → {m(b,'elapsed_ns')/1e6:.2f} | {m(b,'pointer_projection_ns')/1e6:.3f} | {m(b,'projection_capacity_bytes')/1024:.1f} | {m(a,'peak_rss_kib')/1024:.2f} → {m(b,'peak_rss_kib')/1024:.2f} | {m(b,'per_query_lookup_ns'):.1f} |")
