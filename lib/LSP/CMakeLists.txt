# SPDX-License-Identifier: Apache-2.0
add_library(NSXLSP STATIC
  Json.cpp
  JsonRpc.cpp
  Uri.cpp
  TextPosition.cpp
  LspWorkspace.cpp
  LspFeatures.cpp
  LspServer.cpp
)
if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(NSXLSP)
endif()
target_link_libraries(NSXLSP
  PUBLIC
  NSXDriverStandalone
  NSXFormat
  NSXLintStandalone
  NSXFrontendStandalone
)
