#!/usr/bin/env python3
"""Run semantic faults in an isolated copy, preserving the reviewed worktree.
Usage: python3 tests/ConstructionMutations.py SOURCE WORK LLVM_DIR CLANG CLANGXX
All output goes below WORK; use a project-local temporary directory.
"""
import json
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

source, work, llvm, clang, clangxx = sys.argv[1:]
source, work = Path(source).resolve(), Path(work).resolve()
work.mkdir(parents=True, exist_ok=True)
staged = work / 'source'
marker = work / 'mutation-workspace.json'
if staged.exists() and (not marker.exists() or json.loads(marker.read_text()) != str(source)):
    raise SystemExit('work directory is not an existing campaign for this source')
shutil.copytree(source, staged, dirs_exist_ok=True,
                ignore=shutil.ignore_patterns('.git', '.work-tmp', '.work-tem'))
marker.write_text(json.dumps(str(source)))
# copytree preserves source times; force replacement of any cached last-mutant
# object even when restoring an older timestamp from the reviewed worktree.
for relative in ['src/wpg/ProgramConstruction.cpp', 'src/wpg/SourceInventory.cpp']:
    (staged / relative).touch()
(work / 'results.json').write_text('[]\n')
manifest = {'baseline_passed': False, 'inputs': {
    relative: hashlib.sha256((source/relative).read_bytes()).hexdigest()
    for relative in ['src/wpg/ProgramConstruction.cpp', 'src/wpg/SourceInventory.cpp',
                     'include/ProgramConstruction.h', 'tests/ProgramConstructionTest.cpp']}}
(work / 'run.json').write_text(json.dumps(manifest, indent=2)+'\n')
build = work / 'build'
tmp = work / 'tmp'
tmp.mkdir(exist_ok=True)
env = {**os.environ, 'TMPDIR': str(tmp), 'TMP': str(tmp), 'TEMP': str(tmp)}

def run(args, log, timeout=600):
    with (work / log).open('w') as output:
        return subprocess.run(args, stdout=output, stderr=subprocess.STDOUT,
                              env=env, timeout=timeout).returncode

configure = ['cmake', '-S', str(staged), '-B', str(build), '-G', 'Ninja',
             '-DCMAKE_BUILD_TYPE=Debug', '-DCMAKE_CXX_COMPILER='+clangxx,
             '-DCMAKE_C_COMPILER='+clang, '-DLLVM_DIR='+llvm,
             '-D_wpgkit_tmp='+str(tmp)]
if run(configure, 'configure.log'):
    raise SystemExit('configuration failed')
compile_cmd = ['cmake', '--build', str(build), '--target', 'wpgkit_construction_test', '-j', '3']
if run(compile_cmd, 'baseline-build.log'):
    raise SystemExit('baseline build failed')
tester = build / 'tests/wpgkit_construction_test'
for case in ['chain', 'callback', 'boundaries', 'conflicts', 'overloads', 'inventory', 'modeled_body', 'symbol_requests', 'selection']:
    if run([str(tester), str(work / ('baseline-'+case)), clang, case], 'baseline-'+case+'.log'):
        raise SystemExit('baseline oracle failed')
manifest['baseline_passed'] = True
(work / 'run.json').write_text(json.dumps(manifest, indent=2)+'\n')
construction = 'src/wpg/ProgramConstruction.cpp'
inventory = 'src/wpg/SourceInventory.cpp'
faults = [
    ('ignore_source_selection', inventory, 'if (!requested.empty() && !requested.contains(command.Filename))', 'if (false)', 'selection'),
    ('ignore_missing_selected_source', inventory, 'if (!requested.empty() && sources != requested)', 'if (false)', 'selection'),

    ('index_uninstantiated_templates', inventory,
     '!decl->getDescribedVarTemplate() &&\n        !llvm::isa<clang::VarTemplatePartialSpecializationDecl>(decl) &&\n        !decl->getType()->isDependentType() &&', '', 'inventory'),
    ('eager_loading', construction, 'if (request_.mode == ConstructionMode::WholeProgram)\n      for', 'if (true)\n      for', 'chain'),
    ('no_transitive_import', construction, 'if (request_.expansion.contains(ConstructionDependency::Calls))', 'if (false)', 'chain'),
    ('first_candidate_only', construction, 'pending_.insert(source);\n    return true;', 'pending_.insert(*found->second.begin());\n    return true;', 'conflicts'),
    ('omit_global_units', construction, 'pending_.insert(globals_.begin(), globals_.end());', 'static_cast<void>(globals_);', 'callback'),
    ('erase_gaps', construction, 'graph.peakRssMiB = input::peakRssMiB();', 'coverage_.unresolved.clear();\n    graph.peakRssMiB = input::peakRssMiB();', 'boundaries'),
    ('omit_scope_boundary', construction, 'if (!coverage_.unloadedSources.empty())', 'if (false)', 'chain'),
    ('accept_stale_inventory', inventory, 'if (*actual != expected)', 'if (false)', 'chain'),
    ('ignore_unknown_indirect', construction, 'if (call.unresolved)', 'if (false)', 'callback'),
    ('reuse_snapshot_identity', construction, 'next.fetch_add(1)', '1', 'chain'),
    ('trust_partial_index', construction, 'if (!inventory_.scanned() &&\n        (request_.mode == ConstructionMode::Selective ||\n         !request_.symbols.empty()))', 'if (false)', 'boundaries'),
    ('trust_whole_symbol_index', construction, 'if (!inventory_.scanned() &&\n        (request_.mode == ConstructionMode::Selective ||\n         !request_.symbols.empty()))', 'if (!inventory_.scanned() && request_.mode == ConstructionMode::Selective)', 'symbol_requests'),
]
results = []
for name, relative, old, new, case in faults:
    path = staged / relative
    original = path.read_text()
    if original.count(old) != 1:
        raise SystemExit('non-unique mutation anchor: '+name)
    try:
        path.write_text(original.replace(old, new))
        if run(compile_cmd, name+'-build.log'):
            results.append({'fault': name, 'status': 'compile_error'})
        else:
            status = run([str(tester), str(work/name), clang, case], name+'.log', timeout=30)
            results.append({'fault': name, 'status': 'detected' if status else 'survived'})
    except subprocess.TimeoutExpired:
        results.append({'fault': name, 'status': 'timeout'})
    finally:
        path.write_text(original)
    (work / 'results.json').write_text(json.dumps(results, indent=2)+'\n')
    print(results[-1], flush=True)
if any(result['status'] != 'detected' for result in results):
    raise SystemExit(1)
