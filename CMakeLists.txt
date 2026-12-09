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
add_test(
  NAME nsx_opt_datapath_mlir
  COMMAND "${CMAKE_BINARY_DIR}/nsx-opt" --lower-nsx-to-circt "${CMAKE_SOURCE_DIR}/test/datapath.mlir"
          -o "${CMAKE_BINARY_DIR}/datapath.hw.mlir"
)
if(NSX_FIRTOOL_EXE)
  add_test(
    NAME firtool_datapath_sv
    COMMAND "${NSX_FIRTOOL_EXE}" --format=mlir --verilog --disable-all-randomization --strip-debug-info
            "${CMAKE_BINARY_DIR}/datapath.hw.mlir" -o "${CMAKE_BINARY_DIR}/datapath.sv"
  )
  set_tests_properties(firtool_datapath_sv PROPERTIES DEPENDS nsx_opt_datapath_mlir)
  add_test(
    NAME nsxc_acc_compile
    COMMAND "${CMAKE_BINARY_DIR}/nsxc"
            --emit-core-ir "${CMAKE_BINARY_DIR}/Acc.ctest.core.json"
            --emit-trace "${CMAKE_BINARY_DIR}/Acc.ctest.trace.json"
            --output "${CMAKE_BINARY_DIR}/Acc.ctest.sv"
            "${CMAKE_SOURCE_DIR}/specs/compliance/cases/syntax/statements/main-book-Acc.nsx"
  )
  add_test(
    NAME nsxc_multifile_compile
    COMMAND "${CMAKE_BINARY_DIR}/nsxc"
            --top Top
            --emit-trace "${CMAKE_BINARY_DIR}/MultiFile.ctest.trace.json"
            --output "${CMAKE_BINARY_DIR}/MultiFile.ctest.sv"
            "${CMAKE_SOURCE_DIR}/test/multifile/child.nsl"
            "${CMAKE_SOURCE_DIR}/test/multifile/top.nsl"
  )
  add_test(
    NAME nsxc_multifile_parent_first_compile
    COMMAND "${CMAKE_BINARY_DIR}/nsxc"
            --top Top
            --output "${CMAKE_BINARY_DIR}/MultiFileParentFirst.ctest.sv"
            "${CMAKE_SOURCE_DIR}/test/multifile/top.nsl"
            "${CMAKE_SOURCE_DIR}/test/multifile/child.nsl"
  )
  if(NSX_CIRCT_VERILOG_EXE)
    add_test(
      NAME circt_verilog_datapath_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/datapath.sv"
    )
    set_tests_properties(circt_verilog_datapath_parse PROPERTIES DEPENDS firtool_datapath_sv)
    add_test(
      NAME circt_verilog_acc_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/Acc.ctest.sv"
    )
    set_tests_properties(circt_verilog_acc_parse PROPERTIES DEPENDS nsxc_acc_compile)
    add_test(
      NAME circt_verilog_multifile_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/MultiFile.ctest.sv"
    )
    set_tests_properties(circt_verilog_multifile_parse PROPERTIES DEPENDS nsxc_multifile_compile)
    add_test(
      NAME circt_verilog_multifile_parent_first_parse
      COMMAND "${NSX_CIRCT_VERILOG_EXE}" --parse-only "${CMAKE_BINARY_DIR}/MultiFileParentFirst.ctest.sv"
    )
    set_tests_properties(circt_verilog_multifile_parent_first_parse PROPERTIES DEPENDS nsxc_multifile_parent_first_compile)
  endif()
  if(NSX_VERILATOR_EXE)
    add_test(
      NAME nsxc_sim_runtime_verilator
      COMMAND python3 "${CMAKE_SOURCE_DIR}/test/sim_runtime/sim_runtime_check.py"
              --nsxc "${CMAKE_BINARY_DIR}/nsxc"
              --verilator "${NSX_VERILATOR_EXE}"
              --work-dir "${CMAKE_BINARY_DIR}/sim_runtime_test"
    )
  endif()
  add_test(
    NAME nsx_cli_compliance
    COMMAND python3 "${CMAKE_SOURCE_DIR}/specs/tools/check_cli.py"
            --nsx "${CMAKE_BINARY_DIR}/nsx"
            --nsxc "${CMAKE_BINARY_DIR}/nsxc"
  )
endif()
