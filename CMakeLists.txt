cmake_minimum_required(VERSION 3.16)
project(zag LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(ZAG_VERSION "0.0.1")
set(ZAG_PROJECT "Zag")

# ---------------------------------------------------------------------------
# LLVM discovery
#
# Preference order:
#   1. llvm-config is available -> use system LLVM development install.
#   2. No llvm-config, but a system libLLVM shared library exists ->
#      use the vendored llvm-c headers in third_party/llvm-c-19.
#   3. Nothing found -> fatal error with installation instructions.
# ---------------------------------------------------------------------------
find_program(LLVM_CONFIG_EXE
    NAMES llvm-config llvm-config-19 llvm-config-18 llvm-config-17 llvm-config-16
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
    find_library(LLVM_LIBRARY NAMES LLVM LLVM-19 LLVM-18 LLVM-17 LLVM-16
        PATHS ${LLVM_LIBDIR} NO_DEFAULT_PATH)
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
    message(STATUS "llvm-config not found; trying vendored llvm-c headers + system libLLVM")
    find_library(LLVM_LIBRARY
        NAMES LLVM-19 LLVM-18 LLVM-17 LLVM-16 LLVM
        PATHS /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib /usr/local/lib
        DOC "System LLVM shared library")
    if(LLVM_LIBRARY)
        set(LLVM_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llvm-c-19/include")
        message(STATUS "Using vendored llvm-c headers with ${LLVM_LIBRARY}")
    else()
        message(FATAL_ERROR
            "LLVM was not found. Install an LLVM development package:\n"
            "  Debian/Ubuntu : sudo apt install llvm-19-dev\n"
            "  Fedora        : sudo dnf install llvm-devel\n"
            "  macOS         : brew install llvm && export PATH=$(brew --prefix llvm)/bin:$PATH\n"
            "  Windows       : install LLVM from https://releases.llvm.org/ or 'choco install llvm'\n"
            "and ensure 'llvm-config' is on your PATH, or set LLVM_LIBRARY/LLVM_INCLUDE_DIR manually.")
    endif()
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
    compiler/zir/zir.c
    compiler/llvm/backend.c
    compiler/optimizer/optimizer.c
    compiler/linker/linker.c
)

add_executable(zag ${ZAG_COMPILER_SOURCES})
target_include_directories(zag PRIVATE compiler)
target_compile_options(zag PRIVATE -Wall -Wextra)
target_compile_definitions(zag PRIVATE
    ZAG_VERSION_STRING="${ZAG_VERSION}"
    ZAG_LLVM_LIBDIR="${LLVM_LIBRARY_DIR}")
target_include_directories(zag PRIVATE ${LLVM_INCLUDE_DIR})
if(LLVM_LIBRARY)
    target_link_libraries(zag PRIVATE ${LLVM_LIBRARY})
else()
    target_link_libraries(zag PRIVATE ${LLVM_LIB_NAMES})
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
target_compile_options(zagrt PRIVATE -Wall -Wextra)

# ---------------------------------------------------------------------------
# Unit tests (compiler internals)
# ---------------------------------------------------------------------------
enable_testing()

# core compiler library (everything except the entry point)
set(ZAG_CORE_SOURCES ${ZAG_COMPILER_SOURCES})
list(REMOVE_ITEM ZAG_CORE_SOURCES compiler/main.c)
add_library(zagcore STATIC ${ZAG_CORE_SOURCES})
target_include_directories(zagcore PUBLIC compiler ${LLVM_INCLUDE_DIR})
target_compile_options(zagcore PRIVATE -Wall -Wextra)
target_compile_definitions(zagcore PUBLIC ZAG_VERSION_STRING="${ZAG_VERSION}")

target_link_libraries(zag PRIVATE zagcore ${LLVM_LIBRARY})

file(GLOB ZAG_UNIT_TESTS CONFIGURE_DEPENDS tests/unit/test_*.c)
foreach(test_src ${ZAG_UNIT_TESTS})
    get_filename_component(test_name ${test_src} NAME_WE)
    add_executable(${test_name} ${test_src})
    target_link_libraries(${test_name} PRIVATE zagcore ${LLVM_LIBRARY})
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# Integration test harness: compiles and executes .zag programs.
add_executable(zagtest tests/integration/harness.c)
target_include_directories(zagtest PRIVATE compiler)
add_test(NAME zag_integration COMMAND zagtest $<TARGET_FILE:zag> ${CMAKE_SOURCE_DIR}/tests/integration)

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
