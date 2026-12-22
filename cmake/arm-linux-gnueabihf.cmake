# Builds the host code and its tests for 32-bit ARM Linux with the Vita's data model, to run under qemu-user:
# scripts/arm32_tests.sh does all of it in one command. The flags repeat what the Vita build uses. VitaSDK's GCC has a
# signed char and one-byte enums, against the usual ARM Linux rules, so both are asked for here.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(_arm arm-linux-gnueabihf)
set(CMAKE_C_COMPILER ${_arm}-gcc)
set(CMAKE_CXX_COMPILER ${_arm}-g++)
set(CMAKE_ASM_COMPILER ${_arm}-gcc)
set(_arm_flags "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fsigned-char -fshort-enums -fno-strict-aliasing -fno-math-errno")
set(CMAKE_C_FLAGS_INIT "${_arm_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_arm_flags}")
# glibc itself has 4-byte enums (none of them reach the engine). Static, so qemu needs no library path.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static -Wl,--no-enum-size-warning")
set(CMAKE_FIND_ROOT_PATH /usr/${_arm})
set(CMAKE_LIBRARY_ARCHITECTURE ${_arm})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(ZLIB_USE_STATIC_LIBS ON)
# The Cortex-A9 model faults on the accesses the Vita faults on (ldrd, ldm and vldr on addresses that are not a multiple of 4).
find_program(OSK_QEMU_ARM NAMES qemu-arm qemu-arm-static)
if(OSK_QEMU_ARM)
  set(CMAKE_CROSSCOMPILING_EMULATOR ${OSK_QEMU_ARM} -cpu cortex-a9)
  add_compile_definitions(OSK_QEMU_USER=1)
endif()
