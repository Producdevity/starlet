# The audio DSP at the mailbox level. The recorder builds on every host.
add_library(starlet_dsp_recording STATIC recording.cpp)
add_library(starlet::dsp_recording ALIAS starlet_dsp_recording)
target_include_directories(starlet_dsp_recording PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(starlet_dsp_recording PUBLIC cxx_std_17)
set_target_properties(starlet_dsp_recording PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
