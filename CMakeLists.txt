# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_SOURCE_DIR}/VERSION"
)
file(STRINGS "${CMAKE_SOURCE_DIR}/VERSION" _nsx_version_lines LIMIT_COUNT 1)
if(NOT _nsx_version_lines)
  message(FATAL_ERROR "VERSION file is missing or empty: ${CMAKE_SOURCE_DIR}/VERSION")
endif()
list(GET _nsx_version_lines 0 _nsx_default_ver)
string(STRIP "${_nsx_default_ver}" _nsx_default_ver)
if(NOT _nsx_default_ver)
  message(FATAL_ERROR "VERSION file contains only whitespace: ${CMAKE_SOURCE_DIR}/VERSION")
endif()

set(NSX_PACKAGE_VERSION "" CACHE STRING
  "NSX package version override (defaults to VERSION file when empty)")
string(STRIP "${NSX_PACKAGE_VERSION}" _nsx_effective_ver)
if(_nsx_effective_ver STREQUAL "")
  set(_nsx_effective_ver "${_nsx_default_ver}")
endif()
if(_nsx_effective_ver MATCHES "[\r\n\"\\\\]")
  message(FATAL_ERROR "Invalid characters in NSX_PACKAGE_VERSION: '${_nsx_effective_ver}'")
endif()
set(NSX_PACKAGE_VERSION "${_nsx_effective_ver}")

string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+(\\.[0-9]+)?" _nsx_num_ver "${NSX_PACKAGE_VERSION}")
if(NOT _nsx_num_ver)
  string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+(\\.[0-9]+)?" _nsx_num_ver "${_nsx_default_ver}")
endif()
if(NOT _nsx_num_ver)
  message(FATAL_ERROR
    "Could not extract numeric X.Y.Z[.W] version prefix from NSX_PACKAGE_VERSION='${NSX_PACKAGE_VERSION}' or VERSION='${_nsx_default_ver}'")
endif()
project(nsx-lang VERSION "${_nsx_num_ver}" LANGUAGES C CXX)

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/include/nsx/Version.h.inc.in"
  "${CMAKE_CURRENT_BINARY_DIR}/include/nsx/Version.h.inc"
  @ONLY
)
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/include/nsx/Version.h.inc.in"
  "${CMAKE_CURRENT_BINARY_DIR}/version-include/nsx/Version.h.inc"
  @ONLY
)
add_compile_definitions(NSX_HAS_GENERATED_VERSION_INC=1)

if(NSX_VERSION_CONFIGURE_TEST_ONLY)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
  foreach(_nsx_cfg IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_nsx_cfg} "${CMAKE_BINARY_DIR}")
  endforeach()
  include_directories(
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/version-include"
  )
  include_directories(SYSTEM "${CMAKE_CURRENT_BINARY_DIR}/include")
  file(TO_CMAKE_PATH "${NSX_VERSION_PROBE_SOURCE}" _nsx_probe_src)
  add_executable(nsx-version-probe "${_nsx_probe_src}")
  set_target_properties(nsx-version-probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}"
  )
  return()
endif()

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
option(NSX_ENABLE_SUBMODULE_CTEST
  "Run turboV and rv32x_dev submodule regression suites in CTest"
  OFF)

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
  ${CMAKE_CURRENT_BINARY_DIR}/version-include
)
include_directories(SYSTEM
  ${CMAKE_CURRENT_BINARY_DIR}/include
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
