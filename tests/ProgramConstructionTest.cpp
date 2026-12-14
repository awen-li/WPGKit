#include "ProgramConstruction.h"
#include "DataFlowGraph.h"
#include "InterCFG.h"
#include "Profiling.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace wpgkit;
namespace fs = std::filesystem;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

template <class T> T take(llvm::Expected<T> value) {
  if (!value) {
    std::cerr << llvm::toString(value.takeError()) << '\n';
    std::exit(1);
  }
  return std::move(*value);
}

template <class T>
void fails(llvm::Expected<T> value, const std::string &part) {
  check(!value, "expected rejected request");
  auto text = llvm::toString(value.takeError());
  if (text.find(part) == std::string::npos) {
    std::cerr << "expected " << part << " in: " << text << '\n';
    std::exit(1);
  }
}

struct Fixture {
  fs::path directory;
  std::vector<std::string> sources;
  std::string compiler;

  Fixture(fs::path path, std::string clang) : directory(path), compiler(clang) {
    fs::create_directories(directory);
  }

  std::string file(const std::string &name, const std::string &code) {
    auto path = (directory / name).string();
    std::ofstream(path) << code;
    return path;
  }

  std::string unit(const std::string &name, const std::string &code) {
    auto path = file(name, code);
    sources.push_back(path);
    return path;
  }

  void database() const {
    llvm::json::Array entries;
    for (const auto &path : sources)
      entries.push_back(llvm::json::Object{
          {"directory", directory.string()},
          {"file", path},
          {"arguments",
           llvm::json::Array{compiler, "-c", path, "-o", path + ".o"}}});
    std::string text;
    llvm::raw_string_ostream out(text);
    out << llvm::json::Value(std::move(entries));
    std::ofstream(directory / "compile_commands.json") << text;
  }

  SourceInventory scan(Profiler *profiler = nullptr) const {
    return take(
        SourceInventory::scan(directory.string(), "fixture-v1", profiler));
  }

  SourceInventory
  supplied(std::vector<SourceDefinition> definitions = {}) const {
    return take(SourceInventory::fromDatabase(directory.string(), "fixture-v1",
                                              std::move(definitions)));
  }
};

std::string function(const CallGraphResult &g, FunctionId f) {
  return f.isValid() ? g.metadata.text(g.usrs.at(f)) : "none";
}

std::string position(const CallGraphResult &g, CFGPosition p) {
  const auto *cfg = g.cfg(p.body);
  return (cfg ? function(g, cfg->function) : "global") + ":" +
         std::to_string(p.block.value()) + ":" + std::to_string(p.offset);
}

std::string connection(const CallGraphResult &g, CallConnectionId id) {
  const auto *c = g.interCFG->connection(id);
  return c ? position(g, c->source) + ">" +
                 function(g, g.cfg(c->callee)->function)
           : "none";
}

// Normalize graph IDs by source/function identity. Pointer object slots remain
// exact for these fixtures, whose relevant input order is held constant.
void cfgFacts(const CallGraphResult &g, std::multiset<std::string> &out) {
  for (const auto &body : g.cfgs) {
    if (!g.reachable.contains(body->function))
      continue;
    out.insert("cfg-boundary:" + function(g, body->function) + ":" +
               std::to_string(body->graph->entry().value()) + ":" +
               std::to_string(body->graph->exit().value()));
    for (const auto &block : body->graph->blocks()) {
      auto row = "cfg:" + function(g, body->function) + ":" +
                 std::to_string(block.id.value());
      row += ":term" +
             std::to_string(block.terminator ? int(*block.terminator) : -1);
      for (const auto &event : block.events)
        row += ":event" + std::to_string(int(event.kind));
      for (const auto &edge : block.successors)
        row += ":edge" +
               std::to_string(edge.reachable ? edge.reachable->value() : 0) +
               "/" + std::to_string(edge.pruned ? edge.pruned->value() : 0);
      out.insert(row);
    }
  }
}

