# unabashed: the shell, its tests, and libunabashed, the shell as a
# library (unabashed.h, notes/library.md).
#
# For a standalone Windows x64 build see main_win32.cpp. CMake builds
# everything at once, and gives hosts the library.
#
# --version names the commit built, as git describe does: CMake writes
# it at each build, and git archive fills it into a tarball's
# src/version.cpp. A one-command build in a checkout shows the release
# alone, unless given -DUNABASHED_DESCRIBE='"..."'.
#
# As a subproject (FetchContent or add_subdirectory) it defines only the
# library, target libunabashed with the alias unabashed::unabashed: an
# object library of libunabashed_win32.cpp, with unabashed.h
# on its include path, needing GCC or Clang.
#
#   FetchContent_Declare(unabashed URL ... URL_HASH SHA256=...)
#   FetchContent_MakeAvailable(unabashed)
#   target_link_libraries(host PRIVATE unabashed::unabashed)
#
# It takes the host's build type. A host built with AddressSanitizer
# builds the library with it too, so that its fibers are annotated:
#
#   target_compile_options(libunabashed PRIVATE -fsanitize=address)
#
# At the top level it builds the shell and its tools, each with its own
# flags whatever the build type:
#
#   cmake -B build -G Ninja && cmake --build build
#   cmake --build build --target fast       # development shell (fast.exe)
#   cmake --build build --target fast-check # quick vos tests; sh tools/fast-check for fixtures
#   cmake --build build --target check      # the tests (vos)
#   cmake --build build --target check-lib  # the library's objects and hosts
#   cmake --build build --target dist       # HEAD as unabashed-DATE-HASH.tar.gz
#
# To cross-compile, add -DCMAKE_TOOLCHAIN_FILE=cmake/mingw64.cmake
# Fuzzing (AFL++, main_fuzz.cpp):
#   -DCMAKE_CXX_COMPILER=afl-clang-fast++ -DUNABASHED_FUZZ=ON
#
# This is free and unencumbered software released into the public domain.
cmake_minimum_required(VERSION 3.21)
project(unabashed LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "unabashed targets Windows x64 only; use an x86_64 MinGW toolchain")
endif()
# cl.exe builds the shell and its VOS tests alone (cmake/msvc.cmake)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND PROJECT_IS_TOP_LEVEL)
  include(cmake/msvc.cmake)
  return()
endif()
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  message(FATAL_ERROR "unabashed needs GCC or Clang (MinGW), or, for the shell alone, MSVC")
endif()
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
  #ifndef __x86_64__
  #error Expected an x86_64 target
  #endif
  int main() { return 0; }" UNABASHED_X64)
if(NOT UNABASHED_X64)
  message(FATAL_ERROR "unabashed requires an x86_64 compiler target")
endif()

set(UNABASHED_FLAGS -fno-exceptions -fno-rtti -fno-threadsafe-statics)

