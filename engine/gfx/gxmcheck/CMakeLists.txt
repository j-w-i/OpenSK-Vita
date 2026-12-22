# gxmcheck: the renderer's own sources (engine/gfx/vita/*.c, unchanged) on a stand-in for SceGxm that draws nothing and checks
# every call. See README.md. Built with -DOSK_GXMCHECK=ON (preset host-gxm); osk-sim-gxm is made in engine/app.
include(${CMAKE_CURRENT_SOURCE_DIR}/vita_headers.cmake)
osk_vita_headers(_vita_inc)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# what the shader programs read: from the Cg sources, or from OSK_GXMCHECK_TABLE (program_table.py --gxp of a Vita build)
set(OSK_GXMCHECK_TABLE "" CACHE FILEPATH "program table for gxmcheck instead of the one made of the Cg sources")
set(_table ${CMAKE_CURRENT_BINARY_DIR}/gxc_program_table.c)
if(OSK_GXMCHECK_TABLE)
  set(_table_args --table ${OSK_GXMCHECK_TABLE})
  set(_table_deps ${OSK_GXMCHECK_TABLE})
else()
  file(GLOB _table_deps CONFIGURE_DEPENDS ${OSK_ROOT}/engine/shaders/*.cg ${OSK_ROOT}/engine/shaders/*.h)
  set(_table_args --cc ${CMAKE_C_COMPILER})
  if(OSK_MANY_LIGHTS)
    list(APPEND _table_args --many-lights)
  endif()
endif()
add_custom_command(OUTPUT ${_table}
  COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/program_table.py --cg ${OSK_ROOT}/engine/shaders ${_table_args} --c ${_table}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/program_table.py ${_table_deps}
  COMMENT "gxmcheck: table of what the shader programs read" VERBATIM)

# arm_neon.h on other processors: SIMDe's single header (github.com/simd-everywhere/simde), fetched like the headers above
set(_neon_inc "")
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64" OR CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
  set(_neon_inc ${CMAKE_BINARY_DIR}/simde)
  if(NOT EXISTS ${_neon_inc}/simde/arm/neon.h)
    file(DOWNLOAD https://github.com/simd-everywhere/simde/releases/download/v0.8.2/simde-amalgamated-0.8.2.tar.xz
      ${_neon_inc}/simde.tar.xz EXPECTED_HASH SHA256=59068edc3420e75c5ff85ecfd80a77196fb3a151227a666cc20abb313a5360bf TLS_VERIFY ON)
    file(ARCHIVE_EXTRACT INPUT ${_neon_inc}/simde.tar.xz DESTINATION ${_neon_inc})
    file(RENAME ${_neon_inc}/simde-amalgamated-0.8.2 ${_neon_inc}/simde)
  endif()
  file(WRITE ${_neon_inc}/arm_neon.h "#define SIMDE_ENABLE_NATIVE_ALIASES\n#include \"simde/arm/neon.h\"\n")
endif()

file(GLOB _renderer CONFIGURE_DEPENDS ${OSK_ROOT}/engine/gfx/vita/*.c)
set(_checker gxc_check.c gxc_gxm.c gxc_hooks.c gxc_kernel.c gxc_memory.c gxc_programs.c gxc_report.c)
list(TRANSFORM _checker PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)
add_library(osk_gxmcheck STATIC ${_checker} ${_renderer} ${_table}
  ${OSK_ROOT}/engine/gfx/gfx_alloc.c ${OSK_ROOT}/engine/gfx/gfx_cpuskin.c ${OSK_ROOT}/engine/gfx/gfx_matpool.c)
target_include_directories(osk_gxmcheck PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(osk_gxmcheck SYSTEM PUBLIC ${_vita_inc} ${_neon_inc})
target_link_libraries(osk_gxmcheck PUBLIC osk_core osk_platform osk_asset)
set_source_files_properties(${_renderer} PROPERTIES
  COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/gxc_hooks.h;-Wno-missing-field-initializers")
set_source_files_properties(${OSK_ROOT}/engine/gfx/vita/gfx_gxm.c PROPERTIES COMPILE_DEFINITIONS GXC_OWNS_FRAME_RING=1)
