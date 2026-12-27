# SPDX-License-Identifier: Apache-2.0
add_executable(nsx-frontend-standalone
  main.cpp
)

if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(nsx-frontend-standalone)
endif()

target_link_libraries(nsx-frontend-standalone
  PRIVATE
  NSXDiagram
  NSXDriver
  NSXFormat
  NSXLint
  NSXFrontend
  NSXSim
  NSXVerify
)
