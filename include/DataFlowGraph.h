#pragma once

#include "GraphIds.h"
#include <map>
#include <span>
#include <vector>

namespace wpgkit {

using DataNodeId = Id<class DataNodeIdTag>;
enum class DataNodeKind : std::uint8_t {
  Value,
  Definition,
  Join,
  Parameter,
  Argument,
  Return,
  CallResult,
  Memory,
  Unknown,
  Receiver
};
enum class DataEdgeKind : std::uint8_t {
  Value,
  DefUse,
  ActualFormal,
  Return,
  Memory,
  Summary,
  // A singleton storage access, or a partition-to-subobject relation, emitted
  // when field sensitivity is enabled. Dependency edges still use Memory.
  // Collapsed fields must not be mistaken for distinct update locations.
  Location
};
enum class DataGapKind : std::uint8_t {
  MissingCFG,
  UnsupportedEffect,
  UninitializedRead,
  UnknownAddress,
  UnmappedCall,
  UnknownCall,
  ArgumentMismatch,
  ExternalState,
  // Whole-program MAY summary; local effects remain attached to their bodies.
  // This is not an extra operation executed inside every function.
  ProgramMemorySummary
};

struct DataNode final {
  CFGPosition position;
  DataNodeKind kind = DataNodeKind::Value;
  // Parameter/argument index, body-local variable for Definition/Join, or PTA
  // object ID for Memory. Variable identity is distinct from definition sites.
  // Receiver holds a direct object's PTA storage ID, or UINT32_MAX otherwise.
  std::uint32_t slot = 0;
  // Only Memory nodes: one concrete storage object, not a partition/activation
  // summary. Does not imply known contents or non-aliasing accesses.
  bool uniqueStorage = false;
};

struct DataEdge final {
  DataNodeId source, target;
  DataEdgeKind kind = DataEdgeKind::Value;
  // Only Memory edges: this contributing access is fully represented by the
  // event's Location edges. Other accesses to the same partition may remain
  // unrefined, so this flag participates in edge deduplication.
  bool locationCovered = false;
  CallConnectionId
      connection; // Actual/formal and return edges match inter-CFG IDs.
  auto operator<=>(const DataEdge &) const = default;
};

struct DataGap final {
  CFGPosition position;
  DataGapKind kind;
  CallSiteId site;
  auto operator<=>(const DataGap &) const = default;
};

// Targets already represented by the DFG, including partition members.
// Exact means every contributing access is resolved by Location edges, not
// uniqueness across runtime activations. Unrefined Memory edges retain their
// partitions and members, even when another access has an exact location.
// Unknown remains true if any possible target is unresolved, even with an
// exact edge. No access evidence is also unknown, never an empty target proof.
struct MemoryTargets final {
  std::vector<DataNodeId> locations;
  bool exact = false;
  bool unknown = true;
  // Strong-update evidence: exactly one known, non-summary storage object.
  bool uniqueStorage = false;
};

// Direct accesses in one captured body. Callers compose these through the
// existing call connections. Unknown effects never imply an empty footprint.
struct MemoryFootprint final {
  std::vector<DataNodeId> locations;
  bool unknown = false, writes = false;
};

// Owned MAY data dependencies, not control dependence or execution semantics.
// Local nonescaping variables use CFG reaching definitions. Memory partitions
// conservatively merge overlapping PTA targets and are flow/context
// insensitive. A graph can be cyclic (loops/recursion). Clients must balance
// connection IDs for context-sensitive traversal and inspect gaps and the input
// boundary.
class DataFlowGraph final {
public:
  DataNodeId addNode(DataNode node);
  // Preserve the extraction-to-DFG identity map without a second node table.
  void addBody(BodyId body, std::span<const DataNode> nodes);
  [[nodiscard]] DataNodeId localNode(BodyId body, std::uint32_t index) const;
  [[nodiscard]] std::span<const DataNode> bodyNodes(BodyId body) const;
  // Set locationCovered only for a Memory contribution whose full target set
  // is also emitted as Location edges in the same access direction.
  void addEdge(DataNodeId source, DataNodeId target, DataEdgeKind kind,
               CallConnectionId connection = {}, bool locationCovered = false);

  void addGap(DataGap gap) {
    gaps_.push_back(gap);
  }

  void prepare(); // Sort/deduplicate and build the reverse query index once.

  void reserve(std::size_t nodes, std::size_t edges) {
    nodes_.reserve(nodes);
    edges_.reserve(edges);
  }

  [[nodiscard]] const DataNode *node(DataNodeId id) const noexcept;

  [[nodiscard]] std::span<const DataNode> nodes() const {
    return nodes_;
  }

  [[nodiscard]] std::span<const DataEdge> edges() const {
    return edges_;
  }

  [[nodiscard]] std::span<const DataGap> gaps() const {
    return gaps_;
  }

  [[nodiscard]] std::span<const DataEdge> outgoing(DataNodeId id) const;
  [[nodiscard]] std::vector<DataEdge> incoming(DataNodeId id) const;
  // Only edges for this matched call/return connection, in edges() order.
  [[nodiscard]] std::vector<DataEdge> callEdges(CallConnectionId id) const;
  [[nodiscard]] MemoryTargets memoryTargets(DataNodeId event, bool write) const;
  [[nodiscard]] const MemoryFootprint *memoryFootprint(BodyId body) const;

private:
  struct BodyRange {
    std::uint64_t first;
    std::size_t size;
  };

  std::map<BodyId, BodyRange> bodies_;
  std::vector<DataNode> nodes_;
  std::vector<DataEdge> edges_;
  std::vector<std::size_t> incoming_;
  std::vector<std::size_t> connections_;
  std::vector<DataGap> gaps_;
  std::map<BodyId, MemoryFootprint> memory_;
  void indexMemory();
};

} // namespace wpgkit
