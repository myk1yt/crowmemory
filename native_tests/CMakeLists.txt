# native_tests/CMakeLists.txt - spec-blind black-box CTest suite for Crow Brain v2.
#
# This directory owns ONLY native_tests/**. It never downloads anything or
# invokes Python. The standalone Titans target compiles its core dependencies.
#
# Contract with the root CMakeLists.txt (owned by the bootstrap unit):
#
#     enable_testing()
#     add_subdirectory(native_tests)      # after the crow executable is defined
#
# The root file must define the crow executable target before this directory is
# added; CROW_TEST_UNDER_TEST can also be passed explicitly with
# -DCROW_TEST_UNDER_TEST=<path-to-built-crow> when the target has another name.
cmake_minimum_required(VERSION 3.20)

set(CT_SOURCES
    src/main.cpp
    src/support.cpp
    src/json_lite.cpp
    src/process.cpp
    src/test_framework.cpp
    src/harness.cpp
    src/selftest.cpp
    src/tier1_functional.cpp
    src/tier2_boundaries.cpp
    src/tier3_cross.cpp
    src/tier4_stress.cpp
    src/r4_coverage.cpp
    src/multilingual_corpus.cpp
    src/multilingual_lexical.cpp
    src/multilingual_migration.cpp
    src/multilingual_semantic.cpp
    src/multilingual_perf.cpp
    src/multilingual_encoder.cpp
    src/t5_governance.cpp
    src/language_coverage.cpp
    src/spaceless_clusters.cpp
)

# -- locate the subject under test -----------------------------------------
set(_ct_crow_target "")
foreach(_cand crow crow_exe crow_cli crowmemory)
  if(TARGET ${_cand})
    set(_ct_crow_target ${_cand})
    break()
  endif()
endforeach()

if(_ct_crow_target)
  set(CROW_TEST_UNDER_TEST $<TARGET_FILE:${_ct_crow_target}>)
elseif(CROW_TEST_UNDER_TEST)
  if(NOT EXISTS "${CROW_TEST_UNDER_TEST}")
    message(FATAL_ERROR
      "native_tests: CROW_TEST_UNDER_TEST=\"${CROW_TEST_UNDER_TEST}\" does not exist")
  endif()
  set(_ct_crow_target "")
else()
  message(FATAL_ERROR
    "native_tests: no crow executable target found.\n"
    "Add this directory AFTER the executable target, e.g.\n"
    "    add_executable(crow ...)\n"
    "    enable_testing()\n"
    "    add_subdirectory(native_tests)\n"
    "or configure with -DCROW_TEST_UNDER_TEST=<path to crow[.exe]>.")
endif()

