#pragma once

#include "program.hpp"
#include "recording_clock.hpp"
#include "segment.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/gles/direct.hpp"
#include "uniforms.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace starlet::gx::gl {

// Recording thread. The segment's uniform blocks. A draw packs its matrix rows, then asks for the offsets of its
// blocks; blocks equal to the last ones are shared.
class TransformBlocks {
public:
    TransformBlocks(const RecordingClock& clock, GlesDirectStats& stats) : clock_(clock), stats_(stats) {}
    void align(std::size_t alignment) { alignment_ = alignment; }
    // Position (unless the CPU transforms the batch), normal when read, then each texgen's rows. latches name the rows.
    void pack(const State& state, const TransformPipeline& t, bool batched, std::array<std::uint32_t, 3>& latches) {
        const auto* xf = state.xf_data();
        unsigned n = 0;
        latches = {};
        if (!batched) {
            const unsigned pn = state.matrix_index(0);
            std::memcpy(rows_[0].data(), xf + pn * 4, 48);
            n = 3;
            if (transform_reads_normal_matrix(t)) {
                latches[0] = 3u << 24;
                for (unsigned k = 0; k < 3; ++k, ++n) {
                    std::memcpy(rows_[n].data(), xf + 0x400 + (pn % 32 + k) * 3, 12);
                    rows_[n][3] = 0.0f;
                }
            }
        }
        std::array<std::uint8_t, 8> base{}, counts{};
        for (unsigned i = 0; i < t.texgen_count; ++i) {
            if (t.texgens[i].type != 0) continue;
            const unsigned row = state.matrix_index(static_cast<std::uint8_t>(1 + i)),
                           count = t.texgens[i].projected ? 3 : 2;
            counts[i] = static_cast<std::uint8_t>(count);
            base[i] = static_cast<std::uint8_t>(n);
            for (unsigned j = 0; j < i; ++j)
                if (counts[j] >= count && state.matrix_index(static_cast<std::uint8_t>(1 + j)) == row) {
                    base[i] = base[j];
                    break;
                }
            if (base[i] == n) {
                std::memcpy(rows_[n].data(), xf + row * 4, count * 16);
                n += count;
            }
            latches[(i + 1) / 3] |= std::uint32_t{base[i]} << ((i + 1) % 3 * 8);
        }
        row_count_ = n;
    }
    // For vertices that carry their own matrix indices.
    void pack_all(const State& state) {
        const auto* xf = state.xf_data();
        std::memcpy(rows_.data(), xf, 64 * 16);
        for (unsigned i = 0; i < 32; ++i) {
            std::memcpy(rows_[64 + i].data(), xf + 0x400 + i * 3, 12);
            rows_[64 + i][3] = 0.0f;
        }
        row_count_ = transform_matrix_rows;
    }
    // Offset 0 for a draw without rows, inside the padded uniforms.
    std::uint32_t matrices() {
        if (!row_count_) {
            reach_ = std::max(reach_, transform_matrix_bytes);
            return 0;
        }
        const std::size_t bytes = std::size_t{row_count_} * 16;
        if (last_matrices_.valid && last_matrices_.segment == clock_.segment && last_matrices_.count == row_count_ &&
            !std::memcmp(uniforms_.data() + last_matrices_.offset, rows_.data(), bytes))
            return last_matrices_.offset;
        const auto offset = append(rows_.data(), bytes, transform_matrix_bytes);
        last_matrices_ = {true, clock_.segment, row_count_, offset};
        ++stats_.uniform_blocks;
        return offset;
    }
    std::uint32_t shared(const State& state, const Program& p, const std::array<float, 9>& latch,
                         std::uint64_t latch_used) {
        if (last_shared_.valid && last_shared_.segment == clock_.segment && last_shared_.program == &p &&
            last_shared_.registers == state.xf_register_revision() &&
            last_shared_.lights == state.xf_post_light_revision() && last_shared_.latch == latch_used)
            return last_shared_.offset;
        auto* built = reinterpret_cast<std::uint8_t*>(&built_block_) + transform_shared_offset;
        auto* current = reinterpret_cast<std::uint8_t*>(&shared_block_) + transform_shared_offset;
        direct_transform_shared(state, p.plan->transform, built_block_);
        if (latch_used)
            for (unsigned k = 0; k < 9; ++k) built_block_.latched_normal[k / 3][k % 3] = latch[k];
        std::uint32_t offset = last_shared_.offset;
        if (!(last_shared_.valid && last_shared_.segment == clock_.segment &&
              !std::memcmp(built, current, transform_shared_bytes))) {
            std::memcpy(current, built, transform_shared_bytes);
            offset = append(built, transform_shared_bytes, transform_shared_bytes);
            ++stats_.shared_blocks;
        }
        last_shared_ = {true, clock_.segment, state.xf_register_revision(), state.xf_post_light_revision(), latch_used,
                        &p,   offset};
        return offset;
    }
    // no_block for programs without GXPost.
    std::uint32_t post(const State& state, const Program& p) {
        const auto used = transform_post_rows(p.plan->transform);
        if (!used) return no_block;
        if (last_post_.valid && last_post_.segment == clock_.segment && last_post_.rows == used &&
            last_post_.lights == state.xf_post_light_revision())
            return last_post_.offset;
        const auto* xf = state.xf_data();
        for (unsigned row = 0; row < 64; ++row)
            if ((used >> row) & 1) std::memcpy(built_block_.post[row].data(), xf + 0x500 + row * 4, 16);
        std::uint32_t offset = last_post_.offset;
        if (!(last_post_.valid && last_post_.segment == clock_.segment &&
              !std::memcmp(built_block_.post.data(), shared_block_.post.data(), transform_post_bytes))) {
            shared_block_.post = built_block_.post;
            offset = append(shared_block_.post.data(), transform_post_bytes, transform_post_bytes);
            ++stats_.shared_blocks;
        }
        last_post_ = {true, clock_.segment, state.xf_post_light_revision(), used, offset};
        return offset;
    }
    // Whether the packed rows from first on equal those of the matrix block at base.
    bool same_rows(std::uint32_t base, unsigned first) const {
        const std::size_t bytes = std::size_t{row_count_} * 16;
        return base + bytes <= uniforms_.size() &&
               !std::memcmp(uniforms_.data() + base + first * 16, rows_.data() + first, bytes - first * 16);
    }
    // Starts an instance array with the rows of the matrix block at base and returns its offset. normal: the block has
    // a normal matrix.
    std::uint32_t begin_instances(std::uint32_t base, bool normal) {
        const auto first = aligned(uniforms_.size());
        uniforms_.resize(first);
        std::array<TransformVector, 6> rows;
        std::memcpy(rows.data(), uniforms_.data() + base, (normal ? 6 : 3) * 16);
        append_rows(rows.data(), normal);
        return static_cast<std::uint32_t>(first);
    }
    void add_instance(bool normal) { append_rows(rows_.data(), normal); }
    std::size_t size() const { return uniforms_.size(); }
    void forget(const Program* program) {
        if (last_shared_.program == program) last_shared_.valid = false;
    }
    void hand_over(Segment& segment) {
        if (uniforms_.size() < reach_) uniforms_.resize(reach_);
        stats_.uniform_bytes += uniforms_.size();
        segment.uniforms.swap(uniforms_);
    }
    void clear() {
        uniforms_.clear();
        reach_ = 0;
    }

private:
    std::size_t aligned(std::size_t offset) const { return (offset + alignment_ - 1) / alignment_ * alignment_; }
    std::uint32_t append(const void* data, std::size_t bytes, std::size_t declared) {
        const auto offset = aligned(uniforms_.size());
        uniforms_.resize(offset + bytes);
        std::memcpy(uniforms_.data() + offset, data, bytes);
        reach_ = std::max(reach_, offset + declared);
        return static_cast<std::uint32_t>(offset);
    }
    // source is in pack() order.
    void append_rows(const TransformVector* source, bool normal) {
        const auto at = uniforms_.size();
        uniforms_.resize(at + transform_instance_rows * 16);
        std::memcpy(uniforms_.data() + at, source, 48);
        if (normal) std::memcpy(uniforms_.data() + at + 48, source + 3, 48);
        else std::memset(uniforms_.data() + at + 48, 0, 48);
    }
    const RecordingClock& clock_;
    GlesDirectStats& stats_;
    UniformBytes uniforms_;
    std::size_t alignment_ = 256;
    // Bytes the bound GXMatrices ranges reach. Blocks are bound at their declared size, so the uniforms are padded to
    // this.
    std::size_t reach_ = 0;
    std::array<TransformVector, transform_matrix_rows> rows_{};
    unsigned row_count_ = 0;
    // GXTransform and GXPost as last appended, and as being built from them, so lanes a program does not read never
    // differ. Each builder leaves both equal.
    TransformUniforms shared_block_{}, built_block_{};
    struct {
        bool valid = false;
        std::uint64_t segment = 0;
        unsigned count = 0;
        std::uint32_t offset = 0;
    } last_matrices_;
    struct {
        bool valid = false;
        std::uint64_t segment = 0, registers = 0, lights = 0, latch = 0;
        const Program* program = nullptr;
        std::uint32_t offset = 0;
    } last_shared_;
    struct {
        bool valid = false;
        std::uint64_t segment = 0, lights = 0, rows = 0;
        std::uint32_t offset = 0;
    } last_post_;
};
}
