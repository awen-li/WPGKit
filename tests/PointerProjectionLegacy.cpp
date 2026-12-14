// Same source compiled against the pinned original and new libraries.
#include "ProjectionFingerprint.h"
#include "clang/Tooling/Tooling.h"
#include <fstream>
#include <iostream>
#include <sstream>

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  std::ifstream file(argv[1]);
  std::stringstream code;
  code << file.rdbuf();
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code.str(), {"-std=c++20"}, "benign.cpp");
  if (!ast || ast->getDiagnostics().hasErrorOccurred())
    return 1;
  wpgkit::CallGraphSession session;
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto result = std::move(session).finalize({"entry"});
  if (!result) {
    std::cerr << llvm::toString(result.takeError());
    return 1;
  }
  std::cout << projection_test::fingerprint(*result,
                                            result->dataFlow->nodes().size())
            << ' ' << result->statistics.pointerConstraints << ' '
            << result->statistics.processedPointerConstraints << ' '
            << result->pointerStorage.nodes << ' '
            << result->pointerStorage.targetRelations << '\n';
}
