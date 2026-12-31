# OpenSK-Vita root build.
#   Host  (converter, tests, host builds of portable engine modules):  cmake --preset host
#   Vita  (engine VPK, uses $VITASDK toolchain):                         cmake --preset vita
cmake_minimum_required(VERSION 3.20)

if(OSK_TARGET_VITA AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(NOT DEFINED ENV{VITASDK})
    set(ENV{VITASDK} "$ENV{HOME}/vitasdk")
  endif()
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain")
endif()

project(OpenSKVita C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(OSK_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(OSK_SHARED_INCLUDE ${OSK_ROOT}/shared/include)
include(cmake/osk_module.cmake)
include(cmake/no_gl_check.cmake)

if(VITA)
  include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
  set(OSK_PLATFORM vita)
  add_compile_definitions(OSK_VITA=1)
  # Cortex-A9: ARMv7-A, NEON, hard float. -O2 baseline; hot modules may raise locally.
  set(OSK_ARCH_FLAGS -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb)
  add_compile_options(${OSK_ARCH_FLAGS} -O2 -g -ffunction-sections -fdata-sections -fno-strict-aliasing -fno-math-errno)
  add_link_options(-Wl,--gc-sections)
else()
  set(OSK_PLATFORM host)
  add_compile_definitions(OSK_HOST=1)
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  # Where the converters write and the host programs read when a command does not say so.
  file(TO_CMAKE_PATH "$ENV{HOME}/OpenSK-Vita-data" OSK_DEFAULT_DATA)
  # For others to use: no folder names of the computer it was built on, and the version in the Windows programs.
  set(OSK_SHIP_VERSION "" CACHE STRING "version of a release's converters (empty: not for a release)")
  if(OSK_SHIP_VERSION)
    set(OSK_DEFAULT_DATA "OpenSK-Vita-data")
    add_compile_options("-ffile-prefix-map=${OSK_ROOT}/=")
  endif()
  add_compile_definitions(OSK_DEFAULT_DATA="${OSK_DEFAULT_DATA}")
  enable_testing()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_compile_definitions(_GNU_SOURCE=1) # glibc hides dladdr and others without it
    link_libraries(m)
  endif()
endif()

add_compile_options(-Wall -Wextra -Wno-unused-parameter)

# Windows host build (MinGW-w64; cross from macOS/Linux with cmake/mingw-w64-x86_64.cmake, or natively in MSYS2): the
# POSIX calls the host tools use come from compat/win32, force-included so the code itself stays POSIX. Every program
# opens files in binary mode (binmode.o) and runs with UTF-8 paths (the manifest).
if(WIN32 AND NOT VITA)
  set(OSK_WIN32_COMPAT ${OSK_ROOT}/compat/win32)
  add_compile_options("SHELL:-include ${OSK_WIN32_COMPAT}/osk_win32_compat.h")
  add_compile_definitions(_USE_MATH_DEFINES WIN32_LEAN_AND_MEAN NOMINMAX)
  include_directories(BEFORE ${OSK_WIN32_COMPAT}/include)
  add_library(osk_win32_compat OBJECT ${OSK_WIN32_COMPAT}/osk_win32_compat.c)
  link_libraries(osk_win32_compat)
  execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=binmode.o OUTPUT_VARIABLE OSK_BINMODE_O
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT IS_ABSOLUTE "${OSK_BINMODE_O}" OR NOT EXISTS "${OSK_BINMODE_O}")
    message(FATAL_ERROR "binmode.o not found (${OSK_BINMODE_O}): is this MinGW-w64?")
  endif()
  if(NOT CMAKE_RC_COMPILER)
    find_program(CMAKE_RC_COMPILER NAMES windres x86_64-w64-mingw32-windres REQUIRED)
  endif()
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/generated)
  string(REGEX MATCH "^([0-9]+)[.]([0-9]+)[.]([0-9]+)" OSK_RC_NUMBERS "${OSK_SHIP_VERSION}")
  if(OSK_RC_NUMBERS)
    set(OSK_RC_NUMBERS "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0")
  else()
    set(OSK_RC_NUMBERS "0,0,0,0")
  endif()
  set(OSK_RC_TEXT "${OSK_SHIP_VERSION}")
  if(NOT OSK_RC_TEXT)
    set(OSK_RC_TEXT "development build")
  endif()
  file(WRITE ${CMAKE_BINARY_DIR}/generated/osk_rc_version.h
    "#define OSK_RC_VERSION ${OSK_RC_NUMBERS}\n#define OSK_RC_VERSION_STR \"${OSK_RC_TEXT}\"\n")
  set(OSK_MANIFEST_O ${CMAKE_BINARY_DIR}/generated/utf8_manifest.o)
  execute_process(COMMAND ${CMAKE_RC_COMPILER} -I ${OSK_WIN32_COMPAT} -I ${CMAKE_BINARY_DIR}/generated
    ${OSK_WIN32_COMPAT}/utf8_manifest.rc
    -O coff -o ${OSK_MANIFEST_O} RESULT_VARIABLE rc_result)
  if(NOT rc_result EQUAL 0)
    message(FATAL_ERROR "windres failed on compat/win32/utf8_manifest.rc")
  endif()
  string(APPEND CMAKE_EXE_LINKER_FLAGS " \"${OSK_BINMODE_O}\" \"${OSK_MANIFEST_O}\"")
  # The programs we ship say which one they are (Explorer's Details, antivirus reports).
  function(osk_program_version target what)
    set(OSK_RC_NAME ${target})
    set(OSK_RC_WHAT "${what}")
    set(base ${CMAKE_BINARY_DIR}/generated/${target}_version)
    configure_file(${OSK_WIN32_COMPAT}/version.rc.in ${base}.rc @ONLY)
    execute_process(COMMAND ${CMAKE_RC_COMPILER} -I ${CMAKE_BINARY_DIR}/generated ${base}.rc -O coff -o ${base}.o
      RESULT_VARIABLE rc_result)
    if(NOT rc_result EQUAL 0)
      message(FATAL_ERROR "windres failed on ${base}.rc")
    endif()
    target_link_libraries(${target} PRIVATE ${base}.o)
  endfunction()
  # Link the MinGW runtime and zlib statically, so a natively built .exe runs without the
  # toolchain's DLLs (the cross toolchain file already does this).
  if(MINGW)
    string(APPEND CMAKE_EXE_LINKER_FLAGS " -static -static-libgcc -static-libstdc++")
    set(ZLIB_USE_STATIC_LIBS ON) # FindZLIB would otherwise pick libz.dll.a
  endif()
endif()
# Build id recorded in benchmark summaries and the GPU matrix (P0). Generated on every build (cmake/build_id.cmake):
# a configure-time id went stale between re-configures and mislabelled HARDWARE run 3.
set(OSK_BUILD_ID_H ${CMAKE_BINARY_DIR}/generated/osk_build_id.h)
set(OSK_RELEASE_VERSION "" CACHE STRING "a release's version, shown in the game (empty: the last one and the commits since)")
add_custom_target(osk_build_id ALL
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR} -DOUT=${OSK_BUILD_ID_H} "-DVERSION=${OSK_RELEASE_VERSION}" -P ${CMAKE_SOURCE_DIR}/cmake/build_id.cmake
  BYPRODUCTS ${OSK_BUILD_ID_H} VERBATIM)
include_directories(${CMAKE_BINARY_DIR}/generated)

# Test build (dense-light stress test, never shipped): 29 world lights in view instead of 13, 8 per draw instead of 4.
option(OSK_MANY_LIGHTS "T-LIGHTSETS test build: 32 view lights, 8 point lights per draw" OFF)
if(OSK_MANY_LIGHTS)
  add_compile_definitions(OSK_MANY_LIGHTS=1)
endif()

# Engine modules (portable ones build on host too, for tests).
add_subdirectory(engine)

if(NOT VITA)
  add_subdirectory(tools)
  add_subdirectory(tests)
else()
  add_subdirectory(tools/usblink)
endif()
add_subdirectory(bench)
