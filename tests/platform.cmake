osk_add_test(test_platform platform_test.c LIBS osk_platform osk_core)
osk_add_test(touch_areas_test touch_areas_test.c LIBS osk_platform osk_core)
osk_add_test(swipe_test swipe_test.c LIBS osk_ui osk_hud)
