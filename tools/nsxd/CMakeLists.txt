# SPDX-License-Identifier: Apache-2.0
add_executable(nsxd
  main.cpp
)
if(COMMAND llvm_update_compile_flags)
  llvm_update_compile_flags(nsxd)
endif()
target_link_libraries(nsxd
  PRIVATE
  NSXLSP
  NSXDriverStandalone
  NSXFormat
  NSXLintStandalone
  NSXFrontendStandalone
)
install(TARGETS nsxd RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
