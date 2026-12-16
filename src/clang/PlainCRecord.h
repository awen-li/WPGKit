#pragma once

#include "clang/AST/DeclCXX.h"

namespace wpgkit {
// Only layouts with a one-to-one mapping from semantic initializers to fields.
inline bool plainCRecord(const clang::RecordDecl *record) {
  if (!record || llvm::isa<clang::CXXRecordDecl>(record) ||
      !record->isStruct() || !record->isCompleteDefinition())
    return false;
  for (const auto *field : record->fields())
    if (!field->getIdentifier() || field->isBitField() ||
        !field->getType()->isScalarType() ||
        field->getType().isVolatileQualified())
      return false;
  return true;
}
} // namespace wpgkit
