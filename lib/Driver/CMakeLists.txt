# SPDX-License-Identifier: Apache-2.0
if(NSX_STANDALONE_FRONTEND)
  add_library(NSXDriver STATIC
    Manifest.cpp
    SourceDriver.cpp
  )
  if(COMMAND llvm_update_compile_flags)
    llvm_update_compile_flags(NSXDriver)
  endif()
  target_link_libraries(NSXDriver PUBLIC NSXFrontend)
  add_library(NSXDriverStandalone ALIAS NSXDriver)
else()
  add_library(obj.NSXDriverCore OBJECT
    Manifest.cpp
    SourceDriver.cpp
  )
  if(COMMAND llvm_update_compile_flags)
    llvm_update_compile_flags(obj.NSXDriverCore)
  endif()
  add_library(NSXDriver STATIC $<TARGET_OBJECTS:obj.NSXDriverCore>)
  target_link_libraries(NSXDriver PUBLIC NSXFrontend)
  add_library(NSXDriverStandalone STATIC $<TARGET_OBJECTS:obj.NSXDriverCore>)
  target_link_libraries(NSXDriverStandalone PUBLIC NSXFrontendStandalone)
endif()
