# SPDX-License-Identifier: Apache-2.0
# Static third-party build of CaDiCaL 2.1.2 (MIT), SymFPU (BSD-3-Clause), and
# Bitwuzla 0.8.2 (MIT) in GMP-free mode (clean-room C++17 Apache-2.0 bigint)
# across Linux, macOS, Windows MSVC, and Emscripten Wasm.

include(FetchContent)

set(_nsx_cadical_url
  "https://github.com/arminbiere/cadical/archive/rel-2.1.2.tar.gz")
set(_nsx_cadical_sha256
  "292c2bb8d712d6d05fce3d3df63b922b8fa45e03974a79f7bae5bf68c284f131")

set(_nsx_symfpu_url
  "https://github.com/martin-cs/symfpu/archive/22d993d880f66b2e470c3928e0e61bdf61419702.tar.gz")
set(_nsx_symfpu_sha256
  "b521ddfff31a9f5cb7a78c6dd5e6684e563d8c67b77e718087d3ef739625c803")

set(_nsx_bitwuzla_url
  "https://github.com/bitwuzla/bitwuzla/archive/refs/tags/0.8.2.tar.gz")
set(_nsx_bitwuzla_sha256
  "637ed0b8d43291004089543b8c7bb744d325231113cab9bfa07f7bb7a154eeb5")

