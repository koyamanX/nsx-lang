# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXToCIRCT
  LowerNSXToCIRCT.cpp

  DISABLE_INSTALL

  LINK_LIBS PUBLIC
  NSXDialect
  CIRCTComb
  CIRCTHW
  CIRCTSeq
  CIRCTSV
  MLIRIR
  MLIRPass
  MLIRSupport
  MLIRTransforms
)
