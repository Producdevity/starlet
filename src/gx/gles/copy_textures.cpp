#include "copy_textures.hpp"
#include "gl_util.hpp"
#include "hash.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>

namespace starlet::gx::gl {
namespace {
const std::vector<std::uint32_t> palette_words{internal_program_word, 0, 0, 0},
    compose_words{internal_program_word, 0, 1, 0};
constexpr const char* palette_vertex =
    "#version 300 es\n"
    "void main(){vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));gl_Position=vec4(p*2.0-1.0,0.0,1.0);}\n";
constexpr const char* palette_fragment =
    "#version 300 es\nprecision highp float;\n"
    "uniform highp sampler2D uIndices;\nuniform highp sampler2D uPalette;\nuniform float uScale;\n"
    "layout(location=0) out vec4 color;\n"
    "void main(){\n"
    " int i=int(texelFetch(uIndices,ivec2(gl_FragCoord.xy),0).r*uScale+0.5);\n"
    " color=texelFetch(uPalette,ivec2(i,0),0);\n}\n";
constexpr const char* compose_fragment = "#version 300 es\nprecision highp float;\n"
                                         "uniform highp sampler2D uSource;\nuniform ivec2 uOffset;\n"
                                         "layout(location=0) out vec4 color;\n"
                                         "void main(){ color=texelFetch(uSource,ivec2(gl_FragCoord.xy)-uOffset,0); }\n";

// Leaves target bound to texture unit 0.
void copy_swizzle(GLuint from, GLuint target) {
    static constexpr GLenum channels[] = {GL_TEXTURE_SWIZZLE_R, GL_TEXTURE_SWIZZLE_G, GL_TEXTURE_SWIZZLE_B,
                                          GL_TEXTURE_SWIZZLE_A};
    GLint swizzle[4];
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, from);
    for (unsigned i = 0; i < 4; ++i) glGetTexParameteriv(GL_TEXTURE_2D, channels[i], &swizzle[i]);
    glBindTexture(GL_TEXTURE_2D, target);
    for (unsigned i = 0; i < 4; ++i) glTexParameteri(GL_TEXTURE_2D, channels[i], swizzle[i]);
}
}

std::optional<GlesInternalPrograms::Sources> CopyTextures::sources(const std::vector<std::uint32_t>& words) {
    if (words == palette_words) return GlesInternalPrograms::Sources{palette_vertex, palette_fragment};
    if (words == compose_words) return GlesInternalPrograms::Sources{palette_vertex, compose_fragment};
    return std::nullopt;
}