std::multiset<std::string> normalized(const CallGraphResult &g) {
  std::multiset<std::string> out;
  out.insert("unknown:" + std::to_string(g.unknownMemoryEffects));
  out.insert("final:" + std::to_string(g.finalized));
  for (const auto f : g.reachable)
    out.insert("reachable:" + function(g, f));
  for (const auto &s : g.calls) {
    auto row = "call:" + function(g, s.caller) + ":" +
               g.metadata.format(g.locations.at(s.id)) + ":" +
               std::to_string(s.unresolved) + ":" +
               std::to_string(s.externalEffects.effects);
    std::set<std::string> targets;
    for (auto f : s.targets)
      targets.insert(function(g, f));
    for (const auto &target : targets)
      row += ":" + target;
    out.insert(row);
  }
  for (auto s : g.unresolvedLinkedSymbols)
    out.insert("symbol:" + g.metadata.text(s));
  for (auto f : g.unresolvedBodies)
    out.insert("body:" + function(g, f));
  for (auto gap : g.limitations) {
    const auto text = g.metadata.text(gap);
    if (!text.starts_with("construction:") &&
        text != "source scope excludes configured inputs")
      out.insert("gap:" + text);
  }
  cfgFacts(g, out);
  const auto node = [&](const DataNode &n) {
    return position(g, n.position) + ":" + std::to_string(int(n.kind)) + ":" +
           std::to_string(n.slot) + ":" + std::to_string(n.uniqueStorage);
  };
  for (const auto &n : g.dataFlow->nodes())
    out.insert("node:" + node(n));
  for (const auto &e : g.dataFlow->edges())
    out.insert("dfg:" + node(*g.dataFlow->node(e.source)) + ">" +
               node(*g.dataFlow->node(e.target)) + ":" +
               std::to_string(int(e.kind)) + ":" + connection(g, e.connection));
  for (const auto &gap : g.dataFlow->gaps())
    out.insert("dfg-gap:" + position(g, gap.position) + ":" +
               std::to_string(int(gap.kind)));
  for (const auto &c : g.interCFG->connections())
    out.insert("connection:" + position(g, c.source) + ">" +
               function(g, g.cfg(c.callee)->function));
  for (const auto &s : g.interCFG->summaries())
    out.insert("summary:" + position(g, s.source) + ":" +
               std::to_string(s.effects.effects));
  return out;
}

void equivalent(const CallGraphResult &a, const CallGraphResult &b) {
  auto left = normalized(a), right = normalized(b);
  if (left != right) {
    for (const auto &line : left)
      if (!right.contains(line))
        std::cerr << "left: " << line << '\n';
    for (const auto &line : right)
      if (!left.contains(line))
        std::cerr << "right: " << line << '\n';
    check(false, "normalized program graphs differ");
  }
}

bool edge(const CallGraphResult &g, const std::string &from,
          const std::string &to) {
  for (const auto &call : g.calls)
    if (g.metadata.text(g.names.at(call.caller)) == from)
      for (const auto target : call.targets)
        if (g.metadata.text(g.names.at(target)) == to)
          return true;
  return false;
}

ProgramAnalysisRequest selective() {
  return {.mode = ConstructionMode::Selective, .roots = {"entry"}};
}

std::uint64_t parses(const Profiler &p) {
  for (const auto &s : p.statistics())
    if (s.component == "ast_parse")
      return s.invocations;
  return 0;
}

