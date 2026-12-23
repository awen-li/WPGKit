#pragma once

#include "LocalDataFlow.h"
#include <functional>
#include <set>

namespace clang {
class Expr;
class BinaryOperator;
class UnaryOperator;
} // namespace clang

namespace wpgkit {

// Observes the existing body visitor. It never walks a body independently or
// computes reaching definitions. All AST-keyed state dies with that body.
class ClangDataFlow final {
public:
  using Pointer = std::function<Andersen::Node(const clang::Expr *)>;
  using Storage = std::function<Andersen::Node(const clang::ValueDecl *)>;
  ClangDataFlow(FunctionDataFlow &facts, const LocalDataFlow &locals,
                BodyId body, Pointer pointer, Storage storage, Pointer address,
                Storage capture);
  void statement(const clang::Stmt *statement);

  // Retain an already computed pointer value; never request new PTA work.
  void associate(const clang::Stmt *statement, std::uint32_t pointer,
                 bool unsupported = false) {
    facts_.associate(statementNode(statement), pointer, unsupported);
  }
  void variable(const clang::VarDecl *variable);
  void parameters(const clang::FunctionDecl &function);
  void field(std::uint32_t address, const clang::Expr *initializer);

  void beginObjectProjection(const clang::Expr *expression) {
    projectedObjects_[expression].clear();
  }

  // Read projections of constructed storage; no initialization is inferred.
  void constructedField(std::uint32_t address, const clang::Expr *expression);
  void copyField(std::uint32_t source, std::uint32_t destination,
                 const clang::Expr *expression, bool topLevel);
  [[nodiscard]] std::span<const std::pair<std::uint32_t, std::uint32_t>>
  copiedFields(const clang::Expr *) const;
  // Existing source-side field accesses from trivial copies of this local.
  [[nodiscard]] std::vector<std::uint32_t>
  copiedSourceFields(const clang::Expr *) const;
  void assignment(const clang::BinaryOperator *assignment);
  void increment(const clang::UnaryOperator *expression);
  void call(const clang::Expr *expression, CallSiteId site,
            std::span<const clang::Expr *const> arguments,
            std::vector<std::uint32_t> pointers, std::uint32_t receiver,
            const clang::FunctionDecl *callee);
  void constructionReceiver(CallSiteId site, std::uint32_t receiver);
  void destructor(CallSiteId site, CFGPosition position,
                  const clang::VarDecl *object = nullptr);
  void unknown();
  // Reuse the existing expression node when a downstream fact consumer needs
  // to attach an observation. This does not repeat reaching-definition work.
  [[nodiscard]] std::uint32_t
  expressionNode(const clang::Expr *expression) const;
  [[nodiscard]] std::uint32_t statementNode(const clang::Stmt *statement) const;
  [[nodiscard]] const DataCall *callFacts(CallSiteId site) const;
  [[nodiscard]] std::uint32_t
  variableNode(const clang::VarDecl *variable) const;

  [[nodiscard]] std::uint32_t receiverNode() const {
    return facts_.receiver;
  }

  [[nodiscard]] std::uint32_t fieldNode(const clang::Expr *initializer) const;

  // Transient projections of existing extraction facts. Expressions are
  // borrowed only during the observer callback; retain numeric nodes only.
  struct StorageAccess final {
    std::vector<std::uint32_t> fields;
    const clang::Expr *selector = nullptr;
    const clang::Expr *record = nullptr;
    std::uint32_t field = NoDataIndex;
    bool local = false; // Current-frame candidate; not global uniqueness.
  };

  struct Initialization final {
    const clang::Expr *value;
    std::uint32_t field, referent = NoDataIndex;
    bool reference = false;
  };

  [[nodiscard]] std::vector<std::uint32_t> objectFields(const clang::Expr *) const;
  [[nodiscard]] StorageAccess storageAccess(const clang::Expr *) const;
  // Ordered existing events for an initialized local record. A client must
  // account for recursive frames before treating its cells as unique.
  [[nodiscard]] std::vector<std::uint32_t>
  borrowedRecord(const clang::Expr *) const;
  [[nodiscard]] std::optional<std::vector<Initialization>>
  initializations(const clang::Expr *) const;
  [[nodiscard]] std::vector<std::uint32_t> capturedReads() const;

private:
  std::uint32_t node(const clang::Stmt *statement);
  void memory(const clang::Expr *expression, std::uint32_t event, bool write);
  void read(const clang::DeclRefExpr *expression, std::uint32_t event);
  void valueEdge(const clang::Stmt *source, std::uint32_t target);
  std::optional<IntegerOperandT<std::uint32_t>>
  integerOperand(const clang::Expr *arg) const;
  void integerOperation(const clang::Expr *expr, std::uint32_t result);
  void callReceiver(const clang::Expr *expression, DataCall &call);
  FunctionDataFlow &facts_;
  const LocalDataFlow &locals_;
  const clang::FunctionDecl *function_ =
      nullptr; // Borrowed for this body only.
  BodyId body_;
  Pointer pointer_;
  Pointer address_;
  Storage storage_;
  Storage capture_;
  std::map<const clang::VarDecl *, std::uint32_t> captures_;
  std::map<const clang::VarDecl *, std::uint32_t> localBindings_;
  std::map<const clang::Stmt *, std::uint32_t> nodes_;
  std::set<const clang::Stmt *> observed_;
  std::map<CallSiteId, std::size_t> calls_;
  std::map<const clang::Expr *, std::uint32_t> fields_;
  std::map<const clang::Expr *,
           std::vector<std::pair<std::uint32_t, std::uint32_t>>>
      copies_;
  std::map<const clang::Expr *, std::vector<std::uint32_t>> projectedObjects_;
};

} // namespace wpgkit