// On Mali's vendor driver glCopyTexSubImage2D waits for the source's pass to finish; a blit is queued.
void CopyTextures::blit_rows(GLuint source, GLuint destination, unsigned width, unsigned first, unsigned count) {
    GLint read = 0, draw = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    pass_.bind(GL_READ_FRAMEBUFFER, source);
    pass_.bind(GL_DRAW_FRAMEBUFFER, destination);
    glBlitFramebuffer(0, GLint(first), GLint(width), GLint(first + count), 0, GLint(first), GLint(width),
                      GLint(first + count), GL_COLOR_BUFFER_BIT, GL_NEAREST);
    pass_.drawn();
    pass_.bind(GL_READ_FRAMEBUFFER, GLuint(read));
    pass_.bind(GL_DRAW_FRAMEBUFFER, GLuint(draw));
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

GLuint CopyTextures::crop(const GlesResidentCopy& c, unsigned width, unsigned height) {
    for (const auto& k : made_)
        if (k.token == c.token && k.kind == Kind::crop && k.width == width && k.height == height) return k.texture;
    const auto t = target(int(width), int(height));
    made_.push_back({c.token, width, height, t.texture, t.framebuffer});
    objects_.create([this, source = GLuint(c.framebuffer), from = GLuint(c.texture), texture = t.texture,
                     framebuffer = t.framebuffer, width, height] {
        sync_stats::Task timed("seg: crop copy");
        settle(from);
        copy_swizzle(from, texture);
        blit_rows(source, framebuffer, width, 0, height);
    });
    ++stats_.resident_crops;
    return t.texture;
}

GLuint CopyTextures::extend(const GlesResidentCopy& c, const TextureDescriptor& d, MemoryReader& memory) {
    const auto tail_offset = texture_copy_bytes(c.plan), tail_bytes = texture_copy_tail_bytes(c.plan, d);
    ByteView view = memory.view(d.address + std::uint32_t(tail_offset), tail_bytes);
    if (!view.data || view.size != tail_bytes) {
        scratch_.resize(tail_bytes);
        if (!memory.copy(d.address + std::uint32_t(tail_offset), scratch_.data(), tail_bytes))
            throw std::runtime_error("GX texture source read failed");
        view = {scratch_.data(), scratch_.size()};
    }
    const auto hash = hash_bytes(view.data, view.size);
    for (auto it = made_.begin(); it != made_.end(); ++it) {
        if (it->token != c.token || it->kind != Kind::extend || it->width != d.width || it->height != d.height)
            continue;
        if (it->key == hash) return it->texture;
        retire_made(it);
        break;
    }
    const auto t = target(int(d.width), int(d.height));
    made_.push_back({c.token, d.width, d.height, t.texture, t.framebuffer, hash, Kind::extend});
    auto rows = std::make_shared<std::vector<std::uint8_t>>(decode_texture_copy_tail(c.plan, d, view));
    const unsigned first = unsigned(c.plan.destination_height()), width = d.width;
    objects_.create([this, source = GLuint(c.framebuffer), from = GLuint(c.texture), texture = t.texture,
                     framebuffer = t.framebuffer, width, first, rows] {
        sync_stats::Task timed("seg: extend copy");
        settle(from);
        copy_swizzle(from, texture);
        // Before the blit: an upload into a texture with queued GPU writes would wait for them.
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, GLint(first), GLsizei(width),
                        GLsizei(rows->size() / (std::size_t(width) * 4)), GL_RGBA, GL_UNSIGNED_BYTE, rows->data());
        blit_rows(source, framebuffer, width, 0, first);
    });
    ++stats_.resident_crops;
    return t.texture;
}

// Draws all of a made texture with unit 0 active, and restores the framebuffer bindings.
template <class Commands>
void CopyTextures::draw_target(GLuint texture, GLuint framebuffer, GLsizei width, GLsizei height, Commands draw) {
    // Spare targets keep the swizzle of their last use.
    glBindTexture(GL_TEXTURE_2D, texture);
    set_swizzle(GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA);
    glBindSampler(0, 0);
    GLint read_binding = 0, draw_binding = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_binding);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_binding);
    // The segment that follows sets all of its own raster state.
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DITHER);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    pass_.bind(GL_FRAMEBUFFER, framebuffer);
    glViewport(0, 0, width, height);
    const GLenum output = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &output);
    glBindVertexArray(0);
    draw();
    pass_.bind(GL_READ_FRAMEBUFFER, GLuint(read_binding));
    pass_.bind(GL_DRAW_FRAMEBUFFER, GLuint(draw_binding));
}