void chain(Fixture &f) {
  f.file("decl.h", "extern int leaf(int*); extern int helper(int*);\n");
  f.unit(
      "a.c",
      "#include \"decl.h\"\nint entry(void) { int x=7; return helper(&x); }\n");
  f.unit("b.c",
         "#include \"decl.h\"\nint helper(int *p) { return leaf(p); }\n");
  f.unit("c.c", "int leaf(int *p) { *p=42; return *p; }\n");
  f.unit("z.c", "void unrelated(void) {}\n");
  f.database();
  Profiler indexProfile;
  auto inventory = f.scan(&indexProfile);
  check(parses(indexProfile) == 4 && inventory.scanned(), "scan cost explicit");
  Profiler profile;
  auto request = selective();
  auto result =
      take(ProgramConstruction::analyze(inventory, request, &profile));
  check(result.coverage.loadedSources.size() == 3 && parses(profile) == 3 &&
            result.coverage.provisionalRounds == 3 &&
            result.coverage.unloadedSources.size() == 1,
        "three imports, no irrelevant parse, transitive expansion");
  check(result.coverage.requestedInputsResolved() &&
            result.graph->hasLimitation(
                "source scope excludes configured inputs"),
        "scope boundary preserved");
  check(edge(*result.graph, "entry", "helper") &&
            edge(*result.graph, "helper", "leaf"),
        "cross-file chain");
  auto wholeRequest = request;
  wholeRequest.mode = ConstructionMode::WholeProgram;
  auto whole = take(ProgramConstruction::analyze(inventory, wholeRequest));
  auto old =
      take(CallGraphPTA::runFiles(f.sources, f.directory.string(), {"entry"}));
  equivalent(*result.graph, *whole.graph);
  equivalent(*whole.graph, old);
  auto compdbOnly =
      take(ProgramConstruction::analyze(f.supplied(), wholeRequest));
  equivalent(*compdbOnly.graph, old);
  check(compdbOnly.coverage.requestedInputsResolved() &&
            compdbOnly.graph->closedWithinInputs(),
        "whole mode needs no symbol index to establish supplied-input closure");
  check(result.graph->statistics.pointerConstraints ==
                whole.graph->statistics.pointerConstraints &&
            result.graph->statistics.activatedBodies == 3,
        "no solver replay");
  auto before = normalized(*result.graph);
  request.sources = {f.sources.back(), f.sources.back()};
  auto expanded = take(ProgramConstruction::analyze(inventory, request));
  check(expanded.identity != result.identity &&
            expanded.coverage.loadedSources.size() == 4 &&
            before == normalized(*result.graph),
        "new snapshot, dedup and immutable predecessor");
  request = selective();
  request.expansion.clear();
  auto limited = take(ProgramConstruction::analyze(inventory, request));
  check(limited.coverage.loadedSources.size() == 1 &&
            !limited.coverage.requestedInputsResolved() &&
            limited.graph->unknownMemoryEffects,
        "disabled expansion stays unknown");
  f.file("decl.h",
         "extern int leaf(int*); extern int helper(int*);\n// changed\n");
  fails(ProgramConstruction::analyze(inventory, request),
        "stale source inventory");
  auto newInventory = f.scan();
  f.file("a.c", "int entry(void) { return 1; }\n");
  fails(ProgramConstruction::analyze(newInventory, request),
        "stale source inventory");
}

void callback(Fixture &f) {
  f.unit("a.cpp", "extern void (*callback)(); void entry() { callback(); }\n");
  f.unit("b.cpp", "extern void target(); void (*callback)() = target;\n");
  f.unit("c.cpp", "void target() {}\n");
  f.unit("z.cpp", "void irrelevant() {}\n");
  f.database();
  auto inventory = f.scan();
  auto request = selective();
  auto missing = take(ProgramConstruction::analyze(inventory, request));
  check(!missing.coverage.requestedInputsResolved() &&
            missing.coverage.loadedSources.size() == 1,
        "absent callback target not treated as empty closure");
  request.expansion.insert(ConstructionDependency::GlobalDefinitions);
  auto result = take(ProgramConstruction::analyze(inventory, request));
  check(result.coverage.loadedSources.size() == 3 &&
            edge(*result.graph, "entry", "target"),
        "global initializer and indirect target imported");
  auto wholeRequest = request;
  wholeRequest.mode = ConstructionMode::WholeProgram;
  auto whole = take(ProgramConstruction::analyze(inventory, wholeRequest));
  equivalent(*result.graph, *whole.graph);
  auto supplied = f.supplied(inventory.definitions());
  auto imported = take(ProgramConstruction::analyze(supplied, request));
  equivalent(*result.graph, *imported.graph);
  check(!imported.coverage.scannedInventory &&
            !imported.coverage.requestedInputsResolved(),
        "supplied global index works while retaining unverified coverage");
  check(result.graph->dataFlow->nodes().size() > 0 &&
            result.graph->interCFG->connections().size() == 1,
        "owned dataflow and inter-CFG after AST destruction");
}

