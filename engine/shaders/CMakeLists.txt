# Offline Cg -> GXP pipeline (owner: Agent A; Cg sources: Agent E + bringup_*.cg by Agent A).
#
# Every engine/shaders/<name>_v.cg is compiled with profile sce_vp_psp2 and every <name>_f.cg with
# sce_fp_psp2 by Sony's psp2cgc (user-supplied, run under Wine via scripts/psp2cgc.sh). The GXP
# binaries are embedded into a generated C file, library `osk_shaders`, exposing
#     const void *osk_shader_blob(const char *name, u32 *size);   // name = file stem, e.g. "bringup_static_v"
# Other .cg/.h files in this directory (includes, shader_abi.h) are treated as dependencies of every
# shader. New shaders are picked up automatically (CONFIGURE_DEPENDS glob).
#
# Options:
#   OSK_BUILD_SHADERS  (default ON for Vita, OFF for host)  build osk_shaders
#   OSK_PSP2CGC_FLAGS  extra psp2cgc flags (default "-O3 -Wperf")
option(OSK_BUILD_SHADERS "Compile Cg shaders offline with psp2cgc" ${VITA})
if(NOT OSK_BUILD_SHADERS)
  return()
endif()

set(OSK_PSP2CGC_FLAGS "-O3;-Wperf" CACHE STRING "Extra psp2cgc flags (CMake list)")
if(OSK_MANY_LIGHTS)
  list(APPEND OSK_PSP2CGC_FLAGS -DOSK_MANY_LIGHTS=1)
endif()
set(OSK_PSP2CGC_SCRIPT ${OSK_ROOT}/scripts/psp2cgc.sh)

# ---- fail early and clearly when the Sony compiler / Wine is missing ----------------------------
set(_cgc_exe "$ENV{PSP2CGC}")
if(NOT _cgc_exe)
  set(_cgc_exe "$ENV{HOME}/vita-shader-compiler/psp2cgc.exe")
endif()
set(_wine "$ENV{WINE64}")
if(NOT _wine)
  if(CMAKE_HOST_APPLE)
    set(_wine "$ENV{HOME}/Library/Application Support/com.isaacmarovitz.Whisky/Libraries/Wine/bin/wine64")
  else()
    find_program(OSK_WINE64 NAMES wine64 wine)  # recent Wine ships one binary that runs both
    if(OSK_WINE64)
      set(_wine "${OSK_WINE64}")
    endif()
  endif()
endif()
if(NOT EXISTS "${_cgc_exe}")
  message(FATAL_ERROR
    "psp2cgc not found at '${_cgc_exe}'.\n"
    "The Vita build compiles Cg shaders offline with Sony's psp2cgc.exe (not redistributable).\n"
    "Set PSP2CGC=/path/to/psp2cgc.exe (and WINE64/WINEPREFIX if needed, see scripts/psp2cgc.sh), "
    "or configure with -DOSK_BUILD_SHADERS=OFF to build without shaders.")
endif()
if(NOT EXISTS "${_wine}")
  message(FATAL_ERROR
    "Wine not found at '${_wine}' (needed to run psp2cgc.exe).\n"
    "Install wine, or set WINE64=/path/to/wine64.")
endif()

