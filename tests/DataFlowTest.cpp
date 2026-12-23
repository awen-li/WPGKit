#include "CallGraphPTA.h"
#include "ClangDataFlow.h"
#include "clang/AST/ExprCXX.h"
#include "clang/Analysis/CFG.h"
#include "DataFlowGraph.h"
#include "InterCFG.h"
#include "ProjectionFingerprint.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>

using namespace wpgkit;

namespace {
void check(bool value, const char *message) {
  if (!value) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

void add(CallGraphSession &session, const char *code, bool c = false) {
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      code, {c ? "-std=c11" : "-std=c++20"}, c ? "data.c" : "data.cpp");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse data-flow fixture");
  session.addUnit(ast->getASTContext());
}

CallGraphResult fixture(const char *code, AnalysisOptions options = {},
                        bool c = false, FunctionFactObserver observer = {}) {
  CallGraphSession session(nullptr, std::move(observer), {}, options);
  add(session, code, c); // AST destroyed before solving.
  auto result = session.finalize({"entry"});
  if (!result) {
    std::cerr << llvm::toString(result.takeError());
    std::exit(1);
  }
  auto again = session.finalize({"entry"});
  check(bool(again) && again->dataFlow == result->dataFlow,
        "unchanged solve shares the DFG");
  check(result->dataFlow != nullptr, "result owns DFG");
  return std::move(*result); // Session destroyed before graph queries.
}

std::vector<DataNodeId> nodes(const CallGraphResult &program, DataNodeKind kind,
                              const char *function = "entry") {
  std::vector<DataNodeId> result;
  const auto &graph = *program.dataFlow;
  for (std::size_t i = 0; i < graph.nodes().size(); ++i) {
    const auto &node = graph.nodes()[i];
    const auto *cfg = program.cfg(node.position.body);
    if (node.kind == kind && cfg &&
        program.metadata.text(program.names.at(cfg->function)) == function)
      result.push_back(DataNodeId{i + 1});
  }
  return result;
}

bool path(const DataFlowGraph &graph, DataNodeId source, DataNodeId target) {
  std::set<DataNodeId> seen;
  std::vector<DataNodeId> work{source};
  while (!work.empty()) {
    const auto current = work.back();
    work.pop_back();
    if (current == target)
      return true;
    if (!seen.insert(current).second)
      continue;
    for (const auto &edge : graph.outgoing(current))
      work.push_back(edge.target);
  }
  return false;
}

void localFlow() {
  const auto overwrite =
      fixture("int entry(int a,int b){int x=a; x=b; return x;}");
  const auto params = nodes(overwrite, DataNodeKind::Parameter);
  const auto returned = nodes(overwrite, DataNodeKind::Return).at(0);
  check(!path(*overwrite.dataFlow, params.at(0), returned) &&
            path(*overwrite.dataFlow, params.at(1), returned),
        "scalar overwrite kills the old definition");
  check(overwrite.dataFlow->gaps().empty(),
        "supported scalar overwrite has no extraction gaps");
  const auto branch =
      fixture("int entry(int a,int b,bool c){int x=a; if(c) x=b; return x;}");
  const auto inputs = nodes(branch, DataNodeKind::Parameter);
  const auto output = nodes(branch, DataNodeKind::Return).at(0);
  check(path(*branch.dataFlow, inputs.at(0), output) &&
            path(*branch.dataFlow, inputs.at(1), output),
        "both branch definitions reach the result");
  const auto loop = fixture(
      "int entry(int a,int b,bool c){int x=a; while(c){x=x+b;} return x;}");
  const auto loopInputs = nodes(loop, DataNodeKind::Parameter);
  const auto loopOutput = nodes(loop, DataNodeKind::Return).at(0);
  check(path(*loop.dataFlow, loopInputs.at(0), loopOutput) &&
            path(*loop.dataFlow, loopInputs.at(1), loopOutput),
        "loop joins retain entry and backedge dependencies");
  const auto undefined =
      fixture("int entry(bool c){int x; if(c) x=1; return x;}");
  check(std::any_of(undefined.dataFlow->gaps().begin(),
                    undefined.dataFlow->gaps().end(),
                    [](const auto &gap) {
                      return gap.kind == DataGapKind::UninitializedRead;
                    }),
        "a missing local definition stays unknown");
  const auto unevaluated = fixture(
      "int entry(){int x; using T=decltype(x+1);"
      "return sizeof(T) + sizeof(x+1) + noexcept(x+1) + __builtin_constant_p(x+1);}");
  check(std::none_of(unevaluated.dataFlow->gaps().begin(),
                     unevaluated.dataFlow->gaps().end(),
                     [](const auto &gap) {
                       return gap.kind == DataGapKind::UninitializedRead;
                     }),
        "unevaluated operands do not introduce uninitialized reads");
}

void memoryFlow() {
  const auto alias =
      fixture("int entry(int a,int b){int x=a; int *p=&x; *p=b; return x;}");
  const auto params = nodes(alias, DataNodeKind::Parameter);
  const auto returned = nodes(alias, DataNodeKind::Return).at(0);
  check(
      path(*alias.dataFlow, params.at(0), returned) &&
          path(*alias.dataFlow, params.at(1), returned),
      "aliasable storage conservatively retains initializer and pointer store");
  const auto separate = fixture(
      "int entry(int a,int b){int x=a; int y=b; int *p=&x; int *q=&y; return *p;}");
  const auto separateParams = nodes(separate, DataNodeKind::Parameter);
  const auto separateReturn = nodes(separate, DataNodeKind::Return).at(0);
  check(path(*separate.dataFlow, separateParams.at(0), separateReturn) &&
            !path(*separate.dataFlow, separateParams.at(1), separateReturn),
        "disjoint known pointees do not share a memory dependency");
  const auto reference =
      fixture("int entry(int a,int b){int x=a; int &r=x; r=b; return x;}");
  check(path(*reference.dataFlow,
             nodes(reference, DataNodeKind::Parameter).at(1),
             nodes(reference, DataNodeKind::Return).at(0)),
        "reference writes use the existing PTA referent");
  const auto readOnly =
      fixture("int entry(int a,int b,int *p){int x=a; int y=b;"
              "int *q=&x; int *r=&y; int unused=*p; return x;}");
  check(!path(*readOnly.dataFlow,
              nodes(readOnly, DataNodeKind::Parameter).at(1),
              nodes(readOnly, DataNodeKind::Return).at(0)),
        "unknown reads alone do not merge disjoint writes");
  const auto global =
      fixture("int initialize(); int g=initialize(); int entry(){return g;}");
  check(global.unknownMemoryEffects && !global.dataFlow->gaps().empty(),
        "dynamic global initialization retains unknown memory effects");
}

void scalarUpdates() {
  const auto program = fixture(
      "int entry(int a,int b){int x=a; int old=x++; x*=b; return x+old;}");
  const auto inputs = nodes(program, DataNodeKind::Parameter);
  const auto output = nodes(program, DataNodeKind::Return).at(0);
  check(program.dataFlow->gaps().empty() &&
            path(*program.dataFlow, inputs.at(0), output) &&
            path(*program.dataFlow, inputs.at(1), output),
        "scalar updates retain both read and write dependencies");
  const auto overwritten =
      fixture("int entry(int a,int b){int x=a; ++x; x=b; return x;}");
  const auto params = nodes(overwritten, DataNodeKind::Parameter);
  const auto result = nodes(overwritten, DataNodeKind::Return).at(0);
  check(!path(*overwritten.dataFlow, params.at(0), result) &&
            path(*overwritten.dataFlow, params.at(1), result),
        "overwriting an incremented scalar kills the prior definition");
  const auto pointer =
      fixture("int *entry(int *a,int *b){int *p=a; ++p; p=b; return p;}");
  const auto pointerInputs = nodes(pointer, DataNodeKind::Parameter);
  const auto pointerOutput = nodes(pointer, DataNodeKind::Return).at(0);
  check(!path(*pointer.dataFlow, pointerInputs.at(0), pointerOutput) &&
            path(*pointer.dataFlow, pointerInputs.at(1), pointerOutput),
        "a sequenced pointer update is killed by the following assignment");
  const auto captured = fixture(
      "int *entry(int *a,int *b){int *p=a; int *old=p++; p=b; return old;}");
  const auto capturedInputs = nodes(captured, DataNodeKind::Parameter);
  const auto capturedOutput = nodes(captured, DataNodeKind::Return).at(0);
  check(
      path(*captured.dataFlow, capturedInputs.at(0), capturedOutput) &&
          !path(*captured.dataFlow, capturedInputs.at(1), capturedOutput),
      "postfix pointer result retains the incoming dependency after overwrite");
  for (const auto *update : {"*++p", "*p++", "*--p", "*p--"}) {
    const auto source =
        std::string("int entry(int *a,int *b){int *p=a; int old=") + update +
        "; p=b; return old;}";
    const auto read = fixture(source.c_str());
    const auto inputs = nodes(read, DataNodeKind::Parameter);
    const auto output = nodes(read, DataNodeKind::Return).at(0);
    check(path(*read.dataFlow, inputs.at(0), output) &&
              !path(*read.dataFlow, inputs.at(1), output),
          "dereferenced pointer update captures the old input dependency");
    const auto replacement =
        std::string("int *entry(int *a,int *b){int *p=a; int old=") + update +
        "; p=b; return p;}";
    const auto overwritten = fixture(replacement.c_str());
    const auto parameters = nodes(overwritten, DataNodeKind::Parameter);
    const auto result = nodes(overwritten, DataNodeKind::Return).at(0);
    check(!path(*overwritten.dataFlow, parameters.at(0), result) &&
              path(*overwritten.dataFlow, parameters.at(1), result),
          "dereference does not prevent a subsequent pointer definition kill");
  }
}

void singleArgumentUpdate() {
  const auto program = fixture(R"cpp(
    int consume(unsigned value) { return value; }
    int entry(int a, int b) {
      unsigned index = a;
      int previous = consume(index++);
      index = b;
      return index + previous;
    }
  )cpp");
  const auto params = nodes(program, DataNodeKind::Parameter);
  const auto output = nodes(program, DataNodeKind::Return).at(0);
  check(
      program.dataFlow->gaps().empty() &&
          path(*program.dataFlow, params.at(0), output) &&
          path(*program.dataFlow, params.at(1), output),
      "single argument increment retains previous value and subsequent store");
  const auto killed = fixture(R"cpp(
    struct Reader { unsigned read(unsigned value) { return value; } };
    int entry(int a, int b) {
      Reader reader;
      unsigned index = a;
      reader.read(index++);
      index = b;
      return index;
    }
  )cpp");
  const auto inputs = nodes(killed, DataNodeKind::Parameter);
  const auto result = nodes(killed, DataNodeKind::Return).at(0);
  check(!path(*killed.dataFlow, inputs.at(0), result) &&
            path(*killed.dataFlow, inputs.at(1), result),
        "member-call argument update does not prevent local overwrite");
}

void subscriptUpdate() {
  const auto program = fixture(R"cpp(
    struct Value { unsigned value; };
    struct Reader { Value operator[](unsigned i) const { return {i}; } };
    int entry(int before, int after) {
      Reader values;
      unsigned index = before;
      Value result;
      result = values[index++];
      index = after;
      return index;
    }
  )cpp");
  const auto inputs = nodes(program, DataNodeKind::Parameter);
  const auto output = nodes(program, DataNodeKind::Return).at(0);
  check(
      !path(*program.dataFlow, inputs.at(0), output) &&
          path(*program.dataFlow, inputs.at(1), output),
      "C++17 subscript and assignment sequencing retain local overwrite through temporaries");
  const auto builtin = fixture(R"cpp(
    int entry(int before, int after) {
      int values[] = {3, 7};
      unsigned index = before;
      int result = 0;
      result = values[index++];
      index = after;
      return index;
    }
  )cpp");
  const auto plainInputs = nodes(builtin, DataNodeKind::Parameter);
  const auto plainOutput = nodes(builtin, DataNodeKind::Return).at(0);
  check(!path(*builtin.dataFlow, plainInputs.at(0), plainOutput) &&
            path(*builtin.dataFlow, plainInputs.at(1), plainOutput),
        "built-in subscript and assignment obey the same sequencing contract");

  const auto nested = fixture(R"cpp(
    int entry(unsigned index, int replacement) {
      int values[] = {replacement, replacement};
      index = values[index++];
      return index;
    }
  )cpp");
  const auto nestedInputs = nodes(nested, DataNodeKind::Parameter);
  check(path(*nested.dataFlow, nestedInputs.at(1),
             nodes(nested, DataNodeKind::Return).at(0)),
        "multiple writes at one CFG position cannot drop the later replacement");
}

void fieldIdentity() {
  const auto program = fixture(R"cpp(
    struct Pair { int first, second; };
    int entry(int a, int b) {
      Pair left{a, a};
      Pair right{b, b};
      Pair *alias = &left;
      return alias->first;
    }
  )cpp");
  const auto inputs = nodes(program, DataNodeKind::Parameter);
  const auto output = nodes(program, DataNodeKind::Return).at(0);
  check(
      path(*program.dataFlow, inputs.at(0), output) &&
          !path(*program.dataFlow, inputs.at(1), output),
      "field dependencies retain base object identity through pointer aliases");
  const auto code = R"cpp(
    struct Pair { int first, second; };
    int entry(int a, int b) { Pair pair{a, b}; return pair.first; }
  )cpp";
  for (const bool sensitive : {false, true}) {
    const auto fields = fixture(code, {.fieldSensitive = sensitive});
    const auto parameters = nodes(fields, DataNodeKind::Parameter);
    const auto returned = nodes(fields, DataNodeKind::Return).at(0);
    check(path(*fields.dataFlow, parameters.at(0), returned) &&
              path(*fields.dataFlow, parameters.at(1), returned) != sensitive,
          "field mode controls cross-field dependencies");
    check(std::any_of(fields.dataFlow->edges().begin(),
                      fields.dataFlow->edges().end(),
                      [](const auto &edge) {
                        return edge.kind == DataEdgeKind::Location;
                      }) == sensitive,
          "collapsed fields do not advertise distinct update locations");
  }
}