# -- the test runner -------------------------------------------------------
add_executable(crow_native_tests ${CT_SOURCES})
target_include_directories(crow_native_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(crow_native_tests PRIVATE cxx_std_20)
target_compile_definitions(crow_native_tests PRIVATE
    CT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

if(MSVC)
  # /utf-8 makes the Korean fixtures and messages behave identically to every
  # other platform; warnings are not fatal so a new toolchain cannot turn a
  # warning into a false failure.
  target_compile_options(crow_native_tests PRIVATE /utf-8 /W4 /permissive- /EHsc)
else()
  target_compile_options(crow_native_tests PRIVATE
      -Wall -Wextra -Wno-unused-parameter -finput-charset=UTF-8 -fexec-charset=UTF-8)
endif()

if(UNIX)
  find_package(Threads REQUIRED)
  target_link_libraries(crow_native_tests PRIVATE Threads::Threads)
endif()

if(_ct_crow_target)
  add_dependencies(crow_native_tests ${_ct_crow_target})
endif()

# -- CTest registration ----------------------------------------------------
# Product and research contracts share the runner but never the default product
# selection. Labels are additive to the entries, not skip markers: unfiltered
# CTest still executes both surfaces and reports research failures.
function(ct_add_tier name tier timeout surface)
  add_test(NAME ${name}
           COMMAND crow_native_tests
                   --binary "${CROW_TEST_UNDER_TEST}"
                   --surface "${surface}"
                   --tier "${tier}")
  set_tests_properties(${name} PROPERTIES
      TIMEOUT ${timeout}
      LABELS "${surface};native_${tier};surface_${surface}")
endfunction()

ct_add_tier(native_selftest_harness   selftest 300 product)
ct_add_tier(native_tier1_functional   tier1    900 product)
ct_add_tier(native_tier2_boundaries   tier2    900 product)
ct_add_tier(native_tier3_cross_scenarios tier3 1200 product)
ct_add_tier(native_tier4_stress_performance tier4 1800 product)
ct_add_tier(research_tier2_boundaries tier2 900 research)
ct_add_tier(research_tier3_cross_scenarios tier3 1200 research)

# Wall-clock measurements and shared temp dirs must not race: run these alone.
set_tests_properties(native_selftest_harness native_tier4_stress_performance
    research_tier2_boundaries research_tier3_cross_scenarios
    PROPERTIES RUN_SERIAL TRUE)

# R4-C4: forced-scalar execution/parity evidence. The plan requires
# "forced-scalar tests, <=1e-5 relative tolerance and identical top-k
# ordering". The dispatcher picks one backend per process, so the same TU is
# built twice: crow_parity_simd with the project's dispatch (widest available
# kernel) and crow_parity_scalar pinned to CROW_FORCE_SCALAR=1. The CTest
# entry runs the first with `--compare` against the second: both execute an
# identical seeded scenario and every value must agree within 1e-5 relative
# while every top-k index sequence stays byte-identical. Only test targets
# are added here; the default crow build and the existing suites are
# untouched.
set(_ct_parity_sources
    src/simd_parity.cpp
    src/process.cpp
    src/support.cpp
    ${CROW_SOURCE_ROOT}/src/brain/crow_simd.cpp)
foreach(_ct_parity_target crow_parity_simd crow_parity_scalar)
  add_executable(${_ct_parity_target} ${_ct_parity_sources})
  crow_apply_compile_options(${_ct_parity_target})
  crow_apply_platform_definitions(${_ct_parity_target})
  target_include_directories(${_ct_parity_target} PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CROW_SOURCE_ROOT}/src")
  target_compile_features(${_ct_parity_target} PRIVATE cxx_std_20)
endforeach()
target_compile_definitions(crow_parity_simd PRIVATE
    CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
    CROW_FORCE_SCALAR=0)
target_compile_definitions(crow_parity_scalar PRIVATE
    CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
    CROW_FORCE_SCALAR=1)
if(UNIX)
  target_link_libraries(crow_parity_simd PRIVATE Threads::Threads)
  target_link_libraries(crow_parity_scalar PRIVATE Threads::Threads)
endif()
add_test(NAME native_simd_parity
         COMMAND crow_parity_simd --compare $<TARGET_FILE:crow_parity_scalar>)
set_tests_properties(native_simd_parity PROPERTIES
    TIMEOUT 120 LABELS "product;native_parity;surface_product")

if(TARGET crow_sqlite)
  target_sources(crow_native_tests PRIVATE src/titans_cli.cpp src/sleep_wiring.cpp)
  target_link_libraries(crow_native_tests PRIVATE crow_sqlite)
  ct_add_tier(native_titans_cli titans_cli 60 product)
  target_sources(crow_native_tests PRIVATE src/posttool_brain.cpp)
  ct_add_tier(native_posttool_brain posttool_brain 300 product)
  ct_add_tier(native_sleep_wiring sleep_wiring 180 product)

  # TU-E (owner T3): negative-lesson lifecycle in the multilingual bank. Reads
  # the stored status / vector columns of the test's own crow.db, so it lives in
  # the sqlite-linked runner. docs/261127_0001_session_multilingual-recall/
  # IMPLEMENTATION_PLAN.md (T3), coder-report-t0 (TU-E).
  target_sources(crow_native_tests PRIVATE src/multilingual_lifecycle.cpp)
  ct_add_tier(native_lifecycle lifecycle 900 product)

  # R4-C9: cross-surface ingest parity pin (fix-list-4.md). CLI/MCP
  # explicit ingest must stay byte-equivalent in scrubbed vectors,
  # register_state and persisted neural columns, while the post-tool
  # eligibility/noise extras stay hook-only.
  # docs/261125_0001_session_crow-brain-v2-native/
  # coder-report-fix-r4-ingest-parity.md
  target_sources(crow_native_tests PRIVATE src/ingest_parity.cpp)
  ct_add_tier(native_ingest_parity ingest_parity 300 product)

  # Titans white-box tests run separately from the CLI suite.
  add_executable(crow_titans_tests
      src/titans_core.cpp src/support.cpp src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_titans.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_brain.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_encoder.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_simd.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_synapse.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_platform.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_text.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_db.cpp)
  crow_apply_compile_options(crow_titans_tests)
  crow_apply_platform_definitions(crow_titans_tests)
  target_include_directories(crow_titans_tests PRIVATE "${CROW_SOURCE_ROOT}/src")
  target_compile_features(crow_titans_tests PRIVATE cxx_std_20)
  target_compile_definitions(crow_titans_tests PRIVATE
      CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
      CROW_FORCE_SCALAR=$<BOOL:${CROW_FORCE_SCALAR}>)
  target_link_libraries(crow_titans_tests PRIVATE crow_sqlite)
  add_test(NAME native_titans_core COMMAND crow_titans_tests)
  set_tests_properties(native_titans_core PROPERTIES
      TIMEOUT 60 LABELS "product;native_titans_core;surface_product")

  # Co-recall recall-statistics wiring (track_hits -> wire_cofire_synapses).
  # White-box tests: docs/261125_0001_session_crow-brain-v2-native/
  # coder-report-cofire-recall-wiring.md
  add_executable(crow_cofire_recall_tests
      src/cofire_recall.cpp
      src/support.cpp
      src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_synapse.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_brain.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_encoder.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_simd.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_db.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_recall.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_ingest.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_platform.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_text.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_sanitize.cpp)
  crow_apply_compile_options(crow_cofire_recall_tests)
  crow_apply_platform_definitions(crow_cofire_recall_tests)
  target_include_directories(crow_cofire_recall_tests PRIVATE
      "${CROW_SOURCE_ROOT}/src")
  target_compile_features(crow_cofire_recall_tests PRIVATE cxx_std_20)
  target_compile_definitions(crow_cofire_recall_tests PRIVATE
      CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
      CROW_FORCE_SCALAR=$<BOOL:${CROW_FORCE_SCALAR}>)
  target_link_libraries(crow_cofire_recall_tests PRIVATE crow_sqlite)
  add_test(NAME native_cofire_recall COMMAND crow_cofire_recall_tests)
  set_tests_properties(native_cofire_recall PROPERTIES
      TIMEOUT 120 LABELS "product;native_cofire_recall;surface_product")

  # R4-C3: generation-keyed read caches (FTS bm25 + SYNAPSE adjacency).
  # White-box tests: docs/261125_0001_session_crow-brain-v2-native/
  # coder-report-fix-r4-recall-cache.md
  add_executable(crow_read_cache_tests
      src/read_cache.cpp
      src/support.cpp
      src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_synapse.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_brain.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_encoder.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_simd.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_db.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_recall.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_ingest.cpp
      # The R4-F1 warm-cache -> backup recover -> recall regression exercises
      # Database::admin("backup", recover) in-process, so this standalone
      # runner links the admin/security units in addition to the recall stack.
      # U3: the admin unit now also carries the native coverage action, whose
      # locale registry lives in src/platform/crow_locale.cpp, so that TU is
      # linked here with the same generated-CLDR gate as the crow target.
      ${CROW_SOURCE_ROOT}/src/db/crow_admin.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_security.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_sleep.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_titans.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_locale.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_platform.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_text.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_sanitize.cpp)
  crow_apply_compile_options(crow_read_cache_tests)
  crow_apply_platform_definitions(crow_read_cache_tests)
  target_include_directories(crow_read_cache_tests PRIVATE
      "${CROW_SOURCE_ROOT}/src")
  target_compile_features(crow_read_cache_tests PRIVATE cxx_std_20)
  target_compile_definitions(crow_read_cache_tests PRIVATE
      CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
      CROW_FORCE_SCALAR=$<BOOL:${CROW_FORCE_SCALAR}>
      CROW_HAVE_CLDR_UNIVERSE=$<BOOL:${CROW_HAVE_CLDR_UNIVERSE}>)
  target_link_libraries(crow_read_cache_tests PRIVATE crow_sqlite)
  add_test(NAME native_read_cache COMMAND crow_read_cache_tests)
  set_tests_properties(native_read_cache PROPERTIES
      TIMEOUT 120 LABELS "product;native_read_cache;surface_product")

  # T4 blink encoder parity: the native WordPiece stream and the 256-float
  # readout are compared against the pinned reference goldens, which is only
  # observable in-process (the CLI stores vectors and nothing else).
  # docs/261127_0001_session_multilingual-recall/IMPLEMENTATION_PLAN.md (T4)
  add_executable(crow_blink_tests
      src/blink_parity.cpp
      src/json_lite.cpp
      src/support.cpp
      src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_encoder.cpp
      ${CROW_SOURCE_ROOT}/src/brain/crow_simd.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_platform.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_text.cpp)
  crow_apply_compile_options(crow_blink_tests)
  crow_apply_platform_definitions(crow_blink_tests)
  target_include_directories(crow_blink_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CROW_SOURCE_ROOT}/src"
      "${CROW_SOURCE_ROOT}/third_party")
  target_compile_features(crow_blink_tests PRIVATE cxx_std_20)
  target_compile_definitions(crow_blink_tests PRIVATE
      CT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
      CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
      CROW_FORCE_SCALAR=$<BOOL:${CROW_FORCE_SCALAR}>)
  if(UNIX)
    target_link_libraries(crow_blink_tests PRIVATE Threads::Threads)
  endif()
  add_test(NAME native_blink_parity COMMAND crow_blink_tests)
  set_tests_properties(native_blink_parity PROPERTIES
      TIMEOUT 300 LABELS "product;native_blink_parity;surface_product")

  # Schema-open white-box tests for the one-shot snapshot inventory: exact
  # upgrade report on fresh/v2.0/reopen shapes. See
  # docs/261125_0001_session_crow-brain-v2-native/
  # coder-report-installed-cold-optimization.md
  add_executable(crow_db_open_tests
      src/db_open_tests.cpp
      src/support.cpp
      src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/db/crow_db.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_platform.cpp)
  crow_apply_compile_options(crow_db_open_tests)
  crow_apply_platform_definitions(crow_db_open_tests)
  target_include_directories(crow_db_open_tests PRIVATE
      "${CROW_SOURCE_ROOT}/src")
  target_compile_features(crow_db_open_tests PRIVATE cxx_std_20)
  target_compile_definitions(crow_db_open_tests PRIVATE
      CT_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
  target_link_libraries(crow_db_open_tests PRIVATE crow_sqlite)
  if(UNIX)
    # The R3-C8 concurrent-first-open stress test uses std::thread.
    target_link_libraries(crow_db_open_tests PRIVATE Threads::Threads)
  endif()
  add_test(NAME native_db_open COMMAND crow_db_open_tests)
  set_tests_properties(native_db_open PROPERTIES
      TIMEOUT 120 LABELS "product;native_db_open;surface_product")

  # U1: runtime locale registry white-box tests (plan v3, unit U1). The
  # focused unit covers the BCP-47 subset validator, the LOCALE_SSCRIPTS
  # parser and the CROW_TEST_LOCALES adapter in-process; the spec-blind U0
  # language_coverage.cpp suite remains the black-box contract.
  add_executable(crow_platform_locales_tests
      src/platform_locales.cpp
      src/support.cpp
      src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_locale.cpp
      ${CROW_SOURCE_ROOT}/src/platform/crow_platform.cpp)
  crow_apply_compile_options(crow_platform_locales_tests)
  crow_apply_platform_definitions(crow_platform_locales_tests)
  target_include_directories(crow_platform_locales_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CROW_SOURCE_ROOT}/src")
  target_compile_features(crow_platform_locales_tests PRIVATE cxx_std_20)
  # Same generated-CLDR tier wiring as the crow target (variable set in the
  # root CMakeLists before add_subdirectory).
  target_compile_definitions(crow_platform_locales_tests PRIVATE
      CROW_LOCALE_TEST_TIERS=1
      CROW_HAVE_CLDR_UNIVERSE=$<BOOL:${CROW_HAVE_CLDR_UNIVERSE}>)
  add_test(NAME native_platform_locales COMMAND crow_platform_locales_tests)
  set_tests_properties(native_platform_locales PROPERTIES
      TIMEOUT 60 LABELS "product;native_platform_locales;surface_product")

  # R7-06: U4a maximal-subpart UTF-8 decode twins. White-box unit over
  # src/text/crow_text.cpp: the malformed-family decode table (x F0 90 A,
  # E0 A0 41, ED A0 80, overlong C0 AF, F4 90 80 80, truncated tails, lead
  # bytes) is pinned to the CPython 3.11.9 replace-decode vectors recorded
  # in coder-report-u4a-qwen38flash.md section 5.5, so the native and the
  # committed native<->Python differential share one twin table.
  add_executable(crow_text_malformed_tests
      src/text_malformed.cpp
      src/support.cpp
      src/test_framework.cpp
      ${CROW_SOURCE_ROOT}/src/text/crow_text.cpp)
  crow_apply_compile_options(crow_text_malformed_tests)
  crow_apply_platform_definitions(crow_text_malformed_tests)
  target_include_directories(crow_text_malformed_tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CROW_SOURCE_ROOT}/src")
  target_compile_features(crow_text_malformed_tests PRIVATE cxx_std_20)
  add_test(NAME native_text_malformed COMMAND crow_text_malformed_tests)
  set_tests_properties(native_text_malformed PROPERTIES
      TIMEOUT 60 LABELS "product;native_text_malformed;surface_product")
endif()

message(STATUS "native_tests: crow under test = ${CROW_TEST_UNDER_TEST}")
