# Bleak Falls Barrow (and other Nordic ruins) played through by the whole app on the real converted data, with the pad alone.
# Skips (exit 77) where there is no ~/OpenSK-Vita-data (or $OSK_REAL_DATA).
if(TARGET osk_quest)
  osk_add_test(test_bleak_falls_live test_bleak_falls_live.cpp
    ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/engine/app/bot_lines.c ${OSK_ROOT}/engine/app/orders.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c
    LIBS osk_ui osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core)
  set_tests_properties(test_bleak_falls_live PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_bleak_falls_live PRIVATE m)
  endif()
endif()

# A long session keeps its static collision: the mesh table, built with 1024 slots here, is reclaimed (real data).
if(TARGET osk_quest)
  osk_add_test(test_scol_long_session test_scol_long_session.cpp
    ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/engine/app/bot_lines.c ${OSK_ROOT}/engine/app/orders.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c
    LIBS osk_ui osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core)
  target_compile_definitions(test_scol_long_session PRIVATE SCOL_TABLE=1024u SCOL_TABLE_TEST=1024u)
  set_tests_properties(test_scol_long_session PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_scol_long_session PRIVATE m)
  endif()
endif()