add_library(libunabashed OBJECT libunabashed_win32.cpp)
add_library(unabashed::unabashed ALIAS libunabashed)
set_target_properties(libunabashed PROPERTIES CXX_STANDARD 20
                      CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(libunabashed PRIVATE ${UNABASHED_FLAGS})
target_include_directories(libunabashed INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
# Plus memcpy, memmove, memset, memcmp and strlen from the host
target_link_libraries(libunabashed INTERFACE kernel32)

if(NOT PROJECT_IS_TOP_LEVEL)
  return()
endif()


# The shell and its tools

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
# Each program names what it links: not CMake's default Windows libraries
set(CMAKE_C_STANDARD_LIBRARIES "")
set(CMAKE_CXX_STANDARD_LIBRARIES "")

set(WARN -Wall -Wextra -Wconversion -Wno-sign-conversion
         -Wno-unused-parameter -Wno-unused-function)
set(DEBUG -g3 -fsanitize=undefined -fsanitize-trap)
set(CWARN -Wall -Wextra -Wno-missing-field-initializers)

function(shell name)  # name, then compile options
  add_executable(${name} main_win32.cpp)
  target_compile_options(${name} PRIVATE ${UNABASHED_FLAGS} ${WARN} ${ARGN})
  target_link_options(${name} PRIVATE ${ARGN} -nostartfiles -static-libgcc)
endfunction()

# The commit the shell is built from, for --version (src/version.cpp):
# unabashed_describe.h, written at every build, and changed only by a
# commit or an edit. Only the shell, debug and the library include it, so
# that a commit does not rebuild the tests.
add_custom_target(describe
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
          -DOUT=${CMAKE_CURRENT_BINARY_DIR}/describe/unabashed_describe.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/describe.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/describe/unabashed_describe.h
  VERBATIM)
function(described name)
  add_dependencies(${name} describe)
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/describe)
endfunction()

shell(unabashed -O2)
shell(debug ${DEBUG})
target_link_options(unabashed PRIVATE -s)
described(unabashed)
described(debug)

function(vos_tests name)
  add_executable(${name} main_test.cpp)
  # -Og keeps stack frames within the recursion tests' limits (main_test.cpp).
  target_compile_options(${name} PRIVATE ${UNABASHED_FLAGS} ${WARN} ${ARGN} -Og)
  target_link_options(${name} PRIVATE ${ARGN} -Og -Wl,--stack,0x2000000)
endfunction()

vos_tests(tests ${DEBUG})
add_custom_target(check COMMAND tests DEPENDS tests VERBATIM)

# Opt-in edit/test loop. Skip debug info, UBSan and the version stamp
# so a commit alone doesn't recompile either unity translation unit.
shell(fast -O0 -g0 -pipe)
vos_tests(fast-tests -g0 -pipe)
set_target_properties(fast fast-tests PROPERTIES EXCLUDE_FROM_ALL ON)
add_custom_target(fast-check COMMAND fast-tests DEPENDS fast-tests VERBATIM)

option(UNABASHED_FUZZ "Build fuzz from main_fuzz.cpp (AFL++ compiler)" OFF)
if(UNABASHED_FUZZ)
  add_executable(fuzz main_fuzz.cpp)
  target_compile_options(fuzz PRIVATE ${UNABASHED_FLAGS} ${DEBUG})
  target_link_options(fuzz PRIVATE ${DEBUG})
endif()

# Keep CRT startup to show how msvcrt.dll splits a command line.
add_executable(argv tools/argv.cpp)
target_compile_options(argv PRIVATE ${WARN} -O2 -municode)
target_link_options(argv PRIVATE -O2 -municode -s)


# The library's checks: the objects (tools/check-lib), at -O2 and -O0,
# and the hosts: ubhost (tools/ubhost.c), a drop-in for the shell with
# --check; ubtiny, a CRT-free host with no root or self.

target_compile_options(libunabashed PRIVATE ${WARN} -O2)
described(libunabashed)
add_library(libunabashed-O0 OBJECT libunabashed_win32.cpp)
target_compile_options(libunabashed-O0 PRIVATE ${UNABASHED_FLAGS} ${WARN} -O0)

# The C hosts link the object itself, not the target, so that CMake
# links them as C, with no C++ runtime: they show that the library needs
# none.
foreach(host IN ITEMS ubhost ubtiny)
  add_executable(${host} tools/${host}.c)
  target_link_libraries(${host} PRIVATE $<TARGET_OBJECTS:libunabashed> kernel32 gcc)
  add_dependencies(${host} libunabashed)
  target_compile_options(${host} PRIVATE -O2 ${CWARN})
  target_link_options(${host} PRIVATE -O2 -nostartfiles -nostdlib)
endforeach()
target_link_libraries(ubhost PRIVATE advapi32)

set(checklib env NM=${CMAKE_NM} OBJDUMP=${CMAKE_OBJDUMP}
    sh ${CMAKE_CURRENT_SOURCE_DIR}/tools/check-lib
    $<TARGET_OBJECTS:libunabashed> $<TARGET_OBJECTS:libunabashed-O0>)
# Cross builds can inspect the objects but cannot run the hosts.
add_custom_target(check-lib COMMAND ${checklib}
                  DEPENDS libunabashed-O0 ubhost ubtiny VERBATIM)

# What w64devkit's Dockerfile takes: the committed tree, named after the
# commit's date and hash
add_custom_target(dist
  COMMAND sh -c [[v=$(git log -1 --date=format:%Y%m%d --format=%cd-%h) &&
    git archive --prefix=unabashed-$v/ -o "$0/unabashed-$v.tar.gz" HEAD &&
    echo "$0/unabashed-$v.tar.gz"]] ${CMAKE_CURRENT_BINARY_DIR}
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} VERBATIM)
