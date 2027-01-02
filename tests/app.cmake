# Host integration test for the app layer on synthetic paks (R1: static collision, OSKX, doors, lights, rooms).
osk_add_test(test_app_world app_world_test.cpp ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c
  LIBS osk_ui osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core)
if(UNIX AND NOT APPLE)
  target_link_libraries(test_app_world PRIVATE m)
endif()
# T-S1: real-slice streaming readiness (HOST, simulated memory card): zero white-fallback draws flying into Riverwood,
# reports time to scene complete. ~25 s (paced to 30 Hz). Skipped (77) without the converted paks.
find_package(Python3 COMPONENTS Interpreter)
if(TARGET osk-sim AND Python3_Interpreter_FOUND)
  add_test(NAME stream_readiness_real
    COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/tests/stream_readiness_test.py $<TARGET_FILE:osk-sim>
            ${OSK_ROOT}/bench/routes/riverwood_approach.route ${CMAKE_BINARY_DIR}/stream_readiness_tmp)
  set_tests_properties(stream_readiness_real PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS "slow;real_data")
endif()
# T-P4: no synchronous game-thread file read after init on the walk, flythrough and interior routes (HOST, memory-card
# storage model, paced, ~40 s; every frame from route start counts). Skipped (77) without the converted paks.
if(TARGET osk-sim AND Python3_Interpreter_FOUND)
  add_test(NAME sync_io_real
    COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/tests/sync_io_test.py $<TARGET_FILE:osk-sim>
            ${OSK_ROOT}/bench/routes ${CMAKE_BINARY_DIR}/sync_io_tmp)
  set_tests_properties(sync_io_real PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS "slow;real_data")
endif()
# Survival Mode played in the whole game (~10 s). Skipped (77) without paks that have the plugin: OSK_SURVIVAL_DATA, else OSK_DATA.
if(TARGET osk-sim AND Python3_Interpreter_FOUND)
  add_test(NAME test_survival COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/tests/survival_test.py $<TARGET_FILE:osk-sim>)
  set_tests_properties(test_survival PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 LABELS "fast;real_data")
endif()
# T-M3 quality profiles: presets (m1 = engine defaults), key=value overrides, fallbacks.
osk_add_test(test_app_quality app_quality_test.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c LIBS osk_grass osk_world osk_asset osk_platform osk_core)
osk_add_test(test_data_check data_check_test.c ${OSK_ROOT}/engine/app/data_check.c LIBS osk_core)
