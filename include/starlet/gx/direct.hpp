#pragma once

#include "starlet/gx/draw.hpp"
#include "starlet/gx/fast_shader.hpp"
#include "starlet/gx/vertex_stream.hpp"

namespace starlet::gx {

// Derives plan_gles_draw's program and state from registers instead of snapshots; the renderer
// boundary section of docs/GX-model.md lists what it leaves out.

// exact: plan_gles_draw's arithmetic. fast: the fast_shader.hpp model with GL blending.
enum class DirectShading : std::uint8_t { exact, fast };

struct DirectProgramKey {
    std::array<std::uint32_t, 5> edges{};
    unsigned count = 0;
    std::uint64_t hash = 0;
    bool matches(const State&, const std::vector<std::uint32_t>&) const;
};
DirectProgramKey direct_program_key(const State&, const VertexLayout&, FramebufferFetch, DirectShading,
                                    std::uint8_t latched_normal = 0);

// Equal words always plan the same program; other registers reach the GPU as uniforms or state.
// latched_normal: 0, or latched_components of capture_transform_pipeline.
void direct_program_words(const State&, const VertexLayout&, FramebufferFetch, DirectShading, std::vector<std::uint32_t>&,
                          std::uint8_t latched_normal = 0);
// The program word that depends on the TEV colour registers. State::bp_state_revision does not track
// those, so compare this word beside it.
std::uint32_t direct_program_register_word(const State&, DirectShading);
// Appended to a program's words for its batched or instanced variant.
// How many words direct_program_words writes for fast shading.
inline constexpr std::size_t fast_program_words = 101;
inline constexpr std::uint32_t batched_program_word = 0xba7c4ed1u;
inline constexpr std::uint32_t instanced_program_word = 0x1a57a2c1u;
// Flags appended after batched_program_word when any is set.
// batched_zero_alpha: fragments that fail the alpha test get alpha 0 instead of being discarded.
// batched_vertex_fog: fog is computed per vertex; excludes range adjustment and Z textures.
inline constexpr std::uint32_t batched_zero_alpha = 1, batched_vertex_fog = 2, batched_options_mask = 3;
// Rebuilds a State and layout from fast-shading words, to plan a program before a draw needs it.
// False for other words, and for words with a latched normal when latched_normal is null.
bool direct_program_state(const std::vector<std::uint32_t>& words, State&, VertexLayout&,
                          std::uint8_t* latched_normal = nullptr);

// same_direct_program compares every field: add new ones there.
struct DirectProgram {
    TransformPipeline transform;
    TevPipeline tev;
    IndirectSnapshot indirect; // Its matrices are per draw.
    std::uint8_t maps = 0, mip_maps = 0;
    bool rgba6 = false, needs_fetch = false, early_depth = false, fast = false, constant_alpha = false;
    bool batched = false; // Fast only; see generate_transform_glsl.
    std::uint32_t batched_options = 0;
    std::uint8_t vertex_materials = 0; // Batched only: the result of transform_vertex_materials.
    bool instanced = false; // Fast only; see generate_transform_glsl.
    std::uint8_t affine = 0; // Fast coordinates with q == 1.
    std::uint8_t biased_maps = 0; // Fast only: maps sampled with uGxSamplerBias.
    std::uint8_t fog = 0; // Fast only: fog type | orthographic << 3 | range adjustment << 4.
    ZTextureProgram z_texture;
    PixelPlan pixel; // RGBA6 only.
    std::string vertex, fragment;
};
struct DirectProgramResult {
    DrawStatus status;
    std::shared_ptr<const DirectProgram> program;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// Whether one program can stand for the other in every draw.
bool same_direct_program(const DirectProgram&, const DirectProgram&);
DirectProgramResult plan_direct_program(const State&, const VertexLayout&, FramebufferFetch, DirectShading = DirectShading::exact,
                                        bool batched = false, std::uint8_t latched_normal = 0, bool instanced = false,
                                        std::uint32_t batched_options = 0);

struct DirectRasterState {
    GlesRasterPlan raster;
    std::array<std::uint32_t, 4> pixel_controls{};
    bool alpha_write = false;
    std::array<float, 3> constant_alpha{};
};
inline bool operator==(const DirectRasterState& a, const DirectRasterState& b) {
    return a.raster == b.raster && a.pixel_controls == b.pixel_controls && a.alpha_write == b.alpha_write &&
           a.constant_alpha == b.constant_alpha;
}
struct DirectTextureState {
    std::array<std::array<float, 2>, 16> coordinate_scale{}, image_size{};
    std::array<std::array<float, 4>, 4> indirect_scale{};
    std::array<std::array<float, 4>, 8> sampler_lod{};
    std::array<std::array<std::int32_t, 4>, 6> indirect_rows{};
    std::array<TextureDescriptor, 8> textures{}; // Valid for program.maps.
};
inline bool operator==(const DirectTextureState& a, const DirectTextureState& b) {
    return a.coordinate_scale == b.coordinate_scale && a.image_size == b.image_size && a.indirect_scale == b.indirect_scale &&
           a.sampler_lod == b.sampler_lod && a.indirect_rows == b.indirect_rows && a.textures == b.textures;
}
struct DirectDrawState : DirectRasterState, DirectTextureState {
    TevUniforms tev;
};
DrawStatus plan_direct_raster(const State&, const DirectProgram&, DirectRasterState&,
                              GuardBand = GuardBand::reject, FractionalViewport = FractionalViewport::reject);
DrawStatus plan_direct_textures(const State&, const DirectProgram&, TextureCmprModel, DirectTextureState&);
DrawStatus plan_direct_state(const State&, const DirectProgram&, TextureCmprModel, DirectDrawState&,
                             GuardBand = GuardBand::reject, FractionalViewport = FractionalViewport::reject);
// Whether batched_zero_alpha gives the same EFB as discarding: a fragment with alpha 0 blends to the
// destination itself, and neither depth nor alpha is written.
bool batched_zero_alpha_exact(const DirectProgram&, const DirectRasterState&);

} // namespace starlet::gx
