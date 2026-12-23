#pragma once

#include "starlet/gx/depth.hpp"
#include "starlet/gx/raster.hpp"
#include "starlet/gx/pixel.hpp"
#include "starlet/gx/tev.hpp"
#include "starlet/gx/indirect.hpp"
#include "starlet/gx/sampling.hpp"
#include "starlet/gx/texture.hpp"
#include "starlet/gx/transform.hpp"

namespace starlet::gx {

struct DrawLimits {
    VertexLimits vertices;
    TextureLimits textures;
    std::size_t max_retained_bytes = 32 * 1024 * 1024;
};
struct DrawPacket {
    std::shared_ptr<const VertexSnapshot> vertices;
    std::shared_ptr<const TransformSnapshot> transform;
    std::shared_ptr<const TevMaterial> tev;
    std::shared_ptr<const IndirectSnapshot> indirect;
    std::shared_ptr<const RasterSnapshot> raster;
    std::shared_ptr<const PixelSnapshot> pixel;
    std::array<std::shared_ptr<const TextureSnapshot>, 8> textures{};
    std::uint8_t texture_mask = 0;
    std::size_t retained_bytes = 0;
};
enum class DrawError { none, vertices, transform, tev, raster, texture, missing_input, storage_limit, unsupported_state, guard_band };
struct DrawStatus {
    DrawError error = DrawError::none;
    std::string message;
    explicit operator bool() const { return error == DrawError::none; }
};
struct DrawCapture {
    DrawStatus status;
    std::shared_ptr<const DrawPacket> packet;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// Copies everything the draw needs; the source bytes must not change during the call.
// max_retained_bytes bounds the packet alone, without temporary storage.
DrawCapture capture_draw(const State&, const Draw&, MemoryReader&, DrawLimits = {},
                         TextureCmprModel = TextureCmprModel::reject_unverified, TextureCache* = nullptr);
DrawCapture capture_draw(const State&, const Draw&, MemoryReader&, DrawLimits,
                         TextureCmprModel, TextureCache*, VertexCache*);

enum class FramebufferFetch { none, arm, ext };
struct GlesDrawPipeline {
    GlesRasterPlan raster;
    std::array<std::array<float, 2>, 16> coordinate_scale{}, image_size{};
    std::array<std::array<float, 4>, 4> indirect_scale{};
    std::array<std::array<float, 4>, 8> sampler_lod{};
    std::vector<std::uint8_t> key;
    std::string vertex, fragment;
    std::array<std::uint32_t,4> pixel_controls{};
    bool rgba6_copy = false, full_replacement = false, alpha_write = false;
    bool discarded = false; // Wholly outside the scissored viewport: nothing to draw.
};
struct GlesDrawResult {
    DrawStatus status;
    GlesDrawPipeline pipeline;
    explicit operator bool() const { return static_cast<bool>(status); }
};
// Plans the exact model for triangles; docs/GX-model.md lists what it supports, the rest are errors.
// Without include_source only the shader text is left out.
GlesDrawResult plan_gles_draw(const DrawPacket&, FramebufferFetch = FramebufferFetch::none, bool include_source = true);
// The fragment shader of plan_gles_draw and of plan_direct_program's exact shading. rgba6: the pixel plan
// for RGBA6 output, null for RGB8. efb_height: the frame height, for dither rows.
std::string gles_fragment_source(const TevPipeline&, const std::string& tev_functions, const IndirectSnapshot&,
                                 std::uint8_t maps, std::uint8_t mip_maps, const PixelPlan* rgba6, bool needs_fetch,
                                 FramebufferFetch, bool early_depth, int efb_height, const ZTextureProgram& = {});

} // namespace starlet::gx
