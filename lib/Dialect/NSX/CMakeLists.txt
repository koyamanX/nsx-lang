# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXDialect
  NSXDialect.cpp

  DEPENDS
  MLIRNSXIncGen

  LINK_LIBS PUBLIC
  MLIRIR
  MLIRSupport
)
