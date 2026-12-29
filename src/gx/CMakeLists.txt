add_library(starlet_gx STATIC
    state.cpp
    decoder.cpp
    vertex.cpp
    vertex_stream.cpp
    line_point.cpp
    transform.cpp
    tev.cpp
    texture.cpp
    sampling.cpp
    indirect.cpp
    raster.cpp
    pixel.cpp
    efb_format.cpp
    depth.cpp
    efb_clear.cpp
    display_copy.cpp
    texture_copy.cpp
    draw.cpp
    direct.cpp
    fast_shader.cpp
    sync_stats.cpp
)
add_library(starlet::gx ALIAS starlet_gx)
if(STARLET_GX_TRACE)
    target_sources(starlet_gx PRIVATE trace/recorder.cpp trace/access.cpp)
    target_compile_definitions(starlet_gx PUBLIC STARLET_GX_TRACE=1)
endif()
target_include_directories(starlet_gx PUBLIC "${PROJECT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(starlet_gx PUBLIC cxx_std_17)
set_target_properties(starlet_gx PROPERTIES CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)
target_link_libraries(starlet_gx PUBLIC Threads::Threads)

# Only STARLET_GLES links the GL library, so host tests can supply their own GL functions.
find_path(STARLET_GLES_INCLUDE_DIR GLES3/gl31.h)
if(STARLET_GLES AND NOT STARLET_GLES_INCLUDE_DIR)
    message(FATAL_ERROR "STARLET_GLES requires OpenGL ES 3.1 headers (set STARLET_GLES_INCLUDE_DIR)")
endif()
if(STARLET_GLES_INCLUDE_DIR)
    add_library(starlet_gx_gles_objects OBJECT
        gles/renderer.cpp
        gles/clear_program.cpp
        gles/copy_renderer.cpp
        gles/copy_rules.cpp
        gles/copy_textures.cpp
        gles/culling.cpp
        gles/depth_readbacks.cpp
        gles/direct.cpp
        gles/display_copies.cpp
        gles/draw_preparation.cpp
        gles/efb_effects.cpp
        gles/efb_reader.cpp
        gles/efb_snapshots.cpp
        gles/efb_strip.cpp
        gles/efb_surfaces.cpp
        gles/fence.cpp
        gles/geometry_cache.cpp
        gles/materializer.cpp
        gles/memory_textures.cpp
        gles/gl_objects.cpp
        gles/gpu_traits.cpp
        gles/internal_shaders.cpp
        gles/line_point_setup.cpp
        gles/packet_renderer.cpp
        gles/presentation.cpp
        gles/program_builder.cpp
        gles/program_cache.cpp
        gles/program_linker.cpp
        gles/program_list.cpp
        gles/program_table.cpp
        gles/resident_copies.cpp
        gles/resident_copy.cpp
        gles/resident_ranges.cpp
        gles/segment.cpp
        gles/segment_renderer.cpp
        gles/state_planner.cpp
        gles/stream_cache.cpp
        gles/submission.cpp
        gles/texel_store.cpp
        gles/vertex_arrays.cpp
        gles/write_back_copier.cpp
        gles/write_backs.cpp
    )
    target_include_directories(starlet_gx_gles_objects PRIVATE "${STARLET_GLES_INCLUDE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(starlet_gx_gles_objects PUBLIC starlet_gx ${CMAKE_DL_LIBS})
endif()
if(STARLET_GLES)
    find_library(STARLET_GLES_LIBRARY GLESv2 REQUIRED)
    add_library(starlet_gx_gles STATIC)
    add_library(starlet::gx_gles ALIAS starlet_gx_gles)
    target_link_libraries(starlet_gx_gles PUBLIC starlet_gx_gles_objects "${STARLET_GLES_LIBRARY}")
endif()
