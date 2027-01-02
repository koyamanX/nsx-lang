# SPDX-License-Identifier: Apache-2.0
find_package(Threads REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

file(GLOB_RECURSE _nsx_spec_compliance_cases CONFIGURE_DEPENDS
  "${CMAKE_SOURCE_DIR}/specs/compliance/cases/*.nsx"
  "${CMAKE_SOURCE_DIR}/specs/compliance/cases/*.nsl"
)
set(_nsx_generated_spec_db "${CMAKE_CURRENT_BINARY_DIR}/GeneratedSpecDb.inc")
set(_nsx_spec_db_inputs
  "${CMAKE_CURRENT_SOURCE_DIR}/gen_spec_db.py"
  "${CMAKE_SOURCE_DIR}/specs/nsx-language-specification.md"
  "${CMAKE_SOURCE_DIR}/specs/COMPATIBILITY_GUIDE.md"
  "${CMAKE_SOURCE_DIR}/specs/cli.md"
  "${CMAKE_SOURCE_DIR}/specs/compliance/coverage.csv"
  ${_nsx_spec_compliance_cases}
)

# Generate GeneratedSpecDb.inc at configure time as well so static analysis
# tools (clang-tidy, cppcheck, include-cleaner, iwyu) succeed immediately after
# cmake configure before a full build runs.
execute_process(
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/gen_spec_db.py"
          --repo-root "${CMAKE_SOURCE_DIR}"
          --output "${_nsx_generated_spec_db}"
  RESULT_VARIABLE _nsx_spec_db_rc
)
if(NOT _nsx_spec_db_rc EQUAL 0)
  message(FATAL_ERROR "Failed generating ${_nsx_generated_spec_db} (rc=${_nsx_spec_db_rc})")
endif()

add_custom_command(
  OUTPUT "${_nsx_generated_spec_db}"
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/gen_spec_db.py"
          --repo-root "${CMAKE_SOURCE_DIR}"
          --output "${_nsx_generated_spec_db}"
  DEPENDS ${_nsx_spec_db_inputs}
  COMMENT "Generating embedded NSX specification catalog GeneratedSpecDb.inc"
  VERBATIM
)
add_custom_target(NSXSpecDbIncGen DEPENDS "${_nsx_generated_spec_db}")

add_llvm_executable(nsx
  DiagramCmd.cpp
  FastSimCmd.cpp
  LecCmd.cpp
  main.cpp
  McpCmd.cpp
  McpSpecLookup.cpp
  McpTools.cpp
  McpWorkspace.cpp
  PpaAnalysis.cpp
  PpaCmd.cpp
  SimTestCmd.cpp
  UpdateCmd.cpp
  UpdateInstall.cpp
)

add_dependencies(nsx NSXSpecDbIncGen)
target_include_directories(nsx PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

llvm_update_compile_flags(nsx)

target_link_libraries(nsx
  PRIVATE
  NSXDiagram
  NSXDriver
  NSXFormat
  NSXLint
  NSXFrontend
  NSXSim
  NSXVerify
  LLVMSupport
  Threads::Threads
)

install(TARGETS nsx
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
