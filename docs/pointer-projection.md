# Optional pointer-value evidence (Increment A)

Increment A exposes existing PTA facts through the finalized result. It adds no
pointer-analysis algorithm. GuardRT adapter integration is a separate, unimplemented
increment. Local validation is not independent sign-off or owner acceptance of the
measured cost trade-off.

## Public contract

Set `AnalysisOptions::retainPointerTargets = true` before creating a session; the
option is disabled by default. After successful finalization, call
`CallGraphResult::pointerTargets(DataNodeId)` using a value ID from that result's
DFG. Keep the DFG owner alive while using the returned span. ASTs and the consumed
session can already be destroyed. Provisional results have no retained projection.

`PointerTargets` separates candidate IDs, `PointerEvidence` and reason flags:

- Unavailable: disabled retention, provisional result, missing graph/association,
  conflicting associations or unsupported value category.
- Partial: known candidates retained alongside unknown/external provenance,
  unsupported targets, unknown memory effects or an open final input boundary.
- Complete: all supported abstract targets retained within the documented input
  boundary and no such remainder. Empty and singleton sets do not establish
  nullness, reachability, concrete uniqueness, ownership, validity or update success.

Invalid zero/out-of-range IDs throw `std::out_of_range`. A foreign in-range ID
cannot be detected; callers must preserve snapshot ownership. Function-pointer
queries are outside the data-storage profile. Function alternatives in mixed
value sets remain an explicit unsupported remainder.

The DFG privately owns deduplicated target records, a sorted value index and a
flat target array. Records share sets for the same PTA value, not by presumed
semantic equivalence. Only the result-level query publishes evidence status:
`unknownMemoryEffects` and `closedWithinInputs()` are checked on every supported
query, including limitations added by `ProgramConstruction::finish`. The latter
can scan call records; its cost is included in query measurements.

## Association and construction boundaries

The existing extraction pass records already paired local definitions/joins,
pointer parameters, actual arguments, pointer call results, pointer return
operands and already evaluated pointer expressions. Function-body receiver values
use their existing pointer identity. No expression is evaluated solely to create
projection coverage. Missing pairs, unsupported reference-return forms and call
receiver forms without an explicit retained value association remain unavailable.
Only reachable, non-replaced body facts participate in final DFG construction.

Associations are copied into numeric construction scratch before consuming local
facts are released. The existing memory builder supplies exact object mappings.
Merged partitions are never substituted for individual objects. Missing exact
objects become isolated Memory nodes appended after all legacy nodes; no read,
write, Location or other edge is fabricated. Original `uniqueStorage` provenance
is copied independently of target-set size and status.

`DataFlowBuilder` raw-fact clients must supply the sorted exhaustive function-object
inventory when requesting retention. The public session pipeline supplies its
existing reverse map. This is construction evidence, not a new analysis registry.

Default-off retains no per-value/set/target projection allocation. There is a
constant empty owner handle in a DFG and empty optional extraction containers.
Enabled non-consuming sessions naturally keep their existing body facts and solver
until their caller destroys the session; published query spans never depend on
that session. Finalized repeated snapshots share the immutable DFG. This feature
does not introduce a provisional projection cache.

## Compatibility

The PTA solver source and algorithm are unchanged. Both configurations preserve
constraints, processing statistics, calls, legacy CFG/DFG contents, gaps and
memory-access query answers. Enabled retention may append isolated storage nodes.
Pointer-value completeness is not `MemoryTargets::exact`.

Headers/layout and a builder signature changed: rebuild clients and libraries.
Compatibility is source/semantic, not binary ABI compatibility. The option is
appended after existing `AnalysisOptions` members to preserve existing positional
aggregate initializers. Static/shared/Analysis installed targets are retained.

## Validation and review

See [retained validation evidence](pointer-projection-evidence/README.md) for exact
commands, source hashes, raw runs, compatibility results and performance ranges.
Controls cover independently specified global/alternative targets, local summaries,
null/unknown distinctions, known-plus-unknown sets, function/mixed categories,
field sensitivity, exact-object reuse versus merged partitions, conflicting
associations, shared target records, provisional/final snapshots, destruction,
late input qualification and original access answers. A synthetic oracle also
compares retained sets with live solver values, in addition to expected targets.

Acceptance remains bounded to these upstream controls. No receiver validity,
execution authority, successful-update conclusion, runtime effectiveness gain or
GuardRT dependency/adapter adoption is established.
