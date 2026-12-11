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
  auto read = graph.addNode({{}, DataNodeKind::Value});
  auto write = graph.addNode({{}, DataNodeKind::Definition});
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
  read = graph.addNode({{}, DataNodeKind::Value});
  write = graph.addNode({{}, DataNodeKind::Definition});
  graph.addEdge(region, read, DataEdgeKind::Memory, {}, true);
  graph.addEdge(write, region, DataEdgeKind::Memory, {}, true);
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

void mixedGraph() {
  for (bool overlap : {false, true}) {
    DataFlowGraph graph;
    const auto event = graph.addNode({{}, DataNodeKind::CallResult});
    const auto a = graph.addNode({{}, DataNodeKind::Memory, 1, true});
    const auto b = graph.addNode({{}, DataNodeKind::Memory, 2, true});
    const auto region = graph.addNode({{}, DataNodeKind::Memory, 3});
    graph.addEdge(region, b, DataEdgeKind::Location);
    if (overlap)
      graph.addEdge(region, a, DataEdgeKind::Location);
    for (bool write : {false, true}) {
      graph.addEdge(write ? event : a, write ? a : event, DataEdgeKind::Location);
      graph.addEdge(write ? event : region, write ? region : event,
                    DataEdgeKind::Memory);
    }
    graph.prepare();
    for (bool write : {false, true}) {
      const auto targets = graph.memoryTargets(event, write);
      check(targets.locations == std::vector{a, b, region} && !targets.exact &&
                !targets.unknown && !targets.uniqueStorage,
            "exact access cannot erase a separate may access, even in its partition");
    }
  }
}

void coveredAccesses() {
  DataFlowGraph graph;
  const auto event = graph.addNode({{}, DataNodeKind::CallResult});
  const auto region = graph.addNode({{}, DataNodeKind::Memory});
  const auto a = graph.addNode({{}, DataNodeKind::Memory, 1, true});
  const auto b = graph.addNode({{}, DataNodeKind::Memory, 2, true});
  graph.addEdge(region, a, DataEdgeKind::Location);
  graph.addEdge(region, b, DataEdgeKind::Location);
  for (bool write : {false, true}) {
    graph.addEdge(write ? event : region, write ? region : event,
                  DataEdgeKind::Memory, {}, true);
    graph.addEdge(write ? event : a, write ? a : event, DataEdgeKind::Location);
  }
  graph.prepare();
  for (bool write : {false, true}) {
    const auto targets = graph.memoryTargets(event, write);
    check(targets.exact && !targets.unknown && targets.uniqueStorage &&
              targets.locations == std::vector{a},
          "fully covered access preserves singleton refinement inside a partition");
  }
  // Same endpoints as the covered edge: deduplication must keep the may access.
  graph.addEdge(region, event, DataEdgeKind::Memory);
  graph.addEdge(region, event, DataEdgeKind::Memory);
  graph.prepare();
  const auto read = graph.memoryTargets(event, false);
  check(!read.exact && !read.unknown && !read.uniqueStorage &&
            read.locations == std::vector{region, a, b},
        "overlapping covered and uncovered contributions survive deduplication");
  check(graph.memoryTargets(event, true).uniqueStorage,
        "may reads do not weaken independent exact writes");
  const auto unknown = graph.addNode({{}, DataNodeKind::Unknown});
  graph.addEdge(event, unknown, DataEdgeKind::Memory);
  graph.prepare();
  const auto write = graph.memoryTargets(event, true);
  check(write.unknown && !write.exact && !write.uniqueStorage &&
            write.locations == std::vector{a},
        "unknown writes preserve known cells without claiming exactness");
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
  mixedGraph();
  coveredAccesses();
  recursion();
}
