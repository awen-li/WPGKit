#include "ClangCFGLifter.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Analysis/CFG.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/Error.h"
#include <functional>
#include <iostream>
#include <optional>
#include <set>
#include <vector>

namespace {

class FunctionFinder final : public clang::RecursiveASTVisitor<FunctionFinder> {
public:
  bool VisitFunctionDecl(clang::FunctionDecl *decl) {
    if (decl->getIdentifier() && decl->getName() == "sample" &&
        decl->isThisDeclarationADefinition())
      found = decl;
    return true;
  }

  clang::FunctionDecl *found = nullptr;
};

int fail(const char *message) {
  std::cerr << "FAIL: " << message << '\n';
  return 1;
}

bool hasCycle(const wpgkit::FunctionCFG &graph) {
  std::vector<unsigned char> colors(graph.blocks().size());
  std::function<bool(wpgkit::BlockId)> visit = [&](auto id) {
    const auto index = id.value() - 1;
    if (colors[index] == 1)
      return true;
    if (colors[index] == 2)
      return false;
    colors[index] = 1;
    for (const auto &edge : graph.block(id)->successors)
      if (edge.reachable && visit(*edge.reachable))
        return true;
    colors[index] = 2;
    return false;
  };
  return visit(graph.entry());
}

bool continuationCase(const char *code, bool expectPair) {
  using namespace wpgkit;
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code, {"-std=c++20", "-fexceptions"}, "resume.cpp");
  if (!ast || ast->getDiagnostics().hasErrorOccurred())
    return false;
  FunctionFinder finder;
  finder.TraverseDecl(ast->getASTContext().getTranslationUnitDecl());
  if (!finder.found)
    return false;

  std::optional<BlockId> caller, next, handler;
  auto graph = ClangCFGLifter{}.lift(
      *finder.found, ast->getASTContext(), FunctionId{1},
      [&](const clang::CFGElement &element, PointId, BlockId id,
          std::uint64_t) {
        const auto event = element.getAs<clang::CFGStmt>();
        if (!event)
          return;
        if (llvm::isa<clang::CallExpr>(event->getStmt()))
          caller = id;
        if (const auto *ret =
                llvm::dyn_cast<clang::ReturnStmt>(event->getStmt()))
          if (const auto *lit = llvm::dyn_cast_or_null<clang::IntegerLiteral>(
                  ret->getRetValue())) {
            if (lit->getValue() == 10)
              next = id;
            if (lit->getValue() == 20)
              handler = id;
          }
      });
  ast.reset();
  if (!graph) {
    llvm::consumeError(graph.takeError());
    return false;
  }
  unsigned resumes = 0, dispatches = 0;
  for (const auto &block : graph->blocks())
    for (const auto &edge : block.successors) {
      if (edge.continuation == CallContinuation::Unclassified)
        continue;
      if (!expectPair || caller != block.id || !edge.reachable || edge.pruned)
        return false;
      if (edge.continuation == CallContinuation::NextStatement) {
        if (edge.reachable != next)
          return false;
        ++resumes;
      } else {
        bool reachesHandler = false;
        for (const auto &arm : graph->block(*edge.reachable)->successors)
          reachesHandler |= handler && arm.reachable == handler;
        if (!reachesHandler)
          return false;
        ++dispatches;
      }
    }
  return resumes == unsigned(expectPair) && dispatches == unsigned(expectPair);
}

