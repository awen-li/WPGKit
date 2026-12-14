#!/usr/bin/env python3
"""Run only on an idle build tree. Always restore production bytes."""
import hashlib,json,pathlib,subprocess,sys
root=pathlib.Path(__file__).resolve().parents[1]
source=root/'src/wpg/PointerProjection.cpp'
build=pathlib.Path(sys.argv[1]).resolve()
output=pathlib.Path(sys.argv[2]).resolve();output.mkdir(parents=True,exist_ok=True)
original=source.read_text()
mutations={
 'omit-result-scope':('if (!closedWithinInputs())','if (false)'),
 'omit-unknown':('pta.isUnknown(value.pointer) ? bits(PointerReason::Unknown) : 0','0'),
 'function-as-storage':('std::binary_search(functions.begin(), functions.end(), object)','false'),
 'invent-uniqueness':('object, pta.uniqueStorage(object)','object, true')}
results=[]
def run(name):
 b=subprocess.run(['cmake','--build',str(build),'--target','wpgkit_pointer_projection_test','-j','2'],capture_output=True,text=True)
 (output/(name+'-build.log')).write_text(b.stdout+b.stderr)
 if b.returncode: return {'name':name,'build':b.returncode,'detected':False}
 t=subprocess.run([str(build/'tests/wpgkit_pointer_projection_test')],capture_output=True,text=True)
 (output/(name+'-test.log')).write_text(t.stdout+t.stderr)
 return {'name':name,'build':b.returncode,'exit_code':t.returncode,'detected':t.returncode!=0}
try:
 for name,(old,new) in mutations.items():
  assert original.count(old)==1,(name,original.count(old))
  source.write_text(original.replace(old,new,1))
  row=run(name);results.append(row);print(row,flush=True)
finally:
 source.write_text(original)
 restored=run('restored')
 receipt={'source_sha256':hashlib.sha256(source.read_bytes()).hexdigest(),
          'mutations':results,'restored':restored}
 (output/'results.json').write_text(json.dumps(receipt,indent=2))
assert len(results)==4 and all(r['detected'] for r in results)
assert restored['build']==0 and restored['exit_code']==0
