#pragma once

#include "AnalysisOptions.h"
#include "GraphMetadata.h"
#include "llvm/Support/Error.h"
#include <map>
#include <optional>
#include <set>

namespace clang {
class FunctionDecl;
}

namespace wpgkit {

// Fixed selection requests, matched once per captured body while Clang is
// alive. Resolution after extraction needs no native objects or reparsing.
class RootSelection final {
public:
  explicit RootSelection(const std::vector<AnalysisOptions::RootDefinition> &);
  void capture(const clang::FunctionDecl &, FunctionId);
  llvm::Error validate(const std::vector<std::string> &names) const;
  // nullopt means no exact constraint for this name. An exact constraint never
  // falls back to name selection when no definition matches.
  llvm::Expected<std::optional<std::set<FunctionId>>>
  resolve(std::string_view name) const;

private:
  struct Request {
    TextId file, usr, signature, sourceUnit;
    std::uint64_t begin;
    std::set<FunctionId> matches;
  };

  GraphMetadata metadata_;
  std::map<TextId, std::vector<Request>> requests_;
  bool valid_ = true;
};
} // namespace wpgkit
