#include <CallGraphPTA.h>
#include <ProgramConstruction.h>
#include <DataFlowGraph.h>
#include <InterCFG.h>
#include <Profiling.h>
#include <iostream>
#include <string>

int main(int argc, char **argv) {
  if (argc != 3) {
    std::cerr << "usage: client COMPDB_DIR SOURCE\n";
    return 2;
  }
  wpgkit::Profiler profiler;
  const auto map = std::string{argv[1]} + "/linked.map";
  for (const auto input : {0, 1, 2})
    for (bool sensitive : {false, true}) {
      const wpgkit::AnalysisOptions options{.fieldSensitive = sensitive};
      auto result =
          input == 0
              ? wpgkit::CallGraphPTA::runFiles({argv[2]}, argv[1], {"entry"},
                                               &profiler, {}, {}, options)
          : input == 1
              ? wpgkit::CallGraphPTA::runLinkMap(map, argv[1], {"entry"},
                                                 &profiler, {}, {}, options)
              : wpgkit::CallGraphPTA::runLinkMaps({map}, argv[1], {"entry"},
                                                  &profiler, {}, {}, options);
      if (!result) {
        std::cerr << llvm::toString(result.takeError()) << '\n';
        return 1;
      }
      // These graph queries run after the native AST has been destroyed.
      if (!result->finalized || (input == 0 && !result->closedWithinInputs()) ||
          result->reachable.size() != (sensitive ? 3u : 4u) ||
          result->calls.size() != 2 || !result->interCFG ||
          result->interCFG->connections().size() != (sensitive ? 2u : 3u) ||
          !result->dataFlow || result->dataFlow->edges().empty() ||
          profiler.statistics().empty())
        return 1;
      std::cout << "input=" << input << " field_sensitive=" << sensitive
                << " functions=" << result->reachable.size()
                << " calls=" << result->calls.size()
                << " dfg_edges=" << result->dataFlow->edges().size() << '\n';
    }
  // Exercise the new public query from relocated static/shared installations.
  auto pointers = wpgkit::CallGraphPTA::runFiles(
      {argv[2]}, argv[1], {"pointer_entry"}, nullptr, {}, {},
      {.retainPointerTargets = true,
       .retainIntegerArguments = true,
       .retainIntegerOperations = true});
  if (!pointers) {
    std::cerr << llvm::toString(pointers.takeError()) << '\n';
    return 1;
  }
  const auto arguments = pointers->dataFlow->integerArguments();
  if (arguments.size() != 1)
    return 1;
  const auto flag =
      pointers->dataFlow->integerArgument(arguments.front().argument);
  if (!flag || flag->conversion != wpgkit::IntegerConversion::ToBoolean ||
      !pointers->dataFlow->node(flag->source))
    return 1;
  const auto *op = pointers->dataFlow->integerOperation(flag->source);
  if (!op || op->opcode != wpgkit::IntegerOpcode::Subtract || op->arity != 2)
    return 1;
  const auto *rhs =
      pointers->dataFlow->integerOperation(op->operands[1].source);
  if (!rhs || rhs->opcode != wpgkit::IntegerOpcode::Literal ||
      rhs->literal != 1)
    return 1;
  bool checkedPointer = false;
  for (std::size_t i = 0; i < pointers->dataFlow->nodes().size(); ++i) {
    if (pointers->dataFlow->nodes()[i].kind != wpgkit::DataNodeKind::Return)
      continue;
    const auto value = pointers->pointerTargets(wpgkit::DataNodeId{i + 1});
    if (value.status != wpgkit::PointerEvidence::Complete ||
        value.targets.size() != 1)
      return 1;
    checkedPointer = true;
  }
  if (!checkedPointer)
    return 1;
  auto inventory = wpgkit::SourceInventory::scan(argv[1], "installed-client");
  if (!inventory) {
    std::cerr << llvm::toString(inventory.takeError()) << '\n';
    return 1;
  }
  wpgkit::ProgramAnalysisRequest request;
  request.mode = wpgkit::ConstructionMode::Selective;
  request.roots = {"entry"};
  auto snapshot = wpgkit::ProgramConstruction::analyze(*inventory, request);
  if (!snapshot) {
    std::cerr << llvm::toString(snapshot.takeError()) << '\n';
    return 1;
  }
  if (!snapshot->identity || !snapshot->graph->finalized ||
      snapshot->coverage.loadedSources.size() != 1 ||
      snapshot->graph->reachable.size() != 4)
    return 1;
}
