# SPDX-License-Identifier: Apache-2.0
# Custom target to measure C++ code metrics (CCN, NLOC, parameter count) via lizard.

add_custom_target(lizard
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_lizard.sh"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Measuring C++ complexity and parameter metrics via lizard"
  USES_TERMINAL
)
