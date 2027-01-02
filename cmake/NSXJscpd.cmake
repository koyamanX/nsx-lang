# SPDX-License-Identifier: Apache-2.0
# Custom target to detect duplicate code clones across NSX C++ and Python sources via jscpd.

add_custom_target(jscpd
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/run_jscpd.sh"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  COMMENT "Detecting C++ and Python code clones via jscpd"
  USES_TERMINAL
)
