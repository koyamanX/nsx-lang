# SPDX-License-Identifier: Apache-2.0
set(NSX_FRONTEND_SOURCES
  Diagnostic.cpp
  Preprocessor.cpp
  Lexer.cpp
  Parser.cpp
  ParserEdition11.cpp
  Edition11Packages.cpp
  Edition11Monomorphize.cpp
  Edition11Lowering.cpp
  Edition11Match.cpp
  Edition11ArraysAndStructs.cpp
  Edition11ConstFunc.cpp
  NSLEmit.cpp
  CoreIR.cpp
  StructuredIR.cpp
  DebugSVGen.cpp
  DebugSVMap.cpp
  DebugSVSeq.cpp
  DebugSVBehavior.cpp
  DebugSVEmit.cpp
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
  add_library(NSXFrontendStandalone ALIAS NSXFrontend)
else()
  add_mlir_library(NSXFrontend
    ${NSX_FRONTEND_SOURCES}

    DISABLE_INSTALL

    LINK_LIBS PUBLIC
    LLVMSupport
  )
  add_library(NSXFrontendStandalone STATIC ${NSX_FRONTEND_SOURCES})
  target_compile_definitions(NSXFrontendStandalone PRIVATE NSX_STANDALONE_FRONTEND=1)
  set_target_properties(NSXFrontendStandalone PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
  if(COMMAND llvm_update_compile_flags)
    llvm_update_compile_flags(NSXFrontendStandalone)
  endif()
endif()
