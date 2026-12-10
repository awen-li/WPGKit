# Selective construction validation

Implementation branch: `selective-construction`; reference revision:
`790460843fc2dbe0be856c14fc1c194d6e9a243e`. This is the W0–W6 upstream extension,
not GuardRT runtime acceptance. Final numeric evidence is recorded in
`selective-validation.json`. This report accompanies the reviewed implementation commit. GuardRT dependency
upgrade remains a separate integration step.

## Implementation and boundary

`SourceInventory` owns compilation commands, definition names/linkage/source
locations and source/header fingerprints. It supports supplied metadata and a
separately measured scan. `ProgramConstruction` seeds roots/sources/symbols,
imports each selected TU once, resolves missing symbols from provisional results,
and finalizes one fixed-root session. `ProgramSnapshot` owns a const graph,
construction identity and coverage. Whole-input mode uses the existing one-shot
lifecycle without an unnecessary provisional DFG.

All existing graph/solver/external-model algorithms remain unchanged. The only
existing production source edit is exposing `ProgramInputs.cpp`'s parser/path/
release helpers through a private support header/namespace; their implementations
are unchanged. CMake adds the new translation units and a configurable temporary
path. Installed-client tests now propagate sanitizer compiler flags. No GuardRT
production code or dependency revision changes in this task.

## Acceptance controls

The existing CTest infrastructure now has 40 tests (29 inherited + 11 construction
cases). Controls are in `ProgramConstructionTest.cpp`; installed clients exercise
the new API through static, shared and interface targets.

| Test | Independent expectation |
| --- | --- |
| chain | Exactly three staged imports; entry→helper→leaf; no irrelevant TU; no solver replay; old snapshot unchanged |
| callback | Unloaded global initializer and known indirect target recovered; absence remains unknown; supplied index remains qualified |
| boundaries | Invalid irrelevant TU skipped; whole loading rejects it; missing/unsupported requests and stale database rejected; no-progress terminates |
| conflicts | All conflicting symbol candidates loaded; ambiguity retained |
| overloads | Exact C++ linkage selects the required overload; explicit symbol request can widen scope |
| inventory | C++ ABI aliases, internal linkage, concrete templates, source evidence, missing inputs, in-flight edits, stale headers |
| modeled_body | Available body overrides a replaceable external summary before finalization; empty catalog preserves supplied-body facts; snapshot outlives inventory |
| symbol_requests | Whole-mode explicit requests retain the unverified-index gap; scanned symbols and index-free whole requests remain supported |
| scaling 0/8/32 | Two parsed/extracted relevant TUs regardless of irrelevant count; whole mode extracts all configured TUs |

There are 13 controlled normalized graph comparisons per suite invocation. They
cover reachable CFG topology, call targets and effects, inter-CFG connections and
summaries, DFG nodes/edges/gaps and memory slots, unresolved bodies/symbols and
engine limitations. Scope-specific differences are checked separately rather than
erased from coverage. Relevant input ordering is fixed in these fixtures so PTA
object-slot identity is directly comparable; this is not a general graph-isomorphism
normalizer or a whole-program soundness proof. Benchmark repetitions add comparisons
at larger input counts. Existing incremental/session tests continue to cover the
underlying session's fixed-root and finalization contracts.

## Review findings and corrections

In-session implementation and oracle review was performed by the same agent, as
requested; this is not independent reviewer sign-off.

- Variable-template patterns could be indexed before instantiation. A failing
  control reproduced this; primary/partial/dependent patterns are now excluded.
  Concrete specializations remain represented. Repeated Clang visits to the same
  declaration are deduplicated locally without retaining AST pointers in inventory.
- Whole mode without explicit symbol requests does not rely on supplied symbol
  metadata, so it does not acquire a spurious unverified-index gap. Pre-commit
  review found that explicit symbol requests are different: an imported record
  could claim a nonexistent definition while coverage reported success. The new
  `symbol_requests` test reproduced this failure. Both construction modes now
  retain the qualification when explicit requests rely on unverified metadata;
  the `trust_whole_symbol_index` mutation guards the fix.
- Mutation workspace reuse initially retained a cached last-mutant object after
  source timestamps were restored. The clean-baseline oracle caught this. The
  runner now forces recompilation of mutation targets, clears stale results and
  records source hashes and baseline status before running faults.
- Native installed-client configuration required Ninja in this container; the
  validation environment supplies it. Sanitizer flags are forwarded to clients.

The mutation runner copies the worktree into an isolated workspace. Twelve
non-equivalent faults target eager loading, missing transitive/global expansion,
first-candidate selection, omitted unknown/scope/index coverage, stale inventory,
reused snapshot identity, and uninstantiated template definitions. Compile errors
and timeouts are not counted as semantic detections.

## Sanitizer qualification

The default Debug ASan configuration reproduces a use-after-poison report in the
inherited `function_object_model` test on both the unchanged reference and this
branch. It originates at the boundary between instrumented LLVM inline AST-arena
allocation and the uninstrumented system `libclang-cpp` allocator. Inline symbol
visibility isolation alone did not resolve it. A Clang-only reproducer below also
fails without any WPGKit linkage and passes with the compatibility setting.

The full regression uses `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:allow_user_poisoning=0`
and `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`. Standard heap/stack/global
checks and leak detection remain enabled; LLVM's manual arena-poison annotations
are not checked in this configuration. All new construction tests are additionally
run with default user poisoning enabled. This is a documented limitation, not an
unqualified clean default-sanitizer claim. Full arena-poison validation would require
a consistently instrumented LLVM/Clang toolchain, outside this extension.

