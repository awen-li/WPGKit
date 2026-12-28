#include "ClangDataFlow.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/ExprCXX.h"

namespace wpgkit {

namespace {
const clang::Stmt *canonical(const clang::Stmt *statement) {
  if (const auto *expr = llvm::dyn_cast_or_null<clang::Expr>(statement)) {
    for (;;) {
      expr = expr->IgnoreParens();
      const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr);
      if (!cast || cast->getCastKind() == clang::CK_IntegralCast ||
          cast->getCastKind() == clang::CK_IntegralToBoolean ||
          (cast->getCastKind() == clang::CK_LValueToRValue &&
           llvm::isa<clang::CallExpr>(cast->getSubExpr()->IgnoreParens())))
        return expr;
      expr = cast->getSubExpr();
    }
  }
  return statement;
}
} // namespace

ClangDataFlow::ClangDataFlow(FunctionDataFlow &facts,
                             const LocalDataFlow &locals, BodyId body,
                             Pointer pointer, Storage storage, Pointer address,
                             Storage capture)
    : facts_(facts), locals_(locals), body_(body), pointer_(std::move(pointer)),
      address_(std::move(address)), storage_(std::move(storage)),
      capture_(std::move(capture)) {}

std::uint32_t
ClangDataFlow::expressionNode(const clang::Expr *expression) const {
  return statementNode(expression);
}

std::uint32_t ClangDataFlow::statementNode(const clang::Stmt *statement) const {
  const auto found = nodes_.find(canonical(statement));
  return found == nodes_.end() ? NoDataIndex : found->second;
}

const DataCall *ClangDataFlow::callFacts(CallSiteId site) const {
  const auto found = calls_.find(site);
  return found == calls_.end() ? nullptr : &facts_.calls[found->second];
}

std::uint32_t
ClangDataFlow::variableNode(const clang::VarDecl *variable) const {
  if (const auto found = localBindings_.find(variable); found != localBindings_.end())
    return found->second;
  if (const auto found = captures_.find(variable); found != captures_.end())
    return found->second;
  if (const auto *parameter = llvm::dyn_cast<clang::ParmVarDecl>(variable)) {
    if (parameter->getDeclContext() != function_)
      return NoDataIndex;
    const auto index = parameter->getFunctionScopeIndex();
    return index < facts_.parameters.size() ? facts_.parameters[index]
                                            : NoDataIndex;
  }
  if (!variable->hasLocalStorage())
    return NoDataIndex;
  if (const auto definition = locals_.initialize(variable).data)
    return *definition;
  return expressionNode(variable->getInit());
}

void ClangDataFlow::parameters(const clang::FunctionDecl &function) {
  function_ = &function;
  if (const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
      method && method->getParent()->isLambda()) {
    llvm::DenseMap<const clang::ValueDecl *, clang::FieldDecl *> fields;
    clang::FieldDecl *thisField = nullptr;
    method->getParent()->getCaptureFields(fields, thisField);
    for (const auto &[variable, field] : fields) {
      const auto *decl = llvm::dyn_cast<clang::VarDecl>(variable);
      if (!decl)
        continue;
      const auto captured =
          facts_.addNode({{body_, {}, 0}, DataNodeKind::Value, 0});
      captures_.emplace(decl, captured);
      facts_.memory.push_back({captured, capture_(decl), true, false});
    }
  }
  for (const auto *param : function.parameters())
    if (!locals_.refines(param))
      facts_.memory.push_back(
          {facts_.parameters.at(param->getFunctionScopeIndex()),
           storage_(param), param->getType()->isRecordType(), true});
}

std::uint32_t ClangDataFlow::node(const clang::Stmt *statement) {
  statement = canonical(statement);
  auto [found, added] = nodes_.try_emplace(statement);
  if (added) {
    const auto position = locals_.position(statement);
    found->second = facts_.addNode(
        {position.value_or(CFGPosition{body_, {}, 0}), DataNodeKind::Value, 0});
    if (!position)
      facts_.gaps.push_back(
          {{body_, {}, 0}, DataGapKind::UnsupportedEffect, {}});
  }
  return found->second;
}

