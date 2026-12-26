#pragma once

// The host of a DSP model calls these once per 5 ms frame.

#include "starlet/ax/diagnostics.hpp"
#include "starlet/sdk/ax.h"

#include <cstddef>
#include <cstdint>

namespace starlet::ax::diag {

void reset();
// started: it was not running in the last frame.
void running_voice(int index, const starlet::sdk::AXPB& pb, bool started, std::size_t memory_bytes);
void stopped_voice(int index);
// Since the AI opened.
struct OutputTotals {
    std::uint64_t gaps = 0;         // device requests the output ring could not fill
    std::uint64_t gap_frames = 0;
    std::uint64_t replays = 0;      // blocks played twice, because the next one came too late
};

// aux_a and aux_b hold L, R and S of 160 samples each, or are null without a callback.
void end_frame(const std::int16_t* main_rl, const std::int32_t* aux_a, const std::int32_t* aux_b,
               unsigned main_saturated, unsigned reads_past_end, const OutputTotals& output = {});

}
