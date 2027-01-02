# SPDX-License-Identifier: Apache-2.0
# Custom target to run clang-tidy across NSX C++ sources using compile_commands.json.

add_custom_target(clang-tidy
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_clang_tidy.sh"
          --build-dir "${CMAKE_BINARY_DIR}"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Running clang-tidy across NSX C++ sources"
  USES_TERMINAL
)

add_custom_target(clang-tidy-complexity
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_clang_tidy.sh"
          --build-dir "${CMAKE_BINARY_DIR}"
          --complexity
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Measuring C++ Cognitive Complexity via clang-tidy"
  USES_TERMINAL
)

if(TARGET MLIRNSXIncGen)
  add_dependencies(clang-tidy MLIRNSXIncGen)
  add_dependencies(clang-tidy-complexity MLIRNSXIncGen)
endif()

include("${CMAKE_SOURCE_DIR}/cmake/NSXCppcheck.cmake")
include("${CMAKE_SOURCE_DIR}/cmake/NSXIncludeCheck.cmake")
