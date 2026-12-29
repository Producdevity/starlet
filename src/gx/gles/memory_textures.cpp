#include "memory_textures.hpp"
#include "gl_util.hpp"
#include "starlet/gx/sync_stats.hpp"

#include <cstring>
#include <stdexcept>

namespace starlet::gx::gl {
namespace {
std::uint64_t generation_of(const MemoryTextures::Texture& t, MemoryReader& memory) {
    return t.pointer ? memory.source_identity(t.pointer, t.source_bytes).generation : 0;
}
}

void MemoryTextures::upload(Texture& entry, std::shared_ptr<const TextureSnapshot> image) {
    const auto& levels = image->levels();
    objects_.retire_texture(entry.name);
    stats_.texture_bytes -= entry.bytes;
    entry.bytes = 0;
    for (const auto& level : levels) entry.bytes += level.rgba.size();
    entry.name = objects_.take(GlKind::texture);
    objects_.create([name = entry.name, image] {
        sync_stats::Task timed("seg: texture upload");
        const auto& levels = image->levels();
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexStorage2D(GL_TEXTURE_2D, static_cast<GLsizei>(levels.size()), GL_RGBA8, levels[0].width, levels[0].height);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        for (unsigned lod = 0; lod < levels.size(); ++lod) {
            const auto& level = levels[lod];
            glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(lod), 0, 0, level.width, level.height, GL_RGBA,
                            GL_UNSIGNED_BYTE, level.rgba.data());
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(levels.size() - 1));
    });
    stats_.texture_bytes += entry.bytes;
    ++stats_.texture_uploads;
    const auto& last = levels.back();
    entry.source_bytes = last.source_offset + last.source_size;
}

std::uint64_t MemoryTextures::content(Texture& t, const TextureDescriptor& d, MemoryReader& memory) {
    ByteView view = memory.view(d.address, t.source_bytes);
    if (!view.data || view.size != t.source_bytes) {
        scratch_.resize(t.source_bytes);
        if (!memory.copy(d.address, scratch_.data(), t.source_bytes))
            throw std::runtime_error("GX texture source read failed");
        view = {scratch_.data(), scratch_.size()};
        t.pointer = nullptr;
    } else t.pointer = view.data;
    stats_.texture_hash_bytes += view.size;
    return hash_bytes(view.data, view.size);
}

// Redecodes only the changed tile rows of a large texture. Not while the open segment samples it: the write
// would run before that segment's draws.
bool MemoryTextures::update_rows(Texture& t, const TextureDescriptor& d, MemoryReader& memory, TextureCmprModel cmpr,
                                 std::uint64_t hash) {
    if (t.key.levels != 1 || t.source_bytes < (256u << 10) || palette_bytes(d.format)) return false;
    const ByteView now = t.segment == clock_.segment ? ByteView{} : memory.view(d.address, t.source_bytes);
    unsigned tile_width = 0, tile_height = 0, tile_bytes = 0;
    if (!now.data || now.size != t.source_bytes || !texture_tile(d.format, tile_width, tile_height, tile_bytes)) {
        t.shadow.clear();
        return false;
    }
    const std::size_t row_bytes = std::size_t{(d.width + tile_width - 1u) / tile_width} * tile_bytes;
    std::size_t first = 0, last = now.size - row_bytes;
    if (t.shadow.size() == now.size) {
        first = now.size;
        last = 0;
        for (std::size_t at = 0; at < now.size; at += row_bytes)
            if (std::memcmp(t.shadow.data() + at, now.data + at, row_bytes)) {
                first = std::min(first, at);
                last = at;
            }
    } else t.shadow.resize(now.size);
    if (first <= last) {
        std::memcpy(t.shadow.data() + first, now.data + first, last + row_bytes - first);
        const unsigned y = static_cast<unsigned>(first / row_bytes) * tile_height;
        const unsigned height = static_cast<unsigned>((last - first) / row_bytes + 1) * tile_height;
        std::vector<std::uint8_t> rgba;
        if (!decode_texture_rows(d, cmpr, t.shadow.data(), y, height, rgba)) {
            t.shadow.clear();
            return false;
        }
        const auto rows = static_cast<GLsizei>(rgba.size() / 4 / d.width);
        objects_.create([name = t.name, y, width = GLsizei(d.width), rows, rgba = std::move(rgba)] {
            sync_stats::Task timed("seg: texture rows");
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, name);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, static_cast<GLint>(y), width, rows, GL_RGBA, GL_UNSIGNED_BYTE,
                            rgba.data());
        });
        ++stats_.texture_row_updates;
        stats_.texture_row_texels += std::size_t{d.width} * static_cast<std::size_t>(rows);
    }
    t.content = hash;
    return true;
}

