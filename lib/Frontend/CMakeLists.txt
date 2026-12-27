# SPDX-License-Identifier: Apache-2.0
set(NSX_FRONTEND_SOURCES
  Diagnostic.cpp
  Preprocessor.cpp
  Lexer.cpp
  Parser.cpp
  CoreIR.cpp
  StructuredIR.cpp
  SemanticIndex.cpp
  Sema.cpp
  SemaConstEval.cpp
  SemaHierarchy.cpp
  SemaWidth.cpp
  SemaControl.cpp
  SemaStmt.cpp
  SemaCheck.cpp
)

if(NSX_STANDALONE_FRONTEND)
  add_library(NSXFrontend STATIC ${NSX_FRONTEND_SOURCES})
  target_compile_definitions(NSXFrontend PRIVATE NSX_STANDALONE_FRONTEND=1)
  if(COMMAND llvm_update_compile_flags)
    llvm_update_compile_flags(NSXFrontend)
  endif()
else()
  add_mlir_library(NSXFrontend
    ${NSX_FRONTEND_SOURCES}

    DISABLE_INSTALL

    LINK_LIBS PUBLIC
    LLVMSupport
  )
endif()
