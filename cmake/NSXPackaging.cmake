# SPDX-License-Identifier: Apache-2.0
if(NOT NSX_EMBED_BUILD_PATHS)
  set(_nsx_shared_sdk_targets "")
  foreach(_nsx_sdk_tgt IN ITEMS LLVMSupport MLIRIR CIRCTHW)
    if(TARGET ${_nsx_sdk_tgt})
      get_target_property(_nsx_sdk_tgt_type ${_nsx_sdk_tgt} TYPE)
      if(_nsx_sdk_tgt_type STREQUAL "SHARED_LIBRARY")
        list(APPEND _nsx_shared_sdk_targets "${_nsx_sdk_tgt}")
      endif()
    endif()
  endforeach()
  if(LLVM_ENABLE_SHARED_LIBS OR _nsx_shared_sdk_targets)
    message(FATAL_ERROR
      "NSX_EMBED_BUILD_PATHS is OFF (redistributable package mode), but the selected "
      "CIRCT/MLIR/LLVM SDK in '${CIRCT_DIR}' was built with shared libraries "
      "(${_nsx_shared_sdk_targets}). Stripping RPATH against a shared SDK produces "
      "packaged binaries that fail to start on clean systems with missing libLLVM/libMLIR/libCIRCT .so errors. "
      "Pass -DCMAKE_PREFIX_PATH=<path-to-circt-full-static> (e.g. circt-full-static-linux-x64.tar.gz), "
      "or keep -DNSX_EMBED_BUILD_PATHS=ON for local development builds.")
  endif()

  foreach(_nsx_tgt IN ITEMS nsx nsxc nsx-opt nsxd)
    if(TARGET ${_nsx_tgt})
      set_target_properties(${_nsx_tgt} PROPERTIES
        BUILD_RPATH ""
        INSTALL_RPATH ""
        BUILD_WITH_INSTALL_RPATH OFF
      )
    endif()
  endforeach()
endif()

if(NSX_BUNDLE_FIRTOOL)
  if(NSX_BUNDLE_FIRTOOL_PATH)
    set(_nsx_firtool_to_bundle "${NSX_BUNDLE_FIRTOOL_PATH}")
  else()
    set(_nsx_firtool_to_bundle "${NSX_FIRTOOL_EXE}")
  endif()
  if(NOT _nsx_firtool_to_bundle OR NOT EXISTS "${_nsx_firtool_to_bundle}")
    message(FATAL_ERROR
      "NSX_BUNDLE_FIRTOOL is ON but firtool executable could not be found. "
      "Set NSX_BUNDLE_FIRTOOL_PATH or ensure firtool is available in CIRCT SDK / PATH.")
  endif()
  if(NOT NSX_EMBED_BUILD_PATHS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(_nsx_readelf_exe NAMES readelf eu-readelf)
    if(_nsx_readelf_exe)
      execute_process(
        COMMAND "${_nsx_readelf_exe}" -d "${_nsx_firtool_to_bundle}"
        OUTPUT_VARIABLE _nsx_firtool_dyn
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
      )
      if(_nsx_firtool_dyn MATCHES "\\(NEEDED\\)[^\n]*\\[(lib(LLVM|MLIR|CIRCT|z3)[^]]*\\.so[^]]*)\\]")
        message(FATAL_ERROR
          "NSX_BUNDLE_FIRTOOL is ON with NSX_EMBED_BUILD_PATHS=OFF, but '${_nsx_firtool_to_bundle}' "
          "dynamically links non-base library '${CMAKE_MATCH_1}', which will be missing on clean "
          "target systems (and is not scanned by CPack shlibdeps for prebuilt PROGRAMS). "
          "Pass -DNSX_BUNDLE_FIRTOOL_PATH=<path-to-standalone-firtool> from firrtl-bin-linux-x64.tar.gz.")
      endif()
    endif()
  endif()
  install(PROGRAMS "${_nsx_firtool_to_bundle}"
    DESTINATION "${CMAKE_INSTALL_BINDIR}"
    RENAME "firtool${CMAKE_EXECUTABLE_SUFFIX}"
  )
endif()

# Rewrite relative repository links for the flat installed doc directory while
# keeping the source file browsable in the repository.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_SOURCE_DIR}/packaging/THIRD_PARTY_NOTICES.md"
)
file(READ "${CMAKE_SOURCE_DIR}/packaging/THIRD_PARTY_NOTICES.md" _nsx_third_party_notices)
string(REPLACE "](../LICENSE.md)" "](LICENSE.md)" _nsx_third_party_notices "${_nsx_third_party_notices}")
string(REPLACE "](../NOTICE.md)" "](NOTICE.md)" _nsx_third_party_notices "${_nsx_third_party_notices}")
file(WRITE "${CMAKE_BINARY_DIR}/packaging/THIRD_PARTY_NOTICES.md" "${_nsx_third_party_notices}")

