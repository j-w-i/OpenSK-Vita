# The game played on the real converted data (OpenSK-Vita-data), with the pad: dungeon, town, shops at night, quest lines.
# ctest -R test_ingame runs it, one scenario a test: each is a process of its own, so they can run side by side and one
# that crashes does not take the others with it. Labelled slow (host-fast leaves it out): it needs the data and takes
# minutes. Without data: SKIP, 0. scripts/ingame_parity_test.py is the same by hand, with a summary.
if(TARGET osk_ui AND TARGET osk_quest AND TARGET osk_dialogue AND TARGET osk_actor)
  add_executable(test_ingame_quests_parity test_ingame_quests_parity.cpp ingame_harness.cpp ingame_dungeon.cpp ingame_town.cpp ingame_whiterun.cpp ingame_quests.cpp ingame_mages.cpp ingame_combat.cpp ingame_character.cpp ingame_guild.cpp ingame_menus.cpp ingame_placed.cpp ingame_voices.cpp ingame_carriage.cpp ingame_orders.cpp ingame_ranged.cpp ingame_grab.cpp ingame_water.cpp ingame_horses.cpp ingame_werewolf.cpp ingame_vampire.cpp ingame_ways.cpp ingame_brawl.cpp ingame_disarm.cpp ingame_steps.cpp ingame_effects.cpp ingame_attacks.cpp ingame_finish.cpp ingame_alike.cpp ingame_rest.cpp ingame_gates.cpp ingame_visions.cpp ingame_arrival.cpp ingame_lessons.cpp ingame_gear.cpp ingame_pickup.cpp ingame_fines.cpp ingame_works.cpp ingame_eating.cpp ingame_falls.cpp ingame_cries.cpp ingame_bodies.cpp ingame_bucket.cpp ingame_strays.cpp ingame_grown.cpp ingame_beginning.cpp ingame_restoration.cpp ingame_roars.cpp ingame_letgo.cpp ingame_doors.cpp ingame_addons.cpp ingame_dungeon_things.cpp ingame_pursuit.cpp ingame_controls.cpp ingame_mannequin.cpp ingame_books.cpp ingame_stations.cpp ingame_forms.cpp ingame_weapons.cpp ingame_places.cpp ingame_ships.cpp ingame_lies.cpp ingame_trophies.cpp
    ${OSK_ROOT}/engine/app/app.c ${OSK_ROOT}/engine/app/app_saves.c ${OSK_ROOT}/engine/app/quality.c ${OSK_ROOT}/engine/app/imod.c ${OSK_ROOT}/engine/app/app_magic.c ${OSK_ROOT}/engine/app/app_physics.c ${OSK_ROOT}/engine/app/app_chargen.c ${OSK_ROOT}/engine/app/app_skills.c ${OSK_ROOT}/engine/app/mover_shadows.c ${OSK_ROOT}/engine/app/arrows.c ${OSK_ROOT}/engine/app/fx_art.c ${OSK_ROOT}/engine/app/strike_sounds.c ${OSK_ROOT}/engine/app/people.c ${OSK_ROOT}/third_party/shadowforge/sf_core.c)
  target_include_directories(test_ingame_quests_parity PRIVATE ${OSK_SHARED_INCLUDE} ${OSK_ROOT}/engine ${OSK_ROOT}/tools ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(test_ingame_quests_parity PRIVATE osk_ui osk_chargen osk_inventory osk_save osk_actor osk_anim osk_dialogue osk_quest osk_script osk_magic osk_game osk_combat osk_hud osk_env osk_audio osk_grass osk_fx osk_world osk_asset osk_platform osk_core)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_ingame_quests_parity PRIVATE m)
  endif()
  find_package(Python3 COMPONENTS Interpreter)
  foreach(scenario 1_barrow 2_riverwood 3_whiterun 4_lines 5_mages 6_combat 7_character 8_guild 9_menus 10_placed 11_voices 12_gate 13_ranged 14_grab 15_water 16_horses 17_stables 18_own_horse 19_carriage 20_orders 21_werewolf 22_disarm 23_steps 24_effects 27_vampire 28_ways 29_brawl 30_finish 33_alike 34_rest 35_gates 36_visions 37_more_visions 38_arrival 39_lessons 40_gear 41_pickup 42_fines 43_works 44_eating 45_falls 46_cries 47_bodies 48_bucket 49_strays 50_restoration 51_roars 52_letgo 53_doors 54_markers 55_grown 60_home 61_addons 62_dungeon_things 64_waits 65_turned 66_mannequins 67_pursuit 68_stations 69_books 70_controls 71_forms 72_beginning 76_far_ground 77_sailing 78_landings 80_two_weapons 81_attack_buttons 82_arms 83_hands_back 84_loops 85_charges 87_trophies) # (numbers may be missing)
    string(REGEX REPLACE "_.*" "" n ${scenario})
    if(Python3_Interpreter_FOUND) # (it also brings the record tables up to this checkout's version)
      add_test(NAME test_ingame_${scenario} COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/scripts/ingame_parity_test.py --exe $<TARGET_FILE:test_ingame_quests_parity> --scenario ${n})
    else()
      add_test(NAME test_ingame_${scenario} COMMAND test_ingame_quests_parity --scenario ${n})
    endif()
    set_tests_properties(test_ingame_${scenario} PROPERTIES LABELS "real_data;ingame;slow" TIMEOUT 6000)
  endforeach()
  # everything placed in the game: shown or not as the plugins and the quests say, at the start and as Discerning the Transmundane ends
  if(Python3_Interpreter_FOUND)
    add_test(NAME test_ingame_63_shown COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/scripts/shown_check.py --exe $<TARGET_FILE:test_ingame_quests_parity> --after 2D512.200)
    set_tests_properties(test_ingame_63_shown PROPERTIES LABELS "real_data;ingame;slow" TIMEOUT 6000)
  endif()
  # every place in the game: scripts/world_sweep.py (hours, so no test of its own; --only and --places make it short)
  get_target_property(ingame_src test_ingame_quests_parity SOURCES)
  list(FILTER ingame_src EXCLUDE REGEX "^(test_)?ingame_.*\\.cpp$")
  add_executable(world_sweep EXCLUDE_FROM_ALL world_sweep.cpp ingame_harness.cpp ${ingame_src})
  target_include_directories(world_sweep PRIVATE ${OSK_SHARED_INCLUDE} ${OSK_ROOT}/engine ${OSK_ROOT}/tools ${CMAKE_CURRENT_SOURCE_DIR})
  get_target_property(ingame_libs test_ingame_quests_parity LINK_LIBRARIES)
  target_link_libraries(world_sweep PRIVATE ${ingame_libs})
endif()

# The map, a lock and a book are there at once, in the busiest places and with the Vita's memory (osk-sim). Without data: SKIP.
if(TARGET osk-sim AND Python3_EXECUTABLE)
  add_test(NAME test_menu_load COMMAND ${Python3_EXECUTABLE} ${OSK_ROOT}/scripts/menu_load_test.py $<TARGET_FILE:osk-sim>)
  set_tests_properties(test_menu_load PROPERTIES LABELS "real_data;ingame" TIMEOUT 1200 SKIP_RETURN_CODE 77)
endif()
