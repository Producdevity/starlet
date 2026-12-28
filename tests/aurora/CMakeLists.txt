add_executable(starlet_aurora_texture_convert_tests texture_convert_tests.cpp
               "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend/texture_convert.cpp")
target_include_directories(starlet_aurora_texture_convert_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend")
target_link_libraries(starlet_aurora_texture_convert_tests PRIVATE starlet_gx)
add_test(NAME starlet_aurora_texture_convert COMMAND starlet_aurora_texture_convert_tests)

add_executable(starlet_aurora_texture_writes_tests texture_writes_tests.cpp)
target_compile_features(starlet_aurora_texture_writes_tests PRIVATE cxx_std_17)
target_include_directories(starlet_aurora_texture_writes_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend"
                           "${PROJECT_SOURCE_DIR}/include")
add_test(NAME starlet_aurora_texture_writes COMMAND starlet_aurora_texture_writes_tests)

add_executable(starlet_aurora_memory_mirror_tests memory_mirror_tests.cpp)
target_compile_features(starlet_aurora_memory_mirror_tests PRIVATE cxx_std_17)
target_include_directories(starlet_aurora_memory_mirror_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend"
                           "${PROJECT_SOURCE_DIR}/include")
find_package(Threads REQUIRED)
target_link_libraries(starlet_aurora_memory_mirror_tests PRIVATE Threads::Threads)
add_test(NAME starlet_aurora_memory_mirror COMMAND starlet_aurora_memory_mirror_tests)

add_executable(starlet_aurora_frame_dropper_tests frame_dropper_tests.cpp)
target_compile_features(starlet_aurora_frame_dropper_tests PRIVATE cxx_std_17)
target_include_directories(starlet_aurora_frame_dropper_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend")
add_test(NAME starlet_aurora_frame_dropper COMMAND starlet_aurora_frame_dropper_tests)

add_executable(starlet_aurora_task_thread_tests task_thread_tests.cpp)
target_compile_features(starlet_aurora_task_thread_tests PRIVATE cxx_std_17)
target_include_directories(starlet_aurora_task_thread_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend")
target_link_libraries(starlet_aurora_task_thread_tests PRIVATE Threads::Threads)
add_test(NAME starlet_aurora_task_thread COMMAND starlet_aurora_task_thread_tests)

foreach(tree 3227d76 5794daa)
  set(target starlet_aurora_named_memory_${tree}_tests)
  add_executable(${target} named_memory_tests.cpp)
  target_compile_features(${target} PRIVATE cxx_std_17)
  target_include_directories(${target} PRIVATE
                             "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend"
                             "${CMAKE_CURRENT_SOURCE_DIR}/stub")
  add_test(NAME starlet_aurora_named_memory_${tree} COMMAND ${target})
endforeach()
target_compile_definitions(starlet_aurora_named_memory_5794daa_tests PRIVATE STUB_AURORA_5794DAA)

add_executable(starlet_aurora_host_memory_tests host_memory_tests.cpp
               "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend/host_memory.cpp")
target_include_directories(starlet_aurora_host_memory_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend"
                           "${CMAKE_CURRENT_SOURCE_DIR}/stub")
target_link_libraries(starlet_aurora_host_memory_tests PRIVATE starlet_gx)
add_test(NAME starlet_aurora_host_memory COMMAND starlet_aurora_host_memory_tests)

add_executable(starlet_aurora_direct_limits_tests direct_limits_tests.cpp)
target_include_directories(starlet_aurora_direct_limits_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend")
target_link_libraries(starlet_aurora_direct_limits_tests PRIVATE starlet_gx)
add_test(NAME starlet_aurora_direct_limits COMMAND starlet_aurora_direct_limits_tests)

add_executable(starlet_aurora_ui_blur_tests ui_blur_tests.cpp)
target_compile_features(starlet_aurora_ui_blur_tests PRIVATE cxx_std_17)
target_include_directories(starlet_aurora_ui_blur_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend")
add_test(NAME starlet_aurora_ui_blur COMMAND starlet_aurora_ui_blur_tests)

add_executable(starlet_aurora_rmlui_recording_tests rmlui_recording_tests.cpp
               "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend/rmlui_recording.cpp")
target_compile_features(starlet_aurora_rmlui_recording_tests PRIVATE cxx_std_17)
target_include_directories(starlet_aurora_rmlui_recording_tests PRIVATE
                           "${PROJECT_SOURCE_DIR}/integrations/aurora/starlet_backend")
add_test(NAME starlet_aurora_rmlui_recording COMMAND starlet_aurora_rmlui_recording_tests)
