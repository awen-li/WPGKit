#include "ClangCFGLifter.h"
#include "Clang18.h"
#include "ClangCFGEdges.h"
#include "clang/Analysis/CFG.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/StmtCXX.h"

namespace wpgkit {

BlockId ClangCFGLifter::blockId(const clang::CFGBlock &block) {
  return BlockId{static_cast<std::uint64_t>(block.getBlockID()) + 1};
}

namespace {
bool hasCallSplit(const clang::CFGBlock &block) {
  // Clang CFGBuilder::VisitCallExpr creates the normal successor first, then
  // the EH successor. Restrict this annotation to its returning-call shape.
  if (block.empty() || block.getTerminator().isValid() ||
      block.hasNoReturnElement() || block.succ_size() != 2)
    return false;
  const auto last = block.rbegin()->getAs<clang::CFGStmt>();
  return last && llvm::isa<clang::CallExpr>(last->getStmt());
}

std::optional<CFGEventKind> eventKind(const clang::CFGElement &element) {
  if (const auto statement = element.getAs<clang::CFGStmt>())
    if (const auto *call =
            llvm::dyn_cast<clang::CallExpr>(statement->getStmt());
        call && llvm::isa<clang::CXXPseudoDestructorExpr>(
                    call->getCallee()->IgnoreParenImpCasts()))
      return CFGEventKind::LifetimeEnds;
  using K = clang::CFGElement;
  switch (element.getKind()) {
  case K::Initializer:
    return CFGEventKind::Initializer;
  case K::ScopeBegin:
    return CFGEventKind::ScopeBegin;
  case K::ScopeEnd:
    return CFGEventKind::ScopeEnd;
  case K::NewAllocator:
    return CFGEventKind::NewAllocator;
  case K::LifetimeEnds:
    return CFGEventKind::LifetimeEnds;
  case K::LoopExit:
    return CFGEventKind::LoopExit;
  case K::Statement:
    return CFGEventKind::Statement;
  case K::Constructor:
    return CFGEventKind::Constructor;
  case K::CXXRecordTypedCall:
    return CFGEventKind::RecordTypedCall;
  case K::AutomaticObjectDtor:
    return CFGEventKind::AutomaticObjectDtor;
  case K::DeleteDtor:
    return CFGEventKind::DeleteDtor;
  case K::BaseDtor:
    return CFGEventKind::BaseDtor;
  case K::MemberDtor:
    return CFGEventKind::MemberDtor;
  case K::TemporaryDtor:
    return CFGEventKind::TemporaryDtor;
  case K::CleanupFunction:
    return CFGEventKind::CleanupFunction;
  }
  return std::nullopt;
}

std::optional<CFGTerminatorKind>
terminatorKind(clang::CFGTerminator terminator) {
  if (!terminator.isValid())
    return std::nullopt;
  switch (terminator.getKind()) {
  case clang::CFGTerminator::StmtBranch:
    return CFGTerminatorKind::StatementBranch;
  case clang::CFGTerminator::TemporaryDtorsBranch:
    return CFGTerminatorKind::TemporaryDtorsBranch;
  case clang::CFGTerminator::VirtualBaseBranch:
    return CFGTerminatorKind::VirtualBaseBranch;
  }
  return std::nullopt;
}

// Require both source witnesses. A catch label, successor order or an
// adjacent CFG offset alone does not establish the kind of a continuation.
void classifyContinuation(const clang::CFGBlock &source, CFGBlock &block) {
  if (source.empty() || source.getTerminator().isValid() ||
      block.successors.size() != 2 || source.hasNoReturnElement())
    return;
  const auto stmt = source.back().getAs<clang::CFGStmt>();
  if (!stmt)
    return;
  const auto *call = llvm::dyn_cast<clang::CallExpr>(stmt->getStmt());
  if (!call || !call->getDirectCallee())
    return;

  const clang::CXXTryStmt *dispatch = nullptr;
  const clang::CFGBlock *resume = nullptr;
  CFGSuccessor *normal = nullptr, *exceptional = nullptr;
  unsigned index = 0;
  for (const auto &successor : source.succs()) {
    auto &edge = block.successors[index++];
    const auto *target = successor.getReachableBlock();
    if (!target || edge.pruned)
      return;
    if (const auto *handler = llvm::dyn_cast_or_null<clang::CXXTryStmt>(
            target->getTerminatorStmt())) {
      if (!target->empty())
        return;
      dispatch = handler;
      exceptional = &edge;
    } else {
      resume = target;
      normal = &edge;
    }
  }
  if (!dispatch || !resume || resume->getLabel())
    return;

  const auto *body = dispatch->getTryBlock();
  // Exclude preceding local declarations with possible cleanup obligations.
  if (body->size() < 2 || body->body_front() != call)
    return;
  const auto *next = body->body_begin()[1];
  for (const auto &element : *resume) {
    const auto event = element.getAs<clang::CFGStmt>();
    if (!event)
      return;
    if (event->getStmt() == next) {
      normal->continuation = CallContinuation::NextStatement;
      exceptional->continuation = CallContinuation::ExceptionDispatch;
      return;
    }
  }
}

void classifyExit(const clang::FunctionDecl &function,
                  const clang::CFGBlock &source, BlockId exit,
                  CFGBlock &block) {
  if (source.empty() || source.hasNoReturnElement())
    return;
  const auto last = source.back().getAs<clang::CFGStmt>();
  if (!last)
    return;
  const auto *stmt = last->getStmt();
  if (block.successors.size() == 1 && !source.getTerminator().isValid()) {
    auto &edge = block.successors.front();
    if (edge.reachable != exit || edge.pruned)
      return;
    if (llvm::isa<clang::ReturnStmt>(stmt))
      edge.exitWitness = ExitWitness::ReturnStatement;
    else if (llvm::isa<clang::CXXThrowExpr>(stmt))
      edge.exitWitness = ExitWitness::ThrowExpression;
    return;
  }

  // A final void if with no else can bypass its then statement. Require
  // positive evidence for both arms, independent of CFG successor order.
  const auto *branch =
      llvm::dyn_cast_or_null<clang::IfStmt>(source.getTerminatorStmt());
  if (!branch || branch->getElse() || branch->getCond() != stmt ||
      branch->getInit() || branch->getConditionVariable() ||
      block.successors.size() != 2 || !function.getReturnType()->isVoidType())
    return;
  const auto *body = llvm::dyn_cast<clang::CompoundStmt>(function.getBody());
  if (!body || body->size() != 1 || body->body_front() != branch ||
      !llvm::isa<clang::ReturnStmt, clang::CXXThrowExpr>(branch->getThen()))
    return;
  CFGSuccessor *fallthrough = nullptr;
  CFGSuccessor *thenEdge = nullptr;
  unsigned index = 0;
  for (const auto &successor : source.succs()) {
    auto &edge = block.successors[index++];
    const auto *target = successor.getReachableBlock();
    if (!target || edge.pruned)
      return;
    if (edge.reachable == exit)
      fallthrough = &edge;
    else if (!target->empty()) {
      const auto end = target->back().getAs<clang::CFGStmt>();
      if (end && end->getStmt() == branch->getThen())
        thenEdge = &edge;
    }
  }
  if (!fallthrough || !thenEdge)
    return;
  fallthrough->exitWitness = ExitWitness::VoidFallthrough;

  // Only a direct Boolean parameter read. Do not transfer polarity through
  // negation, conversions, compound expressions or calls.
  const auto *read = llvm::dyn_cast<clang::ImplicitCastExpr>(stmt);
  if (!read || read->getCastKind() != clang::CK_LValueToRValue)
    return;
  const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(read->getSubExpr());
  if (!ref || !llvm::isa<clang::ParmVarDecl>(ref->getDecl()) ||
      !ref->getType()->isBooleanType() || ref->getType().isVolatileQualified())
    return;
  thenEdge->lastCondition = true;
  fallthrough->lastCondition = false;
}

llvm::Error failure(const char *message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), "%s", message);
}

} // namespace

