# SPDX-License-Identifier: Apache-2.0
add_llvm_executable(nsx-opt
  nsx-opt.cpp
)

llvm_update_compile_flags(nsx-opt)

target_link_libraries(nsx-opt
  PRIVATE
  NSXDialect
  NSXToCIRCT
  CIRCTComb
  CIRCTHW
  CIRCTSeq
  CIRCTSV
  CIRCTSupport
  MLIRIR
  MLIROptLib
  MLIRPass
  MLIRSupport
  MLIRTransforms
)

install(TARGETS nsx-opt
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
