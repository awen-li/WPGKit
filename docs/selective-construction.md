# Selective construction: design and acceptance contracts

Baseline: 790460843fc2dbe0be856c14fc1c194d6e9a243e. This extension orchestrates
existing extraction and fixed-root CallGraphSession. No new CFG, CG, PTA, DFG or
runtime/security algorithm belongs here. Downstream clients choose why a scope is
needed; WPGKit resolves and constructs the requested inputs.

## API and lifecycle

ProgramAnalysisRequest defaults to whole-program (all inventory commands; existing
root activation semantics). Selective mode seeds exact qualified roots, explicit
sources and linker symbols; Call expansion resolves existing missing linker symbols.
GlobalDefinitions loads every indexed global-definition TU, a conservative coarse
policy, not precise global dependence analysis. Unknown indirect targets cannot be
recovered by inventing candidates. Explicit client requests can expand subsequent
construction requests with new roots or sources.

SourceInventory owns commands and exact definition mappings. scan() parses each
configured TU to collect definition metadata, without CFG/PTA construction; this
upfront cost is separately profiled. Supplied indexes avoid that preprocessing but
remain explicitly unverified/partial. A compilation database alone is not an index.
Scanning records source/header/compdb fingerprints; construction verifies them and
rejects stale inventories. All external toolchain/environment inputs must remain
stable; this is not a hermetic build system. Symbol ambiguity loads all candidates;
conflicts retain existing engine limitations. Missing/ambiguous commands fail.

Construction loads each selected TU once, releases its AST, analyzes provisionally,
imports discovered definition units, and repeats with fixed roots. No-progress
terminates expansion, preserving unresolved requirements. Finalization applies
unknown effects exactly as before. Published snapshots are const-owned with unique
process-local construction IDs. Expanding after finalization creates a new session;
IDs from different snapshots must never be combined. Inputs must remain unchanged
during a construction. A definition request may extract its whole TU and headers.

The scope report separates unloaded inputs, index coverage and unresolved requests
from graph closure within supplied inputs. A closed local graph is not a proof of
absent callers, writers or missing indirect targets. Additional uncertainty is also
attached to graph limitations so extracting only the graph does not erase scope.

## Requirements and independent oracles

| Contract | Required control / oracle |
| --- | --- |
| Default compatibility | Whole request vs unchanged runFiles normalized graph |
| Actual selectivity | Invalid irrelevant TU never parsed; parse/extraction counters |
| Inventory separation | Index parse costs separate; supplied records need no AST |
| Cross-file fixed point | Entry → helper → leaf initially in separate unloaded TUs |
| Pointer/global dependencies | Global callback definition activates indirect target |
| Incremental equivalence | Same final inputs one-shot vs expanded, CG/DFG/pointer facts |
| Uncertainty | Missing symbols, unknown callback, partial index, disabled expansion |
| Robustness | Missing/ambiguous command, duplicate/conflicting definition, parse failure |
| Snapshot integrity | Old snapshot unchanged; new request distinct ID; stale source/header rejected |
| Ownership | AST/session/index destruction leaves const graph usable |
| Generic reuse | C and C++ names, global callback and ordinary call workloads |
| Scaling | Fixed relevant workload, increasing irrelevant TUs, prefabricated vs scanned index |
| Packaging | Installed static/shared/analysis client uses new API |

Run full regression in Debug, Release and ASan/UBSan; investigate critical branches
and inject faults in loading, expansion, coverage and freshness controls. Record
in-session review honestly, not independent sign-off. Report index/load/parse/CFG,
CG/PTA, DFG timing and RSS separately. No GuardRT integration before acceptance.

## Deferred

Finalized-session resumption, dynamic roots within a session, function-granular
parsing, extraction artifact caches, precise global-writer discovery, a persistent
index database, and demand-driven solver algorithms. This extension does not solve
GuardRT abstract-state budget exhaustion or establish whole-runtime scalability.

## Public interface example

```cpp
#include <ProgramConstruction.h>

llvm::Expected<wpgkit::ProgramSnapshot> construct(const std::string &database) {
  auto inventory = wpgkit::SourceInventory::scan(database, "pinned-build-identity");
  if (!inventory)
    return inventory.takeError();
  wpgkit::ProgramAnalysisRequest request;
  request.mode = wpgkit::ConstructionMode::Selective;
  request.roots = {"entry"};
  request.expansion = {wpgkit::ConstructionDependency::Calls};
  return wpgkit::ProgramConstruction::analyze(*inventory, request);
}
```

Retain/reuse the inventory across requests to amortize scanning. Existing symbol
indexes can supply `SourceDefinition` records to `fromDatabase`; imported metadata
remains unverified and leaves selective coverage open. Explicit symbol requests
also retain this qualification in whole mode because they use the supplied index. Whole mode with no explicit
symbol requests does not need a symbol index: all configured inputs are parsed,
and missing input facts are handled by the existing engine. `GlobalDefinitions`
is an optional coarse expansion policy; it includes all indexed file/global
variable definitions, not an inferred set of runtime writers.

Inventory definition sources are resolved relative to the compilation database;
explicit request sources are resolved relative to the process working directory.
Each TU must have one unambiguous compile command. Build variants need separate
inventories. Definition spelling locations distinguish containing TUs from headers.
The scanner skips uninstantiated variable-template patterns and deduplicates repeated
visits to the same concrete declaration within a TU. Linker ABI aliases remain
separate records; definitions in multiple TUs remain separate candidates.

Freshness checks cover compilation-database bytes and source/header files observed
by the scan. They read/hash those files at request entry and exit; they do not
parse unloaded units, but validation still has cost proportional to inventory
inputs. The caller must keep the compiler, environment, response files,
precompiled headers/modules, overlays, include-search namespace, and generated
build configuration unchanged. This initial inventory is not a persistent or
hermetic build cache. Virtual inputs without readable backing files may fail
scanning explicitly. Imported metadata supplies no source/header freshness proof.

W0 source audit: `ProgramInputs.cpp` already supplies one-command parsing/AST
release; `CallGraphSession::addUnit/analyze/finalize` already supports growing
fixed-root sessions; `CallGraphResult::unresolvedLinkedSymbols` exposes missing
function-body linkage; `LinkMapInventory` maps linked objects to commands but is
not a complete symbol index. `refreshBodyStates` keeps replaceable external models
provisional until finalization. This extension reuses those contracts. The current
result does not expose precise unresolved-global/writer discovery, hence the
explicit coarse global policy. Targets newly exposed only during finalization
remain unresolved; any further request starts a new session.

## Configured source universe (GuardRT integration follow-up)

`SourceInventory::scan` and `fromDatabase` accept an optional source list. Empty
means the entire compilation database; otherwise only those commands enter the
inventory. Paths are relative to the database directory. Missing or ambiguous
selected commands fail. Selection precedes parsing, including inventory scanning;
this preserves clients that configure a subset of a larger compilation database.
Request seeds remain distinct: they choose initial units within that universe.
Whole mode imports the configured universe, not necessarily every database entry.
No graph algorithm changes. The selection test includes an invalid excluded source,
a missing source, a duplicated selected command, and legacy/scan graph equivalence.
