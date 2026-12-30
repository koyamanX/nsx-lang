# SPDX-License-Identifier: Apache-2.0
if(EMSCRIPTEN)
  find_program(NSX_NODE_EXE NAMES node)
  if(NSX_NODE_EXE AND TARGET nsx-wasm)
    add_test(
      NAME nsx_wasm_smoke_test
      COMMAND "${NSX_NODE_EXE}"
              "${CMAKE_SOURCE_DIR}/test/standalone/wasm_smoke_test.mjs"
              "$<TARGET_FILE:nsx-wasm>"
    )
    set_tests_properties(nsx_wasm_smoke_test PROPERTIES
      ENVIRONMENT "NSX_EXPECTED_VERSION=${NSX_PACKAGE_VERSION}"
    )
  endif()
  return()
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_executable(nsx-unit-tests
  unit/FrontendDriverFormatTests.cpp
)
if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(nsx-unit-tests)
endif()
target_link_libraries(nsx-unit-tests
  PRIVATE
  NSXDriver
  NSXFormat
  NSXFrontend
)
add_test(
  NAME nsx_cpp_unit_tests
  COMMAND $<TARGET_FILE:nsx-unit-tests>
)

if(NSX_STANDALONE_FRONTEND_ONLY)
  set(_nsx_ver_sync_nsxd_args)
  if(TARGET nsxd)
    list(APPEND _nsx_ver_sync_nsxd_args --nsxd $<TARGET_FILE:nsxd>)
  endif()
  add_test(
    NAME nsx_version_sync_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_version_sync.py"
            --expected-version "${NSX_PACKAGE_VERSION}"
            --build-dir "${CMAKE_BINARY_DIR}"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
            --require-standalone
            ${_nsx_ver_sync_nsxd_args}
  )
  add_test(
    NAME nsx_standalone_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/standalone/e2e_standalone_frontend.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_smt_encoder_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_smt_encoder.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_bmc_kinduction_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_bmc_kinduction.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_verify_waveform_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_verify.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_verify_comprehensive_suite_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_verify_suite.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_sim_engine_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_sim_engine.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_equiv_miter_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_equiv_miter.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_cli_opt_debug_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_cli_opt_debug.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsx_structured_ir_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_structured_ir.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  set(_nsx_standalone_dbg_decl_args)
  set(_nsx_standalone_dbg_sv_args)
  if(NSX_CIRCT_VERILOG_EXE)
    list(APPEND _nsx_standalone_dbg_decl_args --circt-verilog "${NSX_CIRCT_VERILOG_EXE}")
    list(APPEND _nsx_standalone_dbg_sv_args --circt-verilog "${NSX_CIRCT_VERILOG_EXE}")
  endif()
  if(NSX_VERILATOR_EXE)
    list(APPEND _nsx_standalone_dbg_sv_args --verilator "${NSX_VERILATOR_EXE}")
  endif()
  add_test(
    NAME nsx_debug_sv_decl_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_debug_sv_decl.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
            ${_nsx_standalone_dbg_decl_args}
  )
  add_test(
    NAME nsx_debug_sv_emit_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_debug_sv_emit.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
            ${_nsx_standalone_dbg_sv_args}
  )
  add_test(
    NAME nsx_debug_map_visibility_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_debug_map_visibility.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
            ${_nsx_standalone_dbg_sv_args}
  )
  add_test(
    NAME nsx_diagram_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_diagram.py"
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
  )
  add_test(
    NAME nsxd_lsp_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_nsxd_lsp.py"
            --nsxd $<TARGET_FILE:nsxd>
            --expected-version "${NSX_PACKAGE_VERSION}"
  )
  add_test(
    NAME nsx_editor_integrations_e2e
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/e2e/check_editor_integrations.py"
  )
  add_test(
    NAME nsx_standalone_compliance_check
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/test/standalone/verify_standalone_parity.py"
            -j 4
            --standalone $<TARGET_FILE:nsx-frontend-standalone>
            "${CMAKE_SOURCE_DIR}/specs/compliance/cases"
  )
  return()
endif()

set(_nsx_ver_sync_nsxd_args)
if(TARGET nsxd)
  list(APPEND _nsx_ver_sync_nsxd_args --nsxd $<TARGET_FILE:nsxd>)
endif()
add_test(
  NAME nsx_version_sync_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_version_sync.py"
          --expected-version "${NSX_PACKAGE_VERSION}"
          --build-dir "${CMAKE_BINARY_DIR}"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          --standalone "$<TARGET_FILE_DIR:nsx>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          ${_nsx_ver_sync_nsxd_args}
)

add_test(
  NAME nsx_standalone_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/standalone/e2e_standalone_frontend.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
)

add_test(
  NAME nsx_smt_encoder_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_smt_encoder.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
)

add_test(
  NAME nsx_bmc_kinduction_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_bmc_kinduction.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
)

add_test(
  NAME nsx_verify_waveform_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_verify.py"
          --nsx $<TARGET_FILE:nsx>
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
)

add_test(
  NAME nsx_verify_comprehensive_suite_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_verify_suite.py"
          --nsx $<TARGET_FILE:nsx>
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
)

set(_nsx_sim_e2e_firtool_args)
if(NSX_FIRTOOL_EXE)
  list(APPEND _nsx_sim_e2e_firtool_args --firtool "${NSX_FIRTOOL_EXE}")
endif()
add_test(
  NAME nsx_sim_engine_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_sim_engine.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
          ${_nsx_sim_e2e_firtool_args}
)

add_test(
  NAME nsx_equiv_miter_e2e
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_SOURCE_DIR}/test/e2e/check_equiv_miter.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
)

