#include "DataFlowGraph.h"
#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace wpgkit {

DataNodeId DataFlowGraph::addNode(DataNode node) {
  nodes_.push_back(node);
  return DataNodeId{nodes_.size()};
}

void DataFlowGraph::addBody(BodyId body, std::span<const DataNode> nodes) {
  if (!body.isValid() || bodies_.contains(body) ||
      std::any_of(nodes.begin(), nodes.end(), [body](const auto &node) {
        return node.position.body != body;
      }))
    throw std::invalid_argument("invalid or duplicate DFG body");
  const auto first = nodes_.size() + 1;
  nodes_.insert(nodes_.end(), nodes.begin(), nodes.end());
  bodies_.emplace(body, BodyRange{first, nodes.size()});
}

DataNodeId DataFlowGraph::localNode(BodyId body, std::uint32_t index) const {
  const auto found = bodies_.find(body);
  return found != bodies_.end() && index < found->second.size
             ? DataNodeId{found->second.first + index}
             : DataNodeId{};
}

std::span<const DataNode> DataFlowGraph::bodyNodes(BodyId body) const {
  const auto found = bodies_.find(body);
  if (found == bodies_.end())
    return {};
  return std::span{nodes_}.subspan(found->second.first - 1, found->second.size);
}

void DataFlowGraph::addEdge(DataNodeId source, DataNodeId target,
                            DataEdgeKind kind, CallConnectionId connection,
                            bool locationCovered) {
  if (!node(source) || !node(target))
    throw std::invalid_argument("invalid DFG node");
  edges_.push_back({source, target, kind, locationCovered, connection});
}

const DataNode *DataFlowGraph::node(DataNodeId id) const noexcept {
  return id.isValid() && id.value() <= nodes_.size() ? &nodes_[id.value() - 1]
                                                     : nullptr;
}

void DataFlowGraph::addIntegerArgument(IntegerArgument fact) {
  const auto *arg = node(fact.argument);
  const auto *source = node(fact.source);
  if (!arg || arg->kind != DataNodeKind::Argument || !source ||
      source->position.body != arg->position.body ||
      (!integerArguments_.empty() &&
       integerArguments_.back().argument >= fact.argument))
    throw std::invalid_argument("invalid or unordered integer argument");
  integerArguments_.push_back(fact);
}

std::optional<IntegerArgument>
DataFlowGraph::integerArgument(DataNodeId id) const {
  const auto it = std::ranges::lower_bound(integerArguments_, id, {},
                                           &IntegerArgument::argument);
  if (it == integerArguments_.end() || it->argument != id)
    return std::nullopt;
  return *it;
}

void DataFlowGraph::addIntegerOperation(IntegerOperation fact) {
  const auto *result = node(fact.result);
  if (!result || result->kind != DataNodeKind::Value ||
      fact.arity > fact.operands.size())
    throw std::invalid_argument("invalid integer operation");
  for (unsigned i = 0; i < fact.arity; ++i) {
    const auto *source = node(fact.operands[i].source);
    if (!source || source->position.body != result->position.body)
      throw std::invalid_argument("invalid integer operand");
  }
  integerOperations_.push_back(fact);
}

const IntegerOperation *DataFlowGraph::integerOperation(DataNodeId id) const {
  const auto it = std::ranges::lower_bound(integerOperations_, id, {},
                                           &IntegerOperation::result);
  return it != integerOperations_.end() && it->result == id ? &*it : nullptr;
}

void DataFlowGraph::prepare() {
  std::ranges::sort(integerOperations_, {}, &IntegerOperation::result);
  std::sort(edges_.begin(), edges_.end());
  edges_.erase(std::unique(edges_.begin(), edges_.end()), edges_.end());
  std::sort(gaps_.begin(), gaps_.end());
  gaps_.erase(std::unique(gaps_.begin(), gaps_.end()), gaps_.end());
  incoming_.resize(edges_.size());
  std::iota(incoming_.begin(), incoming_.end(), 0);
  std::sort(incoming_.begin(), incoming_.end(), [&](auto a, auto b) {
    return std::pair{edges_[a].target, a} < std::pair{edges_[b].target, b};
  });
  connections_.clear();
  for (std::size_t i = 0; i < edges_.size(); ++i)
    if (edges_[i].connection.isValid())
      connections_.push_back(i);
  std::sort(connections_.begin(), connections_.end(), [&](auto a, auto b) {
    return std::pair{edges_[a].connection, a} <
           std::pair{edges_[b].connection, b};
  });
  indexMemory();
}

const MemoryFootprint *DataFlowGraph::memoryFootprint(BodyId body) const {
  const auto found = memory_.find(body);
  return found == memory_.end() ? nullptr : &found->second;
}

