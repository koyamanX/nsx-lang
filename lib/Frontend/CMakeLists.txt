# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXFrontend
  Diagnostic.cpp
  Preprocessor.cpp
  Lexer.cpp
  Parser.cpp
  Sema.cpp
  CoreIR.cpp
  MLIRGen.cpp
  TraceGen.cpp

  LINK_LIBS PUBLIC
  NSXDialect
  CIRCTHW
  CIRCTComb
  CIRCTSeq
  CIRCTSV
  MLIRIR
  MLIRSupport
  LLVMSupport
)