add_test(
  NAME nsx_diagnostic_1_0_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_diagnostic_1_0.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
)

add_test(
  NAME nsx_format_range_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_format_range.py"
          --nsx $<TARGET_FILE:nsx>
)

add_test(
  NAME nsx_lint_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_lint.py"
          --nsx $<TARGET_FILE:nsx>
          --standalone "$<TARGET_FILE_DIR:nsx>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
)

add_test(
  NAME nsx_sim_test_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_sim_test.py"
          --nsx $<TARGET_FILE:nsx>
)

add_test(
  NAME nsx_coverage_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_coverage.py"
          --nsx $<TARGET_FILE:nsx>
)

set(_nsx_sim_fast_e2e_args)
if(NSX_VERILATOR_EXE)
  list(APPEND _nsx_sim_fast_e2e_args --verilator "${NSX_VERILATOR_EXE}")
endif()
if(NSX_FIRTOOL_EXE)
  list(APPEND _nsx_sim_fast_e2e_args --firtool "${NSX_FIRTOOL_EXE}")
endif()
add_test(
  NAME nsx_sim_fast_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_sim_fast.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_sim_fast_e2e_args}
)

set(_nsx_opt_dbg_firtool_args --without-firtool)
if(NSX_FIRTOOL_EXE)
  set(_nsx_opt_dbg_firtool_args --firtool "${NSX_FIRTOOL_EXE}")
endif()
add_test(
  NAME nsx_cli_opt_debug_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_cli_opt_debug.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --allow-missing-standalone
          ${_nsx_opt_dbg_firtool_args}
)

set(_nsx_structured_ir_firtool_args)
if(NSX_FIRTOOL_EXE)
  list(APPEND _nsx_structured_ir_firtool_args --firtool "${NSX_FIRTOOL_EXE}")
endif()
add_test(
  NAME nsx_structured_ir_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_structured_ir.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
          ${_nsx_structured_ir_firtool_args}
)

set(_nsx_debug_sv_decl_tool_args)
set(_nsx_debug_sv_emit_tool_args)
if(NSX_FIRTOOL_EXE)
  list(APPEND _nsx_debug_sv_decl_tool_args --firtool "${NSX_FIRTOOL_EXE}")
  list(APPEND _nsx_debug_sv_emit_tool_args --firtool "${NSX_FIRTOOL_EXE}")
endif()
if(NSX_CIRCT_VERILOG_EXE)
  list(APPEND _nsx_debug_sv_decl_tool_args --circt-verilog "${NSX_CIRCT_VERILOG_EXE}")
  list(APPEND _nsx_debug_sv_emit_tool_args --circt-verilog "${NSX_CIRCT_VERILOG_EXE}")
endif()
if(NSX_VERILATOR_EXE)
  list(APPEND _nsx_debug_sv_emit_tool_args --verilator "${NSX_VERILATOR_EXE}")
endif()
add_test(
  NAME nsx_debug_sv_decl_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_debug_sv_decl.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
          ${_nsx_debug_sv_decl_tool_args}
)
add_test(
  NAME nsx_debug_sv_emit_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_debug_sv_emit.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
          ${_nsx_debug_sv_emit_tool_args}
)
add_test(
  NAME nsx_debug_map_visibility_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_debug_map_visibility.py"
          --standalone "$<TARGET_FILE_DIR:nsxc>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
          --nsxc $<TARGET_FILE:nsxc>
          --allow-missing-standalone
          ${_nsx_debug_sv_emit_tool_args}
)

