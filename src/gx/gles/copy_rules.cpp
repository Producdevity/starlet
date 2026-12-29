#include "copy_rules.hpp"

#include <algorithm>

namespace starlet::gx::gl {

bool CopyRules::fast_copy(const TextureCopy& p) const {
    // Outside the strip, half-scale copies need GX's integer rounding from the copy shader: a linear blit's
    // rounding is up to the driver, and on Mesa every blit flushes all queued work.
    return fast_ && !p.depth && !p.filtered() && (!p.half_scale || p.strip) &&
           (p.format == 1 || p.format == 4 || p.format == 6 || (p.format >= 7 && p.format <= 10));
}

bool CopyRules::blit_copy(const TextureCopy& p) const { return fast_copy(p) && !(p.format == 1 && p.luminance); }

std::uint32_t CopyRules::copy_mode(const TextureCopy& p) const {
    return std::uint32_t(p.format) | (std::uint32_t(p.half_scale) << 8) | (std::uint32_t(p.rgba6) << 9) |
           (std::uint32_t(p.luminance) << 10) | (std::uint32_t(p.depth) << 11) | (std::uint32_t(fast_copy(p)) << 12) |
           (std::uint32_t(p.filtered()) << 13) | (std::uint32_t(p.split || p.strip) << 16);
}

TextureCopy CopyRules::copy_of_mode(std::uint32_t mode) {
    TextureCopy p;
    p.format = mode & 0xff;
    p.half_scale = mode >> 8 & 1;
    p.rgba6 = mode >> 9 & 1;
    p.luminance = mode >> 10 & 1;
    p.depth = mode >> 11 & 1;
    if (mode >> 13 & 1) p.filter = {1, 62, 1};
    p.split = mode >> 16 & 1;
    return p;
}

bool CopyRules::strip_tile(const TextureCopy& p) const {
    return p.strip && blit_copy(p) && !p.half_scale && efb_.divisor == 1;
}

std::pair<RasterRect, RasterRect> CopyRules::copy_reads(const TextureCopy& p) const {
    RasterRect frame, strip;
    if (p.strip) strip = {p.x, EfbLayout::rows - p.y - p.height, p.width, p.height};
    else if (!p.split) frame = {p.x, efb_.height - p.y - p.height, p.width, p.height};
    else {
        const int below = p.y + p.height - efb_.height;
        frame = {p.x, 0, p.width, efb_.height - p.y};
        strip = {p.x, efb_.strip_height - below, p.width, below};
    }
    const int mx = efb_.divisor - 1, my = 2 * efb_.divisor - 1;
    const auto widen = [&](RasterRect r) {
        return r.width && r.height ? RasterRect{r.x - mx, r.y - my, r.width + 2 * mx, r.height + 2 * my} : r;
    };
    return {widen(frame), widen(strip)};
}

bool CopyRules::clear_matches(const TextureCopy& p) const {
    const auto& c = *p.clear;
    const auto same = [](const RasterRect& a, int x, int y, int width, int height) {
        return a.x == x && a.y == y && a.width == width && a.height == height;
    };
    if (c.rgba6 != p.rgba6 || c.depth > 0xffffff) return false;
    if (p.strip)
        return same(c.rectangle, 0, 0, 0, 0) &&
               same(c.strip_rectangle, p.x, EfbLayout::rows - p.y - p.height, p.width, p.height);
    if (!p.split)
        return same(c.rectangle, p.x, efb_.height - p.y - p.height, p.width, p.height) && !c.strip_rectangle.height;
    const int below = p.y + p.height - efb_.height;
    return same(c.rectangle, p.x, 0, p.width, efb_.height - p.y) &&
           same(c.strip_rectangle, p.x, efb_.strip_height - below, p.width, below);
}

bool CopyRules::strip_run(const std::vector<PendingCopy>& pending, const TextureCopy& p, std::uint64_t token,
                          std::uint64_t bytes) const {
    if (pending.empty() || pending.size() == strip_run_limit || !strip_tile(p)) return false;
    const auto read = copy_reads(p).second;
    return std::all_of(pending.begin(), pending.end(), [&](const PendingCopy& c) {
        const auto& q = c.plan;
        return strip_tile(q) && q.width == p.width && q.height == p.height && q.rgba6 == p.rgba6 && q.efb == p.efb &&
               !(q.clear && overlaps(q.clear->strip_rectangle, read)) &&
               !(token < c.token + c.bytes && c.token < token + bytes);
    });
}

bool CopyRules::merges(const std::vector<PendingCopy>& pending, const TextureCopy& p, std::uint64_t token,
                       std::uint64_t bytes) const {
    if (strip_tile(p)) return strip_run(pending, p, token, bytes);
    if (pending.empty() || pending.size() >= merged_targets) return false;
    const auto& q = pending.front().plan;
    if (q.x != p.x || q.y != p.y || q.width != p.width || q.height != p.height || q.half_scale != p.half_scale ||
        q.strip != p.strip || q.split != p.split || q.rgba6 != p.rgba6 || q.efb != p.efb ||
        blit_copy(q) != blit_copy(p))
        return false;
    if (!blit_copy(p) &&
        (copy_mode(q) != copy_mode(p) ||
         (p.filtered() && (q.filter != p.filter || q.clamp_top != p.clamp_top || q.clamp_bottom != p.clamp_bottom))))
        return false;
    // A copy over a queued one's memory replaces or shadows it.
    for (const auto& c : pending)
        if (token < c.token + c.bytes && c.token < token + bytes) return false;
    return true;
}
}