void boundaries(Fixture &f) {
  auto a = f.unit(
      "a.c", "extern void missing(void); void entry(void) { missing(); }\n");
  f.unit("z.c", "this file is deliberately invalid\n");
  f.database();
  auto inventory =
      f.supplied({{SourceDefinition::Kind::Function, "entry", "entry", a}});
  auto request = selective();
  Profiler profile;
  auto result =
      take(ProgramConstruction::analyze(inventory, request, &profile));
  check(parses(profile) == 1 &&
            result.graph->unresolvedLinkedSymbols.size() == 1 &&
            !result.coverage.scannedInventory &&
            result.coverage.unresolved.size() >= 2 &&
            !result.graph->closedWithinInputs(),
        "invalid irrelevant input skipped, index and body gaps retained");
  check(
      result.coverage.unresolved.contains(
          "supplied definition inventory is unverified and may be incomplete"),
      "imported inventory does not assert complete coverage");
  auto misleading =
      f.supplied({{SourceDefinition::Kind::Function, "entry", "entry", a},
                  {SourceDefinition::Kind::Function, "missing", "missing", a}});
  Profiler noProgress;
  auto stalled =
      take(ProgramConstruction::analyze(misleading, selective(), &noProgress));
  check(parses(noProgress) == 1 && !stalled.coverage.requestedInputsResolved(),
        "an indexed but unavailable body does not cause repeated imports");
  request.symbols = {"missing_explicit"};
  auto explicitGap = take(ProgramConstruction::analyze(inventory, request));
  check(explicitGap.coverage.unresolved.contains(
            "requested symbol not indexed: missing_explicit"),
        "explicit symbol missing remains visible");
  request.mode = ConstructionMode::WholeProgram;
  fails(ProgramConstruction::analyze(inventory, request), "parsing failed");
  request = selective();
  request.sources = {(f.directory / "absent.c").string()};
  fails(ProgramConstruction::analyze(inventory, request),
        "no compilation command");
  request = selective();
  request.roots.clear();
  fails(ProgramConstruction::analyze(inventory, request), "root");
  request = selective();
  request.expansion.insert(static_cast<ConstructionDependency>(999));
  fails(ProgramConstruction::analyze(inventory, request),
        "unsupported construction dependency");
  request = selective();
  request.mode = static_cast<ConstructionMode>(999);
  fails(ProgramConstruction::analyze(inventory, request),
        "unsupported construction mode");
  fails(SourceInventory::fromDatabase(f.directory.string(), "", {}),
        "provenance");
  fails(SourceInventory::fromDatabase(
            f.directory.string(), "test",
            {{SourceDefinition::Kind::Function, "bad", "bad", "none.c"}}),
        "invalid definition");
  f.sources.push_back(a);
  f.database();
  fails(ProgramConstruction::analyze(inventory, selective()),
        "stale source inventory");
  fails(SourceInventory::fromDatabase(f.directory.string(), "test"),
        "ambiguous compilation command");
}

void conflicts(Fixture &f) {
  f.unit("a.cpp", "int helper(); int entry() { return helper(); }\n");
  f.unit("b.cpp", "int helper() { return 1; }\n");
  f.unit("c.cpp", "int helper() { return 2; }\n");
  f.database();
  auto inventory = f.scan();
  auto result = take(ProgramConstruction::analyze(inventory, selective()));
  check(result.coverage.loadedSources.size() == 3 &&
            result.graph->hasLimitation("conflicting function definitions"),
        "ambiguous symbol loads all candidates, conflict remains open");
  auto roots = selective();
  roots.roots = {"helper"};
  auto multiple = ProgramConstruction::analyze(inventory, roots);
  if (multiple)
    check(!multiple->graph->closedWithinInputs(),
          "conflicting roots not silently resolved");
  else
    llvm::consumeError(multiple.takeError());
}

