#include "../src/clang/PlainCRecord.h"
#include "CallGraphPTA.h"
#include "ClangDataFlow.h"
#include "clang/AST/ExprCXX.h"
#include "clang/Analysis/CFG.h"
#include "clang/Tooling/Tooling.h"
#include <cstdlib>
#include <iostream>
#include <set>

using namespace wpgkit;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

struct Evidence {
  std::set<const clang::Stmt *> seen;
  BodyId body;
  std::vector<std::uint32_t> array, borrowed;
  unsigned ordinaryReads = 0, lambdaValues = 0, lambdaReferences = 0,
           captures = 0, incompleteQueries = 0;
};

void project(Evidence &e, const ClangDataFlow &data, const clang::Stmt *stmt) {
  if (!stmt || !e.seen.insert(stmt).second)
    return;
  if (!llvm::isa<clang::LambdaExpr>(stmt))
    for (const auto *child : stmt->children())
      project(e, data, child);
  const auto *expr = llvm::dyn_cast<clang::Expr>(stmt);
  if (!expr)
    return;
  if (const auto *record = expr->getType()->getAsCXXRecordDecl();
      record && !record->getDefinition()) {
    ++e.incompleteQueries;
    check(data.objectFields(expr).empty(),
          "opaque metadata has no aggregate storage projection");
  }
  const auto access = data.storageAccess(expr);
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(expr);
      member && member->isArrow()) {
    ++e.ordinaryReads;
    check(access.record && access.field == 1 && access.fields.empty() &&
              !access.selector && !access.local,
          "pointer field uses the current pointer, never its initializer");
  }
  if (llvm::isa<clang::ArraySubscriptExpr>(expr)) {
    check(access.selector && access.fields.size() == 2 && access.local,
          "array element selection");
    e.array = access.fields;
  }
  if (const auto fields = data.borrowedRecord(expr); !fields.empty())
    e.borrowed = fields;
  if (const auto inits = data.initializations(expr))
    for (const auto &init : *inits) {
      check(init.field != NoDataIndex,
            "initializer reuses extracted field event");
      if (llvm::isa<clang::LambdaExpr>(expr)) {
        if (init.reference) {
          ++e.lambdaReferences;
          check(init.referent != NoDataIndex,
                "reference capture reuses value identity");
        } else
          ++e.lambdaValues;
      }
    }
}

void storageProjection() {
  Evidence evidence;
  FunctionFactObserver observer =
      [&](const clang::FunctionDecl &function, const clang::CFG &, BodyId body,
          const ClangDataFlow &data, const LocalDataFlow &) -> CFGFactObserver {
    evidence.captures += data.capturedReads().size();
    if (function.getNameAsString() != "entry")
      return {};
    evidence.body = body;
    return [&, view = &data](const clang::CFGElement &element, CFGPosition,
                             CallSiteId) {
      if (const auto statement = element.getAs<clang::CFGStmt>())
        project(evidence, *view, statement->getStmt());
    };
  };
  auto ast = clang::tooling::buildASTFromCodeWithArgs(R"cpp(
    struct Slots { long first, second; };
    struct Opaque;
    long entry(bool choose, unsigned i, Opaque &opaque) {
      (void)opaque;
      Slots x{1, 2}, y{3, 4};
      Slots *p = choose ? &x : &y;
      long before = p->second;
      p = &x;
      long after = p->second;
      long dims[2] = {4, 5};
      auto use = [&x, y] { return x.first + y.second; };
      return before + after + dims[i] + use();
    }
  )cpp",
                                                      {"-std=c++20"});
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse storage tasks");
  CallGraphSession session(nullptr, observer, {}, {.fieldSensitive = true});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto program = session.finalize({"entry"});
  check(static_cast<bool>(program), "finish without AST");
  check(evidence.incompleteQueries > 0,
        "incomplete class projection exercised during native extraction");
  check(evidence.ordinaryReads == 2,
        "conditional and reassigned pointer paths");
  check(evidence.lambdaValues == 1 && evidence.lambdaReferences == 1 &&
            evidence.captures == 2,
        "capture correspondence");
  check(evidence.borrowed.size() == 2 && !evidence.array.empty(),
        "borrowed record and array projections");
  for (const auto &fields : {evidence.array, evidence.borrowed})
    for (auto field : fields) {
      const auto id = program->dataFlow->localNode(evidence.body, field);
      const auto access = program->dataFlow->memoryTargets(id, true);
      check(access.exact && !access.unknown && access.locations.size() == 1,
            "projected field resolves through authoritative WPG storage");
    }
}