void MemoryTextures::decode(Texture& t, const State& state, unsigned map, const TextureDescriptor& d,
                            MemoryReader& memory, TextureCmprModel cmpr) {
    const auto captured = capture_texture(state, static_cast<std::uint8_t>(map), memory, cmpr, {}, nullptr);
    if (!captured) throw std::runtime_error(captured.message);
    upload(t, captured.snapshot);
    t.content = content(t, d, memory);
}

void MemoryTextures::validate(Texture& entry, const State& state, unsigned map, const TextureDescriptor& d,
                              MemoryReader& memory, TextureCmprModel cmpr) {
    const auto generation = generation_of(entry, memory);
    const bool full = limits_.verify_textures || !generation || entry.volatile_data || generation != entry.generation ||
                      ((clock_.frame + (entry.key_hash & 15)) & 15) == 0;
    if (full) {
        ++stats_.texture_validations;
        const auto hash = content(entry, d, memory);
        if (hash != entry.content) {
            ++stats_.texture_mutations;
            if (generation && generation == entry.generation) {
                entry.volatile_data = true;
                unreported_.note(WriteCheck::texture, d.address, entry.source_bytes);
            }
            if (!update_rows(entry, d, memory, cmpr, hash)) decode(entry, state, map, d, memory, cmpr);
        }
        entry.generation = generation_of(entry, memory);
    }
}

MemoryTextures::Texture& MemoryTextures::create(const State& state, unsigned map, const TextureDescriptor& d,
                                                MemoryReader& memory, TextureCmprModel cmpr, const Key& key,
                                                std::uint64_t key_hash) {
    auto created = std::make_unique<Texture>();
    created->key = key;
    created->key_hash = key_hash;
    decode(*created, state, map, d, memory, cmpr);
    created->generation = generation_of(*created, memory);
    created->validated = clock_.frame;
    auto& entry = *created;
    textures_.push_back(std::move(created));
    index_.emplace(key_hash, &entry);
    return entry;
}

void MemoryTextures::invalidate(const std::uint8_t* begin, std::size_t size) {
    for (auto& t : textures_)
        if (!t->pointer || (t->pointer < begin + size && begin < t->pointer + t->source_bytes)) {
            t->validated = 0;
            t->generation = 0;
        }
}

bool MemoryTextures::evict() {
    bool removed = false;
    while (textures_.size() > limits_.textures || stats_.texture_bytes > limits_.texture_bytes) {
        const bool in_use_fits =
            textures_.size() <= limits_.textures && stats_.texture_bytes <= limits_.texture_bytes_in_use;
        if (in_use_fits && textures_in_use_ == clock_.frame) return removed;
        auto oldest = textures_.end();
        for (auto it = textures_.begin(); it != textures_.end(); ++it)
            if ((*it)->segment != clock_.segment && (oldest == textures_.end() || (*it)->used < (*oldest)->used))
                oldest = it;
        if (oldest == textures_.end()) return removed; // Everything is pending.
        if ((*oldest)->validated + 1 >= clock_.frame && in_use_fits) {
            textures_in_use_ = clock_.frame;
            return removed;
        }
        const auto range = index_.equal_range((*oldest)->key_hash);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second == oldest->get()) {
                index_.erase(it);
                break;
            }
        objects_.retire_texture((*oldest)->name);
        stats_.texture_bytes -= (*oldest)->bytes;
        textures_.erase(oldest);
        removed = true;
    }
    return removed;
}

void MemoryTextures::destroy() {
    for (const auto& t : textures_)
        if (t->name) glDeleteTextures(1, &t->name);
}

GLuint Samplers::create(std::uint32_t key, const TextureSampler& s) {
    const GLuint name = objects_.take(GlKind::sampler);
    objects_.create([name, s, fast = fast_] {
        glSamplerParameteri(name, GL_TEXTURE_MIN_FILTER, min_filter(s.min_filter));
        glSamplerParameteri(name, GL_TEXTURE_MAG_FILTER, s.linear_magnification ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(name, GL_TEXTURE_WRAP_S, wrap(s.wrap_s));
        glSamplerParameteri(name, GL_TEXTURE_WRAP_T, wrap(s.wrap_t));
        if (fast) {
            glSamplerParameterf(name, GL_TEXTURE_MIN_LOD, s.min_lod_sixteenths / 16.0f);
            glSamplerParameterf(name, GL_TEXTURE_MAX_LOD, s.max_lod_sixteenths / 16.0f);
        }
    });
    entries_.emplace_back(key, name);
    return name;
}

void Samplers::destroy() {
    for (const auto& s : entries_) glDeleteSamplers(1, &s.second);
}
}
