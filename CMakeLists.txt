cmake_minimum_required(VERSION 3.16)
project(zag LANGUAGES C)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(ZAG_VERSION "0.0.6")
set(ZAG_PROJECT "Zag")

# Link-time optimization pays off for the compiler's many small helpers
# (arena, string-map, lexer and AST accessors). It is limited to optimized
# configurations and can be disabled with -DZAG_LTO=OFF.
option(ZAG_LTO "Enable link-time optimization in optimized builds" ON)
if(ZAG_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ZAG_LTO_SUPPORTED OUTPUT ZAG_LTO_ERROR)
    if(ZAG_LTO_SUPPORTED)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO TRUE)
    else()
        message(STATUS "LTO unavailable: ${ZAG_LTO_ERROR}")
    endif()
endif()

# ---------------------------------------------------------------------------
# LLVM discovery
#
# Preference order:
#   1. llvm-config is available (PATH or a known install root) -> use that
#      LLVM development install.
#   2. No llvm-config, but headers and a libLLVM/LLVM-C library are found ->
#      use them; fall back to the vendored llvm-c-19 headers if the headers
#      are missing.
#   3. Nothing found -> fatal error with installation instructions.
#
# Set LLVM_ROOT (or LLVM_DIR) to point at a non-standard LLVM install.
# ---------------------------------------------------------------------------
set(ZAG_LLVM_HINTS "")
if(DEFINED ENV{LLVM_ROOT})
    list(APPEND ZAG_LLVM_HINTS "$ENV{LLVM_ROOT}")
endif()
if(DEFINED ENV{LLVM_DIR})
    list(APPEND ZAG_LLVM_HINTS "$ENV{LLVM_DIR}")
endif()
if(WIN32)
    if(DEFINED ENV{ProgramFiles})
        list(APPEND ZAG_LLVM_HINTS "$ENV{ProgramFiles}/LLVM")
    endif()
    list(APPEND ZAG_LLVM_HINTS
        "C:/Program Files/LLVM"
        "C:/Program Files (x86)/LLVM")
endif()

# An explicit LLVM_ROOT is authoritative: Windows installs often lack
# llvm-config and CMake's find_library can miss paths containing spaces.
if(DEFINED ENV{LLVM_ROOT})
    file(TO_CMAKE_PATH "$ENV{LLVM_ROOT}" ZAG_LLVM_ROOT)
    if(EXISTS "${ZAG_LLVM_ROOT}/include/llvm-c/Core.h")
        set(LLVM_INCLUDE_DIR "${ZAG_LLVM_ROOT}/include")
    endif()
    if(EXISTS "${ZAG_LLVM_ROOT}/lib/LLVM-C.lib")
        set(LLVM_LIBRARY "${ZAG_LLVM_ROOT}/lib/LLVM-C.lib")
    endif()
endif()
message(STATUS "LLVM search hints: ${ZAG_LLVM_HINTS}")

set(ZAG_LLVM_NAMES LLVM-C LLVM
    LLVM-22 LLVM-21 LLVM-20 LLVM-19 LLVM-18 LLVM-17 LLVM-16 LLVM-15)

find_program(LLVM_CONFIG_EXE
    NAMES llvm-config
          llvm-config-22 llvm-config-21 llvm-config-20 llvm-config-19
          llvm-config-18 llvm-config-17 llvm-config-16 llvm-config-15
    HINTS ${ZAG_LLVM_HINTS}
    PATH_SUFFIXES bin
    DOC "Path to llvm-config")