void calls() {
  const auto direct = fixture(
      "int choose(int a,int b){return b;} int entry(int a,int b){return choose(a,b);}");
  const auto params = nodes(direct, DataNodeKind::Parameter);
  const auto returned = nodes(direct, DataNodeKind::Return).at(0);
  check(!path(*direct.dataFlow, params.at(0), returned) &&
            path(*direct.dataFlow, params.at(1), returned),
        "actual/formal and return dependencies preserve the used argument");
  for (const auto &edge : direct.dataFlow->edges()) {
    check(direct.dataFlow->node(edge.source) &&
              direct.dataFlow->node(edge.target),
          "edges refer to owned nodes");
    if (edge.kind == DataEdgeKind::ActualFormal ||
        edge.kind == DataEdgeKind::Return)
      check(direct.interCFG->connection(edge.connection) != nullptr,
            "interprocedural edges reuse connection IDs");
    const auto incoming = direct.dataFlow->incoming(edge.target);
    check(std::find(incoming.begin(), incoming.end(), edge) != incoming.end(),
          "reverse queries agree with forward edges");
    if (edge.connection.isValid()) {
      const auto connected = direct.dataFlow->callEdges(edge.connection);
      check(
          std::find(connected.begin(), connected.end(), edge) !=
              connected.end(),
          "call queries include extracted receiver, argument and return edges");
    }
  }
  const auto indirect = fixture(
      "int id(int x){return x;} int entry(int x){auto p=id; return p(x);}");
  check(path(*indirect.dataFlow, nodes(indirect, DataNodeKind::Parameter).at(0),
             nodes(indirect, DataNodeKind::Return).at(0)),
        "PTA-discovered calls connect value flow");
  const auto pointerCall = fixture("int entry(int (*p)()){return p();}");
  check(path(*pointerCall.dataFlow,
             nodes(pointerCall, DataNodeKind::Parameter).at(0),
             nodes(pointerCall, DataNodeKind::Return).at(0)),
        "an indirect call consumes its callee pointer value");
  const auto recursion = fixture(
      "int f(int x){if(x) return f(x-1); return x;} int entry(int x){return f(x);}");
  check(path(*recursion.dataFlow,
             nodes(recursion, DataNodeKind::Parameter).at(0),
             nodes(recursion, DataNodeKind::Return).at(0)),
        "recursive calls form finite cyclic dependencies");
  const auto unknown = fixture(
      "int external(int*); int entry(int x){int y=x; external(&y); return y;}");
  check(std::any_of(unknown.dataFlow->gaps().begin(),
                    unknown.dataFlow->gaps().end(),
                    [](const auto &gap) {
                      return gap.kind == DataGapKind::UnknownCall;
                    }),
        "unknown calls remain explicit");
  check(path(*unknown.dataFlow, nodes(unknown, DataNodeKind::Parameter).at(0),
             nodes(unknown, DataNodeKind::Return).at(0)),
        "unknown effects preserve known input dependencies");
}

