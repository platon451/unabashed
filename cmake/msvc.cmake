# The cl.exe build: unabashed, and tests with the target check. From an
# x64 Native Tools prompt:
#
#   cmake -B build-msvc -G Ninja -DCMAKE_CXX_COMPILER=cl
#   cmake --build build-msvc --target unabashed check
#
# This is free and unencumbered software released into the public domain.
enable_language(ASM_MASM)

set(CMAKE_CXX_STANDARD_LIBRARIES "")
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "")
# Not CMake's defaults, which include /EHsc, /RTC1 and /Od by build type
foreach(type IN ITEMS "" _DEBUG _RELEASE _RELWITHDEBINFO _MINSIZEREL)
  set(CMAKE_CXX_FLAGS${type} "")
endforeach()

# /Zc:enumTypes: enumerators beyond 32 bits, as GCC. /GS-: its cookie
# needs the CRT. /utf-8: the sources' encoding. Off: unary minus on
# unsigned (C4146), and b32 mixed with bool (C4805, C4806).
set(MSVC_FLAGS /nologo /std:c++20 /permissive- /utf-8 /O2 /GR- /GS- /Zi /bigobj
    /Zc:enumTypes /Zc:threadSafeInit- /Zc:preprocessor /W3
    /wd4146 /wd4805 /wd4806)

add_custom_target(describe
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
          -DOUT=${CMAKE_CURRENT_BINARY_DIR}/describe/unabashed_describe.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/describe.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/describe/unabashed_describe.h
  VERBATIM)

add_executable(unabashed main_win32.cpp src/msvc_amd64.asm)
add_dependencies(unabashed describe)
target_include_directories(unabashed PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/describe)
target_compile_options(unabashed PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${MSVC_FLAGS}>)
target_link_options(unabashed PRIVATE /NODEFAULTLIB /ENTRY:mainCRTStartup
                    /SUBSYSTEM:CONSOLE /DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO)
target_link_libraries(unabashed PRIVATE kernel32)

add_executable(tests main_test.cpp src/msvc_amd64.asm)
target_compile_options(tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${MSVC_FLAGS} /MT>)
target_compile_definitions(tests PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_options(tests PRIVATE /STACK:0x2000000 /DEBUG /INCREMENTAL:NO)
target_link_libraries(tests PRIVATE kernel32)
add_custom_target(check COMMAND tests DEPENDS tests VERBATIM)
