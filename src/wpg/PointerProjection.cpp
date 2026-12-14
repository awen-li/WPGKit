#include "PointerProjection.h"
#include "CallGraphPTA.h"
#include <algorithm>
#include <stdexcept>

namespace wpgkit {
namespace {
constexpr auto bits(PointerReason reason) {
  return static_cast<std::uint32_t>(reason);
}

PointerTargets unavailable(PointerReason reason) {
  return {{}, PointerEvidence::Unavailable, bits(reason)};
}
} // namespace

void PointerProjectionBuilder::build(
    DataFlowGraph &graph, const Andersen &pta,
    std::vector<PointerAssociation> values,
    std::map<std::uint32_t, DataNodeId> objects,
    std::span<const std::uint32_t> functions) {
  auto projection = std::make_shared<DataFlowGraph::PointerProjection>();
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
      projection->values.push_back({value.value, 0, unavailableReason});
      continue;
    }
    auto [set, added] =
        sets.try_emplace(value.pointer, projection->sets.size());
    if (added) {
      std::uint32_t reasons =
          pta.isUnknown(value.pointer) ? bits(PointerReason::Unknown) : 0;
      if (pta.isExternallyAffected(value.pointer))
        reasons |= bits(PointerReason::External);
      std::vector<std::uint32_t> targets;
      for (auto object : pta.pointsTo(value.pointer))
        targets.push_back(object);
      std::sort(targets.begin(), targets.end());
      const auto begin = projection->targets.size();
      for (auto object : targets) {
        if (std::binary_search(functions.begin(), functions.end(), object)) {
          reasons |= bits(PointerReason::UnsupportedTarget);
          continue;
        }
        auto [target, fresh] = objects.try_emplace(object);
        if (fresh) {
          target->second = graph.addNode(
              {{}, DataNodeKind::Memory, object, pta.uniqueStorage(object)});
          ++projection->addedNodes;
        }
        projection->targets.push_back(target->second);
      }
      auto first = projection->targets.begin() + begin;
      std::sort(first, projection->targets.end());
      projection->targets.erase(std::unique(first, projection->targets.end()),
                                projection->targets.end());
      projection->sets.push_back(
          {begin, projection->targets.size() - begin, reasons});
    }
    projection->values.push_back({value.value, set->second, 0});
  }
  graph.pointers_ = std::move(projection);
}

PointerTargets DataFlowGraph::pointerTargets(DataNodeId value) const {
  if (!pointers_)
    return unavailable(PointerReason::Disabled);
  const auto &values = pointers_->values;
  auto found =
      std::lower_bound(values.begin(), values.end(), value,
                       [](const auto &a, auto b) { return a.value < b; });
  if (found == values.end() || found->value != value)
    return unavailable(PointerReason::MissingAssociation);
  if (found->unavailable)
    return {{}, PointerEvidence::Unavailable, found->unavailable};
  const auto &set = pointers_->sets.at(found->set);
  return {std::span{pointers_->targets}.subspan(set.begin, set.count),
          set.reasons ? PointerEvidence::Partial : PointerEvidence::Complete,
          set.reasons};
}

PointerProjectionStats DataFlowGraph::pointerProjectionStats() const {
  if (!pointers_)
    return {.graphNodeCapacityBytes = nodes_.capacity() * sizeof(DataNode)};
  const auto &p = *pointers_;
  return {p.values.size(),
          p.sets.size(),
          p.targets.size(),
          p.addedNodes,
          sizeof(p) + p.values.capacity() * sizeof(PointerIndex) +
              p.sets.capacity() * sizeof(PointerSet) +
              p.targets.capacity() * sizeof(DataNodeId),
          p.addedNodes * sizeof(DataNode),
          nodes_.capacity() * sizeof(DataNode)};
}

PointerTargets CallGraphResult::pointerTargets(DataNodeId value) const {
  if (!value.isValid())
    throw std::out_of_range("invalid pointer query ID");
  if (!dataFlow)
    return unavailable(PointerReason::MissingGraph);
  if (!dataFlow->node(value))
    throw std::out_of_range("pointer query ID is outside the owning DFG");
  if (!finalized)
    return unavailable(PointerReason::NotFinalized);
  auto result = dataFlow->pointerTargets(value);
  if (result.status == PointerEvidence::Unavailable)
    return result;
  if (unknownMemoryEffects)
    result.reasons |= bits(PointerReason::UnknownEffects);
  if (!closedWithinInputs())
    result.reasons |= bits(PointerReason::OpenInputs);
  if (result.reasons)
    result.status = PointerEvidence::Partial;
  return result;
}
} // namespace wpgkit
