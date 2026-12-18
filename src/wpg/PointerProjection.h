#pragma once

#include "Andersen.h"
#include "DataFlowGraph.h"

namespace wpgkit {
// Construction scratch only; never retained in the published graph.
struct PointerAssociation {
  DataNodeId value;
  std::uint32_t pointer;
  bool unsupported;
  auto operator<=>(const PointerAssociation &) const = default;
};

class PointerProjectionBuilder final {
public:
  static void
  buildCallables(DataFlowGraph &graph, const Andersen &pta,
                 std::vector<PointerAssociation> values,
                 const std::map<Andersen::Node, FunctionId> &functions);
  static void build(DataFlowGraph &graph, const Andersen &pta,
                    std::vector<PointerAssociation> values,
                    std::map<std::uint32_t, DataNodeId> objects,
                    std::span<const std::uint32_t> functions);
};
} // namespace wpgkit
