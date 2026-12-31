# Offline compiler (tools/oskc) tests that go with the record contracts. Synthetic records only.
if(TARGET oskc_lib)
  osk_add_test(test_oskc_subrecord_parity ${CMAKE_CURRENT_SOURCE_DIR}/oskc_subrecord_parity_test.cpp LIBS oskc_lib)
  target_include_directories(test_oskc_subrecord_parity PRIVATE ${OSK_ROOT}/tools/oskc)
  osk_add_test(test_oskc_writing ${CMAKE_CURRENT_SOURCE_DIR}/oskc_writing_test.cpp LIBS oskc_lib)
  target_include_directories(test_oskc_writing PRIVATE ${OSK_ROOT}/tools/oskc)
endif()