void fieldsAndModels() {
  const auto fields = fixture(
      "struct S{int x; S(int a):x(a){}}; int entry(int a){S s(a); return s.x;}");
  check(path(*fields.dataFlow, nodes(fields, DataNodeKind::Parameter).at(0),
             nodes(fields, DataNodeKind::Return).at(0)),
        "member initializers share the PTA field identity");
  const auto aggregate =
      fixture("struct S{int x;}; int entry(int a){S s{a}; return s.x;}");
  check(path(*aggregate.dataFlow,
             nodes(aggregate, DataNodeKind::Parameter).at(0),
             nodes(aggregate, DataNodeKind::Return).at(0)),
        "aggregate initializers retain scalar field definitions");
  const auto returned =
      fixture("struct S{int x,y;}; S entry(int a){return S{a,a+1};}", {true});
  std::set<DataNodeId> returnedCells;
  for (auto node : nodes(returned, DataNodeKind::Definition)) {
    const auto access = returned.dataFlow->memoryTargets(node, true);
    if (access.exact && !access.unknown)
      returnedCells.insert(access.locations.begin(), access.locations.end());
  }
  check(returnedCells.size() == 2,
        "direct aggregate return allocates distinct owned field cells");
  for (
      const auto *body :
      {"return capture(a).x;", "auto first=capture(a); return first.x;",
       "auto first=capture(a); auto second=first; second.x=9; return first.x;"}) {
    const auto source =
        std::string{
            "struct S{int x,y;}; S capture(int a){return S{a,a+1};} int entry(int a){"} +
        body + "}";
    const auto copied = fixture(source.c_str(), {true});
    check(
        path(*copied.dataFlow, nodes(copied, DataNodeKind::Parameter).at(0),
             nodes(copied, DataNodeKind::Return).at(0)),
        "returned aggregate fields retain interprocedural dependencies after AST release");
  }
  const auto model = fixture(
      "namespace std {template<class T> T&& move(T &x){return static_cast<T&&>(x);}}"
      "int entry(int x){int y=std::move(x); return y;}");
  check(path(*model.dataFlow, nodes(model, DataNodeKind::Parameter).at(0),
             nodes(model, DataNodeKind::Return).at(0)),
        "external forwarding summary connects inputs to outputs");
  check(nodes(model, DataNodeKind::Parameter, "std::move").empty(),
        "modeled intrinsics do not also execute their saved body facts");
  const auto allocation = fixture("int *entry(int n){return new int[n];}");
  check(std::any_of(allocation.dataFlow->gaps().begin(),
                    allocation.dataFlow->gaps().end(),
                    [](const auto &gap) {
                      return gap.kind == DataGapKind::UnsupportedEffect &&
                             gap.site.isValid();
                    }),
        "unextracted implicit allocation arguments remain explicit unknowns");
}

const CallSiteResult &destructorCall(const CallGraphResult &program) {
  const auto found = std::find_if(
      program.calls.begin(), program.calls.end(), [&](const auto &call) {
        return std::any_of(
            call.targets.begin(), call.targets.end(), [&](auto target) {
              return program.metadata.text(program.names.at(target)) ==
                     "Guard::~Guard";
            });
      });
  check(found != program.calls.end(), "destructor has a CG/PTA call identity");
  return *found;
}

std::size_t checkDestructorBindings(const CallGraphResult &program) {
  const auto &call = destructorCall(program);
  check(!call.unresolved, "destructor is already resolved by CG/PTA");
  check(std::none_of(program.dataFlow->gaps().begin(),
                     program.dataFlow->gaps().end(),
                     [&](const auto &gap) {
                       return gap.site == call.id &&
                              (gap.kind == DataGapKind::UnmappedCall ||
                               gap.kind == DataGapKind::UnknownCall);
                     }),
        "resolved destructor has a DFG call record and binding");
  check(nodes(program, DataNodeKind::Parameter, "Guard::~Guard").empty(),
        "implicit receiver does not become an explicit parameter");
  std::set<CFGPosition> occurrences;
  for (std::size_t i = 0; i < program.interCFG->connections().size(); ++i) {
    const auto &connection = program.interCFG->connections()[i];
    if (connection.site != call.id)
      continue;
    occurrences.insert(connection.source);
    const auto bindings = std::count_if(
        program.dataFlow->edges().begin(), program.dataFlow->edges().end(),
        [&](const auto &edge) {
          if (edge.connection != CallConnectionId{i + 1} ||
              edge.kind != DataEdgeKind::ActualFormal)
            return false;
          const auto *source = program.dataFlow->node(edge.source);
          const auto *target = program.dataFlow->node(edge.target);
          return source->kind == DataNodeKind::Receiver &&
                 target->kind == DataNodeKind::Receiver &&
                 source->position.body == call.body &&
                 source->position.block.isValid() &&
                 target->position ==
                     *program.interCFG->entry(connection.callee);
        });
    check(bindings == 1,
          "each destructor occurrence has its own receiver binding");
  }
  check(!occurrences.empty(), "destructor is connected in the inter-CFG");
  return occurrences.size();
}

