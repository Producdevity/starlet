add_executable(starlet_pad_tests pad_tests.cpp)
target_link_libraries(starlet_pad_tests PRIVATE starlet::pad)
add_test(NAME starlet_pad COMMAND starlet_pad_tests)
set_tests_properties(starlet_pad PROPERTIES TIMEOUT 20)