if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.28")
  FetchContent_Declare(cadical
    URL "${_nsx_cadical_url}"
    URL_HASH "SHA256=${_nsx_cadical_sha256}"
    SOURCE_SUBDIR "__nsx_no_cmakelists__"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_Declare(symfpu
    URL "${_nsx_symfpu_url}"
    URL_HASH "SHA256=${_nsx_symfpu_sha256}"
    SOURCE_SUBDIR "__nsx_no_cmakelists__"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_Declare(bitwuzla
    URL "${_nsx_bitwuzla_url}"
    URL_HASH "SHA256=${_nsx_bitwuzla_sha256}"
    SOURCE_SUBDIR "__nsx_no_cmakelists__"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(cadical symfpu bitwuzla)
else()
  FetchContent_Declare(cadical
    URL "${_nsx_cadical_url}"
    URL_HASH "SHA256=${_nsx_cadical_sha256}"
  )
  FetchContent_Declare(symfpu
    URL "${_nsx_symfpu_url}"
    URL_HASH "SHA256=${_nsx_symfpu_sha256}"
  )
  FetchContent_Declare(bitwuzla
    URL "${_nsx_bitwuzla_url}"
    URL_HASH "SHA256=${_nsx_bitwuzla_sha256}"
  )
  foreach(_dep IN ITEMS cadical symfpu bitwuzla)
    FetchContent_GetProperties(${_dep})
    if(NOT ${_dep}_POPULATED)
      FetchContent_Populate(${_dep})
    endif()
  endforeach()
endif()

# Stage SymFPU headers under <symfpu/core/*.h> and <symfpu/utils/*.h>
set(_nsx_symfpu_inc "${CMAKE_BINARY_DIR}/_deps/symfpu-inc")
file(MAKE_DIRECTORY "${_nsx_symfpu_inc}/symfpu/core"
                    "${_nsx_symfpu_inc}/symfpu/utils")
file(GLOB _symfpu_core_hdrs "${symfpu_SOURCE_DIR}/core/*.h")
file(GLOB _symfpu_util_hdrs "${symfpu_SOURCE_DIR}/utils/*.h")
file(COPY ${_symfpu_core_hdrs} DESTINATION "${_nsx_symfpu_inc}/symfpu/core")
file(COPY ${_symfpu_util_hdrs} DESTINATION "${_nsx_symfpu_inc}/symfpu/utils")

# Generate CaDiCaL build.hpp
set(_nsx_cadical_inc "${CMAKE_BINARY_DIR}/_deps/cadical-inc")
file(MAKE_DIRECTORY "${_nsx_cadical_inc}")
file(WRITE "${_nsx_cadical_inc}/build.hpp"
  "#define VERSION \"2.1.2\"\n"
  "#define IDENTIFIER \"\"\n"
  "#define COMPILER \"\"\n"
  "#define FLAGS \"\"\n"
  "#define DATE \"\"\n"
)

# Generate Bitwuzla config.h
set(_nsx_bitwuzla_inc "${CMAKE_BINARY_DIR}/_deps/bitwuzla-inc")
file(MAKE_DIRECTORY "${_nsx_bitwuzla_inc}")
file(WRITE "${_nsx_bitwuzla_inc}/config.h"
  "#ifndef BZLA_CONFIG_H_INCLUDED\n"
  "#define BZLA_CONFIG_H_INCLUDED\n"
  "namespace bzla::config {\n"
  "static constexpr bool is_debug_build = false;\n"
  "static constexpr const char* git_id = \"0.8.2\";\n"
  "static constexpr const char* version = \"0.8.2\";\n"
  "static constexpr const char* license = \"MIT License (Bitwuzla 0.8.2, CaDiCaL 2.1.2) / BSD-3-Clause (SymFPU)\";\n"
  "static constexpr const char* os = \"${CMAKE_SYSTEM_NAME}\";\n"
  "static constexpr const char* cc = \"${CMAKE_C_COMPILER_ID}\";\n"
  "static constexpr const char* cxx = \"${CMAKE_CXX_COMPILER_ID}\";\n"
  "} // namespace bzla::config\n"
  "#endif\n"
)

set(_cadical_rel_sources
  analyze.cpp arena.cpp assume.cpp averages.cpp backtrack.cpp backward.cpp
  bins.cpp block.cpp ccadical.cpp checker.cpp clause.cpp collect.cpp
  compact.cpp condition.cpp config.cpp constrain.cpp contract.cpp cover.cpp
  decide.cpp decompose.cpp deduplicate.cpp drattracer.cpp elim.cpp ema.cpp
  extend.cpp external.cpp external_propagate.cpp file.cpp flags.cpp flip.cpp
  format.cpp frattracer.cpp gates.cpp idruptracer.cpp instantiate.cpp
  internal.cpp ipasir.cpp lidruptracer.cpp limit.cpp logging.cpp lookahead.cpp
  lratbuilder.cpp lratchecker.cpp lrattracer.cpp lucky.cpp message.cpp
  minimize.cpp occs.cpp options.cpp parse.cpp phases.cpp probe.cpp profile.cpp
  proof.cpp propagate.cpp queue.cpp random.cpp reap.cpp reduce.cpp rephase.cpp
  report.cpp resources.cpp restart.cpp restore.cpp score.cpp shrink.cpp
  signal.cpp solution.cpp solver.cpp stats.cpp subsume.cpp terminal.cpp
  ternary.cpp transred.cpp util.cpp var.cpp veripbtracer.cpp version.cpp
  vivify.cpp walk.cpp watch.cpp
)
set(_cadical_sources "")
foreach(_f IN LISTS _cadical_rel_sources)
  list(APPEND _cadical_sources "${cadical_SOURCE_DIR}/src/${_f}")
endforeach()

set(_bitwuzla_rel_sources
  api/c/bitwuzla.cpp
  api/c/bitwuzla_structs.cpp
  api/c/parser.cpp
  api/checks.cpp
  api/cpp/bitwuzla.cpp
  api/cpp/parser.cpp
  backtrack/assertion_stack.cpp
  backtrack/backtrackable.cpp
  check/check_model.cpp
  check/check_term.cpp
  check/check_unsat_core.cpp
  env.cpp
  lib/bitblast/aig/aig_cnf.cpp
  lib/bitblast/aig/aig_manager.cpp
  lib/bitblast/aig/aig_node.cpp
  lib/bitblast/aig/aig_printer.cpp
  lib/bv/bitvector.cpp
  lib/bv/bounds/bitvector_bounds.cpp
  lib/bv/domain/bitvector_domain.cpp
  lib/bv/domain/wheel_factorizer.cpp
  lib/ls/bv/bitvector_node.cpp
  lib/ls/ls.cpp
  lib/ls/ls_bv.cpp
  lib/ls/node/node.cpp
  lib/rng/rng.cpp
  node/kind_info.cpp
  node/node.cpp
  node/node_data.cpp
  node/node_kind.cpp
  node/node_manager.cpp
  node/node_unique_table.cpp
  node/node_utils.cpp
  option/option.cpp
  parser/btor2/lexer.cpp
  parser/btor2/parser.cpp
  parser/btor2/token.cpp
  parser/smt2/lexer.cpp
  parser/smt2/parser.cpp
  parser/smt2/symbol_table.cpp
  parser/smt2/token.cpp
  preprocess/assertion_tracker.cpp
  preprocess/assertion_vector.cpp
  preprocess/pass/contradicting_ands.cpp
  preprocess/pass/elim_extract.cpp
  preprocess/pass/elim_lambda.cpp
  preprocess/pass/elim_udiv.cpp
  preprocess/pass/elim_uninterpreted.cpp
  preprocess/pass/embedded_constraints.cpp
  preprocess/pass/flatten_and.cpp
  preprocess/pass/normalize.cpp
  preprocess/pass/rewrite.cpp
  preprocess/pass/skeleton_preproc.cpp
  preprocess/pass/variable_substitution.cpp
  preprocess/preprocessing_pass.cpp
  preprocess/preprocessor.cpp
  printer/printer.cpp
  resource_terminator.cpp
  rewrite/evaluator.cpp
  rewrite/rewrite_utils.cpp
  rewrite/rewriter.cpp
  rewrite/rewrites_array.cpp
  rewrite/rewrites_bool.cpp
  rewrite/rewrites_bv.cpp
  rewrite/rewrites_bv_norm.cpp
  rewrite/rewrites_core.cpp
  rewrite/rewrites_fp.cpp
  sat/cadical.cpp
  sat/cryptominisat.cpp
  sat/kissat.cpp
  sat/sat_solver_factory.cpp
  solver/abstract/abstraction_lemmas.cpp
  solver/abstract/abstraction_module.cpp
  solver/array/array_solver.cpp
  solver/bv/aig_bitblaster.cpp
  solver/bv/bv_bitblast_solver.cpp
  solver/bv/bv_prop_solver.cpp
  solver/bv/bv_solver.cpp
  solver/fp/floating_point.cpp
  solver/fp/fp_solver.cpp
  solver/fp/rounding_mode.cpp
  solver/fp/symfpu_nm.cpp
  solver/fp/symfpu_wrapper.cpp
  solver/fp/word_blaster.cpp
  solver/fun/fun_solver.cpp
  solver/quant/quant_solver.cpp
  solver/result.cpp
  solver/solver.cpp
  solver/solver_engine.cpp
  solver/solver_state.cpp
  solving_context.cpp
  type/type.cpp
  type/type_data.cpp
  type/type_manager.cpp
  util/gmp_utils.cpp
  util/hash.cpp
  util/integer.cpp
  util/logger.cpp
  util/printer.cpp
  util/resources.cpp
  util/statistics.cpp
  util/util.cpp
)
set(_bitwuzla_sources
  "${CMAKE_SOURCE_DIR}/cmake/bitwuzla_compat/nsx_bigint_gmp.cpp"
)
foreach(_f IN LISTS _bitwuzla_rel_sources)
  list(APPEND _bitwuzla_sources "${bitwuzla_SOURCE_DIR}/src/${_f}")
endforeach()

# Keep third-party TUs out of compile_commands.json so clang-tidy, cppcheck,
# clang-include-cleaner, and include-what-you-use never analyze external code.
set(_nsx_saved_export_cc "${CMAKE_EXPORT_COMPILE_COMMANDS}")
set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)

add_library(cadical_static STATIC ${_cadical_sources})
add_library(bitwuzla_static STATIC ${_bitwuzla_sources})

set_target_properties(cadical_static bitwuzla_static PROPERTIES
  EXPORT_COMPILE_COMMANDS OFF
)
set(CMAKE_EXPORT_COMPILE_COMMANDS "${_nsx_saved_export_cc}")

target_include_directories(cadical_static
  PRIVATE
  "${_nsx_cadical_inc}"
  "${cadical_SOURCE_DIR}/src"
)
target_compile_definitions(cadical_static
  PRIVATE
  NDEBUG
  NUNLOCKED
  NCLOSEFROM
)

target_include_directories(bitwuzla_static
  PRIVATE
  "${CMAKE_SOURCE_DIR}/cmake/bitwuzla_compat"
  "${_nsx_bitwuzla_inc}"
  "${_nsx_symfpu_inc}"
  "${cadical_SOURCE_DIR}/src"
  "${bitwuzla_SOURCE_DIR}/include"
  "${bitwuzla_SOURCE_DIR}/src"
  "${bitwuzla_SOURCE_DIR}/src/lib"
)
target_include_directories(bitwuzla_static
  SYSTEM INTERFACE
  "${bitwuzla_SOURCE_DIR}/include"
)
target_compile_definitions(bitwuzla_static
  PRIVATE
  NDEBUG
)
target_link_libraries(bitwuzla_static
  PUBLIC
  cadical_static
)

if(MSVC)
  target_include_directories(cadical_static
    PRIVATE
    "${CMAKE_SOURCE_DIR}/cmake/bitwuzla_compat/win_unistd"
  )
  target_include_directories(bitwuzla_static
    PRIVATE
    "${CMAKE_SOURCE_DIR}/cmake/bitwuzla_compat/win_unistd"
  )
  target_compile_definitions(cadical_static
    PRIVATE
    __WIN32=1
    NOMINMAX=1
    "__PRETTY_FUNCTION__=__FUNCSIG__"
  )
  target_compile_definitions(bitwuzla_static
    PRIVATE
    __WIN32=1
    NOMINMAX=1
    "__PRETTY_FUNCTION__=__FUNCSIG__"
  )
  target_compile_options(cadical_static
    PRIVATE
    /EHsc /GR /w "/FI${CMAKE_SOURCE_DIR}/cmake/bitwuzla_compat/msvc_compat.h"
  )
  target_compile_options(bitwuzla_static
    PRIVATE
    /EHsc /GR /w "/FI${CMAKE_SOURCE_DIR}/cmake/bitwuzla_compat/msvc_compat.h"
  )
  target_link_libraries(cadical_static PUBLIC psapi)
  target_link_libraries(bitwuzla_static PUBLIC psapi)
elseif(EMSCRIPTEN)
  target_compile_options(cadical_static PRIVATE -w -fwasm-exceptions -frtti)
  target_compile_options(bitwuzla_static PRIVATE -w -fwasm-exceptions -frtti)
  target_compile_options(bitwuzla_static INTERFACE -fwasm-exceptions)
  target_link_options(bitwuzla_static INTERFACE -fwasm-exceptions)
else()
  target_compile_options(cadical_static PRIVATE -w -fexceptions -frtti)
  target_compile_options(bitwuzla_static PRIVATE -w -fexceptions -frtti)
endif()
