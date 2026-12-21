# Voices from archive to PCM (issues #6 / #7) and the prop clip tables of doors.osk. Synthetic data only.
if(TARGET oskc_lib)
  osk_add_test(test_oskc_audio_fuz oskc_audio_fuz_test.cpp LIBS oskc_lib)
  target_include_directories(test_oskc_audio_fuz PRIVATE ${OSK_ROOT}/tools/oskc)
  osk_add_test(test_oskc_prop_clips oskc_prop_clips_test.cpp LIBS oskc_lib)
  target_include_directories(test_oskc_prop_clips PRIVATE ${OSK_ROOT}/tools/oskc)
  # The nine languages' tables, archives and menu words.
  osk_add_test(test_oskc_text oskc_text_test.cpp LIBS oskc_lib)
  target_include_directories(test_oskc_text PRIVATE ${OSK_ROOT}/tools/oskc)
endif()
