#pragma once

#include "draw_preparation.hpp"
#include "efb_shape.hpp"
#include "gl_util.hpp"
#include "gpu_traits.hpp"
#include "starlet/gx/draw.hpp"
#include "starlet/gx/gles/renderer.hpp"
#include "uniforms.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace starlet::gx::gl {

// Draws validated packets with GL state, programs and textures of its own.
class PacketRenderer {
public:
    // Before each submission: binds the EFB in the packet's format.
    using Begin = std::function<void(const GlesDrawPipeline&)>;
    PacketRenderer(const GlesLimits& limits, const EfbShape& efb, const GpuTraits& gpu, GlesStats& stats,
                   RenderPass& pass, const GLuint& vao)
        : limits_(limits), efb_(efb), gpu_(gpu), stats_(stats), pass_(pass), vao_(vao) {}
    // Adds the vertex attributes to the bound vertex array.
    void initialize();
    // Validates without GL work.
    GlesDrawPipeline plan(const DrawPacket& packet) const;
    std::vector<GlesDrawPipeline> plan(const DrawPacket* packets, std::size_t count);
    // Compatible neighbours share a submission.
    void draw(const DrawPacket* packets, const GlesDrawPipeline* plans, std::size_t count, const Begin& begin);
    void destroy();

private:
    struct Program {
        GLuint name = 0;
        std::vector<std::uint8_t> key;
        std::array<UniformValue<TevSignedColor>, 4> registers{};
        std::array<UniformValue<TevColor>, 4> konst{};
        std::array<UniformValue<std::array<float, 2>>, 16> scales{}, image_sizes{};
        std::array<UniformValue<std::array<float, 4>>, 4> indirect_scales{};
        std::array<UniformValue<std::array<std::int32_t, 4>>, 6> indirect_rows{};
        std::array<UniformValue<std::array<float, 4>>, 8> sampler_lod{};
        UniformValue<std::array<std::uint8_t, 2>> alpha;
        UniformValue<std::array<std::uint32_t, 4>> pixel;
        UniformValue<std::array<std::uint32_t, 1>> z_bias;
        std::uint64_t used = 0;
    };
    struct Texture {
        GLuint name;
        std::shared_ptr<const TextureSnapshot> image;
        std::uint64_t used;
    };
    struct GpuVertex {
        std::array<float, 3> position;
        std::array<float, 9> normal;
        std::array<std::array<std::uint8_t, 4>, 2> colors;
        std::array<std::array<float, 2>, 8> texcoords;
        std::array<std::uint32_t, 3> matrices{};
    };
    Program& program(const GlesDrawPipeline& pipeline, const DrawPacket& packet);
    void bind_textures(const DrawPacket& packet);
    void submit(const DrawPacket& packet, const GlesDrawPipeline& p, const std::vector<GpuVertex>& vertices,
                const std::vector<std::uint16_t>& indices, std::size_t logical_draws, const Begin& begin);
    static void append_vertices(std::vector<GpuVertex>& destination, const VertexSnapshot& source);
    void check_viewport(const GlesDrawPipeline& p) const;
    const GlesLimits& limits_;
    const EfbShape& efb_;
    const GpuTraits& gpu_;
    GlesStats& stats_;
    RenderPass& pass_;
    const GLuint& vao_;
    GLuint vbo_ = 0, ibo_ = 0, ubo_ = 0;
    std::vector<Program> programs_;
    std::vector<Texture> textures_;
    std::uint64_t sequence_ = 0;
    TransformUniforms uploaded_transform_{};
    bool transform_uploaded_ = false;
    std::unique_ptr<DrawPreparation> preparation_;
};
}