void ClangDataFlow::valueEdge(const clang::Stmt *source, std::uint32_t target) {
  if (!source)
    return;
  if (const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(canonical(source));
      cast && (cast->getCastKind() == clang::CK_IntegralCast ||
               cast->getCastKind() == clang::CK_IntegralToBoolean))
    statement(cast);
  const auto from = node(source);
  if (from != target)
    facts_.values.emplace_back(from, target);
}

void ClangDataFlow::read(const clang::DeclRefExpr *expression,
                         std::uint32_t event) {
  if (const auto definition = locals_.read(expression).data)
    facts_.uses.emplace_back(*definition, event);
  else if (!locals_.write(expression).data &&
           llvm::isa<clang::VarDecl>(expression->getDecl()))
    memory(expression, event, false);
}

void ClangDataFlow::memory(const clang::Expr *expression, std::uint32_t event,
                           bool write) {
  expression = expression->IgnoreParenImpCasts();
  std::uint32_t pointer = NoDataIndex;
  bool indirect = true;
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(expression)) {
    pointer = storage_(ref->getDecl());
    indirect = ref->getDecl()->getType()->isReferenceType() ||
               (llvm::isa<clang::ParmVarDecl>(ref->getDecl()) &&
                ref->getDecl()->getType()->isRecordType());
  } else if (const auto *member =
                 llvm::dyn_cast<clang::MemberExpr>(expression)) {
    if (llvm::isa<clang::FieldDecl>(member->getMemberDecl())) {
      pointer = address_(member);
      indirect = true;
    }
  } else if (const auto *unary =
                 llvm::dyn_cast<clang::UnaryOperator>(expression);
             unary && unary->getOpcode() == clang::UO_Deref) {
    pointer = pointer_(unary->getSubExpr());
  } else if (const auto *subscript =
                 llvm::dyn_cast<clang::ArraySubscriptExpr>(expression)) {
    pointer = address_(subscript);
  } else if (const auto *call = llvm::dyn_cast<clang::CallExpr>(expression);
             call && call->isGLValue()) {
    pointer = address_(call);
  }
  facts_.memory.push_back({event, pointer, indirect, write});
}

void ClangDataFlow::statement(const clang::Stmt *statement) {
  if (!llvm::isa<clang::Expr, clang::ReturnStmt>(statement))
    return;
  statement = canonical(statement);
  if (!observed_.insert(statement).second)
    return;
  const auto event = node(statement);
  // Retained conversion nodes must also retain the value they convert. This
  // supplies the source identity used by optional typed operand evidence.
  if (const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(statement);
      cast && (cast->getCastKind() == clang::CK_IntegralCast ||
               cast->getCastKind() == clang::CK_IntegralToBoolean))
    this->statement(cast->getSubExpr());
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(statement))
    read(ref, event);
  if (const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(statement);
      cast && cast->getCastKind() == clang::CK_LValueToRValue &&
      llvm::isa<clang::CallExpr>(cast->getSubExpr()->IgnoreParens()))
    memory(cast->getSubExpr(), event, false);
  if (llvm::isa<clang::ArraySubscriptExpr>(statement))
    memory(llvm::cast<clang::Expr>(statement), event, false);
  if (const auto *member = llvm::dyn_cast<clang::MemberExpr>(statement);
      member && llvm::isa<clang::FieldDecl>(member->getMemberDecl()))
    memory(member, event, false);
  if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(statement);
      unary && unary->getOpcode() == clang::UO_Deref &&
      !unary->getType()->isFunctionType())
    memory(unary, event, false);
  if (llvm::isa<clang::ReturnStmt>(statement)) {
    facts_.nodes[event].kind = DataNodeKind::Return;
    facts_.returns.push_back(event);
  }
  if (llvm::isa<clang::CXXThisExpr>(statement) &&
      facts_.receiver != NoDataIndex) {
    facts_.uses.emplace_back(facts_.receiver, event);
    return;
  }
  const auto *lambda = llvm::dyn_cast<clang::LambdaExpr>(statement);
  if (llvm::isa<clang::CXXThisExpr, clang::CXXDefaultArgExpr,
                clang::CXXDefaultInitExpr, clang::VAArgExpr, clang::StmtExpr>(
          statement) ||
      (lambda && lambda->capture_size())) {
    facts_.nodes[event].kind = DataNodeKind::Unknown;
    facts_.gaps.push_back(
        {facts_.nodes[event].position, DataGapKind::UnsupportedEffect, {}});
  }
  if (const auto *opaque = llvm::dyn_cast<clang::OpaqueValueExpr>(statement))
    valueEdge(opaque->getSourceExpr(), event);
  if (const auto *call = llvm::dyn_cast<clang::CallExpr>(statement);
      call && !call->getDirectCallee())
    valueEdge(call->getCallee(), event);
  // Calls receive arguments through actual/formal or external-summary edges.
  // Unevaluated operands and nested lambda bodies are never visited here.
  if (llvm::isa<clang::CallExpr, clang::CXXConstructExpr, clang::LambdaExpr,
                clang::UnaryExprOrTypeTraitExpr, clang::CXXNoexceptExpr,
                clang::CXXTypeidExpr, clang::TypeTraitExpr>(statement))
    return;
  for (const auto *child : statement->children())
    valueEdge(child, event);
  if (facts_.retainIntegerOperations && function_)
    if (const auto *expr = llvm::dyn_cast<clang::Expr>(statement))
      integerOperation(expr, event);
}

