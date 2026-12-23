#include "ClangDataFlow.h"
#include "PlainCRecord.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/ExprCXX.h"
#include <algorithm>

namespace wpgkit {
namespace {
bool fieldStorage(const clang::CXXRecordDecl *record) {
  return record && !record->isUnion() &&
         std::all_of(record->bases_begin(), record->bases_end(),
                     [](const auto &base) {
                       const auto *type = base.getType()->getAsCXXRecordDecl();
                       return type && type->isEmpty();
                     });
}
const clang::VarDecl *storageVariable(const clang::Expr *expr) {
  const auto *ref =
      llvm::dyn_cast<clang::DeclRefExpr>(expr->IgnoreParenImpCasts());
  return ref ? llvm::dyn_cast<clang::VarDecl>(ref->getDecl()) : nullptr;
}

bool localObject(const clang::Expr *expr) {
  expr = expr->IgnoreParenImpCasts();
  while (const auto *member = llvm::dyn_cast<clang::MemberExpr>(expr)) {
    if (member->isArrow() ||
        member->getMemberDecl()->getType()->isReferenceType())
      return false;
    expr = member->getBase()->IgnoreParenImpCasts();
  }
  const auto *decl = storageVariable(expr);
  return decl && decl->hasLocalStorage() &&
         !decl->getType()->isReferenceType() &&
         !decl->getType().isVolatileQualified();
}

const clang::Expr *addressed(const clang::Expr *expr) {
  const auto *take =
      llvm::dyn_cast<clang::UnaryOperator>(expr->IgnoreParenImpCasts());
  return take && take->getOpcode() == clang::UO_AddrOf ? take->getSubExpr()
                                                       : nullptr;
}
} // namespace

std::vector<std::uint32_t>
ClangDataFlow::objectFields(const clang::Expr *expr) const {
  const auto *decl = storageVariable(expr);
  if (decl && (!decl->hasLocalStorage() || decl->getType()->isReferenceType() ||
               decl->getType().isVolatileQualified()))
    return {};
  const auto *list = llvm::dyn_cast_or_null<clang::InitListExpr>(
      decl ? decl->getInit() : expr);
  const auto type = decl ? decl->getType() : expr->getType();
  if (const auto *record = type->getAsCXXRecordDecl()) {
    record = record->getDefinition();
    if (!fieldStorage(record))
      return {};
    for (const auto *field : record->fields())
      if (field->getType()->isReferenceType() ||
          field->getType().isVolatileQualified())
        return {};
  } else if (!type->isArrayType() && !plainCRecord(type->getAsRecordDecl())) {
    return {};
  }
  if (!list) {
    const auto copied = projectedObjects_.find(expr);
    return copied == projectedObjects_.end() ? std::vector<std::uint32_t>{}
                                             : copied->second;
  }
  std::vector<std::uint32_t> fields;
  for (const auto *value : list->inits()) {
    if (llvm::isa<clang::InitListExpr>(value))
      return {};
    const auto field = fieldNode(value);
    if (field == NoDataIndex)
      return {};
    fields.push_back(field);
  }
  return fields;
}

std::vector<std::uint32_t>
ClangDataFlow::copiedSourceFields(const clang::Expr *expr) const {
  const auto *variable = storageVariable(expr);
  if (!variable || !localObject(expr))
    return {};
  for (const auto &[expression, fields] : copies_) {
    const auto *copy = llvm::dyn_cast<clang::CXXConstructExpr>(expression);
    if (!copy || !copy->getConstructor()->isTrivial() ||
        !copy->getConstructor()->isCopyOrMoveConstructor() ||
        copy->getNumArgs() != 1 || storageVariable(copy->getArg(0)) != variable)
      continue;
    std::vector<std::uint32_t> result;
    for (const auto &[from, to] : fields)
      result.push_back(from);
    if (!result.empty())
      return result;
  }
  return {};
}

ClangDataFlow::StorageAccess
ClangDataFlow::storageAccess(const clang::Expr *expr) const {
  expr = expr->IgnoreParenImpCasts();
  StorageAccess result;
  result.local = localObject(expr);
  if (const auto *array = llvm::dyn_cast<clang::ArraySubscriptExpr>(expr)) {
    result.fields = objectFields(array->getBase());
    if (!result.fields.empty()) {
      result.selector = array->getIdx();
      result.local = true;
    }
    return result;
  }
  const auto *member = llvm::dyn_cast<clang::MemberExpr>(expr);
  const auto *field =
      member ? llvm::dyn_cast<clang::FieldDecl>(member->getMemberDecl())
             : nullptr;
  if (!field || !member->isArrow())
    return result;
  const auto *record = llvm::dyn_cast<clang::CXXRecordDecl>(field->getParent());
  if ((fieldStorage(record) && !field->getType()->isReferenceType()) ||
      (!record && plainCRecord(field->getParent()) &&
       !member->getBase()->getType()->getPointeeType().isVolatileQualified())) {
    result.record = member->getBase();
    result.field = field->getFieldIndex();
  }
  return result;
}

std::vector<std::uint32_t>
ClangDataFlow::borrowedRecord(const clang::Expr *expr) const {
  const auto *object = addressed(expr);
  return object && object->getType()->isRecordType()
             ? objectFields(object)
             : std::vector<std::uint32_t>{};
}

std::optional<std::vector<ClangDataFlow::Initialization>>
ClangDataFlow::initializations(const clang::Expr *expr) const {
  std::vector<Initialization> result;
  if (const auto *lambda = llvm::dyn_cast<clang::LambdaExpr>(expr)) {
    auto input = lambda->capture_init_begin();
    for (const auto &capture : lambda->captures()) {
      const auto *value = *input++;
      const auto *decl =
          capture.capturesVariable()
              ? llvm::dyn_cast<clang::VarDecl>(capture.getCapturedVar())
              : nullptr;
      const bool reference = capture.getCaptureKind() == clang::LCK_ByRef;
      result.push_back({value, decl ? fieldNode(value) : NoDataIndex,
                        reference && decl ? variableNode(decl) : NoDataIndex,
                        reference});
    }
  } else if (const auto *list = llvm::dyn_cast<clang::InitListExpr>(expr)) {
    for (const auto *value : list->inits())
      if (const auto nested = initializations(value))
        result.insert(result.end(), nested->begin(), nested->end());
      else
        result.push_back({value, fieldNode(value)});
  } else {
    return {};
  }
  return result;
}

std::vector<std::uint32_t> ClangDataFlow::capturedReads() const {
  std::vector<std::uint32_t> result;
  for (const auto &[variable, node] : captures_)
    result.push_back(node);
  return result;
}
} // namespace wpgkit
