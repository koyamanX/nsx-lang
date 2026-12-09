# SPDX-License-Identifier: Apache-2.0
# Internal NSX compiler libraries are always built and linked statically so
# `-DBUILD_SHARED_LIBS=ON` does not produce un-installed shared libraries.
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(Dialect)
add_subdirectory(Conversion)
add_subdirectory(Frontend)
add_subdirectory(CodeGen)
add_subdirectory(Format)
add_subdirectory(Driver)