```cpp
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
int main() {
  auto ast = clang::tooling::buildASTFromCode("void entry() {}", "repro.cpp");
  auto &context = ast->getASTContext();
  for (unsigned i = 0; i < 10000; ++i) (void)context.Allocate(24);
  auto type = context.getComplexType(context.UnsignedIntTy);
  return type->isAnyComplexType() ? 0 : 1;
}
```

Compile with Clang 18, `-g -O0 -fsanitize=address,undefined -std=c++20`, LLVM/Clang
headers, `libclang-cpp.so.18.1` and `-lLLVM-18`. No suppression list, leak suppression
or graph-algorithm change is used.

## Coverage and performance interpretation

Static review with Clang Analyzer, use-after-move and the 100-line function limit
reported no user-code findings; system-header diagnostics remain outside that
claim. Both repository diffs pass whitespace checks.

Final results: Debug **40/40**, Release **40/40**, compatible ASan/UBSan **40/40**,
strict sanitizer construction tests **11/11**, fault detections **12/12**.
Construction coordination has 100% measured line/branch coverage; the inventory
has 94.59% line and 89.74% branch coverage. All 21 target functions executed.
LLVM coverage emitted seven function-profile hash warnings from the combined
instrumented binary; the reported target-file functions all have execution data.

| Irrelevant TUs | Parsed TUs: selective / whole | Inventory scan ms | Selective ms | Whole ms |
| --- | --- | --- | --- | --- |
| 0 | 2 / 2 | 2.41 | 1.70 | 1.53 |
| 8 | 2 / 10 | 9.04 | 1.73 | 7.23 |
| 32 | 2 / 34 | 25.20 | 1.83 | 23.63 |
| 128 | 2 / 130 | 92.03 | 2.43 | 90.21 |

Times are seven-run medians. At 128 irrelevant TUs, selective construction avoids
128 of 130 parses/extractions; fresh inventory preprocessing remains an additional
cost. At zero irrelevant TUs, orchestration adds overhead. No graph algorithm was
changed to obtain these results.


`selective-validation.json` records final line/branch measurements. Critical
construction decisions are exercised, including no progress, malformed requests,
late imports, finalization errors and freshness rejection. Remaining scan branches
are reviewed: invalid AST spelling locations, aborted traversal, and I/O or
concurrent file changes between guarded reads. The stable-input contract prohibits
concurrent build edits; deterministic entry/exit stale-input and missing-file
controls exercise the same error propagation. These unexercised defensive races
are recorded, not counted as covered.

`ConstructionBenchmark.py` repeats the existing scaling test seven times at 0, 8,
32 and 128 irrelevant TUs, retaining two relevant functions. It records inventory,
parsing, release, extraction, CG/PTA, DFG, validation and total construction separately.
Every execution asserts exact parse and captured-CFG counts and graph equivalence.
RSS is sampled process memory, including the retained inventory and earlier phases;
the tiny fixture does not establish meaningful memory savings. Selective analysis
runs before whole analysis in each process. These are warm-inventory microbenchmarks,
not measurements of V8 or cold end-to-end wins.

A fresh scanned inventory still parses every configured TU. Reuse amortizes that
cost; supplied indexes can avoid the scan but remain explicitly unverified. Hash
validation/index coordination grows with input size, while selected parsing remains
constant. With no irrelevant units, session orchestration may be slower than whole
mode. None of these results resolves GuardRT abstract-state/context growth.

## Reproduction

Use the repository's existing CMake/CTest, Clang/LLVM 18.1.3 and Ninja. Configure
`-D_wpgkit_tmp=ABSOLUTE_TEMP_PATH` and set `TMPDIR`, `TMP`, `TEMP` accordingly.
Normal builds produce static/shared/CLI together. Run all tests in Debug, Release,
and ASan/UBSan, including `wpgkit.installed_clients`. Coverage uses
`-fprofile-instr-generate -fcoverage-mapping` and the construction CTest group.
Run `ConstructionMutations.py SOURCE WORK LLVM_CMAKE_DIR CLANG CLANGXX` and
`ConstructionBenchmark.py TESTER CLANG WORK 7` with separate project-local workspaces.

Next is explicit GuardRT integration (M8-S1), followed by purpose-directed scope and
runtime expansion. WPGKit does not discover runtime interference or prove security
properties. F2, V8 acceptance and the separate state-budget investigation remain open.

## GuardRT integration follow-up

The optional configured-source inventory filter is a small generic API extension
above 7caeb00. It preserves explicit source subsets inside larger compilation
databases. Final Debug, Release and compatible ASan/UBSan pass 41/41; all 12
construction tests pass strict sanitizers. Controlled graph comparisons rise to
14; all 14 injected faults are detected. The missing-selection mutant initially
survived because the all-missing control also triggered the empty-inventory guard.
The strengthened mixed valid/missing source oracle now detects it. No production
fix beyond the originally implemented rejection was required. Existing sanitizer
qualifications and graph-algorithm boundaries remain unchanged. Raw evidence is
in GuardRT/.work-tem/m8-s1/upstream-final-* and upstream-mutations. Same-agent
review checked selection before parsing, duplicate/missing command rejection,
inventory identity/invalidation and immutable snapshot ownership.
