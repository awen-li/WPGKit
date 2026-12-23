#pragma once

#include "clang/AST/DeclCXX.h"

namespace wpgkit {
// Storage queries require flat records. Initializer extraction can also visit
// nested structs through their existing field projections.
inline bool plainCRecord(const clang::RecordDecl *record,
                         bool allowNested = false) {
  if (!record || llvm::isa<clang::CXXRecordDecl>(record) ||
      !record->isStruct() || !record->isCompleteDefinition())
    return false;
  for (const auto *field : record->fields())
    if (!field->getIdentifier() || field->isBitField() ||
        (!field->getType()->isScalarType() &&
         (!allowNested ||
          !plainCRecord(field->getType()->getAsRecordDecl(), true))) ||
        field->getType().isVolatileQualified())
      return false;
  return true;
}
} // namespace wpgkit