void overloads(Fixture &f) {
  f.file("decl.h", "namespace api { int helper(int); int helper(double); }\n");
  f.unit("a.cpp",
         "#include \"decl.h\"\nint entry() { return api::helper(3); }\n");
  f.unit("b.cpp", "namespace api { int helper(int x) { return x; } }\n");
  f.unit("z.cpp", "namespace api { int helper(double x) { return 7; } }\n");
  f.database();
  auto inventory = f.scan();
  std::set<std::string> symbols;
  for (const auto &definition : inventory.definitions()) {
    check(!definition.file.empty(), "scan preserves definition location");
    if (definition.name == "api::helper")
      symbols.insert(definition.symbol);
  }
  check(symbols.size() == 2, "overload linker identities are distinct");
  auto request = selective();
  auto result = take(ProgramConstruction::analyze(inventory, request));
  check(result.coverage.loadedSources.size() == 2 &&
            result.coverage.unloadedSources.front() == f.sources.back(),
        "exact linker identity does not import unrelated overload");
  auto oneShot = take(CallGraphPTA::runFiles({f.sources[0], f.sources[1]},
                                             f.directory.string(), {"entry"}));
  equivalent(*result.graph, oneShot);
  request.symbols = {"_ZN3api6helperEd"};
  auto explicitSymbol = take(ProgramConstruction::analyze(inventory, request));
  check(explicitSymbol.coverage.loadedSources.size() == 3,
        "client symbol request expands beyond call graph");
  auto supplied = f.supplied();
  request = selective();
  request.sources = {f.sources[0], f.sources[1]};
  auto explicitUnits = take(ProgramConstruction::analyze(supplied, request));
  check(explicitUnits.coverage.loadedSources.size() == 2 &&
            !explicitUnits.coverage.requestedInputsResolved(),
        "explicit sources work without pretending compdb is a symbol index");
  request.roots = {"absent_root"};
  auto absent = ProgramConstruction::analyze(inventory, request);
  check(!absent, "missing root must not publish empty success");
  llvm::consumeError(absent.takeError());
  f.file("b.cpp", "invalid generated source\n");
  fails(ProgramConstruction::analyze(inventory, selective()),
        "stale source inventory");
}

void inventoryControls(Fixture &f) {
  f.file("decl.h", "struct Box { Box(); ~Box(); };\n");
  auto source = f.unit("a.cpp", R"cpp(
    #include "decl.h"
    static int local_value = 1;
    static int local() { return local_value; }
    template<class T> T identity(T value) { return value; }
    template<class T> T global_value = T{};
    template<class T> int constant = 1;
    template<class T> int constant<T*> = 2;
    Box::Box() {} Box::~Box() {}
    int entry() { Box b; return identity(local()) + global_value<int> + constant<int*>; }
  )cpp");
  f.database();
  auto inventory = f.scan();
  bool localFound = false, instantiated = false;
  std::size_t globalSpecializations = 0, constantSpecializations = 0;
  std::set<std::string> constructors;
  for (const auto &definition : inventory.definitions()) {
    if (definition.name == "local") {
      localFound = true;
      check(definition.symbol.empty(),
            "file-local definition is not external linkage");
    }
    if (definition.name == "identity")
      instantiated = true;
    if (definition.name == "global_value")
      ++globalSpecializations;
    if (definition.name == "constant")
      ++constantSpecializations;
    if (definition.name == "Box::Box")
      constructors.insert(definition.symbol);
  }
  check(localFound && instantiated && constructors.size() >= 2,
        "internal, template and ABI constructor definitions indexed");
  if (globalSpecializations != 1 || constantSpecializations != 1)
    for (const auto &definition : inventory.definitions())
      std::cerr << "indexed: " << definition.name << " " << definition.symbol
                << '\n';
  check(globalSpecializations == 1 && constantSpecializations == 1,
        "only concrete variable template specialization is indexed");
  auto result = take(ProgramConstruction::analyze(inventory, selective()));
  check(result.graph->finalized, "C++ inventory feeds unchanged engine");
  auto missing = selective();
  missing.roots = {"not_indexed"};
  auto absent = ProgramConstruction::analyze(inventory, missing);
  check(!absent, "no initial roots cannot finalize as success");
  llvm::consumeError(absent.takeError());
  fails(SourceInventory::scan((f.directory / "none").string(), "test"),
        "cannot load compilation database");
  fails(SourceInventory::fromDatabase(
            f.directory.string(), "test",
            {{SourceDefinition::Kind::Function, "", "bad", source}}),
        "invalid definition");
  fails(SourceInventory::fromDatabase(
            f.directory.string(), "test",
            {{static_cast<SourceDefinition::Kind>(999), "bad", "bad", source}}),
        "invalid definition");
  const FunctionFactObserver editDuringImport =
      [&](const clang::FunctionDecl &, const clang::CFG &, BodyId,
          const ClangDataFlow &, const LocalDataFlow &) -> CFGFactObserver {
    f.file("decl.h",
           "struct Box { Box(); ~Box(); };\n// edited during construction\n");
    return {};
  };
  fails(ProgramConstruction::analyze(inventory, selective(), nullptr,
                                     editDuringImport),
        "stale source inventory");
  auto current = f.scan();
  fs::rename(f.directory / "decl.h", f.directory / "decl.saved");
  fails(ProgramConstruction::analyze(current, selective()),
        "cannot read inventory input");
  fs::rename(f.directory / "decl.saved", f.directory / "decl.h");
  f.file("a.cpp", "invalid source\n");
  fails(SourceInventory::scan(f.directory.string(), "test"), "parsing failed");
  f.sources.clear();
  f.database();
  fails(SourceInventory::fromDatabase(f.directory.string(), "test"),
        "no compilation commands");
}

