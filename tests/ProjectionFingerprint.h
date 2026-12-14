#pragma once
#include "CallGraphPTA.h"
#include "DataFlowGraph.h"
#include <string>

namespace projection_test {
using namespace wpgkit;

struct Hash {
  std::uint64_t value = 14695981039346656037ull;

  void add(std::uint64_t n) {
    for (int i = 0; i < 8; ++i) {
      value ^= (n >> (8 * i)) & 255;
      value *= 1099511628211ull;
    }
  }
};

inline std::string fingerprint(const CallGraphResult &g, std::size_t count) {
  Hash h;
  const auto &dfg = *g.dataFlow;
  h.add(count);
  h.add(dfg.edges().size());
  h.add(g.closedWithinInputs());
  h.add(g.unknownMemoryEffects);
  h.add(g.limitations.size());
  for (std::size_t i = 0; i < count; ++i) {
    auto n = dfg.nodes()[i];
    h.add(n.position.body.value());
    h.add(n.position.block.value());
    h.add(n.position.offset);
    h.add(unsigned(n.kind));
    h.add(n.slot);
    h.add(n.uniqueStorage);
    for (bool write : {false, true}) {
      auto m = dfg.memoryTargets(DataNodeId{i + 1}, write);
      h.add(m.exact);
      h.add(m.unknown);
      h.add(m.uniqueStorage);
      h.add(m.locations.size());
      for (auto id : m.locations)
        h.add(id.value());
    }
  }
  for (auto e : dfg.edges()) {
    h.add(e.source.value());
    h.add(e.target.value());
    h.add(unsigned(e.kind));
    h.add(e.connection.value());
    h.add(e.locationCovered);
  }
  for (auto gap : dfg.gaps()) {
    h.add(gap.position.body.value());
    h.add(gap.position.block.value());
    h.add(gap.position.offset);
    h.add(unsigned(gap.kind));
    h.add(gap.site.value());
  }
  for (const auto &c : g.calls) {
    h.add(c.id.value());
    h.add(c.caller.value());
    h.add(c.unresolved);
    for (auto t : c.targets)
      h.add(t.value());
  }
  for (const auto &c : g.cfgs)
    if (c->graph) {
      h.add(c->function.value());
      h.add(c->graph->entry().value());
      h.add(c->graph->exit().value());
      for (const auto &b : c->graph->blocks()) {
        h.add(b.id.value());
        for (auto e : b.events) {
          h.add(e.point.function().value());
          h.add(e.point.position());
          h.add(unsigned(e.kind));
        }
        for (auto e : b.successors) {
          h.add(e.reachable ? e.reachable->value() : 0);
          h.add(e.pruned ? e.pruned->value() : 0);
        }
      }
    }
  return std::to_string(h.value);
}

} // namespace projection_test
