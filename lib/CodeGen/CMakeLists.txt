# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXCodeGen
  MLIRGen.cpp
  TraceGen.cpp

  DISABLE_INSTALL

  LINK_LIBS PUBLIC
  NSXFrontend
  NSXDialect
  CIRCTHW
  CIRCTComb
  CIRCTSeq
  CIRCTSV
  MLIRIR
  MLIRSupport
  LLVMSupport
)
