#pragma once

#include "program.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "starlet/gx/gles/program_builder.hpp"
#include "starlet/gx/gles/program_cache.hpp"
#include "starlet/gx/gles/program_list.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace starlet::gx::gl {

// GL thread, except for report() and build_in_background(). Links programs from the cache, or has the builder's threads
// compile them.
class ProgramLinker {
public:
    ProgramLinker(const GlesDirectLimits& limits, FramebufferFetch fetch,
                  decltype(GlesInternalPrograms::sources) internal_sources);
    void begin_segment() { ++segments_; }
    // Links the program, unless the builder still compiles it: its draws are then skipped.
    bool ready(Program& p);
    bool building() const { return builder_ && builder_->running(); }
    GLuint link_internal(const std::vector<std::uint32_t>& words, const std::string& vertex,
                         const std::string& fragment);
    void build_in_background() {
        if (builder_) builder_->background();
    }
    void report(GlesDirectStats& stats) const;
    GlesProgramBuilderStats builder_stats() const { return builder_ ? builder_->stats() : GlesProgramBuilderStats{}; }

private:
    void link(Program& p);
    void note_wait(const LinkedProgram& p, std::chrono::steady_clock::time_point link_start, bool fallback);
    const GlesDirectLimits& limits_;
    std::unique_ptr<ProgramList> program_list_;
    GlesProgramCache program_cache_, internal_cache_;
    // After the caches and the list it fills, so it stops first.
    std::unique_ptr<GlesProgramBuilder> builder_;
    std::uint64_t segments_ = 0;
    std::chrono::steady_clock::time_point last_fallback_{}; // The end of the last link of an unready program.
    std::atomic<std::uint64_t> link_us_{0}, rejected_programs_{0};
    std::array<std::atomic<std::uint64_t>, 5> program_waits_{};
    std::atomic<std::uint64_t> program_wait_max_ms_{0}, fallback_links_{0}, fallback_link_max_ms_{0};
};
}
