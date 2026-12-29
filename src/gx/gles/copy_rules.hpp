#pragma once

#include "efb_shape.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/raster.hpp"
#include "starlet/gx/texture_copy.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

struct PendingCopy {
    TextureCopy plan;
    GlesDirect::ResidentTarget target;
    std::uint64_t token, bytes;
};
inline constexpr std::size_t merged_targets = 4; // guaranteed by GLES 3
inline constexpr std::size_t strip_targets = 8, strip_run_limit = 4 * strip_targets;

inline bool contains(const RasterRect& a, const RasterRect& b) {
    return b.x >= a.x && b.y >= a.y && b.x + b.width <= a.x + a.width && b.y + b.height <= a.y + a.height;
}
inline bool overlaps(const RasterRect& a, const RasterRect& b) {
    return a.width > 0 && a.height > 0 && b.width > 0 && b.height > 0 && a.x < b.x + b.width && b.x < a.x + a.width &&
           a.y < b.y + b.height && b.y < a.y + a.height;
}

// How texture copies read the EFB, and which of them share a program or a pass.
class CopyRules {
public:
    CopyRules(const EfbShape& efb, bool fast_shading) : efb_(efb), fast_(fast_shading) {}
    // Copies the colour without quantizing channels to 4, 5 or 6 bits.
    bool fast_copy(const TextureCopy& p) const;
    // Luminance needs a shader; for other fast copies the target's swizzle selects the channels.
    bool blit_copy(const TextureCopy& p) const;
    // What a copy program's source depends on, besides its output count. programs.list stores it.
    std::uint32_t copy_mode(const TextureCopy& p) const;
    static constexpr std::uint32_t copy_mode_fast = 1u << 12;
    // split stands for any strip read.
    static TextureCopy copy_of_mode(std::uint32_t mode);
    // Of a strip pass: 0 to keep the texel.
    std::uint32_t strip_mode(const TextureCopy& p) const { return blit_copy(p) ? 0 : copy_mode(p); }
    bool strip_tile(const TextureCopy& p) const;
    // What p reads in the frame's and the strip's targets (lower-left origin), widened for the filter's row taps and
    // the divisor's rounding. At full size not widened across, so side-by-side tiles do not touch each other's clears.
    std::pair<RasterRect, RasterRect> copy_reads(const TextureCopy& p) const;
    // In both targets for a split copy.
    bool clear_matches(const TextureCopy& p) const;
    // In the pass of the queued copies.
    bool merges(const std::vector<PendingCopy>& pending, const TextureCopy& p, std::uint64_t token,
                std::uint64_t bytes) const;

private:
    // Whether the queued strip copies' clears leave what p reads alone, so all copies can run before the clears.
    bool strip_run(const std::vector<PendingCopy>& pending, const TextureCopy& p, std::uint64_t token,
                   std::uint64_t bytes) const;
    const EfbShape efb_;
    const bool fast_;
};
}