llvm::Expected<FunctionCFG> ClangCFGLifter::lift(
    const clang::FunctionDecl &function, clang::ASTContext &context,
    FunctionId id,
    llvm::function_ref<void(const clang::CFGElement &, PointId, BlockId,
                            std::uint64_t)>
        capture,
    llvm::function_ref<void(clang::CFG *)> prepareFacts) const {
  if (!id.isValid() || !function.hasBody())
    return failure("CFG lift requires a valid function ID and a body");

  clang::CFG::BuildOptions options;
  options.AddInitializers = true;
  options.AddImplicitDtors = true;
  options.AddTemporaryDtors = true;
  options.AddEHEdges = true;
  auto source =
      clang::CFG::buildCFG(&function, function.getBody(), &context, options);
  if (prepareFacts)
    prepareFacts(source.get());
  if (!source)
    return failure("Clang could not construct the function CFG");

  std::vector<CFGBlock> blocks(source->size());
  const auto rangeEntries = rangeConditionEntries(*source);
  std::uint64_t nextPoint = 0;
  for (const clang::CFGBlock *original : *source) {
    const auto index = original->getBlockID();
    if (index >= blocks.size())
      return failure("Clang CFG block ID is out of range");
    auto &block = blocks[index];
    block.id = blockId(*original);
    for (const clang::CFGElement &element : *original) {
      const auto kind = eventKind(element);
      if (!kind)
        return failure("Clang CFG contains an unsupported event kind");
      const PointId point{id, nextPoint++};
      block.events.push_back({point, *kind});
      if (capture)
        capture(element, point, block.id, block.events.size() - 1);
    }
    const auto terminator = original->getTerminator();
    block.terminator = terminatorKind(terminator);
    if (terminator.isValid() && !block.terminator)
      return failure("Clang CFG contains an unsupported terminator kind");
    const bool callSplit = hasCallSplit(*original);
    for (const auto &successor : original->succs()) {
      CFGSuccessor edge;
      if (callSplit)
        edge.flow = block.successors.empty() ? CFGFlowKind::CallNormal
                                             : CFGFlowKind::CallExceptional;
      if (const auto *target = successor.getReachableBlock())
        edge.reachable =
            blockId(*rangeSuccessor(rangeEntries, original, target));
      if (const auto *target = successor.getPossiblyUnreachableBlock())
        edge.pruned = blockId(*rangeSuccessor(rangeEntries, original, target));
      block.successors.push_back(edge);
    }
    classifyContinuation(*original, block);
    classifyExit(function, *original, blockId(source->getExit()), block);
  }
  for (const auto &block : blocks)
    if (!block.id.isValid())
      return failure("Clang CFG has a missing block ID");
  return FunctionCFG{id, blockId(source->getEntry()),
                     blockId(source->getExit()), std::move(blocks)};
}

} // namespace wpgkit