void implicitDestructor() {
  const auto simple =
      fixture("int global; struct Guard { ~Guard() { global = 1; } };"
              "void entry() { Guard guard; }");
  checkDestructorBindings(simple);
  check(simple.dataFlow->gaps().empty(),
        "simple internal destruction needs no unknown-effect fallback");
  const auto program = fixture(
      "int global; struct Guard { int value; ~Guard() { global = value; } };"
      "int entry(int input, int unrelated, bool early) {"
      "{ Guard guard{input}; if (early) return 0; } return global; }");
  check(
      checkDestructorBindings(program) >= 2,
      "early and normal exits reuse the call identity with distinct bindings");
  const auto params = nodes(program, DataNodeKind::Parameter);
  const auto outputs = nodes(program, DataNodeKind::Return);
  check(std::any_of(outputs.begin(), outputs.end(),
                    [&](auto result) {
                      return path(*program.dataFlow, params[0], result);
                    }),
        "destructor field read reaches its global write and the caller result");
  check(
      std::none_of(outputs.begin(), outputs.end(),
                   [&](auto result) {
                     return path(*program.dataFlow, params[1], result);
                   }),
      "unrelated inputs do not flow through an artificial unknown destructor");
}

void destructorExpressions() {
  const auto temporary = fixture(
      "int global; struct Guard { int value; Guard(int x):value(x){}"
      "~Guard(){global=value;} }; int entry(int x){Guard{x}; return global;}");
  checkDestructorBindings(temporary);
  check(path(*temporary.dataFlow,
             nodes(temporary, DataNodeKind::Parameter).at(0),
             nodes(temporary, DataNodeKind::Return).at(0)),
        "temporary destruction retains constructor-to-field-to-global flow");
  const auto explicitCall =
      fixture("int global; struct Guard { int value; ~Guard(){global=value;} };"
              "void entry(Guard *p){p->~Guard();}");
  checkDestructorBindings(explicitCall);
  check(
      path(*explicitCall.dataFlow,
           nodes(explicitCall, DataNodeKind::Parameter).at(0),
           nodes(explicitCall, DataNodeKind::Receiver, "Guard::~Guard").at(0)),
      "explicit destructor binds its pointer operand to this");
  const auto deleted =
      fixture("int global; struct Guard { int value; ~Guard(){global=value;} };"
              "void entry(Guard *p){delete p;}");
  checkDestructorBindings(deleted);
  check(path(*deleted.dataFlow, nodes(deleted, DataNodeKind::Parameter).at(0),
             nodes(deleted, DataNodeKind::Receiver, "Guard::~Guard").at(0)),
        "delete binds its object pointer separately from deallocation");
}

void unavailableDestructor() {
  const auto program =
      fixture("struct Guard { ~Guard(); }; void entry(){Guard guard;}");
  const auto &call = destructorCall(program);
  check(call.unresolved, "an unavailable destructor body remains unresolved");
  check(std::any_of(program.dataFlow->gaps().begin(),
                    program.dataFlow->gaps().end(),
                    [&](const auto &gap) {
                      return gap.site == call.id &&
                             gap.kind == DataGapKind::UnknownCall;
                    }),
        "DFG preserves CG/PTA's unknown-call status");
  check(std::none_of(program.dataFlow->gaps().begin(),
                     program.dataFlow->gaps().end(),
                     [&](const auto &gap) {
                       return gap.site == call.id &&
                              gap.kind == DataGapKind::UnmappedCall;
                     }),
        "missing body does not imply a missing destructor call record");
  check(std::any_of(program.dataFlow->edges().begin(),
                    program.dataFlow->edges().end(),
                    [&](const auto &edge) {
                      return edge.kind == DataEdgeKind::Summary &&
                             program.dataFlow->node(edge.source)->kind ==
                                 DataNodeKind::Receiver;
                    }),
        "unknown destructor effects retain the receiver input");
}

void snapshots() {
  CallGraphSession session;
  add(session, "int helper(int); int entry(int x){return helper(x);}");
  auto before = session.analyze({"entry"});
  check(bool(before) && !before->dataFlow->gaps().empty(),
        "missing body remains an explicit gap");
  const auto oldEdges = before->dataFlow->edges().size();
  add(session, "int helper(int x){return x;}");
  auto after = std::move(session).finalize({"entry"});
  check(bool(after) && after->dataFlow != before->dataFlow,
        "new call binding creates a new DFG snapshot");
  check(before->dataFlow->edges().size() == oldEdges &&
            !before->dataFlow->gaps().empty(),
        "new body import does not mutate the earlier DFG");
  check(
      after->dataFlow->gaps().empty() &&
          path(*after->dataFlow, nodes(*after, DataNodeKind::Parameter).at(0),
               nodes(*after, DataNodeKind::Return).at(0)),
      "cross-unit dependencies survive consuming the session and releasing extraction buffers");
}

void methodReceivers() {
  const auto program = fixture(
      "struct Box { int value; int get(int x) const { return value + x; }"
      "int operator()(int x) const { return get(x); } };"
      "int entry(Box *box, int x) { return (*box)(x); }");
  for (const char *name : {"Box::get", "Box::operator()"}) {
    const auto parameters = nodes(program, DataNodeKind::Parameter, name);
    check(parameters.size() == 1,
          "receiver is separate from the single explicit method parameter");
    const auto receivers = nodes(program, DataNodeKind::Receiver, name);
    check(!receivers.empty(), "ordinary methods own receiver nodes");
    const auto formal =
        std::find_if(receivers.begin(), receivers.end(), [&](auto id) {
          const auto *node = program.dataFlow->node(id);
          return node->position ==
                 *program.interCFG->entry(node->position.body);
        });
    check(formal != receivers.end(), "method has an entry receiver");
    check(std::any_of(program.dataFlow->edges().begin(),
                      program.dataFlow->edges().end(),
                      [&](const auto &edge) {
                        return edge.kind == DataEdgeKind::ActualFormal &&
                               edge.target == *formal &&
                               edge.connection.isValid() &&
                               program.dataFlow->node(edge.source)->kind ==
                                   DataNodeKind::Receiver;
                      }),
          "member and operator calls bind actual/formal receivers");
    const auto returned = nodes(program, DataNodeKind::Return, name);
    check(!returned.empty() && path(*program.dataFlow, *formal, returned[0]),
          "receiver reaches this-use and method result after AST release");
  }
}