void ClangDataFlow::variable(const clang::VarDecl *variable) {
  if (!variable->hasInit()) {
    if (variable->hasLocalStorage() && !locals_.refines(variable))
        if (const auto position = locals_.declarationPosition(variable)) {
          const auto event = facts_.addNode({*position, DataNodeKind::Definition, 0});
          localBindings_.emplace(variable, event);
          facts_.memory.push_back({event, storage_(variable), false, true});
        }
    return;
  }
  const auto value = node(variable->getInit());
  if (variable->getType()->isReferenceType()) {
    const auto binding = facts_.addNode(
        {facts_.nodes[value].position, DataNodeKind::Definition, 0});
    localBindings_.emplace(variable, binding);
    facts_.values.emplace_back(value, binding);
  }
  if (const auto definition = locals_.initialize(variable).data) {
    facts_.values.emplace_back(value, *definition);
  } else {
    // Reference initialization stores an address in the reference's storage;
    // later accesses follow the same PTA identity to the referent.
    facts_.memory.push_back({value, storage_(variable), false, true});
  }
}

void ClangDataFlow::field(std::uint32_t address,
                          const clang::Expr *initializer) {
  const auto input = node(initializer);
  const auto event = facts_.addNode(
      {facts_.nodes[input].position, DataNodeKind::Definition, 0});
  facts_.values.emplace_back(input, event);
  fields_[initializer] = event;
  facts_.memory.push_back({event, address, true, true});
  if (initializer->getType()->isFunctionPointerType())
    facts_.associateCallable(event, pointer_(initializer));
}

std::uint32_t ClangDataFlow::fieldNode(const clang::Expr *initializer) const {
  const auto found = fields_.find(initializer);
  return found == fields_.end() ? NoDataIndex : found->second;
}

void ClangDataFlow::constructedField(std::uint32_t address,
                                     const clang::Expr *expression) {
  const auto result = node(expression);
  const auto field =
      facts_.addNode({facts_.nodes[result].position, DataNodeKind::Value, 0});
  facts_.memory.push_back({field, address, true, false});
  facts_.values.emplace_back(result, field);
  projectedObjects_[expression].push_back(field);
}

void ClangDataFlow::copyField(std::uint32_t source, std::uint32_t destination,
                              const clang::Expr *expression, bool topLevel) {
  const auto position = facts_.nodes[node(expression)].position;
  const auto read = facts_.addNode({position, DataNodeKind::Value, 0});
  const auto write = facts_.addNode({position, DataNodeKind::Definition, 0});
  facts_.memory.push_back({read, source, true, false});
  facts_.memory.push_back({write, destination, true, true});
  facts_.values.emplace_back(read, write);
  copies_[expression].emplace_back(read, write);
  if (topLevel) projectedObjects_[expression].push_back(write);
}

std::span<const std::pair<std::uint32_t, std::uint32_t>>
ClangDataFlow::copiedFields(const clang::Expr *expression) const {
  const auto found = copies_.find(expression);
  return found == copies_.end()
             ? std::span<const std::pair<std::uint32_t, std::uint32_t>>{}
             : found->second;
}

