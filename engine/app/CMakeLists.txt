# Integration executables (owner: lead).
#   Vita: app.c + vita/*.c -> eboot/VPK (needs osk_gfx).   Host: app.c + host/*.c -> osk-sim (mock GPU).
set(app_common ${CMAKE_CURRENT_SOURCE_DIR}/app.c ${CMAKE_CURRENT_SOURCE_DIR}/app_saves.c ${CMAKE_CURRENT_SOURCE_DIR}/app_magic.c ${CMAKE_CURRENT_SOURCE_DIR}/app_script.c ${CMAKE_CURRENT_SOURCE_DIR}/data_check.c ${CMAKE_CURRENT_SOURCE_DIR}/version.c ${CMAKE_CURRENT_SOURCE_DIR}/app_physics.c ${CMAKE_CURRENT_SOURCE_DIR}/app_chargen.c ${CMAKE_CURRENT_SOURCE_DIR}/app_skills.c ${CMAKE_CURRENT_SOURCE_DIR}/mover_shadows.c ${CMAKE_CURRENT_SOURCE_DIR}/arrows.c ${CMAKE_CURRENT_SOURCE_DIR}/fx_art.c ${CMAKE_CURRENT_SOURCE_DIR}/strike_sounds.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c ${CMAKE_CURRENT_SOURCE_DIR}/people.c ${CMAKE_CURRENT_SOURCE_DIR}/route.c ${CMAKE_CURRENT_SOURCE_DIR}/quality.c ${CMAKE_CURRENT_SOURCE_DIR}/imod.c)
if(VITA)
  file(GLOB app_vita CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/vita/*.c)
  if(app_vita AND EXISTS ${OSK_ROOT}/engine/gfx/gfx.h)
    add_executable(osk ${app_common} ${app_vita})
    add_dependencies(osk osk_build_id)
    target_link_libraries(osk PRIVATE osk_ui osk_swf osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_gfx osk_platform osk_core m SceAvPlayer_stub SceAudio_stub SceAppMgr_stub SceNpTrophy_stub SceCommonDialog_stub)
    if(TARGET osk_shaders)
      target_link_libraries(osk PRIVATE osk_shaders)
    endif()
    # platform/file_list.h: while the game starts, one read of its folder answers what would each be a search through it
    target_link_options(osk PRIVATE -Wl,--wrap=sceIoOpen,--wrap=sceIoGetstat,--wrap=sceIoMkdir,--wrap=sceIoRmdir,--wrap=sceIoRemove,--wrap=sceIoRename)
    if(EXISTS $ENV{VITASDK}/arm-vita-eabi/include/taihen.h) # test runs over the USB cable (vita/usblink.c)
      target_compile_definitions(osk PRIVATE OSK_USB_LINK=1)
      target_link_libraries(osk PRIVATE taihen_stub_weak SceKernelModulemgr_stub)
    endif()
    set(VITA_APP_NAME "OpenSK Vita")
    set(VITA_TITLEID "OSKV00001")
    set(OSK_APP_VERSION "00.01" CACHE STRING "app version in param.sfo (NN.NN)")
    set(VITA_VERSION "${OSK_APP_VERSION}")
    # Extended user memory (~365 MiB on retail per MoreMem-Vita; 363 MiB in Vita3K). Agent C.
    set(VITA_MKSFOEX_FLAGS "" CACHE STRING "vita-mksfoex flags")
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")
    vita_create_self(eboot.bin osk UNSAFE)
    # LiveArea art: 8-bit palette PNGs, the only kind the installer takes; bg0.png has the version in its corner
    set(SCE_SYS "${CMAKE_CURRENT_SOURCE_DIR}/sce_sys")
    vita_create_vpk(OpenSKVita.vpk ${VITA_TITLEID} eboot.bin
      VERSION ${VITA_VERSION} NAME ${VITA_APP_NAME}
      FILE ${SCE_SYS}/icon0.png sce_sys/icon0.png
           ${SCE_SYS}/livearea/contents/bg0.png sce_sys/livearea/contents/bg0.png
           ${SCE_SYS}/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
           ${SCE_SYS}/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
           ${SCE_SYS}/trophy/OSKV00001_00/TROPHY.TRP sce_sys/trophy/OSKV00001_00/TROPHY.TRP) # scripts/trophy_set
  endif()
else()
  # T-E6: host/vcache_stats.cpp (OSK_VCACHE_STATS=out.json) simulates post-transform caches with meshoptimizer.
  file(GLOB app_meshopt CONFIGURE_DEPENDS ${OSK_ROOT}/third_party/meshoptimizer/src/*.cpp)
  add_executable(osk-sim ${app_common} ${CMAKE_CURRENT_SOURCE_DIR}/host/main_host.c ${CMAKE_CURRENT_SOURCE_DIR}/host/soak.c
    ${CMAKE_CURRENT_SOURCE_DIR}/host/side_player.c ${CMAKE_CURRENT_SOURCE_DIR}/host/side_craft.c ${CMAKE_CURRENT_SOURCE_DIR}/host/side_puzzle.c ${CMAKE_CURRENT_SOURCE_DIR}/host/side_thief.c ${OSK_ROOT}/bench/script/setters.c ${OSK_ROOT}/bench/script/navpath.c ${CMAKE_CURRENT_SOURCE_DIR}/host/reach.c ${CMAKE_CURRENT_SOURCE_DIR}/host/pace.c ${CMAKE_CURRENT_SOURCE_DIR}/host/facts.c ${CMAKE_CURRENT_SOURCE_DIR}/host/mock_submit.c
    ${CMAKE_CURRENT_SOURCE_DIR}/host/occ_oracle.c ${CMAKE_CURRENT_SOURCE_DIR}/host/holes.c ${CMAKE_CURRENT_SOURCE_DIR}/host/gpu_pools.c ${OSK_ROOT}/engine/gfx/gfx_alloc.c
    ${OSK_ROOT}/engine/gfx/gfx_cpuskin.c ${CMAKE_CURRENT_SOURCE_DIR}/host/vcache_stats.cpp ${CMAKE_CURRENT_SOURCE_DIR}/host/offview_stats.c ${CMAKE_CURRENT_SOURCE_DIR}/host/ui_shots.cpp ${app_meshopt})
  target_include_directories(osk-sim PRIVATE ${OSK_ROOT}/bench/script ${OSK_ROOT}/engine/quest ${OSK_ROOT}/third_party/meshoptimizer/src ${OSK_ROOT}/tools ${OSK_ROOT}/tools/oskc)
  find_package(ZLIB REQUIRED)
  target_link_libraries(osk-sim PRIVATE ZLIB::ZLIB)
  add_dependencies(osk-sim osk_build_id)
  target_link_libraries(osk-sim PRIVATE osk_ui osk_swf osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core m)
  if(OSK_GXMCHECK) # the same program with the real renderer on a checking SceGxm (engine/gfx/gxmcheck)
    get_target_property(_sim_src osk-sim SOURCES)
    get_target_property(_sim_inc osk-sim INCLUDE_DIRECTORIES)
    get_target_property(_sim_lib osk-sim LINK_LIBRARIES)
    add_executable(osk-sim-gxm ${_sim_src} ${OSK_ROOT}/engine/gfx/gxmcheck/gxc_sim.c)
    target_include_directories(osk-sim-gxm PRIVATE ${_sim_inc})
    target_compile_definitions(osk-sim-gxm PRIVATE OSK_GXMCHECK=1)
    target_link_libraries(osk-sim-gxm PRIVATE osk_gxmcheck ${_sim_lib})
    add_dependencies(osk-sim-gxm osk_build_id)
  endif()
endif()