void entryObjectStorage() {
  bool returnedFields = false;
  const auto inherited = fixture(
      R"cpp(
    struct Empty {};
    struct Layout : Empty {
      long stride;
      explicit Layout(long value) : stride(value) {}
      long get() const { return stride; }
    };
    Layout make(long stride) { return Layout(stride); }
    long entry(long stride) { return make(stride).get(); }
  )cpp",
      {.fieldSensitive = true}, false,
      [&](const clang::FunctionDecl &, const clang::CFG &, BodyId,
          const ClangDataFlow &data, const LocalDataFlow &) {
        return [&](const clang::CFGElement &element, CFGPosition, CallSiteId) {
          if (const auto statement = element.getAs<clang::CFGStmt>())
            if (const auto *call =
                    llvm::dyn_cast<clang::CallExpr>(statement->getStmt());
                call && call->getDirectCallee() &&
                call->getDirectCallee()->getNameAsString() == "make")
              returnedFields = data.objectFields(call).size() == 1;
        };
      });
  check(path(*inherited.dataFlow,
             nodes(inherited, DataNodeKind::Parameter).at(0),
             nodes(inherited, DataNodeKind::Return).at(0)),
        "non-aggregate result with an empty base retains its field dependency");
  check(returnedFields,
        "empty-base non-aggregate exposes its own returned field storage");
  const auto conditional = fixture(R"cpp(
    struct Layout { bool dynamic; long stride; long get() { return stride; } };
    Layout choose(bool dynamic, long stride) {
      return dynamic ? Layout{true, 0} : Layout{false, stride};
    }
    long entry(bool dynamic, long stride) { return choose(dynamic, stride).get(); }
  )cpp",
                                   {.fieldSensitive = true});
  const auto receiverNodes = nodes(conditional, DataNodeKind::Receiver);
  check(!receiverNodes.empty(), "conditional aggregate receiver exists");
  for (auto receiver : receiverNodes) {
    const auto storage = conditional.dataFlow->memoryTargets(receiver, false);
    check(
        !storage.unknown && !storage.locations.empty(),
        "conditional aggregate return retains resolved construction storage after AST release");
  }
  check(
      path(*conditional.dataFlow,
           nodes(conditional, DataNodeKind::Parameter).at(1),
           nodes(conditional, DataNodeKind::Return).at(0)),
      "conditional construction carries the input stride to the caller's field read");
  const auto program = fixture(R"cpp(
    struct Base { long extent; long rank() const { return extent; } };
    struct Type : Base { long (*infer)(); };
    long entry(Type type) {
      const auto &reference = type;
      const auto *pointer = &reference;
      return pointer->rank() + type.infer();
    }
  )cpp", {.fieldSensitive = true});
  const auto &graph = *program.dataFlow;
  const auto input = nodes(program, DataNodeKind::Parameter).at(0);
  const auto storage = graph.memoryTargets(input, true);
  check(storage.exact && !storage.unknown && storage.locations.size() == 1,
        "by-value root record retains its addressable storage");
  check(!storage.uniqueStorage, "a frame location is not globally unique storage");
  bool receiver = false, unknownCallback = false;
  for (auto node : nodes(program, DataNodeKind::Receiver)) {
    const auto access = graph.memoryTargets(node, false);
    receiver |= access.exact && !access.unknown &&
                access.locations == storage.locations;
  }
  for (const auto &call : program.calls)
    unknownCallback |= call.unresolved;
  check(receiver, "reference and inherited pointer receiver reuse root storage");
  check(unknownCallback, "known input storage does not invent its callback contents");
  const auto external = fixture(R"cpp(
    struct Type { long extent; };
    long entry(Type *pointer, Type &reference) {
      return pointer->extent + reference.extent;
    }
  )cpp", {.fieldSensitive = true});
  check(std::any_of(external.dataFlow->gaps().begin(),
                    external.dataFlow->gaps().end(), [](const auto &gap) {
                      return gap.kind == DataGapKind::UnknownAddress;
                    }), "external pointer/reference alias uncertainty is retained");
}
void uniqueGlobalStorage() {
  const auto program = fixture(R"cpp(
    struct Type { long extent; long rank() const { return extent; } };
    Type shared;
    Type array[2];
    thread_local Type threadShared;
    long entry(Type local, bool choice) {
      Type &reference = shared;
      Type *pointer = &reference;
      Type *ambiguous = choice ? &shared : &local;
      return shared.rank() + pointer->rank() + local.rank() +
             ambiguous->rank() + array[choice].rank() + threadShared.rank();
    }
  )cpp", {.fieldSensitive = true});
  unsigned unique = 0, other = 0;
  for (auto node : nodes(program, DataNodeKind::Receiver)) {
    const auto access = program.dataFlow->memoryTargets(node, false);
    if (access.uniqueStorage) {
      ++unique;
      check(access.exact && !access.unknown && access.locations.size() == 1,
            "unique storage still requires one resolved location");
    } else
      ++other;
  }
  check(unique == 2 && other >= 4,
        "global direct/alias accesses are unique; frames, arrays, TLS and unions of targets are not");
}
} // namespace

void constructorReceivers() {
  const auto program = fixture(
      "struct Layout { int extent; Layout(int n):extent(n){} };"
      "int entry(int n) { Layout x(n); return x.extent; }");
  const auto receivers = nodes(program, DataNodeKind::Receiver, "Layout::Layout");
  check(receivers.size() == 1, "constructor has one distinct receiver formal");
  if (receivers.empty()) return;
  bool connected = false;
  for (const auto &edge : program.dataFlow->incoming(receivers.front()))
    if (edge.kind == DataEdgeKind::ActualFormal) {
      const auto *actual = program.dataFlow->node(edge.source);
      connected |= actual && actual->kind == DataNodeKind::Receiver;
      check(actual && actual->kind != DataNodeKind::CallResult,
            "constructor storage is not its void return value");
    }
  check(connected, "constructor receiver reuses ordinary actual/formal binding");
  const auto chain = fixture(
      "struct Base { int extent; Base(int n):extent(n){} };"
      "struct Layout : Base { Layout(int n):Base(n){} Layout():Layout(4){} };"
      "int entry() { Layout x; return x.extent; }");
  bool wroteField = false;
  for (const auto node : nodes(chain, DataNodeKind::Definition, "Base::Base")) {
    const auto access = chain.dataFlow->memoryTargets(node, true);
    if (!access.locations.empty()) {
      wroteField = true;
      check(!access.unknown && access.locations.size() == 1,
            "base initializer writes the constructed object's field");
    }
  }
  check(wroteField, "delegating and base constructors receive object storage");
  const auto returned = fixture(
      "struct Layout { int extent; Layout(int n):extent(n){} };"
      "Layout entry(int n) { return Layout(n); }");
  bool returnedField = false;
  for (const auto node : nodes(returned, DataNodeKind::Definition, "Layout::Layout")) {
    const auto access = returned.dataFlow->memoryTargets(node, true);
    returnedField |= !access.unknown && access.locations.size() == 1;
  }
  check(returnedField, "directly returned construction has receiver storage");
}

static void aggregateInitializerPositions() {
  for (bool cpp : {false, true}) {
    CallGraphSession session;
    {
      auto ast = clang::tooling::buildASTFromCodeWithArgs(
          "struct Pair { int x, y; };"
          "int entry(void) { struct Pair a = {0}, b = {1, 2};"
          "return a.x + b.y; }",
          {cpp ? "-std=c++20" : "-std=c11"}, cpp ? "pair.cpp" : "pair.c");
      check(ast && !ast->getDiagnostics().hasErrorOccurred(),
            "parse aggregates");
      session.addUnit(ast->getASTContext());
    }
    auto result = session.finalize({"entry"});
    check(result && result->dataFlow, "finalize aggregate fixture");
    const auto &graph = *result->dataFlow;
    check(std::none_of(graph.gaps().begin(), graph.gaps().end(),
                       [](const auto &gap) {
                         return gap.kind == DataGapKind::UnsupportedEffect;
                       }),
          "aggregate initializer lost its declaration position");
    for (const auto &node : graph.nodes())
      if (node.kind == DataNodeKind::Value && node.position.body.isValid())
        check(node.position.block.isValid(), "unpositioned aggregate value");
  }
}