void copiedSourceProjection() {
  unsigned reads = 0, absent = 0;
  BodyId body;
  std::set<const clang::Stmt *> seen;
  std::vector<std::uint32_t> fields;
  FunctionFactObserver observer =
      [&](const clang::FunctionDecl &function, const clang::CFG &, BodyId id,
          const ClangDataFlow &data, const LocalDataFlow &) -> CFGFactObserver {
    if (function.getNameAsString() != "capture")
      return {};
    body = id;
    return [&, view = &data](const clang::CFGElement &element, CFGPosition,
                             CallSiteId) {
      auto inspect = [&](auto &&self, const clang::Stmt *statement) -> void {
        if (!statement || !seen.insert(statement).second)
          return;
        for (const auto *child : statement->children())
          self(self, child);
        const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(statement);
        if (!ref)
          return;
        const auto name = ref->getDecl()->getNameAsString();
        if (name == "first") {
          auto current = view->copiedSourceFields(ref);
          check(
              current.size() == 2 && (fields.empty() || fields == current),
              "separate references to one source share existing field accesses");
          fields = std::move(current);
          ++reads;
        } else if (name == "second" || name == "borrowed") {
          check(
              view->copiedSourceFields(ref).empty(),
              "no copied source invented for another object or borrowed reference");
          ++absent;
        }
      };
      if (const auto statement = element.getAs<clang::CFGStmt>())
        inspect(inspect, statement->getStmt());
    };
  };
  auto ast = clang::tooling::buildASTFromCodeWithArgs(
      "struct Handle { const void *owner; long dimension; }; void use(const Handle&);"
      "struct Capture { Handle handle; long tag; };"
      "Capture capture(Handle first, Handle second, Handle &borrowed) {"
      "Capture copy{first, 4}; use(first); use(second); use(borrowed); return copy; }",
      {"-std=c++20"});
  check(ast && !ast->getDiagnostics().hasErrorOccurred(),
        "parse captured metadata");
  CallGraphSession session(nullptr, observer, {}, {.fieldSensitive = true});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto program = session.finalize({"capture"});
  check(bool(program) && reads >= 2 && absent >= 2,
        "exercise source identity resolution");
  for (auto field : fields)
    check(program->dataFlow->node(program->dataFlow->localNode(body, field)) !=
              nullptr,
          "field access survives AST release as an existing graph node");
}

