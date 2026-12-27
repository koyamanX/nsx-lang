# SPDX-License-Identifier: Apache-2.0
# Internal NSX compiler libraries are always built and linked statically so
# `-DBUILD_SHARED_LIBS=ON` does not produce un-installed shared libraries.
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(Frontend)
add_subdirectory(Diagram)
add_subdirectory(Format)
add_subdirectory(Lint)
add_subdirectory(Driver)
add_subdirectory(Sim)
add_subdirectory(Verify)
if(NOT EMSCRIPTEN)
  add_subdirectory(LSP)
endif()
if(NOT NSX_STANDALONE_FRONTEND_ONLY)
  add_subdirectory(Dialect)
  add_subdirectory(Conversion)
  add_subdirectory(CodeGen)
endif()
