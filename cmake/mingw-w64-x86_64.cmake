# Cross-compiles the host tools (converters, osk-view, tests) for 64-bit Windows with MinGW-w64.
#   macOS:  brew install mingw-w64;  Linux: apt install mingw-w64
#   cmake -S . -B build/win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
# zlib for the target: scripts/build_win_deps.sh builds it into build/win-deps (OSK_WIN_DEPS overrides).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(_mingw x86_64-w64-mingw32)
set(CMAKE_C_COMPILER ${_mingw}-gcc)
set(CMAKE_CXX_COMPILER ${_mingw}-g++)
set(CMAKE_RC_COMPILER ${_mingw}-windres)
set(CMAKE_ASM_COMPILER ${_mingw}-gcc)
if(DEFINED ENV{OSK_WIN_DEPS})
  set(_deps $ENV{OSK_WIN_DEPS})
else()
  get_filename_component(_deps "${CMAKE_CURRENT_LIST_DIR}/../build/win-deps" ABSOLUTE)
endif()
set(CMAKE_FIND_ROOT_PATH ${_deps})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# One self-contained .exe each: no libstdc++/libgcc/winpthread DLLs next to them.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -static-libgcc -static-libstdc++")
# Run the cross-built tests under Wine when it is available (ctest).
find_program(OSK_WINE NAMES wine wine64)
if(OSK_WINE)
  set(CMAKE_CROSSCOMPILING_EMULATOR ${OSK_WINE})
endif()