static void integerArguments() {
  constexpr auto code = R"(
    struct Bits { unsigned n : 3; };
    void consume(int a, _Bool b, int c, int d, _Bool e, _Bool f,
                 unsigned char g, int *p, _Bool h, _Bool i, _Bool j) {}
    void entry(int x, int *p, struct Bits bits) {
      consume(x, x, x, !7, !7, !(unsigned char)256, x, p, p, bits.n, (unsigned char)x);
    }
  )";
  AnalysisOptions options;
  options.retainIntegerArguments = true;
  const auto baseline = fixture(code, {}, true);
  const auto projected = fixture(code, options, true);
  const auto &graph = *projected.dataFlow;
  const auto args = nodes(projected, DataNodeKind::Argument);
  check(args.size() == 11 && graph.integerArguments().size() == 8,
        "scalar argument inventory");
  check(baseline.dataFlow->integerArguments().empty() &&
            !baseline.dataFlow->integerArgument(args.front()) &&
            !graph.integerArgument({}),
        "disabled or invalid scalar query");
  check(projection_test::fingerprint(baseline,
                                     baseline.dataFlow->nodes().size()) ==
            projection_test::fingerprint(projected, graph.nodes().size()),
        "scalar projection changed graph");
  const IntegerType integer{32, true, false}, boolean{1, false, true},
      byte{8, false, false};
  for (auto id : args) {
    const auto slot = graph.node(id)->slot;
    const auto fact = graph.integerArgument(id);
    if (slot == 7 || slot == 8 || slot == 9) {
      check(!fact, "pointer or bit-field conversion must remain unavailable");
      continue;
    }
    check(fact && fact->argument == id && graph.node(fact->source) &&
              !graph.integerArgument(fact->source),
          "argument/source identity");
    check(path(graph, fact->source, id),
          "typed source remains a predecessor through retained conversions");
    const bool truth = slot == 1 || slot == 4 || slot == 5 || slot == 10;
    const auto conversion = truth       ? IntegerConversion::ToBoolean
                            : slot == 6 ? IntegerConversion::Integral
                                        : IntegerConversion::Identity;
    check(fact->conversion == conversion &&
              fact->from == (slot == 10 ? byte : integer) &&
              fact->to == (truth       ? boolean
                           : slot == 6 ? byte
                                       : integer),
          "wrong scalar conversion or width");
  }
  const auto cpp =
      fixture("void f(bool, int) {} void entry(int x) { f(x, x); }", options);
  check(cpp.dataFlow->integerArguments().size() == 2 &&
            cpp.dataFlow->integerArguments()[0].conversion ==
                IntegerConversion::ToBoolean &&
            cpp.dataFlow->integerArguments()[1].conversion ==
                IntegerConversion::Identity,
        "C++ mixed arguments");
}

static void integerOperations() {
  constexpr auto code = R"(
    void consume(int a, int b, _Bool c, int d, int e, int f, int g) {}
    void entry(unsigned char x, int y, int *p) {
      consume(17 - 3, x + x, !7, y && x, (int)(unsigned char)y,
              p == 0, (9 - 2) * 4);
    }
  )";
  AnalysisOptions options;
  options.retainIntegerOperations = true;
  const auto baseline = fixture(code, {}, true);
  const auto only = fixture(code, options, true);
  options.retainIntegerArguments = true;
  const auto result = fixture(code, options, true);
  const auto &g = *result.dataFlow;
  check(baseline.dataFlow->integerOperations().empty() &&
            only.dataFlow->integerArguments().empty() &&
            only.dataFlow->integerOperations().size() ==
                g.integerOperations().size(),
        "independent integer projections");
  check(projection_test::fingerprint(baseline,
                                     baseline.dataFlow->nodes().size()) ==
            projection_test::fingerprint(result, g.nodes().size()),
        "operation projection changed graph");
  std::size_t last = 0;
  for (const auto &op : g.integerOperations()) {
    check(op.result.value() > last && g.integerOperation(op.result) == &op,
          "operation ordering and lookup");
    last = op.result.value();
    for (unsigned i = 0; i < op.arity; ++i)
      check(path(g, op.operands[i].source, op.result),
            "typed operand must remain a dependency through conversion nodes");
  }
  const auto args = nodes(result, DataNodeKind::Argument);
  check(args.size() == 7 && !g.integerOperation({}), "argument inventory");
  const auto operation = [&](unsigned slot) {
    const auto arg = g.integerArgument(args.at(slot));
    check(arg && g.node(arg->argument)->slot == slot, "missing input slot");
    return g.integerOperation(arg->source);
  };
  const auto literal = [&](DataNodeId source, unsigned value) {
    const auto *op = g.integerOperation(source);
    return op && op->opcode == IntegerOpcode::Literal && !op->arity &&
           op->literal == value;
  };
  const auto *sub = operation(0);
  check(sub && sub->opcode == IntegerOpcode::Subtract && sub->arity == 2 &&
            literal(sub->operands[0].source, 17) &&
            literal(sub->operands[1].source, 3),
        "subtraction lost source order");
  const auto *sum = operation(1);
  check(sum && sum->opcode == IntegerOpcode::Add && sum->arity == 2,
        "repeated operand lost");
  for (const auto &use : sum->operands)
    check(use.from == IntegerType{8, false, false} &&
              use.to == IntegerType{32, true, false} &&
              use.conversion == IntegerConversion::Integral,
          "integer promotion lost");
  const auto *neg = operation(2);
  check(neg && neg->opcode == IntegerOpcode::LogicalNot && neg->arity == 1 &&
            literal(neg->operands[0].source, 7) && !neg->type.isBoolean &&
            g.integerArgument(args[2])->conversion ==
                IntegerConversion::ToBoolean,
        "C logical negation and use conversion conflated");
  check(!operation(3) && !operation(4) && !operation(5),
        "unsupported operation must remain absent");
  const auto *mul = operation(6);
  check(mul && mul->opcode == IntegerOpcode::Multiply && mul->arity == 2 &&
            literal(mul->operands[1].source, 4),
        "nested product");
  const auto *inner = g.integerOperation(mul->operands[0].source);
  check(inner && inner->opcode == IntegerOpcode::Subtract &&
            literal(inner->operands[0].source, 9) &&
            literal(inner->operands[1].source, 2),
        "nested operand identity");
}

static void cppIntegerOperations() {
  const auto result = fixture(R"(
    struct Flag {};
    int operator+(Flag, Flag) { return 42; }
    void consume(int, bool) {}
    void entry(Flag f, int x) { consume(f + f, !x); }
  )",
                              {.retainIntegerOperations = true});
  bool seen = false;
  for (const auto &op : result.dataFlow->integerOperations()) {
    check(op.opcode != IntegerOpcode::Add,
          "overloaded operator treated as built-in");
    if (op.opcode == IntegerOpcode::LogicalNot) {
      check(op.type.isBoolean && op.arity == 1 &&
                op.operands[0].conversion == IntegerConversion::ToBoolean,
            "C++ truth conversion lost");
      seen = true;
    }
  }
  check(seen, "C++ negation absent");
}

