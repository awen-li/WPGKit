#include "CallGraphPTA.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>

using namespace wpgkit;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

std::set<std::string> targets(const CallGraphResult &result) {
  std::set<std::string> names;
  for (const auto &call : result.calls)
    if (result.metadata.text(result.names.at(call.caller)) == "entry")
      for (auto id : call.targets)
        names.emplace(result.metadata.text(result.names.at(id)));
  return names;
}

CallGraphResult analyze(const std::string &code, bool fields) {
  auto ast = clang::tooling::buildASTFromCodeWithArgs(code, {"-std=c11"},
                                                      "record-initializer.c");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(), "parse C control");
  AnalysisOptions options;
  options.fieldSensitive = fields;
  options.retainPointerTargets = true;
  options.retainCallableTargets = true;
  CallGraphSession session(nullptr, {}, ExternalModules{}, options);
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto open = session.analyze({"entry"});
  check(bool(open), "analyze after AST destruction");
  const auto before = targets(*open);
  auto result = session.finalize({"entry"});
  check(bool(result), "finalize C control");
  check(targets(*result) == before, "finalization preserves known targets");
  auto repeated = session.finalize({"entry"});
  check(repeated && repeated->statistics == result->statistics &&
            repeated->dataFlow == result->dataFlow,
        "repeated finalization reuses the result");
  return std::move(*result);
}

const std::string prelude = R"c(
typedef void (*Callback)(void *);
void first(void *p) { (void)p; }
void second(void *p) { (void)p; }
)c";

void storageDurations(bool fields) {
  for (bool nested : {false, true}) {
    const std::string layout =
        nested
            ? "struct Header { long count; }; struct Type { struct Header base; Callback cb; };"
            : "struct Type { Callback cb; };";
    const std::string declarations =
        nested
            ? "struct Type type = {{1}, first}; struct Object object = {&type};"
            : "struct Type type = {first}; struct Object object = {&type};";
    for (unsigned duration = 0; duration < 3; ++duration) {
      auto decls = declarations;
      if (duration == 1) {
        decls.insert(decls.find("struct Object object"), "static ");
        decls.insert(0, "static ");
      }
      const auto code =
          prelude + layout + "struct Object { struct Type *type; };" +
          (duration == 2 ? decls : "") + "void entry(void) {" +
          (duration == 2 ? "" : decls) + "object.type->cb(&object);}";
      check(targets(analyze(code, fields)) == std::set<std::string>{"first"},
            "recover initializer across storage durations and nested headers");
    }
  }
}

void nestedAndDesignated(bool fields) {
  const auto code = prelude + R"c(
    struct Inner { Callback cb; };
    struct Outer { int tag; struct Inner inner; Callback unused; };
    struct Outer record = {.inner = {.cb = first}, .tag = 7};
    void entry(void) { record.inner.cb(&record); }
  )c";
  check(targets(analyze(code, fields)) == std::set<std::string>{"first"},
        "nested designated field uses its semantic initializer position");
}

void subsequentWrites(bool fields) {
  const auto code = prelude + R"c(
    struct Type { Callback cb; };
    struct Type record = {first};
    void entry(void) { record.cb = second; record.cb(&record); }
  )c";
  check(targets(analyze(code, fields)) ==
            std::set<std::string>{"first", "second"},
        "flow-insensitive initializer and later write retain both targets");
  const auto unknown = prelude + R"c(
    struct Type { Callback cb; };
    struct Type record = {first};
    void entry(Callback supplied) { record.cb = supplied; record.cb(&record); }
  )c";
  const auto result = analyze(unknown, fields);
  check(targets(result).contains("first"),
        "unknown write retains known target");
  bool unresolved = false;
  for (const auto &call : result.calls)
    if (result.metadata.text(result.names.at(call.caller)) == "entry")
      unresolved |= call.unresolved;
  check(unresolved, "unknown later write must not become complete");
}

void boundaries(bool fields) {
  for (const auto &shape :
       {"union Type { Callback cb; long other; };",
        "struct Type { unsigned tag : 1; Callback cb; };",
        "struct Type { int data[2]; Callback cb; };",
        "struct Type { volatile int tag; Callback cb; };"}) {
    const std::string keyword =
        std::string(shape).starts_with("union") ? "union" : "struct";
    const auto code = prelude + shape + R"c(
        void entry(void) {
          )c" + keyword + R"c( Type record = {.cb = first};
          record.cb(&record);
        })c";
    const auto result = analyze(code, fields);
    check(targets(result).empty(), "unsupported layout not newly interpreted");
    check(result.calls.size() == 1 && result.calls.front().unresolved,
          "unsupported layout remains unresolved");
  }
  const auto null = analyze(prelude + R"c(
    struct Type { Callback cb; };
    struct Type record = {0};
    void entry(void) { if (record.cb) record.cb(&record); }
  )c",
                            fields);
  check(targets(null).empty(), "null initializer must not invent a target");
}
} // namespace

int main() {
  for (bool fields : {false, true}) {
    storageDurations(fields);
    nestedAndDesignated(fields);
    subsequentWrites(fields);
    boundaries(fields);
  }
}
