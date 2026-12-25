# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
set(NSX_PACKAGE_VERSION "0.1.0" CACHE STRING "NSX package version string")
if(NOT NSX_PACKAGE_VERSION)
  set(NSX_PACKAGE_VERSION "0.1.0")
endif()
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" _nsx_num_ver "${NSX_PACKAGE_VERSION}")
if(NOT _nsx_num_ver)
  set(_nsx_num_ver "0.1.0")
endif()
project(nsx-lang VERSION "${_nsx_num_ver}" LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(EMSCRIPTEN)
  set(_nsx_default_standalone_only ON)
else()
  set(_nsx_default_standalone_only OFF)
endif()
option(NSX_STANDALONE_FRONTEND_ONLY
  "Build only LLVMSupport-free NSXFrontend, NSXFormat, and standalone/Wasm targets without LLVM/MLIR/CIRCT"
  ${_nsx_default_standalone_only})

if(EMSCRIPTEN OR NSX_STANDALONE_FRONTEND_ONLY)
  set(_nsx_default_standalone_fe ON)
else()
  set(_nsx_default_standalone_fe OFF)
endif()
option(NSX_STANDALONE_FRONTEND
  "Build NSXFrontend without LLVMSupport using pure C++17 APIntCompat"
  ${_nsx_default_standalone_fe})
if(EMSCRIPTEN OR NSX_STANDALONE_FRONTEND_ONLY)
  set(NSX_STANDALONE_FRONTEND ON CACHE BOOL
    "Build NSXFrontend without LLVMSupport using pure C++17 APIntCompat" FORCE)
endif()

option(NSX_EMBED_BUILD_PATHS "Embed local SDK RPATH and firtool path for non-packaged dev builds" ON)
option(NSX_BUNDLE_FIRTOOL "Bundle firtool executable in installed packages" OFF)
set(NSX_BUNDLE_FIRTOOL_PATH "" CACHE FILEPATH "Explicit firtool executable path to bundle")

if(NOT NSX_STANDALONE_FRONTEND_ONLY)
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
else()
  message(STATUS "Configuring NSX in standalone frontend mode (NSX_STANDALONE_FRONTEND_ONLY=ON, zero LLVM/MLIR/CIRCT dependencies)")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(MSVC)
  add_compile_options(/utf-8 /bigobj /Gy /Gw)
  add_compile_definitions(NOMINMAX)
  add_link_options(/OPT:REF)
else()
  add_compile_options(
    -Wall
    -Wextra
    -Wno-missing-field-initializers
    -Wunused
    -Wunused-parameter
    -Werror=unused
    -Werror=unused-parameter
    -Werror=unused-but-set-variable
    -Werror=unused-but-set-parameter
    -ffunction-sections
    -fdata-sections
  )
  if(APPLE)
    add_link_options(-Wl,-dead_strip)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_link_options(-Wl,--as-needed -Wl,--gc-sections)
  endif()
endif()

if(NOT NSX_STANDALONE_FRONTEND_ONLY)
  # Embed runtime RPATH so local dev builds locate SDK shared libs without LD_LIBRARY_PATH.
  if(NSX_EMBED_BUILD_PATHS)
    set(CMAKE_BUILD_RPATH "${LLVM_LIBRARY_DIRS}")
    set(CMAKE_INSTALL_RPATH "${LLVM_LIBRARY_DIRS}")
    if(NSX_FIRTOOL_EXE)
      add_compile_definitions(NSX_DEFAULT_FIRTOOL="${NSX_FIRTOOL_EXE}")
    endif()
  endif()

  include_directories(SYSTEM
    ${LLVM_INCLUDE_DIRS}
    ${MLIR_INCLUDE_DIRS}
    ${CIRCT_INCLUDE_DIRS}
    ${CMAKE_CURRENT_BINARY_DIR}/include
  )
  separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND "${LLVM_DEFINITIONS}")
  add_definitions(${LLVM_DEFINITIONS_LIST})
endif()

include_directories(
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

include("${CMAKE_SOURCE_DIR}/cmake/Bitwuzla.cmake")

add_subdirectory(include)
add_subdirectory(lib)
add_subdirectory(tools)

enable_testing()
add_subdirectory(test)

include("${CMAKE_SOURCE_DIR}/cmake/NSXClangTidy.cmake")
include("${CMAKE_SOURCE_DIR}/cmake/NSXLizard.cmake")
include("${CMAKE_SOURCE_DIR}/cmake/NSXJscpd.cmake")
if(NOT NSX_STANDALONE_FRONTEND_ONLY)
  include("${CMAKE_SOURCE_DIR}/cmake/NSXPackaging.cmake")
endif()
