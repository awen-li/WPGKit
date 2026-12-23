#include "PointerProjection.h"
#include "CallGraphPTA.h"
#include <algorithm>
#include <stdexcept>

namespace wpgkit {
namespace {
constexpr auto bits(PointerReason reason) {
  return static_cast<std::uint32_t>(reason);
}

template <class Projection, class Append>
void populate(Projection &projection, const Andersen &pta,
              std::vector<PointerAssociation> values, Append append) {
  std::map<std::uint32_t, std::size_t> sets;
  std::sort(values.begin(), values.end());
  for (std::size_t i = 0; i < values.size();) {
    const auto value = values[i];
    auto end = i + 1;
    std::uint32_t unavailableReason =
        value.unsupported ? bits(PointerReason::UnsupportedCategory) : 0;
    while (end < values.size() && values[end].value == value.value) {
      if (values[end].pointer != value.pointer)
        unavailableReason |= bits(PointerReason::AmbiguousAssociation);
      if (values[end].unsupported)
        unavailableReason |= bits(PointerReason::UnsupportedCategory);
      ++end;
    }
    i = end;
    if (unavailableReason) {
      projection.values.push_back({value.value, 0, unavailableReason});
      continue;
    }
    auto [set, added] = sets.try_emplace(value.pointer, projection.sets.size());
    if (added) {
      std::uint32_t reasons =
          pta.isUnknown(value.pointer) ? bits(PointerReason::Unknown) : 0;
      if (pta.isExternallyAffected(value.pointer))
        reasons |= bits(PointerReason::External);
      std::vector<std::uint32_t> targets;
      for (auto object : pta.pointsTo(value.pointer))
        targets.push_back(object);
      std::sort(targets.begin(), targets.end());
      const auto begin = projection.targets.size();
      for (auto object : targets)
        if (!append(object))
          reasons |= bits(PointerReason::UnsupportedTarget);
      auto first = projection.targets.begin() + begin;
      std::sort(first, projection.targets.end());
      projection.targets.erase(std::unique(first, projection.targets.end()),
                               projection.targets.end());
      projection.sets.push_back(
          {begin, projection.targets.size() - begin, reasons});
    }
    projection.values.push_back({value.value, set->second, 0});
  }
}

template <class View, class Projection>
View query(const CallGraphResult &owner, DataNodeId value,
           const Projection *projection) {
  const auto unavailable = [](PointerReason reason) {
    return View{{}, PointerEvidence::Unavailable, bits(reason)};
  };
  if (!value.isValid())
    throw std::out_of_range("invalid pointer query ID");
  if (!owner.dataFlow)
    return unavailable(PointerReason::MissingGraph);
  if (!owner.dataFlow->node(value))
    throw std::out_of_range("pointer query ID is outside the owning DFG");
  if (!owner.finalized)
    return unavailable(PointerReason::NotFinalized);
  if (!projection)
    return unavailable(PointerReason::Disabled);
  const auto &values = projection->values;
  auto found =
      std::lower_bound(values.begin(), values.end(), value,
                       [](const auto &a, auto b) { return a.value < b; });
  if (found == values.end() || found->value != value)
    return unavailable(PointerReason::MissingAssociation);
  if (found->unavailable)
    return {{}, PointerEvidence::Unavailable, found->unavailable};
  const auto &set = projection->sets.at(found->set);
  auto reasons = set.reasons;
  if (owner.unknownMemoryEffects)
    reasons |= bits(PointerReason::UnknownEffects);
  if (!owner.closedWithinInputs())
    reasons |= bits(PointerReason::OpenInputs);
  return {std::span{projection->targets}.subspan(set.begin, set.count),
          reasons ? PointerEvidence::Partial : PointerEvidence::Complete,
          reasons};
}

template <class Projection>
PointerProjectionStats stats(const Projection *p, std::size_t graphBytes) {
  if (!p)
    return {.graphNodeCapacityBytes = graphBytes};
  return {p->values.size(),
          p->sets.size(),
          p->targets.size(),
          p->addedNodes,
          sizeof(*p) + p->values.capacity() * sizeof(p->values.front()) +
              p->sets.capacity() * sizeof(p->sets.front()) +
              p->targets.capacity() * sizeof(p->targets.front()),
          p->addedNodes * sizeof(DataNode),
          graphBytes};
}
} // namespace

void PointerProjectionBuilder::build(
    DataFlowGraph &graph, const Andersen &pta,
    std::vector<PointerAssociation> values,
    std::map<std::uint32_t, DataNodeId> objects,
    std::span<const std::uint32_t> functions) {
  auto projection = std::make_shared<DataFlowGraph::Projection<DataNodeId>>();
  populate(*projection, pta, std::move(values), [&](auto object) {
    if (std::binary_search(functions.begin(), functions.end(), object))
      return false;
    auto [target, fresh] = objects.try_emplace(object);
    if (fresh) {
      target->second = graph.addNode(
          {{}, DataNodeKind::Memory, object, pta.uniqueStorage(object)});
      ++projection->addedNodes;
    }
    graph.objectNodes_[object] = target->second;
    projection->targets.push_back(target->second);
    return true;
  });
  graph.pointers_ = std::move(projection);
}

void PointerProjectionBuilder::buildCallables(
    DataFlowGraph &graph, const Andersen &pta,
    std::vector<PointerAssociation> values,
    const std::map<Andersen::Node, FunctionId> &functions) {
  auto projection = std::make_shared<DataFlowGraph::Projection<FunctionId>>();
  populate(*projection, pta, std::move(values), [&](auto object) {
    const auto it = functions.find(object);
    if (it == functions.end() || !it->second.isValid())
      return false;
    projection->targets.push_back(it->second);
    return true;
  });
  // An empty MAY set does not establish absence of a callable.
  for (auto &set : projection->sets)
    if (!set.count)
      set.reasons |= bits(PointerReason::Unknown);
  graph.callables_ = std::move(projection);
}

PointerProjectionStats DataFlowGraph::pointerProjectionStats() const {
  return stats(pointers_.get(), nodes_.capacity() * sizeof(DataNode));
}

PointerProjectionStats DataFlowGraph::callableProjectionStats() const {
  return stats(callables_.get(), nodes_.capacity() * sizeof(DataNode));
}

PointerTargets CallGraphResult::pointerTargets(DataNodeId value) const {
  return query<PointerTargets>(*this, value,
                               dataFlow ? dataFlow->pointers_.get() : nullptr);
}

CallableTargets CallGraphResult::callableTargets(DataNodeId value) const {
  auto result = query<CallableTargets>(
      *this, value, dataFlow ? dataFlow->callables_.get() : nullptr);
  if (result.status == PointerEvidence::Unavailable && dataFlow) {
    const auto direct = dataFlow->callableTargets(value);
    if (!direct.empty())
      return {direct, PointerEvidence::Complete, 0};
  }
  return result;
}
} // namespace wpgkit
