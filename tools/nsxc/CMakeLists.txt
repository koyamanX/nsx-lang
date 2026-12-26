# SPDX-License-Identifier: Apache-2.0
add_llvm_executable(nsxc
  main.cpp
)

llvm_update_compile_flags(nsxc)

target_link_libraries(nsxc
  PRIVATE
  NSXDriver
  NSXCodeGen
  NSXFrontend
  NSXSim
  NSXVerify
  NSXDialect
  NSXToCIRCT
  CIRCTComb
  CIRCTHW
  CIRCTSeq
  CIRCTSV
  CIRCTSupport
  MLIRIR
  MLIRPass
  MLIRSupport
  MLIRTransforms
  LLVMSupport
)

install(TARGETS nsxc
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