void ClangDataFlow::assignment(const clang::BinaryOperator *assignment) {
  if (!assignment->isAssignmentOp())
    return;
  const auto event = node(assignment);
  // A function-pointer assignment is itself a native value-to-storage
  // correspondence.  Preserve the callable target on the assignment event so
  // downstream record projections can follow a field write just as they
  // follow an aggregate initializer.  This is generic C/C++ evidence
  // extraction; it does not infer that the target is invoked.
  const auto *right = assignment->getRHS()->IgnoreParenImpCasts();
  if (right->getType()->isFunctionPointerType())
    facts_.associateCallable(event, pointer_(right));
  const auto *left = assignment->getLHS()->IgnoreParenImpCasts();
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(left))
    if (const auto definition = locals_.write(ref).data) {
      facts_.values.emplace_back(event, *definition);
      return;
    }
  memory(left, event, true);
}

void ClangDataFlow::increment(const clang::UnaryOperator *expression) {
  if (!expression->isIncrementDecrementOp())
    return;
  const auto event = node(expression);
  const auto *operand = expression->getSubExpr()->IgnoreParenImpCasts();
  if (const auto *ref = llvm::dyn_cast<clang::DeclRefExpr>(operand))
    if (const auto definition = locals_.write(ref).data) {
      facts_.values.emplace_back(event, *definition);
      return;
    }
  memory(operand, event, true);
}

static IntegerType integerType(const clang::FunctionDecl &function,
                               clang::QualType type) {
  const bool boolean = type->isBooleanType();
  return {boolean ? 1u : function.getASTContext().getIntWidth(type),
          type->isSignedIntegerType(), boolean};
}

// Keep a single implicit integer conversion on each consuming occurrence.
// Never collapse a chain of numeric conversions.
std::optional<IntegerOperandT<std::uint32_t>>
ClangDataFlow::integerOperand(const clang::Expr *arg) const {
  if (!function_ || !arg || arg->isTypeDependent() ||
      !arg->getType()->isIntegerType())
    return std::nullopt;
  const auto *source = arg->IgnoreParenImpCasts();
  const auto id = expressionNode(source);
  if (id == NoDataIndex || !source->getType()->isIntegerType())
    return std::nullopt;
  auto conversion = IntegerConversion::Identity;
  auto *current = arg->IgnoreParens();
  while (const auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(current)) {
    switch (cast->getCastKind()) {
    case clang::CK_LValueToRValue:
    case clang::CK_NoOp:
      break;
    case clang::CK_IntegralToBoolean:
    case clang::CK_IntegralCast:
      if (conversion != IntegerConversion::Identity)
        return std::nullopt;
      conversion = cast->getCastKind() == clang::CK_IntegralToBoolean
                       ? IntegerConversion::ToBoolean
                       : IntegerConversion::Integral;
      break;
    default:
      return std::nullopt;
    }
    current = cast->getSubExpr()->IgnoreParens();
  }
  if (current != source || source->refersToBitField())
    return std::nullopt;
  return IntegerOperandT<std::uint32_t>{
      id, integerType(*function_, source->getType()),
      integerType(*function_, arg->getType()), conversion};
}

static std::optional<IntegerOpcode>
binaryOpcode(clang::BinaryOperatorKind kind) {
  switch (kind) {
  case clang::BO_Add:
    return IntegerOpcode::Add;
  case clang::BO_Sub:
    return IntegerOpcode::Subtract;
  case clang::BO_Mul:
    return IntegerOpcode::Multiply;
  case clang::BO_Div:
    return IntegerOpcode::Divide;
  case clang::BO_Rem:
    return IntegerOpcode::Remainder;
  case clang::BO_And:
    return IntegerOpcode::BitAnd;
  case clang::BO_Or:
    return IntegerOpcode::BitOr;
  case clang::BO_Xor:
    return IntegerOpcode::BitXor;
  case clang::BO_Shl:
    return IntegerOpcode::ShiftLeft;
  case clang::BO_Shr:
    return IntegerOpcode::ShiftRight;
  case clang::BO_EQ:
    return IntegerOpcode::Equal;
  case clang::BO_NE:
    return IntegerOpcode::NotEqual;
  case clang::BO_LT:
    return IntegerOpcode::Less;
  case clang::BO_LE:
    return IntegerOpcode::LessEqual;
  case clang::BO_GT:
    return IntegerOpcode::Greater;
  case clang::BO_GE:
    return IntegerOpcode::GreaterEqual;
  default:
    return std::nullopt;
  }
}

