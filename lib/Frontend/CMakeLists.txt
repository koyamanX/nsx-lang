# SPDX-License-Identifier: Apache-2.0
add_mlir_library(NSXFrontend
  Diagnostic.cpp
  Preprocessor.cpp
  Lexer.cpp
  Parser.cpp
  CoreIR.cpp
  SemanticIndex.cpp
  Sema.cpp
  SemaConstEval.cpp
  SemaHierarchy.cpp
  SemaWidth.cpp
  SemaControl.cpp
  SemaStmt.cpp
  SemaCheck.cpp

  DISABLE_INSTALL

  LINK_LIBS PUBLIC
  LLVMSupport
)