GLuint CopyTextures::palette(const State& state, const GlesResidentCopy& c, const TextureDescriptor& d,
                             std::uint64_t palette_hash) {
    const std::uint64_t fields[] = {palette_hash, d.bp_words[6], static_cast<std::uint64_t>(d.format)};
    const auto key = hash_bytes(reinterpret_cast<const std::uint8_t*>(fields), sizeof fields);
    const auto same = [&](const Made& k) {
        return k.token == c.token && k.kind == Kind::palette && k.width == d.width && k.height == d.height;
    };
    unsigned held = 0;
    for (const auto& k : made_)
        if (same(k)) {
            if (k.key == key) return k.texture;
            ++held;
        }
    // Palette animation keeps making new palettes.
    if (held >= 4) retire_made(std::find_if(made_.begin(), made_.end(), same));
    const unsigned entries = d.format == TextureFormat::ci4 ? 16 : 256;
    auto colors = std::make_shared<std::vector<std::uint8_t>>(std::size_t{entries} * 4);
    std::array<std::uint8_t, 32> line{};
    for (unsigned i = 0; i < entries / 16; ++i) {
        // The CPU path rejects lookups that reach an unloaded TLUT line.
        if (!state.read_palette(d.palette_offset + i * 32, line.data(), line.size())) line.fill(0);
        for (unsigned e = 0; e < 16; ++e) {
            const auto rgba = decode_palette_entry(d.palette_format, line.data() + e * 2);
            std::copy(rgba.begin(), rgba.end(), colors->data() + (std::size_t{i} * 16 + e) * 4);
        }
    }
    const auto t = target(int(d.width), int(d.height));
    const GLuint palette = objects_.take(GlKind::texture);
    made_.push_back({c.token, d.width, d.height, t.texture, t.framebuffer, key, Kind::palette, palette});
    // I4 copies hold their value times 17, I8 copies the value itself.
    const float scale = d.format == TextureFormat::ci4 ? 15.0f : 255.0f;
    objects_.create([this, from = GLuint(c.texture), texture = t.texture, framebuffer = t.framebuffer, palette, entries,
                     colors, scale, width = GLsizei(d.width), height = GLsizei(d.height)] {
        sync_stats::Task timed("seg: palette lookup");
        settle(from);
        if (!palette_program_) {
            palette_program_ = link_(palette_words, palette_vertex, palette_fragment);
            glUseProgram(palette_program_);
            glUniform1i(glGetUniformLocation(palette_program_, "uIndices"), 0);
            glUniform1i(glGetUniformLocation(palette_program_, "uPalette"), 1);
            palette_scale_ = glGetUniformLocation(palette_program_, "uScale");
        }
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, palette);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(entries), 1);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(entries), 1, GL_RGBA, GL_UNSIGNED_BYTE, colors->data());
        glBindSampler(1, 0);
        glActiveTexture(GL_TEXTURE0);
        draw_target(texture, framebuffer, width, height, [&] {
            glUseProgram(palette_program_);
            glUniform1f(palette_scale_, scale);
            glBindTexture(GL_TEXTURE_2D, from);
            pass_.draw_full_viewport();
        });
        gl_check("resident copy palette lookup");
    });
    ++stats_.resident_palettes;
    return t.texture;
}

GLuint CopyTextures::compose(GLuint base, std::uint64_t content, const TextureDescriptor& d,
                             const std::vector<Placed>& composing) {
    std::vector<std::uint64_t> fields{base, content, static_cast<std::uint64_t>(d.format)};
    for (const auto& p : composing) fields.push_back(p.serial);
    const auto key = hash_bytes(reinterpret_cast<const std::uint8_t*>(fields.data()), fields.size() * sizeof fields[0]);
    ++stats_.resident_hits;
    ++stats_.resident_composed;
    for (auto it = made_.begin(); it != made_.end(); ++it) {
        if (it->token != d.address || it->kind != Kind::compose || it->width != d.width || it->height != d.height)
            continue;
        if (it->key == key) {
            it->used = clock_.frame;
            return it->texture;
        }
        retire_made(it);
        break;
    }
    const auto t = target(int(d.width), int(d.height));
    made_.push_back({d.address, d.width, d.height, t.texture, t.framebuffer, key, Kind::compose, 0, clock_.frame});
    // A source's texel (x, y) lands at (x + left, y + top), clipped to the box.
    struct Part {
        GLuint texture;
        GLint left, top;
        std::array<GLint, 4> box;
    };
    auto parts = std::make_shared<std::vector<Part>>();
    parts->push_back({base, 0, 0, {0, 0, GLint(d.width), GLint(d.height)}});
    for (const auto& p : composing) {
        const int left = std::max(p.left, 0), top = std::max(p.top, 0);
        const int right = std::min(p.left + p.width, int(d.width)), bottom = std::min(p.top + p.height, int(d.height));
        if (left < right && top < bottom)
            parts->push_back({p.texture, p.left, p.top, {left, top, right - left, bottom - top}});
    }
    objects_.create([this, parts, texture = t.texture, framebuffer = t.framebuffer, width = GLsizei(d.width),
                     height = GLsizei(d.height)] {
        sync_stats::Task timed("seg: compose copies");
        for (const auto& part : *parts) settle(part.texture);
        if (!compose_program_) {
            compose_program_ = link_(compose_words, palette_vertex, compose_fragment);
            glUseProgram(compose_program_);
            glUniform1i(glGetUniformLocation(compose_program_, "uSource"), 0);
            compose_offset_ = glGetUniformLocation(compose_program_, "uOffset");
        }
        glActiveTexture(GL_TEXTURE0);
        draw_target(texture, framebuffer, width, height, [&] {
            glUseProgram(compose_program_);
            glEnable(GL_SCISSOR_TEST);
            for (const auto& part : *parts) {
                glBindTexture(GL_TEXTURE_2D, part.texture);
                glUniform2i(compose_offset_, part.left, part.top);
                glScissor(part.box[0], part.box[1], part.box[2], part.box[3]);
                pass_.draw_full_viewport();
            }
            glDisable(GL_SCISSOR_TEST);
        });
        gl_check("resident copy composition");
    });
    return t.texture;
}

