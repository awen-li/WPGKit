function(wpgkit_test name source)
  add_executable(wpgkit_${name}_test ${source})
  target_link_libraries(wpgkit_${name}_test PRIVATE WPGKit::Analysis)
  add_test(NAME wpgkit.${name} COMMAND wpgkit_${name}_test)
  set_tests_properties(wpgkit.${name} PROPERTIES TIMEOUT 60
    ENVIRONMENT "TMPDIR=${_wpgkit_tmp};TMP=${_wpgkit_tmp};TEMP=${_wpgkit_tmp}")
endfunction()
wpgkit_test(profiling ProfilingTest.cpp)
wpgkit_test(graph_metadata GraphMetadataTest.cpp)
wpgkit_test(andersen AndersenTest.cpp)
wpgkit_test(owned_cfg OwnedCFGTest.cpp)
wpgkit_test(inter_cfg InterCFGTest.cpp)
wpgkit_test(data_flow DataFlowTest.cpp)
wpgkit_test(graph_access GraphAccessTest.cpp)
add_executable(wpgkit_memory_access_test MemoryAccessTest.cpp)
target_link_libraries(wpgkit_memory_access_test PRIVATE WPGKit::Analysis)
foreach(case mixed partition)
  add_test(NAME wpgkit.memory_access_${case}
    COMMAND wpgkit_memory_access_test ${case})
  set_tests_properties(wpgkit.memory_access_${case} PROPERTIES TIMEOUT 60
    ENVIRONMENT "TMPDIR=${_wpgkit_tmp};TMP=${_wpgkit_tmp};TEMP=${_wpgkit_tmp}")
endforeach()
wpgkit_test(storage_projection StorageProjectionTest.cpp)
wpgkit_test(cfg_pointer_flow CFGPointerFlowTest.cpp)
wpgkit_test(call_graph_pta CallGraphPTATest.cpp)
wpgkit_test(incremental_cgpta IncrementalCGPTATest.cpp)
wpgkit_test(root_selection RootSelectionTest.cpp)
wpgkit_test(external_modules ExternalModulesTest.cpp)
wpgkit_test(empty_external_models EmptyExternalModelsTest.cpp)
wpgkit_test(function_object_model FunctionObjectModelTest.cpp)
wpgkit_test(external_pointer_summary ExternalPointerSummaryTest.cpp)
wpgkit_test(native_library_model NativeLibraryModelTest.cpp)
wpgkit_test(scalar_lifetime ScalarLifetimeTest.cpp)
wpgkit_test(pointer_completeness PointerCompletenessTest.cpp)
wpgkit_test(record_argument RecordArgumentTest.cpp)
wpgkit_test(c_record_initializer CRecordInitializerTest.cpp)
wpgkit_test(global_record_identity GlobalRecordIdentityTest.cpp)
wpgkit_test(range_for RangeForTest.cpp)
wpgkit_test(decomposition DecompositionTest.cpp)
wpgkit_test(external_refinement ExternalModelRefinementTest.cpp)
wpgkit_test(runtime_summary RuntimeSummaryTest.cpp)
wpgkit_test(fprintf_model FprintfModelTest.cpp)