if(LLVM_CONFIG_EXE)
    message(STATUS "Found llvm-config: ${LLVM_CONFIG_EXE}")
    execute_process(COMMAND ${LLVM_CONFIG_EXE} --includedir
        OUTPUT_VARIABLE LLVM_CONFIG_INC
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    execute_process(COMMAND ${LLVM_CONFIG_EXE} --version
        OUTPUT_VARIABLE LLVM_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(LLVM_INCLUDE_DIR "${LLVM_CONFIG_INC}")
    execute_process(COMMAND ${LLVM_CONFIG_EXE} --libdir
        OUTPUT_VARIABLE LLVM_LIBDIR
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    find_library(LLVM_LIBRARY NAMES ${ZAG_LLVM_NAMES}
        PATHS ${LLVM_LIBDIR} NO_DEFAULT_PATH)
    if(NOT LLVM_LIBRARY)
        find_library(LLVM_LIBRARY NAMES ${ZAG_LLVM_NAMES}
            HINTS ${LLVM_LIBDIR})
    endif()
    if(NOT LLVM_LIBRARY)
        # fall back to the static component list
        execute_process(COMMAND ${LLVM_CONFIG_EXE} --libs core native
            OUTPUT_VARIABLE LLVM_CONFIG_LIBS
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REPLACE "\n" " " LLVM_STATIC_LIBS "${LLVM_CONFIG_LIBS}")
        string(REPLACE "-l" "" LLVM_LIB_NAMES "${LLVM_STATIC_LIBS}")
        string(REPLACE " " ";" LLVM_LIB_NAMES "${LLVM_LIB_NAMES}")
    endif()
    message(STATUS "LLVM version: ${LLVM_VERSION}")
else()
    message(STATUS "llvm-config not found; searching for LLVM headers and libraries")
    find_path(LLVM_INCLUDE_DIR llvm-c/Core.h
        HINTS ${ZAG_LLVM_HINTS}
        PATH_SUFFIXES include)
    find_library(LLVM_LIBRARY
        NAMES ${ZAG_LLVM_NAMES}
        HINTS ${ZAG_LLVM_HINTS}
        PATH_SUFFIXES lib lib64
        PATHS /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib /usr/local/lib
        DOC "LLVM C API library")
    if(LLVM_LIBRARY AND NOT LLVM_INCLUDE_DIR)
        # The C API is ABI-stable; the vendored headers work with any
        # modern LLVM shared library (Windows installers ship the .lib
        # even when the llvm-c headers are absent).
        set(LLVM_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llvm-c-19/include")
        message(STATUS "Using vendored llvm-c headers with ${LLVM_LIBRARY}")
    endif()
    message(STATUS "LLVM library: ${LLVM_LIBRARY}")
    message(STATUS "LLVM headers: ${LLVM_INCLUDE_DIR}")
    if(LLVM_LIBRARY AND LLVM_INCLUDE_DIR)
        message(STATUS "Found LLVM library: ${LLVM_LIBRARY}")
        message(STATUS "Found LLVM headers: ${LLVM_INCLUDE_DIR}")
    else()
        message(FATAL_ERROR
            "LLVM was not found. Install an LLVM development package:\n"
            "  Debian/Ubuntu : sudo apt install llvm-dev\n"
            "  Fedora        : sudo dnf install llvm-devel\n"
            "  macOS         : brew install llvm && export PATH=$(brew --prefix llvm)/bin:$PATH\n"
            "  Windows       : install LLVM from https://releases.llvm.org/ or 'choco install llvm'\n"
            "and ensure 'llvm-config' is on your PATH, or set LLVM_ROOT\n"
            "(or LLVM_LIBRARY/LLVM_INCLUDE_DIR) manually.")
    endif()
endif()

if(LLVM_LIBRARY)
    set(ZAG_LLVM_LINK_LIBS ${LLVM_LIBRARY})
else()
    set(ZAG_LLVM_LINK_LIBS ${LLVM_LIB_NAMES})
endif()

# ---------------------------------------------------------------------------
# Lazy LLVM loading
#
# The compiler resolves the LLVM C API with dlopen on first use, so `zag
# check`, `zag fmt` and `zag version` never map libLLVM (measured: ~8 ms of
# startup and ~50 MB of RSS saved per run on Linux/x86-64). This needs a
# GNU-compatible compiler for __typeof__ and a shared LLVM library; otherwise
# the build links LLVM the ordinary way and nothing changes.
# ---------------------------------------------------------------------------
option(ZAG_LLVM_LAZY "Resolve the LLVM C API at runtime (shared LLVM only)" ON)
set(ZAG_LLVM_DYNAMIC FALSE)
if(ZAG_LLVM_LAZY AND NOT MSVC)
    set(ZAG_LLVM_SHARED FALSE)
    foreach(l ${ZAG_LLVM_LINK_LIBS})
        get_filename_component(_zag_libname "${l}" NAME)
        if(_zag_libname MATCHES "\\.(so|dylib)(\\.[0-9]+)*$" OR _zag_libname MATCHES "\\.so\\.")
            set(ZAG_LLVM_SHARED TRUE)
            set(ZAG_LLVM_SONAME "${_zag_libname}")
        endif()
    endforeach()
    if(ZAG_LLVM_SHARED)
        set(ZAG_LLVM_DYNAMIC TRUE)
        # Bake in the full path first: `llvm-config` knows where it installed
        # the library, which the bare soname does not reveal on prefixes such
        # as Homebrew's /opt/homebrew/opt/llvm/lib.
        if(IS_ABSOLUTE "${LLVM_LIBRARY}" AND EXISTS "${LLVM_LIBRARY}")
            set(ZAG_LLVM_LIBPATH "${LLVM_LIBRARY}")
        endif()
    endif()
endif()
if(ZAG_LLVM_DYNAMIC)
    # Prefer a concrete file: distributions often ship only the versioned
    # object (libLLVM-21.so.1) with no libLLVM.so development symlink.
    if(LLVM_LIBDIR AND IS_DIRECTORY "${LLVM_LIBDIR}")
        file(GLOB _zag_llvm_objects
            "${LLVM_LIBDIR}/libLLVM.so"
            "${LLVM_LIBDIR}/libLLVM.dylib"
            "${LLVM_LIBDIR}/libLLVM-*.so*"
            "${LLVM_LIBDIR}/libLLVM-*.dylib")
        if(_zag_llvm_objects)
            list(SORT _zag_llvm_objects)
            list(GET _zag_llvm_objects 0 _zag_llvm_first)
            set(ZAG_LLVM_LIBPATH "${_zag_llvm_first}")
        endif()
    endif()
    message(STATUS "LLVM is loaded lazily at runtime (${ZAG_LLVM_SONAME}${ZAG_LLVM_LIBPATH})")
else()
    message(STATUS "LLVM is linked directly")
endif()

# ---------------------------------------------------------------------------
# Compiler executable
# ---------------------------------------------------------------------------
set(ZAG_COMPILER_SOURCES
    compiler/main.c
    compiler/cli/cli.c
    compiler/common/common.c
    compiler/diagnostics/diag.c
    compiler/lexer/lexer.c
    compiler/ast/ast.c
    compiler/ast/ast_print.c
    compiler/parser/parser.c
    compiler/types/types.c
    compiler/semantic/semantic.c
    compiler/modules/modules.c
    compiler/cache/cache.c
    compiler/incremental/incremental.c
    compiler/zir/zir.c
    compiler/llvm/backend.c
    compiler/llvm/llvm_dyn.c
    compiler/optimizer/optimizer.c
    compiler/linker/linker.c
)

# Only main.c is built here; everything else comes from zagcore below, so the
# compiler sources are compiled once instead of once per target.
add_executable(zag compiler/main.c)
target_include_directories(zag PRIVATE compiler ${LLVM_INCLUDE_DIR})
if(MSVC)
    target_compile_options(zag PRIVATE /W3)
    target_compile_definitions(zag PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
else()
    target_compile_options(zag PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Runtime library (C). Both a static library and the plain sources are made
# available; the zag driver links programs against the runtime.
# ---------------------------------------------------------------------------
file(GLOB ZAG_RUNTIME_SOURCES CONFIGURE_DEPENDS
    runtime/core/*.c
    runtime/memory/*.c
    runtime/strings/*.c
    runtime/io/*.c
    runtime/math/*.c
    runtime/platform/*.c)

add_library(zagrt STATIC ${ZAG_RUNTIME_SOURCES})
target_include_directories(zagrt PRIVATE runtime)
if(MSVC)
    target_compile_options(zagrt PRIVATE /W3)
    target_compile_definitions(zagrt PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
else()
    target_compile_options(zagrt PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Unit tests (compiler internals)
# ---------------------------------------------------------------------------
enable_testing()

# core compiler library (everything except the entry point)
set(ZAG_CORE_SOURCES ${ZAG_COMPILER_SOURCES})
list(REMOVE_ITEM ZAG_CORE_SOURCES compiler/main.c)
add_library(zagcore STATIC ${ZAG_CORE_SOURCES})
target_include_directories(zagcore PUBLIC compiler ${LLVM_INCLUDE_DIR})
if(ZAG_LLVM_DYNAMIC)
    target_compile_definitions(zagcore PUBLIC ZAG_LLVM_DYNAMIC=1
        ZAG_LLVM_SONAME="${ZAG_LLVM_SONAME}")
    if(ZAG_LLVM_LIBPATH)
        target_compile_definitions(zagcore PUBLIC ZAG_LLVM_LIBPATH="${ZAG_LLVM_LIBPATH}")
    endif()
    if(LLVM_LIBDIR)
        target_compile_definitions(zagcore PUBLIC ZAG_LLVM_LIBDIR="${LLVM_LIBDIR}")
    endif()
endif()
if(MSVC)
    target_compile_options(zagcore PRIVATE /W3)
    target_compile_definitions(zagcore PUBLIC _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
else()
    target_compile_options(zagcore PRIVATE -Wall -Wextra)
endif()
target_compile_definitions(zagcore PUBLIC ZAG_VERSION_STRING="${ZAG_VERSION}")
if(ZAG_LLVM_DYNAMIC)
    target_link_libraries(zagcore PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
else()
    target_link_libraries(zagcore PUBLIC ${ZAG_LLVM_LINK_LIBS} Threads::Threads)
endif()

target_link_libraries(zag PRIVATE zagcore)
if(WIN32)
    # GetProcessMemoryInfo (peak RSS reporting) lives in Psapi.dll.
    target_link_libraries(zagcore PUBLIC psapi)
endif()

file(GLOB ZAG_UNIT_TESTS CONFIGURE_DEPENDS tests/unit/test_*.c)
foreach(test_src ${ZAG_UNIT_TESTS})
    get_filename_component(test_name ${test_src} NAME_WE)
    add_executable(${test_name} ${test_src})
    target_link_libraries(${test_name} PRIVATE zagcore)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# Stage 1 self-hosting: C reference lexer for differential testing.
add_executable(lexer_ref tests/bootstrap/lexer_ref.c)
target_include_directories(lexer_ref PRIVATE compiler)
target_link_libraries(lexer_ref PRIVATE zagcore)

add_executable(ast_ref tests/differential/ast_ref.c)
target_include_directories(ast_ref PRIVATE compiler)
target_link_libraries(ast_ref PRIVATE zagcore)

# Integration test harness: compiles and executes .zag programs.
add_executable(zagtest tests/integration/harness.c)
target_include_directories(zagtest PRIVATE compiler)
add_test(NAME zag_integration COMMAND zagtest $<TARGET_FILE:zag> ${CMAKE_SOURCE_DIR}/tests/integration)

# Incremental-cache and ownership regression tests (Python 3).
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME zag_incremental
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/tests/incremental/incremental_test.py
                     $<TARGET_FILE:zag> ${CMAKE_SOURCE_DIR})

    # Documentation: every relative link resolves, no removed page is cited,
    # versions agree.
    add_test(NAME zag_docs
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/tests/docs/check_links.py
                     ${CMAKE_SOURCE_DIR})

    # Agent skill: frontmatter, references, and every example compiled and run
    # with the compiler built here.
    add_test(NAME zag_skill
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/skills/zag/validate.py
                     --zag $<TARGET_FILE:zag>)

    # Cheap speed/memory guard: catches order-of-magnitude regressions.
    add_test(NAME zag_perf_guard
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/tests/benchmarks/perf_guard.py
                     --zag $<TARGET_FILE:zag>)

    # Stage 0 vs Stage 1 lexer: identical tokens, positions and diagnostics.
    add_test(NAME zag_selfhost_lexer
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/tests/differential/lexer_diff.py
                     --zag $<TARGET_FILE:zag>
                     --ref $<TARGET_FILE:lexer_ref>
                     --src ${CMAKE_SOURCE_DIR})

    # Stage 0 vs Stage 1 parser: identical ASTs, positions and diagnostics.
    add_test(NAME zag_selfhost_parser
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/tests/differential/parser_diff.py
                     --zag $<TARGET_FILE:zag>
                     --ref $<TARGET_FILE:ast_ref>
                     --src ${CMAKE_SOURCE_DIR})
endif()

# ---------------------------------------------------------------------------
# Installation
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS zag RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS zagrt ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/zag)
install(DIRECTORY std/ DESTINATION ${CMAKE_INSTALL_DATADIR}/zag/std)
install(DIRECTORY runtime/ DESTINATION ${CMAKE_INSTALL_LIBDIR}/zag/runtime
        FILES_MATCHING PATTERN "*.c" PATTERN "*.h")
install(FILES runtime/runtime.h
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/zag/runtime)

# In the build tree the runtime and std sources are found relative to the
# compiler executable; make the layout explicit for the dev build.
