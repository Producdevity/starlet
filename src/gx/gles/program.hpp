#pragma once

#include "starlet/gx/direct.hpp"
#include "uniforms.hpp"

#include <GLES3/gl32.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace starlet::gx::gl {

// GL thread. A program object and the uniforms it holds.
struct LinkedProgram {
    GLuint name = 0;
    std::array<UniformValue<TevSignedColor>, 4> registers{};
    std::array<UniformValue<TevColor>, 4> konst{};
    std::array<UniformValue<std::array<float, 2>>, 16> scales{}, image_sizes{};
    std::array<UniformValue<std::array<float, 4>>, 4> indirect_scales{};
    std::array<UniformValue<std::array<std::int32_t, 4>>, 6> indirect_rows{};
    std::array<UniformValue<std::array<float, 4>>, 8> sampler_lod{};
    UniformValue<std::array<std::uint8_t, 2>> alpha;
    UniformValue<std::array<std::uint32_t, 4>> pixel;
    std::array<UniformValue<std::array<float, 1>>, 8> bias{};
    UniformValue<std::array<float, 3>> constant_alpha;
    UniformValue<std::array<float, 4>> fog;
    UniformValue<std::array<float, 3>> fog_color;
    UniformValue<std::array<float, 1>> fog_start;
    UniformValue<std::array<std::uint32_t, 1>> z_bias;
    bool requested = false, rejected = false;
    bool uniform_chain_valid = false; // A skipped record breaks the delta chain.
    std::uint64_t unbuilt_segment = 0;
    std::chrono::steady_clock::time_point requested_at{};
};

// Belongs to the recording thread, apart from linked. The plan does not change.
struct Program {
    std::vector<std::uint32_t> words; // The first that asked for it.
    std::uint64_t source_hash = 0;
    std::shared_ptr<const DirectProgram> plan;
    std::uint64_t used = 0, segment = 0;
    bool batchable = false, instanceable = false, rejectable = false;
    Program* batched = nullptr;
    std::array<Program*, batched_options_mask + 1> variants{};
    Program* instanced = nullptr;
    std::uint64_t warmed_segment = 0;
    std::uint64_t uniform_record_segment = ~std::uint64_t{0};
    std::uint32_t uniform_record_state = 0;
    LinkedProgram linked;
    bool range_fog() const { return plan->fast && (plan->fog & 16) && (plan->fog & 7); }
};
}
