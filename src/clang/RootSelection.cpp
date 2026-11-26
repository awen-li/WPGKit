#include "RootSelection.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Index/USRGeneration.h"
#include "llvm/ADT/SmallString.h"
#include <algorithm>
#include <filesystem>

namespace wpgkit {
namespace {
std::string canonical(std::string_view path) {
  if (path.empty())
    return {};
  std::error_code error;
  const auto result = std::filesystem::weakly_canonical(path, error);
  return error ? std::string{} : result.string();
}
} // namespace

RootSelection::RootSelection(
    const std::vector<AnalysisOptions::RootDefinition> &definitions) {
  for (const auto &definition : definitions) {
    const auto file = canonical(definition.file);
    const auto unit = canonical(definition.sourceUnit);
    valid_ &= !definition.name.empty() && !file.empty() &&
              !definition.signature.empty() &&
              (definition.sourceUnit.empty() || !unit.empty());
    requests_[metadata_.intern(definition.name)].push_back(
        {metadata_.intern(file),
         metadata_.intern(definition.usr),
         metadata_.intern(definition.signature),
         metadata_.intern(unit),
         definition.begin,
         {}});
  }
}

void RootSelection::capture(const clang::FunctionDecl &function,
                            FunctionId id) {
  if (requests_.empty() || !valid_)
    return;
  const auto found =
      requests_.find(metadata_.find(function.getQualifiedNameAsString()));
  if (found == requests_.end())
    return;
  const auto &sources = function.getASTContext().getSourceManager();
  const auto begin = sources.getExpansionLoc(function.getBeginLoc());
  if (!begin.isValid())
    return;
  const auto file = canonical(sources.getFilename(begin).str());
  const auto unit = canonical(
      sources.getFilename(sources.getLocForStartOfFile(sources.getMainFileID()))
          .str());
  const auto signature = function.getType().getCanonicalType().getAsString();
  llvm::SmallString<256> usr;
  const bool failed = clang::index::generateUSRForDecl(&function, usr);
  for (auto &request : found->second) {
    if (sources.getFileOffset(begin) != request.begin ||
        metadata_.text(request.file) != file ||
        metadata_.text(request.signature) != signature)
      continue;
    const auto wantedUSR = metadata_.text(request.usr);
    const auto wantedUnit = metadata_.text(request.sourceUnit);
    if ((!wantedUSR.empty() && (failed || usr != wantedUSR)) ||
        (!wantedUnit.empty() && wantedUnit != unit))
      continue;
    request.matches.insert(id);
  }
}

llvm::Error
RootSelection::validate(const std::vector<std::string> &names) const {
  if (!valid_)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "invalid exact root definition request");
  for (const auto &[name, requests] : requests_)
    if (std::none_of(names.begin(), names.end(), [&](const auto &requested) {
          return requested == metadata_.text(name);
        }))
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "exact definition for unrequested root");
  return llvm::Error::success();
}

llvm::Expected<std::optional<std::set<FunctionId>>>
RootSelection::resolve(std::string_view name) const {
  const auto found = requests_.find(metadata_.find(name));
  if (found == requests_.end())
    return std::nullopt;
  std::set<FunctionId> result;
  for (const auto &request : found->second) {
    if (request.matches.size() != 1)
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(), "%s exact root definition: %s",
          request.matches.empty() ? "missing" : "ambiguous",
          std::string(name).c_str());
    result.insert(*request.matches.begin());
  }
  return result;
}
} // namespace wpgkit
