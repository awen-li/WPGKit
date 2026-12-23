#pragma once

#include "Ids.h"
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace wpgkit {

using BlockId = Id<class BlockIdTag>;

// Clang CFG events retained in execution order. Their semantic operands are
// extracted separately; this graph never borrows AST or Clang CFG storage.
enum class CFGEventKind : std::uint8_t {
  Initializer,
  ScopeBegin,
  ScopeEnd,
  NewAllocator,
  LifetimeEnds,
  LoopExit,
  Statement,
  Constructor,
  RecordTypedCall,
  AutomaticObjectDtor,
  DeleteDtor,
  BaseDtor,
  MemberDtor,
  TemporaryDtor,
  CleanupFunction
};

enum class CFGTerminatorKind : std::uint8_t {
  StatementBranch,
  TemporaryDtorsBranch,
  VirtualBaseBranch
};

struct CFGEvent final {
  PointId point;
  CFGEventKind kind;
};

// Local evidence for the final direct call in the source block only.
// Describes the reachable arm, not feasibility, handler selection or coverage.
// The underlying interprocedural return remains merged.
enum class CallContinuation : std::uint8_t {
  Unclassified,
  NextStatement,
  ExceptionDispatch
};

// Source witness on a direct edge to this function's CFG exit. A throw
// expression does not prove unwinding to a caller (e.g. noexcept).
enum class ExitWitness : std::uint8_t {
  Unclassified,
  ReturnStatement,
  ThrowExpression,
  VoidFallthrough
};
// Only reviewed call splits are classified. Other branches remain ordinary;
// consumers must not infer exceptional flow from successor order alone.
enum class CFGFlowKind : std::uint8_t { Ordinary, CallNormal, CallExceptional };

// A successor slot may be pruned by Clang yet still name an alternate block.
// Keeping both targets prevents the lifter from silently discarding that edge.
struct CFGSuccessor final {
  std::optional<BlockId> reachable;
  std::optional<BlockId> pruned;
  CallContinuation continuation = CallContinuation::Unclassified;
  ExitWitness exitWitness = ExitWitness::Unclassified;
  // Required value of the source block's final condition event on this
  // branch. No feasibility claim or constraint on earlier definitions.
  std::optional<bool> lastCondition = std::nullopt;
  CFGFlowKind flow = CFGFlowKind::Ordinary;
};

struct CFGBlock final {
  BlockId id;
  std::vector<CFGEvent> events;
  std::optional<CFGTerminatorKind> terminator;
  std::vector<CFGSuccessor> successors;
};

class FunctionCFG final {
public:
  FunctionCFG(FunctionId function, BlockId entry, BlockId exit,
              std::vector<CFGBlock> blocks)
      : function_(function), entry_(entry), exit_(exit),
        blocks_(std::move(blocks)) {}

  [[nodiscard]] FunctionId function() const noexcept {
    return function_;
  }

  [[nodiscard]] BlockId entry() const noexcept {
    return entry_;
  }

  [[nodiscard]] BlockId exit() const noexcept {
    return exit_;
  }

  [[nodiscard]] const std::vector<CFGBlock> &blocks() const noexcept {
    return blocks_;
  }

  [[nodiscard]] const CFGBlock *block(BlockId id) const noexcept {
    const auto index = id.value();
    if (index == 0 || index > blocks_.size())
      return nullptr;
    return &blocks_[index - 1];
  }

private:
  FunctionId function_;
  BlockId entry_;
  BlockId exit_;
  std::vector<CFGBlock> blocks_;
};

} // namespace wpgkit
