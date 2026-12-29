#pragma once

#include "copy_rules.hpp"
#include "efb_shape.hpp"
#include "efb_surfaces.hpp"
#include "pass_context.hpp"
#include "starlet/gx/gles/direct.hpp"

#include <cstdint>
#include <vector>

namespace starlet::gx::gl {

// Renders texture copies into resident textures. GL thread.
class CopyRenderer {
public:
    CopyRenderer(const EfbShape& efb, const CopyRules& rules, EfbSurfaces& surfaces, PassContext& passes)
        : efb_(efb), rules_(rules), surfaces_(surfaces), passes_(passes) {}
    // One pass for copies that differ only in their targets. Each target's swizzle follows its own copy's format.
    void resident_pass(const TextureCopy* plans, const GlesDirect::ResidentTarget* targets, unsigned count);
    // source: a texture that holds the strip's rows. A draw, because on Mali-G31 r20 every blit from the strip costs
    // about 0.8 ms, whatever its size.
    void strip_pass(const PendingCopy* copies, unsigned count, GLuint source);
    void destroy();

private:
    // mode: copy_mode, with the target count less one in bits 14 and 15.
    struct ResidentProgram {
        std::uint32_t mode = 0;
        GLuint name = 0;
        GLint rect = -1, filter = -1, rows = -1;
    };
    // mode: copy_mode for copies that convert, 0 to keep the texel.
    struct StripProgram {
        std::uint32_t mode = 0;
        unsigned count = 0;
        GLuint name = 0;
        GLint origins = -1;
    };
    // Leaves the merge framebuffer bound.
    void attach_merged(const GlesDirect::ResidentTarget* targets, unsigned count);
    // Attached targets would outlive their deletion.
    void detach_merged(unsigned count);
    const EfbShape& efb_;
    const CopyRules& rules_;
    EfbSurfaces& surfaces_;
    PassContext& passes_;
    std::vector<ResidentProgram> programs_;
    std::vector<StripProgram> strip_programs_;
    GLuint merge_framebuffer_ = 0;
};
}
