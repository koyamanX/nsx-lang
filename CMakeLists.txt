# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
project(nsx-lang LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Fall back to the local user-space CIRCT SDK if CMAKE_PREFIX_PATH was not passed.
if(NOT CMAKE_PREFIX_PATH)
  if(DEFINED ENV{CIRCT_SDK_DIR} AND EXISTS "$ENV{CIRCT_SDK_DIR}/lib/cmake/circt/CIRCTConfig.cmake")
    list(APPEND CMAKE_PREFIX_PATH "$ENV{CIRCT_SDK_DIR}")
  elseif(EXISTS "${CMAKE_SOURCE_DIR}/.tools/circt/firtool-1.164.0/lib/cmake/circt/CIRCTConfig.cmake")
    list(APPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/.tools/circt/firtool-1.164.0")
  endif()
endif()

find_package(CIRCT REQUIRED CONFIG)
find_package(MLIR REQUIRED CONFIG)
find_package(LLVM REQUIRED CONFIG)

message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION} in ${LLVM_DIR}")
message(STATUS "Found MLIR in ${MLIR_DIR}")
message(STATUS "Found CIRCT in ${CIRCT_DIR}")

list(APPEND CMAKE_MODULE_PATH "${MLIR_CMAKE_DIR}")
list(APPEND CMAKE_MODULE_PATH "${LLVM_CMAKE_DIR}")
list(APPEND CMAKE_MODULE_PATH "${CIRCT_CMAKE_DIR}")

include(TableGen)
include(AddLLVM)
include(AddMLIR)
include(AddCIRCT)
include(HandleLLVMOptions)

# Ensure mlir-tblgen resolves to the SDK binary even when PATH is minimal.
find_program(NSX_MLIR_TBLGEN_EXE NAMES mlir-tblgen HINTS "${LLVM_TOOLS_BINARY_DIR}" REQUIRED)
set(MLIR_TABLEGEN_EXE "${NSX_MLIR_TBLGEN_EXE}")
set(MLIR_TABLEGEN_TARGET "")

find_program(NSX_FIRTOOL_EXE NAMES firtool HINTS "${CIRCT_TOOLS_DIR}" "${LLVM_TOOLS_BINARY_DIR}")
find_program(NSX_CIRCT_VERILOG_EXE NAMES circt-verilog HINTS "${CIRCT_TOOLS_DIR}" "${LLVM_TOOLS_BINARY_DIR}")
find_program(NSX_VERILATOR_EXE NAMES verilator)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Embed runtime RPATH so build/nsx-opt and build/nsxc locate SDK shared libs without LD_LIBRARY_PATH.
set(CMAKE_BUILD_RPATH "${LLVM_LIBRARY_DIRS}")
set(CMAKE_INSTALL_RPATH "${LLVM_LIBRARY_DIRS}")

add_compile_definitions(
  NSX_SOURCE_ROOT="${CMAKE_SOURCE_DIR}"
)
if(NSX_FIRTOOL_EXE)
  add_compile_definitions(NSX_DEFAULT_FIRTOOL="${NSX_FIRTOOL_EXE}")
endif()

include_directories(
  ${LLVM_INCLUDE_DIRS}
  ${MLIR_INCLUDE_DIRS}
  ${CIRCT_INCLUDE_DIRS}
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_BINARY_DIR}/include
)
separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_definitions(${LLVM_DEFINITIONS_LIST})

add_subdirectory(include)
add_subdirectory(lib)
add_subdirectory(tools)

enable_testing()
add_subdirectory(test)
