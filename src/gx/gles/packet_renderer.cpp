#include "packet_renderer.hpp"
#include "internal_shaders.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

namespace starlet::gx::gl {
namespace {
std::size_t image_bytes(const TextureSnapshot& image) {
    std::size_t bytes = 0;
    for (const auto& level : image.levels()) bytes += level.rgba.size();
    return bytes;
}
bool same_image(const TextureSnapshot& a, const TextureSnapshot& b) {
    if (&a.levels() == &b.levels()) return true;
    if (a.levels().size() != b.levels().size()) return false;
    for (unsigned i = 0; i < a.levels().size(); ++i) {
        const auto& x = a.levels()[i];
        const auto& y = b.levels()[i];
        if (x.width != y.width || x.height != y.height || x.rgba != y.rgba) return false;
    }
    return true;
}
bool same_texture(const TextureSnapshot& a, const TextureSnapshot& b) {
    const auto& x = a.descriptor().sampler;
    const auto& y = b.descriptor().sampler;
    return x.wrap_s == y.wrap_s && x.wrap_t == y.wrap_t && x.min_filter == y.min_filter &&
           x.linear_magnification == y.linear_magnification && same_image(a, b);
}

bool same_rect(const RasterRect& a, const RasterRect& b) {
    return std::tie(a.x, a.y, a.width, a.height) == std::tie(b.x, b.y, b.width, b.height);
}
bool same_raster(const GlesRasterPlan& a, const GlesRasterPlan& b) {
    return same_rect(a.viewport, b.viewport) && same_rect(a.scissor, b.scissor) &&
           !std::memcmp(a.depth_range.data(), b.depth_range.data(), sizeof(a.depth_range)) &&
           std::tie(a.blend, a.color_write, a.depth_test, a.depth_write, a.early_depth, a.depth_compare,
                    a.source_factor, a.destination_factor,
                    a.cull) == std::tie(b.blend, b.color_write, b.depth_test, b.depth_write, b.early_depth,
                                        b.depth_compare, b.source_factor, b.destination_factor, b.cull);
}
bool batch_compatible(const DrawPacket& a, const GlesDrawPipeline& x, const DrawPacket& b, const GlesDrawPipeline& y) {
    if (x.key != y.key || !same_raster(x.raster, y.raster) ||
        std::tie(x.rgba6_copy, x.full_replacement, x.alpha_write) !=
            std::tie(y.rgba6_copy, y.full_replacement, y.alpha_write) ||
        x.pixel_controls != y.pixel_controls ||
        std::memcmp(x.coordinate_scale.data(), y.coordinate_scale.data(), sizeof(x.coordinate_scale)) ||
        std::memcmp(x.image_size.data(), y.image_size.data(), sizeof(x.image_size)) ||
        std::memcmp(x.indirect_scale.data(), y.indirect_scale.data(), sizeof(x.indirect_scale)) ||
        std::memcmp(x.sampler_lod.data(), y.sampler_lod.data(), sizeof(x.sampler_lod)) ||
        std::memcmp(&a.transform->uniforms, &b.transform->uniforms, sizeof(TransformUniforms)) ||
        a.tev->uniforms.registers != b.tev->uniforms.registers || a.tev->uniforms.konst != b.tev->uniforms.konst ||
        a.tev->uniforms.alpha_reference != b.tev->uniforms.alpha_reference ||
        a.tev->uniforms.z_texture_bias != b.tev->uniforms.z_texture_bias)
        return false;
    for (unsigned i = 0; i < 3; ++i)
        if (a.indirect->matrices[i].rows != b.indirect->matrices[i].rows) return false;
    for (unsigned i = 0; i < 8; ++i) {
        if (bool(a.textures[i]) != bool(b.textures[i])) return false;
        if (a.textures[i] && !same_texture(*a.textures[i], *b.textures[i])) return false;
    }
    return true;
}
}

void PacketRenderer::initialize() {
    static_assert(std::is_standard_layout<GpuVertex>::value && sizeof(GpuVertex) == 132);
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    auto attribute = [](unsigned location, int count, GLenum type, bool normalized, std::size_t offset) {
        glEnableVertexAttribArray(location);
        glVertexAttribPointer(location, count, type, normalized, sizeof(GpuVertex),
                              reinterpret_cast<const void*>(offset));
    };
    attribute(0, 3, GL_FLOAT, false, offsetof(GpuVertex, position));
    for (unsigned i = 0; i < 3; ++i) attribute(1 + i, 3, GL_FLOAT, false, offsetof(GpuVertex, normal) + i * 12);
    for (unsigned i = 0; i < 2; ++i) attribute(4 + i, 4, GL_UNSIGNED_BYTE, true, offsetof(GpuVertex, colors) + i * 4);
    for (unsigned i = 0; i < 8; ++i) attribute(6 + i, 2, GL_FLOAT, false, offsetof(GpuVertex, texcoords) + i * 8);
    glEnableVertexAttribArray(14);
    glVertexAttribIPointer(14, 3, GL_UNSIGNED_INT, sizeof(GpuVertex),
                           reinterpret_cast<const void*>(offsetof(GpuVertex, matrices)));
    glGenBuffers(1, &ibo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_);
    glGenBuffers(1, &ubo_);
    programs_.reserve(limits_.programs);
}

void PacketRenderer::check_viewport(const GlesDrawPipeline& p) const {
    if (p.raster.viewport.width > gpu_.max_viewport[0] || p.raster.viewport.height > gpu_.max_viewport[1])
        throw std::runtime_error("GX viewport exceeds driver limit");
}

GlesDrawPipeline PacketRenderer::plan(const DrawPacket& packet) const {
    auto planned = plan_gles_draw(packet, gpu_.fetch, false);
    if (!planned) throw std::runtime_error(planned.status.message);
    check_viewport(planned.pipeline);
    return std::move(planned.pipeline);
}

std::vector<GlesDrawPipeline> PacketRenderer::plan(const DrawPacket* packets, std::size_t count) {
    std::vector<GlesDrawPipeline> plans;
    if (count >= 64) {
        if (!preparation_) preparation_ = std::make_unique<DrawPreparation>();
        plans = preparation_->plan(packets, count, gpu_.fetch);
    } else {
        plans.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto planned = plan_gles_draw(packets[i], gpu_.fetch, false);
            if (!planned) throw std::runtime_error(planned.status.message);
            plans.push_back(std::move(planned.pipeline));
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (packets[i].vertices->vertices().size() > 65535 || packets[i].vertices->indices().size() > 3 * 65535)
            throw std::length_error("GLES draw exceeds batch geometry bounds");
        check_viewport(plans[i]);
    }
    return plans;
}

void PacketRenderer::draw(const DrawPacket* packets, const GlesDrawPipeline* plans, std::size_t count,
                          const Begin& begin) {
    for (std::size_t first = 0; first < count;) {
        if (packets[first].vertices->indices().empty() || plans[first].discarded) {
            ++first;
            continue;
        }
        std::size_t end = first + 1, vertex_count = packets[first].vertices->vertices().size(),
                    index_count = packets[first].vertices->indices().size();
        while (end < count && !packets[end].vertices->indices().empty() && !plans[end].discarded &&
               packets[end].vertices->vertices().size() <= 65535 - vertex_count &&
               packets[end].vertices->indices().size() <= 3 * 65535 - index_count &&
               batch_compatible(packets[first], plans[first], packets[end], plans[end])) {
            vertex_count += packets[end].vertices->vertices().size();
            index_count += packets[end].vertices->indices().size();
            ++end;
        }
        std::vector<GpuVertex> vertices;
        vertices.reserve(vertex_count);
        std::vector<std::uint16_t> indices;
        indices.reserve(index_count);
        for (std::size_t i = first; i < end; ++i) {
            const auto base = vertices.size();
            append_vertices(vertices, *packets[i].vertices);
            for (auto index : packets[i].vertices->indices())
                indices.push_back(static_cast<std::uint16_t>(base + index));
        }
        submit(packets[first], plans[first], vertices, indices, end - first, begin);
        first = end;
    }
}

void PacketRenderer::append_vertices(std::vector<GpuVertex>& destination, const VertexSnapshot& source) {
    for (const auto& v : source.vertices()) {
        GpuVertex gpu{v.position, v.normal, v.colors, v.texcoords, {}};
        for (unsigned i = 0; i < 9; ++i) gpu.matrices[i / 3] |= std::uint32_t(v.matrix_indices[i]) << ((i % 3) * 8);
        gpu.matrices[0] |= std::uint32_t(transform_normal_row(v.matrix_indices[0] & 63u)) << 24;
        destination.push_back(gpu);
    }
}

PacketRenderer::Program& PacketRenderer::program(const GlesDrawPipeline& pipeline, const DrawPacket& packet) {
    for (auto& p : programs_)
        if (p.key == pipeline.key) {
            p.used = ++sequence_;
            return p;
        }
    Program p;
    p.key = pipeline.key;
    const auto source = plan_gles_draw(packet, gpu_.fetch);
    if (!source || source.pipeline.key != pipeline.key)
        throw std::runtime_error("GX shader source does not match validated pipeline key");
    p.name = link_pipeline(source.pipeline);
    try {
        const auto block = glGetUniformBlockIndex(p.name, "GXTransform");
        if (block == GL_INVALID_INDEX) throw std::runtime_error("missing GX transform uniform block");
        GLint size = 0;
        glGetActiveUniformBlockiv(p.name, block, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
        if (size > GLint(transform_shared_bytes)) throw std::runtime_error("GX uniform block layout mismatch");
        glUniformBlockBinding(p.name, block, 0);
        glUseProgram(p.name);
        auto location = [&](const std::string& name) { return glGetUniformLocation(p.name, name.c_str()); };
        for (unsigned i = 0; i < 4; ++i) {
            p.registers[i].location = location("uGxTevRegisters[" + std::to_string(i) + "]");
            p.konst[i].location = location("uGxTevKonst[" + std::to_string(i) + "]");
        }
        for (unsigned i = 0; i < 16; ++i)
            p.scales[i].location = location("uGxCoordinateScale[" + std::to_string(i) + "]");
        for (unsigned i = 0; i < 16; ++i)
            p.image_sizes[i].location = location("uGxImageSize[" + std::to_string(i) + "]");
        for (unsigned i = 0; i < 4; ++i)
            p.indirect_scales[i].location = location("uGxIndirectScale[" + std::to_string(i) + "]");
        for (unsigned i = 0; i < 6; ++i)
            p.indirect_rows[i].location = location("uGxIndirectRows[" + std::to_string(i) + "]");
        for (unsigned i = 0; i < 8; ++i)
            p.sampler_lod[i].location = location("uGxSamplerLod[" + std::to_string(i) + "]");
        p.alpha.location = location("uGxTevAlphaRef");
        p.pixel.location = location("uGxPixel");
        p.z_bias.location = location("uGxZBias");
        for (unsigned i = 0; i < 8; ++i) glUniform1i(location("uGxTexture" + std::to_string(i)), i);
        gl_check("GX program uniforms");
        p.used = ++sequence_;
        if (programs_.size() == limits_.programs) {
            auto oldest = std::min_element(programs_.begin(), programs_.end(),
                                           [](const auto& a, const auto& b) { return a.used < b.used; });
            glDeleteProgram(oldest->name);
            *oldest = std::move(p);
            ++stats_.shader_compiles;
            return *oldest;
        }
        programs_.push_back(std::move(p));
        ++stats_.shader_compiles;
        return programs_.back();
    } catch (...) {
        glDeleteProgram(p.name);
        throw;
    }
}

void PacketRenderer::bind_textures(const DrawPacket& packet) {
    std::size_t required = 0, count = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (packet.textures[i]) {
            bool duplicate = false;
            for (unsigned j = 0; j < i; ++j)
                if (packet.textures[j] && same_texture(*packet.textures[i], *packet.textures[j])) duplicate = true;
            if (duplicate) continue;
            const auto bytes = image_bytes(*packet.textures[i]);
            if (++count > limits_.textures || required > limits_.texture_bytes ||
                bytes > limits_.texture_bytes - required)
                throw std::runtime_error("GLES active textures exceed cache budget");
            required += bytes;
        }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    unpack_tightly();
    glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
    glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
    for (unsigned i = 0; i < 8; ++i)
        if (packet.textures[i]) {
            const auto& image = packet.textures[i];
            auto found = std::find_if(textures_.begin(), textures_.end(),
                                      [&](const auto& entry) { return same_texture(*entry.image, *image); });
            glBindSampler(i, 0);
            glActiveTexture(GL_TEXTURE0 + i);
            if (found != textures_.end()) {
                found->used = ++sequence_;
                glBindTexture(GL_TEXTURE_2D, found->name);
                continue;
            }
            const auto bytes = image_bytes(*image);
            while (textures_.size() >= limits_.textures || stats_.texture_bytes > limits_.texture_bytes - bytes) {
                auto oldest = textures_.end();
                for (auto it = textures_.begin(); it != textures_.end(); ++it) {
                    bool active = false;
                    for (const auto& requested : packet.textures)
                        if (requested && same_texture(*it->image, *requested)) active = true;
                    if (!active && (oldest == textures_.end() || it->used < oldest->used)) oldest = it;
                }
                if (oldest == textures_.end()) throw std::runtime_error("GLES texture eviction cannot fit active draw");
                glDeleteTextures(1, &oldest->name);
                stats_.texture_bytes -= image_bytes(*oldest->image);
                textures_.erase(oldest);
            }
            textures_.push_back({0, image, ++sequence_});
            auto& entry = textures_.back();
            glGenTextures(1, &entry.name);
            glBindTexture(GL_TEXTURE_2D, entry.name);
            for (unsigned lod = 0; lod < image->levels().size(); ++lod) {
                const auto& level = image->levels()[lod];
                glTexImage2D(GL_TEXTURE_2D, lod, GL_RGBA8, level.width, level.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             level.rgba.data());
            }
            const auto& sampler = image->descriptor().sampler;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter(sampler.min_filter));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                            sampler.linear_magnification ? GL_LINEAR : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(sampler.wrap_s));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(sampler.wrap_t));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, image->levels().size() - 1);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, 0);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, image->levels().size() - 1);
            gl_check("GX texture upload and sampler");
            ++stats_.texture_uploads;
            stats_.texture_bytes += bytes;
        }
}

