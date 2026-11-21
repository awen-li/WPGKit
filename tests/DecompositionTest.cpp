#include "CallGraphPTA.h"
#include "ClangDataFlow.h"
#include "clang/AST/DeclCXX.h"
#include "clang/Analysis/CFG.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include <cstdlib>
#include <iostream>
#include <set>

using namespace wpgkit;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

void checkHolders(const clang::CFG &cfg, const ClangDataFlow &data,
                  unsigned &holders) {
  std::set<const clang::VarDecl *> seen;
  std::set<std::uint32_t> holderNodes, getterNodes;
  for (const auto *block : cfg)
    for (const auto &element : *block)
      if (const auto statement = element.getAs<clang::CFGStmt>())
        if (const auto *decls =
                llvm::dyn_cast<clang::DeclStmt>(statement->getStmt()))
          for (const auto *decl : decls->decls()) {
            const auto *holder = llvm::dyn_cast<clang::VarDecl>(decl);
            if (!holder || !holder->isImplicit() || !holder->hasInit() ||
                !holder->getType()->isReferenceType())
              continue;
            const auto *call =
                llvm::dyn_cast<clang::CallExpr>(holder->getInit());
            if (!call || !call->getDirectCallee() ||
                call->getDirectCallee()->getNameAsString() != "get")
              continue;
            check(data.variableNode(holder) != NoDataIndex,
                  "implicit holder must own a data node");
            check(data.expressionNode(call) != NoDataIndex,
                  "executed tuple getter must own a data node");
            check(holderNodes.insert(data.variableNode(holder)).second &&
                      getterNodes.insert(data.expressionNode(call)).second,
                  "distinct holders and getters own distinct data nodes");
            check(seen.insert(holder).second, "holder occurs once in CFG");
            ++holders;
          }
}
} // namespace

int main() {
  auto ast = clang::tooling::buildASTFromCodeWithArgs(R"cpp(
    struct Pair { int *first; int *second; };
    namespace std {
      template<class T> struct tuple_size;
      template<> struct tuple_size<Pair> { static constexpr unsigned value=2; };
      template<unsigned I,class T> struct tuple_element;
      template<unsigned I> struct tuple_element<I,Pair> { using type=int*; };
    }
    int effects;
    template<unsigned I> int *&get(Pair &&pair) {
      ++effects;
      if constexpr(I==0) return pair.first;
      else return pair.second;
    }
    int *entry(Pair pair) { auto [a,b]=pair; return a; }
    int *rangeEntry() {
      Pair values[1]{};
      for(auto [a,b]:values) if(a) return b;
      return nullptr;
    }
  )cpp",
                                                      {"-std=c++20"},
                                                      "decomposition.cpp");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse tuple fixture");
  unsigned holders = 0;
  CallGraphSession session(
      nullptr,
      [&](const clang::FunctionDecl &decl, const clang::CFG &cfg, BodyId,
          const ClangDataFlow &data, const LocalDataFlow &) -> CFGFactObserver {
        if (decl.getNameAsString() == "entry" ||
            decl.getNameAsString() == "rangeEntry")
          checkHolders(cfg, data, holders);
        return {};
      });
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = session.finalize({"entry", "rangeEntry"});
  check(bool(result) && holders == 4,
        "four tuple holders retained after AST release");
  unsigned calls = 0;
  for (const auto &call : result->calls) {
    const auto caller = result->metadata.text(result->names.at(call.caller));
    if (caller != "entry" && caller != "rangeEntry")
      continue;
    for (const auto target : call.targets)
      if (result->metadata.text(result->names.at(target)) == "get")
        ++calls;
  }
  check(calls == 4, "each effectful implicit getter retained exactly once");
}