void callConnectionIndex() {
  DataFlowGraph graph;
  const auto formal = graph.addNode({{}, DataNodeKind::Parameter});
  const auto returned = graph.addNode({{}, DataNodeKind::Return});
  constexpr unsigned callers = 10000;
  for (unsigned i = callers; i > 0; --i) {
    const auto actual = graph.addNode({{}, DataNodeKind::Argument});
    const auto result = graph.addNode({{}, DataNodeKind::CallResult});
    const CallConnectionId connection{i};
    graph.addEdge(actual, formal, DataEdgeKind::ActualFormal, connection);
    graph.addEdge(returned, result, DataEdgeKind::Return, connection);
    graph.addEdge(actual, formal, DataEdgeKind::ActualFormal, connection);
    graph.addEdge(actual, result, DataEdgeKind::Summary);
  }
  graph.prepare();
  for (unsigned i : {1u, callers / 2, callers}) {
    std::vector<DataEdge> expected;
    for (const auto &edge : graph.edges())
      if (edge.connection == CallConnectionId{i})
        expected.push_back(edge);
    check(
        graph.callEdges(CallConnectionId{i}) == expected &&
            expected.size() == 2,
        "connection index preserves exact edges and ordering among many callers");
  }
  check(graph.callEdges({}).empty() &&
            graph.callEdges(CallConnectionId{callers + 1}).empty(),
        "invalid and absent connections do not return unrelated edges");
  const auto extra = graph.addNode({{}, DataNodeKind::Receiver});
  graph.addEdge(extra, formal, DataEdgeKind::ActualFormal, CallConnectionId{1});
  graph.prepare();
  const auto copied = graph;
  check(copied.callEdges(CallConnectionId{1}).size() == 3 &&
            copied.callEdges(CallConnectionId{2}).size() == 2,
        "prepare rebuilds the owned index after appending edges and copying");
  graph.prepare();
  check(graph.callEdges(CallConnectionId{1}) ==
            copied.callEdges(CallConnectionId{1}),
        "repeated prepare does not duplicate connection-index entries");
}

void memoryFootprints() {
  DataFlowGraph graph;
  const DataNode nodes[] = {
      {{BodyId{1}, BlockId{1}, 0}, DataNodeKind::Value},
      {{BodyId{1}, BlockId{1}, 1}, DataNodeKind::Definition}};
  graph.addBody(BodyId{1}, nodes);
  graph.addBody(BodyId{2}, {});
  const auto partition = graph.addNode({{}, DataNodeKind::Memory});
  const auto member = graph.addNode({{}, DataNodeKind::Memory});
  const auto unrelated = graph.addNode({{}, DataNodeKind::Memory});
  graph.addEdge(partition, member, DataEdgeKind::Location);
  graph.addEdge(partition, graph.localNode(BodyId{1}, 0), DataEdgeKind::Memory);
  graph.prepare();
  const auto *read = graph.memoryFootprint(BodyId{1});
  check(read && !read->unknown && !read->writes &&
            read->locations == std::vector{partition, member},
        "body memory input includes partition aliases without unrelated cells");
  check(graph.memoryFootprint(BodyId{2}) &&
            graph.memoryFootprint(BodyId{2})->locations.empty() &&
            !graph.memoryFootprint(BodyId{2})->unknown &&
            !graph.memoryFootprint(BodyId{3}),
        "captured empty body differs from unavailable footprint");
  graph.addEdge(graph.localNode(BodyId{1}, 1), unrelated, DataEdgeKind::Memory);
  graph.prepare();
  check(graph.memoryFootprint(BodyId{1})->writes &&
            graph.memoryFootprint(BodyId{1})->locations.size() == 3,
        "write footprints are rebuilt when graph edges grow");
  graph.addGap({{BodyId{1}, BlockId{1}, 0}, DataGapKind::UnknownAddress, {}});
  graph.prepare();
  const auto copy = graph;
  check(copy.memoryFootprint(BodyId{1})->unknown &&
            !copy.memoryFootprint(BodyId{2})->unknown,
        "unknown access cannot be reported as a closed footprint");
  graph.addGap({{}, DataGapKind::ProgramMemorySummary, {}});
  graph.prepare();
  check(
      !graph.memoryFootprint(BodyId{2})->unknown && graph.gaps().size() == 2,
      "program memory summary stays explicit without inventing local effects");
  graph.addGap({{}, DataGapKind::UnknownAddress, {}});
  graph.prepare();
  check(graph.memoryFootprint(BodyId{2})->unknown,
        "unlocated extraction gap prevents a closed footprint for any body");
}

void programAndLocalEffects() {
  const auto program =
      fixture("void external(int *); int pure(){return 42;}"
              "int entry(int *p){external(p); return pure();}");
  const auto &graph = *program.dataFlow;
  check(program.unknownMemoryEffects &&
            std::any_of(graph.gaps().begin(), graph.gaps().end(),
                        [](const auto &gap) {
                          return gap.kind == DataGapKind::ProgramMemorySummary;
                        }),
        "program-wide uncertainty remains in the graph");
  const auto pure =
      graph.node(nodes(program, DataNodeKind::Return, "pure").at(0))
          ->position.body;
  const auto entry =
      graph.node(nodes(program, DataNodeKind::Return).at(0))->position.body;
  check(
      graph.memoryFootprint(pure) && !graph.memoryFootprint(pure)->unknown &&
          graph.memoryFootprint(pure)->locations.empty() &&
          !graph.memoryFootprint(pure)->writes &&
          graph.memoryFootprint(entry)->unknown,
      "complete pure body stays separate from its caller's unknown external effects");
}

void aggregateMetadataFootprints() {
  auto program = fixture(R"cpp(
    struct Dimension {
      bool dynamic; long value;
      static Dimension wrap(long v) {
        return v == -1 ? Dimension{true, 0} : Dimension{false, v};
      }
      Dimension multiply(Dimension other) {
        if ((!dynamic && value == 0) || (!other.dynamic && other.value == 0))
          return {false, 0};
        if (dynamic || other.dynamic) return {true, 0};
        return {false, value * other.value};
      }
    };
    long entry(long value) {
      auto lhs = Dimension::wrap(value);
      return lhs.multiply(Dimension::wrap(3)).value;
    }
  )cpp");
  for (const char *name : {"Dimension::wrap", "Dimension::multiply"}) {
    const auto returns = nodes(program, DataNodeKind::Return, name);
    check(!returns.empty(), "metadata helper is analyzed");
    const auto body = program.dataFlow->node(returns.front())->position.body;
    const auto *footprint = program.dataFlow->memoryFootprint(body);
    check(
        footprint && !footprint->unknown,
        "aggregate construction and short-circuit conditions have closed memory footprints");
  }
}

void uninitializedOutputStorage() {
  BodyId body;
  std::vector<std::uint32_t> cells;
  const auto program = fixture(
      R"cpp(
    void descriptor(long input, long &offset, long &stride) { offset = input; stride = input + 1; }
    long entry(long input) { long offset, stride; descriptor(input, offset, stride); return offset + stride; }
  )cpp",
      {.fieldSensitive = true}, false,
      [&](const clang::FunctionDecl &fn, const clang::CFG &, BodyId id,
          const ClangDataFlow &data, const LocalDataFlow &) {
        if (fn.getNameAsString() != "entry")
          return FunctionFactObserver::result_type{};
        body = id;
        return FunctionFactObserver::result_type{
            [&](const clang::CFGElement &element, CFGPosition, CallSiteId) {
              if (const auto statement = element.getAs<clang::CFGStmt>())
                if (const auto *decls =
                        llvm::dyn_cast<clang::DeclStmt>(statement->getStmt()))
                  for (const auto *decl : decls->decls())
                    if (const auto *var = llvm::dyn_cast<clang::VarDecl>(decl);
                        var && !var->hasInit())
                      cells.push_back(data.variableNode(var));
            }};
      });
  check(cells.size() == 2 && cells[0] != NoDataIndex &&
            cells[1] != NoDataIndex && cells[0] != cells[1],
        "uninitialized output locals expose independent native identities");
  std::vector<DataNodeId> locations;
  for (auto cell : cells) {
    const auto id = program.dataFlow->localNode(body, cell);
    const auto access = program.dataFlow->memoryTargets(id, true);
    check(
        access.exact && !access.unknown && access.locations.size() == 1 &&
            !access.uniqueStorage &&
            program.dataFlow->node(id)->position.block.isValid(),
        "uninitialized declaration has positioned frame storage without global uniqueness");
    locations.push_back(access.locations.front());
  }
  check(locations[0] != locations[1],
        "output cells remain separate after AST release");
  check(path(*program.dataFlow, nodes(program, DataNodeKind::Parameter).front(),
             nodes(program, DataNodeKind::Return).front()),
        "helper output dependencies reach caller reads");
}

