# engine/magic host tests (Agent M1)
osk_add_test(test_magic magic_test.c LIBS osk_magic osk_save osk_combat osk_core)
if(UNIX AND NOT APPLE)
  target_link_libraries(test_magic PRIVATE m)
endif()
if(TARGET oskc_lib AND TARGET osk_actor AND TARGET osk_dialogue AND TARGET osk_hud AND TARGET osk_audio AND TARGET osk_fx)
  osk_add_test(test_magic_hands magic_hands_test.cpp
    ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/fx_art.c
    LIBS oskc_lib osk_actor osk_anim osk_dialogue osk_magic osk_inventory osk_game osk_combat osk_hud osk_audio osk_fx osk_save osk_asset osk_platform osk_core)
  target_include_directories(test_magic_hands PRIVATE ${OSK_ROOT}/tools/oskc)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_magic_hands PRIVATE m)
  endif()
endif()
