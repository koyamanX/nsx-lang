# SPDX-License-Identifier: Apache-2.0
add_library(NSXDiagram STATIC
  Diagram.cpp
  DiagramRender.cpp
)

target_link_libraries(NSXDiagram
  PUBLIC
  NSXFrontend
)
