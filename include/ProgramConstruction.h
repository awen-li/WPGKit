#pragma once

#include "CallGraphPTA.h"
#include "clang/Tooling/CompilationDatabase.h"
#include <cstdint>

namespace wpgkit {

struct SourceDefinition {
  enum class Kind { Function, Global };
  Kind kind = Kind::Function;
  std::string name;   // Exact qualified source name, for root selection.
  std::string symbol; // Exact linker name, empty for non-linkable definitions.
  std::string source; // Containing compilation unit, not the defining header.
  std::string file;   // Definition spelling location, if supplied by the index.
  std::uint64_t offset = 0;
};

// Immutable, reusable build inventory. No ASTs or graph facts are retained.
class SourceInventory final {
public:
  // Optional sources restrict the configured universe (relative to directory).
  // Empty selects all commands. Missing/ambiguous selected commands are errors.
  // Imported metadata is explicitly unverified and may be incomplete. Empty
  // definitions still permit whole loading and explicit source selection.
  // Explicit symbol requests rely on this metadata even in whole mode, and
  // therefore retain an unverified-index gap until a scanned index is used.
  static llvm::Expected<SourceInventory>
  fromDatabase(const std::string &directory, std::string provenance,
               std::vector<SourceDefinition> definitions = {},
               const std::vector<std::string> &sources = {});
  // One-time parsing cost, separately profiled as inventory_scan. Captures
  // concrete definitions visible under these commands, not all possible builds.
  static llvm::Expected<SourceInventory>
  scan(const std::string &directory, std::string provenance,
       Profiler *profiler = nullptr,
       const std::vector<std::string> &sources = {});

  const std::vector<clang::tooling::CompileCommand> &commands() const;
  const std::vector<SourceDefinition> &definitions() const;
  const std::string &provenance() const;
  bool scanned() const;
  // Checks recorded compdb/source/header contents. Toolchain, environment and
  // generated filesystem namespace must remain stable by caller contract.
  llvm::Error validate() const;

private:
  struct Data;
  explicit SourceInventory(std::shared_ptr<const Data> data);
  std::shared_ptr<const Data> data_;
};

// RootClosure narrows CFG and local fact extraction within a single command.
// All declarations and global initializers are still indexed. Multiple commands
// use whole-program import so later units can introduce callers or overrides.
enum class ConstructionMode { WholeProgram, Selective, RootClosure };
enum class ConstructionDependency { Calls, GlobalDefinitions };

struct ProgramAnalysisRequest {
  ConstructionMode mode = ConstructionMode::WholeProgram;
  std::vector<std::string> roots;
  std::vector<std::string>
      sources; // Explicit units, in addition to root seeds.
  std::vector<std::string> symbols; // Explicit external linker definitions.
  std::set<ConstructionDependency> expansion{ConstructionDependency::Calls};
  AnalysisOptions options;
};

struct ConstructionCoverage {
  std::string inventoryProvenance;
  bool scannedInventory = false;
  std::vector<std::string> loadedSources;
  std::vector<std::string> unloadedSources;
  std::set<std::string> unresolved;
  std::size_t provisionalRounds = 0;

  // Never a whole-program/link-closure claim. Also consult graph limitations.
  bool requestedInputsResolved() const {
    return unresolved.empty();
  }
};

struct ProgramSnapshot {
  std::uint64_t identity =
      0; // Unique within this process, not a persistent ID.
  std::shared_ptr<const CallGraphResult> graph;
  ConstructionCoverage coverage;
};

class ProgramConstruction final {
  class Construction;

public:
  // Each request creates its own session. Published graphs are never resumed
  // or mutated. The profiler is borrowed only during this synchronous call.
  static llvm::Expected<ProgramSnapshot>
  analyze(const SourceInventory &inventory,
          const ProgramAnalysisRequest &request, Profiler *profiler = nullptr,
          FunctionFactObserver observe = {}, ExternalModules models = {});
};

} // namespace wpgkit
