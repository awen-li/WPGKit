#include "ProgramConstruction.h"
#include "ProgramInputSupport.h"
#include "Profiling.h"
#include <atomic>

namespace wpgkit {
// This is an input/session coordinator, not another dependency analysis.
class ProgramConstruction::Construction final {
public:
  Construction(const SourceInventory &inventory,
               const ProgramAnalysisRequest &request, Profiler *profiler,
               FunctionFactObserver observe, ExternalModules models)
      : inventory_(inventory), request_(request), profiler_(profiler),
        session_(profiler, std::move(observe), std::move(models),
                 request.options) {
    for (const auto &command : inventory.commands())
      commands_.emplace(command.Filename, &command);
    for (const auto &definition : inventory.definitions()) {
      if (definition.kind == SourceDefinition::Kind::Function)
        roots_[definition.name].insert(definition.source);
      else
        globals_.insert(definition.source);
      if (!definition.symbol.empty())
        symbols_[definition.symbol].insert(definition.source);
    }
    coverage_.inventoryProvenance = inventory.provenance();
    coverage_.scannedInventory = inventory.scanned();
  }

  llvm::Expected<ProgramSnapshot> run() {
    if (request_.roots.empty())
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "at least one root is required");
    if (request_.mode != ConstructionMode::WholeProgram &&
        request_.mode != ConstructionMode::RootClosure &&
        request_.mode != ConstructionMode::Selective)
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "unsupported construction mode");
    if (auto error = seed())
      return std::move(error);
    while (!pending_.empty()) {
      if (auto error = import())
        return std::move(error);
      // Whole mode already imported every configured command; preserve the
      // existing one-shot lifecycle without constructing a provisional DFG.
      if (request_.mode != ConstructionMode::Selective)
        break;
      auto graph = session_.analyze(request_.roots);
      if (!graph)
        return graph.takeError();
      ++coverage_.provisionalRounds;
      if (request_.expansion.contains(ConstructionDependency::Calls))
        for (const auto symbol : graph->unresolvedLinkedSymbols)
          select(symbols_, graph->metadata.text(symbol));
    }
    auto graph = std::move(session_).finalize(request_.roots);
    if (!graph)
      return graph.takeError();
    finish(*graph);
    // Reject edits during construction as well as stale inventories at entry.
    {
      Profiler::Scope validation(profiler_, "inventory_validation");
      if (auto error = inventory_.validate())
        return std::move(error);
    }
    static std::atomic<std::uint64_t> next{1};
    return ProgramSnapshot{
        next.fetch_add(1),
        std::make_shared<const CallGraphResult>(std::move(*graph)),
        std::move(coverage_)};
  }

private:
  using Index = std::map<std::string, std::set<std::string>>;

  bool select(const Index &index, const std::string &name) {
    auto found = index.find(name);
    if (found == index.end())
      return false;
    for (const auto &source : found->second)
      if (!loaded_.contains(source))
        pending_.insert(source);
    return true;
  }

  llvm::Error seed() {
    for (const auto dependency : request_.expansion)
      if (dependency != ConstructionDependency::Calls &&
          dependency != ConstructionDependency::GlobalDefinitions)
        return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                       "unsupported construction dependency");
    if (request_.mode != ConstructionMode::Selective)
      for (const auto &[source, command] : commands_)
        pending_.insert(source);
    else {
      for (const auto &root : request_.roots)
        select(roots_, root); // Explicit sources may supply an unindexed root.
      if (request_.expansion.contains(
              ConstructionDependency::GlobalDefinitions))
        pending_.insert(globals_.begin(), globals_.end());
    }
    for (const auto &source : request_.sources) {
      auto path = std::filesystem::absolute(source).lexically_normal().string();
      if (!commands_.contains(path))
        return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                       "source has no compilation command: %s",
                                       path.c_str());
      pending_.insert(path);
    }
    for (const auto &symbol : request_.symbols)
      if (!select(symbols_, symbol))
        coverage_.unresolved.insert("requested symbol not indexed: " + symbol);
    return llvm::Error::success();
  }

  llvm::Error import() {
    Profiler::Scope phase(profiler_, "selective_import");
    for (const auto &source : pending_) {
      auto unit = input::parseUnit(*commands_.at(source), profiler_);
      if (!unit)
        return unit.takeError();
      auto &context = (*unit)->getASTContext();
      if (request_.mode == ConstructionMode::RootClosure && commands_.size() == 1)
        session_.addRootUnit(context, request_.roots);
      else
        session_.addUnit(context);
      input::releaseAST(*unit, profiler_);
      loaded_.insert(source);
    }
    pending_.clear();
    return llvm::Error::success();
  }

  void finish(CallGraphResult &graph) {
    for (const auto &[source, command] : commands_)
      (loaded_.contains(source) ? coverage_.loadedSources
                                : coverage_.unloadedSources)
          .push_back(source);
    for (const auto &source : coverage_.loadedSources)
      graph.sourceFiles.push_back(graph.metadata.intern(source));
    for (auto symbol : graph.unresolvedLinkedSymbols)
      coverage_.unresolved.insert("missing definition: " +
                                  graph.metadata.text(symbol));
    for (const auto &call : graph.calls)
      if (call.unresolved)
        coverage_.unresolved.insert("unresolved call: " +
                                    std::to_string(call.id.value()));
    if (!inventory_.scanned() &&
        (request_.mode == ConstructionMode::Selective ||
         !request_.symbols.empty()))
      coverage_.unresolved.insert(
          "supplied definition inventory is unverified and may be incomplete");
    if (!coverage_.unloadedSources.empty())
      graph.limitations.insert(
          graph.metadata.intern("source scope excludes configured inputs"));
    for (const auto &gap : coverage_.unresolved)
      graph.limitations.insert(graph.metadata.intern("construction: " + gap));
    graph.peakRssMiB = input::peakRssMiB();
    graph.currentRssMiB = input::currentRssMiB();
  }

  const SourceInventory &inventory_;
  const ProgramAnalysisRequest &request_;
  Profiler *profiler_;
  CallGraphSession session_;
  std::map<std::string, const clang::tooling::CompileCommand *> commands_;
  Index roots_, symbols_;
  std::set<std::string> globals_, pending_, loaded_;
  ConstructionCoverage coverage_;
};

llvm::Expected<ProgramSnapshot> ProgramConstruction::analyze(
    const SourceInventory &inventory, const ProgramAnalysisRequest &request,
    Profiler *profiler, FunctionFactObserver observe, ExternalModules models) {
  Profiler::Scope phase(profiler, "program_construction");
  {
    Profiler::Scope validation(profiler, "inventory_validation");
    if (auto error = inventory.validate())
      return std::move(error);
  }
  return Construction(inventory, request, profiler, std::move(observe),
                      std::move(models))
      .run();
}
} // namespace wpgkit
