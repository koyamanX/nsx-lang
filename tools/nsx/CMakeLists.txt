# SPDX-License-Identifier: Apache-2.0
find_package(Threads REQUIRED)

add_llvm_executable(nsx
  DiagramCmd.cpp
  FastSimCmd.cpp
  LecCmd.cpp
  main.cpp
  PpaAnalysis.cpp
  PpaCmd.cpp
  SimTestCmd.cpp
)

llvm_update_compile_flags(nsx)

target_link_libraries(nsx
  PRIVATE
  NSXDiagram
  NSXDriver
  NSXFormat
  NSXLint
  NSXFrontend
  NSXSim
  NSXVerify
  LLVMSupport
  Threads::Threads
)

install(TARGETS nsx
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