add_test(
  NAME nsx_lec_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_lec.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_opt_dbg_firtool_args}
)

add_test(
  NAME nsx_lec_refactoring_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_lec_refactoring.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_opt_dbg_firtool_args}
)

set(_nsx_stdlib_e2e_extra_args ${_nsx_opt_dbg_firtool_args})
if(NSX_CIRCT_VERILOG_EXE)
  list(APPEND _nsx_stdlib_e2e_extra_args --circt-verilog "${NSX_CIRCT_VERILOG_EXE}")
endif()
add_test(
  NAME nsx_stdlib_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_stdlib.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_stdlib_e2e_extra_args}
)

add_test(
  NAME nsx_edition11_nsl_equiv_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_edition11_nsl_equiv.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_opt_dbg_firtool_args}
)

add_test(
  NAME nsx_diagram_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_diagram.py"
          --nsx $<TARGET_FILE:nsx>
          --standalone "$<TARGET_FILE_DIR:nsx>/nsx-frontend-standalone${CMAKE_EXECUTABLE_SUFFIX}"
)

add_test(
  NAME nsx_ppa_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_ppa.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_opt_dbg_firtool_args}
)

add_test(
  NAME nsx_json_schemas_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/specs/tools/check_json_schemas.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_opt_dbg_firtool_args}
)

add_test(
  NAME nsx_mcp_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsx_mcp.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
          ${_nsx_opt_dbg_firtool_args}
)

add_test(
  NAME nsx_error_recovery_semantic_index_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_error_recovery_index.py"
          --nsxc $<TARGET_FILE:nsxc>
)

add_test(
  NAME nsxd_lsp_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_nsxd_lsp.py"
          --nsxd $<TARGET_FILE:nsxd>
          --expected-version "${NSX_PACKAGE_VERSION}"
)

add_test(
  NAME nsx_editor_integrations_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_editor_integrations.py"
)

add_test(
  NAME nsx_docs_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_docs.py"
          --nsx $<TARGET_FILE:nsx>
          --nsxc $<TARGET_FILE:nsxc>
)

add_test(
  NAME nsx_packaging_e2e
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_packaging_and_pages.py"
          --cmake "${CMAKE_COMMAND}"
          --build-dir "${CMAKE_BINARY_DIR}"
          --expected-version "${NSX_PACKAGE_VERSION}"
          --bindir "${CMAKE_INSTALL_BINDIR}"
          --datadir "${CMAKE_INSTALL_DATADIR}"
          --docdir "${CMAKE_INSTALL_DOCDIR}"
)
set_tests_properties(nsx_packaging_e2e PROPERTIES TIMEOUT 180)