void PacketRenderer::submit(const DrawPacket& packet, const GlesDrawPipeline& p, const std::vector<GpuVertex>& vertices,
                            const std::vector<std::uint16_t>& indices, std::size_t logical_draws, const Begin& begin) {
    begin(p);
    auto& program = this->program(p, packet);
    glUseProgram(program.name);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(GpuVertex), vertices.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(std::uint16_t), indices.data(), GL_STREAM_DRAW);
    if (!transform_uploaded_ ||
        std::memcmp(&uploaded_transform_, &packet.transform->uniforms, sizeof(TransformUniforms))) {
        glBindBuffer(GL_UNIFORM_BUFFER, ubo_);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(TransformUniforms), &packet.transform->uniforms, GL_STREAM_DRAW);
        uploaded_transform_ = packet.transform->uniforms;
        transform_uploaded_ = true;
    }
    // Block offsets in the snapshot are multiples of any uniform buffer alignment.
    glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo_, transform_shared_offset, transform_shared_bytes);
    glBindBufferRange(GL_UNIFORM_BUFFER, 2, ubo_, 0, transform_matrix_bytes);
    glBindBufferRange(GL_UNIFORM_BUFFER, 3, ubo_, transform_post_offset, transform_post_bytes);
    for (unsigned i = 0; i < 4; ++i) {
        const auto& r = packet.tev->uniforms.registers[i];
        const auto& k = packet.tev->uniforms.konst[i];
        if (program.registers[i].update(r)) glUniform4i(program.registers[i].location, r[0], r[1], r[2], r[3]);
        if (program.konst[i].update(k)) glUniform4i(program.konst[i].location, k[0], k[1], k[2], k[3]);
    }
    if (p.rgba6_copy && program.pixel.update(p.pixel_controls))
        glUniform4ui(program.pixel.location, p.pixel_controls[0], p.pixel_controls[1], p.pixel_controls[2],
                     p.pixel_controls[3]);
    if (program.alpha.update(packet.tev->uniforms.alpha_reference))
        glUniform2i(program.alpha.location, packet.tev->uniforms.alpha_reference[0],
                    packet.tev->uniforms.alpha_reference[1]);
    if (packet.tev->pipeline.z_texture_op && program.z_bias.update({{packet.tev->uniforms.z_texture_bias}}))
        glUniform1ui(program.z_bias.location, packet.tev->uniforms.z_texture_bias);
    for (unsigned i = 0; i < 16; ++i)
        if (program.scales[i].update(p.coordinate_scale[i]))
            glUniform2f(program.scales[i].location, p.coordinate_scale[i][0], p.coordinate_scale[i][1]);
    if (indirect_coordinates(*packet.indirect)) {
        for (unsigned i = 0; i < 16; ++i)
            if (program.image_sizes[i].update(p.image_size[i]))
                glUniform2f(program.image_sizes[i].location, p.image_size[i][0], p.image_size[i][1]);
    }
    if (packet.indirect->lookup_mask) {
        for (unsigned i = 0; i < 4; ++i) {
            const auto& scale = p.indirect_scale[i];
            if (program.indirect_scales[i].update(scale))
                glUniform4f(program.indirect_scales[i].location, scale[0], scale[1], scale[2], scale[3]);
        }
        for (unsigned i = 0; i < 6; ++i) {
            const auto& row = packet.indirect->matrices[i / 2].rows[i % 2];
            if (program.indirect_rows[i].update(row))
                glUniform4i(program.indirect_rows[i].location, row[0], row[1], row[2], row[3]);
        }
    }
    for (unsigned i = 0; i < 8; ++i)
        if (packet.textures[i]) {
            const auto& lod = p.sampler_lod[i];
            if (program.sampler_lod[i].update(lod))
                glUniform4f(program.sampler_lod[i].location, lod[0], lod[1], lod[2], lod[3]);
        }
    bind_textures(packet);
    const auto vp = divide_rect(p.raster.viewport, efb_.divisor), sc = divide_rect(p.raster.scissor, efb_.divisor);
    glViewport(vp.x, vp.y, vp.width, vp.height);
    glEnable(GL_SCISSOR_TEST);
    glScissor(sc.x, sc.y, sc.width, sc.height);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DITHER);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_SAMPLE_COVERAGE);
    glDepthRangef(p.raster.depth_range[0], p.raster.depth_range[1]);
    glDepthMask(p.raster.depth_write);
    if (p.raster.depth_test) {
        constexpr GLenum comparison[] = {GL_NEVER,   GL_LESS,     GL_EQUAL,  GL_LEQUAL,
                                         GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(comparison[p.raster.depth_compare]);
    }
    if (p.raster.cull) {
        glEnable(GL_CULL_FACE);
        glFrontFace(GL_CW);
        glCullFace(p.raster.cull == 1 ? GL_BACK : p.raster.cull == 2 ? GL_FRONT : GL_FRONT_AND_BACK);
    }
    glColorMask(p.raster.color_write, p.raster.color_write, p.raster.color_write,
                p.alpha_write || (!p.rgba6_copy && p.full_replacement));
    if (p.raster.blend) {
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(blend_factor(p.raster.source_factor, true),
                            blend_factor(p.raster.destination_factor, false), GL_ONE, GL_ZERO);
    } else glDisable(GL_BLEND);
    glDrawElements(GL_TRIANGLES, indices.size(), GL_UNSIGNED_SHORT, nullptr);
    pass_.drawn();
    gl_check("GX draw");
    stats_.draws += logical_draws;
    ++stats_.submissions;
}

void PacketRenderer::destroy() {
    for (const auto& p : programs_) glDeleteProgram(p.name);
    for (const auto& texture : textures_)
        if (texture.name) glDeleteTextures(1, &texture.name);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (ibo_) glDeleteBuffers(1, &ibo_);
    if (ubo_) glDeleteBuffers(1, &ubo_);
}
}
