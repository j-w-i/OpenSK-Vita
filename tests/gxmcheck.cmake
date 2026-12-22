# The checking stand-in for SceGxm (engine/gfx/gxmcheck), only with -DOSK_GXMCHECK=ON: it needs VitaSDK's headers.
if(TARGET osk_gxmcheck)
  osk_add_test(test_gxmcheck_scene ${CMAKE_CURRENT_SOURCE_DIR}/gxmcheck_scene_test.c LIBS osk_gxmcheck)
  osk_add_test(test_gxmcheck ${CMAKE_CURRENT_SOURCE_DIR}/gxmcheck_test.c LIBS osk_gxmcheck)
endif()
