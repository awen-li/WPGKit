#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace wpgkit {

// Fixed when a session is created, before any facts are extracted.
struct AnalysisOptions final {
  // Distinguish record fields and constant array elements by base object.
  // Otherwise all subobjects share their containing object's storage.
  bool fieldSensitive = false;

  // Input-boundary metadata, never graph record attributes. A constrained
  // name resolves only through these exact captured-definition requests.
  struct RootDefinition {
    std::string name, file, usr, signature;
    std::uint64_t begin = 0;
    std::string sourceUnit; // Optional main file for file-local definitions.
  };

  std::vector<RootDefinition> rootDefinitions;
  // Retain finalized pointer-value evidence; no effect on PTA constraints.
  bool retainPointerTargets = false;
  // Independently retain callable identities for function-pointer arguments.
  bool retainCallableTargets = false;
  // Retain integer call argument conversions on existing DFG identities.
  bool retainIntegerArguments = false;
  // Retain selected built-in integer operations independently of call facts.
  bool retainIntegerOperations = false;
};

} // namespace wpgkit
