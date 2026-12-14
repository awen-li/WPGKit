#!/usr/bin/env python3
"""Predetermined benign workload series; paired runs include failed outcomes."""
import argparse, json, pathlib, platform, subprocess, time

def source(family, n):
    # Native algorithms and generated expectations contain no runtime/security cases.
    globals_ = ','.join('g'+str(i) for i in range(n))
    start = 'int '+globals_+'; static void use(int *p) {' + ('*p=1;' if family == 'partitions' else '') + '}\n'
    body = 'int *entry(int *unknown, bool choose) {\n'
    if family in ['dense','partitions']:
        body += 'int *p=&g0;\n'
        for i in range(1,n): body += f'if(choose) p=&g{i};\n'
        for i in range(n): body += f'int *p{i}=p; use(p{i});\n'
    elif family == 'chain':
        body += 'int *p0=&g0; use(p0);\n'
        for i in range(1,n): body += f'int *p{i}=p{i-1}; use(p{i});\n'
    else:
        for i in range(n):
            if family == 'locals': body += f'int local{i}; int *p{i}=&local{i};\n'
            elif family == 'unknown': body += f'int *p{i}=choose? &g{i}:unknown;\n'
            else: body += f'int *p{i}=&g{i};\n'
            if family != 'noaccess': body += f'use(p{i});\n'
    return start+body+f'return p{n-1}; }}\n'

def main():
    p=argparse.ArgumentParser();p.add_argument('binary');p.add_argument('output');a=p.parse_args()
    out=pathlib.Path(a.output);out.mkdir(parents=True,exist_ok=True)
    series={f:[64,256,1024] for f in ['chain','locals','noaccess','unknown']}
    series['dense']=[16,64,256]
    series['partitions']=[16,64,256]
    protocol={'series':series,'paired_repetitions':5,'warmup_pairs':1,
              'order':'alternating off/on and on/off', 'platform':platform.platform(),
              'cpu':pathlib.Path('/proc/cpuinfo').read_text(),
              'rss':'getrusage RUSAGE_SELF high-water mark, Linux KiB; fresh process per run',
              'allocator':'container default glibc; no custom allocator',
              'query':'500 repeats, up to 8 original graph nodes per Argument/Definition/Parameter/Return/Memory kind; identical IDs enabled and disabled; full public query',
              'revision_note':'Replaces preliminary argument-only sampling, which missed mapped no-access queries. Sampling by legacy node kind also ensures identical on/off query IDs. Adds partition fan-out to measure appended storage-node costs; preliminary runs retained separately.',
              'fields':False,'compiler_args':['-std=c++20'],'root':'entry'}
    (out/'protocol.json').write_text(json.dumps(protocol,indent=2))
    with (out/'runs.jsonl').open('w') as log:
        for family,sizes in series.items():
            for n in sizes:
                path=out/f'{family}-{n}.cpp';path.write_text(source(family,n))
                for repeat in range(-1,5):
                    for mode in (['off','on'] if repeat%2==0 else ['on','off']):
                        begin=time.monotonic()
                        r=subprocess.run([a.binary,mode,str(path)],capture_output=True,text=True)
                        row={'family':family,'n':n,'repeat':repeat,'mode':mode,'exit_code':r.returncode,
                             'wall_seconds':time.monotonic()-begin,'stderr':r.stderr}
                        if r.returncode==0: row['result']=json.loads(r.stdout)
                        else: row['stdout']=r.stdout
                        log.write(json.dumps(row)+'\n');log.flush()
                print(f'{family} {n} complete',flush=True)
if __name__=='__main__': main()
