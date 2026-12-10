#pragma once

#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/CompilationDatabase.h"
#include "llvm/Support/Error.h"
#include <filesystem>

namespace wpgkit {
class Profiler;

namespace input {
std::string resolved(const std::filesystem::path &, const std::string &);
llvm::Expected<std::unique_ptr<clang::tooling::CompilationDatabase>>
loadDatabase(const std::string &directory);
llvm::Expected<std::unique_ptr<clang::ASTUnit>>
parseUnit(const clang::tooling::CompileCommand &, Profiler *);
void releaseAST(std::unique_ptr<clang::ASTUnit> &, Profiler *);
std::size_t peakRssMiB();
std::size_t currentRssMiB();
} // namespace input
} // namespace wpgkit
