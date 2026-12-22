# Engine modules. Each module owns its directory; dependency order matters.
osk_add_module(core     HOST_LIBS pthread m  VITA_LIBS SceKernelThreadMgr_stub SceKernelDmacMgr_stub m)
osk_add_module(platform DEPS osk_core
  VITA_LIBS SceCtrl_stub SceTouch_stub SceDisplay_stub SceSysmodule_stub SceAppUtil_stub ScePower_stub SceRtc_stub SceIofilemgr_stub SceLibKernel_stub)
osk_add_module(asset    DEPS osk_core osk_platform)
osk_add_module(world    DEPS osk_core osk_asset)
osk_add_module(grass    DEPS osk_core osk_asset)
osk_add_module(anim)
osk_add_module(script   DEPS osk_core)
osk_add_module(quest    DEPS osk_core osk_script osk_asset osk_game)
osk_add_module(combat   DEPS osk_core HOST_LIBS m VITA_LIBS m)
osk_add_module(hud      DEPS osk_core)
osk_add_module(game     DEPS osk_core osk_world osk_anim osk_combat)
# The rigid-body solver is the hot float loop of physics frames: -O3 and fast math (no NaN/inf
# reliance; fminf/fmaxf/sqrtf inline to VFP/NEON). Host builds use the same flags so tests see it.
set_source_files_properties(game/physics.c PROPERTIES COMPILE_OPTIONS "-O3;-ffast-math")
osk_add_module(inventory DEPS osk_core osk_asset osk_world osk_game) # I1: items, inventories, loot, world pickups
osk_add_module(fx       DEPS osk_core osk_asset osk_world HOST_LIBS m VITA_LIBS m) # T-PARTICLES
osk_add_module(magic    DEPS osk_core osk_combat osk_game osk_asset HOST_LIBS m VITA_LIBS m)
osk_add_module(actor    DEPS osk_core osk_platform osk_asset osk_anim osk_game HOST_LIBS m VITA_LIBS m)
osk_add_module(env      DEPS osk_core HOST_LIBS m VITA_LIBS m)
osk_add_module(audio    DEPS osk_core osk_platform VITA_LIBS SceAudio_stub HOST_LIBS m)
osk_add_module(dialogue DEPS osk_core osk_quest osk_script osk_audio)
osk_add_module(save     DEPS osk_core osk_platform)
osk_add_module(chargen  DEPS osk_core osk_asset HOST_LIBS m VITA_LIBS m) # T-CHARGEN: race menu data + player look
osk_add_module(swf      HOST_LIBS m VITA_LIBS m) # Skyrim's interface movies at run time
osk_add_module(ui       DEPS osk_core osk_asset osk_quest osk_save osk_inventory osk_chargen osk_hud osk_swf osk_game osk_fx)
# Save header build hash (informational): git hash prefix at configure time.
execute_process(COMMAND git rev-parse --short=8 HEAD WORKING_DIRECTORY ${OSK_ROOT}
  OUTPUT_VARIABLE OSK_GIT_HASH OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(TARGET osk_save AND OSK_GIT_HASH MATCHES "^[0-9a-f]+$")
  target_compile_definitions(osk_save PRIVATE OSK_SAVE_GIT_HASH=0x${OSK_GIT_HASH}u)
endif()
osk_add_module(gfx      VITA_ONLY DEPS osk_core osk_platform osk_asset
  VITA_LIBS SceGxm_stub SceDisplay_stub SceSysmem_stub SceProcessmgr_stub SceLibKernel_stub)
option(OSK_GXMCHECK "Computer build: osk-sim-gxm, the real renderer on a checking stand-in for SceGxm (gfx/gxmcheck/README.md)" OFF)
if(OSK_GXMCHECK AND NOT VITA)
  add_subdirectory(gfx/gxmcheck)
endif()
add_subdirectory(shaders)
if(VITA AND TARGET osk_gfx AND TARGET osk_shaders)
  get_target_property(_gfx_type osk_gfx TYPE)
  if(NOT _gfx_type STREQUAL "INTERFACE_LIBRARY")
    target_link_libraries(osk_gfx PUBLIC osk_shaders)
  endif()
endif()
if(VITA)
  # Raise hot CPU-bound modules from -O2 baseline to -O3 (strict IEEE float preserved; no -ffast-math).
  foreach(_hot_mod osk_core osk_asset osk_world osk_grass osk_anim osk_quest osk_combat osk_fx osk_actor osk_gfx)
    if(TARGET ${_hot_mod})
      get_target_property(_hot_type ${_hot_mod} TYPE)
      if(NOT _hot_type STREQUAL "INTERFACE_LIBRARY")
        target_compile_options(${_hot_mod} PRIVATE -O3)
      endif()
    endif()
  endforeach()
endif()
add_subdirectory(app)
