# SPDX-License-Identifier: Apache-2.0
add_executable(nsx-wasm
  wasm_api.cpp
  WasmCommon.cpp
  WasmFeatures.cpp
)

set_target_properties(nsx-wasm PROPERTIES
  OUTPUT_NAME "nsx_frontend"
  SUFFIX ".js"
)

target_link_libraries(nsx-wasm
  PRIVATE
  NSXDiagram
  NSXDriver
  NSXFormat
  NSXLint
  NSXFrontend
  NSXSim
  NSXVerify
)

target_link_options(nsx-wasm
  PRIVATE
  --bind
  -sMODULARIZE=1
  -sEXPORT_NAME=createNsxFrontendModule
  -sALLOW_MEMORY_GROWTH=1
  -sENVIRONMENT=web,worker,node
)
