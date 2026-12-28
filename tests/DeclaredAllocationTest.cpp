#include "CallGraphPTA.h"
#include "clang/Tooling/Tooling.h"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
using namespace wpgkit;

namespace {
void check(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

CallGraphResult analyze(ExternalModules models, bool body = false) {
  const std::string code =
      body
          ? "int object; void *custom_alloc(unsigned long n) { return &object; } void *entry(void) { return custom_alloc(8); }"
          : "void *custom_alloc(unsigned long); void *entry(void) { return custom_alloc(8); }";
  auto ast = clang::tooling::buildASTFromCodeWithArgs(code, {"-std=c11"},
                                                      "allocator.c");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse allocation control");
  CallGraphSession session(nullptr, {}, std::move(models),
                           {.retainPointerTargets = true});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = std::move(session).finalize({"entry"});
  if (!result) {
    std::cerr << llvm::toString(result.takeError());
    std::exit(1);
  }
  return std::move(*result);
}

std::size_t count(const CallGraphResult &result) {
  for (std::size_t i = 0; i < result.dataFlow->nodes().size(); ++i)
    if (result.dataFlow->nodes()[i].kind == DataNodeKind::Return) {
      const auto targets = result.pointerTargets(DataNodeId{i + 1});
      check(targets.status != PointerEvidence::Complete,
            "allocation erased scope uncertainty");
      return targets.targets.size();
    }
  throw std::runtime_error("return node missing");
}

ExternalModel model(const CallGraphResult &result) {
  for (const auto &[id, name] : result.names)
    if (result.metadata.text(name) == "custom_alloc") {
      const auto found = result.externalModels.find(id);
      return found == result.externalModels.end() ? ExternalModel::Unknown
                                                  : found->second;
    }
  throw std::runtime_error("allocator missing");
}
} // namespace

int main() {
  const ExternalModules::Allocation contract{"custom_alloc",
                                             "c:@F@custom_alloc", 1};
  const auto absent = analyze({});
  const auto supplied = analyze(ExternalModules({contract}));
  check(count(absent) == 0 && count(supplied) == 1,
        "declared allocator must bind returned storage");
  check(model(supplied) == ExternalModel::DefaultAllocate,
        "reuse existing fresh-result model");
  check(supplied.unknownMemoryEffects, "unrelated effects must stay qualified");
  check(count(analyze(ExternalModules::empty())) == 0,
        "empty catalog fabricated allocation");
  check(count(analyze(ExternalModules({{"custom_alloc", "wrong", 1}}))) == 0,
        "USR mismatch matched");
  check(count(analyze(ExternalModules({{"other", "c:@F@custom_alloc", 1}}))) ==
            0,
        "name mismatch matched");
  check(count(analyze(
            ExternalModules({{"custom_alloc", "c:@F@custom_alloc", 2}}))) == 0,
        "arity mismatch matched");
  check(model(analyze(ExternalModules({contract}), true)) ==
            ExternalModel::DefaultAllocate,
        "explicit allocation contract must bind a body-backed API result");
  bool rejected = false;
  try {
    ExternalModules duplicate({contract, contract});
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  check(rejected, "duplicate contract accepted");
  std::cout
      << "declared allocation, qualification, matching and body override passed\n";
}
