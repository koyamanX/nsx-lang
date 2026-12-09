# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXDriver
  Manifest.cpp
  SourceDriver.cpp

  DISABLE_INSTALL

  LINK_LIBS PUBLIC
  NSXFrontend
  LLVMSupport
)
