# engine/gfx host tests (owner: Agent A). The renderer itself is Vita-only; these cover its portable parts.
osk_add_test(test_gfx_alloc ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_alloc.c ${OSK_ROOT}/engine/gfx/gfx_alloc.c)
osk_add_test(test_gfx_texlayout ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_texlayout.cpp)
# Generates the bench test pak and validates every payload against the contracts.
add_executable(test_gfx_testpak ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_testpak.cpp)
target_include_directories(test_gfx_testpak PRIVATE ${OSK_SHARED_INCLUDE} ${OSK_ROOT}/engine ${OSK_ROOT}/tools)
add_test(NAME test_gfx_testpak
  COMMAND sh -c "\"$1\" \"$3\" && \"$2\" \"$3\"" sh $<TARGET_FILE:gen_test_pak> $<TARGET_FILE:test_gfx_testpak>
          ${CMAKE_CURRENT_BINARY_DIR}/gfx_test.osk)
osk_add_test(test_gfx_matpool ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_matpool.c ${OSK_ROOT}/engine/gfx/gfx_matpool.c)
osk_add_test(test_gfx_drawblock ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_drawblock.c)
osk_add_test(test_gfx_governor ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_governor.c)
osk_add_test(test_gfx_unseen ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_unseen.c) # cloud banks behind mountains
osk_add_test(test_gfx_cutout ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_cutout.c) # clothes with a torn hem: which triangles have holes
osk_add_test(test_gfx_actorshade ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_actorshade.c)
osk_add_test(test_gfx_lodcut ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_lodcut.c) # T-LODHOLE
osk_add_test(test_gfx_lodranges ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_lodranges.c) # T-LODRANGE
# These exhaustive invariants must remain active in release HOST builds.
target_compile_options(test_gfx_lodranges PRIVATE -UNDEBUG)
osk_add_test(test_gfx_cpuskin ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_cpuskin.c ${OSK_ROOT}/engine/gfx/gfx_cpuskin.c) # T-NEON
osk_add_test(test_gfx_lightset ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_lightset.c) # T-LIGHTSETS
osk_add_test(test_gfx_luma ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_luma.c) # eye adaptation: what the pictures measure
osk_add_test(test_fx_ptc_budget ${CMAKE_CURRENT_SOURCE_DIR}/fx_test_ptc_budget.c) # particle fill budget follows the GPU headroom
osk_add_test(test_light_slots light_slots_test.cpp) # T-LIGHTFADE
osk_add_test(test_gfx_sort ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_sort.c)
osk_add_test(test_gfx_shadowjitter ${CMAKE_CURRENT_SOURCE_DIR}/gfx_test_shadowjitter.c) # tree-shadow jitter / spin rebuilds (MQ101 cart)
osk_add_test(test_actor_lights ${CMAKE_CURRENT_SOURCE_DIR}/actor_lights_test.c) # every actor program has one with lamps
target_include_directories(test_actor_lights PRIVATE ${OSK_ROOT}/engine/shaders)
