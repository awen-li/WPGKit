#include "CallGraphPTA.h"
#include "ClangDataFlow.h"
#include "DataFlowBuilder.h"
#include "InterCFG.h"
#include "clang/Tooling/Tooling.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <set>
#include <stdexcept>

using namespace wpgkit;

namespace {
void check(bool b, const char *message) {
  if (!b) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

template <class T> T take(llvm::Expected<T> x) {
  if (!x) {
    std::cerr << llvm::toString(x.takeError()) << '\n';
    std::exit(1);
  }
  return std::move(*x);
}

CallGraphResult analyze(const std::string &code, bool retain = true,
                        bool fields = false) {
  auto ast = clang::tooling::buildASTFromCodeWithArgs(code, {"-std=c++20"});
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse benign source");
  CallGraphSession session(
      nullptr, {}, {},
      {.fieldSensitive = fields, .retainPointerTargets = retain});
  session.addUnit(ast->getASTContext());
  ast.reset();
  return take(std::move(session).finalize({"entry"}));
}

std::vector<DataNodeId> nodes(const CallGraphResult &g, DataNodeKind kind) {
  std::vector<DataNodeId> result;
  for (std::size_t i = 0; i < g.dataFlow->nodes().size(); ++i)
    if (g.dataFlow->nodes()[i].kind == kind)
      result.push_back(DataNodeId{i + 1});
  return result;
}

PointerTargets returned(const CallGraphResult &g) {
  auto ids = nodes(g, DataNodeKind::Return);
  check(ids.size() == 1, "one return expected");
  return g.pointerTargets(ids.front());
}

void equivalent(const CallGraphResult &off, const CallGraphResult &on) {
  check(off.statistics == on.statistics, "PTA work must be unchanged");
  check(off.reachable == on.reachable && off.calls.size() == on.calls.size() &&
            off.limitations == on.limitations &&
            off.unknownMemoryEffects == on.unknownMemoryEffects,
        "legacy coverage and reachability");
  for (std::size_t i = 0; i < off.calls.size(); ++i)
    check(off.calls[i].targets == on.calls[i].targets &&
              off.calls[i].unresolved == on.calls[i].unresolved,
          "call targets unchanged");
  auto a = off.dataFlow, b = on.dataFlow;
  check(std::ranges::equal(a->edges(), b->edges()) &&
            std::ranges::equal(a->gaps(), b->gaps()),
        "edges/gaps unchanged");
  check(a->nodes().size() <= b->nodes().size(), "no removed nodes");
  for (std::size_t i = 0; i < a->nodes().size(); ++i) {
    auto x = a->nodes()[i], y = b->nodes()[i];
    check(x.position == y.position && x.kind == y.kind && x.slot == y.slot &&
              x.uniqueStorage == y.uniqueStorage,
          "legacy node IDs unchanged");
    for (bool write : {false, true}) {
      auto m = a->memoryTargets(DataNodeId{i + 1}, write),
           n = b->memoryTargets(DataNodeId{i + 1}, write);
      check(m.locations == n.locations && m.exact == n.exact &&
                m.unknown == n.unknown && m.uniqueStorage == n.uniqueStorage,
            "memory access query unchanged");
    }
  }
  for (std::size_t i = a->nodes().size(); i < b->nodes().size(); ++i)
    check(b->nodes()[i].kind == DataNodeKind::Memory &&
              b->outgoing(DataNodeId{i + 1}).empty() &&
              b->incoming(DataNodeId{i + 1}).empty(),
          "new storage nodes isolated");
  check(off.dataFlow->pointerProjectionStats().allocatedBytes == 0,
        "off retains no projection");
}

void basic() {
  const std::string code =
      "int a,b; int *entry(bool c) { int *p=c?&a:&b; return p; }";
  auto off = analyze(code, false), on = analyze(code), repeat = analyze(code);
  equivalent(off, on);
  auto p = returned(on), q = returned(repeat);
  check(p.status == PointerEvidence::Complete && p.targets.size() == 2,
        "two complete alternatives");
  check(std::ranges::equal(p.targets, q.targets),
        "deterministic IDs and targets");
  check(returned(off).has(PointerReason::Disabled), "off unavailable");
  for (auto id : p.targets)
    check(on.dataFlow->node(id)->uniqueStorage, "global provenance retained");
  auto snapshot = on;
  on = {};
  check(returned(snapshot).targets.size() == 2,
        "owned graph survives result copies/destruction");
  auto local = analyze("int *entry() { int a; return &a; }");
  check(
      returned(local).targets.size() == 1 &&
          !local.dataFlow->node(returned(local).targets.front())->uniqueStorage,
      "local is summary");
  auto empty = analyze("int *entry() { return nullptr; }");
  check(returned(empty).status == PointerEvidence::Complete &&
            returned(empty).targets.empty(),
        "complete empty");
  auto scalar = analyze("int entry() { return 0; }");
  check(returned(scalar).status == PointerEvidence::Unavailable,
        "scalar unsupported");
  bool rejected = false;
  try {
    (void)snapshot.pointerTargets(DataNodeId{});
  } catch (const std::out_of_range &) {
    rejected = true;
  }
  check(rejected, "invalid ID rejected");
  rejected = false;
  try {
    (void)CallGraphResult{}.pointerTargets(DataNodeId{});
  } catch (const std::out_of_range &) {
    rejected = true;
  }
  check(rejected, "invalid ID rejected even without a graph");
  check(CallGraphResult{}
            .pointerTargets(DataNodeId{1})
            .has(PointerReason::MissingGraph),
        "valid identity request without retained graph is unavailable");
}

void uncertainty() {
  auto g = analyze("int a; int *entry(int *p,bool c) { return c ? &a : p; }");
  auto p = returned(g);
  check(p.status == PointerEvidence::Partial && p.targets.size() == 1 &&
            p.has(PointerReason::Unknown),
        "known plus unknown preserved");
  auto known = analyze("int a; int *entry() { return &a; }");
  auto before = returned(known);
  known.limitations.insert(known.metadata.intern("late input limitation"));
  auto after = returned(known);
  check(after.status == PointerEvidence::Partial &&
            after.has(PointerReason::OpenInputs) &&
            std::ranges::equal(before.targets, after.targets),
        "late result qualification");
  known.limitations.clear();
  known.unknownMemoryEffects = true;
  check(returned(known).has(PointerReason::UnknownEffects),
        "unknown effects qualification");
  auto open = analyze(
      "int a; extern void opaque(); int *entry() { opaque(); return &a; }");
  check(returned(open).status == PointerEvidence::Partial &&
            returned(open).targets.size() == 1,
        "open code keeps known candidate without claiming completeness");
  auto fn = analyze("void f() {} auto entry() { return &f; }");
  check(returned(fn).has(PointerReason::UnsupportedCategory),
        "function value unavailable");
  auto mixed = analyze(
      "int a; void f() {} void *entry(bool c) { return c ? (void*)&f : (void*)&a; }");
  check(returned(mixed).status == PointerEvidence::Partial &&
            returned(mixed).targets.size() == 1 &&
            returned(mixed).has(PointerReason::UnsupportedTarget),
        "mixed targets not silently lost");
}

void provenanceAndReuse() {
  auto external =
      analyze("int a; int *global=&a; int *entry(){return global;}");
  check(returned(external).has(PointerReason::External) &&
            returned(external).targets.size() == 1,
        "external provenance preserves candidate and uncertainty");
  auto known =
      analyze("int a; int *entry(){int *p=&a; *p=1; return p;}", true, true);
  const auto target = returned(known).targets.front();
  bool reused = false;
  for (std::size_t i = 0; i < known.dataFlow->nodes().size(); ++i) {
    auto m = known.dataFlow->memoryTargets(DataNodeId{i + 1}, true);
    if (m.exact && m.locations.size() == 1 && m.locations.front() == target)
      reused = true;
  }
  check(reused, "exact object node reused from construction metadata");
  auto unknownStore =
      analyze("int a; int *entry(int **p) { *p=&a; return &a; }");
  check(returned(unknownStore).status == PointerEvidence::Partial &&
            returned(unknownStore).targets.size() == 1,
        "unknown store does not publish complete pointer evidence");
}

void snapshots() {
  auto ast =
      clang::tooling::buildASTFromCode("int a; int *entry(){return &a;}");
  CallGraphSession session(nullptr, {}, {}, {.retainPointerTargets = true});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto provisional = take(session.analyze({"entry"}));
  check(returned(provisional).has(PointerReason::NotFinalized) &&
            provisional.dataFlow->pointerProjectionStats().allocatedBytes == 0,
        "no provisional retention");
  auto final = take(session.finalize({"entry"}));
  auto again = take(session.finalize({"entry"}));
  check(final.dataFlow == again.dataFlow &&
            returned(final).status == PointerEvidence::Complete,
        "finalized immutable snapshot reuse");
  check(returned(provisional).has(PointerReason::NotFinalized),
        "old snapshot unchanged");
}

void fieldsAndCalls() {
  std::string code =
      "struct S { int a,b; }; S s; int *entry(bool c) { return c?&s.a:&s.b; }";
  auto off = analyze(code, false, true), fields = analyze(code, true, true),
       collapsed = analyze(code);
  equivalent(off, fields);
  check(returned(fields).targets.size() == 2 &&
            returned(collapsed).targets.size() == 1,
        "field sensitivity preserved");
  auto calls = analyze(
      "int a; static int *id(int *p) { return p; } int *entry(){return id(&a);}");
  for (auto kind : {DataNodeKind::Argument, DataNodeKind::Parameter,
                    DataNodeKind::CallResult}) {
    bool found = false;
    for (auto id : nodes(calls, kind)) {
      auto p = calls.pointerTargets(id);
      if (p.status == PointerEvidence::Complete && p.targets.size() == 1)
        found = true;
    }
    check(found, "actual/formal/result associations");
  }
  auto accesses =
      analyze("int a,b; int *entry(bool c) { int *p=c?&a:&b; *p=1; return p; }",
              true, true);
  equivalent(
      analyze("int a,b; int *entry(bool c) { int *p=c?&a:&b; *p=1; return p; }",
              false, true),
      accesses);
  check(returned(accesses).targets.size() == 2,
        "partition not substituted for individual objects");
}

// Independent synthetic fact oracle plus live solver serialization agreement.
void associations() {
  Andersen pta;
  auto a = pta.addNode(), b = pta.addNode(), p = pta.addNode(),
       q = pta.addNode();
  pta.address(p, a);
  pta.address(p, b);
  pta.copy(q, p);
  check(pta.solve(), "solve fixture");
  FunctionDataFlow facts;
  facts.retainPointerTargets = true;
  for (unsigned i = 0; i < 3; ++i)
    facts.addNode({{BodyId{1}, {}, i}, DataNodeKind::Value, 0});
  facts.associate(0, p);
  facts.associate(0, q); // conflict, never silently choose
  facts.associate(1, p);
  facts.associate(2, p); // one shared retained set
  CallGraphResult g;
  g.finalized = true;
  g.reachable.insert(FunctionId{1});
  auto cfg = std::make_shared<CapturedCFG>();
  cfg->function = FunctionId{1};
  cfg->graph.emplace(FunctionId{1}, BlockId{1}, BlockId{1},
                     std::vector<CFGBlock>{});
  g.cfgs.push_back(cfg);
  DataFlowInput input{BodyId{1}, &facts};
  g.dataFlow = DataFlowBuilder::build(g, {&input, 1}, pta, true, true);
  check(
      g.pointerTargets(DataNodeId{1}).has(PointerReason::AmbiguousAssociation),
      "conflicting associations unavailable");
  auto x = g.pointerTargets(DataNodeId{2}), y = g.pointerTargets(DataNodeId{3});
  check(x.targets.size() == 2 && x.targets.data() == y.targets.data(),
        "shared value storage");
  std::set<unsigned> expected{a, b}, observed;
  for (auto id : x.targets) {
    observed.insert(g.dataFlow->node(id)->slot);
    check(!g.dataFlow->node(id)->uniqueStorage,
          "projection-only nodes preserve non-unique provenance");
  }
  check(observed == expected, "independent target oracle");
  std::set<unsigned> live;
  for (auto id : pta.pointsTo(p))
    live.insert(id);
  check(observed == live, "serialization agrees with live PTA");
  check(facts.pointerValues.empty(), "consuming facts released");
}
} // namespace

int main() {
  basic();
  uncertainty();
  provenanceAndReuse();
  snapshots();
  fieldsAndCalls();
  associations();
  std::cout << "pointer projection controls passed\n";
}
