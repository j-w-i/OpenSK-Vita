# The game played on the real converted data (OpenSK-Vita-data), with the pad: dungeon, town, shops at night, quest lines.
# ctest -R test_ingame runs it, one scenario a test: each is a process of its own, so they can run side by side and one
# that crashes does not take the others with it. Labelled slow (host-fast leaves it out): it needs the data and takes
# minutes. Without data: SKIP, 0. scripts/ingame_parity_test.py is the same by hand, with a summary.
if(TARGET osk_ui AND TARGET osk_quest AND TARGET osk_dialogue AND TARGET osk_actor)
  add_executable(test_ingame_quests_parity test_ingame_quests_parity.cpp ingame_harness.cpp ingame_dungeon.cpp ingame_town.cpp ingame_whiterun.cpp ingame_quests.cpp ingame_mages.cpp
    ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/engine/app/bot_lines.c ${OSK_ROOT}/engine/app/orders.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c)
  target_include_directories(test_ingame_quests_parity PRIVATE ${OSK_SHARED_INCLUDE} ${OSK_ROOT}/engine ${OSK_ROOT}/tools ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(test_ingame_quests_parity PRIVATE osk_ui osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_ingame_quests_parity PRIVATE m)
  endif()
  find_package(Python3 COMPONENTS Interpreter)
  set(ingame_names barrow riverwood whiterun lines mages)
  foreach(n RANGE 1 5)
    math(EXPR i "${n} - 1")
    list(GET ingame_names ${i} what)
    if(Python3_Interpreter_FOUND) # (it also brings the record tables up to this checkout's version)
      add_test(NAME test_ingame_${n}_${what} COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/scripts/ingame_parity_test.py --exe $<TARGET_FILE:test_ingame_quests_parity> --scenario ${n})
    else()
      add_test(NAME test_ingame_${n}_${what} COMMAND test_ingame_quests_parity --scenario ${n})
    endif()
    set_tests_properties(test_ingame_${n}_${what} PROPERTIES LABELS "real_data;ingame;slow" TIMEOUT 6000)
  endforeach()
endif()
