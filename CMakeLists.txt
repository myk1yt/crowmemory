cmake_minimum_required(VERSION 3.24)

project(crow_memory
    VERSION 1.5.1
    DESCRIPTION "Crow Memory - native synaptic memory for AI coding assistants"
    HOMEPAGE_URL "https://github.com/myk1yt/crowmemory"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_property(CROW_GENERATOR_IS_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(CROW_GENERATOR_IS_MULTI_CONFIG)
    message(WARNING
        "Multi-config generator '${CMAKE_GENERATOR}' detected. The acceptance command "
        "'cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --config Release "
        "&& ctest --test-dir build --output-on-failure' assumes a single-config generator: "
        "run it from VsDevCmd/vcvars64 with CMAKE_GENERATOR=Ninja. Under a multi-config "
        "generator the verbatim command selects no configuration and CTest may report zero tests.")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64|amd64|x64)$")
    set(CROW_AVX2_DEFAULT ON)
else()
    set(CROW_AVX2_DEFAULT OFF)
endif()

option(CROW_BUILD_TESTS "Register the black-box suite in native_tests/ with CTest" ON)
option(CROW_ENABLE_AVX2 "Compile AVX2 kernels (runtime dispatched)" ${CROW_AVX2_DEFAULT})
option(CROW_FORCE_SCALAR "Force the scalar math path even when AVX2 is compiled" OFF)
option(CROW_WITH_LLAMA "Compile the optional llama.cpp backend (requires CROW_LLAMA_ROOT)" OFF)
option(CROW_WITH_ONNX "Compile the optional ONNX Runtime backend (requires CROW_ONNX_ROOT)" OFF)
option(CROW_STATIC_RUNTIME "Link the MSVC runtime statically so crow.exe needs no redistributable" ON)
option(CROW_WARNINGS_AS_ERRORS "Treat compiler warnings in first-party code as errors" OFF)
option(CROW_VERIFY_MODEL_HASHES "Verify the vendored encoder model at configure time" ON)
set(CROW_LLAMA_ROOT "" CACHE PATH "llama.cpp install root containing include/llama.h and lib/llama")
set(CROW_ONNX_ROOT "" CACHE PATH "ONNX Runtime install root containing include/onnxruntime_cxx_api.h and lib/onnxruntime")

set(CROW_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(CROW_THIRD_PARTY_DIR "${CROW_SOURCE_ROOT}/third_party")
set(CROW_MODEL_DIR "${CROW_SOURCE_ROOT}/models/potion-base-8M")
set(CROW_NATIVE_TESTS_DIR "${CROW_SOURCE_ROOT}/native_tests")

if(CROW_STATIC_RUNTIME AND MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# --- vendored third-party integrity -------------------------------------------------
# Every file below is committed. Configure never downloads anything; it only proves
# that the tree it is about to compile is the exact pinned upstream artifact.

function(crow_verify_vendored_file path expected_sha256 upstream)
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "Vendored file missing: ${path}\n  Restore it from ${upstream}")
    endif()
    file(SHA256 "${path}" actual)
    if(NOT "${actual}" STREQUAL "${expected_sha256}")
        message(FATAL_ERROR
            "Vendored file hash mismatch: ${path}\n"
            "  expected ${expected_sha256}\n"
            "  actual   ${actual}\n"
            "Restore the exact upstream artifact from ${upstream}; vendored sources are never edited locally.")
    endif()
endfunction()

crow_verify_vendored_file("${CROW_THIRD_PARTY_DIR}/sqlite3.c"
    "0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52"
    "https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip")
crow_verify_vendored_file("${CROW_THIRD_PARTY_DIR}/sqlite3.h"
    "d6c84557261893439b341d2e6c35187ae3ea24fbfd843ad94616f72d89242b8c"
    "https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip")
crow_verify_vendored_file("${CROW_THIRD_PARTY_DIR}/sqlite3ext.h"
    "48963abfefb41ac329ef9d706acb5eadba952a99a748285c9ded6b5e0942721b"
    "https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip")
crow_verify_vendored_file("${CROW_THIRD_PARTY_DIR}/nlohmann/json.hpp"
    "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63"
    "https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp")

file(STRINGS "${CROW_THIRD_PARTY_DIR}/sqlite3.h" crow_sqlite_version_line
    REGEX "^#define SQLITE_VERSION +\"[0-9]+\\.[0-9]+\\.[0-9]+\"")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" crow_sqlite_version "${crow_sqlite_version_line}")
if(NOT "${crow_sqlite_version}" STREQUAL "3.54.1")
    message(FATAL_ERROR "third_party/sqlite3.h reports SQLite ${crow_sqlite_version}; expected 3.54.1")
endif()

set(crow_json_version_parts "")
foreach(part MAJOR MINOR PATCH)
    file(STRINGS "${CROW_THIRD_PARTY_DIR}/nlohmann/json.hpp" crow_json_version_line
        REGEX "^#define NLOHMANN_JSON_VERSION_${part} [0-9]+")
    if(NOT crow_json_version_line MATCHES "NLOHMANN_JSON_VERSION_${part} +([0-9]+)")
        message(FATAL_ERROR "third_party/nlohmann/json.hpp has no NLOHMANN_JSON_VERSION_${part} define")
    endif()
    list(APPEND crow_json_version_parts "${CMAKE_MATCH_1}")
endforeach()
list(JOIN crow_json_version_parts "." crow_json_version)
if(NOT "${crow_json_version}" STREQUAL "3.12.0")
    message(FATAL_ERROR "third_party/nlohmann/json.hpp reports version ${crow_json_version}; expected 3.12.0")
endif()

# --- version and repository identity ------------------------------------------------
# src/version.hpp is the only place the version string is defined. Failing here keeps
# the binary, CMake, and the documents from drifting apart silently.

file(READ "${CROW_SOURCE_ROOT}/src/version.hpp" crow_version_header)
if(NOT crow_version_header MATCHES "#define CROW_VERSION \"([0-9]+\\.[0-9]+\\.[0-9]+)\"")
    message(FATAL_ERROR "src/version.hpp must define CROW_VERSION as \"major.minor.patch\"")
endif()
if(NOT "${CMAKE_MATCH_1}" STREQUAL "${PROJECT_VERSION}")
    message(FATAL_ERROR
        "src/version.hpp defines CROW_VERSION \"${CMAKE_MATCH_1}\" but the CMake project version is "
        "\"${PROJECT_VERSION}\"; update both together.")
endif()
if(NOT crow_version_header MATCHES "#define CROW_REPO_OWNER \"myk1yt\"")
    message(FATAL_ERROR "src/version.hpp must define CROW_REPO_OWNER \"myk1yt\"")
endif()

# --- vendored encoder model ---------------------------------------------------------
# The model is optional at build time (the hash-projection encoder is the fallback) but
# a present-yet-corrupt file is a fatal error, never a silent downgrade.

if(CROW_VERIFY_MODEL_HASHES)
    set(crow_model_manifest
        "model.safetensors|30236760|f65d0f325faadc1e121c319e2faa41170d3fa07d8c89abd48ca5358d9a223de2"
        "vocab.txt|219690|1394523a67ddd404a825428018c0582a6998bcfa044ecbcbf1f4d71adb94c61c"
        "config.json|202|2a6ac0e9aaa356a68a5688070db78fc3a464fefe85d2f06a1905ce3718687553")
    foreach(entry IN LISTS crow_model_manifest)
        string(REPLACE "|" ";" fields "${entry}")
        list(GET fields 0 model_file)
        list(GET fields 1 model_size)
        list(GET fields 2 model_sha256)
        if(EXISTS "${CROW_MODEL_DIR}/${model_file}")
            file(SIZE "${CROW_MODEL_DIR}/${model_file}" actual_size)
            if(NOT actual_size EQUAL model_size)
                message(FATAL_ERROR
                    "Vendored model file ${CROW_MODEL_DIR}/${model_file} is ${actual_size} bytes; "
                    "expected ${model_size}. Re-download the pinned revision bf8b0566.")
            endif()
            file(SHA256 "${CROW_MODEL_DIR}/${model_file}" actual_sha256)
            if(NOT "${actual_sha256}" STREQUAL "${model_sha256}")
                message(FATAL_ERROR
                    "Vendored model file ${CROW_MODEL_DIR}/${model_file} has SHA-256 ${actual_sha256}; "
                    "expected ${model_sha256}. Re-download the pinned revision bf8b0566.")
            endif()
        else()
            message(WARNING
                "Vendored encoder model file missing: ${CROW_MODEL_DIR}/${model_file}. "
                "The build still succeeds and crow falls back to the deterministic hash-projection encoder.")
        endif()
    endforeach()
endif()

# --- blink multilingual encoder cache (T5 artifact governance) ----------------------
# The 256 MB F32 matrix is deliberately NOT a Git blob: it lives in an ignored,
# hash-pinned model cache (see models/README.md for the one-time fetch+verify
# recipe, and scripts/gen_blink_artifacts.py for the derived files). The same
# fail-closed policy as potion applies: present-yet-corrupt is a fatal configure
# error, missing is a warning because the ladder then degrades to potion or the
# hash projection.

set(CROW_BLINK_MODEL_DIR "${CROW_SOURCE_ROOT}/models/blink-multilingual-64M"
    CACHE PATH "blink-multilingual-64M artifact cache directory")

if(CROW_VERIFY_MODEL_HASHES)
    set(crow_blink_manifest
        "model.safetensors|256000088|e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0"
        "vocab.txt|1958753|327f3e0264c9922ce2bec56b250e5b5eaee5b66c4da878d984e203d39f570e40"
        "vocab.index|3857196|fd0d77204a61e230f2fc76c6e91ccafebb4ca979735f1b8a3d6e78d89d830596"
        "added_tokens.txt|258996|54edb1651568cbf8c0546545a9ad43012411cce5acbcb79d0788b2fb7aebaf5c"
        "added_tokens.index|502204|bd61f4852358598b79689346dbc755f50857333839436a29790ae06eb14c4a01"
        "config.json|87|c2b251ff9512d3ab9245089d3cef7e02b676b4116ff65cecf91a998a64a905ed"
        "blink_manifest.json|2550|19d90a6a5bbaee94aa1770bcdaf176f0306bf41ff082cba9c2c2be57663be937")
    foreach(entry IN LISTS crow_blink_manifest)
        string(REPLACE "|" ";" fields "${entry}")
        list(GET fields 0 blink_file)
        list(GET fields 1 blink_size)
        list(GET fields 2 blink_sha256)
        if(EXISTS "${CROW_BLINK_MODEL_DIR}/${blink_file}")
            file(SIZE "${CROW_BLINK_MODEL_DIR}/${blink_file}" actual_size)
            if(NOT actual_size EQUAL blink_size)
                message(FATAL_ERROR
                    "Blink artifact ${CROW_BLINK_MODEL_DIR}/${blink_file} is ${actual_size} bytes; "
                    "expected ${blink_size}. Re-fetch the pinned revision a7198ef8 (models/README.md).")
            endif()
            file(SHA256 "${CROW_BLINK_MODEL_DIR}/${blink_file}" actual_sha256)
            if(NOT "${actual_sha256}" STREQUAL "${blink_sha256}")
                message(FATAL_ERROR
                    "Blink artifact ${CROW_BLINK_MODEL_DIR}/${blink_file} has SHA-256 ${actual_sha256}; "
                    "expected ${blink_sha256}. Re-fetch the pinned revision a7198ef8 (models/README.md).")
            endif()
        else()
            message(WARNING
                "Blink artifact missing: ${CROW_BLINK_MODEL_DIR}/${blink_file}. "
                "The build still succeeds; the encoder ladder degrades to potion-base-8M or the "
                "deterministic hash projection.")
        endif()
    endforeach()
endif()

# --- compile options ----------------------------------------------------------------

function(crow_apply_compile_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4 /permissive- /utf-8 /fp:precise /Zc:__cplusplus /Zc:preprocessor /EHsc)
        if(CROW_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -ffp-contract=off -fno-fast-math)
        if(CROW_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

function(crow_apply_platform_definitions target)
    if(WIN32)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    endif()
endfunction()

# --- targets ------------------------------------------------------------------------

add_library(crow_sqlite STATIC "${CROW_THIRD_PARTY_DIR}/sqlite3.c")
target_include_directories(crow_sqlite PUBLIC "${CROW_THIRD_PARTY_DIR}")
target_compile_definitions(crow_sqlite PRIVATE
    SQLITE_ENABLE_FTS5
    SQLITE_THREADSAFE=1
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_OMIT_DEPRECATED)
if(MSVC)
    target_compile_options(crow_sqlite PRIVATE /W0 /utf-8)
else()
    target_compile_options(crow_sqlite PRIVATE -w)
endif()

# First-party translation units, grouped by layer: entry point, platform, text,
# database, brain, then the CLI, MCP and installer surfaces. This list is the
# whole product; every unit main.cpp dispatches to must appear here or the link
# fails with LNK2019.
set(CROW_APP_SOURCES
    src/main.cpp
    src/platform/crow_platform.cpp
    src/platform/crow_locale.cpp
    src/text/crow_text.cpp
    src/text/crow_sanitize.cpp
    src/db/crow_db.cpp
    src/db/crow_security.cpp
    src/db/crow_recall.cpp
    src/db/crow_ingest.cpp
    src/db/crow_admin.cpp
    src/db/crow_migrate.cpp
    src/brain/crow_simd.cpp
    src/brain/crow_encoder.cpp
    src/brain/crow_brain.cpp
    src/brain/crow_titans.cpp
    src/brain/crow_synapse.cpp
    src/brain/crow_sleep.cpp
    src/cli/hooks.cpp
    src/mcp/mcp_stdio.cpp
    src/install/installer.cpp)

add_executable(crow ${CROW_APP_SOURCES})
add_executable(crow::crow ALIAS crow)
crow_apply_compile_options(crow)
crow_apply_platform_definitions(crow)
target_include_directories(crow PRIVATE "${CROW_SOURCE_ROOT}/src" "${CROW_THIRD_PARTY_DIR}")
target_link_libraries(crow PRIVATE crow_sqlite)
# Whole-archive keeps the pinned SQLite in the artifact even when the linker
# sees no reference yet, so the shipped binary can be inspected for the exact
# engine version and FTS5 support instead of hiding behind dead-strip behavior.
target_link_libraries(crow PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,crow_sqlite>")
target_compile_definitions(crow PRIVATE
    CROW_ENABLE_AVX2=$<BOOL:${CROW_ENABLE_AVX2}>
    CROW_FORCE_SCALAR=$<BOOL:${CROW_FORCE_SCALAR}>)

# --- U2 generated CLDR locale universe (U1 fallback tier 4) --------------------------
# The generated include is pinned by U2 (scripts/gen_language_coverage.py,
# manifest-pinned). When present, the generated-cldr fallback tier compiles
# in; when absent the tier stays dark and Windows/POSIX hosts never reach it.
set(CROW_CLDR_LOCALES_INC "${CROW_SOURCE_ROOT}/src/platform/generated/crow_cldr_locales.inc")
if(EXISTS "${CROW_CLDR_LOCALES_INC}")
    set(CROW_HAVE_CLDR_UNIVERSE ON)
else()
    set(CROW_HAVE_CLDR_UNIVERSE OFF)
endif()
target_compile_definitions(crow PRIVATE CROW_HAVE_CLDR_UNIVERSE=$<BOOL:${CROW_HAVE_CLDR_UNIVERSE}>)

# --- optional neural backends -------------------------------------------------------
# Both default OFF, both are compile-time only, and both fail configure with a clear
# message when enabled without the SDK they need. No runtime loading, no downloads.

if(CROW_WITH_LLAMA)
    if(CROW_LLAMA_ROOT STREQUAL "")
        message(FATAL_ERROR
            "CROW_WITH_LLAMA=ON requires -DCROW_LLAMA_ROOT=<path>. Expected "
            "<root>/include/llama.h and a llama library under <root>/lib.")
    endif()
    if(NOT EXISTS "${CROW_LLAMA_ROOT}/include/llama.h")
        message(FATAL_ERROR
            "CROW_WITH_LLAMA=ON but ${CROW_LLAMA_ROOT}/include/llama.h does not exist. Point "
            "CROW_LLAMA_ROOT at a llama.cpp build or install tree.")
    endif()
    find_library(CROW_LLAMA_LIBRARY NAMES llama
        PATHS "${CROW_LLAMA_ROOT}/lib" "${CROW_LLAMA_ROOT}/lib64" "${CROW_LLAMA_ROOT}/build"
        NO_DEFAULT_PATH)
    if(NOT CROW_LLAMA_LIBRARY)
        message(FATAL_ERROR
            "CROW_WITH_LLAMA=ON but no llama library was found under ${CROW_LLAMA_ROOT}. Build "
            "llama.cpp first, or configure with CROW_WITH_LLAMA=OFF.")
    endif()
    target_include_directories(crow PRIVATE "${CROW_LLAMA_ROOT}/include")
    target_link_libraries(crow PRIVATE "${CROW_LLAMA_LIBRARY}")
    foreach(dep ggml ggml-base ggml-cpu)
        find_library(CROW_LLAMA_${dep}_LIBRARY NAMES ${dep}
            PATHS "${CROW_LLAMA_ROOT}/lib" "${CROW_LLAMA_ROOT}/lib64" "${CROW_LLAMA_ROOT}/build"
            NO_DEFAULT_PATH)
        if(CROW_LLAMA_${dep}_LIBRARY)
            target_link_libraries(crow PRIVATE "${CROW_LLAMA_${dep}_LIBRARY}")
        endif()
    endforeach()
    target_compile_definitions(crow PRIVATE CROW_WITH_LLAMA=1)
endif()

if(CROW_WITH_ONNX)
    if(CROW_ONNX_ROOT STREQUAL "")
        message(FATAL_ERROR
            "CROW_WITH_ONNX=ON requires -DCROW_ONNX_ROOT=<path>. Expected "
            "<root>/include/onnxruntime_cxx_api.h and an onnxruntime library under <root>/lib.")
    endif()
    if(NOT EXISTS "${CROW_ONNX_ROOT}/include/onnxruntime_cxx_api.h")
        message(FATAL_ERROR
            "CROW_WITH_ONNX=ON but ${CROW_ONNX_ROOT}/include/onnxruntime_cxx_api.h does not exist. "
            "Point CROW_ONNX_ROOT at an ONNX Runtime install tree.")
    endif()
    find_library(CROW_ONNX_LIBRARY NAMES onnxruntime
        PATHS "${CROW_ONNX_ROOT}/lib" "${CROW_ONNX_ROOT}/lib64"
        NO_DEFAULT_PATH)
    if(NOT CROW_ONNX_LIBRARY)
        message(FATAL_ERROR
            "CROW_WITH_ONNX=ON but no onnxruntime library was found under ${CROW_ONNX_ROOT}. "
            "Configure with CROW_WITH_ONNX=OFF, or supply a complete SDK tree.")
    endif()
    target_include_directories(crow PRIVATE "${CROW_ONNX_ROOT}/include")
    target_link_libraries(crow PRIVATE "${CROW_ONNX_LIBRARY}")
    target_compile_definitions(crow PRIVATE CROW_WITH_ONNX=1)
endif()

if(MSVC AND CROW_STATIC_RUNTIME AND (CROW_WITH_LLAMA OR CROW_WITH_ONNX))
    message(WARNING
        "An optional SDK backend is enabled while CROW_STATIC_RUNTIME=ON. Prebuilt SDKs normally "
        "use the dynamic runtime; if linking fails with LNK2038, reconfigure with "
        "-DCROW_STATIC_RUNTIME=OFF.")
endif()

# --- tests --------------------------------------------------------------------------
# Tests are black-box: they run the real crow executable with isolated temporary
# CROW_HOME/CROW_DEPLOY_HOME roots. The suite lives entirely in native_tests/ and is
# registered here without editing it, either through its own CMakeLists.txt or through
# a single auto-linked executable.

set(CROW_BIN "$<TARGET_FILE:crow>")

if(CROW_BUILD_TESTS)
    enable_testing()
    if(EXISTS "${CROW_NATIVE_TESTS_DIR}/CMakeLists.txt")
        message(STATUS "Crow tests: ${CROW_NATIVE_TESTS_DIR}/CMakeLists.txt")
        add_subdirectory(native_tests)
    else()
        file(GLOB_RECURSE CROW_NATIVE_TEST_SOURCES CONFIGURE_DEPENDS
            "${CROW_NATIVE_TESTS_DIR}/*.cpp"
            "${CROW_NATIVE_TESTS_DIR}/*.cc"
            "${CROW_NATIVE_TESTS_DIR}/*.cxx")
        if(CROW_NATIVE_TEST_SOURCES)
            set(CROW_NATIVE_TEST_HAS_MAIN FALSE)
            foreach(crow_test_source IN LISTS CROW_NATIVE_TEST_SOURCES)
                file(STRINGS "${crow_test_source}" crow_test_main_lines
                    REGEX "^[ \t]*(int|auto)[ \t]+main[ \t]*\\(")
                if(crow_test_main_lines)
                    set(CROW_NATIVE_TEST_HAS_MAIN TRUE)
                    break()
                endif()
            endforeach()
        endif()
        if(CROW_NATIVE_TEST_SOURCES AND CROW_NATIVE_TEST_HAS_MAIN)
            message(STATUS "Crow tests: ${CROW_NATIVE_TESTS_DIR} (single black-box executable)")
            add_executable(crow_native_tests ${CROW_NATIVE_TEST_SOURCES})
            crow_apply_compile_options(crow_native_tests)
            crow_apply_platform_definitions(crow_native_tests)
            target_include_directories(crow_native_tests PRIVATE
                "${CROW_NATIVE_TESTS_DIR}" "${CROW_SOURCE_ROOT}/src" "${CROW_THIRD_PARTY_DIR}")
            add_test(NAME crow_native_tests COMMAND crow_native_tests)
            set_tests_properties(crow_native_tests PROPERTIES
                WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
                ENVIRONMENT
                    "CROW_BIN=${CROW_BIN};CROW_SOURCE_DIR=${CROW_SOURCE_ROOT};CROW_MODEL_DIR=${CROW_MODEL_DIR}")
        else()
            message(WARNING
                "Crow tests: ${CROW_NATIVE_TESTS_DIR} has no buildable entry point yet, so no CTest "
                "cases are registered. 'ctest --test-dir build' then reports 'No tests were found' and "
                "still exits 0 on CMake 4.x; treat a zero case count as a failure until the suite lands.")
        endif()
    endif()
endif()

message(STATUS
    "Crow Memory ${PROJECT_VERSION} | generator=${CMAKE_GENERATOR} | build_type=${CMAKE_BUILD_TYPE} "
    "| tests=${CROW_BUILD_TESTS} | avx2=${CROW_ENABLE_AVX2} | llama=${CROW_WITH_LLAMA} | onnx=${CROW_WITH_ONNX}")
