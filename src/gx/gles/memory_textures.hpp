#pragma once

#include "gl_objects.hpp"
#include "hash.hpp"
#include "recording_clock.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/texture.hpp"
#include "starlet/gx/unreported_writes.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace starlet::gx::gl {

inline std::size_t palette_bytes(TextureFormat format) {
    return format == TextureFormat::ci4      ? 32
           : format == TextureFormat::ci8    ? 512
           : format == TextureFormat::ci14x2 ? 32768
                                             : 0;
}

// Recording thread. The decoded textures, by address and format. A texture is compared with its memory once a frame.
class MemoryTextures {
public:
    struct Key {
        std::uint32_t address = 0, image = 0, levels = 0, palette = 0;
        std::uint64_t palette_hash = 0;
        TextureCmprModel model = TextureCmprModel::reject_unverified;
        bool operator==(const Key& o) const {
            return address == o.address && image == o.image && levels == o.levels && palette == o.palette &&
                   palette_hash == o.palette_hash && model == o.model;
        }
    };
    struct Texture {
        Key key;
        std::uint64_t key_hash = 0, content = 0, validated = 0, used = 0, segment = 0;
        GLuint name = 0;
        std::size_t bytes = 0, source_bytes = 0;
        const std::uint8_t* pointer = nullptr;
        // Source write generation at the last content check.
        std::uint64_t generation = 0;
        bool volatile_data = false;
        // Source bytes as last decoded; see update_rows.
        std::vector<std::uint8_t> shadow;
    };
    MemoryTextures(const GlesDirectLimits& limits, const RecordingClock& clock, GlesDirectStats& stats,
                   UnreportedWrites& unreported, SegmentObjects& objects)
        : limits_(limits), clock_(clock), stats_(stats), unreported_(unreported), objects_(objects) {}
    [[gnu::always_inline]] Key key(const State& state, const TextureDescriptor& d, TextureCmprModel cmpr) {
        Key key;
        key.address = d.address;
        key.image = d.bp_words[2];
        const auto filter = static_cast<unsigned>(d.sampler.min_filter);
        if (filter != 0 && filter != 4) {
            unsigned width = d.width, height = d.height, count = 0;
            const unsigned last = (d.sampler.max_lod_sixteenths + 15u) / 16u;
            for (unsigned lod = 0; lod <= last; ++lod) {
                ++count;
                if (width == 1 && height == 1) break;
                width = std::max(1u, width / 2);
                height = std::max(1u, height / 2);
            }
            key.levels = count;
        } else key.levels = 1;
        if (const auto bytes = palette_bytes(d.format)) {
            key.palette = d.bp_words[6];
            // Unloaded 32-byte chunks hash as a marker; decoding rejects references to them.
            scratch_.assign(bytes + bytes / 32, 0);
            for (std::size_t chunk = 0; chunk < bytes / 32; ++chunk)
                scratch_[bytes + chunk] =
                    state.read_palette(d.palette_offset + chunk * 32, scratch_.data() + chunk * 32, 32);
            key.palette_hash = hash_bytes(scratch_.data(), scratch_.size());
        }
        if (d.format == TextureFormat::cmpr) key.model = cmpr;
        return key;
    }
    [[gnu::always_inline]] const Texture& find(const State& state, unsigned map, const TextureDescriptor& d,
                                               MemoryReader& memory, TextureCmprModel cmpr, const Key& key) {
        const std::uint64_t fields[] = {key.address, key.image,        key.levels,
                                        key.palette, key.palette_hash, static_cast<std::uint64_t>(key.model)};
        const auto key_hash = hash_bytes(reinterpret_cast<const std::uint8_t*>(fields), sizeof fields);
        Texture* entry = nullptr;
        const auto range = index_.equal_range(key_hash);
        for (auto it = range.first; it != range.second; ++it)
            if (it->second->key == key) {
                entry = it->second;
                break;
            }
        if (!entry) entry = &create(state, map, d, memory, cmpr, key, key_hash);
        else if (limits_.verify_textures || entry->validated != clock_.frame) {
            validate(*entry, state, map, d, memory, cmpr);
            entry->validated = clock_.frame;
        }
        entry->used = ++sequence_;
        entry->segment = clock_.segment;
        return *entry;
    }
    // The bytes may have changed.
    void invalidate(const std::uint8_t* begin, std::size_t size);
    // Returns whether it removed textures.
    bool evict();
    std::size_t size() const { return textures_.size(); }
    // GL thread, once recording has ended.
    void destroy();

private:
    Texture& create(const State& state, unsigned map, const TextureDescriptor& d, MemoryReader& memory,
                    TextureCmprModel cmpr, const Key& key, std::uint64_t key_hash);
    void validate(Texture& entry, const State& state, unsigned map, const TextureDescriptor& d, MemoryReader& memory,
                  TextureCmprModel cmpr);
    void decode(Texture& t, const State& state, unsigned map, const TextureDescriptor& d, MemoryReader& memory,
                TextureCmprModel cmpr);
    bool update_rows(Texture& t, const TextureDescriptor& d, MemoryReader& memory, TextureCmprModel cmpr,
                     std::uint64_t hash);
    std::uint64_t content(Texture& t, const TextureDescriptor& d, MemoryReader& memory);
    void upload(Texture& entry, std::shared_ptr<const TextureSnapshot> image);
    const GlesDirectLimits& limits_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    UnreportedWrites& unreported_;
    SegmentObjects& objects_;
    std::vector<std::unique_ptr<Texture>> textures_;
    std::unordered_multimap<std::uint64_t, Texture*> index_;
    std::uint64_t sequence_ = 0;
    // The last frame that used every texture.
    std::uint64_t textures_in_use_ = 0;
    std::vector<std::uint8_t> scratch_;
};

// Recording thread.
class Samplers {
public:
    Samplers(const GlesDirectLimits& limits, SegmentObjects& objects)
        : fast_(limits.shading == DirectShading::fast), objects_(objects) {}
    GLuint of(const TextureSampler& s) {
        std::uint32_t key = std::uint32_t(s.wrap_s) | (std::uint32_t(s.wrap_t) << 2) |
                            (std::uint32_t(s.min_filter) << 4) | (std::uint32_t(s.linear_magnification) << 7);
        if (fast_) key |= (std::uint32_t(s.min_lod_sixteenths) << 8) | (std::uint32_t(s.max_lod_sixteenths) << 20);
        for (const auto& entry : entries_)
            if (entry.first == key) return entry.second;
        return create(key, s);
    }
    // GL thread, once recording has ended.
    void destroy();

private:
    GLuint create(std::uint32_t key, const TextureSampler& s);
    bool fast_;
    SegmentObjects& objects_;
    std::vector<std::pair<std::uint32_t, GLuint>> entries_;
};
}
