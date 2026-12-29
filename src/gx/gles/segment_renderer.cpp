#include "segment_renderer.hpp"
#include "gl_util.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>

namespace starlet::gx::gl {
namespace {
bool same(const RasterRect& a, const RasterRect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
}

SegmentRenderer::SegmentRenderer(const GlesDirect::Target& target, RenderPass& pass, ProgramLinker& linker,
                                 VertexArrays& vertex_arrays)
    : target_(target), pass_(pass), linker_(linker), vertex_arrays_(vertex_arrays) {
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glGenBuffers(1, &ibo_);
    glGenBuffers(1, &ubo_);
    glGenBuffers(1, &dynamic_vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_);
    glBindVertexArray(0);
    gl_check("direct renderer initialization");
}

void SegmentRenderer::execute(Segment& seg) {
    {
        sync_stats::Task timed("seg: creations");
        for (auto& op : seg.before) op();
    }
    if (!seg.records.empty()) {
        if (seg.drop) {
            // Uniform deltas are recorded against the program's previous draw, which never ran.
            for (auto& r : seg.records) r.program->linked.uniform_chain_valid = false;
            dropped_draws_ += seg.records.size();
        } else {
            draw(seg);
        }
    }
    // After the visible draws, whose programs go first.
    for (Program* p : seg.warm)
        if (!p->linked.name && !p->linked.rejected && linker_.building()) linker_.ready(*p);
    {
        sync_stats::Task timed("seg: deletions");
        for (auto& op : seg.after) op();
    }
}

void SegmentRenderer::bind_run(const VertexRun& run) {
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    bind_format(run.format, run.base);
}

void SegmentRenderer::fixed_state(bool depth, GLuint tile) {
    raster_.valid = false;
    // Leaving an open pass makes a tiler store and load the whole EFB.
    const bool stays_in_pass = !tile && !depth && target_.color_framebuffer && pass_.open(target_.framebuffer);
    if (stays_in_pass) pass_.count(pass_.switches_avoided);
    efb_framebuffer_ = tile                                                   ? tile
                       : depth || stays_in_pass || !target_.color_framebuffer ? target_.framebuffer
                                                                              : target_.color_framebuffer;
    pass_.bind(GL_FRAMEBUFFER, efb_framebuffer_);
    raster_.strip = tile != 0;
    glBindVertexArray(vao_);
    glDisable(GL_DITHER);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_SAMPLE_COVERAGE);
    glEnable(GL_SCISSOR_TEST);
    glFrontFace(GL_CW);
    glBlendEquation(GL_FUNC_ADD);
    for (unsigned i = 1; i < 14; ++i) glVertexAttrib4f(i, 0, 0, 0, 0);
}

void SegmentRenderer::apply_raster(const DrawStateView& s, bool lower) {
    const auto& r = s.raster;
    bool fresh = !raster_.valid;
    raster_.valid = true;
    const bool strip = r.strip || lower;
    if (raster_.strip != strip) {
        if (strip && !target_.strip_framebuffer) throw std::runtime_error("direct renderer has no EFB strip target");
        if (strip && target_.strip_clears && target_.strip_clears()) fresh = true;
        else pass_.bind(GL_FRAMEBUFFER, strip ? target_.strip_framebuffer : efb_framebuffer_);
        raster_.strip = strip;
    }
    const auto& viewport = lower ? r.strip_viewport : r.viewport;
    const auto& scissor = lower ? r.strip_scissor : r.scissor;
    if (fresh || !same(raster_.viewport, viewport)) {
        const auto v = divide_rect(viewport, target_.divisor);
        glViewport(v.x + tile_offset_, v.y, v.width, v.height);
        raster_.viewport = viewport;
    }
    if (fresh || !same(raster_.scissor, scissor)) {
        const auto v = divide_rect(scissor, target_.divisor);
        glScissor(v.x + tile_offset_, v.y, v.width, v.height);
        raster_.scissor = scissor;
    }
    if (fresh || raster_.depth_range != r.depth_range) {
        glDepthRangef(r.depth_range[0], r.depth_range[1]);
        raster_.depth_range = r.depth_range;
    }
    if (fresh || raster_.depth_mask != r.depth_write) {
        glDepthMask(r.depth_write);
        raster_.depth_mask = r.depth_write;
    }
    if (fresh || raster_.depth_test != r.depth_test) {
        if (r.depth_test) glEnable(GL_DEPTH_TEST);
        else glDisable(GL_DEPTH_TEST);
        raster_.depth_test = r.depth_test;
    }
    if (r.depth_test) {
        constexpr GLenum comparison[] = {GL_NEVER,   GL_LESS,     GL_EQUAL,  GL_LEQUAL,
                                         GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
        const auto func = comparison[r.depth_compare];
        if (fresh || raster_.depth_func != func) {
            glDepthFunc(func);
            raster_.depth_func = func;
        }
    }
    const bool cull = r.cull != 0;
    if (fresh || raster_.cull != cull) {
        if (cull) glEnable(GL_CULL_FACE);
        else glDisable(GL_CULL_FACE);
        raster_.cull = cull;
    }
    if (cull) {
        const GLenum face = r.cull == 1 ? GL_BACK : r.cull == 2 ? GL_FRONT : GL_FRONT_AND_BACK;
        if (fresh || raster_.cull_face != face) {
            glCullFace(face);
            raster_.cull_face = face;
        }
    }
    const std::array<bool, 2> mask{{r.color_write, s.alpha_write}};
    if (fresh || raster_.color_mask != mask) {
        glColorMask(mask[0], mask[0], mask[0], mask[1]);
        raster_.color_mask = mask;
    }
    if (fresh || raster_.blend != r.blend) {
        if (r.blend) glEnable(GL_BLEND);
        else glDisable(GL_BLEND);
        raster_.blend = r.blend;
    }
    if (r.blend) {
        if (fresh || raster_.subtract != r.subtract || raster_.alpha_factors != r.alpha_factors) {
            const GLenum colour = r.subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD;
            glBlendEquationSeparate(colour, r.alpha_factors ? GL_FUNC_ADD : colour);
            raster_.subtract = r.subtract;
        }
        const auto source = blend_factor(r.source_factor, true),
                   destination = blend_factor(r.destination_factor, false);
        if (fresh || raster_.source != source || raster_.destination != destination ||
            raster_.blend_alpha != r.blend_alpha || raster_.alpha_factors != r.alpha_factors) {
            if (r.alpha_factors)
                glBlendFuncSeparate(source, destination, r.alpha_factors == 1 ? GL_ONE : GL_ZERO, GL_ZERO);
            else if (r.blend_alpha) glBlendFunc(source, destination);
            else glBlendFuncSeparate(source, destination, GL_ONE, GL_ZERO);
            raster_.source = source;
            raster_.destination = destination;
            raster_.blend_alpha = r.blend_alpha;
            raster_.alpha_factors = r.alpha_factors;
        }
    }
}

GLuint SegmentRenderer::fog_range_buffer(const GlesRasterPlan::Fog& fog) {
    for (const auto& r : fog_ranges_)
        if (r.buffer && r.center == fog.center && r.table == fog.table) return r.buffer;
    auto& r = fog_ranges_[next_fog_range_++ % fog_ranges_.size()];
    if (!r.buffer) glGenBuffers(1, &r.buffer);
    r.center = fog.center;
    r.table = fog.table;
    const auto columns = fog_range_columns(fog, target_.divisor);
    glBindBuffer(GL_UNIFORM_BUFFER, r.buffer);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(columns), columns.data(), GL_STATIC_DRAW);
    return r.buffer;
}

void SegmentRenderer::apply_fast_uniforms(Program& p, const DrawStateView& s, std::uint16_t changes) {
    auto& g = p.linked;
    if (changes & tev_colors)
        for (unsigned i = 0; i < 4; ++i) {
            const auto& r = s.tev.registers[i];
            const auto& k = s.tev.konst[i];
            if (g.registers[i].update(r))
                glUniform4f(g.registers[i].location, r[0] / 255.0f, r[1] / 255.0f, r[2] / 255.0f, r[3] / 255.0f);
            if (g.konst[i].update(k))
                glUniform4f(g.konst[i].location, k[0] / 255.0f, k[1] / 255.0f, k[2] / 255.0f, k[3] / 255.0f);
        }
    if ((changes & alpha_reference) && g.alpha.update(s.tev.alpha_reference)) {
        if (const auto minimum = alpha_test_minimum(p.plan->tev, s.tev.alpha_reference))
            glUniform1f(g.alpha.location, (float(*minimum) - 0.5f) / 255.0f);
        else glUniform2i(g.alpha.location, s.tev.alpha_reference[0], s.tev.alpha_reference[1]);
    }
    if ((changes & z_bias) && p.plan->z_texture.op && g.z_bias.update({{s.tev.z_texture_bias}}))
        glUniform1ui(g.z_bias.location, s.tev.z_texture_bias);
    if ((changes & constant_alpha) && p.plan->constant_alpha && g.constant_alpha.update(s.constant_alpha))
        glUniform3f(g.constant_alpha.location, s.constant_alpha[0], s.constant_alpha[1], s.constant_alpha[2]);
    if ((changes & fog_parameters) && (p.plan->fog & 7)) {
        const auto& fog = s.raster.fog;
        if (g.fog.update(fog.parameters)) glUniform4fv(g.fog.location, 1, fog.parameters.data());
        if (g.fog_color.update(fog.color)) glUniform3fv(g.fog_color.location, 1, fog.color.data());
        if (fast_fog_skips(p.plan->fog) && g.fog_start.update({{fog_start(fog)}}))
            glUniform1f(g.fog_start.location, g.fog_start.value[0]);
    }
    if (changes & coordinate_scales)
        for (unsigned i = 0; i < 16; ++i)
            if (g.scales[i].update(s.coordinate_scale[i]))
                glUniform2f(g.scales[i].location, s.coordinate_scale[i][0], s.coordinate_scale[i][1]);
    if ((changes & indirect) && indirect_coordinates(p.plan->indirect)) {
        for (unsigned i = 0; i < 16; ++i)
            if (g.image_sizes[i].update(s.image_size[i]))
                glUniform2f(g.image_sizes[i].location, s.image_size[i][0], s.image_size[i][1]);
    }
    if ((changes & indirect) && p.plan->indirect.lookup_mask) {
        for (unsigned i = 0; i < 4; ++i)
            if (g.indirect_scales[i].update(s.indirect_scale[i]))
                glUniform4f(g.indirect_scales[i].location, s.indirect_scale[i][0], s.indirect_scale[i][1],
                            s.indirect_scale[i][2], s.indirect_scale[i][3]);
        const auto rows = fast_indirect_rows(s.indirect_rows);
        for (unsigned i = 0; i < 6; ++i)
            if (g.indirect_rows[i].update(rows[i]))
                glUniform4i(g.indirect_rows[i].location, rows[i][0], rows[i][1], rows[i][2], rows[i][3]);
    }
    if (changes & lod_bias)
        for (unsigned map = 0; map < 8; ++map)
            if ((p.plan->biased_maps & (1u << map)) && g.bias[map].update({{s.sampler_lod[map][0]}}))
                glUniform1f(g.bias[map].location, s.sampler_lod[map][0]);
}

void SegmentRenderer::apply_uniforms(Program& p, const DrawStateView& s, std::uint16_t changes) {
    auto& g = p.linked;
    if (p.plan->fast) return apply_fast_uniforms(p, s, changes);
    for (unsigned i = 0; i < 4; ++i) {
        const auto& r = s.tev.registers[i];
        const auto& k = s.tev.konst[i];
        if (g.registers[i].update(r)) glUniform4i(g.registers[i].location, r[0], r[1], r[2], r[3]);
        if (g.konst[i].update(k)) glUniform4i(g.konst[i].location, k[0], k[1], k[2], k[3]);
    }
    if (p.plan->rgba6 && g.pixel.update(s.pixel_controls))
        glUniform4ui(g.pixel.location, s.pixel_controls[0], s.pixel_controls[1], s.pixel_controls[2],
                     s.pixel_controls[3]);
    if (g.alpha.update(s.tev.alpha_reference))
        glUniform2i(g.alpha.location, s.tev.alpha_reference[0], s.tev.alpha_reference[1]);
    if (p.plan->z_texture.op && g.z_bias.update({{s.tev.z_texture_bias}}))
        glUniform1ui(g.z_bias.location, s.tev.z_texture_bias);
    for (unsigned i = 0; i < 16; ++i)
        if (g.scales[i].update(s.coordinate_scale[i]))
            glUniform2f(g.scales[i].location, s.coordinate_scale[i][0], s.coordinate_scale[i][1]);
    if (indirect_coordinates(p.plan->indirect)) {
        for (unsigned i = 0; i < 16; ++i)
            if (g.image_sizes[i].update(s.image_size[i]))
                glUniform2f(g.image_sizes[i].location, s.image_size[i][0], s.image_size[i][1]);
    }
    if (p.plan->indirect.lookup_mask) {
        for (unsigned i = 0; i < 4; ++i)
            if (g.indirect_scales[i].update(s.indirect_scale[i]))
                glUniform4f(g.indirect_scales[i].location, s.indirect_scale[i][0], s.indirect_scale[i][1],
                            s.indirect_scale[i][2], s.indirect_scale[i][3]);
        for (unsigned i = 0; i < 6; ++i)
            if (g.indirect_rows[i].update(s.indirect_rows[i]))
                glUniform4i(g.indirect_rows[i].location, s.indirect_rows[i][0], s.indirect_rows[i][1],
                            s.indirect_rows[i][2], s.indirect_rows[i][3]);
    }
    for (unsigned map = 0; map < 8; ++map)
        if ((p.plan->maps & (1u << map)) && g.sampler_lod[map].update(s.sampler_lod[map]))
            glUniform4f(g.sampler_lod[map].location, s.sampler_lod[map][0], s.sampler_lod[map][1],
                        s.sampler_lod[map][2], s.sampler_lod[map][3]);
}

// With one fragment output and a destination factor that reads the TEV alpha, the constant alpha needs a second
// draw over the first one's pixels.
void SegmentRenderer::alpha_pass(Program& p, const DrawStateView& s) {
    auto& g = p.linked;
    const auto& r = s.raster;
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glDisable(GL_BLEND);
    if (r.depth_test && r.depth_write) {
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_EQUAL);
    }
    const std::array<float, 3> constant{{s.constant_alpha[0], 0.0f, 0.0f}};
    if (g.constant_alpha.update(constant))
        glUniform3f(g.constant_alpha.location, constant[0], constant[1], constant[2]);
}

