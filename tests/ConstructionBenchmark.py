#!/usr/bin/env python3
"""Repeat the existing scaling fixture. No separate analysis implementation.
Usage: python3 ConstructionBenchmark.py TESTER CLANG WORK [REPETITIONS]
Records inventory cost and warm-inventory selective/whole costs separately.
RSS is sampled process RSS; it includes retained inventory and earlier phases.
"""
import csv
import json
from pathlib import Path
import statistics
import subprocess
import sys

tester, clang, work, *optional = sys.argv[1:]
work = Path(work).resolve()
work.mkdir(parents=True, exist_ok=True)
repetitions = int(optional[0]) if optional else 7
aggregates = []
for count in [0, 8, 32, 128]:
    samples = {}
    for repeat in range(repetitions):
        path = work / f'{count}-{repeat}'
        result = subprocess.run([tester, str(path), clang, 'scaling', str(count)],
                                capture_output=True, text=True, check=True)
        (work / f'{count}-{repeat}.csv').write_text(result.stdout)
        for row in csv.reader(result.stdout.splitlines()):
            mode, irrelevant, loaded, component, invocations, nanos, rss = row
            samples.setdefault((mode, component), []).append(
                {'ms': int(nanos)/1e6, 'rss_mib': int(rss)/(1024*1024),
                 'invocations': int(invocations), 'loaded': int(loaded)})
    for (mode, component), values in samples.items():
        aggregates.append({'irrelevant_units': count, 'mode': mode,
                           'component': component, 'repetitions': repetitions,
                           'median_ms': statistics.median(v['ms'] for v in values),
                           'min_ms': min(v['ms'] for v in values),
                           'max_ms': max(v['ms'] for v in values),
                           'median_process_rss_mib': statistics.median(v['rss_mib'] for v in values),
                           'invocations': sorted(set(v['invocations'] for v in values)),
                           'loaded_units': sorted(set(v['loaded'] for v in values))})
(work / 'summary.json').write_text(json.dumps(aggregates, indent=2)+'\n')
