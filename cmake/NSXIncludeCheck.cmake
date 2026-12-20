# SPDX-License-Identifier: Apache-2.0
# Custom targets to check C++ #include hygiene via clang-include-cleaner and include-what-you-use.

add_custom_target(include-cleaner
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_include_cleaner.sh"
          --build-dir "${CMAKE_BINARY_DIR}"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Running clang-include-cleaner across NSX C++ sources"
  USES_TERMINAL
)

add_custom_target(iwyu
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_iwyu.sh"
          --build-dir "${CMAKE_BINARY_DIR}"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Running include-what-you-use across NSX C++ sources"
  USES_TERMINAL
)

if(TARGET MLIRNSXIncGen)
  add_dependencies(include-cleaner MLIRNSXIncGen)
  add_dependencies(iwyu MLIRNSXIncGen)
endif()
