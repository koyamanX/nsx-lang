# SPDX-License-Identifier: Apache-2.0
add_library(NSXFormat STATIC
  Format.cpp
)
if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(NSXFormat)
endif()
