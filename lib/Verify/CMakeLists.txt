# SPDX-License-Identifier: Apache-2.0
add_library(NSXVerify STATIC
  CodegenEquiv.cpp
  EquivCheck.cpp
  SMTEncoder.cpp
  Verifier.cpp
  Waveform.cpp
)

if(MSVC)
  target_compile_options(NSXVerify PRIVATE /EHsc /GR)
elseif(EMSCRIPTEN)
  target_compile_options(NSXVerify PRIVATE -fwasm-exceptions -frtti)
else()
  target_compile_options(NSXVerify PRIVATE -fexceptions -frtti)
endif()

target_link_libraries(NSXVerify
  PUBLIC
  NSXDriver
  NSXFrontend
  bitwuzla_static
)
