# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXFormat
  Format.cpp

  LINK_LIBS PUBLIC
  LLVMSupport
)
