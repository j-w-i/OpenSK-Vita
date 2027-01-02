# Host tests for engine/world (owner D).
osk_add_test(test_world_cull world_cull_test.cpp LIBS osk_world osk_asset)
osk_add_test(test_world_stream world_stream_test.cpp LIBS osk_world osk_asset)
osk_add_test(test_world_rooms world_rooms_test.cpp LIBS osk_world osk_asset)
# Q3: three-state external ref enable state (world_enable.c) on a synthetic cell
osk_add_test(test_world_enable world_enable_test.c LIBS osk_world osk_asset)
# The seams between quadrants of land where the converter left a texture out (land_seams.h)
osk_add_test(test_land_seams land_seams_test.c LIBS osk_world)
# T-L1: distant LOD selection invariants (world/lod_select.h): exact tiling, nothing above L4 over loaded cells
osk_add_test(test_world_lod_select world_lod_select_test.c LIBS osk_world)
# T-O1: occlusion buffer exactness + offline occluder box builder (synthetic meshes)
if(TARGET oskc_lib)
  osk_add_test(test_occlusion occlusion_test.cpp LIBS oskc_lib osk_world osk_core)
  target_include_directories(test_occlusion PRIVATE ${OSK_ROOT}/tools/oskc)
endif()
# External emittance table (osk/emittance.h): XEMI window glows follow the time of day
osk_add_test(test_world_emit world_emit_test.c LIBS osk_world)
osk_add_test(test_world_clouds world_clouds_test.c LIBS osk_world)
osk_add_test(test_world_snow world_snow_test.c LIBS osk_world)
# Terrain converter parity: checkerboard diagonals + raw linear layer sum (tools/oskc/terrain_convert.cpp)
if(TARGET oskc_lib)
  osk_add_test(test_terrain_convert terrain_convert_test.cpp LIBS oskc_lib)
  target_include_directories(test_terrain_convert PRIVATE ${OSK_ROOT}/tools/oskc)
endif()
# Macro sun map: teleport / time-skip rebuilds complete (1 -> 2 -> 0) and commit instead of looping
osk_add_test(test_world_sunmap world_sunmap_test.c LIBS osk_world)
# Particles fed by the world: ribbon slab overflow (guarded frame allocator), menu fade alpha, menu init without world cells.
# The test supplies its own osk_frame_* (guard bands), so core/frame.c is not linked.
osk_add_test(test_world_fx_particles world_fx_particles_test.cpp LIBS osk_fx osk_asset osk_platform osk_core)
# Tree LOD: disabled TREE refs (script state / resolved initial state) built as zero-area quads (world_landscape.c)
osk_add_test(test_world_treelod world_treelod_test.cpp LIBS osk_world osk_asset)
# Grass rules that read the world (water height rule, colour range, hoisted per-group z range); includes grass.c itself
osk_add_test(test_world_grass world_grass_test.c LIBS osk_world osk_asset osk_platform osk_core)
# T-CORE3 occluder choice: the best 256 candidates of all submitted objects (occ_async.c included for pick_top)
osk_add_test(test_world_occ_async world_occ_async_test.c LIBS osk_world osk_asset osk_platform osk_core)
# T-NEON2: NEON clip outcodes == scalar (occ_neon.c included)
osk_add_test(test_world_occ_neon_outcode world_occ_neon_outcode_test.c LIBS osk_world osk_asset osk_platform osk_core)

# osk-ragdoll body shapes: transform shapes applied, every list shape child (tools/oskc/main_ragdoll.cpp)
if(TARGET oskc_lib)
  osk_add_test(test_oskc_ragdoll oskc_ragdoll_test.cpp LIBS oskc_lib)
  osk_add_test(test_tails tails_test.cpp LIBS oskc_lib osk_game osk_anim osk_asset osk_platform osk_core) # the beast races' tails
endif()
# osk-physics fixed_refs: base-form VMADs, havokOn* props not baked fixed (tools/oskc/main_physics.cpp)
if(TARGET oskc_lib)
  osk_add_test(test_oskc_physics_vmad oskc_physics_vmad_test.cpp LIBS oskc_lib)
endif()
# Issue #16: set pieces (the keep's hallway that falls in): drawn before, during and after
osk_add_test(test_world_pieces world_pieces_test.c LIBS osk_world)
# Props: animation of placed references, their collision, TranslateTo, ray picking (world_prop.h) in a streamed cell
osk_add_test(test_world_prop_anim test_world_prop_anim.cpp LIBS osk_game osk_world osk_asset)
osk_add_test(test_idle_motion idle_motion_test.cpp LIBS osk_core)
