#include "CallGraphPTA.h"
#include "DataFlowGraph.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>

using namespace wpgkit;
namespace {
void check(bool value, const char *message) {
  if (!value) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

CallGraphResult fixture(const std::string &code, bool sensitive) {
  AnalysisOptions options;
  options.fieldSensitive = sensitive;
  CallGraphSession session(nullptr, {}, {}, options);
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code, {"-std=c++20"}, "memory-access.cpp");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(), "parse fixture");
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = session.finalize({"entry"});
  if (!result) {
    std::cerr << llvm::toString(result.takeError());
    std::exit(1);
  }
  return std::move(*result);
}

void mixedCalls() {
  for (bool overlap : {false, true})
    for (bool reverse : {false, true})
      for (bool copy : {false, true}) {
        const std::string ambiguous =
            overlap ? "(choose ? &a : &b)" : "(choose ? &b : &c)";
        const std::string arguments = reverse ? ambiguous + ", &a"
                                             : "&a, " + ambiguous;
        const auto program = fixture(
            "#include <string.h>\nint a, b, c; int entry(bool choose) { " +
                std::string(copy ? "memcpy(" : "memcmp(") + arguments +
                ", sizeof(int)); return a+b" + (overlap ? ";}" : "+c;}"),
            true);
        const auto &graph = *program.dataFlow;
        unsigned calls = 0;
        for (std::size_t i = 0; i < graph.nodes().size(); ++i) {
          if (graph.nodes()[i].kind != DataNodeKind::CallResult)
            continue;
          ++calls;
          for (bool write : {false, true}) {
            if (write && !copy)
              continue;
            const auto targets = graph.memoryTargets(DataNodeId{i + 1}, write);
            check(!targets.exact && !targets.unknown && !targets.uniqueStorage,
                  "mixed modeled arguments must not imply exact or unique access");
            unsigned cells = 0;
            for (std::size_t j = 0; j < graph.nodes().size(); ++j)
              if (graph.nodes()[j].kind == DataNodeKind::Memory) {
                ++cells;
                check(std::find(targets.locations.begin(), targets.locations.end(),
                                DataNodeId{j + 1}) != targets.locations.end(),
                      "modeled mixed access retains every global and partition");
              }
            check(cells >= 2, "fixture contains distinct storage objects");
          }
        }
        check(calls == 1, "fixture exercises one modeled call");
      }
}

void exactCalls() {
  for (bool same : {false, true}) {
    const auto program = fixture(
        std::string("#include <string.h>\nint a, b; "
                    "int entry() { return memcmp(&a, &") +
            (same ? "a" : "b") + ", sizeof(int)); }",
        true);
    unsigned calls = 0;
    for (std::size_t i = 0; i < program.dataFlow->nodes().size(); ++i) {
      if (program.dataFlow->nodes()[i].kind != DataNodeKind::CallResult)
        continue;
      ++calls;
      const auto read = program.dataFlow->memoryTargets(DataNodeId{i + 1}, false);
      check(read.exact && !read.unknown && read.uniqueStorage == same &&
                read.locations.size() == (same ? 1u : 2u),
            "all exact arguments retain precision without inventing uniqueness");
      check(program.dataFlow->memoryTargets(DataNodeId{i + 1}, true).unknown,
            "read-only model adds no write evidence");
    }
    check(calls == 1, "fixture exercises one precise modeled call");
  }
}

void partitionUniqueness() {
  for (bool sensitive : {false, true})
    for (bool merged : {false, true}) {
      const auto program = fixture(
          std::string("int a, b; int entry(bool choose) { return *(") +
              (merged ? "choose ? &a : &b" : "&a") + "); }", sensitive);
      const auto &graph = *program.dataFlow;
      std::set<DataNodeId> members;
      for (const auto &edge : graph.edges())
        if (edge.kind == DataEdgeKind::Location &&
            graph.node(edge.source)->kind == DataNodeKind::Memory &&
            graph.node(edge.target)->kind == DataNodeKind::Memory)
          members.insert(edge.target);
      unsigned regions = 0;
      for (std::size_t i = 0; i < graph.nodes().size(); ++i) {
        const auto &node = graph.nodes()[i];
        if (node.kind == DataNodeKind::Memory) {
          if (members.contains(DataNodeId{i + 1})) {
            check(node.uniqueStorage, "individual global cells remain unique");
            continue;
          }
          ++regions;
          check(node.uniqueStorage == !merged,
                "merged globals are not unique; a singleton global stays unique");
        }
      }
      check(regions == 1, "fixture creates exactly one memory partition");
    }
}
} // namespace

int main(int argc, char **argv) {
  check(argc == 2, "select mixed or partition regression");
  if (std::string(argv[1]) == "mixed") {
    mixedCalls();
    exactCalls();
  } else {
    check(std::string(argv[1]) == "partition", "known regression selector");
    partitionUniqueness();
  }
}
