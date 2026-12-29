#pragma once

#include "gl_objects.hpp"
#include "recording_clock.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace starlet::gx::gl {

// Recording thread. The textures of resident copies, and those made from them for lookups that a copy cannot serve
// itself.
class CopyTextures {
public:
    // GL thread.
    using Link = std::function<GLuint(const std::vector<std::uint32_t>& words, const std::string& vertex,
                                      const std::string& fragment)>;
    // A copy's place in a lookup.
    struct Placed {
        std::uint64_t serial;
        GLuint texture;
        int left, top, width, height;
    };
    CopyTextures(const GlesDirect::Target& target, RenderPass& pass, const RecordingClock& clock,
                 GlesDirectStats& stats, SegmentObjects& objects, Link link)
        : target_(target), pass_(pass), clock_(clock), stats_(stats), objects_(objects), link_(std::move(link)) {}
    static std::optional<GlesInternalPrograms::Sources> sources(const std::vector<std::uint32_t>& words);
    // A texture to render a copy into.
    GlesDirect::ResidentTarget target(int width, int height);
    void retire(const GlesResidentCopy& c);
    // The copy's top-left part.
    GLuint crop(const GlesResidentCopy& c, unsigned width, unsigned height);
    // The copy's rows with memory's rows below.
    GLuint extend(const GlesResidentCopy& c, const TextureDescriptor& d, MemoryReader& memory);
    // The copy's values through a CI palette.
    GLuint palette(const State& state, const GlesResidentCopy& c, const TextureDescriptor& d,
                   std::uint64_t palette_hash);
    // The memory texture base with copies drawn over it.
    GLuint compose(GLuint base, std::uint64_t content, const TextureDescriptor& d, const std::vector<Placed>& copies);
    // What was made from the copy at token.
    void drop(std::uint32_t token);
    void prune();
    // GL thread, once recording has ended.
    void destroy();

private:
    enum class Kind : std::uint8_t { crop, extend, palette, compose };
    struct Made {
        std::uint32_t token;
        unsigned width, height;
        GLuint texture, framebuffer;
        std::uint64_t key = 0; // Of the palette, the rows below or the composed copies.
        Kind kind = Kind::crop;
        GLuint palette = 0;
        std::uint64_t used = 0; // The last frame a lookup used a compose texture.
    };
    // Reused once the GPU has retired their last frame: the driver waits before rendering into a texture in use.
    struct SpareTarget {
        int width, height;
        GLuint texture, framebuffer;
        std::uint64_t frame;
    };
    using Iterator = std::vector<Made>::iterator;
    Iterator retire_made(Iterator it);
    void retire_target(int width, int height, GLuint texture, GLuint framebuffer);
    void settle(GLuint texture) const {
        if (target_.settle_copy) target_.settle_copy(texture);
    }
    void blit_rows(GLuint source, GLuint destination, unsigned width, unsigned first, unsigned count);
    template <class Commands>
    void draw_target(GLuint texture, GLuint framebuffer, GLsizei width, GLsizei height, Commands draw);
    const GlesDirect::Target& target_;
    RenderPass& pass_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    SegmentObjects& objects_;
    Link link_;
    std::vector<Made> made_;
    std::vector<SpareTarget> spares_;
    std::size_t spare_bytes_ = 0;
    std::vector<std::uint8_t> scratch_;
    // GL thread.
    GLuint palette_program_ = 0, compose_program_ = 0;
    GLint palette_scale_ = -1, compose_offset_ = -1;
};
}
