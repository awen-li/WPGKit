import pathlib,json,subprocess
base=pathlib.Path('.work-tmp');results=[]
for path in sorted((base/'projection-performance-final').glob('*.cpp')):
 row={'input':path.name}
 for name,binary in [('baseline',base/'projection-baseline-build/tests/wpgkit_pointer_projection_legacy'),('current',base/'projection-release-ninja/tests/wpgkit_pointer_projection_legacy')]:
  r=subprocess.run([str(binary),str(path)],capture_output=True,text=True)
  row[name]={'exit_code':r.returncode,'stdout':r.stdout,'stderr':r.stderr}
 row['equal']=row['baseline']['exit_code']==0 and row['baseline']['stdout']==row['current']['stdout'] and row['current']['exit_code']==0
 results.append(row)
(base/'projection-baseline-comparison.json').write_text(json.dumps(results,indent=2))
print(sum(x['equal'] for x in results),'/',len(results),'exact legacy comparisons')
assert all(x['equal'] for x in results)