void DataFlowGraph::indexMemory() {
  memory_.clear();
  for (const auto &[body, range] : bodies_)
    memory_.try_emplace(body);
  for (const auto &node : nodes_)
    if (node.position.body.isValid())
      memory_.try_emplace(node.position.body);
  for (const auto &gap : gaps_)
    if (gap.kind == DataGapKind::ProgramMemorySummary)
      continue;
    else if (gap.position.body.isValid())
      memory_[gap.position.body].unknown = true;
    else
      for (auto &[body, footprint] : memory_)
        footprint.unknown = true;
  for (const auto &edge : edges_) {
    if (edge.kind != DataEdgeKind::Memory &&
        edge.kind != DataEdgeKind::Location)
      continue;
    for (bool write : {false, true}) {
      const auto access = write ? edge.source : edge.target;
      const auto cell = write ? edge.target : edge.source;
      const auto *event = node(access), *location = node(cell);
      if (!event->position.body.isValid() ||
          event->kind == DataNodeKind::Memory)
        continue;
      auto &footprint = memory_[event->position.body];
      footprint.writes |= write;
      if (location->kind != DataNodeKind::Memory) {
        footprint.unknown = true;
        continue;
      }
      footprint.locations.push_back(cell);
      for (const auto &member : outgoing(cell))
        if (member.kind == DataEdgeKind::Location &&
            node(member.target)->kind == DataNodeKind::Memory)
          footprint.locations.push_back(member.target);
    }
  }
  for (auto &[body, footprint] : memory_) {
    auto &locations = footprint.locations;
    std::sort(locations.begin(), locations.end());
    locations.erase(std::unique(locations.begin(), locations.end()),
                    locations.end());
  }
}

std::span<const DataEdge> DataFlowGraph::outgoing(DataNodeId id) const {
  const auto first = std::lower_bound(
      edges_.begin(), edges_.end(), id,
      [](const auto &edge, auto key) { return edge.source < key; });
  const auto last =
      std::upper_bound(first, edges_.end(), id, [](auto key, const auto &edge) {
        return key < edge.source;
      });
  return {first, last};
}

std::vector<DataEdge> DataFlowGraph::incoming(DataNodeId id) const {
  std::vector<DataEdge> result;
  auto found = std::lower_bound(
      incoming_.begin(), incoming_.end(), id,
      [&](auto index, auto key) { return edges_[index].target < key; });
  for (; found != incoming_.end() && edges_[*found].target == id; ++found)
    result.push_back(edges_[*found]);
  return result;
}

std::optional<DataNodeId> DataFlowGraph::objectNode(std::uint32_t object) const {
  const auto found = objectNodes_.find(object);
  return found == objectNodes_.end() ? std::nullopt
                                     : std::optional<DataNodeId>{found->second};
}

std::vector<std::pair<std::string, DataNodeId>>
DataFlowGraph::recordFields(DataNodeId object) const {
  const auto found = recordFields_.find(object);
  return found == recordFields_.end()
             ? std::vector<std::pair<std::string, DataNodeId>>{}
             : found->second;
}

std::span<const FunctionId>
DataFlowGraph::callableTargets(DataNodeId value) const {
  const auto found = directCallables_.find(value);
  return found == directCallables_.end()
             ? std::span<const FunctionId>{}
             : std::span<const FunctionId>{found->second};
}

void DataFlowGraph::registerObjectNode(std::uint32_t object, DataNodeId node) {
  if (!this->node(node))
    throw std::invalid_argument("invalid native record object");
  objectNodes_[object] = node;
}

void DataFlowGraph::addRecordField(DataNodeId object, std::string identity,
                                   DataNodeId initializer) {
  if (!node(object) || !node(initializer))
    throw std::invalid_argument("invalid native record field");
  recordFields_[object].emplace_back(std::move(identity), initializer);
}

void DataFlowGraph::addCallableTargets(DataNodeId value,
                                       std::vector<FunctionId> targets) {
  if (!node(value))
    throw std::invalid_argument("invalid callable value");
  auto &stored = directCallables_[value];
  stored.insert(stored.end(), targets.begin(), targets.end());
  std::sort(stored.begin(), stored.end());
  stored.erase(std::unique(stored.begin(), stored.end()), stored.end());
}

std::vector<DataEdge> DataFlowGraph::callEdges(CallConnectionId id) const {
  std::vector<DataEdge> result;
  auto found = std::lower_bound(
      connections_.begin(), connections_.end(), id,
      [&](auto index, auto key) { return edges_[index].connection < key; });
  for (; found != connections_.end() && edges_[*found].connection == id;
       ++found)
    result.push_back(edges_[*found]);
  return result;
}

MemoryTargets DataFlowGraph::memoryTargets(DataNodeId event, bool write) const {
  MemoryTargets result;
  result.unknown = false;
  bool hasExact = false, hasMay = false;
  const auto inspect = [&](const DataEdge &edge) {
    if (edge.kind != DataEdgeKind::Memory && edge.kind != DataEdgeKind::Location)
      return;
    const auto id = write ? edge.target : edge.source;
    const auto *target = node(id);
    if (!target || target->kind != DataNodeKind::Memory) {
      result.unknown = true;
    } else if (edge.kind == DataEdgeKind::Location) {
      hasExact = true;
      result.locations.push_back(id);
    } else if (!edge.locationCovered) {
      hasMay = true;
      result.locations.push_back(id);
      for (const auto &member : outgoing(id))
        if (member.kind == DataEdgeKind::Location) {
          if (node(member.target)->kind == DataNodeKind::Memory)
            result.locations.push_back(member.target);
        }
    }
  };
  if (write)
    for (const auto &edge : outgoing(event))
      inspect(edge);
  else
    for (const auto &edge : incoming(event))
      inspect(edge);
  std::sort(result.locations.begin(), result.locations.end());
  result.locations.erase(
      std::unique(result.locations.begin(), result.locations.end()),
      result.locations.end());
  result.unknown |= result.locations.empty();
  result.exact = hasExact && !hasMay && !result.unknown;
  result.uniqueStorage =
      !result.unknown && result.exact && result.locations.size() == 1 &&
      node(result.locations.front())->uniqueStorage;
  return result;
}

} // namespace wpgkit
