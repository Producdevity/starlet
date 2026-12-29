#include "efb_strip.hpp"
#include "starlet/gx/raster.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace starlet::gx::gl {

void EfbStrip::clear(const EfbClear& operation) {
    const auto& s = operation.strip_rectangle;
    if (waiting_clears_.size() == max_clears) settle();
    tiles_.erase(std::remove_if(tiles_.begin(), tiles_.end(),
                                [&](const Tile& t) {
                                    return operation.color_write && operation.alpha_write &&
                                           (operation.depth_write || !t.depth) && contains(s, t.rectangle);
                                }),
                 tiles_.end());
    if (std::any_of(tiles_.begin(), tiles_.end(), [&](const Tile& t) { return overlaps(t.rectangle, s); })) settle();
    waiting_clears_.push_back(operation);
}

GlesDirect::TilePlace EfbStrip::place(const GlesDirect::StripTile& t) {
    if (!tile_framebuffer_) create_tile_target();
    tiles_.erase(std::remove_if(
                     tiles_.begin(), tiles_.end(),
                     [&](const Tile& old) { return contains(t.rectangle, old.rectangle) && (t.depth || !old.depth); }),
                 tiles_.end());
    if (tile_column_ + 1 + t.rectangle.width > efb_.width) {
        render_copies();
        settle();
    }
    if (tiles_.empty() && copies_.empty()) {
        tile_column_ = 0;
        passes_.render_pass.bind(GL_FRAMEBUFFER, tile_framebuffer_);
        const GLenum attachments[] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT};
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, attachments);
    }
    // Keeping the strip's parity keeps the shaders' 2x2 quads.
    const int column = tile_column_ + (t.rectangle.x & 1);
    tiles_.push_back({t.rectangle, column, t.depth});
    tile_column_ = (column + t.rectangle.width + 1) & ~1;
    return {tile_framebuffer_, column};
}

void EfbStrip::create_tile_target() {
    glGenFramebuffers(1, &tile_framebuffer_);
    passes_.render_pass.bind(GL_FRAMEBUFFER, tile_framebuffer_);
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &tile_color_);
    glBindTexture(GL_TEXTURE_2D, tile_color_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, efb_.width, efb_.strip_height);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tile_color_, 0);
    glGenTextures(1, &tile_depth_);
    glBindTexture(GL_TEXTURE_2D, tile_depth_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT24, efb_.width, efb_.strip_height);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, tile_depth_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        throw std::runtime_error("EFB strip tile allocation failed");
}

bool EfbStrip::settle() {
    if (waiting_clears_.empty() && tiles_.empty()) return false;
    settle_clears();
    if (!tiles_.empty()) settle_tiles();
    return true;
}

void EfbStrip::settle_clears() {
    if (waiting_clears_.empty()) return;
    passes_.render_pass.bind(GL_FRAMEBUFFER, surfaces_.strip_framebuffer);
    fullscreen_state();
    glEnable(GL_SCISSOR_TEST);
    glDisable(GL_DITHER);
    for (const auto& c : waiting_clears_) {
        const auto v = divide_rect(c.strip_rectangle, efb_.divisor);
        glScissor(v.x, v.y, v.width, v.height);
        glColorMask(c.color_write, c.color_write, c.color_write, c.alpha_write);
        glDepthMask(c.depth_write);
        const auto& t = c.tile[0];
        glClearColor(t[0] / 255.0f, t[1] / 255.0f, t[2] / 255.0f, t[3] / 255.0f);
        glClearDepthf(c.depth / 16777215.0f);
        if (!masks_channels(c, c.alpha_write)) {
            passes_.render_pass.clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            continue;
        }
        if (c.depth_write) passes_.render_pass.clear(GL_DEPTH_BUFFER_BIT);
        glViewport(0, 0, efb_.width / efb_.divisor, efb_.strip_height / efb_.divisor);
        clears_.draw(c.tile);
    }
    waiting_clears_.clear();
    gl_check("EFB strip clear");
}