void modeledBody(Fixture &f) {
  f.unit("a.c", R"c(
    #include <string.h>
    char *entry(char *input) { char *save; return strtok_r(input, " ", &save); }
  )c");
  f.unit("b.c", R"c(
    #include <string.h>
    void supplied_effect(void) {}
    char *strtok_r(char *input, const char *separator, char **saved) {
      supplied_effect(); *saved = input; return input;
    }
  )c");
  f.database();
  auto inventory = f.scan();
  auto result = take(ProgramConstruction::analyze(inventory, selective()));
  check(result.coverage.loadedSources.size() == 2 &&
            edge(*result.graph, "strtok_r", "supplied_effect") &&
            result.graph->statistics.modeledCalls == 0,
        "available body overrides external summary before finalization");
  auto whole =
      take(ProgramConstruction::analyze(inventory, {.roots = {"entry"}}));
  equivalent(*result.graph, *whole.graph);
  auto emptyModels = take(ProgramConstruction::analyze(
      inventory, selective(), nullptr, {}, ExternalModules::empty()));
  equivalent(*result.graph, *emptyModels.graph);
  auto owned = [&] {
    auto temporaryInventory = f.scan();
    return take(ProgramConstruction::analyze(temporaryInventory, selective()));
  }();
  equivalent(*result.graph, *owned.graph);
}

void symbolRequests(Fixture &f) {
  const auto source = f.unit("a.c", "void entry(void) {}\n");
  f.database();
  auto scanned = f.scan();
  ProgramAnalysisRequest request{.roots = {"entry"}, .symbols = {"entry"}};
  auto verified = take(ProgramConstruction::analyze(scanned, request));
  check(verified.coverage.requestedInputsResolved(),
        "scanned explicit symbol resolves in whole mode");
  auto ordinary =
      take(ProgramConstruction::analyze(f.supplied(), {.roots = {"entry"}}));
  equivalent(*verified.graph, *ordinary.graph);
  auto imported = f.supplied(
      {{SourceDefinition::Kind::Function, "entry", "entry", source},
       {SourceDefinition::Kind::Function, "phantom", "phantom", source}});
  for (const auto *symbol : {"entry", "phantom"}) {
    request.symbols = {symbol};
    auto result = take(ProgramConstruction::analyze(imported, request));
    check(
        !result.coverage.requestedInputsResolved() &&
            result.coverage.unresolved.contains(
                "supplied definition inventory is unverified and may be incomplete") &&
            !result.graph->closedWithinInputs(),
        "whole-mode explicit symbols cannot trust an unverified index");
  }
}

void selection(Fixture &f) {
  auto source = f.unit("a.c", "void entry(void) {}\n");
  f.unit("invalid.c", "this source must never be parsed!\n");
  f.database();
  Profiler profile;
  auto inventory = take(SourceInventory::scan(f.directory.string(), "selected",
                                              &profile, {source}));
  check(parses(profile) == 1 && inventory.commands().size() == 1,
        "configured subset avoids even inventory parsing of irrelevant source");
  auto result =
      take(ProgramConstruction::analyze(inventory, {.roots = {"entry"}}));
  check(result.coverage.loadedSources == std::vector<std::string>{source},
        "whole mode means all configured sources, not all database entries");
  fails(
      SourceInventory::scan(f.directory.string(), "bad", nullptr, {source, "absent.c"}),
      "no compilation command");
  auto direct = take(SourceInventory::fromDatabase(f.directory.string(),
                                                   "selected", {}, {source}));
  auto whole = take(ProgramConstruction::analyze(direct, {.roots = {"entry"}}));
  equivalent(*result.graph, *whole.graph);
  f.sources.push_back(source);
  f.database();
  fails(SourceInventory::scan(f.directory.string(), "bad", nullptr, {source}),
        "ambiguous compilation command");
}