file(GLOB _vs CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*_v.cg)
file(GLOB _fs CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*_f.cg)
file(GLOB _deps CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.h ${CMAKE_CURRENT_SOURCE_DIR}/*.cg)
set(_gxp_dir ${CMAKE_CURRENT_BINARY_DIR}/gxp)

# What a file includes, directly or not (each looked up once): only programs that read a changed file are compiled again. A file that
# includes something else from now on has to be seen here, so a change of any of them configures again.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_deps})
function(osk_cg_includes file out)
  get_property(_known GLOBAL PROPERTY "OSK_CG_${file}" SET)
  if(NOT _known)
    set_property(GLOBAL PROPERTY "OSK_CG_${file}" "${file}")
    set(_all "${file}")
    file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/${file} _lines REGEX "^[ \t]*#[ \t]*include[ \t]+\"")
    foreach(_line ${_lines})
      string(REGEX REPLACE "^[^\"]*\"([^\"]+)\".*$" "\\1" _inc "${_line}")
      if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_inc})
        osk_cg_includes(${_inc} _more)
        list(APPEND _all ${_more})
      endif()
    endforeach()
    list(REMOVE_DUPLICATES _all)
    set_property(GLOBAL PROPERTY "OSK_CG_${file}" "${_all}")
  endif()
  get_property(_all GLOBAL PROPERTY "OSK_CG_${file}")
  set(${out} "${_all}" PARENT_SCOPE)
endfunction()
file(MAKE_DIRECTORY ${_gxp_dir})

# Fragment programs that are ever alpha blended get a twin <name>_over_f that writes the colour x alpha (inc_common.cg OSK_OUT).
set(_over "")
foreach(src ${_fs})
  get_filename_component(name ${src} NAME_WE)
  file(STRINGS ${src} _inc REGEX "inc_(lit|litnm|effect|effect2|effect2_pal|membrane)_frag[.]cg|OSK_OUT")
  if(_inc AND NOT name MATCHES "_(add|sum|mlp)_")
    string(REGEX REPLACE "_f$" "_over_f" name ${name})
    list(APPEND _over "${name}=${src}")
  endif()
endforeach()

# Skinned programs get a twin <name>_edge_v with the soft, rim and back light of furs, wings and ice (osk_edge_light); the 1- and 4-bone
# ones do not, their bodies take the 24-bone one (gfx_program_edge).
set(_edge "")
foreach(src ${_vs})
  get_filename_component(name ${src} NAME_WE)
  if(name MATCHES "^lit(nm)?_skin_" AND NOT name MATCHES "_(hair|msn|ss|tint|eye|nosun|b1|b4|b4w2)_")
    string(REGEX REPLACE "(_b24)?_v$" "_edge\\1_v" name ${name})
    list(APPEND _edge "${name}=${src}")
  endif()
endforeach()

set(_gxps "")
set(_names "")
foreach(src ${_vs} ${_fs} ${_over} ${_edge})
  set(_def "")
  if(src MATCHES "^([a-z0-9_]+)=(.*)$")
    set(name ${CMAKE_MATCH_1})
    set(src ${CMAKE_MATCH_2})
    set(_def -DOSK_OVER=1)
    if(name MATCHES "_edge_")
      set(_def -DOSK_EDGE=1)
    endif()
  else()
    get_filename_component(name ${src} NAME_WE)
  endif()
  if(name MATCHES "_v$")
    set(profile sce_vp_psp2)
  else()
    set(profile sce_fp_psp2)
  endif()
  set(out ${_gxp_dir}/${name}.gxp)
  get_filename_component(_reads ${src} NAME)
  osk_cg_includes(${_reads} _reads)
  list(TRANSFORM _reads PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)
  add_custom_command(
    OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E remove -f ${out}
    COMMAND sh ${OSK_PSP2CGC_SCRIPT} -profile ${profile} ${OSK_PSP2CGC_FLAGS} ${_def}
            -I${CMAKE_CURRENT_SOURCE_DIR} ${src} -o ${out}
    # psp2cgc under Wine may return 0 on failure: require the output to exist.
    COMMAND ${CMAKE_COMMAND} -DFILE=${out} -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_check.cmake
    DEPENDS ${_reads} ${OSK_PSP2CGC_SCRIPT}
    COMMENT "psp2cgc ${profile} ${name}.cg"
    VERBATIM)
  list(APPEND _gxps ${out})
  list(APPEND _names ${name})
endforeach()

set(_gen ${CMAKE_CURRENT_BINARY_DIR}/osk_shaders.c)
string(REPLACE ";" "," _names_csv "${_names}")
find_program(OSK_PYTHON3 python3 REQUIRED)
add_custom_command(
  OUTPUT ${_gen}
  # a psp2cgc fault that only a real Vita shows (zeros in a colour): stop the build over it
  COMMAND ${OSK_PYTHON3} ${OSK_ROOT}/scripts/check_gxp.py ${_gxp_dir}
  COMMAND ${CMAKE_COMMAND} -DOUT=${_gen} -DGXP_DIR=${_gxp_dir} -DNAMES=${_names_csv}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_gxp.cmake
  DEPENDS ${_gxps} ${CMAKE_CURRENT_SOURCE_DIR}/embed_gxp.cmake ${OSK_ROOT}/scripts/check_gxp.py
  COMMENT "Embedding GXP programs into osk_shaders.c"
  VERBATIM)

add_library(osk_shaders STATIC ${_gen})
target_include_directories(osk_shaders PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${OSK_SHARED_INCLUDE})
list(LENGTH _names _n)
message(STATUS "osk_shaders: ${_n} Cg programs (${_names})")
