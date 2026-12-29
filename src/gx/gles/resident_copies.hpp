#pragma once

#include "copy_textures.hpp"
#include "recording_clock.hpp"
#include "resident_ranges.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/unreported_writes.hpp"

#include <functional>
#include <map>
#include <vector>

namespace starlet::gx::gl {

// Recording thread, except for overlap(). Texture copies that stay on the GPU, by the memory they stand for.
class ResidentCopies {
public:
    // written: the copies wrote these bytes to memory. changed: lookups may give other textures than before.
    using Written = std::function<void(const std::uint8_t* begin, std::size_t size)>;
    using Changed = std::function<void()>;
    ResidentCopies(const GlesDirectLimits& limits, const GlesDirect::Target& target, RenderPass& pass,
                   const RecordingClock& clock, GlesDirectStats& stats, UnreportedWrites& unreported,
                   SegmentObjects& objects, CopyTextures::Link link, Written written, Changed changed)
        : limits_(limits), target_(target), clock_(clock), stats_(stats), unreported_(unreported),
          textures_(target, pass, clock, stats, objects, std::move(link)), written_(std::move(written)),
          changed_(std::move(changed)) {}
    // The texture for a lookup, or 0 when it comes from memory; with composed(), compose() then adds the copies.
    GLuint find(const State& state, const TextureDescriptor& d, unsigned levels, MemoryReader& memory,
                std::uint64_t palette_hash) {
        composing_.clear();
        return copies_.empty() && shadowed_.empty() ? 0 : look_up(state, d, levels, memory, palette_hash);
    }
    bool composed() const { return !composing_.empty(); }
    GLuint compose(GLuint base, std::uint64_t content, const TextureDescriptor& d) {
        return textures_.compose(base, content, d, composing_);
    }
    // See GlesDirect.
    GlesDirect::ResidentTarget add(const TextureCopy& p, std::uint32_t token, std::uint8_t* destination,
                                   std::size_t capacity, std::uint64_t write_back, bool landed);
    bool holds(const TextureCopy& p, std::uint32_t token, const std::uint8_t* destination,
               const std::uint8_t* contents) const;
    bool land(std::uint32_t token, std::uint64_t write_back, std::vector<std::uint8_t> texels, bool encoded);
    void release(std::uint32_t token, std::size_t bytes);
    void before_read(std::uintptr_t begin, std::size_t size);
    void before_write(std::uintptr_t begin, std::size_t size);
    bool overlap(std::uintptr_t begin, std::size_t size) const { return published_.overlap(begin, size); }
    void next_frame() { textures_.prune(); }
    // GL thread, once recording has ended.
    void destroy();

private:
    using Iterator = std::map<std::uint32_t, GlesResidentCopy>::iterator;
    static constexpr std::size_t max_shadowed = 8;
    std::vector<Iterator> overlapping(std::uint32_t begin, std::size_t bytes);
    GLuint look_up(const State& state, const TextureDescriptor& d, unsigned levels, MemoryReader& memory,
                   std::uint64_t palette_hash);
    // Fills composing_, oldest first, with each overlapping copy's place in the lookup, or returns why it cannot.
    const char* composable(const TextureDescriptor& d, unsigned levels, std::size_t bytes);
    // A written-back copy compares all its memory, so once a frame; a later CPU write is seen in the next frame.
    bool intact(const GlesResidentCopy& c);
    // intact() without the once-a-frame limit.
    bool unchanged(const GlesResidentCopy& c);
    void note_overwritten(const GlesResidentCopy& c);
    void materialize(const GlesResidentCopy& c);
    void materialize(Iterator it);
    void retire(const GlesResidentCopy& c);
    void publish();
    const GlesDirectLimits& limits_;
    const GlesDirect::Target& target_;
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    UnreportedWrites& unreported_;
    CopyTextures textures_;
    Written written_;
    Changed changed_;
    std::map<std::uint32_t, GlesResidentCopy> copies_;
    // Copies that newer ones partly overlap, oldest first. No two copies own the same byte.
    std::vector<GlesResidentCopy> shadowed_;
    std::uint64_t stamps_ = 0, serials_ = 0;
    // The most bytes a copy spans, so only copies starting this close before an address can reach it.
    std::size_t widest_ = 0;
    ResidentRanges published_;
    // The current lookup's sources; see composable().
    std::vector<CopyTextures::Placed> composing_;
};
}