install(FILES
  "${CMAKE_SOURCE_DIR}/LICENSE.md"
  "${CMAKE_SOURCE_DIR}/NOTICE.md"
  "${CMAKE_SOURCE_DIR}/README.md"
  "${CMAKE_BINARY_DIR}/packaging/THIRD_PARTY_NOTICES.md"
  DESTINATION "${CMAKE_INSTALL_DOCDIR}"
)

if(EXISTS "${CMAKE_SOURCE_DIR}/stdlib")
  install(DIRECTORY "${CMAKE_SOURCE_DIR}/stdlib/"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/nsx/stdlib"
    PATTERN "target" EXCLUDE
    PATTERN "build" EXCLUDE
    PATTERN "__pycache__" EXCLUDE
    PATTERN "*.pyc" EXCLUDE
    PATTERN ".DS_Store" EXCLUDE
  )
endif()

install(DIRECTORY
  "${CMAKE_SOURCE_DIR}/editors/vim"
  "${CMAKE_SOURCE_DIR}/editors/emacs"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/nsx/editors"
  PATTERN "__pycache__" EXCLUDE
  PATTERN "*.elc" EXCLUDE
  PATTERN ".DS_Store" EXCLUDE
)

install(DIRECTORY
  "${CMAKE_SOURCE_DIR}/.skills/nsx-design"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/nsx/skills"
  PATTERN ".DS_Store" EXCLUDE
)

install(DIRECTORY
  "${CMAKE_SOURCE_DIR}/packaging/ai/plugins/nsx/"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/nsx/plugins/nsx"
  PATTERN ".DS_Store" EXCLUDE
)

install(DIRECTORY
  "${CMAKE_SOURCE_DIR}/.skills/nsx-design"
  DESTINATION "${CMAKE_INSTALL_DATADIR}/nsx/plugins/nsx/skills"
  PATTERN ".DS_Store" EXCLUDE
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_nsx_os "linux")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(_nsx_os "macos")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(_nsx_os "windows")
else()
  string(TOLOWER "${CMAKE_SYSTEM_NAME}" _nsx_os)
endif()

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _nsx_raw_arch)
if(_nsx_raw_arch MATCHES "^(x86_64|amd64)$")
  set(_nsx_arch "x86_64")
elseif(_nsx_raw_arch MATCHES "^(aarch64|arm64)$")
  set(_nsx_arch "arm64")
else()
  set(_nsx_arch "${_nsx_raw_arch}")
endif()

set(CPACK_PACKAGE_NAME "nsx-lang")
set(CPACK_PACKAGE_VENDOR "nsx-lang")
set(CPACK_PACKAGE_VERSION "${NSX_PACKAGE_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "nsx-${NSX_PACKAGE_VERSION}-${_nsx_os}-${_nsx_arch}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
  "NSX (Next Synthesis eXtended) hardware description language compiler toolchain")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/nsx-lang/nsx-lang")
set(CPACK_PACKAGE_CONTACT "koyamanX <ckoyama.1996@gmail.com>")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE.md")
set(CPACK_PROJECT_CONFIG_FILE "${CMAKE_SOURCE_DIR}/cmake/CPackProjectConfig.cmake")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(CPACK_STRIP_FILES TRUE)
endif()

set(CPACK_DEBIAN_PACKAGE_NAME "nsx-lang")
set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "koyamanX <ckoyama.1996@gmail.com>")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/nsx-lang/nsx-lang")

set(CPACK_RPM_PACKAGE_NAME "nsx-lang")
set(CPACK_RPM_FILE_NAME "RPM-DEFAULT")
set(CPACK_RPM_PACKAGE_LICENSE "Apache-2.0")
set(CPACK_RPM_PACKAGE_GROUP "Development/Tools")
set(CPACK_RPM_PACKAGE_URL "https://github.com/nsx-lang/nsx-lang")

include(CPack)
