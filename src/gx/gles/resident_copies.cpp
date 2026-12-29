#include "resident_copies.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <utility>

namespace starlet::gx::gl {
namespace {
bool owns_any(const GlesResidentCopy& c, std::uint32_t begin, std::size_t bytes) {
    const auto from = std::max<std::uint64_t>(begin, c.token),
               to = std::min<std::uint64_t>(std::uint64_t{begin} + bytes, std::uint64_t{c.token} + c.bytes);
    return from < to && c.owns(std::size_t(from - c.token), std::size_t(to - c.token));
}
// The bytes [from, to) of c in the range; false when c owns none there.
bool reached(const GlesResidentCopy& c, std::uintptr_t begin, std::size_t size, std::size_t& from, std::size_t& to) {
    const auto destination = reinterpret_cast<std::uintptr_t>(c.destination);
    const auto first = std::max(begin, destination), last = std::min(begin + size, destination + c.bytes);
    if (first >= last) return false;
    from = first - destination;
    to = last - destination;
    return c.owns(from, to);
}
void log_materialize_case(const TextureDescriptor& d, unsigned levels,
                          const std::vector<std::map<std::uint32_t, GlesResidentCopy>::iterator>& found) {
    static std::set<std::string> seen;
    for (auto it : found) {
        const auto& c = it->second;
        const auto& p = c.plan;
        unsigned tile_width = 4, tile_height = 4, tile_bytes = 32;
        texture_tile(d.format, tile_width, tile_height, tile_bytes);
        std::string why;
        if (found.size() != 1) why += "several-copies ";
        if (it->first != d.address) why += "address ";
        if (levels != 1) why += "mips ";
        if (static_cast<unsigned>(d.format) != texture_copy_sample_format(p)) why += "format ";
        if (d.width > p.destination_width() || d.height > p.destination_height()) why += "larger-than-copy ";
        if (p.stride != std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes) why += "stride ";
        if (!c.intact()) why += "not-intact ";
        char text[512];
        std::snprintf(
            text, sizeof text,
            "materialize case: sample addr=0x%08x fmt=%u %ux%u levels=%u palfmt=%u tlut=0x%08x lod=[%u,%u] | copy token=0x%08x bytes=%zu "
            "fmt=%u rect=(%d,%d %dx%d) half=%d out=%dx%d stride=%zu rgba6=%d depth=%d lum=%d filter=%d,%d,%d | why: %s",
            unsigned(d.address), unsigned(d.format), unsigned(d.width), unsigned(d.height), levels,
            unsigned(d.palette_format), unsigned(d.bp_words[6]), unsigned(d.sampler.min_lod_sixteenths),
            unsigned(d.sampler.max_lod_sixteenths), unsigned(it->first), c.bytes, p.format, p.x, p.y, p.width, p.height,
            int(p.half_scale), p.destination_width(), p.destination_height(), p.stride, int(p.rgba6), int(p.depth),
            int(p.luminance), p.filter[0], p.filter[1], p.filter[2], why.c_str());
        if (seen.insert(text).second) std::fprintf(stderr, "%s\n", text);
    }
}
void log_compose_refusal(const TextureDescriptor& d, unsigned levels, const char* why) {
    static std::set<std::string> seen;
    char text[256];
    std::snprintf(text, sizeof text, "compose refused: sample addr=0x%08x fmt=%u %ux%u levels=%u | why: %s",
                  unsigned(d.address), unsigned(d.format), unsigned(d.width), unsigned(d.height), levels, why);
    if (seen.insert(text).second) std::fprintf(stderr, "%s\n", text);
}
}

std::vector<ResidentCopies::Iterator> ResidentCopies::overlapping(std::uint32_t begin, std::size_t bytes) {
    std::vector<Iterator> found;
    auto it = copies_.lower_bound(begin > widest_ ? std::uint32_t(begin - widest_) : 0u);
    for (; it != copies_.end() && it->first < std::uint64_t{begin} + bytes; ++it)
        if (std::uint64_t{it->first} + it->second.bytes > begin) found.push_back(it);
    return found;
}

void ResidentCopies::materialize(const GlesResidentCopy& c) {
    const bool known = c.overwritten;
    target_.materialize(c);
    if (c.overwritten && !known) note_overwritten(c);
    ++stats_.materialized;
    // Before any later use of the target.
    textures_.retire(c);
    written_(c.destination, c.bytes);
}

void ResidentCopies::materialize(Iterator it) {
    textures_.drop(it->first);
    materialize(it->second);
    copies_.erase(it);
}

bool ResidentCopies::intact(const GlesResidentCopy& c) {
    if (c.expected && c.verified == clock_.frame) return true;
    if (!unchanged(c)) return false;
    if (c.expected) c.verified = clock_.frame;
    return true;
}

bool ResidentCopies::unchanged(const GlesResidentCopy& c) {
    if (c.intact()) return true;
    if (!c.overwritten) note_overwritten(c);
    c.overwritten = true;
    return false;
}

void ResidentCopies::note_overwritten(const GlesResidentCopy& c) {
    unreported_.note(WriteCheck::copy, c.token, c.bytes);
}

GLuint ResidentCopies::look_up(const State& state, const TextureDescriptor& d, unsigned levels, MemoryReader& memory,
                               std::uint64_t palette_hash) {
    const auto bytes = texture_source_bytes(d, levels);
    auto found = overlapping(d.address, bytes);
    found.erase(
        std::remove_if(found.begin(), found.end(), [&](auto it) { return !owns_any(it->second, d.address, bytes); }),
        found.end());
    const bool older = std::any_of(shadowed_.begin(), shadowed_.end(),
                                   [&](const GlesResidentCopy& c) { return owns_any(c, d.address, bytes); });
    if (found.empty() && !older) return 0;
    if (found.size() == 1 && !older) {
        const auto& c = found[0]->second;
        const auto& p = c.plan;
        unsigned tile_width = 4, tile_height = 4, tile_bytes = 32;
        texture_tile(d.format, tile_width, tile_height, tile_bytes);
        const unsigned width = p.destination_width(), height = p.destination_height();
        // With equal strides, texel (x, y) of a lookup no larger than the copy is the copy's texel (x, y).
        if (found[0]->first == d.address && levels == 1 &&
            static_cast<unsigned>(d.format) == texture_copy_sample_format(p) && d.width <= width &&
            d.height <= height && p.stride == std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes &&
            intact(c)) {
            ++stats_.resident_hits;
            if (d.width == width && d.height == height) return c.texture;
            return textures_.crop(c, d.width, d.height);
        }
        if (found[0]->first == d.address && static_cast<unsigned>(d.format) == texture_copy_sample_format(p) &&
            texture_copy_extends(p, d, levels) && intact(c)) {
            ++stats_.resident_hits;
            return textures_.extend(c, d, memory);
        }
        // CI4 and CI8 tile like I4 and I8, so with equal strides the copy's value at (x, y) is the index there.
        const auto sample = texture_copy_sample_format(p);
        const bool indices = (d.format == TextureFormat::ci8 && sample == unsigned(TextureFormat::i8)) ||
                             (d.format == TextureFormat::ci4 && sample == unsigned(TextureFormat::i4));
        if (indices && found[0]->first == d.address && levels == 1 && d.width <= width && d.height <= height &&
            p.stride == std::size_t{(d.width + 7u) / 8u} * 32u && intact(c)) {
            ++stats_.resident_hits;
            return textures_.palette(state, c, d, palette_hash);
        }
    }
    const char* refused = composable(d, levels, bytes);
    if (!refused) return 0;
    ++stats_.resident_fallbacks;
    if (sync_stats::enabled()) log_compose_refusal(d, levels, refused);
    if (older) {
        sync_stats::Context ctx("materialize: texture overlaps shadowed copy");
        for (auto it = shadowed_.begin(); it != shadowed_.end();) {
            if (!owns_any(*it, d.address, bytes)) {
                ++it;
                continue;
            }
            materialize(*it);
            it = shadowed_.erase(it);
        }
        if (found.empty()) {
            changed_();
            publish();
            return 0;
        }
    }
    sync_stats::Context ctx("materialize: texture not a plain copy match");
    if (sync_stats::enabled()) log_materialize_case(d, levels, found);
    for (auto it : found) materialize(it);
    changed_();
    publish();
    return 0;
}

const char* ResidentCopies::composable(const TextureDescriptor& d, unsigned levels, std::size_t bytes) {
    composing_.clear();
    if (levels != 1) return "mips";
    unsigned tile_width = 4, tile_rows = 4, tile_bytes = 32;
    switch (d.format) {
    case TextureFormat::i4:
        tile_width = 8;
        tile_rows = 8;
        break;
    case TextureFormat::i8:
    case TextureFormat::ia4: tile_width = 8; break;
    case TextureFormat::ia8:
    case TextureFormat::rgb565:
    case TextureFormat::rgb5a3: break;
    case TextureFormat::rgba8: tile_bytes = 64; break;
    default: return "format";
    }
    const std::int64_t stride = std::int64_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes;
    const auto meets = [&](const GlesResidentCopy& c) {
        const bool contiguous = !c.rows.count || c.rows.bytes >= c.rows.stride;
        for (std::size_t row = 0; row < (contiguous ? 1 : c.rows.count); ++row) {
            const std::uint64_t from = std::uint64_t{c.token} + (contiguous ? 0 : row * c.rows.stride);
            const std::uint64_t to = from + (contiguous ? c.bytes : c.rows.bytes);
            if (from < std::uint64_t{d.address} + bytes && d.address < to) return true;
        }
        return false;
    };
    const auto add = [&](const GlesResidentCopy& c) -> const char* {
        if (!meets(c)) return nullptr;
        if (texture_copy_sample_format(c.plan) != static_cast<unsigned>(d.format)) return "copy format";
        if (std::int64_t(c.plan.stride) != stride) return "stride";
        if (c.written) return "transfer";
        const auto offset = std::int64_t{c.token} - std::int64_t{d.address};
        const auto row = offset >= 0 ? offset / stride : -((-offset + stride - 1) / stride);
        const auto column = offset - row * stride;
        if (column % tile_bytes || column + std::int64_t(c.rows.bytes ? c.rows.bytes : c.bytes) > stride) return "tile";
        if (!intact(c)) return "overwritten";
        composing_.push_back({c.serial, c.texture, int(column / tile_bytes * tile_width), int(row * tile_rows),
                              c.plan.destination_width(), c.plan.destination_height()});
        return nullptr;
    };
    for (const auto& c : shadowed_)
        if (const auto why = add(c)) {
            composing_.clear();
            return why;
        }
    for (auto it : overlapping(d.address, bytes))
        if (const auto why = add(it->second)) {
            composing_.clear();
            return why;
        }
    if (composing_.empty()) return "none";
    std::sort(composing_.begin(), composing_.end(),
              [](const CopyTextures::Placed& a, const CopyTextures::Placed& b) { return a.serial < b.serial; });
    return nullptr;
}

void ResidentCopies::publish() {
    std::vector<ResidentRanges::Range> next;
    next.reserve(copies_.size() + shadowed_.size());
    for (const auto& c : copies_) {
        const auto destination = reinterpret_cast<std::uintptr_t>(c.second.destination);
        next.emplace_back(destination, destination + c.second.bytes);
    }
    for (const auto& c : shadowed_) {
        const auto destination = reinterpret_cast<std::uintptr_t>(c.destination);
        std::size_t from = 0;
        for (const auto& r : c.covered) {
            if (from < r.first) next.emplace_back(destination + from, destination + r.first);
            from = std::max(from, r.second);
        }
        if (from < c.bytes) next.emplace_back(destination + from, destination + c.bytes);
    }
    published_.publish(std::move(next));
}

void ResidentCopies::before_read(std::uintptr_t begin, std::size_t size) {
    ++stats_.dma_settled;
    bool changed = false;
    std::size_t from = 0, to = 0;
    for (auto it = shadowed_.begin(); it != shadowed_.end();) {
        if (!reached(*it, begin, size, from, to)) {
            ++it;
            continue;
        }
        sync_stats::Context ctx("materialize: dma read");
        materialize(*it);
        it = shadowed_.erase(it);
        changed = true;
    }
    for (auto it = copies_.begin(); it != copies_.end();) {
        if (!reached(it->second, begin, size, from, to)) {
            ++it;
            continue;
        }
        sync_stats::Context ctx("materialize: dma read");
        materialize(it++);
        changed = true;
    }
    if (changed) {
        changed_();
        publish();
    }
}

// As if a newer copy owned the written bytes.
void ResidentCopies::before_write(std::uintptr_t begin, std::size_t size) {
    ++stats_.dma_settled;
    bool changed = false;
    std::size_t from = 0, to = 0;
    for (auto it = shadowed_.begin(); it != shadowed_.end();) {
        if (!reached(*it, begin, size, from, to)) {
            ++it;
            continue;
        }
        changed = true;
        ++stats_.dma_overwritten;
        it->written = true;
        if (it->cover(from, to)) {
            textures_.retire(*it);
            it = shadowed_.erase(it);
        } else ++it;
    }
    for (auto it = copies_.begin(); it != copies_.end();) {
        if (!reached(it->second, begin, size, from, to)) {
            ++it;
            continue;
        }
        changed = true;
        ++stats_.dma_overwritten;
        if (it->second.cover(from, to)) {
            retire(it->second);
            it = copies_.erase(it);
            continue;
        }
        textures_.drop(it->first);
        it->second.written = true;
        shadowed_.push_back(std::move(it->second));
        it = copies_.erase(it);
    }
    while (shadowed_.size() > max_shadowed) {
        sync_stats::Context ctx("materialize: shadow limit");
        materialize(shadowed_.front());
        shadowed_.erase(shadowed_.begin());
    }
    if (changed) {
        changed_();
        publish();
    }
}

void ResidentCopies::retire(const GlesResidentCopy& c) {
    textures_.drop(c.token);
    textures_.retire(c);
}

GlesDirect::ResidentTarget ResidentCopies::add(const TextureCopy& p, std::uint32_t token, std::uint8_t* destination,
                                               std::size_t capacity, std::uint64_t write_back, bool landed) {
    const auto bytes = texture_copy_bytes(p);
    const auto rows = texture_copy_rows(p);
    const bool contiguous = rows.bytes >= rows.stride;
    // f(from, to) for the bytes of c that each tile row of this copy writes, until f returns true.
    const auto meets = [&](const GlesResidentCopy& c, auto f) {
        for (std::size_t row = 0; row < (contiguous ? 1 : rows.count); ++row) {
            const std::uint64_t begin = std::uint64_t{token} + (contiguous ? 0 : row * rows.stride);
            const std::uint64_t end = contiguous
                                          ? std::uint64_t{token} + bytes
                                          : std::min<std::uint64_t>(begin + rows.bytes, std::uint64_t{token} + bytes);
            const auto from = std::max<std::uint64_t>(begin, c.token),
                       to = std::min<std::uint64_t>(end, std::uint64_t{c.token} + c.bytes);
            if (from < to && f(std::size_t(from - c.token), std::size_t(to - c.token))) return true;
        }
        return false;
    };
    // Cells of one atlas interleave their tile rows without meeting.
    for (auto it : overlapping(token, bytes)) {
        const auto& c = it->second;
        if (it->first != token && !meets(c, [&](std::size_t from, std::size_t to) { return c.owns(from, to); }))
            continue;
        textures_.drop(it->first);
        shadowed_.push_back(std::move(it->second));
        copies_.erase(it);
    }
    for (auto it = shadowed_.begin(); it != shadowed_.end();) {
        if (!meets(*it, [&](std::size_t from, std::size_t to) { return it->cover(from, to); })) {
            ++it;
            continue;
        }
        textures_.retire(*it);
        it = shadowed_.erase(it);
    }
    while (shadowed_.size() > max_shadowed) {
        sync_stats::Context ctx("materialize: shadow limit");
        materialize(shadowed_.front());
        shadowed_.erase(shadowed_.begin());
    }
    const auto t = textures_.target(p.destination_width(), p.destination_height());
    widest_ = std::max(widest_, bytes);
    auto& entry = copies_[token];
    entry = {token, bytes, t.texture, t.framebuffer, p, destination, capacity};
    entry.rows = rows;
    entry.serial = ++serials_;
    if (write_back || landed) {
        entry.write_back = write_back;
        entry.expected = std::make_shared<const std::vector<std::uint8_t>>(destination, destination + bytes);
        entry.verified = clock_.frame;
        entry.landed = landed;
    } else if (limits_.stamp_resident_copies) {
        entry.stamp = ++stamps_;
        entry.write_stamps();
    }
    written_(destination, bytes);
    changed_();
    publish();
    ++stats_.resident_copies;
    return t;
}

bool ResidentCopies::holds(const TextureCopy& p, std::uint32_t token, const std::uint8_t* destination,
                           const std::uint8_t* contents) const {
    const auto it = copies_.find(token);
    if (it == copies_.end()) return false;
    const auto& c = it->second;
    const auto& q = c.plan;
    return c.landed && c.expected && c.covered.empty() && c.destination == destination && p.width == q.width &&
           p.height == q.height && p.format == q.format && p.stride == q.stride && p.rgba6 == q.rgba6 &&
           p.half_scale == q.half_scale && p.depth == q.depth && p.luminance == q.luminance &&
           std::memcmp(contents, c.expected->data(), c.bytes) == 0 && std::memcmp(contents, destination, c.bytes) == 0;
}

bool ResidentCopies::land(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels,
                          bool encoded) {
    GlesResidentCopy* c = nullptr;
    const auto it = copies_.find(token);
    if (it != copies_.end() && it->second.write_back == write_back) c = &it->second;
    for (auto& s : shadowed_)
        if (!c && s.write_back == write_back) c = &s;
    if (!c || c->landed || !unchanged(*c) || (encoded && texels.size() != c->bytes)) return false;
    if (encoded)
        c->each_owned([&](std::size_t from, std::size_t to) {
            std::memcpy(c->destination + from, texels.data() + from, to - from);
            return true;
        });
    else c->store(texels);
    // intact() compares only the uncovered bytes, which now equal the encoded texels.
    if (encoded) c->expected = std::make_shared<const std::vector<std::uint8_t>>(std::move(texels));
    else c->expected = std::make_shared<const std::vector<std::uint8_t>>(c->destination, c->destination + c->bytes);
    c->landed = true;
    c->verified = clock_.frame;
    written_(c->destination, c->bytes);
    return true;
}

void ResidentCopies::release(std::uint32_t token, std::size_t bytes) {
    for (auto it : overlapping(token, bytes)) {
        retire(it->second);
        copies_.erase(it);
    }
    for (auto it = shadowed_.begin(); it != shadowed_.end();) {
        if (it->token < std::uint64_t{token} + bytes && token < std::uint64_t{it->token} + it->bytes) {
            textures_.retire(*it);
            it = shadowed_.erase(it);
        } else ++it;
    }
    changed_();
    publish();
}

void ResidentCopies::destroy() {
    for (const auto& c : copies_) {
        glDeleteFramebuffers(1, &c.second.framebuffer);
        glDeleteTextures(1, &c.second.texture);
    }
    for (const auto& c : shadowed_) {
        glDeleteFramebuffers(1, &c.framebuffer);
        glDeleteTextures(1, &c.texture);
    }
    textures_.destroy();
}
}
