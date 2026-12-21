# The whole app on synthetic paks with the player's pad alone: levers, pillars and their gates, a shop's door by day and by
# night, pressure plates, things that are hit. The records and scripts go through the real converters (oskc_lib).
if(TARGET oskc_lib AND TARGET osk_quest)
  osk_add_test(test_app_interact app_interact_test.cpp app_interact_records.cpp
    ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/engine/app/bot_lines.c ${OSK_ROOT}/engine/app/orders.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c
    LIBS osk_ui osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core oskc_lib)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_app_interact PRIVATE m)
  endif()
endif()