add_test(
  NAME nsx_opt_datapath_mlir
  COMMAND $<TARGET_FILE:nsx-opt> --lower-nsx-to-circt "${CMAKE_SOURCE_DIR}/test/datapath.mlir"
          -o "${CMAKE_BINARY_DIR}/datapath.hw.mlir"
)
if(NSX_FIRTOOL_EXE)
  add_test(
    NAME firtool_datapath_sv
    COMMAND "${NSX_FIRTOOL_EXE}" --format=mlir --verilog --disable-all-randomization --strip-debug-info
            "${CMAKE_BINARY_DIR}/datapath.hw.mlir" -o "${CMAKE_BINARY_DIR}/datapath.sv"
  )
  set_tests_properties(firtool_datapath_sv PROPERTIES DEPENDS nsx_opt_datapath_mlir)
  add_test(
    NAME nsxc_acc_compile
    COMMAND $<TARGET_FILE:nsxc>
            --emit-core-ir "${CMAKE_BINARY_DIR}/Acc.ctest.core.json"
            --emit-trace "${CMAKE_BINARY_DIR}/Acc.ctest.trace.json"
            --output "${CMAKE_BINARY_DIR}/Acc.ctest.sv"
            "${CMAKE_SOURCE_DIR}/specs/compliance/cases/syntax/statements/main-book-Acc.nsx"
  )
  add_test(
    NAME nsxc_multifile_compile
    COMMAND $<TARGET_FILE:nsxc>
            --top Top
            --emit-trace "${CMAKE_BINARY_DIR}/MultiFile.ctest.trace.json"
            --output "${CMAKE_BINARY_DIR}/MultiFile.ctest.sv"
            "${CMAKE_SOURCE_DIR}/test/multifile/child.nsx"
            "${CMAKE_SOURCE_DIR}/test/multifile/top.nsx"
  )
  add_test(
    NAME nsxc_multifile_parent_first_compile
    COMMAND $<TARGET_FILE:nsxc>
            --top Top
            --output "${CMAKE_BINARY_DIR}/MultiFileParentFirst.ctest.sv"
            "${CMAKE_SOURCE_DIR}/test/multifile/top.nsx"
            "${CMAKE_SOURCE_DIR}/test/multifile/child.nsx"
  )
  if(NSX_CIRCT_VERILOG_EXE)
    add_test(
      NAME circt_verilog_datapath_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/datapath.sv"
    )
    set_tests_properties(circt_verilog_datapath_parse PROPERTIES DEPENDS firtool_datapath_sv)
    add_test(
      NAME circt_verilog_acc_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/Acc.ctest.sv"
    )
    set_tests_properties(circt_verilog_acc_parse PROPERTIES DEPENDS nsxc_acc_compile)
    add_test(
      NAME circt_verilog_multifile_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/MultiFile.ctest.sv"
    )
    set_tests_properties(circt_verilog_multifile_parse PROPERTIES DEPENDS nsxc_multifile_compile)
    add_test(
      NAME circt_verilog_multifile_parent_first_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/MultiFileParentFirst.ctest.sv"
    )
    set_tests_properties(circt_verilog_multifile_parent_first_parse PROPERTIES DEPENDS nsxc_multifile_parent_first_compile)
  endif()
  if(NSX_VERILATOR_EXE)
    add_test(
      NAME nsxc_sim_runtime_verilator
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/sim_runtime/sim_runtime_check.py"
              --nsxc $<TARGET_FILE:nsxc>
              --verilator "${NSX_VERILATOR_EXE}"
              --work-dir "${CMAKE_BINARY_DIR}/sim_runtime_test"
    )
    add_test(
      NAME nsx_o0_o2_equivalence_e2e
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_o0_o2_equivalence.py"
              --nsx $<TARGET_FILE:nsx>
              --nsxc $<TARGET_FILE:nsxc>
              --firtool "${NSX_FIRTOOL_EXE}"
              --verilator "${NSX_VERILATOR_EXE}"
    )
  endif()
  add_test(
    NAME nsx_cli_compliance
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/specs/tools/check_cli.py"
            --nsx $<TARGET_FILE:nsx>
            --nsxc $<TARGET_FILE:nsxc>
            --expected-version "${NSX_PACKAGE_VERSION}"
  )
  add_test(
    NAME nsx_error_recovery_semantic_index_sv_e2e
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/test/e2e/check_error_recovery_index.py"
            --nsxc $<TARGET_FILE:nsxc>
            --firtool "${NSX_FIRTOOL_EXE}"
            --with-firtool
  )
endif()

set(_nsx_submod_firtool_args)
if(NSX_FIRTOOL_EXE)
  list(APPEND _nsx_submod_firtool_args --firtool "${NSX_FIRTOOL_EXE}")
endif()
foreach(_nsx_submod IN ITEMS turbov rv32x)
  foreach(_nsx_opt IN ITEMS O2 O0)
    string(TOLOWER "${_nsx_opt}" _nsx_opt_low)
    set(_nsx_sub_tname "nsx_submodule_${_nsx_submod}_${_nsx_opt_low}")
    add_test(
      NAME "${_nsx_sub_tname}"
      COMMAND "${Python3_EXECUTABLE}"
              "${CMAKE_SOURCE_DIR}/test/e2e/run_submodule_ctest.py"
              --submodule "${_nsx_submod}"
              --opt-level "${_nsx_opt}"
              --nsxc $<TARGET_FILE:nsxc>
              --work-dir "${CMAKE_BINARY_DIR}/ctest-submodules-${_nsx_submod}-${_nsx_opt}"
              --cmake-enabled "${NSX_ENABLE_SUBMODULE_CTEST}"
              ${_nsx_submod_firtool_args}
    )
    set_tests_properties("${_nsx_sub_tname}" PROPERTIES
      SKIP_RETURN_CODE 77
      LABELS "submodule"
      RESOURCE_LOCK nsx_submodule_lock
      TIMEOUT 1800
    )
  endforeach()
endforeach()
