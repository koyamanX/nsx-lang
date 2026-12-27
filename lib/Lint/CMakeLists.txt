# SPDX-License-Identifier: Apache-2.0
if(NSX_STANDALONE_FRONTEND)
  add_library(NSXLint STATIC
    Lint.cpp
  )
  if(COMMAND llvm_update_compile_flags)
    llvm_update_compile_flags(NSXLint)
  endif()
  target_link_libraries(NSXLint PUBLIC NSXFrontend)
  add_library(NSXLintStandalone ALIAS NSXLint)
else()
  add_library(obj.NSXLintCore OBJECT
    Lint.cpp
  )
  if(COMMAND llvm_update_compile_flags)
    llvm_update_compile_flags(obj.NSXLintCore)
  endif()
  add_library(NSXLint STATIC $<TARGET_OBJECTS:obj.NSXLintCore>)
  target_link_libraries(NSXLint PUBLIC NSXFrontend)
  add_library(NSXLintStandalone STATIC $<TARGET_OBJECTS:obj.NSXLintCore>)
  target_link_libraries(NSXLintStandalone PUBLIC NSXFrontendStandalone)
endif()