void projectionQualification(Fixture &f) {
  f.unit("a.c", "int object; int *entry(void) { return &object; }\n");
  f.unit("unused.c", "void unused(void) {}\n");
  f.database();
  auto inventory = f.scan();
  auto request = selective();
  request.options.retainPointerTargets = true;
  auto selected = take(ProgramConstruction::analyze(inventory, request));
  request.mode = ConstructionMode::WholeProgram;
  auto whole = take(ProgramConstruction::analyze(inventory, request));
  for (const auto *snapshot : {&selected, &whole}) {
    bool checked = false;
    const auto &g = *snapshot->graph;
    for (std::size_t i = 0; i < g.dataFlow->nodes().size(); ++i) {
      if (g.dataFlow->nodes()[i].kind != DataNodeKind::Return)
        continue;
      const auto p = g.pointerTargets(DataNodeId{i + 1});
      check(p.targets.size() == 1,
            "retained candidate after final scope annotation");
      check(p.status == (snapshot == &selected ? PointerEvidence::Partial
                                               : PointerEvidence::Complete),
            "public result incorporates late construction limitations");
      checked = true;
    }
    check(checked, "return queried in constructed snapshot");
  }
}

void printProfile(const char *mode, const Profiler &p, std::size_t irrelevant,
                  std::size_t loaded = 0) {
  for (const auto &s : p.statistics())
    std::cout << mode << ',' << irrelevant << ',' << loaded << ','
              << s.component << ',' << s.invocations << ','
              << s.elapsedNanoseconds << ',' << s.peakRssBytes << '\n';
}

void scaling(Fixture &f, std::size_t irrelevant) {
  auto entry = f.unit(
      "a.c", "extern void helper(void); void entry(void) { helper(); }\n");
  auto helper = f.unit("b.c", "void helper(void) {}\n");
  for (std::size_t i = 0; i < irrelevant; ++i)
    f.unit("z" + std::to_string(i) + ".c",
           "void unused" + std::to_string(i) + "(void) {}\n");
  f.database();
  Profiler index;
  auto inventory = f.scan(&index);
  check(parses(index) == irrelevant + 2,
        "inventory preprocessing scales with universe");
  Profiler selectiveProfile;
  auto selected = take(
      ProgramConstruction::analyze(inventory, selective(), &selectiveProfile));
  check(parses(selectiveProfile) == 2 &&
            selected.coverage.loadedSources.size() == 2 &&
            selected.graph->statistics.activatedBodies == 2 &&
            selected.graph->cfgs.size() == 2,
        "irrelevant TU count does not increase parses");
  Profiler wholeProfile;
  auto whole = take(ProgramConstruction::analyze(
      inventory, {.roots = {"entry"}}, &wholeProfile));
  check(parses(wholeProfile) == irrelevant + 2 &&
            whole.graph->cfgs.size() == irrelevant + 2,
        "default whole mode parses all configured inputs");
  equivalent(*selected.graph, *whole.graph);
  printProfile("inventory", index, irrelevant);
  printProfile("selective", selectiveProfile, irrelevant, 2);
  printProfile("whole", wholeProfile, irrelevant, irrelevant + 2);
}
} // namespace

int main(int argc, char **argv) {
  if (argc < 4)
    return 2;
  Fixture fixture(fs::absolute(argv[1]), argv[2]);
  const std::string test = argv[3];
  if (test == "projection")
    projectionQualification(fixture);
  else if (test == "selection")
    selection(fixture);
  else if (test == "chain")
    chain(fixture);
  else if (test == "callback")
    callback(fixture);
  else if (test == "boundaries")
    boundaries(fixture);
  else if (test == "conflicts")
    conflicts(fixture);
  else if (test == "overloads")
    overloads(fixture);
  else if (test == "inventory")
    inventoryControls(fixture);
  else if (test == "modeled_body")
    modeledBody(fixture);
  else if (test == "symbol_requests")
    symbolRequests(fixture);
  else if (test == "scaling" && argc == 5)
    scaling(fixture, std::stoul(argv[4]));
  else
    return 2;
  return 0;
}