void integralConversionNodes() {
  unsigned conversions = 0;
  const auto program = fixture(
      R"cpp(
    long entry(long value) {
      unsigned char narrowed = static_cast<unsigned char>(value);
      if (value) return narrowed;
      return 0;
    }
  )cpp",
      {}, false,
      [&](const clang::FunctionDecl &, const clang::CFG &, BodyId,
          const ClangDataFlow &data, const LocalDataFlow &) {
        return FunctionFactObserver::result_type{[&](const clang::CFGElement
                                                         &element,
                                                     CFGPosition, CallSiteId) {
          const auto statement = element.getAs<clang::CFGStmt>();
          if (!statement)
            return;
          const auto *cast =
              llvm::dyn_cast<clang::ImplicitCastExpr>(statement->getStmt());
          if (!cast || (cast->getCastKind() != clang::CK_IntegralCast &&
                        cast->getCastKind() != clang::CK_IntegralToBoolean))
            return;
          const auto result = data.expressionNode(cast);
          const auto operand = data.expressionNode(cast->getSubExpr());
          check(result != NoDataIndex && operand != NoDataIndex &&
                    result != operand,
                "value-changing conversion must retain a distinct DFG result");
          ++conversions;
        }};
      });
  check(conversions >= 2, "Boolean and extending conversion controls reached");
  check(path(*program.dataFlow, nodes(program, DataNodeKind::Parameter).front(),
             nodes(program, DataNodeKind::Return).front()),
        "conversion dependencies survive AST release");
}

void referenceCallLoadNodes() {
  unsigned loads = 0;
  fixture(
      "long &slot(); long entry() { return slot(); }", {}, false,
      [&](const clang::FunctionDecl &, const clang::CFG &, BodyId,
          const ClangDataFlow &data, const LocalDataFlow &) {
        return FunctionFactObserver::result_type{[&](const clang::CFGElement &e,
                                                     CFGPosition, CallSiteId) {
          const auto statement = e.getAs<clang::CFGStmt>();
          const auto *cast = statement
                                 ? llvm::dyn_cast<clang::ImplicitCastExpr>(
                                       statement->getStmt())
                                 : nullptr;
          if (!cast || cast->getCastKind() != clang::CK_LValueToRValue ||
              !llvm::isa<clang::CallExpr>(cast->getSubExpr()))
            return;
          const auto value = data.expressionNode(cast);
          const auto address = data.expressionNode(cast->getSubExpr());
          check(
              value != NoDataIndex && address != NoDataIndex &&
                  value != address,
              "reference-return address and loaded value have distinct identities");
          ++loads;
        }};
      });
  check(loads == 1, "reference-return load observed");
}

void referenceCallMemoryDependencies() {
  BodyId body;
  std::uint32_t load = NoDataIndex;
  const auto program = fixture(
      "long &slot(long &value) { return value; } "
      "long entry(long initial, long updated, long unrelated) { "
      "long extent=initial; long other=unrelated; "
      "slot(extent)=updated; return slot(extent); }",
      {}, false,
      [&](const clang::FunctionDecl &function, const clang::CFG &, BodyId id,
          const ClangDataFlow &data, const LocalDataFlow &) {
        if (function.getNameAsString() != "entry")
          return FunctionFactObserver::result_type{};
        body = id;
        return FunctionFactObserver::result_type{
            [&](const clang::CFGElement &element, CFGPosition, CallSiteId) {
              const auto statement = element.getAs<clang::CFGStmt>();
              const auto *cast = statement
                                     ? llvm::dyn_cast<clang::ImplicitCastExpr>(
                                           statement->getStmt())
                                     : nullptr;
              if (cast && cast->getCastKind() == clang::CK_LValueToRValue &&
                  llvm::isa<clang::CallExpr>(cast->getSubExpr()))
                load = data.expressionNode(cast);
            }};
      });
  check(load != NoDataIndex, "reference-call memory load observed");
  const auto loaded = program.dataFlow->localNode(body, load);
  const auto targets = program.dataFlow->memoryTargets(loaded, false);
  check(!targets.unknown && targets.locations.size() == 1,
        "reference-return load reads its existing PTA referent");
  const auto inputs = nodes(program, DataNodeKind::Parameter);
  const auto returned = nodes(program, DataNodeKind::Return).at(0);
  check(path(*program.dataFlow, inputs.at(1), loaded) &&
            path(*program.dataFlow, loaded, returned),
        "write through returned reference reaches subsequent native load");
  check(!path(*program.dataFlow, inputs.at(2), returned),
        "reference-return access does not merge unrelated storage");
}

void referenceBindingNodes() {
  std::set<std::uint32_t> bindings;
  const auto program = fixture(
      "long entry(long *p) { auto &r = *p; auto &s = r; s = 9; return r; }", {},
      false,
      [&](const clang::FunctionDecl &, const clang::CFG &, BodyId,
          const ClangDataFlow &data, const LocalDataFlow &) {
        return FunctionFactObserver::result_type{[&](const clang::CFGElement
                                                         &element,
                                                     CFGPosition, CallSiteId) {
          const auto statement = element.getAs<clang::CFGStmt>();
          const auto *decls =
              statement ? llvm::dyn_cast<clang::DeclStmt>(statement->getStmt())
                        : nullptr;
          if (!decls)
            return;
          for (const auto *decl : decls->decls()) {
            const auto *var = llvm::dyn_cast<clang::VarDecl>(decl);
            if (!var || !var->getType()->isReferenceType())
              continue;
            const auto binding = data.variableNode(var);
            check(
                binding != NoDataIndex &&
                    binding != data.expressionNode(var->getInit()) &&
                    bindings.insert(binding).second,
                "each reference binding is distinct from its initializer value");
          }
        }};
      });
  check(
      bindings.size() == 2 && !program.dataFlow->gaps().empty() &&
          std::all_of(program.dataFlow->gaps().begin(),
                      program.dataFlow->gaps().end(),
                      [](const auto &gap) {
                        return gap.kind == DataGapKind::UnknownAddress;
                      }),
      "reference binding retains conservative uncertainty for an unconstrained input pointer");
}

int main() {
  integerOperations();
  cppIntegerOperations();
  integerArguments();
  aggregateInitializerPositions();

  referenceCallMemoryDependencies();
  referenceCallLoadNodes();
  referenceBindingNodes();
  integralConversionNodes();
  uninitializedOutputStorage();
  aggregateMetadataFootprints();
  programAndLocalEffects();
  memoryFootprints();
  callConnectionIndex();
  constructorReceivers();
  uniqueGlobalStorage();
  entryObjectStorage();
  fieldIdentity();
  scalarUpdates();
  singleArgumentUpdate();
  subscriptUpdate();
  localFlow();
  memoryFlow();
  calls();
  fieldsAndModels();
  implicitDestructor();
  destructorExpressions();
  unavailableDestructor();
  snapshots();
  methodReceivers();
}