void ClangDataFlow::integerOperation(const clang::Expr *expr,
                                     std::uint32_t result) {
  // Some compiler-generated CFG nodes do not have a retained data-flow event.
  // The operation is optional evidence; never index the per-body node table
  // with the sentinel (or a stale event) while collecting it.  The enclosing
  // extraction still contributes its ordinary control/data-flow facts and the
  // missing scalar fact remains conservative rather than terminating analysis.
  if (!expr || result == NoDataIndex || result >= facts_.nodes.size())
    return;
  const auto type = expr->getType();
  if (expr->isTypeDependent() || type.isNull() || !type->isIntegerType() ||
      facts_.nodes[result].kind != DataNodeKind::Value)
    return;
  IntegerOperationT<std::uint32_t> op{
      result, integerType(*function_, expr->getType()), IntegerOpcode::Literal};
  if (const auto *literal = llvm::dyn_cast<clang::IntegerLiteral>(expr)) {
    if (literal->getValue().getBitWidth() > 64)
      return;
    op.literal = literal->getValue().getZExtValue();
  } else if (const auto *literal =
                 llvm::dyn_cast<clang::CXXBoolLiteralExpr>(expr)) {
    op.literal = literal->getValue();
  } else if (const auto *unary = llvm::dyn_cast<clang::UnaryOperator>(expr)) {
    switch (unary->getOpcode()) {
    case clang::UO_Plus:
      op.opcode = IntegerOpcode::Plus;
      break;
    case clang::UO_Minus:
      op.opcode = IntegerOpcode::Negate;
      break;
    case clang::UO_LNot:
      op.opcode = IntegerOpcode::LogicalNot;
      break;
    case clang::UO_Not:
      op.opcode = IntegerOpcode::BitNot;
      break;
    default:
      return;
    }
    const auto arg = integerOperand(unary->getSubExpr());
    if (!arg)
      return;
    op.operands[0] = *arg;
    op.arity = 1;
  } else if (const auto *binary = llvm::dyn_cast<clang::BinaryOperator>(expr)) {
    const auto code = binaryOpcode(binary->getOpcode());
    if (!code)
      return;
    const auto left = integerOperand(binary->getLHS());
    const auto right = integerOperand(binary->getRHS());
    if (!left || !right)
      return;
    op.opcode = *code;
    op.operands = {*left, *right};
    op.arity = 2;
  } else {
    return;
  }
  facts_.integerOperations.push_back(op);
}

void ClangDataFlow::call(const clang::Expr *expression, CallSiteId site,
                         std::span<const clang::Expr *const> arguments,
                         std::vector<std::uint32_t> pointers,
                         std::uint32_t receiver,
                         const clang::FunctionDecl *callee) {
  if (!calls_.emplace(site, facts_.calls.size()).second)
    return;
  auto result = node(expression);
  const bool isDestructor =
      llvm::isa_and_nonnull<clang::CXXDestructorDecl>(callee);
  if (isDestructor) {
    // Destruction has no expression result. Keep its effect node separate from
    // the temporary's value or the delete expression's deallocation call.
    const auto position = facts_.nodes[result].position;
    result = facts_.addNode({position, DataNodeKind::CallResult, 0});
  }
  facts_.nodes[result].kind = DataNodeKind::CallResult;
  if (const auto *assignment =
          llvm::dyn_cast<clang::CXXOperatorCallExpr>(expression);
      assignment && assignment->getOperator() == clang::OO_Equal &&
      assignment->getNumArgs() == 2)
    memory(assignment->getArg(0), result, true);
  DataCall call{site, result, {}, std::move(pointers), receiver};
  for (const auto *arg : arguments) {
    const auto argument =
        facts_.addNode({facts_.nodes[result].position,
                        arg ? DataNodeKind::Argument : DataNodeKind::Unknown,
                        static_cast<unsigned>(call.arguments.size())});
    if (!arg)
      facts_.gaps.push_back({facts_.nodes[result].position,
                             DataGapKind::UnsupportedEffect, site});
    valueEdge(arg, argument);
    if (facts_.retainIntegerArguments)
      if (const auto operand = integerOperand(arg))
        facts_.integerArguments.push_back({argument, operand->source,
                                           operand->from, operand->to,
                                           operand->conversion});
    const auto i = call.arguments.size();
    if (arg && arg->getType()->isPointerType() && i < call.pointers.size()) {
      if (arg->getType()->isFunctionPointerType())
        facts_.associateCallableArgument(argument, call.pointers[i]);
      else
        facts_.associate(argument, call.pointers[i]);
    }
    call.arguments.push_back(argument);
  }
  if (const auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(callee);
      method && !method->isStatic())
    callReceiver(expression, call);
  facts_.calls.push_back(std::move(call));
}

