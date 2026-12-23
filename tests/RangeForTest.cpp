#include "CallGraphPTA.h"
#include "ClangDataFlow.h"
#include "LocalDataFlow.h"
#include "clang/Analysis/CFG.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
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
} // namespace

int main() {
  auto ast =
      clang::tooling::buildASTFromCodeWithArgs(R"cpp(
    struct Iterator {
      int n;
      bool operator!=(const Iterator &other) const { return n != other.n; }
      Iterator &operator++() { ++n; return *this; }
      int operator*() const { return n; }
    };
    struct Range {
      Iterator begin() { return {0}; }
      Iterator end() { return {2}; }
    };
    int entry() { Range range; int sum=0; for(auto value: range) sum+=value; return sum; }
    int escaped() { Range range; int sum=0; int &alias=sum; for(auto value: range) sum+=value; return alias; }
  )cpp",
                                               {"-std=c++20"}, "range.cpp");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse range fixture");
  unsigned conditions = 0;
  unsigned localChecks = 0;
  CallGraphSession session(
      nullptr,
      [&](const clang::FunctionDecl &decl, const clang::CFG &cfg, BodyId,
          const ClangDataFlow &data, const LocalDataFlow &locals) -> CFGFactObserver {
        if (decl.getNameAsString() == "entry" || decl.getNameAsString() == "escaped")
          for (const auto *statement : llvm::cast<clang::CompoundStmt>(decl.getBody())->body())
            if (const auto *declarations = llvm::dyn_cast<clang::DeclStmt>(statement))
              for (const auto *item : declarations->decls())
                if (const auto *variable = llvm::dyn_cast<clang::VarDecl>(item); variable && variable->getName() == "sum") {
                  check(locals.refines(variable) == (decl.getNameAsString() == "entry"),
                        "unbraced range body is sequenced, but escaped cells remain conservative");
                  ++localChecks;
                }
        if (decl.getNameAsString() == "entry")
          for (const auto *block : cfg)
            if (llvm::isa_and_nonnull<clang::CXXForRangeStmt>(
                    block->getTerminatorStmt())) {
              const auto *condition = llvm::dyn_cast_or_null<clang::Expr>(
                  block->getTerminatorCondition());
              check(condition && data.expressionNode(condition) != NoDataIndex,
                    "implicit range condition owns a data node");
              ++conditions;
            }
        return {};
      });
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = session.finalize({"entry", "escaped"});
  check(bool(result), "analyze after AST release");
  check(conditions == 1, "observe one range branch");
  check(localChecks == 2, "check independent and aliased range accumulators");
  std::set<std::string> calls;
  unsigned reachableComparisons = 0;
  for (const auto &cfg : result->cfgs) {
    if (!cfg->graph || result->metadata.text(result->names.at(cfg->function)) != "entry") continue;
    std::set<BlockId> reachable;
    std::vector<BlockId> pending{cfg->graph->entry()};
    while (!pending.empty()) {
      auto id = pending.back(); pending.pop_back();
      if (!reachable.insert(id).second) continue;
      for (const auto &edge : cfg->graph->block(id)->successors)
        if (edge.reachable) pending.push_back(*edge.reachable);
    }
    for (const auto &call : cfg->calls)
      for (const auto &site : result->calls)
        if (site.id == call.call)
          for (auto target : site.targets)
            if (result->metadata.text(result->names.at(target)) == "Iterator::operator!=")
              for (const auto &block : cfg->graph->blocks())
                for (const auto &event : block.events)
                  if (event.point == call.point) {
                    check(reachable.contains(block.id), "implicit comparison executes on the range loop path with EH edges");
                    check(block.successors.size() == 2, "comparison retains normal and exceptional edges");
                    ++reachableComparisons;
                  }
  }
  check(reachableComparisons == 1, "one reachable range comparison");
  for (const auto &call : result->calls)
    if (result->metadata.text(result->names.at(call.caller)) == "entry")
      for (auto target : call.targets)
        calls.insert(result->metadata.text(result->names.at(target)));
  for (const auto *name : {"Range::begin", "Range::end", "Iterator::operator!=",
                           "Iterator::operator++", "Iterator::operator*"}) {
    if (!calls.contains(name)) {
      std::cerr << "Missing: " << name << "\nObserved:";
      for (const auto &found : calls)
        std::cerr << " " << found;
      std::cerr << '\n';
    }
    check(calls.contains(name), "implicit iterator call retained");
  }
}
