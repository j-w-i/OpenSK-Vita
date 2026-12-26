# Host tests for engine/asset (owner D).
osk_add_test(test_asset_pak_stream asset_pak_stream_test.cpp LIBS osk_asset)
osk_add_test(test_asset_resource asset_resource_test.cpp LIBS osk_asset)
osk_add_test(test_asset_lowk asset_lowk_test.cpp LIBS osk_asset)
osk_add_test(test_asset_mesh_runs mesh_runs_test.cpp LIBS osk_asset)
# the wheels of the prisoners' cart, taken apart and turned
osk_add_test(test_asset_cart_wheels cart_wheels_test.cpp LIBS osk_asset)
osk_add_test(test_asset_fx_trim fx_trim_test.cpp LIBS osk_asset)
osk_add_test(test_asset_skin_view skin_view_test.cpp LIBS osk_asset)
# T-ALPHA: atsolid.osk sidecar -> OSK_MAT_AT_SOLID hint
osk_add_test(test_asset_atsolid asset_atsolid_test.cpp LIBS osk_asset)
# T-S1: texture mip-tail sidecar builder (oskc) + residency runtime + draw gate
if(TARGET oskc_lib)
  osk_add_test(test_asset_textail asset_textail_test.cpp LIBS osk_asset oskc_lib)
endif()
# T-R2: osk-pakorder (access-order pak re-layout) on a synthetic slice
if(TARGET osk-pakorder)
  add_executable(test_asset_pakorder asset_pakorder_test.cpp)
  target_include_directories(test_asset_pakorder PRIVATE ${OSK_SHARED_INCLUDE} ${OSK_ROOT}/engine ${OSK_ROOT}/tools ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(test_asset_pakorder PRIVATE osk_asset)
  add_dependencies(test_asset_pakorder osk-pakorder)
  add_test(NAME test_asset_pakorder COMMAND test_asset_pakorder $<TARGET_FILE:osk-pakorder>)
endif()
# T-ACTORLOD: actorlod.osk sidecar (osk/actorlod.h): checks, level selection, residency, osk-actorlod on a synthetic figure
if(TARGET osk-actorlod)
  add_executable(test_asset_actorlod asset_actorlod_test.cpp)
  target_include_directories(test_asset_actorlod PRIVATE ${OSK_SHARED_INCLUDE} ${OSK_ROOT}/engine ${OSK_ROOT}/tools ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(test_asset_actorlod PRIVATE osk_asset)
  add_dependencies(test_asset_actorlod osk-actorlod)
  add_test(NAME test_asset_actorlod COMMAND test_asset_actorlod $<TARGET_FILE:osk-actorlod>)
endif()
# T-LODSNOW: lodsnow.osk -> object-LOD normals + snow marks
osk_add_test(test_asset_lodsnow asset_lodsnow_test.cpp LIBS osk_asset)
