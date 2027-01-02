# SPDX-License-Identifier: Apache-2.0
# Custom target to run cppcheck across NSX C++ sources using compile_commands.json.

add_custom_target(cppcheck
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_cppcheck.sh"
          --build-dir "${CMAKE_BINARY_DIR}"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Running cppcheck across NSX C++ sources"
  USES_TERMINAL
)

if(TARGET MLIRNSXIncGen)
  add_dependencies(cppcheck MLIRNSXIncGen)
endif()
