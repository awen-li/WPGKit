#include "CapturedCFG.h"
#include "DataFlowGraph.h"
#include "InterCFG.h"
#include <cstdlib>
#include <iostream>

using namespace wpgkit;
namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

void memory() {
  DataFlowGraph graph;
  const auto read = graph.addNode({{}, DataNodeKind::Value});
  const auto write = graph.addNode({{}, DataNodeKind::Definition});
  const auto region = graph.addNode({{}, DataNodeKind::Memory});
  const auto first = graph.addNode({{}, DataNodeKind::Memory, 0, true});
  const auto second = graph.addNode({{}, DataNodeKind::Memory});
  const auto unknown = graph.addNode({{}, DataNodeKind::Unknown});
  graph.addEdge(region, first, DataEdgeKind::Location);
  graph.addEdge(region, second, DataEdgeKind::Location);
  graph.addEdge(region, read, DataEdgeKind::Memory);
  graph.addEdge(write, region, DataEdgeKind::Memory);
  graph.prepare();
  auto access = graph.memoryTargets(read, false);
  check(!access.unknown && !access.exact && !access.uniqueStorage &&
            access.locations == std::vector{region, first, second},
        "may read retains partition and members");
  check(graph.memoryTargets(write, true).locations == access.locations,
        "may write uses outgoing edges");
  check(graph.memoryTargets(read, true).unknown &&
            graph.memoryTargets(DataNodeId{999}, false).unknown,
        "absent access and invalid identity remain unknown");
  graph.addEdge(first, read, DataEdgeKind::Location);
  graph.addEdge(write, first, DataEdgeKind::Location);
  graph.prepare();
  access = graph.memoryTargets(read, false);
  check(access.exact && !access.unknown && access.uniqueStorage &&
            access.locations == std::vector{first},
        "exact read selects a cell without treating read events as members");
  access = graph.memoryTargets(write, true);
  check(access.exact && !access.unknown && access.uniqueStorage &&
            access.locations == std::vector{first},
        "exact write selects the same cell");
  graph.addEdge(unknown, read, DataEdgeKind::Memory);
  graph.addEdge(write, unknown, DataEdgeKind::Memory);
  graph.prepare();
  check(graph.memoryTargets(read, false).unknown &&
            graph.memoryTargets(write, true).unknown &&
            !graph.memoryTargets(read, false).uniqueStorage &&
            !graph.memoryTargets(write, true).uniqueStorage,
        "known locations never hide unknown targets");
  graph.addEdge(second, read, DataEdgeKind::Location);
  graph.prepare();
  check(graph.memoryTargets(read, false).locations == std::vector{first, second},
        "multiple location edges do not imply a singleton");
}

void recursion() {
  InterCFG graph;
  for (unsigned id = 1; id <= 5; ++id) {
    auto body = std::make_shared<CapturedCFG>();
    body->function = FunctionId{id};
    body->graph.emplace(FunctionId{id}, BlockId{1}, BlockId{1},
        std::vector<CFGBlock>{{BlockId{1},
            {{PointId{FunctionId{id}, 0}, CFGEventKind::Statement}}, {}, {}}});
    graph.addBody(BodyId{id}, body);
  }
  const auto connect = [&](unsigned from, unsigned to, unsigned site) {
    graph.addConnection({BodyId{from}, BlockId{1}, 0}, CallSiteId{site}, BodyId{to});
  };
  connect(1, 2, 1);
  connect(2, 3, 2);
  graph.prepare();
  check(graph.recursiveBodies().empty(), "acyclic calls");
  connect(3, 2, 3);
  connect(4, 4, 4);
  connect(3, 5, 5);
  graph.prepare();
  check(graph.recursiveBodies() == std::set{BodyId{2}, BodyId{3}, BodyId{4}},
        "cycles include mutual/self recursion, exclude callers and descendants");
}
} // namespace

int main() {
  memory();
  recursion();
}
