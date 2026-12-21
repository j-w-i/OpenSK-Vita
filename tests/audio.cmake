# Audio tests (owner H). The runtime test compiles engine/audio directly until engine/CMakeLists.txt
# defines the osk_audio module.
if(NOT TARGET osk_audio)
  file(GLOB audio_srcs CONFIGURE_DEPENDS ${OSK_ROOT}/engine/audio/*.c ${OSK_ROOT}/engine/audio/host/*.c)
  add_library(osk_audio STATIC ${audio_srcs})
  target_include_directories(osk_audio PUBLIC ${OSK_ROOT}/engine ${OSK_SHARED_INCLUDE})
  target_link_libraries(osk_audio PUBLIC osk_platform osk_core m)
endif()
osk_add_test(test_audio_runtime audio_runtime_test.c LIBS osk_audio)
osk_add_test(test_audio_soak audio_soak.c LIBS osk_audio)
if(TARGET oskc_lib)
  osk_add_test(test_audio_convert audio_convert_test.cpp LIBS oskc_lib)
  target_include_directories(test_audio_convert PRIVATE ${OSK_ROOT}/tools/oskc)
endif()
# Mixer cost measurement on the host (not a test): build/host/tests/audio_bench
add_executable(audio_bench audio_bench.c)
target_link_libraries(audio_bench PRIVATE osk_audio)
add_executable(audio_render audio_render.c)
target_link_libraries(audio_render PRIVATE osk_audio)
