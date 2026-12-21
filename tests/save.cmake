# Save system + menus (owner U1).
osk_add_test(test_save save_test.cpp LIBS osk_ui osk_save osk_quest osk_script osk_asset osk_platform osk_core)
osk_add_test(test_app_save app_save_test.cpp ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/engine/app/bot_lines.c ${OSK_ROOT}/engine/app/orders.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c
  LIBS osk_ui osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core)
if(UNIX AND NOT APPLE)
  target_link_libraries(test_app_save PRIVATE m)
endif()
# Real-data round trip (player/location/clock/weather/quests + corruption); skipped (77) without the converted paks.
if(TARGET osk-sim)
  add_test(NAME save_roundtrip_real COMMAND osk-sim --fast --save-test ${CMAKE_BINARY_DIR}/save_roundtrip_tmp/)
  set_tests_properties(save_roundtrip_real PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
