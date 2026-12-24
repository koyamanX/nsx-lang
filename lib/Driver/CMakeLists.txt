# SPDX-License-Identifier: Apache-2.0
add_library(NSXDriver STATIC
  Manifest.cpp
  SourceDriver.cpp
)
if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(NSXDriver)
endif()
target_link_libraries(NSXDriver PUBLIC NSXFrontend)
