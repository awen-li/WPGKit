#pragma once
#include "clang/AST/StmtCXX.h"
#include "clang/Analysis/CFG.h"
#include <map>

namespace wpgkit {
// Clang 18 with EH edges can detach the implicit range comparison from its
// empty branch block. Both local reaching definitions and owned CFG lifting
// must enter that comparison, retaining its normal and exceptional successors.
inline auto rangeConditionEntries(const clang::CFG &cfg) {
  std::map<const clang::CFGBlock *, const clang::CFGBlock *> entries;
  for (const auto *branch : cfg) {
    if (!branch->empty() || !llvm::isa_and_nonnull<clang::CXXForRangeStmt>(branch->getTerminatorStmt())) continue;
    const auto *condition = branch->getTerminatorCondition();
    for (const auto *candidate : cfg) {
      if (candidate == branch || candidate->pred_size() || candidate->size() != 1) continue;
      const auto statement = candidate->begin()->getAs<clang::CFGStmt>();
      if (!statement || statement->getStmt() != condition) continue;
      for (const auto &edge : candidate->succs())
        if (edge.getReachableBlock() == branch) entries.emplace(branch, candidate);
    }
  }
  return entries;
}
inline const clang::CFGBlock *rangeSuccessor(const auto &entries,
    const clang::CFGBlock *from, const clang::CFGBlock *target) {
  const auto found = entries.find(target);
  return found != entries.end() && found->second != from ? found->second : target;
}
} // namespace wpgkit
