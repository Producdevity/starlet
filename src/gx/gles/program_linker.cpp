#include "program_linker.hpp"
#include "gl_util.hpp"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace starlet::gx {
bool link_unready_program(bool requested, std::chrono::milliseconds waited, unsigned link_ms,
                          std::chrono::milliseconds since_link, unsigned interval_ms) {
    return requested && link_ms && waited.count() >= std::chrono::milliseconds::rep(link_ms) &&
           since_link.count() >= std::chrono::milliseconds::rep(interval_ms);
}
}

namespace starlet::gx::gl {

ProgramLinker::ProgramLinker(const GlesDirectLimits& limits, FramebufferFetch fetch,
                             decltype(GlesInternalPrograms::sources) internal_sources)
    : limits_(limits), program_list_(limits.shading == DirectShading::fast && !limits.program_cache.empty()
                                         ? std::make_unique<ProgramList>(limits.program_cache + "/programs.list")
                                         : nullptr),
      program_cache_(limits.program_cache),
      internal_cache_(program_cache_.enabled() ? limits.program_cache + "/internal" : "") {
    gl_check("program caches");
    if (limits.shading == DirectShading::fast && program_cache_.enabled() && limits.background_programs)
        builder_ = std::make_unique<GlesProgramBuilder>(
            program_cache_, limits.program_lists, fetch, 2u, limits.builder_policy,
            GlesInternalPrograms{&internal_cache_, std::move(internal_sources)}, program_list_.get());
}

GLuint ProgramLinker::link_internal(const std::vector<std::uint32_t>& words, const std::string& vertex,
                                    const std::string& fragment) {
    if (program_list_) program_list_->record(words);
    return link_program(vertex, fragment, internal_cache_);
}

void ProgramLinker::link(Program& p) {
    auto& g = p.linked;
    const auto start = std::chrono::steady_clock::now();
    g.name = link_program(p.plan->vertex, p.plan->fragment, program_cache_);
    if (program_list_) program_list_->record(p.words);
    link_us_ += std::uint64_t(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    const auto block = glGetUniformBlockIndex(g.name, "GXTransform");
    if (block == GL_INVALID_INDEX) throw std::runtime_error("missing GX transform uniform block");
    glUniformBlockBinding(g.name, block, 0);
    glUseProgram(g.name);
    if (p.range_fog()) glUniformBlockBinding(g.name, glGetUniformBlockIndex(g.name, "GXFogColumns"), 4);
    auto location = [&](const std::string& name) { return glGetUniformLocation(g.name, name.c_str()); };
    for (unsigned i = 0; i < 4; ++i) {
        g.registers[i].location = location("uGxTevRegisters[" + std::to_string(i) + "]");
        g.konst[i].location = location("uGxTevKonst[" + std::to_string(i) + "]");
        g.indirect_scales[i].location = location("uGxIndirectScale[" + std::to_string(i) + "]");
    }
    for (unsigned i = 0; i < 16; ++i) {
        g.scales[i].location = location("uGxCoordinateScale[" + std::to_string(i) + "]");
        g.image_sizes[i].location = location("uGxImageSize[" + std::to_string(i) + "]");
    }
    for (unsigned i = 0; i < 6; ++i)
        g.indirect_rows[i].location = location("uGxIndirectRows[" + std::to_string(i) + "]");
    for (unsigned i = 0; i < 8; ++i) g.sampler_lod[i].location = location("uGxSamplerLod[" + std::to_string(i) + "]");
    for (unsigned i = 0; i < 8; ++i) g.bias[i].location = location("uGxSamplerBias[" + std::to_string(i) + "]");
    g.constant_alpha.location = location("uGxConstantAlpha");
    g.fog.location = location("uGxFog");
    g.fog_color.location = location("uGxFogColor");
    g.fog_start.location = location("uGxFogStart");
    g.alpha.location =
        location(p.plan->fast && alpha_test_minimum(p.plan->tev, {}) ? "uGxTevAlphaMinimum" : "uGxTevAlphaRef");
    g.pixel.location = location("uGxPixel");
    g.z_bias.location = location("uGxZBias");
    for (unsigned i = 0; i < 8; ++i) glUniform1i(location("uGxTexture" + std::to_string(i)), i);
    gl_check("direct GX program");
}

bool ProgramLinker::ready(Program& p) {
    if (p.linked.unbuilt_segment == segments_ || p.linked.rejected) return false;
    const auto& v = p.plan->vertex;
    const auto& f = p.plan->fragment;
    const auto now = std::chrono::steady_clock::now();
    bool fallback = false;
    if (builder_ && builder_->running() && !program_cache_.contains(v, f) &&
        !(p.linked.requested && !builder_->building(v, f))) {
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(now - p.linked.requested_at);
        const auto since_link = last_fallback_ == std::chrono::steady_clock::time_point{}
                                    ? std::chrono::milliseconds::max()
                                    : std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fallback_);
        // Linking here would repeat a compile that a worker has started.
        if (!link_unready_program(p.linked.requested, waited, limits_.unready_link_ms, since_link,
                                  limits_.unready_link_interval_ms) ||
            !builder_->claim(v, f)) {
            if (!p.linked.requested) {
                p.linked.requested = true;
                p.linked.requested_at = now;
                builder_->request(v, f, p.words);
            }
            p.linked.unbuilt_segment = segments_;
            return false;
        }
        fallback = true;
    }
    try {
        link(p);
    } catch (const std::exception& e) {
        p.linked.rejected = true;
        if (++rejected_programs_ <= 8)
            std::fprintf(stderr, "Shader rejected by the driver, its draws are skipped: %s\n", e.what());
        return false;
    }
    if (p.linked.requested) note_wait(p.linked, now, fallback);
    if (fallback) last_fallback_ = std::chrono::steady_clock::now();
    return true;
}

void ProgramLinker::note_wait(const LinkedProgram& p, std::chrono::steady_clock::time_point link_start, bool fallback) {
    using std::chrono::duration_cast;
    using std::chrono::milliseconds;
    const auto end = std::chrono::steady_clock::now();
    const auto waited = std::uint64_t(duration_cast<milliseconds>(end - p.requested_at).count());
    const std::uint64_t bounds[] = {33, 67, 133, 267};
    unsigned bucket = 0;
    while (bucket < 4 && waited > bounds[bucket]) ++bucket;
    ++program_waits_[bucket];
    auto raise = [](std::atomic<std::uint64_t>& max, std::uint64_t value) {
        for (auto old = max.load(); value > old && !max.compare_exchange_weak(old, value);) {
        }
    };
    raise(program_wait_max_ms_, waited);
    if (!fallback) return;
    const auto link = std::uint64_t(duration_cast<milliseconds>(end - link_start).count());
    raise(fallback_link_max_ms_, link);
    if (++fallback_links_ <= 16)
        std::fprintf(stderr, "Shader linked on the GL thread after its draws waited %llu ms (link %llu ms)\n",
                     (unsigned long long)(waited - link), (unsigned long long)link);
}

void ProgramLinker::report(GlesDirectStats& stats) const {
    stats.program_link_us = link_us_.load();
    for (unsigned i = 0; i < 5; ++i) stats.program_waits[i] = program_waits_[i].load();
    stats.program_wait_max_ms = program_wait_max_ms_.load();
    stats.fallback_links = fallback_links_.load();
    stats.fallback_link_max_ms = fallback_link_max_ms_.load();
    stats.rejected_programs = rejected_programs_.load();
    stats.program_cache = program_cache_.stats();
}
}
