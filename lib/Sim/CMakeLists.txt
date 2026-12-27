# SPDX-License-Identifier: Apache-2.0
add_library(NSXSim STATIC
  FourState.cpp
  SimCoverage.cpp
  SimEngine.cpp
  SimWaveform.cpp
)

target_link_libraries(NSXSim
  PUBLIC
  NSXFrontend
)