add_executable(wpgkit_files_test WPGFilesTest.cpp)
target_link_libraries(wpgkit_files_test PRIVATE WPGKit::Analysis)
add_test(NAME wpgkit.files COMMAND "${CMAKE_COMMAND}"
  "-DTESTER=$<TARGET_FILE:wpgkit_files_test>"
  "-DANALYZER=$<TARGET_FILE:wpgkit-analyze>"
  "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/files"
  "-DCLANG=${LLVM_TOOLS_BINARY_DIR}/clang++"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/WPGFilesTest.cmake")
add_test(NAME wpgkit.empty_external_models_inputs COMMAND "${CMAKE_COMMAND}"
  "-DTESTER=$<TARGET_FILE:wpgkit_empty_external_models_test>"
  "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/empty-models"
  "-DCLANG=${LLVM_TOOLS_BINARY_DIR}/clang++"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/EmptyExternalModelsTest.cmake")
add_test(NAME wpgkit.link_map COMMAND "${CMAKE_COMMAND}"
  "-DINVENTORY=$<TARGET_FILE:wpgkit-link-inventory>"
  "-DANALYZER=$<TARGET_FILE:wpgkit-analyze>"
  "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/link-map"
  "-DCLANG=${LLVM_TOOLS_BINARY_DIR}/clang++"
  "-DAR=${LLVM_TOOLS_BINARY_DIR}/llvm-ar"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/LinkMapTest.cmake")
add_test(NAME wpgkit.installed_clients COMMAND "${CMAKE_COMMAND}"
  "-DBUILD_DIR=${PROJECT_BINARY_DIR}"
  "-DCLIENT_DIR=${PROJECT_SOURCE_DIR}/examples/client"
  "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-clients"
  "-DCLANG=${LLVM_TOOLS_BINARY_DIR}/clang++"
  "-DCXX=${CMAKE_CXX_COMPILER}" "-DCC=${CMAKE_C_COMPILER}"
  "-DCXX_FLAGS=${CMAKE_CXX_FLAGS}"
  "-DLLVM_DIR=${LLVM_DIR}"
  "-DCLANG_INCLUDE=${WPGKIT_CLANG_INCLUDE_DIR}"
  "-DGENERATOR=${CMAKE_GENERATOR}"
  "-DCONFIG=$<CONFIG>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/InstalledClients.cmake")
set_tests_properties(wpgkit.files wpgkit.empty_external_models_inputs
  wpgkit.link_map wpgkit.installed_clients PROPERTIES TIMEOUT 120
  ENVIRONMENT "TMPDIR=${_wpgkit_tmp};TMP=${_wpgkit_tmp};TEMP=${_wpgkit_tmp}")

add_executable(wpgkit_construction_test ProgramConstructionTest.cpp)
target_link_libraries(wpgkit_construction_test PRIVATE WPGKit::Analysis)
foreach(case chain callback boundaries conflicts overloads inventory modeled_body symbol_requests selection projection)
  add_test(NAME wpgkit.construction_${case}
    COMMAND wpgkit_construction_test "${CMAKE_CURRENT_BINARY_DIR}/construction-${case}"
      "${LLVM_TOOLS_BINARY_DIR}/clang" ${case})
  set_tests_properties(wpgkit.construction_${case} PROPERTIES TIMEOUT 120
    ENVIRONMENT "TMPDIR=${_wpgkit_tmp};TMP=${_wpgkit_tmp};TEMP=${_wpgkit_tmp}")
endforeach()
foreach(count 0 8 32)
  add_test(NAME wpgkit.construction_scaling_${count}
    COMMAND wpgkit_construction_test "${CMAKE_CURRENT_BINARY_DIR}/construction-scale-${count}"
      "${LLVM_TOOLS_BINARY_DIR}/clang" scaling ${count})
  set_tests_properties(wpgkit.construction_scaling_${count} PROPERTIES TIMEOUT 180
    ENVIRONMENT "TMPDIR=${_wpgkit_tmp};TMP=${_wpgkit_tmp};TEMP=${_wpgkit_tmp}")
endforeach()

wpgkit_test(pointer_projection PointerProjectionTest.cpp)
add_executable(wpgkit_pointer_projection_benchmark PointerProjectionBenchmark.cpp)
target_link_libraries(wpgkit_pointer_projection_benchmark PRIVATE WPGKit::Analysis)
add_executable(wpgkit_pointer_projection_legacy PointerProjectionLegacy.cpp)
target_link_libraries(wpgkit_pointer_projection_legacy PRIVATE WPGKit::Analysis)
wpgkit_test(declared_allocation DeclaredAllocationTest.cpp)
