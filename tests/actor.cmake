# F3: actor tables converter (synthetic) + engine/actor runtime against converted data (skips without data).
if(TARGET oskc_lib)
  osk_add_test(oskc_actor_test ${CMAKE_CURRENT_SOURCE_DIR}/oskc_actor_test.cpp LIBS oskc_lib)
endif()
if(TARGET osk_actor)
  find_package(ZLIB REQUIRED)
  osk_add_test(test_actor_data ${CMAKE_CURRENT_SOURCE_DIR}/actor_data_test.cpp LIBS osk_actor osk_game osk_asset osk_platform osk_core ZLIB::ZLIB)
  target_compile_options(test_actor_data PRIVATE -O2)
endif()
# F4: PACK/ASCH/ADOR/ATTA converter + engine/actor/schedule.c runtime logic over the converted synthetic tables.
if(TARGET oskc_lib)
  osk_add_test(oskc_package_test ${CMAKE_CURRENT_SOURCE_DIR}/oskc_package_test.cpp ${OSK_ROOT}/engine/actor/schedule.c LIBS oskc_lib)
endif()
# F5: engine/actor/nav (navmesh A* + funnel + furniture queries): synthetic payload + navmesh.osk (skips without data).
if(TARGET osk_actor)
  osk_add_test(test_actor_nav ${CMAKE_CURRENT_SOURCE_DIR}/actor_nav_test.cpp LIBS osk_actor osk_asset osk_platform osk_core)
  target_compile_options(test_actor_nav PRIVATE -O2)
  if(TARGET osk-navroute)
    add_dependencies(test_actor_nav osk-navroute)
    target_compile_definitions(test_actor_nav PRIVATE OSK_NAVROUTE_EXE="$<TARGET_FILE:osk-navroute>")
  endif()
endif()
# Ragdolls (engine/game/ragdoll.c) on a synthetic body: ground contact, momentum, blows, friction, walls, cost.
osk_add_test(test_actor_ragdoll ${CMAKE_CURRENT_SOURCE_DIR}/actor_ragdoll_test.c ${OSK_ROOT}/engine/game/ragdoll.c LIBS osk_game osk_anim osk_platform osk_core)
if(UNIX AND NOT APPLE)
  target_link_libraries(test_actor_ragdoll PRIVATE m)
endif()
# Issue #10: schedule condition / target hooks, multi-hop door routing, off-screen travel time (hand-built tables).
osk_add_test(test_actor_sched ${CMAKE_CURRENT_SOURCE_DIR}/actor_sched_test.cpp ${OSK_ROOT}/engine/actor/schedule.c LIBS osk_core)
# Racial stats for actors / the player (engine/chargen osk_chargen_race_stats) and the NAM9 slider table's shape.
if(TARGET osk_chargen)
  osk_add_test(test_actor_race_stats ${CMAKE_CURRENT_SOURCE_DIR}/actor_race_stats_test.cpp LIBS osk_chargen osk_asset osk_platform osk_core)
endif()
# Issue #16: AnimObjects in an actor's hands, sneaking, what a helmet hides (engine/actor/actor.c included by the test).
if(TARGET osk_actor)
  osk_add_test(test_actor_props ${CMAKE_CURRENT_SOURCE_DIR}/actor_props_test.c LIBS osk_actor)
  osk_add_test(test_actor_shutdown ${CMAKE_CURRENT_SOURCE_DIR}/actor_shutdown_test.cpp LIBS osk_actor osk_game osk_asset osk_platform osk_core)
endif()
osk_add_test(test_actor_body_clips ${CMAKE_CURRENT_SOURCE_DIR}/body_clips_test.cpp ${OSK_ROOT}/engine/actor/body_clips.c LIBS osk_asset osk_platform osk_core)
