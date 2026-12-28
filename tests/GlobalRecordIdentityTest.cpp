#include "CallGraphPTA.h"
#include "clang/Tooling/Tooling.h"
#include <cstdlib>
#include <iostream>

using namespace wpgkit;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}
} // namespace

int main() {
  const auto code = R"c(
    typedef void (*Callback)(void *);
    struct Type { Callback cb; };
    void callback(void *p) { (void)p; }
    struct Type first_record = {callback};
    struct Type second_record = {callback};
    void entry(void) {
      first_record.cb(&first_record);
      second_record.cb(&second_record);
    }
  )c";
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code, {"-std=c11"}, "global-record.c");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(), "parse global record");
  AnalysisOptions options;
  options.fieldSensitive = true;
  options.retainPointerTargets = true;
  options.retainCallableTargets = true;
  CallGraphSession session(nullptr, {}, ExternalModules{}, options);
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = session.finalize({"entry"});
  check(bool(result) && result->dataFlow, "finalize global record");

  std::vector<DataNodeId> initializers;
  for (std::size_t index = 0; index < result->dataFlow->nodes().size(); ++index) {
    const auto &node = result->dataFlow->nodes()[index];
    if (node.kind != DataNodeKind::Memory)
      continue;
    for (const auto &[identity, initializer] :
         result->dataFlow->recordFields(
             DataNodeId{static_cast<std::uint32_t>(index + 1)})) {
      if (identity == "cb")
        initializers.push_back(initializer);
    }
  }
  check(initializers.size() >= 2, "global record fields were not published");
  for (const auto initializer : initializers)
    check(result->dataFlow->callableTargets(initializer).size() == 1,
          "global initializer lost its callable target");
}