void EfbStrip::settle_tiles() {
    if (!tile_program_) {
        tile_program_ = passes_.shaders.link(Internal::strip_tiles);
        ++passes_.stats.shader_compiles;
        glUseProgram(tile_program_);
        glUniform1i(glGetUniformLocation(tile_program_, "uTiles"), 0);
        tile_shift_ = glGetUniformLocation(tile_program_, "uShift");
    }
    fullscreen_state();
    passes_.render_pass.bind(GL_FRAMEBUFFER, surfaces_.strip_framebuffer);
    glBindVertexArray(passes_.vao);
    glUseProgram(tile_program_);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, tile_color_);
    for (const auto& t : tiles_) {
        const auto& r = t.rectangle;
        glViewport(r.x, r.y, r.width, r.height);
        glUniform1i(tile_shift_, t.x - r.x);
        passes_.render_pass.draw_full_viewport();
    }
    passes_.render_pass.bind(GL_READ_FRAMEBUFFER, tile_framebuffer_);
    for (const auto& t : tiles_)
        if (t.depth) {
            const auto& r = t.rectangle;
            glBlitFramebuffer(t.x, r.y, t.x + r.width, r.y + r.height, r.x, r.y, r.x + r.width, r.y + r.height,
                              GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            passes_.render_pass.drawn();
        }
    passes_.render_pass.bind(GL_FRAMEBUFFER, surfaces_.strip_framebuffer);
    glEnable(GL_SCISSOR_TEST);
    tiles_.clear();
    gl_check("EFB strip tiles");
}

bool EfbStrip::waits_in(const RasterRect& read) const {
    return std::any_of(waiting_clears_.begin(), waiting_clears_.end(),
                       [&](const EfbClear& c) { return overlaps(c.strip_rectangle, read); }) ||
           std::any_of(tiles_.begin(), tiles_.end(), [&](const Tile& t) { return overlaps(t.rectangle, read); });
}

const EfbStrip::Tile* EfbStrip::copied_tile(const TextureCopy& p) const {
    if (!p.strip || p.depth || p.half_scale || p.filtered() || (rules_.fast_copy(p) && !rules_.blit_copy(p)))
        return nullptr;
    const RasterRect read{p.x, EfbLayout::rows - p.y - p.height, p.width, p.height};
    const auto tile =
        std::find_if(tiles_.rbegin(), tiles_.rend(), [&](const Tile& t) { return overlaps(t.rectangle, read); });
    return tile != tiles_.rend() && contains(tile->rectangle, read) ? &*tile : nullptr;
}

bool EfbStrip::tiles_hold(const std::vector<PendingCopy>& copies) const {
    return !tiles_.empty() &&
           std::all_of(copies.begin(), copies.end(), [&](const PendingCopy& c) { return copied_tile(c.plan); });
}

void EfbStrip::queue(const std::vector<PendingCopy>& copies) {
    passes_.stats.texture_copies += copies.size();
    for (auto c : copies) {
        const auto& tile = *copied_tile(c.plan);
        c.plan.x += tile.x - tile.rectangle.x;
        copies_.push_back(std::move(c));
    }
}

void EfbStrip::render_copies() {
    if (copies_.empty()) return;
    const auto copies = std::move(copies_);
    copies_.clear();
    if (std::none_of(tiles_.begin(), tiles_.end(), [](const Tile& t) { return t.depth; })) {
        const GLenum attachment = GL_DEPTH_ATTACHMENT;
        passes_.render_pass.bind(GL_FRAMEBUFFER, tile_framebuffer_);
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
    }
    for (std::size_t from = 0; from < copies.size();) {
        const auto& p = copies[from].plan;
        unsigned count = 1;
        while (from + count < copies.size() && count < gpu_.draw_targets) {
            const auto& q = copies[from + count].plan;
            if (q.width != p.width || q.height != p.height || rules_.strip_mode(q) != rules_.strip_mode(p) ||
                std::any_of(&copies[from], &copies[from + count], [&](const PendingCopy& c) {
                    return c.target.texture == copies[from + count].target.texture;
                }))
                break;
            ++count;
        }
        renderer_.strip_pass(&copies[from], count, tile_color_);
        passes_.stats.merged_copies += count - 1;
        from += count;
    }
}

void EfbStrip::settle_copy(GLuint texture) {
    if (std::any_of(copies_.begin(), copies_.end(), [&](const PendingCopy& c) { return c.target.texture == texture; }))
        render_copies();
}

void EfbStrip::destroy() {
    if (tile_framebuffer_) glDeleteFramebuffers(1, &tile_framebuffer_);
    if (tile_color_) glDeleteTextures(1, &tile_color_);
    if (tile_depth_) glDeleteTextures(1, &tile_depth_);
    if (tile_program_) glDeleteProgram(tile_program_);
}
}