bool exitCase(const char *code, std::multiset<wpgkit::ExitWitness> expected,
              bool conditioned = false) {
  using namespace wpgkit;
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code, {"-std=c++20", "-fexceptions"}, "exit.cpp");
  if (!ast || ast->getDiagnostics().hasErrorOccurred())
    return false;
  FunctionFinder finder;
  finder.TraverseDecl(ast->getASTContext().getTranslationUnitDecl());
  if (!finder.found)
    return false;
  auto graph =
      ClangCFGLifter{}.lift(*finder.found, ast->getASTContext(), FunctionId{1});
  ast.reset();
  if (!graph) {
    llvm::consumeError(graph.takeError());
    return false;
  }
  std::multiset<ExitWitness> actual;
  std::multiset<bool> polarities;
  for (const auto &block : graph->blocks())
    for (const auto &edge : block.successors) {
      if (edge.lastCondition.has_value()) {
        if (!edge.reachable || edge.pruned || block.events.empty() ||
            *edge.lastCondition == (*edge.reachable == graph->exit()))
          return false;
        polarities.insert(*edge.lastCondition);
      }
      if (edge.exitWitness == ExitWitness::Unclassified)
        continue;
      if (edge.reachable != graph->exit() || edge.pruned)
        return false;
      actual.insert(edge.exitWitness);
    }
  return actual == expected &&
         (conditioned ? polarities == std::multiset<bool>{false, true}
                      : polarities.empty());
}

bool checkCallSplit(const char *source, unsigned expected) {
  std::optional<wpgkit::FunctionCFG> graph;
  {
    auto ast = clang::tooling::buildASTFromCodeWithArgs(
        source, {"-std=c++20", "-fexceptions"}, "call_edges.cpp");
    if (!ast || ast->getDiagnostics().hasErrorOccurred())
      return false;
    FunctionFinder finder;
    finder.TraverseDecl(ast->getASTContext().getTranslationUnitDecl());
    if (!finder.found)
      return false;
    auto result = wpgkit::ClangCFGLifter{}.lift(
        *finder.found, ast->getASTContext(), wpgkit::FunctionId{8});
    if (!result) {
      llvm::consumeError(result.takeError());
      return false;
    }
    graph.emplace(std::move(*result));
  }
  unsigned splits = 0;
  for (const auto &block : graph->blocks()) {
    for (const auto &edge : block.successors) {
      if (edge.flow != wpgkit::CFGFlowKind::CallExceptional)
        continue;
      ++splits;
      if (block.successors.size() != 2 || !edge.reachable ||
          block.successors[0].flow != wpgkit::CFGFlowKind::CallNormal ||
          !block.successors[0].reachable || block.terminator)
        return false;
    }
  }
  return splits == expected;
}

} // namespace