void SegmentRenderer::end_alpha_pass(Program& p, const DrawStateView& s) {
    auto& g = p.linked;
    const auto& r = s.raster;
    glColorMask(raster_.color_mask[0], raster_.color_mask[0], raster_.color_mask[0], raster_.color_mask[1]);
    glEnable(GL_BLEND);
    if (r.depth_test && r.depth_write) {
        glDepthMask(GL_TRUE);
        glDepthFunc(raster_.depth_func);
    }
    if (g.constant_alpha.update(s.constant_alpha))
        glUniform3f(g.constant_alpha.location, s.constant_alpha[0], s.constant_alpha[1], s.constant_alpha[2]);
}

void SegmentRenderer::draw(const Segment& seg) {
    linker_.begin_segment();
    const auto& records = seg.records;
    const auto& states = seg.states;
    const auto& runs = seg.runs;
    GlesDirect::TilePlace tile;
    if (seg.tile && std::all_of(records.begin(), records.end(), [&](const DrawRecord& r) {
            return r.program->linked.name || linker_.ready(*r.program);
        })) {
        for (const auto& r : records)
            for (unsigned maps = r.program->plan->maps; maps; maps &= maps - 1)
                if (target_.settle_copy) target_.settle_copy(r.textures[__builtin_ctz(maps)]);
        tile = target_.strip_tile(*seg.tile);
        tile_offset_ = tile.column - seg.tile->rectangle.x;
        ++strip_tiles_;
    } else if (target_.before_draws)
        target_.before_draws(std::any_of(records.begin(), records.end(), [&](const DrawRecord& r) {
            const auto& raster = seg.raster(r);
            return raster.strip || raster.split;
        }));
    std::optional<sync_stats::Task> phase(std::in_place, "seg: buffer data");
    if (!seg.dynamic_vertices.empty()) {
        glBindBuffer(GL_ARRAY_BUFFER, dynamic_vbo_);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(seg.dynamic_vertices.size()), seg.dynamic_vertices.data(),
                     GL_STREAM_DRAW);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(seg.vertices.size()), seg.vertices.data(), GL_STREAM_DRAW);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(seg.indices.size() * 4), seg.indices.data(),
                 GL_STREAM_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo_);
    glBufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(seg.uniforms.size()), seg.uniforms.data(), GL_STREAM_DRAW);
    phase.reset();
    phase.emplace("seg: draws");
    const bool depth = std::any_of(records.begin(), records.end(), [&](const DrawRecord& r) {
        const auto& raster = seg.raster(r);
        return raster.depth_test && (raster.depth_compare != 7 || raster.depth_write);
    });
    fixed_state(depth, tile.framebuffer);
    const Program* program = nullptr;
    GLuint bound_vao = vao_, bound_fog = 0;
    std::uint32_t run = ~0u, state = ~0u, active_unit = ~0u;
    UniformBlocks bound_blocks{no_block, no_block, no_block};
    std::array<GLuint, 8> bound{}, bound_samplers{};
    std::array<std::uint32_t, 3> latches{{~0u, ~0u, ~0u}};
    bool fresh = true;
    bool raster_current = false, lower_current = false;
    std::uint8_t texture_current = 0;
    const DrawRecord* last_issued = nullptr;
    const auto issue = [&](const DrawRecord& r, bool lower) {
        // Uniform deltas are recorded against the program's previous draw.
        if (last_issued && last_issued != &r - 1 && last_issued != &r) {
            r.program->linked.uniform_chain_valid = false;
            texture_current = 0;
        }
        const bool in_order = last_issued == &r - 1 || last_issued == &r;
        last_issued = &r;
        if (!r.program->plan->fast && target_.format(r.program->plan->rgba6)) {
            fixed_state(depth, 0);
            fresh = true;
        }
        if (fresh) {
            program = nullptr;
            run = state = active_unit = ~0u;
            bound_blocks = {no_block, no_block, no_block};
            latches = {{~0u, ~0u, ~0u}};
            bound_vao = vao_;
            for (unsigned i = 0; i < 8; ++i) {
                bound[i] = ~0u;
                bound_samplers[i] = ~0u;
            }
            fresh = false;
            raster_current = false;
            texture_current = 0;
        }
        if (!r.program->linked.name && !linker_.ready(*r.program)) {
            if (!lower) ++unready_draws_;
            r.program->linked.uniform_chain_valid = false;
            raster_current = false;
            texture_current &= ~r.program->plan->maps;
            return;
        }
        if (program != r.program) {
            glUseProgram(r.program->linked.name);
            program = r.program;
        }
        const auto vertex_array =
            r.resident ? vertex_arrays_.of(r.geometry.buffer, r.geometry.format, r.geometry.split) : vao_;
        if (bound_vao != vertex_array) {
            glBindVertexArray(vertex_array);
            bound_vao = vertex_array;
        }
        if (r.resident && r.geometry.split) {
            glBindVertexBuffer(0, dynamic_vbo_, r.geometry.dynamic_offset, r.geometry.format.moving_stride());
            glBindVertexBuffer(1, r.geometry.buffer, r.geometry.static_offset, r.geometry.format.stride);
        }
        if (!r.resident && run != r.run) {
            bind_run(runs[r.run]);
            run = r.run;
        }
        const auto& format = r.resident ? r.geometry.format : runs[r.run].format;
        if (!format.matrices && latches != r.latches) {
            glVertexAttribI4ui(14, r.latches[0], r.latches[1], r.latches[2], 0);
            latches = r.latches;
        }
        const auto& b = r.blocks;
        if (bound_blocks.matrices != b.matrices)
            glBindBufferRange(GL_UNIFORM_BUFFER, 2, ubo_, b.matrices, transform_matrix_bytes);
        if (bound_blocks.shared != b.shared)
            glBindBufferRange(GL_UNIFORM_BUFFER, 0, ubo_, b.shared, transform_shared_bytes);
        if (b.post != no_block && bound_blocks.post != b.post)
            glBindBufferRange(GL_UNIFORM_BUFFER, 3, ubo_, b.post, transform_post_bytes);
        bound_blocks = {b.matrices, b.shared, b.post == no_block ? bound_blocks.post : b.post};
        if (r.instances)
            glBindBufferRange(GL_UNIFORM_BUFFER, 1, ubo_, r.instance_offset,
                              static_cast<GLsizeiptr>(r.instances) * transform_instance_rows * 16);
        const auto& entry = states[r.state];
        const DrawStateView s(seg.raster_states[entry.raster], *entry.textures, entry.tev);
        if (!raster_current || lower != lower_current || (state != r.state && (r.raster_changed || !in_order))) {
            apply_raster(s, lower);
            pass_.drawn();
        }
        if (r.program->range_fog()) {
            const auto buffer = fog_range_buffer(s.raster.fog);
            if (bound_fog != buffer) {
                glBindBufferBase(GL_UNIFORM_BUFFER, 4, buffer);
                bound_fog = buffer;
            }
        }
        state = r.state;
        raster_current = true;
        lower_current = lower;
        apply_uniforms(*r.program, s, r.program->linked.uniform_chain_valid ? r.uniform_changes : 0xffff);
        r.program->linked.uniform_chain_valid = true;
        unsigned changed = r.texture_changes | (r.program->plan->maps & ~texture_current);
        while (changed) {
            const unsigned map = __builtin_ctz(changed);
            changed &= changed - 1;
            if (bound[map] != r.textures[map]) {
                if (active_unit != map) {
                    glActiveTexture(GL_TEXTURE0 + map);
                    active_unit = map;
                }
                glBindTexture(GL_TEXTURE_2D, r.textures[map]);
                bound[map] = r.textures[map];
            }
            if (bound_samplers[map] != r.samplers[map]) {
                glBindSampler(map, r.samplers[map]);
                bound_samplers[map] = r.samplers[map];
            }
        }
        texture_current |= r.program->plan->maps;
        // Without bounds, drivers scan the indices for the vertex range.
        const auto submit = [&] {
            if (r.resident && r.instances) {
                const auto& g = r.geometry;
                glDrawElementsInstancedBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(r.count),
                                                  g.short_indices ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                                                  reinterpret_cast<const void*>(std::uintptr_t{g.index_offset}),
                                                  static_cast<GLsizei>(r.instances), g.base_vertex);
            } else if (r.resident) {
                const auto& g = r.geometry;
                glDrawRangeElementsBaseVertex(GL_TRIANGLES, r.low, r.high, static_cast<GLsizei>(r.count),
                                              g.short_indices ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                                              reinterpret_cast<const void*>(std::uintptr_t{g.index_offset}),
                                              g.base_vertex);
            } else {
                glDrawRangeElements(GL_TRIANGLES, r.low, r.high, static_cast<GLsizei>(r.count), GL_UNSIGNED_INT,
                                    reinterpret_cast<const void*>(std::uintptr_t{r.first} * 4));
            }
        };
        submit();
        ++submissions_;
        if (s.raster.alpha_factors == 2 && r.program->plan->constant_alpha && s.constant_alpha[0] != 0) {
            alpha_pass(*r.program, s);
            submit();
            end_alpha_pass(*r.program, s);
            ++submissions_;
        }
    };
    const auto lower_part = [&](const DrawRecord& r) {
        const auto& raster = seg.raster(r);
        return raster.strip || raster.split;
    };
    // Strip draws run after the frame's: the targets share no pixels, and each then needs one pass. Programs that
    // are not fast reinterpret the EFB format in draw order.
    const bool defer =
        std::all_of(records.begin(), records.end(), [](const DrawRecord& r) { return r.program->plan->fast; });
    bool any_lower = false;
    for (auto& r : records) {
        const auto& raster = seg.raster(r);
        any_lower |= raster.strip || raster.split;
        if (!defer || !raster.strip) issue(r, false);
        else r.program->linked.uniform_chain_valid = false;
        if (!defer && raster.split) issue(r, true);
    }
    if (defer && any_lower) {
        for (auto& r : records)
            if (lower_part(r)) {
                r.program->linked.uniform_chain_valid = false;
                issue(r, seg.raster(r).split);
            }
        // The next segment's deltas start from the last recorded draw.
        for (auto& r : records) r.program->linked.uniform_chain_valid = false;
    }
    for (unsigned map = 0; map < 8; ++map) glBindSampler(map, 0);
    glBindVertexArray(0);
    if (raster_.strip) {
        pass_.bind(GL_FRAMEBUFFER, efb_framebuffer_);
        raster_.strip = false;
    }
    tile_offset_ = 0;
    gl_check("direct GX segment");
    ++segments_;
}

void SegmentRenderer::destroy() {
    glDeleteBuffers(1, &vbo_);
    glDeleteBuffers(1, &ibo_);
    glDeleteBuffers(1, &ubo_);
    glDeleteBuffers(1, &dynamic_vbo_);
    glDeleteVertexArrays(1, &vao_);
    for (const auto& r : fog_ranges_) glDeleteBuffers(1, &r.buffer);
}

void SegmentRenderer::report(GlesDirectStats& stats) const {
    stats.segments = segments_;
    stats.submissions = submissions_;
    stats.dropped_draws = dropped_draws_;
    stats.strip_tiles = strip_tiles_;
    stats.unready_draws = unready_draws_.load();
}
}
