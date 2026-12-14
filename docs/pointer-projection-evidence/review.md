# Focused implementation review

Reviewed the final source against the accepted ownership/identity/completeness
contract. This is same-agent source review, not independent implementation sign-off.
No blocking correctness issue was found within the validated scope.

| Obligation | Implementation and evidence |
|---|---|
| No extra PTA work | Andersen implementation unchanged; capture reads existing expression/definition/parameter/call records. All 108 paired workloads preserve constraints, processed constraints, PTA nodes and target counts. |
| Extraction lifetime | Reachable associations copied before consuming facts are cleared. Finalized result owns only numeric projection arrays/Memory nodes. AST/session destruction tests pass under ASan/UBSan. |
| Exact identity | Builder exports exact-object reuse mapping while partition metadata exists. It never identifies objects by slot equality. Exact reuse, merged partitions, newly appended identities and shared records are tested. |
| Final evidence status | Public result query reads current result limitations; real selective ProgramConstruction test distinguishes its late open boundary from whole-input construction. No public DFG candidate-status bypass. |
| Uncertainty | Known-plus-unknown candidates survive; external/mixed targets remain partial; function values and conflicts unavailable. Four faults violating these rules are rejected. |
| Finalized-only | Provisional projection allocation is absent; final repeat snapshots share immutable storage; no cross-round cache. |
| Optionality | All 108 disabled runs report zero V/P/T/O and projection allocation. Constant empty members remain; no zero-layout-cost claim. |
| Compatibility | 18 original/default-off workload fingerprints/counts match. All enabled/disabled original graph/query fingerprints match with only appended nodes excluded. Static/shared/Analysis installed clients pass in three configurations. |
| Performance | Full public query, retained capacities, node capacities, extraction, cg_pta, DFG/projection and peak RSS measured. Raw runs include warm-ups separately. |

Source review found and corrected two details before final validation: preserve the
original PTA call-expression evaluation order when capturing return values; reject
invalid zero IDs even without a retained graph. Measurements use the final source.

The performance suite has 216 completed runs: 180 measured runs and 36 warm-ups,
18 workloads and 108 enabled/disabled pairs. It is a bounded microbenchmark, not a
large-runtime scalability result. Dense fan-out stores 99,199 memberships at its
largest size; retention and finalization grow accordingly. Complete per-workload
median/min/max values are in summary.json.

Selected medians:

| Workload | Analysis off/on | Projection materialization | Retained projection | Peak RSS off/on |
|---|---:|---:|---:|---:|
| Chain 1024 | 13.96 / 14.48 ms | 0.337 ms | 256.1 KiB | 78.25 / 77.75 MiB |
| Unknown alternatives 1024 | 23.69 / 24.51 ms | 0.702 ms | 320.1 KiB | 81.41 / 80.86 MiB |
| Dense 256 | 7.03 / 9.40 ms | 1.776 ms | 1120.1 KiB | 76.00 / 76.75 MiB |
| Merged partitions 256 | 7.08 / 8.91 ms | 1.774 ms | 1120.1 KiB | 76.00 / 76.75 MiB |

The last case adds 256 isolated Memory nodes (10 KiB logical node size); existing
node-vector reserve accommodates them in these controls, so no additional node-vector
capacity allocation was observed. This must not be generalized to other programs.
Dense median end-to-end overhead is approximately 34%; partition fan-out approximately
26%. Smaller negative timing/RSS differences fall within observed noise and are not
improvements. No post-hoc performance pass threshold is applied.

Public lookup medians range from 8.9 to 241.5 ns over the selected mixed queries,
including result qualification. Call-rich cases reflect the existing input-closure
scan. Full enumeration is separately reported, and the query IDs match on/off.
Projection owned capacity ranges from 10.1 to 1120.1 KiB across these controls.
Allocator/control-block overhead is excluded from this capacity metric; end-to-end
peak RSS includes the process and analysis/solver coexistence.

Production C++/headers grow by 317 net lines (330 added, 13 removed). Tests, benchmark
drivers, documentation and generated evidence are excluded. GuardRT source, adapter,
K model and interpreter changes: zero. The GuardRT dependency pin is not advanced.

Recommendation: submit Increment A for acceptance with this measured cost trade-off.
Increment B remains unimplemented and requires separate approval. Native runtime
precision, receiver validity, successful updates and independent sign-off remain open.
