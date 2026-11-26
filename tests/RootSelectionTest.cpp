#include "CallGraphPTA.h"
#include "clang/AST/Decl.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Index/USRGeneration.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/SmallString.h"
#include <cstdlib>
#include <iostream>

using namespace wpgkit;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(EXIT_FAILURE);
  }
}

auto parse(const std::string &code, const char *file) {
  auto ast =
      clang::tooling::buildASTFromCodeWithArgs(code, {"-std=c++20"}, file);
  check(bool(ast), "parse source fixture");
  return ast;
}

AnalysisOptions::RootDefinition request(const clang::FunctionDecl &function) {
  const auto &sources = function.getASTContext().getSourceManager();
  const auto begin = sources.getExpansionLoc(function.getBeginLoc());
  llvm::SmallString<256> usr;
  check(!clang::index::generateUSRForDecl(&function, usr), "native USR exists");
  return {function.getQualifiedNameAsString(),
          sources.getFilename(begin).str(),
          usr.str().str(),
          function.getType().getCanonicalType().getAsString(),
          sources.getFileOffset(begin),
          {}};
}

std::vector<AnalysisOptions::RootDefinition> requests(clang::ASTUnit &ast,
                                                      const char *name) {
  std::vector<AnalysisOptions::RootDefinition> result;
  for (const auto *decl : ast.getASTContext().getTranslationUnitDecl()->decls())
    if (const auto *function = llvm::dyn_cast<clang::FunctionDecl>(decl);
        function && function->getQualifiedNameAsString() == name)
      result.push_back(request(*function));
  return result;
}

void overloadsAndFailures() {
  const std::string source = "int shape(int n) { return n + 1; }\n"
                             "long shape(long n) { return n + 2; }\n";
  auto ast = parse(source, "shape.cpp");
  const auto definitions = requests(*ast, "shape");
  check(definitions.size() == 2, "two overloaded definitions");
  for (unsigned mode = 0; mode < 10; ++mode) {
    AnalysisOptions options;
    if (mode)
      options.rootDefinitions = {definitions.front()};
    if (mode == 2)
      options.rootDefinitions = definitions;
    if (mode == 3)
      ++options.rootDefinitions.front().begin;
    if (mode == 4)
      options.rootDefinitions.front().usr += "wrong";
    if (mode == 5)
      options.rootDefinitions.front().signature = "void ()";
    if (mode == 6)
      options.rootDefinitions.front().file = "other.cpp";
    if (mode == 7)
      options.rootDefinitions.front().sourceUnit = "other.cpp";
    if (mode == 8)
      options.rootDefinitions.front().name = "unrequested";
    if (mode == 9) {
      options.rootDefinitions.push_back(definitions.back());
      ++options.rootDefinitions.back().begin;
    }
    CallGraphSession session{nullptr, {}, {}, options};
    session.addUnit(ast->getASTContext());
    auto result = session.finalize({"shape"});
    const bool accepted = mode == 1 || mode == 2;
    check(bool(result) == accepted,
          "only matching exact requests select roots");
    if (!result) {
      llvm::consumeError(result.takeError());
      continue;
    }
    check(result->reachable.size() == (mode == 2 ? 2 : 1),
          "explicit overload union preserves requested definitions");
    check(result->cfgs.size() == 2, "selection does not filter body capture");
    if (mode == 1)
      check(result->cfgs.front()->function == *result->reachable.begin(),
            "the selected source definition is activated");
  }
}

void afterReleaseAndImports() {
  auto ast = parse("int helper(int); int shape(int n) { return helper(n); }",
                   "entry.cpp");
  AnalysisOptions options;
  options.rootDefinitions = requests(*ast, "shape");
  CallGraphSession session{nullptr, {}, {}, options};
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto before = session.analyze({"shape"});
  check(bool(before) && !before->closedWithinInputs(),
        "exact selection survives AST release and retains missing callee");
  ast = parse("int helper(int n) { return n + 3; }", "helper.cpp");
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto after = session.finalize({"shape"});
  check(bool(after) && after->closedWithinInputs(),
        "late helper resolves through the same selected root");
  check(after->reachable.size() == 2 &&
            after->cfgs.front() == before->cfgs.front(),
        "source root and immutable topology remain stable");
  auto repeated = session.finalize({"shape"});
  check(bool(repeated) && repeated->statistics == after->statistics,
        "repeated exact selection does not restart solving");
}

void localUnits() {
  auto first = parse("static int shape(int n) { return n; }", "a.cpp");
  auto second = parse("static int shape(int n) { return n; }", "b.cpp");
  AnalysisOptions options;
  options.rootDefinitions = requests(*second, "shape");
  options.rootDefinitions.front().sourceUnit = "b.cpp";
  CallGraphSession session{nullptr, {}, {}, options};
  session.addUnit(first->getASTContext());
  session.addUnit(second->getASTContext());
  first.reset();
  second.reset();
  auto result = session.finalize({"shape"});
  check(bool(result) && result->reachable.size() == 1 &&
            result->cfgs.size() == 2,
        "file-local definitions remain distinct");
  check(result->cfgs.back()->function == *result->reachable.begin(),
        "source-unit constraint selects the requested local body");
}

void ambiguousExactDefinition() {
  const char *source = "static int shape(int n) { return n; }";
  auto ast = parse(source, "same.cpp");
  AnalysisOptions options;
  options.rootDefinitions = requests(*ast, "shape");
  CallGraphSession session{nullptr, {}, {}, options};
  session.addUnit(ast->getASTContext());
  ast.reset();
  ast = parse(source, "same.cpp");
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = session.finalize({"shape"});
  check(!result, "same native identity in two local units is still ambiguous");
  check(llvm::toString(result.takeError()).find("ambiguous exact") !=
            std::string::npos,
        "exact-selection ambiguity has its own failure");
}
} // namespace

int main() {
  overloadsAndFailures();
  afterReleaseAndImports();
  localUnits();
  ambiguousExactDefinition();
  return EXIT_SUCCESS;
}