void constructedProjection() {
  BodyId body;
  std::vector<std::uint32_t> fields;
  unsigned constructions = 0;
  FunctionFactObserver observer =
      [&](const clang::FunctionDecl &function, const clang::CFG &, BodyId id,
          const ClangDataFlow &data, const LocalDataFlow &) -> CFGFactObserver {
    if (function.getNameAsString() != "entry")
      return {};
    body = id;
    return [&, view = &data](const clang::CFGElement &element, CFGPosition,
                             CallSiteId) {
      const auto statement = element.getAs<clang::CFGStmt>();
      const auto *ctor =
          statement
              ? llvm::dyn_cast<clang::CXXConstructExpr>(statement->getStmt())
              : nullptr;
      if (!ctor || ctor->getConstructor()->isCopyOrMoveConstructor())
        return;
      const auto projected = view->objectFields(ctor);
      check(
          projected.size() == 2 && projected == view->objectFields(ctor),
          "constructor storage exposes stable scalar leaves, including nested records");
      check(
          view->copiedFields(ctor).empty(),
          "storage projection must not assert a structural copy or initialization");
      fields.insert(fields.end(), projected.begin(), projected.end());
      ++constructions;
    };
  };
  auto ast = clang::tooling::buildASTFromCodeWithArgs(R"cpp(
    struct Status { bool accepted; long rank; Status(bool, long); };
    struct Nested { struct Payload { bool accepted; long rank; } payload;
                    Nested(bool, long); };
    void consume(Status, Nested);
    Status entry(bool valid, long rank) {
      Status local(valid, rank);
      consume(local, Nested(valid, rank));
      return Status(valid, rank);
    }
  )cpp",
                                                      {"-std=c++20"});
  check(ast && !ast->getDiagnostics().hasErrorOccurred(), "parse constructors");
  CallGraphSession session(nullptr, observer, {}, {.fieldSensitive = true});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto program = session.finalize({"entry"});
  check(bool(program) && constructions == 3,
        "observe local, argument and return construction");
  const std::set<std::uint32_t> unique(fields.begin(), fields.end());
  check(unique.size() == fields.size(), "independent object field identities");
  for (const auto field : fields) {
    const auto node = program->dataFlow->localNode(body, field);
    const auto read = program->dataFlow->memoryTargets(node, false);
    check(!read.locations.empty(),
          "projected fields retain WPG memory locations after AST release");
  }
  check(std::any_of(program->calls.begin(), program->calls.end(),
                    [](const auto &call) { return call.unresolved; }),
        "unmodeled constructors remain conservative external calls");
}
void cStorageProjection() {
  Evidence evidence;
  FunctionFactObserver observer =
      [&](const clang::FunctionDecl &function, const clang::CFG &, BodyId body,
          const ClangDataFlow &data, const LocalDataFlow &) -> CFGFactObserver {
    if (function.getNameAsString() != "entry")
      return {};
    evidence.body = body;
    return [&, view = &data](const clang::CFGElement &element, CFGPosition,
                             CallSiteId) {
      if (const auto statement = element.getAs<clang::CFGStmt>())
        project(evidence, *view, statement->getStmt());
    };
  };
  auto ast =
      clang::tooling::buildASTFromCodeWithArgs(R"c(
    union Choice { int integer; float real; };
    struct Bits { unsigned flag : 1; };
    struct Device { volatile int value; };
    struct Nested { struct Bits bits; };
    typedef struct { int first; int second; } Slots;
    int entry(int value) {
      Slots x = {.second = value, .first = 1};
      Slots *p = &x;
      return p->second;
    }
  )c",
                                               {"-xc", "-std=c11"}, "slots.c");
  check(ast && !ast->getDiagnostics().hasErrorOccurred(), "parse C slots");
  unsigned excluded = 0;
  for (const auto *decl :
       ast->getASTContext().getTranslationUnitDecl()->decls())
    if (const auto *record = llvm::dyn_cast<clang::RecordDecl>(decl);
        record && record->getIdentifier() && record->isCompleteDefinition()) {
      check(!plainCRecord(record), "unsupported C layout was accepted");
      ++excluded;
    }
  check(excluded == 4, "missing C layout exclusion controls");
  CallGraphSession session(nullptr, observer, {}, {.fieldSensitive = true});
  session.addUnit(ast->getASTContext());
  ast.reset();
  auto program = session.finalize({"entry"});
  check(static_cast<bool>(program), "finalize C slots without AST");
  check(evidence.ordinaryReads == 1 && evidence.borrowed.size() == 2 &&
            evidence.borrowed[0] != evidence.borrowed[1],
        "C member access and distinct initializer events");
  for (auto field : evidence.borrowed)
    check(program->dataFlow->localNode(evidence.body, field).isValid(),
          "C initializer belongs to the finalized graph");
}
} // namespace

int main() {
  cStorageProjection();
  constructedProjection();
  storageProjection();
  copiedSourceProjection();
}
