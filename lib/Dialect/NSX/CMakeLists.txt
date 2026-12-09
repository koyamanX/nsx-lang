# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXDialect
  NSXDialect.cpp

  DEPENDS
  MLIRNSXIncGen

  DISABLE_INSTALL

  LINK_LIBS PUBLIC
  MLIRIR
  MLIRSupport
)
