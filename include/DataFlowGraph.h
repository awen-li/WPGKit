#pragma once

#include "GraphIds.h"
#include <array>
#include <map>
#include <memory>
#include <optional>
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

enum class PointerEvidence : std::uint8_t { Unavailable, Partial, Complete };
enum class PointerReason : std::uint32_t {
  Disabled = 1,
  NotFinalized = 2,
  MissingAssociation = 4,
  AmbiguousAssociation = 8,
  UnsupportedCategory = 16,
  Unknown = 32,
  External = 64,
  UnsupportedTarget = 128,
  OpenInputs = 256,
  UnknownEffects = 512,
  MissingGraph = 1024
};

struct PointerTargets final {
  // Borrows the owning DFG. Complete describes this abstraction/input boundary,
  // never nullness, reachability, ownership, concrete uniqueness or validity.
  std::span<const DataNodeId> targets;
  PointerEvidence status = PointerEvidence::Unavailable;
  std::uint32_t reasons = 0;

  bool has(PointerReason reason) const {
    return (reasons & static_cast<std::uint32_t>(reason)) != 0;
  }
};

struct CallableTargets final {
  // Borrowed from the DFG. Candidates imply neither permission nor invocation.
  std::span<const FunctionId> targets;
  PointerEvidence status = PointerEvidence::Unavailable;
  std::uint32_t reasons = 0;

  bool has(PointerReason reason) const {
    return (reasons & static_cast<std::uint32_t>(reason)) != 0;
  }
};

// Scalar widths are value representation widths (bool is one bit).
struct IntegerType final {
  std::uint32_t bits;
  bool isSigned, isBoolean;
  auto operator<=>(const IntegerType &) const = default;
};

enum class IntegerConversion : std::uint8_t { Identity, Integral, ToBoolean };

struct IntegerArgument final {
  DataNodeId argument, source;
  IntegerType from, to;
  IntegerConversion conversion;
};

enum class IntegerOpcode : std::uint8_t {
  Literal,
  Plus,
  Negate,
  LogicalNot,
  BitNot,
  Add,
  Subtract,
  Multiply,
  Divide,
  Remainder,
  BitAnd,
  BitOr,
  BitXor,
  ShiftLeft,
  ShiftRight,
  Equal,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual
};

// Operand slots follow source syntax, not evaluation order or DFG edge order.
template <class Id> struct IntegerOperandT final {
  Id source;
  IntegerType from, to;
  IntegerConversion conversion;
};

template <class Id> struct IntegerOperationT final {
  Id result;
  IntegerType type;
  IntegerOpcode opcode;
  std::uint8_t arity = 0;
  std::uint64_t literal = 0; // Raw bits only for Literal.
  std::array<IntegerOperandT<Id>, 2> operands{};
};

using IntegerOperation = IntegerOperationT<DataNodeId>;

struct PointerProjectionStats final {
  std::size_t values = 0, sets = 0, targets = 0, addedNodes = 0;
  // Vector capacities + record object; excludes allocator overhead/shared_ptr
  // control block. Added-node bytes reported separately (legacy vector shared).
  std::size_t allocatedBytes = 0, addedNodeBytes = 0;
  std::size_t graphNodeCapacityBytes = 0;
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

  // Append in argument ID order. No new graph nodes or edges.
  void addIntegerArgument(IntegerArgument fact);
  // Absence means disabled, unsupported, or not an argument. A conversion
  // describes this use only and makes no claim about the source value.
  [[nodiscard]] std::optional<IntegerArgument>
  integerArgument(DataNodeId argument) const;

  [[nodiscard]] std::span<const IntegerArgument> integerArguments() const {
    return integerArguments_;
  }

  void addIntegerOperation(IntegerOperation fact);
  // Query after prepare(). Missing facts are not identity operations.
  [[nodiscard]] const IntegerOperation *
  integerOperation(DataNodeId result) const;

  [[nodiscard]] std::span<const IntegerOperation> integerOperations() const {
    return integerOperations_;
  }

  void prepare(); // Sort/deduplicate and build the reverse query index once.

  void reserve(std::size_t nodes, std::size_t edges) {
    nodes_.reserve(nodes);
    edges_.reserve(edges);
  }

  [[nodiscard]] PointerProjectionStats pointerProjectionStats() const;
  [[nodiscard]] PointerProjectionStats callableProjectionStats() const;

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
  [[nodiscard]] std::optional<DataNodeId> objectNode(std::uint32_t object) const;
  [[nodiscard]] std::vector<std::pair<std::string, DataNodeId>>
  recordFields(DataNodeId object) const;
  [[nodiscard]] std::span<const FunctionId>
  callableTargets(DataNodeId value) const;
  // Construction hooks used by the owned native-record projection. They do
  // not borrow AST or solver state and are only meaningful before prepare().
  void registerObjectNode(std::uint32_t object, DataNodeId node);
  void addRecordField(DataNodeId object, std::string identity,
                      DataNodeId initializer);
  void addCallableTargets(DataNodeId value, std::vector<FunctionId> targets);
  // Only edges for this matched call/return connection, in edges() order.
  [[nodiscard]] std::vector<DataEdge> callEdges(CallConnectionId id) const;
  [[nodiscard]] MemoryTargets memoryTargets(DataNodeId event, bool write) const;
  [[nodiscard]] const MemoryFootprint *memoryFootprint(BodyId body) const;

private:
  friend struct CallGraphResult;
  friend class PointerProjectionBuilder;

  struct PointerSet {
    std::size_t begin, count;
    std::uint32_t reasons;
  };

  struct PointerIndex {
    DataNodeId value;
    std::size_t set;
    std::uint32_t unavailable;
  };

  template <class Id> struct Projection {
    std::vector<PointerIndex> values;
    std::vector<PointerSet> sets;
    std::vector<Id> targets;
    std::size_t addedNodes = 0;
  };

  std::vector<IntegerArgument> integerArguments_;
  std::vector<IntegerOperation> integerOperations_;
  std::shared_ptr<const Projection<DataNodeId>> pointers_;
  std::shared_ptr<const Projection<FunctionId>> callables_;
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
  std::map<std::uint32_t, DataNodeId> objectNodes_;
  std::map<DataNodeId, std::vector<std::pair<std::string, DataNodeId>>> recordFields_;
  std::map<DataNodeId, std::vector<FunctionId>> directCallables_;
  void indexMemory();
};

} // namespace wpgkit
