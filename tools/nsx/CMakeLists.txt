# SPDX-License-Identifier: Apache-2.0
add_llvm_executable(nsx
  LecCmd.cpp
  main.cpp
)

llvm_update_compile_flags(nsx)

target_link_libraries(nsx
  PRIVATE
  NSXDriver
  NSXFormat
  NSXLint
  NSXFrontend
  NSXSim
  NSXVerify
  LLVMSupport
)

install(TARGETS nsx
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