int main() {
  using E = wpgkit::ExitWitness;
  if (!exitCase("void sample(bool b){ if(b) throw 1; }",
                {E::ThrowExpression, E::VoidFallthrough}, true))
    return fail("conditional throw and void fallthrough");
  if (!exitCase("void sample(bool b){ if(b) return; }",
                {E::ReturnStatement, E::VoidFallthrough}, true))
    return fail("conditional return and void fallthrough");
  for (const char *code : {"void sample(bool b){ if(!b) throw 1; }",
                           "void sample(int i){ if(i) throw 1; }",
                           "void sample(volatile bool b){ if(b) throw 1; }"})
    if (!exitCase(code, {E::ThrowExpression, E::VoidFallthrough}))
      return fail(code);
  if (!exitCase("int sample(){ return 42; }", {E::ReturnStatement}))
    return fail("explicit return");
  for (const char *code : {"void sample(){}", "void f(); void sample(){ f(); }",
                           "void sample(){ try { throw 1; } catch(...) {} }",
                           "struct G{~G();}; void sample(){ G g; return; }",
                           "void sample(bool b){ if(b) b = false; }"})
    if (!exitCase(code, {}))
      return fail(code);

  if (!continuationCase("void finish(bool); int sample(bool b) { try {"
                        "finish(b); return 10; } catch(int) { return 20; }}",
                        true))
    return fail("direct continuation and typed dispatch");
  for (
      const char *code :
      {"void f(); int sample(){ f(); return 10; }",
       "void f(); void sample(){ try { f(); } catch(...) {} }",
       "int sample(void (*f)()){ try { f(); return 10; } catch(...) {return 20;} }",
       "struct G{~G();}; void f(); int sample(){ try { G g; f(); return 10; } catch(...) {return 20;} }",
       "int sample(bool b){ if(b) return 10; return 20; }"})
    if (!continuationCase(code, false))
      return fail(code);

  if (!checkCallSplit("int dimension(); int sample() { return dimension(); }",
                      1) ||
      !checkCallSplit(
          "int dimension() noexcept; int sample() { return dimension(); }",
          0) ||
      !checkCallSplit(
          "int dimension(); int sample() { try { return dimension(); } catch (...) { return -1; } }",
          1) ||
      !checkCallSplit("int sample(int n) { if (n) return 1; return 0; }", 0) ||
      !checkCallSplit("[[noreturn]] void stop(); int sample() { stop(); }", 0))
    return fail(
        "classify call continuations without dropping EH or ordinary branches");
  std::optional<wpgkit::FunctionCFG> graph;
  {
    auto ast = clang::tooling::buildASTFromCodeWithArgs(
        "struct Guard { ~Guard(); };"
        "int sample(int n) { Guard g; if (n < 0) return n; int sum = 0;"
        "while (n > 0) { if (n & 1) sum += n; else sum -= n; --n; }"
        "if (false) sum = 42; return sum; }",
        {"-std=c++20"}, "owned_cfg.cpp");
    if (!ast)
      return fail("parse C++ fixture");
    FunctionFinder finder;
    finder.TraverseDecl(ast->getASTContext().getTranslationUnitDecl());
    if (!finder.found)
      return fail("find function definition");

    wpgkit::ClangCFGLifter lifter;
    auto invalid =
        lifter.lift(*finder.found, ast->getASTContext(), wpgkit::FunctionId{});
    if (invalid)
      return fail("reject invalid function ID");
    llvm::consumeError(invalid.takeError());

    auto result =
        lifter.lift(*finder.found, ast->getASTContext(), wpgkit::FunctionId{7});
    if (!result) {
      std::cerr << llvm::toString(result.takeError()) << '\n';
      return fail("lift Clang CFG");
    }
    graph.emplace(std::move(*result));
  } // AST and Clang CFG have both been destroyed.

  if (graph->function() != wpgkit::FunctionId{7} ||
      !graph->block(graph->entry()) || !graph->block(graph->exit()) ||
      graph->entry() == graph->exit() || graph->blocks().size() < 5)
    return fail("retain entry, exit and block identity after AST release");
  if (graph->block(wpgkit::BlockId{}) ||
      graph->block(wpgkit::BlockId{graph->blocks().size() + 1}))
    return fail("reject missing block IDs");

  bool branch = false, pruned = false;
  unsigned destructors = 0, exitEdges = 0;
  std::set<std::uint64_t> points;
  for (const auto &block : graph->blocks()) {
    if (graph->block(block.id) != &block)
      return fail("block lookup must preserve ID mapping");
    if (block.terminator && block.successors.size() >= 2)
      branch = true;
    for (const auto &event : block.events) {
      if (event.point.function() != graph->function() ||
          !points.insert(event.point.position()).second)
        return fail("events need unique owned point IDs");
      if (event.kind == wpgkit::CFGEventKind::AutomaticObjectDtor)
        ++destructors;
    }
    for (const auto &edge : block.successors) {
      if (edge.reachable && !graph->block(*edge.reachable))
        return fail("reachable successor target missing");
      if (edge.pruned && !graph->block(*edge.pruned))
        return fail("pruned successor target missing");
      if (edge.pruned)
        pruned = true;
      if (edge.reachable == graph->exit())
        ++exitEdges;
    }
  }
  if (!branch || !hasCycle(*graph) || destructors < 2 || exitEdges < 2 ||
      !pruned)
    return fail(
        "retain branches, loop, early returns, destructors, and pruned edge");
  return 0;
}
