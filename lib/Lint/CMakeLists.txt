# SPDX-License-Identifier: Apache-2.0
add_library(NSXLint STATIC
  Lint.cpp
)
if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(NSXLint)
endif()
target_link_libraries(NSXLint
  PUBLIC
  NSXFrontend
)