void ClangDataFlow::constructionReceiver(CallSiteId site,
                                         std::uint32_t receiver) {
  auto &call = facts_.calls.at(calls_.at(site));
  call.receiver = receiver;
  if (call.receiverValue != NoDataIndex)
    facts_.memory.push_back({call.receiverValue, receiver, true, false});
}

void ClangDataFlow::callReceiver(const clang::Expr *expression,
                                 DataCall &call) {
  if (llvm::isa<clang::CXXConstructExpr>(expression)) {
    call.receiverValue = facts_.addNode({facts_.nodes[call.result].position,
                                         DataNodeKind::Receiver, NoDataIndex});
    if (call.receiver != NoDataIndex)
      facts_.memory.push_back({call.receiverValue, call.receiver, true, false});
    return;
  }
  const clang::Expr *object = nullptr;
  if (const auto *member = llvm::dyn_cast<clang::CXXMemberCallExpr>(expression))
    object = member->getImplicitObjectArgument();
  else if (const auto *op =
               llvm::dyn_cast<clang::CXXOperatorCallExpr>(expression);
           op && op->getNumArgs())
    object = op->getArg(0);
  else if (const auto *temporary =
               llvm::dyn_cast<clang::CXXBindTemporaryExpr>(expression))
    object = temporary->getSubExpr();
  else if (const auto *deleted =
               llvm::dyn_cast<clang::CXXDeleteExpr>(expression))
    object = deleted->getArgument();
  if (!object)
    return;
  call.receiverValue = facts_.addNode({facts_.nodes[call.result].position,
                                       DataNodeKind::Receiver, NoDataIndex});
  valueEdge(object, call.receiverValue);
  // The receiver value denotes an object access as well as a dependency on
  // the address expression. Downstream domains reuse these PTA locations.
  if (call.receiver != NoDataIndex)
    facts_.memory.push_back({call.receiverValue, call.receiver, true, false});
}

void ClangDataFlow::destructor(CallSiteId site, CFGPosition position,
                               const clang::VarDecl *object) {
  auto found = calls_.find(site);
  if (found == calls_.end()) {
    if (!object)
      return;
    const auto result = facts_.addNode({position, DataNodeKind::CallResult, 0});
    // The implicit operand is the object's address, not a load of its contents.
    const auto receiver =
        facts_.addNode({position, DataNodeKind::Receiver, storage_(object)});
    found = calls_.emplace(site, facts_.calls.size()).first;
    facts_.calls.push_back({site, result, {}, {}, NoDataIndex, receiver});
  }
  const auto &call = facts_.calls[found->second];
  facts_.nodes[call.result].position = position;
  if (call.receiverValue != NoDataIndex)
    facts_.nodes[call.receiverValue].position = position;
  // One call fact may have several exit occurrences. Their distinct inter-CFG
  // connection IDs carry those positions; these nodes share the operand value.
}

void ClangDataFlow::unknown() {
  const CFGPosition position{body_, {}, 0};
  const auto event = facts_.addNode({position, DataNodeKind::Unknown, 0});
  facts_.memory.push_back({event, NoDataIndex, true, false});
  facts_.memory.push_back({event, NoDataIndex, true, true});
  facts_.gaps.push_back({position, DataGapKind::UnsupportedEffect, {}});
}

} // namespace wpgkit
