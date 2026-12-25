# SPDX-License-Identifier: Apache-2.0
add_llvm_executable(nsx
  main.cpp
)

llvm_update_compile_flags(nsx)

target_link_libraries(nsx
  PRIVATE
  NSXDriver
  NSXFormat
  NSXFrontend
  NSXVerify
  LLVMSupport
)

install(TARGETS nsx
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