// Unused for two frames: their sources changed or are gone.
void CopyTextures::prune() {
    for (auto it = made_.begin(); it != made_.end();)
        it = it->kind == Kind::compose && it->used + 2 < clock_.frame ? retire_made(it) : std::next(it);
}

void CopyTextures::drop(std::uint32_t token) {
    for (auto it = made_.begin(); it != made_.end();) {
        if (it->token != token) {
            ++it;
            continue;
        }
        it = retire_made(it);
    }
}

CopyTextures::Iterator CopyTextures::retire_made(Iterator it) {
    retire_target(int(it->width), int(it->height), it->texture, it->framebuffer);
    objects_.retire_texture(it->palette);
    return made_.erase(it);
}

void CopyTextures::retire_target(int width, int height, GLuint texture, GLuint framebuffer) {
    spares_.push_back({width, height, texture, framebuffer, clock_.frame});
    spare_bytes_ += std::size_t(width) * std::size_t(height) * 4;
    // A spare waits two frames before reuse, so a frame's small copies and large compositions must all fit, or each
    // frame recreates them.
    while (spare_bytes_ > (std::size_t{32} << 20) || spares_.size() > 512) {
        const auto& oldest = spares_.front();
        spare_bytes_ -= std::size_t(oldest.width) * std::size_t(oldest.height) * 4;
        objects_.retire_texture(oldest.texture);
        objects_.retire_framebuffer(oldest.framebuffer);
        spares_.erase(spares_.begin());
    }
}

void CopyTextures::retire(const GlesResidentCopy& c) {
    retire_target(int(c.plan.destination_width()), int(c.plan.destination_height()), c.texture, c.framebuffer);
}

GlesDirect::ResidentTarget CopyTextures::target(int width, int height) {
    GLuint texture = 0, framebuffer = 0;
    for (auto it = spares_.begin(); it != spares_.end(); ++it)
        if (it->width == width && it->height == height && it->frame + 2 <= clock_.frame) {
            texture = it->texture;
            framebuffer = it->framebuffer;
            spare_bytes_ -= std::size_t(width) * std::size_t(height) * 4;
            spares_.erase(it);
            break;
        }
    if (!texture) {
        texture = objects_.take(GlKind::texture);
        framebuffer = objects_.take(GlKind::framebuffer);
        objects_.create([this, texture, framebuffer, width, height] {
            sync_stats::Task timed("seg: copy target");
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            pass_.bind(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                throw std::runtime_error("resident texture-copy framebuffer is incomplete");
        });
    }
    return {texture, framebuffer};
}

void CopyTextures::destroy() {
    for (const auto& s : spares_) {
        glDeleteFramebuffers(1, &s.framebuffer);
        glDeleteTextures(1, &s.texture);
    }
    for (const auto& c : made_) {
        glDeleteFramebuffers(1, &c.framebuffer);
        glDeleteTextures(1, &c.texture);
        if (c.palette) glDeleteTextures(1, &c.palette);
    }
    if (palette_program_) glDeleteProgram(palette_program_);
    if (compose_program_) glDeleteProgram(compose_program_);
}
}
