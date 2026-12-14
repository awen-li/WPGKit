# Increment A validation evidence

Baseline: WPGKit `11c83464ee1646e89b32cf6d705ad6138aefc01c`.
Design approval checkpoint in GuardRT: `e88e4ef`.

The manifest records the final source bytes. All experiments use benign,
runtime-independent C/C++ controls. No GuardRT model, checker or interpreter
participates in these tests. Results are local validation, not independent sign-off.

## Results

- Release: 45/45 upstream checks.
- Debug and ASan/UBSan: 7/7 focused checks each, including installed static/shared clients.
- Original/default-off comparisons: 18/18.
- Targeted faults: 4/4 detected; restored source passes.
- Final performance: 216/216 completed runs, 180 measured and 36 warm-ups;
  108/108 enabled/disabled graph/statistic/query-ID comparisons agree.

See [focused review and cost conclusions](review.md), [all workload medians](performance-table.md),
[raw runs](runs.jsonl), [median/min/max summary](summary.json), and
[validation receipt](validation.json). Owner acceptance remains pending.

## Reproduction

The pinned LLVM container is
`sha256:91a8b5764cc5a47d0fbc1f98a3792c5129e28ad19f6965cb2c851945df84f60b`.
Mount the repository at `/work` and work in `/work/WPGKit`. Use Ninja, clang/clang++
18 and LLVM 18.1.3. Build outputs and temporary files belong in `.work-tmp/`.

```sh
cmake -G Ninja -S . -B .work-tmp/projection-release-ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-18 \
  -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
cmake --build .work-tmp/projection-release-ninja -j 4
CMAKE_GENERATOR=Ninja ctest --test-dir .work-tmp/projection-release-ninja --output-on-failure -j 4
python3 tests/PointerProjectionBenchmark.py \
  .work-tmp/projection-release-ninja/tests/wpgkit_pointer_projection_benchmark \
  .work-tmp/projection-performance
python3 tests/SummarizePointerProjection.py .work-tmp/projection-performance
```

`configurations.sh` records the focused Debug and ASan/UBSan commands. Sanitizers
instrument WPGKit and its test/client code; system LLVM/Clang remain uninstrumented.
Leak detection is disabled; this is not a leak-validation claim.

`PointerProjectionLegacy.cpp` and `ProjectionFingerprint.h` are compiled against
both the original and new libraries. The archived baseline receives only that test
driver. `baseline-comparison.json` contains original/default-off fingerprints and
PTA counts for the same 18 workload inputs. Fingerprints include original nodes,
DFG edges/gaps, every legacy node's read/write memory-target answers, CFG structure
and call targets/coverage. They are not a proof for all possible programs.

`PointerProjectionMutations.py` makes four temporary faults in an idle build tree,
checks that the controls reject them, restores the exact source, and verifies the
restored test passes. Do not run it concurrently with other builds or measurements.

## Measurement interpretation

The final series has six workload families at three sizes, one warm-up pair and
five alternating enabled/disabled measured pairs per workload. Query selection is
based on original node kind, not result status: the IDs are identical on/off and
cover mapped values without accesses as well as unavailable queries. Full public
lookup and full target enumeration are timed separately. Raw runs and per-workload
median/min/max values are retained. All measured processes are fresh.

PTA time is the existing `cg_pta` scope, including snapshot bookkeeping; extraction
includes association capture. DFG finalization and nested projection materialization
are reported separately; subtracting the nested scope gives the remainder of DFG
construction, not a separate solver. Times include profiler instrumentation.
Peak RSS is Linux `getrusage(RUSAGE_SELF)` high-water RSS, read after analysis.
The host is shared and runs are not CPU-pinned. Millisecond total-time dispersion
and small RSS differences should not be interpreted as reliable speedups/savings.

Projection bytes are actual vector capacities plus the record object. Allocator
metadata and the shared owner control block are excluded. Added-node logical bytes
and total graph-node vector capacity are reported separately; shared vector slack
means logical added-node bytes are not an additional allocation estimate. Finalized
consuming sessions were measured; session-retaining client memory is not measured.

Dense fan-out is deliberately retained in the denominator. The measurements do not
establish broad application scalability, and no overhead threshold was selected
post hoc. Owner acceptance of the measured trade-off remains pending.

## Harness qualifications

Two preliminary measurement sets are retained as superseded: argument-only query
sampling missed mapped no-access values; a subsequent status-based sampler did not
select identical on/off IDs. The final sampler corrects both. A partition workload
was added to exercise appended storage-node costs, which the initial families did
not exercise. Preliminary timings are not used for final conclusions.

During source review, return association capture was changed to read the already
computed cache after the original PTA call expression, preserving its evaluation
order. A final invalid-zero-ID guard applies even when no DFG exists. These fixes
are covered by final builds. The implementation does not add PTA work.
