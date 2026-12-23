#pragma once

#include "DataFlowGraph.h"
#include <limits>

namespace wpgkit {

// Narrow extraction records. Node indices are zero-based within this function;
// pointer indices refer to the existing PTA. No AST objects or language IR.
inline constexpr std::uint32_t NoDataIndex =
    std::numeric_limits<std::uint32_t>::max();

struct MemoryAccess final {
  std::uint32_t node, pointer;
  bool indirect, write;
};

struct DataCall final {
  CallSiteId site;
  std::uint32_t result;
  std::vector<std::uint32_t> arguments;
  std::vector<std::uint32_t> pointers;  // NoDataIndex for nonpointer arguments.
  std::uint32_t receiver = NoDataIndex; // PTA pointer for external effects.
  std::uint32_t receiverValue =
      NoDataIndex; // Local DFG node, separate from args.
};

struct FunctionDataFlow final {
  std::uint32_t addNode(DataNode node) {
    const auto index = static_cast<std::uint32_t>(nodes.size());
    nodes.push_back(node);
    return index;
  }

  // Optional numeric associations captured while both identities exist.
  struct PointerValue {
    std::uint32_t data, pointer;
    bool unsupported = false;
    bool callableArgument = false;
  };

  struct LocalIntegerArgument {
    std::uint32_t argument, source;
    IntegerType from, to;
    IntegerConversion conversion;
  };

  bool retainIntegerOperations = false;
  std::vector<IntegerOperationT<std::uint32_t>> integerOperations;
  bool retainIntegerArguments = false;
  std::vector<LocalIntegerArgument> integerArguments;

  bool retainCallableTargets = false;
  bool retainPointerTargets = false;
  std::vector<PointerValue> pointerValues;

  void associate(std::uint32_t data, std::uint32_t pointer,
                 bool unsupported = false) {
    if (retainPointerTargets && data != NoDataIndex && pointer != NoDataIndex)
      pointerValues.push_back({data, pointer, unsupported});
  }

  void associateCallableArgument(std::uint32_t data, std::uint32_t pointer) {
    if ((retainPointerTargets || retainCallableTargets) &&
        data != NoDataIndex && pointer != NoDataIndex)
      pointerValues.push_back({data, pointer, true, true});
  }

  void associateCallable(std::uint32_t data, std::uint32_t pointer) {
    if (retainCallableTargets && data != NoDataIndex && pointer != NoDataIndex)
      pointerValues.push_back({data, pointer, false, true});
  }

  std::vector<DataNode> nodes;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> values;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> uses;
  std::vector<MemoryAccess> memory;
  std::vector<std::uint32_t> parameters, returns;
  std::uint32_t receiver = NoDataIndex; // Local DFG node for implicit this.
  std::vector<DataCall> calls;
  std::vector<DataGap> gaps;
};

} // namespace wpgkit
