# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXDriver
  Manifest.cpp
  SourceDriver.cpp

  LINK_LIBS PUBLIC
  NSXFrontend
  LLVMSupport
)
